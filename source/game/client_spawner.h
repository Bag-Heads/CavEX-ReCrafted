/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
#ifndef CLIENT_SPAWNER_H
#define CLIENT_SPAWNER_H
#include "../world.h"
struct camera;
/* Client-owned presentation only: no server TE pointers cross the queue. */
struct client_spawner {
	struct client_spawner* next;
	w_coord_t x, y, z;
	char mob_id[24];
	int delay;
	double yaw, previous_yaw;
	bool local;
};
void client_spawner_block(struct world* w, w_coord_t x, w_coord_t y,
						  w_coord_t z, bool present);
void client_spawner_column(struct world* w, w_coord_t x, w_coord_t z,
						   const uint8_t* ids);
void client_spawner_unload(struct world* w, w_coord_t cx, w_coord_t cz);
void client_spawner_clear(struct world* w);
void client_spawner_apply(struct world* w, w_coord_t x, w_coord_t y,
						  w_coord_t z, const char* id, int delay, int bursts);
void client_spawner_tick(struct world* w);
void client_spawner_render(struct world* w, struct camera* camera,
						   float partial);
void client_spawner_matrix(const struct client_spawner* s, float partial,
						   mat4 out);
void client_spawner_particle_pos(w_coord_t x, w_coord_t y, w_coord_t z,
								 const float draws[3], bool burst, vec3 pos);
const struct client_spawner* client_spawner_find(const struct world* w,
												 w_coord_t x, w_coord_t y,
												 w_coord_t z);
size_t client_spawner_model_bytes(void);
/* Read-only cache evidence; NULL until that type has actually been drawn. */
struct entity;
const struct entity* client_spawner_cached_model(const char* id);
#endif
