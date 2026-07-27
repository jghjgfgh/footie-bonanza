# Spike build: ozz-animation ⇄ raylib skinning.
#
# Standalone on purpose. It is not part of the engine build and nothing depends on
# it, so the main tree pays nothing for ozz until Phase 5 decides to. Build it by
# pointing CMake at this directory.
#
#   cmake -S tools/spikes/ozz_raylib -B build/spike -DCMAKE_BUILD_TYPE=Release
#   cmake --build build/spike
#
# Needs raylib and ozz. Both are reused from the engine's dependency cache when it
# exists, and fetched otherwise.

cmake_minimum_required(VERSION 3.21)
project(ozz_raylib_spike CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
set(FETCHCONTENT_BASE_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../.deps-cache" CACHE PATH "" FORCE)

FetchContent_Declare(raylib
    URL      "https://github.com/raysan5/raylib/archive/refs/tags/5.5.tar.gz"
    URL_HASH SHA256=aea98ecf5bc5c5e0b789a76de0083a21a70457050ea4cc2aec7566935f5e258e
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(raylib)

FetchContent_Declare(ozz
    URL      "https://github.com/guillaumeblanc/ozz-animation/archive/refs/tags/0.16.0.tar.gz"
    URL_HASH SHA256=a7a34322344e9d839eaf637bbc463404c6aed3f52583dea95c856fea580c2693
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
# Only the runtime is needed to *play* an animation; gltf2ozz is a build-time tool
# and is built separately (see README.md in this directory).
set(ozz_build_samples OFF CACHE BOOL "" FORCE)
set(ozz_build_howtos OFF CACHE BOOL "" FORCE)
set(ozz_build_tests OFF CACHE BOOL "" FORCE)
set(ozz_build_tools OFF CACHE BOOL "" FORCE)
set(ozz_build_fbx OFF CACHE BOOL "" FORCE)
set(ozz_build_gltf OFF CACHE BOOL "" FORCE)
set(ozz_build_postfix OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(ozz)

add_executable(ozz_raylib_spike main.cpp)
target_link_libraries(ozz_raylib_spike PRIVATE raylib ozz_animation ozz_base)
