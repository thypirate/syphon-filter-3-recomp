# Changelog

This file lists notable changes to the Syphon Filter 3 recompilation, for players and contributors.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/). Versions follow
[Semantic Versioning](https://semver.org); the `VERSION` file holds the current one, set by each release's
`chore: release X.Y.Z` commit (see `docs/RELEASING.md`). Releases are on the GitHub Releases page; the first was v0.4.8. Changes from
before v0.4.8 are grouped by the date they landed, newest first.

Settings written as `SF3_...=value` are environment variables for test runs. Players set the same options in the
launcher.

## [Unreleased]

### Added

- **New in-game menu.** F10, Ctrl+L, or Select + L3 on a controller now opens a full menu in the game's own style: metal
  frame, grid and scope, drawn for this port in coarse pixels. Five pages: Display (fullscreen, window size, scanlines, smoothing, dithering),
  Graphics (renderer, internal resolution, PGXP, antialiasing, CRT filter), Audio (volume), Game (Smooth Motion, picture
  shape and steady geometry)
  and System (pause, restart, return to the launcher, quit). L1 and R1 change page, and the mouse works too. Changes are
  saved and show in the launcher. Some settings restart the game when the menu closes, and the menu says so: save first.
  The menu needs the OpenGL renderer; the others keep the small one.
- **Save states screen in the same style.** F7 shows the slots in the menu's metal frame, with the selected slot's
  picture in the scope window. The keys and buttons are the same as before.
- **Launcher in the same style.** The launcher, its settings and the first-start setup that builds the game from your
  disc use the menu's frame, grid, colours and font. Everything is where it was.

### Fixed

- **Smooth Motion no longer switches off after a load.** When the game was running late just as a fast load began, it could
  go on counting as late afterwards. No in-between frames were drawn, and the game stayed at 20 fps until you paused it
  or loaded again.
- **Smooth Motion works again at very high resolutions.** Above 16x the original resolution, for example 4K with 2x
  supersampling or 8K, it switched itself off without a message and the game ran at 20 fps. The in-between frames are
  now drawn there too, as many as the graphics card has time for.
- **Where saves live.** `BUILD_FROM_DISC.txt` and the last line `build_from_disc.sh` prints said saves live in
  `build-release/`. Memory cards and save states are in `saves/` at the top of the kit; `build-release/` holds the
  settings.
- **Smooth Motion in two-player split screen with widescreen.** In 16:9 or a wider view the split screen stayed at
  the game's 20 fps: no in-between frames were drawn (4:3 was not affected). Both players' views move at 60 fps
  again.
- **No more torn shapes on the radar and stray bars under ARMOR with Smooth Motion.** When an enemy turned, their red
  view cone on the radar was drawn torn for two in-between frames. When the DANGER or target bar appeared, a coloured
  bar slid down to it from the ARMOR bar. Such pieces now change with the game's own frames.
- **Radar markers stay whole, and HUD bars and letters no longer slide in from elsewhere, with Smooth Motion.** Small
  markers that moved on the radar were now and then drawn torn, and a new white marker could show as a star. When the
  list of bars changed, the DANGER or target bar slid up into the place of HEALTH, and single letters slid out of another
  word. Subtitles that changed their text could do the same. A marker now moves in one piece, a letter moves only with
  its word, and a bar changes place at once.
- **No more flash of the scene on a black screen, and no HUD blink, with Smooth Motion.** Now and then two in-between
  frames were drawn without the game's last layers: the HUD, or the black of a fade. While a level's opening scene was
  being skipped in Kabul, the scene flashed up on the black screen.
- **Player 2's half no longer goes black in two-player split screen with Smooth Motion.** While both players moved, the
  right half was now and then black for two in-between frames, or cut off at its right edge in a wide view. In heavy
  scenes both halves also dropped to the game's 20 fps for a moment. Both halves now stay complete and smooth.
- **No more broken pictures at a camera cut with Smooth Motion.** When the view jumped to another camera in the same
  place, for example after a failed mission in Kabul or between two shots of a level's opening scene, two in-between
  frames showed a torn view from between the two cameras. The old view now stays until the game shows the new one.
- **The pause fade covers the whole picture in two-player split screen with widescreen.** In 16:9 or a wider view only
  the middle of the picture went dark on pause. The left and right edges kept showing the arena until the menu opened.
  Each player's half now fades out to its own edge.

### Changed

- **Fast Mission Loads has been removed.** It did not make mission loads measurably faster.
- **The experimental Anchored and Smooth character modes are gone.** Corrected remains the default. If you used Original,
  choose it again once under Mods > Character Geometry > Characters.
- **No folder window after a build.** When the Windows build finishes, the game's folder no longer opens in Explorer.
  The build window still shows where the game is.

- **Framework updated to PSXRecomp 12a19be4.** When the game writes the same display mode again (most games do it
  every frame), the renderer no longer stops to wait for the game. Test runs: injected debug input now hands Player 1
  back as a neutral pad when it ends, so a held direction no longer carries into a savestate. Quitting the game no
  longer writes a freeze report. Reading the disc right after the game pauses it now takes as long as on a console.
  Builds with the Vulkan renderer now follow the dithering setting there too; OpenGL draws the same picture as before.

- **Options are read with the framework's helpers.** The game reads its launcher options through PSXRecomp's shared
  option helpers instead of its own copies of the same code. Every option does what it did before. For test runs,
  `SF3_WIDESCREEN` now takes the same values as the other ports: `16_9`, `16:9`, `21_9` or `fit`.

- **Colour presets come from a shared repository.** The eight post-effect files (Polish, Vivid, Cinematic, Crisp)
  now live in [psx-port-common](https://github.com/thypirate/psx-port-common), MIT, a submodule at `port-common/`.
  The build copies them into `shaders/`, and kits ship them there as before. The presets look the same.
  `git submodule update --init --recursive` fetches it.

- **Engine enhancements come from a shared source.** Character geometry, widescreen, near clip, mouse aim and the
  right-stick camera now use one shared copy in [psx-port-common](https://github.com/thypirate/psx-port-common)
  (`port-common/sf-engine/`, the modules this game uses); this repository keeps only the game's own table of
  addresses and values. The mod manifests are written from shared templates (`port-common/tools/sf_manifests.py`,
  values in `mods/preloaded/sf_engine_manifests.toml`). Every option does what it did before.

- **Release kits come from the shared pipeline in psx-port-common.** The kit scripts, the player scripts (`Build_From_Disc.cmd`, `build_from_disc.sh`, `play.sh`) and the release workflow are now one shared copy; this port keeps only its values in `packaging/port.env`. The player scripts pick up fixes the other ports already had: `Build_From_Disc.cmd` takes its arguments in any order, `build_from_disc.sh` also takes `--bios=`, `--disc` and `--disc=`, and `play.sh` takes `--bios` and resolves relative paths. The kit no longer carries unused library tests and the PS2 pad picture, like the other ports' kits.

- **Unused developer debug commands removed from the scene module.** Scene debug subcommands and counters that no test script used are gone, along with the per-frame bookkeeping they needed. No change in play; the commands the test scripts use reply as before.

- **Part of the Smooth Motion code is now shared with the other ports.** The functions of the scene module that are
  the same in all four games, or differ in a line or two, moved to `port-common/smooth-motion/`. No change in play: the
  compiler makes the same machine code for the module as before.

- **Unused A/B test switches are gone from the Smooth Motion code.** They only compared a fix with the picture before it,
  and nothing used them any more: the environment variables `SF3_CLIP_BOX`, `SF3_WELD`, `SF3_RESHOW` and
  `SF3_FIELD_FAR`, and the `sf3_scene` debug subcommands `w0/w1`, `f0/f1`, `o0/o1`, `ap0/ap1`, `g0/g1`, `n0/n1`,
  `weld0/weld1`, `far0/far1`, `reshow0/reshow1` and the on/off forms of `spin`. No change in play: the fixes stay on, and
  the status replies `weld`, `far`, `reshow`, `gone` and `spin` read as before.

- **Camera collision code is shared.** The camera wall-collision helpers now come from
  `port-common/sf-engine/sf_camera_collision.h`; play behaviour is unchanged. Unused smoothing modes are
  no longer part of this module.

- **No console logo in the launcher.** The launcher no longer shows the PlayStation shapes next to the game title, and
  the build kit no longer carries official box art, disc art or console logos for other consoles.

## [1.3.1] - 2026-12-23

### Added

- **RecompLauncher support.** Every build kit has a `recomplauncher.json` at the top, so
  [RecompLauncher](https://recomplauncher.com) can set the game up: it asks for your disc, builds the game from it
  once (10 to 30 minutes) and starts it. On Linux and macOS it starts the kit's new `play.sh`, which also works by
  hand: `./play.sh --disc "/path/to/Syphon Filter 3 (USA).cue"` builds the game on its first start, then plays; later
  starts play at once, and a failed build stops before the game.

### Fixed

- **No more short freeze the first time new game code runs (Windows).** On a fresh install, and again after each
  update, the game compiles code it has not seen before in the background, a few times in the first levels. Starting
  that compiler ran on the game's own thread, and on Windows the start alone could take a quarter of a second or
  more, so the game froze for a moment and the sound could cut out. The game now starts the compiler from a
  background thread and does not wait for it.

## [1.1.0] - 2026-12-22

### Added

- **Story movies at full width in widescreen.** The movies are 2:1 pictures, but the wide view kept them inside a 4:3
  screen, with black bars on all four sides. They now grow to the width of the screen, uncropped and unstretched: at
  2560x1440 the picture goes from 1920x960 to 2560x1280. At 21:9 they fill the height. Logos, the title and the 4:3
  aspect are unchanged. "Movies in widescreen" in the Widescreen options brings the original size back
  (`SF3_MOVIE_FIT=original` for a test run).

### Fixed

- **Dark lines across faces in close-ups.** In the Tokyo hotel, as the clerk talks to Gabe, thin dark lines
  crossed his forehead and cheek. The seam weld, made to close slivers between a face's parts, also joined corners of
  different parts that land on the same pixel at the same depth, such as the forelock and the forehead. It is off by
  default now: precise culling already closes those slivers, and the seam view finds no new gaps on any level without
  it. "Weld seams" in the Character Geometry options turns it back on (`PSX_PGXP_WELD=1` for a test run).
- **Smooth Motion keeps the black bars of the in-engine scenes whole.** Now that the emulated graphics chip takes time
  to draw, the game sends the black bars above and below its in-engine scenes after it has ended the frame, and the
  black screen behind "Mission Failed" too. Smooth Motion's added frames left them out, so in widescreen the scene
  showed through the outer ends of the bars and around that black screen, and they flickered at 60 fps. The added
  frames now carry them, as before. The gameplay HUD was not affected.
- **Right edge of the movies cut off.** The last 8 of the 512 picture columns were drawn black, a guard in PSXRecomp
  meant for other games. Syphon Filter 3's movies have picture there, so it now shows, at every aspect ratio.
- **No more freeze reports after loading a savestate.** Loading a savestate in the first seconds after starting the
  game could write a "freeze" report file, while the game was only busy for a moment.
- **A plain digital controller keeps working after a savestate load.** A savestate made while an analog controller
  was in its setup mode, loaded with a plain digital pad, left the game without a working controller.
- **A disc image with missing music files is refused.** A dump whose CD audio files were missing passed the setup,
  and the game then ran without music. The setup and the game now name the missing files.
- **Your controller works when Steam is running.** With no controller chosen in the launcher, the game took the
  first controller Windows listed. On a PC with Steam running that can be Steam's virtual pad, which sends nothing when
  the game is not started from Steam, so your own pad did nothing. The game now follows the controller you press.
- **Your character disappearing when a wall pushes the camera close.** With camera collision on, a wall right behind
  your character could pull the camera in until the game stopped drawing them, for up to a second at a time (Tokyo,
  the jungle, Afghanistan, the ridge), while the original camera still shows them there. The game itself stops
  drawing a character the camera comes too close to, or draws them see-through a little further out, and the
  collision camera came closer than the original one. The camera now stays far enough out that your character is
  drawn, and solid, wherever the original camera shows them so, and it never goes further out than the original
  camera. Where the original hides them or shows them see-through, it still does. The price: in those moments the
  camera sits further back than before (about 30 units, at most 60), sometimes behind the wall, where the original
  camera is too. With camera collision off nothing changes.

### Changed

- **Loading and movie timing are closer to the original console.** The emulated graphics chip now takes time to
  draw, and the CD drive takes time to move its head to a distant part of the disc. After New Game the mission movie
  starts about 1.4 seconds later, the briefing comes about 1.4 seconds later after the movie, and getting from the
  title into a mission takes about 2-6 seconds longer. Fast Mission Loads works as before.
- **The console runs at its real 59.82 Hz.** The emulated video timing now uses the console's real frame period
  instead of a round 60 Hz, and the game is paced to it (59.94 Hz before), so it runs about 0.2 % slower.
- **Savestates from earlier versions do not load.** The emulated graphics chip now saves its drawing time, so a
  savestate made with an earlier version is refused. Memory card saves are not affected.
- **Speech and music from the disc sound as on the console.** The game's streamed speech and music are now converted
  to the PC's sample rate with the console's own filter instead of a straight line between samples: about 0.9 dB
  quieter, clearer high notes, and no faint mirror tones.
- **The port's original code is now under the MIT License.** Files from the PSXRecomp project template stay under the
  PolyForm Noncommercial License 1.0.0 (listed in `LICENSE-PolyForm.md`), and so does PSXRecomp. The build kits and
  the game they build include PSXRecomp, so they are still for noncommercial use only.

## [1.0.2] - 2026-12-19

### Fixed

- **Black band where the ground stops in TRIAGE1 and TRIAGE2.** In the open desert camps a dark band hid the ground
  a short way ahead, and trucks, tents and fires stood on black. The original game draws the hills backdrop first and
  paints the ground over it, but the OpenGL renderer's depth buffer treated a few of the backdrop's nearer triangles
  as solid and hid the ground drawn after them. The backdrop was meant to skip the depth test already; the check
  that finds it never matched. It now does, so the ground runs on into the fog as on the PS1.
- **Near walls, floors and paintings bending and stretching.** Walls, floors and paintings close to the camera bent,
  stretched and cracked at seams that moved with the camera (the Tokyo hotel corridors and their paintings). The
  game cut each big near polygon into smaller pieces with corners placed on the flat screen, and the pieces did not
  line up. With PGXP geometry on, these polygons are now drawn whole, so their textures stay straight. Classic mode
  keeps the game's own cutting. `SF3_SUBDIV_WHOLE=0` restores the cutting for a test run, and
  `SF3_SUBDIV_WHOLE_CLAMPED=0` restores it only for polygons with a corner far past the screen edge.
- **Black wedge in the Smooth Motion in-between frames.** Walking along a near wall could leave a black wedge where the
  wall meets the ceiling, in the in-between frames only. Smooth Motion took the wall's triangle for an empty one when
  two of its corners beside the camera landed on the same screen point.
- **Walls flickering while running along them.** Two causes, both with PGXP geometry on. In tunnels and narrow rooms a
  black slit opened and closed where the ceiling or floor meets the wall (Lian's tunnels in Costa Rica): precise
  back-face culling dropped wall pieces seen almost edge-on that the PS1 test keeps, and the game drops a bent
  four-cornered piece whole when only its first half faces away. The level renderer now keeps a piece when either test
  or either half faces the camera. In the Tokyo hotel corridor a dotted black line flashed down the wall beside the
  player: a wall piece close to the camera and the next piece placed their shared corners a fraction of a pixel apart.
  They now use the same corner. Classic mode keeps the game's own tests. `SF3_WALL_KEEP=0` turns this off for a test
  run.

## [1.0.1] - 2026-12-15

### Changed

- New app icon, our own drawing: a green "3" in seven-segment digits inside a targeting reticle. The old icon was cut
  from the official Syphon Filter 3 logo; the repository and the release no longer hold any official logo or box
  art (`assets/ICON_SOURCE.md`).

### Added

- Contributors: `scripts/package_source_kit.sh --allow-dirty` packs a build kit from the working copy (uncommitted
  edits, new files that are not ignored, and a submodule checked out at an uncommitted new pin), for testing the
  release tooling. The real index and branch are not touched, and `KIT_MANIFEST.txt` names the kit
  `<commit>+worktree-<tree>`. Such a kit is for local tests only, never for a release.

### Fixed

- Thin diagonal HUD lines (the radar pointer, the "JUMP" hint's leader line) no longer shimmer at 60 fps: the
  in-between frames now draw a line on the same pixels as the game frames.
- The Windows setup (`SyphonFilter3.exe`, Generate & rebuild) no longer copies its build tools into your user
  folder on every rebuild. It copied the 795 MB build toolchain from where setup installed it into
  `%USERPROFILE%\.local\share`, and deleted and copied it again on every later rebuild (a file in use could leave
  it half deleted). It now uses the toolchain where setup installed it, copies nothing, and never deletes a
  toolchain folder in use.
- Two-player split screen in a wide view (16:9 up to 21:9): the right player's view stopped at the old 4:3 edge,
  and the strip beyond it showed a piece of the left player's view. Each player's view now fills its own side.
- Two-player split screen with Smooth Motion: some in-between frames showed the right half without the right
  player's view and HUD bars (black at 4:3, the left player's view in a wide view). Smooth Motion now treats the
  two halves as two separate views, each with its own camera, so both players' views move smoothly.
- The game no longer writes two freeze report files (`psx_freeze_dump_*.json`, about 2 MB each) every time it
  starts. A short pause at start-up looked like a freeze to the freeze watchdog; it now waits until the game is
  running before it reports anything. A real freeze is still reported.
- The pause of about 3 seconds at the start of every launch, on a black window before the BIOS screen, is gone.
  The replay recorder read the whole disc image to name it before the first frame; it now does that in the
  background while the game starts. Replays and their files are unchanged.

## [1.0.0] - 2026-12-13

The first full release. Every mission has been played through again on this version, on Windows, with no
crashes, and the Mac build has been checked on an Apple M1. Since 0.16.2: a performance display, filled side
bars for 4:3 screens, steadier 60 fps by default, and fixes for the AUG and silenced sniper scopes, the subway car
walls in the Washington senate, Smooth Motion after a save-state load, and Gabe turning see-through near walls.

### Added

- **Performance display.** The FPS hotkey (F by default) now shows a small panel instead of a single number: game,
  present and display frame rate, frame times (typical, slow and slowest), hitches and late frames, how full the
  sound buffer is and how often it ran dry, renderer, resolution, VSync and refresh rate, and how much the game
  draws each second. It updates once a second and works with the Render thread on or off. The launcher calls the
  hotkey "Performance display".
- **Side bars on 4:3 screens.** Movies, menus and briefings stay 4:3 in the wide view, with black bars at the
  sides as before. A new Widescreen option, "Side bars on 4:3 screens", can fill those bars with a dimmed copy of
  the picture's edges instead: Mirror, Stretch edges or Repeat. Only the bars change; the picture is exactly the
  same, and gameplay is not affected. Black stays the default.

### Fixed

- **AUG scope no longer flickers with Smooth Motion.** Aiming the AUG draws a black box with a red dot in the middle
  of the screen, as in the original game (checked against the Beetle PSX emulator). With Smooth Motion on, the box
  and the dot showed on only one frame in three, so they flickered. They now stay on screen every frame, and the
  dot blinks at the same pace as in the original. Over lit ground or walls the box is not fully black: the game
  draws a dim, see-through copy of the scene in it. The in-between pictures left that copy out, so the box
  flickered between see-through and black (seen in Lian's first mission in Australia). They now draw it too, and
  the picture in the box moves with the rest of the scene at 60 fps instead of 20.
- **Silenced sniper scope no longer pulses with Smooth Motion.** The default picture look (sharpening and a little
  colour) is meant for 3D surfaces only, never for the HUD. In the in-between pictures it used the previous game
  picture's idea of where the 3D was, so the scope's rotating reticle lines got the look on two pictures out of
  three and pulsed brighter and greener. The in-between pictures now work out their own 3D areas the same way the
  game's pictures do, so the look lands on the same places and moving HUD pieces stay steady.
- **Steadier 60 fps and fewer sound cuts on heavy levels.** The game now draws its pictures on a separate
  thread, the Render thread setting, which is now on by default. Before, on heavy levels at 1440p the game ran a
  little slower than 60 fps, so the sound buffer slowly ran dry and the sound cut out for a moment. In tests on
  every level, frames that took too long dropped sharply, sound cuts went from 13 to 0, the picture stayed exactly
  the same, and input lag did not change. **If you have played before**, the launcher remembers your old setting:
  turn on Render thread in the launcher's Settings to get this.
- **Subway car walls no longer flicker with Smooth Motion.** In the Washington senate subway car, the walls and
  ceiling flickered with Smooth Motion on; the original at 20 fps does not. Where the game cuts a wall at the
  camera, the in-between pictures moved its new corners too little, so the walls bent and a crack opened in the
  ceiling. Those corners now move with the corners next to them, and copies of one corner stay joined.
- **Smooth Motion works again after loading a save state.** Since 0.16.2, loading a save state could leave
  Smooth Motion showing only the game's own 20 pictures a second, with no in-between pictures, until the next
  long pause. A timer that checks whether the graphics chip is keeping up was not reset with the rest of the
  timing on a load, so it kept reporting the game as behind. It is now reset too. After a load, the in-between
  pictures come back (398 of 400 in a test), and slow graphics chips still keep the game and music at full speed.
- **Gabe no longer turns see-through when camera collision moves the camera in.** Like the original, the game
  makes the player see-through when the camera comes very close. Camera collision keeps the camera 40 units from
  walls, and in a few tight spots, such as the first corridor of the Washington senate, that pulled it just past
  the game's see-through line, where the game's own camera had kept Gabe solid. In those spots the camera may now
  sit a little closer to the wall instead, never nearer than 16 units, so Gabe stays solid. Where the game's own
  camera is that close, he still turns see-through, as in the original. `SF3_CAMERA_FADE=0` turns this off.

## [0.16.2] - 2026-12-12

### Fixed

- **Less lag at 16:9 on Mac.** Each frame, the game waited for the graphics chip to copy the whole PS1 video
  memory back for a debugging history that players never see. Mac builds now keep that history on the graphics
  chip, as Windows builds already did, so the game no longer waits. At 16:9, the extra side areas also no longer
  redraw the middle of the picture, which is copied in afterwards anyway. The picture is unchanged. On an M1 at
  1440p with Smooth Motion, 16:9 went from about 46 to 52 fps. That is still below 60, so on slower Macs choose
  1080p, turn on Dynamic resolution, or play at 4:3.
- **Music no longer cuts out when the graphics chip can't keep up.** The game moved on one screen refresh per
  picture shown, so when the graphics chip drew fewer than 60 pictures a second, the game and its music slowed
  down and the sound ran dry. This happened on Mac at 16:9, 1440p with Smooth Motion. Now, when the game falls a
  refresh behind, Smooth Motion skips an in-between picture and shows the game's own frame until it has caught up.
  The game and music keep full speed. The trade-off: on such machines, such as an M1 Mac at 16:9, Smooth Motion
  does not reach a true 60 fps. Some in-betweens are skipped, so motion is less smooth and the frame rate can
  still read below 60. For smoother motion there, choose 1080p, turn on Dynamic resolution, or play at 4:3. In a
  test with slowed in-betweens, the game ran at full speed again (60 instead of 39 game refreshes a second), with
  no sound dropouts. At normal load nothing changes.

## [0.14.1] - 2026-12-12

### Added

- **Ultrawide gameplay.** The Widescreen mod can fit the window up to 21:9.
  At 16:9 and wider, near-wall drawing restores wall pieces on the Tokyo hotel stairs.
- **Mouse aim.** An optional mod turns the aim with the mouse in aiming mode, with adjustable sensitivity,
  inverted Y and an optional walking turn. Motion made while L1 switches into aim mode is kept.

### Changed

- **Draw distance is the original again.** The Far, Farther and Maximum scenery distances are gone, so every level
  shows the same scenery as on the PS1. Distant characters still keep their full model by default; the option has
  moved to Mods > Distant Characters.

### Fixed

- **Game speed.** The game could run below full speed, worst on monitors faster than 60 Hz. It now runs at full
  speed in every Smooth Motion mode.

### Known issues

- **On Mac, 16:9 and wider still lag**, sometimes until the game is unplayable. We are working on a fix.
  Workaround: play at 4:3. Set Mods > Widescreen > Aspect ratio to **4:3 (original)**; at 4:3 the game holds
  60 fps.

## [0.12.0] - 2026-12-10

### Fixed

- **PGXP background order.** Backgrounds preserve the game's draw order, so the sky stays outside the C-5
  cargo bay and distant scenery no longer hides the ground in affected missions. The character depth test still
  sorts held weapons when whole-scene depth is enabled.
- **Smooth Motion warning on Macs.** With Smooth Motion at 60 fps, macOS printed `GLD_TEXTURE_INDEX_2D is
  unloadable ... using zero texture` in the log. The frames Smooth Motion adds between the game's own frames left a
  texture slot empty. They now fill it as the game's frames do. The picture does not change.
- **Briefing loading bar stutter.** With Fast Mission Loads, the briefing's loading bar moved in jumps about
  twice a second. The screen now updates at the display rate during the load, so the bar fills smoothly.
- **Briefing sound with Fast Mission Loads.** The briefing's loading bar filled in silence, then the music started
  part-way in. On the original, typing sounds play as soon as the briefing appears and the music starts while the
  disc is still loading. A load now speeds up only while the game is silent, and no game sound is dropped. The
  briefing has sound for almost its whole load, so it now sounds like the original and takes about as long
  (about 4.2 s instead of 2.9 s when starting a new game). The game sees no difference either way.
- **A helicopter rotor right over the camera turns smoothly.** Smooth Motion's in-between frames showed such a
  rotor as the next game frame has it, so it stepped at the game's own 20 per second. The game cuts the blades
  near the camera into pieces at each game frame's angle, and turning those pieces made wedges. The in-between
  frames now turn the blades' original polygons and clip them at each in-between angle.

### Changed

- **Whole-scene PGXP depth is the Smooth default.** Generated Smooth Motion frames use the same scene-depth
  tolerance and character depth pass as native frames. Background ordering also works with the Smooth Motion
  mod disabled. The PGXP depth buffer switch remains in Settings, and Classic uses the original draw order.
- **Less Sony artwork in the project.** The launcher no longer comes with the game's cover. It shows a plain
  placeholder, or your own cover if you put one in `build-release\artwork\SCUS-94640\`. The app icon now uses
  the "3" emblem at every size instead of the cover. The README cover is now a 512 px image.
- **Sharper Enhanced movie filtering.** Cutscenes and the animated title background use a finer
  edge-adaptive reconstruction and suppress soft block edges more strongly.

## [0.10.0] - 2026-12-09

### Added

- **Setup launcher in the Windows kit.** Double-click `SyphonFilter3.exe` in the kit and pick your disc's `.cue`
  file. It builds the game and starts it; later runs start the game directly. No Python install is needed. A BIOS
  dump is optional: the kit bundles OpenBIOS (`bios/openbios.bin`, with its licence), and you can still add your
  own. `Build_From_Disc.cmd` still works as before.

### Changed

- **Faster first build on Windows.** The Windows kit now carries the recompiler and the framework's compiled
  objects, so your PC compiles little more than the game itself. On a 16-thread test PC the first build dropped
  from about 4 minutes 25 seconds to under 2 minutes.
- **The build shows where the game is.** When the Windows build finishes, the game's folder opens with
  `SyphonFilter3_Recompiled.exe` selected, so you know what to start from then on. `Build_From_Disc.cmd` does the
  same.

### Fixed

- **Timing of the PlayStation's own kernel code.** Kernel and BIOS code compiled while the game runs did not
  count the time its memory reads take, so a first run and a later run of the same build could drift apart. Both
  now match. Your BIOS code is compiled again once on the first start after updating.

## [0.9.1] - 2026-12-08

### Fixed

- **Build kit works without a BIOS.** Building from disc without a BIOS dump stopped at "static overlay shard
  build failed" with a Python error, although the BIOS is optional. The build now goes on and notes that it left
  out the BIOS's own helper code, which the game compiles the first time it runs it. When a build step does fail,
  it now says why in one line and names its log, instead of printing a Python traceback.

## [0.9.0] - 2026-12-08

### Changed

- **Releases are build kits only.** A release no longer has a ready-made Windows zip: that exe held the game's
  code, translated and compiled. Each release now has a build kit for Windows, Linux and macOS, which builds the
  game on your computer from your own disc in 10 to 30 minutes (`BUILD_FROM_DISC.txt` in the kit). On Windows
  the kit downloads its own compiler; you need Python 3.11 or newer. The rolling Test build pre-release is gone
  too: test builds now stay on the developer's machine.

### Added

- **Keyboard and controller remapping.** Open Player 1 > Configure to change or reset your PS1 controls,
  including keyboard stick directions. The launcher highlights bindings that share an input or a runtime shortcut.
- **Optional right-stick camera.** In Smooth, enable it under Mods > Right Stick Camera to look around your
  character. Release the stick to return to the follow view. The same panel has sensitivity, deadzone,
  and vertical inversion settings.
- **Cleaner cutscene movies.** Movies now use a new Enhanced filter by default. It softens the 8x8 compression
  blocks (about half as visible as before), rebuilds the colour without fringes around bright edges, and upscales
  along edges, so faces, captions and lights look smoother than with hard pixels or plain bicubic. It cleans up
  what the movie shows and adds no detail of its own. Display > Image filtering > Movie filtering switches between
  Enhanced, Bicubic and the others. OpenGL only; other renderers keep the previous filters.
- **Cleaner title-screen background.** The title menu's moving background, and the "Searching..." boot screen,
  use the same Enhanced filter. The menu text and logo drawn over it stay sharp.
- **Colour presets in the launcher.** The Display page has a "Post-effect preset" list: Off (the original
  picture), Polish (the default), Vivid, Cinematic and Crisp. Every preset changes only the 3D world: the HUD,
  menus, subtitles, text and movies keep the game's exact pixels. You can add your own preset by putting a
  `.pfx` file in the `shaders` folder. The Best picture preset no longer turns your colour preset or bloom off.
- **Smooth screen fades at 60 fps.** When you switch night vision or infrared on, and when an in-game cutscene
  fades to black and back, the game darkens the whole picture with a grey overlay that changes once per game
  frame (20 times a second), so the fade came in visible steps. Smooth Motion's in-between frames now blend the
  overlay between two game frames, so the fade moves at 60 fps. Game frames are unchanged. Mods > Smooth Motion >
  Screen fades: Auto (the default) is smooth with the Smooth picture and keeps the original steps in Classic
  (PGXP vertex correction off); Smooth and Original force either. `SF3_SMOOTH_FADES=1` (or `0`) does the same for
  a test run. Needs Smooth Motion at 60 fps.

### Fixed

- **Polish no longer changes the HUD.** The Polish preset used to sharpen and recolour the ARMOR text, the ammo
  count and the mission briefing text, because the game draws them as see-through additive sprites. It now
  changes only the 3D world, as it was meant to.

### Known issues

- Reports still being checked: some players feel a small input lag with a joystick (Costa Rica), the shoot
  button sometimes does not respond, and on the convoy level a ground piece right beside the camera can look
  different in Smooth Motion's in-between frames.

## [0.4.10] - 2026-12-07

### Fixed

- **Camera collision no longer moves in early.** The camera moved in towards a wall well before reaching it and
  waited there, and sometimes went out and straight back in while the game's own camera was moving out. It now
  moves in by even steps that arrive with the wall, and holds still while the game camera moves out.
- **No black wedge in the Tokyo hotel corridor.** Walking up the corridor, a black wedge opened for a moment
  under the ledge left of the painting. A wall corner very close to the camera is now clipped properly, so the
  wall is drawn whole.
- **Walls near the camera keep their brightness at 60 fps.** A wall partly behind the camera (left of the same
  painting) flickered darker in Smooth Motion's in-between frames, even standing still. The in-between frames
  now shade it like the game frames. `SF3_CLIP_BOX=0` turns this off for a test run.
- **Countdown clock digits no longer overlap at 60 fps.** The mission clock above the radar could show a digit
  between two slots, over its neighbours ("09:313 7"). When a digit changed, Smooth Motion's in-between frames
  slid the new digit in from a matching digit elsewhere in the clock. A digit that changes now just switches.

## [0.4.8] - 2026-12-07

### Added

- **Steady camera (experimental, off by default).** Mods > Camera Collision > Camera: Steady. Turning in a
  corridor, the game's own camera pulls in whenever it swings towards a wall and springs back out right after,
  which reads as the walls and floor shaking. Steady eases in early when a wall is coming and, after a wall pulls
  the camera in, holds that distance for a second before easing back out. While you keep turning in a narrow
  corridor it may stay closer than the original camera. `SF3_STEADY_CAMERA=1` turns it on for a test run.
- **SMAA anti-aliasing.** Settings > Display > Antialiasing now offers SMAA next to FXAA. It follows each edge's
  shape and smooths long, shallow staircases (railings, door frames) that FXAA leaves, for about 0.1 ms more per
  frame; 60 fps holds at 1440p. The launcher's best picture preset now uses it. The launcher comes from our fork
  of recomp-ui (`thypirate/recomp-ui`).
- **Fire moves smoothly at 60 fps.** Fire and similar particle effects are small rotated sprites that rise, grow
  and fade over about 12 game frames. Smooth Motion's in-between frames showed them where the next game frame has
  them, so all their movement happened in one jump every third refresh. Each particle now moves, grows and fades
  through the in-between frames, and a particle that burns out fades away instead of vanishing. Game frames are
  unchanged.
- **A test build after every push.** Each push to `main` builds the game from a clean checkout on the machine
  with the disc and publishes it as the **Test build** pre-release on GitHub, replacing the previous one; GitHub
  Actions then checks the zip. Each commit now has a Semantic Version from its `feat:`/`fix:` subject, and the
  build and zip carry it. Automated test runs no longer play sound.
- **Launcher settings.** Resolution, Smooth rendering, fullscreen, VSync and every Syphon Filter 3 option
  (widescreen, camera collision, character geometry) are now set in the launcher's Display, PGXP and Mods pages.
  They replace the Windows `Play_*.cmd` files, which are gone. The polish shader now ships in `shaders/` on
  every platform.
- **Whole game tested.** Every mission has been played start to finish on Windows and the game beaten with no
  crashes.
- **Windows releases.** Releases on GitHub are the ready-made Windows zip, with a SHA-256 checksum that GitHub
  Actions verifies after publishing. Source kits for Windows, Linux and macOS can still be built on demand. See
  `docs/RELEASING.md`.
- **Distant characters keep their full model.** The PS1 drew characters far from the camera with a simpler model
  (henchmen with about half the detail) and switched to the full one as they came closer, so they changed shape
  and shading on the way. They now use the full model at any distance. Mods > Draw Distance > Distant characters:
  full model turns it off; `SF3_FULL_MODELS=0` does the same for a test run. If a frame comes within 16 KB of
  filling the game's drawing buffer, distant characters use the simpler model for the next second, so the game
  cannot run out of room. The busiest scenes tested use about two thirds of the buffer.
- **Character depth test (on by default).** Mods > Character Geometry > Character depth test sorts each
  character's polygons, and the gun the character holds, by depth instead of the PS1's coarse order. In the
  original game a pistol held just in front of the thigh (the scientist in Australia) half sinks into the leg and
  pops in and out, because the PS1 sorts each triangle into coarse depth groups and the gun shares them with the
  thigh; it now stays whole in front of the leg, in game frames and Smooth Motion's in-between frames alike. Only
  characters and what they hold are sorted; the scenery and the HUD keep the PS1's drawing order (identical
  pixels with it on or off). It also works with night vision and does nothing in Classic. Turn it off for the
  original order; `SF3_CHAR_DEPTH=0` does the same for a test run.

### Changed

- **New defaults: 1440p, 16:9 and Smooth Motion at 60 fps.** These are the settings playtesting liked best (what
  `Play_60fps_Test.cmd` with 1440p, Smooth and 16:9 picked). A fresh install now starts with them; Internal
  resolution shows "Game default" until you choose another. Settings you already saved are kept. On a slower PC,
  pick 1080p in Settings > Display.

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

- **The polish shader is lighter.** Sharpening and local contrast are now 0.15 and 0.10 (were 0.45 and 0.22), and a
  sharpening strength of 0 now really turns sharpening off. The stronger settings made small, far textures
  shimmer.

### Removed

- **The test launchers.** `launch.cmd`, `Playtest.cmd` and `Play_60fps_Test.cmd` are no longer in the Windows zip
  or the build kit. Start the game with `SyphonFilter3_Recompiled.exe`: its launcher asks for the disc and BIOS
  once and holds every setting.

### Fixed

- **No more dark strip or dark slabs on walls next to the camera in 16:9.** Backing into a wall in the Tokyo
  corridor left a black strip at the right edge of the screen, and walking along the painting in the Tokyo hotel
  corridor made dark slabs flicker on the wall and baseboard beside it. A wall piece with a corner behind the
  camera has that corner pinned to the screen edge, so the game's checks read it as facing away or too big and
  dropped it. At 4:3 those pieces are off screen; the wider view showed the hole. The checks now use the piece's
  real corners, and the size check allows the wider screen. 4:3 is unchanged.
- **The wall beside the hotel painting no longer flickers at 60 fps.** The game cuts walls near the camera into
  pieces again every frame, and Smooth Motion's in-between frames had no earlier position for the new corners.
  They now get one from the corners they were cut from.
- **Less wall shaking when the camera hits a wall at 60 fps.** With camera collision on, a wall the camera
  expected pulled the view in early; when it stopped expecting it, the view backed out and was then pulled in
  again, so the wall jumped towards and away from the camera. The view now holds its distance while the game's
  own camera is still moving in. Some flicker remains as the camera pulls away from a wall.
- **Helicopter rotor blades look right at 60 fps.** A rotor turns about 60 degrees between two game frames, and
  Smooth Motion's in-between frames moved each blade corner in a straight line instead of along its circle: the
  blades cut across the rotor disc and a blade passing near the camera became a grey slab across the screen. The
  in-between frames now turn a spinning part about its axis, so the blades keep their shape; a rotor right over
  the camera is shown as the next game frame has it (it then steps at the game's own 20 per second). A stopped
  rotor's near blade also lost a thin dark crack: pieces of geometry split near the camera were placed partly at
  whole pixels and partly precisely, and now every corner that can be placed precisely is.
- **The camera no longer goes inside Logan when he drops off a ledge.** With camera collision on, the camera
  treated the rifle Logan carries as part of the scenery. Dropping off a catwalk, the
  rifle was drawn a little away from him and the camera took it for a wall right behind him: for about a second
  it sat inside his body. Objects a character carries are no longer treated as walls (biggest camera jump there
  397 -> 43 units).
- **No more camera pull-in for walls that never come.** The camera remembered walls it predicted a few moments
  ahead even when the game's camera stopped turning towards them. In a Tokyo hotel corridor it pulled in from 328
  to 94 units and stayed there for a wall that only came much later. Two updates in a row that see no wall coming
  now drop those predictions (biggest jump on one hotel-corridor walk 31 -> 12).
- **The Pugari Gold Mine and Pugari Complex missions (Africa) run fully compiled.** Each loads a small level
  module whose entry points were unknown, so its code ran in the slower interpreter (in the Complex about half a
  million instructions over a few minutes of play). The entry points are now declared and the code is compiled
  ahead of time like the rest of the game. The Costa Rica C-5 Galaxy level and the 20 minigame and two-player
  arenas, whose level modules already ran compiled in practice, now have all their entry points declared too, so
  the build checks guarantee it.
- **No more camera snaps into walls.** With camera collision on, a wall that swept into view faster than the camera
  expected made it jump in one step (84 units walking into a stall in the Washington hotel men's room), and Smooth
  Motion's in-between frames drew that jump: a urinal flashed through the stall partition for two frames. The
  camera now looks further ahead, follows the game's own camera when nothing is in the way, and moves in early
  enough to reach each coming wall in even steps (biggest step there 84 -> 44; turning in Tokyo 108 -> 53). It still
  never ends up behind a wall.
- **The zip carries the third-party licence notices.** The notices of code built into the game (SMAA, stb_image,
  toml11 and others) now ship in a `licenses/` folder, as their licences ask.
- **No yellow lines between wall panels with smooth texture filtering.** The "stable" and bilinear filters
  blended in a texture column the PS1 never draws (a polygon's right or bottom edge), so tiled walls such as the
  stone panels in the Washington hotel men's room showed thin yellowish lines at every panel join. Filtering now
  uses only the texels the PS1 draws, in game frames and in-between frames alike.
- **The aiming reticle stays one shape while it zooms at 60 fps.** The game draws the reticle as layers (the current
  one plus fading copies of the last few); in-between frames now move each layer as a whole, so zooming in with L1
  or locking on with R1 no longer shows two bracket sizes at once, and lock-on brackets follow their target.
- **In-between frames match the game frames in every texture filter mode.** With bilinear or xBR filtering, the HUD,
  sprites and some walls switched between filtered and blocky on in-between frames, and with perspective texturing
  off every in-between was blocky. They now filter exactly what the game frame filters.
- **No more flicker on walls in Smooth Motion, most visible in the Washington hotel men's room.** The two
  in-between frames ignored the texture filtering setting and drew every texture unfiltered, while the game
  frames used the default "stable" filtering, so walls switched between smooth and blocky 60 times a second, even
  standing still. In-between frames now use the same filtering as the game frames, including the player's setting.
  Two more causes in the same room are fixed too: a stall partition could open a see-through hole for one frame at
  the left edge of the screen while walking past it, showing the bright ceiling light strip behind it; and wall
  corners projected right at the camera plane, or far behind it, were mispositioned in in-between frames.
- **Distant faces no longer flicker** (for example Mujari's face in the South Africa gold mine cutscene). The eyes,
  brows and mouth of a far-away face changed shape from frame to frame. Two causes:
  - The seam weld, which joins a face's parts in close-ups, also pulled together different points of small,
    distant faces. It now only applies to triangles at least 4 pixels long.
  - The polish shader's sharpening made the face's few pixels sparkle. In the same scene the face is now steadier
    than in Classic mode.
  - Some head points lost their sub-pixel position for whole frames and snapped to the PS1 pixel grid, cracking the
    brow and moustache. Smooth mode now keeps every one of them (a PGXP fix in how SF3's packed vertices are read).
  - The weld could still join two points that land on the same pixel but sit at different depths, such as an
    eyelid and the eye behind it. It now only joins points at the same depth. What is left is the face's own
    animation.
- **The left stick reaches full speed.** A full push only reached about 72% of a real DualShock's range, so Gabe
  often walked when the stick was pushed most of the way. The stick now covers the DualShock's full range: a small
  push walks and about 80% of the way runs.
- **Photo view sides stay black in 16:9.** In the camera view the black frame covered only the 4:3 picture, so the
  scene showed through at both sides.
- **Night vision no longer stretches characters at 60 fps**, and the character depth test now works with it.
- **Paintings and big textured walls stay straight.** The game splits large textured surfaces near the camera into
  pieces and put each new corner at the screen midpoint of its neighbours, which is not where perspective puts it,
  so a painting's border bent at every piece edge and the bends moved as the camera did (Tokyo hotel corridor).
  New corners are now placed where perspective puts them, when that is within 8 pixels of the game's own corner.
- **Faces keep their own skin at 60 fps.** The game copies each character's face into one shared slot just before
  drawing that character. Smooth Motion's in-between frames read the slot as the last character left it, so a
  guard could get another character's pale face on two frames out of three. They now use each face's own copy.
- **Legs stay whole while walking at 60 fps.** In-between frames drew only the triangles the newer game frame had
  kept facing the camera, so the calf and the back of the knee opened up as a leg swung, and a shoe sole could
  show over the calf. They now draw the triangles of both frames that face the camera at that moment.
- **Steadier aiming reticle at 60 fps.** In-between frames paired the reticle's lines with lines of other sizes
  and directions, drawing thin slivers and doubled brackets. Each line now pairs only with a line of the same
  shape. While the reticle shrinks onto a target an in-between can still show a mix of two bracket sizes.
- **No slivers along door frames at 60 fps.** Strafing past a door frame (Tokyo hotel) could show a thin light
  sliver, and two doorway corners could open small holes, in the in-between frames.
- **Ground seams that flickered while running** (convoy mission). Ground pieces near the camera were sometimes drawn
  without perspective-correct texturing in the game's own frames but with it in Smooth Motion's in-between frames, so
  seams appeared on every third frame. The same PGXP fix removes most of those pieces, and the in-between frames now
  texture each piece exactly like the game frame.
- **Characters no longer stretch while turning at 60 fps.** With Smooth Motion on, the shoulder, head or an arm
  could shoot out into a spike for one frame while the player spun the camera. A few points where two body parts
  meet were treated as uncertain and pushed along with the camera's motion instead of following the body. They
  now follow the body, and each in-between frame starts from exactly what the game frame drew.
- **No more one-frame black strips at the screen edge at 60 fps.** Turning next to a wall could leave a black
  wedge at the edge of an in-between frame where a near wall had just left the view.
- **Photo view black bars no longer flicker at 60 fps.** While the camera view's bars faded in or out, their ends
  were drawn 4:3-wide in Smooth Motion's in-between frames and full-width in the game's own frames.
- **The launcher is back in the Windows zip.** Builds made on Windows had been built without it, so the game
  started straight away and the Settings and Mods pages could not be reached.
- **Save states survive updates.** A save state used to stop loading after any change to the renderer, so most
  builds orphaned the previous ones. Now only a change to what a save state contains retires older ones.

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
