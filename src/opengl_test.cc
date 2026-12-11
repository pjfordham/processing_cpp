// Standalone smoke test for the low-level OpenGL layer (gl::batch_t,
// gl::frame_t, gl::shader_t, gl::framebuffer_t). Deliberately bypasses
// PShape/PGraphics/PSurface so the lower layers can be exercised in
// isolation. Structurally mirrors processing.cc + processing_psurface.cc:
// GLFW init, window creation, GLAD load, a render-thread context, and a
// poll/draw/swap main loop.

#include "glad/glad.h"
#include <GLFW/glfw3.h>

#include <fmt/core.h>
#include <chrono>
#include <cmath>
#include <thread>
#include <memory>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "processing_opengl.h"
#include "processing_opengl_framebuffer.h"
#include "processing_opengl_shader.h"
#include "processing_opengl_texture.h"
#include "processing_task_queue.h"

// Screen-space line shader. Mirrors the one built into line_batch_t::render so
// the test exercises the same vertex/fragment logic.
static const char *line_vertex_src = R"(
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

   vec2 d0 = screenP - screenPrev;
   vec2 d1 = screenNext - screenP;
   float l0 = length(d0);
   float l1 = length(d1);
   vec2 n0 = l0 > 1e-6 ? vec2(-d0.y, d0.x) / l0 : vec2(0.0);
   vec2 n1 = l1 > 1e-6 ? vec2(-d1.y, d1.x) / l1 : vec2(0.0);
   if (l0 <= 1e-6) n0 = n1;
   if (l1 <= 1e-6) n1 = n0;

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

   vScreenPos = screenP + offsetPx;
   vScreenA = screenP;
   vScreenB = (l1 > 1e-6) ? screenNext : screenPrev;
   vhalfW = halfW;
   vertColor = color;
   vertTindex = tunit;
}
)";

static const char *line_fragment_src = R"(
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
)";

// Standard C/C++ macro definitions of pi, so the test does not depend on the
// PI/TWO_PI/HALF_PI constants from processing_math.h.
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define TEST_PI      (static_cast<float>(M_PI))
#define TEST_TWO_PI  (2.0f * TEST_PI)
#define TEST_HALF_PI (0.5f * TEST_PI)

// Minimal vertex/fragment shaders. The vertex shader consumes the attributes
// the batch_t binds (position, color, mindex) and applies the per-vertex
// transform selected by mindex from the Mmatrix uniform array.
static const char *vertex_src = R"(
#version 330 core
layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec4 color;
layout(location = 3) in vec2 texCoord;
layout(location = 4) in int tunit;
layout(location = 5) in int mindex;
layout(location = 6) in vec4 ambient;
layout(location = 7) in vec4 specular;
layout(location = 8) in vec4 emissive;
layout(location = 9) in float shininess;

uniform mat4 Mmatrix[16];
uniform mat4 PVmatrix;

out vec4 vColor;

void main() {
   gl_Position = PVmatrix * Mmatrix[mindex] * vec4(position, 1.0);
   vColor = color;
}
)";

static const char *fragment_src = R"(
#version 330 core
in vec4 vColor;
out vec4 fragColor;
void main() {
   fragColor = vColor;
}
)";

static void key_callback(GLFWwindow *window, int key, int /*scancode*/,
                         int action, int /*mods*/) {
   if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS) {
      glfwSetWindowShouldClose(window, GLFW_TRUE);
   }
}

int main() {
   if (!glfwInit()) {
      fmt::print("Failed to initialize GLFW\n");
      return 1;
   }

   glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
   glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
   glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
   GLFWwindow *window = glfwCreateWindow(640, 480, "opengl_test", nullptr, nullptr);
   if (!window) {
      fmt::print("Failed to create window\n");
      glfwTerminate();
      return 1;
   }
   glfwSetKeyCallback(window, key_callback);

   // Make the context current on the render thread, matching how the real
   // app drives all GL work through renderThread.
   bool glad_ok = renderThread.enqueue([&] {
      glfwMakeContextCurrent(window);
      return gladLoadGLLoader((GLADloadproc)glfwGetProcAddress) != 0;
   }).get();

   if (!glad_ok) {
      fmt::print(stderr, "Failed to initialize GLAD\n");
      glfwDestroyWindow(window);
      glfwTerminate();
      return 1;
   }
   fmt::print(stderr, "GLAD initialized\n");

   // The real app initializes these singletons in main(); the batch draw path
   // references texture_t::blank()/circle() so they must exist.
   fmt::print(stderr, "Initializing textures\n");
   gl::texture_t::blank();
   gl::texture_t::circle();
   fmt::print(stderr, "Textures initialized\n");

   // Orthographic projection so the triangle is visible. setViewMatrix applies
   // its own Y-flip, so pass identity here.
   glm::mat4 projection = glm::ortho(-1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f);
   glm::mat4 view = glm::mat4(1.0f);

   gl::scene_t scene;
   scene.setProjectionMatrix(projection);
   scene.setViewMatrix(view);
   scene.flatLight();

   auto start = std::chrono::high_resolution_clock::now();
   auto deadline = start;
   const auto period = std::chrono::duration<double>(1.0 / 60.0);

   // All GL objects live in this scope so their destructors (which enqueue GL
   // cleanup tasks) run while the render thread is still alive. Destroying
   // them after renderThread.shutdown() would throw "enqueue on stopped
   // ThreadPool".
   {
      // Build a batch containing a single triangle. Scoped here so its VAO
      // destructor (which enqueues GL cleanup) runs before shutdown.
      //
      // This batch is reused every frame, so it must NOT be marked transient:
      // transient batches are assumed to be destroyed after one frame, which
      // lets _load() skip the staging copy. Reusing a transient batch would
      // leave needs_full_upload_ false after the first frame and silently stop
      // re-uploading any later vertex changes.
      auto batch = std::make_shared<gl::batch_t>();

      // Both triangles are equilateral with the same circumradius, built
      // centred on their own barycentre (the origin) so a rotation about the
      // origin spins them cleanly in place. They are then positioned apart via
      // their transforms.
      const float tri_radius = 0.3f;

      // Base orientation: vertex 0 at the top (angle = HALF_PI), so the
      // triangle is upright at angle 0. Both triangles share this layout and
      // the same per-vertex colours, so they stay in phase and match.
      auto tri_vertex = [&](int i, float base_angle) {
         float a = base_angle + i * (TEST_TWO_PI / 3.0f);
         glm::vec3 p = glm::vec3(std::cos(a), std::sin(a), 0.0f) * tri_radius;
         glm::vec4 c = (i == 0) ? glm::vec4(1, 0, 0, 1)
                      : (i == 1) ? glm::vec4(0, 1, 0, 1)
                                 : glm::vec4(0, 0, 1, 1);
         return std::pair<glm::vec3, glm::vec4>{ p, c };
      };

      {
         gl::batch_t::sub_batch_t sub(batch, 3, false);
         for (int i = 0; i < 3; ++i) {
            auto [p, c] = tri_vertex(i, TEST_HALF_PI);
            sub.add_vertex(p, {0,0,1}, {0,0}, c, {}, {}, {}, 0.0f);
         }
         sub.add_index(0);
         sub.add_index(1);
         sub.add_index(2);
      }

      fmt::print(stderr, "Creating framebuffer\n");
      gl::framebuffer_t fb(640, 480, SSAA, 1);
      fmt::print(stderr, "Framebuffer created\n");

      // mainframe_t blits the offscreen framebuffer to the default framebuffer
      // (the window), mirroring how PSurface presents a frame.
      fmt::print(stderr, "Creating mainframe\n");
      gl::mainframe_t mainframe(640, 480);
      fmt::print(stderr, "Mainframe created\n");

      fmt::print(stderr, "Creating shader\n");
      gl::shader_t shader(vertex_src, fragment_src);
      fmt::print(stderr, "Shader created, entering loop\n");

      // Screen-space line batch. Rebuilt every frame so the lines rotate.
      gl::line_batch_t lines;
      gl::shader_t line_shader(line_vertex_src, line_fragment_src);

      // The second triangle is rebuilt every frame with rotated vertices, so
      // it is a transient batch: it is created fresh each frame, uploaded
      // once, and destroyed at the end of the frame. Being transient lets
      // _load() upload straight from the source vectors without a staging
      // copy. Its vertices are rotated about the origin (its barycentre) and
      // then translated to the right.
      const glm::vec3 tri_center = { 0.5f, 0.0f, 0.0f };

      // The static triangle's vertices never change; it rotates the opposite
      // way to the transient one by spinning its transform matrix about its
      // own barycentre (the origin), then translating to the left. Both are
      // driven by the same `angle`, so they stay in phase and are upright at
      // the same time.
      const glm::vec3 static_center = { -0.5f, 0.0f, 0.0f };
      float angle = 0.0f;

      while (!glfwWindowShouldClose(window)) {
         glfwPollEvents();

         // Build the transient triangle with vertices rotated about the
         // origin (its barycentre), then translated to the right of the static
         // one via its transform.
         auto transient_batch = std::make_shared<gl::batch_t>();
         transient_batch->set_transient(true);
         {
            gl::batch_t::sub_batch_t sub(transient_batch, 3, false);
            for (int i = 0; i < 3; ++i) {
               auto [p, c] = tri_vertex(i, TEST_HALF_PI + angle);
               sub.add_vertex(p, {0,0,1}, {0,0}, c, {}, {}, {}, 0.0f);
            }
            sub.add_index(0);
            sub.add_index(1);
            sub.add_index(2);
         }

         // Rotate the static triangle about its own barycentre (the origin)
         // via its transform, in the opposite direction to the transient
         // triangle's vertices, then translate it to the left. Using the same
         // `angle` keeps the two in phase.
         glm::mat4 static_transform =
            glm::translate(glm::mat4(1.0f), static_center) *
            glm::rotate(glm::mat4(1.0f), -angle, glm::vec3(0, 0, 1));

         angle += 0.02f;

         // frame_t::add takes ownership of the transform/texture lists, so
         // build fresh ones each frame. The legacy sub-batch path expects one
         // texture entry per VAO texture slot (the sub-batch constructor
         // assigned txID=0), so supply the blank texture to match.
         std::vector<glm::mat4> transforms = { static_transform };
         std::vector<gl::texture_t_ptr> textures = { gl::texture_t::blank() };

         gl::frame_t frame;
         frame.background({0.1f, 0.1f, 0.1f, 1.0f});
         frame.add(batch, std::move(transforms), std::move(textures),
                   scene, shader, false, false);

         // The transient triangle has its own single transform/texture slot.
         // Its vertices are already rotated about the origin, so the transform
         // only translates it to the right.
         glm::mat4 transient_transform = glm::translate(glm::mat4(1.0f), tri_center);
         std::vector<glm::mat4> transient_transforms = { transient_transform };
         std::vector<gl::texture_t_ptr> transient_textures = { gl::texture_t::blank() };
         frame.add(transient_batch, std::move(transient_transforms),
                   std::move(transient_textures), scene, shader, false, false);

         frame.render(fb);

         // Draw a few screen-space lines: a rotating cross plus a thick and a
         // thin diagonal, to exercise constant pixel width and AA.
         lines.clear();
         {
            glm::mat4 line_transform = glm::mat4(1.0f);
            float c = std::cos(angle), s = std::sin(angle);
            glm::vec3 ax = { c, s, 0.0f };
            glm::vec3 ay = { -s, c, 0.0f };
            lines.add_segment(ax * 0.8f, -ax * 0.8f, {1, 1, 0, 1}, 6.0f, 0);
            lines.add_segment(ay * 0.8f, -ay * 0.8f, {0, 1, 1, 1}, 2.0f, 0);
            lines.add_segment({-0.9f, -0.9f, 0.0f}, {0.9f, 0.9f, 0.0f},
                              {1, 0, 1, 1}, 12.0f, 0);
            // A thick zig-zag polyline to exercise miter joins.
            std::vector<glm::vec3> zig = {
               {-0.9f,  0.6f, 0.0f},
               {-0.5f,  0.9f, 0.0f},
               {-0.1f,  0.6f, 0.0f},
               { 0.3f,  0.9f, 0.0f},
               { 0.7f,  0.6f, 0.0f},
            };
            lines.add_polyline(zig, {0.2f, 1.0f, 0.2f, 1}, 10.0f, 0);
            std::vector<glm::mat4> line_transforms = { line_transform };
            lines.render(fb, scene, line_shader, line_transforms, 640, 480);
         }

         // Present: blit the offscreen color buffer to the window, then swap.
         // Wait for the line draw to finish before blitting.
         renderThread.wait_until_nothing_in_flight();
         mainframe.invert(fb.getColorBufferID());
         renderThread.enqueue([&] { glfwSwapBuffers(window); });

         deadline += std::chrono::duration_cast<std::chrono::high_resolution_clock::duration>(period);
         auto now = std::chrono::high_resolution_clock::now();
         if (deadline < now) deadline = now;
         std::this_thread::sleep_until(deadline);
      }

      // Release the mainframe's direct VAO while
      // the context is still current.
      mainframe.release_shader();
   }

   // The blank()/circle() singletons are destroyed at program exit, after the
   // render thread is gone, and their destructors enqueue glDeleteTextures.
   // Release them now (zeroing their ids) so those destructors are no-ops.
   gl::texture_t::blank()->release();
   gl::texture_t::circle()->release();

   renderThread.wait_until_nothing_in_flight();
   renderThread.shutdown();

   glfwDestroyWindow(window);
   glfwTerminate();
   return 0;
}
