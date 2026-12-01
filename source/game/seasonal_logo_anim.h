/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* SEASONAL-EASTER-LOGOS: the title-logo animation timing (cosmetic only).
 *
 * A transcription of merge/seasonal-art/work/anim_v2.py TIMING (the
 * normative table, maintainer "anim v2 speeds OK" 2026-11-24), including the
 * Halloween SEQ it imports from hl_flicker.py. Pure integer milliseconds:
 * no clock, no RNG, no allocation. The caller owns time (the title's own ms
 * counter) and the frames (texture.c, seasonal_logo_frame_sub order).
 *
 * Frame numbering per class (seasonal.c s_logo_frames; 0 = the static logo):
 *   Christmas      0 base, 1..3 = base + glint group a, b, c   (crossfade 0 -> k)
 *   Easter octave  0 base, 1 = base + glow (anim-d)            (crossfade 0 -> 1)
 *   Palm Sunday    0 = ripple a (== the base), 1 = b, 2 = c     (crossfade chain)
 *   Halloween      0 = glow d (the static pick), 1..3 = a, b, c (hard swaps)
 *   Holy Saturday  0 = flame d (== the base), 1..3 = a, b, c    (hard swaps)
 *   every other class: static (frame 0 only). */

#ifndef SEASONAL_LOGO_ANIM_H
#define SEASONAL_LOGO_ANIM_H

#include <stdint.h>

#include "seasonal.h"

/* What to draw at one instant: frame `base` fully, then frame `over` with
 * alpha weight/255 on top (weight 0 = `base` alone, one quad). */
struct seasonal_logo_pose {
	uint8_t base;
	uint8_t over;
	uint8_t weight;
};

/* Loop length in ms; 0 for a static class. */
uint32_t seasonal_logo_anim_loop_ms(enum seasonal_day_class c);

/* Frames the animation uses (1 for a static class). */
unsigned seasonal_logo_anim_frames(enum seasonal_day_class c);

/* The pose at t_ms (any value; taken modulo the loop). A static class, or
 * frames_loaded below what the class needs, gives {0, 0, 0}: the static
 * logo alone (the atomic fallback). */
struct seasonal_logo_pose seasonal_logo_anim_eval(enum seasonal_day_class c,
												  uint32_t t_ms,
												  unsigned frames_loaded);

/* The title's ms counter: advance by dt seconds, carry the sub-ms remainder,
 * wrap at the loop (so no seam and no float drift). Pure. */
void seasonal_logo_anim_advance(uint32_t* ms, float* frac, float dt,
								uint32_t loop_ms);

#endif
