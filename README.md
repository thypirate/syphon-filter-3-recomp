# Syphon Filter 3 Recompiled 

[![Listed on PlayPorted](https://playported.com/badge.svg)](https://playported.com/ports/3248-syphon-filter-3/)

Static recompilation of **Syphon Filter 3** (USA, SCUS-94640) built on
[psxrecomp](https://github.com/mstan/psxrecomp), using the fork
[thypirate/psxrecomp](https://github.com/thypirate/psxrecomp) for this game's fixes.

> [!NOTE]
> **Playable.** This is an unofficial port. The whole game has been played through on Windows: every mission,
> start to finish, with no crashes. You need your own copy of the game, which is not included. A BIOS dump of
> your own console is optional: the free OpenBIOS is bundled.


<p align="center">
  <img src="assets/sf3-tokyo-gameplay.jpg" alt="Gabe Logan in the Tokyo hotel lobby, running in the recompiled port at 16:9" width="800"><br>
  <sub>Screenshot of the recompiled port (Tokyo, 16:9, 1440p internal). Syphon Filter 3 © Sony Interactive Entertainment LLC.</sub>
</p>

# Status

- **Plays start to finish**: every mission has been played through on Windows, and the game beaten, with no
  crashes.
- **Boots** through a real SCPH-1001 BIOS or the bundled OpenBIOS, and plays the legal screens, the intro movie,
  the title screen, the briefings and the cutscene movies.
- **Native code**: the boot executable is recompiled in full, and 10 775 entries across the overlays run as native
  code. In gameplay almost nothing is left to the interpreter.
- **Controller**: DualShock analog mode with a deadzone, for one or two players. Memory card saves and save states
  work.
- **Keyboard and mouse**: Optional relative mouse aim with configurable sensitivity, vertical inversion and
  walking turn. Click to capture and press Escape to release. Mouse buttons can be assigned in
  Player 1 > Configure.
- **Releases**: build kits for Windows, Linux and macOS that build the game on your computer from your own disc
  (the latest is [v0.12.0](https://github.com/thypirate/syphon-filter-3-recomp/releases/tag/v0.12.0), see
  [CHANGELOG.md](CHANGELOG.md) for what changed). Releases hold no
  game code. On Windows, `SyphonFilter3.exe` in the kit builds and starts the game, with no Python install. Linux
  and macOS builds have not been played through.

# Features

Everything below is set in the game's launcher; the defaults are the recommended setup.

- **Native PC build**: the game's code recompiled to native code on your computer, from your own disc, by the
  release's build kit (Windows, Linux, macOS); runs with your own BIOS dump or OpenBIOS.
- **High resolution**: 720p, 1080p, 1440p, 4K and more, in a window or fullscreen.
- **Smooth rendering** (default): the same models and textures, without the PS1's wobble. Sub-pixel geometry
  (PGXP) with a depth buffer for the whole scene, perspective-correct textures, gentle texture filtering, a finer
  dither and a light polish shader on 3D only. "Faithful" switches back to the original PS1 look in one click.
- **Colour presets**: Off (the original picture), Polish (default), Vivid, Cinematic and Crisp, or your own `.pfx`
  file. They change only the 3D world; the HUD, menus, text and movies keep the game's exact pixels.
- **Widescreen up to 21:9** in 3D gameplay, with a fixed 16:9 option and a Fit to window mode.
  Menus, briefings and movies stay 4:3 and the HUD stays centred. v0.12.0 has 16:9; 21:9 comes in the next release.
- **Smooth Motion, 60 fps**: two in-between frames for every 20 fps game frame, so the world,
  characters, objects and HUD move at 60 fps. The game still runs at its original speed with no added input lag.
  Works in 4:3 and widescreen, with or without vsync (OpenGL). Screen fades (night vision, infrared, cutscenes)
  and helicopter rotors right over the camera move smoothly too.
- **Cleaner movies**: the Enhanced filter (default, OpenGL) softens the compression blocks, rebuilds the colour
  without fringes and upscales along edges, in cutscenes and the title background. It adds no detail of its own.
- **Draw distance**: Far, Farther or Maximum draws scenery further away, with less pop-in.
- **Distant characters keep their full model.** The PS1 swapped far-away characters to a simpler model; they now look
  the same at any distance (Mods > Draw Distance; off gives the original).
- **Camera wall collision**: the follow camera stays in front of walls instead of passing through them.
- **Optional right-stick camera** (Mods > Right Stick Camera): look around your character; release the stick to
  return to the follow view.
- **Keyboard and controller remapping** (Player 1 > Configure), with conflicting bindings highlighted.
- **Characters** drawn with the same sub-pixel correction as the world, without holes in faces; the original PS1
  shape is an option.
- **Near wall drawing**: walls right next to the camera no longer vanish.
- **Fast mission loads**: briefings load faster, while keeping their typing sounds and music as on the original.

|           |             |
| --------- | ----------- |
| Players   | 1-2         |
| Region    | USA         |
| Publisher | 989 Studios |
| Year      | 2001        |

# How to play

You need:

- **Your own copy of Syphon Filter 3** (USA, SCUS-94640), dumped as BIN + CUE. The build checks the dump's
  checksum and refuses other versions.
- **Recommended: an SCPH-1001 BIOS** dumped from your own console. Without one, the bundled
  [OpenBIOS](https://github.com/grumpycoders/pcsx-redux) (a free PS1 BIOS) is used.
- Windows 10 or later (64-bit), Linux x64 or macOS (Apple Silicon or Intel), and about 3 GB of free disk space.
  Linux and macOS also need Python 3.11 or newer. The first build takes a few minutes on Windows, longer on Linux
  and macOS.

Downloads are on the [Releases](https://github.com/thypirate/syphon-filter-3-recomp/releases) page. A release is
not the game: each platform gets a **build kit**, the source plus a script that builds the game on your computer
from your own disc. No game code, disc data or BIOS dump is included.

1. Download the kit for your system and extract it to a short path such as `C:\SF3`:
   `SyphonFilter3-vX.Y.Z-windows-x64-build-kit.zip`, `...-linux-x64-build-kit.tar.gz` or
   `...-macos-universal-build-kit.zip`.
2. Build. Windows: double-click **`SyphonFilter3.exe`** and pick your `.cue` (keep the `.bin` next to it). It
   builds the game, opens the folder that holds it and starts it. The compiler is downloaded for you.
   (`Build_From_Disc.cmd` still works too; it needs Python.) Linux and macOS:
   `./build_from_disc.sh "/path/to/Syphon Filter 3 (USA).cue"`; `BUILD_FROM_DISC.txt` in the kit lists what they
   need.
3. Play. The game is **`build-release\SyphonFilter3_Recompiled.exe`**; `SyphonFilter3.exe` also starts it once it
   is built (Linux and macOS: `build-release/play.sh`). If the launcher asks, point it at your USA `.cue` and,
   optionally, your `SCPH1001.BIN`. Press **Play**. Your choices are saved, so next time just press Play.

The defaults are 1440p, 16:9 and Smooth Motion at 60 fps. Every option is in the launcher's Settings and Mods
pages; `HOW_TO_RUN.txt` in `build-release` describes them.

The launcher comes with no cover art. To show your own, put a PNG, JPG or TGA image in
`build-release\artwork\SCUS-94640\`. A file with `front` in its name is shown first.


## Quick start 

```bash
git submodule update --init --recursive
./psxrecomp/tools/ci/build_emitters.sh
python3 psxrecomp/psxrecomp_cli.py generate \
  --config game.toml --project-root . --disc disc/<your>.cue
# Configures, builds, and stages overlay_toolchain/ beside the runtime so
# streamed overlays can be compiled to native shards (a bare cmake build
# skips that stage and leaves every overlay gap interpreted).
python3 psxrecomp/psxrecomp_cli.py rebuild \
  --config game.toml --project-root . --build-dir build-release --no-pgo
```

Official optimized Windows/Linux releases use the maintained shared builder
with the title disc available. Commit the desired `VERSION`, source and
framework pins, then run:

```bash
scripts/package_release.sh --channel public
# Use --channel playtest for a non-public package; --platform selects Windows/Linux.
```
# Folder structure

```text
syphon-filter-3-recomp/
├── game.toml, game_options.toml   title config: disc identity, video defaults, options, code hook sites
├── symbols.toml, psx_symbols.h    names of identified game routines and addresses
├── seeds/, aot/, codegen_setup.*  recompiler inputs (function entry points, overlay list)
├── catalog_identity.json, disc_probe.json, .recomp.json   disc identity from the scaffold's probe
├── src/                           the port's own C: Smooth Motion (sf3_scene.c), widescreen, camera collision,
│                                  character geometry, draw distance, near-wall drawing
├── mods/preloaded/                one option package per feature (manifest.toml: its settings and defaults)
├── shaders/                       the polish post-effect (polish.pfx, polish_all.pfx)
├── assets/                        the app icon
├── packaging/
│   ├── windows/                   HOW_TO_RUN.txt and config.ini shipped in the Windows zip
│   └── kit/                       BUILD_FROM_DISC.txt and the build-from-disc scripts for the release kits
├── scripts/                       our tools: packaging, boot smoke test, flicker and performance probes,
│                                  differential runs against Beetle PSX, disc extraction
├── tools/                         symbol sync and icon export
├── inputs/                        scripted pad input for test runs
├── docs/                          RELEASING.md and notes
├── .github/workflows/            check-release.yml checks each published zip; release.yml builds source kits
│                                  on demand
├── psxrecomp/                     the framework (submodule: thypirate/psxrecomp fork)
├── CHANGELOG.md, PROGRESS.md      changes per release; coverage and feature status
└── VERSION                        base version before the first vX.Y.Z tag (scripts/version.sh)
```


# Legal

This port's own code (everything outside `psxrecomp/`) is licensed under the
[PolyForm Noncommercial License 1.0.0](LICENSE), the same license as the
[PSXRecomp](psxrecomp/LICENSE) framework it is built on; PSXRecomp's
[additional permissions](psxrecomp/PERMISSIONS.md) (free access, voluntary
donations) apply to it. Releases must be free to download and play. Syphon Filter 3
and its artwork are © Sony Interactive Entertainment; no game data is included.

You must own the original game. Disc images under `disc/` are gitignored and
must never be committed. Retail BIOS dumps are not redistributed and no C
derived from one may be committed; releases run on the bundled MIT OpenBIOS.


# Credits

- **Syphon Filter 3**: developed by Bend Studio (then Eidetic) and published by 989 Studios.
  © Sony Interactive Entertainment. No game data is included in this project.
  (see the disclaimer below).
- **[PSXRecomp](https://github.com/mstan/psxrecomp)** by mstan: the static recompilation framework this port is
  built on. This game's framework fixes live in the [thypirate/psxrecomp](https://github.com/thypirate/psxrecomp)
  fork.
- **[OpenBIOS](https://github.com/grumpycoders/pcsx-redux)** from the PCSX-Redux project: the free PS1 BIOS
  bundled with releases.
- **[Beetle PSX](https://github.com/libretro/beetle-psx-libretro)** (Mednafen): the reference emulator the
  recompiled game is tested against.
- **PGXP** by iCatButler: the precise-geometry technique behind the Smooth mode.
- **[Ghidra](https://github.com/NationalSecurityAgency/ghidra)**: reverse engineering of the game's code.
- **[SDL3](https://github.com/libsdl-org/SDL)**, libchdr, zlib, libwebp, toml11, stb_image, xxHash, json11,
  TinyCC and the other libraries listed in
  [psxrecomp/THIRD_PARTY_ATTRIBUTION.md](psxrecomp/THIRD_PARTY_ATTRIBUTION.md).
- **astromen2009** and **alexbeavs-ps1-ports**, for their Syphon Filter 3 ports (below). astromen2009's notes on the
  camera springs, muzzle flashes and mouse-aim call sites pointed us to the right places in the game's code.

# Other Ports

Other Syphon Filter 3 PC ports worth checking out. I think they've done an amazing job:

- [syphon-filter-3-recomp](https://github.com/alexbeavs-ps1-ports/syphon-filter-3-recomp) by alexbeavs-ps1-ports:
  a static recompilation of Syphon Filter 3.
- [Syphon-Filter-3-pc-port](https://github.com/astromen2009/Syphon-Filter-3-pc-port) by astromen2009: a PC port
  for Windows.


# Disclaimer

This is a ai-assisted human-led project, meaning the code, framework fixes and reverse engineering analysis are largely ai-written but i always test the builds and features to make sure the game runs 100% with no issues.

