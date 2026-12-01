/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* PARITY-HANDSON: Beta 1.7.3's worn-pumpkin first-person overlay.
 *
 * Decompile (owned b1.7.3):
 *  - GuiIngame.java:39-42 (renderGameOverlay): the blur is drawn when the
 *    view is not third person and the helmet slot (armour slot 3) holds an
 *    item whose id is the pumpkin's. SlotArmor lets only armour or the
 *    plain pumpkin (86) into the helmet slot, never the jack-o-lantern (91).
 *    Order in that function: vignette (fancy only), pumpkin, portal, hotbar.
 *  - GuiIngame.java:264-282 (renderPumpkinBlur): depth test and depth write
 *    off, ordinary alpha blending, white colour, alpha test off, the
 *    misc/pumpkinblur.png texture with linear filtering (RenderEngine.java:
 *    59-62), one quad over the whole scaled screen with UV 0..1: the whole
 *    256x256 sheet stretched over the screen.
 *  - EntityRenderer.java:393-394: the overlay runs when the GUI is not hidden
 *    or a screen is open, i.e. F1 hides the blur
 *    only while no screen is open; an open inventory / pause / chat keeps it.
 *    Sleeping, death and game mode are NOT tested (Beta has no creative; our
 *    creative follows the same rule).
 *
 * CaveWii has no third-person view and no F1 "hide GUI" toggle, so both
 * inputs are always false at the call site; they stay in the predicate so the
 * rule is the decompile's, whole. Each local player (full screen, or each
 * split pane) tests its OWN helmet and draws over its OWN viewport. */
#ifndef GRAPHICS_PUMPKIN_BLUR_H
#define GRAPHICS_PUMPKIN_BLUR_H

#include <stdbool.h>
#include <stdint.h>

#define PUMPKIN_BLUR_ITEM_ID 86 /* Block.pumpkin.blockID (BLOCK_PUMPKIN) */

static inline bool pumpkin_blur_visible(bool has_helmet, uint16_t helmet_id,
										bool third_person, bool hide_gui,
										bool screen_open) {
	if(hide_gui && !screen_open)
		return false; /* EntityRenderer.java:393 */
	return !third_person && has_helmet && helmet_id == PUMPKIN_BLUR_ITEM_ID;
}

/* The one quad, in viewport pixels and gutil 256-per-texture texcoords. */
struct pumpkin_blur_quad {
	int x, y, width, height;
	int tx, ty, tw, th;
};

static inline struct pumpkin_blur_quad pumpkin_blur_quad(int width,
														   int height) {
	struct pumpkin_blur_quad q = {0, 0, width, height, 0, 0, 256, 256};
	return q;
}

/* Draws the blur over the current GUI viewport (width x height) when the
 * helmet slot of `inv` holds the pumpkin and the pack has the sheet; returns
 * whether it drew. The caller restores nothing: GUI mode stays as it was. */
struct inventory;
bool pumpkin_blur_draw(struct inventory* inv, int width, int height);

#endif
