/* MPFILL-ATTR real protocol/engine proof. Included by test_mp_chunk_order.c,
 * reusing its production transport, decoder, world and mesher target. */
#include "chunk_mesher.h"
#include "platform/displaylist.h"

static void fill_drain(FILE* out, unsigned* stages) {
	struct hw_mp_trace_record r;
	while(hw_mp_trace_pop(&r)) {
		if(stages)
			stages[r.stage]++;
		if(out) {
			char line[512];
			size_t n = hw_telemetry_format_mp_chunk(
				line, sizeof line, "pc-fill", "pc-fixture", "MPFILL-candidate",
				&r, hw_mp_trace_dropped());
			assert(n < sizeof line);
			fprintf(out, "%s\n", line);
		}
	}
}
static void fill_write(FILE* out, const void* bytes, size_t n) {
	assert(fwrite(bytes, 1, n, out) == n);
}
static void fill_exact_mesh(FILE* out, struct chunk* c) {
	fill_write(out, c->has_displist, sizeof c->has_displist);
	fill_write(out, c->reachable, sizeof c->reachable);
	for(unsigned i = 0; i < CHUNK_MESH_LISTS; i++)
		if(c->has_displist[i]) {
			const struct displaylist* l = &c->mesh[i];
			fill_write(out, &l->index, sizeof l->index);
			fill_write(out, l->data, l->index * (l->tinted ? 25u : 22u));
		}
}
static void fill_equiv_pass(bool enabled, bool scheduling, FILE* exact) {
	remote_test_promotion_single_slice(!scheduling);
	assert(hw_mp_trace_enable(enabled));
	if(!enabled) assert(hw_mp_trace_allocated_bytes() == 0);
	clin_force_world_reset_login(WORLD_DIM_OVERWORLD, 42);
	struct server_remote owner = {0};
	assert(server_remote_init(&owner));
	s_r = owner.impl;
	/* Packet51 full, older edit, newer partial, later edit. Real codec bytes
	 * and resulting voxel/light planes are all included in the exact stream. */
	for(int pass = 0; pass < 2; pass++) {
		const unsigned sy = pass ? 16 : 128;
		const size_t cells = 16u * 16u * sy, bytes = cells * 5u / 2u;
		uint8_t* raw = calloc(1, bytes);
		assert(raw);
		for(size_t i = 0; i < cells; i++)
			raw[i] = i % 17 == 0 ? BLOCK_GLASS :
				pass			 ? BLOCK_DIRT :
								   BLOCK_STONE;
		memset(raw + cells, 0x31, cells / 2);
		memset(raw + cells + cells / 2, 0x24, cells / 2);
		memset(raw + 2 * cells, 0xCF, cells / 2);
		uLongf n = compressBound(bytes);
		uint8_t* z = malloc(n);
		assert(z);
		assert(compress(z, &n, raw, bytes) == Z_OK);
		free(raw);
		struct mp_map_chunk m = {.x = 0,
								 .y = 0,
								 .z = 0,
								 .sx = 16,
								 .sy = sy,
								 .sz = 16,
								 .compressed = z,
								 .compressed_length = n,
								 .inflated_length = bytes};
		struct mp_frame f;
		assert(mp_encode_map_chunk(&f, &m));
		fill_write(exact, &f.length, sizeof f.length);
		fill_write(exact, f.data, f.length);
		struct mp_event event
			= decode_exact(f.data, f.length, MP_EVENT_MAP_CHUNK);
		assert(remote_retain_map_locked(s_r, &event));
		mp_event_destroy(&event);
		free(z);
		edit(pass ? 3 : 2, 5, 3, BLOCK_SAND);
	}
	promote();
	assert(world_get_block(&gstate.world, 2, 5, 3).type != BLOCK_SAND);
	assert(world_get_block(&gstate.world, 3, 5, 3).type == BLOCK_SAND);
	assert(chunk_mesher_init());
	unsigned stages[HW_MT_STAGE_COUNT] = {0};
	for(int cy = 0; cy < 8; cy++) {
		struct chunk* c = world_find_chunk(&gstate.world, 0, cy * 16, 0);
		assert(c);
		fill_write(exact, c->blocks,
				   10240); /* packed IDs, metadata, sky and block light */
		ptime_t start = time_get();
		while(!chunk_check_built(c)) {
			chunk_mesher_receive();
			assert(time_diff_ms(start, time_get()) < 10000);
		}
		while(c->mesh_in_flight) {
			chunk_mesher_receive();
			thread_msleep(1);
			assert(time_diff_ms(start, time_get()) < 10000);
		}
		fill_exact_mesh(exact, c);
		fill_drain(NULL, stages);
	}
	if(enabled) {
		assert(stages[HW_MT_PROMOTE] == 2 && stages[HW_MT_INFLATED] == 2);
		assert(stages[HW_MT_INSTALL] == 9 && stages[HW_MT_LIGHT] == 9);
		assert(stages[HW_MT_ADMIT] == 8 && stages[HW_MT_ACCEPT] == 8);
		assert(hw_mp_trace_dropped() == 0);
	}
	if(enabled) {
		struct chunk* c = world_find_chunk(&gstate.world, 0, 0, 0);
		uint64_t old_packet = hw_mp_trace_find(c)->packet;
		edit(2, 5, 3, BLOCK_STONE);
		assert(chunk_check_built(c));
		retain(0, 16, BLOCK_DIRT);
		promote();
		assert(world_find_chunk(&gstate.world, 0, 0, 0) == c);
		uint64_t new_packet = hw_mp_trace_find(c)->packet;
		assert(new_packet != old_packet);
		ptime_t start = time_get();
		while(c->mesh_in_flight) {
			chunk_mesher_receive();
			thread_msleep(1);
			assert(time_diff_ms(start, time_get()) < 10000);
		}
		struct hw_mp_trace_record r;
		bool stale = false;
		while(hw_mp_trace_pop(&r))
			if(r.reason == HW_MR_STALE) {
				assert(r.packet == old_packet);
				stale = true;
			}
		assert(stale);
		puts("MPFILL PASS late Packet51 preserves old in-flight mesh lineage");
	}
	chunk_mesher_shutdown();
	printf("MPFILL promotion step max=%u sum=%llu n=%u us\n", fill_step_max_us, (unsigned long long)fill_step_us, fill_step_n);
	printf("MPFILL pass=%s mesh_admit=%u mesh_accept=%u trace_drop=%u\n",
		   enabled ? "ON" : "OFF", stages[HW_MT_ADMIT], stages[HW_MT_ACCEPT],
		   hw_mp_trace_dropped());
	server_remote_destroy(&owner);
	if(!enabled) assert(hw_mp_trace_allocated_bytes() == 0);
	s_r = NULL;
}
/* Serialize every pump boundary for a full/partial/edit sequence. The same
 * fixture is also run against the literal HEAD promotion function body. */
static void fill_off_frames_pass(FILE* out, bool explicit_off) {
	remote_test_promotion_single_slice(true);
	if(!explicit_off)
		json_object_dotremove(json_object(gstate.config_user.root),
			"experimental.mp_fill_scheduling_int");
	assert(hw_mp_trace_enable(false));
	clin_force_world_reset_login(WORLD_DIM_OVERWORLD, 42);
	struct server_remote owner = {0};
	assert(server_remote_init(&owner)); s_r = owner.impl;
	retain(0, 128, BLOCK_STONE);
	retain(0, 8, BLOCK_DIRT);
	edit(3, 5, 3, BLOCK_SAND);
	for(unsigned frame = 0; frame < 8; frame++) {
		s_r->inflated_bytes_frame = 0;
		assert(remote_promotion_step_locked(s_r));
		uint32_t state[] = {frame, s_r->promotion.active,
			(uint32_t)s_r->promotion.stream.total_out,
			(uint32_t)s_r->inflated_bytes_frame};
		fill_write(out, state, sizeof state);
		for(int y = 0; y < 128; y += 16) {
			struct chunk* c = world_find_chunk(&gstate.world, 0, y, 0);
			uint32_t present = c != NULL;
			fill_write(out, &present, sizeof present);
			if(c) fill_write(out, c->blocks, 10240);
		}
	}
	assert(block_at(3, 5, 3) == BLOCK_SAND && block_at(0, 100, 0) == BLOCK_STONE);
	server_remote_destroy(&owner); s_r = NULL;
}
static void fill_off_frames(void) {
	const char* path = getenv("MPFILL_FRAME_OUT");
	FILE* absent = path ? fopen(path, "w+b") : tmpfile();
	FILE* explicit_off = tmpfile(); assert(absent && explicit_off);
	fill_off_frames_pass(absent, false);
	fill_off_frames_pass(explicit_off, true);
	long bytes = ftell(absent); assert(bytes > 0 && ftell(explicit_off) == bytes);
	rewind(absent); rewind(explicit_off);
	for(long i = 0; i < bytes; i++) assert(fgetc(absent) == fgetc(explicit_off));
	fclose(absent); fclose(explicit_off);
	printf("MPFILL PASS default/explicit OFF byte-exact per-frame states/voxels/light: %ld bytes\n", bytes);
}
static void fill_equivalence(void) {
	fill_off_frames();
	const char* exact_path = getenv("MPFILL_EXACT_OUT");
	FILE* off = exact_path ? fopen(exact_path, "w+b") : tmpfile();
	FILE* on = tmpfile();
	assert(off && on);
	fill_equiv_pass(false, false, off);
	fill_equiv_pass(true, false, on);
	long bytes = ftell(off);
	assert(bytes > 0 && ftell(on) == bytes);
	rewind(off);
	rewind(on);
	for(long i = 0; i < bytes; i++)
		assert(fgetc(off) == fgetc(on));
	fclose(on);
	for(unsigned attribution = 0; attribution < 2; attribution++) {
		on = tmpfile(); assert(on);
		fill_equiv_pass(attribution != 0, true, on);
		assert(ftell(on) == bytes);
		rewind(off); rewind(on);
		for(long i = 0; i < bytes; i++) assert(fgetc(off) == fgetc(on));
		fclose(on);
	}
	fclose(off);
	remote_test_promotion_single_slice(true);
	puts("MPFILL PASS scheduling OFF/ON x attribution OFF/ON byte-exact");
	printf("MPFILL PASS byte-exact ON/OFF: %ld ordered wire/world/light/mesh "
		   "bytes\n",
		   bytes);
	/* Cost includes a full enabled probe+clock+ring write+drain, compared to
	 * the same disabled call. Keep benchmark outside correctness thresholds. */
	struct chunk* c = world_find_chunk(&gstate.world, 0, 0, 0);
	assert(c);
	for(int enabled = 0; enabled <= 1; enabled++) {
		assert(hw_mp_trace_enable(enabled));
		if(enabled)
			hw_mp_trace_bind(c,
							 (struct hw_mp_trace_record) {
								 .packet = 999, .x = 0, .y = 0, .z = 0});
		ptime_t start = time_get();
		for(unsigned i = 0; i < 100000; i++) {
			hw_mp_trace_chunk(c, HW_MT_WAIT, HW_MR_TOKEN, i + 1);
			fill_drain(NULL, NULL);
		}
		printf(
			"MPFILL cost %s: %.3f us/probe, ring=%zu table_entry=%zu bytes\n",
			enabled ? "ON" : "OFF", time_diff_us(start, time_get()) / 100000.0,
			hw_mp_trace_bytes(), sizeof(struct hw_mp_fill_chunk));
	}
	struct hw_mp_trace_record record = {.packet = 9, .stage = HW_MT_EVENT};
	char line[512];
	size_t formatted = 0;
	ptime_t format_start = time_get();
	for(unsigned i = 0; i < 10000; i++)
		formatted += hw_telemetry_format_mp_chunk(line, sizeof line, "pc-fill",
												  "pc-fixture", "candidate",
												  &record, 0);
	printf("MPFILL formatting: %.3f us/record, bytes=%zu\n",
		   time_diff_us(format_start, time_get()) / 10000.0, formatted);
	/* Real shell destruction must retire its pointer on PC as on Wii. */
	assert(hw_mp_fill_find(c));
	clin_force_world_reset_login(WORLD_DIM_OVERWORLD, 42);
	assert(!hw_mp_fill_find(c));
	assert(hw_mp_trace_allocated_bytes() == hw_mp_trace_bytes());
	assert(hw_mp_trace_pop(&record) && record.stage == HW_MT_RETIRE);
	puts("MPFILL PASS real world reset releases tracking table and retires shell");
	assert(hw_mp_trace_enable(false));
}

#include "network/client_frame_worlds.h"
#include "platform/gfx.h"
#include <GL/glew.h>
#include <GLFW/glfw3.h>
/* Optional test-only decomposition through the existing real mesher hooks.
 * Queue publication/result consumption orders each slot's timestamp writes.
 * Registration keys are atomic because other slots can register concurrently.
 */
#include "settle_observer.h"
struct fill_work_sample {
	struct hw_mp_trace_record id;
	uint32_t submitted, started, completed, consumed, sleep_begin, sleep_us,
		sleeps;
};
static struct {
	const void* token;
	struct fill_work_sample sample;
} fill_work_slots[8];
/* Live mode is <=180s at 60Hz and can submit at most eight jobs/frame. */
#define FILL_WORK_CAP (180u * 60u * CHUNK_MESHER_QLENGTH)
static struct fill_work_sample fill_work_samples[FILL_WORK_CAP];
static unsigned fill_work_count, fill_work_dropped;
static unsigned fill_work_active
	= 8; /* worker only: sleep hooks have no token */
static void fill_work_observe(const struct settle_input* in) {
	switch(in->stage) {
		case SET_GATHER:
		case SET_SUBMIT:
		case SET_WORKER:
		case SET_COMPLETE:
		case SET_CONSUME:
		case SET_SLEEP_BEGIN:
		case SET_SLEEP_END: break;
		default: return;
	}
	unsigned k;
	if(in->stage == SET_SLEEP_BEGIN || in->stage == SET_SLEEP_END)
		k = fill_work_active;
	else
		for(k = 0; k < 8; k++)
			if(__atomic_load_n(&fill_work_slots[k].token, __ATOMIC_ACQUIRE)
			   == in->token)
				break;
	if(k == 8 && in->stage == SET_GATHER) {
		for(k = 0; k < 8; k++)
			if(!__atomic_load_n(&fill_work_slots[k].token, __ATOMIC_ACQUIRE)) {
				__atomic_store_n(&fill_work_slots[k].token, in->token,
								 __ATOMIC_RELEASE);
				break;
			}
	}
	if(k == 8)
		return;
	struct fill_work_sample* p = &fill_work_slots[k].sample;
	uint32_t now = hw_mp_trace_stamp();
	switch(in->stage) {
		case SET_GATHER: {
			*p = (struct fill_work_sample) {0};
			struct hw_mp_trace_chunk* f = hw_mp_trace_find(in->chunk);
			if(f)
				p->id = (struct hw_mp_trace_record) {
					.packet = f->packet,
					.connection = f->connection,
					.epoch = f->epoch,
					.incarnation = f->trace_incarnation,
					.x = f->x,
					.y = f->y,
					.z = f->z,
					.generation = in->chunk->dirty_generation};
			break;
		}
		case SET_SUBMIT: p->submitted = now; break;
		case SET_WORKER: p->started = now; break;
		case SET_COMPLETE: p->completed = now; break;
		case SET_SLEEP_BEGIN: p->sleep_begin = now; break;
		case SET_SLEEP_END:
			p->sleep_us += now - p->sleep_begin;
			p->sleeps++;
			break;
		case SET_CONSUME:
			p->consumed = now;
			if(p->id.packet) {
				if(fill_work_count < FILL_WORK_CAP)
					fill_work_samples[fill_work_count++] = *p;
				else
					fill_work_dropped++;
			}
			break;
		default: break;
	}
}
static void fill_work_write(const char* trace_path) {
	char path[1024];
	snprintf(path, sizeof path, "%s.workers.csv", trace_path);
	FILE* out = fopen(path, "wb");
	assert(out);
	fprintf(out,
			"connection,epoch,packet,x,y,z,incarnation,generation,worker_queue_"
			"us,worker_wall_us,result_held_us,sleep_us,sleeps\n");
	for(unsigned i = 0; i < fill_work_count; i++) {
		struct fill_work_sample* p = &fill_work_samples[i];
		fprintf(out, "%u,%u,%llu,%d,%d,%d,%u,%u,%u,%u,%u,%u,%u\n",
				p->id.connection, p->id.epoch, (unsigned long long)p->id.packet,
				p->id.x, p->id.y, p->id.z, p->id.incarnation, p->id.generation,
				p->started - p->submitted, p->completed - p->started,
				p->consumed - p->completed, p->sleep_us, p->sleeps);
	}
	fclose(out);
	fprintf(stderr, "MPFILL worker_probe samples=%u dropped=%u\n",
			fill_work_count, fill_work_dropped);
	assert(!fill_work_dropped);
}
/* Test-local GL timing wrapper: forwards every byte/call unchanged. */
static PFNGLBUFFERDATAPROC fill_buffer_data_real;
static uint32_t fill_upload_us, fill_upload_calls;
static void GLAPIENTRY fill_buffer_data(GLenum target, GLsizeiptr bytes,
	const void* data, GLenum usage) {
	ptime_t t = time_get();
	fill_buffer_data_real(target, bytes, data, usage);
	fill_upload_us += time_diff_us(t, time_get());
	fill_upload_calls++;
}
#ifdef _WIN32
#include <windows.h>
static uint64_t fill_cpu_us(void) {
	FILETIME a,b,k,u;
	assert(GetThreadTimes(GetCurrentThread(), &a,&b,&k,&u));
	ULARGE_INTEGER kk = {.LowPart=k.dwLowDateTime,.HighPart=k.dwHighDateTime};
	ULARGE_INTEGER uu = {.LowPart=u.dwLowDateTime,.HighPart=u.dwHighDateTime};
	return (kk.QuadPart + uu.QuadPart) / 10u;
}
#else
static uint64_t fill_cpu_us(void) { return 0; }
#endif
struct fill_frame_cost {
	uint32_t busy, pump, accept, build, light, upload, draw, other,
		gpu_wait, prepare, drain, cpu, upload_calls;
};
struct fill_dispatch_context {
	struct fill_frame_cost* cost;
	int pending;
};
static void fill_receive_frame(void* context) {
	struct fill_dispatch_context* f = context;
	ptime_t t = time_get();
	chunk_mesher_receive();
	f->cost->accept += time_diff_us(t, time_get());
}
static void fill_dispatch_frame(void* context) {
	struct fill_dispatch_context* f = context;
	ptime_t t = time_get();
	(void)world_build_chunks(&gstate.world, 8,
		world_band2_allow_far(f->pending, gstate.world.build_frame));
	f->cost->build = time_diff_us(t, time_get());
}
/* Hold a full pool of real completed results, then admit the ninth job in
 * the same main-order transaction. No render-list or generation bypass. */
struct fill_reuse_context { struct chunk* next; bool admitted; };
static void fill_reuse_receive(void* unused) { (void)unused; chunk_mesher_receive(); }
static void fill_reuse_dispatch(void* context) {
	struct fill_reuse_context* f = context;
	f->admitted = chunk_mesher_send(f->next);
}
static void fill_frame_regressions(void) {
	struct server_remote owner = {0};
	assert(server_remote_init(&owner)); s_r = owner.impl;
	clin_force_world_reset_login(WORLD_DIM_OVERWORLD, 42);
	/* An absent key must execute HEAD's exact per-pump output sequence. */
	if(!gstate.config_user.root)
		gstate.config_user.root = json_value_init_object();
	json_object_dotremove(json_object(gstate.config_user.root),
		"experimental.mp_fill_scheduling_int");
	remote_test_promotion_slice_us(200);
	for(unsigned mode = 0; mode < 2; mode++) {
		if(mode) remote_test_promotion_single_slice(true); /* explicit 0 */
		retain(32 + 16 * mode, 128, BLOCK_STONE);
		assert(remote_promotion_step_locked(s_r));
		assert(s_r->promotion.active && s_r->promotion.stream.total_out == 32768);
		assert(remote_promotion_step_locked(s_r));
		assert(s_r->promotion.active && s_r->promotion.stream.total_out == 65536);
		assert(remote_promotion_step_locked(s_r));
		assert(!s_r->promotion.active && block_at(32 + 16 * mode, 100, 0) == BLOCK_STONE);
	}
	puts("MPFILL PASS default/explicit OFF HEAD per-frame output 32768/65536/81920");
	remote_test_promotion_single_slice(false); /* opt-in candidate */
	/* 200us per slice is deterministic, below the production 1ms deadline.
	 * The same 32KiB zlib calls, install and publication all run for real. */
	remote_test_promotion_slice_us(200);
	retain(0, 128, BLOCK_STONE);
	assert(remote_promotion_step_locked(s_r));
	assert(!s_r->promotion.active && block_at(0, 100, 0) == BLOCK_STONE
		&& "full Packet51 must complete in one under-budget pump");
	puts("MPFILL PASS full column completes in one under-budget pump");
	retain(16, 128, BLOCK_STONE);
	/* 600us/slice exhausts the deadline after two calls; publication waits. */
	remote_test_promotion_slice_us(600);
	assert(remote_promotion_step_locked(s_r));
	assert(s_r->promotion.active && s_r->promotion.stream.total_out == 65536);
	assert(remote_promotion_step_locked(s_r));
	assert(!s_r->promotion.active && block_at(16, 100, 0) == BLOCK_STONE);
	remote_test_promotion_slice_us(0);
	assert(chunk_mesher_init());
	uint32_t before = chunk_mesher_meshed_count();
	for(int y = 0; y < 128; y += 16)
		assert(chunk_mesher_send(world_find_chunk(&gstate.world, 0, y, 0)));
	struct fill_reuse_context reuse = {
		.next = world_find_chunk(&gstate.world, 16, 0, 0)};
	ptime_t start = time_get();
	while(chunk_mesher_meshed_count() - before < 8) {
		thread_msleep(1);
		assert(time_diff_ms(start, time_get()) < 10000);
	}
	assert(chunk_mesher_pending() == 8 && !chunk_mesher_send(reuse.next));
	chunk_mesher_frame(fill_reuse_receive, fill_reuse_dispatch, &reuse);
	assert(reuse.admitted && "completed tokens must be reused in THIS frame");
	puts("MPFILL PASS receive-before-dispatch reuses full pool same frame");
	chunk_mesher_shutdown();
	server_remote_destroy(&owner); s_r = NULL;
	remote_test_promotion_single_slice(true);
}
static void fill_live(unsigned seconds) {
	assert(seconds >= 30 && seconds <= 180);
	gstate.remote_session
		= true; /* main.c installs this before the connect screen */
	bool attribution = getenv("MPFILL_OFF") == NULL;
	bool baseline = getenv("MPFILL_BASELINE") != NULL;
	assert(hw_mp_trace_enable(attribution));
	gstate.config_user.root = json_value_init_object();
	remote_test_promotion_single_slice(baseline);
	gstate.config.fov = 70;
	gstate.config.render_distance = 128;
	gstate.config.fog_distance = 112;
	assert(gfx_setup());
	glfwHideWindow(glfwGetCurrentContext());
	glfwSwapInterval(0);
	fill_buffer_data_real = __glewBufferData;
	__glewBufferData = fill_buffer_data;
	bool work_probe = getenv("MPFILL_WORK_PROBE") != NULL;
	if(work_probe)
		mesher_settle_observe = fill_work_observe;
	assert(chunk_mesher_init());
	const char* output = getenv("MPFILL_TRACE_OUT");
	FILE* out = fopen(output ? output : "mpfill-live.ndjson", "wb");
	assert(out);
	struct server_remote remote = {0};
	assert(server_remote_init(&remote));
	assert(server_remote_start(&remote, "127.0.0.1", 25565, "FillProbe"));
	server_remote_set_admit_radius(&remote, 4);
	ptime_t start = time_get(), last_send = start;
	bool have_pose = false, drew = false;
	double x = 0, y = 0, z = 0, start_x = 0;
	unsigned frames = 0, steps = 0;
	uint64_t promotion_us = 0, light_us = 0, mesh_us = 0, frame_us = 0;
	uint32_t pump_max_us = 0, frame_max_us = 0;
	static struct fill_frame_cost frame_cost[10801];
	while(time_diff_ms(start, time_get()) < (int)seconds * 1000) {
		ptime_t frame = time_get();
		uint64_t cpu_start = fill_cpu_us();
		struct fill_frame_cost cost = {0};
		fill_upload_us = fill_upload_calls = 0;
		ptime_t t = time_get();
		gfx_wait_idle();
		cost.gpu_wait = time_diff_us(t, time_get());
		world_render_completed(&gstate.world, drew);
		drew = false;
		t = time_get();
		server_remote_pump(&remote);
		clin_update();
		uint32_t pump_cost = time_diff_us(t, time_get());
		cost.pump = pump_cost;
		promotion_us += pump_cost;
		if(pump_cost > pump_max_us) pump_max_us = pump_cost;
		struct server_remote_status status;
		server_remote_get_status(&remote, &status);
		assert(status.state != REMOTE_KICKED && status.state != REMOTE_CLOSING);
		if(status.state == REMOTE_PLAY && gstate.players[0].local_player) {
			if(!have_pose) {
				x = gstate.players[0].local_player->pos[0];
				y = gstate.players[0].local_player->pos[1];
				z = gstate.players[0].local_player->pos[2];
				start_x = x;
				have_pose = true;
			}
			/* Explicit synthetic protocol walk: stationary join 10s, then 2
			 * blocks/s. This attributes client scheduling, not collision/route
			 * playability. */
			if(time_diff_ms(last_send, time_get()) >= 50) {
				if(time_diff_ms(start, time_get()) >= 10000) {
					x += .1;
					steps++;
				}
				struct server_rpc move
					= {.type = SRPC_PLAYER_POS,
					   .payload.player_pos
					   = {.x = x,
						  .y = y,
						  .z = z,
						  .rx = 0,
						  .ry = 0,
						  .on_ground = false,
						  .correction_seq = status.correction_seq}};
				assert(svin_rpc_send(&move));
				last_send = time_get();
			}
			struct camera* cam = &gstate.players[0].camera;
			cam->x = x;
			cam->y = y;
			cam->z = z;
			cam->rx = glm_rad(90);
			cam->ry = glm_rad(105);
			assert(camera_update_viewport(cam, false, 640, 480));
			ptime_t t = time_get();
			world_update_lighting(&gstate.world);
			cost.light = time_diff_us(t, time_get());
			light_us += cost.light;
			t = time_get();
			world_lod_set_near_radius(4);
			world_update_lod(&gstate.world);
			world_pre_render(&gstate.world, cam, cam->view);
			drew = true;
			int pending = 0;
			world_near_ring_status(&gstate.world, WCOORD_CHUNK_OFFSET((int)x),
								   WCOORD_CHUNK_OFFSET((int)z), 4, NULL,
								   &pending);
			world_set_build_focus(
				&gstate.world, time_diff_ms(start, time_get()) < 10000,
				WCOORD_CHUNK_OFFSET((int)x), WCOORD_CHUNK_OFFSET((int)z), 4);
			cost.prepare = time_diff_us(t, time_get());
			struct fill_dispatch_context dispatch = {.cost=&cost,.pending=pending};
			if(baseline) {
				fill_dispatch_frame(&dispatch);
				fill_receive_frame(&dispatch);
			} else {
				chunk_mesher_frame(fill_receive_frame, fill_dispatch_frame, &dispatch);
			}
			mesh_us += cost.build;
			t = time_get();
			/* main.c: handoff, receive, dispatch, then draw. */
			gfx_update_light(1, 0, 0, world_dimension_light(&gstate.world));
			gfx_matrix_projection(cam->projection, true);
			gfx_matrix_modelview(cam->view);
			glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
			(void)world_render(&gstate.world, cam, false);
			(void)world_render(&gstate.world, cam, true);
			cost.draw = time_diff_us(t, time_get());
		}
		t = time_get();
		fill_drain(out, NULL);
		cost.drain = time_diff_us(t, time_get());
		uint32_t busy = time_diff_us(frame, time_get());
		cost.busy = busy;
		cost.upload = fill_upload_us;
		cost.upload_calls = fill_upload_calls;
		assert(cost.draw >= cost.upload);
		cost.draw -= cost.upload;
		cost.other = busy - cost.pump - cost.accept - cost.build - cost.light
			- cost.upload - cost.draw - cost.gpu_wait - cost.prepare - cost.drain;
		cost.cpu = (uint32_t)(fill_cpu_us() - cpu_start);
		if(frames < 10801) frame_cost[frames] = cost;
		frames++;
		frame_us += busy;
		if(busy > frame_max_us) frame_max_us = busy;
		/* 60Hz owner pump; one selected body, cooperative inflate deadline. */
		while(time_diff_us(frame, time_get()) < 16667)
			thread_yield(); /* Windows millisecond sleeps rounded this to ~32Hz.
							 */
	}
	assert(have_pose && x - start_x >= 32);
	assert(server_remote_disconnect(&remote, "Attribution complete"));
	assert(wait_for(&remote, workers_exited, 5000));
	struct server_remote_status status;
	server_remote_get_status(&remote, &status);
	assert(status.forced_reconnects == 0 && status.mp_end != 1);
	server_remote_destroy(&remote);
	chunk_mesher_shutdown();
	if(work_probe) {
		mesher_settle_observe = NULL;
		fill_work_write(output ? output : "mpfill-live.ndjson");
	}
	fill_drain(out, NULL);
	fclose(out);
	printf(
		"MPFILL LIVE remote=1 frames=%u seconds=%u synthetic_displacement=%.3f "
		"steps=%u trace_drop=%u\n",
		frames, seconds, x - start_x, steps, hw_mp_trace_dropped());
	printf(
		"MPFILL LIVE mean frame_busy=%.3f pump=%.3f light=%.3f build=%.3f us\n",
		frame_us / (double)frames, promotion_us / (double)frames,
		light_us / (double)frames, mesh_us / (double)frames);
	printf("MPFILL LIVE max pump=%u frame_busy=%u us\n", pump_max_us, frame_max_us);
	char costs_path[1024];
	snprintf(costs_path, sizeof costs_path, "%s.frames.csv", output ? output : "mpfill-live.ndjson");
	FILE* costs = fopen(costs_path, "w"); assert(costs);
	fputs("frame,busy_us,pump_us,accept_us,build_us,light_us,upload_us,draw_us,other_us,gpu_wait_us,prepare_us,drain_us,cpu_us,upload_calls\n", costs);
	for(unsigned i = 0; i < frames && i < 10801; i++) {
		struct fill_frame_cost* c = &frame_cost[i];
		fprintf(costs, "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n", i,
			c->busy,c->pump,c->accept,c->build,c->light,c->upload,c->draw,
			c->other,c->gpu_wait,c->prepare,c->drain,c->cpu,c->upload_calls);
	}
	fclose(costs);
	__glewBufferData = fill_buffer_data_real;
	assert(hw_mp_trace_enable(false));
}
