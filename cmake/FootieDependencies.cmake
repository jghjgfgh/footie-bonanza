# Dependency acquisition.
#
# vcpkg (manifest mode, see vcpkg.json) is the supported way to build this
# project — DESIGN.md decision #1, chosen for binary caching of the slow
# dependencies (Jolt, ozz, raylib) across a two-platform CI matrix. Every
# find_package below is satisfied by vcpkg when its toolchain is supplied.
#
# Without a vcpkg toolchain we fall back to fetching the same versions directly.
# That fallback exists so a developer (or a container) with no vcpkg can still
# build and run the headless simulation and the test suite; it is not a second
# dependency system, and the versions here must be kept in step with vcpkg.json.
#
# Fetches are pinned by URL and SHA256 rather than by git tag. Tarballs and raw
# files download in seconds where a git clone of the same repository takes
# minutes, and a content hash is a stronger guarantee than a movable tag.

if(DEFINED CMAKE_TOOLCHAIN_FILE AND CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
    set(FOOTIE_DEPS_MODE "vcpkg" CACHE INTERNAL "")
else()
    set(FOOTIE_DEPS_MODE "direct fetch (no vcpkg toolchain found)" CACHE INTERNAL "")
endif()

# Cache fetched sources outside the build tree so switching presets or wiping a
# build directory does not re-download raylib.
#
# Set *before* including FetchContent, which is the whole trick: FetchContent
# defines FETCHCONTENT_BASE_DIR itself, pointing into the build tree, so a guard
# placed after the include never fires and every fresh build directory downloads
# raylib, Jolt, Lua and ozz again. That is minutes per configure, and it is how a
# packaging build first went wrong — a half-finished download in a brand new build
# directory, configured while the archive was still being unpacked.
if(NOT DEFINED FETCHCONTENT_BASE_DIR)
    set(FETCHCONTENT_BASE_DIR "${CMAKE_SOURCE_DIR}/.deps-cache" CACHE PATH "" FORCE)
endif()

include(FetchContent)

# Downloads a single header into the build tree and exposes it as an INTERFACE
# target, so header-only dependencies cost one HTTP request instead of a clone.
function(footie_fetch_header target_name url sha256 relative_path)
    set(dest "${CMAKE_BINARY_DIR}/_headers/${relative_path}")
    if(NOT EXISTS "${dest}")
        message(STATUS "Fetching ${target_name} -> ${relative_path}")
        file(DOWNLOAD "${url}" "${dest}"
             EXPECTED_HASH SHA256=${sha256}
             TLS_VERIFY ON
             STATUS download_status)
        list(GET download_status 0 download_code)
        if(NOT download_code EQUAL 0)
            list(GET download_status 1 download_message)
            file(REMOVE "${dest}")
            message(FATAL_ERROR "Failed to download ${target_name}: ${download_message}")
        endif()
    endif()

    add_library(${target_name} INTERFACE)
    target_include_directories(${target_name} SYSTEM INTERFACE "${CMAKE_BINARY_DIR}/_headers")
endfunction()

# --- EnTT ---------------------------------------------------------------------
find_package(EnTT CONFIG QUIET)
if(NOT EnTT_FOUND)
    footie_fetch_header(footie_entt
        "https://raw.githubusercontent.com/skypjack/entt/v3.13.2/single_include/entt/entt.hpp"
        "31be51708c7325ecb7877182fa9ee68a20fb2121ce6bcd6c1687506f0fb1c8b5"
        "entt/entt.hpp")
    # Targets link EnTT::EnTT regardless of how it was acquired.
    add_library(EnTT::EnTT ALIAS footie_entt)
endif()

# --- xxHash -------------------------------------------------------------------
# Used header-only via XXH_INLINE_ALL (see engine/core/hash.h), so there is
# nothing to link and no ABI to match.
find_path(FOOTIE_XXHASH_INCLUDE_DIR xxhash.h)
add_library(footie_xxhash INTERFACE)
if(FOOTIE_XXHASH_INCLUDE_DIR)
    target_include_directories(footie_xxhash SYSTEM INTERFACE "${FOOTIE_XXHASH_INCLUDE_DIR}")
else()
    footie_fetch_header(footie_xxhash_dl
        "https://raw.githubusercontent.com/Cyan4973/xxHash/v0.8.2/xxhash.h"
        "be275e9db21a503c37f24683cdb4908f2370a3e35ab96e02c4ea73dc8e399c43"
        "xxhash.h")
    target_link_libraries(footie_xxhash INTERFACE footie_xxhash_dl)
endif()

# --- raylib (client only) -------------------------------------------------------
if(FOOTIE_BUILD_CLIENT)
    find_package(raylib CONFIG QUIET)
    if(NOT raylib_FOUND)
        set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(BUILD_GAMES    OFF CACHE BOOL "" FORCE)
        set(CUSTOMIZE_BUILD ON CACHE BOOL "" FORCE)
        set(SUPPORT_MODULE_RMODELS ON CACHE BOOL "" FORCE)
        FetchContent_Declare(raylib
            URL      "https://github.com/raysan5/raylib/archive/refs/tags/5.5.tar.gz"
            URL_HASH SHA256=aea98ecf5bc5c5e0b789a76de0083a21a70457050ea4cc2aec7566935f5e258e
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            SYSTEM
        )
        FetchContent_MakeAvailable(raylib)
    endif()
endif()

# --- Jolt Physics -----------------------------------------------------------------
# JPH_CROSS_PLATFORM_DETERMINISTIC is non-negotiable: without it Jolt is free to
# use platform-specific instruction selection, which would make Windows and
# Linux disagree and cost cross-play in Phase 8 (DESIGN.md 3.5 rule 4).
find_package(Jolt CONFIG QUIET)
if(NOT Jolt_FOUND)
    set(CROSS_PLATFORM_DETERMINISTIC ON  CACHE BOOL "" FORCE)
    set(INTERPROCEDURAL_OPTIMIZATION  OFF CACHE BOOL "" FORCE)  # LTO perturbs FP results
    set(ENABLE_ALL_WARNINGS           OFF CACHE BOOL "" FORCE)
    set(TARGET_UNIT_TESTS             OFF CACHE BOOL "" FORCE)
    set(TARGET_HELLO_WORLD            OFF CACHE BOOL "" FORCE)
    set(TARGET_PERFORMANCE_TEST       OFF CACHE BOOL "" FORCE)
    set(TARGET_SAMPLES                OFF CACHE BOOL "" FORCE)
    set(TARGET_VIEWER                 OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(JoltPhysics
        URL      "https://github.com/jrouwe/JoltPhysics/archive/refs/tags/v5.2.0.tar.gz"
        URL_HASH SHA256=f478afe3050c885e21403748e10ab18e3e8df8b0982c540e75f1e078ef8b2c88
        SOURCE_SUBDIR Build
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SYSTEM
    )
    FetchContent_MakeAvailable(JoltPhysics)
endif()

# Jolt's CMake defines its target from inside Build/, and a misconfigured
# SOURCE_SUBDIR fails silently — no target, no error, and the failure only
# surfaces much later as a link error.
if(NOT TARGET Jolt)
    message(FATAL_ERROR "Jolt target missing after dependency setup")
endif()

# --- Lua 5.4 ------------------------------------------------------------------------
# Needed from Phase 2 for tuning tables (tuning/*.lua), long before the modding
# API in Phase 6. Building the interpreter here also de-risks that integration.
# The upstream tarball ships no CMake build, so we compile it ourselves.
find_package(Lua 5.4 QUIET)
if(NOT LUA_FOUND)
    FetchContent_Declare(lua
        URL      "https://www.lua.org/ftp/lua-5.4.7.tar.gz"
        URL_HASH SHA256=9fbf5e28ef86c69858f6d3d34eccc32e911c1a28b4120ff3e84aaa70cfbf1e30
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    # The tarball has no CMakeLists.txt, so MakeAvailable only downloads and
    # extracts; we compile it ourselves below.
    FetchContent_MakeAvailable(lua)
    FetchContent_GetProperties(lua SOURCE_DIR footie_lua_dir)

    # Listed explicitly rather than globbed. A glob does not re-run when the
    # file set changes, and on a first configure it can be evaluated before the
    # archive has finished extracting. lua.c and luac.c are omitted: they are
    # the standalone interpreter and compiler entry points.
    set(footie_lua_files
        lapi.c lauxlib.c lbaselib.c lcode.c lcorolib.c lctype.c ldblib.c
        ldebug.c ldo.c ldump.c lfunc.c lgc.c linit.c liolib.c llex.c
        lmathlib.c lmem.c loadlib.c lobject.c lopcodes.c loslib.c lparser.c
        lstate.c lstring.c lstrlib.c ltable.c ltablib.c ltm.c lundump.c
        lutf8lib.c lvm.c lzio.c
    )
    set(footie_lua_sources "")
    foreach(footie_lua_file IN LISTS footie_lua_files)
        list(APPEND footie_lua_sources "${footie_lua_dir}/src/${footie_lua_file}")
    endforeach()

    add_library(footie_lua STATIC ${footie_lua_sources})
    target_include_directories(footie_lua SYSTEM PUBLIC "${footie_lua_dir}/src")
    # Compiled as C, so the host's C++ determinism flags do not apply; Lua is
    # used for configuration, never inside the tick's arithmetic.
    set_target_properties(footie_lua PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON)
    if(UNIX)
        target_compile_definitions(footie_lua PRIVATE LUA_USE_LINUX)
        target_link_libraries(footie_lua PUBLIC m)
    endif()
    add_library(footie::lua ALIAS footie_lua)
else()
    add_library(footie_lua INTERFACE)
    target_include_directories(footie_lua SYSTEM INTERFACE ${LUA_INCLUDE_DIR})
    target_link_libraries(footie_lua INTERFACE ${LUA_LIBRARIES})
    add_library(footie::lua ALIAS footie_lua)
endif()

# --- ozz-animation ------------------------------------------------------------
# Skeletal animation runtime. Only the runtime: gltf2ozz is a build-time tool, run
# by hand over the source assets (see tools/spikes/ozz_raylib/README.md), so the
# game links neither the importer nor the FBX SDK.
find_package(ozz CONFIG QUIET)
if(NOT ozz_FOUND)
    FetchContent_Declare(ozz
        URL      "https://github.com/guillaumeblanc/ozz-animation/archive/refs/tags/0.16.0.tar.gz"
        URL_HASH SHA256=a7a34322344e9d839eaf637bbc463404c6aed3f52583dea95c856fea580c2693
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    set(ozz_build_samples OFF CACHE BOOL "" FORCE)
    set(ozz_build_howtos OFF CACHE BOOL "" FORCE)
    set(ozz_build_tests OFF CACHE BOOL "" FORCE)
    set(ozz_build_tools OFF CACHE BOOL "" FORCE)
    set(ozz_build_fbx OFF CACHE BOOL "" FORCE)
    set(ozz_build_gltf OFF CACHE BOOL "" FORCE)
    set(ozz_build_postfix OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(ozz)
endif()

# --- sol2 -----------------------------------------------------------------------
# The C++ binding layer for the modding API (DESIGN.md 6.4). Two headers from the
# release, not a clone: sol2 ships a single-header amalgamation precisely so it can
# be vendored this way.
#
# Lua above is compiled as C, which is what sol2 expects by default — it includes
# the Lua headers with C linkage unless told otherwise.
find_package(sol2 CONFIG QUIET)
if(NOT sol2_FOUND)
    footie_fetch_header(footie_sol2
        "https://github.com/ThePhD/sol2/releases/download/v3.3.0/sol.hpp"
        "e095a961a5189863745e6c101124fce944af991f3d4726a1e82c5b4a885a187f"
        "sol/sol.hpp")
    footie_fetch_header(footie_sol2_forward
        "https://github.com/ThePhD/sol2/releases/download/v3.3.0/forward.hpp"
        "8fc34d74e9b4b8baa381f5e6ab7b6f6b44114cd355c718505495943ff6b85740"
        "sol/forward.hpp")
    target_link_libraries(footie_sol2 INTERFACE footie_sol2_forward footie::lua)
    # sol.hpp includes <sol/config.hpp>, which the single-header distribution
    # deliberately leaves to the consumer: it is where SOL_* switches go. We take
    # the defaults, so an empty file is the whole configuration.
    file(WRITE "${CMAKE_BINARY_DIR}/_headers/sol/config.hpp"
         "#pragma once\n// Intentionally empty: sol2 defaults (see FootieDependencies.cmake).\n")
    add_library(sol2::sol2 ALIAS footie_sol2)
else()
    # vcpkg's sol2 does not pull Lua in by itself.
    add_library(footie_sol2 INTERFACE)
    target_link_libraries(footie_sol2 INTERFACE sol2 footie::lua)
endif()

# --- ENet (online transport) ------------------------------------------------------
# UDP with optional reliability per channel, which is exactly the split the
# netcode wants: inputs unreliable and redundant, handshake and control messages
# reliable (DESIGN.md 3.7). Small enough to read end to end, which is worth a
# great deal in a subsystem whose failures look like "the match desynced".
#
# The engine only ever sees the transport interface, so this dependency reaches
# precisely one translation unit. That is deliberate: it is the piece most likely
# to be swapped later, and the rollback driver must never learn what a socket is.
find_package(unofficial-enet CONFIG QUIET)
if(TARGET unofficial::enet::enet)
    add_library(footie::enet ALIAS unofficial::enet::enet)
else()
    FetchContent_Declare(enet
        URL      "https://github.com/lsalzman/enet/archive/refs/tags/v1.3.18.tar.gz"
        URL_HASH SHA256=28603c895f9ed24a846478180ee72c7376b39b4bb1287b73877e5eae7d96b0dd
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SYSTEM
    )
    FetchContent_MakeAvailable(enet)
    if(NOT TARGET enet)
        message(FATAL_ERROR "ENet target missing after dependency setup")
    endif()
    # ENet predates usage requirements: its CMakeLists calls include_directories()
    # for itself and tells consumers nothing, so a link against the target compiles
    # nothing. SYSTEM so its warnings are not ours to fix.
    FetchContent_GetProperties(enet SOURCE_DIR footie_enet_dir)
    target_include_directories(enet SYSTEM INTERFACE "${footie_enet_dir}/include")
    add_library(footie::enet ALIAS enet)
endif()

# --- doctest (tests only) --------------------------------------------------------
if(FOOTIE_BUILD_TESTS)
    find_package(doctest CONFIG QUIET)
    if(NOT doctest_FOUND)
        footie_fetch_header(footie_doctest
            "https://raw.githubusercontent.com/doctest/doctest/v2.4.11/doctest/doctest.h"
            "44faa038e9c3f9728efbda143748d01124ea0a27f4bf78f35a15d8fab2e039fb"
            "doctest/doctest.h")
        add_library(doctest::doctest ALIAS footie_doctest)
    endif()
endif()
