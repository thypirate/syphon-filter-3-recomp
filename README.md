# Syphon Filter 3 Recompiled 

> [!WARNING]
> **Experimental.** This is an unofficial port. The whole game has been played through on Windows: every
> mission, start to finish, with no crashes. Expect rough edges and changes between builds.
> You need your own copy of the game and an SCPH-1001 BIOS dump; neither is included.

Static recompilation of **Syphon Filter 3** (USA, SCUS-94640) built on
[psxrecomp](https://github.com/mstan/psxrecomp), using the fork
[thypirate/psxrecomp](https://github.com/thypirate/psxrecomp) for this game's fixes.

Status: the whole game can be beaten: it boots with the real BIOS, and every mission has been played start to
finish with no crashes. It renders at 720p to 4K with an optional "Smooth" mode (sub-pixel geometry,
perspective-correct textures) and supports an analog controller.
Known open issues: occasional input delay when shooting or interacting.
See [PROGRESS.md](PROGRESS.md) for coverage, identified game routines and feature status.

<p align="center">
  <img src="assets/syphon-filter3_front.jpg" alt="Syphon Filter 3 cover art" width="512"><br>
  <sub>COVER ART © SONY INTERACTIVE ENTERTAINMENT LLC, SHOWN ONLY TO IDENTIFY THE GAME THIS UNOFFICIAL PORT RUNS.</sub>
</p>

# Features

Everything below is set in the game's launcher; the defaults are the recommended setup.

- **Native PC build**: the game's code recompiled to native code; runs from your own disc and BIOS dump. Windows
  test builds; Linux and macOS build from source.
- **High resolution**: 720p, 1080p, 1440p, 4K and more, in a window or fullscreen.
- **Smooth rendering** (default): the same models and textures, without the PS1's wobble. Sub-pixel geometry
  (PGXP), perspective-correct textures, gentle texture filtering, a finer dither and a light polish shader on 3D
  only. "Faithful" switches back to the original PS1 look in one click.
- **Widescreen 16:9** in 3D gameplay, with the extra view on the sides; menus, briefings and movies stay 4:3 and
  the HUD stays centred.
- **Smooth Motion, 60 fps** (experimental): two in-between frames for every 20 fps game frame, so the world,
  characters, objects and HUD move at 60 fps. The game still runs at its original speed with no added input lag.
  Works in 4:3 and 16:9, with or without vsync (OpenGL).
- **Draw distance** (experimental): Far, Farther or Maximum draws scenery further away, with less pop-in.
- **Distant characters keep their full model.** The PS1 swapped far-away characters to a simpler model; they now look
  the same at any distance (Mods > Draw Distance; off gives the original).
- **Camera wall collision**: the follow camera stays in front of walls instead of passing through them.
- **Characters** drawn with the same sub-pixel correction as the world, without holes in faces; the original PS1
  shape is an option.
- **Near wall drawing**: walls right next to the camera no longer vanish.
- **Fast mission loads**: briefings load as fast as your PC allows.
- **Controller**: DualShock analog mode with a deadzone, for one or two players.
- Memory card saves and save states.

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
- Windows 10 or later (64-bit) for the ready-made build, or Windows, Linux or macOS to build the game yourself.

Downloads are on the [Releases](https://github.com/thypirate/syphon-filter-3-recomp/releases) page.

## Windows (ready-made build)

1. Download `SyphonFilter3-vX.Y.Z-windows-x64.zip` and extract it to a short path such as `C:\SF3`.
2. Double-click **`SyphonFilter3_Recompiled.exe`**. The launcher opens.
3. The first time, choose your USA `.cue` (keep the `.bin` next to it) and your `SCPH1001.BIN` when the launcher
   asks. Press **Play**. Your choices are saved, so next time just press Play.

The defaults are 1440p, 16:9 and Smooth Motion at 60 fps. Every option is in the launcher's Settings and Mods
pages; `HOW_TO_RUN.txt` in the zip describes them.

## Build it yourself

Linux and macOS have no ready-made build yet: build the game from source with your own disc (see
[Quick start (dev)](#quick-start-dev)).

## Saves

- **Memory card saves** always carry over to a newer build.
- **Save states** carry over too, unless an update changes what a save state contains; then the newer build
  refuses older ones. Save to the memory card at a checkpoint before you update, to be safe.

## Controller

The pad is a DualShock locked in analog mode. The left stick moves your character, with a 20% deadzone so a worn stick
doesn't walk on its own. Up to two players.

Scaffolded with the New Project Layout. See
`psxrecomp/docs/GAME_PROJECT_SETUP.md` for the full flow.

<!-- retcomm-readme-launcher -->

## Retro Launcher

You can run this title **standalone** (download the release zip, point it at
your disc, play), or manage installs, updates, and disc/BIOS wiring with
**[Retro Launcher](https://github.com/RetroPortingToolKit/Retro-Launcher)** —
the Retro Compilation Manager hub for self-compiling recomps.

[Downloads](https://github.com/RetroPortingToolKit/Retro-Launcher/releases) ·
[Full README & features](https://github.com/RetroPortingToolKit/Retro-Launcher#readme)

<p align="center">
  <img src="https://raw.githubusercontent.com/RetroPortingToolKit/Retro-Launcher/main/docs/screenshots/hub-and-game-launcher.png" alt="Retro hub with a background build, next to a title’s recomp-ui launcher" width="720">
</p>

<p align="center">
  <img src="https://raw.githubusercontent.com/RetroPortingToolKit/Retro-Launcher/main/docs/screenshots/queue-and-background-build.png" alt="Background cmake build with titles queued" width="720">
</p>

Retro checks for updates, installs the prebuilt release zips, and automates
BIOS/ROM/save plumbing so you are not stuck repeating each game’s first run by hand.

<!-- /retcomm-readme-launcher -->

## Legal

This port's own code (everything outside `psxrecomp/`) is licensed under the
[PolyForm Noncommercial License 1.0.0](LICENSE), the same license as the
[PSXRecomp](psxrecomp/LICENSE) framework it is built on; PSXRecomp's
[additional permissions](psxrecomp/PERMISSIONS.md) (free access, voluntary
donations) apply to it. Releases must be free to download and play. Syphon Filter 3
and its artwork are © Sony Interactive Entertainment; no game data is included.

You must own the original game. Disc images under `disc/` are gitignored and
must never be committed. Retail BIOS dumps are not redistributed and no C
derived from one may be committed; releases run on the bundled MIT OpenBIOS.

## Quick start (dev)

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

On Windows PowerShell, use
`psxrecomp/tools/package_title_release.ps1 --channel public`. The generated
`packaging/release.toml` and player instructions define the title payload.
The shared builder owns regeneration, qualified build defaults, fresh private
PGO boot training on supported native toolchains, staging and verification.
Boot training is a build step, not gameplay qualification or a performance
claim. See `psxrecomp/docs/RELEASING_A_TITLE.md`.

Releases are the Windows zip. `scripts/release_zip.sh` builds it on the machine with the disc, runs the boot smoke
test, checks the zip holds no disc or BIOS files, and with `--publish` creates the GitHub pre-release with the zip
and its checksum (notes from `CHANGELOG.md`). GitHub Actions then checks the published zip
(`.github/workflows/check-release.yml`). CI can't build the zip itself: it never has the disc, and code generated
from it is never committed. Each push to `main` also publishes a rolling **Test build** pre-release from a clean
checkout (`.githooks/pre-push`, `scripts/publish_test_build.sh`). Versions follow Semantic Versioning, worked out
from the `feat:`/`fix:` commit subjects (`scripts/version.sh`). Step by step: [docs/RELEASING.md](docs/RELEASING.md).

Studio's current Export action still uses the old prebuilt argument contract;
use the shared command above for optimized releases until Studio adopts the
recipe/channel interface. Its packager detection and `packaging/` warning also
need that adoption; the generated recipe is maintained configuration, not a
forked packager.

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

Created locally and never committed (gitignored): `disc/` and `bios/` (your dumps), `generated/` (game code
recompiled from your disc), `build*/` (build trees), `analysis/` (files extracted from the disc, test output) and
`evidence/` (reverse-engineering exports).

# Disclaimer

This is a ai-assisted human-led project, meaning the code, framework fixes and reverse engineering analysis are largely ai-written but i always test the builds to make sure the game runs 100% with no issues.

# Credits

- **Syphon Filter 3**: developed by Bend Studio (then Eidetic) and published by 989 Studios.
  © Sony Interactive Entertainment. No game data is included in this project.
- **Port**: [thypirate](https://github.com/thypirate), built with [Claude Code](https://claude.com/claude-code)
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
  camera springs and muzzle flashes pointed us to the right places in the game's code.

# Other Ports

Other Syphon Filter 3 PC ports worth checking out. I think they've done an amazing job:

- [syphon-filter-3-recomp](https://github.com/alexbeavs-ps1-ports/syphon-filter-3-recomp) by alexbeavs-ps1-ports:
  a static recompilation of Syphon Filter 3.
- [Syphon-Filter-3-pc-port](https://github.com/astromen2009/Syphon-Filter-3-pc-port) by astromen2009: a PC port
  for Windows.
