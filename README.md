# Syphon Filter 3 Recompiled (Playstation 1)

> [!WARNING]
> **Work in progress and experimental.** This is an unofficial, early-stage port. Expect bugs,
> crashes, missing features and breaking changes between builds. So far only the Tokyo mission has been played
> through end to end (on Windows); the other missions are untested. Builds are test builds, not releases.
> You need your own copy of the game and an SCPH-1001 BIOS dump; neither is included.

Static recompilation of **Syphon Filter 3** (USA, SCUS-94640) built on
[psxrecomp](https://github.com/mstan/psxrecomp), using the fork
[thypirate/psxrecomp](https://github.com/thypirate/psxrecomp) for this game's fixes.

Status: boots with the real BIOS, plays the intro movie and the Tokyo mission, renders at 720p-1440p with an
optional "Smooth" mode (sub-pixel geometry, perspective-correct textures), and supports an analog controller.
Known open issues: occasional input delay when shooting or interacting, untested missions.
See [PROGRESS.md](PROGRESS.md) for coverage, identified game routines and feature status.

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

Pushing a `vX.Y.Z` tag runs `.github/workflows/release.yml`, which publishes a **pre-release** with a
Windows, Linux and macOS _build kit_ (the sources plus a script that builds the game from the player's own
disc). CI never has the disc and `generated/` is never committed, so the playable builds are made locally
with the command above and uploaded to the same release. Step by step: [docs/RELEASING.md](docs/RELEASING.md).

Studio's current Export action still uses the old prebuilt argument contract;
use the shared command above for optimized releases until Studio adopts the
recipe/channel interface. Its packager detection and `packaging/` warning also
need that adoption; the generated recipe is maintained configuration, not a
forked packager.

# Disclaimer

This is a ai-assisted human-led project, meaning the code, framework fixes and reverse engineering analysis are largely ai-written but i always test the builds to make sure the game runs 100% with no issues.

# Other Ports

Other Syphon Filter 3 PC ports worth checking out. I think they've done an amazing job:

- [syphon-filter-3-recomp](https://github.com/alexbeavs-ps1-ports/syphon-filter-3-recomp) by alexbeavs-ps1-ports:
  a static recompilation of Syphon Filter 3.
- [Syphon-Filter-3-pc-port](https://github.com/astromen2009/Syphon-Filter-3-pc-port) by astromen2009: a PC port
  for Windows.
