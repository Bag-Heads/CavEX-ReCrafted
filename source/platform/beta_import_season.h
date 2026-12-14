/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* Read-only holiday layer fallback helpers for imported Beta 1.7.3 packs
 * (0.1.0/0.1.1/0.1.2 on-Wii imports and PC Pack Helper Beta packs that have no
 * pre-composed seasonal/ folder). Pure C, zero disk writes, zero Mojang art.
 *
 * Defined weak no-ops keep focused standalone texture resolver tests linkable
 * on PE/MinGW when beta_import_season.c is intentionally omitted; full apps
 * and cavex_test_core link beta_import_season.c's strong definitions. */

#ifndef BETA_IMPORT_SEASON_H
#define BETA_IMPORT_SEASON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum bi_season_fb_rule {
	BI_SFB_OVER = 0,
	BI_SFB_RED,
	BI_SFB_RED_CART,
	BI_SFB_STRAW,
	BI_SFB_CHICK,
	BI_SFB_LIGHTS,
	BI_SFB_OWN,
	BI_SFB_MASK,
};

struct bi_season_fb_row {
	unsigned index;
	unsigned group;
	enum bi_season_fb_rule rule;
	const char* layer;
	const char* sha256;
};

/* True when <pack_root>/.cavewii-pack.json identifies an imported Beta 1.7.3
 * pack (either on-Wii importer or PC Pack Helper). Read-only, zero heap. */
bool bi_pack_is_beta_import(const char* pack_root);

/* True when pack_root is a Beta 1.7.3 import whose manifest lists no
 * pre-composed holiday files (eligible for read-only in-memory composition
 * from bundled CC0 beta-layers). Read-only, zero heap. */
bool bi_pack_needs_season_fallback(const char* pack_root);

/* Enumerate tile rows in bi_season_rows[] matching "<season_dir>/<sub_prefix>/".
 * sub_prefix is "terrain", "items", or "terrain-lights". */
size_t bi_season_fb_tile_rows(const char* season_dir, const char* sub_prefix,
							  struct bi_season_fb_row* out, size_t max);

/* Look up a whole-sheet row matching "<season_dir>/<sub_path>" (e.g.
 * "moon.png", "sun.png", "art/kz.png", "mob/sheep_fur.png", "mob/chicken.png"). */
bool bi_season_fb_whole_row(const char* season_dir, const char* sub_path,
							struct bi_season_fb_row* out);

/* Apply one 16x16 tile rule directly onto tile `index` of a 256x256 RGBA8
 * sheet in place (matches beta_import_season.c bit-for-bit). */
bool bi_season_fb_apply_tile(uint8_t* sheet, size_t width, size_t height,
							 unsigned index, enum bi_season_fb_rule rule,
							 const uint8_t* layer);

/* Mask a 16x16 CC0 light layer against tile `index` of a 256x256 RGBA8 terrain
 * sheet into out_rgba[16*16*4]. Returns the count of kept light texels. */
unsigned bi_season_fb_mask_lights(const uint8_t* sheet, size_t width,
								  size_t height, unsigned index,
								  const uint8_t* layer, uint8_t* out_rgba);

/* Straight-alpha integer Porter-Duff source-over of `layer` onto `dst`. */
void bi_season_fb_over_rgba(uint8_t* dst, const uint8_t* layer, size_t pixels);

/* Apply the chick yellow recolour rule in place on a w x h RGBA8 sheet. */
bool bi_season_fb_apply_chick(uint8_t* sheet, unsigned w, unsigned h);

/* Verify `data[0..n)` against an approved 64-hex SHA-256 string. */
bool bi_season_fb_sha256_ok(const uint8_t* data, size_t n, const char* hex);

#ifndef BI_SEASON_IMPLEMENTATION
__attribute__((weak)) bool bi_pack_is_beta_import(const char* pack_root) {
	(void)pack_root;
	return false;
}
__attribute__((weak)) bool bi_pack_needs_season_fallback(const char* pack_root) {
	(void)pack_root;
	return false;
}
__attribute__((weak)) size_t bi_season_fb_tile_rows(const char* season_dir,
													const char* sub_prefix,
													struct bi_season_fb_row* out,
													size_t max) {
	(void)season_dir;
	(void)sub_prefix;
	(void)out;
	(void)max;
	return 0;
}
__attribute__((weak)) bool bi_season_fb_whole_row(const char* season_dir,
												  const char* sub_path,
												  struct bi_season_fb_row* out) {
	(void)season_dir;
	(void)sub_path;
	(void)out;
	return false;
}
__attribute__((weak)) bool bi_season_fb_apply_tile(uint8_t* sheet, size_t width,
												   size_t height, unsigned index,
												   enum bi_season_fb_rule rule,
												   const uint8_t* layer) {
	(void)sheet;
	(void)width;
	(void)height;
	(void)index;
	(void)rule;
	(void)layer;
	return false;
}
__attribute__((weak)) unsigned bi_season_fb_mask_lights(const uint8_t* sheet,
														size_t width,
														size_t height,
														unsigned index,
														const uint8_t* layer,
														uint8_t* out_rgba) {
	(void)sheet;
	(void)width;
	(void)height;
	(void)index;
	(void)layer;
	(void)out_rgba;
	return 0;
}
__attribute__((weak)) void bi_season_fb_over_rgba(uint8_t* dst,
												  const uint8_t* layer,
												  size_t pixels) {
	(void)dst;
	(void)layer;
	(void)pixels;
}
__attribute__((weak)) bool bi_season_fb_apply_chick(uint8_t* sheet, unsigned w,
													unsigned h) {
	(void)sheet;
	(void)w;
	(void)h;
	return false;
}
__attribute__((weak)) bool bi_season_fb_sha256_ok(const uint8_t* data, size_t n,
												  const char* hex) {
	(void)data;
	(void)n;
	(void)hex;
	return false;
}
#endif

#endif
