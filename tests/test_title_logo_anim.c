/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * SEASONAL-EASTER-LOGOS r2 (Astra r1): the PRODUCTION title draw
 * (screen_title.c title_draw_wordmark through render2D) across the logo
 * animation time, for every day class. The rig records each float quad's
 * bound texture, vertex alpha and alpha-test state; the frame set is a
 * configurable double (tex_title_logo_frame*). Expected values are this
 * file's own transcription of merge/seasonal-art/work/anim_v2.py TIMING
 * (and hl_flicker.py SEQ), not seasonal_logo_anim_eval:
 *
 *   L1 static classes and Off: exactly ONE logo quad, frame 0, alpha 255,
 *      alpha test on -- the parent's single draw.
 *   L2 crossfades (Christmas 3900 linear, Palm 3600 linear chain, Easter
 *      7000 smoothstep): at key times the base frame, the overlay frame and
 *      its alpha (+-2/255 for the ms clock's float step); the overlay quad is
 *      drawn with the alpha test OFF and the test is back ON after render.
 *   L3 hard swaps (Halloween 5400, Holy Saturday 5850): one quad of the
 *      held frame, mid-hold samples.
 *   L4 a whole loop at 60 Hz per class: never more than two logo quads, the
 *      second always alpha-test off, never a frame the class does not have,
 *      alpha test on after every frame; the logo rectangle never moves.
 *   L5 a missing frame (count below the class's need): static frame 0 only.
 * Same rig + TU set as test_title_splash_absent.
 */
#define main frontend_no_pointer_suite_main
#include "test_frontend_no_pointer.c"
#undef main

#include "game/seasonal.h"
#include <time.h>

#define TL_RUN_DIR "tmp_title_logo_anim_run"

/* Part A's in-game Apply leaf-light hold (screen_texturepacks.c): a no-op
 * double, as in test_title_splash_absent. */
void tex_atlas_leaf_lights_hold(bool on) { (void)on; }

static struct tm tl_tm;
static time_t tl_clock(void) {
	return (time_t)1;
}
static struct tm* tl_localtime(const time_t* t) {
	(void)t;
	return &tl_tm;
}
static void tl_date(int y, int m, int d) {
	memset(&tl_tm, 0, sizeof tl_tm);
	tl_tm.tm_year = y - 1900;
	tl_tm.tm_mon = m - 1;
	tl_tm.tm_mday = d;
	tl_tm.tm_hour = 12;
	(void)seasonal_refresh();
}

static uint8_t tl_pixels[5];
static void tl_frames(unsigned n) {
	fe_logo_frame_n = n;
	for(unsigned k = 0; k < 4; k++) {
		fe_logo_frames[k].data = &tl_pixels[k];
		fe_logo_frames[k].width = 320;
		fe_logo_frames[k].height = 148;
	}
}
static int tl_frame_of(const struct tex_gfx* t) {
	if(fe_logo_frame_n) {
		for(unsigned k = 0; k < fe_logo_frame_n; k++)
			if(t == &fe_logo_frames[k])
				return (int)k;
		return -1;
	}
	return t == &texture_title_logo ? 0 : -1;
}

/* one title visit at logo time t_ms: reset (logo clock 0), advance, render;
 * the logo quads in draw order */
struct tl_quad {
	int frame;
	uint8_t alpha;
	bool alpha_test;
	float x0, y0, x1, y1;
};
static unsigned tl_render_at(uint32_t t_ms, struct tl_quad* q, unsigned cap) {
	screen_title.reset(&screen_title, gfx_width(), gfx_height());
	uint32_t left = t_ms;
	while(left) {
		uint32_t step = left > 1000 ? 1000 : left;
		screen_title.update(&screen_title, (float)step / 1000.0F);
		left -= step;
	}
	fe_flt_draw_n = 0;
	fe_render(&screen_title);
	assert(fe_alpha_test_on && "alpha test left OFF after the title frame");
	unsigned n = 0;
	for(unsigned k = 0; k < fe_flt_draw_n && n < cap; k++) {
		int f = tl_frame_of(fe_flt_draws[k].tex);
		if(f < 0 && fe_flt_draws[k].tex != &texture_title_logo)
			continue;
		q[n].frame = f < 0 ? 0 : f;
		q[n].alpha = fe_flt_draws[k].alpha[0];
		assert(fe_flt_draws[k].alpha[1] == q[n].alpha && fe_flt_draws[k].alpha[2] == q[n].alpha
			   && fe_flt_draws[k].alpha[3] == q[n].alpha);
		q[n].alpha_test = fe_flt_draws[k].alpha_test;
		q[n].x0 = fe_flt_draws[k].x0;
		q[n].y0 = fe_flt_draws[k].y0;
		q[n].x1 = fe_flt_draws[k].x1;
		q[n].y1 = fe_flt_draws[k].y1;
		n++;
	}
	return n;
}

/* expected: base, over (-1 none), alpha of over */
struct tl_key {
	uint32_t t;
	int base, over;
	int alpha;
};
static void tl_expect(const char* name, const struct tl_key* k, size_t n) {
	for(size_t i = 0; i < n; i++) {
		struct tl_quad q[4];
		unsigned got = tl_render_at(k[i].t, q, 4);
		bool ok = got >= 1 && q[0].frame == k[i].base && q[0].alpha == 255 && q[0].alpha_test;
		if(k[i].over < 0)
			ok = ok && got == 1;
		else
			ok = ok && got == 2 && q[1].frame == k[i].over && !q[1].alpha_test
				&& abs((int)q[1].alpha - k[i].alpha) <= 2;
		if(!ok) {
			printf("FAIL %s t=%u: %u quads", name, (unsigned)k[i].t, got);
			for(unsigned j = 0; j < got; j++)
				printf(" [frame %d alpha %u test %d]", q[j].frame, q[j].alpha, q[j].alpha_test);
			printf(" want base %d over %d alpha %d\n", k[i].base, k[i].over, k[i].alpha);
			assert(!"logo pose differs from the TIMING table");
		}
	}
	printf("PASS L2/L3 %s: %zu key times\n", name, n);
}

static void tl_loop(const char* name, unsigned frames, uint32_t loop) {
	float x0 = -1, y0 = -1;
	unsigned frames_seen = 0, overlays = 0;
	for(uint32_t t = 0; t < loop + 200; t += 17) {
		struct tl_quad q[4];
		unsigned got = tl_render_at(t, q, 4);
		assert(got >= 1 && got <= 2 && "one or two logo quads");
		assert(q[0].alpha == 255 && q[0].alpha_test);
		if(got == 2) {
			assert(!q[1].alpha_test && q[1].alpha > 0 && "the overlay quad: alpha test off");
			overlays++;
		}
		for(unsigned j = 0; j < got; j++) {
			assert(q[j].frame >= 0 && (unsigned)q[j].frame < frames);
			frames_seen |= 1u << q[j].frame;
			if(x0 < 0) {
				x0 = q[j].x0;
				y0 = q[j].y0;
			}
			assert(q[j].x0 == x0 && q[j].y0 == y0 && "the logo rectangle never moves");
		}
	}
	assert(frames_seen == (1u << frames) - 1 && "every frame of the class is shown");
	printf("PASS L4 %s: whole loop at ~60 Hz, %u frames shown, %u overlay quads\n", name,
		   frames, overlays);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	remove(TL_RUN_DIR "/config_wii.json");
	fe_rmdir(TL_RUN_DIR "/" FE_SAVES_DIR);
	fe_rmdir(TL_RUN_DIR);
	assert((fe_mkdir(TL_RUN_DIR) == 0 || errno == EEXIST));
	fe_copy_file("config_wii.json", TL_RUN_DIR "/config_wii.json");
	assert(fe_chdir(TL_RUN_DIR) == 0);
	fe_config_open(false);
	fe_saves(0);
	fe_attach(FE_REMOTE);
	fe_open(&screen_title);
	fe_pointer_off();
	fe_step();
	static uint8_t logo_px;
	texture_title_logo.data = &logo_px;
	texture_title_logo.width = 320;
	texture_title_logo.height = 148;
	seasonal_test_set_clock(tl_clock);
	seasonal_test_set_localtime(tl_localtime);
	seasonal_configure(0);

	/* L1: Off, June, and the static days (Easter 2026 = Apr 5) */
	{
		static const struct {
			const char* name;
			int on, m, d;
		} st[] = {{"Off (forced 0615, Easter clock)", 0, 4, 5}, {"June", 1, 6, 15},
				  {"Mon-Wed", 1, 3, 31},
				  {"Holy Thursday", 1, 4, 2}, {"Good Friday", 1, 4, 3}};
		for(size_t i = 0; i < sizeof st / sizeof st[0]; i++) {
			seasonal_configure(st[i].on ? 0 : 615);
			tl_date(2026, st[i].m, st[i].d);
			fe_logo_frame_n = 0; /* the static logo, as texture.c serves it */
			for(uint32_t t = 0; t < 8000; t += 997) {
				struct tl_quad q[4];
				unsigned got = tl_render_at(t, q, 4);
				assert(got == 1 && q[0].frame == 0 && q[0].alpha == 255 && q[0].alpha_test
					   && "a static day: one quad of the static logo");
			}
			printf("PASS L1 %s: one quad, frame 0, alpha 255, alpha test on\n", st[i].name);
		}
		seasonal_configure(0);
	}

	/* L2: Christmas 3900 ms linear sparkle: frames 1..3 = glint groups */
	tl_date(2026, 12, 15);
	tl_frames(4);
	{
		static const struct tl_key k[] = {
			{50, 0, -1, 0},		 {275, 0, 1, 128},	 {500, 0, 1, 255},	 {850, 0, 1, 127},
			{1200, 0, -1, 0},	 {1475, 0, 2, 128},	 {1700, 0, 2, 255},	 {2050, 0, 2, 127},
			{2500, 0, -1, 0},	 {2875, 0, 3, 128},	 {3100, 0, 3, 255},	 {3450, 0, 3, 127},
			{3800, 0, -1, 0},	 {3900 + 500, 0, 1, 255}};
		tl_expect("Christmas", k, sizeof k / sizeof k[0]);
		tl_loop("Christmas", 4, 3900);
	}
	/* L2: Palm Sunday 3600 ms linear chain a(0) -> b(1) -> c(2) -> a */
	tl_date(2026, 3, 29);
	tl_frames(3);
	{
		static const struct tl_key k[] = {
			{600, 0, 1, 128}, {1800, 1, 2, 128}, {3000, 2, 0, 128}, {900, 0, 1, 191}};
		tl_expect("Palm Sunday", k, sizeof k / sizeof k[0]);
		tl_loop("Palm Sunday", 3, 3600);
	}
	/* L2: Easter 7000 ms smoothstep: glow 0 until 1000, 1 at 3500..4500 */
	tl_date(2026, 4, 9);
	tl_frames(2);
	{
		static const struct tl_key k[] = {
			{500, 0, -1, 0},	{1625, 0, 1, 40},  {2250, 0, 1, 128}, {4000, 0, 1, 255},
			{5750, 0, 1, 127}, {6900, 0, 1, 0}};
		/* 6900: smoothstep tail 255*(1-s(0.96)) = 1.2 -> 1; accept 0..2 */
		static const struct tl_key k2[] = {{6900, 0, 1, 1}};
		tl_expect("Easter", k, 5);
		{
			struct tl_quad q[4];
			unsigned got = tl_render_at(k2[0].t, q, 4);
			assert(got >= 1 && q[0].frame == 0
				   && (got == 1 || (q[1].frame == 1 && q[1].alpha <= 3 && !q[1].alpha_test)));
		}
		tl_loop("Easter", 2, 7000);
	}
	/* L3: Halloween hard swaps c400 d300 c200 b160 ... (d = frame 0, a/b/c = 1/2/3) */
	tl_date(2026, 10, 31);
	tl_frames(4);
	{
		static const struct tl_key k[] = {
			{200, 3, -1, 0},  {550, 0, -1, 0},	{800, 3, -1, 0},  {980, 2, -1, 0},
			{1300, 3, -1, 0}, {1700, 0, -1, 0}, {1780, 2, -1, 0}, {1880, 1, -1, 0},
			{2020, 3, -1, 0}};
		tl_expect("Halloween", k, sizeof k / sizeof k[0]);
		tl_loop("Halloween", 4, 5400);
	}
	/* L3: Holy Saturday d700 c400 d600 b300 c500 d900 c300 a200 ... */
	tl_date(2026, 4, 4);
	tl_frames(4);
	{
		static const struct tl_key k[] = {
			{350, 0, -1, 0},  {900, 3, -1, 0},	 {1400, 0, -1, 0}, {1850, 2, -1, 0},
			{2250, 3, -1, 0}, {3000, 0, -1, 0},	 {3550, 3, -1, 0}, {3800, 1, -1, 0}};
		tl_expect("Holy Saturday", k, sizeof k / sizeof k[0]);
		tl_loop("Holy Saturday", 4, 5850);
	}
	/* L5: a frame missing -> static frame 0 only, at every time */
	tl_date(2026, 12, 15);
	tl_frames(3); /* Christmas needs 4 */
	for(uint32_t t = 0; t < 3900; t += 101) {
		struct tl_quad q[4];
		unsigned got = tl_render_at(t, q, 4);
		assert(got == 1 && q[0].frame == 0 && q[0].alpha == 255 && q[0].alpha_test);
	}
	puts("PASS L5 a missing frame: the static logo only");

	fe_logo_frame_n = 0;
	texture_title_logo.data = NULL;
	seasonal_test_set_clock(NULL);
	seasonal_test_set_localtime(NULL);
	seasonal_configure(615);
	(void)seasonal_refresh();
	fe_saves(0);
	remove("config_wii.json");
	remove("config.json");
	config_destroy(&gstate.config_user);
	assert(fe_chdir("..") == 0);
	fe_rmdir(TL_RUN_DIR);
	puts("PASS test_title_logo_anim");
	return 0;
}
