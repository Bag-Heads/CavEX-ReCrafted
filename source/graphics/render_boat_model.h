#ifndef RENDER_BOAT_MODEL_H
#define RENDER_BOAT_MODEL_H

#include "../cglm/cglm.h"
#include <stdint.h>

struct boat_model_vertex { float x, y, z, u, v; };
/* [740c583: ModelBoat.<init>, ModelRenderer.addBox,
 * TexturedQuad.<init>] One of five 24-vertex boxes, after model transforms. */
int render_boat_build_box(int box, struct boat_model_vertex out[24]);
/* RenderManager interpolation + RenderBoat yaw/rock, in engine coordinates. */
void render_boat_pose(mat4 view, vec3 old_pos, vec3 pos,
	float old_yaw, float yaw, int shake_ticks, int damage, int rock_dir,
	float partial, mat4 out);
void render_boat_model(mat4 view, uint8_t light);

#endif
