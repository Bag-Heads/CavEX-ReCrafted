/* Main-thread statistics exit transaction. Controller bindings stay shared. */
#ifndef SCREEN_STATS_SAVE_H
#define SCREEN_STATS_SAVE_H
#include <stdbool.h>
#include <stdint.h>
#include "../../graphics/gui_util.h"
#include "../../platform/time.h"
struct input_player_frame;
enum stats_exit_result { STATS_EXIT_NONE, STATS_EXIT_BACK, STATS_EXIT_SAVED, STATS_EXIT_WITHOUT_SAVE };
struct stats_exit_dialog {
	bool active, failed, armed, pointer_available;
	unsigned mask, selected, needed;
	uint32_t target[2];
	struct gutil_menu_focus focus;
	enum gutil_menu_origin origin;
	float px, py, angle;
	enum input_category category;
	bool category_seen;
	/* UI card 10 r3: the settled-pointer rule's state for the three answers
	 * (gutil_settled_activate, gui_util.h); one per dialog, so one per owner. */
	struct gutil_settle settle;
	/* DESIGN-BUILD 11-22 (r20 "saving"): when the wait began, for the saving
	 * box's busy bar. Draw-only. */
	ptime_t wait_since;
};
/* r20 "saving": full screen, the WAITING state is the saving box (110,132,
 * 420x150) -- "Saving your world...", the busy bar, "Please don't turn off
 * the Wii." -- with NO button and no hint (it closes by itself; Close / Home
 * still go back, as before). A failure is the locked "Save failed" card with
 * its three answers, unchanged; a split pane keeps its card in both states
 * (the split "leaving" picture is a wave-2 card). Number of answers the
 * pointer, the D-pad and Select can reach: */
static inline unsigned stats_exit_answers(bool failed, int h) {
	return failed ? 3u : h < 480 ? 1u : 0u;
}
#define STATS_SAVING_LINE "Saving your world..."
#define STATS_SAVING_NOTE "Please don't turn off the Wii."
/* UI card 10: the card's geometry, shared by the draw and the pointer.
 * buttons[] = Back, Retry, Quit without saving (one row). */
struct stats_exit_layout {
	struct gutil_button_bounds panel, strip, buttons[3];
	int text_x, lines, line_y[3];
};
void stats_exit_layout(int width, int height, struct stats_exit_layout* out);
/* Pure owned input and production persistence poll, also used by tests. */
void stats_exit_open(struct stats_exit_dialog*, unsigned mask);
enum stats_exit_result stats_exit_update(struct stats_exit_dialog*,
	const struct input_player_frame*, int x, int y, int width, int height);
void stats_exit_render(const struct stats_exit_dialog*, const struct input_player_frame*, int width, int height);
void screen_stats_save_open(unsigned owner, unsigned mask,
	void (*done)(void*, enum stats_exit_result), void* user);
/* An already-failed terminal save: require user Retry before any new write. */
void screen_stats_save_error(unsigned owner, unsigned mask,
	void (*done)(void*, enum stats_exit_result), void* user);
bool screen_stats_save_active(unsigned owner);
bool screen_stats_save_update(unsigned owner, const struct input_player_frame*, int x, int y, int w, int h);
void screen_stats_save_render(unsigned owner, const struct input_player_frame*, int w, int h);
/* Providers must be quiescent. Interactive mode keeps input/render/events
 * alive; either local controller can answer. Unattended hw_run mode retries
 * twice, then attempts .unsaved and exits, with a 480-poll overall budget.
 * Filesystem calls themselves are synchronous main-thread platform calls. */
#define STATS_QUIT_MAX_POLLS 480u
bool screen_stats_save_quit(bool unattended);
#endif
