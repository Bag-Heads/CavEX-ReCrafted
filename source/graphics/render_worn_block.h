#ifndef RENDER_WORN_BLOCK_H
#define RENDER_WORN_BLOCK_H

/* PUMPKIN-HEAD-PARITY: a block worn in the helmet slot (in Beta only the
 * pumpkin can get there by hand: SlotArmor.java:18) is drawn on the player's
 * head. Beta 1.7.3 RenderPlayer.renderSpecials (RenderPlayer.java:103-117),
 * in words: if the helmet slot (armour slot 3) holds a block (item id below
 * 256), move into the head's frame; for a block drawn in 3D, lift it 0.25
 * (Y down), turn it 180 degrees about Y and scale it by 10/16 with Y
 * flipped; then draw the item and restore the matrix.
 *
 * ItemRenderer.renderItem (ItemRenderer.java:23-25) then draws the block as
 * in the inventory (RenderBlocks.renderBlockOnInventory, with the stack's
 * damage as metadata), which for a render-type-0 block (the pumpkin) draws the
 * six faces of the unit block translated by (-0.5,-0.5,-0.5)
 * (RenderBlocks.java:3336-3368), faces textured with
 * getBlockTextureFromSideAndMetadata(side, damage). A worn pumpkin has
 * damage 0, so its carved face is side 3 (+Z) (BlockPumpkin.java:24).
 *
 * renderSpecials is RenderPlayer-only (RenderPlayer.renderEquippedItems,
 * RenderPlayer.java:261-262). Zombies, skeletons, pigmen and giants use
 * RenderBiped.renderEquippedItems (RenderBiped.java:13-46), which draws only
 * getHeldItem() in the right hand: Beta mobs never wear anything.
 *
 * Frame mapping. bipedHead.postRender puts us in the head's frame (Beta
 * model space, Y down, origin at the neck rotationPoint (0,0,0)). CaveWii's
 * biped maps a Beta model point (x,y,z) px to (x+8, 24-y, z+8) px, Y up
 * (render_entity_biped), and head_mv already carries the neck pivot, yaw and
 * pitch. With F = diag(1,-1,1):
 *   F * T(0,-4px,0) = T(0,+4px,0) * F
 *   F * Ry(180)     = Ry(180) * F
 *   F * S(10,-10,10)px = S(10,10,10)px     (Beta's -Y scale undoes Y-down)
 * so in CaveWii's head frame (blocks; 1 px = 1/16) the unit block [0,1]^3
 * goes through
 *   T(8/16, 28/16, 8/16) * Ry(180) * S(10/16) * T(-0.5,-0.5,-0.5).
 * The block centre lands on the head centre (8,28,8) px, the block is 10 px
 * on a side (the 8 px head plus 1 px all round), its top stays up, and its
 * +Z face (the carved face at damage 0) turns to -Z, the head's front. */

#include <stdbool.h>
#include <stdint.h>

#include "../cglm/cglm.h"

// Beta renderSpecials constants (RenderPlayer.java:109-112).
#define RENDER_WORN_BLOCK_SCALE (10.0F / 16.0F)
#define RENDER_WORN_BLOCK_LIFT (0.25F)     // glTranslatef(0, -0.25, 0), Y down
#define RENDER_WORN_BLOCK_YAW_DEG (180.0F) // glRotatef(180, 0, 1, 0)
// getItemDamage() of a worn pumpkin; the equipment wire carries ids only.
#define RENDER_WORN_BLOCK_METADATA 0

// Beta's shiftedIndex < 256 gate: only block ids are drawn on the head.
static inline bool render_worn_block_id_ok(int id) {
	return id > 0 && id < 256;
}

// Model matrix from the unit block [0,1]^3 to CaveWii's biped head frame
// (the frame head_mv maps from). Compose as head_mv * out.
static inline void render_worn_block_model(mat4 out) {
	// Beta neck (0,0,0) -> (8,24,8) px; Beta -0.25 (Y down) -> +4 px up.
	glm_translate_make(out,
					   (vec3) {8.0F / 16.0F, 24.0F / 16.0F + RENDER_WORN_BLOCK_LIFT,
							   8.0F / 16.0F});
	glm_rotate_y(out, glm_rad(RENDER_WORN_BLOCK_YAW_DEG), out);
	glm_scale_uni(out, RENDER_WORN_BLOCK_SCALE);
	// renderBlockOnInventory centres the unit block: -0.5 on each axis.
	glm_translate(out, (vec3) {-0.5F, -0.5F, -0.5F});
}

#endif
