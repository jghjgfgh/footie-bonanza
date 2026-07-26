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

include(FetchContent)

# Cache fetched sources outside the build tree so switching presets or wiping a
# build directory does not re-download raylib.
if(NOT DEFINED FETCHCONTENT_BASE_DIR)
    set(FETCHCONTENT_BASE_DIR "${CMAKE_SOURCE_DIR}/.deps-cache" CACHE PATH "" FORCE)
endif()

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
