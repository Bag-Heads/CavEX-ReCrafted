/* LIGHTCEIL 2026-11-05 approved re-pin. Independent bf92f3e33 relaxation
 * with only MetadataChunkBlock.func_4107_a's admission added to pop-centre
 * reads. Neighbour reads/pushes, forced seeds, writes and stops stay frozen.
 * Evidence: tests/oracle/lighting/lightceil/r3-admission.json (SHA256
 * b3ddbeccaa1e96c5d4282cd0f94f3079c91f7369485d2b26fecaa567e6eb863c); minecraft_server.jar SHA256
 * ebb4ba06f6288c147865ff2d3a76bf9034f07dc3f2792335fe22dd41d3c8d7b7.
 */
#ifndef LIGHTCEIL_BETA_ADMISSION_H
#define LIGHTCEIL_BETA_ADMISSION_H
#include "g9_frozen_flood.h"
#include "network/server_world.h"
static bool (*lightceil_original_reader)(void*, w_coord_t, w_coord_t,
 w_coord_t, struct block_data*, uint8_t*);
static bool lightceil_beta_reader(void* user, w_coord_t x, w_coord_t y,
 w_coord_t z, struct block_data* block, uint8_t* height) {
 /* The frozen oracle uses height only for the popped centre. Guarding
  * neighbour reads instead would incorrectly alter push order/counts. */
 if(height) {
  const int cx = WCOORD_CHUNK_OFFSET(x), cz = WCOORD_CHUNK_OFFSET(z);
  const int dx = W2C_COORD(x) == 0 ? -1 : W2C_COORD(x) == 15 ? 1 : 0;
  const int dz = W2C_COORD(z) == 0 ? -1 : W2C_COORD(z) == 15 ? 1 : 0;
  if(!server_world_is_chunk_loaded(user, cx, cz)
   || !server_world_is_chunk_loaded(user, cx + dx, cz)
   || !server_world_is_chunk_loaded(user, cx, cz + dz)
   || !server_world_is_chunk_loaded(user, cx + dx, cz + dz)) return false;
 }
 return lightceil_original_reader(user, x, y, z, block, height);
}
static enum lighting_drain_result lightceil_beta_reference(
 struct stack* q, bool nether, size_t ceiling, size_t* pops,
 struct lighting_drain_stats* stats,
 bool (*reader)(void*, w_coord_t, w_coord_t, w_coord_t, struct block_data*, uint8_t*),
 bool (*light)(void*, w_coord_t, w_coord_t, w_coord_t, uint8_t*, uint8_t*),
 void (*writer)(void*, w_coord_t, w_coord_t, w_coord_t, uint8_t), void* user) {
 lightceil_original_reader = reader;
 return g9_frozen_kernel(q, nether, ceiling, pops, stats,
  lightceil_beta_reader, light, writer, user);
}
#endif
