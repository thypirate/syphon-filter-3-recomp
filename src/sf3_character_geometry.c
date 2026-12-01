/* Syphon Filter 3: characters keep the original PS1 geometry while the world is geometry-corrected.
 *
 * SF3's character renderer (FUN_8001b10c) builds each character polygon from separately transformed parts; a face
 * is a lip-sync plate over the head. On the PS1 their shared corners meet because both round to the same pixel.
 * With sub-pixel geometry correction the parts land up to ~0.8 px apart and the background shows through as dark
 * slivers across eyes, nose and mouth. The PGXP weld closes most of them but not T-junctions.
 *
 * This package forgets PGXP's precise copy of every vertex the character renderer stores (swc2 SXY0..2 into the
 * packet), right after each store, so characters are drawn exactly as the PS1 draws them; walls, floors and props
 * keep the correction. Two character renderers (FUN_8001b10c, and its Gouraud twin at 0x8001BExx used in
 * gameplay) store SXY in five packet layouts:
 *   0x8001B818/B824/B830 -> s4+0x08/0x14/0x20      0x8001B8D4/B8DC/B8E4 -> s4+0x08/0x10/0x18
 *   0x8001B92C/B930/B934 -> s4+0x08/0x0C/0x10      0x8001BFDC/BFE4/BFEC -> s4+0x08/0x10/0x18
 *   0x8001C090/C094/C098 -> s4+0x08/0x0C/0x10
 * SF3_CHAR_PGXP=1 keeps characters corrected too (comparison). Inert without geometry correction. */
#include <stdio.h>
#include <stdlib.h>
#include "mod_plugins.h"
#include "cpu_state.h"

#define S4 20
static int s_char_native = 1;

static void forget(struct CPUState* cpu, uint32_t off) {
    if (s_char_native) psx_mod_pgxp_forget_word(cpu->gpr[S4] + off);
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
    s_char_native = !(e && e[0] == '1');
    /* Visible in the launcher's console window, so a player can confirm the build has the fix. */
    fprintf(stdout, "sf3: characters use %s geometry (sf3.enhancement.character-geometry 1.1)\n",
            s_char_native ? "original PS1" : "corrected");
    fflush(stdout);
}

#define ID "sf3.character-geometry"
PSX_MOD_CONSTRUCTOR(sf3_register_character_geometry) {
    (void)psx_mod_register_activation_plugin(ID, sf3_character_geometry_activate);
    /* Each hook runs before the instruction that follows a swc2 (word given), i.e. after the store. */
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
