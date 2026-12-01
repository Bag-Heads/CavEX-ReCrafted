/* C15: bounded, read-only boundary-tag evidence. No allocation metadata. */
#ifndef MEM2_MEMDIAG_H
#define MEM2_MEMDIAG_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "../carve_observer.h"

#define MEMDIAG_EXTENTS 8u
#define MEMDIAG_LINE_SIZE 2048u
#define MEMDIAG_MAX_BLOCKS 18400u /* 4x the ~4,600-block tape peak. */
enum { MEMDIAG_NONE, MEMDIAG_OTHER, MEMDIAG_COLUMN, MEMDIAG_FAR,
	MEMDIAG_VIEW };
struct memdiag_extent {
	uint32_t offset, bytes, below_tag, below_bytes, above_tag, above_bytes;
};
/* C44 MEM2OWNER: who owns a carve block. Tenant ids 0..CARVE_TENANTS-1 are
 * enum carve_tenant (the existing mem2_tag values); the ids after them name
 * run-time callers the carve observer never tagged. They are diagnostic only:
 * they are never forwarded to the carve observer, so its census is unchanged. */
enum mem2_tenant_extra {
	MEM2_T_SECTION = CARVE_TENANTS, /* server_local section id/meta arrays */
	MEM2_T_SRV_TX,     /* server_world transaction arrays (chests/spawners/drops/actions) */
	MEM2_T_SRV_MISC,   /* server_world grow arrays, populate entries, light journal */
	MEM2_T_REGION,     /* region_archive buffers */
	MEM2_T_NBT,        /* cNBT pool */
	MEM2_T_DEATH_DROP, /* death_drop journal/recovery */
	MEM2_T_CLIENT,     /* client_interface (rpc table, relight) */
	MEM2_T_PORTAL,     /* portal_teleporter search */
	MEM2_T_PARTICLE,   /* particle array */
	MEM2_T_DL_EXTRA,   /* display-list side records */
	MEM2_T_MAP_FILL,   /* map_fill state */
	MEM2_T_SETTLE,     /* settle_observer state */
	MEM2_T_TELEMETRY,  /* hw_telemetry tables */
	MEM2_T_UI,         /* backdrop bake, achievements */
	MEM2_T_AUDIO,      /* music ring */
	MEM2_T_FX,         /* portal effect textures */
	MEM2_T_COUNT
};
/* A request with no tenant. Never stored in the map. */
#define MEM2_T_UNTAGGED 31u
/* Live-table slots: one per tenant, then the blocks no tag names. */
enum {
	MEMDIAG_SLOT_UNTAGGED = MEM2_T_COUNT, /* a carve block no caller tagged */
	MEMDIAG_SLOT_POOL_COLUMN, MEMDIAG_SLOT_POOL_FAR, MEMDIAG_SLOT_POOL_VIEW,
	MEMDIAG_SLOTS /* also "no neighbour" / "no request" */
};
_Static_assert(MEM2_T_COUNT < MEM2_T_UNTAGGED, "tenant ids must fit 5 bits");
_Static_assert(MEMDIAG_SLOTS < 256, "owner slots are stored in uint8_t");
static inline const char* memdiag_tenant_name(unsigned slot) {
	static const char* const names[] = {
		"other", "column", "view", "overlay", "private", "voxel", "far", "list",
		"populate", "residency", "texture", "slots", "mp_backing",
		"section", "srv_tx", "srv_misc", "region", "nbt", "death_drop", "client",
		"portal", "particle", "dl_extra", "map_fill", "settle", "telemetry",
		"ui", "audio", "fx", "untagged", "pool_column", "pool_far", "pool_view"};
	_Static_assert(sizeof names / sizeof *names == MEMDIAG_SLOTS
		&& CARVE_TENANTS == 13, "tenant name table out of step");
	return slot < MEMDIAG_SLOTS ? names[slot] : NULL;
}
/* The tenant of every live tagged carve block, keyed by its user pointer
 * (32-byte aligned on the carve, so the tenant rides in the low 5 bits).
 * Fixed static table, no allocation; every access under the mem2 lock.
 * Linear probing with backward-shift removal (no tombstones). Inserts past
 * MEMDIAG_MAP_LIMIT are refused and counted in `full`; such a block then
 * reports as untagged, and `full` says how many were refused. */
#define MEMDIAG_MAP_SLOTS 8192u
#define MEMDIAG_MAP_LIMIT (MEMDIAG_MAP_SLOTS / 4u * 3u)
struct memdiag_owner_map {
	uintptr_t key[MEMDIAG_MAP_SLOTS];
	uint32_t live, peak, full;
};
static inline uint32_t memdiag_map_home(uintptr_t p) {
	return ((uint32_t)(p >> 5) * 2654435761u) >> 19; /* 13 bits */
}
_Static_assert(MEMDIAG_MAP_SLOTS == 1u << 13, "home() returns 13 bits");
static inline int memdiag_map_find(const struct memdiag_owner_map* m, uintptr_t p) {
	uint32_t i = memdiag_map_home(p);
	for(uint32_t n = 0; n < MEMDIAG_MAP_SLOTS; n++) {
		if(!m->key[i]) return -1;
		if((m->key[i] & ~(uintptr_t)31u) == p) return (int)i;
		i = (i + 1u) & (MEMDIAG_MAP_SLOTS - 1u);
	}
	return -1;
}
static inline bool memdiag_map_insert(struct memdiag_owner_map* m, uintptr_t p,
	unsigned tenant) {
	if(!p || (p & 31u) || tenant >= MEM2_T_COUNT) return false;
	int at = memdiag_map_find(m, p);
	if(at >= 0) { /* a stale entry for a reused address: take the new tenant */
		m->key[at] = p | tenant;
		return true;
	}
	if(m->live >= MEMDIAG_MAP_LIMIT) { m->full++; return false; }
	uint32_t i = memdiag_map_home(p);
	while(m->key[i]) i = (i + 1u) & (MEMDIAG_MAP_SLOTS - 1u);
	m->key[i] = p | tenant;
	if(++m->live > m->peak) m->peak = m->live;
	return true;
}
static inline unsigned memdiag_map_lookup(const struct memdiag_owner_map* m,
	uintptr_t p) {
	int at = (p && !(p & 31u)) ? memdiag_map_find(m, p) : -1;
	return at < 0 ? MEMDIAG_SLOT_UNTAGGED : (unsigned)(m->key[at] & 31u);
}
static inline bool memdiag_map_remove(struct memdiag_owner_map* m, uintptr_t p) {
	int at = (p && !(p & 31u)) ? memdiag_map_find(m, p) : -1;
	if(at < 0) return false;
	uint32_t i = (uint32_t)at, j = i;
	for(;;) {
		j = (j + 1u) & (MEMDIAG_MAP_SLOTS - 1u);
		if(!m->key[j]) break;
		uint32_t k = memdiag_map_home(m->key[j] & ~(uintptr_t)31u);
		/* An entry whose home lies cyclically in (i, j] stays put. */
		if(i <= j ? (i < k && k <= j) : (i < k || k <= j)) continue;
		m->key[i] = m->key[j];
		i = j;
	}
	m->key[i] = 0;
	m->live--;
	return true;
}
struct memdiag_carve {
	uint64_t up_ms;
	uint32_t trigger, requested_bytes, tag, free_bytes, largest_bytes;
	uint32_t walk_us, prior_emit_us_max, skipped, extent_count, extent_total;
	uint32_t partial, blocks_walked;
	bool valid;
	struct memdiag_extent extents[MEMDIAG_EXTENTS];
	/* C44: filled only by memdiag_walk_tenants (tenants_valid). owner[i] =
	 * {below, above} slot of extents[i], MEMDIAG_SLOTS = no used neighbour;
	 * live = every used block walked, by slot (physical bytes); req_tenant =
	 * the refused request's slot (MEMDIAG_SLOTS for a low-water capture);
	 * map_* = the owner map's live/peak/refused-insert counts. */
	bool tenants_valid;
	uint8_t owner[MEMDIAG_EXTENTS][2];
	uint32_t req_tenant, map_live, map_peak, map_full;
	struct { uint32_t count, bytes; } live[MEMDIAG_SLOTS];
};
struct memdiag_rate {
	uint64_t started_ms, failure_ms;
	uint32_t skipped;
	bool started, failure_seen, armed;
};
/* 300-second warm-up from first active sample. Strict threshold crossings;
 * a pending snapshot is retained, and every refused capture is counted. */
static inline bool memdiag_due(struct memdiag_rate* r, bool active,
	uint64_t now, bool failure, uint32_t largest, bool pending) {
	if(!active) return false;
	if(!r->started) {
		r->started = r->armed = true;
		r->started_ms = now;
	}
	if(!failure) {
		if(largest > 3u * 1024u * 1024u) r->armed = true;
		if(now - r->started_ms < 300000u || !r->armed
		   || largest >= 1536u * 1024u) return false;
	} else if(r->failure_seen && now - r->failure_ms < 1000u) {
		r->skipped++;
		return false;
	}
	if(pending) { r->skipped++; return false; }
	if(failure) { r->failure_seen = true; r->failure_ms = now; }
	else r->armed = false;
	return true;
}

/* One bounded physical pass under mem2_lock; no validator/free-list pass.
 * Keep the K largest holes (ties retain the earlier hole). The
 * same bounds/back-tag guards as mem2_heap_free_extent_raw protect reads.
 * owner examines existing pool tables, never a ledger or an added header. */
/* C44: tenant (optional) names the owner slot of a used block from its
 * physical address; it runs once per used block (live table) and once per
 * retained neighbour. NULL = the pre-C44 walk exactly. */
static inline bool memdiag_walk_tenants(uintptr_t base, uintptr_t final,
	uintptr_t carve_base, struct memdiag_carve* out,
	uint32_t (*owner)(uintptr_t), uint32_t (*tenant)(uintptr_t)) {
	out->tenants_valid = false;
	if(tenant) {
		memset(out->live, 0, sizeof out->live);
		memset(out->owner, MEMDIAG_SLOTS, sizeof out->owner);
	}
	out->extent_count = out->extent_total = out->free_bytes = 0;
	out->largest_bytes = 0;
	out->partial = out->blocks_walked = 0;
	if(!base || (base & 3u) || base < carve_base || final < base
	   || ((final - base) & 3u)) return false;
	uint32_t prev_size = 0, prev_used = 0;
	for(uintptr_t p = base; p < final;) {
		if(out->blocks_walked == MEMDIAG_MAX_BLOCKS) {
			out->partial = 1;
			break;
		}
		out->blocks_walked++;
		if(final - p < 8u) return false;
		uint32_t front = ((const uint32_t*)p)[1], size = front & ~1u;
		if(size < 16u || (size & 3u) || size > final - p) return false;
		uintptr_t next = p + size;
		if(((const uint32_t*)next)[0] != front) return false;
		if(tenant && (front & 1u)) {
			uint32_t slot = tenant(p);
			if(slot < MEMDIAG_SLOTS) {
				out->live[slot].count++;
				out->live[slot].bytes += size;
			}
		}
		if(!(front & 1u)) {
			out->free_bytes += size;
			if(size > out->largest_bytes) out->largest_bytes = size;
			out->extent_total++;
			unsigned index = out->extent_count;
			if(index == MEMDIAG_EXTENTS) {
				index = 0;
				for(unsigned k = 1; k < MEMDIAG_EXTENTS; k++)
					if(out->extents[k].bytes < out->extents[index].bytes) index = k;
			}
			if(out->extent_count < MEMDIAG_EXTENTS
			   || size > out->extents[index].bytes) {
				if(out->extent_count < MEMDIAG_EXTENTS) out->extent_count++;
				struct memdiag_extent* e = &out->extents[index];
				memset(e, 0, sizeof *e);
				e->offset = (uint32_t)(p - carve_base); e->bytes = size;
				if(prev_used) {
					e->below_tag = MEMDIAG_OTHER;
					e->below_bytes = prev_size;
				}
				if(next < final) {
					if(final - next < 8u) return false;
					uint32_t above = ((const uint32_t*)next)[1];
					uint32_t n = above & ~1u;
					if(n < 16u || (n & 3u) || n > final - next) return false;
					if(above & 1u) {
						e->above_tag = MEMDIAG_OTHER;
						e->above_bytes = n;
					}
				}
			}
		}
		prev_size = size; prev_used = front & 1u; p = next;
	}
	/* Attribute only the retained neighbors, at most 2*K lookups. */
	if(owner) for(unsigned i = 0; i < out->extent_count; i++) {
		struct memdiag_extent* e = &out->extents[i];
		uintptr_t p = carve_base + e->offset;
		if(e->below_tag) e->below_tag = owner(p - e->below_bytes);
		if(e->above_tag) e->above_tag = owner(p + e->bytes);
	}
	if(tenant) {
		for(unsigned i = 0; i < out->extent_count; i++) {
			const struct memdiag_extent* e = &out->extents[i];
			uintptr_t p = carve_base + e->offset;
			if(e->below_bytes) out->owner[i][0] = (uint8_t)tenant(p - e->below_bytes);
			if(e->above_bytes) out->owner[i][1] = (uint8_t)tenant(p + e->bytes);
		}
		out->tenants_valid = true;
	}
	return true;
}
static inline bool memdiag_walk(uintptr_t base, uintptr_t final,
	uintptr_t carve_base, struct memdiag_carve* out,
	uint32_t (*owner)(uintptr_t)) {
	return memdiag_walk_tenants(base, final, carve_base, out, owner, NULL);
}
#endif
