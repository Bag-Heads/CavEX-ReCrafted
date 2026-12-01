/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
/* STATS-SCREEN: Beta 1.7.3's GuiStats in the option B look. The contract,
 * the Beta citations and the geometry are in screen_statistics.h. */
#include <stdio.h>
#include <string.h>

#include "../../item/items.h"
#include "../../platform/gfx.h"
#include "../../platform/input_glyph.h"
#include "../../platform/input_owner.h"
#include "../../platform/menu_sound.h"
#include "../../platform/texture.h"
#include "../../platform/time.h"
#include "../achievements/achievements_api.h"
#include "../game_state.h"
#include "r20_paint.h"
#include "screen_statistics.h"

static struct statistics_board boards[CW_ACH_SLOT_COUNT];
static const char* const tab_names[STATISTICS_TAB_COUNT]
	= {"General", "Blocks", "Items"};
/* Beta's own words (lang/stats_US.lang, stat.<key>), in stats_table.h row
 * order, which is StatList's registration order (StatList.java:16-38). */
static const char* const general_names[]
	= {"Times played",		   "Worlds played",		"Saves loaded",
	   "Multiplayer joins",	   "Games quit",		"Minutes Played",
	   "Distance Walked",	   "Distance Swum",		"Distance Fallen",
	   "Distance Climbed",	   "Distance Flown",	"Distance Dove",
	   "Distance by Minecart", "Distance by Boat",	"Distance by Pig",
	   "Jumps",				   "Items Dropped",		"Damage Dealt",
	   "Damage Taken",		   "Number of Deaths",	"Mob Kills",
	   "Player Kills",		   "Fish Caught"};
_Static_assert(sizeof general_names / sizeof general_names[0] == CW_STAT_COUNT,
			   "one Beta name per general statistic");
/* Column heads: Beta's "Times Crafted / Used / Mined / Depleted"
 * (stat.crafted ...) shortened to the one word (option B). Blocks draw
 * Crafted, Used, Mined (GuiSlotStatsBlock.java:281-287); Items draw
 * Depleted, Crafted, Used (GuiSlotStatsItem.java:61-67). */
static const char* const heads[2][3]
	= {{"Crafted", "Used", "Mined"}, {"Depleted", "Crafted", "Used"}};
/* The Beta array behind each column. */
static const enum cw_stat_array head_array[2][3]
	= {{CW_STAT_ARRAY_CRAFT, CW_STAT_ARRAY_USE, CW_STAT_ARRAY_MINE},
	   {CW_STAT_ARRAY_BREAK, CW_STAT_ARRAY_CRAFT, CW_STAT_ARRAY_USE}};

struct statistics_board* screen_statistics_owner(unsigned owner) {
	return owner < CW_ACH_SLOT_COUNT ? &boards[owner] : NULL;
}
const char* screen_statistics_tab_name(int tab) {
	return tab >= 0 && tab < STATISTICS_TAB_COUNT ? tab_names[tab] : "";
}
const char* screen_statistics_head(int tab, int col) {
	return (tab == STATISTICS_BLOCKS || tab == STATISTICS_ITEMS) && col >= 0
			&& col < 3 ?
		heads[tab - 1][col] :
		"";
}
bool screen_statistics_ready(unsigned owner, char* message, size_t cap) {
	struct ach_status st;
	const char* why = "Statistics unavailable for this player.";
	bool ok = false;
	enum ach_init_status init = achievements_init_status();
	if(init != ACH_INIT_OK && init != ACH_INIT_NEVER_RUN)
		why = "Statistics could not load.";
	else if(owner < CW_ACH_SLOT_COUNT
			&& achievements_status((uint8_t)owner, &st) && st.bound) {
		if(st.closing)
			why = "Loading statistics...";
		else if(st.load == STATS_LOAD_CORRUPT
				|| st.load == STATS_LOAD_UNSUPPORTED_VERSION
				|| st.load == STATS_LOAD_BAD_ARG)
			why = st.load == STATS_LOAD_UNSUPPORTED_VERSION ?
				"Statistics need a newer version." :
				"Statistics could not be read.";
		else
			ok = true;
	}
	if(message && cap)
		snprintf(message, cap, "%s", ok ? "" : why);
	return ok;
}

/* ---- the lists ----------------------------------------------------------- */
/* The three counters of a row in COLUMN order, and whether each exists. */
static void row_cells(unsigned owner, int tab, uint16_t id,
					  struct stat_cell cell[3], bool exists[3]) {
	memset(cell, 0, sizeof(struct stat_cell) * 3);
	if(tab == STATISTICS_BLOCKS)
		(void)stats_block_row((uint8_t)owner, id, &cell[2], &cell[0],
							  &cell[1]);
	else
		(void)stats_item_row((uint8_t)owner, id, &cell[2], &cell[0], &cell[1]);
	for(int c = 0; c < 3; c++)
		exists[c] = stats_counter_exists(head_array[tab - 1][c], id);
}
/* Beta's membership of the two lists, before the "> 0" filter: a block whose
 * mine counter is its OWN (StatList.func_25153_a adds it to field_25185_d and
 * replaceSimilarBlocks removes an aliased one, StatList.java:102, 164); an
 * item id with a use counter (func_25155_a, StatList.java:119-121). */
static bool row_listed(int tab, uint16_t id) {
	if(tab == STATISTICS_BLOCKS)
		return id > 0 && id < CW_STAT_BLOCK_COUNT
			&& stat_canonical_block(id) == id;
	/* `Item.itemsList[i] != null`: the use array gates nothing else, so the
	 * item registry answers which ids are items at all. */
	struct item_data stack = {.id = id, .count = 1};
	return id >= CW_STAT_BLOCK_COUNT && id < ITEMS_MAX
		&& stats_counter_exists(CW_STAT_ARRAY_USE, id)
		&& item_get(&stack) != NULL;
}
/* SorterStatsBlock / SorterStatsItem .compare, on prefetched keys: a row
 * without the sorted counter goes after every row that has one (whatever the
 * direction), then the count times the direction, then the id. */
static int row_compare(uint16_t ida, bool ea, uint32_t va, uint16_t idb,
					   bool eb, uint32_t vb, int dir) {
	if(ea || eb) {
		if(!ea)
			return 1;
		if(!eb)
			return -1;
		if(va != vb)
			return (va < vb ? -1 : 1) * dir;
	}
	return (int)ida - (int)idb;
}
static void list_build(struct statistics_board* b, int tab) {
	int n = 0, col = b->sort_col[tab], dir = b->sort_dir[tab];
	uint16_t* ids = b->ids[tab - 1];
	uint32_t key[STATISTICS_LIST_CAP];
	bool has[STATISTICS_LIST_CAP];
	uint16_t first = tab == STATISTICS_BLOCKS ? 1 : CW_STAT_BLOCK_COUNT;
	uint16_t end = tab == STATISTICS_BLOCKS ? CW_STAT_BLOCK_COUNT : ITEMS_MAX;
	bool sorted = col >= 0 && col < 3 && dir != 0;
	for(unsigned id = first; id < end && n < STATISTICS_LIST_CAP; id++) {
		struct stat_cell cell[3];
		bool exists[3];
		if(!row_listed(tab, (uint16_t)id))
			continue;
		row_cells(b->owner, tab, (uint16_t)id, cell, exists);
		/* GuiSlotStatsBlock.java:239-245 / GuiSlotStatsItem.java:19-25 */
		if(!cell[0].total && !cell[1].total && !cell[2].total)
			continue;
		uint32_t v = sorted ? cell[col].total : 0;
		bool e = sorted && exists[col];
		/* Insertion keeps id order for equal keys, as Beta's stable sort. */
		int at = n;
		while(sorted && at > 0
			  && row_compare((uint16_t)id, e, v, ids[at - 1], has[at - 1],
							 key[at - 1], dir)
				  < 0) {
			ids[at] = ids[at - 1];
			key[at] = key[at - 1];
			has[at] = has[at - 1];
			at--;
		}
		ids[at] = (uint16_t)id;
		key[at] = v;
		has[at] = e;
		n++;
	}
	b->count[tab - 1] = (uint16_t)n;
}
void screen_statistics_rebuild(struct statistics_board* b) {
	if(!b)
		return;
	b->count[0] = b->count[1] = 0;
	if(!screen_statistics_ready(b->owner, NULL, 0))
		return;
	list_build(b, STATISTICS_BLOCKS);
	list_build(b, STATISTICS_ITEMS);
}
int screen_statistics_rows(const struct statistics_board* b, int tab) {
	if(!b || tab < 0 || tab >= STATISTICS_TAB_COUNT)
		return 0;
	return tab == STATISTICS_GENERAL ? CW_STAT_COUNT : b->count[tab - 1];
}
uint16_t screen_statistics_row_id(const struct statistics_board* b, int tab,
								  int row) {
	if(!b || (tab != STATISTICS_BLOCKS && tab != STATISTICS_ITEMS) || row < 0
	   || row >= b->count[tab - 1])
		return 0;
	return b->ids[tab - 1][row];
}
int screen_statistics_page_rows(int tab, bool split) {
	if(tab == STATISTICS_GENERAL)
		return split ? STATISTICS_GENERAL_PANE_ROWS : STATISTICS_GENERAL_ROWS;
	return split ? STATISTICS_LIST_PANE_ROWS : STATISTICS_LIST_ROWS;
}
int screen_statistics_pages(const struct statistics_board* b, int tab,
							bool split) {
	int per = screen_statistics_page_rows(tab, split);
	int n = (screen_statistics_rows(b, tab) + per - 1) / per;
	return n < 1 ? 1 : n;
}
void screen_statistics_sort(struct statistics_board* b, int col) {
	if(!b || col < 0 || col > 2
	   || (b->tab != STATISTICS_BLOCKS && b->tab != STATISTICS_ITEMS))
		return;
	int t = b->tab;
	/* GuiSlotStats.func_27266_c (GuiSlotStats.java:207-219) */
	if(col != b->sort_col[t]) {
		b->sort_col[t] = col;
		b->sort_dir[t] = -1;
	} else if(b->sort_dir[t] == -1)
		b->sort_dir[t] = 1;
	else {
		b->sort_col[t] = -1;
		b->sort_dir[t] = 0;
	}
	b->page[t] = 0;
	list_build(b, t);
}
bool screen_statistics_general(unsigned owner, int index, const char** name,
							   char* value, size_t cap) {
	struct stat_row row;
	if(value && cap)
		value[0] = 0;
	if(!stats_general_iter((uint8_t)owner, index, &row))
		return false;
	if(name)
		*name = general_names[index];
	return !value || stats_format_value(row.type, row.value.total, value, cap);
}
bool screen_statistics_cell(unsigned owner, int tab, uint16_t id, int col,
							char* out, size_t cap) {
	struct stat_cell cell[3];
	bool exists[3];
	if(out && cap)
		snprintf(out, cap, "-");
	if((tab != STATISTICS_BLOCKS && tab != STATISTICS_ITEMS) || col < 0
	   || col > 2)
		return false;
	row_cells(owner, tab, id, cell, exists);
	if(!exists[col])
		return false;
	if(out)
		(void)stats_format_value(CW_STAT_TYPE_SIMPLE, cell[col].total, out,
								 cap);
	return true;
}
const char* screen_statistics_row_name(uint16_t id) {
	struct item_data stack = {.id = id, .count = 1};
	const char* name = item_display_name(&stack);
	return name ? name : "";
}

void screen_statistics_open(struct statistics_board* b, unsigned owner) {
	if(!b || owner >= CW_ACH_SLOT_COUNT)
		return;
	*b = (struct statistics_board) {.open = true,
									.owner = (uint8_t)owner,
									.tab = STATISTICS_GENERAL,
									.sort_col = {-1, -1, -1},
									.cursor = {0, 2, 2},
									.pointer_target = -1,
									.focus = {.initialized = true},
									.origin = GUTIL_MENU_ORIGIN_DEFAULT};
	screen_statistics_rebuild(b);
	audio_menu_event(MENU_SOUND_SECTION, time_get());
}

/* ---- geometry ------------------------------------------------------------ */
static enum menu_pane board_pane(const struct statistics_board* b, int h) {
	return h >= 480 ? MENU_PANE_FULL :
		b->owner == 0 ? MENU_PANE_TOP :
						MENU_PANE_BOTTOM;
}
void screen_statistics_layout(struct statistics_layout* l, enum menu_pane pane,
							  int x, int y, int w, int h) {
	/* Tab widths: the word + 34, even (the picture's rule). */
	static const int tab_w[STATISTICS_TAB_COUNT] = {112, 98, 86};
	if(!l)
		return;
	*l = (struct statistics_layout) {.split = h < 480, .view = {x, y, w, h}};
	l->pane = l->split ?
		(pane == MENU_PANE_BOTTOM ? MENU_PANE_BOTTOM : MENU_PANE_TOP) :
		MENU_PANE_FULL;
	/* The 640x480 design frame at ox (0 on a 640 wide frame, 81 on the 802
	 * wide one); nothing is stretched. */
	int ox = x + menu_frame_ox(w), tx = ox + 52;
	if(l->split) {
		/* option-B.png, split: rows from the pane base b. Tabs (b, 34 tall)
		 * stand on the box {42,b+34,556,138}; no title strip and no Done
		 * button; the title and the page are on the tab line. */
		int b = y + menu_pane_base(l->pane);
		for(int i = 0; i < STATISTICS_TAB_COUNT; i++) {
			l->tabs[i] = (struct menu_rect) {tx, b, tab_w[i], 34};
			tx += tab_w[i] + 2;
		}
		l->panel = (struct menu_rect) {ox + 42, b + 34, 556, 138};
		l->list = (struct menu_rect) {ox + 50, b + 42, 540, 122};
		l->general_rows = STATISTICS_GENERAL_PANE_ROWS;
		l->list_rows = STATISTICS_LIST_PANE_ROWS;
		l->line_pitch = 19;
		l->heads_y = l->list.y + 3;
		for(int i = 0; i < STATISTICS_LIST_PANE_ROWS; i++)
			l->rows[i]
				= (struct menu_rect) {l->list.x, l->list.y + 23 + 33 * i,
									  l->list.w, 32};
		l->icon_x_off = 10;
		l->icon_y_off = 3;
		l->icon_size = 26;
		l->text_y_off = 9;
		l->title_right = ox + 586;
		l->title_y = b + 12;
	} else {
		/* option-B.png, full screen: the Achievements box {42,58,556,296},
		 * its strip and its button place; tabs on rows 24..57. */
		for(int i = 0; i < STATISTICS_TAB_COUNT; i++) {
			l->tabs[i] = (struct menu_rect) {tx, y + 24, tab_w[i], 34};
			tx += tab_w[i] + 2;
		}
		l->panel = (struct menu_rect) {ox + 42, y + 58, 556, 296};
		l->header = (struct menu_rect) {ox + 54, y + 70, 532, 30};
		l->list = (struct menu_rect) {ox + 56, y + 110, 528, 188};
		l->done = (struct menu_rect) {ox + 56, y + 300, 528, 40};
		l->general_rows = STATISTICS_GENERAL_ROWS;
		l->list_rows = STATISTICS_LIST_ROWS;
		l->line_pitch = 20;
		l->heads_y = l->list.y + 2;
		for(int i = 0; i < STATISTICS_LIST_ROWS; i++)
			l->rows[i]
				= (struct menu_rect) {l->list.x, l->list.y + 22 + 42 * i,
									  l->list.w, 40};
		l->icon_x_off = 8;
		l->icon_y_off = 4;
		l->icon_size = 32;
		l->text_y_off = 12;
	}
	l->name_x_off = 50;
	for(int c = 0; c < 3; c++)
		l->head_edge[c] = l->list.x + l->list.w - 14 - 104 * (2 - c);
}
/* The chip behind a head word (also its pointer target): the word, the sort
 * arrow's 14 px when that column is sorted, 6 px each side, 20 rows. */
static struct menu_rect head_rect(const struct statistics_layout* l, int tab,
								  int col, bool sorted) {
	int tw = gutil_font_width(screen_statistics_head(tab, col), 16);
	int ax = sorted ? 14 : 0;
	return (struct menu_rect) {l->head_edge[col] - tw - ax - 6, l->heads_y - 2,
							   tw + ax + 12, 20};
}

/* ---- the hint row -------------------------------------------------------- */
enum { STAT_HINT_MOVE, STAT_HINT_SORT, STAT_HINT_TAB, STAT_HINT_DONE };
static bool statistics_row(const struct input_player_frame* f,
						   const struct statistics_layout* l, bool list,
						   struct gutil_hint_row* row) {
	/* option-B.png: General = Page / Tab / Done; Blocks and Items = Move /
	 * Sort / Tab / Done. Glyphs only here. Move / Page and Tab are legends. */
	const struct gutil_hint_item lists[]
		= {{{IB_GUI_UP}, 1, "Move", 1, false},
		   {{IB_GUI_CLICK}, 1, "Sort", 3, false},
		   {{IB_GUI_PREVIOUS, IB_GUI_PAGE}, 2, "Tab", 2, false},
		   {{IB_INVENTORY}, 1, "Done", 0, true}};
	const struct gutil_hint_item general[]
		= {{{IB_GUI_UP}, 1, "Page", 1, false},
		   {{IB_GUI_PREVIOUS, IB_GUI_PAGE}, 2, "Tab", 2, false},
		   {{IB_INVENTORY}, 1, "Done", 0, true}};
	if(!f) {
		memset(row, 0, sizeof *row);
		return false;
	}
	struct menu_rect safe = menu_safe_local(l->pane, l->view.w, l->view.h);
	struct gutil_button_bounds in
		= {l->view.x + safe.x, l->view.y + safe.y, safe.w, safe.h};
	if(list)
		return gutil_hint_row_layout_locked(f, in, l->split,
											GUTIL_HINT_ALIGN_CENTRE, lists, 4,
											1u | 4u, row);
	return gutil_hint_row_layout_locked(f, in, l->split,
										GUTIL_HINT_ALIGN_CENTRE, general, 3,
										1u | 2u, row);
}
/* The drawn cell of caller item `item`, or an empty rectangle. */
static struct menu_rect row_cell(const struct gutil_hint_row* row, int item) {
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

/* ---- input --------------------------------------------------------------- */
enum {
	TARGET_TAB0 = 0,
	TARGET_HEAD0 = 8,
	TARGET_SORT = 16, /* the hint row's Sort cell: the cursor's column */
	TARGET_DONE
};
static bool tab_enabled(const struct statistics_board* b, bool ready, int tab) {
	/* GuiStats.func_27130_k: an empty Blocks / Items button is disabled. */
	return tab == STATISTICS_GENERAL
		|| (ready && tab > 0 && tab < STATISTICS_TAB_COUNT
			&& b->count[tab - 1] > 0);
}
static void open_tab(struct statistics_board* b, int tab) {
	if(tab == b->tab)
		return;
	b->tab = tab;
	b->done_focus = false;
	/* a counter may have moved since the lists were built */
	screen_statistics_rebuild(b);
	audio_menu_event(MENU_SOUND_SECTION, time_get());
}
static void clamp_page(struct statistics_board* b, bool split) {
	int pages = screen_statistics_pages(b, b->tab, split);
	if(b->page[b->tab] >= pages)
		b->page[b->tab] = pages - 1;
	if(b->page[b->tab] < 0)
		b->page[b->tab] = 0;
}
enum statistics_action
screen_statistics_update_owned(struct statistics_board* b,
							   const struct input_player_frame* f, int x,
							   int y, int w, int h) {
	if(!b || !b->open || !f || !f->connected || b->tab < 0
	   || b->tab >= STATISTICS_TAB_COUNT)
		return STATISTICS_NONE;
	/* Resume outranks the screen and changes nothing. */
	if(f->pressed[IB_HOME]) {
		b->open = false;
		return STATISTICS_RESUME;
	}
	if(f->pressed[IB_INVENTORY] || f->pressed[IB_GUI_CLICK_ALT]) {
		audio_menu_event(MENU_SOUND_BACK, time_get());
		b->open = false;
		return STATISTICS_BACK;
	}
	struct statistics_layout l;
	screen_statistics_layout(&l, board_pane(b, h), x, y, w, h);
	bool ready = screen_statistics_ready(b->owner, NULL, 0);
	if(!tab_enabled(b, ready, b->tab))
		b->tab = STATISTICS_GENERAL;
	bool list = b->tab != STATISTICS_GENERAL;
	clamp_page(b, l.split);
	struct gutil_hint_row hint_row;
	(void)statistics_row(f, &l, list, &hint_row);
	bool direction = f->pressed[IB_GUI_UP] || f->pressed[IB_GUI_DOWN]
		|| f->pressed[IB_GUI_LEFT] || f->pressed[IB_GUI_RIGHT]
		|| f->pressed[IB_GUI_PREVIOUS] || f->pressed[IB_GUI_PAGE];
	float px, py, a;
	b->pointer_available = input_owner_pointer(f, x, y, w, h, &px, &py, &a);
	/* Absolute coordinates: the hit rectangles carry the view offset. */
	px += x;
	py += y;
	b->pointer_x = px;
	b->pointer_y = py;
	b->pointer_angle = a;
	bool pointer_owns = gutil_menu_pointer_focus(
		&b->focus, b->pointer_available, px, py, direction);
	int target = -1;
	if(b->pointer_available) {
		for(int i = 0; i < STATISTICS_TAB_COUNT; i++) {
			/* a tab's hit rectangle is its painted face (the kit's rule) */
			struct gutil_button_bounds face = gutil_word_tab_face(
				(struct gutil_button_bounds) {l.tabs[i].x, l.tabs[i].y,
											  l.tabs[i].w, l.tabs[i].h},
				i == b->tab);
			if(tab_enabled(b, ready, i) && gutil_tab_face_hit(face, px, py))
				target = TARGET_TAB0 + i;
		}
		if(list && ready)
			for(int c = 0; c < 3; c++)
				if(hit(head_rect(&l, b->tab, c, b->sort_col[b->tab] == c),
					   px, py))
					target = TARGET_HEAD0 + c;
		if(list && ready && hit(row_cell(&hint_row, STAT_HINT_SORT), px, py))
			target = TARGET_SORT;
		if(hit(row_cell(&hint_row, list ? STAT_HINT_DONE : 2), px, py)
		   || hit(l.done, px, py))
			target = TARGET_DONE;
	}
	b->pointer_target = target;
	if(pointer_owns && target >= 0) {
		b->origin = GUTIL_MENU_ORIGIN_POINTER;
		if(target >= TARGET_HEAD0 && target < TARGET_HEAD0 + 3) {
			if(b->cursor[b->tab] != target - TARGET_HEAD0 || b->done_focus)
				audio_menu_event(MENU_SOUND_FOCUS, time_get());
			b->cursor[b->tab] = target - TARGET_HEAD0;
			b->done_focus = false;
		} else if(!l.split && hit(l.done, px, py)) {
			if(!b->done_focus)
				audio_menu_event(MENU_SOUND_FOCUS, time_get());
			b->done_focus = true;
		}
	}
	if(direction) {
		b->origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
		int t = b->tab, step = f->pressed[IB_GUI_PREVIOUS] ? -1 : 1;
		if(f->pressed[IB_GUI_PREVIOUS] || f->pressed[IB_GUI_PAGE]) {
			/* - / + (L / R): the next tab that has rows; ends clamp */
			for(int n = t + step; n >= 0 && n < STATISTICS_TAB_COUNT;
				n += step)
				if(tab_enabled(b, ready, n)) {
					open_tab(b, n);
					break;
				}
		} else if(b->done_focus) {
			/* Up leaves the Done button for the page. */
			if(f->pressed[IB_GUI_UP]) {
				b->done_focus = false;
				audio_menu_event(MENU_SOUND_FOCUS, time_get());
			}
		} else {
			int pages = screen_statistics_pages(b, t, l.split);
			if(f->pressed[IB_GUI_UP] && b->page[t] > 0) {
				b->page[t]--;
				audio_menu_event(MENU_SOUND_FOCUS, time_get());
			} else if(f->pressed[IB_GUI_DOWN] && b->page[t] + 1 < pages) {
				b->page[t]++;
				audio_menu_event(MENU_SOUND_FOCUS, time_get());
			} else if(f->pressed[IB_GUI_DOWN] && !l.split) {
				/* Down past the last page is the Done button (a pane has
				 * none: Done is in its hint row). */
				b->done_focus = true;
				audio_menu_event(MENU_SOUND_FOCUS, time_get());
			}
			if(list && ready) {
				int c = b->cursor[t];
				if(f->pressed[IB_GUI_LEFT] && c > 0)
					c--;
				if(f->pressed[IB_GUI_RIGHT] && c < 2)
					c++;
				if(c != b->cursor[t]) {
					b->cursor[t] = c;
					audio_menu_event(MENU_SOUND_FOCUS, time_get());
				}
			}
		}
	}
	if(!f->pressed[IB_GUI_CLICK] || direction)
		return STATISTICS_NONE;
		/* The D-pad's choice: the Done button, else the cursor's column. With
	 * the pointer on screen the press is the pointer's -- its target, or
	 * nothing over blank space -- until the D-pad is used again; a
	 * stationary sprite never replaces the directional choice (as on
	 * Achievements). */
	int chosen = b->done_focus ? TARGET_DONE : list && ready ? TARGET_SORT : -1;
	if(b->pointer_available && b->origin != GUTIL_MENU_ORIGIN_DIRECTIONAL)
		chosen = target;
	if(chosen == TARGET_DONE) {
		audio_menu_event(MENU_SOUND_BACK, time_get());
		b->open = false;
		return STATISTICS_BACK;
	}
	if(chosen >= TARGET_TAB0 && chosen < TARGET_TAB0 + STATISTICS_TAB_COUNT)
		open_tab(b, chosen - TARGET_TAB0);
	else if(chosen == TARGET_SORT
			|| (chosen >= TARGET_HEAD0 && chosen < TARGET_HEAD0 + 3)) {
		if(chosen != TARGET_SORT)
			b->cursor[b->tab] = chosen - TARGET_HEAD0;
		screen_statistics_sort(b, b->cursor[b->tab]);
		/* Beta: random.click on a head (GuiSlotStats.java:127); here the
		 * approved menu dispatcher's cue. */
		audio_menu_event(MENU_SOUND_FOCUS, time_get());
	}
	return STATISTICS_NONE;
}

/* ---- painting ------------------------------------------------------------ */
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
static struct gutil_hint_row s_test_row;
const struct gutil_hint_row* screen_statistics_test_row(void) {
	return &s_test_row;
}
#endif
static void footer(const struct input_player_frame* f,
				   const struct statistics_layout* l, bool list) {
	struct gutil_hint_row row;
	if(statistics_row(f, l, list, &row))
		gutil_hint_row_draw(&row);
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	s_test_row = row;
#endif
}
/* The 10 x 6 sort arrow, painted (no texture): down = most first. */
static void sort_arrow(int x, int y, bool down) {
	for(int i = 0; i < 3; i++)
		r20_solid(x + 2 * i, y + (down ? 2 * i : 4 - 2 * i), 10 - 4 * i, 2,
				  0xFF, 0xFF, 0xA0, 255);
}
static void paint_general(const struct statistics_board* b,
						  const struct statistics_layout* l) {
	struct gutil_button_bounds well
		= {l->list.x, l->list.y, l->list.w, l->list.h};
	int first = b->page[STATISTICS_GENERAL] * l->general_rows;
	/* every second line stands on a darker band: the well's own fill, 15%
	 * darker, opaque (Beta alternates its ink instead) */
	const struct menu_material* m = menu_material_get();
	uint8_t band[3];
	for(int i = 0; i < 3; i++)
		band[i] = (uint8_t)(m->strip[i] * 217 / 255);
	gutil_well(&well);
	for(int k = 0; k < l->general_rows; k++) {
		const char* name;
		char value[CW_STAT_VALUE_MAX];
		int yy = l->list.y + 4 + l->line_pitch * k;
		if(!screen_statistics_general(b->owner, first + k, &name, value,
									  sizeof value))
			break;
		if(k % 2)
			r20_solid(l->list.x + 2, yy - 1, l->list.w - 4, l->line_pitch,
					  band[0], band[1], band[2], 255);
		gutil_text_rgb(l->list.x + 12, yy + 1, name, 16, true, 0xFF, 0xFF,
					   0xFF);
		gutil_text_rgb(l->list.x + l->list.w - 12
						   - gutil_font_width(value, 16),
					   yy + 1, value, 16, true, 0xFF, 0xFF, 0xFF);
	}
}
static void paint_list(const struct statistics_board* b,
					   const struct statistics_layout* l) {
	const struct menu_material* m = menu_material_get();
	int tab = b->tab, first = b->page[tab] * l->list_rows;
	gutil_text_rgb(l->list.x + 4, l->heads_y,
				   tab == STATISTICS_BLOCKS ? "Block" : "Item", 16, false,
				   m->ink[0], m->ink[1], m->ink[2]);
	for(int c = 0; c < 3; c++) {
		const char* word = screen_statistics_head(tab, c);
		bool sorted = b->sort_col[tab] == c && b->sort_dir[tab] != 0;
		int tw = gutil_font_width(word, 16);
		if(c == b->cursor[tab] && !b->done_focus) {
			/* the ONE highlight: the hover blue behind the head */
			struct menu_rect r = head_rect(l, tab, c, sorted);
			r20_solid(r.x, r.y, r.w, r.h, 126, 136, 191, 255);
		}
		gutil_text_rgb(l->head_edge[c] - tw, l->heads_y, word, 16, true, 0xFF,
					   0xFF, sorted ? 0xA0 : 0xFF);
		if(sorted)
			sort_arrow(l->head_edge[c] - tw - 14, l->heads_y + 5,
					   b->sort_dir[tab] < 0);
	}
	for(int k = 0; k < l->list_rows && first + k < b->count[tab - 1]; k++) {
		uint16_t id = b->ids[tab - 1][first + k];
		struct menu_rect r = l->rows[k];
		struct gutil_button_bounds well = {r.x, r.y, r.w, r.h};
		struct item_data stack = {.id = id, .count = 1};
		const char* name = screen_statistics_row_name(id);
		/* the name stays on one line left of the first column's numbers */
		int room = l->head_edge[0] - 60 - (r.x + l->name_x_off);
		int size = gutil_font_width(name, 16) <= room ? 16 : 14;
		gutil_well(&well);
		gutil_draw_item_sized(&stack, r.x + l->icon_x_off, r.y + l->icon_y_off,
							  l->icon_size, 1);
		gutil_text_rgb(r.x + l->name_x_off, r.y + l->text_y_off + (16 - size) / 2,
					   name, size, true, 0xFF, 0xFF, 0xFF);
		for(int c = 0; c < 3; c++) {
			char text[CW_STAT_VALUE_MAX];
			bool has = screen_statistics_cell(b->owner, tab, id, c, text,
											  sizeof text);
			uint8_t ink = has ? 0xFF : GUTIL_PALE;
			gutil_text_rgb(l->head_edge[c] - gutil_font_width(text, 16),
						   r.y + l->text_y_off, text, 16, true, ink, ink, ink);
		}
	}
}
void screen_statistics_render_owned(const struct statistics_board* b,
									const struct input_player_frame* f, int x,
									int y, int w, int h) {
	if(!b || !b->open || b->tab < 0 || b->tab >= STATISTICS_TAB_COUNT || w <= 0
	   || h <= 0)
		return;
	struct statistics_layout l;
	screen_statistics_layout(&l, board_pane(b, h), x, y, w, h);
	char message[64], page[32];
	bool ready = screen_statistics_ready(b->owner, message, sizeof message);
	bool list = b->tab != STATISTICS_GENERAL;
	int pages = screen_statistics_pages(b, b->tab, l.split);
	int shown = b->page[b->tab] < pages ? b->page[b->tab] : pages - 1;
	/* The world is dimmed as on Achievements (150 full screen, 160 in a
	 * pane). Full screen the hearts and the hotbar stay visible under the
	 * box; a split menu shows neither. */
	r20_solid(x, y, w, h, 0, 0, 0, l.split ? 160 : 150);
	struct gutil_button_bounds box
		= {l.panel.x, l.panel.y, l.panel.w, l.panel.h};
	struct gutil_button_bounds tabs[STATISTICS_TAB_COUNT];
	for(int i = 0; i < STATISTICS_TAB_COUNT; i++)
		tabs[i] = (struct gutil_button_bounds) {l.tabs[i].x, l.tabs[i].y,
												l.tabs[i].w, l.tabs[i].h};
	gutil_light_card(&box);
	/* Joined tabs stand on the box and are drawn after it (the kit). */
	gutil_tab_strip_draw(&(struct gutil_tab_strip) {
		.count = STATISTICS_TAB_COUNT, .active = b->tab, .focus = -1,
		.tabs = tabs, .labels = tab_names, .joined = true});
	if(l.split) {
		int rx = l.title_right;
		if(ready) {
			snprintf(page, sizeof page, "%d of %d", shown + 1, pages);
			rx -= gutil_font_width(page, 16);
			gutil_text_rgb(rx, l.title_y, page, 16, true, GUTIL_PALE,
						   GUTIL_PALE, GUTIL_PALE);
			rx -= 14;
		}
		gutil_text_rgb(rx - gutil_font_width("Statistics", 16), l.title_y,
					   "Statistics", 16, true, 0xFF, 0xFF, 0xFF);
	} else {
		struct gutil_button_bounds strip
			= {l.header.x, l.header.y, l.header.w, l.header.h};
		page[0] = 0;
		if(ready)
			snprintf(page, sizeof page, "Page %d of %d", shown + 1, pages);
		r20_strip(&strip, "Statistics", page, R20_PALE, R20_PALE, R20_PALE);
	}
	if(!ready) {
		const struct menu_material* m = menu_material_get();
		gutil_text_rgb(l.list.x + 2, l.list.y + 6, message, 16, false,
					   m->ink[0], m->ink[1], m->ink[2]);
	} else {
		struct statistics_board view = *b;
		view.page[b->tab] = shown;
		if(list)
			paint_list(&view, &l);
		else
			paint_general(&view, &l);
	}
	if(!l.split) {
		struct gutil_button_bounds done
			= {l.done.x, l.done.y, l.done.w, l.done.h};
		r20_keycap(&done, "Done", 16, true, b->done_focus, 0);
	}
	footer(f, &l, list && ready);
	/* The owner's hearts and hotbar at their gameplay places (display only),
	 * through the no-hard-link hook, as Achievements. */
	if(!l.split && x == 0 && y == 0 && screen_ingame.menu_hud)
		screen_ingame.menu_hud(&gstate.players[b->owner], w, h);
	if(b->pointer_available) {
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(b->pointer_x, b->pointer_y,
							 glm_rad(b->pointer_angle), 0, 0, 256, 256, 48, 48);
	}
}

/* ---- the full-screen screen (the solo Pause's child) --------------------- */
void screen_statistics_return_pause(void) {
	boards[0].open = false;
	screen_pause_restore_statistics();
}
static void reset(struct screen* s, int w, int h) {
	(void)s;
	(void)w;
	(void)h;
	screen_statistics_open(&boards[0], 0);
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
	enum statistics_action result = screen_statistics_update_owned(
		&boards[0], &f, 0, 0, gfx_width(), gfx_height());
	if(result == STATISTICS_BACK)
		screen_statistics_return_pause();
	else if(result == STATISTICS_RESUME && !screen_pause_resume_game())
		boards[0].open = true;
}
static void render(struct screen* s, int w, int h) {
	(void)s;
	struct input_player_frame f;
	input_prompt_frame(0, &f);
	screen_statistics_render_owned(&boards[0], &f, 0, 0, w, h);
}
struct screen screen_statistics = {
	.reset = reset, .update = update, .render2D = render, .render_world = true};
