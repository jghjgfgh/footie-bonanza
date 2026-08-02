# Writes build_id.h with the current git describe — run at BUILD time, every
# build, so the id in the binary is the commit that was actually compiled.
#
# It was a configure-time variable once, which meant the id froze at whatever
# HEAD was when CMake last ran: a binary five commits newer than its own name.
# Harmless until the day the startup line exists precisely to answer "which
# build is this" and the online handshake refuses sessions by comparing it —
# a diagnostic that lies is worse than none.
#
# The header is only rewritten when the id changes, so an unchanged tree does
# not relink the game every build.
#
# Invoked as: cmake -DSOURCE_DIR=... -DOUT=... -P gen-build-id.cmake

find_package(Git QUIET)
set(id "unknown")
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" describe --always --dirty --abbrev=12
        WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_VARIABLE described
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE result)
    if(result EQUAL 0 AND described)
        set(id "${described}")
    endif()
endif()

set(content "// Generated every build by tools/gen-build-id.cmake — do not edit.
#pragma once
#define FOOTIE_BUILD_ID \"${id}\"
")

if(EXISTS "${OUT}")
    file(READ "${OUT}" existing)
else()
    set(existing "")
endif()
if(NOT existing STREQUAL content)
    file(WRITE "${OUT}" "${content}")
endif()
