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
static const char *vertex_src = gl::shader_t::flat_vertex_shader_source();

static const char *fragment_src = gl::shader_t::flat_fragment_shader_source();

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

      // Flat batch: same two triangles as the batch_t path, but using
      // flat_vertex_t (position + color + mindex) and the flat shader. The
      // flat shader has no lighting/textures, so the scene is flat-lit and
      // the batch is drawn with a single transform per triangle.
      auto flat_batch = std::make_shared<gl::flat_batch_t>();
      gl::shader_t flat_shader(gl::shader_t::flat_vertex_shader_source(),
                               gl::shader_t::flat_fragment_shader_source());
      {
         gl::flat_batch_t::sub_batch_t sub(flat_batch, 3);
         for (int i = 0; i < 3; ++i) {
            auto [p, c] = tri_vertex(i, TEST_HALF_PI);
            sub.add_vertex(p, c);
         }
         sub.add_index(0);
         sub.add_index(1);
         sub.add_index(2);
      }


      // Screen-space line batches. Rebuilt every frame so the lines rotate.
      // Standalone segments and connected polylines use separate batch types
      // and shaders so each path's logic is unambiguous.
      gl::line_batch_t lines;
      gl::shader_t line_shader(gl::line_batch_t::vertex_shader_source(),
                               gl::line_batch_t::fragment_shader_source());
      gl::polyline_batch_t polylines;
      gl::shader_t polyline_shader(gl::polyline_batch_t::vertex_shader_source(),
                                   gl::polyline_batch_t::fragment_shader_source());
      gl::point_batch_t points;
      gl::shader_t point_shader(gl::point_batch_t::vertex_shader_source(),
                                gl::point_batch_t::fragment_shader_source());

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
         batch->set_textures(std::move(textures));
         batch->set_uses_textures(false);
         batch->set_uses_circles(false);
         frame.add(batch, std::move(transforms), scene, shader);

         // The transient triangle has its own single transform/texture slot.
         // Its vertices are already rotated about the origin, so the transform
         // only translates it to the right.
         glm::mat4 transient_transform = glm::translate(glm::mat4(1.0f), tri_center);
         std::vector<glm::mat4> transient_transforms = { transient_transform };
         std::vector<gl::texture_t_ptr> transient_textures = { gl::texture_t::blank() };
         transient_batch->set_textures(std::move(transient_textures));
         transient_batch->set_uses_textures(false);
         transient_batch->set_uses_circles(false);
         frame.add(transient_batch, std::move(transient_transforms), scene, shader);

         // Draw the flat batch's triangle with the flat shader. The flat
         // batch has no textures/circles, so the scene is flat-lit. Place it
         // above the other two so all three triangles are visible.
         glm::mat4 flat_transform =
            glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.5f, 0.0f)) *
            glm::rotate(glm::mat4(1.0f), angle, glm::vec3(0, 0, 1));
         std::vector<glm::mat4> flat_transforms = { flat_transform };
         frame.add(flat_batch, std::move(flat_transforms), scene, flat_shader);

         // Second flat batch using the shared (transform-slot) sub_batch_t
         // constructor. Rebuilt each frame so its baked-in transform rotates.
         // This exercises the other flat_batch_t path: the transform is stored
         // in the VAO's transform_slots and the vertices' mindex points at that
         // slot, so the batch is drawn with an empty transform list.
         auto flat_shared_batch = std::make_shared<gl::flat_batch_t>();
         {
            glm::mat4 shared_transform =
               glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -0.5f, 0.0f)) *
               glm::rotate(glm::mat4(1.0f), -angle, glm::vec3(0, 0, 1));
            gl::flat_batch_t::sub_batch_t sub(flat_shared_batch, 3, shared_transform);
            for (int i = 0; i < 3; ++i) {
               auto [p, c] = tri_vertex(i, TEST_HALF_PI);
               sub.add_vertex(p, c);
            }
            sub.add_index(0);
            sub.add_index(1);
            sub.add_index(2);
         }
         std::vector<glm::mat4> flat_shared_transforms;
         frame.add(flat_shared_batch, std::move(flat_shared_transforms), scene, flat_shader);

         frame.render(fb);

         // Draw a few screen-space lines: a rotating cross plus a thick and a
         // thin diagonal, to exercise constant pixel width and AA.
         lines.clear();
         {
            glm::mat4 line_transform = glm::mat4(1.0f);
            float c = std::cos(angle), s = std::sin(angle);
            glm::vec3 ax = { c, s, 0.0f };
            glm::vec3 ay = { -s, c, 0.0f };
            lines.add_segment(ax * 0.8f, -ax * 0.8f,
                              {1, 1, 0, 1}, {1, 0, 1, 1},
                              6.0f, 2.0f, 0);
            lines.add_segment(ay * 0.8f, -ay * 0.8f, {0, 1, 1, 1}, 2.0f, 0);
            lines.add_segment({-0.9f, -0.9f, 0.0f}, {0.9f, 0.9f, 0.0f},
                              {1, 0, 1, 1}, 12.0f, 0);
            // Per-endpoint color and width: a tapered segment that fades from
            // red to blue and from thick to thin.
            lines.add_segment({-0.9f, 0.9f, 0.0f}, {0.9f, -0.9f, 0.0f},
                              {1, 0, 0, 1}, {0, 0, 1, 1},
                              16.0f, 2.0f, 0);
            std::vector<glm::mat4> line_transforms = { line_transform };
            lines.render(fb, scene, line_shader, line_transforms, 640, 480);
         }

         // A thick zig-zag polyline to exercise miter joins. Polylines use
         // their own batch type and shader.
         polylines.clear();
         {
            glm::mat4 polyline_transform = glm::mat4(1.0f);
            std::vector<glm::vec3> zig = {
               {-0.9f,  0.6f, 0.0f},
               {-0.5f,  0.9f, 0.0f},
               {-0.1f,  0.6f, 0.0f},
               { 0.3f,  0.9f, 0.0f},
               { 0.7f,  0.6f, 0.0f},
            };
            // Per-vertex color and a slowly reducing width: the zig-zag fades
            // from blue through green, yellow and orange to red and tapers
            // from 12px to 4px. The colors are spread out so each vertex is
            // distinct.
            std::vector<glm::vec4> zig_colors = {
               {0.0f, 0.2f, 1.0f, 1},
               {0.0f, 1.0f, 0.2f, 1},
               {1.0f, 1.0f, 0.0f, 1},
               {1.0f, 0.4f, 0.0f, 1},
               {1.0f, 0.0f, 0.0f, 1},
            };
            std::vector<float> zig_weights = { 12.0f, 10.0f, 8.0f, 6.0f, 4.0f };
            polylines.add_polyline(zig, zig_colors, zig_weights, 0);
            std::vector<glm::mat4> polyline_transforms = { polyline_transform };
            polylines.render(fb, scene, polyline_shader, polyline_transforms, 640, 480);
         }

         // A handful of points orbiting in a circle. Rebuilt every frame so
         // they move; each point is snapped to a pixel center by the point
         // shader so it covers exactly one pixel.
         points.clear();
         {
            glm::mat4 point_transform = glm::mat4(1.0f);
            const int count = 12;
            const float radius = 0.6f;
            for (int i = 0; i < count; ++i) {
               float a = angle + i * (TEST_TWO_PI / count);
               glm::vec3 p = { std::cos(a) * radius, std::sin(a) * radius, 0.0f };
               // Cycle the color around the circle so the points are distinct.
               glm::vec4 c = {
                  0.5f + 0.5f * std::cos(a),
                  0.5f + 0.5f * std::cos(a + TEST_TWO_PI / 3.0f),
                  0.5f + 0.5f * std::cos(a + 2.0f * TEST_TWO_PI / 3.0f),
                  1.0f };
               points.add_point(p, c, 0);
            }
            std::vector<glm::mat4> point_transforms = { point_transform };
            points.render(fb, scene, point_shader, point_transforms, 640, 480);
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
