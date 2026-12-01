#include "graphics/dynamic_texture_fx.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int main(int argc, char** argv) {
	assert(argc == 2);
	struct dynamic_texture_fx* fx = malloc(sizeof(*fx));
	assert(fx);
	const int seeds[] = {100, 98765};
	for(unsigned s = 0; s < 2; s++) {
		char path[1024];
		snprintf(path, sizeof(path), "%s/frames-%d.rgba", argv[1], seeds[s]);
		FILE* f = fopen(path, "rb");
		assert(f);
		dynamic_texture_fx_init(fx, seeds[s]);
		for(unsigned t = 0; t < 128; t++) {
			for(unsigned k = 0; k < DYNAMIC_TEXTURE_COUNT; k++) {
				uint8_t expected[DYNAMIC_TEXTURE_BYTES];
				assert(fread(expected, 1, sizeof(expected), f)
					   == sizeof(expected));
				for(unsigned i = 0; i < sizeof(expected); i++) {
					if(expected[i] != fx->rgba[k][i]) {
						fprintf(stderr,
								"seed%d tick%u kind%u byte%u: C=%u Java=%u\n",
								seeds[s], t + 1, k, i, fx->rgba[k][i],
								expected[i]);
						return 1;
					}
				}
			}
			if(t != 127)
				dynamic_texture_fx_tick(fx);
		}
		assert(fgetc(f) == EOF);
		fclose(f);
		printf("seed%d: 128 ticks x six Beta frames byte-identical\n",
			   seeds[s]);
	}
	clock_t begin = clock();
	for(unsigned t = 0; t < 10000; t++)
		dynamic_texture_fx_tick(fx);
	double us = (double)(clock() - begin) * 1000000.0 / CLOCKS_PER_SEC / 10000;
	printf("generation: %.3fus/tick (10000 ticks); state=%zu bytes\n", us,
		   sizeof(*fx));
	free(fx);
	return 0;
}
