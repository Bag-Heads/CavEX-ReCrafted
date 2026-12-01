/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 * VISUALS-1: real client display sampling, particle system and GL uploads.
 */
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "block/blocks.h"
#include "game/client_display_tick.h"
#include "game/game_state.h"
#include "graphics/portal_fx.h"
#include "particle.h"
#include "parson/parson.h"
#include "platform/texture.h"
#include "world.h"
#include "game/camera.h"
#include "graphics/render_block.h"
#include "platform/gfx.h"
#include "platform/tex_gx_conv.h"
#include "network/client_interface.h"
#include "network/client_world_payload.h"
#include "game/client_world_context.h"
#include <math.h>

static void near(float actual, float expected) {
	assert(fabsf(actual - expected) < 0.00001F);
}

static void particle_goldens(void) {
	/* EntityPortalFX.java:27-42, hand-derived binary-exact samples:
	 * growth = 1-(1-t)^2, light = world*(1-t^4)+t^4. Partial ticks
	 * affect only growth. Non-unit size catches replacement vs multiplication. */
	assert(particle_portal_size(.0625F, 0, 40, 0) == 0);
	assert(particle_portal_size(.0625F, 10, 40, 0) == .02734375F);
	assert(particle_portal_size(.0625F, 20, 40, 0) == .046875F);
	assert(particle_portal_size(.0625F, 39, 40, 1) == .0625F);
	assert(particle_portal_size(.0625F, 19, 40, 1) == .046875F);
	assert(particle_portal_size(.0625F, 5, 44, .5F) == .0146484375F);
	assert(particle_portal_brightness(.25F, 0, 40) == .25F);
	assert(particle_portal_brightness(.25F, 10, 40) == .2529296875F);
	assert(particle_portal_brightness(.25F, 20, 40) == .296875F);
	assert(particle_portal_brightness(.25F, 30, 40) == .4873046875F);
	assert(particle_portal_brightness(.25F, 40, 40) == 1);
	assert(particle_portal_brightness(0, 20, 40) == .0625F);
	assert(particle_portal_brightness(1, 20, 40) == 1);
	puts("Portal render size/partial-tick and fourth-power brightness goldens PASS");
	/* Hand-derived from BlockPortal.randomDisplayTick's exact operations:
	 * same seven float draws; only the neighbour-selected normal changes. */
	float r[7] = {.125F, .25F, .75F, 0, .5F, .875F, .625F};
	vec3 p,v;
	portal_display_pos(-4,64,12,false,r,-1,p,v);
	near(p[0],-3.75F); near(p[1],64.25F); near(p[2],12.75F);
	near(v[0],-1.25F); near(v[1],0); near(v[2],.1875F);
	portal_display_pos(-4,64,12,true,r,1,p,v);
	near(p[0],-3.875F); near(p[1],64.25F); near(p[2],12.75F);
	near(v[0],-.25F); near(v[1],0); near(v[2],1.25F);
	particle_clear_all();
	particle_generate_portal(p,v);
	struct particle before, after;
	assert(particle_test_get(0,&before));
	assert(before.portal && before.lifetime>=40 && before.lifetime<=49);
	assert(before.age==before.lifetime+1 && before.size>=.05F && before.size<.07F);
	assert(before.r>before.g && before.b>before.r);
	for(int tick=0;tick<before.lifetime;tick++) {
		particle_update(); assert(particle_test_get(0,&after));
		float t=(float)tick/before.lifetime;
		float curve=1.0F+t-2.0F*t*t;
		near(after.pos[0],p[0]+v[0]*curve);
		near(after.pos[1],p[1]+v[1]*curve+1.0F-t);
		near(after.pos[2],p[2]+v[2]*curve);
		assert(after.tex==before.tex && !memcmp(after.vel,before.vel,sizeof(vec3)));
	}
	particle_update(); assert(particle_test_count()==0);
	printf("particle maths/lifetime/no damping PASS; particle struct=%zu bytes\n",sizeof(struct particle));
}

static void gx_rectangles(void) {
	uint8_t rgba[32*32*4], expected[sizeof(rgba)], actual[sizeof(rgba)], patch[18*18*4];
	for(size_t i=0;i<sizeof(rgba);i++) rgba[i]=(uint8_t)(i*37);
	for(size_t i=0;i<sizeof(patch);i++) patch[i]=(uint8_t)(i*19+7);
	for(int edge=0;edge<4;edge++) {
		assert(tex_gx_encode(TEX_FMT_RGBA32,rgba,32,32,actual));
		uint8_t changed[sizeof(rgba)]; memcpy(changed,rgba,sizeof(rgba));
		int x=edge?edge:14, y=edge?edge:14;
		for(int row=0;row<18;row++) memcpy(changed+((y+row)*32+x)*4,patch+row*18*4,18*4);
		assert(tex_gx_encode(TEX_FMT_RGBA32,changed,32,32,expected));
		assert(tex_gx_subimage_rgba32(actual,32,32,x,y,18,18,patch));
		assert(!memcmp(actual,expected,sizeof(actual)));
		assert(!tex_gx_subimage_rgba32(actual,32,32,-1,y,18,18,patch));
		assert(!tex_gx_subimage_rgba32(actual,32,32,15,y,18,18,patch));
		assert(!memcmp(actual,expected,sizeof(actual)));
	}
	puts("GX AR/GB unaligned, edge and bounds comparisons PASS");
}

static uint8_t frames[32*1024];
static void cell(unsigned strip,unsigned frame) {
	portal_fx_anim_prepare(strip);
	int x=(strip/14)*126+3, y=(strip%14)*18+3;
	unsigned scale=(unsigned)texture_anim.width/256;
	uint8_t* gpu=malloc(texture_anim.width*texture_anim.height*4); assert(gpu);
	glBindTexture(GL_TEXTURE_2D,texture_anim.id);
	glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,gpu);
	for(int cy=0;cy<16;cy++) for(int cx=0;cx<16;cx++) {
		size_t offset=((y+cy)*scale*texture_anim.width+(x+cx)*scale)*4;
		const uint8_t* want=frames+frame*1024+(cy*16+cx)*4;
		assert(!memcmp(texture_anim.data+offset,want,4));
		assert(!memcmp(gpu+offset,want,4));
	}
	free(gpu);
}

static void atlas(unsigned size) {
	uint8_t* data=malloc(size*size*4); assert(data); memset(data,0x5a,size*size*4);
	assert(tex_gfx_load(&texture_anim,data,size,size,TEX_FMT_RGBA32,false));
	assert(portal_fx_anim_init());
}

static void texture_paths(void) {
	/* Actual GL texture upload/readback, not a tex_gfx_subimage stub. */
	assert(gfx_setup()); glfwHideWindow(glfwGetCurrentContext());
	assert(portal_fx_generate(frames));
	atlas(256);
	/* One earlier real client_display_tick: registered frame1 -> frame2. */
	cell(0,2); cell(27,2); cell(14,2);
	for(int i=0;i<32;i++) { portal_fx_anim_tick(); cell(i%28,(3+i)&31); }
	assert(texture_anim.data[(30*256+40)*4]==0x5a); // other material untouched
	atlas(512); cell(0,2); cell(27,2); // pack reload invalidates tags, preserves clock
	atlas(256);
	/* The production world render path must prepare the cell, even when
	 * no chunk draw follows in this small fixture. */
	world_unload_all(&gstate.world);
	gstate.world.anim_timer=time_get();
	struct camera camera={0};
	world_render(&gstate.world,&camera,true);
	assert(!memcmp(texture_anim.data+(3*256+3)*4,frames+2*1024,4));

	/* Actual consumer handoff: slot1 becomes primary; slot0 remains live.
	 * The per-world tick loop must advance the global texture exactly once. */
	assert(clin_world_payloads_set_enabled(true));
	for(unsigned slot=0;slot<2;slot++)
		clin_process(&(struct client_rpc){.type=CRPC_WORLD_RESET,
			.payload.world_reset={.dimension=slot?-1:0,.local_entity=77,
			.world_index=slot,.world_generation=100+slot}});
	assert(clin_world_payload_primary_slot()==1);
	gstate.world_loaded=false;
	unsigned slots[2], n=clin_world_live_slots(slots); assert(n==2);
	for(unsigned i=0;i<n;i++) {
		struct clin_view_world scope; assert(clin_world_slot_enter(slots[i],&scope));
		client_display_tick(); clin_world_view_leave(&scope);
	}
	cell(5,3); cell(18,3);
	assert(clin_world_payload_bind_view(0,1));
	gstate.players[0].camera.x=1000; gstate.players[0].camera.y=64;
	gstate.players[1].camera.x=0; gstate.players[1].camera.y=64;
	gstate.players[1].camera.z=0;
	for(int x=-15;x<=15;x++) for(int z=-15;z<=15;z++) for(int y=49;y<=79;y++)
		world_set_block(&gstate.world,x,y,z,(struct block_data){.type=BLOCK_PORTAL},false);
	struct clin_view_world guest; assert(clin_world_slot_enter(0,&guest));
	particle_clear_all(); particle_set_camera((vec3){0,64,0});
	gstate.world_loaded=true; client_display_tick(); gstate.world_loaded=false;
	assert(particle_test_count()>0 && particle_test_count()<4000);
	/* VISUALS-2 B0: the sampled cube extends outside Beta's 16-block sphere. */
	clin_world_view_leave(&guest);
	puts("Separated-coordinate split-world portal sampling PASS");
	client_ctx_registry_retire(clin_world_contexts(),0);
	n=clin_world_live_slots(slots); assert(n==1 && slots[0]==1);
	struct clin_view_world scope; assert(clin_world_slot_enter(1,&scope));
	client_display_tick(); clin_world_view_leave(&scope); cell(9,4);
	puts("GL frames/alpha, 32-frame cycle, pack reload, world draw, split clock PASS");
}


int main(void) {
	setvbuf(stdout,NULL,_IONBF,0);
	dict_entity_init(gstate.entities);
	assert(clin_init());
	blocks_init();
	world_create(&gstate.world);
	gstate.config_user.root = json_value_init_object();
	gstate.players[0].camera.y = 64;
	gstate.world_loaded = true;
	gstate.rand_src.seed = 12345;
	particle_init();
	particle_set_camera((vec3){0, 64, 0});
	/* Every cell the production sampler can choose is a portal. */
	for(int x = -15; x <= 15; x++)
		for(int z = -15; z <= 15; z++)
			for(int y = 49; y <= 79; y++)
				world_set_block(&gstate.world, x, y, z,
					(struct block_data){.type = BLOCK_PORTAL}, false);
	client_display_tick();
	size_t count = particle_test_count();
	printf("real client_display_tick portal particles: %zu\n", count);
	if(count == 0) {
		puts("RED: portal display tick produces sound only, no particles");
		return 1;
	}
	/* 1000 samples request four each, but RenderGlobal rejects points
	 * beyond 16 blocks. Admission boundaries are pinned by test_visuals2. */
	assert(count > 0 && count < 4000);
	for(size_t i=0;i<count;i++) {
		struct particle q; assert(particle_test_get(i,&q));
		assert(glm_vec3_distance2(q.pos,(vec3){0,64,0})<=256.0F);
	}
	particle_goldens();
	gx_rectangles();
	texture_paths();
	puts("test_visuals_portal: PASS");
	return 0;
}
