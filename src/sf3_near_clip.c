/* Syphon Filter 3: draw world walls that pass behind the camera.
 *
 * The world renderer (FUN_8001E07C) transforms each cell's vertices once and
 * keeps them as packed 11-bit SX/SY words (pointers t0/t1/t2, quad 4th at
 * 4*([v1+0x3B8]&0xff) when [v1+0x3B0] < 0); the world positions sit in a
 * parallel array at s2 + (ptr - v1). A vertex behind the camera can saturate
 * SX/SY. It can also keep both in range and pack a zero SZ.
 *   - 8001EDA4 (bnez t7): a polygon whose vertices are all off screen on the
 *     same side is dropped. A wall running past the camera has one vertex
 *     behind it that lands on the same side, so the wall vanishes and the
 *     building behind shows through (Kabul alley "stripes").
 *   - Polygons that are kept reach the GPU with clamped coordinates.
 * This mod keeps those polygons (t7 = 0) and attaches the real homogeneous
 * projection of each vertex (computed from the live GTE matrix) to the
 * packet's SXY words, so the runtime near clip (psx_mod_set_near_clip) clips
 * them against the camera plane instead of drawing the clamped shape.
 * Packets: tri link 8001EEF0, quad links 8001F0D4 / 8001F120 (sw s3,(t0)),
 * SXY words at s3+8, +0x14, +0x20 and +0x2C. Render-only. */
#include "cpu_state.h"
#include "mod_plugins.h"
#include "pgxp.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ID "sf3.near-clip"
static int enabled;
static uint32_t kept, attached, attached_obj, checked, mismatched;

typedef struct {
    double x, y, z; /* homogeneous screen (x*z, y*z) and view depth */
} Proj;
static Proj pend[4];
static unsigned pend_n;
static int pend_near;
static double kx = 1; /* horizontal scale vs H (widescreen squash), calibrated */

static int16_t lo16(uint32_t w) { return (int16_t)(w & 0xFFFFu); }
static int16_t hi16(uint32_t w) { return (int16_t)(w >> 16); }
static int32_t sx11(uint32_t w) { return (int32_t)(w << 21) >> 21; }
static int32_t sy11(uint32_t w) { return (int32_t)(w << 10) >> 21; }
static int saturated(uint32_t w) {
    int32_t x = sx11(w), y = sy11(w);
    return x <= -1023 || x >= 1023 || y <= -1023 || y >= 1023;
}

/* View-space transform exactly as RTPS: MAC = (TR<<12 + R*V) >> 12. */
static Proj project_v(const struct CPUState* cpu, int32_t x, int32_t y, int32_t z) {
    const uint32_t* c = cpu->gte_ctrl;
    const int64_t r11 = lo16(c[0]), r12 = hi16(c[0]), r13 = lo16(c[1]), r21 = hi16(c[1]), r22 = lo16(c[2]),
                  r23 = hi16(c[2]), r31 = lo16(c[3]), r32 = hi16(c[3]), r33 = lo16(c[4]);
    const double vx = (double)((((int64_t)(int32_t)c[5] << 12) + r11 * x + r12 * y + r13 * z) >> 12);
    const double vy = (double)((((int64_t)(int32_t)c[6] << 12) + r21 * x + r22 * y + r23 * z) >> 12);
    const double vz = (double)((((int64_t)(int32_t)c[7] << 12) + r31 * x + r32 * y + r33 * z) >> 12);
    const double ofx = (int32_t)c[24] / 65536.0, ofy = (int32_t)c[25] / 65536.0, h = (uint16_t)c[26];
    return (Proj){ofx * vz + h * kx * vx, ofy * vz + h * vy, vz};
}
static Proj project(const struct CPUState* cpu, uint32_t vaddr) {
    return project_v(cpu, (int16_t)psx_mod_read_half(vaddr), (int16_t)psx_mod_read_half(vaddr + 2),
                     (int16_t)psx_mod_read_half(vaddr + 4));
}

static uint32_t poly_v1, poly_s2, poly_ptr[4], poly_n, queued_attached;
void sf3_scene_sub_source(uint32_t packet, unsigned n);
static int pend_requires_projection;
static void polygon(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    pend_n = 0;
    pend_requires_projection = 0;
    poly_n = 0;
    if (!enabled)
        return;
    const uint32_t v1 = cpu->gpr[3], s2 = cpu->gpr[18];
    uint32_t ptr[4] = {cpu->gpr[8], cpu->gpr[9], cpu->gpr[10], 0};
    unsigned n = 3;
    if ((int32_t)psx_mod_read_word(v1 + 0x3b0) < 0) {
        ptr[3] = v1 + (psx_mod_read_word(v1 + 0x3b8) & 0xff) * 4;
        n = 4;
    }
    poly_v1 = v1;
    poly_s2 = s2;
    memcpy(poly_ptr, ptr, sizeof ptr);
    poly_n = n;
    pend_near = 0;
    unsigned zero_depth = 0;
    for (unsigned i = 0; i < n; i++) {
        const uint32_t word = psx_mod_read_word(ptr[i]);
        pend_near |= saturated(word);
        zero_depth |= (unsigned)(word >> 22 == 0) << i;
    }
    if (!pend_near && (!zero_depth || !pgxp_projection_tracking() ||
                       psx_mod_widescreen_view_x_margin() <= 0))
        return;
    const double h = (uint16_t)cpu->gte_ctrl[26];
    /* The GTE's divide overflows when H >= 2 * SZ (RTPS/RTPT, FLAG bit 17): a vertex at exactly z = H/2 is clamped
     * like one behind it. With '<' that vertex was "only far past the screen edge", so the polygon was split from the
     * clamped midpoints, and the pieces did not meet: a black wedge under the ledge left of the Tokyo hotel corridor
     * painting for one game frame, its near corner at z = H/2 exactly. */
    const int has_saturation = pend_near;
    for (unsigned i = 0; i < n; i++) {
        pend[i] = project(cpu, s2 + (ptr[i] - v1));
        if (has_saturation ? pend[i].z <= h / 2 :
            (zero_depth & (1u << i)) && pend[i].z < 0)
            pend_near = 2;
    }
    /* A positive depth below eight also packs to zero. Only recover a new
     * unsaturated polygon when the signed view transform proves a rear corner. */
    if (pend_near)
        pend_n = n;
    pend_requires_projection = !has_saturation && pend_near == 2;
}

/* 8001EDA4 bnez t7: same-side off-screen cull. Keep polygons with a vertex
 * behind the camera; the runtime clips them. */
static void same_side(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (enabled && cpu->gpr[15] && pend_n && pend_near == 2) {
        cpu->gpr[15] = 0;
        kept++;
    }
}

/* A near polygon is drawn from the records attached here, its neighbour on the same wall from the positions the GTE
 * shadowed. project() rounds the view coordinates and takes the widescreen factor from kx, an estimate, so a shared
 * corner landed a fraction of a pixel apart and the wall opened along the edge: a dotted black line in the game's own
 * frames, not in the Smooth Motion ones, flickering as the player ran along the wall (Tokyo hotel corridor). A corner
 * in front of the camera that is not clamped takes the GTE's position, the one the GPU draws the neighbour with. */
static int share_on = 1; /* g0: project()'s own position */
static uint32_t shared_corners;
static void share_corner(Proj* p, uint32_t addr, uint32_t w, double h) {
    const int32_t x = (int32_t)(w << 21) >> 21, y = (int32_t)(w << 5) >> 21; /* the packet's fields, as the GPU */
    int32_t x16, y16;
    if (!share_on || !gte_geometry_correction_enabled() || p->z <= h / 2 || x <= -1023 || x >= 1023 || y <= -1023 ||
        y >= 1023 || pgxp_peek_precise_vertex(addr, w, x, y, &x16, &y16) == PGXP_SRC_NATIVE)
        return;
    p->x = x16 / 65536.0 * p->z;
    p->y = y16 / 65536.0 * p->z;
    shared_corners++;
}
static void link(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (!enabled || !pend_n)
        return;
    const uint32_t s3 = cpu->gpr[19];
    static const uint32_t off[4] = {8, 0x14, 0x20, 0x2C};
    const double h = (uint16_t)cpu->gte_ctrl[26], ofx = (int32_t)cpu->gte_ctrl[24] / 65536.0;
    for (unsigned i = 0; i < pend_n; i++) {
        const uint32_t w = psx_mod_read_word(s3 + off[i]);
        const Proj* p = &pend[i];
        if (!saturated(w) && p->z >= h) { /* visible vertex: check and calibrate */
            const double sx = p->x / p->z, game = lo16(w);
            checked++;
            if (fabs(sx - game) > 2)
                mismatched++;
            const double vxh = (p->x - ofx * p->z) / kx; /* h * vx */
            if (fabs(vxh) > p->z * 64)
                kx += 0.02 * (((game - ofx) * p->z / vxh) - kx);
        }
    }
    for (unsigned i = 0; i < pend_n; i++) {
        const uint32_t w = psx_mod_read_word(s3 + off[i]);
        share_corner(&pend[i], s3 + off[i], w, h);
        attached += (uint32_t)psx_mod_pgxp_attach_projection(s3 + off[i], w, (float)pend[i].x, (float)pend[i].y,
                                                             (float)pend[i].z, (float)(h / 2));
    }
    if (pend_requires_projection)
        psx_mod_pgxp_require_projection(s3 + 4, psx_mod_read_word(s3 + 4));
    pend_n = 0;
}

/* 8001F318 jal 8001FB90: the size test of a big near polygon. One that passes it is not linked here but
 * subdivided later (0x800141DC -> FUN_8001FD38, source packet s3-52 for a quad, s3-40 for a triangle, as
 * 8001F354 computes it), so link() never gave it records, saturated or not; without them its sub-quads get none
 * either, and those the GPU's size limit rejects leave a hole beside the camera. Attach them to the packet now. */
static void size_test(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (!enabled || !poly_n)
        return;
    static const uint32_t off[4] = {8, 0x14, 0x20, 0x2C};
    const uint32_t pkt = cpu->gpr[19] - (poly_n == 4 ? 52u : 40u);
    sf3_scene_sub_source(pkt, poly_n);
    const double h = (uint16_t)cpu->gte_ctrl[26];
    for (unsigned i = 0; i < poly_n; i++) {
        Proj p = pend_n ? pend[i] : project(cpu, poly_s2 + (poly_ptr[i] - poly_v1));
        share_corner(&p, pkt + off[i], psx_mod_read_word(pkt + off[i]), h);
        queued_attached += (uint32_t)psx_mod_pgxp_attach_projection(pkt + off[i], psx_mod_read_word(pkt + off[i]),
                                                                    (float)p.x, (float)p.y, (float)p.z,
                                                                    (float)(h / 2));
    }
    pend_n = 0;
}

/* A polygon with a saturated vertex (behind the camera, or in front of it but far past the screen edge): the game's
 * own projection of that vertex is clamped, so every screen-space test on the polygon reads the wrong shape. At 4:3
 * the near pieces of a wall running past the camera stay off screen; the 16:9 margin shows them, and these tests
 * dropped them (Tokyo corridor, backing into the wall: a black strip at the right edge; Tokyo hotel, walking along
 * the painting: dark slabs flickering on the wall and baseboard beside it). The homogeneous projections give the
 * true answers: det(x, y, z) is z0 z1 z2 * NCLIP's MAC0 while every vertex is in front, and has the sign of the 3D
 * winding otherwise. */
static uint32_t refaced, halved, unsplit;
static double det3(const Proj* a, const Proj* b, const Proj* c) {
    return a->x * (b->y * c->z - b->z * c->y) - a->y * (b->x * c->z - b->z * c->x) + a->z * (b->x * c->y - b->y * c->x);
}
/* Precise culling (sf3_character_geometry.c) gives NCLIP the sign of the exact positions, both ways: it keeps the thin
 * faces whose whole-pixel corners look edge-on, which characters need, and it drops the faces that the whole-pixel
 * test keeps although their exact corners turn just past edge-on. The world renderer drops a quad whole when its first
 * triangle does that, and the level has nothing behind it: a black slit between ceiling and wall opened and closed as
 * the player ran (JUNGLE2, Lian's tunnels). So the world keeps a face that either test keeps. */
static int keep_native = 1; /* k0: the exact sign alone */
static uint32_t kept_native;
static int32_t native_nclip(uint32_t a, uint32_t b, uint32_t c) { /* NCLIP on SXY words, as the GTE */
    return lo16(a) * (hi16(b) - hi16(c)) + lo16(b) * (hi16(c) - hi16(a)) + lo16(c) * (hi16(a) - hi16(b));
}
static void keep_face(struct CPUState* cpu, unsigned reg, uint32_t a, uint32_t b, uint32_t c) {
    if ((int32_t)cpu->gpr[reg] >= 0)
        return;
    const int32_t n = native_nclip(a, b, c);
    if (n >= 0)
        cpu->gpr[reg] = (uint32_t)n, kept_native++;
}
/* The test at 8001EDCC also reads the first triangle of a quad alone. A quad is rarely flat: seen almost edge-on, its
 * second triangle (v2, v1, v3) can face the camera while the first faces away, and the whole quad went (the same slit
 * a few steps further). The vertex cache holds every corner projected here (t0, t1, t2, t9), so that triangle is
 * tested too, and the quad goes on when it faces the camera; the test of the halves below then drops the first.
 * Classic mode (no geometry correction) keeps the game's test. */
static int keep_bent = 1; /* b0: the first triangle decides for the quad, as the game does */
static uint32_t kept_bent;
static int bent_on(void) { return keep_bent && gte_geometry_correction_enabled(); }
static uint32_t cache_sxy(uint32_t vaddr) { /* vertex cache word (x 0-10, y 11-21) as an SXY word (8001EC70) */
    const uint32_t w = psx_mod_read_word(vaddr);
    return (uint32_t)((int32_t)(w << 10) >> 21) << 16 | ((uint32_t)((int32_t)(w << 21) >> 21) & 0xFFFFu);
}
/* 8001EDC8: t7 is NCLIP's MAC0 (mfc2 at 8001EDC0); bltz t7 at 8001EDCC sends a back-facing polygon down the other
 * path (8001F82C), past the tests below, so a front face whose clamped vertex flipped the winding never got them. */
static void facing(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (!enabled || pend_n < 3 || !pend_near) {
        if (keep_native && pgxp_culling())
            keep_face(cpu, 15, cpu->gte_data[12], cpu->gte_data[13], cpu->gte_data[14]);
        if (bent_on() && (int32_t)cpu->gpr[15] < 0 && (int32_t)cpu->gpr[24] < 0) { /* t8 bit 31: a quad */
            const int32_t n = native_nclip(cpu->gte_data[14], cpu->gte_data[13], cache_sxy(cpu->gpr[25]));
            if (n > 0)
                cpu->gpr[15] = (uint32_t)n, kept_bent++;
        }
        return;
    }
    double d = det3(&pend[0], &pend[1], &pend[2]);
    if (bent_on() && d < 0 && pend_n == 4 && det3(&pend[2], &pend[1], &pend[3]) > 0)
        d = 1, kept_bent++;
    const int32_t mac0 = (int32_t)cpu->gpr[15];
    if (d > 0 && mac0 < 0)
        cpu->gpr[15] = 1, refaced++;
    else if (d < 0 && mac0 >= 0)
        cpu->gpr[15] = (uint32_t)-1, refaced++;
}
/* 8001F288, a linked quad's halves: a3 is NCLIP's MAC0 for (v0, v1, v2) (8001F278), t0 its MAC0 for (v2, v1, v3)
 * (8001F280..F284). One half facing away drops a vertex (8001F29C, 8001F2D4); both empty the packet (8001EF1C).
 * The GTE's FIFO holds v2, v1, v3 here, and t2 the word of v0 (8001F264). */
static void halves(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (!enabled || poly_n != 4 || !pend_near) {
        if (keep_native && pgxp_culling()) {
            keep_face(cpu, 7, cpu->gpr[10], cpu->gte_data[13], cpu->gte_data[12]);
            keep_face(cpu, 8, cpu->gte_data[12], cpu->gte_data[13], cpu->gte_data[14]);
        }
        return;
    }
    Proj p[4];
    for (unsigned i = 0; i < 4; i++)
        p[i] = project(cpu, poly_s2 + (poly_ptr[i] - poly_v1));
    const double d0 = det3(&p[0], &p[1], &p[2]), d1 = det3(&p[2], &p[1], &p[3]);
    if (d0 != 0)
        cpu->gpr[7] = d0 > 0 ? 1u : (uint32_t)-1;
    if (d1 != 0)
        cpu->gpr[8] = d1 > 0 ? 1u : (uint32_t)-1;
    halved++;
}
/* 8001F320 / 8001F348 (beq v0,zero): v0 = 0 keeps the linked packet (8001EF08); otherwise the size tests
 * (8001FB90, 8001F9BC) queue it for subdivision (8001F354), which empties it and builds the pieces from the clamped
 * midpoints, far from the wall, and the GPU's near clip has nothing true to clip. Keep a polygon with a vertex behind
 * the camera whole: the GPU draws it from the records link() attached and clips it at the camera plane. One that is
 * only far past the screen edge is still split: whole, the long painting in the Tokyo hotel corridor flashed dark. */
static int whole_all = 1; /* w0: split polygons with no vertex behind the camera, as the game does */
/* c0: split a polygon with a vertex clamped far past the screen edge (pend_near 1), as the game does. Split, its
 * pieces come from the clamped corner and do not meet (SF1 SUBWAY: slabs of the wall beside the camera). */
static int whole_clamped = 1;
static uint32_t unsplit_all, unsplit_clamped;
static void no_split(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (!enabled || !poly_n || !cpu->gpr[2])
        return;
    if (pend_near == 2)
        cpu->gpr[2] = 0, unsplit++;
    /* Every other polygon the size test passes is kept whole too when the GPU corrects texture perspective: the
     * pieces' screen-midpoint corners bent and broke near walls and floors at every piece edge, and the bends moved
     * with the camera (Tokyo hotel corridor; ported from SF1 37aed5d, where whole polygons fixed the same bends).
     * The cutters (dispatcher FUN_8001FD38: quad 0x8001FECC, triangle 0x80021588) run no GTE command: their only cop2
     * use is MAC1/MAC2 as scratch and SXY loads for the recursive size test, so a whole polygon loses no shading.
     * size_test attached a record to every corner, so one past the GPU's size limit is drawn from its projection.
     * whole_clamped keeps a polygon with a clamped vertex whole too: the Tokyo corridor painting once flashed dark
     * that way, before the z = H/2 and widescreen-margin fixes above; check it there. */
    else if (whole_all && (pend_near != 1 || whole_clamped) && gte_geometry_correction_enabled())
        cpu->gpr[2] = 0, unsplit_all++, unsplit_clamped += (uint32_t)(pend_near == 1);
}

/* Second renderer (8001xxxx object/section path): RTPT at 80018EA4, SXY0-2
 * stored to s3+8, +0x14, +0x20 by 80018FDC..80018FE4; V0-V2 are still in the
 * GTE data registers 0-5 at 80018FE8. */
static void object_tri(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    if (!enabled)
        return;
    const uint32_t s3 = cpu->gpr[19];
    static const uint32_t off[3] = {8, 0x14, 0x20};
    uint32_t w[3];
    int sat = 0;
    for (unsigned i = 0; i < 3; i++)
        sat |= saturated(w[i] = psx_mod_read_word(s3 + off[i]));
    if (!sat)
        return;
    const uint32_t* d = cpu->gte_data;
    const double h = (uint16_t)cpu->gte_ctrl[26];
    for (unsigned i = 0; i < 3; i++) {
        const Proj p = project_v(cpu, lo16(d[2 * i]), hi16(d[2 * i]), lo16(d[2 * i + 1]));
        attached_obj += (uint32_t)psx_mod_pgxp_attach_projection(s3 + off[i], w[i], (float)p.x, (float)p.y,
                                                                 (float)p.z, (float)(h / 2));
    }
}
/* Subdivision (FUN_8001FECC, recursive): splits a near textured polygon
 * (source packet a0) into sub-quads (also FUN_80021588); corners are the source corners, edge
 * midpoints and the centre, built from the clamped SX/SY so they carry no
 * projection. At each sub-quad link (80020B3C / 80020BE8 / 80020C94 /
 * 80020D48 / 800219A4 / 80021A50, sw s3,(a1)) place every new corner on the
 * source's 3x3 lattice by its texture coordinates (the game halves those the
 * same way) and attach the bilinear mix of the source records: homogeneous
 * coordinates are linear in 3D. Every sub-quad gets records, saturated or
 * not: a big one is subdivided again with itself as the source, and one the
 * GPU's size limit would reject is drawn from its projection (gpu.c), which
 * needs a record on every corner, or a hole opens beside the camera.
 *
 * The game draws a new corner at the screen midpoint of its parents with the
 * midpoint of their texture coordinates, but that texel lies at the projection
 * of the 3D midpoint: each piece maps the texture affinely to another place, so
 * a straight line in a texture kinks at every piece border, and the kinks move
 * as the pieces do (Tokyo hotel corridor: the long painting on the wall wobbled
 * as Gabe walked past, at 20 fps and in between, perspective texturing or not).
 * With geometry correction on, every new corner in front of the camera is also
 * placed there (psx_mod_pgxp_place_vertex): the drawn source corners mixed with
 * the weights times their depths, so an edge midpoint stays on the drawn edge,
 * at the record's depth. The pieces then tile the source as one plane and the
 * GPU textures them perspective-correct. sf3_scene.c draws them the same way. */
static uint32_t sub_attached, sub_skipped, sub_nosrc, sub_unrec, sub_placed, sub_far;
static int place_on = 1; /* debug: mod_cmd sf3_near p0 / p1 */
static int partial_on = 1; /* debug: mod_cmd sf3_near r0 / r1 (records from a partly recorded source) */
static int place_max = 8; /* packet px; debug: mod_cmd sf3_near m<px> */
/* The last sub-quad link handled, and which of its corners were placed: sf3_scene.c's hook at the same store asks,
 * whichever of the two runs first. */
static struct { uint32_t s3, a0, w[4]; uint8_t placed[4]; int valid; } s_last;
static int32_t gpu_x11(uint32_t w) { return (int32_t)(w << 21) >> 21; }
static int32_t gpu_y11(uint32_t w) { return (int32_t)(w << 5) >> 21; }
static int gpu_saturated(uint32_t w) { /* a packet word (y at bit 16) */
    const int32_t x = gpu_x11(w), y = gpu_y11(w);
    return x == -1024 || x == 1023 || y == -1024 || y == 1023;
}
static void sub_quad(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    static const uint32_t xy[4] = {8, 0x14, 0x20, 0x2C}, uv[4] = {0xC, 0x18, 0x24, 0x30};
    const uint32_t a0 = cpu->gpr[4], s3 = cpu->gpr[19];
    uint32_t words[4];
    for (unsigned i = 0; i < 4; i++)
        words[i] = psx_mod_read_word(s3 + xy[i]);
    if (s_last.valid && s_last.s3 == s3 && s_last.a0 == a0 && !memcmp(s_last.w, words, sizeof words))
        return; /* already handled at this store */
    s_last.valid = 1, s_last.s3 = s3, s_last.a0 = a0;
    memcpy(s_last.w, words, sizeof words);
    memset(s_last.placed, 0, sizeof s_last.placed);
    if (!enabled)
        return;
    const int quad = (psx_mod_read_word(a0 + 4) >> 24 & 8) != 0;
    /* A polygon subdivided straight from the world renderer (call at 8001F318)
     * never passed a packet link: give it the records computed for it at
     * 8001ED80, if its visible corners match them. */
    /* A source corner without a record (one this hook could not place on its own source's lattice) gives none to
     * the new corners built from it; those built from the others still get theirs. Returning for the whole
     * piece instead left even its copies of the recorded corners at the game's whole-pixel words, while the
     * pieces beside it drew the same corners placed or at their precise positions: their shared edges parted by
     * a fraction of a pixel along their whole length, a dark crack along a near helicopter's rotor blade
     * (Colombia landing zone, analysis/heli/cards2), at 20 fps and in between. */
    PGXPProjection src[4];
    double su[4], sv[4], dx[4], dy[4];
    int drawn[4]; /* where the GPU draws the source corner, in front of the camera */
    int has[4], nhas = 0; /* the source corner has a record */
    float nz = 0;
    const int place = place_on && gte_geometry_correction_enabled();
    for (unsigned i = 0; i < 4; i++) {
        const unsigned k = (i == 3 && !quad) ? 0 : i; /* a triangle has no 4th corner (weight 0) */
        const uint32_t w = psx_mod_read_word(a0 + xy[k]);
        has[i] = pgxp_load_projection(a0 + xy[k], w, &src[i]);
        if (!has[i])
            memset(&src[i], 0, sizeof src[i]);
        else if (!nhas++)
            nz = src[i].near_z;
        const uint16_t t = psx_mod_read_half(a0 + uv[k]);
        su[i] = t & 0xff, sv[i] = t >> 8;
        int32_t x16 = gpu_x11(w) * 65536, y16 = gpu_y11(w) * 65536;
        drawn[i] = place && has[i] && !gpu_saturated(w) && src[i].z >= src[i].near_z;
        if (drawn[i])
            (void)pgxp_peek_precise_vertex(a0 + xy[k], w, gpu_x11(w), gpu_y11(w), &x16, &y16);
        dx[i] = x16, dy[i] = y16;
    }
    if (nhas < (quad ? 4 : 3)) {
        sub_nosrc++;
        if (!partial_on)
            nhas = 0;
    }
    if (!nhas)
        return;
    for (unsigned i = 0; i < 4; i++) {
        const uint16_t t = psx_mod_read_half(s3 + uv[i]);
        const double u = t & 0xff, v = t >> 8;
        /* Candidate positions as weights on the source corners: the 3x3 lattice
         * for a quad; corners, edge midpoints and centre for a triangle. */
        static const double qw[9][4] = {{1, 0, 0, 0},   {.5, .5, 0, 0}, {0, 1, 0, 0},  {.5, 0, .5, 0},     {.25, .25, .25, .25},
                                        {0, .5, 0, .5}, {0, 0, 1, 0},   {0, 0, .5, .5}, {0, 0, 0, 1}};
        static const double tw[8][4] = {{1, 0, 0, 0},   {0, 1, 0, 0},   {0, 0, 1, 0},          {.5, .5, 0, 0},
                                        {0, .5, .5, 0}, {.5, 0, .5, 0}, {1 / 3., 1 / 3., 1 / 3., 0}, {.5, .25, .25, 0}};
        const double(*cw)[4] = quad ? qw : tw;
        const int nc = quad ? 9 : 8;
        double best = 1e9, second = 1e9;
        int bi = 0;
        for (int c = 0; c < nc; c++) {
            const double eu = cw[c][0] * su[0] + cw[c][1] * su[1] + cw[c][2] * su[2] + cw[c][3] * su[3];
            const double ev = cw[c][0] * sv[0] + cw[c][1] * sv[1] + cw[c][2] * sv[2] + cw[c][3] * sv[3];
            const double d = fabs(eu - u) + fabs(ev - v);
            if (d < best)
                second = best, best = d, bi = c;
            else if (d < second)
                second = d;
        }
        if (best > 2 || second < best + 1) { /* degenerate texture mapping: cannot place it */
            sub_skipped++;
            continue;
        }
        const double* w = cw[bi];
        int recorded = 1;
        for (unsigned j = 0; j < 4; j++)
            recorded &= w[j] <= 0 || has[j];
        if (!recorded) { /* built from a corner without a record */
            sub_unrec++;
            continue;
        }
        double x = 0, y = 0, z = 0, px = 0, py = 0, wz = 0;
        int front = 1;
        for (unsigned j = 0; j < 4; j++) {
            x += w[j] * src[j].x, y += w[j] * src[j].y, z += w[j] * src[j].z;
            if (w[j] > 0) {
                front &= drawn[j];
                px += w[j] * src[j].z * dx[j], py += w[j] * src[j].z * dy[j], wz += w[j] * src[j].z;
            }
        }
        const uint32_t word = words[i];
        /* A source corner too: its copy here is a new word, and a placed source's position belongs to the source
         * word alone (pgxp.cpp pv_copy), so the copy is placed where the source is drawn.
         * Only near the game's own corner: next to the camera, where a parent is nearly in the camera plane, the two
         * part by hundreds of pixels, and the game keeps or drops each piece by its own corners, so moved pieces
         * there no longer meet the ones around them (holes in the wall beside the camera). The wobble is a few
         * pixels: the 3D midpoint moves off the screen midpoint by |B - A| / 2 * |zA - zB| / (zA + zB). */
        if (place && front && wz > 0) {
            const int32_t x16 = (int32_t)lround(px / wz), y16 = (int32_t)lround(py / wz);
            const int32_t lim = place_max * 65536;
            if (labs((long)x16 - (long)gpu_x11(word) * 65536) <= lim && labs((long)y16 - (long)gpu_y11(word) * 65536) <= lim) {
                psx_mod_pgxp_place_vertex(s3 + xy[i], word, x16, y16, (float)z);
                s_last.placed[i] = 1;
                sub_placed++;
            } else
                sub_far++;
        }
        sub_attached += (uint32_t)psx_mod_pgxp_attach_projection(s3 + xy[i], word, (float)x, (float)y, (float)z, nz);
    }
}
/* sf3_scene.c, at the same sub-quad link: was corner i of sub-quad s3 placed at its projection? It is drawn there
 * then, so the in-betweens take the corner's homogeneous mix too. */
int sf3_subdiv_corner_placed(struct CPUState* cpu, int i) {
    sub_quad(cpu, 0);
    return i >= 0 && i < 4 && s_last.placed[i];
}
static int command(const char* args, char* reply, int cap) {
    if (args && (args[0] == '0' || args[0] == '1')) {
        enabled = args[0] == '1';
        psx_mod_set_near_clip(enabled);
    }
    if (args && args[0] == 'p' && (args[1] == '0' || args[1] == '1'))
        place_on = args[1] == '1';
    if (args && args[0] == 'r' && (args[1] == '0' || args[1] == '1'))
        partial_on = args[1] == '1';
    if (args && args[0] == 'm' && args[1] >= '0' && args[1] <= '9')
        place_max = atoi(args + 1);
    if (args && args[0] == 'w' && (args[1] == '0' || args[1] == '1'))
        whole_all = args[1] == '1';
    if (args && args[0] == 'c' && (args[1] == '0' || args[1] == '1'))
        whole_clamped = args[1] == '1';
    if (args && args[0] == 'k' && (args[1] == '0' || args[1] == '1'))
        keep_native = args[1] == '1';
    if (args && args[0] == 'b' && (args[1] == '0' || args[1] == '1'))
        keep_bent = args[1] == '1';
    if (args && args[0] == 'g' && (args[1] == '0' || args[1] == '1'))
        share_on = args[1] == '1';
    return snprintf(reply, (size_t)cap,
                    "{\"keep_native\":%d,\"kept_native\":%u,\"keep_bent\":%d,\"kept_bent\":%u,\"share\":%d,\"shared\":%u,\"unsplit_all\":%u,\"unsplit_clamped\":%u,\"whole_all\":%d,\"whole_clamped\":%d,\"queued\":%u,\"sub\":%u,\"placed\":%u,\"far\":%u,\"max\":%d,\"place\":%d,\"partial\":%d,\"subskip\":%u,\"nosrc\":%u,\"unrec\":%u,\"enabled\":%d,\"kept\":%u,\"refaced\":%u,\"halved\":%u,\"unsplit\":%u,\"attached\":%u,\"obj\":%u,\"checked\":%u,\"mismatched\":%u,\"kx\":%.4f}",
                    keep_native, kept_native, keep_bent, kept_bent, share_on, shared_corners, unsplit_all, unsplit_clamped, whole_all, whole_clamped, queued_attached, sub_attached, sub_placed, sub_far, place_max, place_on, partial_on, sub_skipped, sub_nosrc, sub_unrec, enabled, kept, refaced, halved, unsplit, attached, attached_obj, checked, mismatched, kx);
}
static void activate(void) {
    const char* e = getenv("SF3_NEAR_CLIP");
    enabled = !e || e[0] != '0';
    psx_mod_set_near_clip(enabled);
    const char* w = getenv("SF3_SUBDIV_WHOLE"); /* A/B: 0 = split polygons with no vertex behind the camera */
    whole_all = !w || w[0] != '0';
    const char* wc = getenv("SF3_SUBDIV_WHOLE_CLAMPED"); /* A/B: 0 = split polygons with a clamped vertex */
    whole_clamped = !wc || wc[0] != '0';
    const char* k = getenv("SF3_WALL_KEEP"); /* A/B: 0 = facing rules and shared corners off (k0, b0, g0) */
    keep_native = keep_bent = share_on = !k || k[0] != '0';
    const char* p = getenv("SF3_SUBDIV_PLACE"); /* A/B: 0 = the game's screen-space corners */
    place_on = !p || p[0] != '0';
    const char* r = getenv("SF3_SUBDIV_PARTIAL"); /* A/B: 0 = no records from a partly recorded source */
    partial_on = !r || r[0] != '0';
    const char* m = getenv("SF3_SUBDIV_PLACE_MAX");
    if (m && m[0] >= '0' && m[0] <= '9')
        place_max = atoi(m);
}
PSX_MOD_CONSTRUCTOR(sf3_register_near_clip) {
    (void)psx_mod_register_activation_plugin(ID, activate);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001ED80u, 0x11600003u, polygon);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001EDA4u, 0x15E00061u, same_side);
    static const uint32_t links[3] = {0x8001EEF0u, 0x8001F0D4u, 0x8001F120u};
    for (unsigned i = 0; i < 3; i++)
        (void)psx_mod_register_instruction_plugin(ID, links[i], 0xAD130000u, link);
    (void)psx_mod_register_instruction_plugin(ID, 0x80018FE8u, 0x31E10020u, object_tri);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001F318u, 0x0C007EE4u, size_test);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001EDC8u, 0x00000013u, facing);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001F288u, 0x00000000u, halves);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001F320u, 0x10400003u, no_split);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001F348u, 0x1040FEEFu, no_split);
    (void)psx_mod_register_instruction_plugin(ID, 0x80020B3Cu, 0xACB30000u, sub_quad);
    (void)psx_mod_register_instruction_plugin(ID, 0x80020BE8u, 0xACB30000u, sub_quad);
    (void)psx_mod_register_instruction_plugin(ID, 0x80020C94u, 0xACB30000u, sub_quad);
    (void)psx_mod_register_instruction_plugin(ID, 0x80020D48u, 0xACB30000u, sub_quad);
    /* Sibling subdivision FUN_80021588 (same packet layout, recursive). */
    (void)psx_mod_register_instruction_plugin(ID, 0x800219A4u, 0xACB30000u, sub_quad);
    (void)psx_mod_register_instruction_plugin(ID, 0x80021A50u, 0xACB30000u, sub_quad);
    (void)psx_mod_register_command("sf3_near", command);
}
