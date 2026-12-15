#include <thread>
#include <chrono>
#include <fstream>
#include <fmt/core.h>
#include <fmt/std.h>
#include <filesystem>

#include "processing.h"
#include "processing_profile.h"
#include "processing_task_queue.h"
#include "processing_psurface.h"
#include "processing_opengl.h"
#include "processing_opengl_texture.h"

int setFrameRate = 60;
int frameRateb = 0;
int frameCount = 0;
int xloop = -1;;
bool test_mode = false;
bool benchmark_mode = false;
std::filesystem::path refDir;

PSurfaceMain surface;
PSurface *psurface = &surface;
void PSurface_setup();
void PSurface_draw();

// Elevate these to global scope
int &width = surface.width;
int &height = surface.height;
int &mouseX = surface.mouseX;
int &mouseY = surface.mouseY;
int &pmouseX = surface.pmouseX;
int &pmouseY = surface.pmouseY;
char &key = surface.key;
int &keyCode = surface.keyCode;
bool &mousePressedb = surface.mousePressedb;
bool &keyPressedb = surface.keyPressedb;
unsigned int *&pixels = surface.pixels;

void exit() {
   surface.shutdown();
}

int main(int argc, char* argv[]) {

   bool tests_failed = false;
   Profile::Instrumentor::Get().BeginSession("main");

   int frames = 0; // Default value

   for (int i = 1; i < argc; ++i) {
      std::string arg = argv[i];

      if (arg == "--test" && i + 1 < argc) {
         frames = std::stoi(argv[i + 1]); // Convert to integer
         test_mode = true;
      }

      if (arg == "--benchmark" && i + 1 < argc) {
         frames = std::stoi(argv[i + 1]); // Convert to integer
         benchmark_mode = true;
      }

      if (arg == "--refDir" && i + 1 < argc) {
         refDir = argv[i + 1]; // Convert to integer
      }

      if (arg == "--gpuSignature" && i + 1 < argc) {
         gl::set_gpu_signature_override(argv[i + 1]);
      }
   }

   PFont::init();
   PSurface::init();

   surface.construct();

   renderThread.enqueue( [&] {
      surface.makeContextCurrent();
   } );

   PGraphics::init();
   PShader::init();
   PImage::init();
   PShape::init();

   gl::texture_t::blank();
   gl::texture_t::circle();

   // Report the detected GPU pipeline signature so users know which
   // reference directory (refs/<signature>/) to populate when a new pipeline
   // needs its own baselines.
   if (test_mode) {
      fmt::print("GPU signature: {}\n", gl::gpu_signature());
   }

   textFont( createFont("DejaVuSans.ttf",12));

   {
      PROFILE_SCOPE("setup");
      PSurface_setup();
   }


   int zframeCount = 0;

   unsigned int targetFrameTime = 1000 / setFrameRate;

   // Frame pacing uses an absolute deadline advanced by a fixed period rather
   // than sleeping for (target - elapsed) each frame. The old approach
   // truncated elapsed time to whole milliseconds and the sleep itself
   // overshoots, so the error accumulated and the effective rate drifted below
   // the target (e.g. 59 instead of 60). Advancing a deadline keeps the
   // long-term average exact.
   const auto framePeriod = std::chrono::duration_cast<std::chrono::high_resolution_clock::duration>(
      std::chrono::duration<double>(1.0 / setFrameRate));

   auto start_time = std::chrono::high_resolution_clock::now();
   auto frameRateClock = start_time;
   auto nextFrameDeadline = start_time;
   int total_draw_calls = 0;

   // Main rendering loop, window is always true inside this loop
   while (surface.runLoop()) {

      PROFILE_SCOPE("eventLoop");

      // Poll for and process events
      surface.pollEvents();

      auto startTicks = std::chrono::high_resolution_clock::now();

      // Print the frame rate every 10 seconds
      unsigned int millis = std::chrono::duration_cast<std::chrono::milliseconds>(startTicks - frameRateClock).count();
      frameRateb = test_mode ? setFrameRate : (1000 * (float) zframeCount / millis);
      if (millis >= 10000) {
         int drawCalls = surface.g.resetDrawCalls();
         total_draw_calls += drawCalls;
         int drawCallsPerFrame = zframeCount > 0 ? drawCalls / zframeCount : 0;
         if (!benchmark_mode)
             fmt::print("Frame rate: {} fps, {} draw calls/frame\n", frameRateb, drawCallsPerFrame);
         zframeCount = 0;
         frameRateClock = startTicks;
      }

      if (xloop || frameCount == 0 || test_mode || benchmark_mode ) {
         PSurface_draw();
         if (test_mode) {
            std::string ext = ".png";
            std::string dext = "-diff.png";
            std::filesystem::path baseName = std::filesystem::path(argv[0]).stem().string() + "-####";
            static int counter = 0;
            int c = counter++;
            std::string fileName = baseName.string();
            std::size_t pos = fileName.rfind('#');
            while (pos != std::string::npos) {
               fileName[pos] = '0' + (c % 10);
               c /= 10;
               pos = fileName.rfind('#', pos - 1);
            }
            if ( !surface.g.testFrame( fileName + ext, refDir / (fileName + ext), fileName + dext ) ) {
               tests_failed = true;
            }
         }
         frameCount++;
         zframeCount++;
         if (xloop > 0) {
            xloop--;
         }
      }
      PShape::gc();

      // Pace against an absolute deadline. If we've fallen behind by more than
      // a full period (e.g. a slow frame), resync the deadline to now instead
      // of trying to catch up with a burst of frames.
      if ( !benchmark_mode && !test_mode ) {
         PROFILE_SCOPE("vSync");
         nextFrameDeadline += framePeriod;
         auto now = std::chrono::high_resolution_clock::now();
         if (nextFrameDeadline < now) {
            nextFrameDeadline = now;
         }
         std::this_thread::sleep_until(nextFrameDeadline);
      }
      if (frames == 1) break;
      else {
         if (frames) frames--;
      }
   }

   // ensure all renderThread work is complete before we shutdown
   renderThread.wait_until_nothing_in_flight();

   if (benchmark_mode) {
      int drawCalls = surface.g.resetDrawCalls();
      total_draw_calls += drawCalls;
      auto end_time = std::chrono::high_resolution_clock::now();
      unsigned int millis = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time).count();
      std::string summary = fmt::format("Frame count {}, time ms {}, total_draw_calls {}\n", frameCount, millis, total_draw_calls);
      fmt::print("{}", summary);

      std::filesystem::path baseName = std::filesystem::path(argv[0]).stem();
      std::filesystem::path outDir = std::filesystem::current_path() / "benchmarks";
      std::filesystem::create_directories(outDir);
      std::ofstream out(outDir / (baseName.string() + ".txt"));
      out << baseName.string() << ": " << summary;
   }

   PShape::close();
   PImage::close();
   PShader::close();
   PGraphics::close();

   surface.shutdown();

   // Flush any pending GL resource deletions while the context is still alive
   // and the render thread is still running. Must happen before
   // renderThread.shutdown(), otherwise the delete task would never run.
   renderThread.wait_until_nothing_in_flight();

   renderThread.shutdown();

   PSurface::close();
   PFont::close();

   Profile::Instrumentor::Get().EndSession();
   return tests_failed ? 1 : 0;
}

#ifdef _MSC_VER
extern "C" void keyTyped_weak() {}
extern "C" void keyPressed_weak() {}
extern "C" void keyReleased_weak() {}
extern "C" void setup_weak() {}
extern "C" void draw_weak() {}
extern "C" void mousePressed_weak() {}
extern "C" void mouseDragged_weak() {}
extern "C" void mouseMoved_weak() {}
extern "C" void mouseReleased_weak() {}
extern "C" void mouseWheel_weak(const MouseEvent&) {}
#else
__attribute__((weak)) void keyTyped() {}
__attribute__((weak)) void keyPressed() {}
__attribute__((weak)) void keyReleased() {}
__attribute__((weak)) void setup() {}
__attribute__((weak)) void draw() {}
__attribute__((weak)) void mousePressed() {}
__attribute__((weak)) void mouseDragged() {}
__attribute__((weak)) void mouseMoved() {}
__attribute__((weak)) void mouseReleased() {}
__attribute__((weak)) void mouseWheel(const MouseEvent&) {}
#endif

