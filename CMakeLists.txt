cmake_minimum_required(VERSION 3.26)

# set the project name
project(libProcessing VERSION 1.0)

include(FetchContent)
include(CTest)

enable_testing()

# specify the C++ standard
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED True)

set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  glfw
  GIT_REPOSITORY https://github.com/glfw/glfw.git
  GIT_TAG        3.3.9
)
FetchContent_MakeAvailable(glfw)

set(FMT_TEST OFF CACHE BOOL "" FORCE)
set(FMT_DOC OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  fmt
  GIT_REPOSITORY https://github.com/fmtlib/fmt.git
  GIT_TAG        12.2.1
)
FetchContent_MakeAvailable(fmt)

set(FT_WITH_ZLIB OFF CACHE BOOL "" FORCE)
set(FT_WITH_BZIP2 OFF CACHE BOOL "" FORCE)
set(FT_WITH_PNG OFF CACHE BOOL "" FORCE)
set(FT_WITH_HARFBUZZ OFF CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  freetype
  GIT_REPOSITORY https://github.com/freetype/freetype.git
  GIT_TAG        VER-2-15-0
)
FetchContent_MakeAvailable(freetype)

FetchContent_Declare(
  glm
  GIT_REPOSITORY https://github.com/g-truc/glm.git
  GIT_TAG        1.0.2
)
FetchContent_MakeAvailable(glm)

FetchContent_Declare(
  stb
  GIT_REPOSITORY https://github.com/nothings/stb.git
  GIT_TAG        master
)
FetchContent_MakeAvailable(stb)

FetchContent_Declare(
  nlohmann_json
  GIT_REPOSITORY https://github.com/nlohmann/json.git
  GIT_TAG        v3.12.0
)
FetchContent_MakeAvailable(nlohmann_json)

FetchContent_Declare(
  dejavu_fonts
  GIT_REPOSITORY https://github.com/senotrusov/dejavu-fonts-ttf.git
  GIT_TAG        v2.37.3
)
FetchContent_MakeAvailable(dejavu_fonts)

if(WIN32)
    # Use Windows native SSL (Schannel)
    set(CURL_USE_SCHANNEL ON)
    set(CURL_USE_MBEDTLS OFF)
    message(STATUS "Using Schannel (Windows native SSL)")
else()
    set(CURL_USE_SCHANNEL OFF)
    set(CURL_USE_MBEDTLS ON)

    # Fetch mbedTLS
    FetchContent_Declare(
        mbedtls
        GIT_REPOSITORY https://github.com/Mbed-TLS/mbedtls.git
        GIT_TAG v3.5.1  # Use latest stable version
    )

    # Configure mbedTLS options before fetching
    set(ENABLE_PROGRAMS OFF CACHE BOOL "Build mbedTLS programs")
    set(ENABLE_TESTING OFF CACHE BOOL "Build mbedTLS tests")
    set(INSTALL_MBEDTLS_HEADERS ON CACHE BOOL "Install mbedTLS headers")

    # Make mbedTLS available first
    FetchContent_MakeAvailable(mbedtls)

    # Set variables that libcurl's FindMbedTLS.cmake expects
    set(MBEDTLS_INCLUDE_DIRS ${mbedtls_SOURCE_DIR}/include)
    set(MBEDTLS_LIBRARY mbedtls)
    set(MBEDX509_LIBRARY mbedx509)
    set(MBEDCRYPTO_LIBRARY mbedcrypto)

    # Configure libcurl to use mbedTLS
    set(CURL_USE_MBEDTLS ON CACHE BOOL "Enable mbedTLS support")

    message(STATUS "Using mbedTLS")
endif()

set(CURL_ENABLE_EXPORT_TARGET OFF CACHE BOOL "Disable curl export target")
set(BUILD_CURL_EXE OFF CACHE BOOL "Don't build curl executable" FORCE)
set(CURL_USE_OPENSSL OFF CACHE BOOL "" FORCE)
set(CURL_DISABLE_LDAP ON CACHE BOOL "" FORCE)
set(CURL_STATICLIB ON CACHE BOOL "" FORCE)
set(CURL_DISABLE_INSTALL ON CACHE BOOL "Disable install rules")

FetchContent_Declare(
  curl
  GIT_REPOSITORY https://github.com/curl/curl.git
  GIT_TAG        curl-8_8_0
)
FetchContent_MakeAvailable(curl)

set(LIBXML2_WITH_LZMA OFF CACHE BOOL "" FORCE)
set(LIBXML2_WITH_ICONV OFF CACHE BOOL "" FORCE)
set(LIBXML2_WITH_PYTHON OFF CACHE BOOL "" FORCE)
set(LIBXML2_WITH_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LIBXML2_WITH_TESTS OFF CACHE BOOL "" FORCE)
set(LIBXML2_WITH_DEBUG OFF CACHE BOOL "" FORCE)
set(LIBXML2_WITH_ZLIB OFF CACHE BOOL "" FORCE)
set(LIBXML2_WITH_PROGRAMS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  libxml2
  GIT_REPOSITORY https://github.com/GNOME/libxml2.git
  GIT_TAG v2.11.4
)
FetchContent_MakeAvailable(libxml2)

FetchContent_Declare(
  libtess2
  GIT_REPOSITORY https://github.com/pjfordham/libtess2.git
  GIT_TAG master
)
FetchContent_MakeAvailable(libtess2)

FetchContent_Declare(
  pixelmatch-cpp
  GIT_REPOSITORY https://github.com/mapbox/pixelmatch-cpp.git
  GIT_TAG        v0.10.0
)
FetchContent_MakeAvailable(pixelmatch-cpp)

FetchContent_Declare(
  ThreadPool
  GIT_REPOSITORY https://github.com/pjfordham/ThreadPool.git
  GIT_TAG        master
)
FetchContent_MakeAvailable(ThreadPool)


add_library(Processing
  src/processing.cc
  src/processing_math.cc
  src/processing_utils.cc
  src/processing_pfont.cc
  src/processing_pimage.cc
  src/processing_pmaterial.cc
  src/processing_pshape_svg.cc
  src/processing_pshape.cc
  src/processing_color.cc
  src/processing_style.cc
  src/processing_opengl.cc
  src/processing_opengl_shader.cc
  src/processing_opengl_framebuffer.cc
  src/processing_opengl_texture.cc
  src/processing_pgraphics.cc
  src/processing_pshader.cc
  src/processing_xml.cc
  src/processing_json.cc
  src/processing_stb_image_impl.cc
  src/processing_psurface.cc
  external/glad/src/glad.c
)

install(TARGETS Processing DESTINATION lib)

install(FILES
  include/processing.h
  include/processing_properties.h
  include/processing_math.h
  include/processing_utils.h
  include/processing_debug.h
  include/processing_pfont.h
  include/processing_pimage.h
  include/processing_pmaterial.h
  include/processing_pshape.h
  include/processing_pshape_svg.h
  include/processing_color.h
  include/processing_style.h
  include/processing_opengl.h
  include/processing_opengl_shader.h
  include/processing_opengl_framebuffer.h
  include/processing_opengl_texture.h
  include/processing_pgraphics.h
  include/processing_profile.h
  include/processing_psurface.h
  include/processing_pshader.h
  include/processing_pshader_builder.h
  include/processing_java_compatability.h
  include/processing_time.h
  include/processing_enum.h
  include/processing_xml.h
  include/processing_json.h
  DESTINATION include)

target_include_directories(Processing
  PUBLIC
  include
  external/glad/include
  ${stb_SOURCE_DIR}
  ${threadpool_SOURCE_DIR}
  ${pixelmatch-cpp_SOURCE_DIR}/include
  )


# Link the libraries
target_link_libraries(Processing
    PUBLIC
    nlohmann_json::nlohmann_json
    tess2
    glfw
    freetype
    glm::glm
    CURL::libcurl
    LibXml2::LibXml2
    fmt::fmt
    )

# Single shared precompiled header for processing.h, used only by the example
# test targets. The library itself is built without a PCH.
#
# We build the PCH via a tiny helper static library that links Processing, so
# it inherits all of Processing's include directories and compile flags. CMake
# then generates the PCH with exactly the right flags, and the examples reuse
# that single .pch file via -include-pch.
add_library(ProcessingPCHGen STATIC src/processing_pch.cc)
target_link_libraries(ProcessingPCHGen PRIVATE Processing)
target_precompile_headers(ProcessingPCHGen PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_CURRENT_SOURCE_DIR}/include/processing.h>")



# Define the array of filenames
set(skip_examples
  "examples/Demos/Graphics/DepthSort/DepthSort.cc"                                     # No depth sort
  "examples/Demos/Graphics/LowLevelGLVboInterleaved/LowLevelGLVboInterleaved.cc"       # Won't support
  "examples/Demos/Graphics/LowLevelGLVboSeparate/LowLevelGLVboSeparate.cc"             # Won't support
  "examples/Demos/Tests/SpecsTest/SpecsTest.cc"                                        # Won't support
  "examples/Topics/Shaders/SepBlur/SepBlur.cc"                                         # Not sure
 )


function(ADD_EXAMPLE file_path)

  # Check if the filename is present in the array
  list(FIND skip_examples ${file_path} index)
  if (NOT index EQUAL -1 )
    message("Skipping '${file_path}' becuase it doesn't work yet.")
    return()
  endif()

  get_filename_component(dir_path ${file_path} DIRECTORY)
  get_filename_component(base_name ${file_path} NAME_WE)
  get_filename_component(extension ${file_path} EXT)

  while (TARGET ${base_name})
    string(MD5 hash ${file_path})
    string(SUBSTRING ${hash} 0 4 suffix)
    message("The target ${base_name} already exists adding hash suffix ${suffix}.")
    set(base_name "${base_name}_${suffix}")
  endwhile()

  # Define the regular expression pattern to search for
  set(regex_pattern "void.*setup.*[(].*[)]")
  # Read the file and search using the regular expression pattern
  file(STRINGS ${file_path} file_content REGEX ${regex_pattern})

  if(file_content)
    add_executable(${base_name} ${file_path})
  else()
    add_executable(${base_name} sketch.cc)
    target_compile_definitions(${base_name} PRIVATE FILE_TO_INCLUDE="${file_path}")
  endif()

  target_link_libraries(${base_name} PRIVATE Processing)
  add_dependencies(${base_name} ProcessingPCHGen)
  # All examples reuse the single shared PCH built by ProcessingPCHGen rather
  # than each generating their own. REUSE_FROM makes CMake emit the correct
  # compiler-specific flags (/Yu + /Fp on MSVC, -include on GCC, -include-pch
  # on Clang) and build the PCH before compiling the example's sources.
  target_precompile_headers(${base_name} REUSE_FROM ProcessingPCHGen)

  add_custom_command(TARGET ${base_name} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/data)

  add_custom_command(TARGET ${base_name} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${dejavu_fonts_SOURCE_DIR}/ttf/DejaVuSans.ttf
    ${CMAKE_BINARY_DIR}/data)

  file(GLOB DATA_FILES "${CMAKE_CURRENT_SOURCE_DIR}/${dir_path}/data/*")

  # If there are data files copy them to the target
  foreach(f ${DATA_FILES})
    add_custom_command(TARGET ${base_name} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${f}" ${CMAKE_BINARY_DIR}/data)
  endforeach()

  add_test(NAME ${base_name} COMMAND ${CMAKE_BINARY_DIR}/${base_name} --test 5 --refDir ${CMAKE_CURRENT_SOURCE_DIR}/refs)

  # Benchmark test: runs the example in benchmark mode. The example itself
  # writes its perf summary to ${CMAKE_BINARY_DIR}/benchmarks/${base_name}.txt.
  # Excluded from the default `ctest` run via the benchmark label, so run the
  # full suite with `ctest -LE benchmark` and benchmarks with `ctest -L benchmark`.
  add_test(NAME ${base_name}_benchmark
    COMMAND ${CMAKE_BINARY_DIR}/${base_name} --benchmark 900
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
  set_tests_properties(${base_name}_benchmark PROPERTIES
    LABELS benchmark RUN_SERIAL TRUE)

endfunction()

# Standalone smoke test for the low-level OpenGL layer. Links only the
# OpenGL/GLFW/glad/glm/fmt pieces plus the render thread, bypassing
# PShape/PGraphics/PSurface entirely.
add_executable(opengl_test
  src/opengl_test.cc
  src/processing_opengl.cc
  src/processing_opengl_shader.cc
  src/processing_opengl_texture.cc
  src/processing_opengl_framebuffer.cc
  external/glad/src/glad.c
)
target_include_directories(opengl_test PRIVATE
  include
  external/glad/include
  ${threadpool_SOURCE_DIR}
)
target_link_libraries(opengl_test PRIVATE
  glfw
  glm::glm
  fmt::fmt
)

# Standalone test for gl::batch_t::checkpoint() and gl::batch_t::rollback().
# Same link set as opengl_test.
add_executable(opengl_checkpoint_test
  src/opengl_checkpoint_test.cc
  src/processing_opengl.cc
  src/processing_opengl_shader.cc
  src/processing_opengl_texture.cc
  src/processing_opengl_framebuffer.cc
  external/glad/src/glad.c
)
target_include_directories(opengl_checkpoint_test PRIVATE
  include
  external/glad/include
  ${threadpool_SOURCE_DIR}
)
target_link_libraries(opengl_checkpoint_test PRIVATE
  glfw
  glm::glm
  fmt::fmt
)

# Standalone smoke test for the sub-batch draw path (frame_t::add_sub_batch ->
# prepare -> draw_sub_batch) for both batch_t and flat_batch_t. Same link set
# as opengl_test.
add_executable(opengl_sub_batch_test
  src/opengl_sub_batch_test.cc
  src/processing_opengl.cc
  src/processing_opengl_shader.cc
  src/processing_opengl_texture.cc
  src/processing_opengl_framebuffer.cc
  external/glad/src/glad.c
)
target_include_directories(opengl_sub_batch_test PRIVATE
  include
  external/glad/include
  ${threadpool_SOURCE_DIR}
)
target_link_libraries(opengl_sub_batch_test PRIVATE
  glfw
  glm::glm
  fmt::fmt
)

# Add all the examples targets
file(GLOB_RECURSE files_to_process CONFIGURE_DEPENDS "./examples/*.cc")
foreach(file_path ${files_to_process})
  file(RELATIVE_PATH file_relative "${CMAKE_CURRENT_SOURCE_DIR}" "${file_path}")
  add_example( ${file_relative} )
endforeach()


