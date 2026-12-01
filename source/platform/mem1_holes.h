/* MEM1HOLES: bounded, read-only physical walk of newlib's dlmalloc MEM1 heap
 * (devkitPPC libc: size word at +4, PREV_INUSE in bit 0, footer of a free
 * chunk at the next chunk's +0, top chunk last). Every free chunk below top
 * is a hole held open by the in-use chunks directly below and above it; their
 * chunk sizes are the owner fingerprint. No allocation, no added header, no
 * registry: owners are named offline from the requested-size table. */
#ifndef MEM1_HOLES_H
#define MEM1_HOLES_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define MEM1_HOLES_BIG 6u        /* largest holes kept, with neighbours */
#define MEM1_HOLES_PINS 6u       /* neighbour sizes emitted per side */
#define MEM1_HOLES_TABLE 32u     /* distinct neighbour sizes tracked per side */
#define MEM1_HOLES_MAX_CHUNKS 65536u /* same bound as the bin probe */
#define MEM1_HOLES_LINE_SIZE 1664u /* C27: +128 for the appended "filebuf" field */
enum { MEM1_HOLES_COMPLETE, MEM1_HOLES_CAPPED, MEM1_HOLES_FENCEPOST };
enum { MEM1_SIZE_CHUNK_SHELL, MEM1_SIZE_FAR_SKIN, MEM1_SIZE_PUBLICATION,
	MEM1_SIZE_REGION_OFFSETS, MEM1_SIZE_REGION_OCCUPIED,
	MEM1_SIZE_ENTITY_SECTION, MEM1_SIZES };
struct mem1_hole { uint32_t addr, bytes, below_bytes, above_bytes; };
struct mem1_pin { uint32_t bytes, holes, hole_bytes; };
struct mem1_holes {
	uint32_t chunks, used_chunks, used_bytes, free_chunks, free_bytes;
	uint32_t top_addr, top_bytes, below_top_addr, below_top_bytes;
	uint32_t partial, big_count, above_count, below_count;
	uint32_t above_other[2], below_other[2]; /* holes, bytes beyond the table */
	struct mem1_hole big[MEM1_HOLES_BIG];
	struct mem1_pin above[MEM1_HOLES_TABLE], below[MEM1_HOLES_TABLE];
};

static inline void mem1_holes_pin(struct mem1_pin* t, uint32_t* count,
	uint32_t other[2], uint32_t neighbour, uint32_t hole) {
	for(uint32_t i = 0; i < *count; i++)
		if(t[i].bytes == neighbour) {
			t[i].holes++; t[i].hole_bytes += hole;
			return;
		}
	if(*count == MEM1_HOLES_TABLE) { other[0]++; other[1] += hole; return; }
	t[*count].bytes = neighbour; t[*count].holes = 1; t[*count].hole_bytes = hole;
	(*count)++;
}

/* first: the first chunk (sbrk base after dlmalloc's front alignment); top:
 * av[2]. Every read is checked to lie in [lo, hi). Returns false (row emits
 * valid 0) on any structural mismatch; a fencepost before top (non-contiguous
 * sbrk) or the chunk cap ends the walk early with partial set. Caller holds
 * the malloc lock. dlmalloc never leaves two adjacent free chunks, so that
 * layout fails closed too. Holes adjacent to top cannot exist (free merges
 * into top), so above_bytes 0 only marks an unexpected layout. */
static inline bool mem1_holes_walk(uintptr_t first, uintptr_t top,
	uintptr_t lo, uintptr_t hi, uint32_t max_chunks, struct mem1_holes* out) {
	memset(out, 0, sizeof *out);
	if(!first || (first & 7u) || first < lo || top < first || (top & 7u)
	   || top >= hi || hi - top < 8u) return false;
	out->top_addr = (uint32_t)top;
	out->top_bytes = ((const uint32_t*)top)[1] & ~3u;
	if((out->top_bytes & 7u) || out->top_bytes > hi - top) return false;
	uintptr_t p = first, prev = 0;
	uint32_t prev_size = 0;
	bool prev_free = false;
	while(p < top) {
		if(out->chunks == max_chunks) { out->partial = MEM1_HOLES_CAPPED; return true; }
		uint32_t size = ((const uint32_t*)p)[1] & ~3u;
		if(size == 4u) { out->partial = MEM1_HOLES_FENCEPOST; return true; }
		if(size < 16u || (size & 7u) || size > top - p) return false;
		uintptr_t next = p + size;
		uint32_t next_head = ((const uint32_t*)next)[1];
		out->chunks++;
		if(next_head & 1u) {
			out->used_chunks++; out->used_bytes += size;
		} else {
			if(((const uint32_t*)next)[0] != size || prev_free) return false; /* footer, coalesced */
			out->free_chunks++; out->free_bytes += size;
			uint32_t above = next < top ? next_head & ~3u : 0u;
			mem1_holes_pin(out->below, &out->below_count, out->below_other,
				prev_size, size);
			mem1_holes_pin(out->above, &out->above_count, out->above_other,
				above, size);
			uint32_t index = out->big_count;
			if(index == MEM1_HOLES_BIG) {
				index = 0;
				for(uint32_t k = 1; k < MEM1_HOLES_BIG; k++)
					if(out->big[k].bytes < out->big[index].bytes) index = k;
			}
			if(out->big_count < MEM1_HOLES_BIG || size > out->big[index].bytes) {
				if(out->big_count < MEM1_HOLES_BIG) out->big_count++;
				out->big[index] = (struct mem1_hole){(uint32_t)p, size, prev_size, above};
			}
		}
		prev = p; prev_size = size; prev_free = !(next_head & 1u); p = next;
	}
	if(p != top) return false;
	out->below_top_addr = (uint32_t)prev;
	out->below_top_bytes = prev ? prev_size : 0u;
	return true;
}
#endif
