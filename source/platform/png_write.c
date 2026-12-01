/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* The game's PNG encoder on zlib (see png_write.h for why not lodepng). */

#include "png_write.h"

#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static voidpf zalloc_c(voidpf opaque, uInt items, uInt size) {
	(void)opaque;
	return size && items > (uInt)-1 / size ? NULL : malloc((size_t)items * size);
}
static void zfree_c(voidpf opaque, voidpf p) {
	(void)opaque;
	free(p);
}

static void put32(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

/* chunk at p: length, type, data (already in place at p + 8), crc */
static size_t chunk_close(uint8_t* p, const char type[4], uint32_t n) {
	put32(p, n);
	memcpy(p + 4, type, 4);
	put32(p + 8 + n, (uint32_t)crc32(crc32(0L, Z_NULL, 0), p + 4, n + 4));
	return 12u + n;
}

uint8_t* png_encode_rgba8(const uint8_t* rgba, unsigned w, unsigned h,
						  size_t* len, bool* oom) {
	bool oom_local = false;
	if(!oom)
		oom = &oom_local;
	*len = 0;
	if(!rgba || !w || !h || w > 0x7fffffffu / 4u)
		return NULL;
	const size_t row = 1u + (size_t)w * 4u, raw = row * h;
	if(raw / h != row || raw > (uLong)-1)
		return NULL;
	z_stream zs;
	memset(&zs, 0, sizeof(zs));
	zs.zalloc = zalloc_c;
	zs.zfree = zfree_c;
	if(deflateInit(&zs, Z_DEFAULT_COMPRESSION) != Z_OK) {
		*oom = true;
		return NULL;
	}
	size_t bound = deflateBound(&zs, (uLong)raw);
	uint8_t* out = bound <= (uInt)-1 ? malloc(8 + 25 + 12 + bound + 12) : NULL;
	uint8_t* line = malloc(row);
	if(!out || !line) {
		free(out);
		free(line);
		deflateEnd(&zs);
		*oom = true;
		return NULL;
	}
	static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
	memcpy(out, sig, 8);
	uint8_t* ihdr = out + 8;
	put32(ihdr + 8, w);
	put32(ihdr + 12, h);
	ihdr[16] = 8; /* bit depth */
	ihdr[17] = 6; /* RGBA */
	ihdr[18] = 0; /* deflate */
	ihdr[19] = 0; /* adaptive filtering; filter 0 on every row */
	ihdr[20] = 0; /* no interlace */
	size_t pos = 8 + chunk_close(ihdr, "IHDR", 13);
	uint8_t* idat = out + pos;
	zs.next_out = idat + 8;
	zs.avail_out = (uInt)bound;
	int r = Z_OK;
	for(unsigned y = 0; y < h && r == Z_OK; y++) {
		line[0] = 0;
		memcpy(line + 1, rgba + (size_t)y * w * 4u, (size_t)w * 4u);
		zs.next_in = line;
		zs.avail_in = (uInt)row;
		r = deflate(&zs, y + 1 == h ? Z_FINISH : Z_NO_FLUSH);
		if(y + 1 < h && r == Z_OK && zs.avail_in != 0)
			r = Z_BUF_ERROR; /* cannot happen with a deflateBound output */
	}
	bool ok = r == Z_STREAM_END;
	uint32_t n = (uint32_t)zs.total_out;
	deflateEnd(&zs);
	free(line);
	if(!ok) {
		free(out);
		*oom = true; /* a valid buffer has no other failure */
		return NULL;
	}
	pos += chunk_close(idat, "IDAT", n);
	pos += chunk_close(out + pos, "IEND", 0);
	*len = pos;
	return out;
}

/* Existence that tells "absent" (ENOENT) from "could not tell" (any other
 * error: I/O, out of memory, ...). */
enum pw_probe { PW_ABSENT, PW_PRESENT, PW_UNKNOWN };
static enum pw_probe pw_probe(const char* path) {
	struct stat st;
	errno = 0;
	if(stat(path, &st) == 0)
		return PW_PRESENT;
	return errno == ENOENT ? PW_ABSENT : PW_UNKNOWN;
}

/* Round 2/3 (Astra r1/r2): the original is never deleted before the new
 * file is in place, and nothing is ever renamed onto an existing or unknown
 * name (rename cannot replace on Windows or libfat).
 *   1 settle a stale <path>.bak: <path> present -> the .bak is older, drop
 *     it; <path> absent -> the .bak IS the original (interrupted swap),
 *     rename it back
 *   2 <path> -> <path>.bak   3 tmp -> <path>   4 remove <path>.bak
 * A failed 3 renames the .bak back. Any probe that cannot tell, or any
 * failure, stops at once: `tmp` is removed and everything else is left as
 * it is. A leftover <path>.bak (its own removal failed) is an older copy
 * beside the complete new file; the next replace drops it. */
bool png_replace_file(const char* tmp, const char* path) {
	size_t n = strlen(path);
	char* bak = malloc(n + 5);
	if(!bak) {
		remove(tmp);
		return false;
	}
	memcpy(bak, path, n);
	memcpy(bak + n, ".bak", 5);
	bool ok = false, moved = false;
	enum pw_probe b = pw_probe(bak), p = pw_probe(path);
	if(b == PW_UNKNOWN || p == PW_UNKNOWN)
		goto done;
	if(b == PW_PRESENT) {
		if(p == PW_PRESENT) {
			if(remove(bak) != 0)
				goto done;
		} else {
			if(rename(bak, path) != 0)
				goto done;
			p = PW_PRESENT;
		}
	}
	if(p == PW_PRESENT) {
		if(rename(path, bak) != 0)
			goto done;
		moved = true;
	}
	ok = rename(tmp, path) == 0;
	if(!ok && moved)
		(void)rename(bak, path); /* put the original back */
done:
	if(!ok)
		remove(tmp);
	else if(moved)
		(void)remove(bak); /* best effort: a leftover is an older copy */
	free(bak);
	return ok;
}

bool png_write_rgba8_file(const char* path, const uint8_t* rgba, unsigned w,
						  unsigned h, bool* oom) {
	if(!path)
		return false;
	size_t len = 0;
	uint8_t* png = png_encode_rgba8(rgba, w, h, &len, oom);
	if(!png)
		return false; /* nothing was opened: `path` is untouched */
	size_t plen = strlen(path);
	char* tmp = malloc(plen + 5);
	if(!tmp) {
		free(png);
		if(oom)
			*oom = true;
		return false;
	}
	memcpy(tmp, path, plen);
	memcpy(tmp + plen, ".tmp", 5);
	FILE* f = fopen(tmp, "wb");
	bool ok = f && fwrite(png, 1, len, f) == len;
	if(f) {
		ok = fflush(f) == 0 && ok;
		ok = fclose(f) == 0 && ok;
	}
	free(png);
	if(ok)
		ok = png_replace_file(tmp, path); /* removes tmp on failure */
	else
		remove(tmp);
	free(tmp);
	return ok;
}
