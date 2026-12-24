/* Syphon Filter 3: characters drawn with the same sub-pixel geometry correction as the world, without holes.
 *
 * SF3's character renderers (FUN_8001b10c, and its Gouraud twin at 0x8001BC50) transform each rigid body part,
 * then build triangles from the transformed vertices and cull back faces with NCLIP on the integer screen
 * positions. Under geometry correction a thin triangle that is edge-on on the PS1 grid can face the camera at its
 * exact position: the game culls it, its neighbours are drawn at their exact positions, and a ~1 px hole opens
 * (black slivers at cheeks, ears and collars). The fix is precise culling (NCLIP on the exact positions), which
 * this package requests from the runtime at activation; with it characters stay fully corrected ("corrected",
 * the default). Verified on the Tokyo bellhop close-up, 2026-12-03.
 *
 * The other modes act on every vertex the character renderers store into a packet (swc2 SXY0..2), right after
 * each store, in five packet layouts:
 *   0x8001B818/B824/B830 -> s4+0x08/0x14/0x20      0x8001B8D4/B8DC/B8E4 -> s4+0x08/0x10/0x18
 *   0x8001B92C/B930/B934 -> s4+0x08/0x0C/0x10      0x8001BFDC/BFE4/BFEC -> s4+0x08/0x10/0x18
 *   0x8001C090/C094/C098 -> s4+0x08/0x0C/0x10
 * "original" snaps each one back onto the PS1 pixel while keeping its GTE depth (exact PS1 shape, perspective-
 * correct textures); "anchored" and "smooth" are experimental variants (below).
 * The launcher's Mods > Character Geometry > "mode" option picks corrected / original / anchored / smooth; its
 * "weld" option switches the PGXP vertex weld (gpu.h). Both can change on a running game. For test runs
 * SF3_CHAR_GEOMETRY (corrected / original / anchor / smooth) and SF3_CHAR_PGXP=1 (corrected) override the mode,
 * SF3_CHAR_EXPAND the smooth growth, SF3_CHAR_DEPTH=0/1 the character depth test, PSX_PGXP_WELD the weld and
 * PSX_PGXP_CULLING the culling. Inert without geometry correction.
 *
 * The code is shared by SF1, SF2 and SF3: port-common/sf-engine/sf_character_geometry.c. This file holds SF3's
 * values: hook sites, registers, packet offsets and names. */
#include "mod_plugins.h"
#include "sf_character_geometry.h"

/* Character depth test: every character vertex is marked so the runtime's selective depth test sorts character
 * polygons among themselves. The scenery keeps the PS1's painter order and never writes depth, so none of the global
 * depth buffer's artefacts (sky through the plane, bands across alleys) come back.
 * Case (Australia, blue scientist, user save slot 12, 2026-12-06): her pistol hangs a few SZ units IN FRONT of her
 * thigh (pgxp_tri_ring depths rasterized: 87% of the overlapping gun pixels > 2 SZ nearer than the leg, the rest at
 * the grip in her hand). The PS1 sorts each triangle by its average depth into a coarse ordering table, so gun and
 * thigh triangles share buckets and the upper half of the gun is drawn under the trousers, a different amount each
 * frame: the gun sinks into the leg and pops in and out. Classic (no geometry correction) shows the same, so it is
 * the original game's look; with the test on the pistol is drawn whole and steady. */
/* On by default (Mods > Character Geometry). Game frames sort correctly since the runtime's mode 3 writes a
 * batch's depth before its colour (2026-12-05). Smooth Motion's in-between frames (sf3_scene) carry the same marks and
 * depth into the presentation GPU, which applies the same test (PSX_PRESENTATION_DEPTH), so at 60 fps the in-betweens
 * occlude like the game frames around them (before, they kept painter order and the changed pixels flickered at
 * 20 Hz). Night vision's flat-coloured layers keep painter order (after_c). Default on since 2026-12-06 (the
 * user's call): only a few chin/collar pixels where low-poly parts interpenetrate sort differently from the PS1. */

/* Objects carried by a character (a held gun) are not part of its model: the object renderer FUN_80018d28 draws
 * them (instance in the caller's $s4, its +0x18 = the character it is attached to, 0 for a free object; the object
 * loop at 0x800119C8 gives such objects their own distance limit). With the depth test on, their triangles (one
 * RTPT each, SXY stored to s3+8/+0x14/+0x20, all stored at 0x80018FE8) are marked too, so the gun sorts against the
 * body holding it. Free objects (crates, doors, pickups) keep the PS1 order. Observed 2026-12-05 (fntrace, Kabul and
 * Mine savestates): Lian's pistol and each henchman's gun are built here after all characters, with the owner's
 * ordering table (same a2 as the owner's FUN_800199d0 call); a pistol is 10 triangles whose 30 vertices all carry
 * GTE depth and get marked. In the GPU's draw order (pgxp_tri_ring, Australia scientist, 2026-12-06) the gun's
 * triangles land interleaved with the body's, i.e. sorted per triangle like the body, not as one unit. Without the
 * marks the character-only test could not sort a gun against the body holding it. */
static const sf_character_geometry_site k_sites[] = {
    {0x8001B10Cu, 0x27BDFFB0u, SF_CG_ANCHOR, 0}, /* draw entry A */
    {0x8001BC50u, 0x27BDFFB0u, SF_CG_ANCHOR, 0}, /* draw entry B */
    {0x8001B81Cu, 0xAE88000Cu, SF_CG_VERTEX, 0}, /* sw $t0,0xc($s4)  */
    {0x8001B828u, 0xAE890018u, SF_CG_VERTEX, 1}, /* sw $t1,0x18($s4) */
    {0x8001B834u, 0xA68A0024u, SF_CG_VERTEX, 2}, /* sh $t2,0x24($s4) */
    {0x8001B8D8u, 0xAE88000Cu, SF_CG_VERTEX, 3}, /* sw $t0,0xc($s4)  */
    {0x8001B8E0u, 0xAE890014u, SF_CG_VERTEX, 4}, /* sw $t1,0x14($s4) */
    {0x8001B8E8u, 0xA68A001Cu, SF_CG_VERTEX, 5}, /* sh $t2,0x1c($s4) */
    {0x8001B938u, 0xAE980014u, SF_CG_FLAT, 0}, /* sw $t8,0x14($s4) */
    {0x8001BFE0u, 0xAE88000Cu, SF_CG_VERTEX, 3}, /* sw $t0,0xc($s4)  */
    {0x8001BFE8u, 0xAE890014u, SF_CG_VERTEX, 4}, /* sw $t1,0x14($s4) */
    {0x8001BFF0u, 0xA68A001Cu, SF_CG_VERTEX, 5}, /* sh $t2,0x1c($s4) */
    {0x8001C09Cu, 0xAE980014u, SF_CG_FLAT, 0}, /* sw $t8,0x14($s4) */
    {0x80018D28u, 0x27BDFF94u, SF_CG_OBJECT_ENTRY, 0}, /* object renderer entry */
    {0x80018FE8u, 0x31E10020u, SF_CG_OBJECT_TRI, 0}, /* andi $at,$t7,0x20 */
};

static const sf_character_geometry_config k_sf3_character_geometry = {
    .id = "sf3.character-geometry",
    .command = "sf3_char",
    .log_tag = "sf3",
    .package_text = "sf3.enhancement.character-geometry 1.5",
    .env_pgxp = "SF3_CHAR_PGXP",
    .env_geometry = "SF3_CHAR_GEOMETRY",
    .env_expand = "SF3_CHAR_EXPAND",
    .env_depth = "SF3_CHAR_DEPTH",
    .weld_default_on = 0, /* SF3: weld off unless the option is "true" */
    .packet_reg = 20,                                   /* $s4: the packet being built */
    .vertex_offsets = {0x08, 0x14, 0x20, 0x08, 0x10, 0x18}, /* A layout, then B layout (s4+...) */
    .flat_offsets = {0x08, 0x0C, 0x10},                 /* flat layout */
    .object_instance_reg = 20,                           /* $s4 */
    .object_holder_offset = 0x18,                       /* instance +0x18: the character holding it */
    .object_packet_reg = 19,                            /* $s3 */
    .object_vertex_offsets = {0x08, 0x14, 0x20},
    .sites = k_sites,
    .site_count = sizeof k_sites / sizeof k_sites[0],
};

PSX_MOD_CONSTRUCTOR(sf3_register_character_geometry) { sf_character_geometry_register(&k_sf3_character_geometry); }
