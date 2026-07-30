# Fails if any shipped mod reaches for a way out of the sandbox.
#
# The vertical slice's Definition of Done says all gameplay content lives in
# mods/ against the public API, with zero private hooks — and the risk table
# for Phase 7 predicts exactly how that dies: "base content quietly grows
# private hooks under deadline pressure". The VM already strips require, dofile,
# io, os, package and debug at runtime, so none of these would *work* — but a
# runtime refusal is a mod failing on a player's machine, and this is the same
# check made at CI time, where the failure belongs.
#
# Lines that are only comments are skipped: writing "-- require is not a thing
# here" in a mod should not fail the build for saying so.
#
# Invoked as: cmake -DMODS_DIR=/path/to/mods -P check-mod-purity.cmake

if(NOT MODS_DIR OR NOT EXISTS "${MODS_DIR}")
    message(FATAL_ERROR "mod-purity check: MODS_DIR '${MODS_DIR}' does not exist")
endif()

file(GLOB_RECURSE scripts "${MODS_DIR}/*.lua")

# A lint that finds nothing to lint passes forever; the base game ships at least
# four mods, so an empty glob means the check is pointed at the wrong place.
list(LENGTH scripts script_count)
if(script_count LESS 4)
    message(FATAL_ERROR "mod-purity check: only ${script_count} Lua file(s) under "
                        "'${MODS_DIR}' — this lint is not looking at the real mods")
endif()

# Two shapes of escape: loading code from anywhere (require and its relatives),
# and the standard-library tables the sandbox removes. The latter are matched
# with a left boundary because "io." is a substring of "audio." and
# strikers.audio.play is not an offence.
set(loaders "require" "dofile" "loadfile" "loadstring")
set(tables "io" "os" "package" "debug")

set(offenders "")

foreach(script IN LISTS scripts)
    file(STRINGS "${script}" lines)
    set(lineno 0)
    foreach(line IN LISTS lines)
        math(EXPR lineno "${lineno} + 1")

        # Skip pure comment lines.
        string(STRIP "${line}" stripped)
        if(stripped MATCHES "^--")
            continue()
        endif()

        foreach(loader IN LISTS loaders)
            if(line MATCHES "(^|[^a-zA-Z0-9_.])${loader}[ \t]*[(\"']")
                list(APPEND offenders "${script}:${lineno}: ${loader}")
            endif()
        endforeach()
        foreach(table IN LISTS tables)
            if(line MATCHES "(^|[^a-zA-Z0-9_.])${table}[.]")
                list(APPEND offenders "${script}:${lineno}: ${table}.")
            endif()
        endforeach()
    endforeach()
endforeach()

if(offenders)
    list(JOIN offenders "\n  " report)
    message(FATAL_ERROR "shipped mods must live inside the sandbox; found:\n  ${report}")
endif()

message(STATUS "mod purity: ${script_count} scripts, no escapes")
