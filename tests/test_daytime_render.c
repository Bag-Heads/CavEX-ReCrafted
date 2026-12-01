/* T20 render clock regression. RetroMCP WorldProvider:43-59: integer
 * worldTime % 24000, float partial, divide, wrap, then Math.cos easing. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "daytime.h"
#include "game/game_state.h"

static float beta_angle(uint64_t ticks, float partial) {
	int day = (int)(ticks % 24000);
	float a = ((float)day + partial) / 24000.0F - .25F;
	if(a < 0) ++a;
	if(a > 1) --a;
	float linear = a;
	a = 1.0F - (float)((cos((double)a * 3.141592653589793) + 1.0) / 2.0);
	return linear + (a - linear) / 3.0F;
}

int main(void) {
	const uint64_t clocks[] = {0, (UINT64_C(1) << 24) + 7,
		UINT64_C(1000000007), UINT64_C(4000000007), 23999};
	for(unsigned i = 0; i < sizeof(clocks) / sizeof(clocks[0]); i++) {
		for(unsigned step = 0; step < 8; step++) {
			uint64_t clock = clocks[i] + step;
			float previous = -1;
			for(unsigned quarter = 0; quarter < 4; quarter++) {
				float partial = quarter * .25F;
				float ticks = daytime_render_ticks(clock, partial);
				assert(ticks == (float)(clock % 24000) + partial);
				assert(ticks == daytime_render_ticks(clock % 24000, partial));
				float angle = daytime_celestial_angle(ticks / 24000.0F);
				assert(angle == beta_angle(clock, partial));
				assert(angle > previous);
				previous = angle;
			}
		}
		/* Exercise the public wall-clock wrapper too: enclose its partial
		 * with two samples, rather than assuming host scheduling latency. */
		gstate.world_time = clocks[i];
		gstate.world_time_start = time_get();
		ptime_t before = time_get();
		float actual = daytime_get_time();
		ptime_t after = time_get();
		float lo = daytime_render_ticks(clocks[i],
			time_diff_s(gstate.world_time_start, before) * 1000.0F / DAY_TICK_MS);
		float hi = daytime_render_ticks(clocks[i],
			time_diff_s(gstate.world_time_start, after) * 1000.0F / DAY_TICK_MS);
		assert(actual >= lo && actual <= hi);
		/* Gameplay light remains the pre-existing integer path. */
		assert(daytime_skylight_subtracted_at(clocks[i], .5F, .75F)
			== daytime_skylight_subtracted_at(clocks[i] % 24000, .5F, .75F));
	}
	puts("PASS daytime: 0, 2^24+7, 1e9+7, 4e9+7 and day wrap; smooth quarter ticks, exact Beta angle, integer gameplay light");
	return 0;
}
