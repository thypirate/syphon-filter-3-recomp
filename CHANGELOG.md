# Changelog

This file lists notable changes to the Syphon Filter 3 recompilation, for players and contributors.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/). No version has been released
or tagged yet: `VERSION` has said `0.1.0` since the project began, and every build so far is a test build. Until
the first release, changes are grouped by the date they landed, newest first.

Settings written as `SF3_...=value` are environment variables for test runs. Players set the same options in the
launcher.

## [Unreleased]

### Added

- **Launcher settings.** Resolution, Smooth rendering, fullscreen, VSync and every Syphon Filter 3 option
  (widescreen, camera collision, character geometry) are now set in the launcher's Display, PGXP and Mods pages.
  They replace the Windows `Play_*.cmd` files, which are gone. The polish shader now ships in `shaders/` on
  every platform.
- **Release kits.** Each tagged release publishes a Windows, Linux and macOS kit that builds the game from your
  own disc (`BUILD_FROM_DISC.txt`). See `docs/RELEASING.md`.
- **Character depth test (experimental, off by default).** Mods > Character Geometry > Character depth test
  sorts each character's polygons by depth instead of the PS1's coarse order, aimed at a gun showing through
  the leg in front of it. The scenery keeps the PS1's drawing order. Not yet confirmed to fix that case, and it can
  leave single-pixel specks where clothing folds. `SF3_CHAR_DEPTH=1` turns it on for a test run.

### Changed

- **Characters now get the same smooth geometry as the world.** In Smooth mode, characters used to keep the PS1's
  original shape because full correction opened small black holes in faces. Those holes came from the game's
  back-face test: on the PS1's whole-pixel grid, some very thin triangles look edge-on, so the game skipped them,
  while at their exact positions they face the camera. The game now runs that test on the exact positions
  ("precise culling"), so those triangles are drawn and faces stay closed. Characters therefore use full correction by default:
  they move smoothly instead of stepping a pixel at a time. To get the old look, set Mods > Character Geometry >
  Characters to Original. `PSX_PGXP_CULLING=0` turns precise culling off for comparisons.

- The game now uses a Syphon Filter 3 icon in place of the framework's generic controller icon: the chrome "3"
  from the game's logo at small sizes and the game's cover art at large sizes. This covers the Windows
  executable, the game window and taskbar, and the Linux AppImage. The source is recorded in
  `assets/ICON_SOURCE.md`.

## 2026-12-03

### Fixed

- Guns, faces and other character models no longer warp in Smooth mode. Characters keep their original PS1
  shape, and their textures are perspective-correct again.

## 2026-12-02

### Added

- **Camera wall collision.** The follow camera now stays in front of walls, rock and scenery objects instead of
  passing through them and showing the inside of buildings. It eases toward a wall instead of snapping to it, and
  it does not jump at corners. It is on by default. To get the original camera, use `Play_Original_Camera.cmd` or
  set `SF3_CAMERA_COLLISION=0`.
- **Near clipping for walls behind the camera.** Walls that pass close behind the camera, as in the Kabul alley,
  are now drawn properly. Before, they disappeared or turned into stretched stripes. This is on by default, and
  `SF3_NEAR_CLIP=0` turns it off.
- Experimental "anchored" characters (`SF3_CHAR_GEOMETRY=anchor`, `Play_Smooth_Characters.cmd`). Characters
  keep their original shape but move smoothly instead of stepping one pixel at a time. You have to turn it on
  until it has been playtested.

### Changed

- Save states made with an older build do not load in a newer one. Memory card saves still work across builds.

### Removed

- The "smooth character geometry" experiment added earlier that day was withdrawn, along with its launcher,
  because it opened holes where face parts meet. Characters use the original PS1 geometry by default.

## 2026-12-01

### Added

- **Widescreen (16:9).** The widescreen launchers (or `SF3_WIDESCREEN=16:9`) make gameplay fill a 16:9 screen.
  Walls, props and characters are drawn across the extra width. In-engine cutscene bars and fades span the full
  width. Briefings, menus and movies stay 4:3, and the HUD stays where the original put it.
- **Fast mission loads.** The mission briefing, where the game loads the level, now finishes sooner. Tokyo went
  from 6.1 s to 4.6 s on an M-series Mac, and the game sees no difference. This is on by default.
- **Smooth polish.** Smooth mode adds fine dithering, which removes the checkerboard pattern at high resolutions.
  It also adds light sharpening, a little extra clarity and a touch of colour. All of this applies to 3D only, so
  the HUD and text are untouched. `SF3_POLISH=0` turns it off.
- **Smooth with original geometry** (`SF3_GEOMETRY=0`, the `*_Smooth_OriginalGeometry*` launchers). This keeps
  Smooth's texture improvements and polish but leaves geometry exactly as on the PS1.
- The game prints which character-geometry mode it is using at startup, so you can check that your build has
  the face fix.

### Changed

- Smooth mode no longer uses a depth buffer by default, because it drew the sky inside the Costa Rica plane's
  cargo bay. Smooth now keeps the PS1's draw order. The depth buffer remains as an experimental option
  (`SF3_DEPTH=on`, or the Playtest launcher).
- Widescreen is 16:9 only. Ultrawide (21:9) was removed because it showed holes behind stairwell walls that the
  original game never draws.

### Fixed

- Black chunks of wall and missing objects or characters at the edges of the widescreen view.
- Faces no longer split into thin slivers in Smooth mode, in cutscenes (the Tokyo phone call) or in gameplay.
  Characters use the PS1's own vertex positions, while walls, floors and props keep the sub-pixel correction.

## 2026-11-30

### Added

- `Playtest.cmd`: one Windows launcher that asks for the resolution (1080p or 1440p) and the mode (Classic,
  Smooth or the experimental options) instead of needing a separate shortcut for each.

### Changed

- `HOW_TO_RUN.txt` explains the Classic and Smooth modes in general terms instead of with playtest-only notes.
- Contributors: `AGENTS.md` now holds a short, tool-neutral guide for coding agents.

## 2026-11-29

### Added

- **The game boots and plays natively.** The recompiled game boots with a real SCPH-1001 BIOS, plays the intro,
  reaches the title screen and plays the Tokyo mission.
- **Level code runs natively.** Mission and menu code that the game loads from disc is compiled ahead of time
  instead of being interpreted. Two fixes in the psxrecomp framework fork made this work. The game's renderer
  also runs natively, including the change the game makes to it at runtime.
- **720p at a steady 60 fps.** With vsync off and late input polling, input lag drops by about 7 ms.
- Support for two controllers.
- **Analog controller.** The left stick works, and the controller is locked in analog mode because the game never
  switches it over. A 20% deadzone stops a worn stick from drifting.
- **Windows package.** Launchers for 720p, 1080p and 1440p, windowed or borderless fullscreen.
- **Smooth mode** (the `*_Smooth*` launchers). Geometry no longer wobbles and textures no longer swim, using
  sub-pixel vertex positions (PGXP) and perspective-correct, stably filtered textures. It covers about 95% of the
  Tokyo lobby's triangles at 60 fps. The other launchers render like the original.
- Contributors: tools that compare the port against the Beetle PSX emulator. They can run the same input on both,
  compare game states, screenshots, RAM and CD commands, and measure timing frame by frame. There are also
  instructions for cross-building the Windows x64 version on macOS, a local `scripts/play_720p.sh`, and a
  controller remapping script.

### Fixed

- The intro movie plays. Before, it was skipped, and the title menu then ignored input.

### Changed

- The README says the port is an experimental work in progress (only Tokyo has been played through), explains
  that you need your own disc and BIOS, and says that AI tools helped develop it.
- Contributors: the psxrecomp framework submodule now points at the
  [thypirate/psxrecomp](https://github.com/thypirate/psxrecomp) fork, which carries this game's fixes. The
  recompiled game code (`generated/`) is built locally from your own disc and is never committed.

## 2026-11-28

### Added

- Project created from the psxrecomp New Project Layout at version `0.1.0`.
- Contributors: disc extraction and probing tools, a PS-X EXE to ELF converter for reverse engineering, and the
  first findings about how the game loads its code overlays and levels.
