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

   class flat_VAO_t {
   public:
      class GL {
         GLuint vao = 0;
         GLuint indexId = 0;
         GLuint vertexId = 0;
         bool attributes_bound = false;
         // CPU-side staging buffers. Every CPU->GPU upload first copies the
         // source data into one of these, so the GL call never reads the
         // caller's (possibly concurrently-mutated) vector directly.
         std::vector<flat_vertex_t> vertex_staging;
         std::vector<unsigned short> index_staging;

      public:
         void init() {
            DEBUG_METHOD();
            attributes_bound = false;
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

         void bind_attributes( attribute_t Position, attribute_t Color,
               attribute_t MIndex ) {
            DEBUG_METHOD();
            if (!attributes_bound) {
               bind_vao();
               bind_buffers();
               Position.bind_vec3( sizeof(flat_vertex_t), (void*)offsetof(flat_vertex_t,position) );
               Color.bind_vec4( sizeof(flat_vertex_t), (void*)offsetof(flat_vertex_t,fill));
               MIndex.bind_int( sizeof(flat_vertex_t), (void*)offsetof(flat_vertex_t,mindex));
               attributes_bound = true;
               glBindVertexArray(0);
            }
         }

         void load_vertex_range(const std::vector<flat_vertex_t> &vertices, int start, int size) {
            DEBUG_METHOD();
            vertex_staging.assign(vertices.begin() + start, vertices.begin() + start + size);
            bind_buffers();
            glBufferSubData(
               GL_ARRAY_BUFFER,
               start * sizeof(flat_vertex_t),
               size  * sizeof(flat_vertex_t),
               vertex_staging.data()
               );
         }

         void load_index_range(const std::vector<unsigned short> &indices, int start, int size) {
            DEBUG_METHOD();
            index_staging.assign(indices.begin() + start, indices.begin() + start + size);
            bind_buffers();
            glBufferSubData(
               GL_ELEMENT_ARRAY_BUFFER,
               start * sizeof(unsigned short),
               size  * sizeof(unsigned short),
               index_staging.data()
               );
         }

         void load(const std::vector<flat_vertex_t> &vertices, const std::vector<unsigned short> &indices,
                   bool direct) {
            DEBUG_METHOD();
            const flat_vertex_t *vdata;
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
            glBufferData(GL_ARRAY_BUFFER, vertices.size() * sizeof(flat_vertex_t),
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
            release_gl_objects(gl_object_set_t{ vao, indexId, vertexId });
            vao = 0;
            indexId = 0;
            vertexId = 0;
         }
      };

      flat_batch_t *owner = nullptr;
   public:
      GL gl;
      bool shared = false;
      std::vector<flat_vertex_t> vertices;
      std::vector<unsigned short> indices;
      std::vector<glm::mat4> transform_slots;
      int transforms = 0;

      int add_transform(const glm::mat4 &m) {
         if (!transform_slots.empty() && m == transform_slots.back()) {
            return static_cast<int>(transform_slots.size()) - 1;
         }
         int idx = static_cast<int>(transform_slots.size());
         transform_slots.push_back(m);
         transforms = static_cast<int>(transform_slots.size());
         return idx;
      }

      flat_VAO_t(flat_batch_t *_owner, bool _shared) noexcept;

      flat_VAO_t(const flat_VAO_t& x) noexcept = delete;
      flat_VAO_t(flat_VAO_t&& x) noexcept = delete;
      flat_VAO_t& operator=(const flat_VAO_t&) noexcept = delete;
      flat_VAO_t& operator=(flat_VAO_t&& other) noexcept = delete;

      void debugPrint() const;
      ~flat_VAO_t();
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

   void frame_t::add(std::shared_ptr<drawable_t> d, std::vector<glm::mat4> &&transforms, scene_t sc, const shader_t &sh) {
      geometries.emplace_back(std::move(d), std::move(transforms), sc, sh);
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

   void frame_t::add_sub_batch(flat_batch_t_ptr b, int vao, int index, int index_count,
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
         if (auto *b = dynamic_cast<batch_t *>(g.drawable.get())) {
            b->reload();
         } else if (auto *fb = dynamic_cast<flat_batch_t *>(g.drawable.get())) {
            fb->reload();
         }
      }

      renderThread.enqueue( [c=c,&fb, background_=background_,
                             geo=geometries, sub_geo=sub_batch_geometries]() mutable {
         fb.bind();
         if (c) {
            fb.clear(background_.r, background_.g, background_.b, background_.a);
         }
         for (auto &g : geo) {
            // Each drawable runs its own setup/bind/load/draw sequence. The
            // drawables are drawn in insertion order, so blending and depth
            // behave as before.
            g.drawable->render(fb, g.scene, g.shader, g.transforms, 0, 0);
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
         // The sub-batch path's prepare()/draw_sub_batch() assume the
         // framebuffer is already bound (see batch_t::prepare). The geometries
         // loop above binds it per-drawable, but a frame may contain only
         // sub-batches, so bind it here before the sub-batch loop.
         if (!sub_geo.empty()) {
            fb.bind();
         }
         const shader_t *last_shader = nullptr;
         drawable_t *last_drawable = nullptr;
         for (auto &g : sub_geo) {
            if (&g.shader != last_shader || g.drawable.get() != last_drawable) {
               g.drawable->prepare(fb, g.scene, g.shader);
               last_shader = &g.shader;
               last_drawable = g.drawable.get();
            }
            // Draw only this sub-batch's index range, with the full
            // accumulated transform/texture slot lists so the shader's
            // mindex/tunit lookups stay in range.
            g.drawable->draw_sub_batch(g.vao, g.index, g.index_count, g.transform,
                                       g.texture, g.uses_textures, g.uses_circles);
         }
      });

      int draw_calls = 0;
      for (const auto &g : geometries) {
         if (auto *b = dynamic_cast<batch_t *>(g.drawable.get())) {
            draw_calls += static_cast<int>(b->size());
         } else if (auto *fb = dynamic_cast<flat_batch_t *>(g.drawable.get())) {
            draw_calls += static_cast<int>(fb->size());
         } else {
            draw_calls += 1;
         }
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

   void batch_t::prepare(framebuffer_t & /*fb*/, scene_t &scene, const shader_t &shader) {
      // The framebuffer is already bound by frame_t::render. Run the same
      // shader/scene/batch setup that frame_t::render used to hoist inline,
      // in the same order.
      shader.bind();
      shader.set_uniforms();

      scene.setup( shader );
      scene.set();

      batch_t::setup( shader );

      // Record whether the scene has lights so draw_sub_batch() can pass it to
      // drawVAO() without re-querying the scene.
      sub_batch_uses_lights = scene.anyLights();
   }

   void batch_t::draw_sub_batch(int vao, int index, int index_count,
                                const glm::mat4 &transform,
                                gl::texture_t_ptr texture,
                                bool uses_textures, bool uses_circles) {
      // Bind only the VAO this sub-batch belongs to, then draw its index range.
      bind( vao );
      drawVAO( vao, index, index_count, transform, texture,
               uses_textures, uses_circles, sub_batch_uses_lights );
   }

   void batch_t::render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                        const std::vector<glm::mat4> &transforms,
                        int /*viewport_w*/, int /*viewport_h*/) {
      // Run the full per-batch sequence that frame_t::render used to do inline,
      // in the same order: bind the framebuffer, shader and scene, set up the
      // batch's attributes and uniforms, upload any pending data, then draw.
      // The legacy VAOs consume the flat transform list; shared VAOs use their
      // own slots.
      fb.bind();
      shader.bind();

      uniform_t uSampler = shader.get_uniform("texture");
      uSampler.set( std::vector<int>{0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15} );

      scene.setup( shader );
      batch_t::setup( shader );

      shader.set_uniforms();
      scene.set();
      bind();
      _load();
      draw( transforms, textures, uses_textures, uses_circles, scene.anyLights() );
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

   // ---------------------------------------------------------------------
   // flat_batch_t: unlit, untextured geometry (position + color + mindex).
   // ---------------------------------------------------------------------

   flat_batch_t::flat_batch_t() noexcept = default;

   flat_batch_t::~flat_batch_t() {
   }

   void flat_batch_t::setup( const shader_t &shader ) {
      Position = shader.get_attribute("position");
      Color = shader.get_attribute("color");
      MIndex = shader.get_attribute("mindex");
      Mmatrix = shader.get_uniform("Mmatrix");
   }

   void flat_batch_t::reload() {
      if (!vertices_to_reload.empty()) {
         auto merged = sort_and_merge(std::move(vertices_to_reload));
         vertices_to_reload.clear();
         renderThread.enqueue( [ merged = std::move(merged),
                                 batch = shared_from_this() ]
            {
               for (const auto& r : merged) {
                  auto &it = batch->vaos[r.vao];
                  it->gl.load_vertex_range(it->vertices, r.start, r.size);
               }
            });
      }
   }

   void flat_batch_t::reserve( int count, bool shared ) {
      const int MaxTransformsPerBatch = 16;

      bool full = false;
      if ( vaos.size() != 0 ) {
         const flat_VAO_t &v = *vaos.back();
         if (v.vertices.size() + count > 65536) {
            full = true;
         } else if (shared) {
            if (v.transform_slots.size() >= MaxTransformsPerBatch) full = true;
         } else {
            if (v.transforms >= MaxTransformsPerBatch) full = true;
         }
      }

      if ( vaos.size() == 0 || vaos.back()->shared != shared || full ) {
         vaos.emplace_back(std::make_unique<flat_VAO_t>(this, shared));
      }
   }

   void flat_batch_t::sub_batch_t::drop() {
      (*_indices).erase( (*_indices).end() - index_count, (*_indices).end());
      (*_vertices).erase( (*_vertices).end() - vertex_count, (*_vertices).end());
      auto &cvao = *batch->vaos[vao];
      if (!shared_) {
         cvao.transforms--;
      }
      index_count = 0;
      vertex_count = 0;
      reservation = 0;
   }

   flat_batch_t::sub_batch_t::sub_batch_t(flat_batch_t_ptr batch_, int reservation_,
                                          const glm::mat4 &transform)
      : batch(batch_), reservation( reservation_ ), vertex_count(0), index_count(0),
        shared_(true) {

      batch->reserve(reservation, true);

      trID = batch->vaos.back()->add_transform(transform);
      vao = (int)batch->vaos.size() - 1;

      auto &cvao = *batch->vaos.back();
      vertex = (int)cvao.vertices.size();
      index = (int)cvao.indices.size();
      _vertices = &(cvao.vertices);
      _indices = &(cvao.indices);
   }

   flat_batch_t::sub_batch_t::sub_batch_t(flat_batch_t_ptr batch_, int reservation_)
      : batch(batch_), reservation( reservation_ ), vertex_count(0), index_count(0),
        shared_(false) {

      batch->reserve(reservation, false);

      batch->vaos.back()->transforms++;
      trID = batch->vaos.back()->transforms - 1;
      vao = (int)batch->vaos.size() - 1;

      auto &cvao = *batch->vaos.back();
      vertex = (int)cvao.vertices.size();
      index = (int)cvao.indices.size();
      _vertices = &(cvao.vertices);
      _indices = &(cvao.indices);
   }

   void flat_batch_t::sub_batch_t::upload() const {
      renderThread.enqueue( [self = *this, batch = batch ] {
         auto &it = batch->vaos[ self.vao ];
         it->gl.load_vertex_range(it->vertices, self.vertex, self.getVertexCount());
         it->gl.load_index_range(it->indices, self.index, self.getIndexCount());
      } );
   }

   void flat_batch_t::sub_batch_t::debugPrint() const {
       fmt::print(stderr,"flat sub_batch_t: vao={} vertex={} index={} vertex_count={} index_count={} "
                 "trID={} reservation={} shared={}\n",
                 vao, vertex, index, vertex_count, index_count,
                 trID, reservation, shared_);
   }

   int flat_batch_t::sub_batch_t::draw( framebuffer_t &fb, const glm::mat4 &transform,
                                        gl::texture_t_ptr textures,
                                        scene_t scene, const shader_t &shader,
                                        bool uses_textures, bool uses_circles ) {
      // The flat path has no textures or circles.
      assert(textures == texture_t::blank());
      assert(!uses_textures);
      assert(!uses_circles);
      (void)textures;
      (void)uses_textures;
      (void)uses_circles;

      fb.bind();
      shader.bind();

      scene.setup( shader );
      batch->setup( shader );

      shader.set_uniforms();
      scene.set();
      batch->bind( vao );
      batch->drawVAO( vao, index, index_count, transform );
      return 1;
   }

   void flat_VAO_t::debugPrint() const {
      fmt::print("Vertices: {}\n", vertices.size() );
      for ( int i = 0; i < vertices.size(); ++i ) {
         fmt::print("{:3}: P{} C{} M{}\n", i, vertices[i].position, vertices[i].fill, vertices[i].mindex);
      }
      fmt::print("Triangles: {}\n", indices.size() );
      for ( int i = 0; i < indices.size(); i+=3 ) {
         fmt::print("{},{},{} ", indices[i], indices[i+1], indices[i+2]);
      }
   }

   void flat_batch_t::drawVAO(int vao_index, int index_offset, int index_count,
                              const glm::mat4 &transform) {
      auto &vao = vaos[vao_index];

      if (vao->indices.empty() || index_count <= 0) {
         return;
      }

      std::array<glm::mat4, 16> local_transforms;
      local_transforms.fill(transform);

      Mmatrix.set( local_transforms );

      vao->gl.draw_range( index_offset, index_count );
   }

   void flat_batch_t::prepare(framebuffer_t & /*fb*/, scene_t &scene, const shader_t &shader) {
      shader.bind();
      shader.set_uniforms();

      scene.setup( shader );
      scene.set();

      flat_batch_t::setup( shader );
   }

   void flat_batch_t::draw_sub_batch(int vao, int index, int index_count,
                                     const glm::mat4 &transform,
                                     gl::texture_t_ptr texture,
                                     bool uses_textures, bool uses_circles) {
      // The flat path has no textures or circles.
      assert(texture == texture_t::blank());
      assert(!uses_textures);
      assert(!uses_circles);
      (void)texture;
      (void)uses_textures;
      (void)uses_circles;

      bind( vao );
      drawVAO( vao, index, index_count, transform );
   }

   void flat_batch_t::render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                             const std::vector<glm::mat4> &transforms,
                             int /*viewport_w*/, int /*viewport_h*/) {
      fb.bind();
      shader.bind();

      scene.setup( shader );
      flat_batch_t::setup( shader );

      shader.set_uniforms();
      scene.set();
      bind();
      _load();
      draw( transforms );
   }

   void flat_batch_t::draw(const std::vector<glm::mat4> &transforms) {
      if (enable_debug) {
         fmt::print("### FLAT GEOMETRY DUMP START ###\n");
      }

      std::size_t i = 0;
      int z = 0;
      int total_transforms = 0;
      for (auto &vao : vaos) {
         if (!vao->shared) {
            total_transforms += vao->transforms;
         }
      }
      if (total_transforms != transforms.size() && transforms.size() != 0) {
         fmt::print(stderr, "Transform count doens't match {} {}\n",
                    total_transforms, transforms.size());
         abort();
      }

      for (auto &vao : vaos) {
         if (enable_debug) {
            fmt::print("\n### FLAT GEOMETRY DUMP VAO {} ###\n", z++);
            vao->debugPrint();
         }

         std::span<const glm::mat4> local_transforms;
         if (vao->shared) {
            local_transforms = { vao->transform_slots.data(), vao->transform_slots.size() };
         } else {
            local_transforms = { transforms.data() + i, (size_t)vao->transforms };
            i += vao->transforms;
         }

         if (vao->indices.empty()) {
            continue;
         }

         Mmatrix.set( local_transforms );
         vao->gl.draw_range(0, vao->indices.size());
      }
      if (enable_debug) {
         fmt::print("\n### FLAT GEOMETRY DUMP END   ###\n");
      }
   }

   size_t flat_batch_t::size() {
      return vaos.size();
   }

   void flat_batch_t::bind(int vao) {
      vaos[vao]->gl.bind_attributes( Position, Color, MIndex );
   }

   void flat_batch_t::bind() {
      for (auto &vao : vaos) {
         vao->gl.bind_attributes( Position, Color, MIndex );
      }
   }

   void flat_batch_t::_load() {
      if (!needs_full_upload_) {
         return;
      }
      for (auto &vao : vaos) {
         vao->gl.load(vao->vertices, vao->indices, transient_);
      }
      needs_full_upload_ = false;
   }

   void flat_batch_t::reload(const sub_batch_t &s) {
      vertices_to_reload.push_back( s.getRange() );
   }

   void flat_batch_t::load() {
      renderThread.enqueue( [self = shared_from_this() ] {
         self->_load();
      } );
   }

   void flat_batch_t::clear() {
      vaos.clear();
      needs_full_upload_ = true;
   }

   flat_VAO_t::flat_VAO_t(flat_batch_t *_owner, bool _shared) noexcept : owner(_owner), shared(_shared) {
      DEBUG_METHOD();
      vertices.reserve(65536);
      indices.reserve(65536);
      renderThread.enqueue( [gl = &gl] {
          gl->init();
      } );
   }

   flat_VAO_t::~flat_VAO_t() {
      DEBUG_METHOD();
      if (on_render_thread()) {
         gl.drop();
      } else {
         renderThread.enqueue([gl = this->gl] () mutable { gl.drop(); });
      }
   }

   // Instanced line shaders.
   //
   // Both paths derive the unit-quad corner from gl_VertexID (0..5) instead of
   // a per-vertex attribute, matching the two triangles:
   //   0:(0,0) 1:(1,0) 2:(1,1)  3:(0,0) 4:(1,1) 5:(0,1)
   // quadPos.x interpolates along the segment, quadPos.y offsets perpendicular
   // to it. Endpoints are transformed by PVmatrix * Mmatrix[mindex] and the
   // expansion is done in screen space so the width stays constant in pixels.
   //
   // Polyline path (sliding window + miter joins):
   //   Points are stored once per polyline as [pad, p0, p1, ..., pn-1, pad]
   //   (front pad == p0, back pad == pn-1). Four attributes (linePrev,
   //   lineStart, lineEnd, lineNext) read the same point VBO at offsets
   //   0/1/2/3 * sizeof(vec3), stride sizeof(vec3), divisor 1. Instance i
   //   reads the 4-wide window points[i .. i+3], i.e. the segment
   //   points[i+1] -> points[i+2] with neighbors points[i] and points[i+3].
   //   One instance is emitted per window position, including the degenerate
   //   boundary windows, which the shader collapses off-screen.
   //
   //   Example for [A, B, C] -> [A, A, B, C, C]:
   //     [A, A, B, C] -> draws A->B (butt cap at A, miter at B)
   //     [A, B, C, C] -> draws B->C (miter at B, butt cap at C)
   //     [B, C, C, C], [C, C, C, C] -> degenerate, draw nothing
   //
   //   Degenerate windows are detected as start == end (zero-length segment)
   //   or prev == start && next == end (a boundary pad window). Both collapse
   //   the quad off-screen.
   static const char *polylineVertexShader = R"glsl(
#version 330
in vec3 linePrev;
in vec3 lineStart;
in vec3 lineEnd;
in vec3 lineNext;
in vec4 colorPrev;
in vec4 colorStart;
in vec4 colorEnd;
in vec4 colorNext;
in float weightPrev;
in float weightStart;
in float weightEnd;
in float weightNext;
in int mindex;
in int tunit;

uniform mat4 PVmatrix;
uniform mat4 Mmatrix[16];
uniform vec2 viewport;

out vec4 vColor;

vec2 to_screen(vec4 clip) {
   return (clip.xy / clip.w) * viewport * 0.5;
}

// Compute the miter offset direction and scale at an endpoint. `n0` is the
// normal of the segment on one side, `n1` the normal of the segment on the
// other side. At a polyline end one of them is degenerate (zero), so we fall
// back to the other (butt cap). The miter length is halfW / dot(miter, n),
// clamped to avoid spikes at very sharp corners.
vec2 miter_offset(vec2 n0, vec2 n1, float halfW, float side) {
   vec2 base = length(n0) > 1e-6 ? n0 : n1;
   vec2 miter = n0 + n1;
   float mlen = length(miter);
   miter = mlen > 1e-6 ? miter / mlen : base;
   float scale = 1.0 / max(dot(miter, base), 0.25);
   return miter * halfW * scale * side;
}

void main() {
   int vid = gl_VertexID;
   vec2 quadPos = vec2(
      (vid == 1 || vid == 2 || vid == 4) ? 1.0 : 0.0,
      (vid == 2 || vid == 4 || vid == 5) ? 1.0 : 0.0);

   // Degenerate window: zero-length segment, or a boundary pad window where
   // prev == start and next == end. Collapse the quad off-screen so it draws
   // nothing.
   if (lineStart == lineEnd || (linePrev == lineStart && lineNext == lineEnd)) {
      gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
      vColor = vec4(0.0);
      return;
   }

   mat4 M = Mmatrix[mindex];
   vec4 clipA = PVmatrix * M * vec4(lineStart, 1.0);
   vec4 clipB = PVmatrix * M * vec4(lineEnd, 1.0);
   vec4 clipPrev = PVmatrix * M * vec4(linePrev, 1.0);
   vec4 clipNext = PVmatrix * M * vec4(lineNext, 1.0);

   vec2 screenA = to_screen(clipA);
   vec2 screenB = to_screen(clipB);
   vec2 screenPrev = to_screen(clipPrev);
   vec2 screenNext = to_screen(clipNext);

   // Segment direction and normal.
   vec2 d = screenB - screenA;
   float len = length(d);
   vec2 dir = len > 1e-6 ? d / len : vec2(1.0, 0.0);
   vec2 normal = vec2(-dir.y, dir.x);

   // Incoming segment (prev -> start) and outgoing segment (end -> next)
   // normals, used for the miter at each endpoint.
   vec2 dPrev = screenA - screenPrev;
   float lPrev = length(dPrev);
   vec2 nPrev = lPrev > 1e-6 ? vec2(-dPrev.y, dPrev.x) / lPrev : vec2(0.0);

   vec2 dNext = screenNext - screenB;
   float lNext = length(dNext);
   vec2 nNext = lNext > 1e-6 ? vec2(-dNext.y, dNext.x) / lNext : vec2(0.0);

   // Each endpoint uses its own weight for the miter. Because each point is
   // stored once, the weight at a join is the same for both adjacent windows,
   // so the two segments meet exactly at the miter point. The window's
   // start/end color and weight are the middle two entries of the 4-wide
   // window (colorStart/colorEnd, weightStart/weightEnd); the outer two
   // (colorPrev/colorNext, weightPrev/weightNext) are unused here but keep the
   // attribute layout symmetric with the point attributes.
   float halfWStart = weightStart * 0.5;
   float halfWEnd = weightEnd * 0.5;
   float side = quadPos.y * 2.0 - 1.0;

   // Miter offset at the start endpoint (between prev segment and this one)
   // and at the end endpoint (between this segment and next).
   vec2 offA = miter_offset(nPrev, normal, halfWStart, side);
   vec2 offB = miter_offset(normal, nNext, halfWEnd, side);

   // Interpolate the centerline along the segment, then add the miter offset
   // for the selected endpoint.
   vec2 center = mix(screenA, screenB, quadPos.x);
   vec2 miterOff = mix(offA, offB, quadPos.x);
   vec2 screenP = center + miterOff;

   // Convert the screen-space position back to clip space. to_screen already
   // accounts for the Y-flip applied by the view matrix, so map straight back
   // without flipping again.
   vec2 ndc = screenP / (viewport * 0.5);
   gl_Position = vec4(ndc.x, ndc.y, 0.0, 1.0);

   vColor = mix(colorStart, colorEnd, quadPos.x);
}
)glsl";

   // Standalone segment path: direct endpoints + butt caps. No prev/next and
   // no miter logic, so there is no ambiguity to resolve: the quad is simply
   // expanded perpendicular to end - start by halfW at both ends.
   static const char *segmentVertexShader = R"glsl(
#version 330
in vec3 lineStart;
in vec3 lineEnd;
in vec4 colorStart;
in vec4 colorEnd;
in float weightStart;
in float weightEnd;
in int mindex;
in int tunit;

uniform mat4 PVmatrix;
uniform mat4 Mmatrix[16];
uniform vec2 viewport;

out vec4 vColor;

vec2 to_screen(vec4 clip) {
   return (clip.xy / clip.w) * viewport * 0.5;
}

void main() {
   int vid = gl_VertexID;
   vec2 quadPos = vec2(
      (vid == 1 || vid == 2 || vid == 4) ? 1.0 : 0.0,
      (vid == 2 || vid == 4 || vid == 5) ? 1.0 : 0.0);

   mat4 M = Mmatrix[mindex];
   vec2 screenA = to_screen(PVmatrix * M * vec4(lineStart, 1.0));
   vec2 screenB = to_screen(PVmatrix * M * vec4(lineEnd, 1.0));

   vec2 d = screenB - screenA;
   float len = length(d);
   vec2 dir = len > 1e-6 ? d / len : vec2(1.0, 0.0);
   vec2 normal = vec2(-dir.y, dir.x);

   // Interpolate the half-width along the segment so the quad is a trapezoid
   // when the two endpoint widths differ.
   float halfW = mix(weightStart, weightEnd, quadPos.x) * 0.5;
   float side = quadPos.y * 2.0 - 1.0;

   vec2 center = mix(screenA, screenB, quadPos.x);
   vec2 screenP = center + normal * halfW * side;

   vec2 ndc = screenP / (viewport * 0.5);
   gl_Position = vec4(ndc.x, ndc.y, 0.0, 1.0);

   vColor = mix(colorStart, colorEnd, quadPos.x);
}
)glsl";

   const char *polyline_batch_t::vertex_shader_source() {
      return polylineVertexShader;
   }

   const char *polyline_batch_t::fragment_shader_source() {
      return shader_t::flat_fragment_shader_source();
   }

   const char *line_batch_t::vertex_shader_source() {
      return segmentVertexShader;
   }

   const char *line_batch_t::fragment_shader_source() {
      return shader_t::flat_fragment_shader_source();
   }

   // Point shader.
   //
   // A point is a zero-area primitive, so it cannot be drawn as a degenerate
   // triangle: rasterization rules (top-left fill, pixel-center sampling) mean
   // a zero-area triangle covers no pixels, and a triangle whose edges land on
   // pixel boundaries is subject to rounding ambiguity. Instead we snap the
   // projected position to the nearest pixel center (pixel centers are at
   // n + 0.5) and expand a 1x1 pixel quad around it. Because the quad's edges
   // land exactly on pixel boundaries, the top-left fill rule covers exactly
   // one pixel center, so exactly one fragment is generated.
   //
   // The unit quad corner is derived from gl_VertexID (0..5) instead of a
   // per-vertex attribute, matching the two triangles:
   //   0:(0,0) 1:(1,0) 2:(1,1)  3:(0,0) 4:(1,1) 5:(0,1)
   // The expansion is done in screen space so the point is always exactly one
   // pixel regardless of projection/zoom.
   static const char *pointVertexShader = R"glsl(
#version 330
in vec3 pointPos;
in vec4 color;
in int mindex;
in int tunit;

uniform mat4 PVmatrix;
uniform mat4 Mmatrix[16];
uniform vec2 viewport;

out vec4 vColor;

vec2 to_screen(vec4 clip) {
   return (clip.xy / clip.w) * viewport * 0.5;
}

void main() {
   int vid = gl_VertexID;
   vec2 quadPos = vec2(
      (vid == 1 || vid == 2 || vid == 4) ? 1.0 : 0.0,
      (vid == 2 || vid == 4 || vid == 5) ? 1.0 : 0.0);

   mat4 M = Mmatrix[mindex];
   vec2 screenP = to_screen(PVmatrix * M * vec4(pointPos, 1.0));

   // Snap to the nearest pixel center (pixel centers are at n + 0.5).
   screenP = floor(screenP) + 0.5;

   // Expand to a 1x1 pixel quad centered on that pixel center.
   vec2 screenOut = screenP + (quadPos - 0.5);

   // Convert the screen-space position back to clip space. to_screen already
   // accounts for the Y-flip applied by the view matrix, so map straight back
   // without flipping again.
   vec2 ndc = screenOut / (viewport * 0.5);
   gl_Position = vec4(ndc.x, ndc.y, 0.0, 1.0);

   vColor = color;
}
)glsl";

   const char *point_batch_t::vertex_shader_source() {
      return pointVertexShader;
   }

   const char *point_batch_t::fragment_shader_source() {
      return shader_t::flat_fragment_shader_source();
   }

   // ---------------------------------------------------------------------
   // point_batch_t: screen-space points (pixel-center snap + 1x1 quad).
   // ---------------------------------------------------------------------

   point_batch_t::point_batch_t() = default;

   point_batch_t::~point_batch_t() {
      if (vao || point_vbo) {
         GLuint v = vao, p = point_vbo;
         renderThread.enqueue([v, p] {
            if (v) glDeleteVertexArrays(1, &v);
            if (p) glDeleteBuffers(1, &p);
         });
      }
   }

   void point_batch_t::add_point(const glm::vec3 &p, const color_t &c,
                                 int mindex, int tunit) {
      point_instances.push_back({ p, c, mindex, tunit });
      needs_upload = true;
   }

   void point_batch_t::clear() {
      point_instances.clear();
      needs_upload = true;
   }

   void point_batch_t::render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                              const std::vector<glm::mat4> &transforms,
                              int viewport_w, int viewport_h) {
      if (point_instances.empty()) {
         return;
      }

      // Serialize with the previous frame so the dirty flag and the instance
      // snapshot below are safe.
      renderThread.wait_until_nothing_in_flight();

      bool upload = needs_upload;
      needs_upload = false;

      renderThread.enqueue([this, &fb, &scene, &shader, transforms,
                            upload,
                            pts = point_instances,
                            viewport_w, viewport_h]() mutable {
         fb.bind();
         shader.bind();
         scene.setup(shader);
         scene.set();

         // Points are a 2D screen-space overlay: disable depth so they are not
         // rejected against geometry already drawn at the same depth.
         glDisable(GL_DEPTH_TEST);
         glDepthMask(GL_FALSE);

         PointMmatrix = shader.get_uniform("Mmatrix");
         PointViewport = shader.get_uniform("viewport");

         if (!vao) {
            glGenVertexArrays(1, &vao);
            glGenBuffers(1, &point_vbo);
            // Attribute locations only need to be set up once: the shader is
            // fixed. The unit quad is derived from gl_VertexID in the shader,
            // so there is no quad VBO or quadPos attribute.
            PointPos = shader.get_attribute("pointPos");
            PointColor = shader.get_attribute("color");
            PointMIndex = shader.get_attribute("mindex");
            PointTUnit = shader.get_attribute("tunit");
         }

         glBindVertexArray(vao);

         PointMmatrix.set(transforms);
         PointViewport.set(glm::vec2(viewport_w, viewport_h));

         glBindBuffer(GL_ARRAY_BUFFER, point_vbo);
         if (upload) {
            glBufferData(GL_ARRAY_BUFFER,
                         pts.size() * sizeof(point_instance_t),
                         pts.data(), GL_STREAM_DRAW);
         }
         PointPos.bind_vec3(sizeof(point_instance_t), (void*)offsetof(point_instance_t, position));
         PointPos.set_divisor(1);
         PointColor.bind_vec4(sizeof(point_instance_t), (void*)offsetof(point_instance_t, fill));
         PointColor.set_divisor(1);
         PointMIndex.bind_int(sizeof(point_instance_t), (void*)offsetof(point_instance_t, mindex));
         PointMIndex.set_divisor(1);
         PointTUnit.bind_int(sizeof(point_instance_t), (void*)offsetof(point_instance_t, tunit));
         PointTUnit.set_divisor(1);

         glDrawArraysInstanced(GL_TRIANGLES, 0, 6, static_cast<GLsizei>(pts.size()));

         glBindVertexArray(0);
      });
   }

   // ---------------------------------------------------------------------
   // line_batch_t: standalone segments (direct endpoints + butt caps).
   // ---------------------------------------------------------------------

   line_batch_t::line_batch_t() = default;

   line_batch_t::~line_batch_t() {
      if (vao || segment_vbo) {
         GLuint v = vao, s = segment_vbo;
         renderThread.enqueue([v, s] {
            if (v) glDeleteVertexArrays(1, &v);
            if (s) glDeleteBuffers(1, &s);
         });
      }
   }

   void line_batch_t::add_segment(const glm::vec3 &a, const glm::vec3 &b,
                                  const color_t &c, float weight, int mindex, int tunit) {
      // Standalone segment with a single color/width for both endpoints.
      add_segment(a, b, c, c, weight, weight, mindex, tunit);
   }

   void line_batch_t::add_segment(const glm::vec3 &a, const glm::vec3 &b,
                                  const color_t &ca, const color_t &cb,
                                  float weight_a, float weight_b,
                                  int mindex, int tunit) {
      // Standalone segment: carries its endpoints directly and uses the
      // segment path (butt caps at both ends).
      segment_instances.push_back({ a, b, ca, cb, weight_a, weight_b, mindex, tunit });
      needs_upload = true;
   }

   void line_batch_t::clear() {
      segment_instances.clear();
      needs_upload = true;
   }

   void line_batch_t::render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                             const std::vector<glm::mat4> &transforms,
                             int viewport_w, int viewport_h) {
      if (segment_instances.empty()) {
         return;
      }

      // Serialize with the previous frame so the dirty flag and the instance
      // snapshot below are safe.
      renderThread.wait_until_nothing_in_flight();

      bool upload = needs_upload;
      needs_upload = false;

      renderThread.enqueue([this, &fb, &scene, &shader, transforms,
                            upload,
                            seg_insts = segment_instances,
                            viewport_w, viewport_h]() mutable {
         fb.bind();
         shader.bind();
         scene.setup(shader);
         scene.set();

         // Lines are a 2D screen-space overlay: disable depth so they are not
         // rejected against geometry already drawn at the same depth.
         glDisable(GL_DEPTH_TEST);
         glDepthMask(GL_FALSE);

         SegMmatrix = shader.get_uniform("Mmatrix");
         SegViewport = shader.get_uniform("viewport");

         if (!vao) {
            glGenVertexArrays(1, &vao);
            glGenBuffers(1, &segment_vbo);
            // Attribute locations only need to be set up once: the shader is
            // fixed. The unit quad is derived from gl_VertexID in the shader,
            // so there is no quad VBO or quadPos attribute.
            SegStart = shader.get_attribute("lineStart");
            SegEnd = shader.get_attribute("lineEnd");
            SegColor = shader.get_attribute("colorStart");
            SegColorEnd = shader.get_attribute("colorEnd");
            SegWeight = shader.get_attribute("weightStart");
            SegWeightEnd = shader.get_attribute("weightEnd");
            SegMIndex = shader.get_attribute("mindex");
            SegTUnit = shader.get_attribute("tunit");
         }

         glBindVertexArray(vao);

         SegMmatrix.set(transforms);
         SegViewport.set(glm::vec2(viewport_w, viewport_h));

         glBindBuffer(GL_ARRAY_BUFFER, segment_vbo);
         if (upload) {
            glBufferData(GL_ARRAY_BUFFER,
                         seg_insts.size() * sizeof(segment_instance_t),
                         seg_insts.data(), GL_STREAM_DRAW);
         }
         SegStart.bind_vec3(sizeof(segment_instance_t), (void*)offsetof(segment_instance_t, start));
         SegStart.set_divisor(1);
         SegEnd.bind_vec3(sizeof(segment_instance_t), (void*)offsetof(segment_instance_t, end));
         SegEnd.set_divisor(1);
         SegColor.bind_vec4(sizeof(segment_instance_t), (void*)offsetof(segment_instance_t, fill_start));
         SegColor.set_divisor(1);
         SegColorEnd.bind_vec4(sizeof(segment_instance_t), (void*)offsetof(segment_instance_t, fill_end));
         SegColorEnd.set_divisor(1);
         SegWeight.bind_float(sizeof(segment_instance_t), (void*)offsetof(segment_instance_t, weight_start));
         SegWeight.set_divisor(1);
         SegWeightEnd.bind_float(sizeof(segment_instance_t), (void*)offsetof(segment_instance_t, weight_end));
         SegWeightEnd.set_divisor(1);
         SegMIndex.bind_int(sizeof(segment_instance_t), (void*)offsetof(segment_instance_t, mindex));
         SegMIndex.set_divisor(1);
         SegTUnit.bind_int(sizeof(segment_instance_t), (void*)offsetof(segment_instance_t, tunit));
         SegTUnit.set_divisor(1);

         glDrawArraysInstanced(GL_TRIANGLES, 0, 6, static_cast<GLsizei>(seg_insts.size()));

         glBindVertexArray(0);
      });
   }

   // ---------------------------------------------------------------------
   // polyline_batch_t: connected polylines (sliding window + miter joins).
   // ---------------------------------------------------------------------

   polyline_batch_t::polyline_batch_t() = default;

   polyline_batch_t::~polyline_batch_t() {
      if (vao || point_vbo) {
         GLuint v = vao, p = point_vbo;
         renderThread.enqueue([v, p] {
            if (v) glDeleteVertexArrays(1, &v);
            if (p) glDeleteBuffers(1, &p);
         });
      }
   }

   void polyline_batch_t::add_polyline(const std::vector<glm::vec3> &pts,
                                       const color_t &c, float weight, int mindex, int tunit) {
      // Single color/width for every point: forward to the per-point overload.
      std::vector<color_t> colors(pts.size(), c);
      std::vector<float> weights(pts.size(), weight);
      add_polyline(pts, colors, weights, mindex, tunit);
   }

   void polyline_batch_t::add_polyline(const std::vector<glm::vec3> &pts,
                                       const std::vector<color_t> &colors,
                                       const std::vector<float> &weights,
                                       int mindex, int tunit) {
      if (pts.size() < 2) {
         return;
      }
      if (colors.size() != pts.size() || weights.size() != pts.size()) {
         return;
      }
      // Store the points once with a pad at each end: [pad, p0, ..., pn-1,
      // pad] where the front pad equals p0 and the back pad equals pn-1. Color
      // and weight are stored alongside each point and read with the same
      // sliding 4-wide window as position, so the color/weight at a join is
      // shared by both adjacent windows. One window instance is emitted per
      // window position (including the degenerate boundary windows, which the
      // shader skips).
      const size_t n = pts.size();
      auto push_point = [&](size_t i) {
         points.push_back({ pts[i], colors[i], weights[i], mindex, tunit });
      };
      push_point(0);                          // front pad == p0
      for (size_t i = 0; i < n; ++i) {
         push_point(i);
      }
      push_point(n - 1);                      // back pad == pn-1
      needs_upload = true;
   }

   void polyline_batch_t::clear() {
      points.clear();
      needs_upload = true;
   }

   void polyline_batch_t::render(framebuffer_t &fb, scene_t &scene, const shader_t &shader,
                                 const std::vector<glm::mat4> &transforms,
                                 int viewport_w, int viewport_h) {
      if (points.size() < 4) {
         return;
      }

      // Serialize with the previous frame so the dirty flag and the point
      // snapshot below are safe.
      renderThread.wait_until_nothing_in_flight();

      bool upload = needs_upload;
      needs_upload = false;

      renderThread.enqueue([this, &fb, &scene, &shader, transforms,
                            upload,
                            pts = points,
                            viewport_w, viewport_h]() mutable {
         fb.bind();
         shader.bind();
         scene.setup(shader);
         scene.set();

         // Lines are a 2D screen-space overlay: disable depth so they are not
         // rejected against geometry already drawn at the same depth.
         glDisable(GL_DEPTH_TEST);
         glDepthMask(GL_FALSE);

         Mmatrix = shader.get_uniform("Mmatrix");
         Viewport = shader.get_uniform("viewport");

         if (!vao) {
            glGenVertexArrays(1, &vao);
            glGenBuffers(1, &point_vbo);
            // Attribute locations only need to be set up once: the shader is
            // fixed. The unit quad is derived from gl_VertexID in the shader,
            // so there is no quad VBO or quadPos attribute.
            LinePrev = shader.get_attribute("linePrev");
            LineStart = shader.get_attribute("lineStart");
            LineEnd = shader.get_attribute("lineEnd");
            LineNext = shader.get_attribute("lineNext");
            ColorPrev = shader.get_attribute("colorPrev");
            ColorStart = shader.get_attribute("colorStart");
            ColorEnd = shader.get_attribute("colorEnd");
            ColorNext = shader.get_attribute("colorNext");
            WeightPrev = shader.get_attribute("weightPrev");
            WeightStart = shader.get_attribute("weightStart");
            WeightEnd = shader.get_attribute("weightEnd");
            WeightNext = shader.get_attribute("weightNext");
            MIndex = shader.get_attribute("mindex");
            TUnit = shader.get_attribute("tunit");
         }

         glBindVertexArray(vao);

         Mmatrix.set(transforms);
         Viewport.set(glm::vec2(viewport_w, viewport_h));

         // Shared point buffer (with pads). Every attribute reads the same VBO
         // at offsets 0/1/2/3 * sizeof(polyline_point_t), stride
         // sizeof(polyline_point_t), divisor 1, so instance i reads the 4-wide
         // window points[i .. i+3]. Position, color and weight all use the same
         // sliding window, so the color/weight at a join is shared by both
         // adjacent windows.
         glBindBuffer(GL_ARRAY_BUFFER, point_vbo);
         if (upload) {
            glBufferData(GL_ARRAY_BUFFER,
                         pts.size() * sizeof(polyline_point_t),
                         pts.data(), GL_STREAM_DRAW);
         }
         const std::size_t stride = sizeof(polyline_point_t);
         auto pos_off = [](int k) { return (void*)(k * sizeof(polyline_point_t) + offsetof(polyline_point_t, position)); };
         auto col_off = [](int k) { return (void*)(k * sizeof(polyline_point_t) + offsetof(polyline_point_t, fill)); };
         auto wgt_off = [](int k) { return (void*)(k * sizeof(polyline_point_t) + offsetof(polyline_point_t, weight)); };

         LinePrev.bind_vec3(stride, pos_off(0));
         LinePrev.set_divisor(1);
         LineStart.bind_vec3(stride, pos_off(1));
         LineStart.set_divisor(1);
         LineEnd.bind_vec3(stride, pos_off(2));
         LineEnd.set_divisor(1);
         LineNext.bind_vec3(stride, pos_off(3));
         LineNext.set_divisor(1);

         ColorPrev.bind_vec4(stride, col_off(0));
         ColorPrev.set_divisor(1);
         ColorStart.bind_vec4(stride, col_off(1));
         ColorStart.set_divisor(1);
         ColorEnd.bind_vec4(stride, col_off(2));
         ColorEnd.set_divisor(1);
         ColorNext.bind_vec4(stride, col_off(3));
         ColorNext.set_divisor(1);

         WeightPrev.bind_float(stride, wgt_off(0));
         WeightPrev.set_divisor(1);
         WeightStart.bind_float(stride, wgt_off(1));
         WeightStart.set_divisor(1);
         WeightEnd.bind_float(stride, wgt_off(2));
         WeightEnd.set_divisor(1);
         WeightNext.bind_float(stride, wgt_off(3));
         WeightNext.set_divisor(1);

         // mindex/tunit are per-point; read them from the window's start point
         // (offset 1) so they stay consistent with the segment being drawn.
         MIndex.bind_int(stride, (void*)(1 * sizeof(polyline_point_t) + offsetof(polyline_point_t, mindex)));
         MIndex.set_divisor(1);
         TUnit.bind_int(stride, (void*)(1 * sizeof(polyline_point_t) + offsetof(polyline_point_t, tunit)));
         TUnit.set_divisor(1);

         glDrawArraysInstanced(GL_TRIANGLES, 0, 6, static_cast<GLsizei>(pts.size() - 3));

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

   void attribute_t::set_divisor(GLuint divisor) {
      if ( id != -1 ) {
         glVertexAttribDivisor(id, divisor);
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
