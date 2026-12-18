// Standalone test for gl::batch_t::checkpoint() and gl::batch_t::rollback().
// Structurally mirrors opengl_test.cc: GLFW init, window creation, GLAD load,
// a render-thread context, and a poll/draw/swap main loop. Instead of
// animating, it builds a batch, checkpoints it, adds more geometry (including
// forcing a new VAO), rolls back, and verifies the batch state was restored.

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

// Add a triangle (3 vertices, 3 indices) to `batch` using the legacy
// (counter-based) sub-batch constructor. Returns the sub-batch's vertex count
// so callers can sanity-check it.
static int add_triangle(gl::batch_t_ptr batch, float cx, float cy, float radius) {
   gl::batch_t::sub_batch_t sub(batch, 3, false);
   for (int i = 0; i < 3; ++i) {
      float a = TEST_HALF_PI + i * (TEST_TWO_PI / 3.0f);
      glm::vec3 p = glm::vec3(std::cos(a), std::sin(a), 0.0f) * radius;
      glm::vec4 c = (i == 0) ? glm::vec4(1, 0, 0, 1)
                   : (i == 1) ? glm::vec4(0, 1, 0, 1)
                              : glm::vec4(0, 0, 1, 1);
      sub.add_vertex(p + glm::vec3(cx, cy, 0.0f), {0, 0, 1}, {0, 0}, c, {}, {}, {}, 0.0f);
   }
   sub.add_index(0);
   sub.add_index(1);
   sub.add_index(2);
   return sub.getVertexCount();
}

int main() {
   if (!glfwInit()) {
      fmt::print("Failed to initialize GLFW\n");
      return 1;
   }

   glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
   glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
   glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
   GLFWwindow *window = glfwCreateWindow(640, 480, "opengl_checkpoint_test", nullptr, nullptr);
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

   gl::texture_t::blank();
   gl::texture_t::circle();

   glm::mat4 projection = glm::ortho(-1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f);
   glm::mat4 view = glm::mat4(1.0f);

   gl::scene_t scene;
   scene.setProjectionMatrix(projection);
   scene.setViewMatrix(view);
   scene.flatLight();

   int failures = 0;
   auto check = [&](bool cond, const char *msg) {
      if (!cond) {
         fmt::print(stderr, "FAIL: {}\n", msg);
         failures++;
      } else {
         fmt::print(stderr, "PASS: {}\n", msg);
      }
   };

   {
      auto batch = std::make_shared<gl::batch_t>();

      // Build initial geometry: two triangles in the first VAO.
      add_triangle(batch, -0.5f, 0.0f, 0.3f);
      add_triangle(batch,  0.0f, 0.0f, 0.3f);

      const std::size_t vaos_before = batch->size();
      check(vaos_before == 1, "initial batch has one VAO");

      // Take a checkpoint after the initial geometry.
      gl::batch_t::checkpoint_t cp = batch->checkpoint();

      // Add more geometry. This should append to the same VAO (still under
      // the 65536 vertex limit and transform limit).
      add_triangle(batch, 0.5f, 0.0f, 0.3f);

      // Force a new VAO by exceeding the 65536-vertex-per-VAO limit, and fill
      // it with real geometry so rollback popping it is actually meaningful.
      // The reservation matches the vertex count we add, so the sub-batch
      // destructor's reservation check stays quiet.
      {
         const int big_vertices = 70000;
         gl::batch_t::sub_batch_t big(batch, big_vertices, false);
         for (int i = 0; i < big_vertices; ++i) {
            big.add_vertex({0.5f, 0.0f, 0.0f}, {0, 0, 1}, {0, 0},
                           {1, 1, 1, 1}, {}, {}, {}, 0.0f);
         }
         for (int i = 0; i < big_vertices; ++i) {
            big.add_index(i);
         }
      }

      const std::size_t vaos_after_add = batch->size();
      check(vaos_after_add == 2, "exceeding the vertex limit created a second VAO");

      // Roll back to the checkpoint. This should:
      //  - pop the second VAO (created after the checkpoint)
      //  - truncate the first VAO's vertex/index buffers back to the
      //    checkpoint sizes
      //  - restore the transform/texture slot counts
      batch->rollback(cp);

      const std::size_t vaos_after_rollback = batch->size();
      check(vaos_after_rollback == 1, "rollback popped the VAO created after the checkpoint");

      // Verify the first VAO's geometry was truncated back to the checkpoint
      // state. We can't read the private vertex/index vectors directly, but we
      // can add a new sub-batch and check that its starting vertex/index
      // offsets match what we expect (2 triangles = 6 vertices, 6 indices).
      {
         gl::batch_t::sub_batch_t probe(batch, 3, false);
         // The probe's vertex offset is the current size of the VAO's vertex
         // vector. After rollback it should be 6 (two triangles).
         // getRange() returns { vao, start, size }.
         auto range = probe.getRange();
         check(range.vao == 0, "probe sub-batch is in the first VAO");
         check(range.start == 6, "first VAO vertex count restored to 6 after rollback");
         // Drop the probe so it doesn't leave dangling geometry.
         probe.drop();
      }

      // Verify the batch still renders correctly after rollback. Build a frame
      // with the rolled-back batch and render it. If the rollback left the
      // batch in an inconsistent state (e.g. transform count mismatch), draw()
      // would abort.
      gl::framebuffer_t fb(640, 480, SSAA, 1);
      gl::mainframe_t mainframe(640, 480);
      gl::shader_t shader(vertex_src, fragment_src);

      // The legacy path expects one transform and one texture per sub-batch.
      // After rollback there are two triangles, each with one transform and
      // one texture slot.
      std::vector<glm::mat4> transforms = {
         glm::mat4(1.0f),
         glm::mat4(1.0f),
      };
      std::vector<gl::texture_t_ptr> textures = {
         gl::texture_t::blank(),
         gl::texture_t::blank(),
      };

      gl::frame_t frame;
      frame.background({0.1f, 0.1f, 0.1f, 1.0f});
      batch->set_textures(std::move(textures));
      batch->set_uses_textures(false);
      batch->set_uses_circles(false);
      frame.add(batch, std::move(transforms), scene, shader);

      // Render once. If the batch state is inconsistent this will abort.
      frame.render(fb);
      renderThread.wait_until_nothing_in_flight();
      check(true, "batch renders without aborting after rollback");

      // Verify that new geometry can be added after rollback and the batch
      // still renders. Add a triangle and render again.
      add_triangle(batch, 0.5f, 0.5f, 0.2f);
      std::vector<glm::mat4> transforms2 = {
         glm::mat4(1.0f),
         glm::mat4(1.0f),
         glm::mat4(1.0f),
      };
      std::vector<gl::texture_t_ptr> textures2 = {
         gl::texture_t::blank(),
         gl::texture_t::blank(),
         gl::texture_t::blank(),
      };
      gl::frame_t frame2;
      frame2.background({0.1f, 0.1f, 0.1f, 1.0f});
      batch->set_textures(std::move(textures2));
      batch->set_uses_textures(false);
      batch->set_uses_circles(false);
      frame2.add(batch, std::move(transforms2), scene, shader);
      frame2.render(fb);
      renderThread.wait_until_nothing_in_flight();
      check(true, "batch renders after adding new geometry post-rollback");

      // Present the final frame to the window so the test can be visually
      // inspected if desired.
      mainframe.invert(fb.getColorBufferID());
      renderThread.enqueue([&] { glfwSwapBuffers(window); });
      renderThread.wait_until_nothing_in_flight();

      mainframe.release_shader();
   }

   gl::texture_t::blank()->release();
   gl::texture_t::circle()->release();

   renderThread.wait_until_nothing_in_flight();
   renderThread.shutdown();

   glfwDestroyWindow(window);
   glfwTerminate();

   if (failures > 0) {
      fmt::print(stderr, "{} check(s) failed\n", failures);
      return 1;
   }
   fmt::print(stderr, "All checks passed\n");
   return 0;
}
