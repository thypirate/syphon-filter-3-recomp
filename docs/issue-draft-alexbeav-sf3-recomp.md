**Title:** Findings from an independent SF3 port: fixed-address overlay profile, zero-filled arena seeds, fork drift, metadata

Hi! I've been working on a separate local PSXRecomp project for Syphon Filter 3 (USA, SCUS-94640, same disc
SHA-1 `4abe3007…`, SCPH1001) and compared it with this repository. Some findings may be useful to you. All of
these come from reading this repo at `50ab915` (2026-11-16); I haven't built or run your packages.

### 1. The six `BIN/*.OVL` overlays load at fixed addresses without relocation, so they can be AOT-compiled

Static analysis of `SCUS_946.40` (Ghidra) shows the loaders read whole files from `\BIN\%s;1` into fixed
destinations:

| Overlay | Load address | Size |
|---|---|---|
| `INIT.OVL` | `0x8015E978` | `0x11DB0` |
| `TITLE.OVL` / `TITLE2.OVL` | `0x80150950` (shared slot) | `0x8838` / `0xE028` |
| `MOVIE.OVL`, `MENU.OVL`, `MENU2.OVL` | `0x80146950` (staging) | `0x59F0` / `0x97F0` / `0x92E0` |

Two independent checks:
- The loader's hard-coded end pointers equal `0x80150950 + size` for TITLE (`0x80159188`) and TITLE2
  (`0x8015E978`).
- The main loop calls overlay code at fixed addresses that land inside the predicted overlay:
  `0x80156B24` (TITLE), `0x80159DE8` and `0x80159FD0` (TITLE2), `0x8014F51C` (MENU), `0x8014F07C` (MENU2).

An `aot/overlays.json` with six `fixed_address_files` images, those entries, `cross_image_call_roots`, and
`words` / `pointer_strings` checks (14 loader instructions plus the 39-entry level-name table at `0x8010F594`)
verifies 6/6 against the disc. On upstream psxrecomp `6cf17f85` it produced 10,086 audited static variants
(`all_guards_match_known_input_bytes: true`). In a 90 s headless run all overlay dispatches were native
(156,626), none interpreted. Your fork's `tools/aot_overlay_pipeline.py` supports all of these methods. I'm
happy to share the profile.

### 2. 250 probe seeds point into a zero-filled hole in the boot EXE

The EXE file is all zeros over `0x80146950–0x80170728` (the overlay arena; BSS ends at `0x80146950`).
`probe_disc.py` takes boot→overlay JAL targets as seeds, so 250 of the 2,284 seeds (71 staging, 56 slot,
123 INIT) are in that hole. On upstream, `generate` emitted 743 main-EXE functions from those zeros. The
runtime's `PSX_STATIC_CODE_VALID` text guard stopped them from running, which I observed at runtime. They're dead weight, but
worth checking on your fork, which split from upstream on 2026-08-28.

### 3. The framework fork is far behind upstream

`Alexbeav/psxrecomp@578bd3b` splits from `mstan/psxrecomp` at `00438851` (2026-08-28). It's 33 commits ahead
and 3,008 behind upstream `6cf17f85`. Note that upstream `master` `66062219` currently fails CMake configure:
two tests under `tools/tests/` aren't registered. `6cf17f85` configures cleanly.

### 4. Small metadata inconsistencies

- `project-manifest.toml`: `[release] version = "0.1.3"` but the README says v0.1.5. `[release_binding]` still
  names 0.1.0 / v0.2.3, and `executable_sha256` is empty.
- The README says it's built on `mstan/psxrecomp`, but the submodule is the `Alexbeav/psxrecomp` fork.
- The README badges point at `Alexbeav/syphon-filter-3-recomp`, which now 404s.

### 5. Optional: 60 fps and input latency on macOS

On a 60 Hz panel (OpenGL, Tokyo gameplay), the default `vsync = on` plus the wall-clock pacer gave 54.7–57 fps
with ~7 ms blocked in the swap. With `[video] vsync = "off"` (pacer only) it held 60.0 fps (p95 frame 17.4 ms,
swap block 0.3 ms). Cost: possible tearing.

Game-state notes in case they help with probes: state word `0x80121B88` (4 title, 7 menu, 3 load, 1→8
briefing, 0 gameplay), level index `0x8012E2C4` (0 = TOKYO), and Cross ×5 from the title reaches Tokyo
gameplay.

Thanks for the port!
