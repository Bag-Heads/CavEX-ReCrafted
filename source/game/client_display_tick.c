/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	CavEX is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with CavEX.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "client_display_tick.h"
#include "client_spawner.h"

#include "../block/blocks.h"
#include "../block/block_leaves.h"
#include "../particle.h"
#include "../platform/audio.h" /* S2: client-local ambience sounds */
#include "../platform/audio_music.h" /* S3: the background-music timer */
#include "../profile.h"
#include "../platform/texture.h"
#include "../network/client_world_payload.h"
#include "../util.h"
#include "game_state.h"

void torch_display_pos(uint8_t meta, w_coord_t x, w_coord_t y, w_coord_t z,
					   vec3 out) {
	// Beta randomDisplayTick constants: 0.27 along the facing axis, +0.22 up.
	float fx = 0.0F, fz = 0.0F, fy = 0.0F;
	switch(meta) {
		case 1: fx = 0.27F; fy = 0.22F; break;
		case 2: fx = -0.27F; fy = 0.22F; break;
		case 3: fz = 0.27F; fy = 0.22F; break;
		case 4: fz = -0.27F; fy = 0.22F; break;
		default: break; // 5 (or anything else): standing torch, no shift
	}
	out[0] = (float)x + 0.5F + fx;
	out[1] = (float)y + 0.7F + fy;
	out[2] = (float)z + 0.5F + fz;
}

// Samples per client tick. Beta uses 1000 over the +-15 cube; the Wii's
// single core pays a world_get_block per sample (a cache-hostile random
// walk), so the low-profile build tunes the COUNT down -- a documented
// playability carve-out: fewer flame spawns per second, never a sim change
// (display ticks are cosmetic by definition). S2: the randomDisplayTick
// SOUND half (fire.fire / liquid.water / portal.portal below) rides the
// SAME sample loop, so the Wii-low profile scales ambience density by the
// same 1/4 -- the documented T2 companion to the particle cut (sparser
// crackle/burble, identical per-sample odds; docs/deviations.md).
#ifdef FCAVEX_PROFILE_WII_LOW
#define DISPLAY_TICK_SAMPLES 250
#else
#define DISPLAY_TICK_SAMPLES 1000
#endif

// ===== S2 CAVE MOOD (Beta World.tick's ambiance half, client-side) =========
// Beta: a world-global soundCounter decrements each tick; at 0, EVERY active
// chunk per tick rolls one uniform cell (16x128x16 via the chunk LCG) and the
// sound fires when the cell is AIR, raw skylight == 0, effective light <=
// rand(8), and the closest player is within 8 blocks but distSq > 4 of it;
// then soundCounter = rand(12000)+6000 (5-15 min). Beta SMP never delivered
// this to clients (no packet) -- the client-side port is exactly how SP
// players actually heard it. RATE-EXACT port: only the 3x3 chunks around the
// player can ever pass the 8-block gate, so sampling exactly those 9 per tick
// (uniform cell each, distance-gated) reproduces Beta's fire probability;
// the per-chunk LCG is replaced by the sanctioned client RNG (the LCG is not
// gameplay-visible -- scout/spec agreement). [740c583: World.tick:1901-1917]
static int s_cave_sound_counter = -1; // -1 = not yet seeded

static void cave_mood_tick(w_coord_t px, w_coord_t pz, const struct camera* camera) {
	if(s_cave_sound_counter < 0)
		s_cave_sound_counter
			= rand_gen_int(&gstate.rand_src, 12000) + 6000;
	if(s_cave_sound_counter > 0) {
		s_cave_sound_counter--;
		return;
	}
	w_coord_t pcx = WCOORD_CHUNK_OFFSET(px), pcz = WCOORD_CHUNK_OFFSET(pz);
	for(int c = 0; c < 9 && s_cave_sound_counter == 0; c++) {
		w_coord_t cx = pcx + (c % 3) - 1, cz = pcz + (c / 3) - 1;
		w_coord_t x = cx * 16 + rand_gen_int(&gstate.rand_src, 16);
		w_coord_t y = rand_gen_int(&gstate.rand_src, 128);
		w_coord_t z = cz * 16 + rand_gen_int(&gstate.rand_src, 16);
		float dx = (float)x + 0.5F - (float)camera->x;
		float dy = (float)y + 0.5F - (float)camera->y;
		float dz = (float)z + 0.5F - (float)camera->z;
		float d2 = dx * dx + dy * dy + dz * dz;
		if(d2 > 64.0F || d2 <= 4.0F)
			continue; // Beta: within 8 blocks of the player but > 2 away
		struct block_data blk = world_get_block(world_view_current(), x, y, z);
		if(blk.type != BLOCK_AIR || blk.sky_light != 0)
			continue;
		/* getFullBlockLightValue <= rand(8): skylight is 0 here, so the
		   effective (subtracted) value collapses to the torch light. */
		if((int)blk.torch_light > rand_gen_int(&gstate.rand_src, 8))
			continue;
		audio_play3d(SOUND_AMBIENT_CAVE,
					 (vec3) {(float)x + 0.5F, (float)y + 0.5F,
							 (float)z + 0.5F},
					 0.7F, 0.8F + rand_gen_flt(&gstate.rand_src) * 0.2F);
		s_cave_sound_counter
			= rand_gen_int(&gstate.rand_src, 12000) + 6000;
	}
}

// C2 P2 HARDWARE-EVIDENCE LEVER (Astra ruling 3 D4). Config
// "debug.cave_sound_every_s" (absent/0 = off, the default; NEVER set in a
// release or play config). When > 0 it plays ambient.cave.cave every N seconds
// 3 blocks from the camera, walking the variants IN ORDER (so a run of
// 13*N seconds provably exercises all 13) and alternating the slowest Beta
// pitch 0.8 with 1.0. It draws NO random number and does not touch the real
// mood counter above, so the faithful trigger keeps its own cadence and RNG
// stream; the lever only adds plays. Read once per world load.
static int s_cave_lever_period = -1; // ticks; -1 = config not read yet
static int s_cave_lever_left;
static int s_cave_lever_n;

static void cave_debug_lever_tick(void) {
	if(s_cave_lever_period < 0) {
		int every_s = config_read_int(&gstate.config_user,
									  "debug.cave_sound_every_s", 0);
		s_cave_lever_period = every_s > 0 ? every_s * 20 : 0;
		s_cave_lever_left = s_cave_lever_period;
	}
	if(s_cave_lever_period == 0 || --s_cave_lever_left > 0)
		return;
	s_cave_lever_left = s_cave_lever_period;
	audio_debug_play_variant(SOUND_AMBIENT_CAVE, s_cave_lever_n,
							 (vec3) {gstate.players[0].camera.x + 3.0F,
									 gstate.players[0].camera.y,
									 gstate.players[0].camera.z},
							 0.7F, (s_cave_lever_n & 1) ? 1.0F : 0.8F);
	s_cave_lever_n++;
}

/* [Beta 1.7.3 BlockPortal.randomDisplayTick:154-181]. Position draws are
 * float additions before promotion to double; normal speed is also float. */
void portal_display_pos(w_coord_t x, w_coord_t y, w_coord_t z, bool along_x,
	const float draws[7], int sign, vec3 pos, vec3 vel) {
	pos[0] = (float)x + draws[0];
	pos[1] = (float)y + draws[1];
	pos[2] = (float)z + draws[2];
	for(int axis = 0; axis < 3; axis++)
		vel[axis] = (draws[axis + 3] - 0.5F) * 0.5F;
	int normal = along_x ? 2 : 0;
	pos[normal] = (float)(normal == 0 ? x : z) + 0.5F + 0.25F * sign;
	vel[normal] = draws[6] * 2.0F * sign;
}

static void portal_display_particles(w_coord_t x, w_coord_t y, w_coord_t z) {
	struct world* w = world_view_current();
	bool along_x = world_get_block(w, x - 1, y, z).type == BLOCK_PORTAL
		|| world_get_block(w, x + 1, y, z).type == BLOCK_PORTAL;
	for(int i = 0; i < 4; i++) {
		float draws[7];
		/* Keep the sign draw between position and velocity, as in Beta. */
		for(int k = 0; k < 3; k++) draws[k] = rand_gen_flt(&gstate.rand_src);
		int sign = rand_gen_int(&gstate.rand_src, 2) * 2 - 1;
		for(int k = 3; k < 7; k++) draws[k] = rand_gen_flt(&gstate.rand_src);
		vec3 pos, vel;
		portal_display_pos(x, y, z, along_x, draws, sign, pos, vel);
		particle_generate_portal(pos, vel);
	}
}

/* Beta 1.7.3 BlockFire.initializeBlock:14-23 / canBlockCatchFire.
 * The visual predicate uses the same nine positive encouragement entries. */
static bool display_catches_fire(uint8_t id) {
	switch(id) {
		case BLOCK_PLANKS: case BLOCK_FENCE: case BLOCK_WOODEN_STAIRS:
		case BLOCK_LOG: case BLOCK_LEAVES: case BLOCK_BOOKSHELF:
		case BLOCK_TNT: case BLOCK_TALL_GRASS: case BLOCK_WOOL: return true;
		default: return false;
	}
}

/* V2-FIX item 3. Beta World.isBlockOpaqueCube:1631-1634 = Block.isOpaqueCube
 * (Block.java:271-273 default true), the predicate BlockRedstoneOre:74-94
 * tests. The ids 1-96 are transcribed from the decompile's overrides, not
 * from can_see_through (a render/light flag; the ids where the two differ are
 * printed by test_visuals2 B1 under the can_see_through revert). Every false override:
 * BlockFlower family (6,31,32,37-40,59), BlockFluid (8-11), BlockBreakable
 * (20 glass, 79 ice, 90 portal), BlockBed, BlockRail (27,28,66), pistons
 * (29,33,34,36), BlockWeb, BlockStep single slab (44; double 43 true),
 * BlockTorch (50,75,76), BlockFire, BlockMobSpawner, BlockStairs (53,67),
 * BlockRedstoneWire, BlockFarmland, BlockSign (63,68), BlockDoor (64,71),
 * BlockLadder, BlockLever, BlockPressurePlate (70,72), BlockButton,
 * BlockSnow layer (78), BlockCactus, BlockReed, BlockFence, BlockCake,
 * BlockRedstoneRepeater (93,94), BlockTrapDoor. Leaves (18) are
 * !graphicsLevel (BlockLeaves:173-175, set from fancyGraphics by
 * RenderGlobal:188): block_leaves_fancy() is that setting here. Ids above
 * 96 are CaveWii-only and keep the project's can_see_through mapping. */
static bool display_opaque_cube(uint8_t id) {
	if(id == BLOCK_LEAVES)
		return !block_leaves_fancy();
	if(id > 96)
		return blocks[id] && !blocks[id]->can_see_through;
	switch(id) {
		case 1: case 2: case 3: case 4: case 5: case 7: case 12: case 13:
		case 14: case 15: case 16: case 17: case 19: case 21: case 22:
		case 23: case 24: case 25: case 35: case 41: case 42: case 43:
		case 45: case 46: case 47: case 48: case 49: case 54: case 56:
		case 57: case 58: case 61: case 62: case 73: case 74: case 80:
		case 82: case 84: case 86: case 87: case 88: case 89: case 91:
		case 95:
			return true;
		default:
			return false;
	}
}

/* Called by the real random-display sampler; also usable by controlled
 * capture fixtures without changing sampling density or the simulation. */
void client_display_block_particles(w_coord_t x, w_coord_t y, w_coord_t z,
	struct block_data blk) {
	struct world* w = world_view_current();
	vec3 pos;
	if(blk.type==BLOCK_LAVA_FLOW || blk.type==BLOCK_LAVA_STILL) {
		/* BlockFluid.randomDisplayTick:201-206: air above, nextInt100=0,
		 * block maxY=1 even for flowing lava. No ambient lava sound. */
		if(world_get_block(w,x,y+1,z).type==BLOCK_AIR
			&& rand_gen_int(&gstate.rand_src,100)==0) {
			pos[0]=(float)x+rand_gen_flt(&gstate.rand_src);
			pos[1]=(float)y+1.0F;
			pos[2]=(float)z+rand_gen_flt(&gstate.rand_src);
			particle_generate_beta_lava(pos);
		}
		return;
	}
	if(blk.type == BLOCK_FURNACE_LIT) {
		/* BlockFurnace.randomDisplayTick:63-83: two shared float draws,
		 * smoke then flame at exactly the same front-face point. */
		float ry = rand_gen_flt(&gstate.rand_src);
		float lateral = rand_gen_flt(&gstate.rand_src) * .6F - .3F;
		pos[0] = (float)x + .5F;
		pos[1] = (float)y + ry * 6.0F / 16.0F;
		pos[2] = (float)z + .5F;
		switch(blk.metadata) {
			case 4: pos[0] -= .52F; pos[2] += lateral; break;
			case 5: pos[0] += .52F; pos[2] += lateral; break;
			case 2: pos[0] += lateral; pos[2] -= .52F; break;
			case 3: pos[0] += lateral; pos[2] += .52F; break;
			default: return;
		}
		particle_generate_spawner(pos);
	} else if(blk.type == BLOCK_REDSTONE_REPEATER_LIT) {
		/* BlockRedstoneRepeater.randomDisplayTick:144-183; table at :6.
		 * The Java jitter addition is double after the center's float add. */
		double at[3];
		for(int k = 0; k < 3; k++) {
			float center = (float)(k == 0 ? x : k == 1 ? y : z)
				+ (k == 1 ? .4F : .5F);
			at[k] = (double)center
				+ (double)(rand_gen_flt(&gstate.rand_src) - .5F) * .2;
		}
		static const float delay[] = {-.0625F,.0625F,.1875F,.3125F};
		float offset = rand_gen_int(&gstate.rand_src, 2) == 0
			? -.3125F : delay[(blk.metadata & 12) >> 2];
		switch(blk.metadata & 3) {
			case 0: at[2] += offset; break;
			case 1: at[0] -= offset; break;
			case 2: at[2] -= offset; break;
			case 3: at[0] += offset; break;
		}
		for(int k=0;k<3;k++) pos[k]=(float)at[k];
		particle_generate_beta_dust(pos);
	} else if(blk.type == 74 /* Beta Block.oreRedstoneGlowing */) {
		/* BlockRedstoneOre.func_319_i:65-101. Keep Beta's "offset Y < 0"
		 * test (rather than <blockY), including its hidden-bottom quirk. */
		static const int d[6][3] = {
			{0,1,0},{0,-1,0},{0,0,1},{0,0,-1},{1,0,0},{-1,0,0}};
		for(int face = 0; face < 6; face++) {
			for(int k = 0; k < 3; k++)
				pos[k] = (float)(k == 0 ? x : k == 1 ? y : z)
					+ rand_gen_flt(&gstate.rand_src);
			uint8_t id = world_get_block(w,x+d[face][0],y+d[face][1],z+d[face][2]).type;
			if(!display_opaque_cube(id)) {
				int axis = d[face][0] ? 0 : d[face][1] ? 1 : 2;
				int sign = d[face][axis];
				pos[axis] = (float)(axis == 0 ? x : axis == 1 ? y : z)
					+ (sign > 0 ? 1.0625F : -.0625F);
			}
			if(pos[0]<x || pos[0]>x+1 || pos[1]<0 || pos[1]>y+1
			   || pos[2]<z || pos[2]>z+1)
				particle_generate_beta_dust(pos);
		}
	} else if(blk.type == BLOCK_FIRE) {
		/* BlockFire.randomDisplayTick:195-250: three above a supported
		 * flame, otherwise two per flammable side (never below). */
		uint8_t below = world_get_block(w,x,y-1,z).type;
		bool supported = block_is_normal_cube(below) || display_catches_fire(below);
		static const int d[5][3] = {{-1,0,0},{1,0,0},{0,0,-1},{0,0,1},{0,1,0}};
		for(int face = 0; face < (supported ? 1 : 5); face++) {
			if(!supported && !display_catches_fire(world_get_block(w,
				x+d[face][0],y+d[face][1],z+d[face][2]).type))
				continue;
			for(int i = 0; i < (supported ? 3 : 2); i++) {
				for(int k = 0; k < 3; k++) {
					float r = rand_gen_flt(&gstate.rand_src);
					float origin = (float)(k == 0 ? x : k == 1 ? y : z);
					if(supported)
						pos[k] = k == 1 ? origin + r * .5F + .5F : origin + r;
					else if(d[face][k])
						pos[k] = d[face][k] < 0 ? origin + r * .1F
							: origin + 1.0F - r * .1F;
					else
						pos[k] = origin + r;
				}
				particle_generate_beta_smoke(pos, (vec3){0}, 2.5F);
			}
		}
	}
}

/* SPLIT-SOUND: how many panes main.c shows this frame (1 = full screen,
   online: the original single-origin sampler, byte-identical). */
static unsigned s_display_views = 1;

void client_display_tick_set_views(unsigned views) {
	s_display_views = views >= 2 ? 2u : 1u;
}

/* Beta's offset is nextInt(16) - nextInt(16) per axis: [-15, 15]. */
static bool display_in_cube(const w_coord_t c[3], w_coord_t x, w_coord_t y,
							w_coord_t z) {
	return x >= c[0] - 15 && x <= c[0] + 15 && y >= c[1] - 15
		&& y <= c[1] + 15 && z >= c[2] - 15 && z <= c[2] + 15;
}

static void display_sample_around(w_coord_t px, w_coord_t py, w_coord_t pz,
								  const w_coord_t* skip);

void client_display_tick(void) {
	/* Shared texture FX advance once, not once per split-world payload.
	 * The primary can be slot 1 after a dimension handoff. main.c calls this
	 * loop at 20 Hz only while unpaused, including catch-up ticks. */
	struct clin_world_payload primary;
	if(clin_world_payload_of_slot(clin_world_payload_primary_slot(), &primary)
	   && world_view_current() == primary.terrain) {
		portal_fx_anim_tick();
		dynamic_fx_anim_tick();
	}
	if(!gstate.world_loaded) {
		s_cave_lever_period = -1; // re-read the lever at the next world load
		// S2 review fix: Beta rolls the ambience countdown per World
		// CONSTRUCTION, so leaving a world (menu, dimension transit -- both
		// flap world_loaded) must re-seed it. Without this a quit-to-menu
		// mid-cooldown carried up to 15 minutes of silence into the next
		// world. [740c583: World.<init> ambientTickCountdown]
		s_cave_sound_counter = -1;
		// C2 P2 (opt-in deferred cave ambience): a cave sound still LOADING
		// when the world goes away must not start in the menu or in the next
		// world. One static bool when the opt-in is off.
		audio_cancel_deferred();
		return;
	}

	/* The per-payload tick must sample around a view in THIS world. In
	 * split dimensions, the host can be hundreds of blocks from the guest. */
	const struct camera* camera = &gstate.players[0].camera;
	unsigned first_view = 0;
	for(unsigned view = 0; view < 2; view++) {
		struct clin_world_payload payload;
		if(clin_world_payload_of_view(view, &payload)
		   && payload.terrain == world_view_current()) {
			camera = &gstate.players[view].camera;
			first_view = view;
			break;
		}
	}
	client_spawner_tick(world_view_current());
	w_coord_t px = (w_coord_t)camera->x;
	w_coord_t py = (w_coord_t)camera->y;
	w_coord_t pz = (w_coord_t)camera->z;

	// S2: the Beta cave-mood counter, ticked at the same 20Hz cadence as
	// World.tick ran it (this function is the !paused client tick).
	cave_mood_tick(px, pz, camera);
	cave_debug_lever_tick(); // off unless "debug.cave_sound_every_s" > 0
	// S3: SoundManager.playRandomMusicIfReady's delay/pick timer, ticked at
	// the SAME cadence and gate as Beta's own call site
	// [PlayerControllerSP.updateController, called from Minecraft.runTick's
	// `!isGamePaused && theWorld != null` -- exactly this function's own
	// gate, world_loaded above + the caller's !paused]. Unlike the cave-mood
	// counter (a World field, reseeded on world load/unload above),
	// audio_music.c's ticksBeforeMusic is a SoundManager field and is
	// deliberately NOT reseeded here -- see audio_music.h.
	audio_music_tick();

	display_sample_around(px, py, pz, NULL);
	/* SPLIT-SOUND: Beta runs randomDisplayTick around EACH player (every
	   SMP client samples its own surroundings). A second pane in THIS world
	   samples around its own camera too, skipping every cell inside the
	   first pane's +-15 cube so no source is sampled (emitted) twice in one
	   tick. One pane: never reached. */
	if(s_display_views >= 2 && first_view == 0) {
		/* Flag OFF: both panes show the one gstate world by definition. */
		struct clin_world_payload payload;
		if(!clin_world_payloads_enabled()
		   || (clin_world_payload_of_view(1, &payload)
			   && payload.terrain == world_view_current())) {
			const struct camera* c1 = &gstate.players[1].camera;
			w_coord_t skip[3] = {px, py, pz};
			display_sample_around((w_coord_t)c1->x, (w_coord_t)c1->y,
								  (w_coord_t)c1->z, skip);
		}
	}
}

static void display_sample_around(w_coord_t px, w_coord_t py, w_coord_t pz,
								  const w_coord_t* skip) {
	for(int k = 0; k < DISPLAY_TICK_SAMPLES; k++) {
		// Beta's offset distribution is nextInt(16) - nextInt(16) per axis:
		// triangular over [-15, 15], denser near the player. Two float draws
		// reproduce the shape (client RNG, client thread -- the legitimate
		// home of gstate.rand_src).
		w_coord_t x = px + (w_coord_t)(rand_gen_flt(&gstate.rand_src) * 16.0F)
			- (w_coord_t)(rand_gen_flt(&gstate.rand_src) * 16.0F);
		w_coord_t y = py + (w_coord_t)(rand_gen_flt(&gstate.rand_src) * 16.0F)
			- (w_coord_t)(rand_gen_flt(&gstate.rand_src) * 16.0F);
		w_coord_t z = pz + (w_coord_t)(rand_gen_flt(&gstate.rand_src) * 16.0F)
			- (w_coord_t)(rand_gen_flt(&gstate.rand_src) * 16.0F);
		if(skip && display_in_cube(skip, x, y, z))
			continue; /* SPLIT-SOUND: the first pane sampled this cell */

		struct block_data blk = world_get_block(world_view_current(), x, y, z);
		if(blk.type != BLOCK_FIRE)
			client_display_block_particles(x,y,z,blk);

		// POWERED redstone wire dust (GX-wedge audit fix 2026-06-11: this used
		// to be spawned from the SERVER world tick in block_redstone_wire.c --
		// an unlocked cross-thread write into the render thread's particle
		// array, the exact race class the torch fix removed. Beta emits wire
		// dust from randomDisplayTick, i.e. exactly THIS client-side sampler.)
		if(blk.type == BLOCK_REDSTONE_WIRE) {
			if(blk.metadata & 0x0F)
				particle_generate_redstone_wire(
					(vec3) {(float)x + 0.5f, (float)y, (float)z + 0.5f},
					blk.metadata & 0x0F);
			continue;
		}

		// ===== S2: the randomDisplayTick SOUND half (client-local, zero
		// CRPC -- exactly where Beta plays these; the wire-dust precedent
		// above). Per-sample odds are Beta's own; the vol>1 fire crackle
		// extends RANGE not loudness (audio_mix clamps gain at 1). =====
		// FIRE crackle: rand(24)==0 -> "fire.fire" 1.0F+r() (range 16-32),
		// pitch r()*0.7F+0.3F, at the cell center.
		// [740c583: BlockFire.randomDisplayTick:201-204]
		if(blk.type == BLOCK_FIRE) {
			if(rand_gen_int(&gstate.rand_src, 24) == 0)
				audio_play3d(SOUND_FIRE_FIRE,
							 (vec3) {(float)x + 0.5F, (float)y + 0.5F,
									 (float)z + 0.5F},
							 1.0F + rand_gen_flt(&gstate.rand_src),
							 rand_gen_flt(&gstate.rand_src) * 0.7F + 0.3F);
			client_display_block_particles(x,y,z,blk);
			continue;
		}
		// WATER burble: material==water && rand(64)==0 && metadata 1..7 --
		// FLOWING cells only, never source (0) or falling (>=8); still-water
		// lakes are all meta 0, which is why people misremember Beta water
		// as silent. "liquid.water" r()*0.25F+0.75F, r()+0.5F.
		// [740c583: BlockFluid.randomDisplayTick:210-225]
		if(blk.type == BLOCK_WATER_FLOW || blk.type == BLOCK_WATER_STILL) {
			int meta = blk.metadata & 0x0F;
			if(rand_gen_int(&gstate.rand_src, 64) == 0 && meta > 0
			   && meta < 8)
				audio_play3d(SOUND_LIQUID_WATER,
							 (vec3) {(float)x + 0.5F, (float)y + 0.5F,
									 (float)z + 0.5F},
							 rand_gen_flt(&gstate.rand_src) * 0.25F + 0.75F,
							 rand_gen_flt(&gstate.rand_src) + 0.5F);
			continue;
		}
		// NB: lava has NO ambient sound in b1.7.3 (BlockFluid's water gate
		// above is material==water; lava spawns only the visual "lava"
		// particle) -- do not "fix" the silence (docs/deviations.md).
		// PORTAL ambient: rand(100)==0 -> "portal.portal" 1.0F,
		// r()*0.4F+0.8F, positional at the block.
		// [740c583: BlockPortal.randomDisplayTick:157-161]
		if(blk.type == BLOCK_PORTAL) {
			if(rand_gen_int(&gstate.rand_src, 100) == 0)
				audio_play3d(SOUND_PORTAL_PORTAL,
							 (vec3) {(float)x + 0.5F, (float)y + 0.5F,
									 (float)z + 0.5F},
							 1.0F,
							 rand_gen_flt(&gstate.rand_src) * 0.4F + 0.8F);
			portal_display_particles(x, y, z);
			continue;
		}

		if(blk.type != BLOCK_TORCH && blk.type != BLOCK_REDSTONE_TORCH
		   && blk.type != BLOCK_REDSTONE_TORCH_LIT)
			continue;

		vec3 pos;
		torch_display_pos(blk.metadata, x, y, z, pos);

		if(blk.type == BLOCK_TORCH)
			particle_generate_torch(pos);
		else
			particle_generate_redstone_torch(pos);
	}
}
