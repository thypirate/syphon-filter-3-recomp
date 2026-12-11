#include "cpu_state.h"
#include "mod_plugins.h"
#include "mod_snapshot.h"
#include "pst_wire.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ID "sf3.mouse-aim"
#define PACKAGE "sf3.enhancement.mouse-aim"
#define GAME_STATE 0x80121B88u
#define STATE_TRANSITION 0x80121B8Cu
#define VIEW_CONTROLLERS 0x80122320u
#define PLAYER_ONE 0x8012D890u
#define PLAYER_PAD 0x8012622Cu
#define AIM_PC 0x80054CD0u
#define AIM_WORD 0x8D220000u
#define WALK_PC 0x80054F30u
#define WALK_WORD 0x8FA20010u
#define CALL_RETURN_PC 0x80054AB0u
#define PAD_START 0x0008u
#define PAD_SHOULDERS 0x0F00u
#define PAD_L1 0x0400u
#define PLAYER_ACTOR 0x4u
#define ACTOR_HEALTH_BLOCK 0x18u
#define HEALTH 0x8u
#define PLAYER_YAW 0x220u
#define PLAYER_PITCH 0x224u
#define PLAYER_AIM_MODE 0x24Cu
#define TURN 4096
#define SCALE 1024
#define MOTION_TIMEOUT_FRAMES 8u
#define STATE_BYTES 36u
#define LEGACY_STATE_BYTES 28u
#define LOG_ROWS 128u

static uint64_t vblank_frame;

/* Numerators in 1/1024 of a guest angle unit, carried across VBlanks. */
static struct {
    int64_t yaw, pitch;
    uint32_t yaw_fraction, pitch_fraction, player;
} motion;
/* Set when motion must wait across a walk hook while L1 is held; it waits for
 * AIM_PC and remains part of snapshot schema 2 until applied or discarded. */
static int motion_handoff_pending;
static uint32_t motion_age_frames;
static int enabled, walk_turn, invert_y, gain;
static unsigned registration_errors;

typedef struct AimSample {
    uint64_t frame;
    uint32_t player, vector, profile, pc, mode, sp;
    int32_t yaw, pitch, stock_yaw, stock_pitch;
    int32_t old_yaw, old_pitch, old_view_yaw, old_view_pitch;
    int32_t actual_yaw, actual_pitch, view_yaw, view_pitch;
} AimSample;

static struct {
    AimSample entries[LOG_ROWS];
    unsigned sequence;
    int enabled;
    int64_t injected_yaw, injected_pitch;
    int64_t received_dx, received_dy;
    int64_t pending_yaw, pending_pitch;
    uint32_t yaw_fraction, pitch_fraction;
    uint32_t received_player, received_mode;
    uint16_t received_buttons, motion_buttons;
} debug;
static atomic_flag debug_lock = ATOMIC_FLAG_INIT;
static atomic_int trace_requested;
static AimSample pending_sample;

static void lock_debug(void) {
    while (atomic_flag_test_and_set_explicit(&debug_lock, memory_order_acquire)) {}
}

static void unlock_debug(void) {
    atomic_flag_clear_explicit(&debug_lock, memory_order_release);
}

static void publish_motion_state(void) {
    lock_debug();
    debug.pending_yaw = motion.yaw;
    debug.pending_pitch = motion.pitch;
    debug.yaw_fraction = motion.yaw_fraction;
    debug.pitch_fraction = motion.pitch_fraction;
    unlock_debug();
}

static int in_ram(uint32_t address, uint32_t bytes) {
    return !(address & 3) && address >= 0x80010000u && address <= 0x80200000u - bytes;
}

static int vector_address(uint32_t address) {
    return in_ram(address, 16) ||
           (!(address & 3) && address >= 0x1F800000u && address <= 0x1F800400u - 16);
}

static uint32_t playable_player(void) {
    if (psx_mod_read_word(GAME_STATE) || psx_mod_read_word(STATE_TRANSITION) ||
        psx_mod_read_word(VIEW_CONTROLLERS + 4))
        return 0;
    const uint32_t player = psx_mod_read_word(PLAYER_ONE);
    if (!in_ram(player, PLAYER_AIM_MODE + 4)) return 0;
    const uint32_t mode = psx_mod_read_word(player + PLAYER_AIM_MODE);
    if (mode < 2 || mode > 5) return 0;
    const uint32_t actor = psx_mod_read_word(player + PLAYER_ACTOR);
    if (!in_ram(actor, ACTOR_HEALTH_BLOCK + 4)) return 0;
    const uint32_t health = psx_mod_read_word(actor + ACTOR_HEALTH_BLOCK);
    return in_ram(health, HEALTH + 2) && (int16_t)psx_mod_read_half(health + HEALTH) > 0
        ? player : 0;
}

static int scope_equipped(void) {
    /* No scope weapon ID has been confirmed from a matching inventory/HUD
     * observation yet. Do not apply a guessed half-gain mapping. */
    return 0;
}

static void discard_pending_motion(void);

static void count_vblank(void) {
    ++vblank_frame;
    if (motion.yaw || motion.pitch) {
        if (motion_age_frames < UINT32_MAX) ++motion_age_frames;
        if (motion_age_frames > MOTION_TIMEOUT_FRAMES) discard_pending_motion();
    }
}

static void clear_motion(void) {
    memset(&motion, 0, sizeof motion);
    motion.yaw_fraction = motion.pitch_fraction = SCALE / 2;
    motion_handoff_pending = 0;
    motion_age_frames = 0;
    publish_motion_state();
}

static void discard_pending_motion(void) {
    motion.yaw = motion.pitch = 0;
    motion_handoff_pending = 0;
    motion_age_frames = 0;
    publish_motion_state();
}

static int angle_change(uint32_t after, uint32_t before) {
    return (int)(((after - before + TURN / 2) & (TURN - 1))) - TURN / 2;
}

/* Finish the measurement after guest execution, on the emulation thread. */
static void finish_sample(void) {
    AimSample *sample = &pending_sample;
    if (!sample->player) return;
    if (sample->player == psx_mod_read_word(PLAYER_ONE)) {
        sample->actual_yaw = angle_change(psx_mod_read_word(sample->player + PLAYER_YAW), sample->old_yaw);
        sample->actual_pitch = angle_change(psx_mod_read_word(sample->player + PLAYER_PITCH), sample->old_pitch);
        if (sample->profile) {
            sample->view_pitch = angle_change(psx_mod_read_word(sample->profile + 0x918), sample->old_view_pitch);
            sample->view_yaw = angle_change(psx_mod_read_word(sample->profile + 0x91C), sample->old_view_yaw);
        }
        lock_debug();
        debug.entries[debug.sequence++ % LOG_ROWS] = *sample;
        unlock_debug();
    }
    sample->player = 0;
}

static int mouse_eligible(uint32_t buttons) {
    return enabled && (buttons & PAD_START) && playable_player();
}

static void receive_motion(int32_t dx, int32_t dy, uint16_t buttons) {
    finish_sample();
    lock_debug();
    debug.received_dx += dx;
    debug.received_dy += dy;
    debug.received_buttons = buttons;
    if (dx || dy) debug.motion_buttons = buttons;
    unlock_debug();
    if ((motion.yaw || motion.pitch) && motion_age_frames > MOTION_TIMEOUT_FRAMES)
        discard_pending_motion();
    const uint32_t player = enabled && (buttons & PAD_START) ? playable_player() : 0;
    lock_debug();
    debug.received_player = player;
    debug.received_mode = player ? psx_mod_read_word(player + PLAYER_AIM_MODE) : 0;
    unlock_debug();
    if (!player || player != motion.player) clear_motion();
    motion.player = player;
    if (!player) {
        publish_motion_state();
        return;
    }
    const uint32_t mode = psx_mod_read_word(player + PLAYER_AIM_MODE);
    const int l1_held = !(buttons & PAD_L1);
    if (motion_handoff_pending && !l1_held && (mode == 4 || mode == 5))
        discard_pending_motion();
    if (!dx && !dy) {
        publish_motion_state();
        return;
    }
    const int aim_mode = mode == 2 || mode == 3;
    const int l1_handoff = l1_held && (mode == 4 || mode == 5);
    const int aiming = aim_mode || l1_handoff;
    const int walking = walk_turn && (buttons & PAD_SHOULDERS) == PAD_SHOULDERS;
    if (!aiming && !walking)
        return;
    /* Gain is specified over 512; this numerator uses the common 1024
     * denominator without rounding. */
    const int scale = gain * 2;
    /* Age starts on arrival and remains bounded across a walk-to-aim handoff.
     * New samples during that handoff are retained, but cannot extend its age. */
    if (!motion.yaw && !motion.pitch) motion_age_frames = 0;
    if (l1_handoff) motion_handoff_pending = 1;
    motion.yaw += (int64_t)dx * scale;
    if (aiming)
        motion.pitch += (int64_t)dy * (invert_y ? -scale : scale);
    publish_motion_state();
}

/* Floor-based carry rounds the cumulative motion once, even when direction
 * reverses or the same motion arrives in a different sequence of samples. */
static int64_t take_units(int64_t *pending, uint32_t *fraction) {
    const int64_t scaled = *pending + *fraction;
    int64_t units = scaled / SCALE;
    int64_t remainder = scaled % SCALE;
    if (remainder < 0) {
        remainder += SCALE;
        --units;
    }
    *pending = 0;
    *fraction = (uint32_t)remainder;
    return units;
}

static void aim_hook(struct CPUState *cpu, uint32_t pc) {
    const int aiming = pc == AIM_PC;
    const uint32_t player = cpu->gpr[16];
    const uint32_t sp = cpu->gpr[29], vector = cpu->gpr[9];
    const int trace = atomic_load_explicit(&trace_requested, memory_order_relaxed);
    const int has_motion = motion.yaw != 0 || motion.pitch != 0;
    if (!enabled || (!trace && !has_motion) ||
        !player || player != playable_player() || cpu->gpr[31] != CALL_RETURN_PC ||
        !vector_address(vector) || vector != sp + 0x68)
        return;
    const uint32_t mode = psx_mod_read_word(player + PLAYER_AIM_MODE);
    const uint16_t buttons = psx_mod_read_half(PLAYER_PAD + 2);
    const int l1_held = !(buttons & PAD_L1);
    const int allowed = (buttons & PAD_START) &&
        (aiming || (walk_turn && (buttons & PAD_SHOULDERS) == PAD_SHOULDERS));
    int32_t yaw = 0, pitch = 0;
    if (pc == WALK_PC && l1_held && has_motion) motion_handoff_pending = 1;
    if (motion_handoff_pending && pc == WALK_PC) {
        /* Pre-aim L1 motion waits for the aiming hook. Keep it across any
         * number of walk hooks. PLAYER_PAD may lag the host button callback
         * by one frame, so age alone covers that first stale read. */
        if (!l1_held && motion_age_frames > 1 && has_motion) discard_pending_motion();
    } else if (!allowed || (motion.player && motion.player != player)) {
        /* Tracing may observe this instruction, but must not clear a quiet
         * frame's fractional carry that the untraced fast path preserves. */
        if (has_motion) discard_pending_motion();
    } else if (has_motion) {
        motion_handoff_pending = 0;
        yaw = (int32_t)(take_units(&motion.yaw, &motion.yaw_fraction) % TURN);
        if (aiming) {
            const int64_t vertical = take_units(&motion.pitch, &motion.pitch_fraction);
            pitch = vertical > TURN ? TURN : vertical < -TURN ? -TURN : (int32_t)vertical;
        }
        if (!motion.yaw && !motion.pitch) motion_age_frames = 0;
    }
    const uint32_t stock_pitch = psx_mod_read_word(vector);
    const uint32_t stock_yaw = psx_mod_read_word(vector + 4);
    if (trace) {
        const uint32_t controller = cpu->gpr[17];
        const uint32_t profile = in_ram(controller, 0xA8) ? psx_mod_read_word(controller + 0xA4) : 0;
        finish_sample();
        pending_sample = (AimSample){
            .frame = vblank_frame, .player = player, .vector = vector, .sp = sp, .pc = pc, .mode = mode,
            .profile = in_ram(profile, 0x920) ? profile : 0, .yaw = yaw, .pitch = pitch,
            .stock_yaw = (int32_t)stock_yaw, .stock_pitch = (int32_t)stock_pitch,
            .old_yaw = (int32_t)psx_mod_read_word(player + PLAYER_YAW),
            .old_pitch = (int32_t)psx_mod_read_word(player + PLAYER_PITCH),
        };
        if (pending_sample.profile) {
            pending_sample.old_view_pitch = (int32_t)psx_mod_read_word(profile + 0x918);
            pending_sample.old_view_yaw = (int32_t)psx_mod_read_word(profile + 0x91C);
        }
    }
    if (yaw) psx_mod_write_word(vector + 4, stock_yaw + (uint32_t)yaw);
    if (pitch) psx_mod_write_word(vector, stock_pitch + (uint32_t)pitch);
    if (yaw || pitch) {
        lock_debug();
        debug.injected_yaw += yaw;
        debug.injected_pitch += pitch;
        unlock_debug();
    }
    publish_motion_state();
}

static uint32_t snapshot_bytes(void) {
    return motion.yaw || motion.pitch || motion.yaw_fraction != SCALE / 2 ||
           motion.pitch_fraction != SCALE / 2 || motion_handoff_pending || motion_age_frames
        ? STATE_BYTES : 0;
}

static int snapshot_write(uint8_t *out, uint32_t len) {
    PstW writer;
    pst_w_init(&writer, out, len);
    return pst_w_u64(&writer, (uint64_t)motion.yaw) && pst_w_u64(&writer, (uint64_t)motion.pitch) &&
           pst_w_u32(&writer, motion.yaw_fraction) && pst_w_u32(&writer, motion.pitch_fraction) &&
           pst_w_u32(&writer, motion.player) && pst_w_u32(&writer, motion_handoff_pending != 0) &&
           pst_w_u32(&writer, motion_age_frames);
}

static int snapshot_read_words(const uint8_t *data, uint32_t len, uint32_t expected_len,
                               uint32_t *words, uint32_t count) {
    if (len != expected_len) return 0;
    PstR reader;
    pst_r_init(&reader, data, len);
    for (uint32_t i = 0; i < count; ++i)
        if (!pst_r_u32(&reader, &words[i])) return 0;
    return 1;
}

static int snapshot_validate(const uint8_t *data, uint32_t len) {
    uint32_t words[9];
    return snapshot_read_words(data, len, STATE_BYTES, words, 9) && words[4] < SCALE &&
           words[5] < SCALE && in_ram(words[6], PLAYER_AIM_MODE + 4) &&
           words[7] <= 1 && words[8] <= MOTION_TIMEOUT_FRAMES &&
           (int32_t)words[1] >= -(1 << 20) && (int32_t)words[1] <= (1 << 20) &&
           (int32_t)words[3] >= -(1 << 20) && (int32_t)words[3] <= (1 << 20);
}

static int snapshot_validate_v1(const uint8_t *data, uint32_t len) {
    uint32_t words[7];
    return snapshot_read_words(data, len, LEGACY_STATE_BYTES, words, 7) &&
           words[4] < SCALE && words[5] < SCALE && in_ram(words[6], PLAYER_AIM_MODE + 4) &&
           (int32_t)words[1] >= -(1 << 20) && (int32_t)words[1] <= (1 << 20) &&
           (int32_t)words[3] >= -(1 << 20) && (int32_t)words[3] <= (1 << 20);
}

static void snapshot_read(const uint8_t *data, uint32_t len) {
    clear_motion();
    uint32_t words[9];
    if (!snapshot_read_words(data, len, STATE_BYTES, words, 9)) return;
    motion.yaw = (int64_t)(int32_t)words[1] * INT64_C(4294967296) + words[0];
    motion.pitch = (int64_t)(int32_t)words[3] * INT64_C(4294967296) + words[2];
    motion.yaw_fraction = words[4];
    motion.pitch_fraction = words[5];
    motion.player = words[6];
    motion_handoff_pending = (int)words[7];
    motion_age_frames = words[8];
    publish_motion_state();
}

static void snapshot_read_v1(const uint8_t *data, uint32_t len) {
    (void)data;
    (void)len;
    clear_motion();
}

static int choice_is(const char *id, const char *expected) {
    char value[24];
    return psx_mod_current_option_value(id, value, sizeof value) && !strcmp(value, expected);
}

static void ignore_event(const PSXModMouseEvent *event) { (void)event; }
static void ignore_stick(uint64_t now, PSXModMouseOutput *out) { (void)now; (void)out; }

static void activate(void) {
    static const PSXModMousePolicy policy = {
        sizeof(PSXModMousePolicy), PSX_MOD_MOUSE_HOLD_NONE, mouse_eligible, ignore_event, ignore_stick,
    };
    clear_motion();
    gain = choice_is("sensitivity", "slow") ? 3 : choice_is("sensitivity", "fast") ? 9 : 6;
    walk_turn = choice_is("walk_turn", "true");
    invert_y = choice_is("invert_y", "true");
    if (choice_is("aim", "on") && !registration_errors &&
        psx_mod_set_local_mouse_policy(&policy) &&
        psx_mod_set_local_mouse_relative_input(receive_motion) &&
        psx_mod_set_local_mouse_persistent_capture(1) &&
        psx_mod_set_local_mouse_capture_across_transitions(1))
        enabled = 1;
    lock_debug();
    debug.enabled = enabled;
    unlock_debug();
}

static void restored(void) {
    pending_sample.player = 0;
    publish_motion_state();
}

static void reset_session(void) {
    enabled = 0;
    vblank_frame = 0;
    clear_motion();
    restored();
    lock_debug();
    debug.sequence = 0;
    debug.enabled = 0;
    debug.injected_yaw = debug.injected_pitch = 0;
    debug.received_dx = debug.received_dy = 0;
    debug.pending_yaw = debug.pending_pitch = 0;
    debug.yaw_fraction = debug.pitch_fraction = SCALE / 2;
    debug.received_player = debug.received_mode = 0;
    debug.received_buttons = 0xFFFF;
    debug.motion_buttons = 0xFFFF;
    unlock_debug();
}

static int status(const char *args, char *reply, int cap) {
    unsigned cursor = 0;
    if (!strcmp(args, "on")) atomic_store_explicit(&trace_requested, 1, memory_order_relaxed);
    else if (!strcmp(args, "off")) atomic_store_explicit(&trace_requested, 0, memory_order_relaxed);
    else (void)sscanf(args, "%u", &cursor);

    lock_debug();
    const unsigned oldest = debug.sequence > LOG_ROWS ? debug.sequence - LOG_ROWS : 0;
    if (cursor < oldest) cursor = oldest;
    int used = snprintf(reply, cap,
                        "enabled=%d errors=0x%x trace=%d next=%u oldest=%u injected_yaw=%" PRId64
                        " injected_pitch=%" PRId64 " pending_yaw=%" PRId64 " pending_pitch=%" PRId64
                        " yaw_fraction=%u pitch_fraction=%u received_dx=%" PRId64
                        " received_dy=%" PRId64 " received_buttons=%04x motion_buttons=%04x"
                        " received_player=%08x received_mode=%u\n",
                        debug.enabled, registration_errors,
                        atomic_load_explicit(&trace_requested, memory_order_relaxed),
                        debug.sequence, oldest, debug.injected_yaw, debug.injected_pitch,
                        debug.pending_yaw, debug.pending_pitch, debug.yaw_fraction, debug.pitch_fraction,
                        debug.received_dx, debug.received_dy, debug.received_buttons,
                        debug.motion_buttons,
                        debug.received_player, debug.received_mode);
    for (; cursor < debug.sequence && used >= 0 && cap - used >= 205; ++cursor) {
        const AimSample *s = &debug.entries[cursor % LOG_ROWS];
        used += snprintf(reply + used, cap - used,
                         "%u %" PRIu64 " %s %u %08x %08x %08x %d %d %d %d %d %d %d %d %d %d\n",
                         cursor, s->frame, s->pc == AIM_PC ? "aiming" : "walking", s->mode,
                         s->player, s->vector, s->sp, s->stock_yaw, s->stock_pitch, s->yaw, s->pitch,
                         s->old_yaw, s->old_pitch, s->actual_yaw, s->actual_pitch, s->view_yaw, s->view_pitch);
    }
    unlock_debug();
    return 1;
}

PSX_MOD_CONSTRUCTOR(sf3_register_mouse_aim) {
    (void)scope_equipped; /* Reserved for a future evidence-backed weapon map. */
    static const PSXModSnapshotProvider provider = {
        2, snapshot_bytes, snapshot_write, snapshot_validate, snapshot_read, NULL,
    };
    if (!psx_mod_register_instruction_plugin(ID, AIM_PC, AIM_WORD, aim_hook)) registration_errors |= 1;
    if (!psx_mod_register_instruction_plugin(ID, WALK_PC, WALK_WORD, aim_hook)) registration_errors |= 2;
    if (!psx_mod_register_optional_snapshot_provider_legacy(
            PACKAGE, &provider, 1, snapshot_validate_v1, snapshot_read_v1)) registration_errors |= 4;
    (void)psx_mod_register_session_reset_plugin(ID, reset_session);
    (void)psx_mod_register_activation_plugin(ID, activate);
    (void)psx_mod_register_vblank_plugin(ID, count_vblank);
    (void)psx_mod_register_savestate_plugin(ID, restored);
    (void)psx_mod_register_command("sf3_mouse_aim", status);
}
