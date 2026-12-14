/* Copyright (c) 2026 CavEX contributors. GPL-3.0-or-later.
 * DYE-ICON: every dye colour draws its own items.png cell. Maintainer
 * 2026-12-02: "the crafting inventory showing only ink sac textures for all
 * the colored dyes. Fix that."
 * Beta: Item.getIconIndex(stack) = getIconFromDamage(damage) [Item.java:58-66];
 * ItemDye: iconIndex + (damage % 8) * 16 + damage / 8 [ItemDye.java:25-29],
 * iconIndex 78 = column 14, row 4; RenderItem decodes column = icon % 16,
 * row = icon / 16 [RenderItem.java:86-89, :174].
 * The production render_item_flat runs unchanged through the item's own
 * renderItem pointer (what the inventory, crafting screens, recipe browser,
 * hotbar, held item and dropped item all call); the linker wraps
 * (-Wl,--wrap) the quad/display-list/gfx calls it makes, so no GL context is
 * needed and the texture cell of every draw is recorded. The expected cells
 * are computed here from Beta's formula, never from the helper under test.
 * Pack fallback (CaveWii, not Beta): a pack whose items.png has no art in a
 * colour's cell (the bundled Earth & Ash sheet on 2026-12-02 has only the ink
 * sac) draws the base cell for that colour, never an empty slot.
 * Red before the fix: revert source/ to the parent commit and rebuild (all
 * colours but the ink sac then draw column 14, row 4).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "graphics/gui_util.h"
#include "graphics/render_item.h"
#include "item/items.h"
#include "platform/displaylist.h"
#include "platform/gfx.h"
#include "platform/texture.h"

static int failures;
static void check(bool ok, const char* label) {
	printf("%s %s\n", ok ? "ok  " : "FAIL", label);
	if(!ok) failures++;
}

/* What one renderItem call drew. */
static struct {
	unsigned quads, binds, lists;
	int tx, ty, sx, sy;			/* the GUI quad */
	int s_min, s_max, t_min, t_max; /* the 3D item's texcoords */
	unsigned texcoords;
	struct tex_gfx* bound;
} seen;

void __wrap_gutil_texquad(int x, int y, int tx, int ty, int sx, int sy,
						  int width, int height) {
	(void)x; (void)y; (void)width; (void)height;
	seen.quads++;
	seen.tx = tx; seen.ty = ty; seen.sx = sx; seen.sy = sy;
}
void __wrap_gfx_bind_texture(struct tex_gfx* tex) {
	seen.binds++;
	seen.bound = tex;
}
void __wrap_gfx_matrix_modelview(mat4 mv) { (void)mv; }
void __wrap_gfx_lighting(bool enable) { (void)enable; }
void __wrap_displaylist_reset(struct displaylist* l) { (void)l; }
void __wrap_displaylist_pos(struct displaylist* l, int16_t x, int16_t y,
							int16_t z) {
	(void)l; (void)x; (void)y; (void)z;
}
void __wrap_displaylist_color(struct displaylist* l, uint8_t index) {
	(void)l; (void)index;
}
void __wrap_displaylist_texcoord(struct displaylist* l, uint8_t s, uint8_t t) {
	(void)l;
	if(!seen.texcoords++) {
		seen.s_min = seen.s_max = s;
		seen.t_min = seen.t_max = t;
	}
	if(s < seen.s_min) seen.s_min = s;
	if(s > seen.s_max) seen.s_max = s;
	if(t < seen.t_min) seen.t_min = t;
	if(t > seen.t_max) seen.t_max = t;
}
void __wrap_displaylist_render_immediate(struct displaylist* l,
										 uint16_t vtxcnt) {
	(void)l; (void)vtxcnt;
	seen.lists++;
}

static void draw(uint16_t id, uint16_t damage, enum render_item_env env) {
	struct item_data stack = {.id = id, .count = 1, .durability = damage};
	struct item* it = item_get(&stack);
	memset(&seen, 0, sizeof seen);
	if(!it || !it->renderItem) {
		check(false, "item is registered with a renderer");
		return;
	}
	mat4 view = GLM_MAT4_IDENTITY_INIT;
	it->renderItem(it, &stack, view, true, env);
}

/* The GUI quad (inventory, crafting, recipe browser, hotbar) samples exactly
 * the 16x16 cell (col,row) of the item sheet. */
static bool gui_cell(uint16_t id, uint16_t damage, int col, int row) {
	draw(id, damage, R_ITEM_ENV_INVENTORY);
	return seen.quads == 1 && seen.binds == 1 && seen.bound == &texture_items
		&& seen.tx == col * 16 && seen.ty == row * 16 && seen.sx == 16
		&& seen.sy == 16;
}
/* The 3D item (dropped on the ground, in hand) spans the same cell; its far
 * edge clamps 256 -> 255 on column/row 15 (render_item_flat_uv). */
static bool world_cell(uint16_t id, uint16_t damage, enum render_item_env env,
					   int col, int row) {
	draw(id, damage, env);
	int s1 = col * 16 + 16, t1 = row * 16 + 16;
	return seen.lists == 1 && seen.quads == 0 && seen.bound == &texture_items
		&& seen.texcoords > 0 && seen.s_min == col * 16 && seen.t_min == row * 16
		&& seen.s_max == (s1 > 255 ? 255 : s1)
		&& seen.t_max == (t1 > 255 ? 255 : t1);
}

/* A 256x256 RGBA items sheet (the PC mirror layout tex_gfx_lookup reads). */
static uint8_t sheet_full[256 * 256 * 4], sheet_partial[256 * 256 * 4];
static void paint_cell(uint8_t* sheet, int col, int row) {
	/* one opaque texel in the cell's last corner: the whole cell is scanned */
	sheet[((row * 16 + 15) * 256 + col * 16 + 15) * 4 + 3] = 255;
}
static void use_sheet(uint8_t* sheet) {
	texture_items.data = sheet;
	texture_items.width = texture_items.height = sheet ? 256 : 0;
	texture_items.fmt = TEX_FMT_RGBA16;
}

int main(void) {
	static const char* const colour[16] = {
		"ink sac (0)", "rose red (1)", "cactus green (2)", "cocoa beans (3)",
		"lapis lazuli (4)", "purple (5)", "cyan (6)", "light gray (7)",
		"gray (8)", "pink (9)", "lime (10)", "dandelion yellow (11)",
		"light blue (12)", "magenta (13)", "orange (14)", "bone meal (15)"};
	items_init();
	render_item_init();

	for(int row = 0; row < 16; row++)
		for(int col = 0; col < 16; col++)
			paint_cell(sheet_full, col, row);
	/* a complete items.png (Beta's own, Isabella II): art in every cell */
	use_sheet(sheet_full);

	char label[160];
	for(int d = 0; d < 16; d++) {
		/* [ItemDye.java:25-29] iconIndex 78 = setIconCoord(14, 4) */
		int icon = 78 + (d % 8) * 16 + d / 8;
		int col = icon % 16, row = icon / 16;
		snprintf(label, sizeof label,
			"GUI slot: %s draws items.png cell (%d,%d)", colour[d], col, row);
		check(gui_cell(ITEM_DYE, (uint16_t)d, col, row), label);
		snprintf(label, sizeof label,
			"dropped item: %s draws cell (%d,%d)", colour[d], col, row);
		check(world_cell(ITEM_DYE, (uint16_t)d, R_ITEM_ENV_ENTITY, col, row),
			label);
		snprintf(label, sizeof label,
			"held in hand: %s draws cell (%d,%d)", colour[d], col, row);
		check(world_cell(ITEM_DYE, (uint16_t)d, R_ITEM_ENV_FIRSTPERSON, col,
			row), label);
	}

	/* Damage past the 16 colours: Beta's formula while the icon index stays
	 * on the 16x16 sheet, the base ink-sac cell once it leaves it. */
	check(gui_cell(ITEM_DYE, 16, 0, 5),
		"damage 16: Beta's index 80 wraps to cell (0,5) [RenderItem.java:174]");
	check(gui_cell(ITEM_DYE, 23, 0, 12),
		"damage 23: Beta's index 192 = cell (0,12)");
	check(gui_cell(ITEM_DYE, 527, 15, 15),
		"damage 527: Beta's index 255 = the last cell (15,15)");
	check(gui_cell(ITEM_DYE, 535, 14, 4),
		"damage 535: index 256 is off the sheet -> base cell (14,4)");
	check(gui_cell(ITEM_DYE, 32767, 14, 4),
		"damage 32767: off the sheet -> base cell (14,4)");
	check(gui_cell(ITEM_DYE, 0xFFFF, 14, 3),
		"damage -1 (Java short): Beta's index 62 = cell (14,3)");
	check(gui_cell(ITEM_DYE, 0x8000, 14, 4),
		"damage -32768: off the sheet -> base cell (14,4)");

	/* No sheet in memory (nothing to inspect): Beta's cell. */
	use_sheet(NULL);
	check(gui_cell(ITEM_DYE, 1, 14, 5) && gui_cell(ITEM_DYE, 15, 15, 11),
		"no sheet loaded: Beta's cells");

	/* A pack with art for the ink sac, rose red (14,5) and bone meal (15,11)
	 * only: those three draw their own cells, every other colour the ink sac. */
	paint_cell(sheet_partial, 14, 4);
	paint_cell(sheet_partial, 14, 5);
	paint_cell(sheet_partial, 15, 11);
	use_sheet(sheet_partial);
	bool partial_ok = true;
	for(int d = 0; d < 16; d++) {
		bool own = d == 0 || d == 1 || d == 15;
		int col = own ? 14 + d / 8 : 14, row = own ? 4 + d % 8 : 4;
		partial_ok = partial_ok && gui_cell(ITEM_DYE, (uint16_t)d, col, row)
			&& world_cell(ITEM_DYE, (uint16_t)d, R_ITEM_ENV_ENTITY, col, row);
	}
	check(partial_ok,
		"pack without a colour's art: that colour draws the ink sac cell, "
		"colours with art draw their own");
	check(gui_cell(ITEM_DYE, 16, 14, 4),
		"pack without art at Beta's cell for damage 16: base cell");
	/* the answer follows the sheet: the complete sheet again */
	use_sheet(sheet_full);
	check(gui_cell(ITEM_DYE, 6, 14, 10) && gui_cell(ITEM_DYE, 14, 15, 10),
		"sheet swapped back to a complete one: Beta's cells again");

	/* No other item's icon follows its damage (the block items with a
	 * getIconFromDamage override take the block texture path). */
	check(gui_cell(ITEM_COAL, 0, 7, 0) && gui_cell(ITEM_COAL, 1, 7, 0),
		"coal and charcoal keep one cell (7,0) [Item.java coal iconCoord]");
	draw(ITEM_SNOW_BALL, 0, R_ITEM_ENV_INVENTORY);
	int snow_x = seen.tx, snow_y = seen.ty;
	draw(ITEM_SNOW_BALL, 9, R_ITEM_ENV_INVENTORY);
	check(seen.quads == 1 && seen.tx == snow_x && seen.ty == snow_y,
		"a damaged non-dye stack keeps its base cell");

	printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
	return failures ? 1 : 0;
}
