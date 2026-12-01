/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * No-op stand-in for texture_atlas.c's tex_atlas_leaf_lights_hold() for the
 * headless front-end suites that link the real screen_texturepacks.c but not
 * the texture atlas (SEASONGEN-A r3 added the call around an in-game Apply).
 * These suites build no chunk meshes, so there is no leaf-light state to hold.
 * test_texturepacks_screen keeps its own recording stub instead. */

#include <stdbool.h>

#include "../../source/graphics/texture_atlas.h"

void tex_atlas_leaf_lights_hold(bool on) {
	(void)on;
}
