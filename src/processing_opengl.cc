#include <utility>
#include <ranges>
#include <concepts>
#include <algorithm>
#include <cstddef>
#include <cctype>
#include <cstdlib>
#include <string>

#include "glad/glad.h"
#include <GLFW/glfw3.h>

#include "processing_opengl.h"
#include "processing_opengl_framebuffer.h"
#include "processing_debug.h"
#include "processing_task_queue.h"

#include <glm/gtc/type_ptr.hpp>

#undef DEBUG_METHOD
#undef DEBUG_METHOD_MESSAGE
#define DEBUG_METHOD() do {} while (false)
#define DEBUG_METHOD_MESSAGE(x) do {} while (false)

progschj::ThreadPool renderThread(1);

static bool enable_debug = false;

static std::thread::id render_thread_id() {
   static const std::thread::id id =
      renderThread.enqueue([] { return std::this_thread::get_id(); }).get();
   return id;
}

static bool on_render_thread() {
   return std::this_thread::get_id() == render_thread_id();
}

// A set of GL object ids (one VAO + two buffers) that can be reused.
struct gl_object_set_t {
   GLuint vao = 0;
   GLuint indexId = 0;
   GLuint vertexId = 0;
};

// Per-surface pools of GL object sets returned by drop() and reused by init().
// This avoids the churn of creating and destroying GL objects every frame: a
// VAO_t that goes away hands its ids back here, and the next VAO_t that is
// created takes them instead of calling glGen*. Only touched on the render
// thread.
//
// The pool is keyed by the current GL context (surface). The GL context is
// shared between surfaces, so pooling across surfaces would let a VAO/VBO set
// released by one surface be reused by another surface's batch, aliasing the
// two surfaces' GL objects and corrupting rendering. Keeping a separate pool
// per surface means a released set is only ever reused by the same surface.
static std::unordered_map<const void *, std::vector<gl_object_set_t>> gl_object_pools;

// The GL context (surface) that is currently current on the render thread.
// Set by PSurface::makeContextCurrent() before any GL work for that surface is
// enqueued. Only touched on the render thread.
static const void *current_context = nullptr;

// Take a set of GL object ids from the current surface's pool, or generate a
// fresh one if the pool is empty. Must be called on the render thread.
static gl_object_set_t acquire_gl_objects() {
   auto &pool = gl_object_pools[current_context];
   if (!pool.empty()) {
      gl_object_set_t s = pool.back();
      pool.pop_back();
      return s;
   }
   gl_object_set_t s;
   glGenVertexArrays(1, &s.vao);
   glGenBuffers(1, &s.indexId);
   glGenBuffers(1, &s.vertexId);
   return s;
}

// Return a set of GL object ids to the current surface's pool for reuse. Must
// be called on the render thread.
static void release_gl_objects(const gl_object_set_t &s) {
   if (s.vao != 0 || s.indexId != 0 || s.vertexId != 0) {
      gl_object_pools[current_context].push_back(s);
   }
}

namespace gl {

   void set_current_context_id(const void *id) {
      current_context = id;
   }

   const void *current_context_id() {
      return current_context;
   }

   // Override for gpu_signature(), set via env var or CLI flag. Empty means
   // "detect from GL".
   static std::string gpu_signature_override;

   void set_gpu_signature_override(const std::string &sig) {
      gpu_signature_override = sig;
   }

   // Turn an arbitrary GL string into something safe to use as a directory
   // name: keep alphanumerics, collapse everything else to '_', trim leading
   // and trailing '_', and cap the length so paths stay reasonable.
   static std::string sanitize_signature(const std::string &s) {
      std::string out;
      out.reserve(s.size());
      bool last_underscore = false;
      for (unsigned char c : s) {
         if (std::isalnum(c)) {
            out.push_back(static_cast<char>(c));
            last_underscore = false;
         } else if (!last_underscore && !out.empty()) {
            out.push_back('_');
            last_underscore = true;
         }
      }
      while (!out.empty() && out.back() == '_') {
         out.pop_back();
      }
      constexpr std::size_t max_len = 64;
      if (out.size() > max_len) {
         out.resize(max_len);
         while (!out.empty() && out.back() == '_') {
            out.pop_back();
         }
      }
      return out;
   }

   std::string gpu_signature() {
      // Explicit override wins (env var or CLI flag).
      if (!gpu_signature_override.empty()) {
         return gpu_signature_override;
      }
      if (const char *env = std::getenv("PROCESSING_GPU_SIGNATURE")) {
         if (*env) {
            gpu_signature_override = env;
            return gpu_signature_override;
         }
      }

      // Cache the detected signature. GL queries must run on the render
      // thread, so if we're not on it, dispatch and wait.
      static std::string cached;
      static bool have_cached = false;
      if (have_cached) {
         return cached;
      }

      auto detect = []() -> std::string {
         const char *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
         const char *vendor   = reinterpret_cast<const char *>(glGetString(GL_VENDOR));
         const char *version  = reinterpret_cast<const char *>(glGetString(GL_VERSION));
         std::string raw;
         if (renderer) raw += renderer;
         if (vendor)   { if (!raw.empty()) raw += ' '; raw += vendor; }
         if (version)  { if (!raw.empty()) raw += ' '; raw += version; }
         if (raw.empty()) raw = "unknown";
         return sanitize_signature(raw);
      };

      if (on_render_thread()) {
         cached = detect();
      } else {
         cached = renderThread.enqueue(detect).get();
      }
      have_cached = true;
      return cached;
   }

   class VAO_t {
   public:
      class GL {
         GLuint vao = 0;
         GLuint indexId = 0;
         GLuint vertexId = 0;
         bool attributes_bound = false;
         // CPU-side staging buffers. Every CPU->GPU upload first copies the
         // source data into one of these, so the GL call never reads the
         // caller's (possibly concurrently-mutated) vector directly.
         std::vector<vertex_t> vertex_staging;
         std::vector<unsigned short> index_staging;

      public:
         friend struct fmt::formatter<VAO_t::GL>;

         void init() {
            DEBUG_METHOD();
            attributes_bound = false;
            // Reuse a pooled set of GL objects if one is available, otherwise
            // generate fresh ones.
            gl_object_set_t s = acquire_gl_objects();
            vao = s.vao;
            indexId = s.indexId;
            vertexId = s.vertexId;
         }

         void bind_vao() const {
            DEBUG_METHOD();
            glBindVertexArray(vao);
         }

         void bind_buffers() const {
            DEBUG_METHOD();
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexId);
            glBindBuffer(GL_ARRAY_BUFFER, vertexId);
         }

         void bind_attributes( attribute_t Position, attribute_t Normal, attribute_t Color,
               attribute_t Coord,  attribute_t TUnit, attribute_t MIndex,
               attribute_t Ambient,  attribute_t Specular, attribute_t Emissive, attribute_t Shininess) {
            DEBUG_METHOD();
            if (!attributes_bound) {
               bind_vao();
               bind_buffers();
               Position.bind_vec3( sizeof(vertex_t), (void*)offsetof(vertex_t,position) );
               Normal.bind_vec3( sizeof(vertex_t),  (void*)offsetof(vertex_t,normal));
               Coord.bind_vec2( sizeof(vertex_t), (void*)offsetof(vertex_t,coord));
               Color.bind_vec4( sizeof(vertex_t), (void*)offsetof(vertex_t,fill));
               TUnit.bind_int( sizeof(vertex_t), (void*)offsetof(vertex_t,tunit));
               MIndex.bind_int( sizeof(vertex_t), (void*)offsetof(vertex_t,mindex));
               Ambient.bind_vec3( sizeof(vertex_t), (void*)offsetof(vertex_t,ambient) );
               Specular.bind_vec3( sizeof(vertex_t), (void*)offsetof(vertex_t,specular) );
               Emissive.bind_vec3( sizeof(vertex_t), (void*)offsetof(vertex_t, emissive) );
               Shininess.bind_float(sizeof(vertex_t), (void *)offsetof(vertex_t, shininess));
               attributes_bound = true;
               glBindVertexArray(0);
            }
         }


         void load_vertex_range(const std::vector<vertex_t> &vertices, int start, int size) {
            DEBUG_METHOD();
            // Copy the slice into the CPU staging buffer before uploading.
            vertex_staging.assign(vertices.begin() + start, vertices.begin() + start + size);
            bind_buffers();
            glBufferSubData(
               GL_ARRAY_BUFFER,
               start * sizeof(vertex_t),
               size  * sizeof(vertex_t),
               vertex_staging.data()
               );
         }

         void load_index_range(const std::vector<unsigned short> &indices, int start, int size) {
            DEBUG_METHOD();
            // Copy the slice into the CPU staging buffer before uploading.
            index_staging.assign(indices.begin() + start, indices.begin() + start + size);
            bind_buffers();
            glBufferSubData(
               GL_ELEMENT_ARRAY_BUFFER,
               start * sizeof(unsigned short),
               size  * sizeof(unsigned short),
               index_staging.data()
               );
         }

         // Upload the full vertex/index buffers. When direct is true the
         // caller guarantees the source vectors will not be mutated
         // concurrently (transient batch, already handed to the render
         // thread), so we upload straight from them and skip the staging copy.
         // Otherwise we copy into the member staging buffers first to decouple
         // the upload from the caller's (possibly concurrently-mutated)
         // vectors.
         void load(const std::vector<vertex_t> &vertices, const std::vector<unsigned short> &indices,
                   bool direct) {
            DEBUG_METHOD();
            const vertex_t *vdata;
            const unsigned short *idata;
            if (direct) {
               vdata = vertices.data();
               idata = indices.data();
            } else {
               vertex_staging.assign(vertices.begin(), vertices.end());
               index_staging.assign(indices.begin(), indices.end());
               vdata = vertex_staging.data();
               idata = index_staging.data();
            }
            glBindBuffer(GL_ARRAY_BUFFER, vertexId);
            glBufferData(GL_ARRAY_BUFFER, vertices.size() * sizeof(vertex_t),
                         vdata, GL_STREAM_DRAW);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexId);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size() * sizeof(unsigned short),
                         idata, GL_STREAM_DRAW);
         }

         void draw_range( int offset, int count ) const {
            DEBUG_METHOD();
            if (count <= 0) {
               return;
            }
            glBindVertexArray(vao);
            glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT,
                           reinterpret_cast<const void*>(static_cast<std::size_t>(offset) * sizeof(unsigned short)));
            glBindVertexArray(0);
         }

         void drop() {
            DEBUG_METHOD();
            // Hand the ids back to the pool for reuse instead of deleting
            // them. The next VAO_t::init() will pick them up.
            release_gl_objects(gl_object_set_t{ vao, indexId, vertexId });
            vao = 0;
            indexId = 0;
            vertexId = 0;
         }
      };

      batch_t *owner = nullptr;
   public:
      friend struct fmt::formatter<VAO_t>;

      GL gl;
      // Which bookkeeping path this VAO belongs to. Set once when the VAO is
      // created by reserve(); never changes afterwards. A VAO is either fully
      // legacy (counter-based, one shape per batch) or fully shared
      // (slot-based, many shapes merged into one batch) — never both.
      bool shared = false;
      std::vector<vertex_t> vertices;
      std::vector<unsigned short> indices;
      std::vector<glm::mat4> transform_slots;
      std::vector<gl::texture_t_ptr> texture_slots;
      int textures = 0;
      int transforms = 0;

      // Only the most recently added transform/texture is deduplicated. This
      // covers the common case of many shapes sharing the last transform or
      // texture without paying for a hash lookup on every add.
      int add_transform(const glm::mat4 &m) {
         if (!transform_slots.empty() && m == transform_slots.back()) {
            return static_cast<int>(transform_slots.size()) - 1;
         }
         int idx = static_cast<int>(transform_slots.size());
         transform_slots.push_back(m);
         transforms = static_cast<int>(transform_slots.size());
         return idx;
      }

      int add_texture(const gl::texture_t_ptr &t) {
         if (!texture_slots.empty() && t == texture_slots.back()) {
            return static_cast<int>(texture_slots.size()) - 1;
         }
         int idx = static_cast<int>(texture_slots.size());
         texture_slots.push_back(t);
         textures = static_cast<int>(texture_slots.size());
         return idx;
      }

      VAO_t(batch_t *_owner, bool _shared) noexcept;

      VAO_t(const VAO_t& x) noexcept = delete;

      VAO_t(VAO_t&& x) noexcept = delete;

      VAO_t& operator=(const VAO_t&) noexcept = delete;

      VAO_t& operator=(VAO_t&& other) noexcept = delete;

       void debugPrint() const;
      ~VAO_t();
   };

   static std::vector<range_t> sort_and_merge(std::vector<range_t> ranges) {
      if (ranges.empty())
         return {};

      std::sort(ranges.begin(), ranges.end(),
                [](const range_t& a, const range_t& b) {
                   return a.vao < b.vao ||
                      (a.vao == b.vao && a.start < b.start);
                });

      std::vector<range_t> out;
      out.reserve(ranges.size());

      range_t cur = ranges[0];

      for (size_t i = 1; i < ranges.size(); ++i) {
         const auto& r = ranges[i];

         if (r.vao != cur.vao) {
            out.push_back(cur);
            cur = r;
            continue;
         }

         int cur_end = cur.start + cur.size;  // exclusive
         int r_end   = r.start + r.size;      // exclusive

         if (r.start <= cur_end) {
            // overlap or touching
            int new_end = std::max(cur_end, r_end);
            cur.size = new_end - cur.start;
         } else {
            // gap -> finalize
            out.push_back(cur);
            cur = r;
         }
      }

      out.push_back(cur);

      return out;
   }


   int scene_t::blendMode(int b ) {
      return std::exchange(currentBlendMode,b);
   }

   void scene_t::hint(int type) {
      switch(type) {
      case DISABLE_DEPTH_TEST:
         depth_test = false;
         break;
      case ENABLE_DEPTH_TEST:
         depth_test = true;
         break;
      case DISABLE_DEPTH_MASK:
         depth_mask = false;
         break;
      case ENABLE_DEPTH_MASK:
         depth_mask = true;
         break;
      default:
         break;
      }
   }

   scene_t::scene_t() = default;

   void scene_t::setup( const shader_t &shader) {
      LightCount = shader.get_uniform("lightCount");
      LightPosition = shader.get_uniform("lightPosition");
      LightNormal = shader.get_uniform("lightNormal");
      LightAmbient = shader.get_uniform("lightAmbient");
      LightDiffuse = shader.get_uniform("lightDiffuse");
      LightSpecular = shader.get_uniform("lightSpecular");
      LightFalloff = shader.get_uniform("lightFalloff");
      LightSpot = shader.get_uniform("lightSpot");
      PVmatrix = shader.get_uniform("PVmatrix");
      Eye = shader.get_uniform("eye");
   }

   float scene_t::screenX(float x, float y, float z) const {
      glm::vec4 in = { x, y, z, 1 };
      return (projection_matrix * (view_matrix * in)).x;
   }

   float scene_t::screenY(float x, float y, float z) const {
      glm::vec4 in = { x, y, z, 1 };
      return (projection_matrix * (view_matrix * in)).y;
   }

   void scene_t::set() {
      PVmatrix.set( projection_matrix * view_matrix  );
      Eye.set( glm::vec3(glm::inverse(view_matrix)[3]));
      if ( lights.size() == 0 ) {
         // setup flat light
         LightCount.set( 1 );
         LightPosition.set( glm::vec4{ 0,0,0,0} );
         LightNormal.set( glm::vec3{ 0,0,0} );
         LightAmbient.set( glm::vec3{ 1,1,1} );
         LightDiffuse.set( glm::vec3{0,0,0} );
         LightSpecular.set( glm::vec3{0,0,0} );
         LightFalloff.set( glm::vec3{1,0,0} );
         LightSpot.set( glm::vec2{0,0} );
      } else {
         LightCount.set( (int) lights.size()  );
         std::vector<glm::vec4> position;
         std::vector<glm::vec3> normal, ambient, diffuse, specular, falloff;
         std::vector<glm::vec2> spot;
         for (const auto &light : lights){
            position.push_back( light.position );
            normal.push_back( light.normal );
            ambient.push_back( light.ambient );
            diffuse.push_back( light.diffuse );
            specular.push_back( light.specular );
            falloff.push_back( light.falloff );
            spot.push_back( light.spot );
         }
         LightPosition.set( position );
         LightNormal.set( normal );
         LightAmbient.set( ambient );
         LightDiffuse.set( diffuse );
         LightSpecular.set( specular );
         LightFalloff.set( falloff );
         LightSpot.set( spot );
      }

      glEnable(GL_BLEND);
      switch (currentBlendMode) {
      case BLEND:
         glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
         glBlendEquation(GL_FUNC_ADD);
         break;
      case ADD:
         glBlendFunc(GL_SRC_ALPHA, GL_ONE);
         glBlendEquation(GL_FUNC_ADD);
         break;
      case SUBTRACT:
         glBlendFunc(GL_SRC_ALPHA, GL_ONE);
         glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
         break;
      case DARKEST:
         glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
         glBlendEquation(GL_MIN);
         break;
      case LIGHTEST:
         glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
         glBlendEquation(GL_MAX);
         break;
      case DIFFERENCE:
         // Not supported
         glDisable(GL_BLEND);
         break;
      case EXCLUSION:
         glBlendFunc(GL_ONE_MINUS_DST_COLOR, GL_ONE_MINUS_SRC_COLOR);
         glBlendEquation(GL_FUNC_ADD);
         break;
      case MULTIPLY:
         glBlendFunc(GL_DST_COLOR, GL_ZERO);
         glBlendEquation(GL_FUNC_ADD);
         break;
      case SCREEN:
         glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_COLOR);
         glBlendEquation(GL_FUNC_ADD);
         break;
      case REPLACE:
         glDisable(GL_BLEND);
         break;
      default:
         abort();
      }

      glDepthFunc(GL_LEQUAL);
      if (depth_test) {
         glEnable(GL_DEPTH_TEST);
      } else {
         glDisable(GL_DEPTH_TEST);
      }
      if (depth_mask) {
         glDepthMask(GL_TRUE);
      } else {
         glDepthMask(GL_FALSE);
      }
   }

   void scene_t::setProjectionMatrix( const glm::mat4 &PV ) {
      projection_matrix = PV;
   }

   void scene_t::setViewMatrix( const glm::mat4 &PV ) {
      glm::mat4 flipY = {
         { 1.0f,  0.0f, 0.0f, 0.0f },
         { 0.0f, -1.0f, 0.0f, 0.0f },
         { 0.0f,  0.0f, 1.0f, 0.0f } ,
         { 0.0f,  0.0f, 0.0f, 1.0f } };
      view_matrix = flipY * PV ;
   }

   void scene_t::pushAmbientLight( glm::vec3 color ) {
      lights.emplace_back( light_t{{0.0f,0.0f,0.0f,0.0f}, {0.0f,0.0f,0.0f}, color, {0.0f,0.0f,0.0f}, {0.0f,0.0f,0.0f}, {1.0f,0.0f,0.0f}, {0.0f,0.0f}} );
   }

   void scene_t::pushDirectionalLight( glm::vec3 color, glm::vec3 vector, glm::vec3 specular ) {
      lights.emplace_back( light_t{{0.0f,0.0f,0.0f,0.0f}, vector, {0,0,0}, color, specular, {1.0f,0.0f,0.0f}, {0.0f,0.0f}} );
   }

   void scene_t::pushPointLight( glm::vec3 color, glm::vec4 position, glm::vec3 specular, glm::vec3 falloff) {
      lights.emplace_back( light_t{position, {0.0f,0.0f,0.0f}, {0.0f,0.0f,0.0f}, color, specular, falloff, {0.0f,0.0f}} );
   }

   void scene_t::pushSpotLight(  glm::vec3 color, glm::vec4 position, glm::vec3 direction,  glm::vec3 specular, glm::vec3 falloff, glm::vec2 spot) {
      lights.emplace_back( light_t{position, direction, {0.0f,0.0f,0.0f}, color, specular, falloff, spot });
   }

   void scene_t::clearLights() {
      lights.clear();
   }

   void scene_t::flatLight() {
      clearLights();
      pushAmbientLight(glm::vec3{1.0f,1.0f,1.0f});
   }

   bool scene_t::anyLights() const {
      // This might be wrong for flatLight?
      return lights.size() != 0;
   }

   frame_t::frame_t() {
      render_thread_id();
   }

   void frame_t::background(color_t b) {
      c = true;
      background_ = b;
   }

   void frame_t::add(batch_t_ptr b, std::vector<glm::mat4> &&transforms, std::vector<gl::texture_t_ptr> &&textures, scene_t sc, const shader_t &sh, bool uses_textures, bool uses_circles) {
      geometries.emplace_back(b, std::move(transforms), std::move(textures), sc, sh, uses_textures, uses_circles);
   }

   void frame_t::add_sub_batch(batch_t_ptr b, int vao, int index, int index_count,
                               const glm::mat4 &transform, gl::texture_t_ptr texture,
                               scene_t sc, const shader_t &sh,
                               bool uses_textures, bool uses_circles) {
      sub_batch_geometries.emplace_back(
         sub_batch_geometry_t{ b, vao, index, index_count, transform,
                               std::move(texture), sc, sh,
                               uses_textures, uses_circles });
   }

   void frame_t::clear() {
      c = false;
      geometries.clear();
      sub_batch_geometries.clear();
   }

   int frame_t::render(framebuffer_t &fb) {

      // Stop the main thread getting multiple frames ahead of the render thread.
      renderThread.wait_until_nothing_in_flight();

      // Consider moving this into the enqueue below.
      for (auto &g : geometries) {
         g.batch->reload();
      }

      renderThread.enqueue( [c=c,&fb, background_=background_,
                             geo=geometries, sub_geo=sub_batch_geometries]() mutable {
         fb.bind();
         if (c) {
            fb.clear(background_.r, background_.g, background_.b, background_.a);
         }
         for (auto &g : geo) {
            // Add flat shader optimization
            g.shader.bind();

            uniform_t uSampler = g.shader.get_uniform("texture");
            uSampler.set( std::vector<int>{0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15} );

            g.scene.setup( g.shader );
            g.batch->setup( g.shader );

            g.shader.set_uniforms();
            g.scene.set();
            g.batch->bind();
            g.batch->_load();
            g.batch->draw( g.transforms, g.textures, g.uses_textures, g.uses_circles, g.scene.anyLights() );
            // Do NOT clear the batch here. A batch may be a PShape's cached
            // batch, which the shape reuses across frames; clearing it would
            // destroy the VAOs and leave the shape's sub-batches dangling.
            // Transient batches are released when `geo` goes out of scope,
            // and their VAO_t destructors enqueue the GL cleanup.
         }
         // Hoist the per-(shader, scene, batch) setup out of the per-sub-batch
         // loop. Consecutive sub-batches that share the same shader and owning
         // batch need the setup done only once; the per-draw work is then just
         // the uniform upload and the draw call itself.
         //
         // The scene is stored by value in each sub_batch_geometry_t, so we
         // can't compare scene addresses across entries. Instead we re-run the
         // scene setup whenever the shader or batch changes, which covers every
         // case where the scene could differ (the caller passes the same scene
         // object for all sub-batches of a given PGraphicsImpl).
         const shader_t *last_shader = nullptr;
         batch_t *last_batch = nullptr;
         for (auto &g : sub_geo) {
            if (&g.shader != last_shader || g.batch.get() != last_batch) {
               g.shader.bind();
               g.shader.set_uniforms();

               g.scene.setup( g.shader );
               g.scene.set();

               g.batch->setup( g.shader );

               last_shader = &g.shader;
               last_batch = g.batch.get();
            }
            // Bind only the VAO this sub-batch belongs to.
            g.batch->bind( g.vao );

            // Draw only this sub-batch's index range, with the full
            // accumulated transform/texture slot lists so the shader's
            // mindex/tunit lookups stay in range.
            g.batch->drawVAO( g.vao, g.index, g.index_count, g.transform,
                              g.texture, g.uses_textures, g.uses_circles,
                              g.scene.anyLights() );
         }
      });

      int draw_calls = 0;
      for (const auto &g : geometries) {
         draw_calls += static_cast<int>(g.batch->size());
      }
      draw_calls += static_cast<int>(sub_batch_geometries.size());

      geometries.clear();
      sub_batch_geometries.clear();
      c = false;
      return draw_calls;
   }

   batch_t::batch_t() noexcept = default;

   batch_t::~batch_t() {
   }


   void batch_t::setup( const shader_t &shader ) {
      Position = shader.get_attribute("position");
      Normal = shader.get_attribute("normal");
      Color = shader.get_attribute("color");
      Coord = shader.get_attribute("texCoord");
      TUnit = shader.get_attribute("tunit");
      MIndex = shader.get_attribute("mindex");
      Mmatrix = shader.get_uniform("Mmatrix");
      Nmatrix  = shader.get_uniform("Nmatrix");
      TexOffset = shader.get_uniform("texOffset");
      Ambient = shader.get_attribute("ambient");
      Specular = shader.get_attribute("specular");
      Emissive = shader.get_attribute("emissive");
      Shininess = shader.get_attribute("shininess");
   }

   void batch_t::reload() {
      // If we have items in list to reupload, reupload them now.
      if (!vertices_to_reload.empty()) {
         auto merged = sort_and_merge(std::move(vertices_to_reload));
         vertices_to_reload.clear();
         renderThread.enqueue( [ merged = std::move(merged),
                                 batch = shared_from_this() ]
            {
               for (const auto& r : merged) {
                  // Bind correct VAO
                  auto &it = batch->vaos[r.vao];
                  it->gl.load_vertex_range(it->vertices, r.start, r.size);
               }
            });
      }
   }

   void batch_t::reserve( int count, bool circle, bool shared ) {
      const int MaxTextureImageUnits = 15; // keep one spare
      const int MaxTransformsPerBatch = 16;

      // A VAO must never mix paths, so a new VAO is only created when the
      // current one is full *for the path we're on*. The two paths track
      // their occupancy in different places:
      //   legacy: transforms / textures counters
      //   shared: transform_slots / texture_slots vectors
      bool full = false;
      if ( vaos.size() != 0 ) {
         const VAO_t &v = *vaos.back();
         if (v.vertices.size() + count > 65536) {
            full = true;
         } else if (shared) {
            if (v.transform_slots.size() >= MaxTransformsPerBatch) full = true;
            if (!circle && v.texture_slots.size() >= MaxTextureImageUnits) full = true;
         } else {
            if (v.transforms >= MaxTransformsPerBatch) full = true;
            if (!circle && v.textures >= MaxTextureImageUnits) full = true;
         }
      }

      if ( vaos.size() == 0 || vaos.back()->shared != shared || full ) {
         vaos.emplace_back(std::make_unique<VAO_t>(this, shared));
      }
   }

   batch_t::checkpoint_t batch_t::checkpoint() const {
      checkpoint_t cp;
      cp.vao_count = vaos.size();
      cp.vaos.reserve(vaos.size());
      for (const auto &v : vaos) {
         cp.vaos.push_back({
            static_cast<int>(v->vertices.size()),
            static_cast<int>(v->indices.size()),
            static_cast<int>(v->transform_slots.size()),
            static_cast<int>(v->texture_slots.size()),
            v->transforms,
            v->textures,
         });
      }
      return cp;
   }

   void batch_t::rollback(const checkpoint_t &token) {
      // Pop any VAOs created after the checkpoint. Their GL objects are
      // released by the VAO_t destructor.
      while (vaos.size() > token.vao_count) {
         vaos.pop_back();
      }
      // Truncate each surviving VAO back to its recorded sizes and restore the
      // slot counts. The slot lists are truncated too so the next add_transform
      // / add_texture reuses the freed slots.
      for (std::size_t i = 0; i < vaos.size() && i < token.vaos.size(); ++i) {
         auto &v = *vaos[i];
         const auto &s = token.vaos[i];
         v.vertices.resize(s.vertices);
         v.indices.resize(s.indices);
         v.transform_slots.resize(s.transform_slots);
         v.texture_slots.resize(s.texture_slots);
         v.transforms = s.transforms;
         v.textures = s.textures;
      }
      // The truncated geometry must be re-uploaded on the next load.
      needs_full_upload_ = true;
   }

   void batch_t::sub_batch_t::drop() {
      (*_indices).erase( (*_indices).end() - index_count, (*_indices).end());
      (*_vertices).erase( (*_vertices).end() - vertex_count, (*_vertices).end());
      // Use the VAO this sub-batch was created in, not vaos.back(), which may
      // have changed if reserve() pushed a new VAO in the meantime.
      auto &cvao = *batch->vaos[vao];
      if (!shared_) {
         // Legacy path: counters must stay in sync with the flat
         // transforms/textures vectors populated by
         // accumulateTransformsAndTextures, so undo the increments.
         if (txID != -1) cvao.textures--;
         cvao.transforms--;
      }
      // Shared path: slots are owned by the VAO's slot lists and may be shared
      // with other sub-batches, so we must not remove them here.
      index_count = 0;
      vertex_count = 0;
      reservation = 0; // Supresss warning message about wrong reservation.
   }

   batch_t::sub_batch_t::sub_batch_t(batch_t_ptr batch_, int reservation_, bool circle,
                                     const glm::mat4 &transform, const texture_t_ptr &texture)
      : batch(batch_), reservation( reservation_ ), vertex_count(0), index_count(0),
        shared_(true) {

      batch->reserve(reservation, circle, true);

      if (circle) {
         txID = -1;
      } else {
         txID = batch->vaos.back()->add_texture(texture);
      }

      trID = batch->vaos.back()->add_transform(transform);
      vao = (int)batch->vaos.size() - 1;

      auto &cvao = *batch->vaos.back();
      vertex = (int)cvao.vertices.size();
      index = (int)cvao.indices.size();
      _vertices = &(cvao.vertices);
      _indices = &(cvao.indices);
   }

   batch_t::sub_batch_t::sub_batch_t(batch_t_ptr batch_, int reservation_, bool circle)
      : batch(batch_), reservation( reservation_ ), vertex_count(0), index_count(0),
        shared_(false) {

      // handle circle
      batch->reserve(reservation, circle, false);

      if (circle) {
         txID = -1;
      } else {
         batch->vaos.back()->textures++;
         txID = batch->vaos.back()->textures - 1;
      }

      batch->vaos.back()->transforms++;
      trID = batch->vaos.back()->transforms - 1;
      vao = (int)batch->vaos.size() - 1;

      auto &cvao = *batch->vaos.back();
      vertex = (int)cvao.vertices.size();
      index = (int)cvao.indices.size();
      _vertices = &(cvao.vertices);
      _indices = &(cvao.indices);

   }

   void batch_t::sub_batch_t::upload() const {
      renderThread.enqueue( [self = *this, batch = batch ] {
         auto &it = batch->vaos[ self.vao ];
         it->gl.load_vertex_range(it->vertices, self.vertex, self.getVertexCount());
         it->gl.load_index_range(it->indices, self.index, self.getIndexCount());
      } );
   }

   void batch_t::sub_batch_t::debugPrint() const {
       fmt::print(stderr,"sub_batch_t: vao={} vertex={} index={} vertex_count={} index_count={} "
                 "trID={} txID={} reservation={} shared={}\n",
                 vao, vertex, index, vertex_count, index_count,
                 trID, txID, reservation, shared_);
   }

   void VAO_t::debugPrint() const {
      fmt::print("Vertices: {}\n", vertices.size() );
      for ( int i = 0; i < vertices.size(); ++i ) {
         fmt::print("{:3}: {}\n", i, vertices[i]);
      }
      fmt::print("Triangles: {}\n", indices.size() );
      for ( int i = 0; i < indices.size(); i+=3 ) {
         fmt::print("{},{},{} ", indices[i], indices[i+1], indices[i+2]);
      }
   }

   void batch_t::drawVAO(int vao_index, int index_offset, int index_count,
                         const glm::mat4 &transform,
                         gl::texture_t_ptr texture, bool uses_textures, bool uses_circles, bool uses_lights ) {
      auto &vao = vaos[vao_index];

      if (vao->indices.empty() || index_count <= 0) {
         return;
      }

      std::array<glm::mat4, 16> local_transforms;
      local_transforms.fill(transform);

      int tu = vao->vertices[ vao->indices[ index_offset ] ].tunit;
      Mmatrix.set( local_transforms );

      if (uses_textures || uses_circles || uses_lights) {
         std::array<glm::mat3, 16> normals;
         normals.fill( glm::transpose(glm::inverse(local_transforms[0])) );
         Nmatrix.set( normals );

         std::array<glm::vec2,16> textureOffsets;
         if (tu != -1) {
             glActiveTexture(GL_TEXTURE0 + tu);
             textureOffsets.fill(glm::vec2(1.0 / texture->get_width(), 1.0 / texture->get_height()));
             texture->_bind();
         }
         TexOffset.set(textureOffsets);
      }
      vao->gl.draw_range( index_offset, index_count );
   }

   void batch_t::draw(const std::vector<glm::mat4> &transforms, const std::vector<gl::texture_t_ptr> &textures, bool uses_textures, bool uses_circles, bool uses_lights ) {
      if (enable_debug) {
         fmt::print("### GEOMETRY DUMP START ###\n");
       }

      std::size_t i = 0;
      std::size_t j = 0;
      int z = 0;
      int total_transforms = 0;
      int total_textures = 0;
      // Only legacy VAOs consume entries from the flat vectors, so only they
      // contribute to the consistency check.
      for (auto &vao : vaos) {
         if (!vao->shared) {
            total_transforms += vao->transforms;
            total_textures += vao->textures;
         }
      }
      if (total_transforms != transforms.size() && transforms.size() != 0) {
         fmt::print(stderr, "Transform count doens't match {} {}\n",
                    total_transforms, transforms.size());
         abort();
      }

      for (auto &vao: vaos ) {

         if (enable_debug) {
            fmt::print("\n### GEOMETRY DUMP VAO {} ###\n", z++);
            vao->debugPrint();
         }

         // The two paths store their transforms/textures in different places.
         // Legacy VAOs slice the flat vectors passed into draw(); shared VAOs
         // own their slots and read them directly. Only the legacy path
         // advances the flat-vector cursors.
         std::span<const glm::mat4> local_transforms;
         std::span<const gl::texture_t_ptr> local_textures;
         if (vao->shared) {
            local_transforms = { vao->transform_slots.data(), vao->transform_slots.size() };
            local_textures = { vao->texture_slots.data(), vao->texture_slots.size() };
         } else {
            local_transforms = { transforms.data() + i, (size_t)vao->transforms };
            local_textures = { textures.data() + j, (size_t)vao->textures };
            i += vao->transforms;
            j += vao->textures;
         }

         if (vao->indices.empty()) {
            // Nothing to draw for this VAO (e.g. all sub-batches were dropped).
            continue;
         }

         Mmatrix.set( local_transforms );

         if (uses_textures || uses_circles || uses_lights) {
            // If we're using the full shader?
            std::vector<glm::mat3> normals;
            normals.reserve(local_transforms.size());
            for ( const auto &t : local_transforms ) {
               normals.emplace_back(glm::transpose(glm::inverse(t)));
            }
            Nmatrix.set( normals );

            std::array<glm::vec2,16> textureOffsets;
            int k = 0;
            for (const auto &img : local_textures) {
               if (img != texture_t::circle()) {
                  if (k >= static_cast<int>(textureOffsets.size())) {
                     // More textures than the shader's sampler array can hold.
                     // This should not happen if reserve() enforces the limit,
                     // but guard against it rather than writing out of bounds.
                     break;
                  }
                  glActiveTexture(GL_TEXTURE0 + k);
                  textureOffsets[k++] = glm::vec2(1.0 / img->get_width(), 1.0 / img->get_height());
                  img->_bind();
               }
            }
            TexOffset.set(textureOffsets);
         }
         vao->gl.draw_range(0,vao->indices.size());
      }
      if (enable_debug) {
         fmt::print("\n### GEOMETRY DUMP END   ###\n");
      }
   }

   size_t batch_t::size() {
      return vaos.size();
   }

   void batch_t::bind(int vao) {
       vaos[vao]->gl.bind_attributes( Position, Normal, Color, Coord, TUnit, MIndex, Ambient, Specular, Emissive, Shininess );
   }

   void batch_t::bind() {
      for (auto &vao: vaos ) {
         vao->gl.bind_attributes( Position, Normal, Color, Coord, TUnit, MIndex, Ambient, Specular, Emissive, Shininess );
      }
   }

   void batch_t::_load() {
     if (!needs_full_upload_) {
        return;
     }
     // For transient batches the source vectors are owned solely by the render
     // thread for the duration of this frame, so we can upload straight from
     // them. Cached batches (e.g. PShape) may be mutated by the main thread
     // while the upload runs, so they must be copied into staging first.
     for (auto &vao: vaos ) {
         vao->gl.load(vao->vertices, vao->indices, transient_);
      }
     needs_full_upload_ = false;
   }


   void batch_t::reload(const sub_batch_t &s) {
      vertices_to_reload.push_back( s.getRange() );
   }

   void batch_t::load() {
     renderThread.enqueue( [self = shared_from_this() ] {
         self->_load();
      } );
   }

   void batch_t::clear() {
      vaos.clear();
      needs_full_upload_ = true;
   }

   static const char *lineVertexShader = R"glsl(
#version 400
in vec3 position;
in vec3 prev;
in vec3 next;
in vec4 color;
in float weight;
in int mindex;
in int tunit;
in float side;

uniform mat4 PVmatrix;
uniform mat4 Mmatrix[16];
uniform vec2 viewport;

out vec4 vertColor;
out vec2 vScreenPos;
out vec2 vScreenA;
out vec2 vScreenB;
out float vhalfW;
flat out int vertTindex;

vec2 to_screen(vec4 clip) {
   return (clip.xy / clip.w) * viewport * 0.5;
}

void main() {
   mat4 M = Mmatrix[mindex];
   vec4 clipP = PVmatrix * M * vec4(position, 1.0);
   vec4 clipPrev = PVmatrix * M * vec4(prev, 1.0);
   vec4 clipNext = PVmatrix * M * vec4(next, 1.0);

   vec2 screenP = to_screen(clipP);
   vec2 screenPrev = to_screen(clipPrev);
   vec2 screenNext = to_screen(clipNext);

   // Normal of the incoming and outgoing segments. At the ends prev/next equal
   // position, so the corresponding direction is degenerate; fall back to the
   // other segment's normal so the end vertices are offset perpendicular to
   // the single segment they belong to (butt cap).
   vec2 d0 = screenP - screenPrev;
   vec2 d1 = screenNext - screenP;
   float l0 = length(d0);
   float l1 = length(d1);
   vec2 n0 = l0 > 1e-6 ? vec2(-d0.y, d0.x) / l0 : vec2(0.0);
   vec2 n1 = l1 > 1e-6 ? vec2(-d1.y, d1.x) / l1 : vec2(0.0);
   if (l0 <= 1e-6) n0 = n1;
   if (l1 <= 1e-6) n1 = n0;

   // Miter direction is the normalized sum of the two normals; the miter
   // length is halfW / cos(theta/2) = halfW / dot(miter, n0). Clamp the scale
   // to avoid spikes at very sharp corners.
   vec2 miter = n0 + n1;
   float mlen = length(miter);
   miter = mlen > 1e-6 ? miter / mlen : n0;
   float scale = 1.0 / max(dot(miter, n0), 0.25);

   float halfW = weight * 0.5;
   float expand = halfW + 1.0;

   vec2 offsetPx = miter * expand * scale * side;
   vec2 offsetNdc = offsetPx / (viewport * 0.5);

   gl_Position = clipP;
   gl_Position.xy += offsetNdc * clipP.w;

   // Screen-space position of this vertex (after the offset), and the segment
   // it belongs to, so the fragment shader can compute the true perpendicular
   // distance to the centerline. For interior vertices we use the outgoing
   // segment; the miter offset already places the vertex correctly for both.
   vScreenPos = screenP + offsetPx;
   vScreenA = screenP;
   vScreenB = (l1 > 1e-6) ? screenNext : screenPrev;
   vhalfW = halfW;
   vertColor = color;
   vertTindex = tunit;
}
)glsl";

   static const char *lineFragmentShader = R"glsl(
#version 400
in vec4 vertColor;
in vec2 vScreenPos;
in vec2 vScreenA;
in vec2 vScreenB;
in float vhalfW;
flat in int vertTindex;
out vec4 fragColor;

void main() {
   vec2 dir = vScreenB - vScreenA;
   float len = length(dir);
   dir = len > 1e-6 ? dir / len : vec2(1.0, 0.0);
   vec2 normal = vec2(-dir.y, dir.x);
   float d = abs(dot(vScreenPos - vScreenA, normal));
   float aa = 1.0 - smoothstep(vhalfW - 0.5, vhalfW + 0.5, d);
   if (aa <= 0.0) discard;
   fragColor = vec4(vertColor.rgb, vertColor.a * aa);
}
)glsl";

   line_batch_t::line_batch_t() = default;

   line_batch_t::~line_batch_t() {
      if (vao || vbo) {
         GLuint v = vao, b = vbo;
         renderThread.enqueue([v, b] {
            if (v) glDeleteVertexArrays(1, &v);
            if (b) glDeleteBuffers(1, &b);
         });
      }
   }

   void line_batch_t::add_segment(const glm::vec3 &a, const glm::vec3 &b,
                                  const color_t &c, float weight, int mindex, int tunit) {
      add_polyline({ a, b }, c, weight, mindex, tunit);
   }

   void line_batch_t::add_polyline(const std::vector<glm::vec3> &points,
                                   const color_t &c, float weight, int mindex, int tunit) {
      if (points.size() < 2) {
         return;
      }

      // Emit two vertices per point (one per side) as a triangle strip. Each
      // vertex carries its neighbours so the vertex shader can compute the
      // miter. The strip is drawn with GL_TRIANGLE_STRIP, so the vertices must
      // be in the order L0, R0, L1, R1, ... The side sign alternates so the
      // strip winds consistently.
      int start = static_cast<int>(vertices.size());
      for (size_t i = 0; i < points.size(); ++i) {
         const glm::vec3 &p = points[i];
         const glm::vec3 &prev = (i == 0) ? p : points[i - 1];
         const glm::vec3 &next = (i + 1 == points.size()) ? p : points[i + 1];
         vertices.push_back({ p, prev, next, c, weight, mindex, tunit, -1.0f });
         vertices.push_back({ p, prev, next, c, weight, mindex, tunit, +1.0f });
      }
      // Record this polyline as its own strip so it is drawn independently of
      // any other segments/polylines in the batch.
      strips.push_back({ start, static_cast<int>(vertices.size()) - start });
      needs_upload = true;
   }

   void line_batch_t::clear() {
      vertices.clear();
      strips.clear();
      needs_upload = true;
   }

   void line_batch_t::render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                             const std::vector<glm::mat4> &transforms,
                             int viewport_w, int viewport_h) {
      if (vertices.empty()) {
         return;
      }

      // Serialize with the previous frame so the dirty flag and the vertex
      // snapshot below are safe.
      renderThread.wait_until_nothing_in_flight();

      bool upload = needs_upload;
      needs_upload = false;

      renderThread.enqueue([this, &fb, &scene, &shader, transforms,
                            upload, verts = vertices, strips = strips,
                            viewport_w, viewport_h]() mutable {
         fb.bind();
         shader.bind();
         scene.setup(shader);
         scene.set();

         // Lines are a 2D screen-space overlay: disable depth so they are not
         // rejected against geometry already drawn at the same depth.
         glDisable(GL_DEPTH_TEST);
         glDepthMask(GL_FALSE);

         Position = shader.get_attribute("position");
         Prev = shader.get_attribute("prev");
         Next = shader.get_attribute("next");
         Color = shader.get_attribute("color");
         Weight = shader.get_attribute("weight");
         MIndex = shader.get_attribute("mindex");
         TUnit = shader.get_attribute("tunit");
         Side = shader.get_attribute("side");
         Mmatrix = shader.get_uniform("Mmatrix");
         Viewport = shader.get_uniform("viewport");

         if (!vao) {
            glGenVertexArrays(1, &vao);
            glGenBuffers(1, &vbo);
         }

         glBindVertexArray(vao);
         glBindBuffer(GL_ARRAY_BUFFER, vbo);
         if (upload) {
            glBufferData(GL_ARRAY_BUFFER,
                         verts.size() * sizeof(line_vertex_t),
                         verts.data(), GL_STREAM_DRAW);
         }
         Position.bind_vec3(sizeof(line_vertex_t), (void*)offsetof(line_vertex_t, position));
         Prev.bind_vec3(sizeof(line_vertex_t), (void*)offsetof(line_vertex_t, prev));
         Next.bind_vec3(sizeof(line_vertex_t), (void*)offsetof(line_vertex_t, next));
         Color.bind_vec4(sizeof(line_vertex_t), (void*)offsetof(line_vertex_t, fill));
         Weight.bind_float(sizeof(line_vertex_t), (void*)offsetof(line_vertex_t, weight));
         MIndex.bind_int(sizeof(line_vertex_t), (void*)offsetof(line_vertex_t, mindex));
         TUnit.bind_int(sizeof(line_vertex_t), (void*)offsetof(line_vertex_t, tunit));
         Side.bind_float(sizeof(line_vertex_t), (void*)offsetof(line_vertex_t, side));

         Mmatrix.set(transforms);
         Viewport.set(glm::vec2(viewport_w, viewport_h));

         // Draw each polyline as its own triangle strip so independent
         // segments/polylines are not stitched together.
         for (const auto &s : strips) {
            glDrawArrays(GL_TRIANGLE_STRIP, s.start, s.count);
         }
         glBindVertexArray(0);
      });
   }

   void shader_t::bind() const {
      glUseProgram(programID);
   }

   VAO_t::VAO_t(batch_t *_owner, bool _shared) noexcept : owner(_owner), shared(_shared) {
      DEBUG_METHOD();
      vertices.reserve(65536);
      indices.reserve(65536);
      renderThread.enqueue( [gl = &gl] {
          gl->init();
      } );
   }


    VAO_t::~VAO_t() {
      DEBUG_METHOD();
      // The destructor can run on the render thread (e.g. when a transient
      // batch's last reference is released as the frame_t::render lambda's
      // captured geometry vectors go out of scope). In that case run the GL
      // cleanup inline rather than re-enqueuing, so we don't queue work behind
      // the task that is currently executing.
      if (on_render_thread()) {
         gl.drop();
      } else {
         renderThread.enqueue([gl = this->gl] () mutable { gl.drop(); });
      }
    }

   attribute_t::attribute_t(GLuint shaderID, const std::string &attribute) {
      id = glGetAttribLocation(shaderID, attribute.c_str());
      shaderId = shaderID;
   }

   void attribute_t::bind_vec2(std::size_t stride, void *offset) {
      if ( id != -1 ) {
         glVertexAttribPointer( id, 2, GL_FLOAT, GL_FALSE, stride, (void*)offset );
         glEnableVertexAttribArray(id);
      }
   }

   void attribute_t::bind_vec3(std::size_t stride, void *offset) {
      if ( id != -1 ) {
         glVertexAttribPointer( id, 3, GL_FLOAT, GL_FALSE, stride, (void*)offset );
         glEnableVertexAttribArray(id);
      }
   }

   void attribute_t::bind_vec4(std::size_t stride, void *offset) {
      if ( id != -1 ) {
         glVertexAttribPointer( id, 4, GL_FLOAT, GL_FALSE, stride, (void*)offset );
         glEnableVertexAttribArray(id);
      }
   }

   void attribute_t::bind_int(std::size_t stride, void *offset) {
      if ( id != -1 ) {
         glVertexAttribIPointer( id, 1, GL_INT, stride, (void*)offset );
         glEnableVertexAttribArray(id);
      }
   }

   void attribute_t::bind_float(std::size_t stride, void *offset) {
      if ( id != -1 ) {
         glVertexAttribPointer( id, 1, GL_FLOAT, GL_FALSE, stride, (void*)offset );
         glEnableVertexAttribArray(id);
      }
   }

   uniform_t::uniform_t(GLuint programID, const std::string &uniform) {
      id = glGetUniformLocation(programID, uniform.c_str());
   }

   void uniform_t::set(float value) const {
      if ( id != -1 )
         glUniform1f(id,value);
   }

   void uniform_t::set(int value) const {
      if ( id != -1 )
         glUniform1i(id,value);
   }

   void uniform_t::set(const std::array<int,2> &value) const {
      if ( id != -1 )
         glUniform2i(id, value[0], value[1] );
   }

   void uniform_t::set(const std::array<int,4> &value) const {
      if ( id != -1 )
         glUniform4i(id, value[0], value[1], value[2], value[3] );
   }

   void uniform_t::set(const glm::vec2 &value) const {
      if ( id != -1 )
         glUniform2fv(id, 1, glm::value_ptr(value) );
   }

   void uniform_t::set(const glm::vec3 &value) const {
      if ( id != -1 )
         glUniform3fv(id, 1, glm::value_ptr(value) );
   }

   void uniform_t::set(const glm::vec4 &value) const {
      if ( id != -1 )
         glUniform4fv(id, 1, glm::value_ptr(value) );
   }

   void uniform_t::set(const std::vector<int> &value) const {
      if ( id != -1 )
         glUniform1iv(id,value.size(),value.data());
   }

   template <std::ranges::contiguous_range R>
   requires std::same_as<std::ranges::range_value_t<R>, glm::vec2>
   void uniform_t::set(const R &value) const {
      if ( id != -1 )
         glUniform2fv(id, value.size(), glm::value_ptr(value[0]) );
   }

   void uniform_t::set(const std::vector<glm::vec3> &value) const {
      if ( id != -1 )
         glUniform3fv(id, value.size(), glm::value_ptr(value[0]) );
   }

   void uniform_t::set(const std::vector<glm::vec4> &value) const {
      if ( id != -1 )
         glUniform4fv(id, value.size(), glm::value_ptr(value[0]) );
   }

   template <std::ranges::contiguous_range R>
   requires std::same_as<std::ranges::range_value_t<R>, glm::mat4>
   void uniform_t::set(const R &value) const {
      if (id != -1 && !std::ranges::empty(value)) {
         glUniformMatrix4fv(id, std::ranges::size(value), GL_FALSE,
                            glm::value_ptr(*std::ranges::data(value)));
      }
   }

   template <std::ranges::contiguous_range R>
   requires std::same_as<std::ranges::range_value_t<R>, glm::mat3>
   void uniform_t::set(const R &value) const {
      if (id != -1 && !std::ranges::empty(value)) {
         glUniformMatrix3fv(id, std::ranges::size(value), GL_FALSE,
                            glm::value_ptr(*std::ranges::data(value)));
      }
   }

   void uniform_t::set(const glm::mat4 &value) const {
      if ( id != -1 )
         glUniformMatrix4fv(id, 1, GL_FALSE, glm::value_ptr(value) );
   }

   void enumerateUniforms(GLuint programID) {
      GLint size; // size of the variable
      GLenum type; // type of the variable (float, vec3 or mat4, etc)

      const GLsizei bufSize = 64; // maximum name length
      GLchar name[bufSize]; // variable name in GLSL
      GLsizei length; // name length

      GLint count;
      glGetProgramiv(programID, GL_ACTIVE_UNIFORMS, &count);

      for (int i = 0; i < count; i++) {
         glGetActiveUniform(programID, (GLuint)i, bufSize, &length, &size, &type, name);
         // uniformLocation[name] = glGetUniformLocation(programID, name);
      }
   }

   void enumerateAttributes(GLuint programID) {
      GLint size; // size of the variable
      GLenum type; // type of the variable (float, vec3 or mat4, etc)

      const GLsizei bufSize = 64; // maximum name length
      GLchar name[bufSize]; // variable name in GLSL
      GLsizei length; // name length

      GLint count;
      glGetProgramiv(programID, GL_ACTIVE_ATTRIBUTES, &count);

      for (int i = 0; i < count; i++) {
         glGetActiveAttrib(programID, (GLuint)i, bufSize, &length, &size, &type, name);
         // attribLocation[name] = glGetAttribLocation(programID, name);
      }

   }

} // namespace gl

template <>
struct fmt::formatter<gl::VAO_t::GL> {
   // Format the MyClass object
   template <typename ParseContext>
   constexpr auto parse(ParseContext& ctx) {
      return ctx.begin();
   }

   // Maybe should separate out gl here
   template <typename FormatContext>
   auto format(const gl::VAO_t::GL& v, FormatContext& ctx) const {
      return format_to(ctx.out(), "VAO:{:2} VID:{:2} IID:{:2}",
                       v.vao, v.vertexId, v.indexId);
   }
};

template <>
struct fmt::formatter<gl::VAO_t> {
   // Format the MyClass object
   template <typename ParseContext>
   constexpr auto parse(ParseContext& ctx) {
      return ctx.begin();
   }

   // Maybe should separate out gl here
   template <typename FormatContext>
   auto format(const gl::VAO_t& v, FormatContext& ctx) const {
      return format_to(ctx.out(), "{} V{:8} I{:8} Tx{:2} Tr{:2} {}",
                       v.gl,
                       v.vertices.size(), v.indices.size(), v.textures, v.transforms,
                       v.shared ? "shared" : "legacy");
   }
};
