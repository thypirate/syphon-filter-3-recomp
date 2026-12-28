/* The in-game menu (F10, Ctrl+L, or Select + L3): recomp-ui's full menu.
 *
 * Without a provider from the game the runtime offers that menu only to games
 * with more than one disc, and a one-disc game gets the small one (fullscreen,
 * window size, volume, resume). Registering it here gives this game all of its
 * rows.
 * It needs OpenGL; the other renderers keep the small menu.
 * Builds without the launcher have no recomp-ui, so nothing is registered.
 */
#if defined(RECOMP_LAUNCHER) && defined(__has_include)
#if __has_include("recomp_ui_psx_menu.h") && __has_include("psx_menu_host.h")
#include "common/launcher_look.h"
#include "menu_looks.h"
#include "mod_plugins.h"
#include "psx_menu_host.h"
#include "psx_savestate_menu.h"
#include "recomp_ui_psx_menu.h"

/* The page "Game": this port's own options (mods/preloaded/packages). Steady
 * geometry is the PGXP setting of the Graphics page under its plain name. */
static const char *const k_off_on[] = {"Off", "On"};
static const char *const k_motion[] = {"original", "smooth"};
static const char *const k_shape[] = {"4:3", "16:9", "Up to 21:9"};
static const char *const k_aspect[] = {"4_3", "16_9", "fit"};
static const RecompUiPsxMenuRow k_game_rows[] = {
    {.page = "Game", .label = "Smooth motion", .help = "Shows in-between frames for smoother movement.",
     .choices = k_off_on, .choice_count = 2, .package = "sf3.enhancement.smooth-motion", .feature = "smooth-motion",
     .option = "frame_rate", .values = k_motion},
    {.page = "Game", .label = "Picture shape", .help = "Widescreen shows more of the area at the sides.",
     .choices = k_shape, .choice_count = 3, .package = "sf3.enhancement.widescreen", .feature = "widescreen",
     .option = "aspect", .values = k_aspect},
    {.page = "Game", .label = "Steady geometry", .help = "Keeps walls and floors from wobbling.",
     .key = "graphics.pgxp"},
};

PSX_MOD_CONSTRUCTOR(sf3_register_game_menu) {
    recomp_ui_psx_menu_set_look(port_menu_look_syphon_filter(k_game_rows, (int)(sizeof k_game_rows / sizeof k_game_rows[0])));
    (void)psx_menu_set_provider(recomp_ui_psx_menu_provider());
    /* The save states (F7) and the launcher in the same look. */
    psx_savestate_menu_set_painter(port_savestate_look_syphon_filter());
    recomp_launcher_set_look(port_launcher_look_syphon_filter());
}
#endif
#endif
