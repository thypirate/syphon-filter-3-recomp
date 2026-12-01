/* Syphon Filter 3: widescreen view.
 *
 * Widescreen is mod-owned in PSXRecomp: a title package selects the display aspect at activation. This one reads
 * SF3_WIDESCREEN ("16:9", "21:9" or any "W:H" up to 32:9, set by the Windows launchers); unset or "4:3" keeps the
 * original view. The rest is configuration in game.toml: [widescreen] gte_game_mode classifies 3D gameplay frames
 * (menus, briefings and FMV stay 4:3), and [widescreen.cull] bias_sites widens the renderer's off-screen vertex
 * test (0x8001E8C4) by the revealed margin. */
#include <stdio.h>
#include <stdlib.h>
#include "mod_plugins.h"
#include "cpu_state.h"
#include "gpu.h"

/* FUN_8001e07c's per-cell test projects each cell's bounding corners and skips the cell when every corner in
 * depth range lies beyond |SX| > $a1 on the same side (0x8001E42C..0x8001E580). $a1 is computed at run time
 * (mflo $a1 at 0x8001E250, from H and the caller's size), so it cannot be a config bias site: widen it here,
 * right before the next instruction, by the revealed margin (0 at 4:3). Without this, wall cells whose corners
 * all sit in the new side area are not drawn (black wedges, worst at 21:9). */
#define SF3_CELL_BOUND_PC   0x8001E254u
#define SF3_CELL_BOUND_WORD 0x3C028012u   /* lui $v0, 0x8012 */
static void sf3_widen_cell_bound(struct CPUState* cpu, uint32_t address) {
    (void)address;
    cpu->gpr[5] += (uint32_t)psx_ws_x_margin();
}

static void sf3_widescreen_activate(void) {
    const char* aspect = getenv("SF3_WIDESCREEN");
    unsigned num = 0, den = 0;
    if (!aspect || sscanf(aspect, "%u:%u", &num, &den) != 2 || !num || !den) return;
    if (num * 3u == den * 4u) return;   /* 4:3 is the original view */
    if (!psx_mod_set_fixed_display_aspect(num, den)) return;
    /* In-engine cutscenes draw their letterbox as two opaque black quads spanning -192..192 (the full 4:3
     * width at the centred draw offset); widen them over the revealed margins. */
    psx_mod_set_widescreen_band_extension(1);
}

PSX_MOD_CONSTRUCTOR(sf3_register_widescreen) {
    (void)psx_mod_register_activation_plugin("sf3.widescreen", sf3_widescreen_activate);
    (void)psx_mod_register_instruction_plugin("sf3.widescreen", SF3_CELL_BOUND_PC, SF3_CELL_BOUND_WORD,
                                              sf3_widen_cell_bound);
}
