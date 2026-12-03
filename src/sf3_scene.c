/* Syphon Filter 3: smooth motion (experimental) -- 60 fps from in-between frames of source-tagged geometry.
 *
 * SF3 runs at 20 fps: each frame is held for 3 vblanks. PSXRecomp lets a title present its own frames in between
 * (presentation_gpu.h: a provider called at every native present, rendering into a private target with the PS1
 * material shaders). This file is SF3's producer. Correspondence between two frames never comes from screen
 * position or draw order: every vertex the game transforms is tagged where it is transformed (renderer, instance,
 * source vertex), the tag follows the vertex's cache word into the GPU packet (host-side address binding: PGXP
 * tokens do not survive SF3's packed cache words), and two frames' vertices pair only when their tags are equal.
 *
 * Timing (measured 2026-12-03, Tokyo): FrameEnd waits 3 vblanks, then the game builds the next frame and submits
 * its six ordering tables at once, into the back buffer. That frame is displayed 3 vblanks later, so at the two
 * repeated presents in between, both the frame on screen and the next one are complete: alpha 1/3 and 2/3 add no
 * latency.
 *
 * Capture points (all observed in SCUS_946.40):
 *   0x800142F4  FrameEnd entry: the frame's ordering tables were all submitted.
 *   0x800F5AF8  libgpu linked-list DMA start (a0 = list head): the list is final; walked here.
 *   0x8001E07C  world renderer entry, a0 = room; 0x8001E8AC after its RTPT: vertices tagged (room, local coords).
 *   0x8001B10C / 0x8001BC50  character renderers, a3 = entity instance.
 *   0x8001B350 / 0x8001BE18  right after their RTPTs, fp = the model's vertex data: tagged (instance, address).
 *   0x80018D28  object renderer, a0 = model, caller s4 = instance; 0x80018EA8 after its RTPT: tagged.
 * Screen-space primitives (the HUD, character blob shadows, wall pieces the game clipped) have no tag: each pairs
 * with the same-looking primitive of the older frame in the same list, nearest within 48 px, and moves between the
 * two (a static HUD element pairs with itself). Vertices of the 3D scene with no counterpart (the game's near-plane
 * clipping makes new ones every frame; new geometry; unpaired screen-space pieces of the scene list) follow the
 * screen motion of the interpolated vertices around them, so no gap opens beside them.
 * Lists (Tokyo): 2 clears, 3 the scene (world, characters, objects, shadows), 4 and 5 the HUD.
 *
 * 4:3 and native-wide 16:9 (psx_presentation_gpu_wide_layout), with or without vsync. OpenGL only: other
 * renderers keep the native 20 fps. Launcher: Mods > Smooth Motion > Frame rate; SF3_60FPS=1 / 0 overrides it.
 * Debug: mod_cmd sf3_scene [reset | r0/r1 render | w0/w1 walk | f0/f1 motion field | dark | probe X Y |
 * dump PATH N | alpha A | p0/p1 pairing | n0/n1 GPU positions | u0/u1 underlay | lists | untagged L]. */
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "mod_plugins.h"
#include "gpu_primitive_reject.h"
#include "cpu_state.h"
#include "pgxp.h"
#include "presentation_gpu.h"

/* Decided at activation: the launcher's Frame rate option, or SF3_60FPS=1 / 0 for a test run. */
static int s_on;
static int on(void) { return s_on; }
static int s_render_on = 1, s_walk_on = 1, s_field_on = 1, s_pair_on = 1; /* debug: mod_cmd sf3_scene r0/r1, w0/w1 */
static int s_filter; /* texture filter for projected geometry, as the native renderer's PSX_TEXTURE_FILTER */

/* ------------------------------------------------------------------------------------------------------------ */
/* Source tags                                                                                                   */

static uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h ^= h >> 31;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 29;
    return h;
}
static uint32_t s_room, s_actor_inst, s_obj_inst, s_obj_model;
static struct { uint64_t sources, no_projection, bound, bind_full, cache_miss; } s_tag;

typedef struct { float x, y, z; } P3;
/* A transformed source vertex: its tag and its exact homogeneous projection, read from the GTE right after the
 * RTPT that produced it. */
typedef struct { uint64_t tok; P3 p; float nz; uint8_t affine, world; } SrcV; /* nz: projection near plane; affine: a
 * screen-space vertex (subdivision) the native frame textures affinely */

/* The renderers keep transformed vertices in a cache (8-byte entries) and build packets from it later, through
 * arithmetic (packed depth|y|x words), so the tag cannot ride on the word itself: it is kept here by the cache
 * entry's address, and bound to the packet word's address when the packet is complete. */
#define CACHE_SIZE 8192u
#define BIND_SIZE 65536u
typedef struct { uint32_t addr, gen; SrcV v; } CacheEnt;
typedef struct { uint32_t addr, gen, word; SrcV v; } BindEnt;
static CacheEnt s_cache[CACHE_SIZE];
static BindEnt s_bind[BIND_SIZE];
static uint32_t s_gen = 1; /* bumped every frame: forgets the previous frame's entries */

static uint32_t hash_addr(uint32_t addr, uint32_t size) { return ((addr >> 2) * 2654435761u) & (size - 1); }
static void cache_put(uint32_t addr, const SrcV* v) {
    uint32_t h = hash_addr(addr, CACHE_SIZE);
    for (uint32_t n = 0; n < CACHE_SIZE; n++, h = (h + 1) & (CACHE_SIZE - 1)) {
        CacheEnt* e = &s_cache[h];
        if (e->gen != s_gen || e->addr == addr) { e->gen = s_gen; e->addr = addr; e->v = *v; return; }
    }
}
static int cache_get(uint32_t addr, SrcV* out) {
    uint32_t h = hash_addr(addr, CACHE_SIZE);
    for (uint32_t n = 0; n < CACHE_SIZE; n++, h = (h + 1) & (CACHE_SIZE - 1)) {
        const CacheEnt* e = &s_cache[h];
        if (e->gen != s_gen) break;
        if (e->addr == addr) { *out = e->v; return out->tok != 0; }
    }
    s_tag.cache_miss++;
    memset(out, 0, sizeof *out);
    return 0;
}
static void bind(uint32_t addr, const SrcV* v) {
    if (!v->tok) return;
    const uint32_t word = psx_mod_read_word(addr);
    uint32_t h = hash_addr(addr, BIND_SIZE);
    for (uint32_t n = 0; n < 64; n++, h = (h + 1) & (BIND_SIZE - 1)) {
        BindEnt* e = &s_bind[h];
        if (e->gen != s_gen || e->addr == addr) {
            e->gen = s_gen; e->addr = addr; e->word = word; e->v = *v;
            s_tag.bound++;
            return;
        }
    }
    s_tag.bind_full++;
}
static int bound(uint32_t addr, uint32_t word, SrcV* out) {
    uint32_t h = hash_addr(addr, BIND_SIZE);
    for (uint32_t n = 0; n < 64; n++, h = (h + 1) & (BIND_SIZE - 1)) {
        const BindEnt* e = &s_bind[h];
        if (e->gen != s_gen) return 0;
        if (e->addr == addr) {
            if (e->word != word) return 0; /* rewritten since (e.g. near-plane clipping) */
            *out = e->v;
            return 1;
        }
    }
    return 0;
}

/* Every vertex the renderers transform this frame, drawn or not (back-face culled, clipped, off screen): sealed
 * into the frame's map after the drawn ones, so a vertex the next frame draws has an older position even when the
 * older frame did not draw it (a turning character's silhouette, a wall coming round the camera). */
#define STAGE_CAP 32768u
static SrcV s_stage[STAGE_CAP];
static uint32_t s_nstage;
static SrcV gte_vertex(const struct CPUState* cpu, uint32_t k, uint64_t tok) {
    SrcV s;
    memset(&s, 0, sizeof s);
    PGXPProjection p;
    s_tag.sources++;
    /* Behind the camera too (signed z): the in-between clips at the near plane after interpolating. */
    if (pgxp_get_gte_projection(k, cpu->gte_data[12 + k], &p) && fabsf(p.z) > 0.01f) {
        s.tok = tok ? tok : 1;
        s.p.x = p.x; s.p.y = p.y; s.p.z = p.z;
        s.nz = p.near_z;
        if (s_nstage < STAGE_CAP) s_stage[s_nstage++] = s;
    } else s_tag.no_projection++;
    return s;
}
static uint64_t vkey(const struct CPUState* cpu, uint64_t base, uint32_t k) {
    return mix(mix(base, cpu->gte_data[2 * k]), cpu->gte_data[2 * k + 1] & 0xFFFFu);
}

#define T0 8
#define T1 9
#define T2 10
#define T3 11
#define T4 12
#define T5 13
#define S3 19
#define S4 20
#define T9 25
#define FP 30

/* World: rooms' vertices (local coordinates) -> cache at t2, t2+8, t2+16; faces read t0,t1,t2 (+ t9 for quads). */
static SrcV s_face[4];
static void world_entry(struct CPUState* cpu, uint32_t a) { (void)a; if (on()) s_room = cpu->gpr[4]; }
static void world_rtpt(struct CPUState* cpu, uint32_t a) { /* 0x8001E8AC */
    (void)a;
    if (!on()) return;
    const uint64_t base = mix(0x57, s_room);
    for (uint32_t k = 0; k < 3; k++) {
        SrcV v = gte_vertex(cpu, k, vkey(cpu, base, k));
        v.world = 1; /* static level geometry: moves on screen only with the camera (rep_fit) */
        cache_put(cpu->gpr[T2] + 8 * k, &v);
    }
}
static void world_face(struct CPUState* cpu, uint32_t a) { /* 0x8001EC64 */
    (void)a;
    if (!on()) return;
    (void)cache_get(cpu->gpr[T0], &s_face[0]);
    (void)cache_get(cpu->gpr[T1], &s_face[1]);
    (void)cache_get(cpu->gpr[T2], &s_face[2]);
    (void)cache_get(cpu->gpr[T9], &s_face[3]);
}
static void world_tri(struct CPUState* cpu, uint32_t a) { /* 0x8001EEF0: packet s3 complete */
    (void)a;
    if (!on()) return;
    const uint32_t p = cpu->gpr[S3];
    bind(p + 0x08, &s_face[0]); bind(p + 0x14, &s_face[1]); bind(p + 0x20, &s_face[2]);
}
static void world_quad(struct CPUState* cpu, uint32_t a) { /* 0x8001F0D4 / 0x8001F120 */
    (void)a;
    if (!on()) return;
    const uint32_t p = cpu->gpr[S3];
    bind(p + 0x08, &s_face[0]); bind(p + 0x14, &s_face[1]); bind(p + 0x20, &s_face[2]);
    bind(p + 0x2C, &s_face[3]);
}

/* Characters: each model vertex (instance, address of its data) -> cache at t9 + 8k; triangles read t3,t4,t5. */
static void actor_entry(struct CPUState* cpu, uint32_t a) { (void)a; if (on()) s_actor_inst = cpu->gpr[7]; }
static void actor_rtpt(struct CPUState* cpu, uint32_t a) { /* 0x8001B350 / 0x8001BE18 */
    (void)a;
    if (!on()) return;
    const uint64_t base = mix(0x41, s_actor_inst);
    for (uint32_t k = 0; k < 3; k++) {
        const SrcV v = gte_vertex(cpu, k, mix(base, cpu->gpr[FP] + 8 * k));
        cache_put(cpu->gpr[T9] + 8 * k, &v);
    }
}
static void actor_tri(struct CPUState* cpu, uint32_t a) { /* 0x8001B6B0 / 0x8001BF0C */
    (void)a;
    if (!on()) return;
    (void)cache_get(cpu->gpr[T3], &s_face[0]);
    (void)cache_get(cpu->gpr[T4], &s_face[1]);
    (void)cache_get(cpu->gpr[T5], &s_face[2]);
}
static void actor_bind(const struct CPUState* cpu, uint32_t o0, uint32_t o1, uint32_t o2) {
    const uint32_t p = cpu->gpr[S4];
    bind(p + o0, &s_face[0]); bind(p + o1, &s_face[1]); bind(p + o2, &s_face[2]);
}
static void actor_pkt_a(struct CPUState* cpu, uint32_t a) { (void)a; if (on()) actor_bind(cpu, 0x08, 0x14, 0x20); }
static void actor_pkt_b(struct CPUState* cpu, uint32_t a) { (void)a; if (on()) actor_bind(cpu, 0x08, 0x10, 0x18); }
static void actor_pkt_c(struct CPUState* cpu, uint32_t a) { (void)a; if (on()) actor_bind(cpu, 0x08, 0x0C, 0x10); }

/* Objects: one RTPT per triangle, stored straight into the packet (s3 +8/+0x14/+0x20). */
static void object_entry(struct CPUState* cpu, uint32_t a) {
    (void)a;
    if (!on()) return;
    s_obj_model = cpu->gpr[4];
    s_obj_inst = cpu->gpr[20];
}
static void object_rtpt(struct CPUState* cpu, uint32_t a) { /* 0x80018EA8 */
    (void)a;
    if (!on()) return;
    const uint64_t base = mix(mix(0x4F, s_obj_inst), s_obj_model);
    for (uint32_t k = 0; k < 3; k++) s_face[k] = gte_vertex(cpu, k, vkey(cpu, base, k));
}
static void object_pkt(struct CPUState* cpu, uint32_t a) { /* 0x80018FE8 */
    (void)a;
    if (!on()) return;
    const uint32_t p = cpu->gpr[S3];
    bind(p + 0x08, &s_face[0]); bind(p + 0x14, &s_face[1]); bind(p + 0x20, &s_face[2]);
}

/* Subdivided near polygons. The world renderer splits a large textured polygon near the camera into sub-quads in a
 * deferred pass (0x8001FECC 2x2, triangles 0x80021588; called at 0x8001FE78 / 0x8001FEA8 with a0 = the source
 * packet, sub-packets linked at 0x80020B3C / 0x80020BE8 / 0x80020C94 / 0x80020D48 / 0x800219A4 / 0x80021A50, then
 * each big sub-packet subdivided again at 0x80020DE4 / 0x80020E08 / 0x80021AB4). The new corners (edge midpoints,
 * centres) are built from the corners' screen positions, so they carry no tag: in between they could only follow
 * the motion field, which smeared and shifted whole walls next to the camera. At each call the source packet's
 * corners are already tagged (world_quad / world_tri, or a parent's sub_link); at each sub-packet link every corner
 * is placed on the source by its texture coordinates (the game halves those with the positions) and tagged from
 * the source corners and its place, so the same corner of the next frame pairs with it. Its position stays the
 * game's screen position, at the source's mixed depth, and the piece is textured affinely as the native frame
 * does. A corner behind the camera (saturated) takes the homogeneous mix instead, as the near-clip mod attaches it.
 *
 * How each new corner was built (its parents and weights) is staged per frame and kept in the frame's record: the
 * game re-subdivides every frame by size, so a polygon can gain or lose a level between two frames and a corner of
 * the newer one may have no older counterpart. It is then rebuilt in the older frame from its parents, as the game
 * would have built it there (render_pair, old_vertex). */
typedef struct { uint64_t tok, par[4]; float w[4]; uint8_t homog; } Deriv;
#define DERIV_CAP 8192u
static Deriv s_deriv[DERIV_CAP];
static uint32_t s_nderiv;
typedef struct { int ok, quad; SrcV v[4]; float u[4], v_[4]; } SubCtx;
static SubCtx s_sub;
static struct { uint64_t calls, ctx, corners, tagged, unplaced; } s_subs;
static const uint32_t k_xy[4] = {8, 0x14, 0x20, 0x2C}, k_uv[4] = {0xC, 0x18, 0x24, 0x30};
static int sat_word(uint32_t w) {
    const int32_t x = (int32_t)(w << 21) >> 21, y = (int32_t)(w << 5) >> 21;
    return x == -1024 || x == 1023 || y == -1024 || y == 1023;
}
static void sub_call(struct CPUState* cpu, uint32_t a) { /* jal 0x8001FECC / 0x80021588, a0 = source packet */
    (void)a;
    s_sub.ok = 0;
    if (!on()) return;
    s_subs.calls++;
    const uint32_t a0 = cpu->gpr[4];
    SubCtx c;
    memset(&c, 0, sizeof c);
    c.quad = (psx_mod_read_word(a0 + 4) >> 24 & 8) != 0;
    for (int k = 0; k < (c.quad ? 4 : 3); k++) {
        if (!bound(a0 + k_xy[k], psx_mod_read_word(a0 + k_xy[k]), &c.v[k])) return;
        const uint16_t t = psx_mod_read_half(a0 + k_uv[k]);
        c.u[k] = (float)(t & 0xFF);
        c.v_[k] = (float)(t >> 8);
    }
    c.ok = 1;
    s_sub = c;
    s_subs.ctx++;
}
/* Weights of a sub-quad corner on the source corners, from its texture coordinates: the 2^d lattice (d = 1..3)
 * for a quad (corners 0 1 / 2 3), corners, edge midpoints and centre for a triangle. 0 if not unique. */
static int sub_weights(float u, float v, float w[4]) {
    const SubCtx* c = &s_sub;
    if (c->quad) {
        for (int d = 1; d <= 3; d++) {
            const int n = 1 << d;
            float best = 1e9f, second = 1e9f, bw[4] = {0, 0, 0, 0};
            for (int i = 0; i <= n; i++)
                for (int j = 0; j <= n; j++) {
                    const float s = (float)i / n, t = (float)j / n;
                    const float cw[4] = {(1 - s) * (1 - t), s * (1 - t), (1 - s) * t, s * t};
                    const float eu = cw[0] * c->u[0] + cw[1] * c->u[1] + cw[2] * c->u[2] + cw[3] * c->u[3];
                    const float ev = cw[0] * c->v_[0] + cw[1] * c->v_[1] + cw[2] * c->v_[2] + cw[3] * c->v_[3];
                    const float e = fabsf(eu - u) + fabsf(ev - v);
                    if (e < best) { second = best; best = e; memcpy(bw, cw, sizeof bw); }
                    else if (e < second) second = e;
                }
            if (best <= 1.0f + 0.5f * d && second >= best + 1.0f) { memcpy(w, bw, sizeof bw); return 1; }
        }
        return 0;
    }
    static const float tw[7][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {.5f, .5f, 0, 0}, {0, .5f, .5f, 0},
                                   {.5f, 0, .5f, 0}, {1 / 3.f, 1 / 3.f, 1 / 3.f, 0}};
    float best = 1e9f, second = 1e9f;
    int bi = -1;
    for (int i = 0; i < 7; i++) {
        const float eu = tw[i][0] * c->u[0] + tw[i][1] * c->u[1] + tw[i][2] * c->u[2];
        const float ev = tw[i][0] * c->v_[0] + tw[i][1] * c->v_[1] + tw[i][2] * c->v_[2];
        const float e = fabsf(eu - u) + fabsf(ev - v);
        if (e < best) { second = best; best = e; bi = i; }
        else if (e < second) second = e;
    }
    if (bi < 0 || best > 1.5f || second < best + 1.0f) return 0;
    memcpy(w, tw[bi], sizeof tw[bi]);
    return 1;
}
static void sub_link(struct CPUState* cpu, uint32_t a) { /* sw s3,(a1): sub-quad s3 complete */
    (void)a;
    if (!on() || !s_sub.ok) return;
    const uint32_t s3 = cpu->gpr[19];
    /* The game builds a midpoint as A + ((B - A) >> 1) with a rounding nudge, so two sibling sub-quads put a point
     * they share up to 2 px apart: a new corner's tag includes its sub-quad (the places of its four corners). */
    float wa[4][4];
    int placed[4];
    uint64_t sib = 0x51;
    for (int i = 0; i < 4; i++) {
        const uint16_t tuv = psx_mod_read_half(s3 + k_uv[i]);
        placed[i] = sub_weights((float)(tuv & 0xFF), (float)(tuv >> 8), wa[i]);
        for (int j = 0; j < 4; j++) sib = mix(sib, placed[i] ? (uint64_t)lroundf(wa[i][j] * 256.0f) : 0x1FF);
    }
    for (int i = 0; i < 4; i++) {
        s_subs.corners++;
        const uint32_t addr = s3 + k_xy[i], word = psx_mod_read_word(addr);
        const float* w = wa[i];
        if (!placed[i]) { s_subs.unplaced++; continue; }
        SrcV d;
        memset(&d, 0, sizeof d);
        int corner = -1, near = sat_word(word), world = 1;
        uint64_t tok = 0x5B;
        float z = 0, hx = 0, hy = 0;
        for (int j = 0; j < 4; j++) {
            if (w[j] <= 0) continue;
            const SrcV* v = &s_sub.v[j];
            if (w[j] >= 0.999f) corner = j;
            if (!v->world) world = 0;
            if (v->p.z < v->nz) near = 1;
            if (v->nz > d.nz) d.nz = v->nz;
            tok = mix(mix(tok, v->tok), (uint64_t)lroundf(w[j] * 256.0f)); /* in corner order: one path per tag (two
                                * polygons round a shared point differently) */
            z += w[j] * v->p.z;
            hx += w[j] * v->p.x;
            hy += w[j] * v->p.y;
        }
        if (corner < 0) tok = mix(tok, sib);
        if (corner < 0 && s_nderiv < DERIV_CAP) {
            Deriv* dv = &s_deriv[s_nderiv++];
            dv->tok = tok;
            dv->homog = (uint8_t)near;
            for (int j = 0; j < 4; j++) {
                dv->par[j] = w[j] > 0 ? s_sub.v[j].tok : 0;
                dv->w[j] = w[j] > 0 ? w[j] : 0;
            }
        }
        d.world = (uint8_t)world;
        if (corner >= 0) d = s_sub.v[corner]; /* a source corner: the same vertex as its neighbours' */
        else if (near) { d.tok = tok; d.p.x = hx; d.p.y = hy; d.p.z = z; }
        else {
            d.tok = tok;
            d.p.z = z;
            d.p.x = (float)((int32_t)(word << 21) >> 21) * z;
            d.p.y = (float)((int32_t)(word << 5) >> 21) * z;
            d.affine = 1;
        }
        bind(addr, &d);
        s_subs.tagged++;
    }
}

/* ------------------------------------------------------------------------------------------------------------ */
/* Frame records: every primitive of one frame, as triangles                                                     */

#define SLOTS 6
#define MAX_TRIS 24576
#define MAP_BITS 16
#define MAP_SIZE (1u << MAP_BITS)

typedef struct {
    PsxPresentationMaterial m; /* clip is relative to the draw area's origin; texture_version set at render */
    int16_t dx, dy;            /* screen -> area-relative: draw offset minus area origin */
    int16_t ax, ay;            /* draw area origin (selects the frame's buffer) */
    uint8_t proj;              /* bit k: vertex k has a projection */
    uint8_t textured;
    uint8_t list, kind;        /* the frame's list it came from (submission order); 1 polygon 2 rect 3 line 4 fill */
    uint16_t pkt;              /* packet index within its list */
    uint8_t skip;              /* debug: kept for the probe only (the GPU rejects it) */
    float near_z;              /* the vertices' projection near plane (0: none): nearer vertices are clipped */
    uint8_t affine;            /* has a screen-space subdivision vertex: textured affinely, as the native frame */
    uint8_t world;             /* bit k: vertex k is static level geometry */
    uint8_t gpu_clip;          /* the GPU clips this packet at the near plane (gpu.c native_wide_projective_draw) */
    uint8_t sat;               /* a vertex word saturated or the packet is oversize: the GPU draws it from the
                                * projection, clipped at the near plane and without the size limit */
    uint8_t far;               /* bit k: the GPU draws vertex k away from its projection (near the camera without
                                * geometry correction: the hardware's clamped division) */
    float gx[3], gy[3];        /* where the GPU draws each vertex (pre-offset screen; precise or the word) */
    uint8_t band;              /* widescreen: a candidate full-width bar/fill, widened like the native renderer */
    int16_t sx[3], sy[3];      /* native screen positions (pre-offset; absolute VRAM for fills, see dx/dy) */
    P3 p[3];                   /* homogeneous projection: x/z, y/z in screen pixels */
    uint64_t tok[3];
    uint8_t u[3], v[3];
    uint32_t rgb[3];
    int16_t rx, ry, ru, rv;    /* rectangles: top-left position and texel, for continuous u/v */
} Tri;
typedef struct {
    _Atomic uint64_t seq;      /* frame number; changes when the slot is reused */
    uint32_t ntris, dropped, unsupported;
    int16_t ax, ay;            /* the frame's buffer: draw area holding most triangles */
    uint8_t main_list;         /* the list holding most projected triangles (the 3D scene; SF3: list 3) */
    uint64_t texture;          /* VRAM snapshot version, set on the render thread */
    uint32_t tok_verts, proj_verts, ambiguous, staged;
    uint32_t n_check, n_set, n_semi, n_flat, n_breaks; /* material mix, and how often batching would break */
    Tri tris[MAX_TRIS];
    uint64_t key[MAP_SIZE];
    P3 val[MAP_SIZE];
    uint8_t amb[MAP_SIZE];
    float gx[MAP_SIZE], gy[MAP_SIZE]; /* drawn position of the token (NAN: transformed, not drawn) */
    Deriv dv[DERIV_CAP * 2];   /* the frame's subdivision corners by token (open addressing; tok 0 = free) */
} Rec;

static Rec* s_rec;              /* SLOTS records, allocated at activation */
static uint64_t s_seq = 1;      /* the frame being captured (emulation thread) */
static Rec* s_fill;             /* its record */
static _Atomic uint64_t s_rt_latest; /* newest frame whose snapshot completed, in render-thread order */
static uint64_t s_release[SLOTS];    /* render thread: texture version to release when the slot is reused */

/* GPU state while walking (emulation thread; persists across lists like the GPU's own). */
static uint32_t s_e1, s_e2, s_e3, s_e4, s_e5, s_e6;

static uint32_t s_last_unsupported;
static uint8_t s_list_cur, s_kind_cur; /* list index within the frame, primitive kind being parsed */
static uint16_t s_pkt_cur;
static uint32_t s_fills, s_fill_last[3]; /* debug: fills walked, the last one's words */
static uint64_t s_copy[8];
static uint32_t s_ncopy, s_copy_wh;
static int32_t sext11(uint32_t v) { return (int32_t)(v << 21) >> 21; }

static Rec* rec_begin(void) {
    Rec* r = &s_rec[s_seq % SLOTS];
    atomic_store(&r->seq, 0); /* invalid while filling */
    r->ntris = r->dropped = r->unsupported = 0;
    r->tok_verts = r->proj_verts = r->ambiguous = 0;
    return r;
}

static void area_of(int16_t* ax, int16_t* ay) {
    *ax = (int16_t)(s_e3 & 0x3FF);
    *ay = (int16_t)((s_e3 >> 10) & 0x1FF);
}
static void clip_of(Tri* t) {
    t->m.clip[0] = (int16_t)((s_e3 & 0x3FF) - t->ax);
    t->m.clip[1] = (int16_t)(((s_e3 >> 10) & 0x1FF) - t->ay);
    t->m.clip[2] = (int16_t)((s_e4 & 0x3FF) - t->ax);
    t->m.clip[3] = (int16_t)(((s_e4 >> 10) & 0x1FF) - t->ay);
}
static Tri* new_tri(void) {
    if (!s_fill || s_fill->ntris >= MAX_TRIS) {
        if (s_fill) s_fill->unsupported++;
        return NULL;
    }
    Tri* t = &s_fill->tris[s_fill->ntris++];
    memset(t, 0, sizeof *t);
    t->list = s_list_cur;
    t->kind = s_kind_cur;
    t->pkt = s_pkt_cur;
    area_of(&t->ax, &t->ay);
    t->dx = (int16_t)(sext11(s_e5) - t->ax);
    t->dy = (int16_t)(sext11(s_e5 >> 11) - t->ay);
    clip_of(t);
    t->m.semi = -1;
    t->m.texture_window = s_e2 & 0xFFFFFu;
    if (s_e6 & 1) t->m.flags |= PSX_PRESENTATION_MASK_SET;
    if (s_e6 & 2) t->m.flags |= PSX_PRESENTATION_MASK_CHECK;
    return t;
}
/* Where the GPU draws a projected vertex this frame: its PGXP position (character modes snap or shift it; the
 * seam clamp may keep the integer) and the weld (gpu.c pgxp_weld_vertex: corrected vertices the PS1 draws at the
 * same integer position share the first one's position, so separately transformed parts meet). The in-betweens
 * must start and end on exactly that shape, or a character's shape changes between the game's frames and its
 * in-betweens (faces split, parts wobble). A position more than 2 px from the projection (near-plane vertices,
 * saturated words) keeps the projection: the in-between clips those itself. */
#define WELD_CAP 4096u
typedef struct { uint32_t key, frame; float x, y; } WeldSlot;
static WeldSlot s_weld[WELD_CAP];
static struct { uint64_t verts, moved, far, welded; } s_nat;
int gpu_pgxp_weld_enabled(uint64_t* hits); /* gpu.h */
static int s_native_on = 1; /* debug: mod_cmd sf3_scene n0/n1 */
static void native_position(Tri* t, int k, uint32_t addr, uint32_t word, P3* p) {
    const int ix = t->sx[k], iy = t->sy[k];
    int32_t x16 = ix * 65536, y16 = iy * 65536;
    const int src = gte_geometry_correction_enabled() ? pgxp_peek_precise_vertex(addr, word, ix, iy, &x16, &y16) : 0;
    float x = (float)x16 / 65536.0f, y = (float)y16 / 65536.0f;
    if (src && gpu_pgxp_weld_enabled(NULL)) {
        const int vx = ix + t->dx + t->ax, vy = iy + t->dy + t->ay; /* the GPU's key: with the draw offset */
        const uint32_t key = (uint32_t)(uint16_t)vx | ((uint32_t)(uint16_t)vy << 16), frame = (uint32_t)s_seq;
        const uint32_t h = (key * 2654435761u) >> 20;
        for (uint32_t n = 0; n < 16; n++) {
            WeldSlot* w = &s_weld[(h + n) & (WELD_CAP - 1)];
            if (w->frame != frame) { w->frame = frame; w->key = key; w->x = x; w->y = y; break; }
            if (w->key != key) continue;
            if ((w->x != x || w->y != y) && fabsf(w->x - x) < 1.0f && fabsf(w->y - y) < 1.0f) {
                x = w->x; y = w->y;
                s_nat.welded++;
            }
            break;
        }
    }
    t->gx[k] = x;
    t->gy[k] = y;
    if (p->z <= 0.5f) { t->far |= (uint8_t)(1u << k); return; }
    const float ex = p->x / p->z, ey = p->y / p->z;
    if (fabsf(x - ex) > 2.0f || fabsf(y - ey) > 2.0f) {
        t->far |= (uint8_t)(1u << k);
        s_nat.far++;
        return;
    }
    if (!s_native_on) return;
    s_nat.verts++;
    if (fabsf(x - ex) > 0.01f || fabsf(y - ey) > 0.01f) s_nat.moved++;
    p->x = x * p->z;
    p->y = y * p->z;
}

static void vertex(Tri* t, int k, uint32_t word, uint32_t addr, uint32_t rgb, uint32_t uv) {
    t->sx[k] = (int16_t)sext11(word);
    t->sy[k] = (int16_t)sext11(word >> 16);
    t->gx[k] = (float)t->sx[k];
    t->gy[k] = (float)t->sy[k];
    t->rgb[k] = rgb & 0xFFFFFFu;
    t->u[k] = (uint8_t)uv;
    t->v[k] = (uint8_t)(uv >> 8);
    if (addr) {
        SrcV b;
        PGXPProjection p;
        if (bound(addr, word, &b)) {
            t->p[k] = b.p;
            if (b.nz > t->near_z) t->near_z = b.nz;
            if (b.affine) t->affine = 1;
            if (b.world) t->world |= (uint8_t)(1u << k);
            native_position(t, k, addr, word, &t->p[k]);
            t->tok[k] = b.tok;
            t->proj |= (uint8_t)(1u << k);
            s_fill->proj_verts++;
            s_fill->tok_verts++;
        } else if (pgxp_load_projection(addr, word, &p) && fabsf(p.z) > 0.01f) {
            t->p[k].x = p.x;
            t->p[k].y = p.y;
            t->p[k].z = p.z;
            if (p.near_z > t->near_z) t->near_z = p.near_z;
            native_position(t, k, addr, word, &t->p[k]);
            t->proj |= (uint8_t)(1u << k);
            s_fill->proj_verts++;
        }
    }
}

/* The PS1 GPU skips a triangle wider than 1023 or taller than 511 pixels (each half of a quad on its own). */
static int oversize(const Tri* t) {
    int lo_x = t->sx[0], hi_x = t->sx[0], lo_y = t->sy[0], hi_y = t->sy[0];
    for (int k = 1; k < 3; k++) {
        if (t->sx[k] < lo_x) lo_x = t->sx[k];
        if (t->sx[k] > hi_x) hi_x = t->sx[k];
        if (t->sy[k] < lo_y) lo_y = t->sy[k];
        if (t->sy[k] > hi_y) hi_y = t->sy[k];
    }
    return hi_x - lo_x > 1023 || hi_y - lo_y > 511;
}

/* One polygon command (GP0 0x20-0x3F) at w[0..], word addresses a[0..]. */
static void polygon(const uint32_t* w, const uint32_t* a) {
    const uint32_t cmd = w[0] >> 24;
    const int nv = (cmd & 8) ? 4 : 3, tex = (cmd >> 2) & 1, gour = (cmd >> 4) & 1;
    uint32_t col[4], xy[4], xya[4], uv[4] = {0, 0, 0, 0};
    int i = 1;
    col[0] = w[0];
    for (int v = 0; v < nv; v++) {
        if (gour && v) col[v] = w[i++];
        else if (!gour) col[v] = w[0];
        xy[v] = w[i];
        xya[v] = a[i];
        i++;
        if (tex) uv[v] = w[i++];
    }
    uint16_t tpage = (uint16_t)(s_e1 & 0x9FF);
    if (tex) {
        tpage = (uint16_t)(uv[1] >> 16);
        s_e1 = (s_e1 & ~0x9FFu) | (tpage & 0x9FFu);
    }
    static const int tris[2][3] = {{0, 1, 2}, {1, 2, 3}};
    /* Native-wide widens an axis-aligned flat quad spanning the display (fades, letterbox bars; gpu.c
     * gp0_exec_mono_quad): mark it, the extent test needs the display size (render_pair). */
    /* With the near-clip mod the GPU draws a packet from its projection (clipped at the near plane, no size limit)
     * when a vertex word saturated or the packet exceeds the size limit; otherwise it draws the words (or their
     * precise positions), however near a vertex is. */
    int sat = 0;
    int32_t pxs[4], pys[4];
    for (int v = 0; v < nv; v++) {
        sat |= sat_word(xy[v]);
        pxs[v] = sext11(xy[v]);
        pys[v] = sext11(xy[v] >> 16);
    }
    if (psx_mod_near_clip_enabled() && tex &&
        (psx_gpu_triangle_oversize(pxs, pys, 0, 1, 2) || (nv == 4 && psx_gpu_triangle_oversize(pxs, pys, 1, 2, 3))))
        sat = 1;
    const uint8_t gpu_clip = (uint8_t)(!psx_mod_near_clip_enabled() || sat);
    int band = 0;
    if (nv == 4 && !tex && !gour) {
        const int x0 = sext11(xy[0]), x1 = sext11(xy[1]), x2 = sext11(xy[2]), x3 = sext11(xy[3]);
        const int y0 = sext11(xy[0] >> 16), y1 = sext11(xy[1] >> 16), y2 = sext11(xy[2] >> 16),
                  y3 = sext11(xy[3] >> 16);
        band = x0 == x2 && x1 == x3 && y0 == y1 && y2 == y3 && x1 > x0 && y2 > y0;
    }
    for (int q = 0; q < (nv == 4 ? 2 : 1); q++) {
        Tri* t = new_tri();
        if (!t) return;
        t->band = (uint8_t)band;
        t->gpu_clip = gpu_clip;
        t->sat = (uint8_t)sat;
        if (tex) {
            t->textured = 1;
            t->m.flags |= PSX_PRESENTATION_TEXTURED;
            if (cmd & 1) t->m.flags |= PSX_PRESENTATION_RAW_TEXTURE;
            t->m.texpage = tpage;
            t->m.clut_x = (uint16_t)(((uv[0] >> 16) & 0x3F) * 16);
            t->m.clut_y = (uint16_t)((uv[0] >> 22) & 0x1FF);
        }
        if (cmd & 2) t->m.semi = (int16_t)(((tex ? tpage : s_e1) >> 5) & 3);
        if ((s_e1 & 0x200) && !(tex && (cmd & 1)) && (gour || tex)) t->m.flags |= PSX_PRESENTATION_DITHER;
        for (int k = 0; k < 3; k++) {
            const int v = tris[q][k];
            vertex(t, k, xy[v], xya[v], col[v], uv[v]);
        }
        if (oversize(t)) t->skip = 1; /* the GPU skips it */
    }
}

static void rect_tris(int x, int y, int w, int h, int u0, int v0, uint32_t rgb, int tex, uint32_t cmd,
                      uint16_t clut) {
    for (int q = 0; q < 2; q++) {
        Tri* t = new_tri();
        if (!t) return;
        const int xs[2][3] = {{x, x + w, x}, {x + w, x, x + w}}, ys[2][3] = {{y, y, y + h}, {y, y + h, y + h}};
        for (int k = 0; k < 3; k++) {
            t->sx[k] = (int16_t)xs[q][k];
            t->sy[k] = (int16_t)ys[q][k];
            t->rgb[k] = rgb & 0xFFFFFFu;
            t->u[k] = (uint8_t)(u0 + (xs[q][k] - x)); /* wraps like the GPU; limits below */
            t->v[k] = (uint8_t)(v0 + (ys[q][k] - y));
        }
        t->band = (uint8_t)(!tex ? 2 : 0); /* gp0_exec_mono_rect: widened when it covers the display */
        t->rx = (int16_t)x;
        t->ry = (int16_t)y;
        t->ru = (int16_t)u0;
        t->rv = (int16_t)v0;
        if (tex) {
            t->textured = 2; /* rect: limits from its own extent */
            t->m.flags |= PSX_PRESENTATION_TEXTURED;
            if (cmd & 1) t->m.flags |= PSX_PRESENTATION_RAW_TEXTURE;
            t->m.texpage = (uint16_t)(s_e1 & 0x9FF);
            t->m.clut_x = (uint16_t)((clut & 0x3F) * 16);
            t->m.clut_y = (uint16_t)((clut >> 6) & 0x1FF);
            const int lo_u = u0, hi_u = u0 + w - 1, lo_v = v0, hi_v = v0 + h - 1;
            t->m.uv_limits[0] = (uint16_t)((lo_u >> 8) == (hi_u >> 8) ? (lo_u & 255) : 0);
            t->m.uv_limits[2] = (uint16_t)((lo_u >> 8) == (hi_u >> 8) ? (hi_u & 255) : 255);
            t->m.uv_limits[1] = (uint16_t)((lo_v >> 8) == (hi_v >> 8) ? (lo_v & 255) : 0);
            t->m.uv_limits[3] = (uint16_t)((lo_v >> 8) == (hi_v >> 8) ? (hi_v & 255) : 255);
        }
        if (cmd & 2) t->m.semi = (int16_t)((s_e1 >> 5) & 3);
    }
}

/* A line as a 1-pixel-wide quad along its major axis, both end points included like the GPU's. */
static void line(uint32_t p0, uint32_t p1, uint32_t c0, uint32_t c1, uint32_t cmd, int gour) {
    const int x0 = sext11(p0), y0 = sext11(p0 >> 16), x1 = sext11(p1), y1 = sext11(p1 >> 16);
    if (abs(x1 - x0) > 1023 || abs(y1 - y0) > 511) return; /* the GPU skips it */
    const int xmajor = abs(x1 - x0) >= abs(y1 - y0);
    const int ex = xmajor ? (x1 >= x0 ? 1 : -1) : 0, ey = xmajor ? 0 : (y1 >= y0 ? 1 : -1);
    const int ax = x0 < x1 || !xmajor ? 0 : 1, ay = y0 < y1 || xmajor ? 0 : 1;
    /* Corners: start, end (+1 along the major axis), each widened by one pixel across it. */
    const int sx0 = x0 + (ex < 0 ? 1 : 0) - (xmajor ? 0 : 0), sy0 = y0 + (ey < 0 ? 1 : 0);
    const int sx1 = x1 + (ex > 0 ? 1 : 0), sy1 = y1 + (ey > 0 ? 1 : 0);
    (void)ax; (void)ay;
    const int wx = xmajor ? 0 : 1, wy = xmajor ? 1 : 0;
    const int qx[4] = {sx0, sx1, sx0 + wx, sx1 + wx}, qy[4] = {sy0, sy1, sy0 + wy, sy1 + wy};
    const uint32_t qc[4] = {c0, c1, c0, c1};
    static const int tris[2][3] = {{0, 1, 2}, {1, 2, 3}};
    for (int q = 0; q < 2; q++) {
        Tri* t = new_tri();
        if (!t) return;
        if (cmd & 2) t->m.semi = (int16_t)((s_e1 >> 5) & 3);
        if (gour && (s_e1 & 0x200)) t->m.flags |= PSX_PRESENTATION_DITHER;
        for (int k = 0; k < 3; k++) {
            const int v = tris[q][k];
            t->sx[k] = (int16_t)qx[v];
            t->sy[k] = (int16_t)qy[v];
            t->rgb[k] = qc[v] & 0xFFFFFFu;
        }
    }
}

/* Parse one packet's GP0 words. Returns 0 on a command this stage cannot present. */
static int packet(const uint32_t* w, const uint32_t* a, uint32_t n) {
    uint32_t i = 0;
    while (i < n) {
        const uint32_t cmd = w[i] >> 24, left = n - i;
        if (cmd >= 0x20 && cmd < 0x40) {
            const int nv = (cmd & 8) ? 4 : 3, tex = (cmd >> 2) & 1, gour = (cmd >> 4) & 1;
            const uint32_t need = 1u + (uint32_t)(nv * (1 + tex) + (gour ? nv - 1 : 0));
            if (left < need) return 0;
            s_kind_cur = 1;
            polygon(w + i, a + i);
            i += need;
        } else if (cmd >= 0x60 && cmd < 0x80) {
            const int size = (cmd >> 3) & 3, tex = (cmd >> 2) & 1;
            const uint32_t need = 2u + (uint32_t)tex + (size == 0 ? 1u : 0u);
            if (left < need) return 0;
            const uint32_t xy = w[i + 1], uv = tex ? w[i + 2] : 0;
            int rw = 1, rh = 1;
            if (size == 0) { rw = (int)(w[i + 2 + tex] & 0x3FF); rh = (int)((w[i + 2 + tex] >> 16) & 0x1FF); }
            else if (size == 2) rw = rh = 8;
            else if (size == 3) rw = rh = 16;
            if (s_e1 & 0x3000) return 0; /* flipped rectangles */
            s_kind_cur = 2;
            if (rw && rh)
                rect_tris(sext11(xy), sext11(xy >> 16), rw, rh, (int)(uv & 255), (int)((uv >> 8) & 255), w[i],
                          tex, cmd, (uint16_t)(uv >> 16));
            i += need;
        } else if (cmd >= 0x40 && cmd < 0x60) {
            const int gour = (cmd >> 4) & 1, poly = (cmd >> 3) & 1;
            s_kind_cur = 3;
            uint32_t c0 = w[i], p0 = w[i + 1];
            i += 2;
            for (int seg = 0; ; seg++) {
                if (i >= n) return poly ? 1 : 0; /* a polyline may end with the packet */
                if (poly && seg && (w[i] & 0xF000F000u) == 0x50005000u) { i++; break; }
                uint32_t c1 = c0;
                if (gour) { c1 = w[i++]; if (i >= n) return 0; }
                const uint32_t p1 = w[i++];
                line(p0, p1, c0, c1, cmd, gour);
                c0 = c1;
                p0 = p1;
                if (!poly) break;
            }
        } else if (cmd == 0x02) {
            if (left < 3) return 0;
            s_fills++;
            s_kind_cur = 4;
            s_fill_last[0] = w[i]; s_fill_last[1] = w[i + 1]; s_fill_last[2] = w[i + 2];
            const int x = (int)(w[i + 1] & 0x3F0), y = (int)((w[i + 1] >> 16) & 0x1FF);
            const int fw = (int)(((w[i + 2] & 0x3FF) + 15) & ~15u), fh = (int)((w[i + 2] >> 16) & 0x1FF);
            for (int q = 0; q < 2 && fw && fh; q++) {
                Tri* t = new_tri();
                if (!t) return 0;
                t->dx = (int16_t)-t->ax; /* fills address VRAM directly: no offset, no draw area */
                t->dy = (int16_t)-t->ay;
                t->m.clip[0] = (int16_t)(x - t->ax);
                t->m.clip[1] = (int16_t)(y - t->ay);
                t->m.clip[2] = (int16_t)(x + fw - 1 - t->ax);
                t->m.clip[3] = (int16_t)(y + fh - 1 - t->ay);
                t->m.flags = 0;
                t->band = 3; /* a clear of the whole frame fills the wide surface too (glb_wide_clear) */
                const int xs[2][3] = {{x, x + fw, x}, {x + fw, x, x + fw}};
                const int ys[2][3] = {{y, y, y + fh}, {y, y + fh, y + fh}};
                for (int k = 0; k < 3; k++) {
                    t->sx[k] = (int16_t)xs[q][k];
                    t->sy[k] = (int16_t)ys[q][k];
                    t->rgb[k] = w[i] & 0xFFFFFFu;
                }
            }
            i += 3;
        } else if (cmd == 0x80) { /* VRAM copy: a texture side effect unless it writes into the frame's area */
            if (left < 4) return 0;
            const uint32_t dx = w[i + 2] & 0x3FF, dy = (w[i + 2] >> 16) & 0x1FF;
            const uint32_t cw = w[i + 3] & 0x3FF, ch = (w[i + 3] >> 16) & 0x1FF;
            s_copy[s_ncopy++ % 8] = (uint64_t)w[i + 1] | (uint64_t)w[i + 2] << 32;
            s_copy_wh = w[i + 3];
            const uint32_t x1 = s_e3 & 0x3FF, y1 = (s_e3 >> 10) & 0x1FF, x2 = s_e4 & 0x3FF, y2 = (s_e4 >> 10) & 0x1FF;
            if (w[i + 1] != w[i + 2] && dx <= x2 && dx + cw > x1 && dy <= y2 && dy + ch > y1) {
                s_last_unsupported = cmd; /* src == dst: a no-op the game uses as a sync */
                return 0;
            }
            i += 4;
        } else if (cmd == 0xE1) { s_e1 = w[i++]; }
        else if (cmd == 0xE2) { s_e2 = w[i++]; }
        else if (cmd == 0xE3) { s_e3 = w[i++]; }
        else if (cmd == 0xE4) { s_e4 = w[i++]; }
        else if (cmd == 0xE5) { s_e5 = w[i++]; }
        else if (cmd == 0xE6) { s_e6 = w[i++]; }
        else if (cmd == 0x00 || cmd == 0x01 || (cmd >= 0x03 && cmd < 0x20) || (cmd >= 0xE0 && cmd < 0xF0)) i++;
        else { s_last_unsupported = cmd; return 0; } /* lines, VRAM copies/transfers */
    }
    return 1;
}

static struct { uint64_t lists, packets, unsupported_cmds; } s_walk;

static void ot_dma(struct CPUState* cpu, uint32_t a) {
    (void)a;
    if (!on() || !s_rec || !s_walk_on) return;
    if (!s_fill) s_fill = rec_begin();
    s_walk.lists++;
    uint32_t p = cpu->gpr[4] & 0x1FFFFCu;
    uint32_t w[256], wa[256];
    for (int guard = 0; guard < 65536 && p != 0xFFFFFCu && p < 0x200000u; guard++) {
        const uint32_t tag = psx_mod_read_word(0x80000000u | p), len = tag >> 24;
        if (len) {
            for (uint32_t k = 0; k < len && k < 256; k++) {
                wa[k] = 0x80000000u | (p + 4 * (k + 1));
                w[k] = psx_mod_read_word(wa[k]);
            }
            s_walk.packets++;
            if (len > 255 || !packet(w, wa, len)) { s_fill->unsupported++; s_walk.unsupported_cmds++; }
            s_pkt_cur++;
        }
        p = tag & 0xFFFFFCu;
    }
    if (s_list_cur < 255) s_list_cur++;
    s_pkt_cur = 0;
}

/* ------------------------------------------------------------------------------------------------------------ */
/* Sealing a frame (emulation thread) and its VRAM snapshot (render thread)                                     */

static uint32_t map_find(const Rec* r, uint64_t key) {
    uint32_t h = (uint32_t)(key ^ (key >> 32)) & (MAP_SIZE - 1);
    for (uint32_t n = 0; n < MAP_SIZE; n++, h = (h + 1) & (MAP_SIZE - 1))
        if (r->key[h] == key || !r->key[h]) return h;
    return MAP_SIZE;
}
static const Deriv* deriv_find(const Rec* r, uint64_t tok) {
    uint32_t h = (uint32_t)(tok ^ (tok >> 32)) & (DERIV_CAP * 2 - 1);
    for (uint32_t n = 0; n < DERIV_CAP * 2; n++, h = (h + 1) & (DERIV_CAP * 2 - 1)) {
        if (r->dv[h].tok == tok) return &r->dv[h];
        if (!r->dv[h].tok) return NULL;
    }
    return NULL;
}
static void seal(Rec* r) {
    /* The frame's buffer: the draw area holding the most triangles (the main list). */
    int16_t cand[4][2];
    uint32_t cnt[4] = {0, 0, 0, 0}, nc = 0;
    for (uint32_t i = 0; i < r->ntris; i++) {
        uint32_t c = 0;
        while (c < nc && !(cand[c][0] == r->tris[i].ax && cand[c][1] == r->tris[i].ay)) c++;
        if (c == nc && nc < 4) { cand[nc][0] = r->tris[i].ax; cand[nc][1] = r->tris[i].ay; nc++; }
        if (c < nc) cnt[c]++;
    }
    uint32_t best = 0;
    for (uint32_t c = 1; c < nc; c++) if (cnt[c] > cnt[best]) best = c;
    r->ax = nc ? cand[best][0] : 0;
    r->ay = nc ? cand[best][1] : 0;
    uint32_t per_list[32] = {0};
    for (uint32_t i = 0; i < r->ntris; i++)
        if (r->tris[i].proj == 7 && r->tris[i].list < 32) per_list[r->tris[i].list]++;
    r->main_list = 0;
    for (int l = 1; l < 32; l++)
        if (per_list[l] > per_list[r->main_list]) r->main_list = (uint8_t)l;
    r->n_check = r->n_set = r->n_semi = r->n_flat = r->n_breaks = 0;
    for (uint32_t i = 0; i < r->ntris; i++) {
        const PsxPresentationMaterial* m = &r->tris[i].m;
        r->n_check += (m->flags & PSX_PRESENTATION_MASK_CHECK) != 0;
        r->n_set += (m->flags & PSX_PRESENTATION_MASK_SET) != 0;
        r->n_semi += m->semi >= 0;
        r->n_flat += !(m->flags & PSX_PRESENTATION_TEXTURED);
        if (i && (m->semi >= 0 || !(m->flags & PSX_PRESENTATION_TEXTURED) ||
                  memcmp(m->clip, r->tris[i - 1].m.clip, sizeof m->clip))) r->n_breaks++;
    }
    memset(r->dv, 0, sizeof r->dv);
    for (uint32_t i = 0; i < s_nderiv; i++) {
        uint32_t h = (uint32_t)(s_deriv[i].tok ^ (s_deriv[i].tok >> 32)) & (DERIV_CAP * 2 - 1);
        while (r->dv[h].tok && r->dv[h].tok != s_deriv[i].tok) h = (h + 1) & (DERIV_CAP * 2 - 1);
        r->dv[h] = s_deriv[i];
    }
    memset(r->key, 0, sizeof r->key);
    for (uint32_t i = 0; i < r->ntris; i++) {
        const Tri* t = &r->tris[i];
        if (t->ax != r->ax || t->ay != r->ay) { r->dropped++; continue; }
        for (int k = 0; k < 3; k++) {
            if (!t->tok[k]) continue;
            const uint32_t h = map_find(r, t->tok[k]);
            if (h == MAP_SIZE) continue;
            if (!r->key[h]) {
                r->key[h] = t->tok[k]; r->val[h] = t->p[k]; r->amb[h] = 0;
                r->gx[h] = t->gx[k]; r->gy[h] = t->gy[k];
                continue;
            }
            const P3* o = &r->val[h];
            if (fabsf(o->x - t->p[k].x) > 0.01f * fabsf(o->z) + 1 || fabsf(o->z - t->p[k].z) > 1) {
                if (!r->amb[h]) r->ambiguous++;
                r->amb[h] = 1;
            }
        }
    }
    /* Then the vertices transformed but not drawn (amb 2: staged; a drawn vertex keeps its GPU position). */
    r->staged = 0;
    for (uint32_t i = 0; i < s_nstage; i++) {
        const SrcV* v = &s_stage[i];
        const uint32_t h = map_find(r, v->tok);
        if (h == MAP_SIZE) continue;
        if (!r->key[h]) {
            r->key[h] = v->tok; r->val[h] = v->p; r->amb[h] = 2; r->staged++;
            r->gx[h] = r->gy[h] = NAN;
            continue;
        }
        if (r->amb[h] != 2) continue;
        const P3* o = &r->val[h];
        if (fabsf(o->x - v->p.x) > 0.01f * fabsf(o->z) + 1 || fabsf(o->z - v->p.z) > 1) r->amb[h] = 1;
    }
}

static void snapshot_ready(void* user, uint64_t version) { /* render thread, in command order */
    const uint64_t seq = (uint64_t)(uintptr_t)user;
    Rec* r = &s_rec[seq % SLOTS];
    const uint32_t slot = (uint32_t)(seq % SLOTS);
    if (s_release[slot]) psx_presentation_gpu_release(s_release[slot]);
    s_release[slot] = version;
    if (atomic_load(&r->seq) != seq || !version) return;
    r->texture = version;
    atomic_store(&s_rt_latest, seq);
}

static struct { uint64_t frames, sealed, snap_refused; } s_cap;

static void frame_end(struct CPUState* cpu, uint32_t a) {
    (void)cpu;
    (void)a;
    if (!on() || !s_rec || !s_fill) { s_nstage = s_nderiv = 0; return; }
    Rec* r = s_fill;
    s_fill = NULL;
    s_list_cur = 0;
    s_pkt_cur = 0;
    s_cap.frames++;
    seal(r);
    s_nstage = s_nderiv = 0;
    r->texture = 0;
    atomic_store(&r->seq, s_seq);
    if (psx_presentation_gpu_snapshot_async(snapshot_ready, (void*)(uintptr_t)s_seq)) s_cap.sealed++;
    else s_cap.snap_refused++;
    s_seq++;
    if (++s_gen == 0) s_gen = 1;
}

/* ------------------------------------------------------------------------------------------------------------ */
/* Provider (render thread)                                                                                      */

static PsxPresentationTriangle* s_out_tri;
static uint8_t* s_out_fix; /* per output triangle: vertices to move with the motion field (bit k) */
static PsxPresentationMaterial* s_out_mat;
static int s_k, s_hold = 3, s_hold_count;
static struct {
    uint64_t calls, repeated, rendered, wide, near, fixed, kept, paired, pair_moved, no_pair, screen2d, wrong_area, unsupported, render_failed, cut;
    uint64_t verts, verts_lerped;
    uint64_t build_ns, gpu_ns, max_ns;
} s_pv;
/* Debug: how each vertex of a projected triangle was placed (L lerped, T tag missing from the older frame,
 * A ambiguous tag, P projection without tag, S screen position, H paired, X dropped), and mod_cmd sf3_scene hl1. */
static uint64_t s_how[9];
static int s_hl;
static int how_index(char c) {
    switch (c) { case 'L': return 0; case 'T': return 1; case 'A': return 2; case 'P': return 3; case 'S': return 4;
                 case 'H': return 5; case 'D': return 7; case 'R': return 8; default: return 6; }
}
static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void tri_limits(const Tri* t, int persp, PsxPresentationMaterial* m, float uv[3][2]) {
    int us[3], vs[3], lo_u = 255, hi_u = 0, lo_v = 255, hi_v = 0;
    for (int k = 0; k < 3; k++) {
        us[k] = t->u[k];
        vs[k] = t->v[k];
        if (us[k] < lo_u) lo_u = us[k];
        if (us[k] > hi_u) hi_u = us[k];
        if (vs[k] < lo_v) lo_v = vs[k];
        if (vs[k] > hi_v) hi_v = vs[k];
    }
    if (!persp) { /* affine: the native center-sampling compensation (gpu_uv.h) */
        const long dudx = -(long)(t->sy[1] - t->sy[0]) * us[2] - (long)(t->sy[2] - t->sy[1]) * us[0] -
                          (long)(t->sy[0] - t->sy[2]) * us[1];
        const long dvdx = -(long)(t->sy[1] - t->sy[0]) * vs[2] - (long)(t->sy[2] - t->sy[1]) * vs[0] -
                          (long)(t->sy[0] - t->sy[2]) * vs[1];
        const long dudy = (long)(t->sx[1] - t->sx[0]) * us[2] + (long)(t->sx[2] - t->sx[1]) * us[0] +
                          (long)(t->sx[0] - t->sx[2]) * us[1];
        const long dvdy = (long)(t->sx[1] - t->sx[0]) * vs[2] + (long)(t->sx[2] - t->sx[1]) * vs[0] +
                          (long)(t->sx[0] - t->sx[2]) * vs[1];
        const long area2 = (long)(t->sx[1] - t->sx[0]) * (t->sy[2] - t->sy[0]) -
                           (long)(t->sx[2] - t->sx[0]) * (t->sy[1] - t->sy[0]);
        long du = 0, dv = 0;
        if (area2) {
            du = dudx == 0 ? dudy : (dudy == 0 ? dudx : 0);
            dv = dvdx == 0 ? dvdy : (dvdy == 0 ? dvdx : 0);
            if (area2 < 0) { du = -du; dv = -dv; }
        }
        if (du > 0 && hi_u > lo_u) hi_u--;
        if (du < 0 && hi_u > lo_u) lo_u++;
        if (dv > 0 && hi_v > lo_v) hi_v--;
        if (dv < 0 && hi_v > lo_v) lo_v++;
        for (int k = 0; k < 3; k++) {
            uv[k][0] = (float)(us[k] + (du < 0));
            uv[k][1] = (float)(vs[k] + (dv < 0));
        }
    } else {
        for (int k = 0; k < 3; k++) { uv[k][0] = (float)us[k]; uv[k][1] = (float)vs[k]; }
    }
    m->uv_limits[0] = (uint16_t)lo_u;
    m->uv_limits[1] = (uint16_t)lo_v;
    m->uv_limits[2] = (uint16_t)hi_u;
    m->uv_limits[3] = (uint16_t)hi_v;
}

/* Does native-wide widen this full-width candidate (gpu.c: gp0_exec_mono_quad, gp0_exec_mono_rect, the fill's
 * gr_wide_clear)? Positions are pre-offset (sx) or area-relative (sx + dx); w, h the native display size. */
static int widened(const Tri* t, int w, int h) {
    int lo_x = t->sx[0], hi_x = t->sx[0], lo_y = t->sy[0], hi_y = t->sy[0];
    for (int k = 1; k < 3; k++) {
        if (t->sx[k] < lo_x) lo_x = t->sx[k];
        if (t->sx[k] > hi_x) hi_x = t->sx[k];
        if (t->sy[k] < lo_y) lo_y = t->sy[k];
        if (t->sy[k] > hi_y) hi_y = t->sy[k];
    }
    const int whole = lo_x <= 0 && hi_x >= w && lo_y <= 0 && hi_y >= h;
    if (t->band == 2) return whole;
    if (t->band == 3) return lo_x + t->dx == 0; /* a clear starting at the buffer's base */
    const int width = lo_x + t->dx <= 0 && hi_x + t->dx >= w;
    const int screen = width && lo_y + t->dy <= 0 && hi_y + t->dy >= h;
    return whole || screen || (width && t->m.semi < 0);
}

/* Debug: large dark untextured triangles of the last in-between frame (bbox, source flags). */
static struct { int n; struct { int x0, y0, x1, y1, band, proj, textured, semi, fill; uint32_t rgb; } e[8]; } s_dark;
static void note_dark(const Tri* t, const PsxPresentationTriangle* o) {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, bright = 0;
    for (int k = 0; k < 3; k++) {
        const PsxPresentationDrawVertex* v = &o->vertices[k];
        if (v->x < x0) x0 = v->x;
        if (v->x > x1) x1 = v->x;
        if (v->y < y0) y0 = v->y;
        if (v->y > y1) y1 = v->y;
        for (int c = 0; c < 3; c++) if (v->color[c] > bright) bright = v->color[c];
    }
    if (t->textured || bright > 0.06f || (x1 - x0) * (y1 - y0) < 400 || s_dark.n >= 8) return;
    s_dark.e[s_dark.n].x0 = (int)x0; s_dark.e[s_dark.n].y0 = (int)y0;
    s_dark.e[s_dark.n].x1 = (int)x1; s_dark.e[s_dark.n].y1 = (int)y1;
    s_dark.e[s_dark.n].band = t->band; s_dark.e[s_dark.n].proj = t->proj;
    s_dark.e[s_dark.n].textured = t->textured; s_dark.e[s_dark.n].semi = t->m.semi;
    s_dark.e[s_dark.n].fill = t->dx == -t->ax && t->band == 3;
    s_dark.e[s_dark.n].rgb = t->rgb[0];
    s_dark.n++;
}

/* Debug: triangles of the last in-between frame whose bbox holds a probe point (mod_cmd sf3_scene "probe X Y",
 * output columns/rows relative to the crop), with each vertex's source: L lerped, T token not in the old frame,
 * A ambiguous, P projection without token, S screen position. */
static int s_probe_x = -1, s_probe_y = -1;
static char s_dump_path[512];
static double s_alpha_override = -1; /* debug: mod_cmd sf3_scene "alpha A" (negative = off) */
static int s_dump_left, s_dump_n;
static struct { int n, total, moved; char e[12][320]; } s_hit;
static float s_old_xyz[3][3], s_new_xyz[3][3]; /* debug: the probe's per-vertex homogeneous old/new positions */
static int covers(const float* xs, const float* ys, float px, float py) {
    float sgn[3];
    for (int k = 0; k < 3; k++) {
        const int j = (k + 1) % 3;
        sgn[k] = (xs[j] - xs[k]) * (py - ys[k]) - (ys[j] - ys[k]) * (px - xs[k]);
    }
    return (sgn[0] >= 0 && sgn[1] >= 0 && sgn[2] >= 0) || (sgn[0] <= 0 && sgn[1] <= 0 && sgn[2] <= 0);
}
/* Hit when the point is inside the drawn triangle or inside it at the new frame's positions (where it should be
 * near): a triangle the lerp moved away still shows up. */
static void note_probe(const Tri* t, const PsxPresentationTriangle* o, const char* how, int oy, int ox) {
    if (s_probe_x < 0) return;
    const float px = (float)s_probe_x, py = (float)(s_probe_y + oy);
    float xs[3], ys[3], nx[3], ny[3];
    for (int k = 0; k < 3; k++) {
        xs[k] = o->vertices[k].x;
        ys[k] = o->vertices[k].y;
        const int pr = how[k] == 'L' || how[k] == 'D' || how[k] == 'R' || how[k] == 'T' || how[k] == 'A' || how[k] == 'P';
        nx[k] = pr ? s_new_xyz[k][0] / s_new_xyz[k][2] + t->dx + ox : xs[k];
        ny[k] = pr ? s_new_xyz[k][1] / s_new_xyz[k][2] + t->dy + oy : ys[k];
    }
    const int now = covers(xs, ys, px, py), then = covers(nx, ny, px, py);
    if (!now && !then) return;
    if (!now) s_hit.moved++;
    s_hit.total++;
    if (s_hit.n >= 12) return;
    snprintf(s_hit.e[s_hit.n++], 320, "%s%c%c%c b%d t%d nz%.0f g%d f%d s%d w[%d,%d %d,%d %d,%d] [%.0f,%.0f %.0f,%.0f %.0f,%.0f] old z %.0f %.0f %.0f "
             "x/z %.0f %.0f %.0f new z %.0f %.0f %.0f x/z %.0f %.0f %.0f", now ? "" : "MOVED ", how[0], how[1], how[2],
             t->band, t->textured, (double)t->near_z, t->gpu_clip, t->far, t->skip, t->sx[0], t->sy[0], t->sx[1], t->sy[1],
             t->sx[2], t->sy[2], o->vertices[0].x, o->vertices[0].y - oy, o->vertices[1].x,
             o->vertices[1].y - oy, o->vertices[2].x, o->vertices[2].y - oy,
             s_old_xyz[0][2], s_old_xyz[1][2], s_old_xyz[2][2],
             s_old_xyz[0][0] / s_old_xyz[0][2], s_old_xyz[1][0] / s_old_xyz[1][2], s_old_xyz[2][0] / s_old_xyz[2][2],
             s_new_xyz[0][2], s_new_xyz[1][2], s_new_xyz[2][2],
             s_new_xyz[0][0] / s_new_xyz[0][2], s_new_xyz[1][0] / s_new_xyz[1][2], s_new_xyz[2][0] / s_new_xyz[2][2]);
}

/* Screen motion field of one in-between frame. Vertices with no source in the older frame -- the game's own
 * near-plane clipping makes new vertices on the CPU each frame, new geometry has no old position -- would be drawn
 * at the newer frame's position beside interpolated neighbours, opening a gap of up to 2/3 of a frame's motion
 * (a dark bar where a wall meets the camera). Such vertices move like the interpolated ones around them: the
 * displacement (interpolated - newer) of interpolated vertices, averaged on a coarse grid over the output. */
#define FIELD_X 16
#define FIELD_Y 8
static struct { float x0, y0, cw, ch; float dx[FIELD_Y][FIELD_X], dy[FIELD_Y][FIELD_X], n[FIELD_Y][FIELD_X]; } s_field;
static void field_cell(float x, float y, int* cx, int* cy) {
    int i = (int)((x - s_field.x0) / s_field.cw), j = (int)((y - s_field.y0) / s_field.ch);
    *cx = i < 0 ? 0 : i >= FIELD_X ? FIELD_X - 1 : i;
    *cy = j < 0 ? 0 : j >= FIELD_Y ? FIELD_Y - 1 : j;
}
#define FIELD_MAX 48.0f  /* px: larger displacements come from vertices by the camera, not the view's motion */
static void field_add(float nx, float ny, float ix, float iy) {
    int i, j;
    const float w = s_field.cw * FIELD_X, h = s_field.ch * FIELD_Y;
    if (nx < s_field.x0 || nx >= s_field.x0 + w || ny < s_field.y0 || ny >= s_field.y0 + h) return;
    if (fabsf(ix - nx) > FIELD_MAX || fabsf(iy - ny) > FIELD_MAX) return;
    field_cell(nx, ny, &i, &j);
    s_field.dx[j][i] += ix - nx;
    s_field.dy[j][i] += iy - ny;
    s_field.n[j][i] += 1;
}
/* Averages; empty cells take their filled neighbours' mean, spreading outwards. 0 when nothing was interpolated. */
static int field_solve(void) {
    int filled = 0;
    for (int j = 0; j < FIELD_Y; j++)
        for (int i = 0; i < FIELD_X; i++)
            if (s_field.n[j][i] > 0) {
                s_field.dx[j][i] /= s_field.n[j][i];
                s_field.dy[j][i] /= s_field.n[j][i];
                s_field.n[j][i] = 1;
                filled++;
            }
    if (!filled) return 0;
    while (filled < FIELD_X * FIELD_Y) {
        float add[FIELD_Y][FIELD_X] = {{0}};
        for (int j = 0; j < FIELD_Y; j++)
            for (int i = 0; i < FIELD_X; i++) {
                if (s_field.n[j][i] > 0) continue;
                float sx = 0, sy = 0, c = 0;
                static const int nb[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                for (int q = 0; q < 4; q++) {
                    const int a = i + nb[q][0], b = j + nb[q][1];
                    if (a < 0 || b < 0 || a >= FIELD_X || b >= FIELD_Y || s_field.n[b][a] <= 0) continue;
                    sx += s_field.dx[b][a];
                    sy += s_field.dy[b][a];
                    c++;
                }
                if (c > 0) {
                    s_field.dx[j][i] = sx / c;
                    s_field.dy[j][i] = sy / c;
                    add[j][i] = 1;
                }
            }
        for (int j = 0; j < FIELD_Y; j++)
            for (int i = 0; i < FIELD_X; i++)
                if (add[j][i] > 0) {
                    s_field.n[j][i] = 1;
                    filled++;
                }
    }
    return 1;
}
/* Bilinear between cell centres, clamped to the grid. */
static void field_at(float x, float y, float* dx, float* dy) {
    float fx = (x - s_field.x0) / s_field.cw - 0.5f, fy = (y - s_field.y0) / s_field.ch - 0.5f;
    if (fx < 0) fx = 0;
    if (fy < 0) fy = 0;
    if (fx > FIELD_X - 1) fx = FIELD_X - 1;
    if (fy > FIELD_Y - 1) fy = FIELD_Y - 1;
    const int i = fx >= FIELD_X - 1 ? FIELD_X - 2 : (int)fx, j = fy >= FIELD_Y - 1 ? FIELD_Y - 2 : (int)fy;
    const float u = fx - (float)i, v = fy - (float)j;
    *dx = (s_field.dx[j][i] * (1 - u) + s_field.dx[j][i + 1] * u) * (1 - v) +
          (s_field.dx[j + 1][i] * (1 - u) + s_field.dx[j + 1][i + 1] * u) * v;
    *dy = (s_field.dy[j][i] * (1 - u) + s_field.dy[j][i + 1] * u) * (1 - v) +
          (s_field.dy[j + 1][i] * (1 - u) + s_field.dy[j + 1][i + 1] * u) * v;
}

/* Screen-space primitives (no projected vertex: the HUD, character blob shadows, wall pieces the game clipped at the
 * camera) have no tag. Their own motion comes from the same primitive in the older frame: same list, kind,
 * texture page, palette, texture coordinates and blending, at the nearest position within FIELD_MAX on every vertex.
 * A static HUD element pairs with itself and stays put; one that changed (a digit, a new marker) has no pair and is
 * drawn as the newer frame has it. */
#define PAIR_CANDIDATES 2048
static uint32_t s_cand[PAIR_CANDIDATES], s_ncand;
static int pairable(const Tri* t) { return !t->proj && t->kind != 4 && t->kind != 0; }
static void pair_index(const Rec* old) {
    s_ncand = 0;
    for (uint32_t i = 0; i < old->ntris && s_ncand < PAIR_CANDIDATES; i++) {
        const Tri* t = &old->tris[i];
        if (pairable(t) && !t->skip && t->ax == old->ax && t->ay == old->ay) s_cand[s_ncand++] = i;
    }
}
static int same_look(const Tri* a, const Tri* b) {
    if (a->list != b->list || a->kind != b->kind || a->textured != b->textured || a->m.semi != b->m.semi) return 0;
    if (!a->textured) return 1;
    if (a->m.texpage != b->m.texpage || a->m.clut_x != b->m.clut_x || a->m.clut_y != b->m.clut_y) return 0;
    for (int k = 0; k < 3; k++)
        if (a->u[k] != b->u[k] || a->v[k] != b->v[k]) return 0;
    return 1;
}
static const Tri* pair_old(const Rec* old, const Tri* t) {
    const Tri* best = NULL;
    int best_d = (int)FIELD_MAX + 1;
    for (uint32_t c = 0; c < s_ncand; c++) {
        const Tri* q = &old->tris[s_cand[c]];
        if (!same_look(t, q)) continue;
        int d = 0;
        for (int k = 0; k < 3 && d < best_d; k++) {
            const int ex = abs((t->sx[k] + t->dx) - (q->sx[k] + q->dx)), ey = abs((t->sy[k] + t->dy) - (q->sy[k] + q->dy));
            if (ex > d) d = ex;
            if (ey > d) d = ey;
        }
        if (d < best_d) {
            best_d = d;
            best = q;
            if (!d) break;
        }
    }
    return best;
}

/* A projected vertex in between: its tag's older position lerped to the newer one ('L'), or the newer one when the
 * older frame has no usable position (T: tag missing, A: ambiguous, P: no tag). */
/* A subdivision corner the older frame lacks, rebuilt there from its parents (Deriv): the mix of their screen
 * positions at their mixed depth, as the game builds it, or of their homogeneous positions by the camera. */
static int old_derived(const Rec* old, const Rec* nw, uint64_t tok, int depth, P3* out) {
    const uint32_t hh = map_find(old, tok);
    if (hh != MAP_SIZE && old->key[hh] == tok) {
        if (old->amb[hh] == 1) return 0;
        *out = old->val[hh];
        return 1;
    }
    const Deriv* d = depth < 8 ? deriv_find(nw, tok) : NULL;
    if (!d) return 0;
    P3 q[4];
    int homog = d->homog;
    for (int j = 0; j < 4; j++) {
        if (d->w[j] <= 0) continue;
        if (!old_derived(old, nw, d->par[j], depth + 1, &q[j])) return 0;
        if (q[j].z < 1.0f) homog = 1;
    }
    float z = 0, hx = 0, hy = 0, sx = 0, sy = 0;
    for (int j = 0; j < 4; j++) {
        if (d->w[j] <= 0) continue;
        z += d->w[j] * q[j].z;
        hx += d->w[j] * q[j].x;
        hy += d->w[j] * q[j].y;
        if (!homog) {
            sx += d->w[j] * q[j].x / q[j].z;
            sy += d->w[j] * q[j].y / q[j].z;
        }
    }
    out->z = z;
    out->x = homog ? hx : sx * z;
    out->y = homog ? hy : sy * z;
    return 1;
}
static struct { uint64_t tried, rebuilt; } s_der;

/* Level geometry the older frame never transformed (turning brings it in at the screen edge): its older position
 * follows from the camera's motion. The projection records are linear in view space (gte.cpp: x*z.. = OFX*z +
 * h*MAC1, OFY*z + h*MAC2, z), and level geometry is static, so between two frames every level vertex's older
 * record is one affine map of its newer one. The map is fitted, per frame pair, to the level vertices both frames
 * hold (weighted by 1/z, so the error is in screen pixels; one pass dropping the outliers: doors, lifts), and
 * applied to the level vertices that only the newer frame has. */
#define REP_SAMPLES 8192
#define REP_SCALE 1024.0
static struct { uint64_t old_seq, nw_seq; int ok, inv_ok; double m[3][4], inv[3][4]; uint32_t n; float median; } s_rep;
static struct { uint64_t fits, ok; } s_reps;
static P3 s_rep_a[REP_SAMPLES], s_rep_b[REP_SAMPLES]; /* newer, older */
static float s_rep_e[REP_SAMPLES];
static void rep_apply(const double m[3][4], const P3* p, P3* out) {
    const double q[4] = {p->x / REP_SCALE, p->y / REP_SCALE, p->z / REP_SCALE, 1.0};
    double r[3];
    for (int o = 0; o < 3; o++) r[o] = (m[o][0] * q[0] + m[o][1] * q[1] + m[o][2] * q[2] + m[o][3] * q[3]) * REP_SCALE;
    out->x = (float)r[0];
    out->y = (float)r[1];
    out->z = (float)r[2];
}
static int rep_solve(const uint8_t* use, uint32_t n, double m[3][4]) {
    double a[4][4] = {{0}}, b[3][4] = {{0}};
    uint32_t cnt = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!use[i]) continue;
        const double w = 1.0 / ((double)s_rep_a[i].z * s_rep_a[i].z / (REP_SCALE * REP_SCALE));
        const double q[4] = {s_rep_a[i].x / REP_SCALE, s_rep_a[i].y / REP_SCALE, s_rep_a[i].z / REP_SCALE, 1.0};
        const double t[3] = {s_rep_b[i].x / REP_SCALE, s_rep_b[i].y / REP_SCALE, s_rep_b[i].z / REP_SCALE};
        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 4; c++) a[r][c] += w * q[r] * q[c];
            for (int o = 0; o < 3; o++) b[o][r] += w * q[r] * t[o];
        }
        cnt++;
    }
    if (cnt < 32) return 0;
    /* Gauss-Jordan on [a | b^T] */
    double g[4][7];
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) g[r][c] = a[r][c];
        for (int o = 0; o < 3; o++) g[r][4 + o] = b[o][r];
    }
    for (int c = 0; c < 4; c++) {
        int piv = c;
        for (int r = c + 1; r < 4; r++) if (fabs(g[r][c]) > fabs(g[piv][c])) piv = r;
        if (fabs(g[piv][c]) < 1e-12) return 0;
        if (piv != c) for (int k = 0; k < 7; k++) { const double tmp = g[c][k]; g[c][k] = g[piv][k]; g[piv][k] = tmp; }
        const double d = g[c][c];
        for (int k = 0; k < 7; k++) g[c][k] /= d;
        for (int r = 0; r < 4; r++) {
            if (r == c || g[r][c] == 0) continue;
            const double f = g[r][c];
            for (int k = 0; k < 7; k++) g[r][k] -= f * g[c][k];
        }
    }
    for (int o = 0; o < 3; o++)
        for (int c = 0; c < 4; c++) m[o][c] = g[c][4 + o];
    return 1;
}
static int cmp_float(const void* a, const void* b) {
    const float x = *(const float*)a, y = *(const float*)b;
    return x < y ? -1 : x > y;
}
static float rep_errors(const double m[3][4], uint32_t n) { /* screen px; returns the median */
    static float sorted[REP_SAMPLES];
    for (uint32_t i = 0; i < n; i++) {
        P3 r;
        rep_apply(m, &s_rep_a[i], &r);
        const float bz = s_rep_b[i].z;
        s_rep_e[i] = r.z > 1.0f ? fmaxf(fabsf(r.x / r.z - s_rep_b[i].x / bz), fabsf(r.y / r.z - s_rep_b[i].y / bz))
                                : 1e9f;
        sorted[i] = s_rep_e[i];
    }
    qsort(sorted, n, sizeof *sorted, cmp_float);
    return n ? sorted[n / 2] : 1e9f;
}
static void rep_fit(const Rec* old, const Rec* nw) {
    const uint64_t os = atomic_load(&old->seq), ns = atomic_load(&nw->seq);
    if (s_rep.old_seq == os && s_rep.nw_seq == ns) return;
    s_rep.old_seq = os;
    s_rep.nw_seq = ns;
    s_rep.ok = s_rep.inv_ok = 0;
    s_reps.fits++;
    uint32_t n = 0;
    for (uint32_t i = 0; i < nw->ntris && n < REP_SAMPLES; i++) {
        const Tri* t = &nw->tris[i];
        if (!t->world || t->ax != nw->ax || t->ay != nw->ay) continue;
        for (int k = 0; k < 3 && n < REP_SAMPLES; k++) {
            if (!(t->world & (1u << k)) || !t->tok[k] || t->p[k].z < 16.0f) continue;
            const uint32_t hh = map_find(old, t->tok[k]);
            if (hh == MAP_SIZE || old->key[hh] != t->tok[k] || old->amb[hh] == 1 || old->val[hh].z < 16.0f) continue;
            s_rep_a[n] = t->p[k];
            s_rep_b[n] = old->val[hh];
            n++;
        }
    }
    static uint8_t use[REP_SAMPLES];
    memset(use, 1, n);
    double m[3][4];
    if (!rep_solve(use, n, m)) return;
    const float med = rep_errors(m, n);
    const float lim = fmaxf(1.0f, 3.0f * med);
    for (uint32_t i = 0; i < n; i++) use[i] = s_rep_e[i] <= lim;
    if (!rep_solve(use, n, m)) return;
    s_rep.median = rep_errors(m, n);
    s_rep.n = n;
    if (s_rep.median > 1.0f) return; /* not one camera motion: leave it to the field */
    memcpy(s_rep.m, m, sizeof m);
    s_rep.ok = 1;
    s_reps.ok++;
    /* The inverse (older record -> newer) carries level geometry that only the older frame drew forward. */
    const double a = m[0][0], b = m[0][1], c = m[0][2], d = m[1][0], e = m[1][1], f = m[1][2], g = m[2][0],
                 h = m[2][1], k = m[2][2];
    const double det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
    if (fabs(det) < 1e-9) return;
    const double r[3][3] = {{(e * k - f * h) / det, (c * h - b * k) / det, (b * f - c * e) / det},
                            {(f * g - d * k) / det, (a * k - c * g) / det, (c * d - a * f) / det},
                            {(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det}};
    for (int o = 0; o < 3; o++) {
        for (int j = 0; j < 3; j++) s_rep.inv[o][j] = r[o][j];
        s_rep.inv[o][3] = -(r[o][0] * m[0][3] + r[o][1] * m[1][3] + r[o][2] * m[2][3]);
    }
    s_rep.inv_ok = 1;
}
/* The older frame's position of a tagged vertex: 'L' its own, 'D' rebuilt from its subdivision parents, 'R'
 * level geometry moved back with the camera, 'A' ambiguous, 'T' none. */
static char old_vertex(const Rec* old, const Rec* nw, uint64_t tok, const P3* pn, int world, P3* q) {
    const uint32_t hh = map_find(old, tok);
    if (hh != MAP_SIZE && old->key[hh] == tok) {
        if (old->amb[hh] == 1) return 'A';
        *q = old->val[hh];
        return 'L';
    }
    if (deriv_find(nw, tok)) {
        s_der.tried++;
        if (old_derived(old, nw, tok, 0, q)) {
            s_der.rebuilt++;
            return 'D';
        }
    }
    if (world && s_rep.ok) {
        rep_apply(s_rep.m, pn, q);
        return 'R';
    }
    return 'T';
}
static int has_old(char c) { return c == 'L' || c == 'D' || c == 'R'; }
static char lerp_vertex(const Rec* old, const Rec* nw, const Tri* t, int k, double alpha, P3* out) {
    *out = t->p[k];
    if (!t->tok[k]) return 'P';
    P3 q;
    const char c = old_vertex(old, nw, t->tok[k], &t->p[k], (t->world >> k) & 1, &q);
    if (!has_old(c)) return c;
    const P3 p = t->p[k];
    out->x = (float)(q.x + (p.x - q.x) * alpha);
    out->y = (float)(q.y + (p.y - q.y) * alpha);
    out->z = (float)(q.z + (p.z - q.z) * alpha);
    return c;
}

/* Near-plane clipping in between, as the native frames do it (gpu.c native_wide_projective_draw, near_z of the
 * projection): the homogeneous projection (x*z, y*z, z) is linear in view space, so the polygon is cut at
 * z = near_z by linear interpolation of position, texture coordinates and colour, and drawn as one or two
 * triangles. Without it, a wall passing the camera was drawn in between from the game's clamped screen shape. */
typedef struct { P3 p; float u, v, c[3]; char how; } ClipV;
static int clip_near(const ClipV in[3], float nz, ClipV out[4]) {
    int n = 0;
    for (int k = 0; k < 3; k++) {
        const ClipV* a = &in[k];
        const ClipV* b = &in[(k + 1) % 3];
        const int ain = a->p.z >= nz, bin = b->p.z >= nz;
        if (ain) out[n++] = *a;
        if (ain != bin) {
            const float f = (nz - a->p.z) / (b->p.z - a->p.z);
            ClipV* c = &out[n++];
            c->p.x = a->p.x + (b->p.x - a->p.x) * f;
            c->p.y = a->p.y + (b->p.y - a->p.y) * f;
            c->p.z = nz;
            c->u = a->u + (b->u - a->u) * f;
            c->v = a->v + (b->v - a->v) * f;
            for (int j = 0; j < 3; j++) c->c[j] = a->c[j] + (b->c[j] - a->c[j]) * f;
            c->how = has_old(a->how) && has_old(b->how) ? 'L' : 'T';
        }
    }
    return n;
}
static struct { uint64_t tris, out; } s_clip;
static uint64_t s_scr_near; /* in-between triangles drawn at the GPU's positions beside the camera */

int gpu_texture_correction_enabled(void); /* gpu.h: the session's perspective-correct texturing */
static int s_persp;

static uint64_t s_t0;

/* Level geometry leaving the view. Turning, the older frame draws wall and floor polygons at the screen edge that
 * the newer frame no longer draws (off screen), and an in-between built from the newer frame's triangles alone left
 * the strip between the two frames' edges uncovered: a black band at the screen edge for one vblank. Those older
 * triangles are drawn first, under the scene list, carried toward their newer position (the newer record of the
 * vertex when the newer frame transformed it, otherwise the inverse of rep_fit's camera map), so the newer frame's
 * triangles cover them wherever they exist. Opaque, fully projected level triangles only: semi-transparent ones
 * would blend twice where they overlap. Debug: mod_cmd sf3_scene u0/u1. */
static int s_under_on = 1;
static int s_mark; /* debug (mod_cmd sf3_scene mark1): 6x6 corner marker in in-betweens, red alpha < 0.5, else green,
                    * so captures can tell them from game frames (scripts/flicker_probe.py --mark) */
static struct { uint64_t frames, tris, no_map; } s_under;
#define TRISET_BITS 16
#define TRISET_SIZE (1u << TRISET_BITS)
static uint64_t s_triset[TRISET_SIZE];
static uint64_t s_triset_seq;
static uint64_t tri_key(const Tri* t) {
    uint64_t a = t->tok[0], b = t->tok[1], c = t->tok[2], s;
    if (a > b) { s = a; a = b; b = s; }
    if (b > c) { s = b; b = c; c = s; }
    if (a > b) { s = a; a = b; b = s; }
    const uint64_t k = mix(mix(mix(0x5F3759DFull, a), b), c);
    return k ? k : 1;
}
static void triset_build(const Rec* nw) {
    const uint64_t seq = atomic_load(&nw->seq);
    if (seq == s_triset_seq) return;
    s_triset_seq = seq;
    memset(s_triset, 0, sizeof s_triset);
    for (uint32_t i = 0; i < nw->ntris; i++) {
        const Tri* t = &nw->tris[i];
        if (!t->tok[0] || !t->tok[1] || !t->tok[2]) continue;
        const uint64_t k = tri_key(t);
        uint32_t h = (uint32_t)k & (TRISET_SIZE - 1);
        for (uint32_t probe = 0; probe < TRISET_SIZE && s_triset[h] && s_triset[h] != k; probe++)
            h = (h + 1) & (TRISET_SIZE - 1);
        s_triset[h] = k;
    }
}
static int triset_has(uint64_t k) {
    uint32_t h = (uint32_t)k & (TRISET_SIZE - 1);
    for (uint32_t probe = 0; probe < TRISET_SIZE && s_triset[h]; probe++) {
        if (s_triset[h] == k) return 1;
        h = (h + 1) & (TRISET_SIZE - 1);
    }
    return 0;
}
static uint32_t underlay(const Rec* old, const Rec* nw, double alpha, int ox, int y, int cx0, int cx1, int h,
                         int wide_w, uint32_t n) {
    if (!s_under_on || !s_rep.ok) return n;
    triset_build(nw);
    const uint32_t cap = n + (MAX_TRIS - nw->ntris) / 2; /* the newer frame's triangles must still fit */
    s_under.frames++;
    for (uint32_t i = 0; i < old->ntris && n < cap; i++) {
        const Tri* t = &old->tris[i];
        if (t->ax != old->ax || t->ay != old->ay || t->list != old->main_list || t->kind != 1) continue;
        if (t->world != 7 || t->proj != 7 || t->far || t->sat || t->skip || t->m.semi >= 0) continue;
        if (!t->tok[0] || !t->tok[1] || !t->tok[2] || triset_has(tri_key(t))) continue;
        P3 p[3];
        int ok = 1;
        for (int k = 0; k < 3 && ok; k++) {
            const P3 q = t->p[k];
            P3 pn;
            const uint32_t hh = map_find(nw, t->tok[k]);
            if (hh != MAP_SIZE && nw->key[hh] == t->tok[k] && nw->amb[hh] != 1) pn = nw->val[hh];
            else if (s_rep.inv_ok) rep_apply(s_rep.inv, &q, &pn);
            else { s_under.no_map++; ok = 0; break; }
            p[k].x = (float)(q.x + (pn.x - q.x) * alpha);
            p[k].y = (float)(q.y + (pn.y - q.y) * alpha);
            p[k].z = (float)(q.z + (pn.z - q.z) * alpha);
            if (p[k].z < fmaxf(t->near_z, 16.0f)) ok = 0;
        }
        if (!ok) continue;
        PsxPresentationMaterial m = t->m;
        int c0 = m.clip[0] + ox, c1 = m.clip[1] + y, c2 = m.clip[2] + ox, c3 = m.clip[3] + y;
        if (wide_w > 0 && t->band != 3) {
            c0 = cx0;
            c2 = cx1;
        }
        if (c0 < cx0) c0 = cx0;
        if (c1 < y) c1 = y;
        if (c2 > cx1) c2 = cx1;
        if (c3 > y + h - 1) c3 = y + h - 1;
        if (c2 < c0 || c3 < c1) continue;
        m.clip[0] = (int16_t)c0; m.clip[1] = (int16_t)c1; m.clip[2] = (int16_t)c2; m.clip[3] = (int16_t)c3;
        const int persp = s_persp && !t->affine;
        float uv[3][2];
        if (t->textured) {
            m.texture_version = nw->texture;
            tri_limits(t, persp, &m, uv);
            m.filter = (uint8_t)(persp ? s_filter : 0);
        } else {
            for (int k = 0; k < 3; k++) uv[k][0] = uv[k][1] = 0;
        }
        PsxPresentationTriangle* o = &s_out_tri[n];
        memset(o, 0, sizeof *o);
        o->identity = (1ull << 32) | i;
        o->resource = n;
        o->flags = persp ? 0 : PSX_PRESENTATION_AFFINE_UV;
        for (int k = 0; k < 3; k++) {
            PsxPresentationDrawVertex* v = &o->vertices[k];
            v->x = p[k].x / p[k].z + t->dx + ox;
            v->y = p[k].y / p[k].z + t->dy + y;
            v->reciprocal_z = 1.0 / p[k].z;
            v->uv[0] = uv[k][0];
            v->uv[1] = uv[k][1];
            v->color[0] = (float)(t->rgb[k] & 255) / 255.0f;
            v->color[1] = (float)((t->rgb[k] >> 8) & 255) / 255.0f;
            v->color[2] = (float)((t->rgb[k] >> 16) & 255) / 255.0f;
            v->color[3] = 1.0f;
        }
        if (s_hl) { /* debug: underlay in blue */
            m.flags &= ~PSX_PRESENTATION_TEXTURED;
            m.semi = -1;
            for (int k = 0; k < 3; k++) {
                o->vertices[k].color[0] = 0; o->vertices[k].color[1] = 0; o->vertices[k].color[2] = 1;
            }
        }
        s_out_fix[n] = 0;
        s_out_mat[n] = m;
        n++;
        s_under.tris++;
    }
    return n;
}

/* x, y, w, h: the native display region. wide_w > 0: a native-wide present, output columns [0, wide_w) with the
 * display's column 0 at wide_off (psx_presentation_gpu_wide_layout); otherwise output at the display region. */
static int render_pair(const Rec* old, const Rec* nw, double alpha, int x, int y, int w, int h, int wide_w,
                       int wide_off) {
    uint32_t n = 0, lerped = 0, tokened = 0;
    s_t0 = now_ns();
    s_persp = gpu_texture_correction_enabled();
    s_dark.n = 0;
    s_hit.n = s_hit.total = s_hit.moved = 0;
    const int ox = wide_w > 0 ? wide_off : x;                 /* output column of display column 0 */
    const int cx0 = wide_w > 0 ? 0 : x, cx1 = wide_w > 0 ? wide_w - 1 : x + w - 1;
    memset(&s_field, 0, sizeof s_field);
    if (s_pair_on) pair_index(old);
    rep_fit(old, nw);
    s_field.x0 = (float)cx0;
    s_field.y0 = (float)y;
    s_field.cw = (float)(cx1 - cx0 + 1) / FIELD_X;
    s_field.ch = (float)h / FIELD_Y;
    int under_done = 0;
    for (uint32_t i = 0; i < nw->ntris && n < MAX_TRIS; i++) {
        const Tri* t = &nw->tris[i];
        if (!under_done && t->list >= nw->main_list) { /* after the clears, under the scene */
            n = underlay(old, nw, alpha, ox, y, cx0, cx1, h, wide_w, n);
            under_done = 1;
        }
        if (t->ax != nw->ax || t->ay != nw->ay) continue;
        PsxPresentationMaterial m = t->m;
        const int band = wide_w > 0 && t->band && widened(t, w, h);
        /* Draw area relative -> the display region, clipped to it. Native-wide draws past the draw area's x range
         * into the revealed margins (the wide mirror's scissor is the whole wide width); fills keep their rect. */
        int c0 = m.clip[0] + ox, c1 = m.clip[1] + y, c2 = m.clip[2] + ox, c3 = m.clip[3] + y;
        if (wide_w > 0 && (t->band != 3 || band)) {
            c0 = cx0;
            c2 = cx1;
        }
        if (c0 < cx0) c0 = cx0;
        if (c1 < y) c1 = y;
        if (c2 > cx1) c2 = cx1;
        if (c3 > y + h - 1) c3 = y + h - 1;
        if (c2 < c0 || c3 < c1) continue;
        m.clip[0] = (int16_t)c0; m.clip[1] = (int16_t)c1; m.clip[2] = (int16_t)c2; m.clip[3] = (int16_t)c3;
        const int persp = t->proj == 7 && s_persp && !t->affine; /* as the native frames: affine with perspective
                                                                       * texturing off, and for subdivision pieces */
        PsxPresentationTriangle* o = &s_out_tri[n];
        memset(o, 0, sizeof *o);
        o->identity = i;
        o->resource = n;
        o->flags = persp ? 0 : PSX_PRESENTATION_AFFINE_UV;
        float uv[3][2];
        if (t->textured) {
            m.texture_version = nw->texture;
            if (t->textured == 2) /* rect: u/v run on from its top-left texel, limits set at capture */
                for (int k = 0; k < 3; k++) {
                    uv[k][0] = (float)(t->ru + (t->sx[k] - t->rx));
                    uv[k][1] = (float)(t->rv + (t->sy[k] - t->ry));
                }
            else tri_limits(t, persp, &m, uv);
            m.filter = (uint8_t)(persp ? s_filter : 0);
        } else {
            for (int k = 0; k < 3; k++) uv[k][0] = uv[k][1] = 0;
        }
        if (t->proj && t->far && !t->gpu_clip) {
            /* The GPU draws a vertex of this packet away from its projection and does not clip the packet (no
             * saturated word): next to the camera without geometry correction, the hardware's clamped division puts
             * it somewhere else on screen. In between, the drawn positions are interpolated in screen space, the
             * depth only for texturing. From the projection instead, the wall beside the camera took another shape,
             * or exceeded the GPU's size limit and was dropped: walls flickered against a close camera. */
            uint8_t fix = 0;
            char hw[3];
            float ogx[3], ogy[3];
            for (int k = 0; k < 3; k++) {
                PsxPresentationDrawVertex* v = &o->vertices[k];
                float x = t->gx[k], yy = t->gy[k], z = t->p[k].z;
                hw[k] = 'T';
                if (t->tok[k]) {
                    const uint32_t hh = map_find(old, t->tok[k]);
                    if (hh != MAP_SIZE && old->key[hh] == t->tok[k] && old->amb[hh] != 1 && !isnan(old->gx[hh])) {
                        ogx[k] = old->gx[hh];
                        ogy[k] = old->gy[hh];
                        x = (float)(old->gx[hh] + (x - old->gx[hh]) * alpha);
                        yy = (float)(old->gy[hh] + (yy - old->gy[hh]) * alpha);
                        z = (float)(old->val[hh].z + (z - old->val[hh].z) * alpha);
                        hw[k] = 'L';
                        lerped++;
                    }
                    tokened++;
                }
                if (hw[k] != 'L') fix |= (uint8_t)(1u << k);
                s_how[how_index(hw[k])]++;
                v->x = x + t->dx + ox;
                v->y = yy + t->dy + y;
                v->reciprocal_z = 1.0 / (z > 1.0f ? z : 1.0f);
                v->uv[0] = uv[k][0];
                v->uv[1] = uv[k][1];
                v->color[0] = (float)(t->rgb[k] & 255) / 255.0f;
                v->color[1] = (float)((t->rgb[k] >> 8) & 255) / 255.0f;
                v->color[2] = (float)((t->rgb[k] >> 16) & 255) / 255.0f;
                v->color[3] = 1.0f;
            }
            if (t->skip) { /* the GPU rejects it in the newer frame: keep it while the older frame drew it */
                int keep = !fix;
                if (keep) {
                    float lx = 1e9f, hx = -1e9f, ly = 1e9f, hy = -1e9f;
                    for (int k = 0; k < 3; k++) {
                        lx = fminf(lx, ogx[k]); hx = fmaxf(hx, ogx[k]);
                        ly = fminf(ly, ogy[k]); hy = fmaxf(hy, ogy[k]);
                    }
                    keep = hx - lx <= 1023.0f && hy - ly <= 511.0f;
                }
                if (!keep) continue;
            }
            s_scr_near++;
            if (s_hl && fix) {
                m.flags &= ~PSX_PRESENTATION_TEXTURED;
                m.semi = -1;
                for (int k = 0; k < 3; k++) {
                    o->vertices[k].color[0] = 1; o->vertices[k].color[1] = 0; o->vertices[k].color[2] = 0;
                }
            }
            s_out_fix[n] = fix;
            s_out_mat[n] = m;
            n++;
            continue;
        }
        if (t->proj == 7 && t->near_z > 0) {
            ClipV cv[3], co[4];
            int behind = 0;
            for (int k = 0; k < 3; k++) {
                cv[k].how = lerp_vertex(old, nw, t, k, alpha, &cv[k].p);
                cv[k].u = uv[k][0];
                cv[k].v = uv[k][1];
                cv[k].c[0] = (float)(t->rgb[k] & 255) / 255.0f;
                cv[k].c[1] = (float)((t->rgb[k] >> 8) & 255) / 255.0f;
                cv[k].c[2] = (float)((t->rgb[k] >> 16) & 255) / 255.0f;
                behind |= cv[k].p.z < t->near_z;
            }
            if ((behind && t->gpu_clip) || t->sat) {
                const int nv = clip_near(cv, t->near_z, co);
                s_clip.tris++;
                for (int k = 0; k < 3; k++) {
                    if (t->tok[k]) tokened++;
                    if (has_old(cv[k].how)) lerped++;
                    s_how[how_index(cv[k].how)]++;
                }
                for (int q = 0; q + 2 < nv && n < MAX_TRIS; q++) {
                    const ClipV* tv[3] = {&co[0], &co[q + 1], &co[q + 2]};
                    PsxPresentationTriangle* oc = &s_out_tri[n];
                    memset(oc, 0, sizeof *oc);
                    oc->identity = i;
                    oc->resource = n;
                    oc->flags = persp ? 0 : PSX_PRESENTATION_AFFINE_UV;
                    uint8_t fix = 0;
                    for (int k = 0; k < 3; k++) {
                        PsxPresentationDrawVertex* v = &oc->vertices[k];
                        v->x = tv[k]->p.x / tv[k]->p.z + t->dx + ox;
                        v->y = tv[k]->p.y / tv[k]->p.z + t->dy + y;
                        v->reciprocal_z = 1.0 / tv[k]->p.z;
                        v->uv[0] = tv[k]->u;
                        v->uv[1] = tv[k]->v;
                        for (int j = 0; j < 3; j++) v->color[j] = tv[k]->c[j];
                        v->color[3] = 1.0f;
                        if (!has_old(tv[k]->how)) fix |= (uint8_t)(1u << k);
                    }
                    if (s_hl) { /* debug: clipped in between */
                        m.flags &= ~PSX_PRESENTATION_TEXTURED;
                        m.semi = -1;
                        for (int k = 0; k < 3; k++) {
                            oc->vertices[k].color[0] = 0; oc->vertices[k].color[1] = 1; oc->vertices[k].color[2] = 0;
                        }
                    }
                    s_out_fix[n] = fix;
                    s_out_mat[n] = m;
                    n++;
                    s_clip.out++;
                }
                continue;
            }
        }
        /* A vertex at or behind the near plane has no usable projection: draw the triangle where the game drew it
         * (its screen positions, affine) instead of leaving a hole beside the camera. */
        int ok = 0;
        char how[3];
        for (int pass = 0; pass < 2 && !ok; pass++) {
            const int screen = pass == 1;
            if (screen) {
                o->flags |= PSX_PRESENTATION_AFFINE_UV;
                s_pv.near++;
            }
            ok = 1;
            for (int k = 0; k < 3 && ok; k++) {
                PsxPresentationDrawVertex* v = &o->vertices[k];
                how[k] = 'S';
                if ((t->proj & (1u << k)) && !screen) {
                    P3 p = t->p[k];
                    how[k] = 'P';
                    s_new_xyz[k][0] = p.x; s_new_xyz[k][1] = p.y; s_new_xyz[k][2] = p.z;
                    s_old_xyz[k][0] = s_old_xyz[k][1] = 0; s_old_xyz[k][2] = 1;
                    if (t->tok[k]) {
                        tokened++;
                        P3 q;
                        how[k] = old_vertex(old, nw, t->tok[k], &t->p[k], (t->world >> k) & 1, &q);
                        if (has_old(how[k])) {
                            s_old_xyz[k][0] = q.x; s_old_xyz[k][1] = q.y; s_old_xyz[k][2] = q.z;
                            if (p.z >= 64.0f && q.z >= 64.0f)
                                field_add(p.x / p.z + t->dx + ox, p.y / p.z + t->dy + y,
                                          (float)((q.x + (p.x - q.x) * alpha) / (q.z + (p.z - q.z) * alpha)) +
                                              t->dx + ox,
                                          (float)((q.y + (p.y - q.y) * alpha) / (q.z + (p.z - q.z) * alpha)) +
                                              t->dy + y);
                            p.x = (float)(q.x + (p.x - q.x) * alpha);
                            p.y = (float)(q.y + (p.y - q.y) * alpha);
                            p.z = (float)(q.z + (p.z - q.z) * alpha);
                            lerped++;
                        }
                    }
                    if (p.z < 1.0f) {
                        ok = 0;
                        break;
                    }
                    v->x = p.x / p.z + t->dx + ox;
                    v->y = p.y / p.z + t->dy + y;
                    v->reciprocal_z = 1.0 / p.z;
                } else {
                    v->x = t->sx[k] + t->dx + ox;
                    v->y = t->sy[k] + t->dy + y;
                    v->reciprocal_z = 1.0;
                    if (band) { /* stretch over the margins: the left edge to column 0, the right to the last */
                        const int other = t->sx[(k + 1) % 3] != t->sx[k] ? t->sx[(k + 1) % 3] : t->sx[(k + 2) % 3];
                        v->x += t->sx[k] < other ? -wide_off : wide_off;
                    }
                }
                v->uv[0] = uv[k][0];
                v->uv[1] = uv[k][1];
                v->color[0] = (float)(t->rgb[k] & 255) / 255.0f;
                v->color[1] = (float)((t->rgb[k] >> 8) & 255) / 255.0f;
                v->color[2] = (float)((t->rgb[k] >> 16) & 255) / 255.0f;
                v->color[3] = 1.0f;
            }
        }
        int paired = 0;
        if (s_pair_on && pairable(t) && !band) {
            const Tri* q = pair_old(old, t);
            if (q) {
                for (int k = 0; k < 3; k++) {
                    const float nx = (float)(t->sx[k] + t->dx), ny = (float)(t->sy[k] + t->dy);
                    const float qx = (float)(q->sx[k] + q->dx), qy = (float)(q->sy[k] + q->dy);
                    o->vertices[k].x = qx + (nx - qx) * (float)alpha + (float)ox;
                    o->vertices[k].y = qy + (ny - qy) * (float)alpha + (float)y;
                    how[k] = 'H';
                }
                paired = 1;
                s_pv.paired++;
                for (int k = 0; k < 3; k++)
                    if (q->sx[k] + q->dx != t->sx[k] + t->dx || q->sy[k] + q->dy != t->sy[k] + t->dy) {
                        s_pv.pair_moved++;
                        break;
                    }
            }
        }
        /* The GPU rejected it in the newer frame (too wide or tall: one vertex by the camera). If it fitted in the
         * older frame, which drew it, keep it in between: otherwise the surface it covered opens up for 2 vblanks. */
        if (t->skip) {
            int keep = has_old(how[0]) && has_old(how[1]) && has_old(how[2]);
            if (keep) {
                float lo_x = 1e9f, hi_x = -1e9f, lo_y = 1e9f, hi_y = -1e9f;
                for (int k = 0; k < 3; k++) {
                    const float qx = s_old_xyz[k][0] / s_old_xyz[k][2], qy = s_old_xyz[k][1] / s_old_xyz[k][2];
                    if (qx < lo_x) lo_x = qx;
                    if (qx > hi_x) hi_x = qx;
                    if (qy < lo_y) lo_y = qy;
                    if (qy > hi_y) hi_y = qy;
                }
                keep = hi_x - lo_x <= 1023.0f && hi_y - lo_y <= 511.0f;
            }
            if (!keep) {
                how[0] = 'X';
                note_probe(t, o, how, y, ox);
                continue;
            }
            s_pv.kept++;
        }
        note_dark(t, o);
        note_probe(t, o, how, y, ox);
        /* Part of the 3D scene but neither interpolated nor paired: follow the motion field. */
        uint8_t fix = 0;
        if (t->proj || (t->list == nw->main_list && !paired && !band && t->kind != 4))
            for (int k = 0; k < 3; k++)
                if (!has_old(how[k]) && how[k] != 'H') fix |= (uint8_t)(1u << k);
        s_out_fix[n] = fix;
        if (t->proj)
            for (int k = 0; k < 3; k++) s_how[how_index(how[k])]++;
        if (s_hl) { /* debug: paint the triangles that are not fully interpolated */
            float c[3] = {-1, 0, 0};
            int has[8] = {0};
            for (int k = 0; k < 3; k++) has[how_index(how[k])] = 1;
            if (has[1]) { c[0] = 1; c[1] = t->affine ? 0.5f : 0; c[2] = 0; } /* T: tag not in the older frame
                                                                                * (orange: a subdivision piece) */
            else if (has[2]) { c[0] = 1; c[1] = 1; c[2] = 0; }                /* A: ambiguous tag */
            else if (t->proj && has[3]) { c[0] = 0; c[1] = 0.4f; c[2] = 1; } /* P: projection without a tag */
            else if (t->proj && has[4]) { c[0] = 0; c[1] = 1; c[2] = 1; }    /* S: near-plane fallback */
            else if (fix) { c[0] = 1; c[1] = 0; c[2] = 1; }                   /* screen piece moved by the field */
            if (c[0] >= 0) {
                m.flags &= ~PSX_PRESENTATION_TEXTURED;
                m.semi = -1;
                for (int k = 0; k < 3; k++) {
                    o->vertices[k].color[0] = c[0]; o->vertices[k].color[1] = c[1]; o->vertices[k].color[2] = c[2];
                }
            }
        }
        s_out_mat[n] = m;
        n++;
    }
    if (!under_done) n = underlay(old, nw, alpha, ox, y, cx0, cx1, h, wide_w, n);
    if (s_mark && n + 2 <= MAX_TRIS) {
        PsxPresentationMaterial m;
        memset(&m, 0, sizeof m);
        m.semi = -1;
        m.clip[0] = (int16_t)cx0; m.clip[1] = (int16_t)y; m.clip[2] = (int16_t)cx1; m.clip[3] = (int16_t)(y + h - 1);
        const float qx[4] = {(float)cx0, (float)cx0 + 6, (float)cx0 + 6, (float)cx0};
        const float qy[4] = {(float)y, (float)y, (float)y + 6, (float)y + 6};
        static const int idx[2][3] = {{0, 1, 2}, {0, 2, 3}};
        for (int q = 0; q < 2; q++) {
            PsxPresentationTriangle* o = &s_out_tri[n];
            memset(o, 0, sizeof *o);
            o->identity = (2ull << 32) | (uint32_t)q;
            o->resource = n;
            o->flags = PSX_PRESENTATION_AFFINE_UV;
            for (int k = 0; k < 3; k++) {
                PsxPresentationDrawVertex* v = &o->vertices[k];
                v->x = qx[idx[q][k]];
                v->y = qy[idx[q][k]];
                v->reciprocal_z = 1.0;
                v->color[0] = alpha < 0.5 ? 1.0f : 0.0f;
                v->color[1] = alpha < 0.5 ? 0.0f : 1.0f;
                v->color[3] = 1.0f;
            }
            s_out_fix[n] = 0;
            s_out_mat[n] = m;
            n++;
        }
    }
    if (s_field_on && field_solve())
        for (uint32_t i = 0; i < n; i++) {
            if (!s_out_fix[i]) continue;
            for (int k = 0; k < 3; k++)
                if (s_out_fix[i] & (1u << k)) {
                    PsxPresentationDrawVertex* v = &s_out_tri[i].vertices[k];
                    float fdx, fdy;
                    field_at(v->x, v->y, &fdx, &fdy);
                    v->x += fdx;
                    v->y += fdy;
                }
            s_pv.fixed++;
        }
    s_pv.verts += tokened;
    s_pv.verts_lerped += lerped;
    if (tokened > 300 && lerped * 4 < tokened) { s_pv.cut++; return 0; } /* camera cut or a new area */
    const uint64_t t1 = now_ns();
    const int ok = psx_presentation_gpu_render(s_out_tri, n, s_out_mat, n);
    const uint64_t t2 = now_ns();
    s_pv.build_ns += t1 - s_t0;
    s_pv.gpu_ns += t2 - t1;
    if (t2 - s_t0 > s_pv.max_ns) s_pv.max_ns = t2 - s_t0;
    return ok;
}

static int provider(void* user, int x, int y, int w, int h, int repeated, int crop[4]) {
    (void)user;
    s_pv.calls++;
    if (!repeated) {
        if (s_hold_count) s_hold = s_hold_count + 1;
        s_k = 0;
        s_hold_count = 0;
        return 0;
    }
    s_pv.repeated++;
    s_k++;
    s_hold_count = s_k;
    if (s_k >= s_hold) return 0;
    const uint64_t seq = atomic_load(&s_rt_latest);
    if (!seq) { s_pv.no_pair++; return 0; }
    const Rec* nw = &s_rec[seq % SLOTS];
    const Rec* old = &s_rec[(seq - 1) % SLOTS];
    if (atomic_load(&nw->seq) != seq || atomic_load(&old->seq) != seq - 1 || !nw->texture) {
        s_pv.no_pair++;
        return 0;
    }
    /* Screens without 3D (title, menus, briefings, messages): nothing to interpolate, and a redrawn in-between
     * would alternate with the game's frame (lines and blended panels rasterise slightly differently). */
    if (!nw->proj_verts || !old->proj_verts) { s_pv.screen2d++; return 0; }
    /* The frame on screen must be the older one, drawn in this display region; the newer one in the other. */
    if (old->ax != x || old->ay != y || (nw->ax == x && nw->ay == y)) { s_pv.wrong_area++; return 0; }
    if (nw->unsupported || old->unsupported) { s_pv.unsupported++; return 0; }
    if (!s_render_on) return 0;
    const double alpha = s_alpha_override >= 0 ? s_alpha_override : (double)s_k / (double)s_hold;
    int wide_w = 0, wide_off = 0;
    if (!psx_presentation_gpu_wide_layout(&wide_w, &wide_off)) wide_w = wide_off = 0;
    const int ok = render_pair(old, nw, alpha, x, y, w, h, wide_w, wide_off);
    if (atomic_load(&nw->seq) != seq || atomic_load(&old->seq) != seq - 1) return 0; /* reused meanwhile */
    if (!ok) { s_pv.render_failed++; return 0; }
    s_pv.rendered++;
    if (wide_w > 0) s_pv.wide++;
    if (s_dump_left > 0) { /* debug: the private target and the probe hits of this in-between */
        char path[600];
        snprintf(path, sizeof path, "%s_%03d.png", s_dump_path, s_dump_n);
        (void)psx_presentation_gpu_write_png(path, wide_w > 0 ? 0 : x, y, wide_w > 0 ? wide_w : w, h);
        snprintf(path, sizeof path, "%s_%03d.txt", s_dump_path, s_dump_n);
        FILE* f = fopen(path, "w");
        if (f) {
            fprintf(f, "seq %llu k %d alpha %.3f total %d moved %d\n", (unsigned long long)seq, s_k, alpha, s_hit.total,
                    s_hit.moved);
            for (int i = 0; i < s_hit.n; i++) fprintf(f, "%s\n", s_hit.e[i]);
            fclose(f);
        }
        s_dump_n++;
        s_dump_left--;
    }
    crop[0] = wide_w > 0 ? 0 : x;
    crop[1] = y;
    crop[2] = wide_w > 0 ? wide_w : w;
    crop[3] = h;
    return 1;
}

/* ------------------------------------------------------------------------------------------------------------ */

static int command(const char* args, char* reply, int cap) {
    if (args && args[0] == 'r' && (args[1] == '0' || args[1] == '1')) s_render_on = args[1] == '1';
    if (args && args[0] == 'w' && (args[1] == '0' || args[1] == '1')) s_walk_on = args[1] == '1';
    if (args && args[0] == 'f' && (args[1] == '0' || args[1] == '1') && !args[2]) s_field_on = args[1] == '1';
    if (args && args[0] == 'p' && (args[1] == '0' || args[1] == '1') && !args[2]) s_pair_on = args[1] == '1';
    if (args && !strcmp(args, "reset")) {
        memset(&s_pv, 0, sizeof s_pv);
        memset(&s_cap, 0, sizeof s_cap);
        memset(&s_walk, 0, sizeof s_walk);
        memset(&s_tag, 0, sizeof s_tag);
    }
    if (args && !strncmp(args, "untagged", 8)) { /* list L's triangles that are not fully tagged */
        const uint64_t q = s_rec ? atomic_load(&s_rt_latest) : 0;
        if (!q) return snprintf(reply, (size_t)cap, "{}");
        const Rec* r = &s_rec[q % SLOTS];
        const int l = atoi(args + 8);
        int o = snprintf(reply, (size_t)cap, "{\"tris\":[");
        int c = 0;
        for (uint32_t i = 0; i < r->ntris && o < cap - 200 && c < 40; i++) {
            const Tri* t = &r->tris[i];
            if (t->list != l || (t->tok[0] && t->tok[1] && t->tok[2])) continue;
            o += snprintf(reply + o, (size_t)(cap - o),
                          "%s\"pkt%u k%u p%u tex%u semi%d tp%03X clut%u,%u rgb%06X [%d,%d %d,%d %d,%d] uv %u,%u %u,%u %u,%u\"",
                          c ? "," : "", t->pkt, t->kind, t->proj, t->textured, t->m.semi, t->m.texpage, t->m.clut_x,
                          t->m.clut_y, t->rgb[0], t->sx[0] + t->dx, t->sy[0] + t->dy, t->sx[1] + t->dx,
                          t->sy[1] + t->dy, t->sx[2] + t->dx, t->sy[2] + t->dy, t->u[0], t->v[0], t->u[1], t->v[1],
                          t->u[2], t->v[2]);
            c++;
        }
        return o + snprintf(reply + o, (size_t)(cap - o), "]}");
    }
    if (args && !strcmp(args, "lists")) { /* census of the newest frame by list: kinds and projection */
        const uint64_t q = s_rec ? atomic_load(&s_rt_latest) : 0;
        if (!q) return snprintf(reply, (size_t)cap, "{}");
        const Rec* r = &s_rec[q % SLOTS];
        int o = snprintf(reply, (size_t)cap, "{\"area\":[%d,%d],\"lists\":[", r->ax, r->ay);
        for (int l = 0; l < 12 && o < cap - 200; l++) {
            unsigned n = 0, kinds[5] = {0}, p7 = 0, pp = 0, p0 = 0, tok = 0, other = 0, tex = 0, semi = 0;
            int ax = -1, ay = -1;
            for (uint32_t i = 0; i < r->ntris; i++) {
                const Tri* t = &r->tris[i];
                if (t->list != l) continue;
                n++;
                kinds[t->kind < 5 ? t->kind : 0]++;
                if (t->proj == 7) p7++; else if (t->proj) pp++; else p0++;
                if (t->tok[0] || t->tok[1] || t->tok[2]) tok++;
                if (t->ax != r->ax || t->ay != r->ay) other++;
                if (t->textured) tex++;
                if (t->m.semi >= 0) semi++;
                ax = t->ax; ay = t->ay;
            }
            if (!n) continue;
            o += snprintf(reply + o, (size_t)(cap - o), "%s{\"l\":%d,\"n\":%u,\"poly\":%u,\"rect\":%u,\"line\":%u,"
                          "\"fill\":%u,\"p7\":%u,\"ppart\":%u,\"p0\":%u,\"tok\":%u,\"tex\":%u,\"semi\":%u,"
                          "\"other_area\":%u,\"area\":[%d,%d]}", o > 40 ? "," : "", l, n, kinds[1], kinds[2], kinds[3],
                          kinds[4], p7, pp, p0, tok, tex, semi, other, ax, ay);
        }
        return o + snprintf(reply + o, (size_t)(cap - o), "]}");
    }
    if (args && (!strcmp(args, "mark0") || !strcmp(args, "mark1"))) {
        s_mark = args[4] == '1';
        return snprintf(reply, (size_t)cap, "{\"mark\":%d}", s_mark);
    }
    if (args && (!strcmp(args, "u0") || !strcmp(args, "u1") || !strcmp(args, "under"))) {
        if (args[0] == 'u' && args[1] != 'n') s_under_on = args[1] == '1';
        return snprintf(reply, (size_t)cap, "{\"under\":%d,\"frames\":%llu,\"tris\":%llu,\"no_map\":%llu}",
                        s_under_on, (unsigned long long)s_under.frames, (unsigned long long)s_under.tris,
                        (unsigned long long)s_under.no_map);
    }
    if (args && (!strcmp(args, "hl0") || !strcmp(args, "hl1"))) {
        s_hl = args[2] == '1';
        return snprintf(reply, (size_t)cap, "{\"hl\":%d}", s_hl);
    }
    if (args && !strcmp(args, "pv"))
        return snprintf(reply, (size_t)cap, "{\"calls\":%llu,\"repeated\":%llu,\"rendered\":%llu,\"cut\":%llu,"
                        "\"render_failed\":%llu,\"screen2d\":%llu,\"build_us\":%llu,\"gpu_us\":%llu,\"max_us\":%llu}",
                        (unsigned long long)s_pv.calls, (unsigned long long)s_pv.repeated,
                        (unsigned long long)s_pv.rendered, (unsigned long long)s_pv.cut,
                        (unsigned long long)s_pv.render_failed, (unsigned long long)s_pv.screen2d,
                        (unsigned long long)(s_pv.build_ns / 1000), (unsigned long long)(s_pv.gpu_ns / 1000),
                        (unsigned long long)(s_pv.max_ns / 1000));
    if (args && !strcmp(args, "how")) {
        const int r = snprintf(reply, (size_t)cap, "{\"L\":%llu,\"T\":%llu,\"A\":%llu,\"P\":%llu,\"S\":%llu,\"H\":%llu,\"X\":%llu,\"D\":%llu,\"R\":%llu}",
                               (unsigned long long)s_how[0], (unsigned long long)s_how[1], (unsigned long long)s_how[2],
                               (unsigned long long)s_how[3], (unsigned long long)s_how[4], (unsigned long long)s_how[5],
                               (unsigned long long)s_how[6], (unsigned long long)s_how[7],
                               (unsigned long long)s_how[8]);
        memset(s_how, 0, sizeof s_how);
        return r;
    }
    if (args && (!strcmp(args, "n0") || !strcmp(args, "n1"))) {
        s_native_on = args[1] == '1';
        return snprintf(reply, (size_t)cap, "{\"native\":%d}", s_native_on);
    }
    if (args && !strncmp(args, "alpha ", 6)) {
        s_alpha_override = atof(args + 6);
        return snprintf(reply, (size_t)cap, "{\"alpha\":%.3f}", s_alpha_override);
    }
    if (args && !strncmp(args, "dump ", 5)) {
        if (sscanf(args + 5, "%511s %d", s_dump_path, &s_dump_left) != 2) s_dump_left = 0;
        s_dump_n = 0;
        return snprintf(reply, (size_t)cap, "{\"dump\":%d}", s_dump_left);
    }
    if (args && !strncmp(args, "probe", 5)) {
        if (sscanf(args + 5, "%d %d", &s_probe_x, &s_probe_y) != 2) s_probe_x = s_probe_y = -1;
        int o = snprintf(reply, (size_t)cap, "{\"total\":%d,\"hits\":[", s_hit.total);
        for (int i = 0; i < s_hit.n && o < cap - 120; i++)
            o += snprintf(reply + o, (size_t)(cap - o), "%s\"%s\"", i ? "," : "", s_hit.e[i]);
        return o + snprintf(reply + o, (size_t)(cap - o), "]}");
    }
    if (args && !strcmp(args, "dark")) {
        int o = snprintf(reply, (size_t)cap, "{\"dark\":[");
        for (int i = 0; i < s_dark.n && o < cap - 160; i++)
            o += snprintf(reply + o, (size_t)(cap - o), "%s[%d,%d,%d,%d,\"band%d proj%d tex%d semi%d fill%d rgb%06X\"]",
                          i ? "," : "", s_dark.e[i].x0, s_dark.e[i].y0, s_dark.e[i].x1, s_dark.e[i].y1,
                          s_dark.e[i].band, s_dark.e[i].proj, s_dark.e[i].textured, s_dark.e[i].semi,
                          s_dark.e[i].fill, s_dark.e[i].rgb);
        return o + snprintf(reply + o, (size_t)(cap - o), "]}");
    }
    const uint64_t seq = s_rec ? atomic_load(&s_rt_latest) : 0;
    const Rec* r = seq ? &s_rec[seq % SLOTS] : NULL;
    return snprintf(reply, (size_t)cap,
        "{\"on\":%d,\"tag\":{\"sources\":%llu,\"no_projection\":%llu,\"bound\":%llu,\"bind_full\":%llu,"
        "\"cache_miss\":%llu,\"unsupported_cmd\":\"0x%02X\",\"copies\":%u,\"copy\":\"%016llX %016llX wh %08X\"},"
        "\"walk\":{\"lists\":%llu,\"packets\":%llu,\"unsupported\":%llu,\"fills\":%u,"
        "\"fill\":\"%08X %08X %08X\"},"
        "\"capture\":{\"frames\":%llu,\"sealed\":%llu,\"snap_refused\":%llu},"
        "\"last\":{\"seq\":%llu,\"tris\":%u,\"dropped\":%u,\"unsupported\":%u,\"area\":[%d,%d],"
        "\"proj_verts\":%u,\"tok_verts\":%u,\"ambiguous\":%u,\"staged\":%u,\"texture\":%llu,"
        "\"check\":%u,\"set\":%u,\"semi\":%u,\"flat\":%u,\"breaks\":%u},"
        "\"native\":{\"verts\":%llu,\"moved\":%llu,\"far\":%llu,\"welded\":%llu},\"clip\":{\"tris\":%llu,\"out\":%llu,\"screen_near\":%llu},\"derived\":{\"tried\":%llu,\"rebuilt\":%llu},\"reproject\":{\"fits\":%llu,\"ok\":%llu,\"n\":%u,\"median\":%.3f},"
        "\"sub\":{\"calls\":%llu,\"ctx\":%llu,\"corners\":%llu,\"tagged\":%llu,\"unplaced\":%llu},"
        "\"provider\":{\"calls\":%llu,\"repeated\":%llu,\"rendered\":%llu,\"wide\":%llu,\"near\":%llu,\"fixed\":%llu,\"kept\":%llu,\"paired\":%llu,\"pair_moved\":%llu,\"no_pair\":%llu,\"screen2d\":%llu,\"wrong_area\":%llu,"
        "\"unsupported\":%llu,\"cut\":%llu,\"render_failed\":%llu,\"hold\":%d,\"verts\":%llu,\"lerped\":%llu,"
        "\"build_us\":%llu,\"gpu_us\":%llu,\"max_us\":%llu}}",
        on(), (unsigned long long)s_tag.sources, (unsigned long long)s_tag.no_projection,
        (unsigned long long)s_tag.bound, (unsigned long long)s_tag.bind_full, (unsigned long long)s_tag.cache_miss,
        s_last_unsupported, s_ncopy, (unsigned long long)s_copy[(s_ncopy + 7) % 8],
        (unsigned long long)s_copy[(s_ncopy + 6) % 8], s_copy_wh,
        (unsigned long long)s_walk.lists, (unsigned long long)s_walk.packets,
        (unsigned long long)s_walk.unsupported_cmds, s_fills, s_fill_last[0], s_fill_last[1], s_fill_last[2],
        (unsigned long long)s_cap.frames,
        (unsigned long long)s_cap.sealed, (unsigned long long)s_cap.snap_refused, (unsigned long long)seq,
        r ? r->ntris : 0, r ? r->dropped : 0, r ? r->unsupported : 0, r ? r->ax : 0, r ? r->ay : 0,
        r ? r->proj_verts : 0, r ? r->tok_verts : 0, r ? r->ambiguous : 0, r ? r->staged : 0,
        (unsigned long long)(r ? r->texture : 0), r ? r->n_check : 0, r ? r->n_set : 0, r ? r->n_semi : 0,
        r ? r->n_flat : 0, r ? r->n_breaks : 0, (unsigned long long)s_nat.verts, (unsigned long long)s_nat.moved,
        (unsigned long long)s_nat.far, (unsigned long long)s_nat.welded, (unsigned long long)s_clip.tris,
        (unsigned long long)s_clip.out, (unsigned long long)s_scr_near, (unsigned long long)s_der.tried, (unsigned long long)s_der.rebuilt, (unsigned long long)s_reps.fits, (unsigned long long)s_reps.ok, s_rep.n, (double)s_rep.median, (unsigned long long)s_subs.calls, (unsigned long long)s_subs.ctx,
        (unsigned long long)s_subs.corners, (unsigned long long)s_subs.tagged, (unsigned long long)s_subs.unplaced,
        (unsigned long long)s_pv.calls,
        (unsigned long long)s_pv.repeated, (unsigned long long)s_pv.rendered, (unsigned long long)s_pv.wide, (unsigned long long)s_pv.near, (unsigned long long)s_pv.fixed, (unsigned long long)s_pv.kept, (unsigned long long)s_pv.paired, (unsigned long long)s_pv.pair_moved,
        (unsigned long long)s_pv.no_pair, (unsigned long long)s_pv.screen2d,
        (unsigned long long)s_pv.wrong_area, (unsigned long long)s_pv.unsupported, (unsigned long long)s_pv.cut,
        (unsigned long long)s_pv.render_failed, s_hold, (unsigned long long)s_pv.verts,
        (unsigned long long)s_pv.verts_lerped,
        (unsigned long long)(s_pv.rendered ? s_pv.build_ns / s_pv.rendered / 1000 : 0),
        (unsigned long long)(s_pv.rendered ? s_pv.gpu_ns / s_pv.rendered / 1000 : 0),
        (unsigned long long)(s_pv.max_ns / 1000));
}

static void activate(void) {
    char v[32];
    s_on = psx_mod_current_option_value("frame_rate", v, sizeof v) && !strcmp(v, "smooth");
    const char* e = getenv("SF3_60FPS");
    if (e && *e) s_on = *e == '1';
    if (!on()) return;
    if (!s_rec) {
        s_rec = (Rec*)calloc(SLOTS, sizeof(Rec));
        s_out_tri = (PsxPresentationTriangle*)calloc(MAX_TRIS, sizeof *s_out_tri);
        s_out_mat = (PsxPresentationMaterial*)calloc(MAX_TRIS, sizeof *s_out_mat);
        s_out_fix = (uint8_t*)calloc(MAX_TRIS, 1);
        if (!s_rec || !s_out_tri || !s_out_mat) {
            fprintf(stdout, "sf3: smooth motion: out of memory\n");
            s_on = 0;
            return;
        }
    }
    const char* f = getenv("PSX_TEXTURE_FILTER");
    s_filter = f && *f >= '0' && *f <= '3' ? *f - '0' : 0;
    pgxp_set_projection_tracking(1);
    psx_presentation_gpu_set_provider(provider, NULL);
    fprintf(stdout, "sf3: smooth motion on: 60 fps in-between frames (OpenGL)\n");
    fflush(stdout);
}

#define ID "sf3.scene"
PSX_MOD_CONSTRUCTOR(sf3_register_scene) {
    (void)psx_mod_register_command("sf3_scene", command);
    (void)psx_mod_register_activation_plugin(ID, activate);
    (void)psx_mod_register_instruction_plugin(ID, 0x800142F4u, 0x27BDFF48u, frame_end);
    (void)psx_mod_register_instruction_plugin(ID, 0x800F5AF8u, 0x3C030400u, ot_dma);      /* lui v1,0x400 */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001E07Cu, 0x27BDFF94u, world_entry);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001E8ACu, 0x12000003u, world_rtpt);  /* beqz s0 */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001EC64u, 0x8D180000u, world_face);  /* lw t8,(t0) */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001EEF0u, 0xAD130000u, world_tri);   /* sw s3,(t0) */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001FE78u, 0x0C007FB3u, sub_call);    /* jal 0x8001FECC */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001FEA8u, 0x0C008562u, sub_call);    /* jal 0x80021588 */
    (void)psx_mod_register_instruction_plugin(ID, 0x80020B3Cu, 0xACB30000u, sub_link);    /* sw s3,(a1) */
    (void)psx_mod_register_instruction_plugin(ID, 0x80020BE8u, 0xACB30000u, sub_link);
    (void)psx_mod_register_instruction_plugin(ID, 0x80020C94u, 0xACB30000u, sub_link);
    (void)psx_mod_register_instruction_plugin(ID, 0x80020D48u, 0xACB30000u, sub_link);
    (void)psx_mod_register_instruction_plugin(ID, 0x80020DE4u, 0x0C007FB3u, sub_call); /* recursion */
    (void)psx_mod_register_instruction_plugin(ID, 0x80020E08u, 0x0C008562u, sub_call);
    (void)psx_mod_register_instruction_plugin(ID, 0x80021AB4u, 0x0C008562u, sub_call);
    (void)psx_mod_register_instruction_plugin(ID, 0x800219A4u, 0xACB30000u, sub_link);
    (void)psx_mod_register_instruction_plugin(ID, 0x80021A50u, 0xACB30000u, sub_link);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001F0D4u, 0xAD130000u, world_quad);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001F120u, 0xAD130000u, world_quad);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B10Cu, 0x27BDFFB0u, actor_entry);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001BC50u, 0x27BDFFB0u, actor_entry);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B350u, 0x26F7FFFFu, actor_rtpt);  /* addiu s7,s7,-1 */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001BE18u, 0x26F7FFFFu, actor_rtpt);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B6B0u, 0x8D6E0000u, actor_tri);   /* lw t6,(t3) */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001BF0Cu, 0xC96C0000u, actor_tri);   /* lwc2 SXY0,(t3) */
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B834u, 0xA68A0024u, actor_pkt_a);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B8E8u, 0xA68A001Cu, actor_pkt_b);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001B938u, 0xAE980014u, actor_pkt_c);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001BFF0u, 0xA68A001Cu, actor_pkt_b);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001C09Cu, 0xAE980014u, actor_pkt_c);
    (void)psx_mod_register_instruction_plugin(ID, 0x80018D28u, 0x27BDFF94u, object_entry);
    (void)psx_mod_register_instruction_plugin(ID, 0x80018EA8u, 0x01E0C821u, object_rtpt); /* move t9,t7 */
    (void)psx_mod_register_instruction_plugin(ID, 0x80018FE8u, 0x31E10020u, object_pkt);  /* andi at,t7,0x20 */
}
