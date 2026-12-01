/* GPL-3.0-or-later. Literal float kernels from recovered Beta b4968f5.
 * The offline FX ports retain their legacy LCG/ramp semantics; these live
 * kernels use Java nextDouble, separate fields and Beta draw/evaluation order.
 */
#include "dynamic_texture_fx.h"
#include "../worldgen/beta_math.h"
#include <string.h>

static void lava_tick(struct dynamic_texture_fx* fx, unsigned kind) {
	struct dynamic_fluid_field* w = &fx->fluid[kind];
	for(int x = 0; x < 16; x++) {
		for(int y = 0; y < 16; y++) {
			float sum = 0.0F;
			for(int xx = x - 1; xx <= x + 1; xx++)
				for(int yy = y - 1; yy <= y + 1; yy++)
					sum += w->field[((xx + fx->lava_offset[y]) & 15)
									+ ((yy + fx->lava_offset[x]) & 15) * 16];
			int i = x + y * 16;
			w->next[i] = sum / 10.0F
				+ (w->disp[x + y * 16] + w->disp[((x + 1) & 15) + y * 16]
				   + w->disp[((x + 1) & 15) + ((y + 1) & 15) * 16]
				   + w->disp[x + ((y + 1) & 15) * 16])
					/ 4.0F * 0.8F;
			w->disp[i] += w->vel[i] * 0.01F;
			if(w->disp[i] < 0.0F)
				w->disp[i] = 0.0F;
			w->vel[i] -= 0.06F;
			if(jrand_next_double(&fx->random) < 0.005)
				w->vel[i] = 1.5F;
		}
	}
	memcpy(w->field, w->next, sizeof(w->field));
	/* Java int counter / 3 truncates toward zero, including after wrap. */
	int64_t tick = fx->ticks <= INT32_MAX ?
		(int64_t)fx->ticks :
		(int64_t)fx->ticks - INT64_C(4294967296);
	uint32_t scroll = kind == DYNAMIC_LAVA_FLOW ? (uint32_t)(tick / 3) * 16 : 0;
	for(unsigned i = 0; i < 256; i++) {
		float v = w->field[(i - scroll) & 255] * 2.0F;
		if(v > 1.0F)
			v = 1.0F;
		if(v < 0.0F)
			v = 0.0F;
		uint8_t* p = fx->rgba[kind] + i * 4;
		p[0] = (int)(v * 100.0F + 155.0F);
		p[1] = (int)(v * v * 255.0F);
		p[2] = (int)(v * v * v * v * 128.0F);
		p[3] = 255;
	}
}

static void water_tick(struct dynamic_texture_fx* fx, unsigned kind) {
	struct dynamic_fluid_field* w = &fx->fluid[kind];
	int flow = kind == DYNAMIC_WATER_FLOW;
	for(int x = 0; x < 16; x++) {
		for(int y = 0; y < 16; y++) {
			float sum = 0.0F;
			for(int d = 0; d < 3; d++)
				sum += w->field[flow ? x + ((y - 2 + d) & 15) * 16 :
									   ((x - 1 + d) & 15) + y * 16];
			w->next[x + y * 16]
				= sum / (flow ? 3.2F : 3.3F) + w->disp[x + y * 16] * 0.8F;
		}
	}
	for(int x = 0; x < 16; x++) {
		for(int y = 0; y < 16; y++) {
			int i = x + y * 16;
			w->disp[i] += w->vel[i] * 0.05F;
			if(w->disp[i] < 0.0F)
				w->disp[i] = 0.0F;
			w->vel[i] -= flow ? 0.3F : 0.1F;
			if(jrand_next_double(&fx->random) < (flow ? 0.2 : 0.05))
				w->vel[i] = 0.5F;
		}
	}
	memcpy(w->field, w->next, sizeof(w->field));
	uint32_t scroll = flow ? fx->ticks * 16 : 0;
	for(unsigned i = 0; i < 256; i++) {
		float v = w->field[(i - scroll) & 255];
		if(v > 1.0F)
			v = 1.0F;
		if(v < 0.0F)
			v = 0.0F;
		float v2 = v * v;
		uint8_t* p = fx->rgba[kind] + i * 4;
		p[0] = (int)(32.0F + v2 * 32.0F);
		p[1] = (int)(50.0F + v2 * 64.0F);
		p[2] = 255;
		p[3] = (int)(146.0F + v2 * 50.0F);
	}
}

static void fire_tick(struct dynamic_texture_fx* fx, unsigned kind) {
	struct dynamic_flame_field* w = &fx->fire[kind - DYNAMIC_FIRE];
	for(int x = 0; x < 16; x++) {
		for(int y = 0; y < 20; y++) {
			int count = 18;
			float sum = w->field[x + (y + 1) % 20 * 16] * (float)count;
			for(int xx = x - 1; xx <= x + 1; xx++) {
				for(int yy = y; yy <= y + 1; yy++) {
					if(xx >= 0 && xx < 16 && yy >= 0 && yy < 20)
						sum += w->field[xx + yy * 16];
					count++;
				}
			}
			w->next[x + y * 16] = sum / ((float)count * 1.06F);
			if(y >= 19) {
				double r1 = jrand_next_double(&fx->random);
				double r2 = jrand_next_double(&fx->random);
				double r3 = jrand_next_double(&fx->random);
				double r4 = jrand_next_double(&fx->random);
				w->next[x + y * 16]
					= (float)(r1 * r2 * r3 * 4.0 + r4 * (double)0.1F
							  + (double)0.2F);
			}
		}
	}
	memcpy(w->field, w->next, sizeof(w->field));
	for(unsigned i = 0; i < 256; i++) {
		float v = w->field[i] * 1.8F;
		if(v > 1.0F)
			v = 1.0F;
		if(v < 0.0F)
			v = 0.0F;
		uint8_t* p = fx->rgba[kind] + i * 4;
		p[0] = (int)(v * 155.0F + 100.0F);
		p[1] = (int)(v * v * 255.0F);
		p[2] = (int)(v * v * v * v * v * v * v * v * v * v * 255.0F);
		p[3] = v < 0.5F ? 0 : 255;
	}
}

void dynamic_texture_fx_tick(struct dynamic_texture_fx* fx) {
	fx->ticks++;
	lava_tick(fx, DYNAMIC_LAVA);
	water_tick(fx, DYNAMIC_WATER);
	water_tick(fx, DYNAMIC_WATER_FLOW);
	lava_tick(fx, DYNAMIC_LAVA_FLOW);
	fire_tick(fx, DYNAMIC_FIRE);
	fire_tick(fx, DYNAMIC_FIRE_1);
}

void dynamic_texture_fx_init(struct dynamic_texture_fx* fx, int64_t seed) {
	memset(fx, 0, sizeof(*fx));
	jrand_set_seed(&fx->random, seed);
	/* Cache precisely the 16 integer MathHelper sine results, not libm sinf. */
	for(int i = 0; i < 16; i++)
		fx->lava_offset[i]
			= (int)(mh_sin((float)i * 3.1415927F * 2.0F / 16.0F) * 1.2F);
	dynamic_texture_fx_tick(fx);
}
