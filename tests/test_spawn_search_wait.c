/* hw1030n: the new-world spawn search must keep the run's telemetry
 * heartbeat alive. A real-Wii far_walk_6m on seed 22 (a long Beta walk) sat
 * in spawn_search_wait_idle for > 5 s with no heartbeat and the collector
 * called it a hang. This drives the real spawn_search_wait.c against a fake
 * clock through a 60 s fake search and proves:
 *   - the registered heartbeat service is offered at least every 250 ms;
 *   - a main-style 1 s cadence on top of it never leaves a gap over 1.25 s;
 *   - the screen shows the probe count once there is one, and the old text
 *     before (and with no hooks registered at all). */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "game/gui/loading_indicator.h"
#include "item/item_types.h"
#include "game/gui/spawn_search_wait.h"
#include "platform/time.h"

/* ---- fake platform ------------------------------------------------------ */
static int64_t g_now_ms;
static char g_last_text[128];
static int g_presents;

ptime_t time_get(void) {
	ptime_t t;
	t.tv_sec = (time_t)(g_now_ms / 1000);
	t.tv_nsec = (long)((g_now_ms % 1000) * 1000000);
	return t;
}
int32_t time_diff_ms(ptime_t f, ptime_t s) {
	return (int32_t)((s.tv_sec - f.tv_sec) * 1000
		+ (s.tv_nsec - f.tv_nsec) / 1000000);
}
void thread_msleep(size_t ms) { g_now_ms += (int64_t)ms; }
void watchdog_heartbeat(void) {}
int gfx_width(void) { return 640; }
int gfx_height(void) { return 480; }
int gutil_font_width(const char* str, int scale) {
	return (int)strlen(str) * scale;
}
/* UI card 12: the line sits on the loading column's stage row, after the
 * moving marker (loading_indicator.h); words unchanged. */
static int g_text_x, g_text_y, g_marker_quads;
/* UI card 12 r2 (bK-spawn.png): the heading + compass icon + world name. */
static char g_heading[64], g_name[64];
static int g_heading_x, g_heading_y, g_heading_size, g_name_x, g_name_y;
static int g_icons, g_icon_x, g_icon_y, g_icon_size, g_icon_id;
void gutil_text(int x, int y, const char* str, int scale, bool shadow) {
	(void)shadow;
	if(scale == 24) {
		g_heading_x = x; g_heading_y = y; g_heading_size = scale;
		snprintf(g_heading, sizeof g_heading, "%s", str);
		return;
	}
	g_text_x = x; g_text_y = y;
	snprintf(g_last_text, sizeof g_last_text, "%s", str);
}
void gutil_text_rgb(int x, int y, const char* str, int scale, bool shadow,
					uint8_t r, uint8_t g, uint8_t b) {
	(void)scale; (void)shadow;
	assert(r == 0xC0 && g == 0xC0 && b == 0xC0); /* the grey world name */
	g_name_x = x; g_name_y = y;
	snprintf(g_name, sizeof g_name, "%s", str);
}
void gutil_draw_item_sized(struct item_data* item, int x, int y, int size,
						   int layer) {
	(void)layer;
	g_icons++; g_icon_x = x; g_icon_y = y; g_icon_size = size;
	g_icon_id = item->id;
}
void gfx_texture(bool enable) { (void)enable; }
void gutil_texquad_col(int x, int y, int tx, int ty, int sx, int sy, int w,
					   int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
	(void)x; (void)y; (void)tx; (void)ty; (void)sx; (void)sy; (void)w; (void)h;
	(void)r; (void)g; (void)b; (void)a;
	g_marker_quads++;
}
/* Headless shape: paint, then report "nothing presented" so the idle sleeps
 * its 1 ms (the fake clock's only advance besides the frame cost below). */
int loading_notice_present_next(void (*paint)(void* user), void* user) {
	paint(user);
	g_presents++;
	g_now_ms += 15; /* a presented frame costs real time on the console */
	return -1;
}

/* ---- fake main ---------------------------------------------------------- */
static int64_t g_offers, g_offer_gap_max, g_last_offer = -1;
static int64_t g_beats, g_beat_gap_max, g_last_beat = -1;
static uint32_t g_probes;
static bool g_searching;

static void fake_heartbeat_service(void) {
	if(g_last_offer >= 0 && g_now_ms - g_last_offer > g_offer_gap_max)
		g_offer_gap_max = g_now_ms - g_last_offer;
	g_last_offer = g_now_ms;
	g_offers++;
	/* main.c wait_heartbeat_service: its own 1 s cadence. */
	if(g_last_beat >= 0 && g_now_ms - g_last_beat < 1000)
		return;
	if(g_last_beat >= 0 && g_now_ms - g_last_beat > g_beat_gap_max)
		g_beat_gap_max = g_now_ms - g_last_beat;
	g_last_beat = g_now_ms;
	g_beats++;
}
static bool fake_progress(uint32_t* probes) {
	if(!g_searching)
		return false;
	*probes = g_probes;
	return true;
}

static void check_heading(const char* name) {
	struct loading_column column;
	loading_column_layout(640, 480, &column);
	assert(!strcmp(g_heading, "Finding a spawn point"));
	assert(g_heading_x == column.head_x && g_heading_y == column.heading_y
		   && g_heading_size == 24);
	assert(g_icons > 0 && g_icon_id == ITEM_COMPASS && g_icon_x == column.icon_x
		   && g_icon_y == column.icon_y && g_icon_size == LOADING_COLUMN_ICON_SIZE);
	if(name) {
		assert(!strcmp(g_name, name) && g_name_x == column.head_x
			   && g_name_y == column.name_y);
	}
	assert(g_text_x == column.x + LOADING_MARKER_TEXT_DX
		   && g_text_y == column.stage_y);
}

int main(void) {
	/* No hooks: the heading, the stage row's "Checking areas" + marker, and
	 * nothing else is called. No name passed = no name line. */
	spawn_search_wait_idle(NULL);
	assert(!strcmp(g_last_text, "Checking areas"));
	assert(!g_name[0]);
	check_heading(NULL);
	assert(g_marker_quads == 2 * LOADING_INDICATOR_SQUARES);

	spawn_search_wait_set_hooks(fake_heartbeat_service, fake_progress);
	g_searching = true;
	g_probes = 0;
	g_now_ms += 1000;
	spawn_search_wait_idle((void*)"Lake House");
	assert(!strcmp(g_last_text, "Checking areas"));
	check_heading("Lake House");

	/* A 60 s search that loads a chunk every 150 ms. */
	const int64_t start = g_now_ms;
	while(g_now_ms - start < 60000) {
		g_probes = (uint32_t)((g_now_ms - start) / 150);
		spawn_search_wait_idle((void*)"Lake House");
	}
	printf("offers=%lld (max gap %lld ms) beats=%lld (max gap %lld ms) "
		   "presents=%d text=\"%s\"\n", (long long)g_offers,
		(long long)g_offer_gap_max, (long long)g_beats,
		(long long)g_beat_gap_max, g_presents, g_last_text);
	assert(g_offer_gap_max <= 250 + 16 && "heartbeat offered every 250 ms");
	assert(g_beats >= 55 && "about one heartbeat per second for 60 s");
	assert(g_beat_gap_max <= 1250 && "never a heartbeat gap the collector reads as stale");
	char want[64];
	snprintf(want, sizeof want, "%u areas checked", (unsigned)g_probes);
	assert(!strcmp(g_last_text, want) && "the probe count is on screen");
	check_heading("Lake House");

	/* Search over (progress inactive): back to the plain stage words. */
	g_searching = false;
	g_now_ms += 100;
	spawn_search_wait_idle((void*)"Lake House");
	assert(!strcmp(g_last_text, "Checking areas"));
	printf("test_spawn_search_wait: PASS\n");
	return 0;
}
