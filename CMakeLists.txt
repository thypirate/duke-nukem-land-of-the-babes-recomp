cmake_minimum_required(VERSION 3.20)
set(PSXRECOMP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/psxrecomp" CACHE PATH
    "Path to psxrecomp")
if(NOT EXISTS "${PSXRECOMP_ROOT}/runtime/runtime.cmake")
    message(FATAL_ERROR
        "PSXRecomp runtime is missing: ${PSXRECOMP_ROOT}/runtime/runtime.cmake\n"
        "This project expects the psxrecomp framework checkout at ${PSXRECOMP_ROOT}.\n"
        "Run: git submodule update --init --recursive\n"
        "If psxrecomp/ is not a submodule, set -DPSXRECOMP_ROOT=<path-to-psxrecomp>.")
endif()

project(Duke_Nukem_Land_of_the_Babes LANGUAGES C CXX)

option(DNLB_SETUP_HOST "Build the setup launcher (no game C; first-run generate + rebuild wizard)" OFF)
include("${CMAKE_CURRENT_SOURCE_DIR}/port-common/cmake/port_setup.cmake")
psx_port_setup(DNLB_SETUP_HOST DukeNukemLOTB)

# Faster paths for the translated game code: about 6 to 7 % less CPU time per picture (level 11 needs it), with the same
# memory writes in every frame as without them. All three are off by default in the framework, and all three are part of
# the savestate format. A compiler without guaranteed tail calls leaves the third one out by itself.
# They need the generated game C, so the setup build without it leaves them off. FORCE, because that first configure
# would otherwise keep them off in the cache. To compare without them: -DDNLB_FAST_CODE=OFF.
option(DNLB_FAST_CODE "Use the framework's faster paths for the game code" ON)
set(_dnlb_fast OFF)
if(DNLB_FAST_CODE AND NOT DNLB_SETUP_HOST AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/generated/SLUS_010.02_dispatch.c")
    set(_dnlb_fast ON)
endif()
foreach(_switch PSX_DIRECT_GUEST_MEMORY PSX_NATIVE_STATIC_CALLS PSX_NATIVE_TAIL_CHAINS)
    set(${_switch} ${_dnlb_fast} CACHE BOOL "Set by DNLB_FAST_CODE" FORCE)
endforeach()
include("${PSXRECOMP_ROOT}/runtime/runtime.cmake")

# Let the framework stage the catalog alongside its built-in packages.
set(PSX_PRELOADED_MODS "${CMAKE_CURRENT_SOURCE_DIR}/mods/preloaded")
if(NOT IS_DIRECTORY "${PSX_PRELOADED_MODS}")
    set(PSX_PRELOADED_MODS "NONE")
endif()

psxrecomp_add_game_runtime(psx-runtime
    PRELOADED_MODS_DIR "${PSX_PRELOADED_MODS}"
    # Setup launcher only: its exe name and the setup wizard (psx_port_setup, above).
    ${PSX_PORT_SETUP_ARGS}
    WINDOW_TITLE "Duke Nukem Land of the Babes Recompiled"
    DEFAULT_GAME_CONFIG_PATH "game.toml"
    # Player count and PGXP affect save state compatibility.
    MAX_PLAYERS 2
    PGXP
    # No LAUNCHER_BOXART: the launcher ships no cover art and draws its placeholder.
    APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/psxrecomp.ico"
    # Game C from psxrecomp_cli.py generate: local only, never committed (it is derived from the disc).
    # -DPSXRECOMP_REQUIRE_GAME_C=ON makes a checkout without it fail instead of building a setup host.
    GEN_MARKER "generated/SLUS_010.02_dispatch.c"
    GEN_FULL_GLOB "generated/SLUS_010.02_full_*.c"
    # The code overlays (ZOVR/*.OVR), compiled ahead of time from aot/overlays.json by generate. Local only as well.
    GAME_OVERLAY_STATIC_C "${CMAKE_CURRENT_SOURCE_DIR}/generated/overlays_static.c"
    # Hook addresses live in game.toml and options in mods/preloaded/packages.
    EXTRAS_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/dnlb_smooth.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/dnlb_widescreen.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/dnlb_near_clip.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/dnlb_geometry.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/dnlb_camera.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/dnlb_full_models.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/dnlb_climb.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/dnlb_response.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/dnlb_select.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/dnlb_game_menu.c"
)

# Stage game.toml, game_options.toml and HOW_TO_RUN.txt next to the exe for direct starts from the build folder.
psx_port_stage_configs(psx-runtime)

# The in-game menu, save states and launcher in Duke style, drawn by the shared code (port-common/menu, MIT; the font is
# Michroma, SIL OFL). src/dnlb_game_menu.c hands it to recomp-ui.
include("${CMAKE_CURRENT_SOURCE_DIR}/port-common/cmake/menu.cmake")
psx_port_add_menu_look(psx-runtime duke_nukem michroma)
