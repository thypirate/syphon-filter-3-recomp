/* Syphon Filter 3: widescreen view.
 *
 * Widescreen is mod-owned in PSXRecomp: a title package selects the display aspect at activation. This one reads
 * the package's aspect option. Fit to window starts at 16:9 and adapts from 4:3 to 21:9.
 * SF3_WIDESCREEN ("16:9", "21:9", "4:3" or "fit") overrides it for testing, capped at 21:9.
 * The rest is configuration in game.toml: [widescreen] gte_game_mode classifies 3D gameplay frames
 * (menus, briefings and FMV stay 4:3; the movie_fit option enlarges the letterboxed movies), and
 * [widescreen.cull] bias_sites widens the renderer's off-screen vertex test (0x8001E8C4) by the revealed margin.
 *
 * The code is shared by SF1, SF2 and SF3: port-common/sf-engine/sf_widescreen.c. This file holds SF3's sites. SF3
 * has no per-vertex bound site (its off-screen vertex test is an immediate, a game.toml bias site) and counts no
 * hook calls.
 *
 * FUN_8001e07c's per-cell test projects each cell's bounding corners and skips the cell when every corner in
 * depth range lies beyond |SX| > $a1 on the same side (0x8001E42C..0x8001E580). $a1 is computed at run time
 * (mflo $a1 at 0x8001E250, from H and the caller's size), so it cannot be a config bias site: it is widened right
 * before the next instruction, by the revealed margin (0 at 4:3). Without this, wall cells whose corners all sit
 * in the new side area are not drawn (black wedges, worst at 21:9).
 * Three copies of the object/section origin test (FUN_8001adc4, FUN_80018cb0, FUN_8009c6d8): RTPS the origin,
 * keep it while 0 < SZ <= $a0 and |SX| < $a1, where $a1 is the caller's half-width (200 / 240 / 205...); the hook
 * is on the compare (sub $t2,$t2,$a1). Without it, objects and characters whose origin sits in the new side area
 * are not drawn (Lian vanishing at the screen edge, missing wall pieces).
 * FUN_8001fb90, the size test of a big polygon (world renderer 0x8001F318, subdivider 0x80020DD4): t6 = min SX - 192
 * (bgtz at 0x8001FCF8) or max SX + 192 (bltz at 0x8001FD00). Left whole, a near wall piece in the revealed margin
 * flashed as a black wedge at the 16:9 edge (Tokyo hotel, turning beside the painting).
 * In-engine cutscenes draw their letterbox as two opaque black quads spanning -192..192 (the full 4:3 width at the
 * centred draw offset); the band extension widens them. The photo view's viewfinder side masks (subtractive quads
 * from past the screen edge to its window) are continued to the wide edges too. */
#include "mod_plugins.h"
#include "sf_widescreen.h"

static const uint32_t k_origin_test_pcs[] = { 0x8001AE1Cu, 0x80018D08u, 0x8009C730u };

static const sf_widescreen_config k_sf3_widescreen = {
    .id = "sf3.widescreen",
    .counter_prefix = NULL,                       /* SF3 counts no hook calls */
    .env_aspect = "SF3_WIDESCREEN",
    .env_side_fill = "SF3_SIDE_FILL",
    .env_movie_fit = "SF3_MOVIE_FIT",
    .vertex_bound = {0, 0},                       /* none: an immediate, widened by game.toml's bias_sites */
    .cell_bound = {0x8001E254u, 0x3C028012u},     /* lui $v0, 0x8012 */
    .half_width_reg = 5,                          /* $a1 */
    .size_right = {0x8001FCF8u, 0x1DC00009u},     /* bgtz $t6, +9 */
    .size_left = {0x8001FD00u, 0x05C00007u},      /* bltz $t6, +7 */
    .size_reg = 14,                               /* $t6 */
    .origin_test_pcs = k_origin_test_pcs,
    .origin_test_count = sizeof k_origin_test_pcs / sizeof k_origin_test_pcs[0],
    .origin_test_word = 0x01455022u,              /* sub $t2, $t2, $a1 */
};

PSX_MOD_CONSTRUCTOR(sf3_register_widescreen) { sf_widescreen_register(&k_sf3_widescreen); }
