# Progress

Status of the Syphon Filter 3 (USA, SCUS-94640) port. Last updated 2026-12-30 (v1.4.1).

This project is a **static recompilation**, not a source decompilation: [PSXRecomp](psxrecomp/) translates
the game's MIPS code into C automatically, so the game runs natively without the original code being
rewritten by hand. "Decomp" progress below therefore tracks two things:

- **Recompilation coverage**: how much of the game's code runs as native compiled code.
- **Understanding**: how much of that code we have identified, named and documented, which is what the
  enhancements (widescreen, camera collision, geometry fixes) are built on.

## At a glance

| Area | Status |
|---|---|
| Boots to title, menus, briefings, movies | ✅ |
| Gameplay | ✅ Every mission played start to finish on Windows, game beaten with no crashes (again on v1.0.0) |
| Code compiled ahead of time | ✅ 10 775 native entries across the boot executable and 11 overlay images |
| Code still interpreted in gameplay | ✅ Negligible: the game's object stubs only (~118 calls / 2 min) |
| Level overlays covered | ✅ All five: GENERIC, JUNGLE3, AFRICA1, AFRICA2 and ARENA1 (all 20 arenas) |
| Functions identified and documented | 🟡 ~50 key routines (renderers, camera, loaders, frame loop) |
| Symbol map (`symbols.toml`) | 🟡 46 routines named (`emit = false`) |
| File formats | 🟡 `.FOG` and overlay headers decoded; `.HOG` and `.RFF` not yet |
| Frame rate | ✅ Smooth Motion: 60 fps from two in-between frames per 20 fps game frame (on by default, OpenGL); game logic unchanged |

✅ done · 🟡 partial · 🔴 not started

## Recompilation coverage

Ahead-of-time (AOT) native code per image, from `generated/AOT_STATIC_AUDIT.json`:

| Image | Native entries |
|---|---:|
| `BIN/INIT.OVL` (level and session setup) | 2 525 |
| `BIN/TITLE2.OVL` | 2 133 |
| `BIN/MENU.OVL` | 1 681 |
| `BIN/MENU2.OVL` | 1 631 |
| `BIN/TITLE.OVL` | 1 172 |
| `BIN/MOVIE.OVL` | 944 |
| Self-patched world renderer (`SCUS_946.40` at `0x8001E07C`, patched variant) | 318 |
| `FOG2/ARENA01.FOG` level overlay | 185 |
| `FOG/AFRICA2.FOG` level overlay | 89 |
| `FOG/JUNGLE3.FOG` level overlay | 85 |
| `FOG/AFRICA1.FOG` level overlay | 4 |
| BIOS resident helpers | 7 |
| `FOG/TOKYO.FOG` (GENERIC level overlay) | 1 |
| **Total** | **10 775** |

The boot executable itself (`SCUS_946.40`) is recompiled in full: 13 373 functions in
`generated/SCUS_946.40_full.ranges`.

**Measured in Tokyo gameplay (2 minutes, 2026-12-03):**

- **Native:** about 82 000 dispatches.
- **Interpreted:** about 118 dispatches. These are the object-registry stubs (`jalr a1,t0` fragments), which the
  recompiler declines on purpose.
- **Self-modifying code:** the game patches its own world renderer (`0x8001E0D0`) during gameplay. Its patched
  form is now compiled as a separate guarded variant, so it no longer runs in the interpreter.

**Level overlays:** the entry points of all five level overlays are declared, so every mission runs its level
code natively (AFRICA2 went from about 501 000 interpreted instructions to none). No level overlay is compiled at
run time any more.

## Understanding the game

Names are ours. "Observed" means read from code or bytes; anything still uncertain is marked open.

### Startup, main loop and frame timing

| Address | Role |
|---|---|
| `0x800FB368` | Boot entry: clears BSS (`0x801221D8`–`0x80146950`), sets `$gp = 0x80121938` |
| `0x80029ED8` | Early initialisation (two 0x44-byte records; purpose open) |
| `FUN_8002c3f8(state, enter)` | Game-state switch: gameplay, title, menu, briefing, FMV |
| `FUN_8002b138`, `FUN_80068fa8(player)` | Gameplay state update (second player in split-screen arenas) |
| `FUN_800142f4` | End of frame: present, then wait until 3 vblanks have passed (`[0x80121984] = 3` → 20 fps) |
| `0x800F7660` | PsyQ `VSync` |
| `FUN_80017dd0` | State-change path |
| `0x80010750` | Word `memcpy` |

### Files, levels and overlays

| Address / table | Role |
|---|---|
| `FUN_8002acbc(level)` | Level load: `\FOG%s\%s.FOG;1`, then INIT.OVL and the level's resources |
| `FUN_8002aeac` | Session initialisation |
| `FUN_800268f4(fogpath)` | Mounts a `.FOG` archive as a virtual filesystem |
| `FUN_8002bc20(name, cb)` | Asynchronous overlay load (skips the resident overlay) |
| `FUN_800a6880` | Asynchronous file read |
| `FUN_801b1ab0` | Loads the per-level overlay into the slot at `0x80150950` |
| `0x8010f594` | Level name table: 39 entries (19 missions in `FOG/`, ARENA01–20 in `FOG2/`) |
| `0x8010BAC0` | Object registry (`OBJ_LIT`, `OBJ_GLSS`, …): stubs patched with level code on load |

**Formats decoded:**

- **`.FOG` container:** a header, then 18 entries of 28 bytes (name, start sector, sector count) in
  2048-byte sectors. Each one holds a level's `.RFF`/`.HOG`/`.BIN`/`.DAT` files, its own copies of the
  shared overlays (all identical to `BIN/`), and the level overlay.
- **Overlay header:** a `u32` ID, then 9 zero words; the content starts at `+0x28`. The ID meanings are
  only partly known.

### Rendering

| Address | Role |
|---|---|
| `FUN_8001e07c` | World renderer: cells, vertex triples, polygons from indices; far limit `[0x80121950] × 1.375` |
| `FUN_8001b10c`, `0x8001BC50` | Character renderers (flat and Gouraud) built from rigid body parts |
| `FUN_8001adc4`, `FUN_80018cb0`, `FUN_8009c6d8` | Section/object visibility tests (origin vs depth and half-width) |
| `0x8001FECC`, `FUN_80021588` | Subdivision of near polygons (2×2 recursive, textured sub-quads) |
| `FUN_80012de8` | Dynamic object list (13 spawners) |
| `0x8001EDB4` | Ordering-table overflow drop (polygons too far are not drawn) |

### Camera

| Address | Role |
|---|---|
| `0x8012D120` | Final camera: 3×3 rotation and eye position |
| `FUN_80031A48`, `FUN_80031B18` | Build the camera transform and copy it into the render node |
| `FUN_80030B64` | Camera object list (follow, orbit and spline modes) |
| `FUN_800307FC` | Look-at follow (desired position, spring, orientation) |
| `FUN_800BA114`, `FUN_800B9C64` | Nearby static collision faces (used by the camera-collision enhancement) |
| `FUN_8009f988` | Arm aiming |

## Enhancements

| Feature | Status |
|---|---|
| Widescreen 16:9 and up to 21:9 in 3D gameplay | ✅ (story movies fill the width; menus, briefings and the title stay 4:3; side bars black or filled) |
| Geometry correction (PGXP), perspective-correct textures | ✅ |
| Characters: full sub-pixel correction without face holes (precise culling) | ✅ default |
| Characters: original PS1 shape with perspective-correct textures | ✅ option |
| Camera collision (no camera inside walls) | ✅ default |
| Near-plane clipping (no polygons vanishing near the camera) | ✅ |
| Analog controller, two players | ✅ |
| Launcher settings instead of `.cmd` files | ✅ the `recomp-ui` launcher is built in |
| In-game menu (F10) and save states screen (F7) in the game's style | ✅ |
| Releases | ✅ build-from-disc kits for Windows, Linux and macOS (no game code in a release); local test build after every push |
| Higher draw distance | ➖ removed 2026-12-11: scenery keeps the original distance (faithful port) |
| Character depth test (held guns stay in front of the leg) | ✅ default |
| Distant characters keep their full model | ✅ on by default (the PS1's simpler far model is skipped) |
| 60 fps (Smooth Motion) | ✅ on by default: in-between frames for world, characters, objects, fire and particles, HUD, scopes and screen fades; one player and split screen; 4:3 to 21:9; OpenGL only; in-betweens are skipped when the GPU can't keep up |
| Render thread | ✅ on by default: steadier 60 fps, no sound cuts on heavy levels |
| Mouse aim, right-stick camera, key and button remapping | ✅ options |
| Performance display (F) | ✅ frame rate, frame times, sound buffer, renderer |
| SMAA and FXAA anti-aliasing | ✅ SMAA in the best picture preset |
| Colour presets (Polish, Vivid, Cinematic, Crisp) | ✅ 3D world only; HUD, text and movies keep their pixels |
| Smoother movies (bicubic filter) | ✅ default |

## Next steps

1. A Vulkan renderer option, and selective decompilation of the routines the enhancements rely on.
2. Keep `symbols.toml` in step with new findings; promote entries to `emit = true` only where a host hook needs them.
3. Decode `.HOG` and `.RFF`.

## Updating this file

Update it whenever coverage changes:

- **Native entries:** re-read the totals from `generated/AOT_STATIC_AUDIT.json` (`image_coverage`).
- **Function count:** count the `F` lines in `generated/SCUS_946.40_full.ranges`.
- **Identified routines:** add a routine to the tables when it is identified, with a short role. Keep the
  evidence in the project notes rather than here.
