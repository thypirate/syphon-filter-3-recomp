# AGENTS.md

Guidance for coding agents working in this repository. `CLAUDE.md` has the full detail. Where the two differ,
`CLAUDE.md` wins. The owner's instructions and the current task come before both.

## What this repo is

This is a static-recompilation port of **Syphon Filter 3 (USA), SCUS-94640**, built on
[PSXRecomp](https://github.com/mstan/psxrecomp) (PolyForm Noncommercial 1.0.0). There are two goals, in order:

1. **Understand** the shipped game: boot EXE, overlays, disc streaming and the main loop. Work from the original
   bytes and record findings with addresses and evidence.
2. **Reproduce and test**: recompile the game with PSXRecomp and compare the native build against the Beetle PSX
   reference (`psx-beetle`) running the same disc.

Game code and config sit at the repo root. The framework is the `psxrecomp/` submodule, which tracks the owner's fork
`thypirate/psxrecomp` on branch `main`.

`psxrecomp/AGENTS.md` belongs to the upstream framework author. Its Beads database, `F:/` paths, campaign IDs and
build-serialisation rules apply to their machine, not this one. The framework's engineering rules in
`psxrecomp/CLAUDE.md` do apply (see Rules).

## Hard rules

- **Never commit disc-derived or proprietary data.** That covers disc images, the BIOS, files extracted from the
  disc, runtime dumps, `generated/` (recompiled game C), `evidence/` (decompiled code), `analysis/`, build trees,
  the Windows zip, `gameplay-recording/` and `plan.md`. All of them are gitignored; keep it that way.
  Players bring their own disc and BIOS.
- **Never commit `scratchpad.md`.** It is the local running log and was purged from history on 2026-11-29.
- **Never hand-edit `generated/`.** If a generated file is wrong, fix the recompiler or the config.
- **Framework fixes go only to the fork** `thypirate/psxrecomp` (branch `main`). Never send them to
  mstan/psxrecomp upstream, and never keep them as patch files in this repo.
- **Push only when the owner asks.** If main's submodule pointer moved, push the fork first, so that main never
  references a commit GitHub does not have.
- **Don't post issues or PRs** to any upstream without explicit approval.
- **Evidence over inference.** A finding cites an address plus an REA Evidence ID or a debug-server observation.
  Anything else goes under open questions. Static analysis never counts as observed execution.
- Committed paths are repo-relative (`disc/...`), never absolute (`/Users/...`).

## Commands

```bash
# Generate + build (use rebuild, not a bare cmake --build: only rebuild stages overlay_toolchain/)
./psxrecomp/tools/ci/build_emitters.sh
python3 psxrecomp/psxrecomp_cli.py generate --config game.toml --project-root . --disc "disc/Syphon Filter 3 (USA).cue"
python3 psxrecomp/psxrecomp_cli.py rebuild  --config game.toml --project-root . --build-dir build-release --no-pgo
python3 tools/sync_symbols.py                       # symbols.toml -> psx_symbols.h

# Ahead-of-time overlay compile (config in aot/overlays.json)
python3 psxrecomp/tools/aot_overlay_pipeline.py {extract,static,release} --profile aot/overlays.json \
  --game-toml game.toml --recompiler <recompiler> --work-dir <dir>   # see --help; extract verifies the images

# Tests and checks
python3 scripts/smoke_boot.py --seconds 40          # headless boot to title, debug server on
python3 scripts/beetle_compare.py --label NAME      # differential run vs Beetle
python3 scripts/beetle_framelock.py --schedule inputs/entry_cross.txt --rel-frames 5600 --label NAME \
  --native-exe build-reference/SyphonFilter3_Recompiled   # input-locked, frames from game entry 0x800FB368
python3 scripts/perf_probe.py --label NAME --window visible ...   # fps + input latency

# Windows x64 (native build with the retcomm cmake-clang-v1 pack, PGXP flavor; see CLAUDE.md "Windows build")
python psxrecomp/psxrecomp_cli.py rebuild --config game.toml --project-root . --build-dir build-win-pgxp --no-pgo \
  --no-toolchain-download --cmake-extra=-DSF3_PGXP=ON --cmake-extra=-DPSX_EXECUTION_PROFILE=ENHANCED \
  --cmake-extra=-DPSXRECOMP_REQUIRE_GAME_C=ON --cmake-extra=-DBUILD_TESTING=OFF
scripts/package_windows.sh build-win-pgxp build-win-x64-native SyphonFilter3-Windows-x64.zip   # local playtest only
```

Framework tests live in `psxrecomp/runtime/tests/` (C/C++) and `psxrecomp/tools/tests/` (Python). Tests skip when the
disc or BIOS is absent. Every framework fix ships with a test.

Run any Python that reads disc data with `python3 -I`. Extractor output goes in `analysis/`, never next to the
scripts.

## Runtime facts agents trip over

- Release builds open the debug TCP server only with `PSX_DEBUG_SERVER=1`. It takes one JSON command per
  connection. Native listens on 4370, Beetle on 4380.
- Runtime flags: `--headless`, `--no-launcher`, `--bios`, `--disc`, `--debug-port`, `--game-mode` (borderless
  fullscreen). There is no `--help`, and an unknown flag launches the game.
- `screenshot` and `screenshot_file` capture native VRAM and cannot show PGXP. Use `screenshot_hires` together with
  `geom_correction` to judge smooth geometry.
- Beetle chooses its BIOS by filename (`analysis/oracle/bios/scph5501.bin` is a copy of SCPH-1001). Without that
  file it silently boots OpenBIOS. Beetle also ignores `quit`.
- Don't share input between the two processes in lockstep, and don't fall back to another emulator.
- `build-release/settings.toml` sets the internal resolution to 3x on this machine. Keep it in mind when you
  compare frame rates.

## Layout

- `disc/` and `bios/`: the owner's dump and BIOS (copies on Windows, symlinks on macOS; gitignored).
- `game.toml`, `catalog_identity.json`, `disc_probe.json`, `seeds/`, `symbols.toml`, `CMakeLists.txt`: the
  title's config, edited by hand as evidence comes in.
- `aot/overlays.json`: ahead-of-time overlay images, including declared runtime patches.
- `scripts/`: this project's tools. `psxrecomp/tools/` has the framework's tools; use those rather than
  reimplementing them.
- `packaging/windows/`: `HOW_TO_RUN.txt` and `config.ini`; players start the exe and use the
  in-game recomp-ui launcher. `port-common/shaders/` (submodule thypirate/psx-port-common): the post-effect presets,
  polish.pfx named by game.toml `[video] post_shader`; each build copies them into `shaders/` (untracked), where
  the game reads them.
- `inputs/`: pad schedules for input-locked runs.

## Privacy

These rules apply to every agent. Where they differ from `CLAUDE.md` or a brief, the stricter rule wins.

- **Secrets.** Do not read, print, copy or send `.env` files, key files, tokens, credentials or an agent's own login
  file. If you find a secret in the project, stop and report the file and line, never the value. If one leaks, the owner
  rotates it first: removing a commit does not unsend it.
- **Personal data.** No personal email, home folder path or absolute local path in commits, issues, PRs, kits or web
  requests. Commits use the GitHub noreply address.
- **Owner's files.** Recordings, screenshots, saves and local notes are private. Do not publish one, or quote it in a
  public place, unless the owner names it.
- **Outside services.** Do not upload project files, disc data, BIOS files, savestates or decompiled code to a website,
  converter, paste site or AI tool. The agent the owner started is the only one that reads the project.
- **Scope.** Stay in your worktree and the paths your brief names. Do not change global settings or install packages
  without asking.
- **Before a push or a release**, check the diff and the kit for the points above, and report what you checked.

## Working alongside Claude (Codex, GitHub Copilot, OpenCode)

Claude, Codex, GitHub Copilot and OpenCode can all implement the planned features. Only Claude and Codex plan (write the
brief for each one) and review the diff. Only Codex does refinement. Claude tests the result and commits it after the
owner has playtested and OK'd it.

- **Your task**: `briefs/<item>.md` (local, not in git). Read it, then `CLAUDE.md` and the "Session handoff" in
  `scratchpad.md`.
- **Your own worktree and branch**: `git worktree add -b feat/<name> build-<name>-tree main` (add
  `/build-<name>-tree/` to `.git/info/exclude`). Never edit the main checkout or another agent's worktree.
  Framework (`psxrecomp`) or launcher (`recomp-ui`) changes go on a branch of that submodule inside your worktree.
- **Your own debug ports and build dir**: Codex uses 4510-4519, Copilot 4480-4489, OpenCode 4490-4499. Stop only
  processes you started, by PID, never by image name (other sessions run the same exe).
- **Muted, read-only test runs**: `SDL_AUDIO_DRIVER=dummy`, `SDL_AUDIODRIVER=dummy`, `PSX_REPLAY_RECORD_BOOT=0`.
  Copy savestates and memory cards into a scratch folder first; never write into `saves/` or the originals.
- **Files**: the brief lists the files you may change. Ask (through the owner) before touching others, above all
  `src/sf3_scene.c`, `src/sf3_near_clip.c` and `src/sf3_widescreen.c`.
- **Do not commit, merge or push.** Leave the changes uncommitted on your branch and deliver: a test zip from
  `scripts/package_windows.sh`, before/after numbers where the brief asks, and a short report (what changed and
  why, how the owner should test it, risks, what is left).
- Never put disc data, BIOS files, `generated/`, savestates or memory cards in git or in a zip.

## Conventions

- Commit subjects: `feat: …` (new capability), `fix: …` (wrong behaviour corrected), `chore: …` (builds,
  submodule bumps, docs, config). The body explains why and gives the evidence.
- Bump the `psxrecomp` submodule deliberately, and record the reason in `scratchpad.md`.
- Update the "Session handoff" at the end of `scratchpad.md` when a session ends. Read it first when you resume.
- Framework rules (`psxrecomp/CLAUDE.md`): a faithful core over per-game hacks; no printf debugging or log files
  (use the debug server); unknown is acceptable, guessing is not.
