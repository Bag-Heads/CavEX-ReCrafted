/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* PARITY-HANDSON: Beta's worn-pumpkin blur (GuiIngame.java:39-42, 264-282).
 * Rule and citations: pumpkin_blur.h. */
#include "pumpkin_blur.h"

#include "../item/inventory.h"
#include "../platform/gfx.h"
#include "../platform/texture.h"
#include "gui_util.h"

bool pumpkin_blur_draw(struct inventory* inv, int width, int height) {
	struct item_data helmet = {0};
	/* armorItemInSlot(3) = the helmet = window slot INVENTORY_SLOT_ARMOR */
	bool has = inv && inventory_get_slot(inv, INVENTORY_SLOT_ARMOR, &helmet);
	/* CaveWii has no third-person view and no F1 hide-GUI (pumpkin_blur.h) */
	if(!pumpkin_blur_visible(has, has ? helmet.id : 0, false, false, false))
		return false;
	/* With no misc/pumpkinblur.png in the pack or the bundle, draw nothing:
	 * never a slot's stale texels. */
	if(!texture_pumpkin_blur.data)
		return false;
	struct pumpkin_blur_quad q = pumpkin_blur_quad(width, height);
	gfx_bind_texture(&texture_pumpkin_blur);
	gfx_blending(MODE_BLEND); /* :267 SRC_ALPHA, ONE_MINUS_SRC_ALPHA */
	gfx_alpha_test(false);    /* :269 the soft edge keeps every alpha */
	gutil_texquad(q.x, q.y, q.tx, q.ty, q.tw, q.th, q.width, q.height);
	gfx_alpha_test(true);     /* :280 */
	return true;
}
