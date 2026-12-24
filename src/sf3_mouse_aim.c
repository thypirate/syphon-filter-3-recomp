/* Syphon Filter 3: optional mouse aim. The code is shared with Syphon Filter 2: port-common/sf-engine/sf_mouse_aim.c;
 * this file holds SF3's values (SF2's notes on each site: sf2_mouse_aim.c in that port).
 * Debug server: mod_cmd sf3_mouse_aim [on|off|<cursor>] (state, then the aim trace rows from cursor). */
#include "mod_plugins.h"
#include "sf_mouse_aim.h"

static const sf_mouse_aim_config k_sf3_mouse_aim = {
    .id = "sf3.mouse-aim",
    .package = "sf3.enhancement.mouse-aim",
    .command = "sf3_mouse_aim",
    .env_override = NULL,            /* no test variable in SF3: the "aim" option only */
    /* Schema 2 adds the walk-to-aim handoff flag and the motion age; schema 1 savestates still load (their pending
     * motion is dropped). */
    .snapshot_schema = 2,
    .legacy_schema = 1,
    .game_state = 0x80121B88u,
    .state_transition = 0x80121B8Cu,
    .second_view = 0x80122320u + 4,  /* view controllers 0x80122320, second entry */
    .player_one = 0x8012D890u,
    .player_buttons = 0x8012622Cu + 2, /* player 1 raw pad 0x8012622C, buttons halfword */
    .aim_pc = 0x80054CD0u,
    .aim_word = 0x8D220000u,         /* lw v0,0(t1) */
    .walk_pc = 0x80054F30u,
    .walk_word = 0x8FA20010u,        /* lw v0,0x10(sp) */
    .call_return_pc = 0x80054AB0u,
    .player_reg = 16,                /* s0 = player */
    .vector_reg = 9,                 /* t1 = aim vector */
    .controller_reg = 17,            /* s1 = camera controller (trace only) */
    .vector_sp_offset = 0x68,
    .player_actor = 0x4,
    .player_yaw = 0x220,
    .player_pitch = 0x224,
    .player_aim_mode = 0x24C,
    .actor_health_block = 0x18,
    .health = 0x8,
    .aim_mode_lo = 2, .aim_mode_hi = 3,     /* aiming */
    .handoff_mode_lo = 4, .handoff_mode_hi = 5, /* L1 held: first-person aim starts */
    .controller_profile = 0xA4,
    .profile_view_pitch = 0x918,
    .profile_view_yaw = 0x91C,
};

PSX_MOD_CONSTRUCTOR(sf3_register_mouse_aim) {
    sf_mouse_aim_register(&k_sf3_mouse_aim);
}
