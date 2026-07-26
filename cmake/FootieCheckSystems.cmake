# Fails the build if any sysXxx(World&) is defined more than once across
# engine/sim/src. Two definitions in one static library is an ODR violation that
# links silently, and if the linker picks a leftover stub the real system becomes
# dead code that still looks like it is running.

cmake_policy(SET CMP0057 NEW)  # IN_LIST, needed when run via cmake -P

file(GLOB sim_sources "${SIM_SRC_DIR}/*.cpp")

set(seen "")
set(duplicates "")

foreach(source IN LISTS sim_sources)
    # Not anchored to column zero: a definition inside a namespace block, or one
    # a formatter has indented, is just as much of a duplicate.
    file(STRINGS "${source}" definitions REGEX "void +sys[A-Za-z]+ *\\(World")
    foreach(definition IN LISTS definitions)
        string(REGEX MATCH "sys[A-Za-z]+" name "${definition}")
        if(name)
            if(name IN_LIST seen)
                list(APPEND duplicates "${name}")
            else()
                list(APPEND seen "${name}")
            endif()
        endif()
    endforeach()
endforeach()

if(duplicates)
    list(REMOVE_DUPLICATES duplicates)
    string(REPLACE ";" ", " pretty "${duplicates}")
    message(FATAL_ERROR
        "Simulation system(s) defined more than once: ${pretty}\n"
        "A leftover stub in systems.cpp will silently win over the real "
        "implementation. Delete the stub.")
endif()
