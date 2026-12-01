/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * SEASONAL-PERF-FIX (2026-11-26): TEX_FMT_I8_PLANE, the leaf light mask's
 * upload format (one byte per pixel in, GX I8 out), through the REAL
 * converter (tex_gx_conv.c):
 *   P1 tex_gx_bytes(I8_PLANE) == tex_gx_bytes(I8) == width * height;
 *   P2 tex_gx_encode(I8_PLANE, plane) is byte-identical to
 *      tex_gx_encode(I8, the same values replicated to RGBA) -- so every
 *      model that runs the mask through the I8 encoder (the composite in
 *      test_seasonal_leaf_lights) sees the texels the Wii is given;
 *   P3 the GX I8 8x4 tile layout: the texel (x, y) of the plane is at
 *      ((x / 8) + (y / 4) * (w / 8)) * 32 + (x % 8) + (y % 4) * 8;
 *   P4 the dimension rule: I8_PLANE needs width % 8 == 0 like I8.
 * Over planes holding every value 0..255, a 0/255 mask pattern and random
 * bytes, at 8x4, 64x16, 256x256 and 512x512.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/tex_gx_conv.h"
#include "platform/texture.h"

static unsigned failures;
static void check(bool c, const char* label) {
	printf("%s %s\n", c ? "ok  " : "FAIL", label);
	if(!c)
		failures++;
}

int main(void) {
	static const size_t dims[][2] = {{8, 4}, {64, 16}, {256, 256}, {512, 512}};
	tex_gx_luts_init();
	size_t bad_bytes = 0, bad_eq = 0, bad_layout = 0, cases = 0;
	uint32_t seed = 0x2468ACE1u;
	for(size_t d = 0; d < sizeof dims / sizeof dims[0]; d++)
		for(int pattern = 0; pattern < 3; pattern++) {
			size_t w = dims[d][0], h = dims[d][1];
			uint8_t* plane = malloc(w * h);
			uint8_t* rgba = malloc(w * h * 4);
			uint8_t* a = malloc(w * h);
			uint8_t* b = malloc(w * h);
			if(!plane || !rgba || !a || !b)
				return 2;
			for(size_t i = 0; i < w * h; i++) {
				seed = seed * 1103515245u + 12345u;
				plane[i] = pattern == 0 ? (uint8_t)(i & 0xFF)
					: pattern == 1 ? (((i % w) / 3 + (i / w) / 5) % 4 == 0 ? 255 : 0)
								   : (uint8_t)(seed >> 16);
				memset(rgba + i * 4, plane[i], 4);
			}
			cases++;
			if(tex_gx_bytes(TEX_FMT_I8_PLANE, w, h) != w * h
			   || tex_gx_bytes(TEX_FMT_I8, w, h) != w * h)
				bad_bytes++;
			bool ok_a = tex_gx_encode(TEX_FMT_I8_PLANE, plane, w, h, a);
			bool ok_b = tex_gx_encode(TEX_FMT_I8, rgba, w, h, b);
			if(!ok_a || !ok_b || memcmp(a, b, w * h) != 0)
				bad_eq++;
			for(size_t y = 0; y < h; y++)
				for(size_t x = 0; x < w; x++)
					if(a[((x / 8) + (y / 4) * (w / 8)) * 32 + (x % 8) + (y % 4) * 8]
					   != plane[y * w + x])
						bad_layout++;
			free(plane);
			free(rgba);
			free(a);
			free(b);
		}
	printf("     %zu planes (4 sizes x 3 patterns)\n", cases);
	check(bad_bytes == 0, "P1 I8_PLANE and I8 both take width x height bytes");
	check(bad_eq == 0, "P2 I8_PLANE(plane) == I8(plane replicated to RGBA), byte for byte");
	check(bad_layout == 0, "P3 every plane texel lands in its GX I8 8x4 tile slot");
	check(tex_gfx_dimensions_valid(256, 256, TEX_FMT_I8_PLANE)
			  && !tex_gfx_dimensions_valid(252, 256, TEX_FMT_I8_PLANE)
			  && tex_gfx_dimensions_valid(252, 256, TEX_FMT_I8) == tex_gfx_dimensions_valid(252, 256, TEX_FMT_I8_PLANE),
		  "P4 I8_PLANE follows I8's dimension rule (width % 8)");
	if(failures) {
		printf("test_tex_i8_plane_equiv: %u FAILED\n", failures);
		return 1;
	}
	puts("PASS test_tex_i8_plane_equiv");
	return 0;
}
