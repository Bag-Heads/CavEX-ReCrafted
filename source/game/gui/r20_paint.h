#ifndef R20_PAINT_H
#define R20_PAINT_H

/* DESIGN-BUILD 11-22, lane 2 (keyboards + settings + pause/saving): the few
 * paint steps the r20 / r21 pictures repeat on lane 2's screens and that the
 * shared kit (gui_util) does not own. Static functions in a header on purpose
 * (the screen_world_editor.h precedent): lane 2's screens are linked into
 * different test targets without each other, and this keeps ONE definition of
 * each look without a new translation unit or a CMake change.
 *
 * Everything here draws with the kit's own primitives (gutil_light_card,
 * gutil_title_strip for every inset well, the menu material's ink, the
 * pack's Beta button rows), so the per-pack menu materials reach these
 * screens through the kit. Self-contained (header hygiene gate). */
#include <stdbool.h>
#include <stdint.h>
#include "../../graphics/gui_util.h" /* gutil_*, menu_material_get */
#include "../../platform/gfx.h"      /* gfx_texture, gfx_bind_texture */
#include "../../platform/texture.h"  /* texture_gui_widgets */

/* The r20 inks (render_r20_fable.py). Dark words on a light face take the
 * kit's menu material ink (r20_text_ink), so a pack's own menu colours reach
 * them; PALE (214) is the quiet right-hand word of a title strip (the kit's
 * GUTIL_PALE); the lit face of a boxed key-set tab is 206. */
#define R20_PALE GUTIL_PALE
#define R20_TAB_OPEN 0xCE
#define R20_TAB_INK 0x40 /* the word on the lit tab face (Beta's 0x404040) */

/* `s` in the menu material's dark ink, no shadow (text on the box's face). */
static inline void r20_text_ink(int x, int y, const char* s, int size) {
	const struct menu_material* m = menu_material_get();
	gutil_text_rgb(x, y, s, size, false, m->ink[0], m->ink[1], m->ink[2]);
}

static inline void r20_solid(int x, int y, int w, int h, uint8_t r, uint8_t g,
							 uint8_t b, uint8_t a) {
	if(w <= 0 || h <= 0)
		return;
	gfx_texture(false);
	gutil_texquad_col(x, y, 0, 0, 0, 0, w, h, r, g, b, a);
	gfx_texture(true);
}

/* An inset well: dark top/left, light bottom/right, mid-grey face (the title
 * strip's own paint, no words). */
static inline void r20_well(const struct gutil_button_bounds* r) {
	gutil_title_strip(r, NULL);
}

/* The title strip of an r20 box: the well, `title` white with shadow at
 * (x+10, y+8) and an optional right-hand word ending 12 px inside the right
 * edge, in (rr, rg, rb). Both are 16 px. The caller fits the words. */
static inline void r20_strip(const struct gutil_button_bounds* r,
							 const char* title, const char* right, uint8_t rr,
							 uint8_t rg, uint8_t rb) {
	r20_well(r);
	int ty = r->y + (r->height - 16) / 2 + 1;
	if(title && title[0])
		gutil_text_rgb(r->x + 10, ty, title, 16, true, 0xFF, 0xFF, 0xFF);
	if(right && right[0])
		gutil_text_rgb(r->x + r->width - 12 - gutil_font_width(right, 16), ty,
					   right, 16, true, rr, rg, rb);
}

/* The black text field with its 2-px light-grey edge. */
static inline void r20_field(const struct gutil_button_bounds* r) {
	r20_solid(r->x, r->y, r->width, r->height, 0xA0, 0xA0, 0xA0, 255);
	r20_solid(r->x + 2, r->y + 2, r->width - 4, r->height - 4, 0, 0, 0, 255);
}

/* One key cap or button of ANY pixel size: the pack's Beta button row
 * ([740c583 GuiButton]: idle 66, hover 86, disabled 46) with its two ends
 * unstretched across (1 texel = 2 px, so the 2-px outline and bevel survive)
 * and the row stretched to the key's height. The two halves may share one
 * pixel column when the width is odd. The label is centred, `font` px, in
 * Beta's inks: 0xE0E0E0, hover 0xFFFFA0 (the ONE yellow), disabled 0xA0A0A0;
 * `label_dy` moves only the label (the pressed state). Draw it at the SAME
 * bounds the pointer hit-tests. */
static inline void r20_keycap(const struct gutil_button_bounds* q,
							  const char* label, int font, bool enabled,
							  bool hot, int label_dy) {
	int ty = enabled ? (hot ? 86 : 66) : 46;
	int lw = (q->width / 2) & ~1;		   /* left part, whole texels */
	int rt = (q->width - lw + 1) / 2;	   /* right part, texels */
	gfx_bind_texture(&texture_gui_widgets);
	gutil_texquad(q->x, q->y, 0, ty, lw / 2, 20, lw, q->height);
	gutil_texquad(q->x + q->width - rt * 2, q->y, 200 - rt, ty, rt, 20, rt * 2,
				  q->height);
	if(!label || !label[0])
		return;
	uint8_t cr = 0xE0, cg = 0xE0, cb = 0xE0;
	if(!enabled)
		cr = cg = cb = 0xA0;
	else if(hot)
		cr = cg = 0xFF, cb = 0xA0;
	gutil_text_rgb(q->x + (q->width - gutil_font_width(label, font)) / 2,
				   q->y + (q->height - font) / 2 + label_dy, label, font, true,
				   cr, cg, cb);
}

/* A boxed key-set tab (r20 "keyboard"): an inset well; the OPEN tab's face is
 * lit and its 14-px word is dark ink without shadow, a closed tab's word is
 * white with shadow. The focused tab (the ONE highlight) is a hover key cap
 * instead. */
static inline void r20_boxtab(const struct gutil_button_bounds* q,
							  const char* label, bool open, bool hot) {
	if(hot) {
		r20_keycap(q, label, 14, true, true, 0);
		return;
	}
	r20_well(q);
	if(open)
		r20_solid(q->x + 2, q->y + 2, q->width - 4, q->height - 4,
				  R20_TAB_OPEN, R20_TAB_OPEN, R20_TAB_OPEN, 255);
	int lx = q->x + (q->width - gutil_font_width(label, 14)) / 2;
	int ly = q->y + q->height / 2 - 7;
	if(open) /* dark on the tab's own lit face (R20_TAB_OPEN), NOT the box's
			  * ink: a pack with a dark box has a light ink (Isabella II) */
		gutil_text_rgb(lx, ly, label, 14, false, R20_TAB_INK, R20_TAB_INK,
					   R20_TAB_INK);
	else
		gutil_text_rgb(lx, ly, label, 14, true, 0xFF, 0xFF, 0xFF);
}

/* The r20 "saving" box (r20-fable-saving.png): 420 x 150 at (x, y) -- full
 * screen (110,132). Strip `title`; `line` 20 px dark at (x+20, y+58); the bar
 * (x+20, y+92, 380x16: 2-px black edge, grey track 376x12, green fill);
 * `note` 16 px dark at (x+20, y+118), NULL = none. No button: the box closes
 * by itself. `frac` 0..1 fills the bar from the left; a NEGATIVE frac is the
 * busy bar for work with no measurable progress (a world save): a quarter-
 * width green block that crosses the track every R20_SAVING_SWEEP_MS, placed
 * by `sweep_ms` (elapsed time). It never shows a made-up percentage. */
#define R20_SAVING_W 420
#define R20_SAVING_H 150
#define R20_SAVING_TRACK_W 376
#define R20_SAVING_SWEEP_MS 1500
static inline void r20_saving_bar_fill(float frac, int sweep_ms, int* x0,
									   int* w) {
	const int track = R20_SAVING_TRACK_W, block = track / 4;
	if(frac >= 0.0F) {
		*x0 = 0;
		*w = frac >= 1.0F ? track : (int)(frac * (float)track);
		return;
	}
	if(sweep_ms < 0)
		sweep_ms = 0;
	int at = (sweep_ms % R20_SAVING_SWEEP_MS) * (track + block)
		/ R20_SAVING_SWEEP_MS - block; /* -block .. track */
	int a = at < 0 ? 0 : at, b = at + block > track ? track : at + block;
	*x0 = a;
	*w = b > a ? b - a : 0;
}
static inline void r20_saving_box(int x, int y, const char* title,
								  const char* line, const char* note,
								  float frac, int sweep_ms) {
	struct gutil_button_bounds box = {x, y, R20_SAVING_W, R20_SAVING_H};
	struct gutil_button_bounds strip = {x + 12, y + 12, R20_SAVING_W - 24, 30};
	gutil_light_card(&box);
	r20_strip(&strip, title, NULL, 0, 0, 0);
	if(line && line[0])
		r20_text_ink(x + 20, y + 58, line, 20);
	r20_solid(x + 20, y + 92, R20_SAVING_TRACK_W + 4, 16, 0, 0, 0, 255);
	r20_solid(x + 22, y + 94, R20_SAVING_TRACK_W, 12, 0x80, 0x80, 0x80, 255);
	int fx, fw;
	r20_saving_bar_fill(frac, sweep_ms, &fx, &fw);
	r20_solid(x + 22 + fx, y + 94, fw, 12, 0x80, 0xFF, 0x80, 255);
	if(note && note[0])
		r20_text_ink(x + 20, y + 118, note, 16);
}

#endif
