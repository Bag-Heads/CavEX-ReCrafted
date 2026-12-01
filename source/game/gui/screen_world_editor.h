#ifndef SCREEN_WORLD_EDITOR_H
#define SCREEN_WORLD_EDITOR_H

/* UI card 04: the locked world-name editor look, shared by Rename
 * (screen_rename_world.c) and the Create name / seed editors
 * (screen_create_world.c). A static function in a header on purpose: the two
 * screens link into different test targets: ONE look, no new TU. Self-contained. */
#include "../../graphics/gui_util.h" /* gutil_* kit */
#include "../../platform/input_owner.h" /* struct input_player_frame */
#include "frontend_presentation.h" /* fep_* */
#include "menu_header.h" /* menu_frame_ox (kit) */
#include "r20_paint.h" /* DESIGN-BUILD 11-22: the r21 world-name editor */
#include "widget_osk.h" /* struct osk_frontend, osk_frontend_reveal */
#include <stdio.h>
#include <string.h>

/* UI card 04 (bA-astra-rename.png): the locked editor look around card 03's
 * frontend keyboard (whose keys, Done | Back row and hint row are card 03's,
 * from y 156 down): a light card 44,16 552x380; the title strip 54,26 532x28
 * with "len / max" in white at its right; the black field 56,64 528x40 with a
 * light edge, the text from the reveal start and the caret; one 16 px helper
 * line at y 116 (or the red error line instead). Shared by the Create name
 * and seed editors and by Rename (screen_rename_world.c). */
static void screen_world_editor_draw(struct osk_frontend* o, int width, int height,
							  const char* title, const char* help,
							  const char* error, bool done_enabled,
							  const struct input_player_frame* prompts) {
	float u = height > 0 ? (float)height / 480.0F : 1.0F;
	int ox = (width - (int)(640.0F * u + 0.5F)) / 2;
	if(ox < 0)
		ox = 0;
	gutil_light_card(&(struct gutil_button_bounds) {(ox + (int)(44 * u + 0.5F)),
		(int)(16 * u + 0.5F), (int)(552 * u + 0.5F), (int)(380 * u + 0.5F)});
	struct gutil_button_bounds strip = {(ox + (int)(54 * u + 0.5F)), (int)(26 * u + 0.5F),
		(int)(532 * u + 0.5F), (int)(28 * u + 0.5F)};
	int f = 8 * GFX_GUI_SCALE;
	char count[32];
	size_t cap = o->edit.beta_max > 0 ? (size_t)o->edit.beta_max
									  : o->edit.buf_cap - 1;
	snprintf(count, sizeof(count), "%u / %u", (unsigned)strlen(o->edit.buf),
			 (unsigned)cap);
	int count_w = gutil_font_width(count, f);
	char fitted[64];
	fep_text_fit(fitted, sizeof(fitted), title, f,
				 strip.width - count_w - 12 * GFX_GUI_SCALE);
	gutil_title_strip(&strip, fitted);
	gutil_text_rgb(strip.x + strip.width - 3 * GFX_GUI_SCALE - count_w,
				   strip.y + (strip.height - f) / 2, count, f, true, 0xFF, 0xFF,
				   0xFF);
	struct fep_rect field = fep_rect((ox + (int)(56 * u + 0.5F)), (int)(64 * u + 0.5F),
									 (int)(528 * u + 0.5F), (int)(40 * u + 0.5F));
	fep_fill(field, 0xA0, 0xA0, 0xA0, 255);
	struct fep_rect well = fep_rect(field.x + 2, field.y + 2, field.w - 4,
									field.h - 4);
	fep_fill(well, 0x00, 0x00, 0x00, 255);
	int pad = (int)(10 * u + 0.5F), caret_w = (int)(2 * u + 0.5F);
	size_t start = osk_frontend_reveal(o, f, well.w - 2 * pad - caret_w);
	int text_x = well.x + pad, text_y = well.y + (well.h - f) / 2;
	gfx_scissor(true, (uint32_t)text_x, (uint32_t)well.y,
				(uint32_t)(well.w - 2 * pad), (uint32_t)well.h);
	gutil_text_rgb(text_x, text_y, o->edit.buf + start, f, false, 0xE0, 0xE0,
				   0xE0);
	int caret_x = text_x;
	for(size_t i = start; i < o->caret; i++) {
		char ch[2] = {o->edit.buf[i], 0};
		caret_x += gutil_font_width(ch, f);
	}
	fep_fill(fep_rect(caret_x, text_y, caret_w, f), 0xE0, 0xE0, 0xE0, 255);
	gfx_scissor(false, 0, 0, 0, 0);
	char line[96];
	fep_text_fit(line, sizeof(line), error ? error : help ? help : "", f,
				 (int)(528 * u + 0.5F));
	if(line[0])
		/* the helper line is the box's ink (a pack's box may be dark) */
		gutil_text_rgb((ox + (int)(58 * u + 0.5F)), (int)(116 * u + 0.5F), line, f, false,
					   error ? 0xA0 : menu_material_get()->ink[0],
					   error ? 0x20 : menu_material_get()->ink[1],
					   error ? 0x20 : menu_material_get()->ink[2]);
	static const enum input_button roles[] = {IB_GUI_PREVIOUS, IB_GUI_PAGE,
		IB_GUI_CLICK_ALT, IB_INVENTORY, IB_GUI_QUICK_MOVE};
	for(size_t k = 0; k < sizeof(roles) / sizeof(roles[0]); k++)
		o->prompt_glyphs[k] = prompts->glyphs[roles[k]];
	osk_frontend_render(o, width, height, done_enabled);
	osk_frontend_hint_row(o, prompts, width, height);
}

/* DESIGN-BUILD 11-22 (r21-fable-worldname.png, -empty.png): the world-name
 * editor on the picked chat keyboard (OSK_FRONT_PROFILE_NAME20). In the
 * 640x480 frame, centred in the raster: the box (42,58,556,298); the title
 * strip (54,70,532,30) with `title` and "n / max" in the strip's quiet ink;
 * the black field (56,108,528,36) with the text in white from x+12 and a "_"
 * cursor after it. An EMPTY name shows `ghost` (the name used if Done is
 * pressed now) in grey with the cursor at its start. No helper line, no
 * second button row: Done and Cancel are keys. The caller draws the backdrop;
 * nothing of a world, hearts or hotbar is behind it.
 * `done_enabled` false darkens the commit key (Rename's Beta rule: a name that
 * trims to nothing cannot be saved). `error`, when not NULL, is one white
 * 14-px line on the dimmed ground ABOVE the box (row 38): the picture has no
 * helper row inside the box, and a failed write must still be said. */
#define SWE20_GHOST 0x70 /* the picture's ghost ink (112) */
#define SWE20_ERROR_X 46
#define SWE20_ERROR_Y 38
static void screen_world_editor_draw20(struct osk_frontend* o, int width,
									   int height, const char* title,
									   const char* ghost, bool done_enabled,
									   const char* error,
									   const struct input_player_frame* prompts) {
	int ox = menu_frame_ox(width), oy = (height - 480) / 2;
	if(ox < 0)
		ox = 0;
	if(oy < 0)
		oy = 0;
	gutil_light_card(&(struct gutil_button_bounds) {ox + 42, oy + 58, 556, 298});
	if(error && error[0]) {
		char fit[96];
		fep_text_fit(fit, sizeof(fit), error, 14, 548);
		gutil_text_rgb(ox + SWE20_ERROR_X, oy + SWE20_ERROR_Y, fit, 14, true,
					   0xFF, 0xFF, 0xFF);
	}
	struct gutil_button_bounds strip = {ox + 54, oy + 70, 532, 30};
	char count[32];
	size_t cap = o->edit.beta_max > 0 ? (size_t)o->edit.beta_max
									  : o->edit.buf_cap - 1;
	snprintf(count, sizeof(count), "%u / %u", (unsigned)strlen(o->edit.buf),
			 (unsigned)cap);
	char fitted[64];
	fep_text_fit(fitted, sizeof(fitted), title, 16,
				 strip.width - gutil_font_width(count, 16) - 34);
	r20_strip(&strip, fitted, count, R20_PALE, R20_PALE, R20_PALE);
	struct gutil_button_bounds field = {ox + 56, oy + 108, 528, 36};
	r20_field(&field);
	int text_x = field.x + 12, text_y = field.y + 10;
	if(!o->edit.buf[0]) {
		if(ghost && ghost[0])
			gutil_text_rgb(text_x, text_y, ghost, 16, false, SWE20_GHOST,
						   SWE20_GHOST, SWE20_GHOST);
		gutil_text_rgb(text_x - 2, text_y, "_", 16, true, 0xFF, 0xFF, 0xFF);
	} else {
		/* The tail of an overlong name, with the cursor's width reserved. */
		int room = field.width - 24 - gutil_font_width("_", 16);
		const char* tail = o->edit.buf;
		while(*tail && gutil_font_width(tail, 16) > room)
			tail++;
		char line[96];
		snprintf(line, sizeof(line), "%s_", tail);
		gutil_text_rgb(text_x, text_y, line, 16, false, 0xFF, 0xFF, 0xFF);
	}
	static const enum input_button roles[] = {IB_GUI_PREVIOUS, IB_GUI_PAGE,
		IB_GUI_CLICK_ALT, IB_INVENTORY, IB_GUI_QUICK_MOVE};
	for(size_t k = 0; k < sizeof(roles) / sizeof(roles[0]); k++)
		o->prompt_glyphs[k] = prompts->glyphs[roles[k]];
	osk_frontend_render(o, width, height, done_enabled);
	osk_frontend_hint_row(o, prompts, width, height);
}

#endif
