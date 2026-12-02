/* Syphon Filter 3: draw world walls that pass behind the camera.
 *
 * The world renderer (FUN_8001E07C) transforms each cell's vertices once and
 * keeps them as packed 11-bit SX/SY words (pointers t0/t1/t2, quad 4th at
 * 4*([v1+0x3B8]&0xff) when [v1+0x3B0] < 0); the world positions sit in a
 * parallel array at s2 + (ptr - v1). A vertex behind the camera saturates its
 * SX/SY, so:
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
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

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

static void polygon(struct CPUState* cpu, uint32_t pc) {
    (void)pc;
    pend_n = 0;
    if (!enabled)
        return;
    const uint32_t v1 = cpu->gpr[3], s2 = cpu->gpr[18];
    uint32_t ptr[4] = {cpu->gpr[8], cpu->gpr[9], cpu->gpr[10], 0};
    unsigned n = 3;
    if ((int32_t)psx_mod_read_word(v1 + 0x3b0) < 0) {
        ptr[3] = v1 + (psx_mod_read_word(v1 + 0x3b8) & 0xff) * 4;
        n = 4;
    }
    pend_near = 0;
    for (unsigned i = 0; i < n; i++)
        pend_near |= saturated(psx_mod_read_word(ptr[i]));
    if (!pend_near)
        return;
    const double h = (uint16_t)cpu->gte_ctrl[26];
    for (unsigned i = 0; i < n; i++) {
        pend[i] = project(cpu, s2 + (ptr[i] - v1));
        if (pend[i].z < h / 2)
            pend_near = 2;
    }
    pend_n = n;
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
        attached += (uint32_t)psx_mod_pgxp_attach_projection(s3 + off[i], w, (float)pend[i].x, (float)pend[i].y,
                                                             (float)pend[i].z, (float)(h / 2));
    }
    pend_n = 0;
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
static int command(const char* args, char* reply, int cap) {
    if (args && (args[0] == '0' || args[0] == '1')) {
        enabled = args[0] == '1';
        psx_mod_set_near_clip(enabled);
    }
    return snprintf(reply, (size_t)cap,
                    "{\"enabled\":%d,\"kept\":%u,\"attached\":%u,\"obj\":%u,\"checked\":%u,\"mismatched\":%u,\"kx\":%.4f}",
                    enabled, kept, attached, attached_obj, checked, mismatched, kx);
}
static void activate(void) {
    const char* e = getenv("SF3_NEAR_CLIP");
    enabled = !e || e[0] != '0';
    psx_mod_set_near_clip(enabled);
}
PSX_MOD_CONSTRUCTOR(sf3_register_near_clip) {
    (void)psx_mod_register_activation_plugin(ID, activate);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001ED80u, 0x11600003u, polygon);
    (void)psx_mod_register_instruction_plugin(ID, 0x8001EDA4u, 0x15E00061u, same_side);
    static const uint32_t links[3] = {0x8001EEF0u, 0x8001F0D4u, 0x8001F120u};
    for (unsigned i = 0; i < 3; i++)
        (void)psx_mod_register_instruction_plugin(ID, links[i], 0xAD130000u, link);
    (void)psx_mod_register_instruction_plugin(ID, 0x80018FE8u, 0x31E10020u, object_tri);
    (void)psx_mod_register_command("sf3_near", command);
}
