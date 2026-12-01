/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* SEASONAL-EASTER-LOGOS: title-logo animation timing. Contract: the header. */

#include "seasonal_logo_anim.h"

#include <stddef.h>

/* ---- anim_v2.py TIMING, transcribed (ms) ---- */

/* Christmas: (time, frame, weight 0/1) keys, linear; 3900 ms. Frame 1..3 =
 * glint groups a, b, c. Between keys of different groups both weights are
 * 0 (the base alone). */
static const struct {
	uint16_t t;
	uint8_t frame, on;
} k_xmas[] = {
	{0, 1, 0},	  {100, 1, 0},	{450, 1, 1},  {600, 1, 1},	{1100, 1, 0},
	{1300, 2, 0}, {1650, 2, 1}, {1800, 2, 1}, {2300, 2, 0}, {2700, 3, 0},
	{3050, 3, 1}, {3200, 3, 1}, {3700, 3, 0}, {3900, 1, 0},
};
#define XMAS_LOOP 3900u

/* Easter Sunday: weight of the glow frame, smoothstep per segment; 7000 ms. */
static const struct {
	uint16_t t;
	uint8_t on;
} k_easter[] = {{0, 0}, {1000, 0}, {3500, 1}, {4500, 1}, {7000, 0}};
#define EASTER_LOOP 7000u

/* Palm Sunday: a -> b -> c -> a, linear chain; 3600 ms (frames 0, 1, 2). */
static const struct {
	uint16_t t;
	uint8_t frame;
} k_palm[] = {{0, 0}, {1200, 1}, {2400, 2}, {3600, 0}};
#define PALM_LOOP 3600u

/* Hard swaps: (frame, hold ms). Letters map d -> 0, a -> 1, b -> 2, c -> 3. */
#define FD 0
#define FA 1
#define FB 2
#define FC 3
struct swap {
	uint8_t frame;
	uint16_t hold;
};
/* hl_flicker.py SEQ (Halloween option 1, maintainer "I like the flicker"). */
static const struct swap k_halloween[] = {
	{FC, 400}, {FD, 300}, {FC, 200}, {FB, 160}, {FC, 260}, {FD, 420},
	{FB, 80},  {FA, 120}, {FC, 240}, {FA, 120}, {FB, 80},  {FD, 380},
	{FC, 300}, {FB, 200}, {FC, 180}, {FD, 500}, {FC, 220}, {FB, 140},
	{FA, 160}, {FB, 100}, {FC, 260}, {FD, 340}, {FC, 240},
};
#define HALLOWEEN_LOOP 5400u
/* anim_v2.py TIMING["holy-saturday"]["seq"]. */
static const struct swap k_holysat[] = {
	{FD, 700}, {FC, 400}, {FD, 600}, {FB, 300}, {FC, 500}, {FD, 900},
	{FC, 300}, {FA, 200}, {FB, 250}, {FC, 400}, {FD, 800}, {FC, 500},
};
#define HOLYSAT_LOOP 5850u

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

uint32_t seasonal_logo_anim_loop_ms(enum seasonal_day_class c) {
	switch(c) {
		case SEASONAL_DAY_CHRISTMAS: return XMAS_LOOP;
		case SEASONAL_DAY_EASTER_OCTAVE: return EASTER_LOOP;
		case SEASONAL_DAY_PALM_SUNDAY: return PALM_LOOP;
		case SEASONAL_DAY_HALLOWEEN: return HALLOWEEN_LOOP;
		case SEASONAL_DAY_HOLY_SATURDAY: return HOLYSAT_LOOP;
		default: return 0;
	}
}

unsigned seasonal_logo_anim_frames(enum seasonal_day_class c) {
	switch(c) {
		case SEASONAL_DAY_CHRISTMAS:
		case SEASONAL_DAY_HALLOWEEN:
		case SEASONAL_DAY_HOLY_SATURDAY: return 4;
		case SEASONAL_DAY_PALM_SUNDAY: return 3;
		case SEASONAL_DAY_EASTER_OCTAVE: return 2;
		default: return 1;
	}
}

/* round(255 * num / den), integers only. */
static uint8_t lin255(uint32_t num, uint32_t den) {
	return (uint8_t)((255u * num + den / 2u) / den);
}

/* round(255 * smoothstep(num / den)), smoothstep(x) = x^2 (3 - 2x). */
static uint8_t smooth255(uint32_t num, uint32_t den) {
	uint64_t n = num, d = den;
	uint64_t top = 255u * n * n * (3u * d - 2u * n);
	uint64_t bot = d * d * d;
	return (uint8_t)((top + bot / 2u) / bot);
}

static struct seasonal_logo_pose swap_eval(const struct swap* seq, size_t n,
										   uint32_t t) {
	struct seasonal_logo_pose p = {0, 0, 0};
	for(size_t k = 0; k < n; k++) {
		if(t < seq[k].hold) {
			p.base = seq[k].frame;
			return p;
		}
		t -= seq[k].hold;
	}
	p.base = seq[n - 1].frame; /* unreachable when the holds sum to the loop */
	return p;
}

struct seasonal_logo_pose seasonal_logo_anim_eval(enum seasonal_day_class c,
												  uint32_t t_ms,
												  unsigned frames_loaded) {
	struct seasonal_logo_pose p = {0, 0, 0};
	uint32_t loop = seasonal_logo_anim_loop_ms(c);
	if(!loop || frames_loaded < seasonal_logo_anim_frames(c))
		return p;
	uint32_t t = t_ms % loop;
	switch(c) {
		case SEASONAL_DAY_CHRISTMAS:
			for(size_t k = 0; k + 1 < COUNT(k_xmas); k++)
				if(t < k_xmas[k + 1].t) {
					uint32_t t0 = k_xmas[k].t, t1 = k_xmas[k + 1].t;
					if(k_xmas[k].frame != k_xmas[k + 1].frame)
						return p; /* gap: base alone */
					p.over = k_xmas[k].frame;
					uint8_t w0 = k_xmas[k].on ? 255 : 0;
					uint8_t w1 = k_xmas[k + 1].on ? 255 : 0;
					uint8_t f = lin255(t - t0, t1 - t0);
					p.weight = w0 == w1 ? w0 : (w1 ? f : (uint8_t)(255u - f));
					if(!p.weight)
						p.over = 0;
					return p;
				}
			return p;
		case SEASONAL_DAY_EASTER_OCTAVE:
			for(size_t k = 0; k + 1 < COUNT(k_easter); k++)
				if(t < k_easter[k + 1].t) {
					uint32_t t0 = k_easter[k].t, t1 = k_easter[k + 1].t;
					uint8_t w0 = k_easter[k].on ? 255 : 0;
					uint8_t w1 = k_easter[k + 1].on ? 255 : 0;
					uint8_t f = smooth255(t - t0, t1 - t0);
					p.weight = w0 == w1 ? w0 : (w1 ? f : (uint8_t)(255u - f));
					p.over = p.weight ? 1 : 0;
					return p;
				}
			return p;
		case SEASONAL_DAY_PALM_SUNDAY:
			for(size_t k = 0; k + 1 < COUNT(k_palm); k++)
				if(t < k_palm[k + 1].t) {
					p.base = k_palm[k].frame;
					p.weight = lin255(t - k_palm[k].t,
									  (uint32_t)(k_palm[k + 1].t - k_palm[k].t));
					p.over = p.weight ? k_palm[k + 1].frame : 0;
					return p;
				}
			return p;
		case SEASONAL_DAY_HALLOWEEN:
			return swap_eval(k_halloween, COUNT(k_halloween), t);
		case SEASONAL_DAY_HOLY_SATURDAY:
			return swap_eval(k_holysat, COUNT(k_holysat), t);
		default: return p;
	}
}

void seasonal_logo_anim_advance(uint32_t* ms, float* frac, float dt,
								uint32_t loop_ms) {
	if(!ms || !frac)
		return;
	if(!loop_ms) {
		*ms = 0;
		*frac = 0.0F;
		return;
	}
	if(dt > 0.0F && dt < 10.0F) { /* a stalled frame never skips > 10 s */
		*frac += dt * 1000.0F;
		uint32_t whole = (uint32_t)*frac;
		*frac -= (float)whole;
		*ms = (uint32_t)(((uint64_t)*ms + whole) % loop_ms);
	} else {
		*ms %= loop_ms;
	}
}
