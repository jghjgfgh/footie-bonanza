cmake_minimum_required(VERSION 3.25)

# vcpkg toolchain must be set before project() to take effect. Callers normally
# supply it via CMakePresets.json or -DCMAKE_TOOLCHAIN_FILE; if VCPKG_ROOT is in
# the environment we pick it up automatically.
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND DEFINED ENV{VCPKG_ROOT})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake"
        CACHE STRING "vcpkg toolchain file")
endif()

# C is enabled for Lua, which ships as C sources with no CMake build of its own.
project(footie-bonanza VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

# Our modules are prefixed and included by full name. Dependencies added via
# add_subdirectory (raylib, and later Jolt and ozz) ship modules with generic
# names like CompilerFlags.cmake and search CMAKE_MODULE_PATH too — an unprefixed
# module here would be silently substituted into their build.
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# --- Options ------------------------------------------------------------------
# The client (raylib window/render/audio/input) is optional so the simulation can
# be built and tested on machines with no GL stack — this is also what enforces
# DESIGN.md 7.2: engine/sim must never depend on raylib.
include(CMakeDependentOption)
option(FOOTIE_BUILD_CLIENT "Build the graphical client (needs raylib + a GL stack)" ON)
option(FOOTIE_BUILD_TESTS  "Build unit and determinism tests" ON)

# Build identity, for the online parity handshake (DESIGN.md 3.7).
#
# This was a constant, which meant the handshake could not tell two different
# builds apart: two people on different commits agreed they were compatible and
# then desynced a few seconds in, with nothing to point at. A commit-derived
# label turns that into a refusal that names both builds.
#
# `--dirty` matters as much as the hash. A developer with uncommitted changes is
# running something nobody else has, and the label should say so out loud.
# The build id is generated at BUILD time, not configure time — see
# tools/gen-build-id.cmake for why a configure-time id is a binary five commits
# newer than its own name. Every target that wants the id includes the
# generated header and depends on this target.
add_custom_target(footie_build_id
    COMMAND ${CMAKE_COMMAND}
        -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
        -DOUT=${CMAKE_BINARY_DIR}/generated/footie_build_id.h
        -P ${CMAKE_SOURCE_DIR}/tools/gen-build-id.cmake
    BYPRODUCTS ${CMAKE_BINARY_DIR}/generated/footie_build_id.h
    COMMENT "Refreshing the build id")
option(FOOTIE_PORTABLE "Ship content beside the binary rather than baking in source-tree paths" OFF)
option(FOOTIE_WERROR       "Treat warnings as errors" OFF)
option(FOOTIE_STRICT_WARNINGS "Enable -Wconversion/-Wold-style-cast (noisy; opt-in)" OFF)

# Compiler flags first: dependency subprojects must not be able to observe or
# inherit our determinism flags, and our targets need them regardless.
include(FootieCompilerFlags)
include(FootieDependencies)

enable_testing()

add_subdirectory(engine/core)
add_subdirectory(engine/sim)
add_subdirectory(engine/script)
add_subdirectory(engine/net)
add_subdirectory(headless)

if(FOOTIE_BUILD_CLIENT)
    add_subdirectory(engine/render)
    add_subdirectory(engine/audio)
    add_subdirectory(engine/anim)
    add_subdirectory(game)
endif()

if(FOOTIE_BUILD_TESTS)
    add_subdirectory(tests)
endif()

message(STATUS "")
message(STATUS "footie-bonanza ${PROJECT_VERSION}")
message(STATUS "  build type ....... ${CMAKE_BUILD_TYPE}")
message(STATUS "  client (raylib) .. ${FOOTIE_BUILD_CLIENT}")
message(STATUS "  tests ............ ${FOOTIE_BUILD_TESTS}")
message(STATUS "  dependencies ..... ${FOOTIE_DEPS_MODE}")
message(STATUS "")
