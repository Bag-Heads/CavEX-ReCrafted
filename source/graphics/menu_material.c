/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * DESIGN-BUILD 11-22 (plan B / R2.3 / R3.2; maintainer Q5 = A, "reuse each
 * pack's own art"; standing rule: all texture packs have their own menu
 * textures, which switch with the pack).
 *
 * The pack-driven part of the menu look, in ONE small unit with no
 * dependency on the renderer or the texture loader, so it links both with
 * the painters (gui_util.c) and with the loader (texture.c) wherever either
 * is linked alone:
 *   - the MENU MATERIAL (struct menu_material, gui_util.h): the colours of
 *     the round-4 box, built from six texels of the active pack's own
 *     gui/crafting.png (menu_material_from_samples);
 *   - the ARMOUR OUTLINE source: the active pack's own items.png column 15,
 *     or -- when the pack has no outline art there -- a 16x64 strip cut from
 *     the bundled pack's items.png (lead ruling 2026-11-22).
 * No texture is owned here, nothing is allocated, nothing is read from a
 * file: the loader samples and hands the values in (texture.c
 * tex_menu_material_refresh / tex_armour_outline_refresh, once per pack
 * load, after a fresh load AND after a cache restore). */
#include "gui_util.h"

#include <stddef.h>
#include <string.h>

/* The neutral set is Beta's own container inks (panel 0xC6, light 0xFF,
 * shadow 0x55, outline 0x00, strip 0x8B, strip edge 0x37) -- the constants
 * the painters used before the kit, so a build that never sets a material
 * draws byte-identical boxes. */
#define MATERIAL_NEUTRAL \
	{ \
		.panel = {0xC6, 0xC6, 0xC6}, .light = {0xFF, 0xFF, 0xFF}, \
		.shadow = {0x55, 0x55, 0x55}, .outline = {0x00, 0x00, 0x00}, \
		.strip = {0x8B, 0x8B, 0x8B}, .strip_edge = {0x37, 0x37, 0x37}, \
		.tab_open = {0xC6, 0xC6, 0xC6}, .tab_closed = {0x71, 0x71, 0x71}, \
		.ink = {0x40, 0x40, 0x40}, \
	}
static const struct menu_material material_neutral = MATERIAL_NEUTRAL;
static struct menu_material material_now = MATERIAL_NEUTRAL;

void menu_material_neutral(struct menu_material* out) {
	if(out)
		*out = material_neutral;
}

const struct menu_material* menu_material_get(void) {
	return &material_now;
}

void menu_material_set(const struct menu_material* m) {
	material_now = m ? *m : material_neutral;
}

/* Where the six texels are on Beta's 256x256 gui/crafting.png (the container
 * panel at 0,0 176x166 and the first crafting-grid slot at 29,16): the box
 * fill, its light top edge, its shadow bottom edge, its outline, a slot's
 * inside and a slot's dark top-left edge. A genuine Beta sheet holds exactly
 * the neutral inks at these six places. */
const uint8_t menu_material_sample_at[MENU_MATERIAL_SAMPLES][2] = {
	[MENU_MATERIAL_SAMPLE_PANEL] = {6, 6},
	[MENU_MATERIAL_SAMPLE_LIGHT] = {4, 1},
	[MENU_MATERIAL_SAMPLE_SHADOW] = {6, 163},
	[MENU_MATERIAL_SAMPLE_OUTLINE] = {4, 0},
	[MENU_MATERIAL_SAMPLE_STRIP] = {33, 20},
	[MENU_MATERIAL_SAMPLE_STRIP_EDGE] = {29, 16},
};

/* The Wii stores a GUI sheet as RGB5A3: an opaque texel keeps 5 bits per
 * channel (85 reads back 82, 139 reads back 140). Every sample goes through
 * the SAME quantisation here, on PC too, so both platforms build the same
 * material from the same pack. These two are tex_gx_conv.c's tex_gx_rgb5a3 +
 * tex_gx_rgb5a3_decode for one channel (nearest 5-bit level, the lower one on
 * a tie; a texel is in the opaque form when its alpha is nearest to the top
 * 3-bit level) -- written out here so this unit has no link dependency, and
 * pinned equal to the real encoder for all 256 values by
 * tests/test_ui_lock_pack_material.c. */
uint8_t menu_material_rgb5(uint8_t v) {
	int best = 0, best_error = 256;
	for(int i = 0; i < 32; i++) {
		int level = (i << 3) | (i >> 2);
		int error = level > v ? level - v : v - level;
		if(error < best_error) {
			best_error = error;
			best = level;
		}
	}
	return (uint8_t)best;
}

bool menu_material_opaque(uint8_t alpha) {
	int best = 0, best_error = 256;
	for(int i = 0; i < 8; i++) {
		int level = i << 5;
		int error = level > alpha ? level - alpha : alpha - level;
		if(error < best_error) {
			best_error = error;
			best = i;
		}
	}
	return best == 7;
}

static int material_luma(const uint8_t c[3]) {
	return (299 * c[0] + 587 * c[1] + 114 * c[2]) / 1000;
}

void menu_material_from_samples(const uint8_t rgba[MENU_MATERIAL_SAMPLES][4],
								const bool valid[MENU_MATERIAL_SAMPLES],
								struct menu_material* out) {
	if(!out)
		return;
	struct menu_material m = material_neutral;
	uint8_t* const field[MENU_MATERIAL_SAMPLES] = {
		[MENU_MATERIAL_SAMPLE_PANEL] = m.panel,
		[MENU_MATERIAL_SAMPLE_LIGHT] = m.light,
		[MENU_MATERIAL_SAMPLE_SHADOW] = m.shadow,
		[MENU_MATERIAL_SAMPLE_OUTLINE] = m.outline,
		[MENU_MATERIAL_SAMPLE_STRIP] = m.strip,
		[MENU_MATERIAL_SAMPLE_STRIP_EDGE] = m.strip_edge,
	};
	for(int f = 0; f < MENU_MATERIAL_SAMPLES; f++) {
		/* A missing sheet, or a texel that is not opaque: the field keeps its
		 * neutral value (the fep_ rule). */
		if(!rgba || !valid || !valid[f] || !menu_material_opaque(rgba[f][3]))
			continue;
		uint8_t c[3], n[3];
		for(int k = 0; k < 3; k++) {
			c[k] = menu_material_rgb5(rgba[f][k]);
			n[k] = menu_material_rgb5(field[f][k]);
		}
		/* SNAP BY VALUE, never by pack name: a sample whose canonical form
		 * equals the canonical form of today's constant takes the constant
		 * itself, so a genuine Beta sheet gives byte-identical menus on both
		 * platforms. Any other value is used in its canonical form. */
		if(memcmp(c, n, 3) != 0)
			memcpy(field[f], c, 3);
	}
	/* Derived, not sampled (Beta's art has neither): the open tab is the box
	 * fill; a closed tab is the fill darkened by the neutral ratio
	 * 0x71 / 0xC6 (exactly 0x71 for Beta's 0xC6). */
	memcpy(m.tab_open, m.panel, 3);
	for(int k = 0; k < 3; k++)
		m.tab_closed[k] = (uint8_t)(m.panel[k] * 0x71 / 0xC6);
	/* Ink is Beta's dark 0x40 while the box is light enough to carry it;
	 * on a dark box (luma less than MENU_MATERIAL_INK_CONTRAST above the
	 * ink's) text on the box turns white, so it stays readable. */
	if(material_luma(m.panel) - material_luma(material_neutral.ink)
	   < MENU_MATERIAL_INK_CONTRAST)
		memset(m.ink, 0xFF, 3);
	*out = m;
}

/* ---- the armour outline source ------------------------------------------ */
static struct tex_gfx* armour_strip;

void menu_armour_outline_set_strip(struct tex_gfx* strip) {
	armour_strip = strip;
}

struct tex_gfx* menu_armour_outline_strip(void) {
	return armour_strip;
}
