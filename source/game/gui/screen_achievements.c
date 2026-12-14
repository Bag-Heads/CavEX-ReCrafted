/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../block/blocks.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/render_block.h"
#include "../../graphics/render_item.h"
#include "../../graphics/texture_atlas.h"
#include "../../item/items.h"
#include "../../platform/gfx.h"
#include "../../platform/input_glyph.h"
#include "../../platform/menu_sound.h"
#include "../../platform/time.h"
#include "../achievements/achievements_api.h"
#include "../game_state.h"
#include "r20_paint.h"
#include "screen_achievements.h"

static struct achievements_board boards[CW_ACH_SLOT_COUNT];
static bool gray_refresh = true;
static const int branches[4][6]
	= {{0, 1, 2}, {3, 4, 5, 9, 10, 11}, {6, 7, 8}, {12, 13, 14, 15}};
static const int branch_count[4] = {3, 6, 3, 4};
static const char* branch_names[] = {"Basics", "Mining", "Farming", "Combat"};
static const char* names[]
	= {"Taking Inventory",	 "Getting Wood",   "Benchmarking",
	   "Time to Mine!",		 "Hot Topic",	   "Acquire Hardware",
	   "Time to Farm!",		 "Bake Bread",	   "The Lie",
	   "Getting an Upgrade", "Delicious Fish", "On A Rail",
	   "Time to Strike!",	 "Monster Hunter", "Cow Tipper",
	   "When Pigs Fly"};
/* Approved controller-readable copy. The trigger/parent/icon comes ONLY
 * from achievements_get; these strings do not implement unlock logic. */
static const char* instructions[]
	= {"Open your inventory.",
	   "Pick up a log.",
	   "Craft a workbench.",
	   "Craft a wooden pickaxe.",
	   "Craft a furnace.",
	   "Smelt an iron ingot.",
	   "Craft a wooden hoe.",
	   "Bake bread.",
	   "Craft a cake.",
	   "Craft a better pickaxe.",
	   "Cook a fish.",
	   "Ride a minecart at least 1 km from where you started.",
	   "Craft a wooden sword.",
	   "Kill a monster.",
	   "Pick up leather.",
	   "Ride a pig off a cliff."};

struct achievements_board* screen_achievements_owner(unsigned owner) {
	return owner < CW_ACH_SLOT_COUNT ? &boards[owner] : NULL;
}
int screen_achievements_tab_count(int tab) {
	return tab >= 0 && tab < 4 ? branch_count[tab] : 0;
}
int screen_achievements_tab_id(int tab, int row) {
	return row >= 0 && row < screen_achievements_tab_count(tab) ?
		branches[tab][row] :
		-1;
}
int screen_achievements_tab_of(int id) {
	for(int t = 0; t < 4; t++)
		for(int i = 0; i < branch_count[t]; i++)
			if(branches[t][i] == id)
				return t;
	return -1;
}
const char* screen_achievements_tab_name(int tab) {
	return tab >= 0 && tab < 4 ? branch_names[tab] : "";
}
const char* screen_achievements_name(int id) {
	return id >= 0 && id < 16 ? names[id] : "";
}
int screen_achievements_ribbon_first(int id) {
	return id < 3 ? 0 : id > 12 ? 9 : id - 3;
}

void screen_achievements_read(unsigned owner, struct achievements_data* d) {
	if(!d)
		return;
	*d = (struct achievements_data) {.state = ACHIEVEMENTS_UNAVAILABLE,
									 .earned = -1};
	struct ach_status st;
	bool status
		= owner < CW_ACH_SLOT_COUNT && achievements_status((uint8_t)owner, &st);
	enum ach_init_status init = achievements_init_status();
	const char* error = "Achievements unavailable for this player.";
	if(init != ACH_INIT_OK && init != ACH_INIT_NEVER_RUN) {
		d->state = ACHIEVEMENTS_ERROR;
		error = "Achievements could not load. Back or Retry.";
	} else if(status && st.closing) {
		d->state = ACHIEVEMENTS_LOADING;
		error = "Loading achievements...";
	} else if(status && st.bound) {
		if(st.load == STATS_LOAD_CORRUPT
		   || st.load == STATS_LOAD_UNSUPPORTED_VERSION
		   || st.load == STATS_LOAD_BAD_ARG) {
			d->state = ACHIEVEMENTS_ERROR;
			error = st.load == STATS_LOAD_UNSUPPORTED_VERSION ?
				"Progress needs a newer version. Back or Retry." :
				"Progress could not be read. Back or Retry.";
		} else {
			d->state = ACHIEVEMENTS_READY;
			d->earned = 0;
			for(int id = 0; id < 16; id++) {
				struct ach_desc row;
				if(!achievements_get((uint8_t)owner, id, &row)
				   || row.parent < -1 || row.parent >= 16) {
					d->state = ACHIEVEMENTS_ERROR;
					d->earned = -1;
					error = "Progress query failed. Back or Retry.";
					break;
				}
				d->rows[id] = (struct achievements_row) {
					row.icon_item, row.parent, row.special, row.unlocked,
					row.can_unlock};
				d->earned += row.unlocked;
			}
			if(d->state == ACHIEVEMENTS_READY) {
				error = st.progress_incomplete ?
					"Some progress was lost." :
					st.last_save_error != STATS_SAVE_OK ?
					"Progress could not be saved." :
					"";
				/* Preserve the known count, but surface module warnings instead
				 * of silently rendering an apparently healthy progress board.
				 */
				if(*error)
					d->state = ACHIEVEMENTS_ERROR;
			}
		}
	}
	snprintf(d->message, sizeof d->message, "%s", error);
}
enum achievement_visual_state
screen_achievements_state(const struct achievements_data* d, int id) {
	if(!d || d->state != ACHIEVEMENTS_READY || id < 0 || id >= 16)
		return ACHIEVEMENT_UNKNOWN;
	return d->rows[id].unlocked ? ACHIEVEMENT_EARNED :
		d->rows[id].can_unlock	? ACHIEVEMENT_AVAILABLE :
								  ACHIEVEMENT_LOCKED;
}

void screen_achievements_open(struct achievements_board* b, unsigned owner) {
	if(!b || owner >= CW_ACH_SLOT_COUNT)
		return;
	struct ach_status st;
	if(achievements_status((uint8_t)owner, &st) && st.bound) {
		if(b->profile[0] && strcmp(b->profile, st.profile_id))
			b->visited = false;
		snprintf(b->profile, sizeof b->profile, "%s", st.profile_id);
	}
	if(!b->visited || b->owner != owner || b->selected < 0 || b->selected >= 16)
		b->selected = 0;
	gray_refresh = true;
	b->owner = (uint8_t)owner;
	b->visited = b->open = true;
	b->depth = 0;
	b->detail = false;
	b->back_focus = false;
	b->list_first = 0;
	b->pointer_available = false;
	b->pointer_target = -1;
	b->focus = (struct gutil_menu_focus) {.initialized = true};
	b->origin = GUTIL_MENU_ORIGIN_DEFAULT;
	audio_menu_event(MENU_SOUND_SECTION, time_get());
}

void screen_achievements_layout(struct achievements_layout* l, int x, int y,
								int w, int h) {
	screen_achievements_layout_pane(l, h < 480 ? MENU_PANE_TOP : MENU_PANE_FULL,
									x, y, w, h);
}
/* The pane a board is drawn in: the whole frame, or its owner's half. */
static enum menu_pane board_pane(const struct achievements_board* b, int h) {
	return h >= 480 ? MENU_PANE_FULL
		: b->owner == 0 ? MENU_PANE_TOP : MENU_PANE_BOTTOM;
}
void screen_achievements_layout_pane(struct achievements_layout* l,
									 enum menu_pane pane, int x, int y, int w,
									 int h) {
	if(!l)
		return;
	*l = (struct achievements_layout) {.split = h < 480, .view = {x, y, w, h}};
	l->pane = l->split ? (pane == MENU_PANE_BOTTOM ? MENU_PANE_BOTTOM
												  : MENU_PANE_TOP)
					   : MENU_PANE_FULL;
	l->list_rows = l->split ? ACHIEVEMENTS_PANE_ROWS : ACHIEVEMENTS_LIST_ROWS;
	int pw = w >= 854 ? 720 : 576, px = x + (w - pw) / 2;
	int lw = w >= 854 ? 340 : 300;
	l->panel = (struct menu_rect) {px, y + (l->split ? 12 : 24), pw,
								   l->split ? 216 : 432};
	l->header = (struct menu_rect) {px + 16, y + (l->split ? 12 : 40), pw - 32,
									l->split ? 24 : 28};
	l->legend
		= (struct menu_rect) {px + 16, y + (l->split ? 180 : 404), pw - 32, 44};
	/* Footer positions reserve an independently hittable Requirement and Back.
	 */
	l->requirement = (struct menu_rect) {
		x + (w >= 854 ? (l->split ? 351 : 361) : 254), l->legend.y, 184, 44};
	l->back = (struct menu_rect) {
		x + (w >= 854 ? (l->split ? 682 : 691) : (l->split ? 503 : 512)),
		l->legend.y, 80, 44};
	if(l->split) {
		/* UI-HANDSON idea A (screen_achievements.h): the r20 screen at pane
		 * size, in the 640 design frame at ox, rows from the pane base. */
		static const int tab_w[4] = {98, 90, 110, 102};
		int ox = x + menu_frame_ox(w), tx = ox + 52;
		int b = y + menu_pane_base(l->pane);
		(void)px;
		(void)pw;
		(void)lw;
		for(int i = 0; i < 4; i++) {
			l->tabs[i] = (struct menu_rect) {tx, b, tab_w[i], 28};
			tx += tab_w[i] + 2;
		}
		l->panel = (struct menu_rect) {ox + 42, b + 28, 556, 144};
		l->header = (struct menu_rect) {ox + 54, b + 36, 532, 24};
		for(int i = 0; i < ACHIEVEMENTS_PANE_ROWS; i++)
			l->rows[i] = (struct menu_rect) {ox + 56, b + 64 + 34 * i, 270, 32};
		l->scroll = (struct menu_rect) {ox + 328, b + 64, 6, 100};
		l->detail = (struct menu_rect) {ox + 336, b + 64, 248, 100};
		l->title = (struct menu_rect) {ox + 346, b + 72, 228, 16};
		l->legend = (struct menu_rect) {0, 0, 0, 0};
		/* Back / Retry hint cells: set from the drawn hint row. */
		l->requirement = l->back = (struct menu_rect) {0, 0, 0, 0};
	} else {
		/* r20 "achievements" (DESIGN-BUILD 11-22, r20-fable-achievements.png):
		 * the box {42,58,556,296} in the 640x480 design frame at ox (0 on a
		 * 640 wide frame, 81 on the 802 wide one); nothing is stretched. Four
		 * joined tabs stand on the box (rows 24..57); title strip; a list of
		 * four 270x44 rows, pitch 48; the detail well; Back in the box. The
		 * hint row is under the box and the hearts + hotbar (row 363 down)
		 * stay clear. No "<" ">" chips and no list header (the picture). */
		static const int tab_w[4] = {98, 90, 110, 102};
		int ox = x + menu_frame_ox(w), tx = ox + 52;
		(void)px;
		(void)pw;
		(void)lw;
		l->panel = (struct menu_rect) {ox + 42, y + 58, 556, 296};
		l->header = (struct menu_rect) {ox + 54, y + 70, 532, 30};
		for(int i = 0; i < 4; i++) {
			l->tabs[i] = (struct menu_rect) {tx, y + 24, tab_w[i], 34};
			tx += tab_w[i] + 2;
		}
		for(int i = 0; i < ACHIEVEMENTS_LIST_ROWS; i++)
			l->rows[i] = (struct menu_rect) {ox + 56, y + 110 + 48 * i, 270, 44};
		l->scroll = (struct menu_rect) {ox + 328, y + 110, 6, 188};
		l->detail = (struct menu_rect) {ox + 336, y + 110, 248, 188};
		l->title = (struct menu_rect) {ox + 348, y + 122, 224, 16};
		l->howto = (struct menu_rect) {ox + 348, y + 180, 224, 60};
		l->
			requires
		= (struct menu_rect) {ox + 348, y + 224, 224, 40};
		l->tab_count = (struct menu_rect) {ox + 348, y + 266, 224, 14};
		l->back_button = (struct menu_rect) {ox + 56, y + 300, 528, 40};
		l->legend = (struct menu_rect) {ox + 42, y + 430, 556, 24};
		/* Requirement / Back hint cells: set from the drawn hint row. */
		l->requirement = l->back = (struct menu_rect) {0, 0, 0, 0};
	}
}

/* r20 full screen: the row of `id` in its tab. */
static int tab_row_of(int id) {
	int tab = screen_achievements_tab_of(id), row = 0;
	if(tab < 0)
		return 0;
	while(row < branch_count[tab] && branches[tab][row] != id)
		row++;
	return row;
}
static int list_first_of(const struct achievements_board* b, int rows) {
	if(!b || b->selected < 0 || b->selected >= 16)
		return 0;
	int tab = screen_achievements_tab_of(b->selected);
	int row = tab_row_of(b->selected), first = b->list_first;
	int last = branch_count[tab] - rows;
	if(first > row)
		first = row;
	if(first < row - (rows - 1))
		first = row - (rows - 1);
	if(first > last)
		first = last;
	return first < 0 ? 0 : first;
}
int screen_achievements_list_first(const struct achievements_board* b) {
	return list_first_of(b, ACHIEVEMENTS_LIST_ROWS);
}

struct achievements_glyphs
screen_achievements_glyphs(const struct input_player_frame* f) {
	struct achievements_glyphs g = {-1, -1, -1, -1, -1};
	if(f)
		g = (struct achievements_glyphs) {
			f->glyphs[IB_GUI_UP], f->glyphs[IB_GUI_CLICK],
			f->glyphs[IB_INVENTORY], f->glyphs[IB_GUI_PREVIOUS],
			f->glyphs[IB_GUI_PAGE]};
	return g;
}
/* The centred hint row in the board's view (controller UI redesign 10-31,
 * A1 helper): Browse / Requirement (Retry) / Back. Its Requirement and Back
 * cells are also the pointer targets, so what is hit is what is drawn. */
enum { ACH_ROW_BROWSE, ACH_ROW_MID, ACH_ROW_BACK };
static bool achievements_row(const struct input_player_frame* f,
							 const struct achievements_layout* l, bool ready,
							 struct gutil_hint_row* row) {
	const struct gutil_hint_item items[] = {
		{{IB_GUI_UP}, 1, "Browse", 0, false},
		{{IB_GUI_CLICK}, 1, ready ? "Requirement" : "Retry", 1, false},
		{{IB_INVENTORY}, 1, "Back", 2, true}};
	if(!f) {
		memset(row, 0, sizeof *row);
		return false;
	}
	{
		/* r20, full screen AND (UI-HANDSON idea A) a split pane: Move / Tab
		 * / Back (the picture's row, the locked hint policy, style B, in
		 * the pane's own safe rectangle); while the board cannot be read:
		 * Retry / Back. Item ids keep ACH_ROW_MID (Retry) and ACH_ROW_BACK. */
		const struct gutil_hint_item full[] = {
			{{IB_GUI_UP}, 1, "Move", 1, false},
			{{IB_GUI_PREVIOUS, IB_GUI_PAGE}, 2, "Tab", 2, false},
			{{IB_INVENTORY}, 1, "Back", 0, true}};
		struct menu_rect safe = menu_safe_local(l->pane, l->view.w, l->view.h);
		struct gutil_button_bounds in = {l->view.x + safe.x,
										 l->view.y + safe.y, safe.w, safe.h};
		if(ready)
			return gutil_hint_row_layout_locked(f, in, l->split,
												GUTIL_HINT_ALIGN_CENTRE, full,
												3, 1u /* Move */, row);
		return gutil_hint_row_layout_locked(f, in, l->split,
											GUTIL_HINT_ALIGN_CENTRE, items + 1,
											2, 0u, row);
	}
}
static struct menu_rect achievements_row_cell(const struct gutil_hint_row* row,
											  int item) {
	for(int k = 0; k < row->count; k++)
		if(row->cells[k].item == item) {
			struct gutil_button_bounds r = row->cells[k].rect;
			return (struct menu_rect) {r.x, r.y, r.width, r.height};
		}
	return (struct menu_rect) {0, 0, 0, 0};
}
static bool hit(struct menu_rect r, float x, float y) {
	struct gutil_button_bounds bounds = {r.x, r.y, r.w, r.h};
	return r.w > 0 && gutil_button_hit(&bounds, x, y);
}
static void select_id(struct achievements_board* b, int id,
					  enum menu_sound_event cue) {
	if(id < 0 || id >= 16 || b->selected == id)
		return;
	if(screen_achievements_tab_of(id) != screen_achievements_tab_of(b->selected))
		b->list_first = 0;
	b->selected = id;
	b->detail = false;
	b->back_focus = false;
	audio_menu_event(cue, time_get());
}
enum {
	TARGET_REQUIREMENT = 16,
	TARGET_BACK,
	TARGET_PREV,
	TARGET_NEXT,
	TARGET_TAB0,
	TARGET_RETRY = 24,
	TARGET_BACK_BUTTON /* r20 full screen: the Back button in the box */
};

enum achievements_action
screen_achievements_update_owned(struct achievements_board* b,
								 const struct input_player_frame* f, int x,
								 int y, int w, int h) {
	if(!b || !b->open || !f || !f->connected || b->selected < 0
	   || b->selected >= 16)
		return ACHIEVEMENTS_NONE;
	/* Resume outranks the child stack and never awards or changes pause state.
	 */
	if(f->pressed[IB_HOME]) {
		b->open = false;
		return ACHIEVEMENTS_RESUME;
	}
	if(f->pressed[IB_INVENTORY] || f->pressed[IB_GUI_CLICK_ALT]) {
		audio_menu_event(MENU_SOUND_BACK, time_get());
		if(b->depth) {
			b->selected = b->stack[--b->depth];
			b->detail = b->stack_detail[b->depth];
			return ACHIEVEMENTS_NONE;
		}
		b->open = false;
		return ACHIEVEMENTS_BACK;
	}
	struct achievements_layout l;
	screen_achievements_layout_pane(&l, board_pane(b, h), x, y, w, h);
	struct achievements_data d;
	screen_achievements_read(b->owner, &d);
	{
		/* Pointer targets = the hint row's drawn cells (10-31). */
		bool ready = d.state == ACHIEVEMENTS_READY;
		struct gutil_hint_row hint_row;
		(void)achievements_row(f, &l, ready, &hint_row);
		l.requirement = achievements_row_cell(&hint_row, ready ? ACH_ROW_MID : 0);
		l.back = achievements_row_cell(&hint_row, ready ? ACH_ROW_BACK : 1);
		/* r20, ready: the middle cell is "Tab", not a target. */
		if(ready)
			l.requirement = (struct menu_rect) {0, 0, 0, 0};
	}
	int tab = screen_achievements_tab_of(b->selected), row = 0;
	while(row < branch_count[tab] && branches[tab][row] != b->selected)
		row++;
	/* r20: keep the selected row inside the list window (4 rows, 3 in a
	 * pane). */
	int first = list_first_of(b, l.list_rows);
	b->list_first = first;
	bool direction = f->pressed[IB_GUI_UP] || f->pressed[IB_GUI_DOWN]
		|| f->pressed[IB_GUI_LEFT] || f->pressed[IB_GUI_RIGHT]
		|| f->pressed[IB_GUI_PREVIOUS] || f->pressed[IB_GUI_PAGE];
	float px, py, a;
	b->pointer_available = input_owner_pointer(f, x, y, w, h, &px, &py, &a);
	/* Store absolute coordinates: shared renderer and hit rectangles have the
	 * viewport offset already applied, including the second player's 240px. */
	px += x;
	py += y;
	b->pointer_x = px;
	b->pointer_y = py;
	b->pointer_angle = a;
	bool pointer_owns = gutil_menu_pointer_focus(
		&b->focus, b->pointer_available, px, py, direction);
	int target = -1;
	if(b->pointer_available) {
		if(d.state == ACHIEVEMENTS_READY) {
			{
				/* r20: the drawn rows (the window from `first`) and the tabs. */
				for(int i = 0; i < l.list_rows
					&& first + i < branch_count[tab];
					i++)
					if(hit(l.rows[i], px, py))
						target = branches[tab][first + i];
				/* a tab's hit rectangle is its drawn FACE (lane 3 review r1):
				 * the kit paints a closed tab GUTIL_WORD_TAB_DROP rows lower, so
				 * the empty rows above it open nothing; the open tab keeps
				 * its whole rectangle (the kit's own rule: gutil_tab_face) */
				for(int i = 0; i < 4; i++) {
					/* round 3: the painted face -- the open tab's join rows
					 * included, the notched top corners excluded */
					struct gutil_button_bounds f0 = gutil_word_tab_face(
						(struct gutil_button_bounds) {l.tabs[i].x, l.tabs[i].y,
							l.tabs[i].w, l.tabs[i].h}, i == tab);
					if(gutil_tab_face_hit(f0, px, py))
						target = TARGET_TAB0 + i;
				}
			}
			if(hit(l.requirement, px, py))
				target = TARGET_REQUIREMENT;
		} else if(hit(l.requirement, px, py))
			target = TARGET_RETRY;
		if(hit(l.back, px, py))
			target = TARGET_BACK;
		if(!l.split && hit(l.back_button, px, py))
			target = TARGET_BACK_BUTTON;
	}
	b->pointer_target = target;
	if(pointer_owns && target >= 0) {
		b->origin = GUTIL_MENU_ORIGIN_POINTER;
		if(target < 16)
			select_id(b, target, MENU_SOUND_FOCUS);
		b->detail = target == TARGET_REQUIREMENT;
		if(!l.split && b->back_focus != (target == TARGET_BACK_BUTTON)) {
			b->back_focus = target == TARGET_BACK_BUTTON;
			if(b->back_focus)
				audio_menu_event(MENU_SOUND_FOCUS, time_get());
		}
	}
	if(direction) {
		b->origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
		if(d.state == ACHIEVEMENTS_READY) {
			if(f->pressed[IB_GUI_PREVIOUS] && tab > 0)
				select_id(b, branches[tab - 1][0], MENU_SOUND_SECTION);
			else if(f->pressed[IB_GUI_PAGE] && tab < 3)
				select_id(b, branches[tab + 1][0], MENU_SOUND_SECTION);
			else if(b->back_focus) {
				/* r20: Up leaves the Back button for the remembered row. */
				if(f->pressed[IB_GUI_UP]) {
					b->back_focus = false;
					audio_menu_event(MENU_SOUND_FOCUS, time_get());
				}
			} else {
				/* r20: Up / Down walk the open tab's rows (the list scrolls
				 * with the selection); Down from the last row is the Back
				 * button. Left / Right do nothing: the detail well is not a
				 * focus stop (the picture has no Requirement action). */
				if(f->pressed[IB_GUI_UP] && row > 0)
					select_id(b, branches[tab][row - 1], MENU_SOUND_FOCUS);
				else if(f->pressed[IB_GUI_DOWN] && row + 1 < branch_count[tab])
					select_id(b, branches[tab][row + 1], MENU_SOUND_FOCUS);
				else if(f->pressed[IB_GUI_DOWN] && !l.split) {
					/* a pane has no Back button: Back is in its hint row */
					b->back_focus = true;
					audio_menu_event(MENU_SOUND_FOCUS, time_get());
				}
				b->list_first = list_first_of(b, l.list_rows);
			}
		} else if(!l.split) {
			/* Not ready: the Back button is the only focus stop below. */
			if(f->pressed[IB_GUI_DOWN] && !b->back_focus) {
				b->back_focus = true;
				audio_menu_event(MENU_SOUND_FOCUS, time_get());
			} else if(f->pressed[IB_GUI_UP] && b->back_focus) {
				b->back_focus = false;
				audio_menu_event(MENU_SOUND_FOCUS, time_get());
			}
		}
	}
	if(!f->pressed[IB_GUI_CLICK] || direction)
		return ACHIEVEMENTS_NONE;
	/* A fresh click is deliberate intent, even before the IR has moved. Like
	 * ordinary menus, its first press focuses a different row; it must never
	 * follow the remembered row's parent while pointing at another one. */
	if(b->pointer_available && b->origin == GUTIL_MENU_ORIGIN_DEFAULT
	   && target >= 0 && target < 16 && target != b->selected) {
		select_id(b, target, MENU_SOUND_FOCUS);
		b->origin = GUTIL_MENU_ORIGIN_POINTER;
		return ACHIEVEMENTS_NONE;
	}
	int chosen = b->detail ? TARGET_REQUIREMENT : b->selected;
	if(!l.split && b->back_focus)
		chosen = TARGET_BACK_BUTTON;
	/* Pointer owns an action only after deliberate movement. A stationary IR
	 * sprite cannot replace the directional requirement/selection. */
	if(b->pointer_available && b->origin != GUTIL_MENU_ORIGIN_DIRECTIONAL)
		chosen = target;
	if(chosen == TARGET_BACK || chosen == TARGET_BACK_BUTTON) {
		struct input_player_frame back = *f;
		memset(back.pressed, 0, sizeof back.pressed);
		back.pressed[IB_INVENTORY] = true;
		return screen_achievements_update_owned(b, &back, x, y, w, h);
	}
	if(d.state != ACHIEVEMENTS_READY) {
  if(achievements_slot_save_failed(b->owner)) achievements_request_save(b->owner);
  return ACHIEVEMENTS_NONE;
 }
	/* A on a row is not an action: r20 has no Requirement step (its hint
	 * row is Move / Tab / Back; the detail well names the relation). */
	if(chosen >= TARGET_TAB0 && chosen < TARGET_TAB0 + 4)
		select_id(b, branches[chosen - TARGET_TAB0][0], MENU_SOUND_SECTION);
	return ACHIEVEMENTS_NONE;
}

static void solid(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b,
				  uint8_t a) {
	gfx_texture(false);
	gutil_texquad_col(x, y, 0, 0, 0, 0, w, h, r, g, b, a);
	gfx_texture(true);
}
/* Wrap complete words at the approved font sizes. No truncation/ellipsis.
 * The caller reserves enough lines for every catalog string. */
static bool copy_text_measure; /* true: count the lines, draw nothing */
static int copy_text(int x, int y, int width, const char* str, int size,
					 bool shadow, uint8_t r, uint8_t g, uint8_t b) {
	char line[192];
	size_t n = 0;
	int lines = 0;
	while(*str) {
		while(*str == ' ')
			str++;
		const char* end = str;
		while(*end && *end != ' ')
			end++;
		size_t len = (size_t)(end - str);
		if(!len)
			break;
		char trial[192];
		snprintf(trial, sizeof trial, "%s%.*s", n ? " " : "", (int)len, str);
		if(n
		   && gutil_font_width(line, size) + gutil_font_width(trial, size)
			   > width) {
			if(!copy_text_measure)
				gutil_text_rgb(x, y + lines * 20, line, size, shadow, r, g, b);
			lines++;
			n = 0;
		}
		if(n)
			line[n++] = ' ';
		if(len >= sizeof line - n)
			return lines; /* all fixed catalog strings fit */
		memcpy(line + n, str, len);
		n += len;
		line[n] = 0;
		str = end;
	}
	if(n) {
		if(!copy_text_measure)
			gutil_text_rgb(x, y + lines * 20, line, size, shadow, r, g, b);
		lines++;
	}
	return lines;
}
static int copy_lines(int width, const char* str, int size) {
	copy_text_measure = true;
	int lines = copy_text(0, 0, width, str, size, false, 0, 0, 0);
	copy_text_measure = false;
	return lines;
}
/* r20 full screen, the one relation line of the detail well: a locked
 * achievement names what it needs ("Requires: <parent>"); otherwise the
 * first achievement it opens ("Next: <child>", the picture's word; the
 * lowest id when it opens several). Empty when there is neither. */
static void relation_words(const struct achievements_data* d, int id, char* out,
						   size_t cap) {
	out[0] = 0;
	int parent = d->rows[id].parent;
	if(screen_achievements_state(d, id) == ACHIEVEMENT_LOCKED && parent >= 0
	   && parent < 16) {
		snprintf(out, cap, "Requires: %s", names[parent]);
		return;
	}
	for(int i = 0; i < 16; i++)
		if(d->rows[i].parent == id) {
			snprintf(out, cap, "Next: %s", names[i]);
			return;
		}
}
bool screen_achievements_detail_flow(const struct achievements_data* d, int id,
									 const struct achievements_layout* l,
									 struct achievements_detail_flow* out) {
	if(!d || !l || !out || d->state != ACHIEVEMENTS_READY || id < 0 || id >= 16)
		return false;
	char rel[64];
	relation_words(d, id, rel, sizeof rel);
	int w = l->title.w;
	out->name_lines = copy_lines(w, names[id], 16);
	int shift = (out->name_lines - 1) * 20, end;
	out->state_y = l->detail.y + 38 + shift;
	out->howto_y = l->detail.y + 70 + shift;
	out->howto_lines = copy_lines(w, instructions[id], 16);
	end = out->howto_y + out->howto_lines * 20;
	out->relation_y = end > l->detail.y + 114 ? end : l->detail.y + 114;
	out->relation_lines = rel[0] ? copy_lines(w, rel, 16) : 0;
	if(out->relation_lines)
		end = out->relation_y + out->relation_lines * 20;
	out->count_y = end > l->detail.y + 156 ? end : l->detail.y + 156;
	return true;
}
/* Private derived textures preserve native UVs, alpha, filtering and geometry.
 * No shared pack texture is changed. Reopening invalidates both copies;
 * ordinary pack switching leaves this screen first. The cache is bounded to two
 * atlases, lives on the heap and is replaced only after the GPU has finished
 * reading it. On GX every encoded mip texel is transformed, retaining the
 * original alpha bits and mip layout instead of flattening the active pack's
 * resolution. */
static struct {
	struct tex_gfx image;
	const void* source;
	size_t bytes;
} gray_atlas[2];
static uint8_t gray_luma(unsigned r, unsigned g, unsigned b) {
	/* CSS grayscale(1) followed by contrast(1.5), from the approved art. */
	float luma = (r * 2126 + g * 7152 + b * 722) / 10000.0F;
	float contrast = luma * 1.5F - 63.75F;
	return contrast < 0 ? 0 : contrast > 255 ? 255 : (uint8_t)(contrast + .5F);
}
static struct tex_gfx* gray_texture(struct tex_gfx* src, unsigned which) {
	if(!src->data || !src->data_bytes)
		return NULL;
	if(gray_refresh) {
		gfx_wait_idle();
		for(unsigned i = 0; i < 2; i++) {
			tex_gfx_clear(&gray_atlas[i].image);
			gray_atlas[i].source = NULL;
		}
		gray_refresh = false;
	}
	if(gray_atlas[which].source == src->data
	   && gray_atlas[which].bytes == src->data_bytes
	   && gray_atlas[which].image.width == src->width
	   && gray_atlas[which].image.height == src->height)
		return &gray_atlas[which].image;
	uint8_t* data = tex_cache_texel_alloc(src->data_bytes);
	if(!data)
		return NULL;
	memcpy(data, src->data, src->data_bytes);
#ifdef PLATFORM_WII
	/* Both approved icon atlases are RGB5A3. Work directly on every encoded
	 * texel, including mip levels, without relying on tex_gfx_lookup (which
	 * supports only I8/IA4 on GX). Keep all alpha bits exactly unchanged. */
	if(src->fmt != TEX_FMT_RGBA16) {
		tex_cache_texel_free(data);
		return NULL;
	}
	for(size_t i = 0; i + 1 < src->data_bytes; i += 2) {
		uint16_t v = (uint16_t)((data[i] << 8) | data[i + 1]);
		uint16_t out;
		if(v & 0x8000) {
			unsigned rr = (v >> 10) & 31, gg = (v >> 5) & 31, bb = v & 31;
			unsigned q = gray_luma((rr << 3) | (rr >> 2), (gg << 3) | (gg >> 2),
								   (bb << 3) | (bb >> 2))
				>> 3;
			out = 0x8000 | (q << 10) | (q << 5) | q;
		} else {
			unsigned q = gray_luma(((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17,
								   (v & 15) * 17)
				>> 4;
			out = (v & 0x7000) | (q << 8) | (q << 4) | q;
		}
		data[i] = (uint8_t)(out >> 8);
		data[i + 1] = (uint8_t)out;
	}
#else
	for(size_t i = 0; i + 3 < src->data_bytes; i += 4)
		data[i] = data[i + 1] = data[i + 2]
			= gray_luma(data[i], data[i + 1], data[i + 2]);
#endif
	gfx_wait_idle();
	if(!tex_gfx_restore(&gray_atlas[which].image, data, src->data_bytes,
						src->width, src->height, src->fmt, src->lods,
						src->linear, which == 1))
		return NULL; /* restore owns/frees data even on failure */
	gray_atlas[which].source = src->data;
	gray_atlas[which].bytes = src->data_bytes;
	return &gray_atlas[which].image;
}
struct icon_vertex {
	float x, y, z, u, v;
};
/* Clip in the caller's GUI coordinate space, preserving its viewport/scissor.
 * This is needed for the approved enlarged locked art inside a small slot. */
static void icon_quad(struct icon_vertex q[4], const struct menu_rect* clip,
					  uint8_t shade, uint8_t alpha) {
	struct icon_vertex a[12], b[12];
	memcpy(a, q, sizeof(struct icon_vertex) * 4);
	int count = 4;
	if(clip)
		for(int edge = 0; edge < 4; edge++) {
			float limit = edge == 0 ? clip->x :
				edge == 1			? clip->x + clip->w :
				edge == 2			? clip->y :
									  clip->y + clip->h;
			int out = 0;
			for(int i = 0; i < count; i++) {
				struct icon_vertex p = a[i], n = a[(i + 1) % count];
				float pv = edge < 2 ? p.x : p.y, nv = edge < 2 ? n.x : n.y;
				bool pi = edge == 0 || edge == 2 ? pv >= limit : pv <= limit;
				bool ni = edge == 0 || edge == 2 ? nv >= limit : nv <= limit;
				if(pi)
					b[out++] = p;
				if(pi != ni) {
					float t = (limit - pv) / (nv - pv);
					b[out++] = (struct icon_vertex) {
						p.x + (n.x - p.x) * t, p.y + (n.y - p.y) * t,
						p.z + (n.z - p.z) * t, p.u + (n.u - p.u) * t,
						p.v + (n.v - p.v) * t};
				}
			}
			count = out;
			memcpy(a, b, sizeof(struct icon_vertex) * count);
		}
	/* A clipped quad has at most eight vertices. Triangle fans are emitted
	 * as quads with a repeated final vertex on both GL and GX. */
	for(int i = 1; i + 1 < count; i++) {
		int indices[4] = {0, i, i + 1, i + 1};
		float pos[12], uv[8];
		uint8_t color[16];
		for(int k = 0; k < 4; k++) {
			struct icon_vertex v = a[indices[k]];
			pos[k * 3] = v.x;
			pos[k * 3 + 1] = v.y;
			pos[k * 3 + 2] = v.z;
			uv[k * 2] = v.u;
			uv[k * 2 + 1] = v.v;
			color[k * 4] = color[k * 4 + 1] = color[k * 4 + 2] = shade;
			color[k * 4 + 3] = alpha;
		}
		gfx_draw_quads_flt(4, pos, color, uv);
	}
}
static void gray_cube(struct item* it, struct item_data* stack, mat4 base,
					  uint8_t alpha, const struct menu_rect* clip) {
	/* The catalog's three block icons are full cubes. Match the inventory
	 * renderer's matrix, face UV directions, registry metadata and light LUT.
	 * Native capture compares all 16 catalog silhouettes at 16/24/32px. */
	static const vec3 origins[6]
		= {{0, 1, 0}, {0, 0, 1}, {0, 1, 0}, {1, 1, 1}, {1, 1, 0}, {0, 1, 1}};
	static const vec3 us[6]
		= {{1, 0, 0}, {1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {-1, 0, 0}, {1, 0, 0}};
	static const vec3 vs[6] = {{0, 0, 1},  {0, 0, -1}, {0, -1, 0},
							   {0, -1, 0}, {0, -1, 0}, {0, -1, 0}};
	static const uint8_t lights[6] = {0xff, 0xcc, 0xdd, 0xdd, 0xee, 0xee};
	struct block_data data = {.type = stack->id,
							  .metadata = it->render_data.block.has_default ?
								  it->render_data.block.default_metadata :
								  stack->durability,
							  .sky_light = 15,
							  .torch_light = 15};
	struct block_info info = {.block = &data};
	mat4 model, mv;
	glm_translate_make(model, (vec3) {6, 6, -16});
	glm_scale(model, (vec3) {20, 20, -20});
	glm_translate(model, (vec3) {.5F, .5F, .5F});
	glm_rotate_z(model, glm_rad(180), model);
	glm_rotate_x(model, glm_rad(-30), model);
	glm_rotate_y(model,
				 glm_rad((it->render_data.block.has_default ?
							  it->render_data.block.default_rotation * 90.0F :
							  0)
						 - 45),
				 model);
	glm_translate(model, (vec3) {-.5F, -.5F, -.5F});
	glm_mat4_mul(base, model, mv);
	/* The inventory matrix reverses winding. Cull hidden faces so the
	 *
	 * approved group opacity is applied once, rather than blending through

	 * * the back of the cube. GUI mode normally leaves culling disabled. */
	gfx_cull_func(MODE_FRONT);
	for(int face = 0; face < SIDE_MAX; face++) {
		uint8_t tile
			= blocks[stack->id]->getTextureIndex(&info, (enum side)face);
		float tx = TEX_OFFSET(TEXTURE_X(tile)) / 256.0F;
		float ty = TEX_OFFSET(TEXTURE_Y(tile)) / 256.0F;
		static const float corners[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
		struct icon_vertex q[4];
		for(int k = 0; k < 4; k++) {
			vec4 p = {0, 0, 0, 1}, out;
			for(int axis = 0; axis < 3; axis++)
				p[axis] = origins[face][axis] + us[face][axis] * corners[k][0]
					+ vs[face][axis] * corners[k][1];
			glm_mat4_mulv(mv, p, out);
			q[k] = (struct icon_vertex) {out[0], out[1], out[2],
										 tx + corners[k][0] / 16,
										 ty + corners[k][1] / 16};
		}
		icon_quad(q, clip, (uint8_t)(gfx_lookup_light(lights[face]) * 255),
				  alpha);
	}
	gfx_cull_func(MODE_BACK);
}
static void icon_art(const struct achievements_data* d, int id, int x, int y,
					 int size, uint8_t alpha, const struct menu_rect* clip) {
	if(id < 0 || id >= 16 || d->state != ACHIEVEMENTS_READY)
		return;
	struct item_data stack = {.id = d->rows[id].icon_item, .count = 1};
	if(screen_achievements_state(d, id) != ACHIEVEMENT_LOCKED) {
		gutil_draw_item_sized(&stack, x, y, size, 1);
		return;
	}
	struct item* it = item_get(&stack);
	if(!it)
		return;
	struct tex_gfx* gray
		= gray_texture(stack.id >= 256 ? &texture_items : &texture_terrain,
					   stack.id >= 256 ? 0 : 1);
	if(!gray)
		return;
	gfx_bind_texture(gray);
	gfx_depth_range(0.015F, 0.03F);
	gfx_write_buffers(true, true, true);
	gfx_texture(true);
	gfx_lighting(false);
	mat4 base;
	glm_translate_make(base, (vec3) {x, y, 0});
	glm_scale(base, (vec3) {size / 32.0F, size / 32.0F, 1});
#ifdef GFX_3D_ELEMENTS
	if(stack.id < 256 && it->renderItem == render_item_block)
		gray_cube(it, &stack, base, alpha, clip);
	else
#endif
	{
		unsigned tx, ty;
		if(stack.id >= 256) {
			uint8_t cell_x, cell_y;
			render_item_icon_cell(it, &stack, &cell_x, &cell_y);
			tx = cell_x * 16;
			ty = cell_y * 16;
		} else {
			struct block_data data = {.type = stack.id,
									  .metadata = stack.durability,
									  .sky_light = 15,
									  .torch_light = 15};
			struct block_info info = {.block = &data};
			uint8_t tile = blocks[stack.id]->getTextureIndex(&info, SIDE_TOP);
			tx = TEX_OFFSET(TEXTURE_X(tile));
			ty = TEX_OFFSET(TEXTURE_Y(tile));
		}
		struct icon_vertex q[4]
			= {{x, y, -2, tx / 256.0F, ty / 256.0F},
			   {x + size, y, -2, (tx + 16) / 256.0F, ty / 256.0F},
			   {x + size, y + size, -2, (tx + 16) / 256.0F, (ty + 16) / 256.0F},
			   {x, y + size, -2, tx / 256.0F, (ty + 16) / 256.0F}};
		icon_quad(q, clip, 255, alpha);
	}
	gfx_matrix_modelview(GLM_MAT4_IDENTITY);
	gfx_write_buffers(true, false, false);
	gfx_depth_range(0, 1);
}
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
void screen_achievements_test_icon(uint16_t item, bool locked, int x, int y,
								   int size) {
	struct achievements_data d = {.state = ACHIEVEMENTS_READY};
	d.rows[0].icon_item = item;
	d.rows[0].unlocked = !locked;
	icon_art(&d, 0, x, y, size, 255, NULL);
}
#endif
static const char* state_word(enum achievement_visual_state state) {
	return state == ACHIEVEMENT_EARNED ? "Earned" :
		state == ACHIEVEMENT_AVAILABLE ? "Available" :
		state == ACHIEVEMENT_LOCKED	   ? "Locked" :
										 "Unavailable";
}
static void icon(const struct achievements_data* d, int id, int x, int y,
				 int size) {
	if(id < 0 || id >= 16 || d->state != ACHIEVEMENTS_READY)
		return;
	struct item_data stack = {.id = d->rows[id].icon_item, .count = 1};
	gutil_draw_item_sized(&stack, x, y, size, 1);
}
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
static struct gutil_hint_row s_test_row;
const struct gutil_hint_row* screen_achievements_test_row(void) {
	return &s_test_row;
}
#endif
static void footer(const struct achievements_board* b,
				   const struct input_player_frame* f,
				   const struct achievements_layout* l, bool ready) {
	(void)b;
	struct gutil_hint_row row;
	if(achievements_row(f, l, ready, &row))
		gutil_hint_row_draw(&row);
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	s_test_row = row;
#endif
}

/* r20 "achievements", full screen (r20-fable-achievements.png). */
static void tick20(int x, int y) {
	/* the earned tick, 16 px: the green of "Earned" over its dark shadow */
	for(int pass = 0; pass < 2; pass++) {
		int o = pass ? 0 : 2;
		uint8_t r = pass ? 0x80 : 0x20, g = pass ? 0xFF : 0x3F,
				bl = pass ? 0x80 : 0x20;
		for(int i = 0; i < 3; i++)
			solid(x + o + i * 2, y + o + 6 + i * 2, 4, 2, r, g, bl, 255);
		for(int i = 0; i < 5; i++)
			solid(x + o + 6 + i * 2, y + o + 8 - i * 2, 4, 2, r, g, bl, 255);
	}
}
static void state_ink(enum achievement_visual_state st, uint8_t* c) {
	c[0] = c[1] = c[2] = st == ACHIEVEMENT_AVAILABLE ? 0xFF : GUTIL_PALE;
	if(st == ACHIEVEMENT_EARNED)
		c[0] = 0x80, c[1] = 0xFF, c[2] = 0x80;
}
int screen_achievements_row_name_size(int id, int room) {
	if(id < 0 || id >= 16)
		return 16;
	return gutil_font_width(names[id], 16) <= room ? 16 : 14;
}
bool screen_achievements_pane_flow(const struct achievements_data* d, int id,
								   const struct achievements_layout* l,
								   struct achievements_pane_flow* out) {
	if(!d || !l || !out || d->state != ACHIEVEMENTS_READY || id < 0 || id >= 16)
		return false;
	int lines = copy_lines(l->title.w, instructions[id], 16);
	int room = 4 - 1 - lines; /* four lines, less the state word and the copy */
	int y = l->title.y;
	bool name = room >= 1 && copy_lines(l->title.w, names[id], 16) == 1;
	if(name)
		room--;
	int parent = d->rows[id].parent;
	out->last_is_needs = screen_achievements_state(d, id) == ACHIEVEMENT_LOCKED
		&& parent >= 0 && parent < 16;
	out->name_y = name ? y : -1;
	if(name)
		y += 20;
	out->state_y = y;
	out->howto_y = y + 20;
	out->howto_lines = lines;
	out->last_y = room >= 1 ? out->howto_y + 20 * lines + 2 : -1;
	return true;
}
/* UI-HANDSON idea A: the r20 achievements in a split pane. */
static void render_pane20(const struct achievements_board* b,
						  const struct input_player_frame* f,
						  const struct achievements_layout* l,
						  const struct achievements_data* d, int x, int y,
						  int w, int h) {
	bool ready = d->state == ACHIEVEMENTS_READY;
	int tab = screen_achievements_tab_of(b->selected);
	/* The pane's world is dimmed like the other split boxes; no hearts and
	 * no hotbar in a split menu. */
	solid(x, y, w, h, 0, 0, 0, 160);
	struct gutil_button_bounds box
		= {l->panel.x, l->panel.y, l->panel.w, l->panel.h};
	struct gutil_button_bounds strip
		= {l->header.x, l->header.y, l->header.w, l->header.h};
	struct gutil_button_bounds tabs[4];
	for(int i = 0; i < 4; i++)
		tabs[i] = (struct gutil_button_bounds) {l->tabs[i].x, l->tabs[i].y,
												l->tabs[i].w, l->tabs[i].h};
	gutil_light_card(&box);
	gutil_tab_strip_draw(&(struct gutil_tab_strip) {
		.count = 4, .active = tab, .focus = -1, .tabs = tabs,
		.labels = branch_names, .joined = true});
	char count[48];
	if(d->earned >= 0) /* an unknown count is never drawn as a number */
		snprintf(count, sizeof count, "Player %u   %d of 16 earned",
				 b->owner + 1, d->earned);
	else
		snprintf(count, sizeof count, "Player %u", b->owner + 1);
	r20_strip(&strip, "Achievements", count, R20_PALE, R20_PALE, R20_PALE);
	if(!ready) {
		const struct menu_material* m = menu_material_get();
		copy_text(l->rows[0].x + 2, l->rows[0].y + 6, l->panel.w - 32,
				  d->message, 16, false, m->ink[0], m->ink[1], m->ink[2]);
	} else {
		int first = list_first_of(b, l->list_rows);
		int total = branch_count[tab];
		for(int i = 0; i < l->list_rows && first + i < total; i++) {
			int id = branches[tab][first + i];
			struct menu_rect r = l->rows[i];
			struct gutil_button_bounds well = {r.x, r.y, r.w, r.h};
			enum achievement_visual_state st
				= screen_achievements_state(d, id);
			bool lit = id == b->selected;
			gutil_well(&well);
			if(lit) /* the ONE highlight: the hover blue inside the well */
				r20_solid(r.x + 2, r.y + 2, r.w - 4, r.h - 4, 126, 136, 191,
						  255);
			icon(d, id, r.x + 8, r.y + 4, 24);
			uint8_t c = st == ACHIEVEMENT_EARNED ? 0xFF : GUTIL_PALE;
			int room = r.w - 40 - 34;
			int size = screen_achievements_row_name_size(id, room);
			gutil_text_rgb(r.x + 40, r.y + (r.h - size) / 2 + 1, names[id],
						   size, true, lit ? 0xFF : c, lit ? 0xFF : c,
						   lit ? 0xA0 : c);
			if(st == ACHIEVEMENT_EARNED)
				tick20(r.x + r.w - 26, r.y + 8);
		}
		if(total > l->list_rows) {
			/* More rows than fit: a thumb in the gap beside the list. */
			struct menu_rect t = l->scroll;
			int th = t.h * l->list_rows / total;
			int ty = t.y + (t.h - th) * first / (total - l->list_rows);
			r20_solid(t.x, t.y, t.w, t.h, 0x8B, 0x8B, 0x8B, 255);
			r20_solid(t.x, ty, t.w, th, 0xFF, 0xFF, 0xFF, 255);
		}
		int id = b->selected;
		enum achievement_visual_state st = screen_achievements_state(d, id);
		struct gutil_button_bounds well
			= {l->detail.x, l->detail.y, l->detail.w, l->detail.h};
		struct achievements_pane_flow fl;
		gutil_well(&well);
		if(screen_achievements_pane_flow(d, id, l, &fl)) {
			char words[64];
			uint8_t c[3];
			int tx = l->title.x, tw = l->title.w;
			if(fl.name_y >= 0)
				gutil_text_rgb(tx, fl.name_y, names[id], 16, true, 0xFF, 0xFF,
							   0xFF);
			state_ink(st, c);
			gutil_text_rgb(tx, fl.state_y, state_word(st), 16, true, c[0], c[1],
						   c[2]);
			copy_text(tx, fl.howto_y, tw, instructions[id], 16, true, 0xFF,
					  0xFF, 0xFF);
			if(fl.last_y >= 0) {
				if(fl.last_is_needs) {
					snprintf(words, sizeof words, "Needs: %s",
							 names[d->rows[id].parent]);
				} else {
					int earned = 0;
					for(int i = 0; i < total; i++)
						earned += d->rows[branches[tab][i]].unlocked;
					snprintf(words, sizeof words, "%s %d of %d",
							 branch_names[tab], earned, total);
				}
				gutil_text_rgb(tx, fl.last_y, words, 14, true, GUTIL_PALE,
							   GUTIL_PALE, GUTIL_PALE);
			}
		}
	}
	footer(b, f, l, ready);
	if(b->pointer_available) {
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(b->pointer_x, b->pointer_y,
							 glm_rad(b->pointer_angle), 0, 0, 256, 256, 48, 48);
	}
}

static void render_full20(const struct achievements_board* b,
						  const struct input_player_frame* f,
						  const struct achievements_layout* l,
						  const struct achievements_data* d, int x, int y,
						  int w, int h) {
	bool ready = d->state == ACHIEVEMENTS_READY;
	int tab = screen_achievements_tab_of(b->selected);
	/* The world is dimmed (150, as r20 Options); the hearts and the hotbar
	 * stay visible under the box, which ends at row 353. */
	solid(x, y, w, h, 0, 0, 0, 150);
	struct gutil_button_bounds box
		= {l->panel.x, l->panel.y, l->panel.w, l->panel.h};
	struct gutil_button_bounds strip
		= {l->header.x, l->header.y, l->header.w, l->header.h};
	struct gutil_button_bounds tabs[4];
	for(int i = 0; i < 4; i++)
		tabs[i] = (struct gutil_button_bounds) {l->tabs[i].x, l->tabs[i].y,
												l->tabs[i].w, l->tabs[i].h};
	gutil_light_card(&box);
	/* Joined tabs stand on the box and are drawn after it (the kit). */
	gutil_tab_strip_draw(&(struct gutil_tab_strip) {
		.count = 4, .active = tab, .focus = -1, .tabs = tabs,
		.labels = branch_names, .joined = true});
	char count[40] = "";
	if(d->earned >= 0) /* an unknown count is never drawn as a number */
		snprintf(count, sizeof count, "%d of 16 earned", d->earned);
	r20_strip(&strip, "Achievements", count, R20_PALE, R20_PALE, R20_PALE);
	struct gutil_button_bounds back = {l->back_button.x, l->back_button.y,
									   l->back_button.w, l->back_button.h};
	if(!ready) {
		const struct menu_material* m = menu_material_get();
		copy_text(l->rows[0].x + 2, l->rows[0].y + 6, l->back_button.w - 4,
				  d->message, 16, false, m->ink[0], m->ink[1], m->ink[2]);
	} else {
		int first = screen_achievements_list_first(b);
		int total = branch_count[tab];
		for(int i = 0; i < ACHIEVEMENTS_LIST_ROWS && first + i < total; i++) {
			int id = branches[tab][first + i];
			struct menu_rect r = l->rows[i];
			struct gutil_button_bounds well = {r.x, r.y, r.w, r.h};
			enum achievement_visual_state st
				= screen_achievements_state(d, id);
			bool lit = id == b->selected && !b->back_focus;
			gutil_well(&well);
			if(lit) /* the ONE highlight: the hover blue inside the well */
				r20_solid(r.x + 2, r.y + 2, r.w - 4, r.h - 4, 126, 136, 191,
						  255);
			icon(d, id, r.x + 8, r.y + 6, 32);
			uint8_t c = st == ACHIEVEMENT_EARNED ? 0xFF : GUTIL_PALE;
			int room = r.w - 48 - 40;
			copy_text(r.x + 48,
					  r.y + (gutil_font_width(names[id], 16) > room ? 4 : 14),
					  room, names[id], 16, true, lit ? 0xFF : c, lit ? 0xFF : c,
					  lit ? 0xA0 : c);
			if(st == ACHIEVEMENT_EARNED)
				tick20(r.x + r.w - 26, r.y + 14);
		}
		if(total > ACHIEVEMENTS_LIST_ROWS) {
			/* More rows than fit (Mining has six): a thumb in the gap
			 * between the list and the detail well shows the place. */
			struct menu_rect t = l->scroll;
			int th = t.h * ACHIEVEMENTS_LIST_ROWS / total;
			int ty = t.y + (t.h - th) * first / (total - ACHIEVEMENTS_LIST_ROWS);
			r20_solid(t.x, t.y, t.w, t.h, 0x8B, 0x8B, 0x8B, 255);
			r20_solid(t.x, ty, t.w, th, 0xFF, 0xFF, 0xFF, 255);
		}
		int id = b->selected;
		enum achievement_visual_state st = screen_achievements_state(d, id);
		struct gutil_button_bounds well
			= {l->detail.x, l->detail.y, l->detail.w, l->detail.h};
		struct achievements_detail_flow fl;
		gutil_well(&well);
		if(screen_achievements_detail_flow(d, id, l, &fl)) {
			char words[64];
			uint8_t c[3];
			int tx = l->title.x, tw = l->title.w, earned = 0;
			copy_text(tx, l->title.y, tw, names[id], 16, true, 0xFF, 0xFF,
					  0xFF);
			state_ink(st, c);
			gutil_text_rgb(tx, fl.state_y, state_word(st), 16, true, c[0], c[1],
						   c[2]);
			copy_text(tx, fl.howto_y, tw, instructions[id], 16, true, 0xFF,
					  0xFF, 0xFF);
			relation_words(d, id, words, sizeof words);
			if(words[0])
				copy_text(tx, fl.relation_y, tw, words, 16, true, GUTIL_PALE,
						  GUTIL_PALE, GUTIL_PALE);
			for(int i = 0; i < total; i++)
				earned += d->rows[branches[tab][i]].unlocked;
			snprintf(words, sizeof words, "%s %d of %d", branch_names[tab],
					 earned, total);
			gutil_text_rgb(tx, fl.count_y, words, 14, true, GUTIL_PALE,
						   GUTIL_PALE, GUTIL_PALE);
		}
	}
	r20_keycap(&back, "Back", 16, true, b->back_focus, 0);
	footer(b, f, l, ready);
	/* The owner's hearts and hotbar at their gameplay places (display only),
	 * through screen_ingame.menu_hud, the no-hard-link hook: a narrow test
	 * target that links this screen without screen_ingame.c draws no HUD. */
	if(x == 0 && y == 0 && screen_ingame.menu_hud)
		screen_ingame.menu_hud(&gstate.players[b->owner], w, h);
	if(b->pointer_available) {
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(b->pointer_x, b->pointer_y,
							 glm_rad(b->pointer_angle), 0, 0, 256, 256, 48, 48);
	}
}

void screen_achievements_render_owned(const struct achievements_board* b,
									  const struct input_player_frame* f, int x,
									  int y, int w, int h) {
	if(!b || !b->open || b->selected < 0 || b->selected >= 16 || w <= 0
	   || h <= 0)
		return;
	struct achievements_layout l;
	screen_achievements_layout_pane(&l, board_pane(b, h), x, y, w, h);
	struct achievements_data d;
	screen_achievements_read(b->owner, &d);
	/* Layout stays within the supplied view. The caller's per-view scissor
	 * also clips the rotated IR cursor at its edges, as in main's menu painter.
	 * Do not clear or replace that caller-owned viewport/scissor state. */
	if(l.split)
		render_pane20(b, f, &l, &d, x, y, w, h);
	else
		render_full20(b, f, &l, &d, x, y, w, h);
}

void screen_achievements_return_pause(void) {
	boards[0].open = false;
	screen_pause_restore_achievements();
}
static void reset(struct screen* s, int w, int h) {
	(void)s;
	(void)w;
	(void)h;
	screen_achievements_open(&boards[0], 0);
	input_pointer_enable(true);
}
static void update(struct screen* s, float dt) {
	(void)s;
	(void)dt;
	struct input_player_frame f;
	input_prompt_frame(0, &f);
	/* Primary aliases include the existing PC/agent input bridge. */
	for(int i = 0; i < IB_COUNT; i++)
		f.pressed[i] = input_pressed((enum input_button)i);
	float px = 0, py = 0, a = 0;
	f.pointer_valid = input_pointer(&px, &py, &a);
	f.pointer_normalized = false;
	f.pointer_x = px;
	f.pointer_y = py;
	f.pointer_angle = a;
	f.connected = true;
	enum achievements_action result = screen_achievements_update_owned(
		&boards[0], &f, 0, 0, gfx_width(), gfx_height());
	if(result == ACHIEVEMENTS_BACK)
		screen_achievements_return_pause();
	else if(result == ACHIEVEMENTS_RESUME && !screen_pause_resume_game())
		boards[0].open = true;
}
static void render(struct screen* s, int w, int h) {
	(void)s;
	struct input_player_frame f;
	input_prompt_frame(0, &f);
	screen_achievements_render_owned(&boards[0], &f, 0, 0, w, h);
}
struct screen screen_achievements = {
	.reset = reset, .update = update, .render2D = render, .render_world = true};
