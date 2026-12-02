/* Camera enhancement for SCUS-94640. Read the followed actor's static collision
 * faces (built at 8001F6F0, consumed by 800BA114). Face vertices use render Y,
 * opposite the eye transform. No extra guest physics pass is necessary. */
#include "cpu_state.h"
#include "mod_plugins.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define FOLLOW 0x8012B5A0u
#define ID "sf3.camera-collision"

typedef struct {
    double x, y, z;
} Vec;
static Vec add(Vec a, Vec b) { return (Vec){a.x + b.x, a.y + b.y, a.z + b.z}; }
static Vec sub(Vec a, Vec b) { return (Vec){a.x - b.x, a.y - b.y, a.z - b.z}; }
static Vec scale(Vec a, double s) { return (Vec){a.x * s, a.y * s, a.z * s}; }
static double dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static Vec cross(Vec a, Vec b) {
    return (Vec){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

static int enabled;
static uint32_t follow_node, runs, hits;
static double fraction = 1.0;
static int ram(uint32_t p, uint32_t size) { return !(p & 3) && p >= 0x80000000u && p <= 0x80200000u - size; }
static Vec read_pos(uint32_t p) {
    return (Vec){(int32_t)psx_mod_read_word(p), (int32_t)psx_mod_read_word(p + 4),
                 (int32_t)psx_mod_read_word(p + 8)};
}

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

/* Squared distance from a point to a finite triangle, including its edges. */
static double edge_dist2(Vec point, Vec a, Vec b) {
    Vec edge = sub(b, a), delta = sub(point, a);
    double len2 = dot(edge, edge);
    if (len2 > 0)
        delta = sub(delta, scale(edge, fmax(0, fmin(1, dot(delta, edge) / len2))));
    return dot(delta, delta);
}
static double face_dist2(Vec p, Vec a, Vec b, Vec c, Vec normal) {
    Vec ap = sub(p, a);
    if (dot(cross(sub(b, a), ap), normal) >= 0 && dot(cross(sub(c, b), sub(p, b)), normal) >= 0 &&
        dot(cross(sub(a, c), sub(p, c)), normal) >= 0) {
        double height = dot(normal, ap);
        return height * height / dot(normal, normal);
    }
    return fmin(edge_dist2(p, a, b), fmin(edge_dist2(p, b, c), edge_dist2(p, c, a)));
}

/* How far along pivot->eye the camera may go before this triangle is in the way.
 *
 * The followed actor's list (built at 8001F6F0) only holds faces near the actor,
 * so a wall the camera reaches often continues past its listed faces: a plane
 * hit counts within SLACK units of the triangle, not only inside it. The camera
 * stops MARGIN units in front of the plane so the near plane does not cut into
 * the wall. A wall the player is already standing against (pivot closer than
 * 2*MARGIN) only counts when the segment really crosses it; pulling the camera
 * to the player's head for a wall beside them was the sewer regression. Floors
 * and ceilings count only for a real crossing. */
#define MARGIN 40.0
#define SLACK 128.0
static double wall_limit(Vec pivot, Vec ray, Vec a, Vec b, Vec c, double limit) {
    Vec normal = cross(sub(b, a), sub(c, a));
    double n2 = dot(normal, normal);
    if (n2 < 1)
        return limit;
    double inv = 1 / sqrt(n2);
    double dp = dot(sub(pivot, a), normal) * inv;
    if (fabs(dp) < 1)
        return limit;
    if (dp < 0) { /* orient the plane so the pivot is on the positive side */
        normal = scale(normal, -1);
        dp = -dp;
    }
    double de = dot(sub(add(pivot, ray), a), normal) * inv;
    int wall = normal.y * normal.y <= 0.5 * n2;
    int near_rule = wall && dp > 2 * MARGIN;
    if (de >= (near_rule ? MARGIN : 0))
        return limit;
    /* Test the wall where the camera would stop: MARGIN in front of the plane,
     * or the real crossing for a wall the pivot is already against. */
    double t = near_rule ? (dp - MARGIN) / (dp - de) : dp / (dp - de);
    if (t >= limit)
        return limit;
    double slack = near_rule ? SLACK : 0;
    Vec at = add(pivot, scale(ray, near_rule ? t : dp / (dp - de)));
    if (face_dist2(at, a, b, c, normal) > slack * slack + 1)
        return limit;
    return fmax(0, t);
}

/* These faces are valid during actor processing. Keep their geometry until the
 * shake pass publishes the uncorrected eye for this view. The transform read
 * at 80031B64 can already contain the previous frame's correction. */
typedef struct {
    Vec vertices[4];
    unsigned count;
} WallFace;
#define ACTOR_FACES 512
#define SCENE_FACES 1024
static WallFace faces[ACTOR_FACES + SCENE_FACES];
static unsigned face_count;
static Vec follow_pivot;
static uint32_t follow_model;

/* The actor list only holds faces with a vertex inside a box around the actor
 * (FUN_8001F4C0, half-size [0x801219C0]), so the walls the trailing camera runs
 * into arrive late or not at all. Also gather, from the world renderer, every
 * polygon near the last camera segment. 8001ED80 is passed by each world polygon
 * after its vertices are transformed and before culling; its vertex positions
 * are at s2 + (t0|t1|t2 - v1), and a quad's fourth at s2 + 4*([v1+0x3B8]&0xff)
 * when [v1+0x3B0] < 0 (the same addressing FUN_8001F4C0 stores in face lists).
 * Faces gathered during one render are used at the next camera update. */
static WallFace scene[2][SCENE_FACES];
static unsigned scene_count[2], scene_build;
static int box_valid;
static Vec box_lo, box_hi;

static Vec read_vertex(uint32_t p) {
    return (Vec){(int16_t)psx_mod_read_half(p), (int16_t)psx_mod_read_half(p + 2), (int16_t)psx_mod_read_half(p + 4)};
}
static void render_face(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (!enabled || !box_valid)
        return;
    unsigned* count = &scene_count[scene_build];
    if (*count >= SCENE_FACES)
        return;
    const uint32_t v1 = cpu->gpr[3], s2 = cpu->gpr[18];
    WallFace* f = &scene[scene_build][*count];
    f->count = (int32_t)psx_mod_read_word(v1 + 0x3b0) < 0 ? 4 : 3;
    for (unsigned j = 0; j < 3; j++)
        f->vertices[j] = read_vertex(s2 + (cpu->gpr[8 + j] - v1));
    if (f->count == 4)
        f->vertices[3] = read_vertex(s2 + (psx_mod_read_word(v1 + 0x3b8) & 0xff) * 4);
    Vec lo = f->vertices[0], hi = lo;
    for (unsigned j = 1; j < f->count; j++) {
        Vec v = f->vertices[j];
        lo = (Vec){fmin(lo.x, v.x), fmin(lo.y, v.y), fmin(lo.z, v.z)};
        hi = (Vec){fmax(hi.x, v.x), fmax(hi.y, v.y), fmax(hi.z, v.z)};
    }
    if (hi.x < box_lo.x || lo.x > box_hi.x || hi.y < box_lo.y || lo.y > box_hi.y || hi.z < box_lo.z ||
        lo.z > box_hi.z)
        return;
    ++*count;
}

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
    /* Faces the renderer gathered since the last update, then start a new set. */
    const unsigned ready = scene_build;
    scene_build ^= 1;
    scene_count[scene_build] = 0;
    for (unsigned i = 0; i < scene_count[ready]; i++)
        faces[face_count++] = scene[ready][i];
}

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
        return;
    }
    Vec eye = read_pos(camera + 0x14);
    Vec ray = sub(eye, follow_pivot);
    double len2 = dot(ray, ray);
    if (len2 < 32 * 32 || len2 > 1800 * 1800) {
        fraction = 1;
        box_valid = 0;
        return;
    }
    /* Region the renderer gathers faces from for the next update. */
    const double reach = MARGIN + SLACK + 96;
    box_lo = (Vec){fmin(follow_pivot.x, eye.x) - reach, fmin(follow_pivot.y, eye.y) - reach,
                   fmin(follow_pivot.z, eye.z) - reach};
    box_hi = (Vec){fmax(follow_pivot.x, eye.x) + reach, fmax(follow_pivot.y, eye.y) + reach,
                   fmax(follow_pivot.z, eye.z) + reach};
    box_valid = 1;
    double limit = 1;
    for (unsigned i = 0; i < face_count; ++i) {
        const WallFace* wall = &faces[i];
        const Vec* v = wall->vertices;
        limit = wall_limit(follow_pivot, ray, v[0], v[1], v[2], limit);
        if (wall->count == 4)
            limit = wall_limit(follow_pivot, ray, v[0], v[2], v[3], limit);
    }
    runs++;
    if (limit < 1)
        hits++;
    fraction = fmin(limit, fraction + 0.12);
    if (fraction >= 1 || enabled == 2) /* 2 = measure only (debug command) */
        return;
    Vec corrected = add(follow_pivot, scale(ray, fraction));
    psx_mod_write_word(camera + 0x14, (uint32_t)(int32_t)lround(corrected.x));
    psx_mod_write_word(camera + 0x18, (uint32_t)(int32_t)lround(corrected.y));
    psx_mod_write_word(camera + 0x1c, (uint32_t)(int32_t)lround(corrected.z));
}
static int command(const char* args, char* reply, int cap) {
    if (args && args[0] >= '0' && args[0] <= '2') {
        enabled = args[0] - '0';
        fraction = 1;
        follow_node = 0;
        follow_model = 0;
    }
    return snprintf(reply, (size_t)cap, "{\"enabled\":%d,\"frac\":%d,\"runs\":%u,\"hits\":%u}", enabled,
                    (int)lround(4096 * fraction), runs, hits);
}
static void activate(void) {
    const char* e = getenv("SF3_CAMERA_COLLISION");
    enabled = e && e[0] == '1';
    fraction = 1;
    follow_node = 0;
}
PSX_MOD_CONSTRUCTOR(sf3_register_camera_collision) {
    (void)psx_mod_register_activation_plugin(ID, activate);
    (void)psx_mod_register_instruction_plugin(ID, 0x80091918u, 0x0C02E398u, record_actor);
    (void)psx_mod_register_instruction_plugin(ID, 0x80031B64u, 0x0C00953Bu, collect_faces);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001ED80u, 0x11600003u, render_face);
    (void)psx_mod_register_instruction_plugin(ID, 0x800357C4u, 0x8FBF0020u, apply_camera);
    (void)psx_mod_register_command("sf3_camera", command);
}
