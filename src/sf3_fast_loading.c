/* Syphon Filter 3: fast mission loads.
 *
 * The mission briefing screen is the level load: its bar is the load progress and "Press X to continue"
 * appears when the level is in memory (Tokyo: 367 guest frames, 6.1 s). The drive stays in XA mode for the
 * briefing music, so the framework's generic load detector never engages, and a faster emulated drive makes
 * SF3 slower or hangs it (2x 811 frames, 6x+ never finishes). Instead this runs the host as fast as it can
 * while the briefing is up and the disc is busy. Only wall-clock pacing changes: every guest frame, CD
 * deadline and interrupt is the same as at normal speed, so the game sees exactly the same load.
 *
 * 0x80121B88 is the game-state word (debug-server observation; the 18 state writes match Beetle's): 1 while the
 * briefing is shown. */
#include "mod_plugins.h"

#define SF3_GAME_STATE 0x80121B88u
#define SF3_STATE_BRIEFING 1u

static int sf3_briefing_load(void) {
    return psx_mod_read_word(SF3_GAME_STATE) == SF3_STATE_BRIEFING && psx_mod_cd_busy();
}

static void sf3_fast_loading_activate(void) {
    /* 64x is past what any host reaches; the host is the limit. The runtime speeds a load up only while the
     * game is silent, so the briefing's typing sounds and music play as on the original: on the briefing that
     * is almost the whole load, which then runs at normal speed. */
    if (psx_mod_set_load_acceleration(64u, 0u))
        psx_mod_set_load_predicate(sf3_briefing_load);
}

PSX_MOD_CONSTRUCTOR(sf3_register_fast_loading) {
    (void)psx_mod_register_activation_plugin("sf3.fast-loading", sf3_fast_loading_activate);
}
