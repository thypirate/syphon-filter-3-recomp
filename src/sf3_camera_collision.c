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
static double fraction = 1.0, shown = -1;
static int settle;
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

/* Exact pivot->eye segment against one triangle, either side: the fraction of
 * the segment where it passes through the face, or `limit` if it does not. */
static double crossing(Vec pivot, Vec ray, Vec a, Vec b, Vec c, double limit) {
    Vec e1 = sub(b, a), e2 = sub(c, a), p = cross(ray, e2);
    double det = dot(e1, p);
    if (fabs(det) < 1e-9)
        return limit;
    Vec s = sub(pivot, a);
    double u = dot(s, p) / det;
    if (u < 0 || u > 1)
        return limit;
    Vec q = cross(s, e1);
    double v = dot(ray, q) / det;
    if (v < 0 || u + v > 1)
        return limit;
    double t = dot(e2, q) / det;
    return t >= 0 && t < limit ? t : limit;
}

/* Near-plane clearance the camera keeps from real faces (edges included, so a
 * building corner is only as wide as it is). A wall the player stands closer
 * to than that is tolerated at 90% of the player's own distance: pulling the
 * camera onto the player's head for a wall beside them was the sewer
 * regression. Floors and ceilings only count for a real crossing. Earlier
 * versions extended walls past their listed faces, which made the camera snap
 * in at building corners; the renderer faces now cover the camera segment. */
#define MARGIN 40.0
#define LOOKAHEAD 2.0     /* camera updates (0.1 s) */
#define EASE_IN 30.0      /* units per camera update (20/s) towards a nearer wall */
#define EASE_OUT 24.0     /* units per update back out */
#define SETTLE_UPDATES 4  /* updates (0.2 s) before easing back out */
#define STEP 8.0
#define MAX_TESTED 1024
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
 *
 * A wall the camera has backed into is often no longer drawn (it is behind or
 * around the camera), so gathered faces are cached for CACHE_AGE updates
 * (3 s), keyed by their vertex addresses, over an area REACH around the
 * camera segment: the wall was drawn while the camera approached it. */
#define CACHE_SLOTS 4096 /* open addressing; power of two */
#define CACHE_AGE 60
#define REACH 512.0
#define OBJECT_AGE 10 /* updates (0.5 s): objects such as doors can move */
typedef struct {
    uint32_t key[3], seen, object;
    WallFace face;
} CacheEntry;
static CacheEntry cache[CACHE_SLOTS];
static uint32_t updates = 1; /* camera update counter; 0 marks an empty slot */
static int box_valid;
static Vec box_lo, box_hi;

static volatile int clear_request;
static int cache_live(const CacheEntry* e) {
    return e->seen && updates - e->seen <= (e->object ? OBJECT_AGE : CACHE_AGE);
}
static void cache_clear(void) { memset(cache, 0, sizeof cache); }
static Vec read_vertex(uint32_t p) {
    return (Vec){(int16_t)psx_mod_read_half(p), (int16_t)psx_mod_read_half(p + 2), (int16_t)psx_mod_read_half(p + 4)};
}
static int16_t lo16(uint32_t w) { return (int16_t)(w & 0xFFFFu); }
static int16_t hi16(uint32_t w) { return (int16_t)(w >> 16); }
static double cam_r[9], cam_t[3], cam_n2[3];
static int cam_valid;
static uint32_t object_faces;
static void cache_add(const WallFace* f, uint32_t k0, uint32_t k1, uint32_t k2, uint32_t object) {
    Vec lo = f->vertices[0], hi = lo;
    for (unsigned j = 1; j < f->count; j++) {
        Vec v = f->vertices[j];
        lo = (Vec){fmin(lo.x, v.x), fmin(lo.y, v.y), fmin(lo.z, v.z)};
        hi = (Vec){fmax(hi.x, v.x), fmax(hi.y, v.y), fmax(hi.z, v.z)};
    }
    if (hi.x < box_lo.x || lo.x > box_hi.x || hi.y < box_lo.y || lo.y > box_hi.y || hi.z < box_lo.z ||
        lo.z > box_hi.z)
        return;
    uint32_t h = (k0 * 0x9E3779B1u) ^ (k1 * 0x85EBCA77u) ^ (k2 * 0xC2B2AE3Du);
    for (unsigned probe = 0; probe < 32; probe++) {
        CacheEntry* e = &cache[(h + probe) & (CACHE_SLOTS - 1)];
        int same = e->seen && e->key[0] == k0 && e->key[1] == k1 && e->key[2] == k2;
        if (same || !cache_live(e)) {
            e->key[0] = k0, e->key[1] = k1, e->key[2] = k2;
            e->face = *f; /* refresh: a moving polygon keeps its latest position */
            e->seen = updates;
            e->object = object;
            return;
        }
    }
}
static void render_face(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (!enabled || !box_valid)
        return;
    { /* the world renderer's GTE matrix is the camera's (with rows scaled) */
        const uint32_t* c = cpu->gte_ctrl;
        const double r[9] = {lo16(c[0]), hi16(c[0]), lo16(c[1]), hi16(c[1]), lo16(c[2]), hi16(c[2]),
                             lo16(c[3]), hi16(c[3]), lo16(c[4])};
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

/* Second renderer (FUN_80018xxx, scenery objects: rock passages, props). Its
 * RTPT at 80018EA4 leaves the triangle's local vertices in GTE data 0-5 and
 * the object's view matrix in the GTE control registers at 80018FE8. The
 * world renderer's matrix (saved by render_face) is the camera's own, so
 * world = M^-1 (view - Tc); M's rows are the camera
 * rotation scaled per axis (lengths ~27700, ~23100, ~4100 observed). */
static void object_face(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (!enabled || !box_valid || !cam_valid)
        return;
    const uint32_t* c = cpu->gte_ctrl;
    const uint32_t* d = cpu->gte_data;
    double r[9] = {lo16(c[0]), hi16(c[0]), lo16(c[1]), hi16(c[1]), lo16(c[2]), hi16(c[2]), lo16(c[3]), hi16(c[3]),
                   lo16(c[4])};
    WallFace f;
    f.count = 3;
    for (unsigned j = 0; j < 3; j++) {
        const double x = lo16(d[2 * j]), y = hi16(d[2 * j]), z = lo16(d[2 * j + 1]);
        const double view[3] = {(r[0] * x + r[1] * y + r[2] * z) / 4096 + (int32_t)c[5] - cam_t[0],
                                (r[3] * x + r[4] * y + r[5] * z) / 4096 + (int32_t)c[6] - cam_t[1],
                                (r[6] * x + r[7] * y + r[8] * z) / 4096 + (int32_t)c[7] - cam_t[2]};
        /* M = S*Q (rows scaled by the game's projection), so
         * w = sum_i m_i * (view_i - T_i) * 4096 / |m_i|^2. */
        const double k0 = view[0] * 4096 / cam_n2[0], k1 = view[1] * 4096 / cam_n2[1],
                     k2 = view[2] * 4096 / cam_n2[2];
        f.vertices[j] = (Vec){cam_r[0] * k0 + cam_r[3] * k1 + cam_r[6] * k2, cam_r[1] * k0 + cam_r[4] * k1 + cam_r[7] * k2,
                              cam_r[2] * k0 + cam_r[5] * k1 + cam_r[8] * k2};
    }
    /* Skip the followed character's own polygons (they surround the pivot). */
    for (unsigned j = 0; j < 3; j++) {
        Vec dv = sub(f.vertices[j], follow_pivot);
        if (dot(dv, dv) < 160.0 * 160.0)
            return;
    }
    uint32_t key[3];
    for (unsigned j = 0; j < 3; j++)
        key[j] = (uint32_t)((int32_t)lround(f.vertices[j].x) >> 2) * 73856093u ^
                 (uint32_t)((int32_t)lround(f.vertices[j].y) >> 2) * 19349663u ^
                 (uint32_t)((int32_t)lround(f.vertices[j].z) >> 2) * 83492791u;
    object_faces++;
    cache_add(&f, key[0], key[1], key[2], 1);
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
        shown = -1;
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
static double clear_limit(Vec pivot, Vec ray) {
    const double len = sqrt(dot(ray, ray));
    double limit = 1;
    for (unsigned i = 0; i < face_count; ++i) {
        const Vec* v = faces[i].vertices;
        limit = crossing(pivot, ray, v[0], v[1], v[2], limit);
        if (faces[i].count == 4)
            limit = crossing(pivot, ray, v[0], v[2], v[3], limit);
    }
    static struct {
        Vec a, b, c, n;
        double need2;
    } near[MAX_TESTED];
    unsigned near_count = 0;
    const Vec eye = add(pivot, ray);
    const Vec lo = {fmin(pivot.x, eye.x) - MARGIN, fmin(pivot.y, eye.y) - MARGIN, fmin(pivot.z, eye.z) - MARGIN};
    const Vec hi = {fmax(pivot.x, eye.x) + MARGIN, fmax(pivot.y, eye.y) + MARGIN, fmax(pivot.z, eye.z) + MARGIN};
    for (unsigned i = 0; i < face_count; ++i) {
        const Vec* v = faces[i].vertices;
        for (unsigned k = 1; k + 1 < faces[i].count && near_count < MAX_TESTED; k++) {
            Vec a = v[0], b = v[k], c = v[k + 1]; /* (0,1,2), and (0,2,3) for a quad */
            Vec n = cross(sub(b, a), sub(c, a));
            double n2 = dot(n, n);
            if (n2 < 1 || n.y * n.y > 0.8 * n2) /* floors and flat ceilings; slopes count */
                continue;
            if (fmax(a.x, fmax(b.x, c.x)) < lo.x || fmin(a.x, fmin(b.x, c.x)) > hi.x ||
                fmax(a.y, fmax(b.y, c.y)) < lo.y || fmin(a.y, fmin(b.y, c.y)) > hi.y ||
                fmax(a.z, fmax(b.z, c.z)) < lo.z || fmin(a.z, fmin(b.z, c.z)) > hi.z)
                continue;
            near[near_count].a = a, near[near_count].b = b, near[near_count].c = c, near[near_count].n = n;
            near[near_count++].need2 = fmin(MARGIN * MARGIN, 0.81 * face_dist2(pivot, a, b, c, n));
        }
    }
    double t = limit < 1 ? limit - STEP / len : 1;
    for (; t > 0; t -= STEP / len) {
        const Vec at = add(pivot, scale(ray, t));
        unsigned j = 0;
        while (j < near_count && face_dist2(at, near[j].a, near[j].b, near[j].c, near[j].n) >= near[j].need2)
            j++;
        if (j == near_count)
            break;
    }
    return fmax(0, t);
}

/* Last camera updates for the debug command: ray length, hard wall limit and
 * the distance shown, in game units (tuning the smoothing needs the sequence). */
typedef struct {
    uint32_t run;
    int len, limit, shown;
} Trace;
static Trace trace[16];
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
        shown = -1;
        return;
    }
    Vec eye = read_pos(camera + 0x14);
    Vec ray = sub(eye, follow_pivot);
    double len2 = dot(ray, ray);
    if (len2 < 32 * 32 || len2 > 1800 * 1800) {
        fraction = 1;
        shown = -1;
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
    /* Where the view will be in LOOKAHEAD updates if it keeps moving: start
     * easing in now when a wall is coming, instead of jumping at it later. */
    static Vec prev_pivot, prev_eye;
    static int have_prev;
    double ahead = len;
    if (have_prev && dot(sub(follow_pivot, prev_pivot), sub(follow_pivot, prev_pivot)) < 200.0 * 200.0) {
        const Vec p2 = add(follow_pivot, scale(sub(follow_pivot, prev_pivot), LOOKAHEAD));
        const Vec e2 = add(eye, scale(sub(eye, prev_eye), LOOKAHEAD));
        const Vec r2 = sub(e2, p2);
        ahead = clear_limit(p2, r2) * sqrt(dot(r2, r2));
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
    /* Anticipation pulls in at most halfway: a predicted wall that never comes
     * must not park the camera at the player's head. */
    const double wall = limit * len, target = fmin(wall, fmax(ahead, 0.5 * wall));
    if (shown < 0)
        shown = len;
    if (target < shown)
        shown = fmax(target, shown - EASE_IN);
    else if (++settle > SETTLE_UPDATES)
        shown = fmin(target, shown + EASE_OUT);
    if (target < shown + 1)
        settle = 0;
    shown = fmin(shown, wall); /* never behind a wall */
    fraction = fmin(1, shown / len);
    trace[(runs - 1) & 15] = (Trace){runs - 1, (int)len, (int)wall, (int)shown};
    if (fraction >= 1 || enabled == 2) /* 2 = measure only (debug command) */
        return;
    Vec corrected = add(follow_pivot, scale(ray, fraction));
    psx_mod_write_word(camera + 0x14, (uint32_t)(int32_t)lround(corrected.x));
    psx_mod_write_word(camera + 0x18, (uint32_t)(int32_t)lround(corrected.y));
    psx_mod_write_word(camera + 0x1c, (uint32_t)(int32_t)lround(corrected.z));
}
static int command(const char* args, char* reply, int cap) {
    if (args && args[0] == 'l') { /* last updates: [run, len, limit, shown] */
        int n = snprintf(reply, (size_t)cap, "[");
        for (uint32_t r = runs > 12 ? runs - 12 : 0; r < runs && n < cap; r++) {
            const Trace* t = &trace[r & 15];
            n += snprintf(reply + n, (size_t)(cap - n), "%s[%u,%d,%d,%d]", n > 1 ? "," : "", t->run, t->len, t->limit,
                          t->shown);
        }
        if (n < cap)
            n += snprintf(reply + n, (size_t)(cap - n), "]");
        return n;
    }
    if (args && args[0] >= '0' && args[0] <= '2') {
        enabled = args[0] - '0';
        clear_request = 1; /* the cache belongs to the emulation thread */
        fraction = 1;
        shown = -1;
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
    return snprintf(reply, (size_t)cap, "{\"enabled\":%d,\"frac\":%d,\"runs\":%u,\"hits\":%u,\"faces\":%u,\"objects\":%u}",
                    enabled, (int)lround(4096 * fraction), runs, hits, face_count, object_faces);
}
static void activate(void) {
    const char* e = getenv("SF3_CAMERA_COLLISION");
    enabled = !e || e[0] != '0'; /* on by default; SF3_CAMERA_COLLISION=0 = original camera */
    cache_clear();
    fraction = 1;
    shown = -1;
    follow_node = 0;
}
PSX_MOD_CONSTRUCTOR(sf3_register_camera_collision) {
    (void)psx_mod_register_activation_plugin(ID, activate);
    (void)psx_mod_register_instruction_plugin(ID, 0x80091918u, 0x0C02E398u, record_actor);
    (void)psx_mod_register_instruction_plugin(ID, 0x80031B64u, 0x0C00953Bu, collect_faces);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001ED80u, 0x11600003u, render_face);
    (void)psx_mod_register_instruction_plugin(ID, 0x80018FE8u, 0x31E10020u, object_face);
    (void)psx_mod_register_instruction_plugin(ID, 0x800357C4u, 0x8FBF0020u, apply_camera);
    (void)psx_mod_register_command("sf3_camera", command);
}
