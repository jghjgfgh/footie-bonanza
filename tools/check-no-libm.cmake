# Fails if the simulation references the C library's transcendental functions.
#
# This is a rule that cannot be left to review. std::atan2 in a simulation file
# looks entirely reasonable, compiles, passes every test on the machine that wrote
# it, and desyncs against a player on a different Linux distribution — glibc 2.39
# and 2.43 disagree about atan2f on one input in six. The functions in
# footie/core/det_math.h exist to replace them, and this test is what makes sure
# they stay replaced.
#
# sqrt and fmod are deliberately absent from the forbidden list: IEEE 754 requires
# both to be exact, so every conforming implementation returns the same bits.
#
# Invoked as: cmake -DLIBRARIES="a.a;b.a" -DNM=/usr/bin/nm -P check-no-libm.cmake

if(NOT NM OR NOT EXISTS "${NM}")
    message(STATUS "no-libm check skipped: nm not available")
    return()
endif()

set(forbidden
    sin cos tan asin acos atan atan2 exp log log2 exp2 pow sincos
    sinf cosf tanf asinf acosf atanf atan2f expf logf log2f exp2f powf sincosf)

set(offenders "")

foreach(library IN LISTS LIBRARIES)
    if(NOT EXISTS "${library}")
        message(STATUS "no-libm check skipped: ${library} not built")
        continue()
    endif()

    execute_process(COMMAND "${NM}" --undefined-only --format=posix "${library}"
                    OUTPUT_VARIABLE symbols
                    ERROR_QUIET
                    RESULT_VARIABLE status)
    if(NOT status EQUAL 0)
        message(STATUS "no-libm check skipped: nm could not read ${library}")
        continue()
    endif()

    string(REPLACE "\n" ";" lines "${symbols}")
    foreach(line IN LISTS lines)
        # POSIX format is "name type value size", and the names we care about may
        # carry a GLIBC version suffix.
        string(REGEX MATCH "^[A-Za-z_][A-Za-z0-9_]*" name "${line}")
        if(NOT name)
            continue()
        endif()
        string(REGEX REPLACE "^__(isoc99_|)" "" bare "${name}")
        list(FIND forbidden "${bare}" found)
        if(found GREATER -1)
            get_filename_component(shortName "${library}" NAME)
            list(APPEND offenders "${shortName}: ${name}")
        endif()
    endforeach()
endforeach()

if(offenders)
    list(REMOVE_DUPLICATES offenders)
    string(REPLACE ";" "\n  " pretty "${offenders}")
    message(FATAL_ERROR
        "The simulation is calling the C library's transcendental functions:\n  ${pretty}\n\n"
        "These are not the same on every machine — glibc 2.39 and 2.43 return different\n"
        "answers for atan2f on 16.5% of inputs — so a match played between two players on\n"
        "different distributions desyncs. Use detSin, detCos, detAtan2, detAcos or detPow\n"
        "from footie/core/det_math.h instead.")
endif()

message(STATUS "no-libm check passed")
