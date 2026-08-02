add_executable(footie_game main.cpp)

target_link_libraries(footie_game
    PRIVATE footie_render footie_audio footie_script footie_net footie_common_flags
)

# Development builds read tuning, mods and assets straight from the source tree,
# so an edit is live in the running game — that loop is most of how this thing
# gets tuned.
#
# A packaged build must not. Baking an absolute path from the build machine into
# a binary somebody else runs is at best useless and at worst quietly wrong: it is
# tried first, so a developer's own copy would shadow the content shipped beside
# the executable, and the game would look perfectly fine on the one machine where
# it proves nothing. FOOTIE_PORTABLE leaves the compiled-in paths empty and lets
# the search start where a shipped build should start — next to the binary.
if(FOOTIE_PORTABLE)
    target_compile_definitions(footie_game
        PRIVATE FOOTIE_TUNING_DIR=""
        PRIVATE FOOTIE_MODS_DIR=""
        PRIVATE FOOTIE_ASSETS_DIR=""
    )
else()
    target_compile_definitions(footie_game
        PRIVATE FOOTIE_TUNING_DIR="${CMAKE_SOURCE_DIR}/tuning"
        PRIVATE FOOTIE_MODS_DIR="${CMAKE_SOURCE_DIR}/mods"
        PRIVATE FOOTIE_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets"
    )
endif()

add_dependencies(footie_game footie_build_id)
target_include_directories(footie_game PRIVATE ${CMAKE_BINARY_DIR}/generated)

set_target_properties(footie_game PROPERTIES OUTPUT_NAME footie)

# The community gamepad-mapping database, pinned. GLFW only reports buttons for
# controllers whose GUID it has a mapping for, and the copy raylib vendors is
# frozen at whatever it shipped with — so a pad on a newer driver (wireless
# Xbox via xpadneo is the classic) sits in evdev looking healthy while every
# button reads dead. The game loads this file at startup through
# SetGamepadMappings, which is additive: unknown pads gain mappings, known pads
# keep working, and a missing file costs nothing but the fix.
set(FOOTIE_GCDB_COMMIT 92580540a27913da37a34cfcc006f973d471c081)
set(FOOTIE_GCDB_SHA256 6bb4cab168b7e2fa38c3978ae03fde05bdbc051a28953d50534b235f8103151a)
file(DOWNLOAD
    "https://raw.githubusercontent.com/mdqinc/SDL_GameControllerDB/${FOOTIE_GCDB_COMMIT}/gamecontrollerdb.txt"
    "${CMAKE_CURRENT_BINARY_DIR}/gamecontrollerdb.txt"
    EXPECTED_HASH SHA256=${FOOTIE_GCDB_SHA256}
    STATUS gcdb_status)
list(GET gcdb_status 0 gcdb_code)
if(NOT gcdb_code EQUAL 0)
    message(WARNING "gamecontrollerdb.txt not fetched (offline?) — unknown pads "
                    "will not map until it sits beside the game binary")
endif()

# The layout screenshot tool: the menu and the lobby drawn at the window sizes
# players use, written out as PNGs. What lets a headless development box answer
# "does the third column fit at 1024 wide" with a picture instead of a guess —
# see tools/layout_shot.cpp. Not installed and not packaged; it is an instrument.
add_executable(footie_layout_shot ../tools/layout_shot.cpp)
target_link_libraries(footie_layout_shot
    PRIVATE footie_render footie_net footie_script footie_common_flags
)
target_compile_definitions(footie_layout_shot
    PRIVATE FOOTIE_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets"
    PRIVATE FOOTIE_MODS_DIR="${CMAKE_SOURCE_DIR}/mods"
    PRIVATE FOOTIE_TUNING_DIR="${CMAKE_SOURCE_DIR}/tuning")
