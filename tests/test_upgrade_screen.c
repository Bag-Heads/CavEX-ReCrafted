/* UI card 17: the first-start "Updating ReCrafted" copy screen, rendered into
 * a PC buffer exactly as main.c renders it into the Wii XFB.
 *
 * The font here is NOT a real font: glyph row 0 is the character code and
 * row 1 its complement, so the test can read every drawn line back from the
 * pixels. Set UI17_DUMP_DIR (and UI17_FONT = a 4,096-byte 8x16 font file) to
 * also write three .ppm pictures for a human to look at. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "platform/storage_migrate_screen.h"

#define GUARD 0xA5
static uint8_t test_font[4096];
struct canvas {
	struct storage_migrate_screen_fb fb;
	uint32_t* words;
	size_t bytes;
};
static struct canvas canvas_new(int width, int height, int stride) {
	struct canvas c = {.bytes = (size_t)stride * height};
	c.words = malloc(c.bytes + 64);
	assert(c.words);
	memset(c.words, GUARD, c.bytes + 64);
	c.fb = (struct storage_migrate_screen_fb) {c.words, width, height, stride};
	return c;
}
static struct canvas canvas_copy(const struct canvas* from) {
	struct canvas c = canvas_new(from->fb.width, from->fb.height, from->fb.stride);
	memcpy(c.words, from->words, from->bytes + 64);
	return c;
}
static const uint8_t* pair_at(const struct canvas* c, int x, int y) {
	assert(x >= 0 && x < c->fb.width && y >= 0 && y < c->fb.height);
	return (const uint8_t*)c->words + (size_t)y * c->fb.stride + (size_t)(x / 2) * 4;
}
/* One number per pixel: its luma and the pair's two chroma bytes. */
static uint32_t pixel(const struct canvas* c, int x, int y) {
	const uint8_t* p = pair_at(c, x, y);
	return (uint32_t)p[(x & 1) * 2] << 16 | (uint32_t)p[1] << 8 | p[3];
}
static struct storage_migrate_screen_rect at(const struct canvas* c, int which) {
	struct storage_migrate_screen_rect r;
	assert(storage_migrate_screen_at(&c->fb, which, &r));
	assert(r.x % 2 == 0 && r.w % 2 == 0 && r.w > 0 && r.h > 0);
	/* Everything named sits inside the TV-safe area. */
	assert(r.x >= 40 && r.x + r.w <= c->fb.width - 40);
	assert(r.y >= 32 && r.y + r.h <= c->fb.height - 32);
	return r;
}
static bool inside(const struct storage_migrate_screen_rect* r, int x, int y) {
	return x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h;
}
/* Read one 2x text line back out of the pixels (see the font note above). */
static void read_line(const struct canvas* c, int which, char* out, size_t size) {
	struct storage_migrate_screen_rect r = at(c, which);
	assert(r.h == 32 && r.w % 16 == 0 && (size_t)(r.w / 16) < size);
	int n = r.w / 16;
	for(int i = 0; i < n; i++) {
		int x = r.x + i * 16;
		uint32_t paper = pixel(c, x, r.y); /* bit 7 of an ASCII code is 0 */
		unsigned code = 0;
		for(int bit = 0; bit < 8; bit++) {
			uint32_t a = pixel(c, x + bit * 2, r.y), b = pixel(c, x + bit * 2, r.y + 2);
			assert(a != b && "a glyph cell must hold row 0 and its complement");
			assert(a == pixel(c, x + bit * 2 + 1, r.y + 1) && "2x glyph pixels are 2x2");
			if(a != paper) code |= 0x80u >> bit;
		}
		out[i] = (char)code;
	}
	while(n && out[n - 1] == ' ') n--;
	out[n] = 0;
}
static bool draw(struct canvas* c, const struct storage_migration_progress* p,
	unsigned frame, int scope) {
	return storage_migrate_screen_draw(&c->fb, test_font, p, "Build ui17_test", frame, scope);
}
/* Rules that hold for every picture. */
static void check_frame(const struct canvas* c) {
	const uint8_t* bytes = (const uint8_t*)c->words;
	uint32_t shell = pixel(c, 0, 0);
	for(int y = 0; y < c->fb.height; y++) {
		for(int x = 0; x < c->fb.width; x += 2) {
			const uint8_t* p = pair_at(c, x, y);
			/* Even x and even widths: both pixels of a pair are one colour. */
			assert(p[0] == p[2]);
			if(x < 40 || x >= c->fb.width - 40 || y < 32 || y >= c->fb.height - 32)
				assert(pixel(c, x, y) == shell && "only background outside the TV-safe area");
			/* No yellow: BT.601 back to RGB, red and green never both well above blue. */
			double Y = (p[0] - 16) * 1.164, U = p[1] - 128, V = p[3] - 128;
			double r = Y + 1.596 * V, g = Y - 0.392 * U - 0.813 * V, b = Y + 2.017 * U;
			assert(!(r > b + 40 && g > b + 40));
		}
		for(int x = c->fb.width * 2; x < c->fb.stride; x++)
			assert(bytes[(size_t)y * c->fb.stride + x] == GUARD && "line padding is not ours");
	}
	for(size_t i = 0; i < 64; i++) assert(bytes[c->bytes + i] == GUARD);
}
/* Pixels of `colour` along the middle line of a bar, and where the first is. */
static int run(const struct canvas* c, int which, uint32_t colour, int* first) {
	struct storage_migrate_screen_rect r = at(c, which);
	int n = 0;
	if(first) *first = -1;
	for(int x = r.x; x < r.x + r.w; x++) {
		if(pixel(c, x, r.y + r.h / 2) != colour) continue;
		if(first && !n) *first = x - r.x;
		n++;
	}
	/* A bar is the same on every one of its lines. */
	for(int y = r.y; y < r.y + r.h; y++)
		for(int x = r.x; x < r.x + r.w; x++)
			assert(pixel(c, x, y) == pixel(c, x, r.y));
	return n;
}
static void no_percent(const struct canvas* c) {
	char line[64];
	for(int which = STORAGE_SCREEN_AT_TITLE; which <= STORAGE_SCREEN_AT_SAFETY_3; which++) {
		if(which == STORAGE_SCREEN_AT_THIS_BAR || which == STORAGE_SCREEN_AT_OVERALL_BAR) continue;
		read_line(c, which, line, sizeof(line));
		assert(!strchr(line, '%'));
		if(which == STORAGE_SCREEN_AT_STEP || which == STORAGE_SCREEN_AT_THIS_LABEL)
			assert(!strpbrk(line, "0123456789") && "no byte counts, no percent");
	}
}
/* The only places two pictures may differ. */
static void only_changed(const struct canvas* a, const struct canvas* b, const int* where, int count) {
	struct storage_migrate_screen_rect r[8];
	assert(count <= 8);
	for(int i = 0; i < count; i++) r[i] = at(a, where[i]);
	for(int y = 0; y < a->fb.height; y++) {
		for(int x = 0; x < a->fb.width; x++) {
			if(pixel(a, x, y) == pixel(b, x, y)) continue;
			bool ok = false;
			for(int i = 0; i < count; i++) ok = ok || inside(&r[i], x, y);
			if(!ok) fprintf(stderr, "pixel %d,%d changed outside the repaint scope\n", x, y);
			assert(ok);
		}
	}
}
static bool same(const struct canvas* a, const struct canvas* b) {
	return !memcmp(a->words, b->words, a->bytes + 64);
}

static void test_names(void) {
	char line[64];
	storage_migrate_screen_name(line, sizeof(line), STORAGE_ITEM_WORLD, "My World");
	assert(!strcmp(line, "World: My World"));
	storage_migrate_screen_name(line, sizeof(line), STORAGE_ITEM_PACK, "beta-1.7.3");
	assert(!strcmp(line, "Beta pack: beta-1.7.3"));
	storage_migrate_screen_name(line, sizeof(line), STORAGE_ITEM_SETTINGS, "config.json");
	assert(!strcmp(line, "Settings: config.json"));
	storage_migrate_screen_name(line, sizeof(line), STORAGE_ITEM_STATS, "stats_Player.dat");
	assert(!strcmp(line, "Stats: stats_Player.dat"));
	storage_migrate_screen_name(line, sizeof(line), STORAGE_ITEM_UNKNOWN, "mystery");
	assert(!strcmp(line, "mystery"));
	storage_migrate_screen_name(line, sizeof(line), 200, "mystery");
	assert(!strcmp(line, "mystery"));
	/* Exactly one line long is shown whole; one more ends in "...". */
	storage_migrate_screen_name(line, sizeof(line), STORAGE_ITEM_WORLD, "abcdefghijklmnopqrstuvwxyz");
	assert(strlen(line) == STORAGE_SCREEN_COLUMNS && !strcmp(line, "World: abcdefghijklmnopqrstuvwxyz"));
	storage_migrate_screen_name(line, sizeof(line), STORAGE_ITEM_WORLD, "abcdefghijklmnopqrstuvwxyz0");
	assert(strlen(line) == STORAGE_SCREEN_COLUMNS && !strcmp(line, "World: abcdefghijklmnopqrstuvw..."));
	storage_migrate_screen_name(line, sizeof(line), STORAGE_ITEM_UNKNOWN,
		"a very long name that goes on and on past the edge of the panel");
	assert(strlen(line) == STORAGE_SCREEN_COLUMNS && !strcmp(line + 30, "...")
		&& !strncmp(line, "a very long name that goes on ", 30));
	storage_migrate_screen_name(line, sizeof(line), STORAGE_ITEM_WORLD, "caf\xC3\xA9\x01");
	assert(!strcmp(line, "World: caf???"));
	/* A small buffer is never overrun. */
	char small[8];
	memset(small, GUARD, sizeof(small));
	storage_migrate_screen_name(small, 6, STORAGE_ITEM_WORLD, "abc");
	assert(strlen(small) <= 5 && (uint8_t)small[6] == GUARD);
	assert(!strcmp(storage_migrate_screen_step(STORAGE_STEP_READY), "Getting ready"));
	assert(!strcmp(storage_migrate_screen_step(STORAGE_STEP_COPYING), "Copying"));
	assert(!strcmp(storage_migrate_screen_step(STORAGE_STEP_CHECKING), "Checking"));
	puts("PASS names: kind prefixes, unknown kind = name alone, long names end \"...\", plain step words");
}

static uint32_t s_fill, s_empty;
static void test_layout(void) {
	struct canvas c = canvas_new(640, 480, 1280);
	struct storage_migration_progress p = {.item = "beta-1.7.3", .kind = STORAGE_ITEM_PACK,
		.step = STORAGE_STEP_COPYING, .item_index = 6, .item_total = 19,
		.copied_bytes = 37087376, .total_bytes = 37087376};
	assert(draw(&c, &p, 0, STORAGE_SCREEN_FULL));
	check_frame(&c);
	no_percent(&c);
	char line[64];
	read_line(&c, STORAGE_SCREEN_AT_TITLE, line, sizeof(line));
	assert(!strcmp(line, "Updating ReCrafted"));
	read_line(&c, STORAGE_SCREEN_AT_STEP, line, sizeof(line));
	assert(!strcmp(line, "Copying"));
	read_line(&c, STORAGE_SCREEN_AT_NAME, line, sizeof(line));
	assert(!strcmp(line, "Beta pack: beta-1.7.3"));
	read_line(&c, STORAGE_SCREEN_AT_THIS_LABEL, line, sizeof(line));
	assert(!strcmp(line, "This item"));
	read_line(&c, STORAGE_SCREEN_AT_OVERALL_LABEL, line, sizeof(line));
	assert(strlen(line) == STORAGE_SCREEN_COLUMNS
		&& !strcmp(line, "Overall progress     Item 6 of 19"));
	read_line(&c, STORAGE_SCREEN_AT_SAFETY_1, line, sizeof(line));
	assert(!strcmp(line, "Your old files are kept"));
	read_line(&c, STORAGE_SCREEN_AT_SAFETY_2, line, sizeof(line));
	assert(!strcmp(line, "Turning the Wii off is safe."));
	read_line(&c, STORAGE_SCREEN_AT_SAFETY_3, line, sizeof(line));
	assert(!strcmp(line, "Copying starts again next time."));
	read_line(&c, STORAGE_SCREEN_AT_STAMP, line, sizeof(line));
	assert(!strcmp(line, "Build ui17_test"));
	/* The stamp is under the panel and dimmer than the panel's own text. */
	struct storage_migrate_screen_rect panel = at(&c, STORAGE_SCREEN_AT_PANEL);
	struct storage_migrate_screen_rect stamp = at(&c, STORAGE_SCREEN_AT_STAMP);
	assert(stamp.y >= panel.y + panel.h);
	for(int which = STORAGE_SCREEN_AT_TITLE; which < STORAGE_SCREEN_AT_STAMP; which++) {
		struct storage_migrate_screen_rect r = at(&c, which);
		assert(r.x >= panel.x && r.x + r.w <= panel.x + panel.w
			&& r.y >= panel.y && r.y + r.h <= panel.y + panel.h);
	}
	/* The item bar sits under the name, beside its own label. */
	struct storage_migrate_screen_rect name = at(&c, STORAGE_SCREEN_AT_NAME);
	struct storage_migrate_screen_rect label = at(&c, STORAGE_SCREEN_AT_THIS_LABEL);
	struct storage_migrate_screen_rect bar = at(&c, STORAGE_SCREEN_AT_THIS_BAR);
	assert(label.y >= name.y + name.h && bar.x >= label.x + label.w
		&& bar.y >= label.y && bar.y + bar.h <= label.y + label.h);
	/* A finished item: the whole bar is one colour, the fill. */
	s_fill = pixel(&c, bar.x, bar.y);
	assert(run(&c, STORAGE_SCREEN_AT_THIS_BAR, s_fill, NULL) == bar.w);
	p.copied_bytes = 0;
	assert(draw(&c, &p, 0, STORAGE_SCREEN_FULL));
	s_empty = pixel(&c, bar.x, bar.y);
	assert(s_empty != s_fill && run(&c, STORAGE_SCREEN_AT_THIS_BAR, s_empty, NULL) == bar.w);
	check_frame(&c);

	/* A long count still fits on the label line, count kept whole. */
	p.item_index = 1234; p.item_total = 56789;
	assert(draw(&c, &p, 0, STORAGE_SCREEN_FULL));
	read_line(&c, STORAGE_SCREEN_AT_OVERALL_LABEL, line, sizeof(line));
	assert(strlen(line) == STORAGE_SCREEN_COLUMNS && !strncmp(line, "Overall", 7)
		&& !strcmp(line + STORAGE_SCREEN_COLUMNS - 18, "Item 1234 of 56789"));
	check_frame(&c);
	free(c.words);

	/* PAL-height buffer with padded lines: same rules, padding untouched. */
	struct canvas pal = canvas_new(640, 574, 1296);
	p.item_index = 2; p.item_total = 3; p.copied_bytes = 5; p.total_bytes = 10;
	assert(draw(&pal, &p, 0, STORAGE_SCREEN_FULL));
	check_frame(&pal);
	read_line(&pal, STORAGE_SCREEN_AT_TITLE, line, sizeof(line));
	assert(!strcmp(line, "Updating ReCrafted"));
	free(pal.words);
	/* Too small to hold the panel: nothing is written at all. */
	struct canvas tiny = canvas_new(320, 240, 640);
	assert(!draw(&tiny, &p, 0, STORAGE_SCREEN_FULL));
	for(size_t i = 0; i < tiny.bytes + 64; i++) assert(((uint8_t*)tiny.words)[i] == GUARD);
	free(tiny.words);
	puts("PASS layout: title, step, name, two labelled bars, count, three safety lines, dim stamp under the panel; safe area, pixel pairs, no yellow; PAL height; too-small buffer untouched");
}

static void test_this_item(void) {
	struct canvas c = canvas_new(640, 480, 1280);
	struct storage_migrate_screen_rect bar = at(&c, STORAGE_SCREEN_AT_THIS_BAR);
	struct storage_migration_progress p = {.item = "World 1", .kind = STORAGE_ITEM_WORLD,
		.step = STORAGE_STEP_COPYING, .item_index = 1, .item_total = 3};
	/* Fill = copied / total, rounded down to a whole pixel pair. */
	static const uint64_t cases[][2] = {{0, 1000}, {1, 1000}, {499, 1000}, {500, 1000},
		{999, 1000}, {1000, 1000}, {1, 3}, {2, 3}, {7138950, 14277901},
		{UINT64_C(3000000000), UINT64_C(4000000000)}, {2000, 1000}};
	for(unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
		p.copied_bytes = cases[i][0]; p.total_bytes = cases[i][1];
		assert(!storage_migrate_screen_busy(&p));
		assert(draw(&c, &p, i, STORAGE_SCREEN_FULL));
		uint64_t copied = p.copied_bytes > p.total_bytes ? p.total_bytes : p.copied_bytes;
		int want = 2 * (int)((uint64_t)(bar.w / 2) * copied / p.total_bytes);
		int first;
		int got = run(&c, STORAGE_SCREEN_AT_THIS_BAR, s_fill, &first);
		assert(got == want && (!got || first == 0));
		assert(run(&c, STORAGE_SCREEN_AT_THIS_BAR, s_empty, NULL) == bar.w - want);
		check_frame(&c);
		no_percent(&c);
	}
	/* Not copying ("Getting ready", the read-back "Checking"), or no size yet:
	 * a stripe that moves with the frame number and is never a fill from
	 * the left edge. */
	struct storage_migration_progress busy[4] = {
		{.item = "World 1", .kind = STORAGE_ITEM_WORLD, .step = STORAGE_STEP_READY,
			.item_index = 1, .item_total = 3},
		{.item = "World 1", .kind = STORAGE_ITEM_WORLD, .step = STORAGE_STEP_CHECKING,
			.item_index = 1, .item_total = 3, .copied_bytes = 1000, .total_bytes = 1000},
		{.item = "World 1", .kind = STORAGE_ITEM_WORLD, .step = STORAGE_STEP_COPYING,
			.item_index = 1, .item_total = 3},
		/* Still measuring: the size so far is not a byte count to fill by. */
		{.item = "World 1", .kind = STORAGE_ITEM_WORLD, .step = STORAGE_STEP_READY,
			.item_index = 1, .item_total = 3, .total_bytes = 76},
	};
	for(int k = 0; k < 4; k++) {
		assert(storage_migrate_screen_busy(&busy[k]));
		int seen[64], positions = 0, width = 0;
		for(unsigned frame = 0; frame < 64; frame++) {
			assert(draw(&c, &busy[k], frame, STORAGE_SCREEN_FULL));
			int first;
			int got = run(&c, STORAGE_SCREEN_AT_THIS_BAR, s_fill, &first);
			assert(got > 0 && got <= bar.w / 4 && got % 2 == 0 && first % 2 == 0);
			assert(first > 0 && first + got < bar.w && "a stripe never touches the bar ends");
			assert(run(&c, STORAGE_SCREEN_AT_THIS_BAR, s_empty, NULL) == bar.w - got);
			/* One solid stripe. */
			struct storage_migrate_screen_rect r = bar;
			for(int x = first; x < first + got; x++)
				assert(pixel(&c, r.x + x, r.y) == s_fill);
			assert(!width || width == got);
			width = got;
			if(frame) assert(first != seen[positions - 1] && "the stripe moves on every repaint");
			seen[positions++] = first;
			if(frame == 0) { check_frame(&c); no_percent(&c); }
		}
		char line[64];
		read_line(&c, STORAGE_SCREEN_AT_STEP, line, sizeof(line));
		assert(!strcmp(line, k == 1 ? "Checking" : k == 2 ? "Copying" : "Getting ready"));
	}
	free(c.words);
	puts("PASS this item: fill is copied/total in whole pixel pairs; a moving stripe (no percent, no numbers) while the step is Getting ready or Checking or there is no byte count");
}

/* Blocks of the overall bar along its middle line: each maximal run that is
 * not the panel colour between blocks. Returns the count; fills widths. */
static int blocks(const struct canvas* c, int* start, int* width, int* filled, int max) {
	struct storage_migrate_screen_rect r = at(c, STORAGE_SCREEN_AT_OVERALL_BAR);
	int n = 0;
	run(c, STORAGE_SCREEN_AT_OVERALL_BAR, s_fill, NULL); /* same on every line */
	for(int x = r.x; x < r.x + r.w;) {
		uint32_t px = pixel(c, x, r.y);
		if(px != s_fill && px != s_empty) { x++; continue; }
		assert(n < max);
		start[n] = x - r.x; width[n] = 0; filled[n] = 0;
		bool empty_seen = false;
		for(; x < r.x + r.w; x++) {
			px = pixel(c, x, r.y);
			if(px == s_fill) { assert(!empty_seen && "a block fills from its left"); filled[n]++; }
			else if(px == s_empty) empty_seen = true;
			else break;
			width[n]++;
		}
		n++;
	}
	return n;
}
static void test_overall(void) {
	struct canvas c = canvas_new(640, 480, 1280);
	struct storage_migrate_screen_rect bar = at(&c, STORAGE_SCREEN_AT_OVERALL_BAR);
	int start[128], width[128], filled[128];
	static const unsigned totals[] = {1, 2, 5, 19, 44, 45, 69, 70};
	for(unsigned t = 0; t < sizeof(totals) / sizeof(*totals); t++) {
		unsigned total = totals[t];
		for(unsigned index = 1; index <= total; index += (total > 8 ? total / 4 : 1)) {
			struct storage_migration_progress p = {.item = "x", .step = STORAGE_STEP_COPYING,
				.item_index = index, .item_total = total, .copied_bytes = 1, .total_bytes = 2};
			assert(draw(&c, &p, 0, STORAGE_SCREEN_FULL));
			check_frame(&c);
			int n = blocks(&c, start, width, filled, 128);
			assert(n == (int)total && "one block per item");
			assert(start[0] == 0 && start[n - 1] + width[n - 1] == bar.w);
			for(int i = 0; i < n; i++) {
				assert(start[i] % 2 == 0 && width[i] % 2 == 0 && width[i] >= 4);
				if(i) assert(start[i] >= start[i - 1] + width[i - 1] + 2 && "a gap between blocks");
				if(i + 1 < (int)index) assert(filled[i] == width[i]);
				else if(i + 1 > (int)index) assert(filled[i] == 0);
				else {
					/* The current block fills by the same fraction as "This item". */
					int want = 2 * (int)((uint64_t)(width[i] / 2) * 1 / 2);
					assert(filled[i] == want);
				}
			}
			/* The current block at 0 and at 100 %. An item whose bytes are all
			 * copied fills its whole block, the last one too (round 2). */
			p.copied_bytes = 0;
			assert(draw(&c, &p, 0, STORAGE_SCREEN_BARS));
			assert(blocks(&c, start, width, filled, 128) == n && filled[index - 1] == 0);
			p.copied_bytes = 2;
			assert(draw(&c, &p, 0, STORAGE_SCREEN_BARS));
			assert(blocks(&c, start, width, filled, 128) == n);
			assert(filled[index - 1] == width[index - 1]);
			/* Checking keeps the block where the copy left it. */
			p.step = STORAGE_STEP_CHECKING;
			assert(draw(&c, &p, 0, STORAGE_SCREEN_BARS));
			assert(blocks(&c, start, width, filled, 128) == n);
			assert(filled[index - 1] == width[index - 1]);
			/* Getting ready: nothing of this item yet. */
			p.step = STORAGE_STEP_READY; p.copied_bytes = p.total_bytes = 0;
			assert(draw(&c, &p, 0, STORAGE_SCREEN_BARS));
			assert(blocks(&c, start, width, filled, 128) == n && filled[index - 1] == 0);
		}
	}
	/* More than 70 items: one plain bar, every item the same weight, the
	 * count still shown. */
	static const unsigned many[] = {71, 100, 1000};
	for(unsigned t = 0; t < 3; t++) {
		unsigned total = many[t];
		static const unsigned at_index[] = {1, 2, 36, 71};
		for(unsigned k = 0; k < 4; k++) {
			unsigned index = at_index[k];
			struct storage_migration_progress p = {.item = "x", .step = STORAGE_STEP_COPYING,
				.item_index = index, .item_total = total, .copied_bytes = 1, .total_bytes = 4};
			assert(draw(&c, &p, 0, STORAGE_SCREEN_FULL));
			check_frame(&c);
			int n = blocks(&c, start, width, filled, 128);
			assert(n == 1 && start[0] == 0 && width[0] == bar.w);
			/* ((index - 1) + 1/4) / total of the bar, in whole pixel pairs. */
			int want = 2 * (int)((uint64_t)(bar.w / 2) * ((index - 1) * 4 + 1) / (total * 4));
			assert(filled[0] == want);
			char line[64], count[32];
			read_line(&c, STORAGE_SCREEN_AT_OVERALL_LABEL, line, sizeof(line));
			snprintf(count, sizeof(count), "Item %u of %u", index, total);
			assert(strlen(line) == STORAGE_SCREEN_COLUMNS
				&& !strcmp(line + STORAGE_SCREEN_COLUMNS - strlen(count), count));
		}
		/* The last item with all its bytes copied: the whole bar, to the
		 * last pixel pair; one byte short of that leaves it open. */
		struct storage_migration_progress p = {.item = "x", .step = STORAGE_STEP_COPYING,
			.item_index = total, .item_total = total, .copied_bytes = 4000, .total_bytes = 4000};
		assert(draw(&c, &p, 0, STORAGE_SCREEN_BARS));
		assert(blocks(&c, start, width, filled, 128) == 1 && filled[0] == bar.w);
		p.copied_bytes = 3999;
		assert(draw(&c, &p, 0, STORAGE_SCREEN_BARS));
		assert(blocks(&c, start, width, filled, 128) == 1 && filled[0] == bar.w - 2);
	}
	free(c.words);
	puts("PASS overall: one block per item for 1..70 items (current block fills by this item's fraction; a fully copied item fills its whole block, the last one too); above 70 one plain item-weighted bar with the count kept, full when the last item is copied");
}

static void test_scopes(void) {
	struct canvas c = canvas_new(640, 480, 1280);
	struct storage_migration_progress p = {.item = "World 1", .kind = STORAGE_ITEM_WORLD,
		.step = STORAGE_STEP_COPYING, .item_index = 2, .item_total = 5,
		.copied_bytes = 100, .total_bytes = 1000};
	assert(draw(&c, &p, 0, STORAGE_SCREEN_FULL));
	/* Bars only: more bytes, nothing else. Only the two bar rectangles may
	 * change, and the result is the picture a full repaint would give. */
	static const int bars[] = {STORAGE_SCREEN_AT_THIS_BAR, STORAGE_SCREEN_AT_OVERALL_BAR};
	struct canvas before = canvas_copy(&c), full = canvas_copy(&c);
	p.copied_bytes = 700;
	assert(draw(&c, &p, 1, STORAGE_SCREEN_BARS));
	assert(!same(&before, &c));
	only_changed(&before, &c, bars, 2);
	assert(draw(&full, &p, 1, STORAGE_SCREEN_FULL) && same(&full, &c));
	/* Even when the caller hands a new name by mistake, BARS writes bars only. */
	free(before.words); before = canvas_copy(&c);
	struct storage_migration_progress wrong = p;
	wrong.item = "Something else"; wrong.step = STORAGE_STEP_CHECKING; wrong.item_index = 3;
	assert(draw(&c, &wrong, 2, STORAGE_SCREEN_BARS));
	only_changed(&before, &c, bars, 2);
	/* Step change: the step word and the bars. */
	static const int step[] = {STORAGE_SCREEN_AT_STEP, STORAGE_SCREEN_AT_THIS_BAR,
		STORAGE_SCREEN_AT_OVERALL_BAR};
	assert(draw(&c, &p, 1, STORAGE_SCREEN_FULL));
	free(before.words); before = canvas_copy(&c);
	p.step = STORAGE_STEP_CHECKING; p.copied_bytes = 1000;
	assert(draw(&c, &p, 2, STORAGE_SCREEN_STEP));
	assert(!same(&before, &c));
	only_changed(&before, &c, step, 3);
	assert(draw(&full, &p, 2, STORAGE_SCREEN_FULL) && same(&full, &c));
	/* Item change: step word, name, count line, bars. A shorter name leaves
	 * nothing of the longer one behind. */
	static const int item[] = {STORAGE_SCREEN_AT_STEP, STORAGE_SCREEN_AT_NAME,
		STORAGE_SCREEN_AT_OVERALL_LABEL, STORAGE_SCREEN_AT_THIS_BAR, STORAGE_SCREEN_AT_OVERALL_BAR};
	free(before.words); before = canvas_copy(&c);
	p = (struct storage_migration_progress) {.item = "W", .kind = STORAGE_ITEM_STATS,
		.step = STORAGE_STEP_READY, .item_index = 3, .item_total = 5};
	assert(draw(&c, &p, 3, STORAGE_SCREEN_ITEM));
	assert(!same(&before, &c));
	only_changed(&before, &c, item, 5);
	assert(draw(&full, &p, 3, STORAGE_SCREEN_FULL) && same(&full, &c));
	check_frame(&c);
	/* Name only (a new item between two 500 ms ticks): the name and the count
	 * line, never the step word or a bar. Nothing at all: nothing. */
	static const int name[] = {STORAGE_SCREEN_AT_NAME, STORAGE_SCREEN_AT_OVERALL_LABEL};
	free(before.words); before = canvas_copy(&c);
	struct storage_migration_progress next = p;
	next.item = "Another"; next.kind = STORAGE_ITEM_WORLD; next.item_index = 4;
	next.step = STORAGE_STEP_COPYING; next.copied_bytes = 1; next.total_bytes = 2;
	assert(draw(&c, &next, 9, STORAGE_SCREEN_NAME));
	assert(!same(&before, &c));
	only_changed(&before, &c, name, 2);
	char line[64];
	read_line(&c, STORAGE_SCREEN_AT_NAME, line, sizeof(line));
	assert(!strcmp(line, "World: Another"));
	read_line(&c, STORAGE_SCREEN_AT_OVERALL_LABEL, line, sizeof(line));
	assert(strstr(line, "Item 4 of 5"));
	free(before.words); before = canvas_copy(&c);
	assert(draw(&c, &p, 10, STORAGE_SCREEN_NONE) && same(&before, &c));
	assert(draw(&c, &p, 3, STORAGE_SCREEN_ITEM));
	/* A full repaint covers whatever was on the buffer before (the console's
	 * text, the retry screen): every byte of every visible line is written. */
	struct canvas dirty = canvas_new(640, 480, 1280);
	assert(draw(&dirty, &p, 3, STORAGE_SCREEN_FULL) && same(&dirty, &c));
	free(dirty.words); free(before.words); free(full.words); free(c.words);
	puts("PASS repaint scope: bars-only touches only the two bar rectangles; step change adds the step word; item change adds name and count; each equals a full repaint");
}

/* Round 2, D1: what is on screen stays at least 500 ms. */
static void test_pace(void) {
	struct storage_migrate_screen_pace pace = {0};
	struct storage_migration_progress shown;
	struct storage_migration_progress p = {.item = "World 1", .kind = STORAGE_ITEM_WORLD,
		.step = STORAGE_STEP_READY, .item_index = 1, .item_total = 3};
	/* The first report paints everything, due or not. */
	assert(storage_migrate_screen_pace(&pace, &p, false, &shown) == STORAGE_SCREEN_FULL);
	assert(shown.step == STORAGE_STEP_READY && pace.frame == 0 && shown.item == p.item);
	/* Inside the 500 ms: a new step, bytes, a known size change nothing. */
	p.step = STORAGE_STEP_COPYING; p.total_bytes = 1000; p.copied_bytes = 10;
	assert(storage_migrate_screen_pace(&pace, &p, false, &shown) == STORAGE_SCREEN_NONE);
	p.step = STORAGE_STEP_CHECKING;
	assert(storage_migrate_screen_pace(&pace, &p, false, &shown) == STORAGE_SCREEN_NONE);
	assert(pace.frame == 0 && pace.step == STORAGE_STEP_READY);
	/* The tick: the step word and both bars together, with the step of now. */
	p.step = STORAGE_STEP_COPYING; p.copied_bytes = 500;
	assert(storage_migrate_screen_pace(&pace, &p, true, &shown) == STORAGE_SCREEN_STEP);
	assert(shown.step == STORAGE_STEP_COPYING && shown.copied_bytes == 500 && pace.frame == 1);
	/* The tick with the same step: bars only. */
	p.copied_bytes = 600;
	assert(storage_migrate_screen_pace(&pace, &p, true, &shown) == STORAGE_SCREEN_BARS);
	assert(shown.step == STORAGE_STEP_COPYING && pace.frame == 2);
	/* A new item between ticks: its name and count at once; the step word
	 * and the bars (and the stripe's place) wait for the tick. */
	p.item = "World 2"; p.item_index = 2; p.step = STORAGE_STEP_READY;
	p.copied_bytes = p.total_bytes = 0;
	assert(storage_migrate_screen_pace(&pace, &p, false, &shown) == STORAGE_SCREEN_NAME);
	assert(shown.item == p.item && shown.item_index == 2 && shown.step == STORAGE_STEP_COPYING
		&& pace.frame == 2);
	assert(storage_migrate_screen_pace(&pace, &p, false, &shown) == STORAGE_SCREEN_NONE);
	assert(storage_migrate_screen_pace(&pace, &p, true, &shown) == STORAGE_SCREEN_STEP);
	assert(shown.step == STORAGE_STEP_READY && pace.frame == 3);
	/* A new item on the tick: everything of the item. */
	p.item = "World 3"; p.item_index = 3; p.step = STORAGE_STEP_COPYING;
	assert(storage_migrate_screen_pace(&pace, &p, true, &shown) == STORAGE_SCREEN_ITEM);
	assert(shown.step == STORAGE_STEP_COPYING && pace.frame == 4);
	/* ... with the step that is already shown: name and bars, no step word. */
	p.item = "World 4"; p.item_index = 4;
	assert(storage_migrate_screen_pace(&pace, &p, true, &shown)
		== (STORAGE_SCREEN_NAME | STORAGE_SCREEN_BARS));

	/* The real thing: an item of 1,000 small files. The copier says Copying
	 * and Checking in turn every 10 ms for 20 s; the caller's clock gives a
	 * tick every 500 ms, as main.c does. Drawn into a picture each time. */
	struct canvas c = canvas_new(640, 480, 1280);
	struct storage_migrate_screen_rect bar = at(&c, STORAGE_SCREEN_AT_THIS_BAR);
	pace = (struct storage_migrate_screen_pace) {0};
	p = (struct storage_migration_progress) {.item = "Big world", .kind = STORAGE_ITEM_WORLD,
		.step = STORAGE_STEP_COPYING, .item_index = 1, .item_total = 2, .total_bytes = 2000};
	unsigned next = 0, word_changes = 0, mode_changes = 0, paints = 0, bar_paints = 0;
	unsigned word_at = 0, mode_at = 0, bars_at = 0;
	char on_screen[64] = "", line[64];
	int mode = -1;
	for(unsigned ms = 0; ms < 20000; ms += 10) {
		/* The tick at 500, 1000, ... lands on a "Checking" report every
		 * other time (500 ms = 50 reports; shift by one each second). */
		p.step = (ms / 10 + ms / 1000) % 2 ? STORAGE_STEP_CHECKING : STORAGE_STEP_COPYING;
		p.copied_bytes = ms / 10;
		struct canvas before = canvas_copy(&c);
		int scope = storage_migrate_screen_pace(&pace, &p, ms >= next, &shown);
		if(scope != STORAGE_SCREEN_NONE) {
			assert(draw(&c, &shown, pace.frame, scope));
			paints++;
		}
		if(scope & STORAGE_SCREEN_BARS) {
			assert(!ms || ms - bars_at >= 500);
			bars_at = ms; next = ms + 500; bar_paints++;
		} else if(ms) {
			assert(same(&before, &c) && "nothing moves between two ticks");
		}
		free(before.words);
		read_line(&c, STORAGE_SCREEN_AT_STEP, line, sizeof(line));
		if(strcmp(line, on_screen)) {
			assert(!ms || ms - word_at >= 500);
			if(ms) word_changes++;
			word_at = ms; snprintf(on_screen, sizeof(on_screen), "%s", line);
		}
		/* The bar is a fill from the left edge, or a stripe clear of it. */
		int now_mode = pixel(&c, bar.x, bar.y) == s_fill;
		if(now_mode != mode) {
			assert(mode < 0 || ms - mode_at >= 500);
			if(mode >= 0) mode_changes++;
			mode_at = ms; mode = now_mode;
		}
		/* The word and the bar never disagree (the first fill needs a byte). */
		if(ms >= 500) assert(now_mode == !strncmp(on_screen, "Copying", 7));
	}
	assert(paints == 40 && bar_paints == 40);
	assert(word_changes >= 10 && word_changes <= 39 && mode_changes >= 10 && mode_changes <= 39);
	free(c.words);
	puts("PASS pace (D1): step word, bar mode and bars change only together and at most every 500 ms (2,000 per-file step flips in 20 s -> 40 paints); a new item shows its name at once; nothing waits");
}

/* UI card 17b: the VI retrace hook's stripe. One call of _field = one field. */
static void fields(struct storage_migrate_screen_stripe* s, unsigned n) {
	for(unsigned i = 0; i < n; i++) storage_migrate_screen_stripe_field(s);
}
/* What the main thread does for a bars repaint (main.c storage_migration_display). */
static unsigned repaint(struct canvas* c, struct storage_migrate_screen_stripe* s,
	const struct storage_migration_progress* p, unsigned frame, int scope) {
	frame += storage_migrate_screen_stripe_hold(s);
	assert(s->hold);
	if(scope != STORAGE_SCREEN_FULL && storage_migrate_screen_stripe_same(s, p)) scope |= STORAGE_SCREEN_SAME_THIS;
	assert(draw(c, p, frame, scope));
	storage_migrate_screen_stripe_show(s, p, frame);
	assert(!s->hold);
	return frame;
}
/* Pixels of the bar that differ from `ref`, and the box around them
 * (relative to the bar). Nothing outside the bar may differ at all. */
static int bar_diff(const struct canvas* c, const struct canvas* ref, int box[4]) {
	static const int only[] = {STORAGE_SCREEN_AT_THIS_BAR};
	only_changed(ref, c, only, 1);
	assert(!memcmp((const uint8_t*)c->words + c->bytes, (const uint8_t*)ref->words + ref->bytes, 64));
	struct storage_migrate_screen_rect bar = at(c, STORAGE_SCREEN_AT_THIS_BAR);
	int n = 0;
	box[0] = box[1] = 1 << 20; box[2] = box[3] = -1;
	for(int y = 0; y < bar.h; y++) {
		for(int x = 0; x < bar.w; x++) {
			if(pixel(c, bar.x + x, bar.y + y) == pixel(ref, bar.x + x, bar.y + y)) continue;
			n++;
			if(x < box[0]) box[0] = x;
			if(y < box[1]) box[1] = y;
			if(x > box[2]) box[2] = x;
			if(y > box[3]) box[3] = y;
		}
	}
	return n;
}
static void test_stripe(void) {
	static const int sizes[][3] = {{640, 480, 1280}, {640, 574, 1280}, {720, 576, 1472}};
	for(unsigned size = 0; size < 3; size++) {
		struct canvas c = canvas_new(sizes[size][0], sizes[size][1], sizes[size][2]);
		struct storage_migrate_screen_rect bar = at(&c, STORAGE_SCREEN_AT_THIS_BAR);
		struct storage_migrate_screen_stripe s;
		memset(&s, 0, sizeof(s));
		/* Not armed: a field does nothing (and does not crash). */
		fields(&s, 200);
		assert(!s.moves && !s.bar);

		/* --- Stripe mode: a long silent item ("Getting ready", no size). --- */
		struct storage_migration_progress p = {.item = "UPG Stress OW", .kind = STORAGE_ITEM_WORLD,
			.step = STORAGE_STEP_READY, .item_index = 14, .item_total = 22};
		assert(draw(&c, &p, 0, STORAGE_SCREEN_FULL));
		assert(storage_migrate_screen_stripe_arm(&s, &c.fb));
		/* Armed but the first paint is not published yet: still nothing. */
		struct canvas first = canvas_copy(&c);
		assert(s.hold && s.bar);
		fields(&s, 500);
		assert(same(&c, &first) && !s.moves);
		storage_migrate_screen_stripe_show(&s, &p, 0);
		/* The bar has stood for less than STORAGE_STRIPE_QUIET fields since
		 * its last repaint: the hook draws nothing. */
		fields(&s, STORAGE_STRIPE_QUIET - 1);
		assert(same(&c, &first) && !s.moves);
		/* 15.5 s of silence on a 60 Hz console = 930 fields. From field 36
		 * (0.6 s) on the stripe moves one place every 24 fields; between two moves nothing
		 * is written; every picture is the picture the main thread would
		 * paint for that place, so: one solid 48 px stripe, never at the bar
		 * ends, nothing outside the bar, no text changed. */
		unsigned moves = 0;
		struct canvas want = canvas_copy(&c), before = canvas_copy(&c);
		for(unsigned field = STORAGE_STRIPE_QUIET; field <= 930; field++) {
			memcpy(before.words, c.words, c.bytes + 64);
			fields(&s, 1);
			bool due = (field - STORAGE_STRIPE_QUIET) % STORAGE_STRIPE_EVERY == 0;
			if(!due) { assert(same(&c, &before)); continue; }
			moves++;
			assert(s.moves == moves && !same(&c, &before));
			assert(draw(&want, &p, moves, STORAGE_SCREEN_BARS));
			assert(same(&c, &want));
			int at_x, got = run(&c, STORAGE_SCREEN_AT_THIS_BAR, s_fill, &at_x);
			assert(got == 48 && at_x >= 16 && at_x + got <= bar.w - 16 && at_x % 2 == 0);
			int box[4];
			/* Two places overlap by 16 px; from the last place back to the first they do not. */
			assert(bar_diff(&c, &before, box) == 2 * (moves % 10 ? 32 : 48) * bar.h);
		}
		assert(moves == 1 + (930 - STORAGE_STRIPE_QUIET) / STORAGE_STRIPE_EVERY && moves == 38);
		check_frame(&c);
		no_percent(&c);
		char line[64];
		read_line(&c, STORAGE_SCREEN_AT_STEP, line, sizeof(line));
		assert(!strcmp(line, "Getting ready"));
		/* The main thread's bars repaint: the hook is held off for all of it,
		 * and the repainted stripe goes on from where the hook left it. */
		memcpy(before.words, c.words, c.bytes + 64);
		assert(storage_migrate_screen_stripe_hold(&s) == moves);
		fields(&s, 1000);
		assert(same(&c, &before) && s.moves == moves && "the hook never paints while the main thread owns the bar");
		unsigned frame = repaint(&c, &s, &p, 5, STORAGE_SCREEN_BARS);
		assert(frame == 5 + moves);
		assert(draw(&want, &p, 5 + moves, STORAGE_SCREEN_BARS) && same(&c, &want));
		/* Round 2: the hook's clock is "fields since the bar was last
		 * repainted", whoever repainted it. After the main thread's repaint:
		 * QUIET fields, wherever the hook's own 24-field rhythm stood (the
		 * hold above came 6 fields after its last move). After its own
		 * move: EVERY fields. */
		fields(&s, STORAGE_STRIPE_QUIET - 1);
		assert(same(&c, &want) && s.moves == moves);
		fields(&s, 1);
		assert(s.moves == moves + 1);
		assert(draw(&want, &p, 5 + moves + 1, STORAGE_SCREEN_BARS) && same(&c, &want));
		fields(&s, STORAGE_STRIPE_EVERY - 1);
		assert(same(&c, &want) && s.moves == moves + 1);
		fields(&s, 1);
		assert(s.moves == moves + 2);
		/* A repaint one field before the hook's move puts the move off by
		 * the whole QUIET again (nothing is drawn twice in a row). */
		fields(&s, STORAGE_STRIPE_EVERY - 1);
		frame = repaint(&c, &s, &p, 9, STORAGE_SCREEN_BARS);
		assert(frame == 9 + moves + 2);
		memcpy(before.words, c.words, c.bytes + 64);
		fields(&s, STORAGE_STRIPE_QUIET - 1);
		assert(same(&c, &before) && s.moves == moves + 2);
		fields(&s, 1);
		assert(s.moves == moves + 3);

		/* --- Fill mode: silence between two files of a Copying item. --- */
		static const int percents[] = {0, 20, 40, 43, 60, 80, 100};
		for(unsigned k = 0; k < sizeof(percents) / sizeof(*percents); k++) {
			struct storage_migration_progress q = {.item = "UPG Stress OW", .kind = STORAGE_ITEM_WORLD,
				.step = STORAGE_STEP_COPYING, .item_index = 14, .item_total = 22,
				.copied_bytes = (uint64_t)percents[k] * 1000, .total_bytes = 100000};
			assert(!storage_migrate_screen_busy(&q));
			repaint(&c, &s, &q, 0, STORAGE_SCREEN_STEP);
			struct canvas painted = canvas_copy(&c);
			int filled = run(&c, STORAGE_SCREEN_AT_THIS_BAR, s_fill, NULL);
			fields(&s, STORAGE_STRIPE_QUIET - 1);
			assert(same(&c, &painted));
			int last = -1;
			for(int move = 0; move < 25; move++) {
				fields(&s, 1);
				/* One mark: 48 x 8 px in the middle lines of the bar, every
				 * pixel of it the opposite bar colour. Everything else is as
				 * the main thread painted it: the old mark is gone without a
				 * trace, and the fill edge is intact above and below. */
				int box[4];
				assert(bar_diff(&c, &painted, box) == 48 * 8);
				assert(box[2] - box[0] == 47 && box[1] == 6 && box[3] == 13);
				assert(box[0] >= 16 && box[2] < bar.w - 16 && box[0] % 2 == 0);
				assert(box[0] != last && "the mark moves");
				last = box[0];
				for(int y = box[1]; y <= box[3]; y++) {
					for(int x = box[0]; x <= box[2]; x++) {
						uint32_t was = pixel(&painted, bar.x + x, bar.y + y);
						assert(was == (x < filled ? s_fill : s_empty));
						assert(pixel(&c, bar.x + x, bar.y + y) == (x < filled ? s_empty : s_fill));
					}
				}
				for(int x = 0; x < bar.w; x++) {
					assert(pixel(&c, bar.x + x, bar.y) == (x < filled ? s_fill : s_empty));
					assert(pixel(&c, bar.x + x, bar.y + bar.h - 1) == (x < filled ? s_fill : s_empty));
				}
				/* Between two moves: nothing. */
				memcpy(before.words, c.words, c.bytes + 64);
				fields(&s, STORAGE_STRIPE_EVERY - 1);
				assert(same(&c, &before));
			}
			check_frame(&c);
			no_percent(&c);
			read_line(&c, STORAGE_SCREEN_AT_STEP, line, sizeof(line));
			assert(!strcmp(line, "Copying"));
			/* The next report whose fill has grown repaints the bars: the
			 * mark is gone, the picture is exactly the main thread's. (17c:
			 * with the same fill, as at 100 %, the mark stays where it is.) */
			bool grows = q.copied_bytes < q.total_bytes;
			if(grows) q.copied_bytes += 1000;
			memcpy(before.words, c.words, c.bytes + 64);
			repaint(&c, &s, &q, 1, STORAGE_SCREEN_BARS);
			memcpy(want.words, painted.words, painted.bytes + 64);
			assert(draw(&want, &q, 1, STORAGE_SCREEN_BARS));
			assert(grows ? same(&c, &want) && !s.marked : same(&c, &before) && s.marked && !same(&c, &want));
			free(painted.words);
		}

		/* --- Off: whoever still calls the hook, nothing is written. --- */
		repaint(&c, &s, &p, 0, STORAGE_SCREEN_STEP);
		memcpy(before.words, c.words, c.bytes + 64);
		fields(&s, STORAGE_STRIPE_QUIET); /* it is moving */
		unsigned made = s.moves;
		assert(!same(&c, &before));
		storage_migrate_screen_stripe_off(&s);
		memset(c.words, 0x5A, c.bytes); /* the framebuffer is someone else's now */
		memcpy(before.words, c.words, c.bytes + 64);
		fields(&s, 5000);
		assert(same(&c, &before) && s.moves == made && !s.bar);
		free(c.words); free(first.words); free(want.words); free(before.words);
	}
	/* A framebuffer the screen cannot draw on: never armed. */
	struct canvas tiny = canvas_new(320, 240, 640);
	struct storage_migrate_screen_stripe s;
	memset(&s, 0, sizeof(s));
	assert(!storage_migrate_screen_stripe_arm(&s, &tiny.fb) && !s.bar);
	struct storage_migration_progress p = {.item = "x", .item_index = 1, .item_total = 1};
	storage_migrate_screen_stripe_show(&s, &p, 0);
	struct canvas copy = canvas_copy(&tiny);
	fields(&s, 500);
	assert(same(&tiny, &copy) && !s.moves);
	free(tiny.words); free(copy.words);
	puts("PASS stripe (card 17b): bar not repainted for 36 fields -> one move, then one every 24 fields (38 moves in 15.5 s), every repaint of the bar restarts the 36, stripe mode = the painted stripe one place on, fill mode = a 48x8 mark in the opposite colour with the fill edge intact, always inside the bar, no text changed, nothing while the main thread holds the bar, nothing after off");
}

/* Card 17b round 2 (Sol R-UI17Ba): how long the bar can stand still, in
 * milliseconds, on a 60 Hz and on a 50 Hz console. Field k comes at
 * (k + phase) / hz after the main thread's repaint, any phase in [0, 1). */
static void test_stripe_cadence(void) {
	static const unsigned rates[] = {60, 50};
	struct canvas c = canvas_new(640, 480, 1280);
	struct storage_migration_progress p = {.item = "UPG Stress OW", .kind = STORAGE_ITEM_WORLD,
		.step = STORAGE_STEP_READY, .item_index = 14, .item_total = 22};
	for(unsigned k = 0; k < 2; k++) {
		unsigned hz = rates[k];
		struct storage_migrate_screen_stripe s;
		memset(&s, 0, sizeof(s));
		assert(draw(&c, &p, 0, STORAGE_SCREEN_FULL));
		assert(storage_migrate_screen_stripe_arm(&s, &c.fb));
		storage_migrate_screen_stripe_show(&s, &p, 0);
		/* Count the fields to the first move and between the next 20. */
		unsigned first = 0, longest = 0, since = 0;
		for(unsigned field = 1; s.moves < 21; field++) {
			assert(field < 2000);
			unsigned had = s.moves;
			fields(&s, 1);
			since++;
			if(s.moves == had) continue;
			if(!had) first = since;
			else if(since > longest) longest = since;
			since = 0;
		}
		/* The latest moment of field `n` after the repaint: n periods. */
		unsigned first_ms = (first * 1000 + hz - 1) / hz, step_ms = (longest * 1000 + hz - 1) / hz;
		/* The earliest: n - 1 periods. Not before the main thread's own
		 * 500 ms tick, or the hook would move in front of every paced
		 * repaint of a healthy copy. */
		unsigned earliest_ms = (first - 1) * 1000 / hz;
		printf("  %u Hz: first move %u fields after a repaint (%u..%u ms), then every %u fields (%u ms)\n",
			hz, first, earliest_ms, first_ms, longest, step_ms);
		assert(first_ms <= 1000 && "the bar stands still for more than a second before the hook's first move");
		assert(step_ms <= 1000);
		assert(earliest_ms > 500 && "the hook moves before the main thread's 500 ms tick");
		assert(first == STORAGE_STRIPE_QUIET && longest == STORAGE_STRIPE_EVERY);
	}
	free(c.words);
	puts("PASS stripe cadence (17b r2): 60 Hz and 50 Hz: first move at most 1 s after the bar's last repaint (0.6 s / 0.72 s) and never before the 500 ms tick, then at most 1 s apart (0.4 s / 0.48 s)");
}

/* Card 17c. Real Wii (UI17BW, item 5 of 22, a pack of 241 mostly small
 * files): the whole frame stood still for 1.68 s although reports came. The
 * step shown was "Copying" on three 500 ms ticks in a row (each paint a
 * little over 500 ms after the last: the first report after the tick), and
 * the item's bytes had not grown by a pixel pair, so each repaint painted
 * the picture that was already there, and each restarted the hook's 36
 * fields. Here: the main thread repaints an unchanged fill every `gap` ms,
 * the hook gets its fields; "changed" is a different picture, not a paint. */
struct same_run { unsigned hz, ms, fields, changed_ms, longest; };
static void same_step(struct canvas* c, struct canvas* was, struct storage_migrate_screen_stripe* s,
	struct same_run* r, const struct storage_migration_progress* q, unsigned gap, unsigned until) {
	while(r->ms < until) {
		r->ms++;
		for(unsigned due = r->ms * r->hz / 1000; r->fields < due; r->fields++) fields(s, 1);
		if(gap && r->ms % gap == 0) {
			repaint(c, s, q, r->ms / gap, STORAGE_SCREEN_BARS);
		}
		if(same(c, was)) continue;
		if(r->ms - r->changed_ms > r->longest) r->longest = r->ms - r->changed_ms;
		r->changed_ms = r->ms;
		memcpy(was->words, c->words, c->bytes + 64);
	}
	if(r->ms - r->changed_ms > r->longest) r->longest = r->ms - r->changed_ms;
}
static void test_stripe_same_picture(void) {
	static const unsigned rates[] = {60, 50};
	static const unsigned gaps[] = {560, 500, 510, 599, 700, 999};
	struct canvas c = canvas_new(640, 480, 1280);
	for(unsigned k = 0; k < 2; k++) {
		unsigned hz = rates[k], limit = STORAGE_STRIPE_QUIET * 1000 / hz + 1;
		for(unsigned g = 0; g < sizeof(gaps) / sizeof(*gaps); g++) {
			struct storage_migrate_screen_stripe s;
			memset(&s, 0, sizeof(s));
			struct storage_migration_progress q = {.item = "beta-1.7.3", .kind = STORAGE_ITEM_WORLD,
				.step = STORAGE_STEP_COPYING, .item_index = 5, .item_total = 22,
				.copied_bytes = 43000, .total_bytes = 100000};
			assert(!storage_migrate_screen_busy(&q));
			assert(draw(&c, &q, 0, STORAGE_SCREEN_FULL));
			assert(storage_migrate_screen_stripe_arm(&s, &c.fb));
			storage_migrate_screen_stripe_show(&s, &q, 0);
			struct canvas was = canvas_copy(&c), painted = canvas_copy(&c);
			struct same_run r = {.hz = hz};
			/* 10 s of reports that change nothing. */
			same_step(&c, &was, &s, &r, &q, gaps[g], 10000);
			if(r.longest > limit)
				printf("  %u Hz, a Copying repaint with the same fill every %u ms: picture unchanged for %u ms (3 such ticks = %u ms)\n",
					hz, gaps[g], r.longest, 3 * gaps[g]);
			assert(r.longest <= limit && r.longest <= 1000
				&& "reports that repaint the same fill keep the hook's mark away (UI17BW item 5: 1.68 s)");
			assert(s.moves >= 20 && s.marked);
			/* The picture: what the main thread painted plus the one mark. */
			int box[4];
			assert(bar_diff(&c, &painted, box) == 48 * 8 && box[1] == 6 && box[3] == 13 && box[2] - box[0] == 47);
			/* A same-fill repaint with the mark up (round 2, Astra
			 * R-UI17Ca): the bar is not painted at all. The mark's pixels
			 * are never cleared, not even between the paint and _show: the
			 * displayed framebuffer has no mark-free moment. The hook's next
			 * move comes when it was due. */
			unsigned moves = s.moves, wait = s.wait, place = s.place;
			storage_migrate_screen_stripe_hold(&s);
			assert(storage_migrate_screen_stripe_same(&s, &q));
			assert(draw(&c, &q, 77, STORAGE_SCREEN_BARS | STORAGE_SCREEN_SAME_THIS));
			assert(same(&c, &was) && !same(&c, &painted) && "the same-fill repaint cleared the mark");
			storage_migrate_screen_stripe_show(&s, &q, 77);
			assert(same(&c, &was) && s.marked && s.wait == wait && s.place == place && s.moves == moves);
			/* Not one word of the bar is written: a bar full of other
			 * pixels survives such a paint, the overall bar is painted. */
			{
				struct storage_migrate_screen_rect b = at(&c, STORAGE_SCREEN_AT_THIS_BAR);
				struct canvas odd = canvas_copy(&c);
				for(int y = 0; y < b.h; y++)
					memset((uint8_t*)odd.words + (size_t)(b.y + y) * (size_t)odd.fb.stride + (size_t)b.x * 2, 0x3C, (size_t)b.w * 2);
				struct canvas odd_was = canvas_copy(&odd);
				struct storage_migration_progress next = q;
				next.item_index = 6; /* the overall bar changes */
				assert(draw(&odd, &next, 77, STORAGE_SCREEN_BARS | STORAGE_SCREEN_SAME_THIS));
				static const int overall[] = {STORAGE_SCREEN_AT_OVERALL_BAR};
				only_changed(&odd_was, &odd, overall, 1);
				assert(!same(&odd, &odd_was));
				free(odd.words); free(odd_was.words);
			}
			fields(&s, wait - 1);
			assert(same(&c, &was));
			fields(&s, 1);
			assert(s.moves == moves + 1 && bar_diff(&c, &painted, box) == 48 * 8);
			/* Bytes that do not make a pixel pair: still the same picture. */
			q.copied_bytes += 100;
			memcpy(was.words, c.words, c.bytes + 64);
			repaint(&c, &s, &q, 78, STORAGE_SCREEN_BARS);
			assert(s.marked && same(&c, &was) && bar_diff(&c, &painted, box) == 48 * 8);
			/* The fill grows by a pixel pair: the picture changed. The mark
			 * is gone, the picture is the main thread's alone, the 36 fields
			 * start again. */
			q.copied_bytes += 1000;
			storage_migrate_screen_stripe_hold(&s);
			assert(!storage_migrate_screen_stripe_same(&s, &q));
			assert(draw(&c, &q, 79, STORAGE_SCREEN_BARS));
			memcpy(painted.words, c.words, c.bytes + 64);
			storage_migrate_screen_stripe_show(&s, &q, 79);
			assert(!s.marked && s.wait == STORAGE_STRIPE_QUIET && same(&c, &painted));
			moves = s.moves;
			fields(&s, STORAGE_STRIPE_QUIET - 1);
			assert(same(&c, &painted) && s.moves == moves);
			fields(&s, 1);
			assert(s.moves == moves + 1);
			/* A healthy Copying item (the fill grows on every 500 ms tick):
			 * the hook never moves. */
			q.copied_bytes = 0;
			storage_migrate_screen_stripe_hold(&s);
			assert(draw(&c, &q, 80, STORAGE_SCREEN_BARS));
			storage_migrate_screen_stripe_show(&s, &q, 80);
			moves = s.moves;
			for(unsigned tick = 1; tick <= 40; tick++) {
				fields(&s, hz / 2);
				q.copied_bytes = tick * 2000;
				assert(!storage_migrate_screen_stripe_same(&s, &q));
				repaint(&c, &s, &q, 80 + tick, STORAGE_SCREEN_BARS);
			}
			assert(s.moves == moves && !s.marked && "the hook moved in front of a healthy copy");
			/* The same fill in the other mode is another picture: Copying ->
			 * Checking and back both restart the clock. */
			struct storage_migration_progress check = q;
			check.step = STORAGE_STEP_CHECKING;
			fields(&s, STORAGE_STRIPE_QUIET - 2);
			storage_migrate_screen_stripe_hold(&s);
			assert(draw(&c, &check, 3, STORAGE_SCREEN_STEP));
			storage_migrate_screen_stripe_show(&s, &check, 3);
			assert(s.busy && s.wait == STORAGE_STRIPE_QUIET);
			/* Stripe mode: every repaint moves the stripe, so every repaint
			 * counts (unchanged from round 2). */
			fields(&s, STORAGE_STRIPE_QUIET - 2);
			storage_migrate_screen_stripe_hold(&s);
			assert(draw(&c, &check, 4, STORAGE_SCREEN_BARS));
			storage_migrate_screen_stripe_show(&s, &check, 4);
			assert(s.wait == STORAGE_STRIPE_QUIET && s.place == 4);
			fields(&s, STORAGE_STRIPE_QUIET - 2);
			storage_migrate_screen_stripe_hold(&s);
			assert(draw(&c, &q, 5, STORAGE_SCREEN_STEP));
			storage_migrate_screen_stripe_show(&s, &q, 5);
			assert(!s.busy && !s.marked && s.wait == STORAGE_STRIPE_QUIET);
			/* A new arm (a retried pass) forgets the last picture: the first
			 * show counts even with the same fill. */
			fields(&s, STORAGE_STRIPE_QUIET + 3);
			assert(s.marked);
			assert(draw(&c, &q, 0, STORAGE_SCREEN_FULL));
			assert(storage_migrate_screen_stripe_arm(&s, &c.fb));
			memcpy(painted.words, c.words, c.bytes + 64);
			storage_migrate_screen_stripe_show(&s, &q, 0);
			assert(same(&c, &painted) && !s.marked && s.wait == STORAGE_STRIPE_QUIET);
			fields(&s, STORAGE_STRIPE_QUIET - 1);
			assert(same(&c, &painted));
			check_frame(&c);
			no_percent(&c);
			free(was.words); free(painted.words);
		}
	}
	free(c.words);
	puts("PASS stripe same picture (17c): Copying repaints with an unchanged fill every 500..999 ms (UI17BW item 5) never leave the picture unchanged for more than 36 fields at 60 and 50 Hz; such a repaint does not paint the bar, so the mark's pixels are never cleared (r2); a grown fill or a mode change takes it off and restarts the 36 fields; a healthy copy sees no mark");
}

/* Round 2: messages printed while the screen owns the framebuffer are kept. */
static void test_notes(void) {
	struct storage_migrate_screen_notes notes;
	memset(&notes, 0, sizeof(notes));
	storage_migrate_screen_note(&notes, "[migration] one\n", 16);
	storage_migrate_screen_note(&notes, "", 0);
	storage_migrate_screen_note(&notes, "two\n", 4);
	assert(notes.used == 20 && !notes.lost && !strcmp(notes.text, "[migration] one\ntwo\n"));
	/* More than fits: the first text stays whole, the rest is counted. */
	static char big[2000];
	memset(big, 'x', sizeof(big));
	storage_migrate_screen_note(&notes, big, sizeof(big));
	assert(notes.used == sizeof(notes.text) - 1 && notes.lost == 20 + sizeof(big) - notes.used);
	assert(strlen(notes.text) == notes.used && !strncmp(notes.text, "[migration] one\ntwo\nxxx", 23));
	storage_migrate_screen_note(&notes, "late", 4);
	assert(notes.used == sizeof(notes.text) - 1 && notes.lost == 20 + sizeof(big) - notes.used + 4);
	assert(notes.text[notes.used] == 0 && notes.text[notes.used - 1] == 'x');
	/* Round 3: the lines that lost text are counted too. The cut line is one
	 * line however many writes it came in ("xxx...late" has no line end). */
	assert(notes.lost_lines == 1);
	storage_migrate_screen_note(&notes, " end\nsecond\n", 12);
	storage_migrate_screen_note(&notes, "third, open", 11);
	storage_migrate_screen_note(&notes, " still third\n\n", 14);
	assert(notes.lost_lines == 4); /* the cut line, "second", "third...", one empty line */
	assert(notes.lost == 20 + sizeof(big) - notes.used + 4 + 12 + 11 + 14);
	/* Nothing lost, nothing counted. */
	memset(&notes, 0, sizeof(notes));
	storage_migrate_screen_note(&notes, "a\nb\n", 4);
	assert(!notes.lost && !notes.lost_lines);
	puts("PASS notes: text printed while the screen owns the framebuffer is kept in order, NUL-terminated; overflow is counted in bytes and lines, never written");
}

static void dump(const char* dir, const char* name, const uint8_t* font,
	const struct storage_migration_progress* p, unsigned frame) {
	struct canvas c = canvas_new(640, 480, 1280);
	assert(storage_migrate_screen_draw(&c.fb, font, p, "Build b274e23_11.19", frame, STORAGE_SCREEN_FULL));
	char path[512];
	snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
	FILE* f = fopen(path, "wb");
	assert(f);
	fprintf(f, "P6\n640 480\n255\n");
	for(int y = 0; y < 480; y++) {
		for(int x = 0; x < 640; x++) {
			const uint8_t* q = pair_at(&c, x, y);
			double Y = (q[(x & 1) * 2] - 16) * 1.164, U = q[1] - 128, V = q[3] - 128;
			double rgb[3] = {Y + 1.596 * V, Y - 0.392 * U - 0.813 * V, Y + 2.017 * U};
			for(int i = 0; i < 3; i++)
				fputc(rgb[i] < 0 ? 0 : rgb[i] > 255 ? 255 : (int)(rgb[i] + 0.5), f);
		}
	}
	assert(!fclose(f));
	free(c.words);
}

int main(void) {
	for(unsigned ch = 0; ch < 256; ch++) {
		test_font[ch * 16] = (uint8_t)ch;
		test_font[ch * 16 + 1] = (uint8_t)~ch;
		for(unsigned row = 2; row < 16; row++)
			test_font[ch * 16 + row] = (uint8_t)(ch * 7 + row * 29);
	}
	test_names();
	test_layout();
	test_this_item();
	test_overall();
	test_scopes();
	test_pace();
	test_notes();
	test_stripe();
	test_stripe_cadence();
	test_stripe_same_picture();
	const char* dir = getenv("UI17_DUMP_DIR");
	const char* font_path = getenv("UI17_FONT");
	if(dir && font_path) {
		static uint8_t font[4096];
		FILE* f = fopen(font_path, "rb");
		assert(f && fread(font, 1, sizeof(font), f) == sizeof(font));
		fclose(f);
		dump(dir, "ui17-pc-render-copying", font, &(struct storage_migration_progress) {
			.item = "beta-1.7.3", .kind = STORAGE_ITEM_PACK, .step = STORAGE_STEP_COPYING,
			.item_index = 6, .item_total = 19, .copied_bytes = 21000000, .total_bytes = 37087376}, 0);
		dump(dir, "ui17-pc-render-getting-ready", font, &(struct storage_migration_progress) {
			.item = "CaveWii Test 1", .kind = STORAGE_ITEM_WORLD, .step = STORAGE_STEP_READY,
			.item_index = 1, .item_total = 19}, 3);
		dump(dir, "ui17-pc-render-checking", font, &(struct storage_migration_progress) {
			.item = "CaveWii Test 1", .kind = STORAGE_ITEM_WORLD, .step = STORAGE_STEP_CHECKING,
			.item_index = 1, .item_total = 19, .copied_bytes = 14277901, .total_bytes = 14277901}, 6);
		dump(dir, "ui17-pc-render-over70", font, &(struct storage_migration_progress) {
			.item = "A world with a really long name that will not fit", .kind = STORAGE_ITEM_WORLD,
			.step = STORAGE_STEP_COPYING, .item_index = 48, .item_total = 120,
			.copied_bytes = 3, .total_bytes = 10}, 0);
		dump(dir, "ui17-pc-render-70-blocks", font, &(struct storage_migration_progress) {
			.item = "stats_Player.dat", .kind = STORAGE_ITEM_STATS, .step = STORAGE_STEP_COPYING,
			.item_index = 33, .item_total = 70, .copied_bytes = 1, .total_bytes = 2}, 0);
		printf("wrote 5 pictures to %s\n", dir);
	}
	puts("PASS test_upgrade_screen");
	return 0;
}
