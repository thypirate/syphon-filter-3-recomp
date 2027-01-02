# Syphon Filter 3 Recompiled 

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

- **Plays start to finish**: every mission was played through on Windows and the game beaten, with no crashes.
- **Boots** through a real SCPH-1001 BIOS or the bundled OpenBIOS. It plays the legal screens, intro movie, title
  screen, briefings and cutscene movies.
- **Native code**: the boot executable is recompiled in full, and 10 775 entries across the overlays run as native
  code. In gameplay almost nothing is left to the interpreter.
- **Controller**: DualShock analog mode with a deadzone, for one or two players. Memory card saves and save states
  work.
- **Releases**: build kits for Windows, Linux and macOS that build the game on your computer from your own disc (the
  latest is [v1.4.2](https://github.com/thypirate/syphon-filter-3-recomp/releases/tag/v1.4.2), see
  [CHANGELOG.md](CHANGELOG.md) for what changed). Releases hold no game code. On Windows, `SyphonFilter3.exe` in the
  kit builds and starts the game, with no Python install. The Mac build is tested on an Apple M1; Linux and macOS
  builds have not been played through.

# Features

You set everything in the game's launcher, and the main settings in the in-game menu too. The defaults are the
recommended setup.

- **High resolution**: up to 4K and beyond, windowed or fullscreen.
- **Widescreen up to 21:9** in gameplay. Story movies fill the width; menus, logos and the title stay 4:3.
- **60 fps Smooth Motion**: gameplay looks like 60 fps, while the game runs at its original speed with no extra
  input lag.
- **Smooth graphics**: no more PS1 wobble or warped textures. Pick "Faithful" for the original look.
- **In-game menu** in the game's style (F10, Ctrl+L or Select + L3): display, graphics, audio, game and system pages.
  The full menu needs the OpenGL renderer; other renderers keep the small menu.
- **Right-stick camera**, optional.
- **Mouse aim and remappable controls**, both optional.
- **Notice of a new version** in the launcher. The launcher tells you when a new version is out. It asks GitHub at most
  once a day and downloads nothing. GitHub sees your internet address, as with every visit. You can turn it
  off under Settings, General.

More options, such as colour presets, are in the launcher's Settings and Mods pages.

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
- Windows 10 or later (64-bit), Linux x64 or macOS (Apple Silicon or Intel), and about 3 GB of free disk space. Linux
  and macOS also need Python 3.11 or newer. The first build takes a few minutes on Windows, longer on Linux and macOS.

Downloads are on the [Releases](https://github.com/thypirate/syphon-filter-3-recomp/releases) page. A release is not
the game. Each platform has a **build kit**: the source plus a script that builds the game on your computer from your
own disc. It includes no game code, disc data or BIOS dump.

1. Download the kit for your system and extract it to a short path such as `C:\SF3`:
   `SyphonFilter3-vX.Y.Z-windows-x64-build-kit.zip`, `...-linux-x64-build-kit.tar.gz` or
   `...-macos-universal-build-kit.zip`.
2. Build. Windows: double-click **`SyphonFilter3.exe`** and pick your `.cue` (keep the `.bin` next to it). It builds
   the game, shows its location and starts it. The setup downloads the compiler. (`Build_From_Disc.cmd` also works; it
   needs Python.) Linux and macOS: `./build_from_disc.sh "/path/to/Syphon Filter 3 (USA).cue"`; `BUILD_FROM_DISC.txt`
   in the kit lists what they need.
3. Play. The game is **`build-release\SyphonFilter3_Recompiled.exe`**; `SyphonFilter3.exe` also starts it after a build
   (Linux and macOS: `build-release/play.sh`). If asked, point the launcher at your USA `.cue` and, optionally, your
   `SCPH1001.BIN`. Press **Play**. Your choices are saved, so next time just press Play.

The defaults are 1440p, 16:9 and Smooth Motion at 60 fps. Every option is in the launcher's Settings and Mods
pages; `HOW_TO_RUN.txt` in `build-release` describes them. On slower Macs (such as an M1), 16:9 at 1440p does not
reach a true 60 fps: choose 1080p, turn on Dynamic resolution, or play at 4:3.

The launcher has no cover art. To show your own, put a PNG, JPG or TGA image in `build-release\artwork\SCUS-94640\`. A
file with `front` in its name is shown first.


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

Releases are the build kits made by `.github/workflows/release.yml`; see
[docs/RELEASING.md](docs/RELEASING.md) for versions, the test build and publishing.

# Report a bug

Found a bug? [Open a bug report](https://github.com/thypirate/syphon-filter-3-recomp/issues/new?template=bug_report.yml).
The form asks for your kit version, system, settings and where in the game it happened. A screenshot, short video or
save state helps most. For a crash or freeze, also attach `psx_last_run_report.json` from the kit folder or its
`build-release` folder. It holds folder paths, so replace your user name in it first.

# Folder structure

```text
syphon-filter-3-recomp/
├── game.toml, game_options.toml   title config: disc identity, video defaults, options, code hook sites
├── symbols.toml                   names of identified game routines and addresses
├── seeds/, aot/, codegen_setup.*  recompiler inputs (function entry points, overlay list)
├── catalog_identity.json, disc_probe.json, .recomp.json   disc identity from the scaffold's probe
├── src/                           the port's own C: Smooth Motion (sf3_scene.c), widescreen, camera collision,
│                                  character geometry, distant character models, near-wall drawing
├── mods/preloaded/                one option package per feature (manifest.toml: its settings and defaults)
├── assets/                        the app icon and the README screenshot
├── packaging/
│   ├── windows/                   HOW_TO_RUN.txt (copied next to the built game) and config.ini
│   └── kit/                       BUILD_FROM_DISC.txt and the build-from-disc scripts for the release kits
├── scripts/                       our tools: packaging, boot smoke test, flicker and performance probes,
│                                  differential runs against Beetle PSX, disc extraction
├── inputs/                        scripted pad input for test runs
├── docs/                          RELEASING.md, TESTING.md (test variables) and notes
├── .github/workflows/            release.yml builds, checks and publishes the build kits; check-release.yml
│                                  checks a published release holds only kits
├── psxrecomp/                     the framework (submodule: thypirate/psxrecomp fork)
├── recomp-ui/                     the launcher (submodule: thypirate/recomp-ui fork)
├── port-common/                   shared post-effect presets (submodule: thypirate/psx-port-common)
├── CHANGELOG.md, PROGRESS.md      changes per release; coverage and feature status
└── VERSION                        the version: the only source, set by each release
```


# Legal

This port's original code is licensed under the [MIT License](LICENSE). The exceptions are the files that come
from the [PSXRecomp](https://github.com/mstan/psxrecomp) project template, listed in
[LICENSE-PolyForm.md](LICENSE-PolyForm.md): they stay under the PolyForm Noncommercial License 1.0.0, like
[PSXRecomp](psxrecomp/LICENSE) itself. `recomp-ui/` has its own [MIT license](recomp-ui/LICENSE).
`port-common/` (the post-effect presets, shared with the other ports) has its own [MIT license](port-common/LICENSE).

Builds and build kits include PSXRecomp, so they are for noncommercial use only. PSXRecomp's
[additional permissions](psxrecomp/PERMISSIONS.md) (free access, voluntary donations) apply to them. Releases must be
free to download and play.

Syphon Filter 3 and its artwork are © Sony Interactive Entertainment; no game data is included.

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
- **[Michroma](https://github.com/googlefonts/Michroma-font)** by the Michroma Project Authors (SIL Open Font License
  1.1): the font of the in-game menu, the save states screen and the launcher.
- **[OpenBIOS](https://github.com/grumpycoders/pcsx-redux)** from the PCSX-Redux project: the free PS1 BIOS
  bundled with releases.
- **[Beetle PSX](https://github.com/libretro/beetle-psx-libretro)** (Mednafen): the reference emulator the
  recompiled game is tested against.
- **PGXP** by iCatButler: the precise-geometry technique behind the Smooth mode.
- **[Ghidra](https://github.com/NationalSecurityAgency/ghidra)**: reverse engineering of the game's code.
- **[SDL3](https://github.com/libsdl-org/SDL)**, libchdr, zlib, libwebp, toml11, stb_image, xxHash, json11,
  TinyCC, the Python embeddable package (overlay toolchain) and the other libraries listed in
  [psxrecomp/THIRD_PARTY_ATTRIBUTION.md](psxrecomp/THIRD_PARTY_ATTRIBUTION.md).
- **astromen2009** ([Syphon-Filter-3-pc-port](https://github.com/astromen2009/Syphon-Filter-3-pc-port)) and
  **alexbeavs-ps1-ports** ([syphon-filter-3-recomp](https://github.com/alexbeavs-ps1-ports/syphon-filter-3-recomp)),
  for their Syphon Filter 3 ports. astromen2009's notes on the
  camera springs, muzzle flashes and mouse-aim call sites pointed us to the right places in the game's code.


# Disclaimer

This is a ai-assisted human-led project, meaning the code, framework fixes and reverse engineering analysis are largely ai-written but i always test the builds and features to make sure the game runs 100% with no issues.

