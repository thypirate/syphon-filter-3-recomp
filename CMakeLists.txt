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

# --- Opt-in product surfaces (OFF by default in the framework) -------------
# The shared recomp-ui Dear ImGui launcher is where players pick settings: Display and PGXP pages (internal
# resolution, Smooth rendering), Fullscreen/VSync, and the Mods panel with each sf3.* package's options
# (widescreen aspect, camera collision, character geometry). It is built from the recomp-ui checkout at the repo
# root (submodule), or from -DRECOMP_UI_ROOT=<checkout>. Without one the game boots straight in and settings
# come only from game.toml, settings.toml and env vars.
# The wizard (WIZARD_CMAKE_BLOCK / ENABLE_SETUP_WIZARD) is the first-run disc
# picker; releases are compiled from the committed generated/ C, so it never
# needs to generate or rebuild anything on a player's machine.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/recomp-ui/recomp_ui.cmake" OR
   (RECOMP_UI_ROOT AND EXISTS "${RECOMP_UI_ROOT}/recomp_ui.cmake"))
    set(PSX_RECOMP_UI ON CACHE BOOL "Build the recomp-ui launcher" FORCE)
else()
    message(WARNING "No recomp-ui checkout (recomp-ui/ or -DRECOMP_UI_ROOT): building WITHOUT the launcher")
    set(PSX_RECOMP_UI OFF CACHE BOOL "No recomp-ui checkout" FORCE)
endif()
# Full netplay UI — enable after adding recomp-ui + testing:
# if(EXISTS "${PSXRECOMP_ROOT}/lib/recomp-net/CMakeLists.txt")
#     set(PSX_NETPLAY ON CACHE BOOL "…" FORCE)
# endif()
# Setup launcher (-DSF3_SETUP_HOST=ON): the runtime without any game or BIOS C, plus the first-run setup wizard
# (codegen_setup.c). The Windows build kit ships it as SyphonFilter3.exe at the kit root: on first start
# it asks for the player's disc (and an optional SCPH-1001 dump; OpenBIOS otherwise), generates the game C, builds
# build-release/ with the kit's flavor, and from then on forwards to that exe. It holds none of the game's code.
option(SF3_SETUP_HOST "Build the setup launcher (no game C; first-run generate + rebuild wizard)" OFF)
if(SF3_SETUP_HOST)
    set(PSXRECOMP_FORCE_SETUP_HOST ON CACHE BOOL "Setup host: link no game C" FORCE)
    set(PSX_SETUP_WIZARD ON CACHE BOOL "Advertise first-run setup wizard + Generate & rebuild in recomp-ui" FORCE)
endif()
# Build kit: the Windows kit ships kit-cache/ccache (scripts/build_kit_cache.sh), every framework object (runtime,
# launcher, shared cores, third-party libraries, OpenBIOS) compiled with the kit's flags, so a player's first build
# compiles little more than the game C. A checkout has none; -DPSXRECOMP_CCACHE_SEED_DIR= turns it off.
if(NOT DEFINED PSXRECOMP_CCACHE_SEED_DIR AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/kit-cache/ccache")
    set(PSXRECOMP_CCACHE_SEED_DIR "kit-cache/ccache" CACHE PATH "ccache directory shipped with the build kit")
endif()
include("${PSXRECOMP_ROOT}/runtime/runtime.cmake")

# This project's own mod catalog. The FRAMEWORK stages it -- together with its
# builtin psx.* packages -- into <exe-dir>/mods/bundled, and refuses to
# configure if a catalog exists here but is not declared. Shared Internal
# Resolution is included even with a builtin allowlist, enabled at 4x on fresh
# profiles, with 1x..32x choices; do not supply a title-local copy of that id.
# Never copy the catalog by hand: five titles did, and framework 4cc04be3's rename of the staged
# directory broke all five silently (bead beads-eio.3.101).
set(PSX_PRELOADED_MODS "${CMAKE_CURRENT_SOURCE_DIR}/mods/preloaded")
if(NOT IS_DIRECTORY "${PSX_PRELOADED_MODS}")
    set(PSX_PRELOADED_MODS "NONE")
endif()

# PGXP hook flavor: sub-pixel vertex positions, perspective-correct textures and the PGXP depth buffer
# become available ([video] geometry_correction / perspective_texturing, player PGXP settings). The
# committed generated/ C already carries the PGXP_*() hook sites, so only the compile define changes.
# ON by default: every player build and package is this flavor; -DSF3_PGXP=OFF only for a plain test build.
option(SF3_PGXP "Build the runtime as the PGXP hook flavor" ON)
set(_SF3_PGXP_ARG "")
if(SF3_PGXP)
    set(_SF3_PGXP_ARG PGXP)
endif()

# Release version: scripts/version.sh (SemVer from the commit subjects, docs/RELEASING.md) when git can run it,
# else the VERSION file (source kits without .git). The framework takes it as the VERSION_FILE: a Release build
# without -DPSX_GAME_VERSION uses it, and a PSX_GAME_VERSION that differs from it (a sticky cache) is warned about.
set(_SF3_VERSION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
if(WIN32)
    find_program(SF3_BASH bash PATHS "$ENV{ProgramFiles}/Git/bin" NO_DEFAULT_PATH)
endif()
find_program(SF3_BASH bash)
# Not System32's bash.exe: that is WSL, which has no view of this checkout's git.
if(SF3_BASH AND NOT SF3_BASH MATCHES "[Ss]ystem32" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
    execute_process(COMMAND "${SF3_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/version.sh"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE _sf3_version OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _sf3_version_rc ERROR_QUIET)
    if(_sf3_version_rc EQUAL 0 AND _sf3_version MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
        set(_SF3_VERSION_FILE "${CMAKE_CURRENT_BINARY_DIR}/sf3_version.txt")
        file(WRITE "${_SF3_VERSION_FILE}" "${_sf3_version}\n")
    endif()
endif()

set(_SF3_SETUP_ARGS "")
if(SF3_SETUP_HOST)
    # SyphonFilter3.exe, never the game's SyphonFilter3_Recompiled name: the release checks refuse that name in a
    # kit, and the launcher must not be mistaken for the game it builds into build-release/.
    set(_SF3_SETUP_ARGS EXE_NAME SyphonFilter3
        ENABLE_SETUP_WIZARD CODEGEN_SETUP_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/codegen_setup.c")
endif()

psxrecomp_add_game_runtime(psx-runtime
    ${_SF3_PGXP_ARG}
    VERSION_FILE "${_SF3_VERSION_FILE}"
    PRELOADED_MODS_DIR "${PSX_PRELOADED_MODS}"
    # ENABLE_NETPLAY_IF_PRESENT
    # NETPLAY_LOBBY_URL "ws://netplay.retcomm.net:8765"
    # Setup launcher only: ENABLE_SETUP_WIZARD + CODEGEN_SETUP_SOURCES (set above SF3_SETUP_HOST).
    ${_SF3_SETUP_ARGS}
    WINDOW_TITLE "SyphonFilter3 Recompiled"
    DEFAULT_GAME_CONFIG_PATH "game.toml"
    MAX_PLAYERS 2
    # No LAUNCHER_BOXART: the launcher ships no cover art. Players can add their own in
    # build-release/artwork/SCUS-94640/ (assets/ICON_SOURCE.md).
    APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/psxrecomp.ico"
    # Committed game C (psxrecomp_cli.py generate; git add generated). Release
    # CI configures with -DPSXRECOMP_REQUIRE_GAME_C=ON so a checkout without
    # it fails instead of building a setup host.
    GEN_MARKER "generated/SCUS_946.40_dispatch.c"
    GEN_FULL_GLOB "generated/SCUS_946.40_full_*.c"
    GAME_OVERLAY_STATIC_C "${CMAKE_CURRENT_SOURCE_DIR}/generated/overlays_static.c"
    EXTRAS_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_fast_loading.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_widescreen.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_character_geometry.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_camera_collision.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_near_clip.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_draw_distance.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_scene.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_right_stick_camera.c"
                   "${CMAKE_CURRENT_SOURCE_DIR}/src/sf3_mouse_aim.c"
)

# Stage runtime configs next to the exe for direct build/ launches. Only copy
# files that exist — never fail POST_BUILD when game_options.toml is absent.
foreach(_PSX_RUNTIME_CONFIG game.toml game_options.toml)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_PSX_RUNTIME_CONFIG}")
        add_custom_command(TARGET psx-runtime POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/${_PSX_RUNTIME_CONFIG}"
                "$<TARGET_FILE_DIR:psx-runtime>/${_PSX_RUNTIME_CONFIG}"
            COMMENT "Staging ${_PSX_RUNTIME_CONFIG}"
            VERBATIM)
    endif()
endforeach()

# Stage the post-effect presets: game.toml's [video] post_shader names shaders/polish.pfx and the launcher's Display >
# Post-effect preset list is every shaders/*.pfx, both under the game root (this folder in a checkout or a kit, as the
# runtime walks up from build-*/ to the first folder with CMakeLists.txt). The presets are shared with the other
# ports (port-common/shaders, submodule thypirate/psx-port-common): the step copies them into shaders/ here (untracked,
# .gitignore) and next to the exe; a file of the same name committed in shaders/ (none today) is this game's own.
include("${CMAKE_CURRENT_SOURCE_DIR}/port-common/cmake/stage_shaders.cmake")
psx_port_stage_shaders(psx-runtime)
