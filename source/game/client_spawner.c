/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
#include "client_spawner.h"
#include "../entity/entity_monster.h"
#include "../entity/entity_primed_tnt.h"
#include "../item/items.h"
#include "../light_brightness.h"
#include "../network/client_world_payload.h"
#include "../particle.h"
#include "../platform/gfx.h"
#include "../platform/texture.h"
#include "game_state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Sorted by the column body's X/Z/Y order. Bulk discovery walks this list
 * once instead of rescanning all earlier tiles for every spawner in a column.
 */
static int position_compare(const struct client_spawner* s, w_coord_t x,
							w_coord_t y, w_coord_t z) {
	if(s->x != x)
		return s->x < x ? -1 : 1;
	if(s->z != z)
		return s->z < z ? -1 : 1;
	return s->y < y ? -1 : s->y != y;
}
static struct client_spawner* insert(struct client_spawner** link, w_coord_t x,
									 w_coord_t y, w_coord_t z) {
	struct client_spawner* s = calloc(1, sizeof(*s));
	if(!s) {
		fprintf(stderr, "[spawner] client tile allocation failed at %d/%d/%d\n",
				x, y, z);
		return NULL;
	}
	s->x = x;
	s->y = y;
	s->z = z;
	s->delay = 20;
	/* TileEntityMobSpawner ctor; local waits for authoritative EntityId. */
	if(gstate.remote_session)
		strcpy(s->mob_id, "Pig");
	s->next = *link;
	*link = s;
	return s;
}
const struct client_spawner* client_spawner_find(const struct world* w,
												 w_coord_t x, w_coord_t y,
												 w_coord_t z) {
	for(struct client_spawner* s = w->spawners; s; s = s->next) {
		int cmp = position_compare(s, x, y, z);
		if(cmp == 0)
			return s;
		if(cmp > 0)
			break;
	}
	return NULL;
}
void client_spawner_block(struct world* w, w_coord_t x, w_coord_t y,
						  w_coord_t z, bool present) {
	struct client_spawner** link = &w->spawners;
	while(*link && position_compare(*link, x, y, z) < 0)
		link = &(*link)->next;
	bool found = *link && position_compare(*link, x, y, z) == 0;
	if(!present) {
		if(found) {
			struct client_spawner* s = *link;
			*link = s->next;
			free(s);
		}
		return;
	}
	if(!found)
		(void)insert(link, x, y, z);
}
void client_spawner_unload(struct world* w, w_coord_t cx, w_coord_t cz) {
	struct client_spawner** link = &w->spawners;
	while(*link) {
		struct client_spawner* s = *link;
		if(WCOORD_CHUNK_OFFSET(s->x) == cx && WCOORD_CHUNK_OFFSET(s->z) == cz) {
			*link = s->next;
			free(s);
		} else
			link = &s->next;
	}
}
void client_spawner_clear(struct world* w) {
	while(w->spawners) {
		struct client_spawner* s = w->spawners;
		w->spawners = s->next;
		free(s);
	}
}
void client_spawner_column(struct world* w, w_coord_t x, w_coord_t z,
						   const uint8_t* ids) {
	/* Retain yaw across same-column refresh; remove only cells no longer
	 * spawners. */
	struct client_spawner** link = &w->spawners;
	while(*link) {
		struct client_spawner* s = *link;
		if(WCOORD_CHUNK_OFFSET(s->x) == WCOORD_CHUNK_OFFSET(x)
		   && WCOORD_CHUNK_OFFSET(s->z) == WCOORD_CHUNK_OFFSET(z)
		   && ids[(W2C_COORD(s->x) * 16 + W2C_COORD(s->z)) * WORLD_HEIGHT
				  + s->y]
			   != BLOCK_MOB_SPAWNER) {
			*link = s->next;
			free(s);
		} else
			link = &s->next;
	}
	link = &w->spawners;
	const uint8_t* p = ids;
	const uint8_t* end = ids + 16 * 16 * WORLD_HEIGHT;
	while(p < end && (p = memchr(p, BLOCK_MOB_SPAWNER, (size_t)(end - p)))) {
		size_t i = (size_t)(p - ids);
		w_coord_t bx = x + (int)(i / (16 * WORLD_HEIGHT)),
				  by = (int)(i % WORLD_HEIGHT),
				  bz = z + (int)(i / WORLD_HEIGHT % 16);
		while(*link && position_compare(*link, bx, by, bz) < 0)
			link = &(*link)->next;
		if(!*link || position_compare(*link, bx, by, bz) != 0)
			(void)insert(link, bx, by, bz);
		p++;
	}
}
void client_spawner_particle_pos(w_coord_t x, w_coord_t y, w_coord_t z,
								 const float r[3], bool burst, vec3 p) {
	/* TileEntityMobSpawner.updateEntity:28-32,70-76. */
	int v[3] = {x, y, z};
	for(int k = 0; k < 3; k++)
		p[k] = burst ? (float)((double)v[k] + .5 + ((double)r[k] - .5) * 2.0) :
					   (float)v[k] + r[k];
}
static void particles(struct client_spawner* s, bool burst) {
	float r[3];
	for(int k = 0; k < 3; k++)
		r[k] = rand_gen_flt(&gstate.rand_src);
	vec3 p;
	client_spawner_particle_pos(s->x, s->y, s->z, r, burst, p);
	particle_generate_spawner(p);
}
void client_spawner_apply(struct world* w, w_coord_t x, w_coord_t y,
						  w_coord_t z, const char* id, int delay, int bursts) {
	/* Malformed NBT Delay=-200 makes Beta's yaw divisor zero and its wrap
	 * loop infinite. Reject this corrupt presentation snapshot explicitly. */
	if(delay == -200) {
		fprintf(stderr, "[spawner] invalid Delay=-200 at %d/%d/%d\n", x, y, z);
		return;
	}
	if(y < 0 || y >= WORLD_HEIGHT
	   || world_get_block(w, x, y, z).type != BLOCK_MOB_SPAWNER)
		return;
	client_spawner_block(w, x, y, z, true);
	struct client_spawner* s
		= (struct client_spawner*)client_spawner_find(w, x, y, z);
	if(!s)
		return;
	strncpy(s->mob_id, id, sizeof(s->mob_id) - 1);
	s->mob_id[sizeof(s->mob_id) - 1] = 0;
	s->delay = delay;
	s->local = true;
	for(int i = 0; i < bursts; i++)
		for(int j = 0; j < 20; j++)
			particles(s, true);
}
static bool active(struct world* w, struct client_spawner* s) {
	for(unsigned v = 0; v < 2; v++) {
		struct clin_world_payload payload;
		if(clin_world_payload_of_view(v, &payload)) {
			if(payload.terrain != w)
				continue;
		} else if(v || w != &gstate.world)
			continue;
		const struct entity* e = gstate.players[v].local_player;
		const struct camera* c = &gstate.players[v].camera;
		double dx = (e ? e->pos[0] : c->x) - ((double)s->x + .5),
			   dy = (e ? e->pos[1] : c->y) - ((double)s->y + .5),
			   dz = (e ? e->pos[2] : c->z) - ((double)s->z + .5);
		if(dx * dx + dy * dy + dz * dz < 256.0)
			return true;
	}
	/* b4968f5 World.getClosestPlayer: all playerEntities, including remote
	 * players; strict < range squared, without a health gate. */
	struct dict_entity_s* entities
		= w == &gstate.world ? gstate.entities : NULL;
	for(unsigned slot = 0; slot < 2; slot++) {
		struct clin_world_payload payload;
		if(clin_world_payload_of_slot(slot, &payload) && payload.terrain == w) {
			entities = payload.entities;
			break;
		}
	}
	if(entities) {
		dict_entity_it_t it;
		for(dict_entity_it(it, entities); !dict_entity_end_p(it);
			dict_entity_next(it)) {
			const struct entity* e = dict_entity_ref(it)->value;
			if(!e || e->type != ENTITY_REMOTE_PLAYER || e->world != w)
				continue;
			double dx = e->pos[0] - ((double)s->x + .5),
				   dy = e->pos[1] - ((double)s->y + .5),
				   dz = e->pos[2] - ((double)s->z + .5);
			if(dx * dx + dy * dy + dz * dz < 256.0)
				return true;
		}
	}
	return false;
}
void client_spawner_tick(struct world* w) {
	for(struct client_spawner* s = w->spawners; s; s = s->next) {
		s->previous_yaw = s->yaw;
		if(!active(w, s))
			continue;
		particles(s, false);
		/* Beta: yaw BEFORE delay decrement; wrap both ends of interpolation. */
		s->yaw += (double)(1000.0F / ((float)s->delay + 200.0F));
		while(s->yaw > 360.0) {
			s->yaw -= 360.0;
			s->previous_yaw -= 360.0;
		}
		if(s->local && s->delay > 0)
			s->delay--;
	}
}
void client_spawner_matrix(const struct client_spawner* s, float partial,
						   mat4 m) {
	/* TileEntityMobSpawnerRenderer.renderTileEntityMobSpawner: exact order, no
	 * bob. */
	glm_translate_make(m, (vec3) {s->x + .5F, s->y, s->z + .5F});
	glm_translate(m, (vec3) {0, .4F, 0});
	glm_rotate_y(m,
				 glm_rad((float)(s->previous_yaw
								 + (s->yaw - s->previous_yaw) * (double)partial)
						 * 10.0F),
				 m);
	glm_rotate_x(m, glm_rad(-30.0F), m);
	glm_translate(m, (vec3) {0, -.4F, 0});
	glm_scale(m, (vec3) {7.0F / 16, 7.0F / 16, 7.0F / 16});
}
/* Beta caches one unticked entity per EntityId, not one per cage. Reuse the
 * existing model/skin renderer without constructing a gameplay entity each
 * draw. */
static struct {
	const char* name;
	int id;
	struct entity* entity;
} models[] = {{"Pig", MONSTER_PIG, NULL},
			  {"Zombie", MONSTER_ZOMBIE, NULL},
			  {"Skeleton", MONSTER_SKELETON, NULL},
			  {"Spider", MONSTER_SPIDER, NULL},
			  {"Creeper", MONSTER_CREEPER, NULL},
			  {"Cow", MONSTER_COW, NULL},
			  {"Sheep", MONSTER_SHEEP, NULL},
			  {"Chicken", MONSTER_CHICKEN, NULL},
			  {"Wolf", MONSTER_WOLF, NULL},
			  {"Squid", MONSTER_SQUID, NULL},
			  {"PigZombie", MONSTER_PIG_ZOMBIE, NULL},
			  {"Ghast", MONSTER_GHAST, NULL},
			  {"Giant", MONSTER_GIANT, NULL},
			  {"Slime", MONSTER_SLIME_SMALL, NULL},
			  {"Arrow", -1, NULL},
			  {"Snowball", -2, NULL},
			  {"PrimedTnt", -3, NULL},
			  {"Minecart", -4, NULL},
			  {"Boat", -5, NULL},
			  {"Monster", -6, NULL}};
size_t client_spawner_model_bytes(void) {
	size_t n = sizeof(models);
	for(size_t i = 0; i < sizeof(models) / sizeof(*models); i++)
		if(models[i].entity)
			n += sizeof(struct entity);
	return n;
}
const struct entity* client_spawner_cached_model(const char* id) {
	for(size_t i = 0; i < sizeof(models) / sizeof(*models); i++)
		if(!strcmp(id, models[i].name))
			return models[i].entity;
	return NULL;
}
/* RenderSnowball's half-block quad and camera rotations are INSIDE the
 * spawner transform (b4968f5 RenderSnowball.doRender, spawner renderer:28).
 * The normal screen-space projectile renderer would discard cage scale/tilt. */
static void render_snowball(struct entity* e, struct camera* c, mat4 mv) {
	struct item_data stack = {.id = ITEM_SNOW_BALL, .count = 1};
	struct item* item = item_get(&stack);
	if(!item)
		return;
	float u = item->render_data.item.texture_x / 16.0F;
	float v = item->render_data.item.texture_y / 16.0F;
	float uv[8] = {
		u + 1.0F / 16, v + 1.0F / 16, u, v + 1.0F / 16, u, v, u + 1.0F / 16, v};
	const float corners[4][2]
		= {{.25F, -.125F}, {-.25F, -.125F}, {-.25F, .375F}, {.25F, .375F}};
	float xyz[12];
	for(int i = 0; i < 4; i++) {
		vec3 point;
		for(int k = 0; k < 3; k++)
			point[k] = e->pos[k] + c->view[k][0] * corners[i][0]
				+ c->view[k][1] * corners[i][1];
		glm_mat4_mulv3(mv, point, 1, &xyz[3 * i]);
	}
	struct block_data block = {0};
	entity_get_block(e, e->pos[0], e->pos[1], e->pos[2], &block);
	uint8_t light
		= light_brightness_current((block.torch_light << 4) | block.sky_light)
		* 255;
	uint8_t rgba[16];
	for(int i = 0; i < 4; i++) {
		rgba[4 * i] = rgba[4 * i + 1] = rgba[4 * i + 2] = light;
		rgba[4 * i + 3] = 255;
	}
	gfx_matrix_modelview(GLM_MAT4_IDENTITY);
	gfx_bind_texture(&texture_items);
	gfx_lighting(false);
	gfx_draw_quads_flt(4, xyz, rgba, uv);
	gfx_lighting(true);
	gfx_bind_texture(&texture_terrain);
}
/* The World-only constructors leave Item.item, Painting.art and
 * FallingSand's Block.blocksList[0] null. b4968f5 RenderItem:24,
 * RenderPainting:21, RenderBlocks.renderBlockFallingSand dereference them.
 * Do not manufacture a Pig/stone/art fallback or crash the host process.
 * This diagnosed malformed-NBT refusal is not claimed as exact parity. */
static bool invalid_model(const char* id) {
	static const char* names[] = {"Item", "Painting", "FallingSand"};
	static bool reported[3];
	for(unsigned i = 0; i < 3; i++) {
		if(strcmp(id, names[i]))
			continue;
		if(!reported[i]) {
			fprintf(stderr,
					"[spawner] EntityId=%s has null render data in Beta's "
					"World-only constructor; refusing malformed model\n",
					id);
			reported[i] = true;
		}
		return true;
	}
	return false;
}
void client_spawner_render(struct world* w, struct camera* c, float partial) {
	bool drawn = false;
	for(struct client_spawner* s = w->spawners; s; s = s->next) {
		double dx = s->x + .5 - c->x, dy = s->y + .5 - c->y,
			   dz = s->z + .5 - c->z;
		/* TileEntity.getDistanceFrom + TileEntityRenderer:64-block draw
		 * distance. */
		if(dx * dx + dy * dy + dz * dz >= 4096.0)
			continue;
		if(invalid_model(s->mob_id))
			continue;
		for(size_t i = 0; i < sizeof(models) / sizeof(*models); i++)
			if(!strcmp(s->mob_id, models[i].name)) {
				struct entity* e = models[i].entity;
				if(!e) {
					e = calloc(1, sizeof(*e));
					if(!e) {
						fprintf(stderr, "[spawner] model allocation failed\n");
						break;
					}
					/* EntitySlime ctor chooses size 1/2/4 once; EntitySheep's
					 * constructor watcher is white (natural spawning recolors
					 * later). */
					int id = models[i].id;
					if(id == MONSTER_SLIME_SMALL)
						id += rand_gen_int(&gstate.rand_src, 3);
					/* b4968f5 EntityList mappings and World-only ctors. */
					if(id >= 0) {
						entity_monster(0, e, false, w, id);
						e->data.monster.fleece_color = 0;
					} else if(id == -1 || id == -2) {
						entity_arrow(0, e, false, w, 0,
									 id == -1 ? ITEM_ARROW : ITEM_SNOW_BALL, 0,
									 false);
						if(id == -1)
							e->data.arrow.visual.valid = true;
					} else if(id == -3)
						entity_primed_tnt(0, e, false, w, 0);
					else if(id == -4)
						entity_minecart(0, e, false, w);
					else if(id == -5)
						entity_boat(0, e, false, w);
					else
						entity_remote_player(0, e, w, "");
					models[i].entity = e;
				}
				entity_bind_world(e, w);
				glm_vec3_copy((vec3) {s->x, s->y, s->z}, e->pos);
				glm_vec3_copy(e->pos, e->pos_old);
				if(e->type == ENTITY_MONSTER) {
					e->data.monster.limb_swing = 0;
					e->data.monster.frame = 0;
				}
				mat4 model, mv;
				client_spawner_matrix(s, partial, model);
				glm_translate(model,
							  (vec3) {-e->pos[0], -e->pos[1], -e->pos[2]});
				glm_mat4_mul(c->view, model, mv);
				if(models[i].id == -2)
					render_snowball(e, c, mv);
				else
					e->render(e, mv, partial);
				drawn = true;
				break;
			}
	}
	if(drawn)
		gfx_matrix_modelview(c->view);
}
