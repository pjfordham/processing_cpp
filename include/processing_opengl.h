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
   class framebuffer_t;
   class batch_t;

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

   struct range_t {
      int vao, start, size;
   };


   class batch_t : public std::enable_shared_from_this<batch_t> {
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

  };

   // A single vertex of a screen-space expanded polyline. Each polyline point
   // is submitted as two vertices (one per side of the line). The vertex
   // shader projects the point and its two neighbours, computes the miter
   // direction from the two adjacent segment normals, and offsets the vertex
   // by (weight/2 + 1) pixels along that miter. This is the same technique
   // Java Processing uses: a continuous triangle strip where each interior
   // vertex is offset along the miter, so joins fall out naturally with no
   // separate join geometry. The fragment shader fades the alpha across the
   // 1px anti-aliasing margin. Butt caps only.
   struct line_vertex_t {
      glm::vec3 position;   // this polyline point
      glm::vec3 prev;       // previous point (== position at the start)
      glm::vec3 next;       // next point (== position at the end)
      color_t fill;
      float weight;         // stroke width in pixels
      int mindex;           // transform slot
      int tunit;            // texture slot (unused for now)
      float side;           // -1 or +1, which side of the centerline
   };

   // Batch of screen-space lines. Owns its own VAO/VBO and shader. Kept
   // separate from batch_t so the triangle path is untouched.
   class line_batch_t {
      attribute_t Position;
      attribute_t Prev;
      attribute_t Next;
      attribute_t Color;
      attribute_t Weight;
      attribute_t MIndex;
      attribute_t TUnit;
      attribute_t Side;
      uniform_t Mmatrix;
      uniform_t Viewport;
      GLuint vao = 0;
      GLuint vbo = 0;
      std::vector<line_vertex_t> vertices;
      // One entry per polyline: the [start, start+count) range of vertices that
      // form a single triangle strip. Each polyline is drawn separately so
      // independent segments/polylines are not stitched together.
      struct strip_range_t { int start; int count; };
      std::vector<strip_range_t> strips;
      bool needs_upload = true;

   public:
      line_batch_t();
      ~line_batch_t();

      line_batch_t(const line_batch_t&) = delete;
      line_batch_t& operator=(const line_batch_t&) = delete;

      // Append one segment. weight is in pixels. mindex selects the transform
      // slot in the Mmatrix uniform array.
      void add_segment(const glm::vec3 &a, const glm::vec3 &b,
                       const color_t &c, float weight, int mindex, int tunit = -1);

      // Append a connected polyline as a triangle strip. Each point becomes two
      // vertices (one per side); interior vertices are offset along the miter
      // so joins are seamless. `points` must contain at least two vertices.
      void add_polyline(const std::vector<glm::vec3> &points,
                        const color_t &c, float weight, int mindex, int tunit = -1);

      void clear();

      size_t vertex_count() const { return vertices.size(); }

      // Bind the framebuffer, shader and scene, upload any pending vertices,
      // set the transform/viewport uniforms and issue the draw. All work is
      // dispatched to the render thread. viewport is the framebuffer size in
      // pixels.
      void render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                  const std::vector<glm::mat4> &transforms,
                  int viewport_w, int viewport_h);
   };

   class frame_t {
      struct geometry_t {
         batch_t_ptr batch;
         std::vector<glm::mat4> transforms;
         std::vector<gl::texture_t_ptr> textures;
         scene_t scene;
         const shader_t &shader;
         bool uses_textures, uses_circles;
      };

      // A single sub-batch draw. Unlike geometry_t, which draws a whole batch,
      // this draws only one sub-batch's index range with a single transform
      // and texture. Accumulated here so all drawing goes through a single
      // render-thread task in render().
      struct sub_batch_geometry_t {
         batch_t_ptr batch;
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
      void add(batch_t_ptr b, std::vector<glm::mat4> &&transforms, std::vector<gl::texture_t_ptr> &&textures, scene_t sc, const shader_t &sh, bool uses_textures, bool uses_circles);
      // Accumulate a single sub-batch draw. The sub-batch's vertices reference
      // transform/texture slot indices assigned during the group flatten, so
      // the caller must supply the full accumulated transform/texture lists
      // for the owning batch.
      void add_sub_batch(batch_t_ptr b, int vao, int index, int index_count,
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
