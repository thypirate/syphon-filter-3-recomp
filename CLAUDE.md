# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this repo is

An investigation and static-recompilation project for **Syphon Filter 3 (USA), SCUS-94640**, built on the
[PSXRecomp](https://github.com/mstan/psxrecomp) framework (PolyForm Noncommercial 1.0.0). Two goals, in order:

1. **Understand** how the shipped game works (boot EXE, overlays, disc streaming, main loop) using REA on the
   original bytes. Findings go to `scratchpad.md` with addresses and evidence.
2. **Reproduce and test**: recompile it with PSXRecomp and check the native build against the Beetle PSX
   reference (`psx-beetle`) running the same disc.

The repo uses PSXRecomp's New Project Layout (scaffolded by `psxrecomp/tools/new_project_layout/setup_project.sh`
on 2026-11-28): game code and config at the root, `psxrecomp/` as a root-level submodule. Players pick settings
in the recomp-ui Dear ImGui launcher (Settings > Display / PGXP, Mods with each `sf3.*` package's `[[option]]`s,
read by the plugins through `psx_mod_current_option_value`). `CMakeLists.txt` builds it when `recomp-ui/` exists
(the submodule: the user's fork `thypirate/recomp-ui`, branch `master`, since 2026-12-06; launcher changes go
there, never to RetroPortingToolKit upstream) or `-DRECOMP_UI_ROOT=<checkout>` is given; otherwise it warns and
builds without a launcher (no wizard either). Push the recomp-ui fork before main, like the psxrecomp fork.

## Commands

```bash
# The generic disc tools are the ps1-recomp skill's (github.com/thypirate/psx-recomp-skills), not copied here:
SKILL=<psx-recomp-skills checkout>/skills/ps1-recomp
# Disc → files (read-only; disc is untrusted data, always run Python with -I)
python3 -I "$SKILL/scripts/extract_disc.py" "disc/Syphon Filter 3 (USA).bin" analysis/extracted
# Boot EXE / overlay → ELF32 MIPS LE, so Ghidra (via REA) loads it at the right address
python3 -I "$SKILL/scripts/psxexe_to_elf.py" disc/SCUS_946.40 build/SCUS_946.40.elf
python3 -I "$SKILL/scripts/psxexe_to_elf.py" --raw analysis/extracted/BIN/MENU.OVL --load 0x80XXXXXX build/MENU.OVL.elf

# Re-probe disc identity + first-pass JAL seeds (rewrites game.toml identity, catalog, seeds)
python3 psxrecomp/tools/new_project_layout/probe_disc.py "disc/Syphon Filter 3 (USA).cue" \
  --write-game-toml game.toml --write-catalog catalog_identity.json \
  --write-seeds seeds/ghidra_funcs.txt --disc-rel "disc/Syphon Filter 3 (USA).cue" --out-dir disc --players 1

# PSXRecomp pipeline (see psxrecomp/docs/GAME_PROJECT_SETUP.md "Local development loop")
./psxrecomp/tools/ci/build_emitters.sh
python3 psxrecomp/psxrecomp_cli.py generate --config game.toml --project-root . --disc "disc/Syphon Filter 3 (USA).cue"
python3 psxrecomp/psxrecomp_cli.py rebuild  --config game.toml --project-root . --build-dir build-release --no-pgo

# Boot smoke test: headless run with SCPH1001 + debug server; PASS = clean quit, frames advanced,
# reached --expect-state (default 4 = title). Output (screenshots, run report) in analysis/smoke/.
python3 scripts/smoke_boot.py --seconds 40

# RAM equivalence gate. See docs/EQ_GATE.md for profiles, fixtures and coverage.
python3 -I scripts/eq_gate.py --base-ref main --new build-win-pgxp/SyphonFilter3_Recompiled.exe --locate
python3 -I scripts/eq_gate.py --base <before>/SyphonFilter3_Recompiled.exe --new build-win-pgxp/SyphonFilter3_Recompiled.exe \
  --profile shipped --scenario tokyo_actions --savestate tokyo_actions:2600:120 --label camera
# Same build run several times: is it deterministic? (precondition for the gate)
python3 -I scripts/determinism_probe.py --runs 3 --rel-frames 5400
# Savestates of every campaign level (first gameplay frame) + the title menu, each verified in a fresh process.
# Run on a copy of a dev build (retail BIOS); redo after code/hook changes. Library in analysis/levelsaves/library
# (set1 = title + levels 0-10, set2 = levels 11-18, 12 slots per save folder). Test every fix on these levels.
python3 -I scripts/make_level_saves.py --exe <build copy>/SyphonFilter3_Recompiled.exe --title

# Frame rate + input latency with the real OpenGL renderer (A/B via the runtime's env knobs). Gameplay is
# reached by pressing Cross 5x (title -> One Player -> cutscene -> briefing -> Tokyo). --window visible to
# confirm (macOS can pace hidden windows differently). Results append to analysis/perf/results.jsonl.
python3 scripts/perf_probe.py --label NAME --window visible --warmup 60 --measure 30 \
  --press 15:BFFF --press 23:BFFF --press 31:BFFF --press 39:BFFF --press 47:BFFF [--env PSX_VSYNC=1 ...]

# Differential run vs the Beetle PSX oracle (needs psx-beetle, see below). Same disc + SCPH-1001 on both,
# same state-based input rules; output in analysis/oracle/<label>/ (montages, compare.json, RAM dumps).
python3 scripts/beetle_compare.py --label NAME [--compare-only]

# Timing vs Beetle: frame-locked write traces, guest-cycle anchors, CD command sequences.
python3 scripts/beetle_framelock.py --native-exe build-reference/SyphonFilter3_Recompiled --label NAME
# Input-locked: same pad schedule on both, frames counted from game EXE entry (PSX_INPUT_SCHEDULE, fork branch
# main of thypirate/psxrecomp). The title accepts input only after the intro movie (~rel 1140).
python3 scripts/beetle_framelock.py --schedule inputs/entry_cross.txt --rel-frames 5600 --label NAME \
  --native-exe build-reference/SyphonFilter3_Recompiled
python3 scripts/beetle_cycwatch.py [--set shell --hits 64] --native-exe build-reference/SyphonFilter3_Recompiled
python3 scripts/beetle_cdcmds.py --native-exe build-reference/SyphonFilter3_Recompiled
```

### Windows build (primary since 2026-12-03)

Builds are done natively on Windows with the retcomm `cmake-clang-v1` pack (llvm-mingw clang 22, UCRT; ships
cmake, ninja, ccache, zlib, SDL3 and Python 3.12, so no MSYS2 or Visual Studio is needed). Work in Git Bash and
source the pack's `env.sh` first in every shell: Git Bash puts its own `/mingw64/bin` ahead of the toolchain, and a
foreign `libstdc++`/`libc++` DLL makes tools exit non-zero with no output (`psxrecomp/docs/WINDOWS_TOOLCHAIN_TRAPS.md`).
Use the pack's `python` (or `py -3`); a bare `python` outside it is the Microsoft Store stub.

```bash
source ~/.local/share/retcomm/toolchains/cmake-clang-v1/latest/env.sh
./psxrecomp/tools/ci/build_emitters.sh --build-dir build-win-recompiler
export PSXRECOMP_GAME="$PWD/build-win-recompiler/psxrecomp-game.exe" PSXRECOMP_BIOS="$PWD/build-win-recompiler/psxrecomp-bios.exe"
python psxrecomp/psxrecomp_cli.py generate --config game.toml --project-root . --disc "disc/Syphon Filter 3 (USA).cue"
python psxrecomp/psxrecomp_cli.py rebuild --config game.toml --project-root . --build-dir build-win-pgxp --no-pgo \
  --no-toolchain-download --cmake-extra=-DSF3_PGXP=ON --cmake-extra=-DPSX_EXECUTION_PROFILE=ENHANCED \
  --cmake-extra=-DPSXRECOMP_REQUIRE_GAME_C=ON --cmake-extra=-DBUILD_TESTING=OFF
scripts/package_windows.sh build-win-pgxp build-win-x64-native SyphonFilter3-Windows-x64.zip
build-win-x64-native/SyphonFilter3_Recompiled.exe   # the launcher asks for the disc + BIOS once; tests use scripts/flicker_probe.py
```

- `PSXRECOMP_GAME`/`PSXRECOMP_BIOS` matter when an older `build-recompiler/` exists (e.g. macOS binaries copied
  over): the CLI searches it before anything else and would pick the wrong emitters.
- `generate` on Windows reproduces the macOS output byte for byte except the 12 static overlay shards and
  `AOT_STATIC_AUDIT.json`, which record the overlay compiler (clang here); variant counts are identical (10682).
- The fork's `runtime/runtime.cmake` defines `FMT_CONSTEVAL=` for the runtime: clang 22 otherwise rejects vendored
  fmt 9.1.0's consteval format checks (fork `fc57aa22`).
- `package_windows.sh` audits the exe against the disc and `bios/` with `port-common/tools/audit_exe.py` (numpy from
  `build-win-tools/venv`, about a minute) and zips with `zip` when present, otherwise 7-Zip (`C:\Program Files\7-Zip\7z.exe`); Git Bash
  has `unzip` for the test step.
- Symlinks need admin or Developer Mode on Windows, so `disc/` and `bios/` hold copies of the dump and BIOS.
- Not yet set up on Windows: REA/Ghidra for SF3 (REA runs in WSL, see the REA notes). The recomp-ui launcher is
  built in (submodule `recomp-ui/`).

### Package, PGXP and timing

`scripts/package_windows.sh` makes the local Windows package, always the PGXP flavor (`SF3_PGXP`, ON by default in
`CMakeLists.txt`); with vertex correction off it renders like the original. Players use the launcher; there are no .cmd
launchers (removed 2026-12-05 at the user's request). The defaults (game.toml `[video]` baseline + manifest option
defaults) are "Smooth": PGXP geometry, perspective textures, stable texture filtering, fine dithering,
`shaders/polish.pfx`, 1440p, 16:9, Smooth Motion 60 fps, windowed, camera collision on. Test runs set env overrides
through `scripts/flicker_probe.py` (`--no-launcher`). Windows builds are made on Windows; the old macOS cross-build is
gone from this file (last in commit `53a821f09a`).

PGXP: SF3 packs each projected vertex as x11 | y11 << 11 | (SZ >> 3) << 22 and rebuilds SXY per triangle
(FUN_8001e07c). The fork tracks such bit fields (`f980e9dc`): 95.5% precise triangles, 60 fps. Measure with
`geom_correction` + `screenshot_hires` (`screenshot`/`screenshot_file` are native VRAM and blind to PGXP).

Timing vs Beetle (details in the scratchpad): power-on to shell is cycle-exact, native reaches game entry earlier (the
CD drive model, not the game), and the game phase runs within about 1.8%. Align comparisons at game EXE entry
(`0x800FB368`). Input-locked, native makes the same 18 game-state writes as Beetle from title to gameplay; one open
divergence: native leaves the title on the Cross press at rel 900, Beetle takes the one at 1140.

Video baseline (`game.toml [video]`): 720p, vsync off, low-latency input, measured to hold 60.0 fps
(see scratchpad). The player's Internal resolution setting overrides the title's (4x when unsaved), so
this machine also has `build-release/settings.toml` with `internal_resolution='3x'`.

`rebuild` makes a Release binary: no debug TCP listener unless `PSX_DEBUG_SERVER=1` is set (the smoke test
does this). The debug server takes one JSON command per connection. The runtime's flags are `--headless`,
`--no-launcher`, `--bios`, `--disc`, `--debug-port`; there is no `--help`, and unknown flags launch the game.

Use `rebuild`, not a bare `cmake --build`: only `rebuild` stages `overlay_toolchain/`, without which every
overlay gap stays interpreted.

## Layout

- `disc/` (gitignored): the dump from `Downloads/Syphon Filter 3 (USA)/` (copies on Windows, symlinks on macOS)
  plus the boot EXE the probe extracted. `bios/SCPH1001.BIN` (gitignored): copy of / link to
  `Downloads/SCPH1001.BIN`.
- `analysis/` (gitignored): files ripped off the disc (`analysis/extracted/`, `manifest.tsv`). Never commit.
- `build/` (gitignored): analysis ELFs and other local build output.
- `game.toml`, `catalog_identity.json`, `disc_probe.json`, `.recomp.json`, `seeds/`, `symbols.toml`,
  `codegen_setup.*`, `CMakeLists.txt`: PSXRecomp title config, scaffold-generated; edit by hand as the
  investigation produces evidence.
- `generated/` (gitignored): recompiled game C, produced locally by `generate` from the player's own disc. It is
  derived from the game's code, so it is never committed; **never hand-edited** either.
- `packaging/kit/cmake_options.txt`: the kit's build flavor, the CMake options of every player build
  (`port-common/kit/README.md`, "Build flavor"). Run `scripts/check_kit_options.py` after a change to it.
- `evidence/` (gitignored): exported REA evidence bundles backing claims in `scratchpad.md`. They hold
  decompiled game code, so they stay local like other disc-derived data; `scratchpad.md` cites their IDs.
- `scripts/`: our own tools. `psxrecomp/tools/` has the framework's — use those, don't reimplement.

## Investigation workflow (REA)

- REA analyses MIPS only through its **Ghidra** provider. REA's MCP server needs `GHIDRA_INSTALL_DIR`
  pointing at `$(brew --prefix ghidra)/libexec` (Ghidra 12.2, Homebrew) in its launch environment.
- REA's raw-binary loader has no MIPS option, so wrap code with the ps1-recomp skill's `scripts/psxexe_to_elf.py` and open the ELF.
  The wrapper copies the bytes unchanged; addresses in REA equal PS1 RAM addresses.
- Overlays (`BIN/*.OVL`) have **no header**. Their first word is a small integer (MENU 7, MENU2 8, MOVIE 9,
  TITLE2 0xB, TITLE 0xC, INIT 0) — its meaning and the load address must come from the loader in the boot
  EXE, not from guessing.
- When finished, `export_evidence_bundle` to `evidence/<date>-<topic>.json` and `close_binary`.
- Map RAM addresses to file offsets in the boot EXE with `offset = addr - 0x80010000 + 0x800`.

## Testing against the original

PSXRecomp runs two independent processes with the same JSON debug protocol: `psx-runtime` (recompiled,
TCP 4370) and `psx-beetle` (Beetle PSX reference, TCP 4380). Tests drive both to the same milestone and
compare via the protocol (`read_ram`, `screenshot`, `fntrace_*`, …). Do not share input in lockstep; do not
fall back to another emulator. Test tiers: coverage (every function found statically is recompiled or
listed with a reason) → boot smoke (N frames, no unimplemented-instruction/hardware gap) → differential
(screenshots/RAM at milestones vs Beetle). Tests skip when the disc or BIOS is absent.

`port-common/docs/BEETLE_ON_WINDOWS.md` says how to build and run `psx-beetle`, muted and without a window; the
`beetle_*.py` scripts use `psxrecomp/runtime/build-win-beetle/psx-beetle.exe` when it exists. This port's source copy,
`analysis/oracle/beetle-psx-src`, has one more opt-in patch (`analysis/oracle/beetle_cdc_version.patch`, in
`mednafen/psx/cdc.cpp`): `PSX_BEETLE_CDC_VERSION=94` makes Test 0x20 report the SCPH-1001 controller (94/09/19 C0) like
the native runtime. Never build into another port's copy.

## Project Boundaries

- **Never commit** disc images, the BIOS, files extracted from the disc, or runtime dumps. The `.gitignore`
  from the scaffold covers `/disc/ /bios/ /analysis/ *.bin *.cue SCPH*.BIN`; keep it that way. Paths in
  committed files are repo-relative (`disc/...`), never `/Users/...`. Also local only: `generated/`, `evidence/`,
  `scratchpad.md`, `gameplay-recording/`, `plan.md`, build trees and the Windows zip (all gitignored).
- **Never modify generated code.** A wrong `generated/` file means fixing the recompiler or config.
- **Framework rules apply.** `psxrecomp/CLAUDE.md` is the framework's constitution: faithful core over
  per-game hacks, no printf debugging or log files (use the debug server), unknown is acceptable, guessing
  is not. Framework fixes go to the user's fork `thypirate/psxrecomp` (branch `main`, the submodule's
  branch), never to mstan/psxrecomp upstream, and never as patches in this repo.
- `port-common/` is a submodule on `thypirate/psx-port-common` (MIT, branch `main`); its `README.md` describes each part.
  Change shared code there, then bump the pointer in every port. `shaders/` here gets the shared presets at build time
  (untracked); a file of the same name committed there (`git add -f`; none today) overrides the shared one for this
  game only. After a change in `smooth-motion/` (shared part of `src/sf3_scene.c`), run the Smooth Motion identity gate
  in every port.
- **Evidence over inference.** A claim in `scratchpad.md` cites an address and an REA Evidence ID or a debug
  server observation. Anything else is listed under open questions. Static analysis never counts as having
  observed execution.
- **Remote.** GitHub `thypirate/syphon-filter-3-recomp` (public). Push only when the user asks; when
  main's submodule pointer moved, push the fork first so main never references a commit GitHub lacks. History
  was rewritten on 2026-11-29 to drop the once-tracked `scratchpad.md`; nothing disc-derived has ever been
  committed. Non-commercial use only (PolyForm NC): players bring their own disc and BIOS. With
  `.githooks/pre-push` enabled, every push to `main` builds a local playtest zip from a clean worktree
  (`scripts/test_build.sh`, log `dist/test-build.log`). Do not set `core.hooksPath` in this repo when Git has a global
  hook folder: that switches the secret check off. Releases publish only the build kits (`release.yml`):
  never upload a zip or exe compiled from `generated/`, it holds the game's code. Versions come from commit subjects
  (the `VERSION` file, set by each release's `chore: release X.Y.Z` commit). Details: `docs/RELEASING.md`.
- **Muted test runs.** Automated/headless runs make no sound: the test scripts set `SDL_AUDIO_DRIVER=dummy`
  (their `MUTED` env); do the same for any other launch.

## Conventions

- `scratchpad.md` (local only, gitignored, purged from history: never commit it) is the running log: baseline
  facts, findings, decisions, progress log, open questions, and a "Session handoff" at the end. Update it at the
  end of each session.
- Commit subjects: `feat: …` (new capability), `fix: …` (wrong behaviour corrected), `chore: …` (builds, pins,
  docs, config). Body explains why and the evidence.
- Bump the `psxrecomp` submodule deliberately, and record why in `scratchpad.md`. The submodule pointers are the only
  record of the framework commits; `scripts/package_source_kit.sh` refuses a submodule checked out elsewhere.
- Python that reads disc data runs with `-I`; extractor output goes in `analysis/`, never next to scripts.

## Smooth Motion identity gate

Run it before and after a change to the Smooth Motion code that must not alter anything (about 4-5 minutes). It compares
every picture, in-betweens included, and the guest state. Exit 0 = identical, 1 = different, 2 = incomplete, never a pass.
`--saves` is the `scripts/make_level_saves.py` library; both builds must load those states.

```sh
python -I port-common/tools/smooth_gate.py check --values scripts/smooth_gate.toml --saves <library> \
  --base <old build>.exe --new build-win-pgxp/SyphonFilter3_Recompiled.exe --out analysis/smooth-gate/<label>
```

Run it a second time with `--env SF3_SUBDIV_WHOLE=0 --env SF3_SUBDIV_WHOLE_CLAMPED=0` to reach the polygon-splitting code.
Run it a third time with `--env SF3_NEAR_CLIP=0` to reach `spin_word` (near-plane corners of spinning parts, in senate2-opening).
It does not cover compiled overlay code, the governor, Vulkan or scene functions its scenes never run.
