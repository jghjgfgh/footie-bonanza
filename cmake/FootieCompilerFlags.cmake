# Shared compiler configuration.
#
# footie_common_flags   — warnings etc. for every target we own.
# footie_determinism    — floating-point constraints REQUIRED on engine/sim and
#                         anything it pulls into the tick. See DESIGN.md 3.5 rule 5:
#                         no fast-math, no FP contraction, ever, in simulation code.
#                         Violating this silently breaks replays and (Phase 8) netplay.

add_library(footie_common_flags INTERFACE)
add_library(footie_determinism INTERFACE)

if(MSVC)
    target_compile_options(footie_common_flags INTERFACE
        /W4 /permissive- /Zc:preprocessor /utf-8
        /wd4324  # structure padded due to alignment specifier — intentional in components
    )
    if(FOOTIE_WERROR)
        target_compile_options(footie_common_flags INTERFACE /WX)
    endif()
    target_compile_options(footie_determinism INTERFACE /fp:precise /fp:except-)
else()
    target_compile_options(footie_common_flags INTERFACE
        -Wall -Wextra -Wpedantic -Wshadow
    )
    if(FOOTIE_STRICT_WARNINGS)
        target_compile_options(footie_common_flags INTERFACE
            -Wconversion -Wsign-conversion -Wold-style-cast
        )
    endif()
    if(FOOTIE_WERROR)
        target_compile_options(footie_common_flags INTERFACE -Werror)
    endif()
    # -ffp-contract=off stops the compiler fusing a*b+c into an FMA, which would
    # produce different results per architecture and per optimisation level.
    target_compile_options(footie_determinism INTERFACE
        -ffp-contract=off -fno-fast-math
    )
endif()

# Guard against anyone slipping fast-math into the build via CMAKE_CXX_FLAGS.
if(CMAKE_CXX_FLAGS MATCHES "fast-math|/fp:fast")
    message(FATAL_ERROR
        "fast-math detected in CMAKE_CXX_FLAGS. This breaks simulation determinism "
        "(DESIGN.md 3.5). Remove it.")
endif()
