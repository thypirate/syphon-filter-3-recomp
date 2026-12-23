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
 *   0x800142F4  FrameEnd entry: the frame's ordering tables were all handed to libgpu (those it still queues for a
 *               busy GPU reach 0x800F5AF8 after it: post_list).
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
 * Lists (Tokyo): 2 clears, 3 the scene (world, characters, objects, shadows), 4 and 5 the HUD. With the GPU's draw time
 * modelled, the lists after the scene usually reach the DMA start after FrameEnd; post_list gives them back to their
 * frame.
 *
 * Depth-tested polygons carry their native PGXP policy into the in-between render. The private target uses
 * the same scene tolerance and character prepass, and fills clear its depth in draw order.
 * 4:3 and native-wide 16:9 (psx_presentation_gpu_wide_layout), with or without vsync. OpenGL only: other
 * renderers keep the native 20 fps. Launcher: Mods > Smooth Motion > Frame rate; SF3_60FPS=1 / 0 overrides it.
 * Debug: mod_cmd sf3_scene [reset | r0/r1 render | w0/w1 walk | f0/f1 motion field | dark | probe X Y |
 * dump PATH N | alpha A | p0/p1 pairing | n0/n1 GPU positions | u0/u1 underlay | lists | untagged L | copies |
 * c0/c1 copy-aware textures | fade0/fade1/fade screen fades (forced off / on, counters) |
 * post0/post1/post after-seal lists (post_list) | ev list/FrameEnd event ring |
 * str1/str0/str stretched in-between triangles | g0/g1/gone back faces of characters | sp0/sp1/spr effect sprites |
 * spin0/spin1/spinf0/spinf1/spinu0/spinu1/spind0/spind1/spinw0/spinw1/spin spinning parts (spin_fit), spindump GRP PATH, spinwatch GRP PATH]. */
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "mod_plugins.h"
#include "mod_memory.h"
#include "gpu.h"
#include "gpu_primitive_reject.h"
#include "gpu_gl_renderer.h"
#include "gpu_render.h"
#include "cpu_state.h"
#include "pgxp.h"
#include "presentation_gpu.h"

extern uint32_t sf3_right_stick_camera_handoff(void);

/* Decided at activation: the launcher's Frame rate option, or SF3_60FPS=1 / 0 for a test run. */
static int s_on;
static int on(void) { return s_on; }
static int s_render_on = 1, s_walk_on = 1, s_field_on = 1, s_pair_on = 1; /* debug: mod_cmd sf3_scene r0/r1, w0/w1 */
static int s_overlay_on = 1; /* debug: o0/o1, the newer frame's draws onto the shown buffer (overlay_emit) */
static int s_filter; /* the native renderer's texture filter, read per in-between (render_pair); see tri_filter */

/* ------------------------------------------------------------------------------------------------------------ */
/* Source tags                                                                                                   */

static uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h ^= h >> 31;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 29;
    return h;
}
static uint32_t s_room, s_room_a3, s_actor_inst, s_obj_inst, s_obj_model;
/* The projection's focal lengths in pixels for x and y. SF3 scales its matrices' first two rows against the third
 * (H is 38 in Colombia, the screen's focal length about 250): f = H |row| / |row 3| undoes that, so (x/f, y/f, z)
 * is the true view space, where a turning part keeps its shape (spin_fit). */
static void gte_focal(const struct CPUState* cpu, float f[2]) {
    const uint32_t* c = cpu->gte_ctrl;
    const double r[9] = {(int16_t)c[0], (int16_t)(c[0] >> 16), (int16_t)c[1], (int16_t)(c[1] >> 16), (int16_t)c[2],
                         (int16_t)(c[2] >> 16), (int16_t)c[3], (int16_t)(c[3] >> 16), (int16_t)c[4]};
    const double n2 = sqrt(r[6] * r[6] + r[7] * r[7] + r[8] * r[8]), h = (double)(c[26] & 0xFFFFu);
    f[0] = f[1] = 0;
    if (n2 < 1) return;
    f[0] = (float)(h * sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]) / n2);
    f[1] = (float)(h * sqrt(r[3] * r[3] + r[4] * r[4] + r[5] * r[5]) / n2);
}
static struct { uint64_t sources, no_projection, bound, bind_full, cache_miss; } s_tag;

typedef struct { float x, y, z; } P3;
/* A transformed source vertex: its tag and its exact homogeneous projection, read from the GTE right after the
 * RTPT that produced it. */
typedef struct { uint64_t tok; P3 p; float nz, f[2]; uint32_t grp, call; uint16_t sz; uint8_t affine, world, sprite, derived; } SrcV; /* nz: projection near
 * plane; grp: the drawing call's instance (spin_fit: one rigid part), f: its focal lengths (gte_focal); affine:
 * a screen-space vertex (subdivision) the native frame textures affinely; sprite: an effect sprite's corner (SPR_* bits,
 * sprite_sort); call: the renderer call of this frame that transformed it (split views, below; 0: unknown) */

/* Two-player split screen. The arena draws the frame twice, once per player, each into its half of the frame (draw
 * areas the left and the right half), with the same rooms, instances and models through each player's camera: every
 * vertex both players see is transformed twice under one tag, and the tags of one half paired with the other half's
 * copies (ambiguous in the frame's map, or the older frame's copy from the other camera). Each half is its own view: a
 * triangle's tags carry its half (view_tok), so tags pair only within one player's view, and the camera map (rep_fit)
 * is fitted per half. The half is known when the lists are walked (the draw area); vertices the lists do not draw
 * (staged, subdivision corners) learn it from their renderer call: every call draws into one view only. */
#define CALL_CAP 8192u
static uint32_t s_call = 1;           /* this frame's renderer calls (world, character, object entries), from 1 */
static uint8_t s_call_view[CALL_CAP]; /* each call's view as the walk saw it: bit 0 left, bit 1 right */
static uint64_t view_tok(uint64_t tok, uint8_t view) { return view && tok ? mix(tok, 0x5649u + view) | 1u : tok; }
static uint8_t call_view(uint32_t call) { /* 1 or 2: the call's half; 0 none or both (not usable) */
    const uint8_t v = call && call < CALL_CAP ? s_call_view[call] : 0;
    return v == 1 || v == 2 ? v : 0;
}
static void call_begin(void) {
    if (s_call < CALL_CAP) s_call++;
}

/* The renderers keep transformed vertices in a cache (8-byte entries) and build packets from it later, through
 * arithmetic (packed depth|y|x words), so the tag cannot ride on the word itself: it is kept here by the cache
 * entry's address, and bound to the packet word's address when the packet is complete. */
#define SPR_CORNER 1u /* SrcV.sprite bits (sprite_sort) */
#define SPR_FIRST 2u
#define SPR_LAST 4u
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
/* A binding stays readable for BIND_AGES frames: the game sends some packets again in later frames without rebuilding
 * them. Night vision draws each character's silhouette from the last three frames as a thermal trail (0x8001B10C's
 * flat path, bound at 0x8001B938; cyan the newest, sent a frame after it was built, then blue, then dark blue).
 * Each age is its own instance (the tag mixed with the age): the trail's blue layer moves from the older frame's
 * blue layer, not from the cyan one with the same tag. Unbound, the layers were untagged screen pieces matched to the
 * older frame by guesswork and cracked and shimmered in between. */
#define BIND_AGES 4u
static uint64_t aged_tok(uint64_t tok, uint32_t age) { return mix(tok, 0xA6E0u + age) | 1u; }
static int bind_live(const BindEnt* e) { return e->gen && (uint32_t)(s_gen - e->gen) < BIND_AGES; }
static void bind(uint32_t addr, const SrcV* v) {
    if (!v->tok) return;
    const uint32_t word = psx_mod_read_word(addr);
    uint32_t h = hash_addr(addr, BIND_SIZE);
    for (uint32_t n = 0; n < 64; n++, h = (h + 1) & (BIND_SIZE - 1)) {
        BindEnt* e = &s_bind[h];
        if (!bind_live(e) || e->addr == addr) {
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
        if (!bind_live(e)) return 0;
        if (e->addr == addr) {
            if (e->word != word) return 0; /* rewritten since (e.g. near-plane clipping) */
            *out = e->v;
            if (e->gen != s_gen) {
                out->tok = aged_tok(out->tok, s_gen - e->gen);
                out->call = 0; /* an older frame's call */
            }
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
        s.call = s_call;
        s.p.x = p.x; s.p.y = p.y; s.p.z = p.z;
        s.nz = p.near_z;
        s.sz = (uint16_t)cpu->gte_data[17 + k];
        if (s_nstage < STAGE_CAP) s_stage[s_nstage++] = s;
    } else s_tag.no_projection++;
    return s;
}
static uint64_t vkey(const struct CPUState* cpu, uint64_t base, uint32_t k) {
    return mix(mix(base, cpu->gte_data[2 * k]), cpu->gte_data[2 * k + 1] & 0xFFFFu);
}
/* The same for night vision's trail (bound(): a layer sent `age` frames after it was built carries its tags mixed with
 * the age). A layer is a silhouette of an older frame, so the vertices that frame transformed but did not draw are
 * staged again under the layer's tags, per frame for BIND_AGES frames: a spinning character's layer that turns a
 * face toward the camera then has the older position of a corner the older layer culled. Without them those corners
 * had no older position and followed the camera's motion field while the character spun in place: spikes from the
 * silhouettes in between (cards3 slot 2, 17 per 240 vblanks). Characters only (0x8001B10C draws the trail). */
#define TRAIL_CAP 8192u
typedef struct { uint32_t gen, n; SrcV v[TRAIL_CAP]; } Trail;
static Trail s_trail[BIND_AGES];
static void trail_stage(const SrcV* v) {
    if (!v->tok) return;
    Trail* t = &s_trail[s_gen % BIND_AGES];
    if (t->gen != s_gen) { t->gen = s_gen; t->n = 0; }
    if (t->n < TRAIL_CAP) t->v[t->n++] = *v;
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
/* a3: the room's instance. The game draws one room's data at several places in a frame with other transforms (Tokyo
 * hotel, bellhop scene: rooms 0x801BE668 and 0x801BE8D4 twice each, a3 0x801AA44C / 0x801AA670 and 0x801AA07C /
 * 0x801AA2A0; a3 stays the same for an instance from frame to frame). With the room pointer alone those copies shared
 * their tags and were ambiguous: not interpolated, only moved by the motion field (a door frame's edge). */
static void world_entry(struct CPUState* cpu, uint32_t a) {
    (void)a;
    if (!on()) return;
    call_begin();
    s_room = cpu->gpr[4];
    s_room_a3 = cpu->gpr[7];
}
static void world_rtpt(struct CPUState* cpu, uint32_t a) { /* 0x8001E8AC */
    (void)a;
    if (!on()) return;
    const uint64_t base = mix(mix(0x57, s_room), s_room_a3);
    for (uint32_t k = 0; k < 3; k++) {
        SrcV v = gte_vertex(cpu, k, vkey(cpu, base, k));
        v.grp = (uint32_t)(base >> 32) | 1u;
        gte_focal(cpu, v.f);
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
static int background_mark_enabled(void) {
    return gr_backend() == GR_BACKEND_OPENGL && gl_renderer_get_pgxp_depth();
}
/* The background call at 0x8001D640 selects world model type 0xF0 and
 * links its completed packets into the far OT bucket. The title's PGXP
 * observers share the link sites with the optional Smooth Motion hooks. */
/* $ra cannot tell the background call apart: the world renderer's own calls (0x8001E84C, 0x8001E85C, 0x8001E8B4)
 * overwrite it before any packet is written, so the check never matched and the backdrop's near triangles (SZ >= 1024)
 * stayed depth-tested. They then hid the ground drawn after them (the TRIAGE black bar). Track the call instead:
 * set just before the jal at 0x8001D640, cleared at its return address. */
static int s_background_call;
static void background_call_begin(const struct CPUState* cpu, uint32_t address) {
    (void)cpu; (void)address;
    s_background_call = 1;
}
static void background_call_end(const struct CPUState* cpu, uint32_t address) {
    (void)cpu; (void)address;
    s_background_call = 0;
}
static void mark_background_packet(const struct CPUState* cpu, uint32_t address) {
    if (!s_background_call || cpu->gpr[T0] - cpu->gpr[S4] != 0x1FF8u) return;
    const unsigned corners = (address & 0x1FFFFFFFu) == 0x1EEF0u ? 3 : 4;
    const uint32_t packet = cpu->gpr[S3];
    for (unsigned i = 0; i < corners; i++)
        psx_mod_pgxp_mark_painter_order(packet + 8 + i * 12);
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
static void actor_entry(struct CPUState* cpu, uint32_t a) {
    (void)a;
    if (!on()) return;
    call_begin();
    s_actor_inst = cpu->gpr[7];
}
static void actor_rtpt(struct CPUState* cpu, uint32_t a) { /* 0x8001B350 / 0x8001BE18 */
    (void)a;
    if (!on()) return;
    const uint64_t base = mix(0x41, s_actor_inst);
    for (uint32_t k = 0; k < 3; k++) {
        SrcV v = gte_vertex(cpu, k, mix(base, cpu->gpr[FP] + 8 * k));
        v.grp = (uint32_t)(base >> 32) | 1u;
        gte_focal(cpu, v.f);
        cache_put(cpu->gpr[T9] + 8 * k, &v);
        trail_stage(&v);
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
    call_begin();
    s_obj_model = cpu->gpr[4];
    s_obj_inst = cpu->gpr[20];
}
static void object_rtpt(struct CPUState* cpu, uint32_t a) { /* 0x80018EA8 */
    (void)a;
    if (!on()) return;
    const uint64_t base = mix(mix(0x4F, s_obj_inst), s_obj_model);
    for (uint32_t k = 0; k < 3; k++) {
        s_face[k] = gte_vertex(cpu, k, vkey(cpu, base, k));
        s_face[k].grp = (uint32_t)(base >> 32) | 1u;
        gte_focal(cpu, s_face[k].f);
    }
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
 * does. A corner behind the camera (saturated) takes the homogeneous mix instead, as the near-clip mod attaches it,
 * and so does a new corner the near-clip mod placed at its projection (geometry correction on, a few pixels off
 * the game's corner: sf3_subdiv_corner_placed): the native frame draws it there, perspective-correct.
 *
 * How each new corner was built (its parents and weights) is staged per frame and kept in the frame's record: the
 * game re-subdivides every frame by size, so a polygon can gain or lose a level between two frames and a corner of
 * the newer one may have no older counterpart. It is then rebuilt in the older frame from its parents, as the game
 * would have built it there (render_pair, old_vertex). */
typedef struct { uint64_t tok, par[4]; float w[4]; uint32_t call; uint8_t homog; } Deriv; /* call: its source's */
#define DERIV_CAP 8192u
static Deriv s_deriv[DERIV_CAP];
static uint32_t s_nderiv;
typedef struct { int ok, quad; SrcV v[4]; float u[4], v_[4]; } SubCtx;
static SubCtx s_sub;
static struct { uint64_t calls, ctx, corners, tagged, unplaced; } s_subs;
static const uint32_t k_xy[4] = {8, 0x14, 0x20, 0x2C}, k_uv[4] = {0xC, 0x18, 0x24, 0x30};

/* Original packets for Smooth Motion's near spinning groups. The emitted packets can lose every projected
 * corner, so track their source independently of the vertex tags. The DMA walker sees the same addresses
 * as the CPU hooks, in the cached RAM alias. */
#define SUB_SOURCE_CAP 2048u
#define SUB_PACKET_CAP 16384u
typedef struct {
    P3 p[4];
    float nz;
    uint32_t grp, rgb[4];
    uint16_t uv[4], tpage, clut, sz[4];
    uint8_t n, cmd;
} SubSource;
typedef struct { uint32_t addr, gen; uint16_t source; } SubPacket;
static SubSource s_sub_sources[SUB_SOURCE_CAP];
static SubPacket s_sub_packets[SUB_PACKET_CAP];
static uint16_t s_nsub_sources;
static uint16_t s_sub_source;
static uint32_t s_sub_gen = 1;

static SubPacket* sub_packet(uint32_t addr, int add) {
    addr &= 0x1FFFFCu;
    uint32_t h = hash_addr(addr, SUB_PACKET_CAP);
    for (unsigned n = 0; n < 32; n++, h = (h + 1) & (SUB_PACKET_CAP - 1)) {
        SubPacket* p = &s_sub_packets[h];
        if (p->gen == s_sub_gen && p->addr == addr) return p;
        if (p->gen != s_sub_gen) {
            if (!add) return NULL;
            *p = (SubPacket){.addr = addr, .gen = s_sub_gen};
            return p;
        }
    }
    return NULL;
}

static uint16_t sub_source(uint32_t packet, uint32_t cmd, const SrcV v[4], int n) {
    SubPacket* entry = sub_packet(packet, 1);
    if (!entry || entry->source) return entry ? entry->source : UINT16_MAX;
    if (s_nsub_sources >= SUB_SOURCE_CAP) return entry->source = UINT16_MAX;
    SubSource* source = &s_sub_sources[s_nsub_sources++];
    *source = (SubSource){.cmd = (uint8_t)cmd};
    entry->source = s_nsub_sources;
    for (int k = 0; k < n; k++)
        if (v[k].grp) { source->grp = v[k].grp; break; }
    /* This layout is the game's Gouraud-textured triangle/quad. Other packets keep the hold. */
    if (!source->grp || (cmd & 0xF4u) != 0x34u) return entry->source;
    for (int k = 0; k < n; k++) {
        if (!v[k].tok || v[k].derived || v[k].grp != source->grp) return entry->source;
        source->p[k] = v[k].p;
        source->sz[k] = v[k].sz;
        source->rgb[k] = psx_mod_read_word(packet + k_xy[k] - 4) & 0xFFFFFFu;
        source->uv[k] = psx_mod_read_half(packet + k_uv[k]);
        source->nz = fmaxf(source->nz, v[k].nz);
    }
    source->n = (uint8_t)n;
    source->tpage = psx_mod_read_half(packet + k_uv[1] + 2);
    source->clut = psx_mod_read_half(packet + k_uv[0] + 2);
    return entry->source;
}

/* The world renderer's deferred size test sees the packet before it is emptied for subdivision. Its
 * cache corners are original GTE vertices even when the packed words have since been clipped. */
void sf3_scene_sub_source(uint32_t packet, unsigned n) {
    if (on()) (void)sub_source(packet, psx_mod_read_word(packet + 4) >> 24, s_face, (int)n);
}

int sf3_subdiv_corner_placed(struct CPUState* cpu, int i); /* sf3_near_clip.c */
static int sat_word(uint32_t w) {
    const int32_t x = (int32_t)(w << 21) >> 21, y = (int32_t)(w << 5) >> 21;
    return x == -1024 || x == 1023 || y == -1024 || y == 1023;
}
static void sub_call(struct CPUState* cpu, uint32_t a) { /* jal 0x8001FECC / 0x80021588, a0 = source packet */
    s_sub.ok = 0;
    s_sub_source = 0;
    if (!on()) return;
    s_subs.calls++;
    const uint32_t a0 = cpu->gpr[4];
    SubCtx c;
    memset(&c, 0, sizeof c);
    const uint32_t cmd = psx_mod_read_word(a0 + 4) >> 24;
    c.quad = (cmd & 8) != 0;
    const int n = c.quad ? 4 : 3;
    int complete = 1;
    for (int k = 0; k < n; k++) {
        if (!bound(a0 + k_xy[k], psx_mod_read_word(a0 + k_xy[k]), &c.v[k])) complete = 0;
        const uint16_t t = psx_mod_read_half(a0 + k_uv[k]);
        c.u[k] = (float)(t & 0xFF);
        c.v_[k] = (float)(t >> 8);
    }
    const SubPacket* parent = sub_packet(a0, 0);
    if (parent) s_sub_source = parent->source;
    else if (a == 0x8001FE78u || a == 0x8001FEA8u) s_sub_source = sub_source(a0, cmd, c.v, n);
    else s_sub_source = UINT16_MAX;
    if (!complete) return;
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
    if (!on()) return;
    const uint32_t s3 = cpu->gpr[19];
    const SubPacket* parent = sub_packet(cpu->gpr[4], 0);
    const uint16_t source = parent ? parent->source : s_sub_source;
    SubPacket* child = sub_packet(s3, 1);
    if (child) child->source = source ? source : UINT16_MAX;
    if (!s_sub.ok) return;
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
        /* sf3_near_clip.c may draw the corner at its projection (the homogeneous mix below), not at the game's
         * screen midpoint: then the in-betweens put it there too. */
        int corner = -1, near = sat_word(word) || sf3_subdiv_corner_placed(cpu, i), world = 1;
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
            dv->call = s_sub.v[0].call;
            for (int j = 0; j < 4; j++) {
                dv->par[j] = w[j] > 0 ? s_sub.v[j].tok : 0;
                dv->w[j] = w[j] > 0 ? w[j] : 0;
            }
        }
        d.world = (uint8_t)world;
        d.grp = s_sub.v[0].grp;
        d.call = s_sub.v[0].call;
        d.f[0] = s_sub.v[0].f[0];
        d.f[1] = s_sub.v[0].f[1];
        if (corner >= 0) d = s_sub.v[corner]; /* a source corner: the same vertex as its neighbours' */
        else if (near) { d.tok = tok; d.p.x = hx; d.p.y = hy; d.p.z = z; d.derived = 1; }
        else {
            d.tok = tok;
            d.p.z = z;
            d.p.x = (float)((int32_t)(word << 21) >> 21) * z;
            d.p.y = (float)((int32_t)(word << 5) >> 21) * z;
            d.affine = 1;
            d.derived = 1;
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
#define MAP_NO_OFFSET INT16_MIN

typedef struct {
    PsxPresentationMaterial m; /* clip is relative to the draw area's origin; texture_version set at render */
    int16_t dx, dy;            /* screen -> area-relative: draw offset minus area origin */
    int16_t ax, ay;            /* draw area origin (selects the frame's buffer) */
    uint8_t proj;              /* bit k: vertex k has a projection */
    uint8_t textured;
    uint8_t list, kind;        /* the frame's list it came from (submission order); 1 polygon 2 rect 3 line 4 fill */
    uint16_t pkt;              /* packet index within its list */
    uint16_t sub_source;       /* original packet of this subdivision, or UINT16_MAX if unknown */
    uint8_t skip;              /* debug: kept for the probe only (the GPU rejects it) */
    uint8_t zero;              /* the game collapsed its corners (no area at ux/uy, before the weld): no pixel */
    uint8_t depth;             /* PSX_PRESENTATION_DEPTH or PSX_PRESENTATION_SCENE_DEPTH */
    float native_sz[3];        /* value-validated SZ the native renderer reads from the packet */
    float near_z;              /* the vertices' projection near plane (0: none): nearer vertices are clipped */
    uint8_t affine;            /* has a screen-space subdivision vertex: textured affinely, as the native frame */
    uint8_t world;             /* bit k: vertex k is static level geometry */
    uint8_t gpu_persp;         /* textured: the GPU textures it perspective-correct (every corner word carries its
                                * projection's depth, pgxp_peek_precise_word), else affinely */
    uint8_t gpu_clip;          /* the GPU clips this packet at the near plane (gpu.c native_wide_projective_draw) */
    uint8_t sat;               /* textured, a vertex word saturated or the packet is oversize, every word projected:
                                * the GPU draws it from that projection, clipped at the near plane, no size limit */
    uint8_t far;               /* bit k: the GPU draws vertex k away from its projection (near the camera without
                                * geometry correction: the hardware's clamped division) */
    float gx[3], gy[3];        /* where the GPU draws each vertex (pre-offset screen; precise or the word) */
    float ux[3], uy[3];        /* the same before the weld */
    uint8_t drawn;             /* bit k: gx/gy came from drawn_position (else the word, or unset for rects/fills) */
    uint8_t tracked;           /* the GPU had a PGXP position for a corner: proven 3D geometry (gpu.c
                                * prepare_precise_triangle any_precise), which the "stable" texture filter samples */
    uint8_t band;              /* widescreen: a candidate bar/fill, widened like the native renderer (widened()) */
    int16_t sx[3], sy[3];      /* native screen positions (pre-offset; absolute VRAM for fills, see dx/dy) */
    P3 p[3];                   /* homogeneous projection: x/z, y/z in screen pixels */
    uint64_t tok[3];
    uint8_t u[3], v[3];
    uint32_t rgb[3];
    int16_t rx, ry, ru, rv;    /* rectangles: top-left position and texel, for continuous u/v */
    uint32_t addr;             /* debug: the address of the packet's command word (polygons) */
    uint8_t sprite;            /* bit k: corner k is an effect sprite's (sprite_sort): its colour is interpolated too */
    uint8_t sprite_life;       /* SPR_FIRST / SPR_LAST: the first / last game frame of the sprite's particle's life */
    uint32_t grp;              /* the drawing call's instance of its tagged corners (SrcV.grp; 0: none) */
    float f[2];                /* and its projection's focal lengths (gte_focal) */
    uint8_t view;              /* split screen: 1 the left half's view, 2 the right half's (split_view); 0 the frame */
} Tri;
static uint32_t presentation_mark(const Tri* t); /* the in-between's mask3d mark of t (below) */
typedef struct {
    _Atomic uint64_t seq;      /* frame number; changes when the slot is reused */
    _Atomic int post;          /* after-seal lists (post_list): 0 open, 1 being appended, 2 closed (in use) */
    uint32_t ntris, dropped, unsupported;
    uint32_t camera_handoff;   /* orbit handoff generation at capture */
    int16_t ax, ay;            /* the frame's buffer: draw area holding most triangles */
    uint8_t main_list;         /* the list holding most projected triangles (the 3D scene; SF3: list 3) */
    uint64_t texture;          /* VRAM snapshot version, set on the render thread */
    uint32_t tok_verts, proj_verts, ambiguous, staged;
    uint32_t n_check, n_set, n_semi, n_flat, n_breaks; /* material mix, and how often batching would break */
    uint16_t nsub_sources;
    SubSource sub_sources[SUB_SOURCE_CAP];
    Tri tris[MAX_TRIS];
    uint64_t key[MAP_SIZE];
    P3 val[MAP_SIZE];
    uint8_t amb[MAP_SIZE];
    float gx[MAP_SIZE], gy[MAP_SIZE]; /* drawn position of the token (NAN: transformed, not drawn) */
    int16_t odx[MAP_SIZE], ody[MAP_SIZE]; /* the draw offset it was drawn with (MAP_NO_OFFSET: not drawn) */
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
/* The frame's VRAM copies (GP0 0x80), in command order; at: triangles recorded before it. See retarget(). */
#define VCOPY_CAP 64
typedef struct { int16_t sx, sy, dx, dy, w, h; uint32_t at; uint8_t list; uint16_t pkt; } VCopy;
static VCopy s_vcopy[VCOPY_CAP], s_vcopy_last[VCOPY_CAP];
static uint32_t s_nvcopy, s_nvcopy_last;
static uint8_t s_vcopy_lost; /* a copy not recorded (full, or wrapping the VRAM edge): no retargeting this frame */
static struct { uint64_t overwritten, retargeted, kept; } s_vret;
static int s_retarget_on = 1; /* debug: mod_cmd sf3_scene c0/c1 */
static int32_t sext11(uint32_t v) { return (int32_t)(v << 21) >> 21; }

static void display_width_refresh(void);
static Rec* rec_begin(void) {
    Rec* r = &s_rec[s_seq % SLOTS];
    display_width_refresh();
    atomic_store(&r->seq, 0); /* invalid while filling */
    atomic_store(&r->post, 0);
    r->ntris = r->dropped = r->unsupported = 0;
    /* FrameEnd can seal this scene after input has selected the next camera. */
    r->camera_handoff = sf3_right_stick_camera_handoff();
    r->tok_verts = r->proj_verts = r->ambiguous = 0;
    s_nvcopy = 0;
    s_vcopy_lost = 0;
    return r;
}

/* A packet's frame buffer: its draw area's top-left corner. The two-player split screen (ARENA, level 29) draws the
 * right player's view with the draw area's right half of the frame (192..383 of a 384-wide frame at x 0, lists 4 and
 * 6; the left view 0..191, lists 3 and 5): it belongs to the frame at x 0 and its clip says which half. Keyed on its
 * own corner, it was a second "buffer" that seal() dropped, so the in-betweens drew no right view: at 4:3 the right
 * half was black but for the shared HUD text, in a wide view the left player's camera filled it.
 * The width is the game's own display width (384 here), from the GPU display registers. gpu_ws_display_width() gives
 * one player's half (192) while the framework widens each half of a split screen (ws_local_viewport_layout): in a
 * wide view the right half was a second buffer again, and every in-between was refused (wrong_area). */
/* Read once per frame record (rec_begin): gpu_get_display_info() derives the whole display mode, too much work for
 * every packet. */
static int s_disp_w;
static void display_width_refresh(void) {
    GpuDisplayInfo di;
    gpu_get_display_info(&di);
    s_disp_w = (int)di.width;
}
static int display_width(void) { return s_disp_w; }
static void area_of(int16_t* ax, int16_t* ay) {
    const int left = (int)(s_e3 & 0x3FF), right = (int)(s_e4 & 0x3FF);
    *ax = (int16_t)(left > 0 && right + 1 == 2 * left && 2 * left == display_width() ? 0 : left);
    *ay = (int16_t)((s_e3 >> 10) & 0x1FF);
}
static void clip_of(Tri* t) {
    t->m.clip[0] = (int16_t)((s_e3 & 0x3FF) - t->ax);
    t->m.clip[1] = (int16_t)(((s_e3 >> 10) & 0x1FF) - t->ay);
    t->m.clip[2] = (int16_t)((s_e4 & 0x3FF) - t->ax);
    t->m.clip[3] = (int16_t)(((s_e4 >> 10) & 0x1FF) - t->ay);
}
/* The split-screen half a packet draws into: its clip exactly the left or the right half of the frame (as
 * wide_clip_x tests it), else 0. */
static uint8_t split_view(const Tri* t) {
    const int w = display_width(), half = w / 2;
    if (w < 2 || (w & 1)) return 0;
    if (t->m.clip[0] == 0 && t->m.clip[2] == half - 1) return 1;
    if (t->m.clip[0] == half && t->m.clip[2] == w - 1) return 2;
    return 0;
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
    t->view = split_view(t);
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
#define WELD_SPREAD 1.05f /* px: the weld moves a vertex by less than a pixel on each axis (below) */
typedef struct { uint32_t key, frame; float x, y; uint16_t sz; } WeldSlot;
static WeldSlot s_weld[WELD_CAP];
static struct { uint64_t verts, moved, far, welded; } s_nat;
int gpu_pgxp_weld_enabled(uint64_t* hits); /* gpu.h */
static int s_native_on = 1; /* debug: mod_cmd sf3_scene n0/n1 */
/* gx/gy (and ux/uy before the weld): the GPU's drawn position of a corner, also for a word with no projection:
 * the GPU still draws its PGXP position (gpu.c pgxp_get_precise_vertex), and welds it. Screen pieces paired with the
 * older frame (render_pair) are lerped between these: between the integer words, a piece sat up to a native pixel off
 * the game frame and its edges jumped at 20 Hz. */
static int s_weld_tri; /* polygon(): corners (bit k) the GPU welds (gpu.c: the longest precise edge is at least
                        * PGXP_WELD_MIN_EDGE = four pixels, and no other corner of the triangle has the same integers) */
static void drawn_position(Tri* t, int k, uint32_t addr, uint32_t word) {
    const int ix = t->sx[k], iy = t->sy[k];
    int32_t x16 = ix * 65536, y16 = iy * 65536;
    uint16_t sz = 0;
    const int src =
        gte_geometry_correction_enabled() ? pgxp_peek_precise_vertex_depth(addr, word, ix, iy, &x16, &y16, &sz) : 0;
    t->native_sz[k] = (float)sz;
    if (sz == UINT16_MAX) {
        const float full = pgxp_get_unclamped_depth(addr, word);
        if (full > 0) t->native_sz[k] = full;
    }
    float x = (float)x16 / 65536.0f, y = (float)y16 / 65536.0f;
    t->ux[k] = x;
    t->uy[k] = y;
    if (src && (s_weld_tri >> k & 1)) {
        const int vx = ix + t->dx + t->ax, vy = iy + t->dy + t->ay; /* the GPU's key: with the draw offset */
        const uint32_t key = (uint32_t)(uint16_t)vx | ((uint32_t)(uint16_t)vy << 16), frame = (uint32_t)s_seq;
        const uint32_t h = (key * 2654435761u) >> 20;
        for (uint32_t n = 0; n < 16; n++) {
            WeldSlot* w = &s_weld[(h + n) & (WELD_CAP - 1)];
            if (w->frame != frame) { w->frame = frame; w->key = key; w->x = x; w->y = y; w->sz = sz; break; }
            if (w->key != key) continue;
            if (sz && w->sz && abs((int)w->sz - (int)sz) > 1) break; /* gpu.c PGXP_WELD_MAX_DZ: another vertex */
            if ((w->x != x || w->y != y) && fabsf(w->x - x) < 1.0f && fabsf(w->y - y) < 1.0f) {
                x = w->x; y = w->y;
                s_nat.welded++;
            }
            break;
        }
    }
    t->gx[k] = x;
    t->gy[k] = y;
    t->drawn |= (uint8_t)(1u << k);
    if (src) t->tracked = 1;
}
static void native_position(Tri* t, int k, uint32_t addr, uint32_t word, P3* p) {
    drawn_position(t, k, addr, word);
    const float x = t->gx[k], y = t->gy[k];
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

static int s_drawn_precise; /* polygon(): the GPU draws this packet's corners at their PGXP positions */
static void vertex(Tri* t, int k, uint32_t word, uint32_t addr, uint32_t rgb, uint32_t uv) {
    t->sx[k] = (int16_t)sext11(word);
    t->sy[k] = (int16_t)sext11(word >> 16);
    t->gx[k] = t->ux[k] = (float)t->sx[k];
    t->gy[k] = t->uy[k] = (float)t->sy[k];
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
            if (b.grp) {
                t->grp = b.grp;
                t->f[0] = b.f[0];
                t->f[1] = b.f[1];
            }
            if (b.sprite) {
                t->sprite |= (uint8_t)(1u << k);
                t->sprite_life |= (uint8_t)(b.sprite & (SPR_FIRST | SPR_LAST));
            }
            native_position(t, k, addr, word, &t->p[k]);
            t->tok[k] = view_tok(b.tok, t->view);
            if (t->view && b.call && b.call < CALL_CAP) s_call_view[b.call] |= t->view;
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
        } else if (s_drawn_precise) drawn_position(t, k, addr, word);
    }
}

static struct { unsigned diff; } s_cmp; /* debug lc: saturated-packet vertices moved to the GPU's projection */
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
    const SubPacket* sub = a[0] ? sub_packet(a[0] - 4, 0) : NULL;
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
    /* Match the native draw path for saturated, oversize and explicitly
     * marked near-clip packets. Reconstruct the same projections for the
     * in-between frames. */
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
    /* The GPU takes that path for textured packets only, and only when every vertex word has a projection
     * (gpu.c native_wide_projective_draw); otherwise it draws the words, or drops an oversize packet. A record at
     * depth 0 (a corner in the camera plane, sf3_near_clip.c's exact view depth) counts too: the GPU clips it like
     * any other. Refused here, the in-betweens drew a wall beside the camera from its clamped words (affine, point
     * sampled) while the game frames drew it clipped and filtered: the wall flickered at 20 Hz. */
    PGXPProjection lp[4];
    if (!tex) sat = 0;
    const int marked = !sat && tex && xya[0] && psx_mod_near_clip_enabled() &&
        psx_mod_pgxp_wide_projection_marked(xya[0], xy[0]);
    int projections = sat || marked;
    int near_marked = 0;
    for (int v = 0; v < nv && projections; v++) {
        projections = xya[v] && pgxp_load_projection(xya[v], xy[v], &lp[v]);
        if (projections && lp[v].z < lp[v].near_z)
            near_marked = 1;
    }
    sat = projections && (sat || near_marked);
    const uint8_t gpu_clip = (uint8_t)(!psx_mod_near_clip_enabled() || sat);
    int band = 0;
    if (nv == 4 && !tex && !gour) {
        const int x0 = sext11(xy[0]), x1 = sext11(xy[1]), x2 = sext11(xy[2]), x3 = sext11(xy[3]);
        const int y0 = sext11(xy[0] >> 16), y1 = sext11(xy[1] >> 16), y2 = sext11(xy[2] >> 16),
                  y3 = sext11(xy[3] >> 16);
        band = x0 == x2 && x1 == x3 && y0 == y1 && y2 == y3 && x1 > x0 && y2 > y0;
        if (!band) { /* 4: an axis-aligned rectangle with its corners in another order (gpu.c ws_axis_aligned_quad) */
            const int xs[4] = {x0, x1, x2, x3}, ys[4] = {y0, y1, y2, y3};
            int lx = x0, hx = x0, ly = y0, hy = y0;
            for (int v = 1; v < 4; v++) {
                lx = xs[v] < lx ? xs[v] : lx; hx = xs[v] > hx ? xs[v] : hx;
                ly = ys[v] < ly ? ys[v] : ly; hy = ys[v] > hy ? ys[v] : hy;
            }
            unsigned c = 0;
            for (int v = 0; v < 4; v++)
                c |= xs[v] == lx && ys[v] == ly ? 1u : xs[v] == hx && ys[v] == ly ? 2u : xs[v] == lx && ys[v] == hy ? 4u
                     : xs[v] == hx && ys[v] == hy ? 8u : 16u;
            if (c == 15u) band = 4;
        }
    }
    /* Where the GPU draws a corner without a projection at its PGXP position (gpu.c prepare_precise_triangle): every
     * triangle and quad except the 2D shortcuts, which draw the integer words: a textured quad forming an
     * axis-aligned rectangle in screen and texture space unless all four corners are dataflow-precise
     * (gp0_exec_textured_quad), and an axis-aligned flat quad (gp0_exec_mono_quad's full-screen and band rects). */
    s_drawn_precise = 1;
    if (nv == 4 && !gour) {
        const int ax4 = pxs[0] == pxs[2] && pxs[1] == pxs[3] && pys[0] == pys[1] && pys[2] == pys[3];
        if (!tex) s_drawn_precise = !ax4;
        else if (ax4 && (uv[0] & 0xFF) == (uv[2] & 0xFF) && (uv[1] & 0xFF) == (uv[3] & 0xFF) &&
                 (uv[0] >> 8 & 0xFF) == (uv[1] >> 8 & 0xFF) && (uv[2] >> 8 & 0xFF) == (uv[3] >> 8 & 0xFF)) {
            int n = 0;
            for (int v = 0; v < 4; v++)
                n += xya[v] && pgxp_probe_precise_vertex(xya[v], xy[v], pxs[v], pys[v]) == PGXP_SRC_DATAFLOW;
            s_drawn_precise = n == 4;
        }
    }
    for (int q = 0; q < (nv == 4 ? 2 : 1); q++) {
        Tri* t = new_tri();
        if (!t) return;
        t->addr = a[0];
        t->sub_source = sub ? sub->source : 0;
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
        s_weld_tri = 0;
        if (gte_geometry_correction_enabled() && gpu_pgxp_weld_enabled(NULL)) {
            float qx[3], qy[3], longest = 0;
            for (int k = 0; k < 3; k++) {
                const int a = tris[q][k];
                int32_t x16 = pxs[a] * 65536, y16 = pys[a] * 65536;
                if (xya[a]) (void)pgxp_peek_precise_vertex(xya[a], xy[a], pxs[a], pys[a], &x16, &y16);
                qx[k] = (float)x16 / 65536.0f;
                qy[k] = (float)y16 / 65536.0f;
            }
            for (int k = 0; k < 3; k++) {
                const float ex = qx[(k + 1) % 3] - qx[k], ey = qy[(k + 1) % 3] - qy[k];
                if (ex * ex + ey * ey > longest) longest = ex * ex + ey * ey;
            }
            if (longest >= 16.0f)
                for (int k = 0; k < 3; k++) {
                    const int a = tris[q][k], b = tris[q][(k + 1) % 3], c = tris[q][(k + 2) % 3];
                    if ((pxs[a] != pxs[b] || pys[a] != pys[b]) && (pxs[a] != pxs[c] || pys[a] != pys[c]))
                        s_weld_tri |= 1 << k;
                }
        }
        for (int k = 0; k < 3; k++) {
            const int v = tris[q][k];
            vertex(t, k, xy[v], xya[v], col[v], uv[v]);
        }
        const int selective = psx_mod_selective_depth_enabled();
        const int scene = gl_renderer_get_pgxp_depth();
        if (!(cmd & 2) && (selective || scene)) {
            unsigned marks = PGXP_F_DEPTH | PGXP_F_PAINTER_ORDER;
            for (int k = 0; k < 3 && marks; k++) {
                const int v = tris[q][k];
                marks &= xya[v] ? pgxp_word_depth_flags(xya[v], xy[v]) : 0u;
            }
            if (!(marks & PGXP_F_PAINTER_ORDER)) {
                if (selective && (marks & PGXP_F_DEPTH)) t->depth = PSX_PRESENTATION_DEPTH;
                else if (scene && s_drawn_precise && !sat &&
                         t->native_sz[0] > 0 && t->native_sz[1] > 0 && t->native_sz[2] > 0)
                    t->depth = PSX_PRESENTATION_SCENE_DEPTH;
            }
        }
        if (tex) { /* gpu.c prepare_texture_triangle (not on the 2D rectangle shortcut) */
            int persp = s_drawn_precise;
            for (int k = 0; k < 3 && persp; k++) {
                const int v = tris[q][k];
                persp = xya[v] && pgxp_peek_precise_word(psx_gpu_packet_key(xya[v]), xy[v], NULL);
            }
            t->gpu_persp = (uint8_t)persp;
        }
        if (oversize(t)) t->skip = 1; /* the GPU skips it */
        if (sat) /* drawn from the projection the GPU takes, not a tag's (which can hold the saturated screen value) */
            for (int k = 0; k < 3; k++) {
                const PGXPProjection* L = &lp[tris[q][k]];
                P3* tp = &t->p[k];
                if (!(t->proj >> k & 1) || fabsf(tp->z - L->z) > 0.5f || fabsf(tp->x / tp->z - L->x / L->z) > 1.0f ||
                    fabsf(tp->y / tp->z - L->y / L->z) > 1.0f) {
                    tp->x = L->x; tp->y = L->y; tp->z = L->z;
                    if (L->near_z > t->near_z) t->near_z = L->near_z;
                    t->proj |= (uint8_t)(1u << k);
                    s_cmp.diff++;
                }
            }
        /* Corners the game collapsed onto a line or a point: no area at their precise positions where they have
         * them (a sliver whose integer corners are collinear is still drawn, e.g. along a face plate's edge), else
         * at the words. Before the weld: the weld collapses thin slivers too (a face plate's corners joined to the
         * head's at the mouth line, brow and chin), which have an area in between; skipped there, they left thin
         * dark cracks across Logan's face in the in-betweens. A packet the GPU draws from its projection (sat) is not
         * collapsed by its words: two corners beside the camera saturate to the same word, but the GPU draws the
         * projected triangle, which has an area. Skipped as collapsed, it left a black wedge between the ceiling and a
         * near wall kept whole in the in-betweens only (Tokyo hotel corridor, walking along a wall). */
        t->zero = !sat && fabsf((t->ux[1] - t->ux[0]) * (t->uy[2] - t->uy[0]) - (t->uy[1] - t->uy[0]) * (t->ux[2] - t->ux[0])) < 1e-4f;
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
    /* Drawn where the GPU draws it above 1x (gpu_gl_renderer.c line_to_quad), same corner order: pixel centres p0..p1
     * extended half a pixel along the major axis at both ends, +-0.5 px across the minor axis. The integer quad above
     * (kept for pairing) has another slope on a diagonal, dy / (dx + 1): the in-betweens drew a diagonal HUD line
     * (the radar pointer, the JUMP hint) on other pixels than the game frames and it shimmered at 20 Hz. */
    const float fdx = (float)(x1 - x0), fdy = (float)(y1 - y0);
    float lex, ley, lnx, lny;
    if (xmajor) {
        const float s = fdx < 0.0f ? -1.0f : 1.0f;
        lex = 0.5f * s; ley = fdx != 0.0f ? 0.5f * s * fdy / fdx : 0.0f;
        lnx = 0.0f; lny = 0.5f;
    } else {
        const float s = fdy < 0.0f ? -1.0f : 1.0f;
        ley = 0.5f * s; lex = 0.5f * s * fdx / fdy;
        lnx = 0.5f; lny = 0.0f;
    }
    const float lax = (float)x0 + 0.5f - lex, lay = (float)y0 + 0.5f - ley;
    const float lbx = (float)x1 + 0.5f + lex, lby = (float)y1 + 0.5f + ley;
    const float gq[4] = {lax - lnx, lbx - lnx, lax + lnx, lbx + lnx}, hq[4] = {lay - lny, lby - lny, lay + lny, lby + lny};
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
            t->gx[k] = gq[v];
            t->gy[k] = hq[v];
        }
        t->drawn = 7;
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
            if (w[i + 1] != w[i + 2]) { /* src == dst: a no-op the game uses as a sync */
                const uint32_t sx = w[i + 1] & 0x3FF, sy = (w[i + 1] >> 16) & 0x1FF;
                const uint32_t rw = ((cw - 1) & 0x3FF) + 1, rh = ((ch - 1) & 0x1FF) + 1; /* 0 = the whole extent */
                if (s_nvcopy < VCOPY_CAP && sx + rw <= 1024 && dx + rw <= 1024 && sy + rh <= 512 && dy + rh <= 512) {
                    VCopy* c = &s_vcopy[s_nvcopy++];
                    c->sx = (int16_t)sx; c->sy = (int16_t)sy; c->dx = (int16_t)dx; c->dy = (int16_t)dy;
                    c->w = (int16_t)rw; c->h = (int16_t)rh;
                    c->at = s_fill ? s_fill->ntris : 0;
                    c->list = s_list_cur; c->pkt = s_pkt_cur;
                } else s_vcopy_lost = 1;
            }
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

/* Effect sprites: fire, smoke and the other particle effects. The effect draw loop (0x80013154, its node list at
 * [emitter+0x90]) hands each particle's sprite to libgs GsSortSprite (0x800F70D0, a0 = the GsSPRITE; its only caller is
 * 0x80013400). A rotated or scaled sprite becomes a textured quad whose four corners RotTransPers4 (0x80103AD4)
 * projects, written to the packet at [0x80142EDC] (+8, +0x10, +0x18, +0x20; the command word at +4). Nothing of the
 * world, character or object renderers sees them, so their corners were untagged: in between, a flame stayed at the
 * newer frame's state and only moved with the screen's motion field. The barrel fire (Kazakhstan, user savestate
 * analysis/flames slot 10) is six such sprites (texture page 0BC, palette 768,511, additive): each rises, grows and
 * fades in and out over twelve game frames, then is reborn at the bottom with a new rotation; the texture and its
 * palette never change in VRAM. All of that motion is the sprites' corners and colours, so it is interpolated.
 *
 * Identity: the GsSPRITE's address (an override that declines, so GsSortSprite itself runs unchanged) and its life. The
 * particle holding it (sprite at particle+0x30) counts its life down at particle+0x26 by one per game frame
 * (0x80076B04); at zero the particle is reborn elsewhere (life reloaded at 0x80076B30 / 0x80076BCC, new position and
 * rotation) or freed. A sprite pairs with the older frame's only when it was drawn there and its life went down by
 * exactly one since: a reborn particle starts a new identity (no pair; it fades in, and its last life fades out:
 * sprite_die_build), and so does a sprite whose counter does not behave like that (drawn as the newer frame has it). Paired, a sprite's quad moves corner by corner (its projections,
 * depth H for every corner) and its colour fades with it (render_pair). The rectangle path (unrotated, unscaled
 * sprites: GP0 0x64) has no corners to tag; it pairs like other screen pieces. */
#define SPR_CAP 1024u
#define SPR_PEND 512u
#define SPR_PACKET_PTR 0x80142EDCu /* the game's primitive work pointer: GsSortSprite's packet */
typedef struct { uint32_t addr, gen; uint64_t seen; uint16_t life; } SprEnt;
static SprEnt s_spr[SPR_CAP];
static struct { uint32_t pkt; uint64_t tok; uint8_t life; } s_spr_pend[SPR_PEND];
static uint32_t s_nspr_pend;
static struct { uint64_t sorts, born, quads, bound, no_proj, full, faded, died; } s_sprs; /* faded, died: render thread */
static int s_sprite_on = 1; /* debug: mod_cmd sf3_scene sp0/sp1 */
static int sprite_sort(struct CPUState* cpu) { /* GsSortSprite entry (override that always declines) */
    if (!on() || !s_rec || !s_sprite_on) return 0;
    const uint32_t spr = cpu->gpr[4];
    s_sprs.sorts++;
    if ((spr & 0x1FFFFFFFu) < 0x10u || (spr & 0x1FFFFFFFu) >= 0x200000u) return 0;
    SprEnt* e = NULL;
    for (uint32_t n = 0, h = hash_addr(spr, SPR_CAP); n < SPR_CAP; n++, h = (h + 1) & (SPR_CAP - 1))
        if (!s_spr[h].addr || s_spr[h].addr == spr) { e = &s_spr[h]; break; }
    if (!e || s_nspr_pend >= SPR_PEND) { s_sprs.full++; return 0; }
    const uint16_t life = psx_mod_read_half(spr - 0x30u + 0x26u);
    uint8_t phase = life == 1 ? SPR_LAST : 0; /* 0x80076B0C: life 1 now, it ends at the next update */
    if (e->addr != spr || e->seen + 1 != s_seq || (uint16_t)(life + 1) != e->life) {
        if (e->addr == spr && e->seen + 1 == s_seq && e->life == 1) phase |= SPR_FIRST; /* reborn */
        e->gen++;
        s_sprs.born++;
    }
    e->addr = spr;
    e->seen = s_seq;
    e->life = life;
    s_spr_pend[s_nspr_pend].life = phase;
    s_spr_pend[s_nspr_pend].pkt = psx_mod_read_word(SPR_PACKET_PTR);
    s_spr_pend[s_nspr_pend++].tok = mix(mix(0x5350u, spr), e->gen);
    return 0;
}
/* The frame's sprite quads, complete once its lists go to the GPU (ot_dma): tag their corners. */
static void sprite_bind(void) {
    for (uint32_t i = 0; i < s_nspr_pend; i++) {
        const uint32_t pkt = s_spr_pend[i].pkt;
        if (((psx_mod_read_word(pkt + 4) >> 24) & 0xFCu) != 0x2Cu) continue; /* a GP0 0x64 rectangle */
        s_sprs.quads++;
        for (uint32_t k = 0; k < 4; k++) {
            const uint32_t addr = pkt + 8 + 8 * k, word = psx_mod_read_word(addr);
            PGXPProjection p;
            if (!pgxp_load_projection(addr, word, &p) || fabsf(p.z) <= 0.01f) { s_sprs.no_proj++; continue; }
            SrcV v;
            memset(&v, 0, sizeof v);
            v.tok = mix(s_spr_pend[i].tok, k) | 1u;
            v.p.x = p.x; v.p.y = p.y; v.p.z = p.z;
            v.nz = p.near_z;
            v.sprite = (uint8_t)(SPR_CORNER | s_spr_pend[i].life);
            bind(addr, &v);
            s_sprs.bound++;
        }
    }
    s_nspr_pend = 0;
}

static struct { uint64_t lists, packets, unsupported_cmds; } s_walk;

/* Debug event ring (mod_cmd sf3_scene ev): D list walked (a: triangles, b: draw area x << 16 | y after it), P the
 * same list taken as an after-seal list of the sealed frame, E FrameEnd (a: frame, b: lists before it). */
#define EV_CAP 256u
static struct { char c; uint32_t a, b; } s_ev[EV_CAP];
static uint32_t s_nev;
static void ev(char c, uint32_t a, uint32_t b) {
    s_ev[s_nev % EV_CAP].c = c; s_ev[s_nev % EV_CAP].a = a; s_ev[s_nev % EV_CAP].b = b;
    s_nev++;
}

/* After-seal lists (port of SF1's sf1_scene.c post_list, 2026-12-14/16, with SF2's corrections of 2026-12-22). SF3
 * hands its ordering tables to libgpu's DrawOTag before FrameEnd (0x800142F4); libgpu starts each list's DMA at
 * 0x800F5AF8 (ot_dma walks it there) when the GPU is idle, and queues it while the GPU is still drawing. Up to
 * framework fbac3c467 the GPU drew instantly, so every list reached 0x800F5AF8 before FrameEnd. With the GPU's draw
 * time modelled (psxrecomp c0c18ad61) the scene list keeps the GPU busy: libgpu queues the lists after it (the HUD,
 * and in the in-engine cutscenes the widescreen side bars and letterbox) and its queue sends them after FrameEnd
 * sealed the frame, from its DrawSync callback, into the sealed frame's buffer (Tokyo opening, mod_cmd sf3_scene lists:
 * 59 polygons and lines and 10 rectangles arrived before the next frame's clear, outside its area). Walked into the
 * next frame's record they were dropped: in the Tokyo opening (rel 120-240 after the level save, stepped one vblank
 * at a time) all 35 in-betweens lost the bars on framework edcc0c71. In play the scene list is usually done in time
 * and the HUD lists come before FrameEnd (own frames, below). A list is judged by where and what it draws, not by when it arrives: a list sent after a seal belongs to the
 * sealed frame while every primitive it draws is untagged and in that frame's draw area (an empty list: while the
 * draw area stays there), with no unsupported packet. Its triangles go to the sealed frame's record, numbered after
 * the frame's own lists (as they were numbered when they all came before FrameEnd). The first list that is not ends
 * that; the next frame's clear draws in the other buffer. VRAM copies in such a list stay in the walk's copy list
 * (s_vcopy): the GPU runs them after the sealed frame and before every triangle of the next one.
 * The provider may use the sealed record before its lists arrive (a heavy scene keeps the GPU busy past the next
 * vblank), so each sealed record starts with a stand-in: the last complete after-seal set, moved into this frame's
 * buffer (positions are area-relative; fills address VRAM directly, so their corners move with the area). The frame's
 * own lists replace it once they are as many as the stand-in's (no half HUD in an in-between), or when the set ends
 * with fewer, under the record's lock: the provider closes a record (post 2) before its first use, so the render
 * thread never reads a record being appended to; lists arriving after that leave the stand-in (counted late). A frame
 * whose lists after the scene came before its seal (the GPU was idle) gets no stand-in: its own HUD is already in the
 * record, and any later list of it is appended at once. */
static Rec* s_post;          /* the sealed frame taking after-seal lists, or NULL */
static uint64_t s_post_seq;  /* its frame number (a record reused since is no longer it) */
static uint8_t s_post_list;  /* its list number of the first after-seal list */
static uint8_t s_post_rel;   /* the relative number of its next after-seal list */
static uint32_t s_post_base; /* its triangle count before the stand-in (post_prefill) */
static int s_post_swapped;   /* its own lists replaced the stand-in (or it needs none) */
/* The last complete after-seal set (the next frame's stand-in) and the one being collected; list = relative number. */
#define HUD_CAP 4096u
static Tri s_hud[HUD_CAP], s_hud_next[HUD_CAP];
static uint32_t s_nhud, s_nhud_next;
static int16_t s_hud_ax, s_hud_ay; /* the stand-in's draw area */
static uint8_t s_hud_lists, s_hud_next_lists; /* lists with triangles in each set */
static struct { uint64_t lists, empty, tris, late, ended, full, prefilled, swapped, at_end, own, copies; } s_postc;
static int s_post_on = 1; /* debug: mod_cmd sf3_scene post0 / post1 (SF3_POST_LISTS=0) */
/* Triangle t of an after-seal set (relative list rel), placed in record r drawn in area (ax, ay). */
static void post_place(const Rec* r, Tri* t, uint8_t rel, int16_t ax, int16_t ay) {
    const int ddx = r->ax - ax, ddy = r->ay - ay;
    if (t->kind == 4 && (ddx || ddy)) {
        for (int k = 0; k < 3; k++) { t->sx[k] = (int16_t)(t->sx[k] + ddx); t->sy[k] = (int16_t)(t->sy[k] + ddy); }
        t->dx = (int16_t)-r->ax;
        t->dy = (int16_t)-r->ay;
    }
    t->ax = r->ax;
    t->ay = r->ay;
    t->list = (uint8_t)(s_post_list + rel > 255 ? 255 : s_post_list + rel);
}
/* Under the record's lock (post 1): replace the stand-in with the own lists collected so far, or append the newest
 * after a replacement. 0 when the provider already uses the record (post 2): the stand-in stays. */
static int post_store(Rec* r, uint32_t from) {
    int st = 0;
    if (!atomic_compare_exchange_strong(&r->post, &st, 1)) return 0;
    if (!s_post_swapped) { r->ntris = s_post_base; from = 0; }
    if (r->ntris + (s_nhud_next - from) > MAX_TRIS) { atomic_store(&r->post, 0); s_postc.full++; return 0; }
    for (uint32_t i = from; i < s_nhud_next; i++) {
        Tri* t = &r->tris[r->ntris++];
        *t = s_hud_next[i];
        post_place(r, t, s_hud_next[i].list, r->ax, r->ay);
    }
    atomic_store(&r->post, 0);
    if (!s_post_swapped) s_postc.swapped++;
    s_post_swapped = 1;
    return 1;
}
/* The sealed frame's after-seal lists are over (a list of the next frame, or the next seal). Own lists fewer than the
 * stand-in's are complete now: they replace it if the provider has not used the record yet. The set becomes the
 * next frame's stand-in. */
static void post_end(void) {
    if (!s_post) return;
    if (atomic_load(&s_post->seq) == s_post_seq && !s_post_swapped && s_hud_next_lists) {
        if (post_store(s_post, 0)) s_postc.at_end++;
        else s_postc.late++;
    }
    memcpy(s_hud, s_hud_next, (size_t)s_nhud_next * sizeof *s_hud);
    s_nhud = s_nhud_next;
    s_hud_lists = s_hud_next_lists;
    s_hud_ax = s_post->ax;
    s_hud_ay = s_post->ay;
    s_post = NULL;
}
/* At the seal: the stand-in (see above). */
static void post_prefill(Rec* r, uint8_t first) {
    s_post_base = r->ntris;
    s_post_swapped = 0;
    s_post_list = first;
    s_post_rel = 0;
    s_nhud_next = s_hud_next_lists = 0;
    for (uint32_t i = 0; i < r->ntris; i++) /* lists after the scene already in the frame: its own HUD, no stand-in */
        if (r->tris[i].list > r->main_list && r->tris[i].ax == r->ax && r->tris[i].ay == r->ay) {
            s_postc.own++;
            s_post_swapped = 1;
            return;
        }
    uint32_t n = s_nhud;
    if (r->ntris + n > MAX_TRIS) { n = 0; s_postc.full++; }
    for (uint32_t i = 0; i < n; i++) {
        Tri* t = &r->tris[r->ntris + i];
        *t = s_hud[i];
        post_place(r, t, s_hud[i].list, s_hud_ax, s_hud_ay);
    }
    r->ntris += n;
    if (n) s_postc.prefilled++;
}
/* 1: the list just walked (triangles n0.. of s_fill, copies ncopy0.. of the walk) was the sealed frame's: moved there
 * (or kept for its stand-in). */
static int post_list(uint32_t n0, uint32_t unsupported0, uint32_t ncopy0) {
    if (!s_post) return 0;
    Rec* r = s_post;
    if (r == s_fill || atomic_load(&r->seq) != s_post_seq) { s_post = NULL; return 0; }
    const uint32_t n = s_fill->ntris - n0;
    int16_t ax, ay;
    area_of(&ax, &ay);
    int ok = s_fill->unsupported == unsupported0 && (n || (ax == r->ax && ay == r->ay));
    /* The draw area must stay inside the sealed frame's buffer too. The AUG scope's black box (TRIAGE1) is the next
     * frame's first list: a rectangle drawn with the draw area opened to all of VRAM (clip 512 lines tall), at the
     * sealed frame's offset. Taken as a HUD list on every other frame, it backed the box in some in-betweens and not
     * in others (the box flickered between dim and clear); overlay_emit draws it from the newer frame instead. */
    for (uint32_t i = n0; i < s_fill->ntris && ok; i++) {
        const Tri* t = &s_fill->tris[i];
        if (t->ax != r->ax || t->ay != r->ay || t->tok[0] || t->tok[1] || t->tok[2]) ok = 0;
        if (t->m.clip[1] < 0 || t->m.clip[3] > 255) ok = 0;
    }
    if (!ok || s_post_rel == 255) {
        post_end();
        s_postc.ended++;
        return 0;
    }
    if (s_nvcopy != ncopy0) s_postc.copies++;
    for (uint32_t c = ncopy0; c < s_nvcopy; c++) s_vcopy[c].at = n0;
    const uint8_t rel = s_post_rel++;
    s_postc.lists++;
    ev('P', n, (uint32_t)s_post_list + rel);
    if (!n) { s_postc.empty++; return 1; } /* numbered, nothing to move */
    const uint32_t from = s_nhud_next;
    const uint32_t m = n < HUD_CAP - s_nhud_next ? n : HUD_CAP - s_nhud_next;
    for (uint32_t i = 0; i < m; i++) {
        s_hud_next[s_nhud_next + i] = s_fill->tris[n0 + i];
        s_hud_next[s_nhud_next + i].list = rel;
    }
    s_nhud_next += m;
    if (m < n) s_postc.full++;
    s_hud_next_lists++;
    s_fill->ntris = n0;
    s_postc.tris += m;
    if ((s_post_swapped || s_hud_next_lists >= s_hud_lists) && !post_store(r, from)) s_postc.late++;
    return 1;
}

static void ot_dma(struct CPUState* cpu, uint32_t a) {
    (void)a;
    if (!on() || !s_rec || !s_walk_on) return;
    if (!s_fill) s_fill = rec_begin();
    s_walk.lists++;
    sprite_bind();
    const uint32_t n0 = s_fill->ntris, unsupported0 = s_fill->unsupported, ncopy0 = s_nvcopy;
    uint32_t p = cpu->gpr[4] & 0x1FFFFCu;
    uint32_t w[256], wa[256];
    /* As the GPU DMA follows the list: a next address with bit 23 set ends it, any other wraps into the 2 MB of RAM. The
     * AUG scope's box links its stack-built area packets through 0x7FFDA8 (a mirror of 0x1FFDA8); stopping there left
     * the box's scene out of the record. */
    for (int guard = 0; guard < 65536; guard++) {
        const uint32_t tag = psx_mod_read_word(0x80000000u | p), len = tag >> 24;
        if (len) {
            for (uint32_t k = 0; k < len && k < 256; k++) {
                wa[k] = 0x80000000u | ((p + 4 * (k + 1)) & 0x1FFFFCu);
                w[k] = psx_mod_read_word(wa[k]);
            }
            s_walk.packets++;
            if (len > 255 || !packet(w, wa, len)) { s_fill->unsupported++; s_walk.unsupported_cmds++; }
            s_pkt_cur++;
        }
        if (tag & 0x800000u) break;
        p = tag & 0x1FFFFCu;
    }
    {
        int16_t ax, ay;
        area_of(&ax, &ay);
        ev('D', s_fill->ntris - n0, (uint32_t)(uint16_t)ax << 16 | (uint16_t)ay);
    }
    s_pkt_cur = 0;
    if (s_post_on && post_list(n0, unsupported0, ncopy0)) return;
    if (s_list_cur < 255) s_list_cur++;
}

/* Words the game writes to the GPU port itself (0x800F5AB8: a0 = words, a1 = count; the loop at 0x800F5AD4 stores
 * them to GP0), not through a list. The AUG scope's red centre dot (a 4x4 0x60 rectangle, colour 0x000064, inside
 * the box on the shown buffer) is sent this way on the frames it blinks on. Not recorded, the in-betweens left it
 * out: the dot showed on one present in three. Only drawing commands are recorded (overlay_emit draws them); any
 * other upload is left alone and does not mark the frame unsupported. */
static struct { uint64_t calls, drawn, skipped; } s_direct;
static void direct_gp0(struct CPUState* cpu, uint32_t a) {
    (void)a;
    if (!on() || !s_rec || !s_walk_on) return;
    s_direct.calls++;
    const uint32_t len = cpu->gpr[5], base = cpu->gpr[4] & 0x1FFFFCu;
    uint32_t w[16], wa[16];
    if (!len || len > 16) { s_direct.skipped++; return; }
    for (uint32_t k = 0; k < len; k++) {
        wa[k] = 0x80000000u | ((base + 4 * k) & 0x1FFFFCu);
        w[k] = psx_mod_read_word(wa[k]);
    }
    const uint32_t cmd = w[0] >> 24;
    if (cmd < 0x20 || cmd >= 0x80) { s_direct.skipped++; return; }
    if (!s_fill) s_fill = rec_begin();
    if (!packet(w, wa, len)) { s_direct.skipped++; return; }
    s_pkt_cur++;
    s_direct.drawn++;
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
static void stage_put(Rec* r, uint64_t tok, const P3* p) {
    const uint32_t h = map_find(r, tok);
    if (h == MAP_SIZE) return;
    if (!r->key[h]) {
        r->key[h] = tok; r->val[h] = *p; r->amb[h] = 2; r->staged++;
        r->gx[h] = r->gy[h] = NAN;
        r->odx[h] = r->ody[h] = MAP_NO_OFFSET;
        return;
    }
    if (r->amb[h] != 2) return;
    const P3* o = &r->val[h];
    if (fabsf(o->x - p->x) > 0.01f * fabsf(o->z) + 1 || fabsf(o->z - p->z) > 1) r->amb[h] = 1;
}
/* Textures a later copy of the same frame overwrites. SF3 copies each character's face (16x64 halfwords, from a bank
 * at y 320) into one shared slot at (896,0) right before drawing that character (list 3). The in-betweens sample the
 * VRAM snapshot taken at the frame's end, which holds only the last copy: every other character drew with that one's
 * face (a pale, bearded face on a dark-skinned guard, in the in-betweens only). A textured polygon whose texels or
 * CLUT a later copy overwrites samples instead the source of the copy that filled them before it was drawn: the same
 * words, unchanged in the snapshot as long as no later copy writes there. Otherwise it is left as it was. */
static int rect_hit(const int a[4], int x, int y, int w, int h) {
    return a[0] < x + w && x <= a[2] && a[1] < y + h && y <= a[3];
}
static int rect_in(const int a[4], int x, int y, int w, int h) {
    return a[0] >= x && a[2] < x + w && a[1] >= y && a[3] < y + h;
}
/* The copy that wrote area a (inclusive x0 y0 x1 y1) last before triangle i, if a later one overwrites it and the
 * earlier one wrote all of it from a source no later copy touches; -1: not overwritten, -2: overwritten, kept. */
static int filled_by(uint32_t i, const int a[4]) {
    int later = 0, last = -1;
    for (uint32_t c = 0; c < s_nvcopy; c++) {
        const VCopy* v = &s_vcopy[c];
        if (!rect_hit(a, v->dx, v->dy, v->w, v->h)) continue;
        if (v->at > i) later = 1;
        else last = (int)c;
    }
    if (!later) return -1;
    s_vret.overwritten++;
    if (last < 0 || !rect_in(a, s_vcopy[last].dx, s_vcopy[last].dy, s_vcopy[last].w, s_vcopy[last].h)) return -2;
    const VCopy* f = &s_vcopy[last];
    const int src[4] = {a[0] + f->sx - f->dx, a[1] + f->sy - f->dy, a[2] + f->sx - f->dx, a[3] + f->sy - f->dy};
    for (uint32_t c = (uint32_t)last + 1; c < s_nvcopy; c++)
        if (rect_hit(src, s_vcopy[c].dx, s_vcopy[c].dy, s_vcopy[c].w, s_vcopy[c].h)) return -2;
    return last;
}
static void retarget(Rec* r) {
    if (!s_nvcopy || s_vcopy_lost || !s_retarget_on) return;
    for (uint32_t i = 0; i < r->ntris; i++) {
        Tri* t = &r->tris[i];
        if (t->textured != 1) continue;
        const int depth = (t->m.texpage >> 7) & 3;
        if (depth == 3) continue;
        const int shift = depth == 0 ? 2 : depth == 1 ? 1 : 0, span = 256 >> shift; /* halfwords per texel row */
        int lo_u = 255, hi_u = 0, lo_v = 255, hi_v = 0;
        for (int k = 0; k < 3; k++) {
            if (t->u[k] < lo_u) lo_u = t->u[k];
            if (t->u[k] > hi_u) hi_u = t->u[k];
            if (t->v[k] < lo_v) lo_v = t->v[k];
            if (t->v[k] > hi_v) hi_v = t->v[k];
        }
        const int bx = (t->m.texpage & 0xF) * 64, by = ((t->m.texpage >> 4) & 1) * 256;
        int tex[4] = {bx + (lo_u >> shift), by + lo_v, bx + (hi_u >> shift), by + hi_v};
        if (t->m.texture_window) { tex[0] = bx; tex[1] = by; tex[2] = bx + span - 1; tex[3] = by + 255; }
        if (tex[2] > 1023) tex[2] = 1023;
        int c = filled_by(i, tex);
        if (c >= 0 && !t->m.texture_window) { /* the same texels at the source: another page, other u/v */
            const VCopy* f = &s_vcopy[c];
            const int x0 = tex[0] + f->sx - f->dx, x1 = tex[2] + f->sx - f->dx;
            const int y0 = tex[1] + f->sy - f->dy, y1 = tex[3] + f->sy - f->dy;
            const int nbx = x0 / 64 * 64, nby = y0 >= 256 ? 256 : 0;
            if (nbx <= 960 && x1 - nbx < span && y1 - nby <= 255) {
                const int du = (f->sx - f->dx - (nbx - bx)) * (1 << shift), dv = f->sy - f->dy - (nby - by);
                for (int k = 0; k < 3; k++) {
                    t->u[k] = (uint8_t)(t->u[k] + du);
                    t->v[k] = (uint8_t)(t->v[k] + dv);
                }
                t->m.texpage = (uint16_t)((t->m.texpage & ~0x1Fu) | (unsigned)(nbx / 64) | (unsigned)(nby / 256) << 4);
                s_vret.retargeted++;
            } else s_vret.kept++;
        } else if (c != -1) s_vret.kept++;
        if (depth == 2) continue;
        const int clut[4] = {t->m.clut_x, t->m.clut_y, t->m.clut_x + (depth == 0 ? 15 : 255), t->m.clut_y};
        c = filled_by(i, clut);
        if (c >= 0 && (s_vcopy[c].sx - s_vcopy[c].dx) % 16 == 0 && clut[2] + s_vcopy[c].sx - s_vcopy[c].dx < 1024) {
            t->m.clut_x = (uint16_t)(t->m.clut_x + s_vcopy[c].sx - s_vcopy[c].dx);
            t->m.clut_y = (uint16_t)(t->m.clut_y + s_vcopy[c].sy - s_vcopy[c].dy);
            s_vret.retargeted++;
        } else if (c != -1) s_vret.kept++;
    }
}
static void seal(Rec* r) {
    retarget(r);
    /* The frame's buffer: the draw area holding the most triangles (the main list). Only an area as wide as a display
     * (256 or more) can be a buffer: the AUG box (160 x 80) redraws the shown frame's scene, as many triangles. A
     * split-screen half (192 of 384) is one too: with a wide view the frame's HUD lists come from the other buffer,
     * so counting only them gave that buffer and every two-player in-between was refused (wrong_area). */
    int16_t cand[4][2];
    uint32_t cnt[4] = {0, 0, 0, 0}, nc = 0;
    for (int any = 0; any < 2 && !nc; any++) /* no area that wide: all of them, as before */
        for (uint32_t i = 0; i < r->ntris; i++) {
            if (!any && r->tris[i].m.clip[2] - r->tris[i].m.clip[0] < 255 && !r->tris[i].view) continue;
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
    /* Split screen: the subdivision corners and the staged vertices take their call's view (view_tok), like the
     * drawn tags; those of a call the walk did not place in one half are left out. */
    int split = 0;
    for (uint32_t i = 0; i < r->ntris && !split; i++) split = r->tris[i].view != 0;
    memset(r->dv, 0, sizeof r->dv);
    for (uint32_t i = 0; i < s_nderiv; i++) {
        Deriv d = s_deriv[i];
        if (split) {
            const uint8_t v = call_view(d.call);
            if (!v) continue;
            d.tok = view_tok(d.tok, v);
            for (int j = 0; j < 4; j++) d.par[j] = view_tok(d.par[j], v);
        }
        uint32_t h = (uint32_t)(d.tok ^ (d.tok >> 32)) & (DERIV_CAP * 2 - 1);
        while (r->dv[h].tok && r->dv[h].tok != d.tok) h = (h + 1) & (DERIV_CAP * 2 - 1);
        r->dv[h] = d;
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
                r->odx[h] = t->dx; r->ody[h] = t->dy;
                continue;
            }
            /* Copies of one vertex in different triangles: the GPU's weld can draw them up to a pixel apart (a copy
             * joined to another part's corner at the same integer pixel, or left alone in a triangle too small to
             * weld). That is still one vertex; only a larger difference is another transform of the same source
             * (ambiguous). Counted ambiguous, a shoulder or elbow corner was drawn at the newer frame's position and
             * moved by the scene's motion field: a character spun in place stretched out in thin spikes. */
            const P3* o = &r->val[h];
            const float tol = WELD_SPREAD * fabsf(o->z) + 1;
            if (fabsf(o->x - t->p[k].x) > tol || fabsf(o->y - t->p[k].y) > tol || fabsf(o->z - t->p[k].z) > 1 ||
                r->odx[h] != t->dx || r->ody[h] != t->dy) {
                if (!r->amb[h]) r->ambiguous++;
                r->amb[h] = 1;
            }
        }
    }
    /* Then the vertices transformed but not drawn (amb 2: staged; a drawn vertex keeps its GPU position). */
    r->staged = 0;
    for (uint32_t i = 0; i < s_nstage; i++) {
        const uint8_t v = split ? call_view(s_stage[i].call) : 0;
        if (split && !v) continue;
        stage_put(r, view_tok(s_stage[i].tok, v), &s_stage[i].p);
    }
    /* And night vision's trail layers: the character vertices of the frames they were built in (trail_stage); not
     * in a split screen, whose older calls' views are gone. */
    for (uint32_t age = 1; age < BIND_AGES && !split; age++) {
        const Trail* t = &s_trail[(s_gen - age) % BIND_AGES];
        if (t->gen != s_gen - age) continue;
        for (uint32_t i = 0; i < t->n; i++) stage_put(r, aged_tok(t->v[i].tok, age), &t->v[i].p);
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
    if (!on() || !s_rec || !s_fill) {
        post_end();
        s_nstage = s_nderiv = s_nsub_sources = s_sub_source = 0;
        memset(s_call_view, 0, s_call);
        s_call = 1;
        if (++s_sub_gen == 0) s_sub_gen = 1;
        return;
    }
    Rec* r = s_fill;
    s_fill = NULL;
    post_end();
    ev('E', (uint32_t)s_seq, s_list_cur);
    const uint8_t first_post = s_list_cur; /* after-seal lists continue the sealed frame's numbering (post_list) */
    s_list_cur = 0;
    s_pkt_cur = 0;
    s_cap.frames++;
    memcpy(s_vcopy_last, s_vcopy, sizeof s_vcopy);
    s_nvcopy_last = s_nvcopy;
    r->nsub_sources = s_nsub_sources;
    memcpy(r->sub_sources, s_sub_sources, (size_t)s_nsub_sources * sizeof *s_sub_sources);
    seal(r);
    if (s_post_on) post_prefill(r, first_post); /* the HUD on screen until this frame's own arrives (post_list) */
    s_nstage = s_nderiv = 0;
    memset(s_call_view, 0, s_call);
    s_call = 1;
    s_nsub_sources = s_sub_source = 0;
    if (++s_sub_gen == 0) s_sub_gen = 1;
    s_nspr_pend = 0;
    r->texture = 0;
    atomic_store(&r->seq, s_seq);
    if (s_post_on) { s_post = r; s_post_seq = s_seq; } /* lists sent after this seal can still be this frame's (post_list) */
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
/* Per output corner: where the newer frame draws it (output pixels; NAN for a point the in-between made itself, a
 * near-plane or screen-edge cut, or a primitive without corners of its own), how it was placed (s_how letters), and
 * the path that emitted the triangle (M main, F far, C clipped, 0 none of these). Debug: mod_cmd sf3_scene
 * "odump PATH N" writes them for the next N in-betweens. */
static float (*s_out_np)[3][2];
static char (*s_out_how)[3];
static char* s_out_path;
static uint8_t* s_out_list; /* per output triangle: the frame's list it came from */
static char s_odump_path[512];
static int s_odump_left, s_odump_n;
static void out_note(uint32_t n, const Tri* t, const char how[3], char path, int ox, int oy) {
    s_out_path[n] = path;
    s_out_list[n] = t->list;
    for (int k = 0; k < 3; k++) {
        const int drawn = t->drawn >> k & 1;
        s_out_np[n][k][0] = (drawn ? t->gx[k] : (float)t->sx[k]) + (float)(t->dx + ox);
        s_out_np[n][k][1] = (drawn ? t->gy[k] : (float)t->sy[k]) + (float)(t->dy + oy);
        s_out_how[n][k] = how[k];
    }
}
/* Corners the motion field would move, welded to an interpolated corner at the same newer position (weld_corners). */
static int s_weld_on = 1; /* debug: mod_cmd sf3_scene "weld0" / "weld1" */
static uint64_t s_welded;
static int has_old(char c);
#define WELD_SIZE 262144u /* open addressing; at least 3 * MAX_TRIS, a power of two */
static uint32_t* s_weld_key; /* output corner index + 1 (0 = empty) */
static uint32_t weld_hash(const float np[2], uint8_t list) {
    /* Whole-pixel positions have their low mantissa bits zero: mixed fully (splitmix64), or they pile up in a few
     * buckets and the lookups crawl, which made in-betweens miss their vblank. + 0.0f: -0 and 0 are one position. */
    const float x = np[0] + 0.0f, y = np[1] + 0.0f;
    uint32_t a, b;
    memcpy(&a, &x, 4);
    memcpy(&b, &y, 4);
    uint64_t z = ((uint64_t)a << 32 | b) ^ (uint64_t)list * 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return (uint32_t)z & (WELD_SIZE - 1);
}
/* One corner of the newer frame is often shared by several output triangles, each placing it on its own: the main
 * path lerps it homogeneously, the clip path likewise before cutting, the far path in screen space, and a corner that
 * found no older position (a projection without a tag, a corner placed by its screen word: the near-plane fallback
 * beside the camera) follows the motion field, a coarse grid of how the scene moved. With the camera close to a
 * surface these disagree by up to tens of pixels and the shared edge opens into a crack for the in-between: dark or
 * bright lines flickering over the SENATE2 subway car walls and ceiling at 60 fps. Every copy of a corner takes one
 * position: the copies are the corners the newer frame draws at exactly the same place in the same list (at a similar
 * depth when both are projected); the anchor is the copy with the best estimate (an older position found: L, then D,
 * then R; the main path, then the clip path, then the far path). */
static int weld_rank(uint32_t i, int k) {
    if (s_out_fix[i] >> k & 1) return -1;
    const char h = s_out_how[i][k];
    const int how = h == 'L' ? 0 : h == 'D' ? 1 : h == 'R' ? 2 : -1;
    const char p = s_out_path[i];
    const int path = p == 'M' ? 0 : p == 'C' ? 1 : p == 'F' ? 2 : -1;
    return how < 0 || path < 0 ? -1 : how * 3 + path;
}
static int weld_same(uint32_t i, int k, uint32_t j, int q) {
    return s_out_list[j] == s_out_list[i] && s_out_np[j][q][0] == s_out_np[i][k][0] &&
           s_out_np[j][q][1] == s_out_np[i][k][1];
}
static void weld_corners(uint32_t n) {
    if (!s_weld_key) return;
    memset(s_weld_key, 0, WELD_SIZE * sizeof *s_weld_key);
    for (uint32_t i = 0; i < n; i++) { /* anchors: the best-ranked copy of each corner */
        if (!s_out_path[i]) continue;
        for (int k = 0; k < 3; k++) {
            const int r = weld_rank(i, k);
            if (r < 0 || isnan(s_out_np[i][k][0])) continue;
            for (uint32_t h = weld_hash(s_out_np[i][k], s_out_list[i]);; h = (h + 1) & (WELD_SIZE - 1)) {
                const uint32_t e = s_weld_key[h];
                if (!e) {
                    s_weld_key[h] = i * 3 + (uint32_t)k + 1;
                    break;
                }
                const uint32_t j = (e - 1) / 3, q = (e - 1) % 3;
                if (!weld_same(i, k, j, (int)q)) continue;
                if (r < weld_rank(j, (int)q)) s_weld_key[h] = i * 3 + (uint32_t)k + 1;
                break;
            }
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        if (!s_out_path[i]) continue;
        for (int k = 0; k < 3; k++) {
            if (isnan(s_out_np[i][k][0])) continue;
            for (uint32_t h = weld_hash(s_out_np[i][k], s_out_list[i]); s_weld_key[h]; h = (h + 1) & (WELD_SIZE - 1)) {
                const uint32_t j = (s_weld_key[h] - 1) / 3, q = (s_weld_key[h] - 1) % 3;
                if (!weld_same(i, k, j, (int)q)) continue;
                if (j == i && (int)q == k) break; /* the anchor itself */
                PsxPresentationDrawVertex* v = &s_out_tri[i].vertices[k];
                const PsxPresentationDrawVertex* a = &s_out_tri[j].vertices[q];
                /* depth > 1: a projected corner (a screen-placed one has its word's depth, not comparable) */
                if (v->reciprocal_z < 1.0 && a->reciprocal_z < 1.0) {
                    const double za = 1.0 / a->reciprocal_z, zv = 1.0 / v->reciprocal_z;
                    if (fabs(za - zv) > 0.25 * (za > zv ? za : zv)) break;
                }
                if (v->x != a->x || v->y != a->y || (s_out_fix[i] >> k & 1)) s_welded++;
                v->x = a->x;
                v->y = a->y;
                s_out_fix[i] &= (uint8_t)~(1u << k);
                break;
            }
        }
    }
}
static int s_k, s_hold = 3, s_hold_count;
static struct {
    uint64_t calls, repeated, late, rendered, wide, near, fixed, kept, paired, pair_moved, no_pair, screen2d, wrong_area, unsupported, render_failed, cut;
    uint64_t overlay; /* triangles drawn by overlay_emit */
    uint64_t post_busy; /* in-betweens not drawn because a record was being appended to (post_list) */
    uint64_t hud_pairs, hud_gap; /* debug: pairs checked, pairs whose newer frame has under half the older's HUD */
    uint64_t hud_any, hud_both;  /* debug: pairs where either frame has HUD lists in its area, where both have */
    uint64_t handoff_cuts;
    uint64_t verts, verts_lerped;
    uint64_t build_ns, gpu_ns, max_ns;
    uint64_t depth; /* in-between triangles drawn with the selective depth test */
} s_pv;
/* Debug: how each vertex of a projected triangle was placed (L lerped, T tag missing from the older frame,
 * A ambiguous tag, P projection without tag, S screen position, H paired, X dropped), and mod_cmd sf3_scene hl1. */
static uint64_t s_how[9];
static int s_hl;
/* Subdivision pieces (the game cuts big polygons near the camera into screen-space pieces) whose three vertices all
 * have a projection are drawn perspective-correct in between, as the native frame draws them. Affine, a close
 * wall's texture slid against the game frame's on every in-between: 20 Hz wall flicker (user savestates in the
 * Senate passage and vents: 77243 / 282828 differing pixels -> 478 / 2079). Debug "ap0" = affine (old). */
static int s_aff_persp = 1;
static int how_index(char c) {
    switch (c) { case 'L': return 0; case 'T': return 1; case 'A': return 2; case 'P': return 3; case 'S': return 4;
                 case 'H': return 5; case 'D': return 7; case 'R': return 8; default: return 6; }
}
static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* The filter the game frame samples a textured triangle with (gpu_gl_renderer.c gpu_textured_triangle): bilinear
 * and xBR every textured primitive, HUD, sprites and affine pieces included; "stable" only proven 3D geometry, the
 * rest nearest. With the filter given only to perspective-textured triangles, modes 1 and 3 drew the HUD and the
 * affine pieces nearest in between and filtered on the game frames (20 Hz sharp/soft flicker), and "stable" with
 * perspective texturing off drew every in-between nearest. */
static uint8_t tri_filter(const Tri* t) {
    return (uint8_t)(s_filter == 2 && !t->tracked ? 0 : s_filter);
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
static int s_dbg_geo[6]; /* debug "rects": render_pair's x y w h wide_w ox */
static int widened(const Tri* t, int w, int h) {
    int lo_x = t->sx[0], hi_x = t->sx[0], lo_y = t->sy[0], hi_y = t->sy[0];
    for (int k = 1; k < 3; k++) {
        if (t->sx[k] < lo_x) lo_x = t->sx[k];
        if (t->sx[k] > hi_x) hi_x = t->sx[k];
        if (t->sy[k] < lo_y) lo_y = t->sy[k];
        if (t->sy[k] > hi_y) hi_y = t->sy[k];
    }
    const int whole = lo_x <= 0 && hi_x >= w && lo_y <= 0 && hi_y >= h;
    /* The sides it reaches: bit 0 left, bit 1 right. */
    if (t->band == 3) return lo_x + t->dx == 0 ? 3 : 0; /* a clear starting at the buffer's base */
    /* Any height, once the draw offset applies: the renderer draws every flat rectangle spanning the 4:3 width
     * across the whole wide surface (gpu_gl_renderer.c gpu_flat_rect, sw_draw_flat_rect). Rects (band 2) and
     * semi-transparent axis-aligned quads (band 1, gp0_exec_mono_quad's one-rect path) reach it as flat rects;
     * opaque band-1 bars are widened by gp0_exec_mono_quad's band extension, which tests the same width. The
     * bunker's full-screen additive glare (words -208..208, offset 192: screen -16..400) and the photo view's
     * subtractive letterbox fade (-220..220: screen -28..412, rows -32..50 and 190..272) fill the native frames'
     * side margins, so they widen in between too. Unwidened, the margins lost them in 2 of 3 frames: the screen's
     * sides flickered while walking, the bars' ends while they faded in and out. */
    const int spans = lo_x + t->dx <= 0 && hi_x + t->dx >= w;
    /* gp0_exec_mono_quad's band extension also carries an axis-aligned quad (any corner order) that continues past
     * one side of the display to that side of the wide surface: the photo view's side masks (screen -28..72 and
     * 312..412, rows 50..190, corners column by column: band 4). Spanning the width in that order, only a
     * semi-transparent one is widened (its one-rect path). */
    const int edge = (lo_x + t->dx < 0) | (hi_x + t->dx > w) << 1;
    if (t->band == 4) return spans ? (t->m.semi >= 0 ? 3 : 0) : edge;
    if (whole || spans) return 3;
    return t->band == 1 ? edge : 0;
}

/* A vertex colour as the native GPU draws it: untextured primitives (flat, Gouraud, lines, rectangles, fills) are
 * converted to 15-bit on the way in (gpu.c rgb888_to_rgb555) and drawn in the k*8/255 basis (accurate blending),
 * textured ones modulate with the full 8 bits. Without this the in-betweens drew the bunker's full-screen additive
 * rectangle (colour 07 07 07, which the GPU truncates to 0) as +7 on every pixel: a 20 Hz brightness pulse. */
static void vertex_color(const Tri* t, int k, float* c) {
    const uint32_t q = t->textured ? t->rgb[k] : t->rgb[k] & 0xF8F8F8u;
    c[0] = (float)(q & 255) / 255.0f;
    c[1] = (float)((q >> 8) & 255) / 255.0f;
    c[2] = (float)((q >> 16) & 255) / 255.0f;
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
static int s_big_sprites; /* debug: "sprites" lists semi-transparent rectangles instead of big triangles */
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
/* Off the screen the field has no samples (field_add keeps on-screen corners moving at most FIELD_MAX), so
 * field_at clamps to the edge cell. The corners the game makes when it clips a wall at the camera often lie far
 * outside the screen, beside interpolated corners of the same wall that move several times more than anything on
 * screen (subway car, a slanted wall at the left edge: an off-screen corner moved 11 px where its interpolated
 * neighbours moved 104). Moved by the edge cell, those wall triangles bent for both in-betweens and straightened
 * at the next game frame: a crease, a light wedge and a notch at the screen edge flickering at 20 Hz. So a corner
 * outside the screen moves like the interpolated corners nearest to it outside or along the edge of the screen
 * (inverse squared distance of the FAR_K nearest), with no FIELD_MAX limit. Debug: mod_cmd sf3_scene far0 / far1. */
#define FAR_CAP 4096
#define FAR_K 4
static struct { float x, y, dx, dy; } s_far[FAR_CAP];
static uint32_t s_nfar;
static int s_far_on = 1;
static uint64_t s_far_used;
static int far_outside(float x, float y, float margin) {
    return x < s_field.x0 + margin || x >= s_field.x0 + s_field.cw * FIELD_X - margin || y < s_field.y0 + margin ||
           y >= s_field.y0 + s_field.ch * FIELD_Y - margin;
}
static void far_build(uint32_t n) {
    s_nfar = 0;
    for (uint32_t i = 0; i < n && s_nfar < FAR_CAP; i++) {
        if (!s_out_path[i]) continue;
        for (int k = 0; k < 3 && s_nfar < FAR_CAP; k++) {
            if ((s_out_fix[i] >> k) & 1 || !has_old(s_out_how[i][k])) continue;
            const float nx = s_out_np[i][k][0], ny = s_out_np[i][k][1];
            if (isnan(nx) || isnan(ny) || !far_outside(nx, ny, s_field.cw)) continue;
            const PsxPresentationDrawVertex* v = &s_out_tri[i].vertices[k];
            s_far[s_nfar].x = nx;
            s_far[s_nfar].y = ny;
            s_far[s_nfar].dx = (float)v->x - nx;
            s_far[s_nfar].dy = (float)v->y - ny;
            s_nfar++;
        }
    }
}
static int far_at(float x, float y, float* dx, float* dy) {
    if (!s_nfar || !far_outside(x, y, 0.0f)) return 0;
    float bd[FAR_K];
    uint32_t bi[FAR_K];
    int nb = 0;
    for (uint32_t j = 0; j < s_nfar; j++) {
        const float ex = s_far[j].x - x, ey = s_far[j].y - y, d = ex * ex + ey * ey;
        if (nb < FAR_K) {
            bd[nb] = d;
            bi[nb++] = j;
        } else {
            int w = 0;
            for (int q = 1; q < FAR_K; q++)
                if (bd[q] > bd[w]) w = q;
            if (d >= bd[w]) continue;
            bd[w] = d;
            bi[w] = j;
        }
    }
    float sw = 0, sx = 0, sy = 0;
    for (int q = 0; q < nb; q++) {
        const float wq = 1.0f / (bd[q] + 1.0f);
        sw += wq;
        sx += s_far[bi[q]].dx * wq;
        sy += s_far[bi[q]].dy * wq;
    }
    *dx = sx / sw;
    *dy = sy / sw;
    s_far_used++;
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
 * drawn as the newer frame has it. A textured piece whose exact place the older frame filled with another image of
 * the same texture page and palette replaced that image there (a digit of the mission clock that changed): it does
 * not pair with the same image further along. Paired with the nearest, the clock's new "3" slid in from the minutes'
 * "3" two slots away and sat between slots, over its neighbours, for both in-betweens (98-106 of 158 in-betweens at
 * a countdown save; now 0). */
#define PAIR_CANDIDATES 2048
static uint32_t s_cand[PAIR_CANDIDATES], s_ncand;
static int pairable(const Tri* t) { return !t->proj && t->kind != 4 && t->kind != 0; }
static void pair_index(const Rec* old) {
    s_ncand = 0;
    for (uint32_t i = 0; i < old->ntris && s_ncand < PAIR_CANDIDATES; i++) {
        const Tri* t = &old->tris[i];
        if (pairable(t) && !t->skip && !t->zero && t->ax == old->ax && t->ay == old->ay) s_cand[s_ncand++] = i;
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
static int same_place(const Tri* a, const Tri* b) {
    for (int k = 0; k < 3; k++)
        if (a->sx[k] + a->dx != b->sx[k] + b->dx || a->sy[k] + a->dy != b->sy[k] + b->dy) return 0;
    return 1;
}
static const Tri* pair_old(const Rec* old, const Tri* t) {
    const Tri* best = NULL;
    int best_d = (int)FIELD_MAX + 1, replaced = 0;
    for (uint32_t c = 0; c < s_ncand; c++) {
        const Tri* q = &old->tris[s_cand[c]];
        if (!same_look(t, q)) {
            if (t->textured && q->list == t->list && q->kind == t->kind && q->textured && q->m.semi == t->m.semi &&
                q->m.texpage == t->m.texpage && q->m.clut_x == t->m.clut_x && q->m.clut_y == t->m.clut_y &&
                same_place(t, q))
                replaced = 1;
            continue;
        }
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
    return replaced && best_d ? NULL : best;
}

/* Lines pair as whole runs. The aiming reticle (lines in the scene list) is drawn in layers: the current reticle,
 * whose brackets change size every game frame while it zooms in, and dimmer copies of the last frames' reticles.
 * Each layer is a run of line packets between the scene's polygons, the runs in an order that changes with their
 * depth. Paired line by line (the nearest line of the same shape), an in-between moved some of a layer's lines
 * and drew others as the newer frame has them: two bracket sizes at once. A run pairs with the nearest older run of
 * the same lines (count, look, and the direction of each line); its lines move together from the older run to the
 * newer one, so the reticle zooms through the in-betweens. A run without such a partner is drawn as the newer frame
 * has it, whole. */
#define LINE_RUNS 1024
static uint32_t s_line_old[MAX_TRIS]; /* newer line triangle -> its partner in the older frame (UINT32_MAX: none) */
static struct { uint32_t at, n; } s_old_runs[LINE_RUNS];
static uint32_t line_run_end(const Rec* r, uint32_t i) {
    uint32_t j = i + 1;
    while (j < r->ntris && r->tris[j].kind == 3 && r->tris[j].list == r->tris[i].list) j++;
    return j;
}
static int same_line(const Tri* a, const Tri* b) {
    if (!same_look(a, b)) return 0;
    for (int k = 1; k < 3; k++) {
        const int ax = a->sx[k] - a->sx[0], ay = a->sy[k] - a->sy[0];
        const int bx = b->sx[k] - b->sx[0], by = b->sy[k] - b->sy[0];
        if ((ax > 0) != (bx > 0) || (ax < 0) != (bx < 0) || (ay > 0) != (by > 0) || (ay < 0) != (by < 0)) return 0;
    }
    return 1;
}
static void line_pair(const Rec* old, const Rec* nw) {
    uint32_t nruns = 0;
    for (uint32_t i = 0; i < old->ntris && nruns < LINE_RUNS;) {
        if (old->tris[i].kind != 3) { i++; continue; }
        const uint32_t j = line_run_end(old, i);
        s_old_runs[nruns].at = i;
        s_old_runs[nruns++].n = j - i;
        i = j;
    }
    for (uint32_t i = 0; i < nw->ntris;) {
        if (nw->tris[i].kind != 3) { i++; continue; }
        const uint32_t j = line_run_end(nw, i), n = j - i;
        uint32_t best = UINT32_MAX;
        int best_d = (int)FIELD_MAX + 1;
        for (uint32_t r = 0; r < nruns && best_d; r++) {
            if (s_old_runs[r].n != n) continue;
            int d = 0;
            for (uint32_t m = 0; m < n && d < best_d; m++) {
                const Tri *t = &nw->tris[i + m], *q = &old->tris[s_old_runs[r].at + m];
                if (q->skip || q->zero || q->ax != old->ax || q->ay != old->ay || !same_line(t, q)) { d = best_d; break; }
                for (int k = 0; k < 3; k++) {
                    const int ex = abs((t->sx[k] + t->dx) - (q->sx[k] + q->dx));
                    const int ey = abs((t->sy[k] + t->dy) - (q->sy[k] + q->dy));
                    if (ex > d) d = ex;
                    if (ey > d) d = ey;
                }
            }
            if (d < best_d) {
                best_d = d;
                best = s_old_runs[r].at;
            }
        }
        for (uint32_t m = 0; m < n; m++) s_line_old[i + m] = best == UINT32_MAX ? UINT32_MAX : best + m;
        i = j;
    }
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
/* The older frame's drawn position of a subdivision corner that frame did not have (the game re-subdivides every
 * frame by size): the game builds a new corner at the screen mix of its parents' words, so it would have drawn it at
 * that mix of where the older frame drew them. For render_pair's far path, which moves drawn positions: drawn at its
 * newer position instead, the piece's corner jumped ahead of its neighbours, a dark slab on the wall below the long
 * painting in the Tokyo hotel corridor for one in-between. */
static int old_drawn_derived(const Rec* old, const Rec* nw, uint64_t tok, int depth, float* x, float* y) {
    const uint32_t hh = map_find(old, tok);
    if (hh != MAP_SIZE && old->key[hh] == tok) {
        if (old->amb[hh] == 1 || isnan(old->gx[hh])) return 0;
        *x = old->gx[hh];
        *y = old->gy[hh];
        return 1;
    }
    const Deriv* d = depth < 8 ? deriv_find(nw, tok) : NULL;
    if (!d) return 0;
    float sx = 0, sy = 0;
    for (int j = 0; j < 4; j++) {
        if (d->w[j] <= 0) continue;
        float px, py;
        if (!old_drawn_derived(old, nw, d->par[j], depth + 1, &px, &py)) return 0;
        sx += d->w[j] * px;
        sy += d->w[j] * py;
    }
    *x = sx;
    *y = sy;
    return 1;
}

/* Level geometry the older frame never transformed (turning brings it in at the screen edge): its older position
 * follows from the camera's motion. The projection records are linear in view space (gte.cpp: x*z.. = OFX*z +
 * h*MAC1, OFY*z + h*MAC2, z), and level geometry is static, so between two frames every level vertex's older
 * record is one affine map of its newer one. The map is fitted, per frame pair, to the level vertices both frames
 * hold (weighted by 1/z, so the error is in screen pixels; one pass dropping the outliers: doors, lifts), and
 * applied to the level vertices that only the newer frame has. A split screen's halves are two cameras: one map per
 * view (Tri.view), each fitted to its own half's vertices. */
#define REP_SAMPLES 8192
#define REP_SCALE 1024.0
typedef struct { uint64_t old_seq, nw_seq; int ok, inv_ok; double m[3][4], inv[3][4]; uint32_t n; float median; } RepFit;
static RepFit s_repv[3];
static const RepFit* rep_of(const Tri* t) { return &s_repv[t->view < 3 ? t->view : 0]; }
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
static void rep_fit_view(const Rec* old, const Rec* nw, uint8_t view) {
    RepFit* const rp = &s_repv[view];
    const uint64_t os = atomic_load(&old->seq), ns = atomic_load(&nw->seq);
    if (rp->old_seq == os && rp->nw_seq == ns) return;
    rp->old_seq = os;
    rp->nw_seq = ns;
    rp->ok = rp->inv_ok = 0;
    s_reps.fits++;
    uint32_t n = 0;
    for (uint32_t i = 0; i < nw->ntris && n < REP_SAMPLES; i++) {
        const Tri* t = &nw->tris[i];
        if (!t->world || t->ax != nw->ax || t->ay != nw->ay || t->view != view) continue;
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
    rp->median = rep_errors(m, n);
    rp->n = n;
    if (rp->median > 1.0f) return; /* not one camera motion: leave it to the field */
    memcpy(rp->m, m, sizeof m);
    rp->ok = 1;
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
        for (int j = 0; j < 3; j++) rp->inv[o][j] = r[o][j];
        rp->inv[o][3] = -(r[o][0] * m[0][3] + r[o][1] * m[1][3] + r[o][2] * m[2][3]);
    }
    rp->inv_ok = 1;
}
static void rep_fit(const Rec* old, const Rec* nw) {
    uint8_t views = 1; /* the whole frame's map always, as before; a half's when the newer frame has that half */
    for (uint32_t i = 0; i < nw->ntris && views != 7; i++)
        views |= (uint8_t)(1u << (nw->tris[i].view < 3 ? nw->tris[i].view : 0));
    for (uint8_t v = 0; v < 3; v++) {
        if (views >> v & 1) rep_fit_view(old, nw, v);
        else s_repv[v].ok = s_repv[v].inv_ok = 0;
    }
}
/* The older frame's position of a tagged vertex: 'L' its own, 'D' rebuilt from its subdivision parents, 'R'
 * level geometry moved back with the camera, 'A' ambiguous, 'T' none. */
/* A character's pieces are drawn relative to a draw offset at its screen position (night vision's silhouettes):
 * the older position is moved into the newer piece's offset, else the trail jumped by the character's screen motion
 * (turning: whole silhouettes flashed in between). */
static void old_offset(const Rec* old, uint32_t hh, const Tri* t, float* dx, float* dy) {
    *dx = *dy = 0;
    if (old->odx[hh] == MAP_NO_OFFSET) return;
    *dx = (float)(old->odx[hh] - t->dx);
    *dy = (float)(old->ody[hh] - t->dy);
}
/* The older frame's copy of a triangle: the one with the same three tags (once in that frame). A vertex shared by
 * several triangles can be drawn up to a pixel apart in each (the GPU's weld), so its older position is taken from
 * the same triangle where the older frame drew it: the in-between then starts and ends on each triangle's own
 * corners. */
#define OTRI_SIZE 65536u
#define OTRI_DUP UINT32_MAX
static struct { uint64_t key; uint32_t idx; } s_otri[OTRI_SIZE];
static uint64_t s_otri_seq;
static uint64_t tri_key(const Tri* t);
static void otri_build(const Rec* old) {
    const uint64_t seq = atomic_load(&old->seq);
    if (seq == s_otri_seq) return;
    s_otri_seq = seq;
    memset(s_otri, 0, sizeof s_otri);
    for (uint32_t i = 0; i < old->ntris; i++) {
        const Tri* t = &old->tris[i];
        if (t->ax != old->ax || t->ay != old->ay || t->proj != 7 || !t->tok[0] || !t->tok[1] || !t->tok[2]) continue;
        const uint64_t k = tri_key(t);
        uint32_t h = (uint32_t)(k ^ (k >> 32)) & (OTRI_SIZE - 1);
        for (uint32_t n = 0; n < OTRI_SIZE && s_otri[h].key && s_otri[h].key != k; n++) h = (h + 1) & (OTRI_SIZE - 1);
        if (s_otri[h].key == k) s_otri[h].idx = OTRI_DUP;
        else { s_otri[h].key = k; s_otri[h].idx = i; }
    }
}
static const Tri* otri_find(const Rec* old, const Tri* t) {
    if (s_otri_seq != atomic_load(&old->seq) || !t->tok[0] || !t->tok[1] || !t->tok[2]) return NULL;
    const uint64_t k = tri_key(t);
    uint32_t h = (uint32_t)(k ^ (k >> 32)) & (OTRI_SIZE - 1);
    for (uint32_t n = 0; n < OTRI_SIZE && s_otri[h].key; n++, h = (h + 1) & (OTRI_SIZE - 1))
        if (s_otri[h].key == k) return s_otri[h].idx == OTRI_DUP ? NULL : &old->tris[s_otri[h].idx];
    return NULL;
}
static char old_vertex(const Rec* old, const Rec* nw, const Tri* t, uint64_t tok, const P3* pn, int world, P3* q) {
    const Tri* ot = otri_find(old, t);
    for (int j = 0; ot && j < 3; j++)
        if (ot->tok[j] == tok) {
            *q = ot->p[j];
            /* The older frame's GPU drew this corner away from its projection (far; a packet it draws from its words,
             * not sat): the in-between starts where that frame showed it. From the projection, a corner drawn 280 px
             * from it beside the camera swung the wall's edge across the screen: a black wedge at the left edge for one
             * in-between (men's room turn). The newer frame's far corners are drawn from their words likewise. */
            if ((ot->far >> j & 1) && !ot->sat && q->z > 0.5f) {
                q->x = ot->gx[j] * q->z;
                q->y = ot->gy[j] * q->z;
            }
            q->x += (float)(ot->dx - t->dx) * q->z;
            q->y += (float)(ot->dy - t->dy) * q->z;
            return 'L';
        }
    const uint32_t hh = map_find(old, tok);
    if (hh != MAP_SIZE && old->key[hh] == tok) {
        /* Copies at different places in the older frame: level geometry is static, so its older position follows
         * from the camera's motion. Drawn at the newer position instead, a door frame's corner left a dark sliver
         * beside its lerped neighbours in between. */
        if (old->amb[hh] == 1) {
            if (!world || !rep_of(t)->ok) return 'A';
            rep_apply(rep_of(t)->m, pn, q);
            return 'R';
        }
        *q = old->val[hh];
        float dx, dy;
        old_offset(old, hh, t, &dx, &dy);
        q->x += dx * q->z;
        q->y += dy * q->z;
        return 'L';
    }
    if (deriv_find(nw, tok)) {
        s_der.tried++;
        if (old_derived(old, nw, tok, 0, q)) {
            s_der.rebuilt++;
            return 'D';
        }
    }
    if (world && rep_of(t)->ok) {
        rep_apply(rep_of(t)->m, pn, q);
        return 'R';
    }
    return 'T';
}
static int has_old(char c) { return c == 'L' || c == 'D' || c == 'R'; }
/* Spinning parts. A vertex's in-between position is a straight line from its older to its newer position (the
 * homogeneous projection is linear in view space). That is the motion of anything that moves straight, and of the
 * level under a turning camera to within a percent. A helicopter's rotor turns about 60 degrees per game frame
 * (Colombia landing zone, analysis/heli): on the straight line between two positions that far round its circle, a
 * blade cuts across the disc and comes out shorter and swung, and a blade sweeping over the camera (the second
 * helicopter's rotor disc covers the camera) came down across the screen as a huge grey slab. Each drawing call's
 * vertices (Tri.grp: a room instance of the world renderer, an object or character instance) are fitted with one
 * rigid motion from the older frame to the newer one in view space (X = x/fx, Y = y/fy, Z: the projection undone
 * with gte_focal; Horn's quaternion fit, which a flat rotor also determines; the corners the game subdivides near the
 * camera are no model points and are left out, spin_derived). When the fit puts every vertex within SPIN_MAX_REL of
 * its size (and a pixel) of where the newer frame has it (one rigid part) and turns it by more than SPIN_MIN_ANGLE,
 * the in-between turns the part about that rotation's axis by alpha of the angle and moves it along the axis by
 * alpha of the shift (the screw motion between the two frames): its vertices stay on their circles. They are
 * placed from the newer frame's position (the fit's older position, within SPIN_MAX_REL of the older frame's), so
 * the last in-between leads exactly into the next game frame. The level under an ordinary camera turn stays below
 * the angle and is interpolated as before. Debug: spin0 / spin1, spin, spindump GRP PATH, spinwatch GRP PATH. */
#define SPIN_CAP 512u
#define SPIN_MIN_ANGLE 0.35 /* rad, 20 degrees: the straight line's midpoint is 1.5% short of the circle */
#define SPIN_MIN_VERTS 6u
#define SPIN_MAX_REL 0.01 /* the fit's largest error: 1% of the part's spread (rms distance from its centre), plus a pixel
                            * at the vertex's depth (without geometry correction the corners are whole-pixel words) */
typedef struct {
    uint32_t grp, n, nv;
    double so[3], sn[3], son[3][3]; /* view space: sums of older, newer, older * newer^T */
    double soo, th, err, emax, spread, fx, fy; /* soo: sum of |older|^2 */
    int ok;
    int near; /* turned in between, it comes beside the camera and needs original polygons */
    double r[3][3], t[3], u[3], x0[3], tpar;
} Spin;
static Spin s_spin[SPIN_CAP];
static uint32_t s_nspin;
static uint64_t s_spin_old, s_spin_nw;
static int s_spin_on = 1; /* debug: mod_cmd sf3_scene spin0 / spin1 */
static int s_spin_far = 1; /* debug: spinf0 / spinf1 (render_pair's far path) */
static int s_spin_under = 1; /* debug: spinu0 / spinu1 (underlay) */
static int s_spin_drop = 1; /* debug: spind0 / spind1 (render_pair: untextured pieces the GPU would drop) */
static int s_spin_word = 1; /* debug: spinw0 / spinw1 (render_pair: the game's own near-plane corners, spin_word) */
static int s_spin_hold; /* debug: spinh1 shows the previous near-rotor hold */
static int s_spin_rebuild = 1; /* debug: spinr0 with spinh0 shows the original turn of the cut pieces */
static struct {
    uint64_t fits, spun, verts, clipped, dropped, words, under, near, path[4];
    uint64_t rebuilt, fallback;
    double turn[2];
} s_spins; /* path: screen-space (far), affinely subdivided, from projections, other */
static Spin* spin_find(uint32_t grp, int add) {
    if (!grp) return NULL;
    uint32_t h = (grp * 2654435761u) & (SPIN_CAP - 1);
    for (uint32_t n = 0; n < SPIN_CAP; n++, h = (h + 1) & (SPIN_CAP - 1)) {
        Spin* g = &s_spin[h];
        if (g->grp == grp) return g;
        if (!g->grp) {
            if (!add || s_nspin >= SPIN_CAP / 2) return NULL;
            memset(g, 0, sizeof *g);
            g->grp = grp;
            s_nspin++;
            return g;
        }
    }
    return NULL;
}
static const Spin* spin_group(uint32_t grp) {
    const Spin* g = s_spin_on ? spin_find(grp, 0) : NULL;
    return g && g->ok == 1 ? g : NULL;
}
static const Spin* spin_of(const Tri* t) { return spin_group(t->grp); }
static int spin_near(const Tri* t) {
    const Spin* g = s_spin_hold || s_spin_rebuild ? spin_of(t) : NULL;
    return g && g->near;
}
/* The older frame's projection of a corner (its own triangle's, else the vertex's; not the drawn position), view
 * space. */
static int spin_pair(const Rec* old, const Tri* t, int k, double o[3], double p[3]) { /* f: the older frame's too */
    if (!t->tok[k] || fabsf(t->p[k].z) < 1.0f) return 0;
    P3 q;
    int got = 0;
    const Tri* ot = otri_find(old, t);
    for (int j = 0; ot && j < 3 && !got; j++)
        if (ot->tok[j] == t->tok[k]) {
            if (fabsf(ot->f[0] - t->f[0]) > 0.01f * t->f[0] || fabsf(ot->f[1] - t->f[1]) > 0.01f * t->f[1]) return 0;
            q = ot->p[j];
            q.x += (float)(ot->dx - t->dx) * q.z;
            q.y += (float)(ot->dy - t->dy) * q.z;
            got = 1;
        }
    if (!got) {
        const uint32_t hh = map_find(old, t->tok[k]);
        if (hh == MAP_SIZE || old->key[hh] != t->tok[k] || old->amb[hh] == 1) return 0;
        q = old->val[hh];
        float dx, dy;
        old_offset(old, hh, t, &dx, &dy);
        q.x += dx * q.z;
        q.y += dy * q.z;
    }
    if (fabsf(q.z) < 1.0f || !t->f[0] || !t->f[1]) return 0;
    o[0] = q.x / t->f[0]; o[1] = q.y / t->f[1]; o[2] = q.z;
    p[0] = t->p[k].x / t->f[0]; p[1] = t->p[k].y / t->f[1]; p[2] = t->p[k].z;
    return 1;
}
/* A corner the game made by subdividing (sub_link): no point of the part's model, and its tag is no promise of the
 * same point in the older frame (the subdivision follows the screen). Left out of the fit; spin_point rebuilds it. */
static int spin_derived(const Rec* nw, const Tri* t, int k) { return t->tok[k] && deriv_find(nw, t->tok[k]); }
static void jacobi4(double a[4][4], double v[4][4]) { /* symmetric: eigenvalues on a's diagonal, vectors in v's columns */
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) v[i][j] = i == j;
    for (int sweep = 0; sweep < 32; sweep++) {
        double off = 0;
        for (int i = 0; i < 4; i++)
            for (int j = i + 1; j < 4; j++) off += a[i][j] * a[i][j];
        if (off < 1e-30) break;
        for (int p = 0; p < 4; p++)
            for (int q = p + 1; q < 4; q++) {
                if (fabs(a[p][q]) < 1e-300) continue;
                const double th = (a[q][q] - a[p][p]) / (2 * a[p][q]);
                const double tt = (th >= 0 ? 1 : -1) / (fabs(th) + sqrt(th * th + 1));
                const double c = 1 / sqrt(tt * tt + 1), s = tt * c;
                for (int k = 0; k < 4; k++) { /* columns p, q */
                    const double kp = a[k][p], kq = a[k][q];
                    a[k][p] = c * kp - s * kq;
                    a[k][q] = s * kp + c * kq;
                }
                for (int k = 0; k < 4; k++) { /* rows p, q */
                    const double pk = a[p][k], qk = a[q][k];
                    a[p][k] = c * pk - s * qk;
                    a[q][k] = s * pk + c * qk;
                }
                for (int k = 0; k < 4; k++) {
                    const double kp = v[k][p], kq = v[k][q];
                    v[k][p] = c * kp - s * kq;
                    v[k][q] = s * kp + c * kq;
                }
            }
    }
}
/* debug "spinwatch GRP PATH": the next pair whose fit of GRP fails (ok 0 with 6 corners), written to PATH. */
static uint32_t s_watch_grp;
static char s_watch_path[512];
static void spin_watch(const Rec* old, const Rec* nw) {
    if (!s_watch_grp) return;
    Spin* g = spin_find(s_watch_grp, 0);
    if (!g || g->ok || g->n < SPIN_MIN_VERTS) return;
    FILE* f = fopen(s_watch_path, "w");
    s_watch_grp = 0;
    if (!f) return;
    fprintf(f, "seq %llu/%llu n %u nv %u th %.2f err %.3f emax %.3f spread %.1f f %.1f %.1f\n",
            (unsigned long long)atomic_load(&old->seq), (unsigned long long)atomic_load(&nw->seq), g->n, g->nv,
            g->th * 57.29578, g->err, g->emax, g->spread, g->fx, g->fy);
    for (uint32_t i = 0; i < nw->ntris; i++) {
        const Tri* t = &nw->tris[i];
        if (t->grp != g->grp) continue;
        fprintf(f, "tri %u proj %u zero %u aff %u far %u gpuclip %u sat %u nz %.1f ax %d\n", i, t->proj, t->zero, t->affine,
                t->far, t->gpu_clip, t->sat, (double)t->near_z, t->ax == nw->ax && t->ay == nw->ay);
        for (int k = 0; k < 3; k++) {
            double o[3] = {0, 0, 0}, p[3] = {0, 0, 0}, e = -1;
            const int pr = spin_pair(old, t, k, o, p);
            if (pr && g->th > 0) {
                double q[3];
                for (int r = 0; r < 3; r++) q[r] = g->r[r][0] * o[0] + g->r[r][1] * o[1] + g->r[r][2] * o[2] + g->t[r];
                e = sqrt((q[0] - p[0]) * (q[0] - p[0]) + (q[1] - p[1]) * (q[1] - p[1]) + (q[2] - p[2]) * (q[2] - p[2])) /
                    (SPIN_MAX_REL * g->spread + fabs(p[2]) / g->fx);
            }
            fprintf(f, "  v %016llX d%d pr%d o %.2f %.2f %.2f n %.2f %.2f %.2f raw %.1f %.1f %.1f e %.2f\n",
                    (unsigned long long)t->tok[k], t->tok[k] && deriv_find(nw, t->tok[k]) ? 1 : 0, pr, o[0], o[1], o[2], p[0],
                    p[1], p[2], (double)t->p[k].x, (double)t->p[k].y, (double)t->p[k].z, e);
        }
    }
    fclose(f);
}
static void spin_turn(const Spin* g, const P3* p, double alpha, P3* out);
static void spin_fit(const Rec* old, const Rec* nw) {
    const uint64_t os = atomic_load(&old->seq), ns = atomic_load(&nw->seq);
    if (s_spin_old == os && s_spin_nw == ns) return;
    s_spin_old = os;
    s_spin_nw = ns;
    memset(s_spin, 0, sizeof s_spin);
    s_nspin = 0;
    s_spins.fits++;
    for (uint32_t i = 0; i < nw->ntris; i++) { /* sums per drawing call (a shared corner counts once per triangle) */
        const Tri* t = &nw->tris[i];
        if (!t->grp || t->proj != 7 || t->zero || t->affine || t->ax != nw->ax || t->ay != nw->ay) continue;
        Spin* g = spin_find(t->grp, 1);
        if (!g) continue;
        if (!g->nv) { g->fx = t->f[0]; g->fy = t->f[1]; }
        else if (g->fx != t->f[0] || g->fy != t->f[1]) g->fx = 0; /* one projection per part */
        for (int k = 0; k < 3; k++) {
            double o[3], p[3];
            if (spin_derived(nw, t, k)) continue;
            g->nv++;
            if (!spin_pair(old, t, k, o, p)) continue;
            g->n++;
            g->soo += o[0] * o[0] + o[1] * o[1] + o[2] * o[2];
            for (int r = 0; r < 3; r++) {
                g->so[r] += o[r];
                g->sn[r] += p[r];
                for (int c = 0; c < 3; c++) g->son[r][c] += o[r] * p[c];
            }
        }
    }
    for (uint32_t h = 0; h < SPIN_CAP; h++) {
        Spin* g = &s_spin[h];
        /* Most of the part's corners paired: a part that only partly has an older frame is left alone. */
        if (!g->grp || !g->fx || g->n < SPIN_MIN_VERTS || g->n * 4 < g->nv * 3) continue;
        const double n = g->n;
        double co[3], cn[3], s[3][3];
        for (int r = 0; r < 3; r++) { co[r] = g->so[r] / n; cn[r] = g->sn[r] / n; }
        g->spread = sqrt(fmax(1e-9, g->soo / n - (co[0] * co[0] + co[1] * co[1] + co[2] * co[2])));
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++) s[r][c] = g->son[r][c] - n * co[r] * cn[c];
        /* Horn (1987): the rotation's quaternion is the eigenvector of the largest eigenvalue. */
        double a[4][4] = {
            {s[0][0] + s[1][1] + s[2][2], s[1][2] - s[2][1], s[2][0] - s[0][2], s[0][1] - s[1][0]},
            {s[1][2] - s[2][1], s[0][0] - s[1][1] - s[2][2], s[0][1] + s[1][0], s[2][0] + s[0][2]},
            {s[2][0] - s[0][2], s[0][1] + s[1][0], -s[0][0] + s[1][1] - s[2][2], s[1][2] + s[2][1]},
            {s[0][1] - s[1][0], s[2][0] + s[0][2], s[1][2] + s[2][1], -s[0][0] - s[1][1] + s[2][2]}}, v[4][4];
        jacobi4(a, v);
        int best = 0;
        for (int i = 1; i < 4; i++) if (a[i][i] > a[best][best]) best = i;
        double w = v[0][best], x = v[1][best], y = v[2][best], z = v[3][best];
        const double qn = sqrt(w * w + x * x + y * y + z * z);
        if (qn < 1e-12) continue;
        if (w < 0) { w = -w; x = -x; y = -y; z = -z; } /* the turn of at most 180 degrees */
        w /= qn; x /= qn; y /= qn; z /= qn;
        g->r[0][0] = 1 - 2 * (y * y + z * z); g->r[0][1] = 2 * (x * y - w * z); g->r[0][2] = 2 * (x * z + w * y);
        g->r[1][0] = 2 * (x * y + w * z); g->r[1][1] = 1 - 2 * (x * x + z * z); g->r[1][2] = 2 * (y * z - w * x);
        g->r[2][0] = 2 * (x * z - w * y); g->r[2][1] = 2 * (y * z + w * x); g->r[2][2] = 1 - 2 * (x * x + y * y);
        g->th = 2 * acos(fmin(1.0, w));
        double rc[3];
        for (int r = 0; r < 3; r++) rc[r] = g->r[r][0] * co[0] + g->r[r][1] * co[1] + g->r[r][2] * co[2];
        for (int r = 0; r < 3; r++) g->t[r] = cn[r] - rc[r];
        if (g->th < SPIN_MIN_ANGLE) continue;
        const double sh = sin(g->th / 2);
        g->u[0] = x / sh; g->u[1] = y / sh; g->u[2] = z / sh;
        /* The screw: t = tpar u (along the axis) + tperp, and x0 on the axis: (I - R) x0 = tperp. */
        g->tpar = g->t[0] * g->u[0] + g->t[1] * g->u[1] + g->t[2] * g->u[2];
        double tp[3], ut[3];
        for (int r = 0; r < 3; r++) tp[r] = g->t[r] - g->tpar * g->u[r];
        ut[0] = g->u[1] * tp[2] - g->u[2] * tp[1];
        ut[1] = g->u[2] * tp[0] - g->u[0] * tp[2];
        ut[2] = g->u[0] * tp[1] - g->u[1] * tp[0];
        const double cot = cos(g->th / 2) / sh;
        for (int r = 0; r < 3; r++) g->x0[r] = (tp[r] + cot * ut[r]) / 2;
        g->ok = 2; /* fitted; the error pass decides */
    }
    for (uint32_t i = 0; i < nw->ntris; i++) { /* every corner within SPIN_MAX_REL of the fit: one rigid part */
        const Tri* t = &nw->tris[i];
        if (!t->grp || t->proj != 7 || t->zero || t->affine || t->ax != nw->ax || t->ay != nw->ay) continue;
        Spin* g = spin_find(t->grp, 0);
        if (!g || g->ok != 2) continue;
        for (int k = 0; k < 3; k++) {
            double o[3], p[3], f[3];
            if (spin_derived(nw, t, k) || !spin_pair(old, t, k, o, p)) continue;
            for (int r = 0; r < 3; r++) f[r] = g->r[r][0] * o[0] + g->r[r][1] * o[1] + g->r[r][2] * o[2] + g->t[r];
            const double e =
                sqrt((f[0] - p[0]) * (f[0] - p[0]) + (f[1] - p[1]) * (f[1] - p[1]) + (f[2] - p[2]) * (f[2] - p[2])) /
                (SPIN_MAX_REL * g->spread + fabs(p[2]) / g->fx); /* and a pixel at its depth: whole-pixel words */
            g->err += e;
            if (e > g->emax) g->emax = e;
        }
    }
    for (uint32_t h = 0; h < SPIN_CAP; h++) {
        Spin* g = &s_spin[h];
        if (g->ok != 2) continue;
        g->err /= g->n;
        g->ok = g->emax <= 1.0;
        s_spins.spun += (uint64_t)g->ok;
    }
    /* A spinning part beside the camera. The second helicopter's rotor turns 59 degrees per game frame right over
     * the player (Colombia landing zone, walking up to it: analysis/heli/probe/w4_*), so each in-between puts the
     * near blade at an angle the game frames never show, sweeping over the camera. Its pieces there take different
     * paths (turned and clipped at the near plane from their projections, the game's near-plane corners rebuilt,
     * affine subdivision pieces moved in screen space), and they no longer agree: wide grey slabs, wedges with a
     * notch and striped slivers across the top of the screen in every in-between, none in the game frames (also
     * none with Smooth Motion off, nor in Classic without it). Rebuild such a part from its original polygons
     * when the newer or older frame draws a piece of it beside the camera
     * (saturated word, a vertex without projection or far from it, an affine subdivision piece), or a vertex turned
     * by a third or two thirds of the turn comes within twice the near plane. Debug: spinh0 / spinh1. */
    for (int pass = 0; pass < 2; pass++) {
        const Rec* r = pass ? old : nw;
        for (uint32_t i = 0; i < r->ntris; i++) {
            const Tri* t = &r->tris[i];
            if (!t->grp || t->zero || t->ax != r->ax || t->ay != r->ay) continue;
            Spin* g = spin_find(t->grp, 0);
            if (!g || g->ok != 1 || g->near) continue;
            int near = t->sat || t->far || t->proj != 7 || t->affine;
            for (int k = 0; k < 3 && !near && !pass; k++)
                for (int a = 1; a <= 2 && !near; a++) {
                    P3 q;
                    spin_turn(g, &t->p[k], a / 3.0, &q);
                    near = q.z < 2.0f * fmaxf(t->near_z, 16.0f);
                }
            if (near) {
                g->near = 1;
                s_spins.near++;
            }
        }
    }
    spin_watch(old, nw);
}
/* A spinning part's point at alpha, from its newer position: R^T (p - t) is its older one (within SPIN_MAX_REL of
 * the older frame's), turned about the axis by alpha of the angle (Rodrigues) and moved by alpha along it. */
static void spin_turn(const Spin* g, const P3* p, double alpha, P3* out) {
    const double pv[3] = {p->x / g->fx - g->t[0], p->y / g->fy - g->t[1], p->z - g->t[2]};
    double d[3];
    for (int r = 0; r < 3; r++) d[r] = g->r[0][r] * pv[0] + g->r[1][r] * pv[1] + g->r[2][r] * pv[2] - g->x0[r];
    const double a = alpha * g->th, c = cos(a), s = sin(a), ud = g->u[0] * d[0] + g->u[1] * d[1] + g->u[2] * d[2];
    const double ux[3] = {g->u[1] * d[2] - g->u[2] * d[1], g->u[2] * d[0] - g->u[0] * d[2], g->u[0] * d[1] - g->u[1] * d[0]};
    double r3[3];
    for (int r = 0; r < 3; r++) r3[r] = g->x0[r] + d[r] * c + ux[r] * s + g->u[r] * ud * (1 - c) + alpha * g->tpar * g->u[r];
    out->x = (float)(r3[0] * g->fx);
    out->y = (float)(r3[1] * g->fy);
    out->z = (float)r3[2];
}
/* A subdivision corner of a spinning part (sub_link): the game builds it from its parents' screen positions, so it
 * is no point of the part; built the same way from the parents turned (old_derived's mix, on the newer frame). */
static int spin_point(const Spin* g, const Rec* nw, uint64_t tok, int depth, double alpha, P3* out) {
    const Deriv* d = depth < 8 ? deriv_find(nw, tok) : NULL;
    if (!d) {
        const uint32_t hh = map_find(nw, tok);
        if (hh == MAP_SIZE || nw->key[hh] != tok || nw->amb[hh] == 1) return 0;
        spin_turn(g, &nw->val[hh], alpha, out);
        return 1;
    }
    P3 q[4];
    int homog = d->homog;
    for (int j = 0; j < 4; j++) {
        if (d->w[j] <= 0) continue;
        if (!spin_point(g, nw, d->par[j], depth + 1, alpha, &q[j])) return 0;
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
/* The in-between position of corner k (q older, p newer): straight, or turned with its spinning part. */
static void lerp_p(const Rec* nw, const Tri* t, int k, const P3* q, const P3* p, double alpha, P3* out) {
    const Spin* g = spin_of(t);
    if (g) {
        s_spins.verts++;
        if (!(t->tok[k] && deriv_find(nw, t->tok[k]) && spin_point(g, nw, t->tok[k], 0, alpha, out)))
            spin_turn(g, p, alpha, out);
        return;
    }
    out->x = (float)(q->x + (p->x - q->x) * alpha);
    out->y = (float)(q->y + (p->y - q->y) * alpha);
    out->z = (float)(q->z + (p->z - q->z) * alpha);
}
/* A corner of a spinning part's polygon that the game clipped at its own near plane: a CPU vertex, a screen word
 * without a projection. Drawn at that word beside the turned corners, the piece stretched from the blade's newer
 * position to its turned one, a wedge across the screen. It lies on the part's polygon, in the plane through its
 * projected corners square to the rotation's axis (the rotor's plane): the ray through the word meets that plane at
 * its newer position (homogeneous), which turns with the part like any other point. */
static int spin_word(const Spin* g, const Tri* t, int k, P3* out) {
    const int own = (t->drawn & ~t->proj) >> k & 1;
    const double sx = own ? t->gx[k] : t->sx[k], sy = own ? t->gy[k] : t->sy[k];
    double d = 0;
    int n = 0;
    for (int j = 0; j < 3; j++)
        if (t->proj >> j & 1) {
            d += g->u[0] * t->p[j].x / g->fx + g->u[1] * t->p[j].y / g->fy + g->u[2] * t->p[j].z;
            n++;
        }
    if (n) d /= n;
    else d = (g->u[0] * g->sn[0] + g->u[1] * g->sn[1] + g->u[2] * g->sn[2]) / g->n; /* the part's centre */
    const double den = g->u[0] * sx / g->fx + g->u[1] * sy / g->fy + g->u[2];
    if (fabs(den) < 1e-9) return 0;
    const double z = d / den;
    if (!(z >= 1.0) || z > 1e6) return 0;
    out->x = (float)(sx * z);
    out->y = (float)(sy * z);
    out->z = (float)z;
    return 1;
}
static char lerp_vertex(const Rec* old, const Rec* nw, const Tri* t, int k, double alpha, P3* out) {
    *out = t->p[k];
    if (!t->tok[k]) return 'P';
    P3 q;
    const char c = old_vertex(old, nw, t, t->tok[k], &t->p[k], (t->world >> k) & 1, &q);
    if (!has_old(c)) return c;
    lerp_p(nw, t, k, &q, &t->p[k], alpha, out);
    return c;
}

/* Near-plane clipping in between, as the native frames do it (gpu.c native_wide_projective_draw, near_z of the
 * projection): the homogeneous projection (x*z, y*z, z) is linear in view space, so the polygon is cut at
 * z = near_z by linear interpolation of position, texture coordinates and colour, and drawn as one or two
 * triangles. Without it, a wall passing the camera was drawn in between from the game's clamped screen shape. */
typedef struct { P3 p; float u, v, c[3], sz_bias; char how; int8_t src; /* the triangle's corner, -1 a cut point */ } ClipV;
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
            c->sz_bias = a->sz_bias + (b->sz_bias - a->sz_bias) * f;
            for (int j = 0; j < 3; j++) c->c[j] = a->c[j] + (b->c[j] - a->c[j]) * f;
            c->how = has_old(a->how) && has_old(b->how) ? 'L' : 'T';
            c->src = -1;
        }
    }
    return n;
}
/* The native frame cuts such a polygon at the draw area's edges too, in the same homogeneous space
 * (gpu_projective_clip.h, from gl_renderer_draw_projected_triangle), so the colour and texture coordinates it
 * interpolates across the screen start from their true values at the screen edge. Cut at the near plane alone, an
 * in-between interpolated them on screen from a corner far off it: a wall beside the camera whose corner behind it
 * is lit differently came out darker in between than in the game frames, a 20 Hz flicker while standing still
 * (Tokyo hotel corridor, wall left of the painting, user savestate slot 4). dx, dy: the screen offset of
 * (x / z, y / z); x0..y1: the box, in output pixels. */
static int clip_box(ClipV* poly, int n, double dx, double dy, double x0, double x1, double y0, double y1) {
    ClipV tmp[12];
    for (int plane = 0; plane < 4 && n; plane++) {
        int m = 0;
        for (int k = 0; k < n && m < 11; k++) {
            const ClipV* a = &poly[(k + n - 1) % n];
            const ClipV* b = &poly[k];
            double d[2];
            for (int s = 0; s < 2; s++) {
                const P3* p = s ? &b->p : &a->p;
                d[s] = plane == 0 ? p->x + (dx - x0) * p->z
                     : plane == 1 ? (x1 - dx) * p->z - p->x
                     : plane == 2 ? p->y + (dy - y0) * p->z
                                  : (y1 - dy) * p->z - p->y;
            }
            if ((d[0] >= 0) != (d[1] >= 0)) {
                const float f = (float)(d[0] / (d[0] - d[1]));
                ClipV* c = &tmp[m++];
                c->p.x = a->p.x + (b->p.x - a->p.x) * f;
                c->p.y = a->p.y + (b->p.y - a->p.y) * f;
                c->p.z = a->p.z + (b->p.z - a->p.z) * f;
                c->u = a->u + (b->u - a->u) * f;
                c->v = a->v + (b->v - a->v) * f;
                c->sz_bias = a->sz_bias + (b->sz_bias - a->sz_bias) * f;
                for (int j = 0; j < 3; j++) c->c[j] = a->c[j] + (b->c[j] - a->c[j]) * f;
                c->how = has_old(a->how) && has_old(b->how) ? 'L' : 'T';
                c->src = -1;
            }
            if (d[1] >= 0) tmp[m++] = *b;
        }
        memcpy(poly, tmp, (size_t)m * sizeof *tmp);
        n = m;
    }
    return n;
}
static int s_clip_box = 1; /* A/B: SF3_CLIP_BOX=0 cuts at the near plane only */
static struct { uint64_t tris, out; } s_clip;
static uint64_t s_scr_near; /* in-between triangles drawn at the GPU's positions beside the camera */

int gpu_texture_correction_enabled(void); /* gpu.h: the session's perspective-correct texturing */
static int s_persp;
int gr_texture_filter(void); /* gpu_render.h: the renderer's texture filter (PSX_TEXTURE_FILTER_*) */

static uint64_t s_t0;

/* Level geometry leaving the view. Turning, the older frame draws wall and floor polygons at the screen edge that
 * the newer frame no longer draws (off screen), and an in-between built from the newer frame's triangles alone left
 * the strip between the two frames' edges uncovered: a black band at the screen edge for one vblank. Those older
 * triangles are drawn first, under the scene list, carried toward their newer position (the newer record of the
 * vertex when the newer frame transformed it, otherwise the inverse of rep_fit's camera map), so the newer frame's
 * triangles cover them wherever they exist; those with every corner tagged and projected are drawn in the older
 * frame's draw order instead (s_late). Opaque level triangles of the scene list only (underlay()):
 * semi-transparent ones would blend twice where they overlap. Debug: mod_cmd sf3_scene u0/u1. */
static int s_under_on = 1;
static int s_mark; /* debug (mod_cmd sf3_scene mark1): 6x6 corner marker in in-betweens, red alpha < 0.5, else green,
                    * so captures can tell them from game frames (scripts/flicker_probe.py --mark) */
static struct { uint64_t frames, tris, no_map; } s_under;
#define TRISET_BITS 16
#define TRISET_SIZE (1u << TRISET_BITS)
static uint64_t s_triset[TRISET_SIZE];
static uint32_t s_triset_idx[TRISET_SIZE]; /* the newer frame's first triangle with that key */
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
        if (!s_triset[h]) s_triset_idx[h] = i;
        s_triset[h] = k;
    }
}
static uint32_t triset_find(uint64_t k) { /* the newer frame's index, UINT32_MAX: none */
    uint32_t h = (uint32_t)k & (TRISET_SIZE - 1);
    for (uint32_t probe = 0; probe < TRISET_SIZE && s_triset[h]; probe++) {
        if (s_triset[h] == k) return s_triset_idx[h];
        h = (h + 1) & (TRISET_SIZE - 1);
    }
    return UINT32_MAX;
}
static int triset_has(uint64_t k) { return triset_find(k) != UINT32_MAX; }
/* Level triangles that only the older frame draws (the newer frame dropped them or cut the wall into other pieces) are
 * drawn in the older frame's draw order: before the newer frame's copy of the next older triangle that both frames
 * draw, after the newer scene list without one (gone_build, s_late). Under the whole scene, the farther walls the game
 * draws first covered them: walking past a stall partition, the in-between showed the room behind it through the
 * partition at the screen edge for one vblank (men's room). The rest (no corner tag, a corner without projection) stay
 * under the scene. */
#define LATE_CAP 4096u
static struct { uint32_t old, anchor; } s_late[LATE_CAP];
static uint32_t s_nlate, s_late_at;
static uint8_t s_late_mark[MAX_TRIS];
/* Native-wide: a packet's clip widens to the wide surface's sides, except the inner edge of a split-screen half (its
 * draw area exactly the left or right half of the frame: the two-player arenas), which the native frames keep too
 * (psxrecomp gpu_gl_renderer.c wide_split_cols). Without it the left player's view spilled over the right margin and
 * the right player's view stopped at the 4:3 edge. ox: output column of display column 0; [cx0, cx1]: the wide
 * output columns. */
static void wide_clip_x(const PsxPresentationMaterial* m, int ox, int cx0, int cx1, int* c0, int* c2) {
    const int native_w = cx1 + 1 - cx0 - 2 * (ox - cx0);
    *c0 = cx0;
    *c2 = cx1;
    if (native_w < 2 || (native_w & 1)) return;
    const int half = native_w / 2;
    if (m->clip[0] == 0 && m->clip[2] == half - 1)
        *c2 = ox + half - 1;
    else if (m->clip[0] == half && m->clip[2] == native_w - 1)
        *c0 = ox + half;
}

/* only < 0: every older-only triangle but the late ones; else that one late triangle. */
static uint32_t underlay(const Rec* old, const Rec* nw, double alpha, int ox, int y, int cx0, int cx1, int h,
                         int wide_w, uint32_t n, int only) {
    if (!s_under_on) return n;
    /* Also without a camera map (rep_fit failed): carried by the newer records alone (Tokyo door frame strafing: a
     * hole beside the frame for one in-between). */
    triset_build(nw);
    const uint32_t cap = n + (MAX_TRIS - nw->ntris) / 2; /* the newer frame's triangles must still fit */
    if (only < 0) s_under.frames++;
    for (uint32_t i = only < 0 ? 0 : (uint32_t)only; i < old->ntris && n < cap; i++) {
        if (only >= 0 && i != (uint32_t)only) break;
        if (only < 0 && s_late_mark[i]) continue; /* drawn at its anchor */
        const Tri* t = &old->tris[i];
        if (t->ax != old->ax || t->ay != old->ay || t->list != old->main_list || t->kind != 1) continue;
        /* Near-camera triangles are carried too: those the GPU draws from their projection clipped at the near plane
         * (sat) are carried and clipped the same way (a wall beside the camera that the newer frame no longer draws
         * left a dark wedge at the screen edge, Tokyo corridor turning), also when their words are oversize (skip):
         * the GPU draws a sat packet with no size limit (walking along the wall: a black block where the ceiling
         * corner by the camera was). Level geometry is tagged; the game also makes projected pieces without a source
         * tag beside the camera (strafing along a wall, the whole wall was missing from the first in-between, Tokyo
         * corridor), carried by the camera map (rep_fit). */
        const unsigned tm = (t->tok[0] ? 1u : 0u) | (t->tok[1] ? 2u : 0u) | (t->tok[2] ? 4u : 0u); /* tagged corners */
        if (!t->proj || t->zero || t->m.semi >= 0 || (t->world & tm) != tm) continue; /* tagged: level geometry */
        if (tm == 7 && triset_has(tri_key(t))) continue;
        /* A corner without projection (drawn at its word or precise position): carried in screen space, each corner by
         * its newer drawn position or its projection's motion. The rest move with their projection, clipped at the near
         * plane where the in-between camera has passed them (also those the GPU drew at their words: far without the
         * near-clip path; what shows of them is a hole the newer frame leaves, the wall at its true place). */
        const int scr = t->proj != 7;
        if (t->skip && !t->sat) continue; /* the GPU rejected it */
        /* A spinning part's triangle the newer frame does not draw: the game subdivides a rotor blade by the camera
         * differently every frame (sub_link), so the older frame's pieces of it are not the newer one's. The newer
         * frame draws the whole part, turned back in between (lerp_p); the older pieces moved along beside it were
         * a second blade (a ghost wedge beside the turned one). Debug: spinu0 / spinu1. */
        if (s_spin_under && spin_of(t)) {
            s_spins.under++;
            continue;
        }
        ClipV cv[3] = {0};
        int ok = 1, behind = 0;
        if (scr) {
            float dxs[3], dys[3], sdx = 0, sdy = 0;
            int known = 0, has[3];
            for (int k = 0; k < 3; k++) {
                const float gx = t->gx[k] + t->dx, gy = t->gy[k] + t->dy;
                const uint32_t hh = t->tok[k] ? map_find(nw, t->tok[k]) : MAP_SIZE;
                has[k] = 0;
                if (hh != MAP_SIZE && nw->key[hh] == t->tok[k] && nw->amb[hh] != 1 && !isnan(nw->gx[hh]) &&
                    nw->odx[hh] != MAP_NO_OFFSET) {
                    dxs[k] = nw->gx[hh] + nw->odx[hh] - gx;
                    dys[k] = nw->gy[hh] + nw->ody[hh] - gy;
                    has[k] = 1;
                } else if ((t->proj >> k & 1) && t->p[k].z > 16.0f && rep_of(t)->inv_ok) {
                    P3 pn;
                    rep_apply(rep_of(t)->inv, &t->p[k], &pn);
                    if (pn.z > 16.0f) {
                        dxs[k] = pn.x / pn.z - t->p[k].x / t->p[k].z;
                        dys[k] = pn.y / pn.z - t->p[k].y / t->p[k].z;
                        has[k] = 1;
                    }
                }
                if (has[k]) { sdx += dxs[k]; sdy += dys[k]; known++; }
            }
            if (!known) { s_under.no_map++; continue; }
            for (int k = 0; k < 3; k++) {
                if (!has[k]) { dxs[k] = sdx / (float)known; dys[k] = sdy / (float)known; }
                cv[k].p.x = (float)(t->gx[k] + dxs[k] * alpha); /* screen, before the draw offset; z 1 */
                cv[k].p.y = (float)(t->gy[k] + dys[k] * alpha);
                cv[k].p.z = 1.0f;
                cv[k].how = 'L';
            }
        } else
            for (int k = 0; k < 3 && ok; k++) {
                const P3 q = t->p[k];
                P3 pn;
                const uint32_t hh = t->tok[k] ? map_find(nw, t->tok[k]) : MAP_SIZE;
                if (hh != MAP_SIZE && nw->key[hh] == t->tok[k] && nw->amb[hh] != 1) pn = nw->val[hh];
                else if (rep_of(t)->inv_ok) rep_apply(rep_of(t)->inv, &q, &pn);
                else { s_under.no_map++; ok = 0; break; }
                cv[k].p.x = (float)(q.x + (pn.x - q.x) * alpha);
                cv[k].p.y = (float)(q.y + (pn.y - q.y) * alpha);
                cv[k].p.z = (float)(q.z + (pn.z - q.z) * alpha);
                cv[k].how = 'L';
                behind |= cv[k].p.z < fmaxf(t->near_z, 16.0f);
            }
        if (!ok) continue;
        const int clip = !scr && t->near_z > 0 && (t->sat || behind);
        if (behind && !(clip && t->near_z > 0)) continue;
        PsxPresentationMaterial m = t->m;
        int c0 = m.clip[0] + ox, c1 = m.clip[1] + y, c2 = m.clip[2] + ox, c3 = m.clip[3] + y;
        if (wide_w > 0 && t->band != 3)
            wide_clip_x(&m, ox, cx0, cx1, &c0, &c2);
        if (c0 < cx0) c0 = cx0;
        if (c1 < y) c1 = y;
        if (c2 > cx1) c2 = cx1;
        if (c3 > y + h - 1) c3 = y + h - 1;
        if (c2 < c0 || c3 < c1) continue;
        m.clip[0] = (int16_t)c0; m.clip[1] = (int16_t)c1; m.clip[2] = (int16_t)c2; m.clip[3] = (int16_t)c3;
        const int persp = !scr && s_persp && (!t->affine || s_aff_persp);
        float uv[3][2];
        if (t->textured) {
            m.texture_version = nw->texture;
            tri_limits(t, persp, &m, uv);
            m.filter = tri_filter(t);
        } else {
            for (int k = 0; k < 3; k++) uv[k][0] = uv[k][1] = 0;
        }
        for (int k = 0; k < 3; k++) {
            cv[k].u = uv[k][0];
            cv[k].v = uv[k][1];
            vertex_color(t, k, cv[k].c);
        }
        ClipV co[4];
        const int nv = clip ? clip_near(cv, t->near_z, co) : 3;
        if (!clip) memcpy(co, cv, sizeof cv);
        if (s_hl) { /* debug: underlay in blue */
            m.flags &= ~PSX_PRESENTATION_TEXTURED;
            m.semi = -1;
        }
        for (int q = 0; q + 2 < nv && n < cap; q++) {
            const ClipV* tv[3] = {&co[0], &co[q + 1], &co[q + 2]};
            PsxPresentationTriangle* o = &s_out_tri[n];
            memset(o, 0, sizeof *o);
            o->identity = (1ull << 32) | i;
            o->resource = n;
            o->flags = (persp ? 0 : PSX_PRESENTATION_AFFINE_UV) | presentation_mark(t);
            for (int k = 0; k < 3; k++) {
                PsxPresentationDrawVertex* v = &o->vertices[k];
                v->x = tv[k]->p.x / tv[k]->p.z + t->dx + ox;
                v->y = tv[k]->p.y / tv[k]->p.z + t->dy + y;
                v->reciprocal_z = 1.0 / tv[k]->p.z;
                v->uv[0] = tv[k]->u;
                v->uv[1] = tv[k]->v;
                for (int j = 0; j < 3; j++) v->color[j] = s_hl ? (j == 2) : tv[k]->c[j];
                v->color[3] = 1.0f;
            }
            s_out_fix[n] = 0; s_out_path[n] = 0;
            s_out_mat[n] = m;
            n++;
            s_under.tris++;
        }
    }
    return n;
}

/* Back faces of characters and objects. Their renderers cull back faces (the PS1 GPU does not), so a part turning
 * away between two game frames is drawn by the older frame and not by the newer one, and a part turning toward the
 * camera the other way round. An in-between built from the newer frame's triangles alone lost the first kind: a
 * lower leg kicking back on the first step showed the floor through the calf for two vblanks, and the back of a
 * bending knee cracked open (gold mine, companion cards slot 8); and drew the second kind while it still faced away
 * (the sole of the shoe over the calf). So an in-between draws the triangles of both frames that face the camera at
 * its own vertex positions, as the game's culling would: the newer frame's triangles not when they turn away there
 * (unless the older frame drew the same triangle turned the other way: double sided), and the older frame's
 * triangles the newer one lacks carried to the newer positions of their vertices (every vertex the renderers
 * transform is in the newer record, drawn or not: seal()), in the draw order beside the first newer triangle that
 * shares a corner with them. Debug: mod_cmd sf3_scene g0 / g1, "gone" counts. */
#define GONE_CAP 4096u
#define FIRST_SIZE 32768u
static struct { uint64_t tok; uint32_t idx; } s_first[FIRST_SIZE];
static struct { uint32_t old, anchor; } s_gone[GONE_CAP];
static uint32_t s_ngone, s_gone_at;
static uint64_t s_gone_seq;
static int s_gone_on = 1;
static struct { uint64_t frames, tris, drawn, turned, no_anchor, no_vertex, culled_new; } s_gn;
static int gone_part(const Rec* r, const Tri* t) { /* an opaque character or object triangle of the scene list */
    return t->ax == r->ax && t->ay == r->ay && t->list == r->main_list && t->kind == 1 && t->proj == 7 && !t->world &&
           t->tok[0] && t->tok[1] && t->tok[2] && !t->zero && !t->skip && !t->sat && !t->far && !t->gpu_clip &&
           t->m.semi < 0;
}
static int gone_cmp(const void* a, const void* b) {
    const uint32_t* x = (const uint32_t*)a;
    const uint32_t* y = (const uint32_t*)b;
    if (x[1] != y[1]) return x[1] < y[1] ? -1 : 1;
    return x[0] < y[0] ? -1 : x[0] > y[0];
}
/* The game's draw order is not a depth order from one frame to the next, and the newer frame cuts a wall into other
 * pieces than the older one. Drawn over the newer pieces of its own wall, an older-only triangle's texture showed
 * beside theirs (Tokyo corridor turning: the rail twice for two vblanks). So it is drawn before the first newer
 * opaque triangle ahead of its anchor that covers a point of it, nearer there or within a tenth of its depth, in
 * either frame (each corner from that frame's record, else rep_fit's camera map; unknown: under the scene). Both: a
 * wall leaving the view is off screen in the newer frame, where nothing is drawn beside it. */
typedef struct { float x[5], y[5], z[5]; int n; } LatePts;
/* Points of a triangle (view space): the centroid of its part in front of the camera and halfway to each corner. */
static int late_points(const P3 tp[3], LatePts* s) {
    ClipV tv[3] = {0}, tc[4];
    memset(tv, 0, sizeof tv);
    for (int k = 0; k < 3; k++) tv[k].p = tp[k];
    const int tn = clip_near(tv, 1.0f, tc);
    if (tn < 3) return 0;
    P3 c = {0, 0, 0};
    for (int k = 0; k < tn; k++) { c.x += tc[k].p.x / tn; c.y += tc[k].p.y / tn; c.z += tc[k].p.z / tn; }
    s->n = 1 + tn;
    for (int q = 0; q < s->n; q++) {
        const P3 e = q ? tc[q - 1].p : c;
        const float x = (c.x + e.x) / 2, y = (c.y + e.y) / 2, z = (c.z + e.z) / 2;
        s->x[q] = x / z;
        s->y[q] = y / z;
        s->z[q] = z;
    }
    return 1;
}
/* A triangle (view space) covers one of the points, nearer there or within a tenth of its depth. */
static int late_covers(const P3 up[3], const LatePts* s) {
    ClipV cv[3] = {0}, co[4]; /* its part in front of the camera (a wall beside it reaches behind) */
    memset(cv, 0, sizeof cv);
    for (int k = 0; k < 3; k++) cv[k].p = up[k];
    const int nv = clip_near(cv, 1.0f, co);
    for (int f = 0; f + 2 < nv; f++) {
        const P3* v[3] = {&co[0].p, &co[f + 1].p, &co[f + 2].p};
        float ux[3], uy[3];
        for (int k = 0; k < 3; k++) { ux[k] = v[k]->x / v[k]->z; uy[k] = v[k]->y / v[k]->z; }
        const float d = (uy[1] - uy[2]) * (ux[0] - ux[2]) + (ux[2] - ux[1]) * (uy[0] - uy[2]);
        if (fabsf(d) < 1e-6f) continue;
        for (int q = 0; q < s->n; q++) {
            const float b0 = ((uy[1] - uy[2]) * (s->x[q] - ux[2]) + (ux[2] - ux[1]) * (s->y[q] - uy[2])) / d;
            const float b1 = ((uy[2] - uy[0]) * (s->x[q] - ux[2]) + (ux[0] - ux[2]) * (s->y[q] - uy[2])) / d;
            const float b2 = 1.0f - b0 - b1;
            if (b0 < 0 || b1 < 0 || b2 < 0) continue;
            const float iz = b0 / v[0]->z + b1 / v[1]->z + b2 / v[2]->z; /* 1/z is affine on screen */
            if (iz * s->z[q] * 1.1f > 1.0f) return 1;
        }
    }
    return 0;
}
static uint32_t late_anchor(const Tri* t, const Rec* old, const Rec* nw, uint32_t anchor) {
    P3 pn[3];
    for (int k = 0; k < 3; k++) {
        const uint32_t hh = map_find(nw, t->tok[k]);
        if (hh != MAP_SIZE && nw->key[hh] == t->tok[k] && nw->amb[hh] != 1) pn[k] = nw->val[hh];
        else if (rep_of(t)->inv_ok) rep_apply(rep_of(t)->inv, &t->p[k], &pn[k]);
        else return UINT32_MAX;
    }
    LatePts sn, so;
    const int in_new = late_points(pn, &sn), in_old = late_points(t->p, &so);
    for (uint32_t j = 0; j < anchor && j < nw->ntris; j++) {
        const Tri* u = &nw->tris[j];
        if (u->list != nw->main_list || u->kind != 1 || u->proj != 7 || u->zero || u->m.semi >= 0) continue;
        if (in_new && late_covers(u->p, &sn)) return j;
        if (!in_old) continue;
        P3 uo[3];
        int ok = 1;
        for (int k = 0; k < 3 && ok; k++) {
            const uint32_t hh = u->tok[k] ? map_find(old, u->tok[k]) : MAP_SIZE;
            if (hh != MAP_SIZE && old->key[hh] == u->tok[k] && old->amb[hh] != 1) uo[k] = old->val[hh];
            else if (rep_of(u)->ok) rep_apply(rep_of(u)->m, &u->p[k], &uo[k]);
            else ok = 0;
        }
        if (ok && late_covers(uo, &so)) return j;
    }
    return anchor;
}
static void gone_build(const Rec* old, const Rec* nw) {
    const uint64_t seq = atomic_load(&nw->seq);
    if (seq == s_gone_seq) return;
    s_gone_seq = seq;
    s_ngone = 0;
    s_gn.frames++;
    triset_build(nw);
    memset(s_first, 0, sizeof s_first);
    for (uint32_t i = 0; i < nw->ntris; i++) { /* each tag's first triangle in the newer frame's draw order */
        const Tri* t = &nw->tris[i];
        if (t->ax != nw->ax || t->ay != nw->ay || t->list != nw->main_list || t->proj != 7) continue;
        for (int k = 0; k < 3; k++) {
            if (!t->tok[k]) continue;
            uint32_t h = (uint32_t)(t->tok[k] ^ (t->tok[k] >> 32)) & (FIRST_SIZE - 1);
            for (uint32_t p = 0; p < FIRST_SIZE && s_first[h].tok && s_first[h].tok != t->tok[k]; p++)
                h = (h + 1) & (FIRST_SIZE - 1);
            if (!s_first[h].tok) { s_first[h].tok = t->tok[k]; s_first[h].idx = i; }
        }
    }
    for (uint32_t i = 0; i < old->ntris && s_ngone < GONE_CAP; i++) {
        const Tri* t = &old->tris[i];
        if (!gone_part(old, t) || triset_has(tri_key(t)) || spin_near(t)) continue; /* spin_near: drawn as the newer frame */
        uint32_t anchor = UINT32_MAX;
        for (int k = 0; k < 3; k++) {
            uint32_t h = (uint32_t)(t->tok[k] ^ (t->tok[k] >> 32)) & (FIRST_SIZE - 1);
            for (uint32_t p = 0; p < FIRST_SIZE && s_first[h].tok; p++, h = (h + 1) & (FIRST_SIZE - 1))
                if (s_first[h].tok == t->tok[k]) {
                    if (s_first[h].idx < anchor) anchor = s_first[h].idx;
                    break;
                }
        }
        if (anchor == UINT32_MAX) { s_gn.no_anchor++; continue; }
        s_gone[s_ngone].old = i;
        s_gone[s_ngone].anchor = anchor;
        s_ngone++;
    }
    qsort(s_gone, s_ngone, sizeof s_gone[0], gone_cmp);
    s_nlate = 0; /* older-only level triangles: the underlay's, at their anchor (s_late) */
    memset(s_late_mark, 0, old->ntris);
    /* the newer frame's copy of the next older triangle both frames draw; after the newer scene list without one */
    uint32_t anchor = nw->ntris;
    for (uint32_t i = nw->ntris; i-- > 0;)
        if (nw->tris[i].list == nw->main_list) { anchor = i + 1; break; }
    for (uint32_t i = old->ntris; i-- > 0 && s_nlate < LATE_CAP;) {
        const Tri* t = &old->tris[i];
        if (t->list != old->main_list || !t->tok[0] || !t->tok[1] || !t->tok[2]) continue;
        const uint32_t a = triset_find(tri_key(t));
        if (a != UINT32_MAX) {
            if (nw->tris[a].list == nw->main_list) anchor = a;
            continue;
        }
        if (t->ax != old->ax || t->ay != old->ay || t->kind != 1 || t->proj != 7 || t->zero ||
            t->m.semi >= 0 || t->world != 7 || (t->skip && !t->sat)) continue;
        const uint32_t at = late_anchor(t, old, nw, anchor);
        if (at == UINT32_MAX) continue;
        s_late[s_nlate].old = i;
        s_late[s_nlate].anchor = at;
        s_late_mark[i] = 1;
        s_nlate++;
    }
    qsort(s_late, s_nlate, sizeof s_late[0], gone_cmp);
}
static float area2(const float* x, const float* y) {
    return (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
}
/* An older-only triangle in between (s_gone[j]), drawn with the draw offset of its anchor. */
static float presentation_depth(const Tri* t, int corner, float z) {
    if (t->depth != PSX_PRESENTATION_SCENE_DEPTH) return z;
    /* Preserve the native SZ at the captured endpoint, while carrying the
     * interpolated change in camera-space depth into the presentation. */
    return fmaxf(1.0f, t->native_sz[corner] + (z - t->p[corner].z));
}
static void emit_depth(PsxPresentationTriangle* out, const Tri* t) {
    if (!t->depth) return;
    out->flags |= t->depth;
    s_pv.depth++;
}
/* The "3D on top" mark (mask3d) under t's pixels, as the native draw of its primitive leaves it (gpu_gl_renderer.c b3d,
 * bcls_wash): a 3D polygon (PGXP depth at every corner, pgxp_tri_is_3d) sets it, a see-through 2D wash keeps it (a
 * textured polygon, or a primitive covering 1/32 of the drawing area or more), any other 2D clears it. The post shader
 * (polish.pfx) changes only marked pixels; an in-between that reused the native frame's marks polished the silenced
 * sniper's rotating reticle lines wherever the older frame had 3D under them: a star pulsing at 20 Hz. */
static uint32_t presentation_mark(const Tri* t) {
    if (t->kind == 1 && t->native_sz[0] > 0 && t->native_sz[1] > 0 && t->native_sz[2] > 0)
        return PSX_PRESENTATION_MARK_3D;
    if (t->m.semi < 0 || t->kind == 4) return 0;
    if (t->kind == 1 && t->textured) return PSX_PRESENTATION_MARK_KEEP;
    int x0 = t->sx[0], x1 = t->sx[0], y0 = t->sy[0], y1 = t->sy[0];
    for (int k = 1; k < 3; k++) {
        if (t->sx[k] < x0) x0 = t->sx[k];
        if (t->sx[k] > x1) x1 = t->sx[k];
        if (t->sy[k] < y0) y0 = t->sy[k];
        if (t->sy[k] > y1) y1 = t->sy[k];
    }
    x0 += t->dx; x1 += t->dx; y0 += t->dy; y1 += t->dy; /* area-relative, as the clip */
    if (x0 < t->m.clip[0]) x0 = t->m.clip[0];
    if (y0 < t->m.clip[1]) y0 = t->m.clip[1];
    if (x1 > t->m.clip[2] + 1) x1 = t->m.clip[2] + 1;
    if (y1 > t->m.clip[3] + 1) y1 = t->m.clip[3] + 1;
    const long area = (long)(t->m.clip[2] + 1 - t->m.clip[0]) * (long)(t->m.clip[3] + 1 - t->m.clip[1]);
    return x1 > x0 && y1 > y0 && area > 0 && 32L * (long)(x1 - x0) * (long)(y1 - y0) >= area
               ? PSX_PRESENTATION_MARK_KEEP : 0;
}

static uint32_t gone_emit(const Rec* old, const Rec* nw, uint32_t j, double alpha, int ox, int y, int cx0, int cx1,
                          int h, int wide_w, uint32_t n) {
    const Tri* t = &old->tris[s_gone[j].old];
    const Tri* a = &nw->tris[s_gone[j].anchor];
    s_gn.tris++;
    P3 p[3];
    float x0[3], y0[3], xa[3], ya[3];
    for (int k = 0; k < 3; k++) {
        const uint32_t hh = map_find(nw, t->tok[k]);
        if (hh == MAP_SIZE || nw->key[hh] != t->tok[k] || nw->amb[hh] == 1) { s_gn.no_vertex++; return n; }
        P3 q = t->p[k], pn = nw->val[hh];
        q.x += (float)(t->dx - a->dx) * q.z;
        q.y += (float)(t->dy - a->dy) * q.z;
        if (nw->odx[hh] != MAP_NO_OFFSET) {
            pn.x += (float)(nw->odx[hh] - a->dx) * pn.z;
            pn.y += (float)(nw->ody[hh] - a->dy) * pn.z;
        }
        p[k].x = (float)(q.x + (pn.x - q.x) * alpha);
        p[k].y = (float)(q.y + (pn.y - q.y) * alpha);
        p[k].z = (float)(q.z + (pn.z - q.z) * alpha);
        if (q.z < 1.0f || p[k].z < fmaxf(t->near_z, 1.0f)) { s_gn.no_vertex++; return n; }
        x0[k] = q.x / q.z; y0[k] = q.y / q.z;
        xa[k] = p[k].x / p[k].z; ya[k] = p[k].y / p[k].z;
    }
    const float s0 = area2(x0, y0), sa = area2(xa, ya);
    if (s0 * sa <= 0.0f) { s_gn.turned++; return n; } /* faces away here too */
    PsxPresentationMaterial m = t->m;
    int c0 = m.clip[0] + ox, c1 = m.clip[1] + y, c2 = m.clip[2] + ox, c3 = m.clip[3] + y;
    if (wide_w > 0 && t->band != 3)
        wide_clip_x(&m, ox, cx0, cx1, &c0, &c2);
    if (c0 < cx0) c0 = cx0;
    if (c1 < y) c1 = y;
    if (c2 > cx1) c2 = cx1;
    if (c3 > y + h - 1) c3 = y + h - 1;
    if (c2 < c0 || c3 < c1) return n;
    m.clip[0] = (int16_t)c0; m.clip[1] = (int16_t)c1; m.clip[2] = (int16_t)c2; m.clip[3] = (int16_t)c3;
    const int persp = s_persp && (!t->affine || s_aff_persp) && (t->textured != 1 || t->gpu_persp);
    float uv[3][2];
    if (t->textured) {
        m.texture_version = nw->texture;
        tri_limits(t, persp, &m, uv);
        m.filter = tri_filter(t);
    } else {
        for (int k = 0; k < 3; k++) uv[k][0] = uv[k][1] = 0;
    }
    PsxPresentationTriangle* o = &s_out_tri[n];
    memset(o, 0, sizeof *o);
    o->identity = (3ull << 32) | s_gone[j].old;
    o->resource = n;
    o->flags = (persp ? 0 : PSX_PRESENTATION_AFFINE_UV) | presentation_mark(t);
    emit_depth(o, t);
    for (int k = 0; k < 3; k++) {
        PsxPresentationDrawVertex* v = &o->vertices[k];
        v->x = xa[k] + a->dx + ox;
        v->y = ya[k] + a->dy + y;
        v->reciprocal_z = 1.0 / p[k].z;
        v->depth = presentation_depth(t, k, p[k].z);
        v->uv[0] = uv[k][0];
        v->uv[1] = uv[k][1];
        vertex_color(t, k, v->color);
        v->color[3] = 1.0f;
    }
    if (s_hl) { /* debug: older-only triangles in green */
        m.flags &= ~PSX_PRESENTATION_TEXTURED;
        m.semi = -1;
        for (int k = 0; k < 3; k++) {
            o->vertices[k].color[0] = 0; o->vertices[k].color[1] = 1; o->vertices[k].color[2] = 0;
        }
    }
    s_out_fix[n] = 0; s_out_path[n] = 0;
    s_out_mat[n] = m;
    s_gn.drawn++;
    return n + 1;
}
/* A newer triangle of a character or object (gone_part) whose interpolated corners (all with an older position)
 * face away in between, where the older frame did not draw it turned the other way (double sided). */
static int gone_turned(const Rec* old, const Rec* nw, const Tri* t, const PsxPresentationTriangle* o,
                       const char how[3]) {
    if (!gone_part(nw, t) || !has_old(how[0]) || !has_old(how[1]) || !has_old(how[2])) return 0;
    float x1[3], y1[3], xa[3], ya[3];
    for (int k = 0; k < 3; k++) {
        if (t->p[k].z < 1.0f) return 0;
        x1[k] = t->p[k].x / t->p[k].z; y1[k] = t->p[k].y / t->p[k].z;
        xa[k] = o->vertices[k].x; ya[k] = o->vertices[k].y;
    }
    const float s1 = area2(x1, y1), sa = area2(xa, ya);
    if (s1 * sa > 0.0f) return 0;
    const Tri* ot = otri_find(old, t);
    if (ot) {
        float x0[3], y0[3];
        for (int k = 0; k < 3; k++) {
            if (ot->p[k].z < 1.0f) return 0;
            x0[k] = ot->p[k].x / ot->p[k].z; y0[k] = ot->p[k].y / ot->p[k].z;
        }
        /* ot's corners in its own order: the winding compares with t's only through the tags' order */
        int perm[3] = {-1, -1, -1};
        for (int k = 0; k < 3; k++)
            for (int i = 0; i < 3; i++)
                if (ot->tok[i] == t->tok[k]) perm[k] = i;
        if (perm[0] < 0 || perm[1] < 0 || perm[2] < 0) return 0;
        const float px[3] = {x0[perm[0]], x0[perm[1]], x0[perm[2]]}, py[3] = {y0[perm[0]], y0[perm[1]], y0[perm[2]]};
        if (area2(px, py) * s1 < 0.0f) return 0; /* drawn turned both ways: double sided */
    }
    s_gn.culled_new++;
    return 1;
}

/* Debug (mod_cmd sf3_scene str1 on / str0 off / str read and reset): in-between triangles of characters and objects
 * (projected, tagged, not level geometry) whose longest edge exceeds the longer of the two game frames' by more than
 * 25% + 3 px: a corner placed apart from its neighbours, a spike. Examples list how each corner was placed (how_index
 * letters) and the triangle's colour. */
static int s_str_on;
static struct { uint64_t tris, stretched, how[9]; float worst; char e[8][200]; int ne; } s_str;
static void stretch_measure(const Rec* old, const Rec* nw, uint32_t n) {
    for (uint32_t j = 0; j < n; j++) {
        const PsxPresentationTriangle* o = &s_out_tri[j];
        if (o->identity >> 32 || (uint32_t)o->identity >= nw->ntris) continue;
        const Tri* t = &nw->tris[(uint32_t)o->identity];
        if (t->world || t->proj != 7 || !t->tok[0] || !t->tok[1] || !t->tok[2]) continue;
        if (t->near_z > 0 && j + 1 < n && s_out_tri[j + 1].identity == o->identity) continue; /* clipped pieces */
        float ox[3], oy[3], nx[3], ny[3];
        char hw[3];
        for (int k = 0; k < 3; k++) {
            P3 q;
            hw[k] = old_vertex(old, nw, t, t->tok[k], &t->p[k], 0, &q);
            nx[k] = t->p[k].x / t->p[k].z;
            ny[k] = t->p[k].y / t->p[k].z;
            ox[k] = has_old(hw[k]) ? q.x / q.z : nx[k];
            oy[k] = has_old(hw[k]) ? q.y / q.z : ny[k];
        }
        float lo = 0, ln = 0, li = 0;
        for (int k = 0; k < 3; k++) {
            const int m = (k + 1) % 3;
            lo = fmaxf(lo, hypotf(ox[m] - ox[k], oy[m] - oy[k]));
            ln = fmaxf(ln, hypotf(nx[m] - nx[k], ny[m] - ny[k]));
            li = fmaxf(li, hypotf(o->vertices[m].x - o->vertices[k].x, o->vertices[m].y - o->vertices[k].y));
        }
        s_str.tris++;
        const float ref = fmaxf(lo, ln);
        if (li <= ref * 1.25f + 3.0f) continue;
        s_str.stretched++;
        for (int k = 0; k < 3; k++) s_str.how[how_index(hw[k])]++;
        const float ex = li - ref;
        if (s_str.ne < 8 || ex > s_str.worst) {
            const int slot = s_str.ne < 8 ? s_str.ne++ : 7;
            if (ex > s_str.worst) s_str.worst = ex;
            snprintf(s_str.e[slot], 200, "%c%c%c l%u pkt%u rgb%06X ib %.1f old %.1f new %.1f n[%.0f,%.0f %.0f,%.0f %.0f,%.0f]",
                     hw[0], hw[1], hw[2], t->list, t->pkt, t->rgb[0], li, lo, ln, nx[0] + t->dx, ny[0] + t->dy,
                     nx[1] + t->dx, ny[1] + t->dy, nx[2] + t->dx, ny[2] + t->dy);
        }
    }
}

/* An effect sprite's colour in between (sprite_sort): the game fades each flame or smoke sprite in and out over its
 * life, a step per game frame; held at the newer frame's colour, the additive fire pulsed in brightness at 20 Hz while
 * its shape moved at 60. The same sprite of the older frame gives each corner's older colour. */
static int lerp_color(const Rec* old, const Tri* t, double alpha, PsxPresentationTriangle* o) {
    const Tri* ot = otri_find(old, t);
    if (!ot) return 0;
    for (int k = 0; k < 3; k++) {
        int j = 0;
        while (j < 3 && ot->tok[j] != t->tok[k]) j++;
        if (j == 3) return 0;
    }
    for (int k = 0; k < 3; k++) {
        int j = 0;
        while (ot->tok[j] != t->tok[k]) j++;
        float c0[3];
        vertex_color(ot, j, c0);
        float* c = o->vertices[k].color;
        for (int i = 0; i < 3; i++) c[i] = (float)(c0[i] + (c[i] - c0[i]) * alpha);
    }
    return 1;
}
static void sprite_color(const Rec* old, const Tri* t, double alpha, PsxPresentationTriangle* o) {
    if (lerp_color(old, t, alpha, o)) s_sprs.faded++;
}
/* Every other triangle's colour in between: the game lights the scene per game frame (the subway car's walls and
 * floor change shade as the camera moves past its lamps). Held at the newer frame's colour while the shapes move at
 * 60, the walls stepped in brightness at 20 Hz, a flicker the 20 fps game does not show (its shade and shape step
 * together). The same triangle of the older frame gives each corner's older colour. */
static int s_color_on = 1;
static uint64_t s_colored;
/* c[k]: corner k's colour (newer frame's), blended toward the older frame's by 1 - alpha. */
static void blend_colors(const Rec* old, const Tri* t, double alpha, float* c[3]) {
    if (!s_color_on || t->sprite == 7) return;
    const Tri* ot = otri_find(old, t);
    if (!ot) return;
    int jk[3];
    for (int k = 0; k < 3; k++) {
        int j = 0;
        while (j < 3 && ot->tok[j] != t->tok[k]) j++;
        if (j == 3) return;
        jk[k] = j;
    }
    for (int k = 0; k < 3; k++) {
        float c0[3];
        vertex_color(ot, jk[k], c0);
        for (int i = 0; i < 3; i++) c[k][i] = (float)(c0[i] + (c[k][i] - c0[i]) * alpha);
    }
    s_colored++;
}
/* A particle's life ends and it is reborn elsewhere (or freed): its last sprite is in the older frame only, the newborn
 * one in the newer frame only. Held to the frames, the fire's dimmest sprites popped out and in at the first
 * in-between of every game frame (in this barrel fire a sprite ends at colour 20 and is reborn at 08, of up to 88).
 * The game fades every sprite in and out over its life, so in between the ending sprite fades out where the older
 * frame drew it, and the reborn one fades in (render_pair). Only for a life the game ends: life 1 at the older frame
 * (it is reborn or freed at the next update, 0x80076B0C) and, for the newborn, a reborn particle (sprite_sort). */
#define SPR_DIE_CAP 256u
static struct { uint32_t old, anchor; } s_sdie[SPR_DIE_CAP];
static uint32_t s_nsdie, s_sdie_at;
static void sprite_die_build(const Rec* old, const Rec* nw) {
    s_nsdie = s_sdie_at = 0;
    triset_build(nw);
    uint32_t anchor = nw->ntris; /* the newer copy of the next older triangle both frames draw; else the scene's end */
    for (uint32_t i = nw->ntris; i-- > 0;)
        if (nw->tris[i].list == nw->main_list) { anchor = i + 1; break; }
    for (uint32_t i = old->ntris; i-- > 0;) {
        const Tri* t = &old->tris[i];
        if (t->ax != old->ax || t->ay != old->ay || !t->tok[0] || !t->tok[1] || !t->tok[2]) continue;
        const uint32_t a = triset_find(tri_key(t));
        if (a != UINT32_MAX) {
            if (nw->tris[a].list == t->list) anchor = a;
            continue;
        }
        if (t->sprite != 7 || !(t->sprite_life & SPR_LAST) || t->proj != 7 || t->zero || s_nsdie >= SPR_DIE_CAP) continue;
        s_sdie[s_nsdie].old = i;
        s_sdie[s_nsdie].anchor = anchor;
        s_nsdie++;
    }
    /* collected back to front: put them in draw order (anchor, then the older frame's order) */
    qsort(s_sdie, s_nsdie, sizeof s_sdie[0], gone_cmp);
}
static uint32_t sprite_die_emit(const Rec* old, const Rec* nw, uint32_t j, double alpha, int ox, int y, int cx0,
                                int cx1, int h, int wide_w, uint32_t n) {
    const Tri* t = &old->tris[s_sdie[j].old];
    for (int k = 0; k < 3; k++)
        if (t->p[k].z < 1.0f) return n;
    PsxPresentationMaterial m = t->m;
    int c0 = m.clip[0] + ox, c1 = m.clip[1] + y, c2 = m.clip[2] + ox, c3 = m.clip[3] + y;
    if (wide_w > 0)
        wide_clip_x(&m, ox, cx0, cx1, &c0, &c2);
    if (c0 < cx0) c0 = cx0;
    if (c1 < y) c1 = y;
    if (c2 > cx1) c2 = cx1;
    if (c3 > y + h - 1) c3 = y + h - 1;
    if (c2 < c0 || c3 < c1) return n;
    m.clip[0] = (int16_t)c0; m.clip[1] = (int16_t)c1; m.clip[2] = (int16_t)c2; m.clip[3] = (int16_t)c3;
    const int persp = s_persp && (!t->affine || s_aff_persp) && (t->textured != 1 || t->sat || t->gpu_persp);
    float uv[3][2];
    if (t->textured) {
        m.texture_version = nw->texture; /* the sprites' texture and palette stay put in VRAM */
        tri_limits(t, persp, &m, uv);
        m.filter = tri_filter(t);
    } else {
        for (int k = 0; k < 3; k++) uv[k][0] = uv[k][1] = 0;
    }
    PsxPresentationTriangle* o = &s_out_tri[n];
    memset(o, 0, sizeof *o);
    o->identity = (4ull << 32) | s_sdie[j].old;
    o->resource = n;
    o->flags = (persp ? 0 : PSX_PRESENTATION_AFFINE_UV) | presentation_mark(t);
    for (int k = 0; k < 3; k++) {
        PsxPresentationDrawVertex* v = &o->vertices[k];
        v->x = t->p[k].x / t->p[k].z + t->dx + ox;
        v->y = t->p[k].y / t->p[k].z + t->dy + y;
        v->reciprocal_z = 1.0 / t->p[k].z;
        v->depth = t->p[k].z;
        v->uv[0] = uv[k][0];
        v->uv[1] = uv[k][1];
        vertex_color(t, k, v->color);
        for (int c = 0; c < 3; c++) v->color[c] *= (float)(1.0 - alpha);
        v->color[3] = 1.0f;
    }
    s_out_fix[n] = 0; s_out_path[n] = 0;
    s_out_mat[n] = m;
    s_sprs.died++;
    return n + 1;
}

/* Screen fades. Switching night vision on (Select; 0x80121A80 0 -> 3) fades the picture in with a full-screen flat
 * untextured subtractive quad (semi mode 2, list 4, display 0..384 x 0..240 at the draw offset) whose grey falls by
 * about 0x15 per game frame: EA D5 C0 AA 95 80 6A 55 40 2A 15 00 (observed with sf3_scene "at 300 20", user savestate
 * cards_e). In-engine cutscenes fade to black and back with the same quad, the grey rising 00 15 2A .. EA, then an
 * opaque black quad, then falling again. The ramp is linear; the uneven steps on screen are the subtraction clipping a
 * dark scene at black. The in-betweens drew the newer frame's grey, so the picture moved in 20 Hz steps. With smooth
 * fades on, such an
 * overlay present in both game frames at the same place takes the grey between the two, so the fade moves at 60 fps.
 * An overlay is a flat untextured semi-transparent quad or rectangle without projection that covers at least half of
 * the display; it pairs with the older frame's overlay of the same list, kind, blend mode and screen corners. One the
 * older frame lacks (the first frame of a fade, a one-frame flash) is drawn as the newer frame has it, as before.
 * Launcher: Mods > Smooth Motion > Screen fades (auto: smooth, but the original steps when vertex correction is off,
 * the Classic picture); SF3_SMOOTH_FADES=1 / 0 overrides it; mod_cmd sf3_scene fade0 / fade1 / fade. */
enum { FADES_AUTO, FADES_SMOOTH, FADES_ORIGINAL };
static int s_fades = FADES_AUTO;
static int s_fade_dbg = -1; /* debug fade0 / fade1: forces off / on (-1: the option) */
static struct { uint64_t overlays, blended, unpaired; uint32_t last_old, last_new; } s_fade;
static int fades_on(void) {
    if (s_fade_dbg >= 0) return s_fade_dbg;
    if (s_fades == FADES_AUTO) return gte_geometry_correction_enabled();
    return s_fades == FADES_SMOOTH;
}
static int fade_overlay(const Tri* t) {
    if (t->textured || t->proj || t->m.semi < 0 || (t->kind != 1 && t->kind != 2)) return 0;
    if (t->rgb[0] != t->rgb[1] || t->rgb[0] != t->rgb[2]) return 0;
    int lx = t->sx[0], hx = t->sx[0], ly = t->sy[0], hy = t->sy[0];
    for (int k = 1; k < 3; k++) {
        lx = t->sx[k] < lx ? t->sx[k] : lx; hx = t->sx[k] > hx ? t->sx[k] : hx;
        ly = t->sy[k] < ly ? t->sy[k] : ly; hy = t->sy[k] > hy ? t->sy[k] : hy;
    }
    /* Its quad (two triangles, each half of the bounding box): the box against the display (the draw area's clip). */
    const int dw = t->m.clip[2] - t->m.clip[0] + 1, dh = t->m.clip[3] - t->m.clip[1] + 1;
    return dw > 0 && dh > 0 && (hx - lx) * 2 >= dw && (hy - ly) * 2 >= dh;
}
static int fade_same(const Tri* a, const Tri* b) {
    return a->list == b->list && a->kind == b->kind && a->m.semi == b->m.semi && fade_overlay(a) && same_place(a, b);
}
static void fade_color(const Rec* old, const Rec* nw, uint32_t ti, double alpha, PsxPresentationTriangle* o) {
    s_fade.overlays++;
    const Tri* t = &nw->tris[ti];
    /* The k-th such overlay of the newer frame pairs with the k-th of the older one: the game can draw several at one
     * place (night vision's green additive rectangle over the level's own), each with its own colour. */
    uint32_t rank = 0;
    for (uint32_t i = 0; i < ti; i++)
        if (nw->tris[i].ax == nw->ax && nw->tris[i].ay == nw->ay && fade_same(&nw->tris[i], t)) rank++;
    const Tri* q = NULL;
    for (uint32_t i = 0; i < old->ntris && !q; i++) {
        const Tri* c = &old->tris[i];
        if (c->ax == old->ax && c->ay == old->ay && fade_same(c, t) && !rank--) q = c;
    }
    if (!q) { s_fade.unpaired++; return; }
    if (q->rgb[0] == t->rgb[0]) return;
    float c0[3];
    vertex_color(q, 0, c0);
    for (int k = 0; k < 3; k++) {
        float* c = o->vertices[k].color;
        for (int i = 0; i < 3; i++) c[i] = (float)(c0[i] + (c[i] - c0[i]) * alpha);
    }
    s_fade.blended++;
    s_fade.last_old = q->rgb[0];
    s_fade.last_new = t->rgb[0];
}

/* x, y, w, h: the native display region. wide_w > 0: a native-wide present, output columns [0, wide_w) with the
 * display's column 0 at wide_off (psx_presentation_gpu_wide_layout); otherwise output at the display region. */
/* Turn one original triangle, clip in homogeneous view space, then submit it with the original UVs and colors.
 * The projection and scene depth use the same turned Z. A validated GTE SZ at the source adds only its
 * quantization bias, interpolated across newly clipped edges. */
static uint32_t spin_emit(const Spin* g, const Tri* t, PsxPresentationMaterial m, uint64_t texture, double alpha,
                          int ox, int y, uint32_t identity, uint32_t n) {
    ClipV in[3] = {0}, out[12];
    float uv[3][2] = {{0}};
    if (t->textured) {
        m.texture_version = texture;
        tri_limits(t, s_persp, &m, uv);
        m.filter = tri_filter(t);
    }
    for (int k = 0; k < 3; k++) {
        spin_turn(g, &t->p[k], alpha, &in[k].p);
        in[k].u = uv[k][0];
        in[k].v = uv[k][1];
        in[k].how = 'L';
        vertex_color(t, k, in[k].c);
        const float bias = t->native_sz[k] - t->p[k].z;
        if (t->native_sz[k] > 0 && t->native_sz[k] < UINT16_MAX && fabsf(bias) <= 1.0f)
            in[k].sz_bias = bias;
    }
    const int dx = t->dx + ox, dy = t->dy + y;
    int vertices = clip_near(in, fmaxf(t->near_z, 1.0f), out);
    vertices = clip_box(out, vertices, dx, dy, m.clip[0] - 1.0, m.clip[2] + 2.0,
                        m.clip[1] - 1.0, m.clip[3] + 2.0);
    const int scene_depth = t->depth == PSX_PRESENTATION_SCENE_DEPTH;
    for (int j = 1; j + 1 < vertices; j++) {
        const ClipV* corners[3] = {&out[0], &out[j], &out[j + 1]};
        PsxPresentationTriangle* triangle = &s_out_tri[n];
        memset(triangle, 0, sizeof *triangle);
        triangle->identity = identity;
        triangle->resource = n;
        triangle->flags = (s_persp ? 0 : PSX_PRESENTATION_AFFINE_UV) | presentation_mark(t);
        for (int k = 0; k < 3; k++) {
            const ClipV* a = corners[k];
            PsxPresentationDrawVertex* v = &triangle->vertices[k];
            v->x = a->p.x / a->p.z + dx;
            v->y = a->p.y / a->p.z + dy;
            v->reciprocal_z = 1.0f / a->p.z;
            v->depth = scene_depth ? fmaxf(1.0f, a->p.z + a->sz_bias) : a->p.z;
            v->uv[0] = a->u;
            v->uv[1] = a->v;
            memcpy(v->color, a->c, sizeof a->c);
            v->color[3] = 1.0f;
        }
        emit_depth(triangle, t);
        s_out_fix[n] = 0; s_out_path[n] = 0;
        s_out_mat[n++] = m;
    }
    return n;
}

static int spin_has_original(const Rec* frame, const Tri* t, const SubSource* source) {
    if (source) return source->n >= 3 && (!t->grp || t->grp == source->grp);
    if (t->sub_source || t->proj != 7 || t->affine || t->near_z <= 0) return 0;
    for (int k = 0; k < 3; k++)
        if (!t->tok[k] || spin_derived(frame, t, k)) return 0;
    return 1;
}

static uint32_t spin_emit_source(const Spin* spin, const Tri* anchor, const SubSource* source,
                                 PsxPresentationMaterial m, uint64_t texture, double alpha,
                                 int ox, int y, uint32_t identity, uint32_t n) {
    Tri t = *anchor;
    if (source) {
        t.near_z = source->nz;
        t.tracked = 1;
        m.texpage = source->tpage;
        m.clut_x = (uint16_t)((source->clut & 0x3Fu) * 16);
        m.clut_y = (uint16_t)((source->clut >> 6) & 0x1FFu);
        m.flags |= PSX_PRESENTATION_TEXTURED;
        m.flags &= ~PSX_PRESENTATION_RAW_TEXTURE;
        if (source->cmd & 1) m.flags |= PSX_PRESENTATION_RAW_TEXTURE;
        m.semi = source->cmd & 2 ? (int16_t)((m.texpage >> 5) & 3) : -1;
    }
    if (m.semi < 0 && !t.depth && gte_geometry_correction_enabled() && gl_renderer_get_pgxp_depth())
        t.depth = PSX_PRESENTATION_SCENE_DEPTH;
    if (!source) return spin_emit(spin, &t, m, texture, alpha, ox, y, identity, n);

    static const unsigned split[2][3] = {{0, 1, 2}, {1, 2, 3}};
    for (int half = 0; half < (source->n == 4 ? 2 : 1); half++) {
        for (int k = 0; k < 3; k++) {
            const unsigned v = split[half][k];
            t.p[k] = source->p[v];
            t.native_sz[k] = source->sz[v];
            t.u[k] = (uint8_t)source->uv[v];
            t.v[k] = (uint8_t)(source->uv[v] >> 8);
            t.rgb[k] = source->rgb[v];
        }
        n = spin_emit(spin, &t, m, texture, alpha, ox, y, identity, n);
    }
    return n;
}

/* Draws a newer frame makes onto the picture on screen. The game draws most of a frame into the hidden buffer, but
 * some of it into the buffer being shown, at the start of its list: the AUG scope's black box (a 0x60 rectangle at
 * VRAM 112,80 of the shown buffer, then that buffer's own scene clipped to the box). On the PS1 the box appears on
 * the shown frame right away and stays there until the next swap, so it is on screen during both repeated vblanks.
 * The in-betweens drew the newer buffer's triangles only and left the box out: box on one present in three, the
 * flicker. Such a triangle (all corners, or its draw area, inside the older frame's display region) is drawn after
 * the in-between, where the game put it: it covers the older frame, not interpolated. Where it lands decides, not
 * its area origin: the box rectangle opens the draw area to all of VRAM (origin 0,0), which is also the top buffer's
 * origin, so when the newer frame is drawn in the top buffer the box looks like one of its own triangles. Original game look confirmed
 * in Beetle (same box, user card, level 5). */
/* The box's copy of the shown scene is the older frame's own packets, resent: same packet address, same corner
 * words. So each copied triangle is one of the older frame's triangles, and the in-between has already drawn that
 * triangle's partner in the newer frame (the same pairing the scene uses) at the in-between moment. The copy takes
 * those corners and texture coordinates, keeping its own blend, colour and box: the box then moves with the scene at
 * 60 fps instead of 20. Its corners' tags cannot be used: the copy is walked after the newer frame was built, so
 * most of the older packets' tags are gone. A copy without a partner (a triangle the newer frame lost, or one the
 * in-between cut into pieces at the camera) stays where the game drew it. */
#define OV_HASH 65536u
static int32_t s_ov_out[MAX_TRIS];  /* newer frame triangle -> its single in-between triangle, -1 none, -2 several */
static int32_t s_ov_rev[MAX_TRIS];  /* older frame triangle -> its partner in the newer frame, or -1 */
static int32_t s_ov_hash[OV_HASH];  /* packet address + corner words -> older frame triangle + 1 */
static struct { uint64_t moved, held; } s_ov;
static uint32_t ov_key(const Tri* t) {
    uint64_t x = t->addr * 0x9E3779B97F4A7C15ull;
    for (int k = 0; k < 3; k++)
        x = (x ^ ((uint32_t)(uint16_t)t->sx[k] | (uint32_t)(uint16_t)t->sy[k] << 16)) * 0xC2B2AE3D27D4EB4Full;
    return (uint32_t)(x ^ (x >> 29) ^ (x >> 47)) & (OV_HASH - 1);
}
static int ov_same(const Tri* a, const Tri* b) {
    if (a->addr != b->addr) return 0;
    for (int k = 0; k < 3; k++)
        if (a->sx[k] != b->sx[k] || a->sy[k] != b->sy[k]) return 0;
    return 1;
}
static void ov_index(const Rec* old, const Rec* nw, uint32_t n_main) {
    for (uint32_t i = 0; i < nw->ntris; i++) s_ov_out[i] = -1;
    for (uint32_t j = 0; j < n_main; j++) {
        const uint64_t id = s_out_tri[j].identity;
        if (id >> 32 || id >= nw->ntris) continue;
        s_ov_out[id] = s_ov_out[id] == -1 ? (int32_t)j : -2;
    }
    for (uint32_t i = 0; i < old->ntris; i++) s_ov_rev[i] = -1;
    otri_build(old);
    for (uint32_t i = 0; i < nw->ntris; i++) {
        if (s_ov_out[i] < 0) continue;
        const Tri* ot = otri_find(old, &nw->tris[i]);
        if (ot) s_ov_rev[ot - old->tris] = (int32_t)i;
    }
    memset(s_ov_hash, 0, sizeof s_ov_hash);
    for (uint32_t i = 0; i < old->ntris; i++) {
        const Tri* t = &old->tris[i];
        if (s_ov_rev[i] < 0 || !t->addr) continue;
        uint32_t h = ov_key(t);
        for (uint32_t probe = 0; probe < 64 && s_ov_hash[h]; probe++) h = (h + 1) & (OV_HASH - 1);
        if (!s_ov_hash[h]) s_ov_hash[h] = (int32_t)i + 1;
    }
}
static int32_t ov_find(const Rec* old, const Tri* t) { /* the older frame's triangle this copy resends, or -1 */
    if (!t->addr) return -1;
    uint32_t h = ov_key(t);
    for (uint32_t probe = 0; probe < 64 && s_ov_hash[h]; probe++, h = (h + 1) & (OV_HASH - 1))
        if (ov_same(t, &old->tris[s_ov_hash[h] - 1])) return s_ov_hash[h] - 1;
    return -1;
}

static uint32_t overlay_emit(const Rec* old, const Rec* nw, int w, int ox, int y, int cx0, int cx1, int h,
                             int wide_w, uint32_t n) {
    int indexed = 0;
    const uint32_t n_main = n;
    for (uint32_t i = 0; i < nw->ntris && n < MAX_TRIS; i++) {
        const Tri* t = &nw->tris[i];
        if (t->zero || t->skip) continue;
        /* Corners relative to the older frame's display region: area origin + offset - region origin. */
        const int sx = t->ax - old->ax, sy = t->ay - old->ay;
        int inside = 1;
        for (int k = 0; k < 3 && inside; k++) {
            const int vx = t->sx[k] + t->dx + sx, vy = t->sy[k] + t->dy + sy;
            inside = vx >= 0 && vx < w && vy >= 0 && vy < h;
        }
        /* Or a draw area inside the region: the scene the game redraws into the box is clipped to it (area 112,80 to
         * 271,159 of the shown buffer), but its big ground and wall triangles reach past the screen. Left out, the box
         * was see-through on the game's own frames and solid black on the in-betweens: it flickered over lit ground. */
        if (!inside)
            inside = t->m.clip[0] + sx >= 0 && t->m.clip[2] + sx < w && t->m.clip[1] + sy >= 0 && t->m.clip[3] + sy < h;
        if (!inside) continue;
        PsxPresentationMaterial m = t->m;
        int c0 = m.clip[0] + sx + ox, c1 = m.clip[1] + sy + y, c2 = m.clip[2] + sx + ox, c3 = m.clip[3] + sy + y;
        if (wide_w > 0 && c0 <= ox && c2 >= ox + w - 1) { /* a full-width clip spans the wide output */
            c0 = cx0;
            c2 = cx1;
        }
        if (c0 < cx0) c0 = cx0;
        if (c1 < y) c1 = y;
        if (c2 > cx1) c2 = cx1;
        if (c3 > y + h - 1) c3 = y + h - 1;
        if (c2 < c0 || c3 < c1) continue;
        m.clip[0] = (int16_t)c0; m.clip[1] = (int16_t)c1; m.clip[2] = (int16_t)c2; m.clip[3] = (int16_t)c3;
        if (t->kind == 1 && (t->ax != nw->ax || t->ay != nw->ay)) { /* a copy of the scene: move it with the scene */
            if (!indexed) { ov_index(old, nw, n_main); indexed = 1; }
            const int32_t oi = ov_find(old, t);
            const int32_t q = oi >= 0 ? s_ov_rev[oi] : -1;
            if (q >= 0) {
                const Tri* ot = &old->tris[oi];
                const Tri* u = &nw->tris[q];
                const PsxPresentationTriangle* src = &s_out_tri[s_ov_out[q]];
                PsxPresentationTriangle* o = &s_out_tri[n];
                memset(o, 0, sizeof *o);
                o->identity = (5ull << 32) | i;
                o->resource = n;
                o->flags = (src->flags & PSX_PRESENTATION_AFFINE_UV) | presentation_mark(t);
                for (int k = 0; k < 3; k++) {
                    int kk = 0; /* corner k of the copy = corner k of the older triangle, paired by its tag */
                    while (kk < 2 && u->tok[kk] != ot->tok[k]) kk++;
                    o->vertices[k] = src->vertices[kk];
                    o->vertices[k].depth = 1.0f;
                    vertex_color(t, k, o->vertices[k].color);
                    o->vertices[k].color[3] = 1.0f;
                }
                PsxPresentationMaterial mm = s_out_mat[s_ov_out[q]];
                mm.semi = m.semi;
                mm.texpage = m.texpage;
                memcpy(mm.clip, m.clip, sizeof mm.clip);
                s_out_fix[n] = 0; s_out_path[n] = 0;
                s_out_mat[n] = mm;
                s_pv.overlay++;
                s_ov.moved++;
                n++;
                continue;
            }
            s_ov.held++;
        }
        float uv[3][2];
        if (t->textured) {
            m.texture_version = nw->texture;
            tri_limits(t, 0, &m, uv);
            m.filter = tri_filter(t);
        } else {
            for (int k = 0; k < 3; k++) uv[k][0] = uv[k][1] = 0;
        }
        PsxPresentationTriangle* o = &s_out_tri[n];
        memset(o, 0, sizeof *o);
        o->identity = (5ull << 32) | i;
        o->resource = n;
        o->flags = PSX_PRESENTATION_AFFINE_UV | presentation_mark(t);
        for (int k = 0; k < 3; k++) {
            PsxPresentationDrawVertex* v = &o->vertices[k];
            v->x = (float)(t->sx[k] + t->dx + sx + ox);
            v->y = (float)(t->sy[k] + t->dy + sy + y);
            v->reciprocal_z = 1.0;
            v->depth = 1.0f;
            v->uv[0] = uv[k][0];
            v->uv[1] = uv[k][1];
            vertex_color(t, k, v->color);
            v->color[3] = 1.0f;
        }
        /* No depth test: the game drew these over the finished frame in list order, and the box scene's PGXP depth
         * would hide it behind the in-between's own copy of the same walls and ground. */
        s_out_fix[n] = 0; s_out_path[n] = 0;
        s_out_mat[n] = m;
        s_pv.overlay++;
        n++;
    }
    return n;
}

static int render_pair(const Rec* old, const Rec* nw, double frame_alpha, int x, int y, int w, int h, int wide_w,
                       int wide_off) {
    uint32_t n = 0, lerped = 0, tokened = 0;
    s_t0 = now_ns();
    s_persp = gpu_texture_correction_enabled();
    /* The filter the game frames draw with: game.toml [video] texture_filtering, the player's setting or the
     * PSX_TEXTURE_FILTER override (main.cpp session_texture_filter). Read from the environment alone, a player's
     * session (no env var) drew the in-betweens nearest while the game frames filtered: textures flickered
     * between filtered and blocky at 20 Hz (men's room stone wall). */
    {
        const int f = gr_texture_filter();
        s_filter = f >= 0 && f <= 3 ? f : 0;
    }
    s_dark.n = 0;
    s_hit.n = s_hit.total = s_hit.moved = 0;
    const int ox = wide_w > 0 ? wide_off : x;                 /* output column of display column 0 */
    const int cx0 = wide_w > 0 ? 0 : x, cx1 = wide_w > 0 ? wide_w - 1 : x + w - 1;
    memset(&s_field, 0, sizeof s_field);
    if (s_pair_on) {
        pair_index(old);
        line_pair(old, nw);
    }
    rep_fit(old, nw);
    otri_build(old);
    spin_fit(old, nw);
    s_gone_at = 0;
    if (s_gone_on) gone_build(old, nw);
    else {
        s_ngone = 0, s_gone_seq = 0;
        s_nlate = 0;
        memset(s_late_mark, 0, old->ntris);
    }
    s_late_at = 0;
    if (s_sprite_on) sprite_die_build(old, nw);
    else s_nsdie = s_sdie_at = 0;
    s_field.x0 = (float)cx0;
    s_field.y0 = (float)y;
    s_field.cw = (float)(cx1 - cx0 + 1) / FIELD_X;
    s_field.ch = (float)h / FIELD_Y;
    int under_done = 0;
    const int depth_on = gl_renderer_get_pgxp_depth() || psx_mod_selective_depth_enabled();
    const int fades = fades_on();
    uint32_t clear_at = UINT32_MAX; /* a fill was seen: the next drawn triangle clears the depth first */
    uint8_t rebuilt_sub[SUB_SOURCE_CAP] = {0};
    uint32_t fallback_packet = UINT32_MAX;
    s_dbg_geo[0] = x; s_dbg_geo[1] = y; s_dbg_geo[2] = w; s_dbg_geo[3] = h; s_dbg_geo[4] = wide_w; s_dbg_geo[5] = ox;
    for (uint32_t i = 0; i < nw->ntris && n < MAX_TRIS; i++) {
        const Tri* t = &nw->tris[i];
        if (clear_at != UINT32_MAX && n > clear_at) {
            s_out_tri[clear_at].flags |= PSX_PRESENTATION_DEPTH_CLEAR;
            clear_at = UINT32_MAX;
        }
        if (depth_on && t->kind == 4 && clear_at == UINT32_MAX) clear_at = n;
        if (!under_done && t->list >= nw->main_list) { /* after the clears, under the scene */
            n = underlay(old, nw, frame_alpha, ox, y, cx0, cx1, h, wide_w, n, -1);
            under_done = 1;
        }
        while (s_gone_at < s_ngone && s_gone[s_gone_at].anchor <= i && n + 1 < MAX_TRIS) /* older-only, before it */
            n = gone_emit(old, nw, s_gone_at++, frame_alpha, ox, y, cx0, cx1, h, wide_w, n);
        while (s_sdie_at < s_nsdie && s_sdie[s_sdie_at].anchor <= i && n + 1 < MAX_TRIS) /* ending sprites */
            n = sprite_die_emit(old, nw, s_sdie_at++, frame_alpha, ox, y, cx0, cx1, h, wide_w, n);
        while (under_done && s_late_at < s_nlate && s_late[s_late_at].anchor <= i && n + 2 < MAX_TRIS)
            n = underlay(old, nw, frame_alpha, ox, y, cx0, cx1, h, wide_w, n, (int)s_late[s_late_at++].old);
        if (t->ax != nw->ax || t->ay != nw->ay) continue;
        const SubSource* source = t->sub_source && t->sub_source <= nw->nsub_sources
                                      ? &nw->sub_sources[t->sub_source - 1]
                                      : NULL;
        const Spin* spin = s_spin_rebuild && !s_spin_hold ? spin_group(source && source->grp ? source->grp : t->grp) : NULL;
        const int rebuild = spin && spin->near;
        const int original = rebuild && spin_has_original(nw, t, source);
        /* Missing source geometry keeps the existing hold. A zero-area game packet can still carry a source
         * polygon that turns back into view, so test the source before applying the endpoint's cull. */
        const double alpha = rebuild || spin_near(t) ? 1.0 : frame_alpha;
        /* A packet whose corners the game collapsed onto a line or a point (a hidden polygon) covers nothing on
         * the GPU, so it draws nothing in between either (its projection would still span an area). */
        if (t->zero && (!original || n + 14 > MAX_TRIS)) continue;
        PsxPresentationMaterial m = t->m;
        const int band = wide_w > 0 && t->band ? widened(t, w, h) : 0; /* the sides it widens to */
        /* Draw area relative -> the display region, clipped to it. Native-wide draws past the draw area's x range
         * into the revealed margins (the wide mirror's scissor is the whole wide width, except a split-screen half's
         * inner edge: wide_clip_x); fills keep their rect. */
        int c0 = m.clip[0] + ox, c1 = m.clip[1] + y, c2 = m.clip[2] + ox, c3 = m.clip[3] + y;
        if (wide_w > 0 && (t->band != 3 || band))
            wide_clip_x(&m, ox, cx0, cx1, &c0, &c2);
        if (c0 < cx0) c0 = cx0;
        if (c1 < y) c1 = y;
        if (c2 > cx1) c2 = cx1;
        if (c3 > y + h - 1) c3 = y + h - 1;
        if (c2 < c0 || c3 < c1) continue;
        m.clip[0] = (int16_t)c0; m.clip[1] = (int16_t)c1; m.clip[2] = (int16_t)c2; m.clip[3] = (int16_t)c3;
        if (original && n + 14 <= MAX_TRIS) {
            if (source && rebuilt_sub[t->sub_source - 1]) continue;
            if (source) rebuilt_sub[t->sub_source - 1] = 1;
            n = spin_emit_source(spin, t, source, m, nw->texture, frame_alpha, ox, y, i, n);
            s_spins.rebuilt++;
            s_spins.turn[frame_alpha >= 0.5] = spin->th * frame_alpha * 57.29578;
            continue;
        }
        if (rebuild && fallback_packet != t->addr) {
            fallback_packet = t->addr;
            s_spins.fallback++;
        }
        /* As the native frames: affine with perspective texturing off, a vertex without projection, or a polygon the
         * GPU textures affinely because a corner word lost its projection's depth (gpu_persp; the near-clip path,
         * sat, draws from the projection). Perspective there, the in-betweens slid the texture against the game
         * frame's: ground pieces near the camera showed seams in every game frame only (convoy, 20 Hz flicker). */
        const int persp = t->proj == 7 && s_persp && (!t->affine || s_aff_persp) &&
                          (t->textured != 1 || t->sat || t->gpu_persp);
        PsxPresentationTriangle* o = &s_out_tri[n];
        memset(o, 0, sizeof *o);
        o->identity = i;
        o->resource = n;
        o->flags = (persp ? 0 : PSX_PRESENTATION_AFFINE_UV) | presentation_mark(t);
        float uv[3][2];
        if (t->textured) {
            m.texture_version = nw->texture;
            if (t->textured == 2) /* rect: u/v run on from its top-left texel, limits set at capture */
                for (int k = 0; k < 3; k++) {
                    uv[k][0] = (float)(t->ru + (t->sx[k] - t->rx));
                    uv[k][1] = (float)(t->rv + (t->sy[k] - t->ry));
                }
            else tri_limits(t, persp, &m, uv);
            m.filter = tri_filter(t);

        } else {
            for (int k = 0; k < 3; k++) uv[k][0] = uv[k][1] = 0;
        }
        /* A spinning part's piece beside the camera that the GPU draws from its words (far): turned with the part
         * from its projection below (and clipped at the near plane), not moved in screen space from where the older
         * frame drew it a sixth of a turn earlier: a piece of a rotor blade split off as a wedge. */
        const int spun = spin_of(t) != NULL;
        if (spun) s_spins.path[t->proj && t->far && !t->gpu_clip ? 0 : t->affine ? 1 : t->proj == 7 ? 2 : 3]++;
        if (t->proj && t->far && !t->gpu_clip && !(spun && s_spin_far)) {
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
                /* A corner the GPU draws at its projection moves as the main path below moves it (the homogeneous
                 * lerp), which draws the other polygons that share it. Moved in screen space it parted from them
                 * by pixels when its depth changed fast beside the camera: a dark or bright bar along the wall
                 * piece's edge for one in-between (Tokyo hotel corridor, walking along the painting). */
                if (!(t->far >> k & 1) && (t->proj >> k & 1) && t->tok[k]) {
                    P3 q, m;
                    if (has_old(old_vertex(old, nw, t, t->tok[k], &t->p[k], (t->world >> k) & 1, &q)) && q.z > 1.0f) {
                        lerp_p(nw, t, k, &q, &t->p[k], alpha, &m);
                        if (m.z > 1.0f) {
                            ogx[k] = q.x / q.z;
                            ogy[k] = q.y / q.z;
                            x = m.x / m.z;
                            yy = m.y / m.z;
                            z = m.z;
                            hw[k] = 'L';
                            lerped++;
                            tokened++;
                        }
                    }
                }
                const Tri* ot = hw[k] == 'T' && t->tok[k] ? otri_find(old, t) : NULL; /* the same triangle in the older frame */
                int oj = -1;
                for (int j = 0; ot && j < 3; j++)
                    if (ot->tok[j] == t->tok[k] && (ot->drawn >> j & 1)) oj = j;
                if (oj >= 0) {
                    ogx[k] = ot->gx[oj] + (float)(ot->dx - t->dx);
                    ogy[k] = ot->gy[oj] + (float)(ot->dy - t->dy);
                    x = (float)(ogx[k] + (x - ogx[k]) * alpha);
                    yy = (float)(ogy[k] + (yy - ogy[k]) * alpha);
                    z = (float)(ot->p[oj].z + (z - ot->p[oj].z) * alpha);
                    hw[k] = 'L';
                    lerped++;
                    tokened++;
                } else if (hw[k] == 'T' && t->tok[k]) {
                    const uint32_t hh = map_find(old, t->tok[k]);
                    if (hh != MAP_SIZE && old->key[hh] == t->tok[k] && old->amb[hh] != 1 && !isnan(old->gx[hh])) {
                        float odx, ody;
                        old_offset(old, hh, t, &odx, &ody);
                        ogx[k] = old->gx[hh] + odx;
                        ogy[k] = old->gy[hh] + ody;
                        x = (float)(ogx[k] + (x - ogx[k]) * alpha);
                        yy = (float)(ogy[k] + (yy - ogy[k]) * alpha);
                        z = (float)(old->val[hh].z + (z - old->val[hh].z) * alpha);
                        hw[k] = 'L';
                        lerped++;
                    } else if ((t->world >> k & 1) && deriv_find(nw, t->tok[k]) &&
                               old_drawn_derived(old, nw, t->tok[k], 0, &ogx[k], &ogy[k])) {
                        P3 q;
                        x = (float)(ogx[k] + (x - ogx[k]) * alpha);
                        yy = (float)(ogy[k] + (yy - ogy[k]) * alpha);
                        if (old_derived(old, nw, t->tok[k], 0, &q)) z = (float)(q.z + (z - q.z) * alpha);
                        hw[k] = 'D';
                        lerped++;
                    }
                    tokened++;
                }
                if (hw[k] != 'L' && hw[k] != 'D') fix |= (uint8_t)(1u << k);
                s_how[how_index(hw[k])]++;
                v->x = x + t->dx + ox;
                v->y = yy + t->dy + y;
                v->reciprocal_z = 1.0 / (z > 1.0f ? z : 1.0f);
                v->depth = presentation_depth(t, k, z > 1.0f ? z : 1.0f);
                v->uv[0] = uv[k][0];
                v->uv[1] = uv[k][1];
                vertex_color(t, k, v->color);
                v->color[3] = 1.0f;
            }
            {
                float* c[3] = {o->vertices[0].color, o->vertices[1].color, o->vertices[2].color};
                blend_colors(old, t, alpha, c);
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
            emit_depth(o, t);
            s_out_fix[n] = fix;
            out_note(n, t, hw, 'F', ox, y);
            s_out_mat[n] = m;
            n++;
            continue;
        }
        const Spin* sg = t->proj != 7 && t->near_z > 0 && s_spin_word ? spin_of(t) : NULL;
        P3 sw[3];
        for (int k = 0; k < 3 && sg; k++)
            if (!(t->proj >> k & 1) && !spin_word(sg, t, k, &sw[k])) sg = NULL;
        if (sg) s_spins.words++;
        if ((t->proj == 7 || sg) && t->near_z > 0) {
            ClipV cv[3] = {0}, co[12];
            int behind = 0;
            for (int k = 0; k < 3; k++) {
                if (t->proj >> k & 1) cv[k].how = lerp_vertex(old, nw, t, k, alpha, &cv[k].p);
                else {
                    spin_turn(sg, &sw[k], alpha, &cv[k].p); /* spin_word */
                    cv[k].how = 'D';
                }
                cv[k].src = (int8_t)k;
                cv[k].u = uv[k][0];
                cv[k].v = uv[k][1];
                vertex_color(t, k, cv[k].c);
                behind |= cv[k].p.z < t->near_z;
            }
            {
                float* c[3] = {cv[0].c, cv[1].c, cv[2].c};
                blend_colors(old, t, alpha, c);
            }
            /* A spinning part turned in between can bring a corner the newer frame drew in front of the camera
             * behind the near plane (a rotor blade sweeping over it): clipped there, as the GPU clips such a packet
             * when the game draws it so (gpu_clip, sat), instead of projected from beside the camera. */
            const int spin_clip = behind && !t->gpu_clip && spin_of(t);
            s_spins.clipped += (uint64_t)spin_clip;
            /* Untextured, the GPU draws such a packet from its words (no projection to clip with) and drops it when a
             * corner beside the camera makes it oversize: the game frames never show a blade passing over the
             * camera. Its in-between is dropped the same way, not clipped into a grey slab across the screen. */
            if (s_spin_drop && spin_clip && !t->textured) {
                s_spins.dropped++;
                continue;
            }
            if (s_spin_drop && !behind && !t->gpu_clip && !t->textured && spin_of(t)) {
                int32_t vx[3], vy[3];
                for (int k = 0; k < 3; k++) {
                    vx[k] = (int32_t)lrint(cv[k].p.x / cv[k].p.z);
                    vy[k] = (int32_t)lrint(cv[k].p.y / cv[k].p.z);
                }
                if (psx_gpu_triangle_oversize(vx, vy, 0, 1, 2)) {
                    s_spins.dropped++;
                    continue;
                }
            }
            if ((behind && t->gpu_clip) || t->sat || spin_clip || sg) {
                int nv = clip_near(cv, t->near_z, co);
                if (s_clip_box)
                    nv = clip_box(co, nv, t->dx + ox, t->dy + y, m.clip[0] - 1.0, m.clip[2] + 2.0, m.clip[1] - 1.0,
                                  m.clip[3] + 2.0);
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
                    oc->flags = (persp ? 0 : PSX_PRESENTATION_AFFINE_UV) | presentation_mark(t);
                    uint8_t fix = 0;
                    for (int k = 0; k < 3; k++) {
                        PsxPresentationDrawVertex* v = &oc->vertices[k];
                        v->x = tv[k]->p.x / tv[k]->p.z + t->dx + ox;
                        v->y = tv[k]->p.y / tv[k]->p.z + t->dy + y;
                        v->reciprocal_z = 1.0 / tv[k]->p.z;
                        v->depth = tv[k]->p.z;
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
                    {
                        const char ch[3] = {'C', (char)('0' + nv), t->sat ? 's' : 'g'};
                        for (int k = 0; k < 3; k++) {
                            s_old_xyz[k][0] = (float)cv[k].p.x; s_old_xyz[k][1] = (float)cv[k].p.y; s_old_xyz[k][2] = (float)cv[k].p.z;
                            s_new_xyz[k][0] = (float)t->p[k].x; s_new_xyz[k][1] = (float)t->p[k].y; s_new_xyz[k][2] = (float)t->p[k].z;
                        }
                        note_probe(t, oc, ch, y, ox); /* debug: C, piece count, saturated or GPU-clipped */
                    }
                    emit_depth(oc, t);
                    s_out_fix[n] = fix;
                    {
                        const char ch[3] = {tv[0]->how, tv[1]->how, tv[2]->how};
                        out_note(n, t, ch, 'C', ox, y);
                        float np[3][2];
                        memcpy(np, s_out_np[n], sizeof np);
                        for (int k = 0; k < 3; k++) { /* a cut point is the in-between's own: no newer position */
                            const int sc = tv[k]->src;
                            s_out_np[n][k][0] = sc >= 0 ? np[sc][0] : NAN;
                            s_out_np[n][k][1] = sc >= 0 ? np[sc][1] : NAN;
                        }
                    }
                    s_out_mat[n] = m;
                    n++;
                    s_clip.out++;
                }
                continue;
            }
        }
        /* A vertex at or behind the near plane has no usable projection: draw the triangle where the game drew it
         * (its screen positions, affine) instead of leaving a hole beside the camera. */
        int ok = 0, screen_used = 0;
        char how[3];
        for (int pass = 0; pass < 2 && !ok; pass++) {
            const int screen = pass == 1;
            if (screen) {
                o->flags |= PSX_PRESENTATION_AFFINE_UV;
                s_pv.near++;
                screen_used = 1;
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
                        how[k] = old_vertex(old, nw, t, t->tok[k], &t->p[k], (t->world >> k) & 1, &q);
                        if (has_old(how[k])) {
                            s_old_xyz[k][0] = q.x; s_old_xyz[k][1] = q.y; s_old_xyz[k][2] = q.z;
                            P3 m;
                            lerp_p(nw, t, k, &q, &p, alpha, &m);
                            if (p.z >= 64.0f && q.z >= 64.0f && m.z > 1.0f)
                                field_add(p.x / p.z + t->dx + ox, p.y / p.z + t->dy + y, m.x / m.z + t->dx + ox,
                                          m.y / m.z + t->dy + y);
                            p = m;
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
                    v->depth = presentation_depth(t, k, p.z);
                } else {
                    /* No projection: where the GPU draws it (drawn_position); a projected corner here (the
                     * near-plane fallback) keeps the game's word. */
                    const int own = (t->drawn & ~t->proj) >> k & 1;
                    v->x = (own ? t->gx[k] : (float)t->sx[k]) + t->dx + ox;
                    v->y = (own ? t->gy[k] : (float)t->sy[k]) + t->dy + y;
                    v->reciprocal_z = 1.0;
                    v->depth = t->native_sz[k];
                    if (band) { /* stretch over the margins: the left edge to column 0, the right to the last */
                        const int other = t->sx[(k + 1) % 3] != t->sx[k] ? t->sx[(k + 1) % 3] : t->sx[(k + 2) % 3];
                        const int left = t->sx[k] < other;
                        if (band & (left ? 1 : 2)) v->x += left ? -wide_off : wide_off;
                    }
                }
                v->uv[0] = uv[k][0];
                v->uv[1] = uv[k][1];
                vertex_color(t, k, v->color);
                v->color[3] = 1.0f;
            }
        }
        if (!screen_used) {
            float* c[3] = {o->vertices[0].color, o->vertices[1].color, o->vertices[2].color};
            blend_colors(old, t, alpha, c);
        }
        if (t->sprite == 7 && !screen_used) {
            if (has_old(how[0]) && has_old(how[1]) && has_old(how[2])) sprite_color(old, t, alpha, o);
            else if (t->sprite_life & SPR_FIRST) /* reborn: fades in from nothing (sprite_die_build) */
                for (int k = 0; k < 3; k++)
                    for (int c = 0; c < 3; c++) o->vertices[k].color[c] *= (float)alpha;
        }
        if (s_gone_on && !screen_used && gone_turned(old, nw, t, o, how)) continue; /* faces away in between */
        int paired = 0;
        if (s_pair_on && pairable(t) && !band) {
            const Tri* q = t->kind != 3              ? pair_old(old, t)
                           : s_line_old[i] != UINT32_MAX ? &old->tris[s_line_old[i]]
                                                         : NULL;
            if (q) {
                /* Between where the GPU drew each (drawn_position): the game's words are whole pixels, the
                 * frames themselves sub-pixel, so a lerp of the words ends up to a pixel off the next frame and
                 * the piece's edges jump at every game frame. */
                for (int k = 0; k < 3; k++) {
                    const int nown = (t->drawn & ~t->proj) >> k & 1, qown = (q->drawn & ~q->proj) >> k & 1;
                    const float nx = (nown ? t->gx[k] : (float)t->sx[k]) + (float)t->dx;
                    const float ny = (nown ? t->gy[k] : (float)t->sy[k]) + (float)t->dy;
                    const float qx = (qown ? q->gx[k] : (float)q->sx[k]) + (float)q->dx;
                    const float qy = (qown ? q->gy[k] : (float)q->sy[k]) + (float)q->dy;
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
        if (fades && fade_overlay(t)) fade_color(old, nw, i, frame_alpha, o); /* screen fades at 60 fps */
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
        /* Part of the 3D scene but neither interpolated nor paired: follow the motion field. Not an unpaired line (a
         * reticle layer that changed size): drawn as the newer frame has it. */
        uint8_t fix = 0;
        if (t->proj || (t->list == nw->main_list && !paired && !band && t->kind != 4 && t->kind != 3))
            for (int k = 0; k < 3; k++)
                if (!has_old(how[k]) && how[k] != 'H') fix |= (uint8_t)(1u << k);
        s_out_fix[n] = fix;
        out_note(n, t, how, 'M', ox, y);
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
        /* Screen fallback after a failed near-plane projection has no depth
         * correspondence. Ordinary screen-space corners can carry native SZ. */
        if (!screen_used && (t->proj == 7 || t->depth == PSX_PRESENTATION_SCENE_DEPTH))
            emit_depth(o, t);
        s_out_mat[n] = m;
        n++;
    }
    if (clear_at != UINT32_MAX && n > clear_at) s_out_tri[clear_at].flags |= PSX_PRESENTATION_DEPTH_CLEAR;
    if (!under_done) n = underlay(old, nw, frame_alpha, ox, y, cx0, cx1, h, wide_w, n, -1);
    while (s_sdie_at < s_nsdie && n + 1 < MAX_TRIS)
        n = sprite_die_emit(old, nw, s_sdie_at++, frame_alpha, ox, y, cx0, cx1, h, wide_w, n);
    while (s_late_at < s_nlate && n + 2 < MAX_TRIS) /* after the newer frame's last triangle */
        n = underlay(old, nw, frame_alpha, ox, y, cx0, cx1, h, wide_w, n, (int)s_late[s_late_at++].old);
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
                v->color[0] = frame_alpha < 0.5 ? 1.0f : 0.0f;
                v->color[1] = frame_alpha < 0.5 ? 0.0f : 1.0f;
                v->color[3] = 1.0f;
            }
            s_out_fix[n] = 0; s_out_path[n] = 0;
            s_out_mat[n] = m;
            n++;
        }
    }
    if (s_overlay_on) n = overlay_emit(old, nw, w, ox, y, cx0, cx1, h, wide_w, n); /* on top: drawn last */
    FILE* odump = NULL;
    if (s_odump_left > 0 && (odump = fopen(s_odump_path, s_odump_n++ ? "a" : "w")) != NULL) {
        /* debug: one line per output corner, before the motion field moves it */
        fprintf(odump, "frame %d n %u alpha %.3f\n", s_odump_n, n, frame_alpha);
        for (uint32_t i = 0; i < n; i++)
            for (int k = 0; k < 3; k++) {
                const PsxPresentationDrawVertex* v = &s_out_tri[i].vertices[k];
                fprintf(odump, "%u %d %c %c %d %.3f %.3f %.3f %.3f %.4f %llu\n", i, k, s_out_path[i] ? s_out_path[i] : '0',
                        s_out_path[i] ? s_out_how[i][k] : '-', s_out_fix[i] >> k & 1, s_out_np[i][k][0], s_out_np[i][k][1],
                        v->x, v->y, v->depth, (unsigned long long)s_out_tri[i].identity);
            }
        s_odump_left--;
    }
    if (s_weld_on) weld_corners(n);
    if (s_field_on && field_solve()) {
        if (s_far_on) far_build(n);
        for (uint32_t i = 0; i < n; i++) {
            if (!s_out_fix[i]) continue;
            for (int k = 0; k < 3; k++)
                if (s_out_fix[i] & (1u << k)) {
                    PsxPresentationDrawVertex* v = &s_out_tri[i].vertices[k];
                    float fdx, fdy;
                    if (!(s_far_on && far_at(v->x, v->y, &fdx, &fdy))) field_at(v->x, v->y, &fdx, &fdy);
                    v->x += fdx;
                    v->y += fdy;
                }
            s_pv.fixed++;
        }
    }
    if (odump) { /* every corner where it is drawn: after weld_corners and the motion field (1 = the field moved it) */
        fprintf(odump, "field\n");
        for (uint32_t i = 0; i < n; i++)
            for (int k = 0; k < 3; k++)
                fprintf(odump, "%u %d %.3f %.3f %d\n", i, k, s_out_tri[i].vertices[k].x, s_out_tri[i].vertices[k].y,
                        s_out_fix[i] >> k & 1);
        fclose(odump);
    }
    if (s_str_on) stretch_measure(old, nw, n);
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

static int provider_body(void* user, int x, int y, int w, int h, int repeated, int crop[4]) {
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
    /* The host is late (presentation_gpu.h): the GPU could not keep up, so the game and its music would slow down.
     * Show the game's own frame this vblank; s_k still counts it, so the next in-between keeps its alpha. */
    if (repeated == 2) { s_pv.late++; return 0; }
    const uint64_t seq = atomic_load(&s_rt_latest);
    if (!seq) { s_pv.no_pair++; return 0; }
    const Rec* nw = &s_rec[seq % SLOTS];
    const Rec* old = &s_rec[(seq - 1) % SLOTS];
    if (atomic_load(&nw->seq) != seq || atomic_load(&old->seq) != seq - 1 || !nw->texture) {
        s_pv.no_pair++;
        return 0;
    }
    /* Close both records to after-seal lists (post_list) before reading them; one being appended to right now is
     * not drawn this time (the game's frame is shown). */
    {
        int st = 0;
        if (!atomic_compare_exchange_strong((_Atomic int*)&nw->post, &st, 2) && st == 1) { s_pv.post_busy++; return 0; }
        st = 0;
        if (!atomic_compare_exchange_strong((_Atomic int*)&old->post, &st, 2) && st == 1) { s_pv.post_busy++; return 0; }
    }
    /* Screens without 3D (title, menus, briefings, messages): nothing to interpolate, and a redrawn in-between
     * would alternate with the game's frame (lines and blended panels rasterise slightly differently). */
    if (!nw->proj_verts || !old->proj_verts) { s_pv.screen2d++; return 0; }
    /* The frame on screen must be the older one, drawn in this display region; the newer one in the other. */
    if (old->ax != x || old->ay != y || (nw->ax == x && nw->ay == y)) { s_pv.wrong_area++; return 0; }
    if (nw->unsupported || old->unsupported) { s_pv.unsupported++; return 0; }
    if (!s_render_on) return 0;
    /* A new stock-camera view is a cut even when the scene still has matching triangles. */
    if (nw->camera_handoff != old->camera_handoff) {
        s_pv.cut++;
        s_pv.handoff_cuts++;
        return 0;
    }
    { /* debug (mod_cmd sf3_scene post): HUD lists (untagged, after the scene list, in the frame's area) in the pair */
        uint32_t ho = 0, hn = 0;
        for (uint32_t i = 0; i < old->ntris; i++) ho += old->tris[i].list > old->main_list && !old->tris[i].proj &&
                                                         old->tris[i].ax == old->ax && old->tris[i].ay == old->ay;
        for (uint32_t i = 0; i < nw->ntris; i++) hn += nw->tris[i].list > nw->main_list && !nw->tris[i].proj &&
                                                       nw->tris[i].ax == nw->ax && nw->tris[i].ay == nw->ay;
        s_pv.hud_pairs++;
        if (ho && hn * 2 < ho) s_pv.hud_gap++;
        if (ho || hn) s_pv.hud_any++;
        if (ho && hn) s_pv.hud_both++;
    }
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

/* Debug: what each vblank showed (mod_cmd sf3_scene "trace"): N the game's new frame, a/b an in-between drawn
 * (alpha below/above 1/2), H the game's frame again because the frame lasted longer than the hold (s_k >= s_hold),
 * L host late, P no pair, W wrong area, C cut, 2 screen without 3D, U unsupported, F render failed, R rendering off.
 * Each entry: the letter, then s_k and s_hold. */
#define TRACE_N 1024
static struct { char why; uint8_t k, hold; } s_trace[TRACE_N];
static uint32_t s_trace_n;
/* Once an in-between of this game frame is on screen, a vblank that draws none (host late, frame held longer than
 * the hold, the next pair arriving) must not go back to the game's older frame: the picture would step forward,
 * back, then forward again, and the car's lighting flashes with it. The private target still holds that in-between
 * (presentation_gpu.h: output kept until the next render), so it is shown again. */
static int s_shown, s_shown_crop[4];
static uint64_t s_reshown;
static int s_reshow_on = 1;
static int provider(void* user, int x, int y, int w, int h, int repeated, int crop[4]) {
    const uint64_t late = s_pv.late, np = s_pv.no_pair, wa = s_pv.wrong_area, cut = s_pv.cut, s2 = s_pv.screen2d,
                   un = s_pv.unsupported, rf = s_pv.render_failed;
    int r = provider_body(user, x, y, w, h, repeated, crop);
    char why = !repeated ? 'N' : r ? (s_k * 2 < s_hold ? 'a' : 'b') : s_pv.late != late ? 'L' : s_k >= s_hold ? 'H'
             : s_pv.no_pair != np ? 'P' : s_pv.wrong_area != wa ? 'W' : s_pv.cut != cut ? 'C' : s_pv.screen2d != s2 ? '2'
             : s_pv.unsupported != un ? 'U' : s_pv.render_failed != rf ? 'F' : 'R';
    if (!repeated) s_shown = 0;
    else if (r) {
        s_shown = 1;
        memcpy(s_shown_crop, crop, sizeof s_shown_crop);
    } else if (s_shown && s_reshow_on && s_render_on && why != 'F') {
        int wide_w = 0, wide_off = 0;
        if (!psx_presentation_gpu_wide_layout(&wide_w, &wide_off)) wide_w = wide_off = 0;
        /* Same layout as when it was drawn; otherwise the game's frame. */
        if (s_shown_crop[0] == (wide_w > 0 ? 0 : x) && s_shown_crop[1] == y &&
            s_shown_crop[2] == (wide_w > 0 ? wide_w : w) && s_shown_crop[3] == h) {
            memcpy(crop, s_shown_crop, sizeof s_shown_crop);
            r = 1;
            s_reshown++;
            why = (char)(why - 'A' + 'a'); /* lower case: the last in-between shown again, for this reason */
        } else {
            s_shown = 0;
        }
    }
    s_trace[s_trace_n % TRACE_N].why = why;
    s_trace[s_trace_n % TRACE_N].k = (uint8_t)s_k;
    s_trace[s_trace_n % TRACE_N].hold = (uint8_t)s_hold;
    s_trace_n++;
    return r;
}

/* ------------------------------------------------------------------------------------------------------------ */

static int command(const char* args, char* reply, int cap) {
    if (args && !strncmp(args, "trace", 5)) { /* the last N vblanks (default 240), oldest first: "why k hold" */
        int want = atoi(args + 5);
        if (want <= 0 || want > TRACE_N) want = 240;
        if ((uint32_t)want > s_trace_n) want = (int)s_trace_n;
        int o = snprintf(reply, (size_t)cap, "{\"n\":%u,\"t\":\"", s_trace_n);
        for (int i = 0; i < want && o < cap - 8; i++) {
            const uint32_t j = (s_trace_n - (uint32_t)want + (uint32_t)i) % TRACE_N;
            o += snprintf(reply + o, (size_t)(cap - o), "%c%u%u ", s_trace[j].why, s_trace[j].k % 10, s_trace[j].hold % 10);
        }
        return o + snprintf(reply + o, (size_t)(cap - o), "\"}");
    }
    if (args && args[0] == 'r' && (args[1] == '0' || args[1] == '1')) s_render_on = args[1] == '1';
    if (args && args[0] == 'w' && (args[1] == '0' || args[1] == '1')) s_walk_on = args[1] == '1';
    if (args && args[0] == 'f' && (args[1] == '0' || args[1] == '1') && !args[2]) s_field_on = args[1] == '1';
    if (args && args[0] == 'p' && (args[1] == '0' || args[1] == '1') && !args[2]) s_pair_on = args[1] == '1';
    if (args && args[0] == 'o' && (args[1] == '0' || args[1] == '1') && !args[2]) s_overlay_on = args[1] == '1';
    if (args && (!strcmp(args, "weld") || !strcmp(args, "weld0") || !strcmp(args, "weld1"))) {
        if (args[4]) s_weld_on = args[4] == '1';
        return snprintf(reply, (size_t)cap, "{\"weld\":%d,\"welded\":%llu}", s_weld_on, (unsigned long long)s_welded);
    }
    if (args && (!strcmp(args, "far") || !strcmp(args, "far0") || !strcmp(args, "far1"))) {
        if (args[3]) s_far_on = args[3] == '1';
        return snprintf(reply, (size_t)cap, "{\"far\":%d,\"used\":%llu,\"samples\":%u}", s_far_on,
                        (unsigned long long)s_far_used, s_nfar);
    }
    if (args && (!strcmp(args, "color") || !strcmp(args, "color0") || !strcmp(args, "color1"))) {
        if (args[5]) s_color_on = args[5] == '1';
        return snprintf(reply, (size_t)cap, "{\"color\":%d,\"colored\":%llu}", s_color_on,
                        (unsigned long long)s_colored);
    }
    if (args && (!strcmp(args, "reshow") || !strcmp(args, "reshow0") || !strcmp(args, "reshow1"))) {
        if (args[6]) s_reshow_on = args[6] == '1';
        return snprintf(reply, (size_t)cap, "{\"reshow\":%d,\"reshown\":%llu}", s_reshow_on,
                        (unsigned long long)s_reshown);
    }
    if (args && !strcmp(args, "reset")) {
        memset(&s_pv, 0, sizeof s_pv);
        memset(&s_cap, 0, sizeof s_cap);
        memset(&s_walk, 0, sizeof s_walk);
        memset(&s_direct, 0, sizeof s_direct);
        memset(&s_postc, 0, sizeof s_postc);
        memset(&s_tag, 0, sizeof s_tag);
        memset(&s_fade, 0, sizeof s_fade);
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
                          "%s\"pkt%u @%08X k%u p%u tex%u semi%d tp%03X clut%u,%u rgb%06X [%d,%d %d,%d %d,%d] uv %u,%u %u,%u %u,%u\"",
                          c ? "," : "", t->pkt, t->addr, t->kind, t->proj, t->textured, t->m.semi, t->m.texpage, t->m.clut_x,
                          t->m.clut_y, t->rgb[0], t->sx[0] + t->dx, t->sy[0] + t->dy, t->sx[1] + t->dx,
                          t->sy[1] + t->dy, t->sx[2] + t->dx, t->sy[2] + t->dy, t->u[0], t->v[0], t->u[1], t->v[1],
                          t->u[2], t->v[2]);
            c++;
        }
        return o + snprintf(reply + o, (size_t)(cap - o), "]}");
    }
    if (args && !strncmp(args, "at ", 3)) { /* debug "at X Y": triangles of the newest frame covering a display point
                                             * (display pixels, draw offset applied), painter order */
        int px = 0, py = 0;
        if (sscanf(args + 3, "%d %d", &px, &py) != 2) return snprintf(reply, (size_t)cap, "{}");
        const uint64_t q = s_rec ? atomic_load(&s_rt_latest) : 0;
        if (!q) return snprintf(reply, (size_t)cap, "{}");
        const Rec* r = &s_rec[q % SLOTS];
        int o = snprintf(reply, (size_t)cap, "{\"at\":["), c = 0;
        for (uint32_t i = 0; i < r->ntris && o < cap - 400; i++) {
            const Tri* t = &r->tris[i];
            if (t->ax != r->ax || t->ay != r->ay || t->zero) continue;
            double e[3];
            for (int k = 0; k < 3; k++) {
                const int a = k, b = (k + 1) % 3;
                e[k] = (double)(t->sx[b] - t->sx[a]) * (py - t->dy - t->sy[a]) - (double)(t->sy[b] - t->sy[a]) * (px - t->dx - t->sx[a]);
            }
            if (!((e[0] >= 0 && e[1] >= 0 && e[2] >= 0) || (e[0] <= 0 && e[1] <= 0 && e[2] <= 0))) continue;
            o += snprintf(reply + o, (size_t)(cap - o), "%s\"i%u l%u pkt%u k%u p%u tex%u semi%d d%u tp%03X clut%u,%u w%u aff%u far%u nz%.0f band%u rgb%06X,%06X,%06X [%d,%d %d,%d %d,%d]\"",
                          c++ ? "," : "", i, t->list, t->pkt, t->kind, t->proj, t->textured, t->m.semi,
                          (t->m.flags & PSX_PRESENTATION_DITHER) != 0, t->m.texpage, t->m.clut_x, t->m.clut_y, t->world, t->affine, t->far, (double)t->near_z, t->band,
                          t->rgb[0], t->rgb[1], t->rgb[2], t->sx[0] + t->dx, t->sy[0] + t->dy, t->sx[1] + t->dx, t->sy[1] + t->dy,
                          t->sx[2] + t->dx, t->sy[2] + t->dy);
        }
        return o + snprintf(reply + o, (size_t)(cap - o), "]}");
    }
    if (args && !strncmp(args, "box ", 4)) { /* debug "box X0 Y0 X1 Y1": character triangles of the newest frame in a
                                             * display box, with each corner's older-frame source and positions */
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (sscanf(args + 4, "%d %d %d %d", &x0, &y0, &x1, &y1) != 4) return snprintf(reply, (size_t)cap, "{}");
        const uint64_t q = s_rec ? atomic_load(&s_rt_latest) : 0;
        if (q < 2) return snprintf(reply, (size_t)cap, "{}");
        const Rec* r = &s_rec[q % SLOTS];
        const Rec* old = &s_rec[(q - 1) % SLOTS];
        int o = snprintf(reply, (size_t)cap, "{\"box\":["), c = 0;
        for (uint32_t i = 0; i < r->ntris && o < cap - 400 && c < 40; i++) {
            const Tri* t = &r->tris[i];
            if (t->ax != r->ax || t->ay != r->ay || t->world == 7 || t->proj != 7) continue;
            int lx = 9999, hx = -9999, ly = 9999, hy = -9999;
            for (int k = 0; k < 3; k++) {
                lx = t->sx[k] + t->dx < lx ? t->sx[k] + t->dx : lx; hx = t->sx[k] + t->dx > hx ? t->sx[k] + t->dx : hx;
                ly = t->sy[k] + t->dy < ly ? t->sy[k] + t->dy : ly; hy = t->sy[k] + t->dy > hy ? t->sy[k] + t->dy : hy;
            }
            if (hx < x0 || lx > x1 || hy < y0 || ly > y1) continue;
            char hw[3];
            float ox[3], oy[3];
            for (int k = 0; k < 3; k++) {
                P3 qq;
                hw[k] = t->tok[k] ? old_vertex(old, r, t, t->tok[k], &t->p[k], (t->world >> k) & 1, &qq) : 'P';
                ox[k] = oy[k] = -1;
                const uint32_t hh = t->tok[k] ? map_find(old, t->tok[k]) : MAP_SIZE;
                if (hh != MAP_SIZE && old->key[hh] == t->tok[k]) { ox[k] = old->gx[hh]; oy[k] = old->gy[hh]; }
            }
            o += snprintf(reply + o, (size_t)(cap - o), "%s\"i%u pkt%u z%u tp%03X %c%c%c aff%u far%u w[%d,%d %d,%d %d,%d] g[%.2f,%.2f %.2f,%.2f %.2f,%.2f] old[%.2f,%.2f %.2f,%.2f %.2f,%.2f] pz %.0f %.0f %.0f\"",
                          c++ ? "," : "", i, t->pkt, t->zero, t->m.texpage, hw[0], hw[1], hw[2], t->affine, t->far,
                          t->sx[0] + t->dx, t->sy[0] + t->dy, t->sx[1] + t->dx, t->sy[1] + t->dy, t->sx[2] + t->dx, t->sy[2] + t->dy,
                          t->gx[0] + t->dx, t->gy[0] + t->dy, t->gx[1] + t->dx, t->gy[1] + t->dy, t->gx[2] + t->dx, t->gy[2] + t->dy,
                          ox[0], oy[0], ox[1], oy[1], ox[2], oy[2], (double)t->p[0].z, (double)t->p[1].z, (double)t->p[2].z);
        }
        return o + snprintf(reply + o, (size_t)(cap - o), "]}");
    }
    if (args && !strcmp(args, "rects")) { /* debug: semi-transparent rects of the newest frame, every list */
        const uint64_t q = s_rec ? atomic_load(&s_rt_latest) : 0;
        if (!q) return snprintf(reply, (size_t)cap, "{}");
        const Rec* r = &s_rec[q % SLOTS];
        int o = snprintf(reply, (size_t)cap, "{\"area\":[%d,%d],\"geo\":[%d,%d,%d,%d,%d,%d],\"rects\":[", r->ax, r->ay,
                         s_dbg_geo[0], s_dbg_geo[1], s_dbg_geo[2], s_dbg_geo[3], s_dbg_geo[4], s_dbg_geo[5]), c = 0;
        for (uint32_t i = 0; i < r->ntris && o < cap - 300 && c < 40; i++) {
            const Tri* t = &r->tris[i];
            if (t->kind != 2 || t->m.semi < 0) continue;
            o += snprintf(reply + o, (size_t)(cap - o), "%s\"i%u wid%d dx%d,%d l%u pkt%u tex%u semi%d tp%03X depth%u rgb%06X r%d,%d uv%d,%d ax%d,%d [%d,%d %d,%d %d,%d]\"",
                          c++ ? "," : "", i, t->band ? widened(t, s_dbg_geo[2], s_dbg_geo[3]) : -1, t->dx, t->dy, t->list, t->pkt, t->textured, t->m.semi, t->m.texpage, (t->m.texpage >> 7) & 3, t->rgb[0],
                          t->rx, t->ry, t->ru, t->rv, t->ax, t->ay, t->sx[0] + t->dx, t->sy[0] + t->dy, t->sx[1] + t->dx,
                          t->sy[1] + t->dy, t->sx[2] + t->dx, t->sy[2] + t->dy);
        }
        return o + snprintf(reply + o, (size_t)(cap - o), "]}");
    }
    if (args && (!strcmp(args, "big") || !strcmp(args, "sprites"))) { /* big triangles / semi sprites of the newest frame */
        s_big_sprites = args[0] == 's';
        const uint64_t q = s_rec ? atomic_load(&s_rt_latest) : 0;
        if (!q) return snprintf(reply, (size_t)cap, "{}");
        const Rec* r = &s_rec[q % SLOTS];
        unsigned cnt[4][5] = {{0}}, area[4][5] = {{0}};
        for (uint32_t i = 0; i < r->ntris; i++) { /* semi-transparent census: per mode and kind, count and area */
            const Tri* t = &r->tris[i];
            if (t->m.semi < 0 || t->m.semi > 3 || t->kind > 4) continue;
            cnt[t->m.semi][t->kind]++;
            area[t->m.semi][t->kind] += (unsigned)abs((t->sx[1] - t->sx[0]) * (t->sy[2] - t->sy[0]) -
                                                      (t->sx[2] - t->sx[0]) * (t->sy[1] - t->sy[0])) / 2;
        }
        int o = snprintf(reply, (size_t)cap, "{\"semi\":\""), c = 0;
        for (int s = 0; s < 4; s++)
            for (int k = 0; k < 5; k++)
                if (cnt[s][k]) o += snprintf(reply + o, (size_t)(cap - o), "m%d k%d n%u area%u; ", s, k, cnt[s][k], area[s][k]);
        o += snprintf(reply + o, (size_t)(cap - o), "\",\"n\":%u,\"big\":[", r->ntris);
        for (uint32_t i = 0; i < r->ntris && o < cap - 200 && c < 24; i++) {
            const Tri* t = &r->tris[i];
            const int a = abs((t->sx[1] - t->sx[0]) * (t->sy[2] - t->sy[0]) - (t->sx[2] - t->sx[0]) * (t->sy[1] - t->sy[0])) / 2;
            if (s_big_sprites ? !(t->m.semi >= 0 && (t->kind == 2 || !t->proj) && t->list != 5) : a < 320 * 240 / 8) continue;
            o += snprintf(reply + o, (size_t)(cap - o), "%s\"i%u l%u pkt%u k%u p%u tex%u semi%d d%u tp%03X aff%u far%u sat%u clip%u nz%.0f band%u rgb%06X a%d [%d,%d %d,%d %d,%d]\"",
                          c ? "," : "", i, t->list, t->pkt, t->kind, t->proj, t->textured, t->m.semi, (t->m.flags & PSX_PRESENTATION_DITHER) != 0, t->m.texpage, t->affine, t->far, t->sat, t->gpu_clip, (double)t->near_z, t->band, t->rgb[0], a,
                          t->sx[0] + t->dx, t->sy[0] + t->dy, t->sx[1] + t->dx, t->sy[1] + t->dy, t->sx[2] + t->dx,
                          t->sy[2] + t->dy);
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
    if (args && (!strcmp(args, "fade0") || !strcmp(args, "fade1") || !strcmp(args, "fade"))) { /* screen fades */
        if (args[4]) s_fade_dbg = args[4] == '1';
        return snprintf(reply, (size_t)cap, "{\"option\":%d,\"forced\":%d,\"on\":%d,\"overlays\":%llu,\"blended\":%llu,"
                        "\"unpaired\":%llu,\"last\":\"%06X->%06X\"}", s_fades, s_fade_dbg, fades_on(),
                        (unsigned long long)s_fade.overlays, (unsigned long long)s_fade.blended,
                        (unsigned long long)s_fade.unpaired, s_fade.last_old, s_fade.last_new);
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
    if (args && (!strcmp(args, "ap0") || !strcmp(args, "ap1"))) {
        s_aff_persp = args[2] == '1';
        return snprintf(reply, (size_t)cap, "{\"ap\":%d}", s_aff_persp);
    }
    if (args && (!strcmp(args, "sp0") || !strcmp(args, "sp1"))) s_sprite_on = args[2] == '1';
    if (args && !strcmp(args, "sprites2")) { /* debug: the newest frame's sprite quads: life phase, colour, older pair */
        const uint64_t q = s_rec ? atomic_load(&s_rt_latest) : 0;
        if (q < 2) return snprintf(reply, (size_t)cap, "{}");
        const Rec* r = &s_rec[q % SLOTS];
        const Rec* old = &s_rec[(q - 1) % SLOTS];
        int o = snprintf(reply, (size_t)cap, "{\"seq\":%llu,\"s\":[", (unsigned long long)q), c = 0;
        for (uint32_t i = 0; i < r->ntris && o < cap - 200 && c < 40; i++) {
            const Tri* t = &r->tris[i];
            if (!t->sprite) continue;
            int paired = 0;
            for (uint32_t j = 0; j < old->ntris && !paired; j++)
                paired = old->tris[j].proj == 7 && old->tris[j].tok[0] && tri_key(&old->tris[j]) == tri_key(t);
            o += snprintf(reply + o, (size_t)(cap - o), "%s\"i%u @%08X s%u ph%u rgb%06X pair%d [%d,%d %d,%d %d,%d]\"", c++ ? "," : "",
                          i, t->addr, t->sprite, t->sprite_life, t->rgb[0], paired, t->sx[0] + t->dx, t->sy[0] + t->dy,
                          t->sx[1] + t->dx, t->sy[1] + t->dy, t->sx[2] + t->dx, t->sy[2] + t->dy);
        }
        return o + snprintf(reply + o, (size_t)(cap - o), "]}");
    }
    if (args && (!strcmp(args, "spr") || !strcmp(args, "sp0") || !strcmp(args, "sp1"))) /* effect sprites (sprite_sort): sorted, reborn, quads tagged, in-between fades */
        return snprintf(reply, (size_t)cap, "{\"on\":%d,\"sorts\":%llu,\"born\":%llu,\"quads\":%llu,\"bound\":%llu,\"no_proj\":%llu,"
                        "\"full\":%llu,\"faded\":%llu,\"died\":%llu}", s_sprite_on, (unsigned long long)s_sprs.sorts, (unsigned long long)s_sprs.born,
                        (unsigned long long)s_sprs.quads, (unsigned long long)s_sprs.bound,
                        (unsigned long long)s_sprs.no_proj, (unsigned long long)s_sprs.full,
                        (unsigned long long)s_sprs.faded, (unsigned long long)s_sprs.died);
    if (args && !strcmp(args, "lc")) return snprintf(reply, (size_t)cap, "{\"moved\":%u}", s_cmp.diff);
    if (args && (!strcmp(args, "str0") || !strcmp(args, "str1"))) {
        s_str_on = args[3] == '1';
        memset(&s_str, 0, sizeof s_str);
        return snprintf(reply, (size_t)cap, "{\"str\":%d}", s_str_on);
    }
    if (args && !strcmp(args, "str")) {
        int o = snprintf(reply, (size_t)cap, "{\"on\":%d,\"tris\":%llu,\"stretched\":%llu,\"worst\":%.1f,"
                         "\"how\":\"L%llu T%llu A%llu P%llu D%llu R%llu\",\"e\":[", s_str_on,
                         (unsigned long long)s_str.tris, (unsigned long long)s_str.stretched, (double)s_str.worst,
                         (unsigned long long)s_str.how[0], (unsigned long long)s_str.how[1],
                         (unsigned long long)s_str.how[2], (unsigned long long)s_str.how[3],
                         (unsigned long long)s_str.how[7], (unsigned long long)s_str.how[8]);
        for (int i = 0; i < s_str.ne && o < cap - 220; i++)
            o += snprintf(reply + o, (size_t)(cap - o), "%s\"%s\"", i ? "," : "", s_str.e[i]);
        memset(&s_str, 0, sizeof s_str);
        return o + snprintf(reply + o, (size_t)(cap - o), "]}");
    }
    if (args && (!strcmp(args, "hl0") || !strcmp(args, "hl1"))) {
        s_hl = args[2] == '1';
        return snprintf(reply, (size_t)cap, "{\"hl\":%d}", s_hl);
    }
    if (args && (!strcmp(args, "g0") || !strcmp(args, "g1") || !strcmp(args, "gone"))) { /* back faces (gone_build) */
        if (args[1] == '0' || args[1] == '1') s_gone_on = args[1] == '1';
        return snprintf(reply, (size_t)cap,
                        "{\"on\":%d,\"frames\":%llu,\"tris\":%llu,\"drawn\":%llu,\"turned\":%llu,\"no_anchor\":%llu,"
                        "\"no_vertex\":%llu,\"culled_new\":%llu,\"last\":%u}",
                        s_gone_on, (unsigned long long)s_gn.frames, (unsigned long long)s_gn.tris,
                        (unsigned long long)s_gn.drawn, (unsigned long long)s_gn.turned,
                        (unsigned long long)s_gn.no_anchor, (unsigned long long)s_gn.no_vertex,
                        (unsigned long long)s_gn.culled_new, s_ngone);
    }
    if (args && !strncmp(args, "spindump ", 9)) { /* debug "spindump GRP PATH": a drawing call's vertices, older/newer */
        unsigned grp = 0;
        char path[512];
        if (sscanf(args + 9, "%x %511s", &grp, path) != 2) return snprintf(reply, (size_t)cap, "{}");
        const uint64_t q = s_rec ? atomic_load(&s_rt_latest) : 0;
        if (q < 2) return snprintf(reply, (size_t)cap, "{}");
        const Rec* r = &s_rec[q % SLOTS];
        const Rec* old = &s_rec[(q - 1) % SLOTS];
        otri_build(old);
        FILE* f = fopen(path, "w");
        if (!f) return snprintf(reply, (size_t)cap, "{\"error\":\"open\"}");
        int c = 0;
        for (uint32_t i = 0; i < r->ntris; i++) {
            const Tri* t = &r->tris[i];
            if (t->grp != grp || t->ax != r->ax || t->ay != r->ay) continue;
            fprintf(f, "tri %u tex %u pkt %u proj %u zero %u tp %03X rgb %06X far %u gpuclip %u sat %u nz %.1f source %u\n",
                    i, t->textured, t->pkt, t->proj, t->zero, t->m.texpage, t->rgb[0], t->far, t->gpu_clip,
                    t->sat, (double)t->near_z, t->sub_source);
            for (int k = 0; k < 3; k++) {
                P3 qq = {0, 0, 0};
                const char hw = t->tok[k] ? old_vertex(old, r, t, t->tok[k], &t->p[k], (t->world >> k) & 1, &qq) : 'P';
                fprintf(f, "  v %016llX %c old %.3f %.3f %.3f new %.3f %.3f %.3f\n", (unsigned long long)t->tok[k], hw,
                        (double)qq.x, (double)qq.y, (double)qq.z, (double)t->p[k].x, (double)t->p[k].y, (double)t->p[k].z);
            }
            c++;
        }
        fclose(f);
        return snprintf(reply, (size_t)cap, "{\"seq\":%llu,\"tris\":%d}", (unsigned long long)q, c);
    }
    if (args && !strncmp(args, "spinwatch ", 10)) { /* debug "spinwatch GRP PATH" (spin_watch) */
        unsigned grp = 0;
        if (sscanf(args + 10, "%x %511s", &grp, s_watch_path) != 2) return snprintf(reply, (size_t)cap, "{}");
        s_watch_grp = grp;
        return snprintf(reply, (size_t)cap, "{\"armed\":\"%08X\"}", grp);
    }
    if (args && (!strcmp(args, "spinf0") || !strcmp(args, "spinf1"))) s_spin_far = args[5] == '1';
    if (args && (!strcmp(args, "spinu0") || !strcmp(args, "spinu1"))) s_spin_under = args[5] == '1';
    if (args && (!strcmp(args, "spind0") || !strcmp(args, "spind1"))) s_spin_drop = args[5] == '1';
    if (args && (!strcmp(args, "spinw0") || !strcmp(args, "spinw1"))) s_spin_word = args[5] == '1';
    if (args && (!strcmp(args, "spinr0") || !strcmp(args, "spinr1"))) s_spin_rebuild = args[5] == '1';
    if (args && !strncmp(args, "spin", 4) && (!args[4] || ((args[4] == '0' || args[4] == '1') && !args[5]) ||
                                              ((args[4] == 'f' || args[4] == 'u' || args[4] == 'd' || args[4] == 'w' || args[4] == 'h' || args[4] == 'r') &&
                                               (args[5] == '0' || args[5] == '1') && !args[6]))) {
        /* spinning parts (spin_fit): the last pair's drawing calls with a fitted motion, largest first */
        if (args[4] == '0' || args[4] == '1') s_spin_on = args[4] == '1';
        if (args[4] == 'h') s_spin_hold = args[5] == '1';
        int o = snprintf(reply, (size_t)cap, "{\"on\":%d,\"far\":%d,\"under_skip\":%d,\"fits\":%llu,\"spun\":%llu,\"verts\":%llu,\"clipped\":%llu,\"drop\":%d,\"dropped\":%llu,\"word\":%d,\"words\":%llu,\"under\":%llu,\"hold\":%d,\"near\":%llu,\"path\":\"%llu %llu %llu %llu\",\"groups\":%u,"
                         "\"rebuild\":%d,\"rebuilt\":%llu,\"fallback\":%llu,\"turn_deg\":[%.2f,%.2f],\"g\":[",
                         s_spin_on, s_spin_far, s_spin_under, (unsigned long long)s_spins.fits, (unsigned long long)s_spins.spun,
                         (unsigned long long)s_spins.verts, (unsigned long long)s_spins.clipped, s_spin_drop, (unsigned long long)s_spins.dropped, s_spin_word, (unsigned long long)s_spins.words, (unsigned long long)s_spins.under, s_spin_hold, (unsigned long long)s_spins.near, (unsigned long long)s_spins.path[0],
                         (unsigned long long)s_spins.path[1], (unsigned long long)s_spins.path[2],
                         (unsigned long long)s_spins.path[3], s_nspin, s_spin_rebuild,
                         (unsigned long long)s_spins.rebuilt, (unsigned long long)s_spins.fallback,
                         s_spins.turn[0], s_spins.turn[1]);
        uint8_t done[SPIN_CAP] = {0};
        for (int c = 0; c < 12 && o < cap - 120; c++) {
            int best = -1;
            for (uint32_t h = 0; h < SPIN_CAP; h++)
                if (s_spin[h].grp && !done[h] && s_spin[h].n >= SPIN_MIN_VERTS && (best < 0 || s_spin[h].th > s_spin[best].th))
                    best = (int)h;
            if (best < 0) break;
            done[best] = 1;
            const Spin* g = &s_spin[best];
            o += snprintf(reply + o, (size_t)(cap - o), "%s\"%08X f%.0f,%.0f n%u/%u th%.1f e%.2f/%.2f r%.0f ok%d%s\"", c ? "," : "",
                          g->grp, g->fx, g->fy, g->n, g->nv, g->th * 57.29578, g->err, g->emax,
                          g->spread, g->ok, g->near ? " near" : "");
        }
        return o + snprintf(reply + o, (size_t)(cap - o), "]}");
    }
    if (args && !strcmp(args, "ov")) /* box copies of the scene: moved with it, or held where the game drew them */
        return snprintf(reply, (size_t)cap, "{\"moved\":%llu,\"held\":%llu}", (unsigned long long)s_ov.moved,
                        (unsigned long long)s_ov.held);
    if (args && (!strcmp(args, "post") || !strcmp(args, "post0") || !strcmp(args, "post1"))) { /* post_list */
        if (args[4]) s_post_on = args[4] == '1';
        return snprintf(reply, (size_t)cap, "{\"on\":%d,\"lists\":%llu,\"empty\":%llu,\"tris\":%llu,\"late\":%llu,"
                        "\"ended\":%llu,\"full\":%llu,\"busy\":%llu,\"prefilled\":%llu,\"swapped\":%llu,\"at_end\":%llu,"
                        "\"own\":%llu,\"copies\":%llu,\"hud_pairs\":%llu,\"hud_gap\":%llu,\"hud_any\":%llu,"
                        "\"hud_both\":%llu}",
                        s_post_on, (unsigned long long)s_postc.lists, (unsigned long long)s_postc.empty,
                        (unsigned long long)s_postc.tris, (unsigned long long)s_postc.late,
                        (unsigned long long)s_postc.ended, (unsigned long long)s_postc.full,
                        (unsigned long long)s_pv.post_busy, (unsigned long long)s_postc.prefilled,
                        (unsigned long long)s_postc.swapped, (unsigned long long)s_postc.at_end,
                        (unsigned long long)s_postc.own, (unsigned long long)s_postc.copies,
                        (unsigned long long)s_pv.hud_pairs, (unsigned long long)s_pv.hud_gap,
                        (unsigned long long)s_pv.hud_any, (unsigned long long)s_pv.hud_both);
    }
    if (args && !strcmp(args, "ev")) { /* the event ring, oldest first: letter, a, b (hex) */
        int o = snprintf(reply, (size_t)cap, "{\"n\":%u,\"ev\":\"", s_nev);
        for (uint32_t i = s_nev > EV_CAP ? s_nev - EV_CAP : 0; i < s_nev && o < cap - 40; i++)
            o += snprintf(reply + o, (size_t)(cap - o), "%c%X,%X ", s_ev[i % EV_CAP].c, s_ev[i % EV_CAP].a,
                          s_ev[i % EV_CAP].b);
        return o + snprintf(reply + o, (size_t)(cap - o), "\"}");
    }
    if (args && !strcmp(args, "pv"))
        return snprintf(reply, (size_t)cap, "{\"calls\":%llu,\"repeated\":%llu,\"late\":%llu,\"rendered\":%llu,\"cut\":%llu,"
                        "\"handoff_cuts\":%llu,"
                        "\"render_failed\":%llu,\"screen2d\":%llu,\"build_us\":%llu,\"gpu_us\":%llu,\"max_us\":%llu,"
                        "\"depth\":%llu,\"overlay\":%llu,\"direct\":[%llu,%llu,%llu]}",
                        (unsigned long long)s_pv.calls, (unsigned long long)s_pv.repeated,
                        (unsigned long long)s_pv.late,
                        (unsigned long long)s_pv.rendered, (unsigned long long)s_pv.cut,
                        (unsigned long long)s_pv.handoff_cuts,
                        (unsigned long long)s_pv.render_failed, (unsigned long long)s_pv.screen2d,
                        (unsigned long long)(s_pv.build_ns / 1000), (unsigned long long)(s_pv.gpu_ns / 1000),
                        (unsigned long long)(s_pv.max_ns / 1000), (unsigned long long)s_pv.depth, (unsigned long long)s_pv.overlay,
                        (unsigned long long)s_direct.calls, (unsigned long long)s_direct.drawn,
                        (unsigned long long)s_direct.skipped);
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
    if (args && args[0] == 'c' && (args[1] == '0' || args[1] == '1') && !args[2]) s_retarget_on = args[1] == '1';
    if (args && !strcmp(args, "copies")) { /* the last frame's VRAM copies, and the triangles retargeted (retarget) */
        int o = snprintf(reply, (size_t)cap, "{\"overwritten\":%llu,\"retargeted\":%llu,\"kept\":%llu,\"copies\":[",
                         (unsigned long long)s_vret.overwritten, (unsigned long long)s_vret.retargeted,
                         (unsigned long long)s_vret.kept);
        for (uint32_t k = 0; k < s_nvcopy_last && o < cap - 96; k++) {
            const VCopy* c = &s_vcopy_last[k];
            o += snprintf(reply + o, (size_t)(cap - o), "%s\"l%u p%u tri%u %d,%d>%d,%d %dx%d\"", k ? "," : "", c->list,
                          c->pkt, c->at, c->sx, c->sy, c->dx, c->dy, c->w, c->h);
        }
        return o + snprintf(reply + o, (size_t)(cap - o), "]}");
    }
    if (args && !strncmp(args, "odump ", 6)) { /* debug: "odump PATH N" -- every output corner of the next N in-betweens */
        int cnt = 1;
        const char* sp = strrchr(args + 6, ' ');
        size_t len = strlen(args + 6);
        if (sp && (cnt = atoi(sp + 1)) > 0) len = (size_t)(sp - (args + 6));
        else cnt = 1;
        if (len >= sizeof s_odump_path) len = sizeof s_odump_path - 1;
        memcpy(s_odump_path, args + 6, len);
        s_odump_path[len] = 0;
        s_odump_n = 0;
        s_odump_left = cnt;
        return snprintf(reply, (size_t)cap, "{\"odump\":%d}", cnt);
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
        (unsigned long long)s_clip.out, (unsigned long long)s_scr_near, (unsigned long long)s_der.tried, (unsigned long long)s_der.rebuilt, (unsigned long long)s_reps.fits, (unsigned long long)s_reps.ok, s_repv[0].n, (double)s_repv[0].median, (unsigned long long)s_subs.calls, (unsigned long long)s_subs.ctx,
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

static void read_fades(void) {
    s_fades = psx_mod_option_is("fades", "smooth")     ? FADES_SMOOTH
            : psx_mod_option_is("fades", "original") ? FADES_ORIGINAL
                                                      : FADES_AUTO;
    const char* e = getenv("SF3_SMOOTH_FADES"); /* 1 / 0 overrides the launcher for a test run */
    if (e && *e) s_fades = *e == '0' ? FADES_ORIGINAL : FADES_SMOOTH;
}
static int option_changed(const char* option_id, const char* value) {
    (void)value;
    if (!option_id || strcmp(option_id, "fades")) return 0; /* the frame rate takes effect at the next start */
    read_fades();
    return 1;
}

static void activate(void) {
    read_fades();
    s_on = psx_mod_option_is("frame_rate", "smooth");
    const char* e = getenv("SF3_60FPS");
    if (e && *e) s_on = *e == '1';
    const char* cb = getenv("SF3_CLIP_BOX");
    if (cb && *cb) s_clip_box = *cb != '0';
    const char* we = getenv("SF3_WELD"); /* A/B: SF3_WELD=0 leaves each copy of a corner where its path put it */
    if (we && *we) s_weld_on = *we != '0';
    const char* rs = getenv("SF3_RESHOW"); /* A/B: SF3_RESHOW=0 falls back to the game's older frame */
    if (rs && *rs) s_reshow_on = *rs != '0';
    const char* fr = getenv("SF3_FIELD_FAR"); /* A/B: SF3_FIELD_FAR=0 moves off-screen corners by the edge cell */
    if (fr && *fr) s_far_on = *fr != '0';
    const char* cl = getenv("SF3_COLOR_LERP"); /* A/B: SF3_COLOR_LERP=0 keeps the newer frame's colours in between */
    if (cl && *cl) s_color_on = *cl != '0';
    const char* pl = getenv("SF3_POST_LISTS"); /* A/B: SF3_POST_LISTS=0 leaves after-seal lists where they arrive */
    if (pl && *pl) s_post_on = *pl != '0';
    if (!on()) return;
    if (!s_rec) {
        s_rec = (Rec*)calloc(SLOTS, sizeof(Rec));
        s_out_tri = (PsxPresentationTriangle*)calloc(MAX_TRIS, sizeof *s_out_tri);
        s_out_mat = (PsxPresentationMaterial*)calloc(MAX_TRIS, sizeof *s_out_mat);
        s_out_fix = (uint8_t*)calloc(MAX_TRIS, 1);
        s_out_np = (float(*)[3][2])calloc(MAX_TRIS, sizeof *s_out_np);
        s_out_how = (char(*)[3])calloc(MAX_TRIS, sizeof *s_out_how);
        s_out_path = (char*)calloc(MAX_TRIS, 1);
        s_out_list = (uint8_t*)calloc(MAX_TRIS, 1);
        s_weld_key = (uint32_t*)calloc(WELD_SIZE, sizeof *s_weld_key);
        if (!s_rec || !s_out_tri || !s_out_mat || !s_out_fix || !s_out_np || !s_out_how || !s_out_path || !s_out_list ||
            !s_weld_key) {
            fprintf(stdout, "sf3: smooth motion: out of memory\n");
            s_on = 0;
            return;
        }
    }
    pgxp_set_projection_tracking(1);
    psx_presentation_gpu_set_provider(provider, NULL);
    fprintf(stdout, "sf3: smooth motion on: 60 fps in-between frames (OpenGL)\n");
    fflush(stdout);
}

#define ID "sf3.scene"
PSX_MOD_CONSTRUCTOR(sf3_register_scene) {
    (void)psx_game_register_pgxp_instruction(0x8001D640u, 0x0C00781Fu, background_call_begin, background_mark_enabled);
    (void)psx_game_register_pgxp_instruction(0x8001D648u, 0x8FB900E0u, background_call_end, background_mark_enabled);
    (void)psx_game_register_pgxp_instruction(0x8001EEF0u, 0xAD130000u, mark_background_packet, background_mark_enabled);
    (void)psx_game_register_pgxp_instruction(0x8001F0D4u, 0xAD130000u, mark_background_packet, background_mark_enabled);
    (void)psx_game_register_pgxp_instruction(0x8001F120u, 0xAD130000u, mark_background_packet, background_mark_enabled);
    (void)psx_mod_register_command("sf3_scene", command);
    (void)psx_mod_register_activation_plugin(ID, activate);
    (void)psx_mod_register_option_changed_plugin(ID, option_changed);
    {
        static const uint32_t gs_sort_sprite[1] = {0x27BDFF50u}; /* addiu sp,sp,-176 */
        (void)psx_mod_register_function_override(ID ":sprites", 0x800F70D0u, sprite_sort, gs_sort_sprite, 1,
                                                  FO_CREDIT_SELF);
    }
    (void)psx_mod_register_instruction_plugin(ID, 0x800142F4u, 0x27BDFF48u, frame_end);
    (void)psx_mod_register_instruction_plugin(ID, 0x800F5AF8u, 0x3C030400u, ot_dma);      /* lui v1,0x400 */
    (void)psx_mod_register_instruction_plugin(ID, 0x800F5AB8u, 0x24A6FFFFu, direct_gp0);  /* addiu a2,a1,-1 */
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
