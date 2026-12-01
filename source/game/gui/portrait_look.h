/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* PARITY-HANDSON: the menu player figure looks at the cursor, Beta's way.
 *
 * Decompile (owned b1.7.3, GuiInventory.java), in words:
 *   :26-27  the mouse position is kept in GUI units
 *   :40     the figure's FEET are placed at (left + 51, top + 75)
 *   :41-43  it is drawn mirrored in X, 30 units a block, turned upright
 *   :47-48  dx = (left + 51) - mouseX; dy = (top + 75 - 50) - mouseY
 *           (the reference point is 50 units above the feet)
 *   :52     the WHOLE figure tilts about the feet by -atan(dy / 40) * 20
 *           degrees about X
 *   :53     the body yaw offset is atan(dx / 40) * 20
 *   :54     the yaw is atan(dx / 40) * 40
 *   :55     the pitch is -atan(dy / 40) * 20
 * RenderLiving.java:34-39,54 + :122 then turns the body by renderYawOffset
 * and hands the model head yaw = rotationYaw - renderYawOffset (= the other
 * atan * 20) and head pitch = rotationPitch (ModelBiped.java:70-71).
 * Every angle is in degrees; atan is in radians, as in Beta.
 *
 * Units: Beta measures dx/dy in GUI units of a figure drawn 30 units per
 * block (1.875 units per skin pixel). Our portraits are drawn at `scale`
 * screen pixels per skin pixel (3.25 * h / 112), so one Beta unit is
 * scale * 16 / 30 pixels: the figure answers the cursor exactly as Beta's
 * does relative to its own size, in every box (full, split, station,
 * creative well).
 *
 * Sign: Beta's figure is mirrored (glScalef(-30,...)), ours is not, so a
 * cursor to the RIGHT gives Beta a negative yaw and us a positive one; pitch
 * keeps its sign (cursor below = looks down in both). portrait_look_from_beta
 * is that mapping and nothing else. */
#ifndef GAME_GUI_PORTRAIT_LOOK_H
#define GAME_GUI_PORTRAIT_LOOK_H

#include <math.h>
#include <stdbool.h>

/* The four values GuiInventory sets, in Beta's own convention. */
struct portrait_look_beta {
	float figure_pitch;      /* :52 tilt about X, degrees */
	float render_yaw_offset; /* :53 */
	float rotation_yaw;      /* :54 */
	float rotation_pitch;    /* :55 */
};

/* The pose our renderer takes (degrees). figure_pitch rotates the whole
 * figure about its feet, body_yaw turns the body, head_* are relative to the
 * body (render_model_player's head_pitch / head_yaw). */
struct portrait_look {
	float figure_pitch;
	float body_yaw;
	float head_pitch;
	float head_yaw;
};

/* GuiInventory.java:47-55, same arithmetic; dx/dy in Beta GUI units. */
static inline struct portrait_look_beta portrait_look_beta_angles(float dx,
																  float dy) {
	struct portrait_look_beta b;
	b.figure_pitch = -((float)atan((double)(dy / 40.0F))) * 20.0F;
	b.render_yaw_offset = (float)atan((double)(dx / 40.0F)) * 20.0F;
	b.rotation_yaw = (float)atan((double)(dx / 40.0F)) * 40.0F;
	b.rotation_pitch = -((float)atan((double)(dy / 40.0F))) * 20.0F;
	return b;
}

static inline struct portrait_look portrait_look_from_beta(
	struct portrait_look_beta b) {
	struct portrait_look l;
	l.figure_pitch = b.figure_pitch;
	l.body_yaw = -b.render_yaw_offset;
	l.head_pitch = b.rotation_pitch;
	l.head_yaw = -(b.rotation_yaw - b.render_yaw_offset);
	return l;
}

/* Where a portrait box puts the figure (container_inventory_portrait):
 * scale px per skin pixel, the feet, and the point Beta measures from. */
struct portrait_frame {
	float scale;    /* screen px per skin pixel */
	float unit;     /* screen px per Beta GUI unit = scale * 16 / 30 */
	float feet_x;   /* = Beta's left + 51 */
	float feet_y;   /* = Beta's top + 75 */
	float anchor_y; /* = Beta's top + 75 - 50 */
};

static inline struct portrait_frame portrait_frame_of(int x, int y, int w,
													  int h) {
	struct portrait_frame f;
	f.scale = 3.25F * (float)h / 112.0F;
	f.unit = f.scale * 16.0F / 30.0F;
	f.feet_x = (float)x + (float)(w / 2);
	/* the figure's centre sits at y + h*50/112 (integer, as drawn) and its
	 * feet 18 skin px below it (render_model_player: legs end at -28, the
	 * portrait lifts the figure by 10) */
	f.feet_y = (float)(y + h * 50 / 112) + 18.0F * f.scale;
	f.anchor_y = f.feet_y - 50.0F * f.unit;
	return f;
}

/* No target (no pointer, nothing focused): the mouse sits on Beta's own
 * reference point, every angle 0 -- the figure faces you. */
static inline struct portrait_look portrait_look_at(struct portrait_frame f,
													bool has_target, float tx,
													float ty) {
	if(!has_target) {
		tx = f.feet_x;
		ty = f.anchor_y;
	}
	float dx = (f.feet_x - tx) / f.unit;
	float dy = (f.anchor_y - ty) / f.unit;
	return portrait_look_from_beta(portrait_look_beta_angles(dx, dy));
}

#endif
