#ifndef CAVEWII_STAGE_RELOAD_GUARD_H
#define CAVEWII_STAGE_RELOAD_GUARD_H

#include "sha256.h"
#include <string.h>

/* Bounds first: never inspect a staged byte after IOS takes ownership of it.
 * Both tops are exclusive. Subtraction also rejects a wrapping base+total. */
static inline const char* cw_stage_reload_range_reason(
	uintptr_t base, size_t total, uintptr_t arena_hi, uintptr_t ios_hi) {
	if(base < 0x90000000u || !total || arena_hi > 0x94000000u ||
	   ios_hi > 0x94000000u || base >= arena_hi || base >= ios_hi ||
	   total > arena_hi - base || total > ios_hi - base)
		return "reload_mem2_boundary";
	return NULL;
}

/* Include the entire image, not just the header: the stub copies every
 * section from it. Sizes and the expected digest stay on the MEM1 stack. */
static inline void cw_stage_reload_digest(
	const void* ctx, size_t ctx_bytes, const void* image, size_t image_bytes,
	const void* stub, size_t stub_bytes, uint8_t digest[CW_SHA256_DIGEST_LENGTH]) {
	cw_sha256_ctx hash;
	cw_sha256_init(&hash);
	cw_sha256_update(&hash, ctx, ctx_bytes);
	cw_sha256_update(&hash, image, image_bytes);
	cw_sha256_update(&hash, stub, stub_bytes);
	cw_sha256_final(&hash, digest);
}

#endif
