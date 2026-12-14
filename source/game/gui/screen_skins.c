/*
	Copyright (c) 2026 CaveWii_v2 contributors

	SKINS (0.1.2): the client-side skin picker. A documented ADDITION:
	pixels only, nothing is sent online, no world/packet/save change.

	UI card 07 (DESIGN-LOCK: Skins = bB-astra-skins, split = r7-skins-split):
	a list of the card's skins/ files, each row with the skin's FACE and
	name, one blue+yellow highlight, "In use" on the worn row; the full-body
	preview follows the highlighted row; "Saved on this Wii" under it.
	  - Full screen (title Options, Pause > Options): Use skin / Back buttons
	    and the Player 1 / Player 2 switch (-/+; maintainer 2026-11-19: the
	    switch stays on the solo page).
	  - Split: each player opens their OWN picker from their own pause
	    (local_pause -> My options -> Skins), inside their pane, read only
	    from their own controller; the other half keeps playing and may have
	    its own picker open at the same time.
	Focus only previews; A on a row (or Use skin) uses it, and only then is
	the choice saved (per profile key) and worn. Back / Close change nothing.

	Pointer rule (BRIEF-UI-WAVE2 checklist): with the pointer on screen a
	fresh A acts only on what the pointer has rested on since the frame
	before, never in the frame the pointer appears or is lost, never with a
	direction pressed, never over blank space; with the pointer off screen
	the D-pad highlight and A work. The hint row is never a target. The
	frame the pointer is lost ignores A, the D-pad and -/+; the highlight
	ends there on Back (solo page; a pane has no Back widget, its row keeps
	the highlight). Round 2 (Sol R-UI07a): a world teardown or a controller
	loss closes and frees the picker at once (local_pause_world_teardown /
	local_pause_drop_skins); an allocation failure never marks a PNG
	unusable, it is retried SKIN_RETRY_FRAMES drawn frames later.

	Cost: one picker = one ~2 KiB list (malloc on open, freed on close) +
	one 4 KiB preview texture + one 4 KiB face sheet (MEM2 on the Wii, both
	freed on close). No SD read and no decode in the per-frame path except
	ONE bounded decode (a preview or a face) per frame across both pickers,
	only for a row that is focused or visible and not decoded yet. No file is
	read while a remote (online) session runs.
*/

#if defined(PLATFORM_WII) && defined(__GNUC__)
/* SKINS size: menu-time code only (never per frame in play), compiled for
 * size inside the __bss_end ceiling, as storage_migrate.c is. Same C, same
 * results; PC builds unchanged. */
#pragma GCC optimize("Os")
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../config.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../graphics/render_model.h"
#include "../../platform/audio.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/input_glyph.h"
#include "../../platform/input_owner.h"
#include "../../platform/player_skin.h"
#include "../../platform/texture.h"
#include "../game_state.h"
#include "frontend_presentation.h"
#include "menu_header.h"
#include "screen.h"

#define SKIN_ROWS_FULL 5
#define SKIN_ROWS_PANE 3
#define SKIN_ROWS_MAX SKIN_ROWS_FULL
#define SKIN_TEXT (8 * GFX_GUI_SCALE)

/* Pointer targets: a list ENTRY (0..count-1, so a row that scrolls under a
 * resting pointer is a new target), then these. */
enum { HIT_NONE = -1, HIT_USE = 64, HIT_BACK, HIT_P1, HIT_P2 };
/* After a texture allocation failure (face sheet / preview slot), the
 * picker's next decode waits this many of its decode turns (~0.5 s). */
#define SKIN_RETRY_FRAMES 30

struct skin_picker {
	bool open;
	bool solo; /* the full-screen page (Player switch, buttons) */
	unsigned player; /* whose skin is edited: the owner, or the switch */
	struct player_skin_list* list; /* heap, only while open */
	int sel, top, preview_row, use_pending;
	uint32_t faces; /* bit k: entry k's face is in the face sheet */
	bool save_failed;
	bool on_back; /* the solo page's highlight is on Back (loss frame) */
	int retry_wait; /* decode turns to skip after an allocation failure */
	struct gutil_menu_focus focus;
	struct gutil_menu_repeat repeat;
	bool pointer_available, pointer_was;
	float pointer_x, pointer_y, pointer_angle; /* page-local */
	int rest; /* what the pointer was on LAST frame */
};
/* Picker 0: the solo page or Player 1's pane; picker 1: Player 2's pane. */
static struct skin_picker pickers[PLAYER_SKIN_PICKERS];
/* The decode budget: ONE file per frame across both pickers. A picker's
 * render refills it (once per drawn frame); an update spends it. */
static bool decode_token = true;
static struct screen* skins_return = &screen_options;

void screen_skins_set_return(struct screen* s) { skins_return = s; }

bool screen_skins_available(void) { return !gstate.remote_session; }

/* ---- the list ------------------------------------------------------------ */

static int skin_count(const struct skin_picker* m) {
	return m->list ? (int)m->list->count + 1 : 1;
}
static const char* row_file(const struct skin_picker* m, int r) {
	return r > 0 ? m->list->e[r - 1].file : "";
}
static int row_status(const struct skin_picker* m, int r) {
	return r > 0 ? m->list->e[r - 1].status : 0;
}
static void row_broken(struct skin_picker* m, int r) {
	if(r > 0)
		m->list->e[r - 1].status = PLAYER_SKIN_BROKEN;
}
/* The row the edited player wears: a loaded custom skin under its saved
 * name, else Default (also when the saved file was bad). */
static bool row_in_use(const struct skin_picker* m, int r) {
	bool custom = tex_player_skin((int)m->player) != &texture_mob_char;
	if(!r || !custom)
		return !r && !custom;
	return !strcmp(row_file(m, r), config_read_string(&gstate.config_user,
		player_skin_config_key(m->player), ""));
}
static bool row_usable(const struct skin_picker* m, int r) {
	return r >= 0 && r < skin_count(m) && !row_status(m, r)
		&& !row_in_use(m, r);
}

/* ---- layout (shared by drawing and the pointer: draw bounds == hit bounds)
 * The 640x480 design (bB-astra-skins) or the 640x240 pane design
 * (r7-skins-split) centred in the page, physical pixels. */
struct skin_layout {
	bool full;
	int rows;
	struct gutil_button_bounds safe, card, title, row[SKIN_ROWS_MAX], bar, box,
		use, back, tab[2];
	int saved_y;
};

static struct gutil_button_bounds bb(int x, int y, int w, int h) {
	return (struct gutil_button_bounds) {x, y, w, h};
}

static void skin_layout(bool solo, int x, int y, int w, int h,
						struct skin_layout* l) {
	*l = (struct skin_layout) {0};
	l->full = h >= 480;
	struct menu_rect safe = menu_safe_local(MENU_PANE_FULL, w, h);
	l->safe = bb(x + safe.x, y + safe.y, safe.w, safe.h);
	int ox = x + (w - 640) / 2;
	if(l->full) {
		int oy = y + (h - 480) / 2;
		l->rows = SKIN_ROWS_FULL;
		l->card = bb(ox + 52, oy + 62, 536, 342);
		l->title = bb(ox + 62, oy + 72, 516, 30);
		for(int k = 0; k < l->rows; k++)
			l->row[k] = bb(ox + 62, oy + 112 + k * 45, 300, 40);
		l->bar = bb(ox + 370, oy + 112, 10, 220);
		l->box = bb(ox + 390, oy + 112, 188, 192);
		l->saved_y = oy + 314;
		l->use = bb(ox + 62, oy + 352, 252, 40);
		l->back = bb(ox + 326, oy + 352, 252, 40);
		if(solo)
			for(int t = 0; t < 2; t++)
				l->tab[t] = bb(ox + 398 + t * 90, oy + 74, 86, 26);
		return;
	}
	/* Pane: rows 28..186, above the hint band (188..216 of the pane). */
	l->rows = SKIN_ROWS_PANE;
	l->card = bb(ox + 64, y + 28, 512, 158);
	l->title = bb(ox + 72, y + 32, 496, 20);
	for(int k = 0; k < l->rows; k++)
		l->row[k] = bb(ox + 76, y + 56 + k * 42, 304, 36);
	l->bar = bb(ox + 386, y + 56, 10, 120);
	l->box = bb(ox + 406, y + 56, 160, 104);
	l->saved_y = y + 164;
}

static bool hit(struct gutil_button_bounds b, float px, float py) {
	return b.width > 0 && gutil_button_hit(&b, px, py);
}

/* ---- the hint row (card 01 locked policy) -------------------------------- */
struct skin_hints {
	struct gutil_hint_row row;
	int leave;
};

static void skin_hints(const struct skin_picker* m,
					   const struct input_player_frame* f,
					   const struct skin_layout* l, struct skin_hints* out) {
	struct gutil_hint_item items[4];
	int n = 0;
	items[n++] = (struct gutil_hint_item) {{IB_GUI_UP}, 1, "Move", 1, false};
	/* No A hint when A does nothing (REDTEAM 7) or answers Back. */
	if(!m->on_back && row_usable(m, m->sel))
		items[n++] = (struct gutil_hint_item) {{IB_GUI_CLICK}, 1, "Use skin",
			3, false};
	if(m->solo)
		items[n++] = (struct gutil_hint_item) {{IB_GUI_PREVIOUS, IB_GUI_PAGE},
			2, "Player", 2, false};
	out->leave = n;
	items[n++] = (struct gutil_hint_item) {{IB_INVENTORY}, 1,
		m->solo ? "Back" : "Close", 0, true};
	if(!f || !gutil_hint_row_layout_locked(f, l->safe, !l->full,
			GUTIL_HINT_ALIGN_CENTRE, items, n, 1u, &out->row))
		out->row.count = 0;
	/* The row keeps `label` pointers: string literals, valid after return. */
}

/* ---- open / close -------------------------------------------------------- */

static void picker_select(struct skin_picker* m, int r, int rows) {
	int n = skin_count(m);
	m->sel = r < 0 ? 0 : r >= n ? n - 1 : r;
	if(m->sel < m->top)
		m->top = m->sel;
	if(m->sel >= m->top + rows)
		m->top = m->sel - rows + 1;
	if(m->top > n - rows)
		m->top = n - rows > 0 ? n - rows : 0;
	if(m->use_pending >= 0 && m->use_pending != m->sel)
		m->use_pending = -1; /* the player moved on before it could load */
}

static void picker_worn(struct skin_picker* m, int rows) {
	m->top = 0;
	int worn = 0;
	for(int r = 1; r < skin_count(m); r++)
		if(row_in_use(m, r))
			worn = r;
	picker_select(m, worn, rows);
}

static void picker_close(unsigned k) {
	struct skin_picker* m = &pickers[k];
	free(m->list);
	m->list = NULL;
	tex_player_skin_picker_free(k);
	m->open = false;
}

static bool picker_open(unsigned k, bool solo, unsigned player, int rows) {
	picker_close(k);
	struct skin_picker* m = &pickers[k];
	*m = (struct skin_picker) {.open = true, .solo = solo, .player = player,
		.preview_row = -1, .use_pending = -1, .rest = HIT_NONE,
		/* A pointer already on screen does not take the opening focus (the
		 * worn row) until it moves. */
		.focus = {.initialized = true}};
	if(screen_skins_available()) {
		m->list = malloc(sizeof(*m->list));
		char dir[128], extra[128];
		if(m->list) {
			const char* primary = tex_player_skin_dir(dir, sizeof(dir));
			const char* alt = tex_player_skin_extra_dir(extra, sizeof(extra));
			player_skin_scan(primary, m->list);
			if(alt && alt[0] && strcmp(alt, primary) != 0)
				player_skin_scan_merge(alt, m->list);
		}
	}
	picker_worn(m, rows);
	return true;
}

/* ---- use ------------------------------------------------------------------ */

/* Saved first (only on Use, per profile key), worn only once the file has
 * it; a failed write puts the whole config tree back and says so. */
static void picker_commit(unsigned k, struct skin_picker* m, int r) {
	JSON_Value* before = json_value_deep_copy(gstate.config_user.root);
	bool saved = before
		&& config_set_string(&gstate.config_user,
							 player_skin_config_key(m->player), row_file(m, r))
		&& config_save(&gstate.config_user, "config.json");
	if(!saved) {
		if(before) {
			json_value_free(gstate.config_user.root);
			gstate.config_user.root = before;
		}
		m->save_failed = true;
		fprintf(stderr, "[skin] could not save the choice\n");
		return;
	}
	json_value_free(before);
	if(r)
		tex_player_skin_take((int)m->player, player_skin_preview_slot(k));
	else
		tex_player_skin_load((int)m->player, NULL);
	m->preview_row = -1;
	audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
}

static void picker_use(unsigned k, struct skin_picker* m, int r) {
	m->save_failed = false;
	if(!row_usable(m, r))
		return;
	if(r && m->preview_row != r) {
		/* Its pixels are not decoded yet: the bounded preview decode (this
		 * frame or the next) finishes the Use. */
		m->use_pending = r;
		return;
	}
	picker_commit(k, m, r);
}

/* ---- the bounded decode step (update path, never render) ----------------- */
static void picker_decode(unsigned k, struct skin_picker* m, int rows) {
	if(!decode_token || !m->list || !screen_skins_available())
		return;
	if(m->retry_wait > 0) { /* after an allocation failure: later */
		m->retry_wait--;
		return;
	}
	int r = m->sel;
	if(r > 0 && !row_status(m, r) && !row_in_use(m, r) && m->preview_row != r) {
		decode_token = false;
		bool face = false;
		enum tex_skin_result res = tex_player_skin_preview(k,
			(unsigned)(r - 1), row_file(m, r), &face);
		if(face)
			m->faces |= 1u << (r - 1);
		else if(res != TEX_SKIN_BAD_FILE)
			m->retry_wait = SKIN_RETRY_FRAMES; /* the sheet: no memory */
		if(res == TEX_SKIN_NO_MEMORY) /* the preview slot too (R-UI07b N1) */
			m->retry_wait = SKIN_RETRY_FRAMES;
		if(res == TEX_SKIN_OK) {
			m->preview_row = r;
			if(m->use_pending == r) {
				m->use_pending = -1;
				picker_commit(k, m, r);
			}
		} else if(res == TEX_SKIN_NO_MEMORY) {
			/* The file is fine: the row stays usable, a pending Use stays
			 * pending, the preview is tried again later (P2-3). */
			m->preview_row = -1;
		} else {
			row_broken(m, r);
			m->preview_row = -1;
			m->use_pending = -1;
		}
		return;
	}
	for(int v = 0; v < rows && m->top + v < skin_count(m); v++) {
		int e = m->top + v - 1;
		if(e < 0 || m->list->e[e].status || (m->faces & (1u << e)))
			continue;
		decode_token = false;
		enum tex_skin_result res = tex_player_skin_face_load(k, (unsigned)e,
			m->list->e[e].file);
		if(res == TEX_SKIN_OK)
			m->faces |= 1u << e;
		else if(res == TEX_SKIN_NO_MEMORY)
			m->retry_wait = SKIN_RETRY_FRAMES; /* never "Can't use" (P2-3) */
		else
			row_broken(m, e + 1);
		return;
	}
}

/* ---- update (owner input only) ------------------------------------------- */

static void picker_player(struct skin_picker* m, unsigned p, int rows) {
	if(!m->solo || p == m->player)
		return;
	m->player = p;
	m->save_failed = false;
	m->use_pending = -1;
	audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
	picker_worn(m, rows);
}

static enum skins_owner_result
picker_update(unsigned k, const struct input_player_frame* f, int x, int y,
			  int w, int h, float dt) {
	struct skin_picker* m = &pickers[k];
	struct skin_layout l;
	skin_layout(m->solo, 0, 0, w, h, &l);
	float px, py, angle;
	m->pointer_available = input_owner_pointer(f, x, y, w, h, &px, &py, &angle);
	if(m->pointer_available) {
		m->pointer_x = px;
		m->pointer_y = py;
		m->pointer_angle = angle;
	}
	bool up = f->pressed[IB_GUI_UP], down = f->pressed[IB_GUI_DOWN];
	bool direction = up || down || f->pressed[IB_GUI_LEFT]
		|| f->pressed[IB_GUI_RIGHT];
	bool click = f->pressed[IB_GUI_CLICK];
	bool pointer_owns = gutil_menu_pointer_focus(&m->focus,
		m->pointer_available, px, py, direction);
	/* What the pointer is on: a list row, a button, a tab, or nothing
	 * (scroll bar, preview, card, the whole hint row: checklist case 3). */
	int target = HIT_NONE;
	if(m->pointer_available) {
		for(int v = 0; v < l.rows && m->top + v < skin_count(m); v++)
			if(hit(l.row[v], px, py))
				target = m->top + v;
		if(target == HIT_NONE) {
			if(hit(l.use, px, py))
				target = HIT_USE;
			else if(hit(l.back, px, py))
				target = HIT_BACK;
			else if(hit(l.tab[0], px, py))
				target = HIT_P1;
			else if(hit(l.tab[1], px, py))
				target = HIT_P2;
		}
	}
	int rested = m->pointer_was && m->pointer_available ? m->rest : HIT_NONE;
	bool pointer_edge = m->pointer_was != m->pointer_available;
	bool lost = m->pointer_was && !m->pointer_available;
	m->rest = target;
	m->pointer_was = m->pointer_available;
	if(lost) {
		/* Checklist case 4, the frame the pointer is lost: A, the D-pad and
		 * -/+ do nothing, and the highlight ends on the safe answer: Back on
		 * the solo page. A pane (r7-skins-split) has no Back widget -- Close
		 * is the B key only -- so there the highlight stays on its row (the
		 * row the pointer last showed; Use only changes a saved preference). */
		m->repeat = (struct gutil_menu_repeat) {0};
		if(m->solo)
			m->on_back = true;
		picker_decode(k, m, l.rows);
		return SKINS_OWNER_STAY;
	}
	/* Focus (= preview) follows a pointer that owns it; it never uses. */
	if(target >= 0 && target < HIT_USE && pointer_owns) {
		m->on_back = false;
		if(target != m->sel)
			picker_select(m, target, l.rows);
	}
	if(up || down) /* a fresh press always steps once */
		m->repeat = (struct gutil_menu_repeat) {0};
	int step = m->solo
		? gutil_menu_repeat_step(&m->repeat,
			(f->down[IB_GUI_DOWN] || down) - (f->down[IB_GUI_UP] || up), dt)
		: down - up;
	if(step && m->on_back)
		m->on_back = false; /* the first step brings the highlight back */
	else if(step)
		picker_select(m, m->sel + step, l.rows);
	if(click) {
		/* Every activation edge is consumed, whatever it did. */
		if(!pointer_edge && !direction) {
			if(!m->pointer_available) {
				if(m->on_back)
					return SKINS_OWNER_DONE;
				picker_use(k, m, m->sel);
			} else if(target != HIT_NONE && rested == target) {
				if(target == HIT_BACK)
					return SKINS_OWNER_DONE;
				m->on_back = false;
				if(target == HIT_P1 || target == HIT_P2)
					picker_player(m, target == HIT_P2, l.rows);
				else if(target == HIT_USE)
					picker_use(k, m, m->sel);
				else {
					picker_select(m, target, l.rows);
					picker_use(k, m, m->sel);
				}
			}
		}
	} else if(!direction) {
		if(m->solo && f->pressed[IB_GUI_PREVIOUS])
			picker_player(m, 0, l.rows);
		else if(m->solo && f->pressed[IB_GUI_PAGE])
			picker_player(m, 1, l.rows);
		if(f->pressed[IB_HOME] || f->pressed[IB_GUI_CLICK_ALT]
		   || f->pressed[IB_INVENTORY])
			return SKINS_OWNER_DONE;
	}
	picker_decode(k, m, l.rows);
	return SKINS_OWNER_STAY;
}

/* ---- drawing ------------------------------------------------------------- */

static void text_fit(int x, int y, const char* t, int room, uint8_t r,
					 uint8_t g, uint8_t b, bool shadow) {
	char fit[PLAYER_SKIN_NAME_CAP + 32];
	fep_text_fit(fit, sizeof(fit), t, SKIN_TEXT, room);
	gutil_text_rgb(x, y, fit, SKIN_TEXT, shadow, r, g, b);
}

static void text_centre(struct gutil_button_bounds b, int y, const char* t,
						uint8_t c) {
	char fit[PLAYER_SKIN_NAME_CAP + 32];
	fep_text_fit(fit, sizeof(fit), t, SKIN_TEXT, b.width - 8);
	gutil_text_rgb(b.x + (b.width - gutil_font_width(fit, SKIN_TEXT)) / 2, y,
				   fit, SKIN_TEXT, false, c, c, c);
}

static void solid(struct gutil_button_bounds b, uint8_t r, uint8_t g,
				  uint8_t bl, uint8_t a) {
	gfx_texture(false);
	gutil_texquad_col(b.x, b.y, 0, 0, 0, 0, b.width, b.height, r, g, bl, a);
	gfx_texture(true);
}

/* 8x8 face from a 64x32 skin texture (gfx_draw_quads UVs are 1/256 of the
 * texture: x*4, y*8): the pack's head + hat for Default, a sheet cell. */
static void face(int x, int y, int size, const struct skin_picker* m,
				 unsigned k, int r) {
	struct tex_gfx* sheet = tex_player_skin_faces(k);
	if(!r) {
		gfx_bind_texture(&texture_mob_char);
		gutil_texquad(x, y, 32, 64, 32, 64, size, size);
		gutil_texquad(x, y, 160, 64, 32, 64, size, size);
	} else if(sheet && (m->faces & (1u << (r - 1)))) {
		int c = r - 1;
		gfx_bind_texture(sheet);
		gutil_texquad(x, y, (c % PLAYER_SKIN_FACE_COLS) * 32,
					  (c / PLAYER_SKIN_FACE_COLS) * 64, 32, 64, size, size);
	} else
		solid(bb(x, y, size, size), row_status(m, r) ? 40 : 110,
			  row_status(m, r) ? 40 : 110, row_status(m, r) ? 40 : 110, 255);
}

/* Up to two lines of `t` inside the box, word-wrapped (bad-row reason). */
static void box_lines(struct gutil_button_bounds box, const char* t) {
	char line[2][96] = {{0}};
	int n = 0;
	for(const char* p = t; *p && n < 2;) {
		while(*p == ' ')
			p++;
		size_t len = 0, fit = 0;
		while(p[len]) {
			while(p[len] && p[len] != ' ')
				len++;
			char probe[96];
			snprintf(probe, sizeof(probe), "%.*s", (int)len, p);
			if(fit && gutil_font_width(probe, SKIN_TEXT) > box.width - 12)
				break;
			fit = len;
			while(p[len] == ' ')
				len++;
		}
		if(!fit)
			fit = len;
		snprintf(line[n++], sizeof(line[0]), "%.*s", (int)fit, p);
		p += fit;
	}
	int y0 = box.y + (box.height - n * (SKIN_TEXT + 4)) / 2;
	for(int i = 0; i < n; i++)
		text_centre(box, y0 + i * (SKIN_TEXT + 4), line[i], 0x30);
}

static void picker_render(unsigned k, const struct input_player_frame* f,
						  int x, int y, int w, int h) {
	struct skin_picker* m = &pickers[k];
	decode_token = true; /* one decode per drawn frame, both pickers */
	struct skin_layout l;
	skin_layout(m->solo, x, y, w, h, &l);
	gutil_light_card(&l.card);
	gutil_title_strip(&l.title, "Skins");
	int right = l.title.x + l.title.width - 3 * GFX_GUI_SCALE;
	int ty = l.title.y + (l.title.height - SKIN_TEXT) / 2;
	if(m->solo) {
		for(int t = 0; t < 2; t++) {
			/* The chosen player is the box's own light face with dark ink
			 * (the kit's open-tab look), never yellow: yellow is the ONE
			 * highlight (AUDIT-A "Skins": yellow outside the highlight). */
			const struct menu_material* mm = menu_material_get();
			bool on = m->player == (unsigned)t;
			if(on)
				solid(l.tab[t], mm->tab_open[0], mm->tab_open[1],
					  mm->tab_open[2], 255);
			const char* name = t ? "Player 2" : "Player 1";
			gutil_text_rgb(l.tab[t].x + (l.tab[t].width
				- gutil_font_width(name, SKIN_TEXT)) / 2, ty, name, SKIN_TEXT,
				!on, on ? mm->ink[0] : 0xFF, on ? mm->ink[1] : 0xFF,
				on ? mm->ink[2] : 0xFF);
		}
	} else {
		/* The owner, named in the strip (r7-skins-split). */
		const char* who = m->player ? "Player 2" : "Player 1";
		gutil_text_rgb(right - gutil_font_width(who, SKIN_TEXT), ty, who,
					   SKIN_TEXT, true, 0x55, 0xFF, 0xFF);
	}
	char name[PLAYER_SKIN_NAME_CAP];
	int face_size = l.row[0].height - 4 * (l.full ? 2 : 1);
	if(face_size > 32)
		face_size = 32;
	for(int v = 0; v < l.rows && m->top + v < skin_count(m); v++) {
		int r = m->top + v;
		struct gutil_button_bounds b = l.row[v];
		bool bad = row_status(m, r) != 0, focused = r == m->sel && !m->on_back;
		gutil_menu_row_draw(&b, "", !bad, focused);
		int fy = b.y + (b.height - face_size) / 2;
		face(b.x + 6, fy, face_size, m, k, r);
		player_skin_display_name(r ? row_file(m, r) : "Default", name,
								 sizeof(name));
		int tx = b.x + 12 + face_size, room = b.x + b.width - 6 - tx;
		bool worn = !bad && row_in_use(m, r);
		const char* tag = bad ? "Can't use" : worn ? "In use" : NULL;
		int tag_w = tag ? gutil_font_width(tag, SKIN_TEXT) : 0;
		/* [740c583 GuiButton]: 0xFFFFA0 focused, 0xE0E0E0, 0xA0A0A0 bad. */
		uint8_t ink = bad ? 0xA0 : focused ? 0xFF : 0xE0;
		text_fit(tx, b.y + (b.height - SKIN_TEXT) / 2, name,
				 room - (tag ? tag_w + 8 : 0), ink, ink,
				 focused && !bad ? 0xA0 : ink, true);
		if(tag)
			gutil_text_rgb(b.x + b.width - 6 - tag_w,
						   b.y + (b.height - SKIN_TEXT) / 2, tag, SKIN_TEXT,
						   true, bad ? 0xE0 : 0x55, bad ? 0xE0 : 0xFF,
						   bad ? 0xE0 : 0x55);
	}
	if(skin_count(m) == 1 && l.rows > 1) /* REDTEAM 11: say what to copy */
		box_lines(bb(l.row[1].x, l.row[1].y, l.row[1].width,
					 l.row[l.rows - 1].y + l.row[l.rows - 1].height
						 - l.row[1].y),
				  "Put 64 by 32 PNG skins in skins/ or CavEX/skins/.");
	if(skin_count(m) > l.rows) { /* scroll bar: not a pointer target */
		solid(l.bar, 0, 0, 0, 120);
		int bh = l.bar.height * l.rows / skin_count(m);
		solid(bb(l.bar.x, l.bar.y + (l.bar.height - bh) * m->top
					/ (skin_count(m) - l.rows), l.bar.width, bh),
			  0xE6, 0xE6, 0xE6, 255);
	}
	solid(l.box, 0x8B, 0x8B, 0x8B, 255);
	bool bad = row_status(m, m->sel) != 0;
	int preview = player_skin_preview_slot(k);
	int slot = !m->sel ? PLAYER_SKIN_SLOT_PACK
		: row_in_use(m, m->sel) ? (int)m->player : preview;
	if(bad)
		box_lines(l.box, player_skin_reason(
			(enum player_skin_status)row_status(m, m->sel)));
#ifdef GFX_3D_ELEMENTS
	else if(slot != preview || m->preview_row == m->sel) {
		float scale = 3.25F * (float)l.box.height / 112.0F * 0.5F;
		mat4 view;
		glm_translate_make(view, (vec3) {l.box.x + l.box.width / 2,
			l.box.y + l.box.height * 50 / 112, 0});
		glm_scale(view, (vec3) {scale, -scale, 1});
		glm_translate(view, (vec3) {0, 10, 0});
		gfx_depth_range(0.1F, 0.2F);
		gfx_write_buffers(true, true, true);
		render_model_player(view, 0, 0, 0, 0, NULL, NULL, NULL, NULL, NULL,
							tex_player_skin(slot));
		gfx_write_buffers(true, false, false);
		gfx_depth_range(0.0F, 1.0F);
		gfx_matrix_modelview(GLM_MAT4_IDENTITY);
	}
#endif
	struct gutil_button_bounds under = bb(l.box.x - 8, l.saved_y, l.box.width + 16,
										  SKIN_TEXT);
	if(m->save_failed)
		gutil_text_rgb(under.x + (under.width
			- gutil_font_width("Could not save", SKIN_TEXT)) / 2, under.y,
			"Could not save", SKIN_TEXT, true, 0xFF, 0x60, 0x60);
	else
		/* on the card itself: the pack's ink (the bad-row reason above sits
		 * on the preview well's own fixed grey and keeps its dark word) */
		gutil_text_rgb(under.x + (under.width
			- gutil_font_width("Saved on this Wii", SKIN_TEXT)) / 2, under.y,
			"Saved on this Wii", SKIN_TEXT, false, GUTIL_INK_RGB);
	if(l.use.width) {
		gutil_menu_row_draw(&l.use, "Use skin", row_usable(m, m->sel), false);
		gutil_menu_row_draw(&l.back, "Back", true, m->on_back);
	}
	struct skin_hints hints;
	skin_hints(m, f, &l, &hints);
	if(hints.row.count)
		gutil_hint_row_draw(&hints.row);
	if(m->pointer_available) {
		int size = 48 * GFX_GUI_SCALE;
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(m->pointer_x + x, m->pointer_y + y,
							 glm_rad(m->pointer_angle), 0, 0, 256, 256, size,
							 size);
	}
}

/* ---- the owner's picker in a split pane (local_pause) -------------------- */

bool screen_skins_owner_open(unsigned owner) {
	if(owner >= PLAYER_SKIN_PICKERS || !screen_skins_available())
		return false;
	return picker_open(owner, false, owner, SKIN_ROWS_PANE);
}

void screen_skins_owner_close(unsigned owner) {
	/* Forced or not: frees whatever the owner's pane picker holds. The solo
	 * page closes its own picker when it is left. */
	if(owner < PLAYER_SKIN_PICKERS && !pickers[owner].solo)
		picker_close(owner);
}

void screen_skins_owner_teardown(unsigned owner) {
	if(owner >= PLAYER_SKIN_PICKERS || !pickers[owner].open)
		return;
	/* A pane picker always goes; the solo page's picker goes once its page
	 * is no longer on screen (the world reset moved the screen first). */
	if(pickers[owner].solo && gstate.players[0].current_screen == &screen_skins)
		return;
	picker_close(owner);
	pickers[owner].solo = false;
}

bool screen_skins_owner_active(unsigned owner) {
	return owner < PLAYER_SKIN_PICKERS && pickers[owner].open
		&& !pickers[owner].solo;
}

enum skins_owner_result
screen_skins_owner_update(unsigned owner, const struct input_player_frame* f,
						  int x, int y, int width, int height) {
	if(!screen_skins_owner_active(owner))
		return SKINS_OWNER_STAY;
	/* (r2) The owner's controller is gone: Close (writes nothing, frees). */
	if(!f || !f->connected)
		return SKINS_OWNER_DONE;
	/* The pane's rows follow their own height (3 rows at 240). */
	return picker_update(owner, f, x, y, width, height, 0.0F);
}

void screen_skins_owner_render(unsigned owner,
							   const struct input_player_frame* f, int x,
							   int y, int width, int height) {
	if(!screen_skins_owner_active(owner) || width <= 0 || height <= 0)
		return;
	picker_render(owner, f, x, y, width, height);
}

/* ---- the full-screen page (Options; Player 1 / Player 2 switch) ---------- */

static void skins_leave(bool sound) {
	if(sound)
		audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
	picker_close(0);
	pickers[0].solo = false;
	screen_set(skins_return);
}

static void screen_skins_reset(struct screen* s, int width, int height) {
	(void)width;
	s->render_world = skins_return == &screen_options && screen_options_from_pause();
	input_pointer_enable(true);
	for(unsigned k = 0; k < PLAYER_SKIN_PICKERS; k++)
		picker_close(k); /* no pane picker survives into the solo page */
	picker_open(0, true, 0, height >= 480 ? SKIN_ROWS_FULL : SKIN_ROWS_PANE);
}

/* The global screens read Player 1 through input_pressed / input_pointer;
 * the picker takes an owner frame. Same buttons, one adapter (as the
 * full-screen Controls page does). */
static void skins_frame(struct input_player_frame* f) {
	static const enum input_button used[] = {IB_GUI_UP, IB_GUI_DOWN,
		IB_GUI_LEFT, IB_GUI_RIGHT, IB_GUI_CLICK, IB_GUI_CLICK_ALT, IB_HOME,
		IB_INVENTORY, IB_GUI_PREVIOUS, IB_GUI_PAGE};
	input_prompt_frame(0, f);
	/* Player 1's real link when a device owns the seat (a lost controller
	 * closes the page, r2); a PC keyboard owns none and is always there. */
	if(!input_player_frame(0))
		f->connected = true;
	memset(f->pressed, 0, sizeof(f->pressed));
	memset(f->down, 0, sizeof(f->down));
	for(size_t k = 0; k < sizeof(used) / sizeof(used[0]); k++) {
		f->pressed[used[k]] = input_pressed(used[k]);
		f->down[used[k]] = input_held(used[k]);
	}
	f->pointer_normalized = false;
	f->pointer_valid = input_pointer(&f->pointer_x, &f->pointer_y,
									 &f->pointer_angle);
}

/* 1 = left with Back, 2 = the controller is gone (closed, nothing written,
 * no sound), 0 = stays. */
static int skins_solo_step(const struct input_player_frame* f, int w, int h,
						   float dt) {
	if(!pickers[0].open || !pickers[0].solo)
		return 0;
	if(!f->connected)
		return 2;
	return picker_update(0, f, 0, 0, w, h, dt) == SKINS_OWNER_DONE;
}

static void skins_solo_update(const struct input_player_frame* f, float dt) {
	int done = skins_solo_step(f, gfx_width(), gfx_height(), dt);
	if(done)
		skins_leave(done == 1);
}

static void screen_skins_update(struct screen* s, float dt) {
	(void)s;
	struct input_player_frame f;
	skins_frame(&f);
	skins_solo_update(&f, dt);
}

static void screen_skins_render2D(struct screen* s, int width, int height) {
	if(s->render_world)
		fep_fill(fep_rect(0, 0, width, height), 0, 0, 0, 160);
	else if(!fep_backdrop(width, height, FEP_BACKDROP_WASH_MENU))
		gutil_bg();
	if(!pickers[0].open)
		return;
	struct input_player_frame prompts;
	input_prompt_frame(0, &prompts);
	picker_render(0, &prompts, 0, 0, width, height);
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* Test hooks (test_ui_lock_skin_picker): the solo page driven by a given
 * frame, the decode budget a drawn frame refills, the state, the layout. */
void screen_skins_test_solo_open(void) {
	skins_return = &screen_options;
	for(unsigned k = 0; k < PLAYER_SKIN_PICKERS; k++)
		picker_close(k);
	picker_open(0, true, 0, SKIN_ROWS_FULL);
}
bool screen_skins_test_solo_update(const struct input_player_frame* f) {
	bool done = skins_solo_step(f, 640, 480, 1.0F / 60.0F) != 0;
	if(done) {
		picker_close(0);
		pickers[0].solo = false;
	}
	return done;
}
void screen_skins_test_frame_drawn(void) { decode_token = true; }
struct skins_test_state {
	bool open, solo, save_failed;
	unsigned player, count, faces;
	int sel, top, preview_row, use_pending;
	bool in_use, usable;
	int status;
	bool pointer_available;
	uint32_t bad; /* bit e: list entry e is marked unusable */
};
bool screen_skins_test_state(unsigned k, struct skins_test_state* out) {
	if(k >= PLAYER_SKIN_PICKERS || !out)
		return false;
	const struct skin_picker* m = &pickers[k];
	*out = (struct skins_test_state) {.open = m->open, .solo = m->solo,
		.save_failed = m->save_failed, .player = m->player,
		.count = (unsigned)skin_count(m), .faces = m->faces, .sel = m->sel,
		.top = m->top, .preview_row = m->preview_row,
		.use_pending = m->use_pending,
		.pointer_available = m->pointer_available};
	for(unsigned e = 0; m->list && e < m->list->count; e++)
		if(m->list->e[e].status)
			out->bad |= 1u << e;
	if(m->open) {
		out->in_use = row_in_use(m, m->sel);
		out->usable = row_usable(m, m->sel);
		out->status = row_status(m, m->sel);
	}
	return m->open;
}
/* The Close/Back cell of the hint row, as picker k lays it out for frame f
 * on a page at (x, y, w, h); false when the row draws no such cell. */
bool screen_skins_test_leave_cell(unsigned k, const struct input_player_frame* f,
								  int x, int y, int w, int h,
								  struct gutil_button_bounds* out) {
	if(k >= PLAYER_SKIN_PICKERS || !out)
		return false;
	struct skin_layout l;
	skin_layout(pickers[k].solo, x, y, w, h, &l);
	struct skin_hints hints;
	skin_hints(&pickers[k], f, &l, &hints);
	for(int c = 0; c < hints.row.count; c++)
		if(hints.row.cells[c].item == hints.leave) {
			*out = hints.row.cells[c].rect;
			return true;
		}
	return false;
}
/* Target rects at page origin (x, y): 0..rows-1 rows, then HIT_USE.. as
 * enumerated above (16 Use, 17 Back, 18 P1 tab, 19 P2 tab). */
bool screen_skins_test_layout(bool solo, int x, int y, int w, int h,
							  struct gutil_button_bounds* safe,
							  struct gutil_button_bounds* card,
							  struct gutil_button_bounds* targets, int* rows) {
	struct skin_layout l;
	skin_layout(solo, x, y, w, h, &l);
	if(safe)
		*safe = l.safe;
	if(card)
		*card = l.card;
	if(rows)
		*rows = l.rows;
	if(targets) {
		for(int v = 0; v < SKIN_ROWS_MAX; v++)
			targets[v] = v < l.rows ? l.row[v] : bb(0, 0, 0, 0);
		targets[SKIN_ROWS_MAX + 0] = l.use;
		targets[SKIN_ROWS_MAX + 1] = l.back;
		targets[SKIN_ROWS_MAX + 2] = l.tab[0];
		targets[SKIN_ROWS_MAX + 3] = l.tab[1];
		targets[SKIN_ROWS_MAX + 4] = l.box;
		targets[SKIN_ROWS_MAX + 5] = l.bar;
	}
	return true;
}
#endif

struct screen screen_skins = {
	.reset = screen_skins_reset,
	.update = screen_skins_update,
	.render2D = screen_skins_render2D,
	.render3D = NULL,
	.render_world = false,
};
