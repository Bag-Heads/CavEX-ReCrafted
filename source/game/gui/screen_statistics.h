/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
#ifndef GAME_GUI_SCREEN_STATISTICS_H
#define GAME_GUI_SCREEN_STATISTICS_H

#include "../../graphics/gui_util.h"
#include "menu_header.h"
#include "screen.h"

/* STATS-SCREEN (maintainer 2026-11-28: "add a statistics screen like Beta",
 * option B "Family list", merge/STATS-SCREEN-DESIGN/option-B.png).
 *
 * CONTENT is Beta 1.7.3's GuiStats, read-only:
 *  - three tabs, General / Blocks / Items (GuiStats.java:37-51); a Blocks or
 *    Items tab with no row is skipped (Beta disables its button, :45-51);
 *  - General: every general statistic in StatList registration order, name
 *    left, value right (GuiSlotStatsGeneral.java:31-36);
 *  - Blocks: one row per block with its own mine counter whose Mined, Used or
 *    Crafted count is above 0 (GuiSlotStatsBlock.java:233-250), columns
 *    Crafted / Used / Mined (:277-288);
 *  - Items: one row per item whose Used, Depleted or Crafted count is above 0
 *    (GuiSlotStatsItem.java:13-30), columns Depleted / Crafted / Used
 *    (:57-68);
 *  - a cell with no counter prints "-" (GuiSlotStats.java:142-150);
 *  - a column head sorts most first, then least first, then off = id order
 *    (GuiSlotStats.func_27266_c :207-219, SorterStatsBlock / SorterStatsItem);
 *  - values through stats_format_value() (StatTypeSimple / Time / Distance).
 *
 * LOOK is option B: the Achievements box (same size and place), joined tabs,
 * names written in every row, word column heads, pages in place of Beta's
 * scroll bar. Presentation state only; nothing here changes a counter. */

enum statistics_tab {
	STATISTICS_GENERAL,
	STATISTICS_BLOCKS,
	STATISTICS_ITEMS,
	STATISTICS_TAB_COUNT
};
/* Page sizes of the picture: General 9 lines full screen and 6 in a split
 * pane; Blocks / Items 4 rows full screen and 3 in a pane. */
#define STATISTICS_GENERAL_ROWS 9
#define STATISTICS_GENERAL_PANE_ROWS 6
#define STATISTICS_LIST_ROWS 4
#define STATISTICS_LIST_PANE_ROWS 3
/* Most rows a Blocks / Items list can hold (Beta registers fewer block mine
 * counters and fewer items than this; the test pins it). */
#define STATISTICS_LIST_CAP 192

struct statistics_board {
	bool open, pointer_available;
	/* The ONE highlight is on the box's Done button (full screen only). */
	bool done_focus;
	uint8_t owner;
	int tab;
	int page[STATISTICS_TAB_COUNT];
	/* Beta's field_27271_e (-1 = off) and field_27270_f (-1 most first, 1
	 * least first, 0 off), per list tab. */
	int sort_col[STATISTICS_TAB_COUNT], sort_dir[STATISTICS_TAB_COUNT];
	/* The column cursor (0..2) of a list tab: D-pad left / right. */
	int cursor[STATISTICS_TAB_COUNT];
	/* The shown rows of Blocks ([0]) and Items ([1]), sorted; built on open,
	 * on a tab change and on a sort. Values are read when drawn. */
	uint16_t count[2];
	uint16_t ids[2][STATISTICS_LIST_CAP];
	struct gutil_menu_focus focus;
	enum gutil_menu_origin origin;
	int pointer_target;
	float pointer_x, pointer_y, pointer_angle;
};
struct statistics_layout {
	bool split;
	enum menu_pane pane; /* MENU_PANE_FULL when !split */
	struct menu_rect view, panel, header, tabs[STATISTICS_TAB_COUNT];
	/* The content area under the strip (full) / inside the box (pane). */
	struct menu_rect list;
	struct menu_rect rows[STATISTICS_LIST_ROWS];
	struct menu_rect done; /* width 0 in a pane: Done is in its hint row */
	int general_rows, list_rows;
	int line_pitch;	  /* General: 20 full screen, 19 in a pane */
	int heads_y;	  /* top of the column head words */
	int head_edge[3]; /* right edge of each column (head and numbers) */
	int name_x_off, icon_x_off, icon_y_off, icon_size, text_y_off;
	/* A pane: right edge and top of the words on the tab line. */
	int title_right, title_y;
};
enum statistics_action {
	STATISTICS_NONE,
	STATISTICS_BACK,
	STATISTICS_RESUME
};

extern struct screen screen_statistics;
struct statistics_board* screen_statistics_owner(unsigned owner);
/* Opens on General, page 1, no sort (Beta makes a new GuiStats each time). */
void screen_statistics_open(struct statistics_board*, unsigned owner);
/* True when the owner's profile can be read; else `message` says why. */
bool screen_statistics_ready(unsigned owner, char* message, size_t cap);
const char* screen_statistics_tab_name(int tab);
/* The head word of column `col` (0..2) of a list tab, e.g. "Mined". */
const char* screen_statistics_head(int tab, int col);
/* Rows of a tab: General = the general statistics; a list = its shown rows. */
int screen_statistics_rows(const struct statistics_board*, int tab);
/* The id of row `row` of a list tab (0 when out of range). */
uint16_t screen_statistics_row_id(const struct statistics_board*, int tab,
								  int row);
int screen_statistics_page_rows(int tab, bool split);
/* At least 1, also for an empty tab. */
int screen_statistics_pages(const struct statistics_board*, int tab,
							bool split);
/* Rebuilds both lists from the owner's counters with the current sort. */
void screen_statistics_rebuild(struct statistics_board*);
/* One press on column `col` of the open list tab: Beta's cycle. */
void screen_statistics_sort(struct statistics_board*, int col);
/* General line `index`: Beta's name and the formatted value. */
bool screen_statistics_general(unsigned owner, int index, const char** name,
							   char* value, size_t cap);
/* The text of one list cell: the formatted count, or "-" when Beta keeps no
 * such counter. Returns false (and "-") for the latter. */
bool screen_statistics_cell(unsigned owner, int tab, uint16_t id, int col,
							char* out, size_t cap);
/* The written name of a row (item_display_name). */
const char* screen_statistics_row_name(uint16_t id);
void screen_statistics_layout(struct statistics_layout*, enum menu_pane pane,
							  int x, int y, int width, int height);
enum statistics_action
screen_statistics_update_owned(struct statistics_board*,
							   const struct input_player_frame*, int x, int y,
							   int width, int height);
/* Uses the caller's GUI projection and owner scissor (as Achievements). */
void screen_statistics_render_owned(const struct statistics_board*,
									const struct input_player_frame*, int x,
									int y, int width, int height);
void screen_statistics_return_pause(void);
/* The parent owns pause/resume authority and its remembered row. */
void screen_pause_restore_statistics(void);
bool screen_pause_statistics_focused(void);
bool screen_pause_resume_game(void);
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
struct gutil_hint_row;
const struct gutil_hint_row* screen_statistics_test_row(void);
#endif

#endif
