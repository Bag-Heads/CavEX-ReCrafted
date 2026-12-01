/* GPL-3.0-or-later. Beta 1.7.3 live client texture simulations.
 * b4968f5: TextureLavaFX, TextureWaterFX, TextureWaterFlowFX,
 * TextureLavaFlowFX, TextureFlamesFX and RenderEngine.updateDynamicTextures.
 * All six states are independent; the Math.random input stream is shared in
 * Minecraft.startGame registration order. A seed is an explicit stochastic
 * input, not a promise to match an unrecorded Beta global random stream.
 * Allocate this struct in strict MEM2; never put it in MEM1 or on a Wii stack.
 */
#ifndef DYNAMIC_TEXTURE_FX_H
#define DYNAMIC_TEXTURE_FX_H
#include "../worldgen/java_random.h"
#include <stdint.h>

enum dynamic_texture_kind {
	DYNAMIC_LAVA,
	DYNAMIC_WATER,
	DYNAMIC_WATER_FLOW,
	DYNAMIC_LAVA_FLOW,
	DYNAMIC_FIRE,
	DYNAMIC_FIRE_1,
	DYNAMIC_TEXTURE_COUNT
};
#define DYNAMIC_TEXTURE_BYTES 1024
struct dynamic_fluid_field {
	float field[256], next[256], disp[256], vel[256];
};
struct dynamic_flame_field {
	float field[320], next[320];
};
struct dynamic_texture_fx {
	struct java_random random;
	struct dynamic_fluid_field fluid[4];
	struct dynamic_flame_field fire[2];
	uint8_t rgba[DYNAMIC_TEXTURE_COUNT][DYNAMIC_TEXTURE_BYTES];
	uint32_t ticks;
	int8_t lava_offset[16];
};
/* init includes the one registration tick, like RenderEngine.registerTextureFX.
 */
void dynamic_texture_fx_init(struct dynamic_texture_fx* fx, int64_t seed);
void dynamic_texture_fx_tick(struct dynamic_texture_fx* fx);
#endif
