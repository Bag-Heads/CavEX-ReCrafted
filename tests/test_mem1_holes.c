/* GPL-3.0-or-later. MEM1HOLES: the dlmalloc physical walk on synthetic heaps
 * laid out exactly as newlib writes them (size word at +4 with PREV_INUSE in
 * bit 0, free footer in the next chunk's +0, top last). */
#include "platform/mem1_holes.h"
#include <assert.h>
#include <stdio.h>

static uint64_t heap_words[(1u << 20) / 8u];
#define W ((uint32_t*)heap_words)

/* Lays out chunks (bytes, used) from offset 0, then a top chunk of top_bytes.
 * Returns the top chunk's byte offset. */
static uint32_t build(const uint32_t (*spec)[2], unsigned n, uint32_t top_bytes) {
	uint32_t off = 0, prev_used = 1;
	for(unsigned i = 0; i < n; i++) {
		W[off / 4 + 1] = spec[i][0] | prev_used;
		if(!spec[i][1]) W[(off + spec[i][0]) / 4] = spec[i][0]; /* footer */
		prev_used = spec[i][1];
		off += spec[i][0];
	}
	W[off / 4 + 1] = top_bytes | prev_used;
	return off;
}

int main(void) {
	uintptr_t base = (uintptr_t)heap_words, hi = base + sizeof heap_words;
	struct mem1_holes h;
	/* used 32 | hole 64 | used 48 | hole 128 | used 48 | used 4096 | hole 24 | used 32 | top */
	static const uint32_t a[][2] = {{32,1},{64,0},{48,1},{128,0},{48,1},{4096,1},{24,0},{32,1}};
	uint32_t top = build(a, 8, 1000);
	assert(mem1_holes_walk(base, base + top, base, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	assert(h.partial == MEM1_HOLES_COMPLETE && h.chunks == 8);
	assert(h.used_chunks == 5 && h.used_bytes == 32 + 48 + 48 + 4096 + 32);
	assert(h.free_chunks == 3 && h.free_bytes == 64 + 128 + 24);
	assert(h.top_addr == (uint32_t)(base + top) && h.top_bytes == 1000);
	assert(h.below_top_bytes == 32 && h.below_top_addr == (uint32_t)(base + top - 32));
	assert(h.big_count == 3);
	assert(h.big[1].bytes == 128 && h.big[1].below_bytes == 48 && h.big[1].above_bytes == 48);
	assert(h.big[0].addr == (uint32_t)(base + 32) && h.big[0].below_bytes == 32);
	/* Holes 64 and 128 both have a 48 above; 64/128/24 have 32/48/4096 below. */
	assert(h.below_count == 3 && h.above_count == 2);
	assert(h.above[0].bytes == 48 && h.above[0].holes == 2 && h.above[0].hole_bytes == 64 + 128);
	assert(h.above[1].bytes == 32 && h.above[1].hole_bytes == 24);
	assert(h.below[2].bytes == 4096 && h.below[2].hole_bytes == 24);
	puts("ok   walk: counts, neighbours, top, below-top");

	/* More holes than MEM1_HOLES_BIG: the largest are kept wherever they lie. */
	static uint32_t many[2 * 10][2];
	for(unsigned i = 0; i < 10; i++) {
		many[2 * i][0] = 32; many[2 * i][1] = 1;
		many[2 * i + 1][0] = i == 8 ? 2048u : 64u + 8u * i; many[2 * i + 1][1] = 0;
	}
	top = build((const uint32_t (*)[2])many, 20, 64);
	assert(mem1_holes_walk(base, base + top, base, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	uint32_t biggest = 0, smallest = ~0u;
	for(unsigned i = 0; i < h.big_count; i++) {
		if(h.big[i].bytes > biggest) biggest = h.big[i].bytes;
		if(h.big[i].bytes < smallest) smallest = h.big[i].bytes;
	}
	assert(h.big_count == MEM1_HOLES_BIG && biggest == 2048 && smallest == 64 + 8 * 4);
	puts("ok   walk: K largest holes retained");

	/* Distinct neighbour sizes beyond the table go to *_other, never dropped. */
	static uint32_t wide[2 * (MEM1_HOLES_TABLE + 3)][2];
	for(unsigned i = 0; i < MEM1_HOLES_TABLE + 3; i++) {
		wide[2 * i][0] = 16 + 8 * i; wide[2 * i][1] = 1;
		wide[2 * i + 1][0] = 32; wide[2 * i + 1][1] = 0;
	}
	top = build((const uint32_t (*)[2])wide, 2 * (MEM1_HOLES_TABLE + 3), 64);
	assert(mem1_holes_walk(base, base + top, base, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	assert(h.below_count == MEM1_HOLES_TABLE && h.below_other[0] == 3 && h.below_other[1] == 96);
	puts("ok   walk: table overflow counted");

	/* Bounds and structure: every malformed layout fails closed. */
	top = build(a, 8, 1000);
	assert(mem1_holes_walk(base, base + top, base, hi, 4, &h)
	       && h.partial == MEM1_HOLES_CAPPED && h.chunks == 4);
	W[(32 + 64) / 4] = 63; /* the 64-byte hole's footer is wrong */
	assert(!mem1_holes_walk(base, base + top, base, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	top = build(a, 8, 1000);
	W[1] = 36 | 1; /* size not a multiple of 8 */
	assert(!mem1_holes_walk(base, base + top, base, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	top = build(a, 8, 1000);
	W[1] = 8 | 1; /* below MINSIZE, not a fencepost */
	assert(!mem1_holes_walk(base, base + top, base, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	top = build(a, 8, 1000);
	W[1] = (top + 64) | 1; /* runs past top */
	assert(!mem1_holes_walk(base, base + top, base, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	top = build(a, 8, 1000);
	assert(!mem1_holes_walk(base + 4, base + top, base, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	assert(!mem1_holes_walk(base, base + top, base + 8, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	assert(!mem1_holes_walk(base, base + top, base, base + top + 4, MEM1_HOLES_MAX_CHUNKS, &h));
	assert(!mem1_holes_walk(base, base + top - 8, base, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	static const uint32_t adj[][2] = {{32,1},{64,0},{48,0},{32,1}};
	top = build(adj, 4, 1000); /* two adjacent free chunks: never coalesced */
	assert(!mem1_holes_walk(base, base + top, base, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	top = build(a, 8, 1000);
	W[top / 4 + 1] = 1004 | 1; /* top size not a multiple of 8 */
	assert(!mem1_holes_walk(base, base + top, base, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	W[top / 4 + 1] = (uint32_t)(sizeof heap_words - top + 8) | 1; /* top past hi */
	assert(!mem1_holes_walk(base, base + top, base, hi, MEM1_HOLES_MAX_CHUNKS, &h));
	puts("ok   walk: malformed layouts fail closed");

	/* A fencepost (size 4, non-contiguous sbrk) ends the walk as partial. */
	top = build(a, 8, 1000);
	W[(32 + 64 + 48) / 4 + 1] = 4 | 1;
	assert(mem1_holes_walk(base, base + top, base, hi, MEM1_HOLES_MAX_CHUNKS, &h)
	       && h.partial == MEM1_HOLES_FENCEPOST && h.chunks == 3);
	puts("ok   walk: fencepost ends walk as partial");
	return 0;
}
