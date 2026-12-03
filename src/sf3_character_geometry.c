/* Syphon Filter 3: characters drawn with the same sub-pixel geometry correction as the world, without holes.
 *
 * SF3's character renderers (FUN_8001b10c, and its Gouraud twin at 0x8001BC50) transform each rigid body part,
 * then build triangles from the transformed vertices and cull back faces with NCLIP on the integer screen
 * positions. Under geometry correction a thin triangle that is edge-on on the PS1 grid can face the camera at its
 * exact position: the game culls it, its neighbours are drawn at their exact positions, and a ~1 px hole opens
 * (black slivers at cheeks, ears and collars). The fix is precise culling (NCLIP on the exact positions), which
 * this package requests from the runtime at activation; with it characters stay fully corrected ("corrected",
 * the default). Verified on the Tokyo bellhop close-up, 2026-12-03.
 *
 * The other modes act on every vertex the character renderers store into a packet (swc2 SXY0..2), right after
 * each store, in five packet layouts:
 *   0x8001B818/B824/B830 -> s4+0x08/0x14/0x20      0x8001B8D4/B8DC/B8E4 -> s4+0x08/0x10/0x18
 *   0x8001B92C/B930/B934 -> s4+0x08/0x0C/0x10      0x8001BFDC/BFE4/BFEC -> s4+0x08/0x10/0x18
 *   0x8001C090/C094/C098 -> s4+0x08/0x0C/0x10
 * "original" snaps each one back onto the PS1 pixel while keeping its GTE depth (exact PS1 shape, perspective-
 * correct textures); "anchored" and "smooth" are experimental variants (below).
 * The launcher's Mods > Character Geometry > "mode" option picks corrected / original / anchored / smooth; its
 * "weld" option switches the PGXP vertex weld (gpu.h). Both can change on a running game. For test runs
 * SF3_CHAR_GEOMETRY (corrected / original / anchor / smooth) and SF3_CHAR_PGXP=1 (corrected) override the mode,
 * SF3_CHAR_EXPAND the smooth growth, SF3_CHAR_DEPTH=0/1 the character depth test, PSX_PGXP_WELD the weld and
 * PSX_PGXP_CULLING the culling. Inert without geometry correction. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mod_plugins.h"
#include "cpu_state.h"
#include "gpu.h"
#include "pgxp.h"

#define S4 20
/* 0 = corrected (default), 1 = original PS1 shape, 2 = smooth: corrected and every character triangle grown by
 * SF3_CHAR_EXPAND native pixels (default 0.35) so the parts overlap (experimental, from before precise culling).
 * 3 = anchored (experimental): every vertex keeps its PS1 pixel plus ONE sub-pixel shift shared by the whole model
 * (the fraction of the model origin's exact projection, taken when the character draw starts): the model glides
 * instead of stepping a pixel at a time, and its shape stays the PS1's. */
static int s_char_native = 0;
/* Character depth test: every character vertex is marked so the runtime's selective depth test sorts character
 * polygons among themselves (a pistol held at the hip no longer shows through the leg in front of it, which the
 * PS1's per-polygon ordering table gets wrong). The scenery keeps the PS1's painter order and never writes depth,
 * so none of the global depth buffer's artefacts (sky through the plane, bands across alleys) come back. */
static int s_char_depth = 0; /* experimental, off by default: no fix confirmed yet, 1-px specks at jacket folds */
static float s_expand = 0.35f;
static int32_t s_frac_x, s_frac_y; /* 16.16 fraction in [0,1) for the model being drawn */
static uint32_t s_anchor_draws;

static void forget(struct CPUState* cpu, uint32_t off) {
    const uint32_t addr = cpu->gpr[S4] + off;
    if (s_char_native == 1)
        psx_mod_pgxp_snap_keep_depth(addr); /* PS1 shape, perspective-correct textures */
    else if (s_char_native == 2) psx_mod_pgxp_mark_expand(addr);
    else if (s_char_native == 3) {
        const uint32_t w = psx_mod_read_word(addr);
        const int32_t x = (int32_t)(w << 21) >> 21, y = (int32_t)(w << 5) >> 21; /* GPU 11-bit fields */
        if (x <= -1023 || x >= 1023 || y <= -1023 || y >= 1023)
            psx_mod_pgxp_forget_word(addr); /* clamped: leave it to the stock path */
        else
            psx_mod_pgxp_set_position(addr, w, x * 65536 + s_frac_x, y * 65536 + s_frac_y);
    }
    if (s_char_depth)
        psx_mod_pgxp_mark_depth(addr); /* after the mode: set_position and snap rebuild the shadow */
}
/* At the start of a character draw (first RTPT of the model), project the model origin (the
 * GTE translation) exactly; its fractional screen position is the model's shared shift. */
static void anchor(struct CPUState* cpu, uint32_t a) {
    (void)a;
    if (s_char_native != 3)
        return;
    const uint32_t* c = cpu->gte_ctrl;
    const double tz = (int32_t)c[7];
    if (tz < 1) {
        s_frac_x = s_frac_y = 0;
        return;
    }
    const double h = (uint16_t)c[26];
    const double sx = (int32_t)c[24] / 65536.0 + h * (int32_t)c[5] / tz;
    const double sy = (int32_t)c[25] / 65536.0 + h * (int32_t)c[6] / tz;
    s_frac_x = (int32_t)((sx - floor(sx)) * 65536.0) & 0xFFFF;
    s_frac_y = (int32_t)((sy - floor(sy)) * 65536.0) & 0xFFFF;
    s_anchor_draws++;
}

static void after_a0(struct CPUState* cpu, uint32_t a) { (void)a; forget(cpu, 0x08); }
static void after_a1(struct CPUState* cpu, uint32_t a) { (void)a; forget(cpu, 0x14); }
static void after_a2(struct CPUState* cpu, uint32_t a) { (void)a; forget(cpu, 0x20); }
static void after_b0(struct CPUState* cpu, uint32_t a) { (void)a; forget(cpu, 0x08); }
static void after_b1(struct CPUState* cpu, uint32_t a) { (void)a; forget(cpu, 0x10); }
static void after_b2(struct CPUState* cpu, uint32_t a) { (void)a; forget(cpu, 0x18); }
static void after_c(struct CPUState* cpu, uint32_t a) { (void)a; forget(cpu, 0x08); forget(cpu, 0x0C); forget(cpu, 0x10); }

static const char* const k_mode_names[] = {"corrected", "original", "smooth", "anchored"};

static int mode_from_text(const char* v, int fallback) {
    if (!v || !*v) return fallback;
    if (v[0] == 'o') return 1;
    if (v[0] == 's') return 2;
    if (v[0] == 'a') return 3;
    if (v[0] == 'c') return 0;
    return fallback;
}

/* Read the committed options (or their live values), then the test overrides. */
static void sf3_character_geometry_apply(void) {
    char v[32];
    s_char_native = psx_mod_current_option_value("mode", v, sizeof v) ? mode_from_text(v, 0) : 0;
    const char* e = getenv("SF3_CHAR_PGXP");
    const char* g = getenv("SF3_CHAR_GEOMETRY");
    const char* x = getenv("SF3_CHAR_EXPAND");
    s_char_native = mode_from_text(g, s_char_native);
    if (e && e[0] == '1') s_char_native = 0;
    if (x) s_expand = (float)atof(x);
    psx_mod_set_precise_expand(s_char_native == 2 ? s_expand : 0.0f);
    const char* d = getenv("SF3_CHAR_DEPTH");
    s_char_depth = d ? (*d && *d != '0')
                     : (psx_mod_current_option_value("depth", v, sizeof v) && strcmp(v, "true") == 0);
    psx_mod_set_selective_depth(s_char_depth);
    /* Weld on unless the option says otherwise. PSX_PGXP_WELD (the runtime applies it after activation) wins,
     * here too so a live option change does not undo it. */
    const char* w = getenv("PSX_PGXP_WELD");
    gpu_pgxp_weld_set(w ? (*w && *w != '0')
                        : (!psx_mod_current_option_value("weld", v, sizeof v) || strcmp(v, "false") != 0));
}

static void sf3_character_geometry_activate(void) {
    sf3_character_geometry_apply();
    /* Precise culling: the game culls back faces with NCLIP on the integer SXY. A thin character triangle that
     * is edge-on (zero or negative area) on the PS1 grid but faces the camera at its exact position is culled
     * while its neighbours are drawn corrected, which leaves ~1 px holes in faces. NCLIP on the exact positions
     * keeps it. Requested in every mode, so a live switch to corrected needs no restart; with snapped
     * (original) characters both tests agree. The runtime arms it only with geometry correction and never in
     * netplay; PSX_PGXP_CULLING=0 turns it off for A/B runs. */
    pgxp_mod_request(1, 0, 1);
    /* Visible in the launcher's console window, so a player can confirm the build has the fix. */
    fprintf(stdout, "sf3: characters use %s geometry, weld %s, depth test %s, precise culling requested "
            "(sf3.enhancement.character-geometry 1.5)\n",
            s_char_native == 1 ? "original PS1" : s_char_native == 2 ? "smooth (grown)" :
            s_char_native == 3 ? "anchored (smooth motion)" : "corrected",
            gpu_pgxp_weld_enabled(NULL) ? "on" : "off", s_char_depth ? "on" : "off");
    fflush(stdout);
}

static int sf3_character_geometry_option_changed(const char* option_id, const char* value) {
    (void)option_id;
    (void)value;
    sf3_character_geometry_apply();
    return 1;
}

#define ID "sf3.character-geometry"
static int command(const char* args, char* reply, int cap) {
    if (args && args[0] == 'd') { /* "d0" / "d1": character depth test */
        s_char_depth = args[1] == '1';
        psx_mod_set_selective_depth(s_char_depth);
    } else if (args && args[0] >= '0' && args[0] <= '3') {
        s_char_native = args[0] - '0';
        if (args[1] == ' ')
            s_expand = (float)atof(args + 2);
        psx_mod_set_precise_expand(s_char_native == 2 ? s_expand : 0.0f);
    }
    return snprintf(reply, (size_t)cap,
                    "{\"mode\":%d,\"name\":\"%s\",\"expand\":%.2f,\"weld\":%d,\"depth\":%d,\"culling\":%d,\"anchors\":%u}",
                    s_char_native, k_mode_names[s_char_native <= 3 ? s_char_native : 0], s_expand,
                    gpu_pgxp_weld_enabled(NULL), psx_mod_selective_depth_enabled(), pgxp_culling(), s_anchor_draws);
}
PSX_MOD_CONSTRUCTOR(sf3_register_character_geometry) {
    (void)psx_mod_register_command("sf3_char", command);
    (void)psx_mod_register_activation_plugin(ID, sf3_character_geometry_activate);
    (void)psx_mod_register_option_changed_plugin(ID, sf3_character_geometry_option_changed);
    /* Each hook runs before the instruction that follows a swc2 (word given), i.e. after the store. */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B10Cu, 0x27BDFFB0u, anchor);    /* draw entry A */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001BC50u, 0x27BDFFB0u, anchor);    /* draw entry B */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B81Cu, 0xAE88000Cu, after_a0);   /* sw $t0,0xc($s4)  */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B828u, 0xAE890018u, after_a1);   /* sw $t1,0x18($s4) */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B834u, 0xA68A0024u, after_a2);   /* sh $t2,0x24($s4) */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B8D8u, 0xAE88000Cu, after_b0);   /* sw $t0,0xc($s4)  */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B8E0u, 0xAE890014u, after_b1);   /* sw $t1,0x14($s4) */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B8E8u, 0xA68A001Cu, after_b2);   /* sh $t2,0x1c($s4) */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B938u, 0xAE980014u, after_c);    /* sw $t8,0x14($s4) */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001BFE0u, 0xAE88000Cu, after_b0);   /* sw $t0,0xc($s4)  */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001BFE8u, 0xAE890014u, after_b1);   /* sw $t1,0x14($s4) */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001BFF0u, 0xA68A001Cu, after_b2);   /* sh $t2,0x1c($s4) */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001C09Cu, 0xAE980014u, after_c);    /* sw $t8,0x14($s4) */
}
