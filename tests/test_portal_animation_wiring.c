/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 * Integration regression uses only pre-existing public entry points, so the
 * identical test can link the saved baseline objects and the candidate.
 */
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "game/camera.h"
#include "game/game_state.h"
#include "game/client_display_tick.h"
#include "network/client_interface.h"
#include "parson/parson.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#include "world.h"

int main(int argc, char** argv) {
	assert(argc==2);
	FILE* f=fopen(argv[1],"rb"); assert(f);
	uint8_t expected[1024];
	assert(fseek(f,2*1024,SEEK_SET)==0);
	assert(fread(expected,1,sizeof(expected),f)==sizeof(expected)); fclose(f);
	assert(clin_init()); world_create(&gstate.world);
	gstate.config_user.root=json_value_init_object();
	json_object_dotset_string(json_value_get_object(gstate.config_user.root),
		"paths.texturepack","texturepacks/beta-1.7.3");
	assert(gfx_setup()); glfwHideWindow(glfwGetCurrentContext());
	assert(tex_init());
	/* TextureFX registration primes frame1. One client tick must expose
	 * frame2 in the exact cell the translucent world pass samples. */
	gstate.world_loaded=false; client_display_tick();
	gstate.world.anim_timer=time_get();
	struct camera camera={0}; world_render(&gstate.world,&camera,true);
	unsigned mismatches=0;
	for(int y=0;y<16;y++) for(int x=0;x<16;x++)
		if(memcmp(texture_anim.data+((y+3)*texture_anim.width+x+3)*4,
			expected+(y*16+x)*4,4)) mismatches++;
	printf("portal runtime frame2 versus Java: %u/256 pixel mismatches\n",mismatches);
	return mismatches?1:0;
}
