/* Syphon Filter 3: longer draw distance (experimental).
 *
 * SF3's view distance is set by its fog, not by the cell far limit: each area's fog word [0x8012194C] (low half =
 * fog start, high half = shift; written with the far distance [0x80121950] by the section setup around
 * 0x8001D2E8/D368/D67C) fades polygons to the fog colour, and the world renderer drops a polygon once it is fully
 * fogged (0x8001EDB4). The game always puts the far limit past the fog end (Costa Rica: fog end ~2400 SZ, limit
 * 3434; Kabul: 6144 / 7040), so raising the limit alone draws nothing new (checked 2026-12-03). This package
 * therefore moves the fog start out by the chosen factor wherever the fog word is read -- the world renderer
 * (0x8001E22C, copy into scratchpad 0x1F8003A8) and the two model/object renderers that fade with it (0x800115AC,
 * 0x80019CBC) -- and raises the cell far limit to cover the new fog end. The fog's own length is unchanged.
 *
 * Cell far limit: FUN_8001e07c draws the level as cells and keeps a cell only if one of its four projected
 * corners is on screen and nearer than t9 = [0x80121950] * 1.375 (0x8001E2D8..0x8001E2F0; hook 0x8001E2F4). It is
 * raised to the scaled limit or the new fog end plus a cell margin, whichever is larger. Ceiling: each transformed
 * vertex's depth is packed as (SZ >> 3) into a 10-bit field (0x8001E8D0, no clamp), so beyond SZ 8191 it wraps and
 * breaks polygon order and fog; limit and fog end stay under 7168 SZ. Areas without fog (word 0x3FFF) are left as
 * they are. Objects keep their own distance tests and may pop in nearer than the new fog end.
 *
 * Distant characters: each character type has its full model at type+0x20 and may have a simpler one at type+0x24
 * (a henchman: 0x1FE0 vs 0x1170 bytes of model data). The character draw loop (FUN_80019c18) picks the simpler one,
 * per draw, when the character's depth value is 0x400 or more and the camera is not in an aiming mode
 * (0x8001A5B0..0x8001A5E0; FUN_8004c0ac). The hook on its store, sw $v1,0xB0($sp) at 0x8001A5E0, puts the full
 * model back in $v1 ($v1 is not read again before it is overwritten), so the full model is drawn at any distance.
 * The simpler model is kept when the frame's primitive buffer is nearly full: the game writes primitives from the
 * work base [0x80142EDC] into one of two buffers ([0x801221EC] / [0x801221F0], size [0x801219A4]: 0x1B550 bytes in
 * the Mine) and does not check the room while drawing characters. Characters come first in a frame (then scenery,
 * then objects), so the guard looks at the whole previous frame (track_frame_use): within 16 KB of the end, distant
 * characters keep the simpler model for a second. Measured 2026-12-05 (write trace on the work pointer): a full
 * henchman draw takes 2.0-3.8 KB against 1.0-1.9 KB for its simpler model, the player 6.5-8.8 KB; full models add
 * 0-3 KB to a frame; the busiest frames of 36 savestates use 67% (Mine, 75 KB of 112 KB) and 66% (Tokyo, 64 of 96).
 *
 * Launcher: Mods > Draw Distance > Distance (original / far / farther / maximum) and Distant characters: full
 * model. SF3_DRAW_DISTANCE=<factor> (e.g. 1.5) and SF3_FULL_MODELS=0/1 override them for a test run; debug:
 * mod_cmd sf3_dd [factor | reset]. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mod_plugins.h"
#include "cpu_state.h"

#define T0 8
#define T1 9
#define T9 25
#define SZ_CAP 7168
#define CELL_MARGIN 512 /* a cell is kept when one corner is in range: cover the rest of the cell */
static float s_factor = 1.0f;
static uint32_t s_game_limit, s_limit, s_hits, s_fog, s_game_fog;
static int s_full_models = 1;
static uint32_t s_full_kept, s_low_for_room;
static uint32_t s_min_room = 0xFFFFFFFFu; /* least room seen at the hook since the last "reset" (debug) */

/* Fog end in SZ of a fog word, or -1 without fog (shift 0, e.g. the 0x3FFF "no fog" word): the renderer drops a
 * polygon once (0.75 * SZ - start) << shift passes 0x1000. */
static int fog_end_sz(uint32_t fog) {
    const uint32_t start = fog & 0xFFFFu, sh = fog >> 16;
    return sh && sh < 16 ? (int)((start + (0x1000u >> sh)) * 4u / 3u) : -1;
}
/* The fog word with its start moved out by s_factor, the new fog end staying under the cap. */
static uint32_t scaled_fog(uint32_t fog) {
    const uint32_t start = fog & 0xFFFFu, sh = fog >> 16;
    if (s_factor <= 1.0f || !sh || sh >= 16) return fog;
    const uint32_t len = 0x1000u >> sh;
    const uint32_t max_start = (uint32_t)((SZ_CAP - CELL_MARGIN) * 3 / 4) > len ?
                               (uint32_t)((SZ_CAP - CELL_MARGIN) * 3 / 4) - len : 0;
    uint32_t ns = (uint32_t)((float)start * s_factor);
    if (ns > max_start) ns = max_start;
    if (ns < start) ns = start;
    return (sh << 16) | ns;
}
static void fog_world(struct CPUState* cpu, uint32_t a) {   /* sw $t0,0x3a8($v1) */
    (void)a;
    s_game_fog = cpu->gpr[T0];
    cpu->gpr[T0] = scaled_fog(cpu->gpr[T0]);
}
static void fog_model_t9(struct CPUState* cpu, uint32_t a) { (void)a; cpu->gpr[T9] = scaled_fog(cpu->gpr[T9]); }
static void fog_model_t1(struct CPUState* cpu, uint32_t a) { (void)a; cpu->gpr[T1] = scaled_fog(cpu->gpr[T1]); }

static void far_limit(struct CPUState* cpu, uint32_t a) {
    (void)a;
    const int32_t t9 = (int32_t)cpu->gpr[T9];
    s_game_limit = (uint32_t)t9;
    s_hits++;
    s_fog = psx_mod_read_word(0x1F8003A8u); /* this call's (already scaled) fog word */
    if (s_factor <= 1.0f || t9 <= 0 || t9 >= SZ_CAP)
        return;
    int32_t v = (int32_t)((float)t9 * s_factor);
    const int fe = fog_end_sz(s_fog);
    if (fe > 0 && fe + CELL_MARGIN > v) v = fe + CELL_MARGIN;
    if (v > SZ_CAP) v = SZ_CAP;
    if (v < t9) v = t9;
    cpu->gpr[T9] = (uint32_t)v;
    s_limit = (uint32_t)v;
}

#define WORK_PTR 0x80142EDCu   /* next free byte of the frame's primitive buffer */
#define WORK_BASES 0x801221ECu /* the two buffers' bases, indexed by the frame's buffer index [gp+0x28] */
#define WORK_INDEX 0x80121960u /* gp+0x28 (halfword) */
#define WORK_SIZE 0x801219A4u  /* gp+0x6C: buffer size, set per level (0x80015960..0x80015D7C) */
#define FULL_MODEL_ROOM 0x8000u /* keep the simpler model unless this much of the buffer is still free */
/* ... and while the last frame left less than this free at its end (debug: mod_cmd sf3_dd margin <bytes>). Measured
 * 2026-12-05 (36 savestates, standing and turning): a frame's total grows by at most 14.5 KB from the one before,
 * full models add 0-3 KB per frame, the busiest frames use 67% (Mine) and 66% (Tokyo, 96 KB buffer). 32 KB tripped
 * the fallback in ordinary Tokyo frames; 16 KB keeps it for frames over ~83-85% full. */
static uint32_t s_margin = 0x4000u;
#define FULL_MODEL_HOLD 60u       /* vblanks the simpler models stay once the margin was crossed (no flip-flop) */
/* Bytes left in this frame's primitive buffer (base + size - work pointer, as the game computes it at 0x80014A88 for
 * its own 0x1451-byte check), or 0 when the pointer is outside it. */
static uint32_t work_room(void) {
    const uint32_t idx = psx_mod_read_word(WORK_INDEX) & 1u, ptr = psx_mod_read_word(WORK_PTR),
                   base = psx_mod_read_word(WORK_BASES + 4u * idx), size = psx_mod_read_word(WORK_SIZE);
    if (!base || !size || size > 0x100000u || ptr < base || ptr >= base + size) return 0;
    return base + size - ptr;
}
/* Characters are drawn first in a frame (scenery and objects follow), so the room left when one is drawn says little
 * about the frame's end. Each vblank therefore samples the work pointer: a frame's packets stay in place while the
 * game waits for its vsync (0x80014F34), so the largest use seen in one buffer before the game moves to the other is
 * that frame's total. */
static uint32_t s_fill_buf = 2, s_fill_max, s_last_use, s_peak_use, s_hold;
static void track_frame_use(void) {
    const uint32_t ptr = psx_mod_read_word(WORK_PTR), size = psx_mod_read_word(WORK_SIZE);
    if (!size || size > 0x100000u) return;
    uint32_t buf = 2, use = 0;
    for (uint32_t i = 0; i < 2; i++) {
        const uint32_t base = psx_mod_read_word(WORK_BASES + 4u * i);
        if (base && ptr >= base && ptr < base + size) { buf = i; use = ptr - base; }
    }
    if (buf == 2) return;
    if (buf != s_fill_buf || use < s_fill_max) { /* the game started a new frame: the previous fill is complete */
        if (s_fill_buf != 2) {
            s_last_use = s_fill_max;
            if (s_last_use > s_peak_use) s_peak_use = s_last_use;
        }
        s_fill_buf = buf;
        s_fill_max = use;
    } else s_fill_max = use;
    if (s_last_use + s_margin > size) s_hold = FULL_MODEL_HOLD;
    else if (s_hold) s_hold--;
}
/* A loaded savestate starts a new history: the frames before it say nothing about the ones after. */
static void forget_frame_use(void) { s_fill_buf = 2; s_fill_max = s_last_use = s_hold = 0; }
static void full_model(struct CPUState* cpu, uint32_t a) { /* sw $v1,0xB0($sp): $v1 = the simpler model */
    (void)a;
    const uint32_t room = work_room();
    if (room < s_min_room) s_min_room = room;
    if (!s_full_models) return;
    if (room < FULL_MODEL_ROOM || s_hold) { s_low_for_room++; return; }
    cpu->gpr[3] = psx_mod_read_word(cpu->gpr[29] + 0xB0u); /* the full model, stored at 0x8001A098 */
    s_full_kept++;
}

static float factor_from_text(const char* v) {
    if (!v || !*v) return 1.0f;
    if (!strcmp(v, "far")) return 1.25f;
    if (!strcmp(v, "farther")) return 1.5f;
    if (!strcmp(v, "maximum")) return 4.0f; /* reaches the cap */
    if (!strcmp(v, "original")) return 1.0f;
    const float f = (float)atof(v);
    return f >= 1.0f && f <= 8.0f ? f : 1.0f;
}

static void apply(void) {
    char v[32];
    s_factor = psx_mod_current_option_value("distance", v, sizeof v) ? factor_from_text(v) : 1.0f;
    const char* e = getenv("SF3_DRAW_DISTANCE");
    if (e && *e) s_factor = factor_from_text(e);
    s_full_models = !psx_mod_current_option_value("full_models", v, sizeof v) || strcmp(v, "false") != 0;
    e = getenv("SF3_FULL_MODELS");
    if (e && *e) s_full_models = *e != '0';
}

static void activate(void) {
    apply();
    fprintf(stdout, "sf3: world draw distance x%.2f (capped at SZ %d), distant characters %s\n", (double)s_factor,
            SZ_CAP, s_full_models ? "full model" : "simpler model (original)");
    fflush(stdout);
}

static int option_changed(const char* option_id, const char* value) {
    (void)option_id;
    (void)value;
    apply();
    return 1;
}

static int command(const char* args, char* reply, int cap) {
    if (args && !strcmp(args, "reset")) { /* restart the character counters, e.g. after a savestate load */
        s_full_kept = s_low_for_room = s_peak_use = 0;
        s_min_room = 0xFFFFFFFFu;
    } else if (args && !strncmp(args, "full", 4)) /* "full0" / "full1": distant characters' model, for A/B runs */
        s_full_models = args[4] == '1';
    else if (args && !strncmp(args, "margin ", 7)) /* test the fallback: a larger margin trips it sooner */
        s_margin = (uint32_t)strtoul(args + 7, NULL, 0);
    else if (args && *args) s_factor = factor_from_text(args);
    /* min_room: least room left in the primitive buffer when a distant character was about to be drawn (-1 = none
     * since the reset); last_use / peak_use: bytes the last frame / the busiest frame since the reset used; hold:
     * vblanks the simpler models stay because a frame came within the margin of the end. Measured whether
     * or not full models are on. */
    return snprintf(reply, (size_t)cap,
                    "{\"factor\":%.2f,\"cap\":%d,\"game_limit\":%u,\"limit\":%u,\"hits\":%u,"
                    "\"game_fog\":\"0x%08X\",\"game_fog_end\":%d,\"fog\":\"0x%08X\",\"fog_end\":%d,"
                    "\"full_models\":%d,\"full_kept\":%u,\"low_for_room\":%u,\"min_room\":%d,\"room\":%u,"
                    "\"size\":%u,\"last_use\":%u,\"peak_use\":%u,\"hold\":%u,\"margin\":%u}",
                    (double)s_factor, SZ_CAP, s_game_limit, s_factor > 1.0f ? s_limit : s_game_limit, s_hits,
                    s_game_fog, fog_end_sz(s_game_fog), s_fog, fog_end_sz(s_fog), s_full_models, s_full_kept,
                    s_low_for_room, s_min_room == 0xFFFFFFFFu ? -1 : (int)s_min_room, work_room(),
                    psx_mod_read_word(WORK_SIZE), s_last_use, s_peak_use, s_hold, s_margin);
}

#define ID "sf3.draw-distance"
PSX_MOD_CONSTRUCTOR(sf3_register_draw_distance) {
    (void)psx_mod_register_command("sf3_dd", command);
    (void)psx_mod_register_activation_plugin(ID, activate);
    (void)psx_mod_register_option_changed_plugin(ID, option_changed);
    (void)psx_mod_register_vblank_plugin(ID, track_frame_use);
    (void)psx_mod_register_savestate_plugin(ID, forget_frame_use);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001E22Cu, 0xAC6803A8u, fog_world);
    (void)psx_mod_register_instruction_plugin(ID, 0x800115ACu, 0xAFB90138u, fog_model_t9);
    (void)psx_mod_register_instruction_plugin(ID, 0x80019CBCu, 0xAFA90080u, fog_model_t1);
    /* Runs before lh $s4,8($a0), right after t9 = far * 1.375. */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001E2F4u, 0x84940008u, far_limit);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001A5E0u, 0xAFA300B0u, full_model);
}
