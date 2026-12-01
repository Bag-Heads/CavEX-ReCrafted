/* HEAD-PITCH-INVERTED (3): the outgoing online pitch sign, as wire bytes.
 *
 * Beta 1.7.3 sends the player's own rotationPitch as a float, positive DOWN:
 *   EntityClientPlayerMP.java:72  new Packet13PlayerLookMove(posX, minY, posY,
 *                                 posZ, rotationYaw, rotationPitch, onGround)
 *   EntityClientPlayerMP.java:78  new Packet12PlayerLook(rotationYaw,
 *                                 rotationPitch, onGround)
 *   EntityLiving.java:821-823     getLook y = sin(-rotationPitch): + is down.
 * So a player looking 30 degrees UP must put -30.0f on the wire.
 *
 * Rig: test_f1_r4's real producer -> real remote dispatch -> encoded outbound
 * frame queue (its remote_run), with the host camera looking 30 degrees up
 * (CaveWii camera ry is the polar angle from +Y, camera.c:237, so ry = 60).
 * This pins TODAY's value (it must pass before and after the render fix);
 * it protects the online sign, it does not prove a vanilla server agrees.
 *
 * Packet13 body (mp_codec.c mp_encode_player_look_move, protocol 14):
 * id, x/y/stance/z f64 (1..32), yaw f32 (33..36), pitch f32 (37..40),
 * onGround u8 (41) -- 42 bytes, big-endian. */
/* Same fixture prologue and helpers as tests/test_f1_r4.c (restated, not
 * included: that file #undefs main around its own fixture include). */
#define main explosion_fixture_main
#include "test_explosion_beta_golden.c"
#undef main
#define CAVEWII_F1_DISPATCH_ONLY
#include "../source/main.c"
#undef CAVEWII_F1_DISPATCH_ONLY

#include "network/server_remote_internal.h"
#include "particle.h"

static struct entity* client_body(unsigned owner) {
	struct entity* e = calloc(1, sizeof *e);
	assert(e);
	entity_local_player(420 + owner, e, &gstate.world);
	e->health = MAX_PLAYER_HEALTH;
	e->pos[0] = 8.5F + owner * 2;
	e->pos[1] = 43.0F;
	e->pos[2] = 8.5F + owner * 2;
	e->vel[0] = 0.125F;
	e->vel[1] = 0.2F;
	gstate.players[owner].local_player = e;
	gstate.players[owner].camera = (struct camera){0};
	gstate.players[owner].sleeping = false;
	gstate.players[owner].player_sync.state_known = true;
	dict_entity_set_at(gstate.entities, e->id, e);
	return e;
}

static void column_install(void) {
	struct chunk_rpc_slot* c = clin_chunk_slot_acquire();
	assert(c);
	memset(c, 0, sizeof *c);
	for(unsigned x = 0; x < CHUNK_SIZE; x++)
		for(unsigned z = 0; z < CHUNK_SIZE; z++)
			for(unsigned y = 0; y <= 40; y++)
				c->ids[(x * CHUNK_SIZE + z) * WORLD_HEIGHT + y] = BLOCK_STONE;
	assert(world_build_full_section(&gstate.world, 0, 0, c->ids, c->metadata,
		c->lighting_sky, c->lighting_torch, c->heightmap, c->grass_i, c->grass_j));
	clin_chunk_slot_release(c);
}

static void host_dispatch(void) {
	const unsigned slots[] = {0};
	main_client_host_tick_dispatch(slots, 1, true, false, -1);
}

static float be_f32(const uint8_t* p) {
	uint32_t u = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
		| ((uint32_t)p[2] << 8) | (uint32_t)p[3];
	float f;
	memcpy(&f, &u, sizeof f);
	return f;
}

static int wire_run(void) {
	struct server_remote_impl* impl = calloc(1, sizeof *impl);
	assert(impl && thread_mutex_init(&impl->lock)
		&& thread_mutex_init(&impl->frame_lock)
		&& thread_cond_init(&impl->write_signal));
	struct server_remote remote = {.impl = impl};
	impl->state = REMOTE_PLAY;
	impl->generation = 1;
	impl->remote_load_complete_sent = true;
	impl->have_last_sent_sneaking = true;
	gstate.remote_session = true;
	gstate.world_loaded = true;
	gstate.world_switch_pending = false;
	column_install();
	(void)client_body(0);
	gstate.players[0].camera.rx = glm_rad(40.0F);
	gstate.players[0].camera.ry = glm_rad(60.0F); /* look.y = cos(60) > 0: UP 30 */
	clin_remote_movement_reset();
	host_dispatch();
	svin_process_messages(remote_process_srpc, &remote, false);
	int rc = 0;
	if(impl->frame_count < 1) {
		fprintf(stderr, "FAIL: no outbound frame\n");
		rc = 1;
	} else {
		const struct mp_frame* f = &impl->frames[0].frame;
		printf("outbound ");
		for(size_t b = 0; b < f->length; b++) printf("%02x", f->data[b]);
		putchar('\n');
		if(f->data[0] != 0x0d || f->length != 42u) {
			fprintf(stderr, "FAIL: first frame id 0x%02x len %u, want 0x0d/42\n",
					f->data[0], (unsigned)f->length);
			rc = 1;
		} else {
			float yaw = be_f32(f->data + 33), pitch = be_f32(f->data + 37);
			printf("Packet13 yaw %.6f pitch %.6f\n", yaw, pitch);
			if(!(pitch < 0.0F) || fabsf(pitch - (-30.0F)) > 1e-4F) {
				fprintf(stderr, "FAIL: looking 30 deg UP sent pitch %f, Beta "
						"sends -30.0 (positive is down)\n", pitch);
				rc = 1;
			}
		}
	}
	thread_cond_destroy(&impl->write_signal);
	thread_mutex_destroy(&impl->frame_lock); thread_mutex_destroy(&impl->lock);
	free(impl);
	if(!rc)
		puts("PASS: camera 30 deg up -> Packet13 pitch -30.0f (Beta sign: + is down)");
	return rc;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	assert(clin_init() && svin_init());
	blocks_init(); items_init();
	world_create(&gstate.world); dict_entity_init(gstate.entities); particle_init();
	gstate.remote_session = false;
	snprintf(g_tmp_world, sizeof g_tmp_world, "test_head_pitch_wire_%d", GETPID());
	MKDIR(g_tmp_world);
	struct thread drain;
	assert(thread_create(&drain, drain_entry, NULL, 64));
	int rc = wire_run();
	g_drain_run = 0; thread_join(&drain);
	return rc;
}
