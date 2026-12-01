#include "storage_migrate_screen.h"
#include <stdio.h>
#include <string.h>

/* UI card 17. The picture is laid out for 640 x 480 and centred in a larger
 * framebuffer (PAL). All coordinates below are in that 640 x 480 frame.
 * Layout and colours follow the approved mockup (Sol, 2026-11-19) with the
 * maintainer's changes: a labelled "This item" bar in place of the corner
 * marker, the item kind in front of the name, plain step words and a dim
 * build stamp under the panel. */
#define FRAME_W 640
#define FRAME_H 480
#define TEXT_X 56
#define TEXT_W (STORAGE_SCREEN_COLUMNS * 16)
#define OVERALL_PAIRS (TEXT_W / 2)
/* The stripe: 48 px wide, 10 places 32 px apart, 16 px clear of both ends. */
#define STRIPE_W 48
#define STRIPE_STEP 32
#define STRIPE_PLACES 10

/* Y U Y V of one pixel pair, as the bytes lie in memory (BT.601, video range). */
enum {
	C_SHELL = 0x3F8A3F76, /* dark blue background  #263B4B */
	C_BORDER = 0x2787277A, /* panel frame          #111D28 */
	C_PANEL = 0xE681E67F, /* panel                 #F7FAFC */
	C_TITLE = 0xD686D67A, /* title strip           #DCE9F3 */
	C_FOOTER = 0xDD84DD7C, /* safety band          #E8F0F6 */
	C_INK = 0x2D8A2D76, /* text                    #122536 */
	C_SECOND = 0x528E5273, /* labels               #385268 */
	C_EMPTY = 0xC288C278, /* empty bar             #C2D3E0 */
	C_FILL = 0x5B9C5B5F, /* filled bar (blue)      #23678F */
	C_RULE = 0xA68CA675, /* thin lines             #9CB3C6 */
	C_STAMP = 0x9A8B9A75 /* dim build stamp        #8FA6B8 */
};

static const struct storage_migrate_screen_rect s_at[STORAGE_SCREEN_AT_COUNT] = {
	[STORAGE_SCREEN_AT_PANEL] = {40, 32, 560, 380},
	[STORAGE_SCREEN_AT_TITLE] = {TEXT_X, 44, TEXT_W, 32},
	[STORAGE_SCREEN_AT_STEP] = {TEXT_X, 94, 13 * 16, 32}, /* "Getting ready" */
	[STORAGE_SCREEN_AT_NAME] = {TEXT_X, 128, TEXT_W, 32},
	[STORAGE_SCREEN_AT_THIS_LABEL] = {TEXT_X, 166, 9 * 16, 32},
	[STORAGE_SCREEN_AT_THIS_BAR] = {216, 172, 368, 20},
	[STORAGE_SCREEN_AT_OVERALL_BAR] = {TEXT_X, 204, TEXT_W, 28},
	[STORAGE_SCREEN_AT_OVERALL_LABEL] = {TEXT_X, 236, TEXT_W, 32},
	[STORAGE_SCREEN_AT_SAFETY_1] = {TEXT_X, 282, TEXT_W, 32},
	[STORAGE_SCREEN_AT_SAFETY_2] = {TEXT_X, 326, TEXT_W, 32},
	[STORAGE_SCREEN_AT_SAFETY_3] = {TEXT_X, 358, TEXT_W, 32},
	[STORAGE_SCREEN_AT_STAMP] = {TEXT_X, 416, TEXT_W, 32},
};

struct target {
	uint32_t* origin; /* the frame's top-left pixel pair */
	int line; /* 32-bit words per framebuffer line */
	const uint8_t* font;
};
static bool target_of(const struct storage_migrate_screen_fb* fb, struct target* t) {
	if(!fb || !fb->pixels || fb->width < FRAME_W || fb->height < FRAME_H
	   || fb->stride < fb->width * 2 || (fb->stride & 3))
		return false;
	t->line = fb->stride / 4;
	t->origin = (uint32_t*)fb->pixels + (size_t)((fb->height - FRAME_H) / 2) * t->line
		+ (fb->width - FRAME_W) / 4;
	return true;
}
/* The four bytes in memory order as one word (the identity on the Wii). */
static uint32_t word_of(uint32_t yuyv) {
	uint8_t bytes[4] = {(uint8_t)(yuyv >> 24), (uint8_t)(yuyv >> 16), (uint8_t)(yuyv >> 8), (uint8_t)yuyv};
	uint32_t word;
	memcpy(&word, bytes, sizeof(word));
	return word;
}
static void fill_words(uint32_t* at, int line, int pairs, int h, uint32_t yuyv) {
	uint32_t word = word_of(yuyv);
	for(; h > 0; h--, at += line)
		for(int i = 0; i < pairs; i++) at[i] = word;
}
/* x and w are even by construction: only whole pixel pairs are written. */
static void fill(const struct target* t, int x, int y, int w, int h, uint32_t yuyv) {
	fill_words(t->origin + (size_t)y * t->line + x / 2, t->line, w / 2, h, yuyv);
}
/* Exactly `columns` 16 x 32 cells, padded with spaces, paper included, so a
 * shorter line leaves nothing of a longer one behind. */
static void text(const struct target* t, const struct storage_migrate_screen_rect* r,
	const char* s, uint32_t ink, uint32_t paper) {
	uint32_t on = word_of(ink), off = word_of(paper);
	uint32_t* cell = t->origin + (size_t)r->y * t->line + r->x / 2;
	for(int column = 0; column < r->w / 16; column++, cell += 8) {
		unsigned ch = *s ? (unsigned char)*s++ : ' ';
		const uint8_t* glyph = t->font + ch * 16;
		uint32_t* out = cell;
		for(int row = 0; row < 16; row++, out += 2 * t->line) {
			unsigned bits = glyph[row];
			for(int bit = 0; bit < 8; bit++)
				out[bit] = out[t->line + bit] = bits & (0x80u >> bit) ? on : off;
		}
	}
}

void storage_migrate_screen_name(char* out, size_t size, int kind, const char* item) {
	static const char* const prefix[] = {
		[STORAGE_ITEM_UNKNOWN] = "", [STORAGE_ITEM_WORLD] = "World: ",
		[STORAGE_ITEM_PACK] = "Beta pack: ", [STORAGE_ITEM_SETTINGS] = "Settings: ",
		[STORAGE_ITEM_STATS] = "Stats: "};
	char line[STORAGE_SCREEN_COLUMNS + 2];
	size_t n = 0;
	const char* lead = kind > STORAGE_ITEM_UNKNOWN && kind <= STORAGE_ITEM_STATS ? prefix[kind] : "";
	for(; *lead; lead++) line[n++] = *lead;
	for(; item && *item && n < sizeof(line) - 1; item++) {
		unsigned char ch = (unsigned char)*item;
		line[n++] = ch >= 32 && ch < 127 ? (char)ch : '?';
	}
	if(n > STORAGE_SCREEN_COLUMNS) {
		n = STORAGE_SCREEN_COLUMNS;
		memcpy(line + n - 3, "...", 3);
	}
	if(!size) return;
	if(n > size - 1) n = size - 1;
	memcpy(out, line, n);
	out[n] = 0;
}
const char* storage_migrate_screen_step(int step) {
	return step == STORAGE_STEP_COPYING ? "Copying"
		: step == STORAGE_STEP_CHECKING ? "Checking" : "Getting ready";
}
bool storage_migrate_screen_busy(const struct storage_migration_progress* p) {
	return !p->total_bytes || p->step != STORAGE_STEP_COPYING;
}

static void draw_step(const struct target* t, const struct storage_migration_progress* p) {
	text(t, &s_at[STORAGE_SCREEN_AT_STEP], storage_migrate_screen_step(p->step), C_SECOND, C_PANEL);
}
static void draw_name(const struct target* t, const struct storage_migration_progress* p) {
	char line[STORAGE_SCREEN_COLUMNS + 1];
	storage_migrate_screen_name(line, sizeof(line), p->kind, p->item);
	text(t, &s_at[STORAGE_SCREEN_AT_NAME], line, C_INK, C_PANEL);
	/* "Overall progress" on the left, the count on the right of one line. A
	 * count too long for that keeps all its digits and shortens the label. */
	char count[40], both[STORAGE_SCREEN_COLUMNS + sizeof(count)];
	int digits = snprintf(count, sizeof(count), "Item %u of %u", p->item_index, p->item_total);
	if(digits > STORAGE_SCREEN_COLUMNS) digits = STORAGE_SCREEN_COLUMNS;
	const char* label = digits + 17 <= STORAGE_SCREEN_COLUMNS ? "Overall progress"
		: digits + 8 <= STORAGE_SCREEN_COLUMNS ? "Overall" : "";
	snprintf(both, sizeof(both), "%-*s%.*s", STORAGE_SCREEN_COLUMNS - digits, label, digits, count);
	text(t, &s_at[STORAGE_SCREEN_AT_OVERALL_LABEL], both, C_SECOND, C_PANEL);
}
/* Filled pixel pairs of the "This item" bar in fill mode (total is not 0). */
static int this_pairs(const struct storage_migration_progress* p) {
	uint64_t total = p->total_bytes;
	uint64_t copied = p->copied_bytes < total ? p->copied_bytes : total;
	return (int)((uint64_t)(s_at[STORAGE_SCREEN_AT_THIS_BAR].w / 2) * copied / total);
}
static void draw_bars(const struct target* t, const struct storage_migration_progress* p, unsigned frame, bool this_bar) {
	uint64_t total = p->total_bytes;
	uint64_t copied = p->copied_bytes < total ? p->copied_bytes : total;
	/* This item: its own bytes while they are copied; the stripe while the
	 * item is measured or read back. The stripe is never a quantity. */
	const struct storage_migrate_screen_rect* r = &s_at[STORAGE_SCREEN_AT_THIS_BAR];
	if(this_bar) {
		fill(t, r->x, r->y, r->w, r->h, C_EMPTY);
		if(storage_migrate_screen_busy(p))
			fill(t, r->x + 16 + STRIPE_STEP * (int)(frame % STRIPE_PLACES), r->y, STRIPE_W, r->h, C_FILL);
		else
			fill(t, r->x, r->y, 2 * this_pairs(p), r->h, C_FILL);
	}
	/* Overall: one block per item, every item the same weight; the current
	 * block fills by this item's fraction. Too many items for blocks: one
	 * plain bar with the same weighting. An item whose bytes are all copied
	 * fills its block to the last pixel pair (round 2), the last item too. */
	r = &s_at[STORAGE_SCREEN_AT_OVERALL_BAR];
	unsigned count = p->item_total ? p->item_total : 1;
	unsigned index = p->item_index < 1 ? 1 : p->item_index > count ? count : p->item_index;
	unsigned cells = count <= STORAGE_SCREEN_MAX_BLOCKS ? count : 1;
	for(unsigned cell = 0; cell < cells; cell++) {
		int x = 2 * (int)(cell * OVERALL_PAIRS / cells);
		int end = 2 * (int)((cell + 1) * OVERALL_PAIRS / cells);
		bool last = cell + 1 == cells;
		int span = end - x - (last ? 0 : 2), filled = 0;
		if(cells == 1 && count > 1) {
			uint64_t part = total ? copied * 65536 / total : 0;
			filled = 2 * (int)(OVERALL_PAIRS * ((uint64_t)(index - 1) * 65536 + part)
				/ ((uint64_t)count * 65536));
		} else if(cell + 1 < index) {
			filled = span;
		} else if(cell + 1 == index && total) {
			filled = 2 * (int)((uint64_t)(span / 2) * copied / total);
		}
		fill(t, r->x + x, r->y, filled, r->h, C_FILL);
		fill(t, r->x + x + filled, r->y, span - filled, r->h, C_EMPTY);
		if(!last) fill(t, r->x + end - 2, r->y, 2, r->h, C_PANEL);
	}
}

bool storage_migrate_screen_at(const struct storage_migrate_screen_fb* fb,
	int which, struct storage_migrate_screen_rect* out) {
	struct target t;
	if(which < 0 || which >= STORAGE_SCREEN_AT_COUNT || !target_of(fb, &t)) return false;
	*out = s_at[which];
	out->x += (fb->width - FRAME_W) / 4 * 2;
	out->y += (fb->height - FRAME_H) / 2;
	return true;
}
bool storage_migrate_screen_draw(const struct storage_migrate_screen_fb* fb,
	const uint8_t* font, const struct storage_migration_progress* p,
	const char* build, unsigned frame, int scope) {
	struct target t;
	if(!font || !p || !target_of(fb, &t)) return false;
	t.font = font;
	if(scope & (STORAGE_SCREEN_FULL & ~STORAGE_SCREEN_ITEM)) {
		/* Every visible pixel: whatever the console or an earlier screen
		 * left on this framebuffer is gone. */
		fill_words(fb->pixels, t.line, fb->width / 2, fb->height, C_SHELL);
		fill(&t, 40, 32, 560, 380, C_BORDER);
		fill(&t, 42, 34, 556, 52, C_TITLE);
		fill(&t, 42, 86, 556, 2, C_RULE);
		fill(&t, 42, 88, 556, 188, C_PANEL);
		fill(&t, 42, 276, 556, 2, C_RULE);
		fill(&t, 42, 278, 556, 132, C_FOOTER);
		text(&t, &s_at[STORAGE_SCREEN_AT_TITLE], "Updating ReCrafted", C_INK, C_TITLE);
		text(&t, &s_at[STORAGE_SCREEN_AT_THIS_LABEL], "This item", C_SECOND, C_PANEL);
		text(&t, &s_at[STORAGE_SCREEN_AT_SAFETY_1], "Your old files are kept", C_INK, C_FOOTER);
		text(&t, &s_at[STORAGE_SCREEN_AT_SAFETY_2], "Turning the Wii off is safe.", C_INK, C_FOOTER);
		text(&t, &s_at[STORAGE_SCREEN_AT_SAFETY_3], "Copying starts again next time.", C_INK, C_FOOTER);
		char stamp[STORAGE_SCREEN_COLUMNS + 1];
		storage_migrate_screen_name(stamp, sizeof(stamp), STORAGE_ITEM_UNKNOWN, build);
		text(&t, &s_at[STORAGE_SCREEN_AT_STAMP], stamp, C_STAMP, C_SHELL);
	}
	if(scope & (STORAGE_SCREEN_STEP & ~STORAGE_SCREEN_BARS)) draw_step(&t, p);
	if(scope & STORAGE_SCREEN_NAME) draw_name(&t, p);
	if(scope & STORAGE_SCREEN_BARS) draw_bars(&t, p, frame, !(scope & STORAGE_SCREEN_SAME_THIS));
	return true;
}

/* Round 2 (D1). The step word, the bar mode and the bars are one unit: they
 * are repainted together, on the caller's 500 ms tick and never between two
 * ticks, so each stays on screen for at least 500 ms however often the
 * copier changes its step. Only the name of a new item does not wait. */
int storage_migrate_screen_pace(struct storage_migrate_screen_pace* pace,
	const struct storage_migration_progress* now, bool due,
	struct storage_migration_progress* shown) {
	int scope = STORAGE_SCREEN_NONE;
	if(!pace->started) {
		pace->started = true;
		pace->step = now->step;
		pace->frame = 0;
		scope = STORAGE_SCREEN_FULL;
	} else {
		if(pace->item != now->item_index) scope |= STORAGE_SCREEN_NAME;
		if(due) {
			scope |= pace->step != now->step ? STORAGE_SCREEN_STEP : STORAGE_SCREEN_BARS;
			pace->step = now->step;
			pace->frame++;
		}
	}
	pace->item = now->item_index;
	*shown = *now;
	shown->step = pace->step;
	return scope;
}
void storage_migrate_screen_note(struct storage_migrate_screen_notes* notes,
	const char* bytes, size_t length) {
	size_t room = sizeof(notes->text) - 1 - notes->used;
	size_t kept = length < room ? length : room;
	if(kept) memcpy(notes->text + notes->used, bytes, kept);
	notes->used += kept;
	notes->lost += length - kept;
	for(size_t i = kept; i < length; i++) {
		if(!notes->lost_open) notes->lost_lines++;
		notes->lost_open = bytes[i] != '\n';
	}
	notes->text[notes->used] = 0;
}

/* UI card 17b: the stripe the VI retrace hook moves while the copier is
 * silent (see the header). The mark of the fill mode: the middle 8 of the
 * bar's 20 lines. */
#define MARK_Y 6
#define MARK_H 8
bool storage_migrate_screen_stripe_arm(struct storage_migrate_screen_stripe* s,
	const struct storage_migrate_screen_fb* fb) {
	struct target t;
	STORAGE_STRIPE_BARRIER();
	s->hold = 1;
	s->bar = NULL;
	STORAGE_STRIPE_BARRIER();
	if(!target_of(fb, &t)) return false;
	const struct storage_migrate_screen_rect* r = &s_at[STORAGE_SCREEN_AT_THIS_BAR];
	s->line = t.line;
	s->moves = 0;
	s->wait = STORAGE_STRIPE_QUIET;
	s->fill = 0;
	s->place = s->busy = s->marked = 0;
	s->bar = t.origin + (size_t)r->y * t.line + r->x / 2;
	STORAGE_STRIPE_BARRIER();
	return true;
}
unsigned storage_migrate_screen_stripe_hold(struct storage_migrate_screen_stripe* s) {
	/* Round 2: no pixel store of the repaint that follows may be moved in
	 * front of this `hold` store (see STORAGE_STRIPE_BARRIER). */
	STORAGE_STRIPE_BARRIER();
	s->hold = 1;
	STORAGE_STRIPE_BARRIER();
	return s->moves;
}
/* 17c: fill mode on screen and fill mode asked for, with the same filled
 * pixel pairs: the bar on screen already is that picture. */
bool storage_migrate_screen_stripe_same(const struct storage_migrate_screen_stripe* s,
	const struct storage_migration_progress* shown) {
	return s->bar && !s->busy && !storage_migrate_screen_busy(shown) && (unsigned)this_pairs(shown) == s->fill;
}
void storage_migrate_screen_stripe_show(struct storage_migrate_screen_stripe* s,
	const struct storage_migration_progress* shown, unsigned frame) {
	/* Round 2: every pixel store of the repaint is done before the state
	 * changes, and nothing after this function is moved in front of the
	 * release. */
	STORAGE_STRIPE_BARRIER();
	s->hold = 1;
	/* 17c: the same fill as before is the same picture (the caller did not
	 * paint the bar, STORAGE_SCREEN_SAME_THIS): the hook's clock, its place
	 * and its mark stay as they are, so reports that change nothing cannot
	 * keep the mark away. Anything else is a new picture. */
	if(!storage_migrate_screen_stripe_same(s, shown)) {
		s->busy = storage_migrate_screen_busy(shown);
		s->fill = (uint16_t)(s->busy ? 0 : this_pairs(shown));
		s->place = (uint8_t)(frame % STRIPE_PLACES);
		s->marked = 0;
		s->wait = STORAGE_STRIPE_QUIET; /* the bar on screen changed now */
	}
	STORAGE_STRIPE_BARRIER();
	s->hold = 0;
	STORAGE_STRIPE_BARRIER();
}
void storage_migrate_screen_stripe_off(struct storage_migrate_screen_stripe* s) {
	STORAGE_STRIPE_BARRIER();
	s->hold = 1;
	s->bar = NULL;
	/* Round 2: whatever the next owner writes to the framebuffer comes
	 * after these two stores. */
	STORAGE_STRIPE_BARRIER();
}
/* Interrupt context from here on: 32-bit integers only. One stripe-sized
 * block (24 pixel pairs wide) at `place`: `left` up to pair `split` of the
 * bar, `right` from there on. */
static void stripe_put(uint32_t* bar, int line, unsigned place,
	int y, int h, uint32_t left, uint32_t right, unsigned split) {
	unsigned from = (16 + STRIPE_STEP * place) / 2;
	uint32_t a = word_of(left), b = word_of(right);
	uint32_t* at = bar + y * line + from;
	for(; h > 0; h--, at += line)
		for(unsigned i = 0; i < STRIPE_W / 2; i++) at[i] = from + i < split ? a : b;
}
void storage_migrate_screen_stripe_field(struct storage_migrate_screen_stripe* s) {
	uint32_t* bar = s->bar;
	int line = s->line;
	if(s->hold || !bar) return;
	/* Fields until the next move, counted from the last repaint of the bar:
	 * the main thread's (_show: STORAGE_STRIPE_QUIET) or this hook's own. */
	uint32_t wait = s->wait - 1;
	s->wait = wait;
	if(wait) return;
	s->wait = STORAGE_STRIPE_EVERY;
	unsigned place = s->place, next = (place + 1) % STRIPE_PLACES, fill = s->fill;
	if(s->busy) {
		/* The painted stripe, one place on. */
		stripe_put(bar, line, place, 0, s_at[STORAGE_SCREEN_AT_THIS_BAR].h, C_EMPTY, C_EMPTY, 0);
		stripe_put(bar, line, next, 0, s_at[STORAGE_SCREEN_AT_THIS_BAR].h, C_FILL, C_FILL, 0);
	} else {
		/* The bar under the old mark back as it was painted, then the mark
		 * at the next place in the opposite colours. */
		if(s->marked) stripe_put(bar, line, place, MARK_Y, MARK_H, C_FILL, C_EMPTY, fill);
		stripe_put(bar, line, next, MARK_Y, MARK_H, C_EMPTY, C_FILL, fill);
		s->marked = 1;
	}
	s->place = (uint8_t)next;
	s->moves++;
}
