**Title:** Apply a title's overlay region floor at game entry

### Problem

A lowered `[runtime] overlay_region_floor` (or `PSX_OVERLAY_REGION_FLOOR`) is applied in `main.cpp` when the
game config loads, before the BIOS runs. `phys_is_overlay_region()` then classes `[floor, text end)` as overlay
code from power-on. An LLE boot runs the real BIOS shell from RAM `0x30000–0x5B000` before the game exists, so
with a floor below that range the shell is treated as overlay code.

Reproduction: Syphon Filter 3 (USA, SCUS-94640), SCPH-1001, LLE boot (`PSX_BIOS_HLE=0`), empty overlay cache,
floor `0x10000`. Execution jumps to `PC=0x00000000` at frame 386 (`bios phase: end=exit_no_game_entry`,
885 shell dispatches interpreted). The same boot with the default floor reaches game entry at frame 985. HLE
boots skip the shell and are unaffected.

The title needs the lowered floor because it patches its own EXE text at runtime (`jalr` → `nop` at
`0x8001E0D0` inside a per-frame function). Below the default floor that function fails the text-image guard and
is interpreted forever; with the floor at `0x10000` it becomes overlay-cache eligible.

### Change

- `dirty_ram_interp.c/.h`: keep a boot-phase floor (game text end) and an entry-phase floor (the title's
  override, or the same text end). `dirty_ram_set_overlay_floors()` registers both, and
  `dirty_ram_overlay_floor_on_game_phase()` selects one.
- `fntrace.c/.h`: new `g_fntrace_game_phase_hook(int game_started)`, called on game entry **before** the
  entry baseline clear (which reads the floor), on `fntrace_restore_game_started()` with the restored state,
  and on `fntrace_set_game_range()` (not started). Null by default, so tests that link `fntrace.c` alone are
  unaffected.
- `main.cpp`: the config key and the env override set the entry floor (same kernel-window clamp, env still
  wins), register both floors, and wire the hook. The startup log shows both phases when they differ.
- `runtime/tests/test_overlay_region_floor_config.py` (already registered): guards the phase wiring. It fails on
  the previous code with an explicit assertion.

Titles without an override are unaffected: both phases use the game text end.

### Verification (macOS arm64, Release)

| Check | Before | After |
|---|---|---|
| SF3 cold LLE boot, floor `0x10000` | PC 0 at frame 386 | game entry at frame 985 |
| SF3 HLE boot, floor `0x10000` | entry frame 437 | entry frame 437 |
| SF3 Tokyo gameplay, interpreted dispatches (120 s, warm) | ≈29 400 (default floor) | ≈118 HLE / 104 LLE |
| `overlay_region_floor_config_test` | — | passes |
| Runtime ctest (macOS) | 78/448 not passing | same 78/448 |

The 78 are identical before and after on this host and predate the change: GNU `--gc-sections` on Apple ld,
missing shared-core include paths (`mips_recomp/decoder.h`, `recomp_image/image_reader.hpp`), and unrelated
undefined symbols. A Linux CI run would be the complete check.

Not tested: other titles that set `overlay_region_floor` (Driver 2 is named in the code comment). For them, the
override now takes effect at game entry instead of at power-on.

🤖 Generated with [Claude Code](https://claude.com/claude-code)
