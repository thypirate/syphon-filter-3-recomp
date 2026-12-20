/* Syphon Filter 3: widescreen view.
 *
 * Widescreen is mod-owned in PSXRecomp: a title package selects the display aspect at activation. This one reads
 * the package's aspect option. Fit to window starts at 16:9 and adapts from 4:3 to 21:9.
 * SF3_WIDESCREEN sets a fixed aspect for testing, capped at 21:9.
 * The rest is configuration in game.toml: [widescreen] gte_game_mode classifies 3D gameplay frames
 * (menus, briefings and FMV stay 4:3; sf3_movie_fit_activate enlarges the letterboxed movies), and
 * [widescreen.cull] bias_sites widens the renderer's off-screen vertex test (0x8001E8C4) by the revealed margin. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mod_plugins.h"
#include "cpu_state.h"

/* FUN_8001e07c's per-cell test projects each cell's bounding corners and skips the cell when every corner in
 * depth range lies beyond |SX| > $a1 on the same side (0x8001E42C..0x8001E580). $a1 is computed at run time
 * (mflo $a1 at 0x8001E250, from H and the caller's size), so it cannot be a config bias site: widen it here,
 * right before the next instruction, by the revealed margin (0 at 4:3). Without this, wall cells whose corners
 * all sit in the new side area are not drawn (black wedges, worst at 21:9). */
#define SF3_CELL_BOUND_PC   0x8001E254u
#define SF3_CELL_BOUND_WORD 0x3C028012u   /* lui $v0, 0x8012 */
static void sf3_widen_cell_bound(struct CPUState* cpu, uint32_t address) {
    (void)address;
    cpu->gpr[5] += (uint32_t)psx_mod_widescreen_x_margin();
}


/* Three copies of the object/section origin test (FUN_8001adc4, FUN_80018cb0, FUN_8009c6d8): RTPS the origin,
 * keep it while 0 < SZ <= $a0 and |SX| < $a1, where $a1 is the caller's half-width (200 / 240 / 205...). Hook
 * the compare (sub $t2,$t2,$a1) so every caller, including computed ones, gets the revealed margin. $a1 is an
 * argument register, so the caller does not rely on it afterwards. Without this, objects and characters whose
 * origin sits in the new side area are not drawn (Lian vanishing at the screen edge, missing wall pieces). */
#define SF3_ORIGIN_TEST_WORD 0x01455022u   /* sub $t2, $t2, $a1 */
static const uint32_t sf3_origin_test_pcs[] = { 0x8001AE1Cu, 0x80018D08u, 0x8009C730u };

/* FUN_8001fb90, the size test of a big polygon (world renderer 0x8001F318, subdivider 0x80020DD4): t6 = min SX - 192
 * (bgtz at 0x8001FCF8) or max SX + 192 (bltz at 0x8001FD00) takes a polygon entirely beyond the 4:3 edge as off
 * screen and leaves it whole. In the revealed margin that polygon is on screen, and left whole a near wall piece
 * there flashed as a black wedge at the 16:9 edge (Tokyo hotel, turning beside the painting). Move both bounds out by
 * the margin, so it is subdivided as it would be on the 4:3 screen. */
static void sf3_widen_size_right(struct CPUState* cpu, uint32_t address) {
    (void)address;
    cpu->gpr[14] -= (uint32_t)psx_mod_widescreen_x_margin();
}
static void sf3_widen_size_left(struct CPUState* cpu, uint32_t address) {
    (void)address;
    cpu->gpr[14] += (uint32_t)psx_mod_widescreen_x_margin();
}

/* The bars beside 4:3 screens (movies, menus, briefings) in the wide view: black as on the PS1, or a dimmed
 * mirror / edge stretch / repeat of the picture. SF3_SIDE_FILL overrides the option for test runs. */
static void sf3_side_fill_activate(void) {
    static const struct { const char* name; int mode; } modes[] = {
        { "black", PSX_MOD_SIDE_FILL_BLACK }, { "mirror", PSX_MOD_SIDE_FILL_MIRROR },
        { "stretch", PSX_MOD_SIDE_FILL_STRETCH }, { "repeat", PSX_MOD_SIDE_FILL_REPEAT },
    };
    char choice[16];
    const char* fill = getenv("SF3_SIDE_FILL");
    if (!fill || !*fill) {
        if (!psx_mod_current_option_value("side_fill", choice, sizeof choice)) return;
        fill = choice;
    }
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; i++)
        if (strcmp(fill, modes[i].name) == 0) { (void)psx_mod_set_side_fill(modes[i].mode); return; }
}

/* The story movies are 2:1 pictures (160 of 240 lines), so the 4:3 screen they sit in leaves black bars on all four
 * sides of a wide view. "full" enlarges them to the view's width, uncropped; the 4:3 movies (logos, title) keep
 * their size. SF3_MOVIE_FIT (full / original) overrides the option for test runs. */
static void sf3_movie_fit_activate(void) {
    char choice[16];
    const char* fit = getenv("SF3_MOVIE_FIT");
    if (!fit || !*fit) {
        if (!psx_mod_current_option_value("movie_fit", choice, sizeof choice)) return;
        fit = choice;
    }
    if (strcmp(fit, "full") == 0) (void)psx_mod_set_movie_fit(PSX_MOD_MOVIE_FIT_FILL);
}

static void sf3_widescreen_activate(void) {
    const char* aspect = getenv("SF3_WIDESCREEN");
    unsigned num = 0, den = 0;
    int adaptive = 0;
    if (aspect && *aspect) {
        if (sscanf(aspect, "%u:%u", &num, &den) != 2) return;
    } else {
        char choice[16];
        if (!psx_mod_current_option_value("aspect", choice, sizeof choice)) return;
        adaptive = strcmp(choice, "fit") == 0;
        if (adaptive) {
            num = 16;
            den = 9;
        } else if (sscanf(choice, "%u_%u", &num, &den) != 2) {
            return;
        }
    }
    if (!num || !den) return;
    if ((uint64_t)num * 3u == (uint64_t)den * 4u) return;   /* 4:3 is the original view */
    if ((uint64_t)num * 9u > (uint64_t)den * 21u) { num = 21u; den = 9u; }
    if (!psx_mod_set_fixed_display_aspect(num, den)) return;
    if (adaptive) (void)psx_mod_set_adaptive_display_aspect(21u, 9u);
    /* In-engine cutscenes draw their letterbox as two opaque black quads spanning -192..192 (the full 4:3
     * width at the centred draw offset); widen them over the revealed margins. The photo view's viewfinder side
     * masks (subtractive quads from past the screen edge to its window) are continued to the wide edges too. */
    psx_mod_set_widescreen_band_extension(1);
    sf3_side_fill_activate();
    sf3_movie_fit_activate();
}

PSX_MOD_CONSTRUCTOR(sf3_register_widescreen) {
    (void)psx_mod_register_activation_plugin("sf3.widescreen", sf3_widescreen_activate);
    (void)psx_mod_register_instruction_plugin("sf3.widescreen", SF3_CELL_BOUND_PC, SF3_CELL_BOUND_WORD,
                                              sf3_widen_cell_bound);
    (void)psx_mod_register_instruction_plugin("sf3.widescreen", 0x8001FCF8u, 0x1DC00009u, sf3_widen_size_right);
    (void)psx_mod_register_instruction_plugin("sf3.widescreen", 0x8001FD00u, 0x05C00007u, sf3_widen_size_left);
    for (unsigned i = 0; i < sizeof sf3_origin_test_pcs / sizeof sf3_origin_test_pcs[0]; i++)
        (void)psx_mod_register_instruction_plugin("sf3.widescreen", sf3_origin_test_pcs[i], SF3_ORIGIN_TEST_WORD,
                                                  sf3_widen_cell_bound);
}
