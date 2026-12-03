/* Syphon Filter 3: characters keep the original PS1 geometry while the world is geometry-corrected.
 *
 * SF3's character renderer (FUN_8001b10c) builds each character polygon from separately transformed parts; a face
 * is a lip-sync plate over the head. On the PS1 their shared corners meet because both round to the same pixel.
 * With sub-pixel geometry correction the parts land up to ~0.8 px apart and the background shows through as dark
 * slivers across eyes, nose and mouth. The PGXP weld closes most of them but not T-junctions.
 *
 * This package snaps every vertex the character renderer stores (swc2 SXY0..2 into the packet), right after each
 * store, back onto the integer pixel the PS1 draws while keeping its GTE depth: characters keep their exact PS1
 * shape (no slivers) but their textures are perspective-correct (no warping guns or faces); walls and floors keep
 * the full correction. Two character renderers (FUN_8001b10c, and its Gouraud twin at 0x8001BExx used in
 * gameplay) store SXY in five packet layouts:
 *   0x8001B818/B824/B830 -> s4+0x08/0x14/0x20      0x8001B8D4/B8DC/B8E4 -> s4+0x08/0x10/0x18
 *   0x8001B92C/B930/B934 -> s4+0x08/0x0C/0x10      0x8001BFDC/BFE4/BFEC -> s4+0x08/0x10/0x18
 *   0x8001C090/C094/C098 -> s4+0x08/0x0C/0x10
 * SF3_CHAR_PGXP=1 keeps characters corrected too (comparison). Inert without geometry correction. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "mod_plugins.h"
#include "cpu_state.h"

#define S4 20
/* 0 = corrected (SF3_CHAR_PGXP=1), 1 = original PS1 (default), 2 = smooth: corrected and every
 * character triangle grown by SF3_CHAR_EXPAND native pixels (default 0.35) so the parts overlap
 * instead of leaving slivers; no snapping, so the face does not jump pixel to pixel
 * (SF3_CHAR_GEOMETRY=smooth, experimental: holes open where face parts meet, see scratchpad 2026-12-02). */
/* 3 = anchored (SF3_CHAR_GEOMETRY=anchor, experimental): every vertex of a character keeps its PS1
 * pixel plus ONE sub-pixel shift shared by the whole model (the fraction of the model origin's exact
 * projection, taken when the character draw starts). The model glides instead of stepping a pixel at a
 * time, and corners that meet on the PS1 grid still meet, so no holes can open. */
static int s_char_native = 1;
static float s_expand = 0.35f;
static int32_t s_frac_x, s_frac_y; /* 16.16 fraction in [0,1) for the model being drawn */
static uint32_t s_anchor_draws;

static void forget(struct CPUState* cpu, uint32_t off) {
    const uint32_t addr = cpu->gpr[S4] + off;
    if (s_char_native == 1) psx_mod_pgxp_snap_keep_depth(addr); /* PS1 shape, perspective-correct textures */
    else if (s_char_native == 2) psx_mod_pgxp_mark_expand(addr);
    else if (s_char_native == 3) {
        const uint32_t w = psx_mod_read_word(addr);
        const int32_t x = (int32_t)(w << 21) >> 21, y = (int32_t)(w << 5) >> 21; /* GPU 11-bit fields */
        if (x <= -1023 || x >= 1023 || y <= -1023 || y >= 1023)
            psx_mod_pgxp_forget_word(addr); /* clamped: leave it to the stock path */
        else
            psx_mod_pgxp_set_position(addr, w, x * 65536 + s_frac_x, y * 65536 + s_frac_y);
    }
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

static void sf3_character_geometry_activate(void) {
    const char* e = getenv("SF3_CHAR_PGXP");
    const char* g = getenv("SF3_CHAR_GEOMETRY");
    const char* x = getenv("SF3_CHAR_EXPAND");
    s_char_native = (e && e[0] == '1') ? 0 : (g && g[0] == 's') ? 2 : (g && g[0] == 'a') ? 3 : 1;
    if (x)
        s_expand = (float)atof(x);
    psx_mod_set_precise_expand(s_char_native == 2 ? s_expand : 0.0f);
    /* Visible in the launcher's console window, so a player can confirm the build has the fix. */
    fprintf(stdout, "sf3: characters use %s geometry (sf3.enhancement.character-geometry 1.2)\n",
            s_char_native == 1 ? "original PS1" : s_char_native == 2 ? "smooth (grown)" :
            s_char_native == 3 ? "anchored (smooth motion)" : "corrected");
    fflush(stdout);
}

#define ID "sf3.character-geometry"
static int command(const char* args, char* reply, int cap) {
    if (args && args[0] >= '0' && args[0] <= '3') {
        s_char_native = args[0] - '0';
        if (args[1] == ' ')
            s_expand = (float)atof(args + 2);
        psx_mod_set_precise_expand(s_char_native == 2 ? s_expand : 0.0f);
    }
    return snprintf(reply, (size_t)cap, "{\"mode\":%d,\"expand\":%.2f,\"anchors\":%u}", s_char_native, s_expand,
                    s_anchor_draws);
}
PSX_MOD_CONSTRUCTOR(sf3_register_character_geometry) {
    (void)psx_mod_register_command("sf3_char", command);
    (void)psx_mod_register_activation_plugin(ID, sf3_character_geometry_activate);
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
