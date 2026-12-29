/* Camera enhancement for SCUS-94640. Read the followed actor's static collision
 * faces (built at 8001F6F0, consumed by 800BA114). Face vertices use render Y,
 * opposite the eye transform. No extra guest physics pass is necessary. */
#include "cpu_state.h"
#include "mod_plugins.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FOLLOW 0x8012B5A0u
#define ID "sf3.camera-collision"
static int enabled;
static uint32_t follow_node, runs, hits;
static double fraction = 1.0, shown = -1;
static double applied = -1; /* pivot->eye distance written for the frames being drawn (-1: none); see fade_value */
static int settle;
/* Steady camera (launcher option, off by default): turning in a corridor, the game's own camera pulls in
 * whenever it swings towards a wall and springs back out right after, ~200 units every ~2 s, which reads as
 * the walls and floor shaking. Steady follows the game's distance at a limited rate (in STEADY_IN, out
 * STEADY_OUT per update, after holding STEADY_HOLD updates once a wall pulled it in), so it can stay further out
 * than the game's camera where the extended ray is clear; a wall still clamps it at once. See apply_camera. */
static int steady;
static double cam_r[9], cam_t[3], cam_n2[3];
static int yaw_ring[64];
static uint32_t yaw_count;
static int cam_valid;
#define SF_CAMERA_STEADY_ENV "SF3_STEADY_CAMERA"
/* Second renderer (FUN_80018xxx, scenery objects: rock passages, props), read by
 * object_begin and object_face in the shared header. Its
 * RTPT at 80018EA4 leaves the triangle's local vertices in GTE data 0-5 and
 * the object's view matrix in the GTE control registers at 80018FE8. The
 * world renderer's matrix (saved by render_face) is the camera's own, so
 * world = M^-1 (view - Tc); M's rows are the camera
 * rotation scaled per axis (lengths ~27700, ~23100, ~4100 observed).
 *
 * The same renderer draws the objects characters carry (a held gun): entry
 * 80018D28, instance in the caller's s4, its +0x18 = the character holding it
 * (0 for a free object such as a crate or door; see sf3_character_geometry.c).
 * Those are not scenery (characters themselves are not collected either).
 * Walking off the ledge in the companion save (slot 8), the player's rifle
 * was drawn 160-190 units from the follow pivot (outside the own-polygon
 * radius in object_face), so it was cached for OBJECT_AGE; the pivot then came to rest
 * among the cached rifle triangles and the ray crossed one 38 units from the
 * pivot: wall limit 0, the camera inside the body for about 1 s. */
#define SF_CAMERA_MOVE_OBJECT
#include "sf_camera_collision.h"

/* Match the model pointer before using the actor's collision list. */
static void record_actor(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (!enabled)
        return;
    uint32_t actor = cpu->gpr[4];
    if (!ram(actor, 12))
        return;
    uint32_t node = psx_mod_read_word(actor + 8);
    if (ram(node, 0x2c) && psx_mod_read_word(node + 12) == psx_mod_read_word(FOLLOW))
        follow_node = node;
}


/* Near-plane clearance the camera keeps from real faces (edges included, so a
 * building corner is only as wide as it is). A wall the player stands closer
 * to than that is tolerated at 90% of the player's own distance: pulling the
 * camera onto the player's head for a wall beside them was the sewer
 * regression. Floors and ceilings only count for a real crossing. Earlier
 * versions extended walls past their listed faces, which made the camera snap
 * in at building corners; the renderer faces now cover the camera segment. */
#define MARGIN 40.0
#define EASE_OUT 24.0     /* units per update back out */
#define SETTLE_UPDATES 4  /* updates (0.2 s) before easing back out */
#define LOOKAHEAD2 4.0    /* updates (0.2 s): anticipate, so a wall arrives as an ease, not a snap */
#define EASE_IN2 40.0
#define OUT_RATE 6.0      /* units per update: the game camera is pulling out (its walk bob is +-5) */
#define STEADY_OUT 8.0    /* steady camera: at most this many units per update back out (160/s) */
#define STEADY_IN 15.0    /* and in, unless a wall makes it (300/s) */
#define STEADY_HOLD 20    /* updates (1 s) after a wall pull before easing back out */
#define STEADY_AHEAD 8.0  /* updates (0.4 s) of look-ahead for a coming wall */
#define STEADY_EASE 20.0  /* units per update towards it */
/* Pacing. The hard clamp below ("never behind a wall") jumps whenever a wall arrives faster than the easing
 * expected it: walking into a stall of the Washington men's room, the stall front beside the door swept into the
 * ray and the view jumped 84 units in one update; Smooth Motion's in-betweens drew that jump across the near
 * partition and a urinal flashed through it for two frames. So the wall limit is also predicted 1..PACE_STEPS
 * updates ahead (pivot and eye extrapolated, as for the look-ahead). Each prediction is remembered for
 * PACE_MEMORY updates past its due update unless a newer prediction for that update replaces it (one update's
 * prediction often misses while those before and after hit), and the view moves in early enough to reach every
 * remembered wall in even steps: within pace_rate per remaining update of it, or at the even rate it needs when
 * that is further. Only ever pulls in; the hard clamp is unchanged (the stall: max step 84 -> 44). Also with
 * Steady: its look-ahead eases in at most STEADY_EASE per update, so a wall swinging in fast still clamped it
 * 119-124 units in one update (Tokyo slot 8, men's room slot 1, turning right). */
#define PACE_STEPS 6
#define PACE_MEMORY 2
#define PACE_PLANS 32
/* Plans are predictions from the motion of the moment, and the game's camera often stops swinging right after:
 * Tokyo slot 8 turning left, two updates predicted walls of 54-94 three to six updates ahead, every later update
 * predicted none, and the remembered plans still pulled the view 328 -> 94 and held it there for six updates (the
 * real wall came at 134 five updates later). A single update that predicts no wall nearer than the view is common
 * in a real approach (the men's-room stall: the predictions return the next update and the wall comes), two in a
 * row are not: then every plan is forgotten. */
#define PACE_MISSES 2
static double pace_rate = 40.0; /* units per update; debug 'p<units>' (p0 = off), env SF3_CAMERA_PACE */
static struct {
    double wall;
    uint32_t due;
} plans[PACE_PLANS];
static unsigned plan_count, plan_misses;
static uint32_t follow_model;
/* The actor list only holds faces with a vertex inside a box around the actor
 * (FUN_8001F4C0, half-size [0x801219C0]), so the walls the trailing camera runs
 * into arrive late or not at all. Also gather, from the world renderer, every
 * polygon near the last camera segment. 8001ED80 is passed by each world polygon
 * after its vertices are transformed and before culling; its vertex positions
 * are at s2 + (t0|t1|t2 - v1), and a quad's fourth at s2 + 4*([v1+0x3B8]&0xff)
 * when [v1+0x3B0] < 0 (the same addressing FUN_8001F4C0 stores in face lists).
 *
 * The faces are cached (see sf_camera_collision.h), keyed by their vertex
 * addresses. */
static void render_face(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (!enabled || !box_valid)
        return;
    { /* the world renderer's GTE matrix is the camera's (with rows scaled) */
        const uint32_t* c = cpu->gte_ctrl;
        const double r[9] = {lo16(c[0]), hi16(c[0]), lo16(c[1]), hi16(c[1]), lo16(c[2]), hi16(c[2]),
                             lo16(c[3]), hi16(c[3]), lo16(c[4])};
        if (r[0] != cam_r[0] || r[2] != cam_r[2]) /* debug 'y': view yaw per change, 0.01 degree */
            yaw_ring[yaw_count++ & 63] = (int)lround(atan2(r[2], r[0]) * 18000.0 / 3.14159265358979);
        memcpy(cam_r, r, sizeof r);
        cam_t[0] = (int32_t)c[5], cam_t[1] = (int32_t)c[6], cam_t[2] = (int32_t)c[7];
        for (int i = 0; i < 3; i++)
            cam_n2[i] = r[3 * i] * r[3 * i] + r[3 * i + 1] * r[3 * i + 1] + r[3 * i + 2] * r[3 * i + 2];
        cam_valid = cam_n2[0] > 1 && cam_n2[1] > 1 && cam_n2[2] > 1;
    }
    const uint32_t v1 = cpu->gpr[3], s2 = cpu->gpr[18];
    uint32_t addr[4];
    WallFace f;
    f.count = (int32_t)psx_mod_read_word(v1 + 0x3b0) < 0 ? 4 : 3;
    for (unsigned j = 0; j < 3; j++)
        addr[j] = s2 + (cpu->gpr[8 + j] - v1);
    if (f.count == 4)
        addr[3] = s2 + (psx_mod_read_word(v1 + 0x3b8) & 0xff) * 4;
    for (unsigned j = 0; j < f.count; j++)
        f.vertices[j] = read_vertex(addr[j]);
    cache_add(&f, addr[0], addr[1], addr[2], 0);
}

/* These faces are valid during actor processing. Keep their geometry until the
 * shake pass publishes the uncorrected eye for this view. The transform read
 * at 80031B64 can already contain the previous frame's correction. */
static void collect_faces(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (cpu->gpr[17] != 0x8012D120u)
        return;
    uint32_t node = follow_node;
    follow_node = 0;
    face_count = 0;
    follow_model = 0;
    uint32_t model = psx_mod_read_word(FOLLOW);
    if (!enabled || !node || !model || psx_mod_read_word(node + 12) != model) {
        fraction = 1;
        shown = applied = -1;
        box_valid = 0;
        return;
    }
    follow_model = model;
    follow_pivot = read_pos(FOLLOW + 4);
    follow_pivot.y = -follow_pivot.y;
    uint32_t face = psx_mod_read_word(node + 0x28);
    for (unsigned i = 0; face && i < ACTOR_FACES; ++i) {
        if (!ram(face, 0x30))
            break;
        unsigned n = psx_mod_read_word(face + 0x1c);
        if ((n == 3 || n == 4) && !(psx_mod_read_half(face + 0x1a) & 0x3ff0)) {
            WallFace* wall = &faces[face_count];
            unsigned j = 0;
            for (; j < n; j++) {
                uint32_t p = psx_mod_read_word(face + 0x20 + j * 4);
                if (!ram(p, 6))
                    break;
                wall->vertices[j] = (Vec){(int16_t)psx_mod_read_half(p), (int16_t)psx_mod_read_half(p + 2),
                                          (int16_t)psx_mod_read_half(p + 4)};
            }
            if (j == n) {
                wall->count = n;
                face_count++;
            }
        }
        face = psx_mod_read_word(face + 4);
    }
    /* Cached renderer faces near the last camera segment. */
    for (unsigned i = 0; i < CACHE_SLOTS && face_count < ACTOR_FACES + SCENE_FACES; i++) {
        if (!cache_live(&cache[i]))
            continue;
        const WallFace* f = &cache[i].face;
        Vec lo = f->vertices[0], hi = lo;
        for (unsigned j = 1; j < f->count; j++) {
            Vec v = f->vertices[j];
            lo = (Vec){fmin(lo.x, v.x), fmin(lo.y, v.y), fmin(lo.z, v.z)};
            hi = (Vec){fmax(hi.x, v.x), fmax(hi.y, v.y), fmax(hi.z, v.z)};
        }
        /* Near the pivot: within one camera distance plus a margin. */
        const double r = 1000;
        if (hi.x < follow_pivot.x - r || lo.x > follow_pivot.x + r || hi.y < follow_pivot.y - r ||
            lo.y > follow_pivot.y + r || hi.z < follow_pivot.z - r || lo.z > follow_pivot.z + r)
            continue;
        faces[face_count++] = *f;
    }
}

/* How far along pivot->eye (0..1) the camera may go: stop at the first face
 * the segment really crosses, then back off until the camera is MARGIN units
 * from every wall (a wall the player is already closer to is tolerated at 0.9x
 * her own distance). */
static double clear_limit(Vec pivot, Vec ray) { return clear_limit_at(pivot, ray, MARGIN); }

/* The game's own player fade. Each frame it projects the followed character's origin (RTPS on a zero vector,
 * 8001ADC4) and keeps 3/4 of its view depth SZ (stored at 80019FC0, gp+0x134); below 70 (slti at 8001A6C8) the
 * character is drawn semi-transparent (8001A740 sets bit 0x20 of its byte +0xB9). The wall margin pulled the view
 * across that line where the game's own camera stayed outside it: Washington senate (level 17) first gameplay
 * frame, the game's eye 128 units out with a wall just behind it, the margin put the view at 88, value 99 -> 69,
 * and Gabe turned see-through. So when the game's own eye keeps the character solid and the margin would not, the
 * view may come nearer the wall than MARGIN, as far as the fade line needs but never nearer than FADE_MARGIN.
 * Pulling the view in moves the character's depth by the same distance (level 17: 132 -> 92 for 128 -> 88), so
 * the depth for a view distance d is d + fade_offset, with the offset measured from the game's last value. The
 * last measured offset is kept across cuts and loads: the first update after one has no value of its own yet, and
 * waiting for it showed the character see-through for that update (level 17, about 4 units). Before any value,
 * 0 keeps the view a little further out than needed. */
#define FADE_DEPTH 96.0  /* 3*SZ/4 >= 70 needs SZ >= 94; two units to spare for the value's rounding */
#define FADE_MARGIN 16.0 /* the nearest the view may then come to a wall */
static int fade_aware = 1;     /* SF3_CAMERA_FADE=0 = the margin alone (A/B) */
static double fade_offset;     /* character depth minus that distance */
static int fade_measured;      /* fade_offset comes from a value of the game's */
static uint32_t fade_hits;     /* debug: updates the fade line moved the view out */
/* Never hide the player, or turn them see-through, where the original camera shows them so. Below the fade line the
 * same draw setup has a second line: a value under 37 (slti at 0x8001A6F4, SZ under 50) takes the player out of the
 * frame (0x8001A710 puts the primitive work pointer [0x80142EDC] back to where the player's packets began), the game's
 * own rule for a camera that comes too close. The fade rule above only lets the view come nearer the wall than MARGIN,
 * never past FADE_MARGIN, and it does nothing where the game's own eye already shows the player see-through, so a wall
 * right behind the player still pulled the view in until the player was gone: on 30 s test routes from the level
 * starts, for 7 to 53 game frames in Tokyo, JUNGLE3, AFGHAN2, AFGHAN3 and RIDGE. keep_player_dist keeps the view out
 * far enough that the player stays solid where the game's own eye shows them solid, and drawn where it shows them
 * drawn, even if that leaves the view behind a wall, as the original camera is there (the Syphon Filter 2 port's rule,
 * its PRs #46 and #48). It never goes further out than the game's own eye; it moves out at once and comes back in by
 * at most KEEP_EASE per update. */
#define HIDE_SZ 50.0       /* (3 * SZ) >> 2 < 37: the game does not draw the player */
/* The depth for the next frame is an estimate (keep_player_dist): the line kept is KEEP_SPARE deeper than the game's,
 * and the original counts as drawing the player when the estimate at its eye is within KEEP_SPARE of the line. With 2
 * units (FADE_DEPTH's spare) the player was still hidden for 1-5 frames per level on the D2 routes: the estimate was
 * 3-8 units off at the moment the game's eye swung out, or while the player backed along a wall. Erring that way is
 * safe: the view never goes further out than the game's own eye, which shows exactly what the original shows. */
#define KEEP_SPARE 8.0
#define KEEP_DRAWN_SZ (HIDE_SZ + KEEP_SPARE)
#define SOLID_SZ 94.0      /* (3 * SZ) >> 2 >= 70: the game draws the player solid */
#define KEEP_SOLID_SZ (SOLID_SZ + KEEP_SPARE)
#define KEEP_EASE 8.0
static int keep_drawn = 1; /* debug 'd0'/'d1'/'d2', env SF3_CAMERA_KEEP_PLAYER=0 (A/B) */
static int keep_solid = 1; /* debug 'd1' = drawn only, env SF3_CAMERA_KEEP_SOLID=0 (A/B) */
static double game_len = -1; /* the game's own pivot->eye distance for the frames being drawn (-1: none) */
/* The player's depth along the view: for a view distance d on the pivot->eye ray, SZ = keep_a + d * slope, where slope
 * is how much of the ray points along the view axis (the camera matrix's third row, as the world renderer loads it;
 * see render_face). keep_a comes from the game's own value for the frame just drawn (fade_value): it is exact for that
 * frame, and the next frame differs by the player's motion (keep_da: the larger of the last two changes of keep_a).
 * fade_offset above takes the slope as 1, which holds for a far view; near walls the view looks down on the player:
 * where the keep rule acted on the D2 test routes the slope was 0.76-1.0, mostly 0.92-0.99, so a view pulled in by 40
 * units put a slope-1 depth 1-3 units off, up to 10. */
static double applied_slope = 1;  /* slope for the frames being drawn */
static double keep_a, keep_da, keep_slope = 1;
static int keep_a_valid;
static double view_slope(Vec ray, double len) {
    const double n = sqrt(cam_r[6] * cam_r[6] + cam_r[7] * cam_r[7] + cam_r[8] * cam_r[8]);
    if (!cam_valid || n < 1 || len < 1)
        return 1;
    /* the eye moves out along ray; the depth of a point grows by the ray's part along the view axis */
    const double c = -(cam_r[6] * ray.x + cam_r[7] * ray.y + cam_r[8] * ray.z) / (n * len);
    return c < 0.3 || c > 1.05 ? 1 : c;
}
/* Debug counters since 'r': player values seen; of them see-through (< 70) and not drawn (< 37); and of those, the
 * ones where the game's own eye would have shown the player solid / drawn (its depth there is the measured one plus
 * how much nearer the view was than the game's eye, one unit of slack for the value's rounding). */
static uint32_t pv_frames, pv_see, pv_hidden, pv_see_orig_solid, pv_hidden_orig_drawn;
static void fade_value(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    const int32_t v = (int32_t)cpu->gpr[2];
    if (!enabled || applied < 0 || v < -1000 || v > 1000 || cpu->gpr[16] != psx_mod_read_word(FOLLOW) + 0xB0u)
        return;
    /* SZ is within 2/3 of (4v + 2) / 3. A value of 0 or less only says SZ < 2: a view pressed onto the player (the
     * keep rule then takes that bound as the depth, and corrects it as soon as the player is in front again). */
    const double sz = v > 0 ? (4.0 * v + 2) / 3 : 2;
    {
        static double last_a, last_step;
        static uint32_t last_run;
        const double a = sz - applied * applied_slope;
        const double step = keep_a_valid && last_run + 1 >= runs ? fabs(a - last_a) : 0;
        keep_da = step > 16 ? 0 : fmax(step, last_step); /* a jump (cut, load) is not motion */
        last_step = step > 16 ? 0 : step;
        last_a = keep_a = a;
        last_run = runs;
        keep_a_valid = 1;
    }
    if (v <= 0)
        return;
    const double offset = sz - applied;
    /* A change within the value's rounding keeps the old offset, so the view does not twitch by a unit. */
    if (!fade_measured || fabs(offset - fade_offset) > 1.5)
        fade_offset = offset;
    fade_measured = 1;
    pv_frames++;
    if (v < 70) {
        const double sz_game = game_len < 0 ? sz : sz + (game_len - applied) * applied_slope;
        pv_see++;
        if (sz_game >= SOLID_SZ + 1)
            pv_see_orig_solid++;
        if (v < 37) {
            pv_hidden++;
            if (sz_game >= HIDE_SZ + 1)
                pv_hidden_orig_drawn++;
        }
    }
}
/* Nearest distance from the pivot along the ray that keeps the player as the game's own eye (len) shows them, or 0.
 * The original counts as showing the player drawn (solid) if the depth at its eye is over the line for any motion
 * within keep_da (when unsure the game's own camera is kept, which shows exactly what the original shows); the view
 * then stays out far enough for the nearest of them. */
static double keep_last;
static uint32_t keep_run;
static double keep_need; /* debug: the depth kept this update: KEEP_SOLID_SZ, KEEP_DRAWN_SZ or 0 (none) */
static double keep_sz_game;
static double keep_player_dist(Vec ray, double len) {
    keep_need = 0;
    keep_slope = view_slope(ray, len);
    double keep = 0;
    if (keep_a_valid && keep_drawn) {
        keep_sz_game = keep_a + keep_da + KEEP_SPARE + len * keep_slope;
        keep_need = keep_solid && keep_sz_game >= SOLID_SZ ? KEEP_SOLID_SZ
                    : keep_sz_game >= HIDE_SZ                ? KEEP_DRAWN_SZ
                                                             : 0;
        if (keep_need > 0)
            keep = fmin(len, (keep_need - (keep_a - keep_da)) / keep_slope);
    }
    if (keep_run + 1 == runs && keep_last > 0) /* in by at most KEEP_EASE per update (the line can jump by 44) */
        keep = fmax(keep, fmin(len, keep_last - KEEP_EASE));
    keep_run = runs;
    return keep_last = fmax(0, keep);
}

/* Last camera updates for the debug command: ray length, hard wall limit and
 * the distance shown, in game units (tuning the smoothing needs the sequence). */
typedef struct {
    uint32_t run;
    int len, limit, shown, ahead, pred[PACE_STEPS], pace, pivot[3], eye[3];
} Trace;
static Trace trace[16];
/* debug 'd': [run, player depth at the game's eye (upper guess), keep distance, shown without the keep rule, shown,
 * depth kept (KEEP_SOLID_SZ / KEEP_DRAWN_SZ / 0), keep_a x10, keep_da x10, slope x1000] */
typedef struct {
    int run, sz_game, keep, unkept, shown, need, a10, da10, slope1000;
} KeepTrace;
static KeepTrace keep_ring[16];
static uint32_t keep_hits; /* debug: updates the keep rule moved the view out */
/* Debug snapshot of one update's faces, pivot and eye ('s' requests, 'f' reads). */
static WallFace snap_faces[ACTOR_FACES + SCENE_FACES];
static unsigned snap_count, snap_actor;
static Vec snap_pivot, snap_eye;
static volatile int snap_request;
static void apply_camera(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    /* The camera shake pass has now finished writing the render-space eye.
     * Match the primary view chain used by 80031B18 and its unparented node. */
    if (!enabled || !follow_model)
        return;
    const uint32_t camera = cpu->gpr[4];
    uint32_t view = psx_mod_read_word(cpu->gpr[28] + 0x9e8u);
    if (!ram(camera, 0x24) || !ram(view, 4))
        return;
    uint32_t ref = psx_mod_read_word(view);
    if (!ram(ref, 4) || psx_mod_read_word(ref) != camera || psx_mod_read_word(camera + 0x20))
        return;
    uint32_t model = follow_model;
    follow_model = 0;
    if (model != psx_mod_read_word(FOLLOW)) {
        fraction = 1;
        shown = applied = -1;
        return;
    }
    Vec eye = read_pos(camera + 0x14);
    Vec ray = sub(eye, follow_pivot);
    double len2 = dot(ray, ray);
    if (len2 < 32 * 32 || len2 > 1800 * 1800) {
        fraction = 1;
        shown = applied = -1;
        box_valid = 0;
        return;
    }
    /* Region the renderer gathers faces from for the next update. A jump of the
     * pivot (savestate, level change, cutscene cut) drops the cached faces. */
    static Vec last_pivot;
    if (clear_request ||
        (box_valid && dot(sub(follow_pivot, last_pivot), sub(follow_pivot, last_pivot)) > 1500.0 * 1500.0)) {
        cache_clear();
        clear_request = 0;
    }
    last_pivot = follow_pivot;
    updates++;
    const double reach = REACH;
    box_lo = (Vec){fmin(follow_pivot.x, eye.x) - reach, fmin(follow_pivot.y, eye.y) - reach,
                   fmin(follow_pivot.z, eye.z) - reach};
    box_hi = (Vec){fmax(follow_pivot.x, eye.x) + reach, fmax(follow_pivot.y, eye.y) + reach,
                   fmax(follow_pivot.z, eye.z) + reach};
    box_valid = 1;
    const double len = sqrt(len2);
    const double limit = clear_limit(follow_pivot, ray);
    /* Where the view will be in LOOKAHEAD2 updates if it keeps moving: start
     * easing in now when a wall is coming, instead of jumping at it later. */
    static Vec prev_pivot, prev_eye;
    static int have_prev;
    double ahead = len, ahead_hit = 9999; /* ahead_hit: only when the predicted ray really meets a wall */
    double pred[PACE_STEPS + 1]; /* pacing: the wall limit predicted k updates ahead (9999: none) */
    for (int k = 0; k <= PACE_STEPS; k++)
        pred[k] = 9999;
    Vec p2 = follow_pivot, r2 = ray;
    int have_ahead = 0;
    /* shown < 0: the view was reset (load, cut, no camera for a while): the previous pivot and eye are stale,
     * so no prediction this update. */
    if (have_prev && shown >= 0 && dot(sub(follow_pivot, prev_pivot), sub(follow_pivot, prev_pivot)) < 200.0 * 200.0) {
        const double steps = LOOKAHEAD2;
        p2 = add(follow_pivot, scale(sub(follow_pivot, prev_pivot), steps));
        const Vec e2 = add(eye, scale(sub(eye, prev_eye), steps));
        r2 = sub(e2, p2);
        have_ahead = 1;
        const double f = clear_limit(p2, r2);
        ahead = f * sqrt(dot(r2, r2));
        if (f > 0.1 && f < 1) /* near 0: the predicted pivot is inside scenery, not a wall behind it */
            ahead_hit = ahead;
        if (pace_rate > 0)
            for (int k = 1; k <= PACE_STEPS; k++) {
                if (k == (int)LOOKAHEAD2) {
                    pred[k] = ahead_hit;
                    continue;
                }
                const Vec pk = add(follow_pivot, scale(sub(follow_pivot, prev_pivot), k));
                const Vec rk = sub(add(eye, scale(sub(eye, prev_eye), k)), pk);
                const double fk = clear_limit(pk, rk);
                if (fk > 0.1 && fk < 1) /* as ahead_hit: near 0 is the predicted pivot inside scenery */
                    pred[k] = fk * sqrt(dot(rk, rk));
            }
    } else {
        plan_count = plan_misses = 0; /* the view jumped (or this is the first update): old predictions mean nothing */
    }
    prev_pivot = follow_pivot, prev_eye = eye, have_prev = 1;
    if (snap_request) {
        memcpy(snap_faces, faces, sizeof faces);
        snap_count = face_count;
        snap_actor = 0;
        snap_pivot = follow_pivot;
        snap_eye = eye;
        snap_request = 0;
    }
    runs++;
    if (limit < 1)
        hits++;
    /* Distances in world units: the ray length changes as the game's own
     * camera moves, so a fraction would make the shown distance jump. */
    static double prev_len = -1;
    const double grow = prev_len < 0 ? 0 : len - prev_len; /* the game camera's own move this update */
    /* Last update showed the game's own distance (nothing pulled it in). */
    const int following = prev_len < 0 || shown < 0 || shown >= prev_len - 0.5;
    prev_len = len;
    double wall = limit * len;
    /* The fade line (see fade_value): only when the game's own eye keeps the character solid. fade_hold is the
     * nearest the view may come this update (0: no fade rule). */
    double fade_hold = 0;
    if (fade_aware && len + fade_offset >= FADE_DEPTH && wall < FADE_DEPTH - fade_offset) {
        fade_hold = fmin(FADE_DEPTH - fade_offset, clear_limit_at(follow_pivot, ray, FADE_MARGIN) * len);
        if (fade_hold > wall) {
            wall = fade_hold;
            fade_hits++;
        } else
            fade_hold = 0;
    }
    double target;
    const double before = shown;
    {
        /* The game's own camera pumps in and out by itself (turning in a
         * corridor swings it between ~350 and ~140 units every ~2 s); moving
         * against that, or standing still while it moves, is what reads as the
         * walls wobbling. So: anticipate a wall only when the predicted view
         * really meets one (the predicted ray length alone jitters with the
         * walk bob) and the game camera is not pulling back out, never hold
         * while it does, and when going back out move at least as fast as it
         * does, plus a catch-up. */
        target = wall;
        /* The look-ahead wall is also pacing's plan 4 updates ahead (pred[LOOKAHEAD2]), which moves in by even
         * steps that reach it when it is due. Easing towards it here at EASE_IN2 per update reached it about four
         * updates early and then sat there, nearer than any wall: Tokyo slot 8 turning left, 337 -> 119 while the
         * wall was still 238 out and came at 97-100 four updates later; Kabul/Tokyo turns showed the same slow
         * early pull-in with no wall near. So with pacing on, a predicted wall is pacing's job alone; without
         * pacing (p0) the look-ahead still eases in as before. */
        if (pace_rate <= 0 && ahead_hit < wall && grow < OUT_RATE)
            target = fmin(wall, fmax(ahead_hit, 0.5 * wall));
        if (shown < 0)
            shown = len;
        if (target < shown) {
            shown = fmax(target, shown - EASE_IN2);
            settle = 0;
        } else if (following) {
            /* Nothing was in the way: keep showing the game's camera as it is.
             * Holding here turned its walk bob (a few units out per update)
             * into a zoom stutter in step with the walk, most visible on the
             * floor. The hold below is only for coming back out from a wall. */
            shown = target;
        } else {
            if (grow > OUT_RATE)
                settle = SETTLE_UPDATES;
            if (++settle > SETTLE_UPDATES)
                shown = fmin(target, shown + fmax(EASE_OUT, grow + EASE_OUT / 2));
            if (target < shown + 1)
                settle = 0;
        }
    }
    shown = fmin(shown, wall); /* never behind a wall */
    if (steady && before >= 0 && fabs(len - before) < 400) {
        /* Steady: follow the game's distance at a limited rate both ways, so its pumping (in towards a corridor
         * wall as it swings, back out right after) becomes a slow drift. The view may then stay further out
         * than the game's camera, but only as far as the extended ray is clear, and a wall that our faces
         * show still pulls it in at once. */
        /* After a wall pulls the view in, hold that distance for STEADY_HOLD updates, then ramp the way back out
         * up to STEADY_OUT: turning in a corridor pulls in about every 1-2 s, so the view sits at a near steady
         * distance instead of pumping. Only a wall counts as a pull, not the game moving its own camera. */
        static uint32_t since_pull = 9999;
        const double out = since_pull < STEADY_HOLD ? 0 : fmin(STEADY_OUT, 0.5 * (since_pull - STEADY_HOLD + 1));
        double want = len < before ? fmax(len, before - STEADY_IN) : fmin(len, before + out);
        want = want > len ? want * clear_limit(follow_pivot, scale(ray, want / len)) : fmin(want, wall);
        if (have_ahead) {
            /* A wall the view will meet within STEADY_AHEAD updates (twice the smoothing's look-ahead): start
             * moving in now at STEADY_EASE per update, so turning into a corridor wall is a gentle dolly, not a
             * lurch. A wall that comes faster still clamps at once above. Only the boom's swing is predicted,
             * from where the player is now: walking, the player's own predicted path ran into scenery and
             * dipped the view 60 units for nothing. */
            const Vec r8 = add(ray, scale(sub(r2, ray), STEADY_AHEAD / LOOKAHEAD2));
            const double l8 = sqrt(dot(r8, r8));
            if (l8 > 32) {
                const double f = clear_limit(follow_pivot, scale(r8, fmax(want, before) / l8));
                if (f > 0.1 && f < 1)
                    want = fmin(want, fmax(fmax(f * fmax(want, before), 0.5 * want), before - STEADY_EASE));
            }
        }
        shown = want;
        since_pull = len - wall > 8 ? 0 : since_pull + 1; /* a wall limits the view (not the game moving it) */
    }
    double pace = 9999; /* debug: the bound pacing put on the view this update */
    if (pace_rate > 0 && before >= 0) {
        unsigned n = 0;
        /* Forget a plan PACE_MEMORY updates past its due update, or when this update predicts a wall for the
         * same update (a miss keeps it): stale walls held the view in while a corridor wall receded (Tokyo). */
        for (unsigned i = 0; i < plan_count; i++) {
            const uint32_t k = plans[i].due - updates;
            if (updates < plans[i].due + PACE_MEMORY && !(plans[i].due > updates && k <= PACE_STEPS && pred[k] < 9999))
                plans[n++] = plans[i];
        }
        plan_count = n;
        int nearer = 0; /* this update predicts a wall nearer than the view */
        for (int k = 1; k <= PACE_STEPS; k++)
            nearer |= pred[k] < before;
        plan_misses = nearer ? 0 : plan_misses + 1;
        if (plan_misses >= PACE_MISSES)
            plan_count = 0;
        for (int k = 1; k <= PACE_STEPS && plan_count < PACE_PLANS; k++)
            if (pred[k] < 9999)
                plans[plan_count].wall = pred[k], plans[plan_count++].due = updates + (uint32_t)k;
        double bound = 1e9, step = 0;
        for (unsigned i = 0; i < plan_count; i++) {
            if (plans[i].wall >= before)
                continue;
            const double m = plans[i].due > updates ? plans[i].due - updates : 1; /* updates left to reach it */
            bound = fmin(bound, plans[i].wall + m * pace_rate);
            step = fmax(step, (before - plans[i].wall) / (m + 1)); /* even steps: now and the m to come */
        }
        pace = fmax(bound, before - step);
        /* A predicted wall that never comes must not park the view at the player's head: pacing pulls in at most
         * to half the wall limit of this update (the anticipation's own floor). Tokyo hotel corridor, turning at
         * the painting wall: predictions of 49-83 pulled the view 343 -> 130 while the wall stayed 330+ out. */
        pace = fmax(pace, 0.5 * wall);
        /* And not against the game's own camera: while it moves out (more than its walk bob), pacing holds the
         * view instead of pulling it in for a predicted wall. Moving out and then in on the next update is the
         * pull-away flicker with Smooth Motion (men's room turning right: 236 -> 251 out with the game, then 218,
         * 178 in while the game's eye kept going out to 267). A wall that really limits the ray still clamps at
         * once above, so this never puts the view behind a wall. */
        if (grow > OUT_RATE && pace < before)
            pace = before;
        shown = fmin(shown, pace);
    } else
        plan_count = plan_misses = 0;
    /* Never back out while the game's own camera is moving in. Pacing pulls the view in for a predicted wall; when
     * the predictions lapse the view eases out (EASE_OUT per update), and the next prediction pulls it in again:
     * turning at the Tokyo hotel corridor's painting wall the view went 343 -> 130 (paced), 154, 178 (easing out
     * while the game's eye came in 312 -> 257), then 138, 115, 69 as the wall really arrived. With Smooth Motion
     * that in-out-in over three game frames reads as the wall flickering towards and away from the camera (user
     * recording, 2026-12-07). Holding is always safe: the view stays nearer than a position that was within every
     * limit above, and it follows the game's eye in once that comes nearer. The walk bob (+-5) does not count. */
    if (before >= 0 && shown > before && grow < -OUT_RATE)
        shown = before;
    /* Pacing and Steady's look-ahead plan with the full margin; they must not pull the view back across the fade
     * line that the wall limit above already allows for. fade_hold is within that limit and the game's own eye. */
    if (fade_hold > 0)
        shown = fmax(shown, fade_hold);
    const double unkept = shown, keep = keep_player_dist(ray, len);
    shown = fmax(shown, keep); /* the player stays drawn (solid) where the game's own camera draws them so */
    if (keep > unkept + 0.5)
        keep_hits++;
    keep_ring[(runs - 1) & 15] = (KeepTrace){runs - 1, (int)lround(keep_sz_game), (int)lround(keep),
                                             (int)lround(unkept), (int)lround(shown), (int)keep_need,
                                             (int)lround(10 * keep_a), (int)lround(10 * keep_da),
                                             (int)lround(1000 * keep_slope)};
    fraction = steady ? shown / len : fmin(1, shown / len);
    trace[(runs - 1) & 15] = (Trace){runs - 1, (int)len, (int)wall, (int)shown, (int)fmin(ahead_hit, 9999),
                                     {(int)pred[1], (int)pred[2], (int)pred[3], (int)pred[4], (int)pred[5], (int)pred[6]},
                                     (int)fmin(pace, 9999),
                                     {(int)follow_pivot.x, (int)follow_pivot.y, (int)follow_pivot.z}, {(int)eye.x, (int)eye.y, (int)eye.z}};
    game_len = len;
    applied_slope = keep_slope;
    if (fabs(fraction - 1) < 1e-4 || enabled == 2) { /* 2 = measure only (debug command) */
        applied = len;
        return;
    }
    applied = len * fraction;
    Vec corrected = add(follow_pivot, scale(ray, fraction));
    psx_mod_write_word(camera + 0x14, (uint32_t)(int32_t)lround(corrected.x));
    psx_mod_write_word(camera + 0x18, (uint32_t)(int32_t)lround(corrected.y));
    psx_mod_write_word(camera + 0x1c, (uint32_t)(int32_t)lround(corrected.z));
}
static int command(const char* args, char* reply, int cap) {
    if (args && args[0] == 'y') { /* last view yaws, oldest first, 0.01 degree */
        int n = snprintf(reply, (size_t)cap, "[");
        for (uint32_t i = yaw_count > 64 ? yaw_count - 64 : 0; i < yaw_count && n < cap; i++)
            n += snprintf(reply + n, (size_t)(cap - n), "%s%d", n > 1 ? "," : "", yaw_ring[i & 63]);
        if (n < cap)
            n += snprintf(reply + n, (size_t)(cap - n), "]");
        return n;
    }
    if (args && args[0] == 't' && (args[1] == '0' || args[1] == '1')) { /* steady camera off / on */
        steady = args[1] == '1';
        return snprintf(reply, (size_t)cap, "{\"steady\":%d}", steady);
    }
    if (args && args[0] == 'p' && args[1] >= '0' && args[1] <= '9') { /* pacing step threshold, units (0 = off) */
        pace_rate = atof(args + 1);
        return snprintf(reply, (size_t)cap, "{\"pace\":%g}", pace_rate);
    }
    if (args && args[0] == 'v') { /* last updates: [run, pivot xyz, game eye xyz] */
        int n = snprintf(reply, (size_t)cap, "[");
        for (uint32_t r = runs > 12 ? runs - 12 : 0; r < runs && n < cap; r++) {
            const Trace* t = &trace[r & 15];
            n += snprintf(reply + n, (size_t)(cap - n), "%s[%u,%d,%d,%d,%d,%d,%d]", n > 1 ? "," : "", t->run, t->pivot[0],
                          t->pivot[1], t->pivot[2], t->eye[0], t->eye[1], t->eye[2]);
        }
        if (n < cap)
            n += snprintf(reply + n, (size_t)(cap - n), "]");
        return n;
    }
    if (args && args[0] == 'l') { /* last updates: [run, len, limit, shown, ahead, pace bound, predicted 1..6] */
        int n = snprintf(reply, (size_t)cap, "[");
        for (uint32_t r = runs > 12 ? runs - 12 : 0; r < runs && n < cap; r++) {
            const Trace* t = &trace[r & 15];
            n += snprintf(reply + n, (size_t)(cap - n), "%s[%u,%d,%d,%d,%d,%d", n > 1 ? "," : "", t->run, t->len,
                          t->limit, t->shown, t->ahead, t->pace);
            for (int k = 0; k < PACE_STEPS && n < cap; k++)
                n += snprintf(reply + n, (size_t)(cap - n), ",%d", t->pred[k]);
            if (n < cap)
                n += snprintf(reply + n, (size_t)(cap - n), "]");
        }
        if (n < cap)
            n += snprintf(reply + n, (size_t)(cap - n), "]");
        return n;
    }
    /* d0/d1/d2: keep the player off / drawn / drawn and solid where the original draws them so; d: last updates
     * (see keep_ring); r: restart the player-value counters */
    if (args && args[0] == 'd') {
        if (args[1] >= '0' && args[1] <= '2') {
            keep_drawn = args[1] != '0';
            keep_solid = args[1] == '2';
            return snprintf(reply, (size_t)cap, "{\"keep_drawn\":%d,\"keep_solid\":%d}", keep_drawn, keep_solid);
        }
        int n = snprintf(reply, (size_t)cap, "[");
        for (uint32_t r = runs > 12 ? runs - 12 : 0; r < runs && n < cap; r++) {
            const KeepTrace* k = &keep_ring[r & 15];
            n += snprintf(reply + n, (size_t)(cap - n), "%s[%d,%d,%d,%d,%d,%d,%d,%d,%d]", n > 1 ? "," : "", k->run,
                          k->sz_game, k->keep, k->unkept, k->shown, k->need, k->a10, k->da10, k->slope1000);
        }
        if (n < cap)
            n += snprintf(reply + n, (size_t)(cap - n), "]");
        return n;
    }
    if (args && args[0] == 'r')
        pv_frames = pv_see = pv_hidden = pv_see_orig_solid = pv_hidden_orig_drawn = keep_hits = fade_hits = 0;
    if (args && args[0] >= '0' && args[0] <= '2') {
        enabled = args[0] - '0';
        clear_request = 1; /* the cache belongs to the emulation thread */
        fraction = 1;
        shown = applied = -1;
        follow_node = 0;
        follow_model = 0;
    }
    if (args && args[0] == 'm') { /* camera matrix row lengths and orthogonality (4096 = unit) */
        double n[3], o;
        for (int i = 0; i < 3; i++)
            n[i] = sqrt(cam_r[3 * i] * cam_r[3 * i] + cam_r[3 * i + 1] * cam_r[3 * i + 1] + cam_r[3 * i + 2] * cam_r[3 * i + 2]);
        o = (cam_r[0] * cam_r[3] + cam_r[1] * cam_r[4] + cam_r[2] * cam_r[5]) / 4096;
        return snprintf(reply, (size_t)cap, "[%.1f,%.1f,%.1f,%.1f]", n[0], n[1], n[2], o);
    }
    if (args && args[0] == 's') {
        snap_request = 1;
        return snprintf(reply, (size_t)cap, "ok");
    }
    if (args && args[0] == 'f') { /* faces of the last update: index ARG.. as x,y,z lists */
        unsigned i = (unsigned)atoi(args + 1);
        int n = snprintf(reply, (size_t)cap, "{\"count\":%u,\"actor\":%u,\"pivot\":[%d,%d,%d],\"eye\":[%d,%d,%d],\"f\":[",
                         snap_count, snap_actor, (int)snap_pivot.x, (int)snap_pivot.y, (int)snap_pivot.z,
                         (int)snap_eye.x, (int)snap_eye.y, (int)snap_eye.z);
        for (unsigned k = 0; k < 6 && i + k < snap_count && n < cap; k++) {
            const WallFace* w = &snap_faces[i + k];
            n += snprintf(reply + n, (size_t)(cap - n), "%s[", k ? "," : "");
            for (unsigned j = 0; j < w->count && n < cap; j++)
                n += snprintf(reply + n, (size_t)(cap - n), "%s%d,%d,%d", j ? "," : "", (int)w->vertices[j].x,
                              (int)w->vertices[j].y, (int)w->vertices[j].z);
            if (n < cap)
                n += snprintf(reply + n, (size_t)(cap - n), "]");
        }
        if (n < cap)
            n += snprintf(reply + n, (size_t)(cap - n), "]}");
        return n;
    }
    return snprintf(reply, (size_t)cap,
                    "{\"enabled\":%d,\"frac\":%d,\"runs\":%u,\"hits\":%u,\"faces\":%u,\"objects\":%u,"
                    "\"fade\":%d,\"fade_hits\":%u,\"fade_offset\":%.1f,\"fade_measured\":%d,\"applied\":%.1f,"
                    "\"keep_drawn\":%d,\"keep_solid\":%d,\"keep_hits\":%u,\"pv_frames\":%u,\"pv_see\":%u,"
                    "\"pv_hidden\":%u,\"pv_see_orig_solid\":%u,\"pv_hidden_orig_drawn\":%u}",
                    enabled, (int)lround(4096 * fraction), runs, hits, face_count, object_faces, fade_aware, fade_hits,
                    fade_offset, fade_measured, applied, keep_drawn, keep_solid, keep_hits, pv_frames, pv_see,
                    pv_hidden, pv_see_orig_solid, pv_hidden_orig_drawn);
}
static void activate(void) {
    const char* e = getenv("SF3_CAMERA_COLLISION");
    enabled = !e || e[0] != '0'; /* on by default; SF3_CAMERA_COLLISION=0 = original camera */
    e = getenv("SF3_CAMERA_PACE"); /* step threshold in units, 0 = no pacing (A/B) */
    if (e && *e)
        pace_rate = atof(e);
    e = getenv("SF3_CAMERA_FADE"); /* 0 = the wall margin alone, the character may fade (A/B) */
    fade_aware = !e || e[0] != '0';
    e = getenv("SF3_CAMERA_KEEP_PLAYER"); /* 0 = the view may hide the player (A/B; see KEEP_DRAWN_SZ) */
    keep_drawn = !e || e[0] != '0';
    e = getenv("SF3_CAMERA_KEEP_SOLID"); /* 0 = the view may turn the player see-through (A/B; see KEEP_SOLID_SZ) */
    keep_solid = !e || e[0] != '0';
    read_steady();
    cache_clear();
    fraction = 1;
    shown = applied = -1;
    follow_node = 0;
}
PSX_MOD_CONSTRUCTOR(sf3_register_camera_collision) {
    (void)psx_mod_register_activation_plugin(ID, activate);
    (void)psx_mod_register_option_changed_plugin(ID, option_changed);
    (void)psx_mod_register_instruction_plugin(ID, 0x80091918u, 0x0C02E398u, record_actor);
    (void)psx_mod_register_instruction_plugin(ID, 0x80031B64u, 0x0C00953Bu, collect_faces);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001ED80u, 0x11600003u, render_face);
    (void)psx_mod_register_instruction_plugin(ID, 0x80018D28u, 0x27BDFF94u, object_begin);
    (void)psx_mod_register_instruction_plugin(ID, 0x80018FE8u, 0x31E10020u, object_face);
    (void)psx_mod_register_instruction_plugin(ID, 0x800357C4u, 0x8FBF0020u, apply_camera);
    (void)psx_mod_register_instruction_plugin(ID, 0x80019FC0u, 0xAF820134u, fade_value);
    (void)psx_mod_register_command("sf3_camera", command);
}
