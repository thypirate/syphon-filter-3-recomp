# Gate a change

Run the RAM gate before shipping changes that should preserve guest state. Use
the same profile on both builds. A change to an enabled gameplay option may
produce an expected difference in `shipped`.

```bash
python -I scripts/eq_gate.py --base-ref main \
  --new build-win-pgxp/SyphonFilter3_Recompiled.exe --locate --label ram-check
python -I scripts/eq_gate.py --base build-before/SyphonFilter3_Recompiled.exe \
  --new build-win-pgxp/SyphonFilter3_Recompiled.exe --profile shipped \
  --scenario tokyo_actions --savestate tokyo_actions:2600:120 --label camera-check
```

`--base-ref` resolves a commit and reuses a matching clean
`build-testbuild-tree` when available. Otherwise it builds a detached
`build-eq-base-<commit>-tree` with that commit's submodule pins. The build log
is `eq-base-build.log` in the detached tree. Use an existing pre-change
executable with `--base`. Both executables need their staged `game.toml` and
overlay toolchain. Supply your own disc and SCPH-1001 BIOS in the usual
`disc/` and `bios/` locations.

## Profiles

| Option | `faithful` (default) | `shipped` | Control |
| --- | --- | --- | --- |
| PGXP vertex correction and perspective textures | Off | On | `PSX_GEOMETRY_CORRECTION`, `PSX_PERSPECTIVE_TEXTURING` |
| PGXP depth buffer | Off | Off | `PSX_PGXP_DEPTH` |
| Smooth Motion | Off | On | `SF3_60FPS` and the package enable flag |
| Widescreen | 4:3 | 16:9 | `SF3_WIDESCREEN` and the package enable flag |
| Camera wall collision | Off | On, Original camera mode | `SF3_CAMERA_COLLISION`, `SF3_STEADY_CAMERA` |
| Right-stick camera | Off | Off | `SF3_RIGHT_STICK_CAMERA` |
| Fast Mission Loads | Off | On | `mods/state.toml` feature `sf3.enhancement.fast-loading/fast-loading` |
| Distant character models | Original | Full models | `SF3_FULL_MODELS` and the package enable flag (`SF3_DRAW_DISTANCE=1.0` pins base builds from before the scenery distance option was removed) |
| Near clip and character geometry | Off | Manifest defaults | `SF3_NEAR_CLIP` and the package enable flags |

Both use headless software presentation at 1x, muted audio, real BIOS boot,
and no playable replay recording. The gate stages trusted manifests and
private settings beside copies of the executables. It uses each executable's
staged title configuration for its runtime and patch definitions. Both runs
use a common empty `game_options.toml`. A new profile reads no player's
settings or third-party packages. Cache files generated in the staged
install are reusable. A pair that compiles new cache entries is tried again.

## Scenarios and fixtures

Use `--scenario NAME` more than once to run a subset. Without it the gate runs
every schedule in `inputs/eq/`. The headers set `# rel-frames: N` and may add
`# expect: FRAME SIGNAL VALUE` for state, level, variant or night vision,
or `ramN@0xADDRESS` (N = 8, 16 or 32) for a scenario-specific RAM value.
A negative VALUE wraps to the field size, so -1 on `ram16@` means 0xFFFF.
Schedules count from game entry or from a copied state load. Each line is
`frame pad [hold [lx ly rx ry]]`. Pad words are active-low hex. Stick axes are
bytes from 0 to 255 with 128 at center. Both builds need the analog schedule
change for a schedule containing axes. State-based routes use the debug
server's digital input route after load.

`# card-fixture: bugs5/cards3` resolves under the local `analysis/` folder
or the primary checkout's `analysis/`. Add `# state-slot: NN` for a copied
SCPH-1001 state, using the zero-based file slot. A route can also start with
the same side's output cards from `# card-from: NAME`. Use
`# card-write: required` with `# card-file: NAME` to require a native save, or
`card-file` with `card-from` to require SIO reads from that save's data block.
`# card-read-from: FRAME` resets the bounded SIO summary before choosing
the save, after the initial card scan.
The installed fixture and the player's cards are read-only to the gate.

## Read the result

`analysis/eq/<label>/report.json` includes the profile, window, timings, card
hashes, checkpoint values and first differing frame. Each timestamped run
keeps its own outputs and `coverage.md`. The table lists PCs confirmed by
dispatch, block probes or writes. Release tracing cannot observe every compiled
instruction. No observed hit means reachability is unconfirmed for that address.
Even an observed PC can belong to a disabled feature in the chosen profile.

A matching entry frame gives an ordered comparison from power-on. When entry
frames differ, the gate compares frame-local counts, cycles and the sum of RAM
addresses and values from game entry. `--locate` records the first differing
frame's accesses and reports their address, value, PC and return address when
available. Card bytes are compared after shutdown. The gate checks equivalence
for these inputs. Use the Beetle comparison for hardware fidelity.

`--savestate SCENARIO:REL:FRAMES` requests a save on BASE at the selected
relative frame and reports the request and completion frame window. Both builds
then load that exact file and compare the selected continuation length. A NEW
refusal is recorded with BASE's state stamp as a compatibility result. Exit
codes are 0 for identical, 1 for differences, and 2 for an incomplete run.

## Scenario limits

`convoy_death` checks armor and health before damage and after the checkpoint
restart. Those addresses belong to heap objects allocated by this fixture.
`convoy_pickup` checks the PK-102 reserve and ownership bit after Logan
collects the dropped weapon.

Use the per-run coverage table to see unconfirmed PCs. Keep
`tokyo_analog` out of a comparison with a build that predates analog input
schedules.

## Fixture states and runtime changes

A savestate holds a codegen hash and an ABI tag. A runtime that changes either
one refuses older states, and the state scenarios then stop with ERROR
(`boot_state: reject — codegen_hash=...` in the run's `runtime.log`). Re-save
the fixture states on the new runtime, in a new fixture folder, and point the
headers at it. The current fixture, `bugs5/cards3`, holds the states of
`bugs5/cards2` re-saved on PSXRecomp edcc0c71 (codegen hash 0x3D236394): each
old state was converted, loaded and saved again one frame later. It uses file
slots 00 (Montana intro), 01 (Montana, night vision off), 02 (night convoy)
and 03 (Tokyo hotel corridor). Its cards are copies of the ones in
`bugs5/cards2`, which copied `bugs5/cards1`. For a cross-ABI
comparison, select boot and new-game routes or provide fixtures compatible with
both builds.
