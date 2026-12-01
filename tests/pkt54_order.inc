/* PKT54 prefixes: Beta NetClientHandler.handleMapChunk/handleBlockChange/
 * handleNotePlay -> World.playNoteAt -> BlockPistonBase.playBlock.
 * Beta cites: ChunkProviderClient.provideChunk, EmptyChunk, NetClientHandler (Packet52/53/54 order), World.playNoteAt, BlockPistonBase.playBlock. Expectations below describe that ordered prefix,
 * rather than treating a later server snapshot as evidence of animation. */
static void p54_body(int cx, int cz, int lx, int lz, int id, int meta,
	int y, int sy) {
	size_t cells = 16u * sy * 16u, bytes = cells * 5u / 2u;
	unsigned char* raw = calloc(1, bytes); assert(raw);
	unsigned i = (lx * 16u + lz) * sy + (64 - y);
	assert(i < cells);
	raw[i] = id;
	raw[cells + i / 2] = (meta & 15) << (4 * (i & 1));
	memset(raw + cells + cells / 2, 0xff, cells / 2);
	uLongf n = compressBound(bytes);
	unsigned char* compressed = malloc(n); assert(compressed);
	assert(compress(compressed, &n, raw, bytes) == Z_OK); free(raw);
	struct mp_event e = {.type = MP_EVENT_MAP_CHUNK, .payload.map_chunk = {
		.x = cx * 16, .z = cz * 16, .y = y, .sx = 16, .sz = 16, .sy = sy,
		.compressed = compressed, .compressed_length = n, .inflated_length = bytes}};
	bool retained = remote_retain_map_locked(s_r, &e);
	if(!retained) fprintf(stderr, "PKT54 retain failed: %s\n", s_r->reason);
	assert(retained);
}
static struct remote_event p54_event(int x, int z, int b1, int b2) {
	return (struct remote_event) {.kind = REMOTE_EVENT_PACKET,
		.generation = s_r->generation, .world_epoch = s_r->world_epoch,
		.seq = ++s_r->arrival_sequence, .packet = {.type = MP_EVENT_NOTE_BLOCK,
		.payload.note_block = {.x = x, .y = 64, .z = z,
			.instrument = b1, .pitch = b2}}};
}
static void p54_ready(struct server_remote* owner, struct remote_event* e) {
	s_r->pump_packet_seq = e->seq; s_r->pump_packet_sub = 0;
	assert(process_event(owner, e));
}
static void p54_init(struct server_remote* owner) {
	assert(server_remote_init(owner)); s_r = owner->impl;
	clin_force_world_reset_login(WORLD_DIM_OVERWORLD, 42);
	gstate.remote_session = true; gstate.world_loaded = true;
	gstate.remote_terrain_hold = false;
}
static void p54_prefix(struct server_remote* owner, bool partial) {
	p54_init(owner);
	p54_body(0, 0, 10, 8, BLOCK_PISTON_BASE, 5, 0, 128);
	struct remote_event a = p54_event(10, 8, 0, 5);
	/* Reader registration, then a later body before the pump sees the action. */
	assert(remote_block_action_locked(s_r, &a, false));
	p54_body(0, 0, 10, 8, BLOCK_STONE, 0, partial ? 64 : 0, partial ? 8 : 128);
	p54_ready(owner, &a);
	for(unsigned i = 0; i < 40 && !s_r->block_actions_applied; i++)
		assert(remote_promotion_step_locked(s_r));
	ra_check(world_get_block(&gstate.world,10,64,8).metadata == 13
		&& client_piston_moving_count() == 1,
		"action executes on preceding body before later full/partial body");
	promote();
	ra_check(block_at(10,64,8) == BLOCK_STONE && s_r->block_actions_applied == 1
		&& !s_r->block_action_count && !s_r->stop_now,
		"later body wins after exactly one replay");
	server_remote_destroy(owner);
}
static void p54_order_run(void) {
	printf("PKT54 cap=%u entry_bytes=%zu pool_bytes=%zu\n", REMOTE_BLOCK_ACTION_CAPACITY, sizeof(struct remote_block_action), sizeof(s_r->block_actions));
	struct server_remote owner = {0};
	p54_prefix(&owner, false); p54_prefix(&owner, true);
	p54_init(&owner);
	p54_body(0,0,10,8,BLOCK_PISTON_BASE,5,0,128);
	edit(10,64,8,BLOCK_PISTON_BASE);
	struct remote_event a = p54_event(10,8,0,5);
	p54_ready(&owner,&a);
	edit(10,64,8,BLOCK_STONE);
	promote();
	ra_check(block_at(10,64,8) == BLOCK_STONE
		&& block_at(11,64,8) == BLOCK_PISTON_MOVING
		&& s_r->block_actions_applied == 1 && !s_r->deferred_edits,
		"same-cell edits on opposite sides of action cannot coalesce");
	server_remote_destroy(&owner);

	p54_init(&owner);
	p54_body(0,0,8,8,BLOCK_NOTEBLOCK,0,0,128);
	particle_set_camera((vec3){8,65,8});
	size_t particles = particle_debug_total_count();
	for(unsigned i=0;i<2;i++) {
		a=p54_event(8,8,2,12); p54_ready(&owner,&a);
	}
	promote();
	ra_check(particle_debug_total_count() == particles + 2
		&& s_r->block_actions_applied == 2 && !s_r->block_action_count,
		"duplicate note events emit two actual particles, once each");
	server_remote_destroy(&owner);

	p54_init(&owner);
	p54_body(0,0,8,8,BLOCK_NOTEBLOCK,0,0,128); promote();
	/* A client allocation alone is not a remote residency announcement. */
	remote_chunks_clear_locked(s_r);
	particle_set_camera((vec3){8,65,8});
	particles=particle_debug_total_count();
	a=p54_event(8,8,2,12); p54_ready(&owner,&a);
	ra_check(particle_debug_total_count()==particles && s_r->block_actions_dropped==1
		&& !s_r->block_actions_applied,"unannounced column stays no-op even with stale client allocation");
	server_remote_destroy(&owner);

	/* Negative coordinate, cross-column read AND write, inside admission.
	 * Origin -1 is col -1; its east neighbor 0 is a separate backed body. */
	p54_init(&owner);
	p54_body(-1,0,15,8,BLOCK_PISTON_BASE,5,0,128);
	p54_body(0,0,0,8,BLOCK_STONE,0,0,128);
	s_r->have_admit_centre=true; s_r->admit_centre_x=0; s_r->admit_centre_z=0;
	s_r->admit_radius=1;
	a=p54_event(-1,8,0,5); p54_ready(&owner,&a);
	for(unsigned i=0;i<40;i++) {
		assert(remote_promotion_step_locked(s_r));
		if(s_r->block_action_count) remote_residency_step_locked(s_r);
	}
	struct piston_moving_state moved;
	ra_check(block_at(-1,64,8)==BLOCK_PISTON_BASE
		&& world_get_block(&gstate.world,-1,64,8).metadata==13
		&& block_at(0,64,8)==BLOCK_PISTON_MOVING
		&& client_piston_moving_query(1,64,8,&moved) && moved.stored_id==BLOCK_STONE
		&& s_r->block_actions_applied==1 && !s_r->stop_now,
		"in-radius negative edge piston uses preceding neighbor state");
	server_remote_destroy(&owner);

	/* Demote the actual installed body, then receive an action on its backed
	 * image. Replay must materialize it again without moving the render gate. */
	p54_init(&owner);
	p54_body(10,0,10,8,BLOCK_PISTON_BASE,5,0,128); promote();
	s_r->have_admit_centre=true; s_r->admit_centre_x=0; s_r->admit_centre_z=0;
	s_r->admit_radius=1;
	thread_mutex_lock(&s_r->lock); remote_residency_step_locked(s_r); thread_mutex_unlock(&s_r->lock);
	ra_check(!world_find_chunk(&gstate.world,170,64,8) && s_r->demotions==1,
		"actual pre-action demotion retains backed piston body");
	a=p54_event(170,8,0,5); p54_ready(&owner,&a); promote();
	ra_check(!world_find_chunk(&gstate.world,170,64,8)
		&& s_r->block_actions_applied==1 && !s_r->block_action_count
		&& s_r->block_actions_degraded==1 && !s_r->stop_now,
		"action on out-of-radius demoted state degrades without re-promotion");
	server_remote_destroy(&owner);

	p54_init(&owner);
	p54_body(0,0,10,8,BLOCK_PISTON_BASE,5,0,128);
	a=p54_event(10,8,0,5); assert(remote_block_action_locked(s_r,&a,false));
	assert(remote_pre_chunk_locked(s_r,0,0,false));
	assert(remote_pre_chunk_locked(s_r,0,0,true));
	p54_body(0,0,10,8,BLOCK_PISTON_BASE,5,0,128);
	p54_ready(&owner,&a); promote();
	ra_check(world_get_block(&gstate.world,10,64,8).metadata==5
		&& !client_piston_moving_count() && !s_r->block_actions_applied
		&& s_r->block_actions_dropped==1 && !s_r->block_action_count,
		"reader-side unload/reload cancels queued action before dispatch");
	server_remote_destroy(&owner);

	p54_init(&owner);
	p54_body(0,0,10,8,BLOCK_PISTON_BASE,5,0,128);
	a=p54_event(10,8,0,5); assert(remote_block_action_locked(s_r,&a,false));
	remote_chunks_clear_locked(s_r); s_r->world_epoch++; s_r->applied_epoch++;
	p54_ready(&owner,&a);
	ra_check(!s_r->block_action_count && !s_r->block_actions_applied
		&& s_r->block_actions_dropped==1,"dimension clear counts action once, stale FIFO cannot revive it");
	server_remote_destroy(&owner);

	/* A diagonal neighbor unload cannot cancel the action's own residency. */
	p54_init(&owner);
	p54_body(0,0,10,8,BLOCK_PISTON_BASE,5,0,128);
	p54_body(1,1,0,0,BLOCK_STONE,0,0,128);
	a=p54_event(10,8,0,5); assert(remote_block_action_locked(s_r,&a,false));
	assert(remote_pre_chunk_locked(s_r,1,1,false));
	p54_ready(&owner,&a); promote();
	ra_check(world_get_block(&gstate.world,10,64,8).metadata==13
		&& s_r->block_actions_applied==1 && !s_r->block_actions_dropped,
		"diagonal neighbor unload preserves earlier action in loaded own column");
	server_remote_destroy(&owner);

	/* The non-head action's entire square is pinned, even before dispatch. */
	p54_init(&owner);
	p54_body(10,0,10,8,BLOCK_PISTON_BASE,5,0,128);
	p54_body(11,1,0,0,BLOCK_STONE,0,0,128); promote();
	p54_body(0,0,10,8,BLOCK_PISTON_BASE,5,0,128);
	a=p54_event(10,8,0,5); p54_ready(&owner,&a);
	struct remote_event second=p54_event(170,8,0,5);
	assert(remote_block_action_locked(s_r,&second,false));
	s_r->have_admit_centre=true; s_r->admit_centre_x=0; s_r->admit_centre_z=0;
	s_r->admit_radius=1;
	thread_mutex_lock(&s_r->lock); remote_residency_step_locked(s_r); thread_mutex_unlock(&s_r->lock);
	ra_check(world_find_chunk(&gstate.world,170,64,8)
		&& world_find_chunk(&gstate.world,176,64,16) && !s_r->demotions,
		"non-head reader registration pins its complete diagonal dependency square");
	server_remote_destroy(&owner);

	/* Every admission refusal degrades immediately, without waiting or kill. */
	for(unsigned gate=0;gate<4;gate++) {
		p54_init(&owner);
		p54_body(0,0,10,8,BLOCK_PISTON_BASE,5,0,128);
		if(gate==3) { promote(); p54_body(0,0,10,8,BLOCK_STONE,0,0,128); }
		if(gate==0) {
			s_r->have_admit_centre=true; s_r->admit_centre_x=100;
			s_r->admit_radius=1;
		} else if(gate==1) {
			s_r->resident_cols=REMOTE_RESIDENT_COLUMN_CAP(SERVER_REMOTE_ADMIT_RADIUS_MAX);
		} else server_remote_test_set_carve_free_bytes(0);
		a=p54_event(10,8,0,5); p54_ready(&owner,&a);
		ra_check(!s_r->stop_now && !s_r->block_action_count && !s_r->block_action_waiting
			&& s_r->block_actions_degraded==1 && s_r->block_actions_applied==1
			&& !s_r->block_action_timeouts && !s_r->forced_reconnects,
			"radius/cap/cold-carve/full-replacement refusal degrades immediately");
		if(gate==3) ra_check(world_get_block(&gstate.world,10,64,8).metadata==13,
			"refused full replacement dispatches piston against current client state");
		if(gate==1) s_r->resident_cols=0;
		server_remote_test_set_carve_free_bytes(SIZE_MAX);
		if(gate==3) {
			s_r->have_admit_centre=true; s_r->admit_centre_x=100;
			s_r->admit_radius=1;
			thread_mutex_lock(&s_r->lock);
			remote_residency_step_locked(s_r);
			thread_mutex_unlock(&s_r->lock);
			ra_check(!world_find_chunk(&gstate.world,10,64,8)
				&& s_r->demotions==1 && !s_r->demotion_failures,
				"degraded full replacement preserves pending-body order through demotion");
		}
		server_remote_destroy(&owner);
	}

	p54_init(&owner);
	p54_body(0,0,10,8,BLOCK_PISTON_BASE,5,0,128);
	struct remote_event evicted={0}; uint64_t head=0;
	for(unsigned i=0;i<REMOTE_BLOCK_ACTION_CAPACITY;i++) {
		a=p54_event(10,8,0,5); assert(remote_block_action_locked(s_r,&a,false));
		if(i==0) head=a.seq<<16;
		if(i==1) evicted=a;
	}
	a=p54_event(10,8,0,5);
	ra_check(remote_block_action_locked(s_r,&a,false) && !s_r->stop_now
		&& s_r->block_actions_exhausted==1 && s_r->block_actions_dropped==1
		&& s_r->block_action_count==REMOTE_BLOCK_ACTION_CAPACITY
		&& s_r->block_actions[0].arrival==head
		&& s_r->block_actions[1].arrival>(evicted.seq<<16),
		"256 cap drops oldest non-head, counts once and preserves live head");
	p54_ready(&owner,&evicted);
	ra_check(s_r->block_action_count==REMOTE_BLOCK_ACTION_CAPACITY
		&& s_r->block_actions_exhausted==1 && !s_r->block_actions_applied
		&& !s_r->stop_now,"evicted reader event cannot revive at FIFO dispatch");
	server_remote_destroy(&owner);

	/* The reader can fill the body chain before the pump marks actions ready.
	 * On fold expiry, retire ALL touching actions, including non-heads, then
	 * preserve the snapshots and unrelated queued actions without a disconnect. */
	p54_init(&owner);
	p54_body(0,0,10,8,BLOCK_PISTON_BASE,5,0,128);
	struct remote_event fold_actions[REMOTE_CHUNK_QUEUE_MAX+1];
	p54_body(10,0,10,8,BLOCK_PISTON_BASE,5,0,128);
	struct remote_event unrelated=p54_event(170,8,0,5);
	assert(remote_block_action_locked(s_r,&unrelated,false));
	for(unsigned i=0;i<=REMOTE_CHUNK_QUEUE_MAX;i++) {
		fold_actions[i]=p54_event(10,8,0,5);
		assert(remote_block_action_locked(s_r,&fold_actions[i],false));
		thread_mutex_lock(&s_r->lock);
		p54_body(0,0,10,8,BLOCK_STONE,0,0,128);
		thread_mutex_unlock(&s_r->lock);
	}
	ra_check(!s_r->stop_now && !s_r->forced_reconnects
		&& s_r->block_action_timeouts==REMOTE_CHUNK_QUEUE_MAX+1
		&& s_r->block_actions_dropped==REMOTE_CHUNK_QUEUE_MAX+1
		&& s_r->block_action_count==1
		&& s_r->block_actions[0].arrival==(unrelated.seq<<16),
		"fold deadline drops every touching reader action once and preserves unrelated action");
	for(unsigned i=0;i<=REMOTE_CHUNK_QUEUE_MAX;i++)
		p54_ready(&owner,&fold_actions[i]);
	ra_check(s_r->block_action_count==1 && !s_r->block_actions_applied
		&& s_r->block_action_timeouts==REMOTE_CHUNK_QUEUE_MAX+1,
		"fold-dropped reader events never revive at FIFO dispatch");
	promote();
	ra_check(block_at(10,64,8)==BLOCK_STONE && !s_r->stop_now,
		"fold pressure preserves the latest server snapshot without session kill");
	server_remote_destroy(&owner);

	p54_init(&owner);
	p54_body(3,0,8,8,BLOCK_NOTEBLOCK,0,0,128); promote();
	p54_body(0,0,10,8,BLOCK_PISTON_BASE,5,0,128);
	a=p54_event(10,8,0,5); p54_ready(&owner,&a);
	second=p54_event(56,8,2,12); p54_ready(&owner,&second);
	ra_check(s_r->block_action_count==2 && s_r->block_action_waiting,
		"following ready action queues behind unavailable prefix");
	s_r->block_action_deadline=time_get();
	remote_promotion_step_locked(s_r);
	ra_check(!s_r->stop_now && s_r->block_action_timeouts==1
		&& s_r->block_actions_dropped==1 && s_r->block_actions_applied==1
		&& !s_r->block_action_count && !s_r->forced_reconnects,
		"deadline drops head once and continues next ready action in live session");
	server_remote_destroy(&owner);
}
