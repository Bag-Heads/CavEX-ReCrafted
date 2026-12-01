/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include "graphics/gui_util.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#include "lodepng/lodepng.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include "particle.h"
#include "entity/entity_monster.h"
#include "game/game_state.h"
#include "block/blocks.h"
#include "graphics/texture_atlas.h"
#include "game/client_display_tick.h"
#include "network/client_interface.h"
#include "parson/parson.h"
#include "block/block_leaves.h"

/* V2-FIX item 3: BlockRedstoneOre:74-94 tests World.isBlockOpaqueCube.
 * Independent transcription of Beta's isOpaqueCube()==false ids 1-96 (each
 * class's override in the decompile; Block.java:271-273 default true). */
static bool beta_not_opaque(int id,bool fancy) {
	static const int f[]={0,6,8,9,10,11,20,26,27,28,29,30,31,32,33,34,36,37,38,
		39,40,44,50,51,52,53,55,59,60,63,64,65,66,67,68,69,70,71,72,75,76,77,78,
		79,81,83,85,90,92,93,94,96};
	if(id==18) return fancy;
	for(size_t i=0;i<sizeof(f)/sizeof(*f);i++) if(f[i]==id) return true;
	return false;
}

static void ore_opacity_golden(void) {
	world_unload_all(&gstate.world); world_create(&gstate.world);
	particle_set_camera((vec3){0,64,0});
	const int sides[6][3]={{0,1,0},{0,-1,0},{0,0,1},{0,0,-1},{1,0,0},{-1,0,0}};
	unsigned wrong=0;
	for(int fancy=0;fancy<2;fancy++) {
		block_leaves_set_fancy(fancy);
		for(int id=0;id<=96;id++) {
			for(int i=1;i<6;i++) world_set_block(&gstate.world,sides[i][0],64+sides[i][1],sides[i][2],(struct block_data){.type=BLOCK_STONE},false);
			world_set_block(&gstate.world,0,65,0,(struct block_data){.type=(uint8_t)id},false);
			particle_clear_all(); gstate.rand_src.seed=7+id;
			client_display_block_particles(0,64,0,(struct block_data){.type=74});
			size_t want=beta_not_opaque(id,fancy)?1u:0u;
			if(particle_test_count()!=want) {
				printf("B1 ore opacity id=%d fancy=%d particles=%zu expected%zu RED\n",id,fancy,particle_test_count(),want);
				wrong++;
			}
		}
	}
	block_leaves_set_fancy(false);
	for(int i=0;i<6;i++) world_set_block(&gstate.world,sides[i][0],64+sides[i][1],sides[i][2],(struct block_data){0},false);
	printf("B1 ore isBlockOpaqueCube ids0-96 fast+fancy mismatches=%u\n",wrong);
	assert(wrong==0);
}

/* V2-FIX item 1: HEAD particle_generate_torch "spawn 2 sparks per call".
 * Expected count and RNG use are walked BEFORE the call: per spark five
 * draws (3 velocity, size, life), one smoke roll, nine more on smoke. */
static void torch_golden(void) {
	particle_set_camera((vec3){0,64,0});
	uint8_t flame=tex_atlas_lookup_particle(TEXAT_PARTICLE_FLAME);
	unsigned wrong=0;
	for(int seed=1;seed<300;seed++) {
		particle_clear_all(); gstate.rand_src=(struct random_gen){.seed=seed};
		struct random_gen ref=gstate.rand_src; size_t smokes=0;
		for(int i=0;i<2;i++) {
			for(int k=0;k<5;k++) (void)rand_gen_flt(&ref);
			if(rand_gen_flt(&ref)<.1F) { smokes++; for(int k=0;k<9;k++) (void)rand_gen_flt(&ref); }
		}
		particle_generate_torch((vec3){0,64,0});
		size_t flames=0;
		for(size_t i=0;i<particle_test_count();i++) { struct particle p; assert(particle_test_get(i,&p)); flames+=p.tex==flame && p.ignore_light; }
		bool ok=flames==2 && particle_test_count()==2+smokes && ref.seed==gstate.rand_src.seed;
		if(!ok && wrong++<3) printf("B2 torch seed=%d flames=%zu particles=%zu expected2+%zu RED\n",seed,flames,particle_test_count(),smokes);
	}
	printf("B2 torch/burning cue 2 sparks per call, seeds1-299 wrong=%u\n",wrong);
	assert(wrong==0);
}

/* EntityFish:285-300 client consumer: six bubbles then six splashes at the
 * transmitted origins (positions are drawn server-side on gameplay_rng). */
static void fish_golden(void) {
	particle_set_camera((vec3){0,64,0}); particle_clear_all();
	struct client_rpc fish={.type=CRPC_SMOKE_PUFF,.payload.smoke_puff={.effect=CLIENT_PARTICLE_FISH_BITE,.velocity={.1F,0,0}}};
	for(int i=0;i<12;i++) glm_vec3_copy((vec3){-.25F+i*.04F,65,.2F-i*.03F},fish.payload.smoke_puff.points[i]);
	clin_process(&fish);
	printf("B2 fish bite particles=%zu expected12\n",particle_test_count());
	assert(particle_test_count()==12);
	for(int i=0;i<12;i++) { struct particle p; assert(particle_test_get(i,&p));
		assert(!memcmp(p.pos,fish.payload.smoke_puff.points[i],sizeof(vec3)));
		assert(i<6 ? (p.bubble && p.extra_fx==5) : (!p.bubble && p.extra_fx==2)); }
}

/* V2-FIX item 4: item layer bound. Heavy scene, denser than Beta allows:
 * 8 size-4 slimes each landing every 12 ticks (Beta: jump delay
 * (rand(20)+10)/3 >= 3 ticks plus 12 airborne ticks for motionY .42, so
 * >= 15) and two 8-fragment snowball impacts every 4 ticks, all inside the
 * 16-block spawn sphere. Peak must stay below the 4000 cap (no eviction);
 * the cap itself evicts oldest first and bounds MEM2 at 4000*72 B (Beta EffectRenderer cap). */
static void item_ring_bound_golden(void) {
	/* Bound to the loaded client world: particle_update reads its light. */
	struct particle_system* sys=particle_system_create(&gstate.world); assert(sys);
	struct particle_system* previous=particle_system_select(sys);
	particle_set_camera((vec3){0,64,0}); gstate.rand_src=(struct random_gen){.seed=99};
	size_t peak=0;
	for(int tick=0;tick<600;tick++) {
		for(int s=0;s<8;s++) if(tick%12==(s*3)%12) particle_generate_beta_slime((vec3){(float)(s%4)*3-4,64,(float)(s/4)*6-3},4);
		if(tick%4==0) for(int t=0;t<2;t++) for(int i=0;i<8;i++) particle_generate_beta_fragment((vec3){(float)t*2,65,1},14);
		particle_update();
		if(particle_test_count()>peak) peak=particle_test_count();
	}
	printf("B2 item ring heavy-scene peak=%zu (cap4000) evictions=%zu mem2=%zu B\n",peak,particle_test_evictions(TEXTURE_ATLAS_ITEMS),particle_system_mem2_bytes(sys));
	assert(peak<4000 && particle_test_evictions(TEXTURE_ATLAS_ITEMS)==0);
	particle_clear_all();
	for(int i=0;i<4100;i++) particle_generate_beta_fragment((vec3){0,64,0},14);
	printf("B2 item ring after4100 fragments count=%zu evictions=%zu mem2=%zu B\n",particle_test_count(),particle_test_evictions(TEXTURE_ATLAS_ITEMS),particle_system_mem2_bytes(sys));
	assert(particle_test_count()==4000 && particle_test_evictions(TEXTURE_ATLAS_ITEMS)==4100-4000);
	assert(particle_system_mem2_bytes(sys)==4000*sizeof(struct particle));
	particle_system_select(previous); particle_system_destroy(sys);
}

static void cull_golden(void) {
	/* Beta RenderGlobal.spawnParticle:1276-1282: <= 16^2 (inclusive),
	 * three axes and a translated camera; both atlas admission paths. */
	particle_set_camera((vec3){3, 64, -2});
	const float offsets[][3] = {
		{16,0,0},{0,-16,0},{0,0,16},{0,0,0},{8,8,8},
		{16.0001F,0,0},{0,-16.0001F,0},{0,0,-16.0001F},{10,10,10}
	};
	for(int atlas=0; atlas<PARTICLE_ATLAS_COUNT; atlas++) {
		particle_clear_all();
		for(size_t i=0;i<sizeof(offsets)/sizeof(*offsets);i++) {
			vec3 p={3+offsets[i][0],64+offsets[i][1],-2+offsets[i][2]};
			particle_add(p,(vec3){0},0,.1F,20,false,255,255,255,false,atlas);
			printf("cull atlas=%d case=%zu count=%zu expected=%zu\n",atlas,i,
				particle_test_count(),i<5?i+1:5);
			assert(particle_test_count()==(i<5?i+1:5));
		}
	}
	/* New portal/spawner generators also enter this shared cull. */
	particle_clear_all();
	particle_generate_portal((vec3){20,64,-2},(vec3){0});
	particle_generate_spawner((vec3){20,64,-2});
	assert(particle_test_count()==0);
	puts("B0 inclusive spherical spawn distance golden PASS");
}

static void block_sampler_red(void) {
    dict_entity_init(gstate.entities); assert(clin_init());
    gstate.config_user.root=json_value_init_object();
    gstate.players[0].camera.y=64; gstate.world_loaded=true;
    particle_set_camera((vec3){0,64,0});
    for(int x=-15;x<=15;x++) for(int y=49;y<=79;y++) for(int z=-15;z<=15;z++)
        world_set_block(&gstate.world,x,y,z,(struct block_data){.type=BLOCK_FURNACE_LIT,.metadata=2},false);
    client_display_tick();
    printf("B1 real furnace sampler particles=%zu expected>0\n",particle_test_count());
    assert(particle_test_count()>0);
}

static void close_to(float a,float b) { assert(fabsf(a-b)<.00001F); }
static void block_goldens(void) {
	world_unload_all(&gstate.world); world_create(&gstate.world);
	particle_set_camera((vec3){0,64,0});
	/* BlockFurnace:63-83. Hand-derived face offsets and draw order. */
	for(int meta=2;meta<=5;meta++) {
		particle_clear_all(); gstate.rand_src.seed=421;
		struct random_gen ref=gstate.rand_src;
		float y=64+rand_gen_flt(&ref)*6.0F/16.0F;
		float lateral=rand_gen_flt(&ref)*.6F-.3F;
		client_display_block_particles(0,64,0,(struct block_data){.type=BLOCK_FURNACE_LIT,.metadata=meta});
		assert(particle_test_count()==2);
		struct particle p,f; assert(particle_test_get(0,&p) && particle_test_get(1,&f));
		close_to(p.pos[0],.5F+(meta==4?-.52F:meta==5?.52F:lateral));
		close_to(p.pos[1],y);
		close_to(p.pos[2],.5F+(meta==2?-.52F:meta==3?.52F:lateral));
		assert(!memcmp(p.pos,f.pos,sizeof(vec3)) && p.spawner_fx==1 && f.spawner_fx==2);
	}
	particle_clear_all();
	client_display_block_particles(0,64,0,(struct block_data){.type=BLOCK_FURNACE});
	assert(particle_test_count()==0);
	/* BlockFire: supported=3; each of five burning sides=2. */
	world_set_block(&gstate.world,0,63,0,(struct block_data){.type=BLOCK_STONE},false);
	client_display_block_particles(0,64,0,(struct block_data){.type=BLOCK_FIRE});
	assert(particle_test_count()==3);
	for(size_t i=0;i<3;i++) { struct particle p; assert(particle_test_get(i,&p));
		assert(p.spawner_fx==1 && p.pos[1]>=64.5F && p.pos[1]<65 && p.lifetime>=20 && p.lifetime<=100); }
	world_set_block(&gstate.world,0,63,0,(struct block_data){0},false);
	const int d[5][3]={{-1,0,0},{1,0,0},{0,0,-1},{0,0,1},{0,1,0}};
	for(int face=0;face<5;face++) {
		world_set_block(&gstate.world,d[face][0],64+d[face][1],d[face][2],(struct block_data){.type=BLOCK_PLANKS},false);
		particle_clear_all(); client_display_block_particles(0,64,0,(struct block_data){.type=BLOCK_FIRE});
		assert(particle_test_count()==2);
		for(size_t i=0;i<2;i++) { struct particle p; assert(particle_test_get(i,&p));
			int axis=face<2?0:face<4?2:1; float a=p.pos[axis]-(axis==1?64:0);
			assert(d[face][axis]<0 ? (a>=0 && a<.1F) : (a>.9F && a<=1)); }
		world_set_block(&gstate.world,d[face][0],64+d[face][1],d[face][2],(struct block_data){0},false);
	}
	/* BlockRedstoneOre: lit only; positive-Y underside quirk=5 exposed
	 * faces, sealed=0. */
	particle_clear_all(); client_display_block_particles(0,64,0,(struct block_data){.type=74});
	assert(particle_test_count()==5);
	const int sides[6][3]={{0,1,0},{0,-1,0},{0,0,1},{0,0,-1},{1,0,0},{-1,0,0}};
	for(int i=0;i<6;i++) world_set_block(&gstate.world,sides[i][0],64+sides[i][1],sides[i][2],(struct block_data){.type=BLOCK_STONE},false);
	particle_clear_all(); client_display_block_particles(0,64,0,(struct block_data){.type=74}); assert(particle_test_count()==0);
	client_display_block_particles(0,64,0,(struct block_data){.type=73}); assert(particle_test_count()==0);
	/* BlockRedstoneRepeater: all4 facings x4 delays, both random lamps.
	 * Reference doubles follow Java, independently of production switch. */
	for(int meta=0;meta<16;meta++) for(int seed=1;seed<30;seed++) {
		particle_clear_all(); gstate.rand_src.seed=seed;
		struct random_gen ref=gstate.rand_src; float expected[3];
		for(int k=0;k<3;k++) expected[k]=(float)((double)(k==1?64.4F:.5F)+(double)(rand_gen_flt(&ref)-.5F)*.2);
		int lamp=rand_gen_int(&ref,2); float offset=lamp?(-.0625F+(meta>>2)*.125F):-.3125F;
		int axis=(meta&1)?0:2; int sign=((meta&3)==1||(meta&3)==2)?-1:1;
		expected[axis]+=offset*sign;
		client_display_block_particles(0,64,0,(struct block_data){.type=BLOCK_REDSTONE_REPEATER_LIT,.metadata=meta});
		assert(particle_test_count()==1); struct particle p; assert(particle_test_get(0,&p));
		for(int k=0;k<3;k++) close_to(p.pos[k],expected[k]);
		assert(p.dust && p.r>0 && p.g==0 && p.b==0);
	}
	particle_clear_all(); client_display_block_particles(0,64,0,(struct block_data){.type=BLOCK_REDSTONE_REPEATER}); assert(particle_test_count()==0);
	puts("B1 furnace/fire/ore/repeater spawn maths and counts PASS");
}

static void entity_red(void) {
    dict_entity_init(gstate.entities); particle_clear_all();
    particle_set_camera((vec3){0,64,0});
    struct entity* e=calloc(1,sizeof(*e)); assert(e);
    entity_fireball(42,e,false,&gstate.world,0,(float[]){1,0,0});
    glm_vec3_copy((vec3){0,64,0},e->pos); glm_vec3_copy(e->pos,e->network_pos);
    dict_entity_set_at(gstate.entities,42,e); entities_client_tick(gstate.entities);
    printf("B2 real fireball client tick particles=%zu expected1\n",particle_test_count());
    assert(particle_test_count()==1);
    dict_entity_erase(gstate.entities,42); free(e);
}

static void entity_goldens(void) {
	/* The ordinary local/remote publication uses CRPC_SPAWN_ARROW's fireball
	 * flag, not the direct EntityFireball factory exercised by the RED. */
	assert(clin_init());
	clin_process(&(struct client_rpc){.type=CRPC_WORLD_RESET,
		.payload.world_reset={.local_entity=99}});
	particle_set_camera((vec3){0,64,0}); particle_clear_all();
	clin_process(&(struct client_rpc){.type=CRPC_SPAWN_ARROW,
		.payload.spawn_arrow={.entity_id=43,.fireball=true,.pos={0,64,0}}});
	assert(dict_entity_get(gstate.entities,43)); entities_client_tick(gstate.entities);
	assert(particle_test_count()==1);
	clin_process(&(struct client_rpc){.type=CRPC_ENTITY_DESTROY,.payload.entity_destroy={.entity_id=43}});
	particle_clear_all();
	clin_process(&(struct client_rpc){.type=CRPC_SMOKE_PUFF,
		.payload.smoke_puff={.effect=CLIENT_PARTICLE_BUBBLE,.pos={0,64,0}}});
	struct particle single; assert(particle_test_count()==1 && particle_test_get(0,&single) && single.bubble);
	particle_clear_all();
	clin_process(&(struct client_rpc){.type=CRPC_SMOKE_PUFF,
		.payload.smoke_puff={.effect=CLIENT_PARTICLE_SPLASH,.pos={0,64,0}}});
	assert(particle_test_count()==1 && particle_test_get(0,&single) && single.extra_fx==2);
	/* Real common entity tick: first-update guard, dry->wet edge only,
	 * subsequent arrow/fireball bubbles, and read-only motion/RNG. */
	struct entity* wet=calloc(1,sizeof(*wet)); assert(wet);
	entity_fireball(44,wet,false,&gstate.world,0,(float[]){1,0,0});
	glm_vec3_copy((vec3){0,64.25F,0},wet->pos); glm_vec3_copy(wet->pos,wet->network_pos);
	glm_vec3_copy((vec3){.25F,0,0},wet->vel);
	dict_entity_set_at(gstate.entities,44,wet);
	particle_clear_all(); entities_client_tick(gstate.entities); assert(particle_test_count()==1);
	for(int x=-1;x<=1;x++) for(int z=-1;z<=1;z++)
		world_set_block(&gstate.world,x,64,z,(struct block_data){.type=BLOCK_WATER_STILL},false);
	struct java_random rng=wet->gameplay_rng; vec3 motion; glm_vec3_copy(wet->vel,motion);
	particle_clear_all(); entities_client_tick(gstate.entities);
	printf("water edge fireball count=%zu expected47\n",particle_test_count());
	assert(particle_test_count()==47); /* width1:42 entry +4 trail +1 smoke */
	assert(!memcmp(&rng,&wet->gameplay_rng,sizeof(rng)) && !memcmp(motion,wet->vel,sizeof(vec3)));
	particle_clear_all(); entities_client_tick(gstate.entities); assert(particle_test_count()==5);
	dict_entity_erase(gstate.entities,44); free(wet);
	/* ARROW-BUBBLE: EntityArrow.onUpdate returns in its inGround branch
	 * (EntityArrow.java:144-163) before the four isInWater bubbles
	 * (:253-258); the impact tick itself still reaches the bubbles. The
	 * local client copy learns inGround from the server's MOVE/SPAWN. */
	{
		const struct arrow_visual_state vis={.rotation={30,-10},.previous={30,-10},.valid=true};
		struct client_rpc mv={.type=CRPC_ENTITY_MOVE,
			.payload.entity_move={.entity_id=46,.pos={0,64.25F,0},.arrow_visual=vis}};
		clin_process(&(struct client_rpc){.type=CRPC_SPAWN_ARROW,
			.payload.spawn_arrow={.entity_id=46,.item_id=ITEM_ARROW,.pos={0,64.25F,0},
				.vel={.25F,0,0},.visual=vis}});
		struct entity** ap=dict_entity_get(gstate.entities,46); assert(ap && *ap);
		particle_clear_all(); entities_client_tick(gstate.entities);
		printf("ARROW-BUBBLE flying wet spawn tick bubbles=%zu expected4\n",particle_test_count());
		assert(particle_test_count()==4);
		mv.payload.entity_move.arrow_in_ground=false; clin_process(&mv);
		particle_clear_all(); entities_client_tick(gstate.entities);
		printf("ARROW-BUBBLE flying wet move tick bubbles=%zu expected4\n",particle_test_count());
		assert(particle_test_count()==4);
		particle_clear_all(); entities_client_tick(gstate.entities);
		printf("ARROW-BUBBLE flying wet no-move tick bubbles=%zu expected4\n",particle_test_count());
		assert(particle_test_count()==4);
		mv.payload.entity_move.arrow_in_ground=true; clin_process(&mv);
		particle_clear_all(); entities_client_tick(gstate.entities);
		printf("ARROW-BUBBLE impact tick bubbles=%zu expected4\n",particle_test_count());
		assert(particle_test_count()==4);
		for(int t=0;t<3;t++) {
			particle_clear_all(); entities_client_tick(gstate.entities);
			printf("ARROW-BUBBLE stuck wet tick%d bubbles=%zu expected0\n",t,particle_test_count());
			assert(particle_test_count()==0);
		}
		/* Stuck block removed: the dislodging tick returns before the
		 * bubbles and sends no MOVE (EntityArrow.java:146-155), so the copy
		 * stays inGround; the next air tick's MOVE frees it. */
		particle_clear_all(); entities_client_tick(gstate.entities);
		printf("ARROW-BUBBLE dislodging tick bubbles=%zu expected0\n",particle_test_count());
		assert(particle_test_count()==0);
		mv.payload.entity_move.arrow_in_ground=false; clin_process(&mv);
		particle_clear_all(); entities_client_tick(gstate.entities);
		printf("ARROW-BUBBLE dislodged wet tick bubbles=%zu expected4\n",particle_test_count());
		assert(particle_test_count()==4);
		clin_process(&(struct client_rpc){.type=CRPC_ENTITY_DESTROY,.payload.entity_destroy={.entity_id=46}});
		/* An already-stuck arrow published to the client never bubbles. */
		clin_process(&(struct client_rpc){.type=CRPC_SPAWN_ARROW,
			.payload.spawn_arrow={.entity_id=47,.item_id=ITEM_ARROW,.pos={0,64.25F,0},
				.visual=vis,.in_ground=true}});
		for(int t=0;t<2;t++) {
			particle_clear_all(); entities_client_tick(gstate.entities);
			printf("ARROW-BUBBLE stuck spawn tick%d bubbles=%zu expected0\n",t,particle_test_count());
			assert(particle_test_count()==0);
		}
		clin_process(&(struct client_rpc){.type=CRPC_ENTITY_DESTROY,.payload.entity_destroy={.entity_id=47}});
		particle_clear_all();
	}
	/* Death poof through the actual destroy consumer, and its ordinary
	 * despawn negative. This is separate from direct constructor goldens. */
	for(int dying=0;dying<2;dying++) {
		struct entity* mob=calloc(1,sizeof(*mob)); assert(mob);
		entity_monster(45,mob,false,&gstate.world,MONSTER_ZOMBIE);
		glm_vec3_copy((vec3){0,64,0},mob->pos);
		mob->data.monster.death_time=dying?20:0;
		dict_entity_set_at(gstate.entities,45,mob); particle_clear_all();
		clin_process(&(struct client_rpc){.type=CRPC_ENTITY_DESTROY,.payload.entity_destroy={.entity_id=45}});
		assert(particle_test_count()==(dying?20u:0u));
	}
	/* Entity.onEntityUpdate loop condition is a float comparison, so a
	 * nonintegral 1+width*20 rounds UP in number of loop iterations. */
	float widths[]={.25F,.6F,.61F}; int counts[]={12,26,28};
	for(int w=0;w<3;w++) {
		particle_clear_all();
		particle_generate_beta_water_entry((vec3){0,64.8F,0},64.125F,widths[w],(vec3){1,.4F,-1});
		assert(particle_test_count()==(size_t)counts[w]);
		for(int i=0;i<counts[w];i++) {
			struct particle p; assert(particle_test_get(i,&p));
			assert(fabsf(p.pos[0])<=widths[w] && fabsf(p.pos[2])<=widths[w]);
			close_to(p.pos[1],65);
			assert(p.bubble==(i<counts[w]/2));
			if(p.bubble) { assert(fabsf(p.vel[0]-.2F)<=.020001F); assert(fabsf(p.vel[2]+.2F)<=.020001F); }
		}
	}
	/* EntityBoat threshold is strict; .25 is exact binary, yielding16. */
	particle_clear_all(); particle_generate_beta_boat_wake((vec3){0,64,0},(vec3){.125F,0,0},0);
	assert(particle_test_count()==0);
	particle_generate_beta_boat_wake((vec3){0,64,0},(vec3){.25F,0,0},0);
	assert(particle_test_count()==16);
	for(int i=0;i<16;i++) { struct particle p; assert(particle_test_get(i,&p)); close_to(p.pos[1],63.875F); assert(p.extra_fx==2); }
	/* EntitySlime: size*8 particles in the item atlas; the radius lies in
	 * [size/4,size/2), all on boundingBox.minY. */
	for(int size=1;size<=4;size*=2) {
		particle_clear_all(); particle_generate_beta_slime((vec3){0,64,0},size);
		assert(particle_test_count()==(size_t)(size*8));
		for(int i=0;i<size*8;i++) { struct particle p; assert(particle_test_get(i,&p));
			float r=sqrtf(p.pos[0]*p.pos[0]+p.pos[2]*p.pos[2]);
			assert(r>=size*.25F-.00001F && r<size*.5F+.00001F);
			assert(p.atlas==TEXTURE_ATLAS_ITEMS && p.tex==30 && p.extra_fx==4); close_to(p.pos[1],64); }
	}
	particle_clear_all(); particle_generate_beta_death((vec3){0,64,0},.6F,1.8F);
	assert(particle_test_count()==20);
	for(int i=0;i<20;i++) { struct particle p; assert(particle_test_get(i,&p));
		assert(p.extra_fx==3 && fabsf(p.pos[0])<=.6F && fabsf(p.pos[2])<=.6F && p.pos[1]>=64 && p.pos[1]<65.8F); }
	/* BlockFluid gate and two position draws; expected RNG is evaluated
	 * from the decompile BEFORE dispatch, not harvested from CW output. */
	world_set_block(&gstate.world,0,64,0,(struct block_data){.type=BLOCK_LAVA_STILL},false);
	world_set_block(&gstate.world,0,65,0,(struct block_data){0},false);
	for(int seed=1;seed<400;seed++) {
		particle_clear_all(); gstate.rand_src=(struct random_gen){.seed=seed};
		struct random_gen ref=gstate.rand_src; bool pops=rand_gen_int(&ref,100)==0;
		float x=0,z=0; if(pops) { x=rand_gen_flt(&ref); z=rand_gen_flt(&ref); }
		client_display_block_particles(0,64,0,(struct block_data){.type=BLOCK_LAVA_STILL});
		assert(particle_test_count()==(size_t)pops);
		if(pops) { struct particle p,q; assert(particle_test_get(0,&p));
			assert(p.extra_fx==1 && p.ignore_light && p.vel[1]>=.05F && p.vel[1]<.45F);
			close_to(p.pos[0],x); close_to(p.pos[1],65); close_to(p.pos[2],z);
			particle_update(); assert(particle_test_get(0,&q));
			close_to(q.pos[1],p.pos[1]+p.vel[1]-.03F); close_to(q.vel[1],(p.vel[1]-.03F)*.999F);
		}
	}
	/* Full ring + lava child emissions: no invalidated pointer on growth,
	 * and oldest eviction stays bounded at Beta's per-layer4000. */
	particle_clear_all();
	for(int i=0;i<4000;i++) particle_generate_beta_lava((vec3){0,66,0});
	particle_update(); assert(particle_test_count()==4000);
	for(size_t i=0;i<particle_test_count();i++) { struct particle p; assert(particle_test_get(i,&p)); assert(isfinite(p.pos[0]) && isfinite(p.pos[1]) && isfinite(p.pos[2])); }
	particle_clear_all();
	static struct world other;
	struct particle_system* separate=particle_system_create(&other); assert(separate);
	struct particle_system* previous=particle_system_select(separate);
	particle_set_camera((vec3){0,64,0}); particle_generate_beta_slime((vec3){0,64,0},1);
	assert(particle_system_count(separate)==8 && particle_system_count(previous)==0);
	assert(particle_system_mem2_bytes(separate)==128*sizeof(struct particle));
	particle_system_select(previous); particle_system_destroy(separate);
	printf("B2 constructors/counts/lava gate+arc/full-ring PASS; particle=%zu entity=%zu RPC=%zu system=%zu bytes\n",sizeof(struct particle),sizeof(struct entity),sizeof(struct client_rpc),particle_system_struct_bytes());
}

static void burst_goldens(void) {
	dict_entity_init(gstate.entities); assert(clin_init());
	clin_process(&(struct client_rpc){.type=CRPC_WORLD_RESET,.payload.world_reset={.local_entity=99}});
	particle_set_camera((vec3){0,64,0});
	unsigned fails=0;
	/* BlockFluid.triggerLavaMixEffects:8 largesmoke, x/z in block,
	 * y=blockY+1.2, zero requested velocity. */
	particle_clear_all();
	clin_process(&(struct client_rpc){.type=CRPC_SMOKE_PUFF,
		.payload.smoke_puff={.effect=CLIENT_PARTICLE_LAVA_FIZZ,.pos={.5F,64.5F,.5F},.intensity=2}});
	bool okay=particle_test_count()==8;
	for(size_t i=0;i<particle_test_count();i++) { struct particle p; assert(particle_test_get(i,&p));
		okay &= p.spawner_fx==1 && p.pos[0]>=0 && p.pos[0]<1 && fabsf(p.pos[1]-65.2F)<.00001F && p.pos[2]>=0 && p.pos[2]<1; }
	printf("B3 lava fizz:8 large smoke at blockY+1.2 %s\n",okay?"PASS":"RED"); fails+=!okay;
	/* BlockRedstoneTorch:98-106: five EXACT precomputed World.rand
	 * origins; constructor cannot replace them with a central puff. */
	particle_clear_all();
	struct client_rpc burn={.type=CRPC_SMOKE_PUFF,
		.payload.smoke_puff={.effect=CLIENT_PARTICLE_BURNOUT,.pos={.5F,64.5F,.5F},.intensity=1.25F}};
	for(int i=0;i<5;i++) glm_vec3_copy((vec3){.2F+i*.1F,64.2F+i*.1F,.2F+i*.1F},burn.payload.smoke_puff.points[i]);
	clin_process(&burn); okay=particle_test_count()==5;
	for(size_t i=0;i<particle_test_count();i++) { struct particle p; assert(particle_test_get(i,&p));
		okay &= p.spawner_fx==1 && !memcmp(p.pos,burn.payload.smoke_puff.points[i],sizeof(vec3)); }
	printf("B3 burnout:5 smoke at transmitted Beta origins %s\n",okay?"PASS":"RED"); fails+=!okay;
	/* EntitySnowball:157 / EntityEgg:170: eight EntitySlimeFX(Item.snowball),
	 * Item.java:84 icon(14,0), exact impact origin. */
	particle_clear_all();
	clin_process(&(struct client_rpc){.type=CRPC_SMOKE_PUFF,
		.payload.smoke_puff={.effect=CLIENT_PARTICLE_SNOWBALL,.pos={0,64,0},.intensity=1}});
	okay=particle_test_count()==8;
	for(size_t i=0;i<particle_test_count();i++) { struct particle p; assert(particle_test_get(i,&p));
		okay &= p.extra_fx==4 && p.atlas==TEXTURE_ATLAS_ITEMS && p.tex==14 && p.pos[0]==0 && p.pos[1]==64 && p.pos[2]==0; }
	printf("B3 egg/snowball:8 snowball item fragments %s\n",okay?"PASS":"RED"); fails+=!okay;
	assert(fails==0);
}

static void creeper_golden(void) {
    /* EntityCreeper.onUpdate:45-76 and attackEntity:89-109: fuse/swell,
     * sound and eventual explosion; no spawnParticle on the swell path. */
    dict_entity_init(gstate.entities); particle_set_camera((vec3){0,64,0});
    for(int remote=0;remote<2;remote++) {
        gstate.remote_session=remote;
        struct entity* e=calloc(1,sizeof(*e)); assert(e);
        entity_monster(123,e,false,&gstate.world,MONSTER_CREEPER);
        glm_vec3_copy((vec3){0,64,0},e->pos); glm_vec3_copy(e->pos,e->network_pos);
        dict_entity_set_at(gstate.entities,123,e);
        e->swelling=false; particle_clear_all(); entities_client_tick(gstate.entities);
        assert(particle_test_count()==0);
        e->swelling=true;
        for(int tick=0;tick<30;tick++) {
            particle_clear_all(); entities_client_tick(gstate.entities);
            printf("B4 creeper remote=%d swell tick%d particles=%zu expected0\n",remote,tick,particle_test_count());
            assert(particle_test_count()==0 && e->swelling);
        }
        dict_entity_erase(gstate.entities,123); free(e);
    }
    assert(clin_init());
    clin_process(&(struct client_rpc){.type=CRPC_WORLD_RESET,.payload.world_reset={.local_entity=99}});
    particle_set_camera((vec3){0,64,0}); particle_clear_all();
    clin_process(&(struct client_rpc){.type=CRPC_ENTITY_EXPLODE,.payload.entity_explode={.pos={0,64,0},.power=3}});
    assert(particle_test_count()>0);
    puts("B4 no swell smoke; real detonation RPC still emits particles PASS");
}

static void visual_capture(int batch,const char* path,const char* hash) {
	dict_entity_init(gstate.entities); assert(clin_init());
	clin_process(&(struct client_rpc){.type=CRPC_WORLD_RESET,.payload.world_reset={.local_entity=99}});
	gstate.config_user.root=json_value_init_object();
	json_object_dotset_string(json_value_get_object(gstate.config_user.root),"paths.texturepack","texturepacks/beta-1.7.3");
	assert(gfx_setup()); glfwHideWindow(glfwGetCurrentContext()); assert(tex_init());
	gfx_update_light(1,0,0,world_dimension_light(&gstate.world));
	for(int x=-6;x<=6;x++) for(int z=-2;z<=3;z++) for(int y=62;y<=70;y++)
		world_set_block(&gstate.world,x,y,z,(struct block_data){.sky_light=15},false);
	vec3 eye={0,66,-9},target={0,65,0}; mat4 view,projection;
	glm_lookat(eye,target,(vec3){0,1,0},view);
	glm_perspective(glm_rad(45),(float)gfx_width()/gfx_height(),.1F,100,projection);
	particle_init(); particle_set_camera(eye); gstate.rand_src=(struct random_gen){.seed=12345};
	world_set_block(&gstate.world,-1,63,0,(struct block_data){.type=BLOCK_STONE,.sky_light=15},false);
	for(int tick=0;tick<8;tick++) {
		particle_update();
		if(batch==1) {
			client_display_block_particles(-3,64,0,(struct block_data){.type=BLOCK_FURNACE_LIT,.metadata=3});
			client_display_block_particles(-1,64,0,(struct block_data){.type=BLOCK_FIRE});
			client_display_block_particles(1,64,0,(struct block_data){.type=74});
			client_display_block_particles(3,64,0,(struct block_data){.type=BLOCK_REDSTONE_REPEATER_LIT,.metadata=3});
		} else if(batch==2 && tick==0) {
			particle_generate_beta_lava((vec3){-3,64.5F,0});
			particle_generate_beta_water_entry((vec3){-1,64,0},64,.25F,(vec3){.2F,0,0});
			particle_generate_beta_slime((vec3){1,64,0},2);
			particle_generate_beta_death((vec3){3,64,0},.6F,1.8F);
		} else if(batch==3 && tick==0) {
			struct client_rpc r={.type=CRPC_SMOKE_PUFF,.payload.smoke_puff={
				.effect=CLIENT_PARTICLE_LAVA_FIZZ,.pos={-2.5F,64.5F,.5F},.intensity=2}};
			clin_process(&r); r.payload.smoke_puff.effect=CLIENT_PARTICLE_BURNOUT;
			for(int i=0;i<5;i++) glm_vec3_copy((vec3){-.3F+i*.15F,64.2F+i*.1F,0},r.payload.smoke_puff.points[i]);
			clin_process(&r); r.payload.smoke_puff.effect=CLIENT_PARTICLE_SNOWBALL;
			glm_vec3_copy((vec3){3,64.5F,0},r.payload.smoke_puff.pos); clin_process(&r);
		}
	}
	gfx_mode_world(); gfx_clear_buffers(48,54,65); glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
	gfx_matrix_projection(projection,true); gfx_matrix_modelview(view);
	gfx_fog(false); gfx_cull_func(MODE_NONE); gfx_alpha_test(true); gfx_blending(MODE_BLEND);
	particle_render(view,eye,.5F); gfx_mode_gui();
	char line[180]; snprintf(line,sizeof(line),"VISUALS-2 B%d | PC production-renderer fixture | exe %.16s",batch,hash);
	gutil_text(4,4,line,8,true);
	gutil_text(4,16,"Controlled emissions; NOT a same-position Beta comparison; NOT Wii proof",8,true);
	const char* labels=batch==1?"Repeater dust | Ore dust | Fire large smoke | Furnace smoke/flame":
		batch==2?"Death poof | Slime fragments | Water-entry burst | Lava pop/trail":
		"Egg/snowball fragments (8) | Burnout origins (5) | Lava/water fizz (8)";
	gutil_text(4,gfx_height()-20,labels,8,true);
	gutil_text(4,gfx_height()-10,"Beta 1.7.3 texture pack; uncommitted fix candidate, hardware-unconfirmed",8,true);
	glFinish(); size_t w,h; uint8_t* pixels=malloc(gfx_width()*gfx_height()*4); assert(pixels);
	gfx_copy_framebuffer(pixels,&w,&h);
	assert(!lodepng_encode32_file(path,pixels,(unsigned)w,(unsigned)h)); free(pixels);
	printf("Native renderer B%d captured %zu particles: %s\n",batch,particle_test_count(),path);
}

int main(int argc,char** argv) {
	setvbuf(stdout,NULL,_IONBF,0);
	blocks_init(); world_create(&gstate.world); particle_init();
	if(argc==5 && !strcmp(argv[1],"capture")) {
        visual_capture(atoi(argv[2]),argv[3],argv[4]); return 0;
    }
    int batch=argc>1?atoi(argv[1]):0;
	if(batch==0) cull_golden(); else if(batch==1) { block_sampler_red(); block_goldens(); ore_opacity_golden(); } else if(batch==2) { entity_red(); entity_goldens(); torch_golden(); fish_golden(); item_ring_bound_golden(); } else if(batch==3) burst_goldens(); else if(batch==4) creeper_golden(); else assert(0);
	return 0;
}
