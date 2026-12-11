/* Syphon Filter 3: distant characters keep their full model.
 *
 * Each character type has its full model at type+0x20 and may have a simpler one at type+0x24 (a henchman: 0x1FE0 vs
 * 0x1170 bytes of model data). The character draw loop (FUN_80019c18) picks the simpler one, per draw, when the
 * character's depth value is 0x400 or more and the camera is not in an aiming mode (0x8001A5B0..0x8001A5E0;
 * FUN_8004c0ac). The hook on its store, sw $v1,0xB0($sp) at 0x8001A5E0, puts the full model back in $v1 ($v1 is not
 * read again before it is overwritten), so the full model is drawn at any distance.
 * The simpler model is kept when the frame's primitive buffer is nearly full: the game writes primitives from the
 * work base [0x80142EDC] into one of two buffers ([0x801221EC] / [0x801221F0], size [0x801219A4]: 0x1B550 bytes in
 * the Mine) and does not check the room while drawing characters. Characters come first in a frame (then scenery,
 * then objects), so the guard looks at the whole previous frame (track_frame_use): within 16 KB of the end, distant
 * characters keep the simpler model for a second. Measured 2026-12-05 (write trace on the work pointer): a full
 * henchman draw takes 2.0-3.8 KB against 1.0-1.9 KB for its simpler model, the player 6.5-8.8 KB; full models add
 * 0-3 KB to a frame; the busiest frames of 36 savestates use 67% (Mine, 75 KB of 112 KB) and 66% (Tokyo, 64 of 96).
 *
 * The level's scenery is drawn at the original distance. A longer scenery distance (Far / Farther / Maximum, by
 * moving each area's fog start out) was removed on 2026-12-11 to keep the port faithful to the PS1 game.
 *
 * Launcher: Mods > Distant Characters > Distant characters: full model. SF3_FULL_MODELS=0/1 overrides it for a test
 * run; debug: mod_cmd sf3_dd [reset | full0 | full1 | margin <bytes>]. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mod_plugins.h"
#include "cpu_state.h"

static int s_full_models = 1;
static uint32_t s_full_kept, s_low_for_room;
static uint32_t s_min_room = 0xFFFFFFFFu; /* least room seen at the hook since the last "reset" (debug) */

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

static void apply(void) {
    char v[32];
    s_full_models = !psx_mod_current_option_value("full_models", v, sizeof v) || strcmp(v, "false") != 0;
    const char* e = getenv("SF3_FULL_MODELS");
    if (e && *e) s_full_models = *e != '0';
}

static void activate(void) {
    apply();
    fprintf(stdout, "sf3: distant characters %s\n", s_full_models ? "full model" : "simpler model (original)");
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
    /* min_room: least room left in the primitive buffer when a distant character was about to be drawn (-1 = none
     * since the reset); last_use / peak_use: bytes the last frame / the busiest frame since the reset used; hold:
     * vblanks the simpler models stay because a frame came within the margin of the end. Measured whether
     * or not full models are on. */
    return snprintf(reply, (size_t)cap,
                    "{\"full_models\":%d,\"full_kept\":%u,\"low_for_room\":%u,\"min_room\":%d,\"room\":%u,"
                    "\"size\":%u,\"last_use\":%u,\"peak_use\":%u,\"hold\":%u,\"margin\":%u}",
                    s_full_models, s_full_kept, s_low_for_room, s_min_room == 0xFFFFFFFFu ? -1 : (int)s_min_room,
                    work_room(), psx_mod_read_word(WORK_SIZE), s_last_use, s_peak_use, s_hold, s_margin);
}

#define ID "sf3.draw-distance"
PSX_MOD_CONSTRUCTOR(sf3_register_draw_distance) {
    (void)psx_mod_register_command("sf3_dd", command);
    (void)psx_mod_register_activation_plugin(ID, activate);
    (void)psx_mod_register_option_changed_plugin(ID, option_changed);
    (void)psx_mod_register_vblank_plugin(ID, track_frame_use);
    (void)psx_mod_register_savestate_plugin(ID, forget_frame_use);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001A5E0u, 0xAFA300B0u, full_model);
}
