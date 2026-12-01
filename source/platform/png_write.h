/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* LODEPNG-ENCODER-SWEEP: the one PNG ENCODER the game uses (decoding stays
 * lodepng). lodepng's encoder is not safe when memory runs out: its deflate
 * bit writer drops bits when an allocation fails and still reports success
 * (lodepng.c WRITEBIT: "TODO: this ignores potential out of memory
 * errors"), so a damaged PNG is written as if it were fine, and its Huffman
 * builder uses an unchecked malloc (bpmnode_sort: a crash). This writer uses
 * zlib's deflate, which reports every allocation failure (Z_MEM_ERROR), and
 * its allocations go through malloc.
 *
 * Output: 8-bit RGBA, non-interlaced, filter 0 on every row, one IDAT, the
 * rows streamed into deflate (buffers: one row, zlib's state, and the
 * output, deflateBound of the raw size, allocated once). */

#ifndef PNG_WRITE_H
#define PNG_WRITE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* w x h RGBA8 -> PNG bytes in memory (caller frees). NULL on failure; for a
 * valid buffer that is only an allocation failure, and *oom (if non-NULL)
 * is then set. */
uint8_t* png_encode_rgba8(const uint8_t* rgba, unsigned w, unsigned h,
						  size_t* len, bool* oom);

/* Replace `path` with the complete, closed file `tmp` without ever losing
 * the original: an existing `path` is renamed to <path>.bak, `tmp` to
 * `path`, and on failure <path>.bak back (rename cannot replace a file on
 * Windows or libfat). On a failure `path` is as it was and `tmp` is
 * removed. Only if putting <path>.bak back fails as well (two failures in a
 * row) is the original left as <path>.bak: it is never deleted, and the
 * next replace of `path` renames it back first. A stale <path>.bak beside
 * `path` is an older copy and is dropped. True when `path` holds the new
 * file. */
bool png_replace_file(const char* tmp, const char* path);

/* Encode and write `path` safely: the PNG is encoded in memory, written to
 * "<path>.tmp", flushed and closed with every error checked, then put in
 * place with png_replace_file. On a failure an existing `path` is left
 * exactly as it was (or, after two failures in a row, kept as <path>.bak,
 * see above) and no temp is left. True when `path` now holds the complete
 * PNG. */
bool png_write_rgba8_file(const char* path, const uint8_t* rgba, unsigned w,
						  unsigned h, bool* oom);

#endif
