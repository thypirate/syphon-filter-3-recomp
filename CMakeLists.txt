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

project(SyphonFilter3Recomp LANGUAGES C CXX)

# The launcher, the setup launcher (SyphonFilter3.exe in the Windows build kit, codegen_setup.c) and the kit's
# compiled cache: the same steps in every port, explained in port-common/cmake/port_setup.cmake.
option(SF3_SETUP_HOST "Build the setup launcher (no game C; first-run generate + rebuild wizard)" OFF)
include("${CMAKE_CURRENT_SOURCE_DIR}/port-common/cmake/port_setup.cmake")
psx_port_setup(SF3_SETUP_HOST SyphonFilter3)
include("${PSXRECOMP_ROOT}/runtime/runtime.cmake")

# PGXP hook flavor: sub-pixel vertex positions, perspective-correct textures and the PGXP depth buffer
# become available ([video] geometry_correction / perspective_texturing, player PGXP settings). The
# generated/ C (from psxrecomp_cli.py generate) already carries the PGXP_*() hook sites, so only the compile
# define changes.
# ON by default: every player build and package is this flavor; -DSF3_PGXP=OFF only for a plain test build.
option(SF3_PGXP "Build the runtime as the PGXP hook flavor" ON)
set(_SF3_PGXP_ARG "")
if(SF3_PGXP)
    set(_SF3_PGXP_ARG PGXP)
endif()

psxrecomp_add_game_runtime(psx-runtime
    ${_SF3_PGXP_ARG}
    # The release version is the VERSION file next to this one, which the framework reads by itself
    # (docs/RELEASING.md, "Versions").
    #
    # This project's own mod catalog. The FRAMEWORK stages it -- together with its
    # builtin psx.* packages -- into <exe-dir>/mods/bundled, and refuses to
    # configure if a catalog exists here but is not declared. Shared Internal
    # Resolution is included even with a builtin allowlist, enabled at 4x on fresh
    # profiles, with 1x..32x choices; do not supply a title-local copy of that id.
    # Never copy the catalog by hand: five titles did, and framework 4cc04be3's rename of the staged
    # directory broke all five silently (bead beads-eio.3.101).
    PRELOADED_MODS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/mods/preloaded"
    # Setup launcher only: its exe name and the setup wizard (psx_port_setup, above).
    ${PSX_PORT_SETUP_ARGS}
    WINDOW_TITLE "SyphonFilter3 Recompiled"
    DEFAULT_GAME_CONFIG_PATH "game.toml"
    MAX_PLAYERS 2
    # No LAUNCHER_BOXART: the launcher ships no cover art. Players can add their own in
    # build-release/artwork/SCUS-94640/ (assets/ICON_SOURCE.md).
    APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/psxrecomp.ico"
    # Game C that psxrecomp_cli.py generate writes from the disc (generated/ is gitignored, never committed).
    # Game builds (scripts/test_build.sh) configure with -DPSXRECOMP_REQUIRE_GAME_C=ON so a checkout without it
    # fails instead of building a setup host.
    GEN_MARKER "generated/SCUS_946.40_dispatch.c"
    GEN_FULL_GLOB "generated/SCUS_946.40_full_*.c"
    GAME_OVERLAY_STATIC_C "${CMAKE_CURRENT_SOURCE_DIR}/generated/overlays_static.c"
    EXTRAS_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_game_menu.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_widescreen.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_character_geometry.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_camera_collision.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_near_clip.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_distant_characters.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_scene.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_right_stick_camera.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_mouse_aim.c"
)

# Stage game.toml, game_options.toml and HOW_TO_RUN.txt next to the exe for direct build/ launches.
psx_port_stage_configs(psx-runtime)

# Stage the post-effect presets: game.toml's [video] post_shader names shaders/polish.pfx and the launcher's Display >
# Post-effect preset list is every shaders/*.pfx, both under the game root (this folder in a checkout or a kit, as the
# runtime walks up from build-*/ to the first folder with CMakeLists.txt). The presets are shared with the other
# ports (port-common/shaders, submodule thypirate/psx-port-common): the step copies them into shaders/ here (untracked,
# .gitignore) and next to the exe; a file of the same name committed in shaders/ (none today) is this game's own.
include("${CMAKE_CURRENT_SOURCE_DIR}/port-common/cmake/stage_shaders.cmake")
psx_port_stage_shaders(psx-runtime)

# Enhancements whose code is shared by the Syphon Filter ports (port-common/sf-engine, MIT): each src/sfN_<module>.c
# here holds only this game's table (hook sites, offsets, names) and passes it to the shared module.
include("${CMAKE_CURRENT_SOURCE_DIR}/port-common/cmake/sf_engine.cmake")
psx_port_add_sf_engine(psx-runtime character_geometry widescreen mouse_aim right_stick_camera)

# The in-game menu's drawing, shared by the Syphon Filter ports (port-common/menu, MIT; the font is Michroma, SIL OFL).
# src/sf3_game_menu.c hands it to recomp-ui, which keeps the rows, the input and the settings.
include("${CMAKE_CURRENT_SOURCE_DIR}/port-common/cmake/menu.cmake")
psx_port_add_menu_look(psx-runtime syphon_filter michroma)
