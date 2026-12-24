/* Syphon Filter 3: optional right-stick orbit camera. The code is shared with Syphon Filter 2:
 * port-common/sf-engine/sf_right_stick_camera.c; this file holds SF3's values (SF2's notes on each site:
 * sf2_right_stick_camera.c in that port). In the shared code: the eye source is the profile eye the reader at
 * 0x80031F2C copies, and the movement code reads the decoded RX/RY at 0x800226E0 and 0x80022700.
 * Debug server: mod_cmd sf3_right_stick_camera (registration, live hook words, handoffs). */
#include "mod_plugins.h"
#include "sf_right_stick_camera.h"

#include <stdint.h>

static const sf_right_stick_camera_config k_sf3_right_stick_camera = {
    .id = "sf3.right-stick-camera",
    .command = "sf3_right_stick_camera",
    .env_override = "SF3_RIGHT_STICK_CAMERA",
    .status_angles = 0,
    .yaw_step = 0.095,                /* steps per camera update */
    .pitch_step = 0.050,
    .game_state = 0x80121B88u,
    .state_transition = 0x80121B8Cu,
    .view_controllers = 0x80122320u,
    .second_view = 0x80122320u + 4,
    .player_one_pad = 0x8012622Cu,
    .decoded_pad = 0x8012604Cu,
    .decoded_sticks = 6,              /* $s0+6/+7: the copied RX/RY */
    .follow = 0x8012B5A0u,
    .follow_pivot = 4,
    .follow_model_bytes = 0x20,
    .player_follow = 0x8012B62Cu,
    .pad_hook_pc = 0x800220D4u,
    .pad_hook_word = 0x0C03E196u,
    .eye_hook_pc = 0x800361C0u,
    .eye_hook_word = 0x0C009635u,
    .direction_hook_pc = 0x800361E8u,
    .direction_hook_word = 0x0C0096D9u,
    .pad_decoded_reg = 16,            /* s0 = decoded pad */
    .pad_raw_reg = 5,                 /* a1 = raw pad */
    .controller_reg = 18,             /* s2 = controller */
    .camera_reg = 17,                 /* s1 = camera */
    .eye_reg = 6,                     /* a2 = eye */
    .direction_reg = 16,              /* s0 = direction */
    .eye_sp_offset = 0x10,
    .direction_sp_offset = 0x20,
    .controller_profile = 0xA4,
    .controller_mode = 0x134,
    .camera_busy = 0x20,
    .profile_vector_mode = 0x514,
    .profile_eye = 0x51C,
};

uint32_t sf3_right_stick_camera_handoff(void) {
    return sf_right_stick_camera_handoffs();
}

PSX_MOD_CONSTRUCTOR(sf3_register_right_stick_camera) {
    sf_right_stick_camera_register(&k_sf3_right_stick_camera);
}
