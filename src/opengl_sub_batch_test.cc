// Standalone smoke test for the sub-batch draw path (frame_t::add_sub_batch ->
// drawable_t::prepare -> drawable_t::draw_sub_batch) for both batch_t and
// flat_batch_t. Deliberately bypasses PShape/PGraphics/PSurface so the lower
// layers can be exercised in isolation. Structurally mirrors opengl_test.cc:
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


#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define TEST_PI      (static_cast<float>(M_PI))
#define TEST_TWO_PI  (2.0f * TEST_PI)
#define TEST_HALF_PI (0.5f * TEST_PI)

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
   GLFWwindow *window = glfwCreateWindow(640, 480, "opengl_sub_batch_test", nullptr, nullptr);
   if (!window) {
      fmt::print("Failed to create window\n");
      glfwTerminate();
      return 1;
   }
   glfwSetKeyCallback(window, key_callback);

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

   gl::texture_t::blank();
   gl::texture_t::circle();

   glm::mat4 projection = glm::ortho(-1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f);
   glm::mat4 view = glm::mat4(1.0f);

   gl::scene_t scene;
   scene.setProjectionMatrix(projection);
   scene.setViewMatrix(view);
   scene.flatLight();

   auto start = std::chrono::high_resolution_clock::now();
   auto deadline = start;
   const auto period = std::chrono::duration<double>(1.0 / 60.0);

   {
      const float tri_radius = 0.3f;

      auto tri_vertex = [&](int i, float base_angle) {
         float a = base_angle + i * (TEST_TWO_PI / 3.0f);
         glm::vec3 p = glm::vec3(std::cos(a), std::sin(a), 0.0f) * tri_radius;
         glm::vec4 c = (i == 0) ? glm::vec4(1, 0, 0, 1)
                      : (i == 1) ? glm::vec4(0, 1, 0, 1)
                                 : glm::vec4(0, 0, 1, 1);
         return std::pair<glm::vec3, glm::vec4>{ p, c };
      };

      fmt::print(stderr, "Creating framebuffer\n");
      gl::framebuffer_t fb(640, 480, SSAA, 1);
      fmt::print(stderr, "Framebuffer created\n");

      fmt::print(stderr, "Creating mainframe\n");
      gl::mainframe_t mainframe(640, 480);
      fmt::print(stderr, "Mainframe created\n");

      fmt::print(stderr, "Creating shaders\n");
      gl::shader_t shader(gl::shader_t::flat_vertex_shader_source(),
                          gl::shader_t::flat_fragment_shader_source());
      gl::shader_t flat_shader(gl::shader_t::flat_vertex_shader_source(),
                               gl::shader_t::flat_fragment_shader_source());
      fmt::print(stderr, "Shaders created, entering loop\n");

      // A batch_t with two sub-batches (legacy path, one transform each) so
      // the sub-batch draw path is exercised with multiple draws per batch.
      auto batch = std::make_shared<gl::batch_t>();
      gl::batch_t::sub_batch_t sub_a(batch, 3, false);
      for (int i = 0; i < 3; ++i) {
         auto [p, c] = tri_vertex(i, TEST_HALF_PI);
         sub_a.add_vertex(p, {0,0,1}, {0,0}, c, {}, {}, {}, 0.0f);
      }
      sub_a.add_index(0);
      sub_a.add_index(1);
      sub_a.add_index(2);

      gl::batch_t::sub_batch_t sub_b(batch, 3, false);
      for (int i = 0; i < 3; ++i) {
         auto [p, c] = tri_vertex(i, TEST_HALF_PI);
         sub_b.add_vertex(p, {0,0,1}, {0,0}, c, {}, {}, {}, 0.0f);
      }
      sub_b.add_index(0);
      sub_b.add_index(1);
      sub_b.add_index(2);

      // A flat_batch_t with two sub-batches (legacy path, one transform each).
      auto flat_batch = std::make_shared<gl::flat_batch_t>();
      gl::flat_batch_t::sub_batch_t fsub_a(flat_batch, 3);
      for (int i = 0; i < 3; ++i) {
         auto [p, c] = tri_vertex(i, TEST_HALF_PI);
         fsub_a.add_vertex(p, c);
      }
      fsub_a.add_index(0);
      fsub_a.add_index(1);
      fsub_a.add_index(2);

      gl::flat_batch_t::sub_batch_t fsub_b(flat_batch, 3);
      for (int i = 0; i < 3; ++i) {
         auto [p, c] = tri_vertex(i, TEST_HALF_PI);
         fsub_b.add_vertex(p, c);
      }
      fsub_b.add_index(0);
      fsub_b.add_index(1);
      fsub_b.add_index(2);

      // The sub-batch draw path does not upload vertex/index data itself;
      // the caller is responsible for loading the batch before drawing.
      batch->load();
      flat_batch->load();

      float angle = 0.0f;

      while (!glfwWindowShouldClose(window)) {
         glfwPollEvents();

         gl::frame_t frame;
         frame.background({0.1f, 0.1f, 0.1f, 1.0f});

         // batch_t sub-batches: two triangles, one per sub-batch, drawn via
         // the sub-batch path. Each sub-batch has its own transform.
         glm::mat4 t_a =
            glm::translate(glm::mat4(1.0f), glm::vec3(-0.5f, 0.0f, 0.0f)) *
            glm::rotate(glm::mat4(1.0f), angle, glm::vec3(0, 0, 1));
         glm::mat4 t_b =
            glm::translate(glm::mat4(1.0f), glm::vec3(0.5f, 0.0f, 0.0f)) *
            glm::rotate(glm::mat4(1.0f), -angle, glm::vec3(0, 0, 1));

         frame.add_sub_batch(batch, sub_a.getVAO(), sub_a.getIndexOffset(),
                             sub_a.getIndexCount(), t_a, gl::texture_t::blank(),
                             scene, shader, false, false);
         frame.add_sub_batch(batch, sub_b.getVAO(), sub_b.getIndexOffset(),
                             sub_b.getIndexCount(), t_b, gl::texture_t::blank(),
                             scene, shader, false, false);

         // flat_batch_t sub-batches: two triangles, one per sub-batch, drawn
         // via the sub-batch path. The flat path asserts the texture is blank
         // and both flags are false.
         glm::mat4 ft_a =
            glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.5f, 0.0f)) *
            glm::rotate(glm::mat4(1.0f), angle, glm::vec3(0, 0, 1));
         glm::mat4 ft_b =
            glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -0.5f, 0.0f)) *
            glm::rotate(glm::mat4(1.0f), -angle, glm::vec3(0, 0, 1));

         frame.add_sub_batch(flat_batch, fsub_a.getVAO(), fsub_a.getIndexOffset(),
                             fsub_a.getIndexCount(), ft_a, gl::texture_t::blank(),
                             scene, flat_shader, false, false);
         frame.add_sub_batch(flat_batch, fsub_b.getVAO(), fsub_b.getIndexOffset(),
                             fsub_b.getIndexCount(), ft_b, gl::texture_t::blank(),
                             scene, flat_shader, false, false);

         angle += 0.02f;

         frame.render(fb);

         renderThread.wait_until_nothing_in_flight();
         mainframe.invert(fb.getColorBufferID());
         renderThread.enqueue([&] { glfwSwapBuffers(window); });

         deadline += std::chrono::duration_cast<std::chrono::high_resolution_clock::duration>(period);
         auto now = std::chrono::high_resolution_clock::now();
         if (deadline < now) deadline = now;
         std::this_thread::sleep_until(deadline);
      }

      mainframe.release_shader();
   }

   gl::texture_t::blank()->release();
   gl::texture_t::circle()->release();

   renderThread.wait_until_nothing_in_flight();
   renderThread.shutdown();

   glfwDestroyWindow(window);
   glfwTerminate();
   return 0;
}
