/* Copyright (c) 2026 CaveWii_v2 contributors
 * SEASONAL-EASTER-LOGOS: the SHIPPED bundled logo frames.
 *
 *  A1  every frame of every class exists, is 320x148 RGBA, and its alpha is
 *      byte-identical to assets/gui/title-logo.png (binary 0/255): same
 *      silhouette, same position, nothing outside the outline.
 *  A2  compositing goldens: FNV-1a of each frame's pixels (frames rebuilt by
 *      tools/seasonal/make_logo_frames.py from the approved raws); a frame
 *      differs from its class's frame 0 only on the approved footprint
 *      (README "Animation timing v2": Christmas 95 px per group, Easter
 *      1,628, Palm 1,972, Halloween 2,032, Holy Saturday 488).
 *  A3  photosensitivity: the logo the title would show at 60 Hz over two
 *      loops (seam included), blended exactly as the two quads do, has fewer
 *      than three light/dark pulses in every sliding one-second window. A
 *      pulse is a pair of opposing changes in the footprint's mean relative
 *      luminance of at least 0.1 (WCAG 2.x "general flash" magnitude; the
 *      tiny area alone would exempt it -- this is the stricter count the
 *      contract asks for, and a frame swap is not a flash by itself).
 * Pure: lodepng + seasonal.c + seasonal_logo_anim.c. */
#include "game/seasonal.h"
#include "game/seasonal_logo_anim.h"
#include "lodepng/lodepng.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SEAS_ASSETS
#error "SEAS_ASSETS (the repo's assets directory) must be defined"
#endif

static unsigned failures;
#define CHECK(c, ...)                                                          \
	do {                                                                       \
		if(!(c)) {                                                             \
			printf("FAIL (%s:%d): ", __FILE__, __LINE__);                      \
			printf(__VA_ARGS__);                                               \
			printf("\n");                                                      \
			failures++;                                                        \
		}                                                                      \
	} while(0)

#define W 320
#define H 148

static const char* dir_of(enum seasonal_day_class c) {
	return seasonal_dir_name(seasonal_season_of_class(c));
}

static uint8_t* load(const char* rel_dir, const char* sub) {
	char path[512];
	snprintf(path, sizeof path, "%s/%s%s%s", SEAS_ASSETS, rel_dir ? "seasonal/" : "",
			 rel_dir ? rel_dir : "", sub);
	unsigned char* img = NULL;
	unsigned w = 0, h = 0;
	unsigned e = lodepng_decode32_file(&img, &w, &h, path);
	CHECK(!e && w == W && h == H, "%s decodes at 320x148 (err %u, %ux%u)", path, e, w, h);
	if(e || w != W || h != H) {
		free(img);
		return NULL;
	}
	return img;
}

static uint32_t fnv(const uint8_t* p, size_t n) {
	uint32_t x = 2166136261u;
	for(size_t k = 0; k < n; k++) {
		x ^= p[k];
		x *= 16777619u;
	}
	return x;
}

static double lin(double c) {
	c /= 255.0;
	return c <= 0.03928 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

/* A2 goldens: {class, frame, fnv}. Printed by SEAS_PRINT=1. */
static const struct {
	int c;
	unsigned k;
	uint32_t fnv;
} GOLD[] = {
#include "test_seasonal_logo_assets_golden.inc"
};

static const unsigned FOOT[SEASONAL_DAY_COUNT] = {0, 1972, 0, 0, 0, 488, 1628, 2032, 95};

int main(void) {
	uint8_t* ref = load(NULL, "gui/title-logo.png");
	if(!ref)
		return 1;
	for(size_t k = 0; k < (size_t)W * H; k++)
		CHECK(ref[k * 4 + 3] == 0 || ref[k * 4 + 3] == 255, "normal logo alpha binary");
	int print = getenv("SEAS_PRINT") != NULL;
	unsigned golden_seen = 0;
	for(int c = 1; c < SEASONAL_DAY_COUNT; c++) {
		unsigned n = seasonal_logo_frame_count((enum seasonal_day_class)c);
		CHECK(n >= 1 && n <= SEASONAL_LOGO_MAX_FRAMES, "class %d frames %u", c, n);
		uint8_t* fr[SEASONAL_LOGO_MAX_FRAMES] = {0};
		char d[32];
		snprintf(d, sizeof d, "%s/", dir_of((enum seasonal_day_class)c));
		for(unsigned k = 0; k < n; k++) {
			fr[k] = load(d, seasonal_logo_frame_sub((enum seasonal_day_class)c, k));
			if(!fr[k])
				continue;
			/* A1 */
			size_t bad = 0;
			for(size_t p = 0; p < (size_t)W * H; p++)
				bad += fr[k][p * 4 + 3] != ref[p * 4 + 3];
			CHECK(bad == 0, "class %d frame %u alpha == normal logo (%zu px differ)", c, k, bad);
			/* A2 */
			uint32_t h = fnv(fr[k], (size_t)W * H * 4);
			if(print)
				printf("\t{%d, %u, 0x%08xu},\n", c, k, h);
			for(size_t g = 0; g < sizeof GOLD / sizeof GOLD[0]; g++)
				if(GOLD[g].c == c && GOLD[g].k == k) {
					golden_seen++;
					CHECK(GOLD[g].fnv == h, "class %d frame %u golden %08x got %08x", c, k,
						  GOLD[g].fnv, h);
				}
			if(k && fr[0]) {
				size_t diff = 0;
				for(size_t p = 0; p < (size_t)W * H; p++)
					diff += memcmp(fr[k] + p * 4, fr[0] + p * 4, 4) != 0;
				CHECK(diff > 0 && diff <= FOOT[c] * (c == SEASONAL_DAY_CHRISTMAS ? 1u : 1u),
					  "class %d frame %u differs on %zu px (<= %u)", c, k, diff, FOOT[c]);
			}
		}
		/* A3: the animation as drawn */
		uint32_t loop = seasonal_logo_anim_loop_ms((enum seasonal_day_class)c);
		if(loop && fr[0]) {
			/* the footprint: pixels that differ in any frame */
			static uint8_t foot[W * H];
			size_t fp = 0;
			memset(foot, 0, sizeof foot);
			for(size_t p = 0; p < (size_t)W * H; p++)
				for(unsigned k = 1; k < n; k++)
					if(fr[k] && memcmp(fr[k] + p * 4, fr[0] + p * 4, 4)) {
						foot[p] = 1;
						fp++;
						break;
					}
			const unsigned ticks = (unsigned)(2u * loop * 60u / 1000u) + 120u;
			double* L = malloc(sizeof(double) * ticks);
			for(unsigned t = 0; t < ticks; t++) {
				uint32_t ms = (uint32_t)((uint64_t)t * 1000u / 60u);
				struct seasonal_logo_pose q = seasonal_logo_anim_eval(
					(enum seasonal_day_class)c, ms, n);
				double w = q.weight / 255.0, sum = 0;
				for(size_t p = 0; p < (size_t)W * H; p++) {
					if(!foot[p])
						continue;
					const uint8_t* b = fr[q.base] + p * 4;
					const uint8_t* o = fr[q.over] + p * 4;
					double rgb[3];
					for(int ch = 0; ch < 3; ch++)
						rgb[ch] = b[ch] * (1 - w) + o[ch] * w;
					sum += 0.2126 * lin(rgb[0]) + 0.7152 * lin(rgb[1]) + 0.0722 * lin(rgb[2]);
				}
				L[t] = fp ? sum / (double)fp : 0;
			}
			/* sliding 1 s windows (60 ticks) over every start tick */
			unsigned worst = 0;
			for(unsigned s0 = 0; s0 + 60 < ticks; s0++) {
				/* merge same-direction steps into runs; count runs >= 0.1 that
				 * alternate in sign; pulses = alternations / 2 */
				double run = 0;
				int sign = 0, last = 0;
				unsigned alt = 0;
				for(unsigned t = s0 + 1; t <= s0 + 60; t++) {
					double dl = L[t] - L[t - 1];
					int sg = dl > 1e-12 ? 1 : dl < -1e-12 ? -1 : 0;
					if(!sg)
						continue;
					if(sg == sign)
						run += dl;
					else {
						if(sign && fabs(run) >= 0.1 && sign != last) {
							alt++;
							last = sign;
						}
						sign = sg;
						run = dl;
					}
				}
				if(sign && fabs(run) >= 0.1 && sign != last)
					alt++;
				if(alt / 2 > worst)
					worst = alt / 2;
			}
			printf("class %d: %u frames, loop %u ms, footprint %zu px, worst %u pulse(s)/s\n",
				   c, n, (unsigned)loop, fp, worst);
			CHECK(worst < 3, "class %d: %u light/dark pulses in a second", c, worst);
			free(L);
		}
		for(unsigned k = 0; k < n; k++)
			free(fr[k]);
	}
	if(!print)
		CHECK(golden_seen == sizeof GOLD / sizeof GOLD[0] && golden_seen > 0,
			  "every golden checked (%u)", golden_seen);
	free(ref);
	if(failures) {
		printf("test_seasonal_logo_assets: %u FAILED\n", failures);
		return 1;
	}
	printf("test_seasonal_logo_assets: PASS\n");
	return 0;
}
