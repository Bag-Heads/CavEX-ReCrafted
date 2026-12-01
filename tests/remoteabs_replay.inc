/* REMOTEABS: wire bytes selected unchanged from real Beta server captures.
 * Controlled replay ordering is deliberate, not a claim about capture order.
 * Beta: ChunkProviderClient.provideChunk:49-53, EmptyChunk:41-61;
 * WorldClient.doPreChunk:83-94 prepares a writable chunk on Packet50. */
#include "network/piston_moving_transport.h"

static unsigned ra_failures;
static void ra_check(bool ok, const char* label) {
	printf("%s REMOTEABS %s\n", ok ? "PASS" : "FAIL", label);
	ra_failures += !ok;
}
static struct mp_event ra_decode(const char* name) {
	char path[512];
	snprintf(path, sizeof(path), "%s/%s.bin", getenv("REMOTEABS_FIXTURES"), name);
	FILE* f = fopen(path, "rb"); assert(f);
	struct mp_decoder d; mp_decoder_init(&d);
	struct mp_event e; enum mp_decode_result r = MP_DECODE_MORE;
	int b;
	while((b = fgetc(f)) != EOF) {
		assert(r == MP_DECODE_MORE);
		r = mp_decoder_feed(&d, (uint8_t)b, &e);
		assert(r != MP_DECODE_ERROR);
	}
	fclose(f); assert(r == MP_DECODE_EVENT); mp_decoder_destroy(&d);
	return e;
}
static void ra_feed(struct server_remote* owner, const char* name) {
	struct mp_event p = ra_decode(name);
	struct server_remote_impl* r = owner->impl;
	if(p.type == MP_EVENT_MAP_CHUNK) {
		assert(remote_retain_map_locked(r, &p));
	} else {
		struct remote_event e = {.kind = REMOTE_EVENT_PACKET,
			.world_epoch = r->world_epoch, .generation = r->generation,
			.seq = ++r->arrival_sequence, .packet = p};
		r->pump_packet_seq = e.seq; r->pump_packet_sub = 0;
		assert(process_event(owner, &e));
	}
}
static void ra_drain(void) {
	for(unsigned i = 0; i < 20000; i++) {
		if(stack_empty(&gstate.world.lighting_updates)
		   && !world_remote_relight_pending(&gstate.world)) return;
		world_update_lighting(&gstate.world);
	}
	assert(!"REMOTEABS relight failed to quiesce");
}
static uint64_t ra_column(int x, int z) {
	uint64_t h = UINT64_C(14695981039346656037);
	for(int lx=0; lx<16; lx++) for(int lz=0;lz<16;lz++)
		for(int y=0;y<128;y++) {
			struct block_data b=world_get_block(&gstate.world,x+lx,y,z+lz);
			unsigned v[]={b.type,b.metadata,b.sky_light,b.torch_light};
			for(unsigned k=0;k<4;k++) h=(h^v[k])*UINT64_C(1099511628211);
		}
	return h;
}
static void ra_edits_match(const char* name) {
	struct mp_event e=ra_decode(name); unsigned n=0, bad=0;
	if(e.type==MP_EVENT_BLOCK_CHANGE) {
		struct block_data b=world_get_block(&gstate.world,e.payload.block_change.x,e.payload.block_change.y,e.payload.block_change.z);
		n=1;bad=b.type!=e.payload.block_change.block_type || b.metadata!=(e.payload.block_change.metadata&15);
	} else {
		struct mp_multi_block_change* p=&e.payload.multi_block_change;
		for(unsigned i=0;i<p->count;i++) {
			unsigned c=p->coordinate[i];
			/* Only the final write to a duplicate coordinate is observable. */
			bool later=false;for(unsigned j=i+1;j<p->count;j++)later|=p->coordinate[j]==c;
			if(later)continue;
			struct block_data b=world_get_block(&gstate.world,p->chunk_x*16+(c>>12),c&255,p->chunk_z*16+((c>>8)&15));
			n++;bad+=b.type!=p->type[i] || b.metadata!=(p->metadata[i]&15);
		}
	}
	printf("REMOTEABS %s cells=%u mismatches=%u\n",name,n,bad);
	ra_check(n>0 && !bad,"all final packet cells applied exactly");mp_event_destroy(&e);
}
#include "pkt54_order.inc"

static int ra_run(void) {
	setvbuf(stdout,NULL,_IONBF,0);
	const char* names[]={"35","34","36"};
	for(unsigned kind=0;kind<3;kind++) for(unsigned phase=0;phase<4;phase++) {
		struct server_remote owner={0}; assert(server_remote_init(&owner));
		s_r=owner.impl;
		clin_force_world_reset_login(WORLD_DIM_OVERWORLD,42);
		gstate.remote_session=true;gstate.world_loaded=true;gstate.remote_terrain_hold=false;
		struct mp_event e=ra_decode(names[kind]);
		int x,z;
		if(kind==0) {x=e.payload.block_change.x;z=e.payload.block_change.z;}
		else if(kind==1) {x=e.payload.multi_block_change.chunk_x*16;z=e.payload.multi_block_change.chunk_z*16;}
		else {x=e.payload.note_block.x;z=e.payload.note_block.z;}
		x=(int)floor((double)x/16)*16;z=(int)floor((double)z/16)*16;
		mp_event_destroy(&e);
		char body[32],neighbor[32];snprintf(body,sizeof(body),"33-%s",names[kind]);snprintf(neighbor,sizeof(neighbor),"neighbor-%s",names[kind]);
		e=ra_decode(neighbor);int nx=e.payload.map_chunk.x,nz=e.payload.map_chunk.z;mp_event_destroy(&e);
		ra_feed(&owner,neighbor);promote();ra_drain();uint64_t before=ra_column(nx,nz);
		if(phase>=1) assert(remote_pre_chunk_locked(s_r,x/16,z/16,true));
		if(phase>=2)ra_feed(&owner,body);
		if(phase==3) {promote();ra_drain();}
		printf("REMOTEABS packet=%s phase=%u column=(%d,%d)\n",names[kind],phase,x/16,z/16);
		uint32_t dropped=s_r->deferred_edits_dropped;
		ra_feed(&owner,names[kind]);
		if(phase<3) {
			ra_check(!dict_wsection_get(gstate.world.sections,SECTION_TO_ID(x/16,z/16)),"no partial column allocated");
			ra_check(stack_empty(&gstate.world.lighting_updates) && !world_remote_relight_pending(&gstate.world),"no phantom relight queued");
			ra_check(client_piston_moving_count()==0,"no phantom moving-piston sidecar");
			ra_drain();ra_check(before==ra_column(nx,nz),"neighbor ids/meta/sky/torch unchanged");
			if(kind<2 && phase==0)ra_check(s_r->deferred_edits_dropped>dropped && !s_r->deferred_edits,"unannounced edits dropped, not parked");
			if(kind<2 && phase==1)ra_check(s_r->deferred_edits>0,"announced edits retained before body");
			if(phase<2)ra_feed(&owner,body);
			promote();
		}
		if(kind<2 && phase>=2) {
			ra_edits_match(names[kind]);
			ra_feed(&owner,names[kind]);ra_edits_match(names[kind]);
		}
		if(kind==2 && phase>=2) {
			struct block_data base=world_get_block(&gstate.world,10,64,8);
			struct block_data head=world_get_block(&gstate.world,11,64,8);
			printf("REMOTEABS piston phase=%u base=%u:%u head=%u:%u moving=%zu\n",phase,base.type,base.metadata,head.type,head.metadata,client_piston_moving_count());
			ra_check(base.type==BLOCK_PISTON_BASE && (base.metadata&8) && head.type==BLOCK_PISTON_MOVING && client_piston_moving_count()==1,"post-snapshot action extends piston exactly once");
		}
		if(kind<2 && phase<2) {
			/* The later full snapshot supersedes the earlier edit. Compare
			 * all IDs and metadata to the actual decompressed server body. */
			e=ra_decode(body);struct mp_map_chunk* p=&e.payload.map_chunk;
			unsigned char raw[81920];uLongf n=sizeof(raw);
			assert(uncompress(raw,&n,p->compressed,p->compressed_length)==Z_OK && n==sizeof(raw));
			unsigned bad=0;for(int lx=0;lx<16;lx++)for(int lz=0;lz<16;lz++)for(int y=0;y<128;y++) {
				unsigned i=(lx*16+lz)*128+y;struct block_data b=world_get_block(&gstate.world,x+lx,y,z+lz);
				bad+=b.type!=raw[i] || b.metadata!=((raw[32768+i/2]>>(4*(i&1)))&15);
			}
			ra_check(!bad,"later full snapshot wins every cell");mp_event_destroy(&e);
		}
		ra_check(!s_r->deferred_edits && !s_r->stop_now && !s_r->forced_reconnects,"no orphan edit or reconnect");
		server_remote_destroy(&owner);
	}
	p54_order_run();
	printf("REMOTEABS failures=%u\n",ra_failures);return !!ra_failures;
}

/* Real socket/reader/pump control: identical captured Packet51 -> Packet54,
 * varying only whether the pump installs the body before the action arrives. */
static bool ra_wire_file(SOCKET peer, const char* name) {
	char path[512];snprintf(path,sizeof(path),"%s/%s.bin",getenv("REMOTEABS_FIXTURES"),name);
	FILE* f=fopen(path,"rb");assert(f);uint8_t b[4096];size_t n=fread(b,1,sizeof(b),f);
	assert(feof(f));fclose(f);return socket_write_fragmented(peer,b,n);
}
static void* ra_wire_peer(void* user) {
	struct order_wire_fixture* f=user;
	SOCKET peer=accept(f->listener,NULL,NULL);
	if(peer==INVALID_SOCKET)return NULL;
	if(!peer_login(peer) || !ra_wire_file(peer,"login") || !ra_wire_file(peer,"spawn")
	   || !ra_wire_file(peer,"position") || !wire_wait(&f->go))goto done;
	if(!wire_pre(peer,0,0,1) || !ra_wire_file(peer,"33-36"))goto done;
	atomic_store(&f->sent_all,true);
	if(!wire_wait(&f->go2) || !ra_wire_file(peer,"36"))goto done;
	atomic_store(&f->sent_all2,true);
	uint8_t b;while(socket_read_exact(peer,&b,1)){}
	f->ok=true;
done:
	closesocket(peer);closesocket(f->listener);return NULL;
}
static bool ra_body_received(struct server_remote_impl* r) {
	size_t i=wire_entry_locked(r,0,0);
	return i!=REMOTE_CHUNK_ENTRY_CAPACITY && r->chunks[i].state==REMOTE_CHUNK_RETAINED;
}
static bool ra_action_received(struct server_remote_impl* r) {
	for(size_t k=0;k<r->event_count;k++) {
		struct remote_event* e=&r->events[(r->event_head+k)%REMOTE_QUEUE_CAPACITY];
		if(e->kind==REMOTE_EVENT_PACKET && e->packet.type==MP_EVENT_NOTE_BLOCK)return true;
	}
	return false;
}
static int ra_wire_run(void) {
	setvbuf(stdout,NULL,_IONBF,0);
	for(unsigned warm=0;warm<2;warm++) {
		struct server_remote remote={0};assert(server_remote_init(&remote));
		uint16_t port;struct order_wire_fixture f={.listener=make_listener(&port)};
		atomic_init(&f.go,false);atomic_init(&f.go2,false);
		atomic_init(&f.sent_all,false);atomic_init(&f.sent_all2,false);
		struct thread t;assert(thread_create(&t,ra_wire_peer,&f,64));
		assert(server_remote_start(&remote,"127.0.0.1",port,"Cave"));
		assert(wait_for(&remote,order_login_drained,5000));
		struct server_remote_impl* r=remote.impl;
		atomic_store(&f.go,true);assert(wire_wait(&f.sent_all));
		assert(wire_wait_locked(r,ra_body_received));
		if(warm) {
			for(unsigned i=0;i<1000 && !world_find_chunk(&gstate.world,10,64,8);i++) {
				server_remote_pump(&remote);clin_update();thread_msleep(1);
			}
			assert(world_find_chunk(&gstate.world,10,64,8));
		} else assert(!world_find_chunk(&gstate.world,10,64,8));
		gstate.world_loaded=true;gstate.remote_terrain_hold=false;
		atomic_store(&f.go2,true);assert(wire_wait(&f.sent_all2));
		assert(wire_wait_locked(r,ra_action_received));
		for(unsigned i=0;i<100;i++) {server_remote_pump(&remote);clin_update();thread_msleep(1);}
		struct block_data b=world_get_block(&gstate.world,10,64,8),h=world_get_block(&gstate.world,11,64,8);
		printf("REMOTEABS WIRE warm=%u base=%u:%u head=%u:%u moving=%zu rx_action=%u\n",warm,b.type,b.metadata,h.type,h.metadata,client_piston_moving_count(),r->kind_counts[SR_KIND_RX_BLOCK_ACTION]);
		ra_check((b.metadata&8) && h.type==BLOCK_PISTON_MOVING && client_piston_moving_count()==1,"wire post-body action survives delayed install");
		ra_check(r->kind_counts[SR_KIND_RX_BLOCK_ACTION]==1,"wire action decoded/dispatched once");
		server_remote_cancel(&remote);thread_join(&t);assert(f.ok);server_remote_destroy(&remote);
	}
	printf("REMOTEABS WIRE failures=%u\n",ra_failures);return !!ra_failures;
}
