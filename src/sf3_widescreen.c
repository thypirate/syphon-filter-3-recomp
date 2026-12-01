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
}
