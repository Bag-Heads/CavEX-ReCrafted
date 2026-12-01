#ifndef CAVEX_STORAGE_MIGRATE_SCREEN_H
#define CAVEX_STORAGE_MIGRATE_SCREEN_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "storage_migrate.h"

/* UI card 17: the first-start "Updating ReCrafted" screen shown while old
 * 0.1.0 / 0.1.1 files are copied. Pure drawing into a caller-given YUYV
 * (Y0 U Y1 V per pixel pair) framebuffer: no VIDEO_*, no console, no heap,
 * no cache flush. On the Wii the caller passes the uncached XFB; a PC test
 * passes a plain buffer.
 *
 * Every rectangle starts on an even x and has an even width, so no pixel
 * pair is ever split, and all text is the 8x16 console font drawn 2x
 * (16x32 per character). Nothing is drawn outside the TV-safe area (40 px
 * left/right, 32 px top/bottom) except the plain background. */
struct storage_migrate_screen_fb {
	void* pixels; /* 4-byte aligned */
	int width, height; /* visible pixels; at least 640 x 480 */
	int stride; /* bytes per line, a multiple of 4 */
};
/* How much of the screen one call repaints: a set of parts. */
enum {
	STORAGE_SCREEN_NONE = 0, /* nothing */
	STORAGE_SCREEN_NAME = 1, /* item name and item count */
	STORAGE_SCREEN_BARS = 2, /* both bars only */
	STORAGE_SCREEN_STEP = 4 | 2, /* step word, both bars */
	STORAGE_SCREEN_ITEM = 4 | 2 | 1, /* step word, item name, item count, both bars */
	STORAGE_SCREEN_FULL = 8 | 4 | 2 | 1, /* background, panel and everything on it */
	/* 17c, added to a scope with the bars: the "This item" bar on screen
	 * already shows this fill (storage_migrate_screen_stripe_same); it is
	 * not painted, so not one pixel of it, the hook's mark included, is
	 * cleared and put back in the displayed framebuffer. */
	STORAGE_SCREEN_SAME_THIS = 16
};
/* Where things are, for the caller's bookkeeping and for tests. */
enum {
	STORAGE_SCREEN_AT_PANEL,
	STORAGE_SCREEN_AT_TITLE,
	STORAGE_SCREEN_AT_STEP,
	STORAGE_SCREEN_AT_NAME,
	STORAGE_SCREEN_AT_THIS_LABEL,
	STORAGE_SCREEN_AT_THIS_BAR,
	STORAGE_SCREEN_AT_OVERALL_BAR,
	STORAGE_SCREEN_AT_OVERALL_LABEL, /* "Overall progress ... Item N of M" */
	STORAGE_SCREEN_AT_SAFETY_1,
	STORAGE_SCREEN_AT_SAFETY_2,
	STORAGE_SCREEN_AT_SAFETY_3,
	STORAGE_SCREEN_AT_STAMP,
	STORAGE_SCREEN_AT_COUNT
};
struct storage_migrate_screen_rect {
	int x, y, w, h;
};
/* Up to this many items get one block each in the overall bar; above it the
 * bar is one plain bar with the same item-weighted fill. */
#define STORAGE_SCREEN_MAX_BLOCKS 70
/* Characters in one text line of the panel. */
#define STORAGE_SCREEN_COLUMNS 33

/* font: 256 glyphs of 16 rows, one byte per row, bit 7 is the left pixel
 * (libogc console_font_8x16). frame moves the stripe that is shown while the
 * item has no byte count yet or is being checked; the caller adds 1 per
 * repaint. False (nothing drawn) when the framebuffer is too small. */
bool storage_migrate_screen_draw(const struct storage_migrate_screen_fb* fb,
	const uint8_t* font, const struct storage_migration_progress* progress,
	const char* build, unsigned frame, int scope);
bool storage_migrate_screen_at(const struct storage_migrate_screen_fb* fb,
	int which, struct storage_migrate_screen_rect* out);
/* "World: <name>", "Beta pack: <name>", "Settings: <name>", "Stats: <name>",
 * or the name alone for an unknown kind. A line that does not fit ends in
 * "...". Bytes outside printable ASCII become '?'. */
void storage_migrate_screen_name(char* out, size_t size, int kind, const char* item);
/* "Getting ready", "Copying" or "Checking". */
const char* storage_migrate_screen_step(int step);
/* True when the "This item" bar shows the moving stripe and not a fill:
 * every step but Copying, and Copying before the item's size is known. */
bool storage_migrate_screen_busy(const struct storage_migration_progress* progress);

/* When to repaint what (round 2, lead decision D1). The copier reports a new
 * step for every file (copy, read back, copy, ...); shown as it comes, the
 * step word and the "This item" bar (fill or stripe) would flicker. So the
 * step word, the bar mode and both bars change only together, and only when
 * the caller says the 500 ms tick is due: whatever is on screen stays for at
 * least 500 ms. A new item shows its name and count at once. Nothing here
 * waits or sleeps: a report that comes too early changes nothing but the
 * name. Start from a zeroed struct. */
struct storage_migrate_screen_pace {
	bool started;
	uint8_t step; /* the step on screen (STORAGE_STEP_*) */
	unsigned item; /* the item on screen */
	unsigned frame; /* stripe place of the bars on screen; pass it to draw */
};
/* Returns the scope to draw now (STORAGE_SCREEN_NONE: nothing) and fills
 * `shown` with what to draw: `now` with the step that is on screen. When the
 * result has STORAGE_SCREEN_BARS the tick was used: the caller starts the
 * next 500 ms. `due` is ignored for the first call (always a full paint). */
int storage_migrate_screen_pace(struct storage_migrate_screen_pace* pace,
	const struct storage_migration_progress* now, bool due,
	struct storage_migration_progress* shown);

/* UI card 17b: the stripe that keeps moving while the copier is silent.
 *
 * A real Wii showed the panel unchanged for up to 15.5 s: the screen is only
 * repainted from the copier's reports, and one slow card operation (no
 * report) froze it. So while the panel is up, the caller's VI retrace hook
 * calls storage_migrate_screen_stripe_field once per field, in interrupt
 * context. Its clock is "fields since the bar was last repainted", by the
 * main thread or by the hook itself (round 2; not "since the last report": a
 * report that comes before the 500 ms tick paints nothing). It does nothing
 * until the bar has stood for STORAGE_STRIPE_QUIET fields (0.6 s at 60 Hz,
 * 0.72 s at 50 Hz); then, and every STORAGE_STRIPE_EVERY fields after that
 * (0.4 s / 0.48 s), it moves one small mark inside the "This item" bar:
 * - bar in stripe mode (no byte count): the same 48 px stripe, one place on;
 * - bar in fill mode: a 48 x 8 px mark in the middle lines of the bar, drawn
 *   in the opposite bar colour (light on the filled part, blue on the empty
 *   part). The fill and its edge stay as painted on the 12 lines above and
 *   below, and the mark is put back exactly when it moves on. It runs the
 *   whole bar round and round: it is never a quantity and no text changes.
 * So a stall never leaves the bar unchanged for longer than
 * STORAGE_STRIPE_QUIET fields, whenever the last report came. QUIET is more
 * than the main thread's 500 ms tick (30 fields at 60 Hz, 25 at 50 Hz) on
 * purpose: at 30 the hook would move just before every paced repaint of a
 * healthy copy.
 * The rule holds in both bar modes, it is not "stripe mode only": the
 * silent stretches come between two files of a Copying item too, where the
 * bar shows a fill, and a rule tied to the stripe mode would leave exactly
 * that case frozen.
 *
 * 17c (real Wii, item 5 of 22, a pack of many small files: whole frame
 * unchanged for 1.68 s): "repainted" means the picture of the bar CHANGED.
 * In fill mode a repaint whose fill is the same pixel pairs as before paints
 * the same picture; with a report a little over 500 ms apart each (36 fields
 * is more than that) such repaints restarted the clock every time and the
 * hook never moved. Now the caller asks _same first; for the same fill it
 * does not paint the bar at all (STORAGE_SCREEN_SAME_THIS: no pixel of the
 * displayed bar is cleared and rewritten, so no field can show the mark
 * missing or half drawn), and _show leaves the clock, the place and the
 * mark alone. A repaint in stripe mode always moves the stripe, so it
 * always counts.
 *
 * Interrupt rules: _field uses no heap, no stdio, no lock, no 64-bit or
 * floating-point value; it writes at most 960 pixel pairs (2 x 48 x 20 px)
 * through the framebuffer pointer given to _arm (the uncached XFB on the
 * Wii) and nothing else but its own counters here.
 *
 * Main thread and hook never paint the bar at the same time. `hold` is the
 * hand-off: the main thread sets it before it paints the bars (_hold) and
 * clears it after it has published what is now on screen (_show); the hook
 * does nothing while it is set. The hook cannot be interrupted by the main
 * thread, so a hook pass is whole before the main thread sees `hold` set,
 * and the main thread's bar repaint (always the whole bar) wipes whatever
 * the hook drew.
 *
 * Round 2: `hold` is volatile, the framebuffer stores are not, so the
 * language alone would let an optimiser (LTO inlines all of this into
 * main.c) move a pixel store across a `hold` store. STORAGE_STRIPE_BARRIER
 * stands on both sides of every `hold` / `bar` store of the main thread: the
 * compiler must have every earlier store done before it and may start no
 * later one before it. On the Wii it is also one `eieio`, which keeps the
 * stores to the uncached XFB and the store to `hold` in program order in the
 * CPU. Main thread only; the hook has none and needs none (it runs whole,
 * interrupts off). A test may define it to watch the order. */
#define STORAGE_STRIPE_QUIET 36
#define STORAGE_STRIPE_EVERY 24
#ifndef STORAGE_STRIPE_BARRIER
#if defined(__PPC__) || defined(__powerpc__)
#define STORAGE_STRIPE_BARRIER() __asm__ __volatile__("eieio" : : : "memory")
#elif defined(__GNUC__)
#define STORAGE_STRIPE_BARRIER() __asm__ __volatile__("" : : : "memory")
#else
#error "STORAGE_STRIPE_BARRIER needs a compiler barrier for this compiler"
#endif
#endif
struct storage_migrate_screen_stripe {
	uint32_t* volatile bar; /* top-left pixel pair of the "This item" bar; NULL: off */
	int32_t line; /* 32-bit words per framebuffer line */
	volatile uint32_t wait; /* fields until the hook's next move; every repaint that changes the bar restarts it */
	volatile uint32_t moves; /* moves the hook made since _arm */
	volatile uint16_t fill; /* fill mode: filled pixel pairs on screen */
	volatile uint8_t place; /* where the stripe / mark is (0..9) */
	volatile uint8_t busy; /* the bar on screen is in stripe mode */
	volatile uint8_t marked; /* fill mode: the hook's mark is on screen at `place` */
	volatile uint8_t hold; /* the main thread owns the bar: the hook does nothing */
};
/* After the first full paint, before the hook is installed. Leaves `hold`
 * set: the first _show releases it. False (and off) when the framebuffer
 * cannot be drawn on. */
bool storage_migrate_screen_stripe_arm(struct storage_migrate_screen_stripe* stripe,
	const struct storage_migrate_screen_fb* fb);
/* Before the main thread paints the bars. Returns the hook's moves so far:
 * added to `frame`, the repainted stripe goes on from where the hook left it. */
unsigned storage_migrate_screen_stripe_hold(struct storage_migrate_screen_stripe* stripe);
/* 17c. After _hold, before the bars are painted: true when the "This item"
 * bar on screen already is the picture `shown` asks for (fill mode, same
 * filled pixel pairs). The caller then adds STORAGE_SCREEN_SAME_THIS to the
 * scope. False while the stripe is off. */
bool storage_migrate_screen_stripe_same(const struct storage_migrate_screen_stripe* stripe,
	const struct storage_migration_progress* shown);
/* After the main thread painted the bars with `shown` and `frame`: tells the
 * hook what is on screen and releases `hold`. A repaint that changed the bar
 * restarts the hook's clock (STORAGE_STRIPE_QUIET fields from this repaint);
 * for the same fill (17c, _same: the caller did not paint the bar) nothing
 * of the hook's state changes. */
void storage_migrate_screen_stripe_show(struct storage_migrate_screen_stripe* stripe,
	const struct storage_migration_progress* shown, unsigned frame);
/* Before the hook is taken out and before anything else gets the
 * framebuffer: from here on a field writes nothing, whoever still calls it. */
void storage_migrate_screen_stripe_off(struct storage_migrate_screen_stripe* stripe);
/* One VI field (interrupt context). */
void storage_migrate_screen_stripe_field(struct storage_migrate_screen_stripe* stripe);
/* Messages that were printed while the screen owned the framebuffer (the
 * console is detached then). They are kept here, in order, and the caller
 * prints them once the screen is over. Text beyond the buffer is counted,
 * never written: `lost` bytes in `lost_lines` lines (a line that lost any
 * byte counts once, the cut one included, however many writes it came in).
 * `text` is always NUL-terminated. Zero to reset. */
struct storage_migrate_screen_notes {
	size_t used, lost, lost_lines;
	bool lost_open; /* the last lost byte did not end its line */
	char text[1024];
};
void storage_migrate_screen_note(struct storage_migrate_screen_notes* notes,
	const char* bytes, size_t length);
#endif
