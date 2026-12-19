#ifndef PROCESSING_OPENGL_H
#define PROCESSING_OPENGL_H

#include <vector>
#include <memory>
#include <optional>
#include <algorithm>
#include <unordered_map>
#include <fmt/core.h>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <glm/mat4x4.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "processing_opengl_shader.h"
#include "processing_opengl_texture.h"
#include "processing_opengl_color.h"

typedef int GLint;
typedef unsigned int GLuint;

// Enums used by the low-level OpenGL layer. Kept separate from
// processing_enum.h so the OpenGL layer (and tests that exercise it directly)
// can use them without pulling in the whole Processing-level enum.
enum {
   // Blend modes understood by gl::scene_t.
   REPLACE,
   BLEND,
   ADD,
   SUBTRACT,
   LIGHTEST,
   DARKEST,
   DIFFERENCE,
   EXCLUSION,
   MULTIPLY,
   SCREEN,

   // Depth state hints understood by gl::scene_t::hint().
   DISABLE_DEPTH_TEST,
   ENABLE_DEPTH_TEST,
   DISABLE_DEPTH_MASK,
   ENABLE_DEPTH_MASK,

   // Anti-aliasing modes understood by gl::framebuffer_t.
   SSAA,
   MSAA,
};

namespace gl {

   struct vertex_t {
      glm::vec3 position;
      glm::vec3 normal;
      glm::vec2 coord;
      color_t fill;
      int tunit;
      int mindex;
      glm::vec3 ambient;
      glm::vec3 specular;
      glm::vec3 emissive;
      float shininess;
   };

   struct flat_vertex_t {
      glm::vec3 position;
      color_t fill;
      int mindex;
   };

   struct light_t {
      glm::vec4 position = { 0.0, 0.0, 0.0, 0.0 };
      glm::vec3 normal = { 0.0, 0.0, 0.0 };
      glm::vec3 ambient = { 1.0, 1.0, 1.0 };
      glm::vec3 diffuse = { 0.0, 0.0, 0.0 };
      glm::vec3 specular = { 0.0, 0.0, 0.0 };
      glm::vec3 falloff = { 1.0, 0.0, 0.0 };
      glm::vec2 spot = { 0.0, 0.0 };
   };

   class scene_t {
      glm::mat4 projection_matrix;
      glm::mat4 view_matrix;

      uniform_t LightCount;
      uniform_t LightPosition;
      uniform_t LightNormal;
      uniform_t LightAmbient;
      uniform_t LightDiffuse;
      uniform_t LightSpecular;
      uniform_t LightFalloff;
      uniform_t LightSpot;
      uniform_t PVmatrix;
      uniform_t Eye;

      int currentBlendMode = BLEND;
      bool depth_test = true;
      bool depth_mask = true;

      std::vector<light_t> lights;

   public:
      int blendMode( int b );
      void hint(int type);

      scene_t();
      void setup( const shader_t &shader);
      float screenX(float x, float y, float z) const;
      float screenY(float x, float y, float z) const;
      void set();
      void setProjectionMatrix( const glm::mat4 &PV );
      void setViewMatrix( const glm::mat4 &PV );
      void pushAmbientLight( glm::vec3 color );
      void pushDirectionalLight( glm::vec3 color, glm::vec3 vector, glm::vec3 specular );
      void pushPointLight( glm::vec3 color, glm::vec4 position, glm::vec3 specular, glm::vec3 falloff);
      void pushSpotLight(  glm::vec3 color, glm::vec4 position, glm::vec3 direction,  glm::vec3 specular, glm::vec3 falloff, glm::vec2 spot);
      void clearLights();
      void flatLight();
      bool anyLights() const;
   };

   class VAO_t;
   class flat_VAO_t;
   class framebuffer_t;
   class batch_t;
   class flat_batch_t;

   // Identify the GL context (surface) that is currently current on the render
   // thread. The GL context is shared between surfaces, so pooled GL objects
   // must not be reused across surfaces: a VAO/VBO set released by one surface
   // would alias the GL objects of another surface's batch. The pool is
   // therefore keyed by this id. Set by PSurface::makeContextCurrent() before
   // any GL work for that surface is enqueued.
   void set_current_context_id(const void *id);
   const void *current_context_id();

   // Directory-safe identifier for the current GPU pipeline, derived from
   // GL_RENDERER / GL_VENDOR / GL_VERSION. Used to select a per-pipeline set
   // of reference images. Must be called on the render thread (it issues GL
   // queries); the result is cached after the first call. An override can be
   // supplied via the PROCESSING_GPU_SIGNATURE environment variable or
   // set_gpu_signature_override() (e.g. from a --gpuSignature CLI flag).
   std::string gpu_signature();
   void set_gpu_signature_override(const std::string &sig);

   typedef std::shared_ptr<batch_t> batch_t_ptr;
   typedef std::shared_ptr<flat_batch_t> flat_batch_t_ptr;

   struct range_t {
      int vao, start, size;
   };

   // Abstract base for anything that can be drawn as part of a frame. Each
   // concrete batch type (batch_t, line_batch_t, polyline_batch_t,
   // point_batch_t) implements render() to bind the framebuffer, shader and
   // scene, upload any pending data, set its uniforms and issue its draw. This
   // lets frame_t hold a single ordered list of mixed batch types and draw them
   // in insertion order without knowing about each type.
   class drawable_t {
   public:
      virtual ~drawable_t() = default;

      // Bind the framebuffer, shader and scene, upload any pending data, set
      // the transform/viewport uniforms and issue the draw. All GL work is
      // dispatched to the render thread. viewport is the framebuffer size in
      // pixels.
      virtual void render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                          const std::vector<glm::mat4> &transforms,
                          int viewport_w, int viewport_h) = 0;

      // Hoistable per-(shader, scene, drawable) setup for the sub-batch draw
      // path. frame_t::render calls this only when the shader or drawable
      // changes between consecutive sub-batches, so the setup is done once per
      // run. The framebuffer is already bound by the caller. Default no-op so
      // the line/polyline/point batches don't need to implement it.
      virtual void prepare(framebuffer_t &fb, scene_t &scene, const shader_t &shader) {}

      // Per-draw part of the sub-batch path: draw one VAO's index range with a
      // single transform and texture. Default no-op.
      virtual void draw_sub_batch(int vao, int index, int index_count,
                                  const glm::mat4 &transform,
                                  gl::texture_t_ptr texture,
                                  bool uses_textures, bool uses_circles) {}
   };


   class batch_t : public std::enable_shared_from_this<batch_t>, public drawable_t {
      attribute_t Position;
      attribute_t Normal;
      attribute_t Color;
      attribute_t Coord;
      attribute_t TUnit;
      attribute_t MIndex;
      uniform_t Mmatrix;
      uniform_t Nmatrix;
      uniform_t TexOffset;
      attribute_t Ambient, Specular, Emissive, Shininess;
      std::vector<std::unique_ptr<VAO_t>> vaos;
      bool uses_textures = false;
      bool uses_circles = false;
      std::vector<range_t> vertices_to_reload;
      std::vector<range_t> indices_to_reload;
      bool needs_full_upload_ = true;
      // When true, the batch's vertex/index vectors will not be reused after
      // the next full upload, so _load() may move them into the staging
      // buffers instead of copying. Set for transient batches that are
      // destroyed at the end of the frame.
      bool transient_ = false;

   public:
      batch_t() noexcept;

      batch_t(const batch_t& x) noexcept = delete;
      batch_t& operator=(const batch_t&) = delete;

      batch_t(batch_t&& x) noexcept = delete;
      batch_t& operator=(batch_t&& other) noexcept = delete;

      ~batch_t();

      class sub_batch_t {
         int vao;
         int vertex;
         int index;
         int vertex_count;
         int index_count;
         std::vector<vertex_t> *_vertices;
         std::vector<unsigned short> *_indices;
         int trID;
         int txID;
         int reservation;
         // Hold a shared_ptr so the owning batch stays alive as long as any
         // sub-batch references it. Sub-batches can outlive the transient
         // batch they were created against (e.g. when a group is drawn via
         // drawSubBatches), so a raw reference would dangle.
         batch_t_ptr batch;
         // Captured at construction time so drop() doesn't have to re-derive
         // which path this sub-batch belongs to.
         bool shared_ = false;

         public:
         sub_batch_t(batch_t_ptr batch, int reservation, bool circle);
         sub_batch_t(batch_t_ptr batch, int reservation, bool circle,
                     const glm::mat4 &transform, const texture_t_ptr &texture);
         ~sub_batch_t() {
            if (reservation != vertex_count) {
               fmt::print("Reservation {} and vertext_count was {}\n", reservation, vertex_count);
            }
         }

         range_t getRange() const {
            return { vao, vertex, vertex_count };
         }

         void upload() const ;

         void reload() {
            batch->reload(*this);
         }

         int getVAO() const {
            return vao;
         }

         // The owning batch. Needed by the frame_t sub-batch draw path, which
         // accumulates draws and issues them later on the render thread.
         batch_t_ptr getBatch() const {
            return batch;
         }

         // Offset (in elements) of this sub-batch's indices within the owning
         // VAO's index buffer.
         int getIndexOffset() const {
            return index;
         }

         int getVertexCount() const {
            return vertex_count;
         }

         int getIndexCount() const {
            return index_count;
         }

         vertex_t &verticesByIndex(int i) {
            return (*_vertices)[ (*_indices)[index + i] ];
         }

         const vertex_t &verticesByIndex(int i) const {
            return (*_vertices)[ (*_indices)[index + i] ];
         }

         vertex_t &vertices(int i) {
            return (*_vertices)[ vertex + i ];
         }

         const vertex_t &vertices(int i) const {
            return (*_vertices)[ vertex + i ];
         }

         const vertex_t *vertices_data() const {
            return (*_vertices).data() + vertex;
         }

         const unsigned short *indices_data() const {
            return (*_indices).data() + index;
         }

         void update_stroke_vertex( int i, const glm::vec3 &position, const color_t &fill ) {
            return update_vertex(i, position, {0,0,0}, {0,0}, fill, {}, {}, fill, {});
         }

         int add_stroke_vertex( const glm::vec3 &position, const color_t &fill ) {
            return add_vertex(position, {0,0,0}, {0,0}, fill, {}, {}, fill, {});
         }

         void update_vertex( int i,
                             const glm::vec3 &position, const glm::vec3 &normal, const glm::vec2& coord,
                             const color_t &fill, const glm::vec3 &ambient, const glm::vec3 &specular,
                             const glm::vec3 &emissive, float shininess ) {
            vertices(i) = {
               position,
               normal,
               coord, fill, txID, trID,
               ambient, specular, emissive, shininess
            };
         }

         int add_vertex( const glm::vec3 &position, const glm::vec3 &normal, const glm::vec2& coord,
                         const color_t &fill, const glm::vec3 &ambient, const glm::vec3 &specular,
                         const glm::vec3 &emissive, float shininess ) {
            (*_vertices).emplace_back( position,
                                       normal,
                                       coord, fill, txID, trID,
                                       ambient, specular, emissive, shininess);
            return vertex_count++;
         }

         unsigned short indices(int i) {
            return (*_indices)[ index + i ] - vertex;
         }

         void add_index(int i) {
            (*_indices).push_back( vertex + i );
            index_count++;
         }

         void drop();

         // Print the state of this sub-batch for debugging.
         void debugPrint() const;

         // Draw just this sub-batch using the supplied transform/texture slot
         // lists. The lists must be the full accumulated set for the owning
         // batch, since the sub-batch's vertices reference slot indices
         // assigned during the group flatten. Binds the framebuffer, shader,
         // scene and owning batch, then issues a single draw call for this
         // sub-batch's VAO. Returns the number of draw calls dispatched to the
         // render thread (always 1).
         int draw( framebuffer_t &fb, const glm::mat4 &transform,
                   gl::texture_t_ptr textures,
                   scene_t scene, const shader_t &shader, bool uses_textures, bool uses_circles );
      };

      void setup( const shader_t &shader );
      size_t size();
      // Mark this batch as transient (destroyed after the current frame), so
      // the next full upload can move rather than copy the source buffers.
      void set_transient(bool t) { transient_ = t; }
      bool is_transient() const { return transient_; }
      void _load();
      void load();
      void reload();
      void reload(const sub_batch_t &s);
      void bind();
      void bind(int vao);
      void draw( const std::vector<glm::mat4> &transforms, const std::vector<gl::texture_t_ptr> &textures, bool uses_textures, bool uses_circles, bool uses_lights);
      // Draw a single VAO's index range [index_offset, index_offset+index_count)
      // with the supplied transforms/textures. Used by the single-sub-batch
      // render path so we only draw the geometry belonging to that sub-batch.
      void drawVAO( int vao, int index_offset, int index_count, const glm::mat4 &transform, gl::texture_t_ptr texture, bool uses_textures, bool uses_circles, bool uses_lights );
      void clear();

      void reserve(int count, bool circle, bool shared);

      // A snapshot of the batch's mutable geometry state, used to discard
      // everything emitted since the checkpoint. Captures, per VAO, the
      // vertex/index buffer sizes and the transform/texture slot counts, plus
      // the number of VAOs so rollback can pop VAOs created after the
      // checkpoint.
      struct checkpoint_t {
         struct vao_state_t {
            int vertices;
            int indices;
            int transform_slots;
            int texture_slots;
            int transforms;
            int textures;
         };
         std::size_t vao_count = 0;
         std::vector<vao_state_t> vaos;
      };

      // Capture the current geometry state. Pair with rollback() to discard
      // everything emitted since this point.
      checkpoint_t checkpoint() const;

      // Discard all geometry emitted since `token` was captured: truncate each
      // VAO's vertex/index buffers back to the recorded sizes, restore the
      // transform/texture slot counts, and pop any VAOs created after the
      // checkpoint. Any sub_batch_t created since the checkpoint is
      // invalidated and must not be used afterwards.
      void rollback(const checkpoint_t &token);

      // drawable_t: run the full per-batch setup/bind/load/draw sequence in the
      // same order frame_t::render used to do inline. The transform list is the
      // flat list of transforms for the legacy VAOs; shared VAOs use their own
      // slots. Textures are taken from the batch's own texture slots (shared)
      // or the flat list supplied via set_textures() (legacy).
      void render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                  const std::vector<glm::mat4> &transforms,
                  int viewport_w, int viewport_h) override;

      // drawable_t: hoistable setup for the sub-batch path. Runs the same
      // shader/scene/batch setup that frame_t::render used to hoist inline,
      // and records whether the scene has lights so draw_sub_batch() can pass
      // it to drawVAO(). The framebuffer is already bound by the caller.
      void prepare(framebuffer_t &fb, scene_t &scene, const shader_t &shader) override;

      // drawable_t: draw one VAO's index range with a single transform and
      // texture. Binds the VAO and calls drawVAO().
      void draw_sub_batch(int vao, int index, int index_count,
                          const glm::mat4 &transform,
                          gl::texture_t_ptr texture,
                          bool uses_textures, bool uses_circles) override;

      // Flat texture list for legacy (non-shared) VAOs. The caller populates
      // this via set_textures() before frame.add(); batch_t::render() passes it
      // to draw(). Shared VAOs read their own texture_slots instead.
      void set_textures(std::vector<gl::texture_t_ptr> t) {
         textures = std::move(t);
      }

      // Flags that used to be passed to frame_t::add(). The caller sets them
      // before frame.add(); batch_t::render() forwards them to draw() so the
      // texture/circle handling is unchanged.
      void set_uses_textures(bool v) { uses_textures = v; }
      void set_uses_circles(bool v) { uses_circles = v; }

  private:
      std::vector<gl::texture_t_ptr> textures;
      // Recorded by prepare() from scene.anyLights() so draw_sub_batch() can
      // pass it to drawVAO() without re-querying the scene.
      bool sub_batch_uses_lights = false;
  };

   class flat_batch_t : public std::enable_shared_from_this<flat_batch_t>, public drawable_t {
      attribute_t Position;
      attribute_t Color;
      attribute_t MIndex;
      uniform_t Mmatrix;
      std::vector<std::unique_ptr<flat_VAO_t>> vaos;
      std::vector<range_t> vertices_to_reload;
      std::vector<range_t> indices_to_reload;
      bool needs_full_upload_ = true;
      // When true, the batch's vertex/index vectors will not be reused after
      // the next full upload, so _load() may move them into the staging
      // buffers instead of copying. Set for transient batches that are
      // destroyed at the end of the frame.
      bool transient_ = false;

   public:
      flat_batch_t() noexcept;

      flat_batch_t(const flat_batch_t& x) noexcept = delete;
      flat_batch_t& operator=(const flat_batch_t&) = delete;

      flat_batch_t(flat_batch_t&& x) noexcept = delete;
      flat_batch_t& operator=(flat_batch_t&& other) noexcept = delete;

      ~flat_batch_t();

      class sub_batch_t {
         int vao;
         int vertex;
         int index;
         int vertex_count;
         int index_count;
         std::vector<flat_vertex_t> *_vertices;
         std::vector<unsigned short> *_indices;
         int trID;
         int reservation;
         // Hold a shared_ptr so the owning batch stays alive as long as any
         // sub-batch references it. Sub-batches can outlive the transient
         // batch they were created against (e.g. when a group is drawn via
         // drawSubBatches), so a raw reference would dangle.
         flat_batch_t_ptr batch;
         // Captured at construction time so drop() doesn't have to re-derive
         // which path this sub-batch belongs to.
         bool shared_ = false;

         public:
         sub_batch_t(flat_batch_t_ptr batch, int reservation);
          sub_batch_t(flat_batch_t_ptr batch, int reservation, const glm::mat4 &transform);
         ~sub_batch_t() {
            if (reservation != vertex_count) {
               fmt::print("Reservation {} and vertext_count was {}\n", reservation, vertex_count);
            }
         }

         range_t getRange() const {
            return { vao, vertex, vertex_count };
         }

         void upload() const ;

         void reload() {
            batch->reload(*this);
         }

         int getVAO() const {
            return vao;
         }

         // The owning batch. Needed by the frame_t sub-batch draw path, which
         // accumulates draws and issues them later on the render thread.
         flat_batch_t_ptr getBatch() const {
            return batch;
         }

         // Offset (in elements) of this sub-batch's indices within the owning
         // VAO's index buffer.
         int getIndexOffset() const {
            return index;
         }

         int getVertexCount() const {
            return vertex_count;
         }

         int getIndexCount() const {
            return index_count;
         }

         flat_vertex_t &verticesByIndex(int i) {
            return (*_vertices)[ (*_indices)[index + i] ];
         }

         const flat_vertex_t &verticesByIndex(int i) const {
            return (*_vertices)[ (*_indices)[index + i] ];
         }

         flat_vertex_t &vertices(int i) {
            return (*_vertices)[ vertex + i ];
         }

         const flat_vertex_t &vertices(int i) const {
            return (*_vertices)[ vertex + i ];
         }

         const flat_vertex_t *vertices_data() const {
            return (*_vertices).data() + vertex;
         }

         const unsigned short *indices_data() const {
            return (*_indices).data() + index;
         }

         void update_stroke_vertex( int i, const glm::vec3 &position, const color_t &fill ) {
            return update_vertex(i, position,   fill);
         }

         int add_stroke_vertex( const glm::vec3 &position, const color_t &fill ) {
            return add_vertex(position, fill);
         }

         void update_vertex( int i,
                             const glm::vec3 &position,
                             const color_t &fill) {
            vertices(i) = { position, fill,  trID };
         }

         int add_vertex( const glm::vec3 &position,
                         const color_t &fill ) {
            (*_vertices).emplace_back( position, fill, trID);
            return vertex_count++;
         }

         unsigned short indices(int i) {
            return (*_indices)[ index + i ] - vertex;
         }

         void add_index(int i) {
            (*_indices).push_back( vertex + i );
            index_count++;
         }

         void drop();

         // Print the state of this sub-batch for debugging.
         void debugPrint() const;

         // Draw just this sub-batch using the supplied transform/texture slot
         // lists. The lists must be the full accumulated set for the owning
         // batch, since the sub-batch's vertices reference slot indices
         // assigned during the group flatten. Binds the framebuffer, shader,
         // scene and owning batch, then issues a single draw call for this
         // sub-batch's VAO. Returns the number of draw calls dispatched to the
         // render thread (always 1).
         int draw( framebuffer_t &fb, const glm::mat4 &transform,
                   gl::texture_t_ptr textures,
                   scene_t scene, const shader_t &shader,
                   bool uses_textures, bool uses_circles );
      };

      void setup( const shader_t &shader );
      size_t size();
      // Mark this batch as transient (destroyed after the current frame), so
      // the next full upload can move rather than copy the source buffers.
      void set_transient(bool t) { transient_ = t; }
      bool is_transient() const { return transient_; }
      void _load();
      void load();
      void reload();
      void reload(const sub_batch_t &s);
      void bind();
      void bind(int vao);
      void draw( const std::vector<glm::mat4> &transforms);
      // Draw a single VAO's index range [index_offset, index_offset+index_count)
      // with the supplied transforms/textures. Used by the single-sub-batch
      // render path so we only draw the geometry belonging to that sub-batch.
      void drawVAO( int vao, int index_offset, int index_count, const glm::mat4 &transform);
      void clear();

      void reserve(int count, bool shared);

      // drawable_t: run the full per-batch setup/bind/load/draw sequence in the
      // same order frame_t::render used to do inline. The transform list is the
      // flat list of transforms for the legacy VAOs; shared VAOs use their own
      // slots. Textures are taken from the batch's own texture slots (shared)
      // or the flat list supplied via set_textures() (legacy).
      void render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                  const std::vector<glm::mat4> &transforms,
                  int viewport_w, int viewport_h) override;

      // drawable_t: hoistable setup for the sub-batch path. Runs the same
      // shader/scene/batch setup that frame_t::render used to hoist inline,
      // and records whether the scene has lights so draw_sub_batch() can pass
      // it to drawVAO(). The framebuffer is already bound by the caller.
      void prepare(framebuffer_t &fb, scene_t &scene, const shader_t &shader) override;

      // drawable_t: draw one VAO's index range with a single transform and
      // texture. Binds the VAO and calls drawVAO(). The flat path has no
      // textures or circles, so the texture must be blank and both flags must
      // be false.
      void draw_sub_batch(int vao, int index, int index_count,
                          const glm::mat4 &transform,
                          gl::texture_t_ptr texture,
                          bool uses_textures, bool uses_circles) override;

  };

    // Per-point data for the polyline path. Points are stored once per polyline
    // as [pad, p0, p1, ..., pn-1, pad] (front pad == p0, back pad == pn-1), and
    // the four point attributes (linePrev/lineStart/lineEnd/lineNext) read a
    // sliding 4-wide window out of this buffer. Color and weight are stored the
    // same way and read with the same sliding window, so the color/weight at a
    // join is shared by both adjacent windows (matching the miter behavior).
    //
    // Instance i corresponds to the window points[i .. i+3], i.e. the segment
    // points[i+1] -> points[i+2] with neighbors points[i] and points[i+3].
    struct polyline_point_t {
       glm::vec3 position;   // world-space point
       color_t fill;         // color at this point
       float weight;         // stroke width in pixels at this point
       int mindex;           // transform slot
       int tunit;            // texture slot (unused for now)
    };

    // Per-instance data for the standalone segment path. A standalone segment
    // has no neighbors, so it carries its two endpoints directly and the
    // segment shader expands a quad perpendicular to end - start with butt caps
    // at both ends. No miter logic, no degenerate-window handling.
    struct segment_instance_t {
       glm::vec3 start;      // segment start (world space)
       glm::vec3 end;        // segment end (world space)
       color_t fill_start;   // color at the start endpoint
       color_t fill_end;     // color at the end endpoint
       float weight_start;   // stroke width in pixels at the start endpoint
       float weight_end;     // stroke width in pixels at the end endpoint
       int mindex;           // transform slot
       int tunit;            // texture slot (unused for now)
    };

    // Per-instance data for the point path. A point is a single world-space
    // position with a color; the point shader snaps it to a pixel center and
    // expands a 1x1 pixel quad so it covers exactly one pixel.
    struct point_instance_t {
       glm::vec3 position;   // world-space point
       color_t fill;         // color of the point
       int mindex;           // transform slot
       int tunit;            // texture slot (unused for now)
    };

    // Batch of screen-space points. Owns its own VAO/VBOs and shader. Kept
    // separate from line_batch_t/polyline_batch_t so the point shader can
    // snap to pixel centers without any segment/miter logic. Each instance is
    // a single point; the vertex shader derives the unit quad from
    // gl_VertexID, snaps the projected position to the nearest pixel center
    // (pixel centers are at n + 0.5), and expands by 0.5 pixels in each
    // direction so the quad covers exactly that one pixel.
    class point_batch_t : public drawable_t {
       attribute_t PointPos;
       attribute_t PointColor;
       attribute_t PointMIndex;
       attribute_t PointTUnit;
       uniform_t PointMmatrix;
       uniform_t PointViewport;

       GLuint vao = 0;
       GLuint point_vbo = 0;

       // Per-point instances.
       std::vector<point_instance_t> point_instances;

       bool needs_upload = true;

    public:
       point_batch_t();
       ~point_batch_t();

       point_batch_t(const point_batch_t&) = delete;
       point_batch_t& operator=(const point_batch_t&) = delete;

       // Append one point at the given world-space position. mindex selects
       // the transform slot in the Mmatrix uniform array.
       void add_point(const glm::vec3 &p, const color_t &c, int mindex, int tunit = -1);

       void clear();

       // Number of points.
       size_t vertex_count() const {
          return point_instances.size();
       }

       // Bind the framebuffer, shader and scene, upload any pending instances,
       // set the transform/viewport uniforms and issue the instanced draw. All
       // work is dispatched to the render thread. viewport is the framebuffer
       // size in pixels.
       void render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                   const std::vector<glm::mat4> &transforms,
                   int viewport_w, int viewport_h) override;

       // The GLSL sources used by the point renderer. Exposed so tests can
       // build a shader_t from the exact same sources instead of keeping a
       // copy that can drift.
       static const char *vertex_shader_source();
       static const char *fragment_shader_source();
    };

    // Batch of standalone screen-space line segments. Owns its own VAO/VBOs
    // and shader. Kept separate from batch_t so the triangle path is untouched,
    // and separate from polyline_batch_t so the segment shader never has to
    // distinguish a real butt cap from a polyline boundary pad window.
    //
    // Each instance carries its endpoints directly in segment_instance_t and
    // the segment shader expands a quad perpendicular to end - start with butt
    // caps at both ends. No miter logic, no degenerate-window handling.
    class line_batch_t : public drawable_t {
       attribute_t SegStart;
       attribute_t SegEnd;
       attribute_t SegColor;
       attribute_t SegColorEnd;
       attribute_t SegWeight;
       attribute_t SegWeightEnd;
       attribute_t SegMIndex;
       attribute_t SegTUnit;
       uniform_t SegMmatrix;
       uniform_t SegViewport;

       GLuint vao = 0;
       GLuint segment_vbo = 0;

       // Per-segment instances.
       std::vector<segment_instance_t> segment_instances;

       bool needs_upload = true;

    public:
       line_batch_t();
       ~line_batch_t();

       line_batch_t(const line_batch_t&) = delete;
       line_batch_t& operator=(const line_batch_t&) = delete;

       // Append one standalone segment with a single color and width for both
       // endpoints. weight is in pixels. mindex selects the transform slot in
       // the Mmatrix uniform array. Uses the segment path (butt caps at both
       // ends).
       void add_segment(const glm::vec3 &a, const glm::vec3 &b,
                        const color_t &c, float weight, int mindex, int tunit = -1);

       // Append one standalone segment with per-endpoint color and width. The
       // color and width are interpolated along the segment, so the quad is a
       // trapezoid when the two widths differ. mindex selects the transform
       // slot in the Mmatrix uniform array. Uses the segment path (butt caps
       // at both ends).
       void add_segment(const glm::vec3 &a, const glm::vec3 &b,
                        const color_t &ca, const color_t &cb,
                        float weight_a, float weight_b,
                        int mindex, int tunit = -1);

       void clear();

       // Number of standalone segments.
       size_t vertex_count() const {
          return segment_instances.size();
       }

       // Bind the framebuffer, shader and scene, upload any pending instances,
       // set the transform/viewport uniforms and issue the instanced draw. All
       // work is dispatched to the render thread. viewport is the framebuffer
       // size in pixels.
       void render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                   const std::vector<glm::mat4> &transforms,
                   int viewport_w, int viewport_h) override;

       // The GLSL sources used by the standalone segment renderer. Exposed so
       // tests can build a shader_t from the exact same sources instead of
       // keeping a copy that can drift.
       static const char *vertex_shader_source();
       static const char *fragment_shader_source();
    };

    // Batch of connected screen-space polylines. Owns its own VAO/VBOs and
    // shader. Kept separate from line_batch_t so the polyline shader only ever
    // sees polyline windows (where the degenerate cases are unambiguous).
    //
    // Points are stored once per polyline as [pad, p0, p1, ..., pn-1, pad]
    // (front pad == p0, back pad == pn-1). Four attributes (linePrev,
    // lineStart, lineEnd, lineNext) read the same point VBO at offsets
    // 0/1/2/3 * sizeof(vec3), stride sizeof(vec3), divisor 1. Instance i reads
    // the 4-wide window points[i .. i+3]. One instance per window position,
    // including the degenerate boundary windows, which the vertex shader
    // collapses off-screen. Interior vertices get miter joins; the two ends get
    // butt caps.
    class polyline_batch_t : public drawable_t {
       attribute_t LinePrev;
       attribute_t LineStart;
       attribute_t LineEnd;
       attribute_t LineNext;
       attribute_t ColorPrev;
       attribute_t ColorStart;
       attribute_t ColorEnd;
       attribute_t ColorNext;
       attribute_t WeightPrev;
       attribute_t WeightStart;
       attribute_t WeightEnd;
       attribute_t WeightNext;
       attribute_t MIndex;
       attribute_t TUnit;
       uniform_t Mmatrix;
       uniform_t Viewport;

       GLuint vao = 0;
       GLuint point_vbo = 0;

       // Shared point buffer (with pads). Color and weight live in the same
       // buffer and are read with the same sliding 4-wide window as position.
       std::vector<polyline_point_t> points;

       bool needs_upload = true;

    public:
       polyline_batch_t();
       ~polyline_batch_t();

       polyline_batch_t(const polyline_batch_t&) = delete;
       polyline_batch_t& operator=(const polyline_batch_t&) = delete;

       // Append a connected polyline with a single color and width for every
       // point. Points are stored once with a pad at each end, and one window
       // instance is emitted per window position (including the degenerate
       // boundary windows, which the shader skips). Interior vertices get
       // miter joins; the two ends get butt caps. `points` must contain at
       // least two vertices.
       void add_polyline(const std::vector<glm::vec3> &points,
                         const color_t &c, float weight, int mindex, int tunit = -1);

       // Append a connected polyline with per-point color and width. `colors`
       // and `weights` must have the same length as `points`. The color and
       // width are interpolated along each segment, so the quad is a trapezoid
       // when adjacent widths differ. Because each point is stored once, the
       // miter at a join uses that point's single weight, so the two adjacent
       // segments meet exactly at the miter point. `points` must contain at
       // least two vertices.
       void add_polyline(const std::vector<glm::vec3> &points,
                         const std::vector<color_t> &colors,
                         const std::vector<float> &weights,
                         int mindex, int tunit = -1);

       void clear();

       // Number of polyline window instances (one per window position,
       // including the degenerate boundary windows).
       size_t vertex_count() const {
          return points.size() >= 4 ? points.size() - 3 : 0;
       }

       // Bind the framebuffer, shader and scene, upload any pending instances,
       // set the transform/viewport uniforms and issue the instanced draw. All
       // work is dispatched to the render thread. viewport is the framebuffer
       // size in pixels.
       void render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                   const std::vector<glm::mat4> &transforms,
                   int viewport_w, int viewport_h) override;

       // The GLSL sources used by the polyline renderer. Exposed so tests can
       // build a shader_t from the exact same sources instead of keeping a copy
       // that can drift.
       static const char *vertex_shader_source();
       static const char *fragment_shader_source();
    };

    class frame_t {
      // A single drawable in the frame's ordered draw list. The drawable is
      // polymorphic (batch_t, line_batch_t, polyline_batch_t, point_batch_t),
      // so the frame can hold mixed batch types in one ordered list and draw
      // them in insertion order.
      struct geometry_t {
         std::shared_ptr<drawable_t> drawable;
         std::vector<glm::mat4> transforms;
         scene_t scene;
         const shader_t &shader;
      };

      // A single sub-batch draw. Unlike geometry_t, which draws a whole batch,
      // this draws only one sub-batch's index range with a single transform
      // and texture. Accumulated here so all drawing goes through a single
      // render-thread task in render().
      struct sub_batch_geometry_t {
         std::shared_ptr<drawable_t> drawable;
         int vao;
         int index;
         int index_count;
         glm::mat4 transform;
         gl::texture_t_ptr texture;
         scene_t scene;
         const shader_t &shader;
         bool uses_textures, uses_circles;
      };

      std::vector<geometry_t> geometries;
      std::vector<sub_batch_geometry_t> sub_batch_geometries;
      color_t background_ = { 0.0F, 0.0F, 0.0F, 1.0F };
      bool c = false;

   public:
      void background(color_t b);
      // Add a drawable to the frame's ordered draw list. The drawable is drawn
      // in insertion order with the given transforms and scene. `shader` must
      // outlive the frame (it is stored by reference, matching the existing
      // behavior).
      void add(std::shared_ptr<drawable_t> d, std::vector<glm::mat4> &&transforms, scene_t sc, const shader_t &sh);
      // Accumulate a single sub-batch draw. The sub-batch's vertices reference
      // transform/texture slot indices assigned during the group flatten, so
      // the caller must supply the full accumulated transform/texture lists
      // for the owning batch.
      void add_sub_batch(batch_t_ptr b, int vao, int index, int index_count,
                         const glm::mat4 &transform, gl::texture_t_ptr texture,
                         scene_t sc, const shader_t &sh,
                         bool uses_textures, bool uses_circles);
      void add_sub_batch(flat_batch_t_ptr b, int vao, int index, int index_count,
                         const glm::mat4 &transform, gl::texture_t_ptr texture,
                         scene_t sc, const shader_t &sh,
                         bool uses_textures, bool uses_circles);
      void clear();
      // Returns the number of draw calls dispatched to the render thread.
      int render(framebuffer_t &fb);
       frame_t();
   };

} // namespace gl

template <>
struct fmt::formatter<glm::vec2> {
    // Format the MyClass object
    template <typename ParseContext>
    constexpr auto parse(ParseContext& ctx) {
        return ctx.begin();
    }

    template <typename FormatContext>
    auto format(const glm::vec2& v, FormatContext& ctx) const {
       return fmt::format_to(ctx.out(), "{:8.2f},{:8.2f}",v.x,v.y);
    }
};

template <>
struct fmt::formatter<glm::vec3> {
    // Format the MyClass object
    template <typename ParseContext>
    constexpr auto parse(ParseContext& ctx) {
        return ctx.begin();
    }

    template <typename FormatContext>
    auto format(const glm::vec3& v, FormatContext& ctx) const {
       return fmt::format_to(ctx.out(), "{:8.2f},{:8.2f},{:8.2f}",v.x,v.y,v.z);
    }
};

template <>
struct fmt::formatter<glm::vec4> {
    // Format the MyClass object
    template <typename ParseContext>
    constexpr auto parse(ParseContext& ctx) {
        return ctx.begin();
    }

    template <typename FormatContext>
    auto format(const glm::vec4& v, FormatContext& ctx) const {
       return fmt::format_to(ctx.out(), "{:8.2f},{:8.2f},{:8.2f},{:8.2f}",v.x,v.y,v.z,v.w);
    }
};

template <>
struct fmt::formatter<glm::mat4> {
    // Format the glm::mat4 object
    template <typename ParseContext>
    constexpr auto parse(ParseContext& ctx) {
        return ctx.begin();
    }

    template <typename FormatContext>
    auto format(const glm::mat4& m, FormatContext& ctx) const {
        return fmt::format_to(ctx.out(),
            "[\n"
            "  {:8.2f}, {:8.2f}, {:8.2f}, {:8.2f}\n"
            "  {:8.2f}, {:8.2f}, {:8.2f}, {:8.2f}\n"
            "  {:8.2f}, {:8.2f}, {:8.2f}, {:8.2f}\n"
            "  {:8.2f}, {:8.2f}, {:8.2f}, {:8.2f}\n"
            "]",
            m[0][0], m[0][1], m[0][2], m[0][3],
            m[1][0], m[1][1], m[1][2], m[1][3],
            m[2][0], m[2][1], m[2][2], m[2][3],
            m[3][0], m[3][1], m[3][2], m[3][3]);
    }
};

template <>
struct fmt::formatter<gl::vertex_t> {
   template <typename ParseContext>
   constexpr auto parse(ParseContext& ctx) {
      return ctx.begin();
   }

   template <typename FormatContext>
   auto format(const gl::vertex_t& v, FormatContext& ctx) const {
      return fmt::format_to(ctx.out(), "P{} N{} M{} Tu{} Tc{} C{} A{} S{} E{} Shine{}",
                            v.position,
                            v.normal,
                            v.mindex,
                            v.tunit,
                            v.coord,
                            v.fill,
                            v.ambient,
                            v.specular,
                            v.emissive,
                            v.shininess);
   }
};


#endif
