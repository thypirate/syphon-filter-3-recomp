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
 * Launcher: Mods > Draw Distance > Distance (original / far / farther / maximum). SF3_DRAW_DISTANCE=<factor>
 * (e.g. 1.5) overrides it for a test run; debug: mod_cmd sf3_dd [factor]. */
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
}

static void activate(void) {
    apply();
    fprintf(stdout, "sf3: world draw distance x%.2f (capped at SZ %d)\n", (double)s_factor, SZ_CAP);
    fflush(stdout);
}

static int option_changed(const char* option_id, const char* value) {
    (void)option_id;
    (void)value;
    apply();
    return 1;
}

static int command(const char* args, char* reply, int cap) {
    if (args && *args) s_factor = factor_from_text(args);
    return snprintf(reply, (size_t)cap,
                    "{\"factor\":%.2f,\"cap\":%d,\"game_limit\":%u,\"limit\":%u,\"hits\":%u,"
                    "\"game_fog\":\"0x%08X\",\"game_fog_end\":%d,\"fog\":\"0x%08X\",\"fog_end\":%d}",
                    (double)s_factor, SZ_CAP, s_game_limit, s_factor > 1.0f ? s_limit : s_game_limit, s_hits,
                    s_game_fog, fog_end_sz(s_game_fog), s_fog, fog_end_sz(s_fog));
}

#define ID "sf3.draw-distance"
PSX_MOD_CONSTRUCTOR(sf3_register_draw_distance) {
    (void)psx_mod_register_command("sf3_dd", command);
    (void)psx_mod_register_activation_plugin(ID, activate);
    (void)psx_mod_register_option_changed_plugin(ID, option_changed);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001E22Cu, 0xAC6803A8u, fog_world);
    (void)psx_mod_register_instruction_plugin(ID, 0x800115ACu, 0xAFB90138u, fog_model_t9);
    (void)psx_mod_register_instruction_plugin(ID, 0x80019CBCu, 0xAFA90080u, fog_model_t1);
    /* Runs before lh $s4,8($a0), right after t9 = far * 1.375. */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001E2F4u, 0x84940008u, far_limit);
}
