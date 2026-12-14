/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* In-game Beta importer, part A2: a streaming zip reader on the game's zlib
 * and the texture half of tools/pack_helper core._prepare for a b1.7.3
 * client jar.
 *
 * What the helper writes for a real (1x) b1.7.3.jar, and what this writes:
 *   - each of the 57 client-jar textures at its canonical size: the helper's
 *     convert_image passes those bytes through untouched after a decode
 *     check, so these are copied byte for byte (gui/container.png lands as
 *     gui/chest.png, helper source_names);
 *   - gui_2.png  = compose_gui2(bundled gui_2.png, gui/gui.png, gui/icons.png)
 *   - anim.png   = compose_anim(beta-base anim.png, terrain.png)
 *     both via tex_beta_compose.c (pixel-identical to the helper, proven by
 *     test_tex_beta_compose), encoded with zlib (png_encode_rgba8): decoded RGBA equals the
 *     helper's; the PNG bytes differ only by encoder (Pillow vs zlib);
 *   - pointer.png = the bundled Beta pointer (assets/pointer.png is a byte
 *     copy of packs/beta-base/pointer.png).
 *
 * Deliberate scope limit: a texture that is not its canonical size (an HD or
 * modded jar) is refused with a message pointing at the PC Pack Helper,
 * which does the 2x/4x/8x reductions. An unmodified b1.7.3.jar is all 1x.
 *
 * Memory: the central directory (bounded, ~70 KB for the real jar), one
 * 16 KB input + 16 KB output buffer and zlib's ~44 KB inflate state while an
 * entry streams; then one PNG decode (<= 256 KiB) at a time to validate. */

#include "../util.h"
#include "beta_import_internal.h"
#include "png_write.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "../lodepng/lodepng.h"
#include "tex_beta_compose.h"
#include "texture_decode.h"

/* ---- the 57 client-jar textures (conversion_map.json, map 1.7.0) -------- */

const struct bi_texture bi_textures[BI_TEXTURE_COUNT] = {
	{"armor/chain_1.png", {"armor/chain_1.png", NULL}, 64, 32},
	{"armor/chain_2.png", {"armor/chain_2.png", NULL}, 64, 32},
	{"armor/cloth_1.png", {"armor/cloth_1.png", NULL}, 64, 32},
	{"armor/cloth_2.png", {"armor/cloth_2.png", NULL}, 64, 32},
	{"armor/diamond_1.png", {"armor/diamond_1.png", NULL}, 64, 32},
	{"armor/diamond_2.png", {"armor/diamond_2.png", NULL}, 64, 32},
	{"armor/gold_1.png", {"armor/gold_1.png", NULL}, 64, 32},
	{"armor/gold_2.png", {"armor/gold_2.png", NULL}, 64, 32},
	{"armor/iron_1.png", {"armor/iron_1.png", NULL}, 64, 32},
	{"armor/iron_2.png", {"armor/iron_2.png", NULL}, 64, 32},
	{"art/kz.png", {"art/kz.png", NULL}, 256, 256},
	{"environment/clouds.png", {"environment/clouds.png", NULL}, 256, 256},
	{"environment/rain.png", {"environment/rain.png", NULL}, 64, 256},
	{"environment/snow.png", {"environment/snow.png", NULL}, 64, 256},
	{"font/default.png", {"font/default.png", NULL}, 128, 128},
	{"gui/chest.png", {"gui/container.png", "gui/chest.png"}, 256, 256},
	{"gui/crafting.png", {"gui/crafting.png", NULL}, 256, 256},
	{"gui/furnace.png", {"gui/furnace.png", NULL}, 256, 256},
	{"gui/gui.png", {"gui/gui.png", NULL}, 256, 256},
	{"gui/icons.png", {"gui/icons.png", NULL}, 256, 256},
	{"gui/inventory.png", {"gui/inventory.png", NULL}, 256, 256},
	{"gui/items.png", {"gui/items.png", NULL}, 256, 256},
	{"gui/trap.png", {"gui/trap.png", NULL}, 256, 256},
	{"item/arrows.png", {"item/arrows.png", NULL}, 32, 32},
	/* Beta RenderBoat.func_157_a; TexturedQuad's 64x32 UV normalization. */
	{"item/boat.png", {"item/boat.png", NULL}, 64, 32},
	{"item/cart.png", {"item/cart.png", NULL}, 64, 32},
	{"misc/dial.png", {"misc/dial.png", NULL}, 16, 16},
	{"misc/foliagecolor.png", {"misc/foliagecolor.png", NULL}, 256, 256},
	{"misc/grasscolor.png", {"misc/grasscolor.png", NULL}, 256, 256},
	{"misc/mapbg.png", {"misc/mapbg.png", NULL}, 64, 64},
	{"misc/mapicons.png", {"misc/mapicons.png", NULL}, 32, 32},
	/* PARITY-HANDSON: GuiIngame.renderPumpkinBlur's sheet (owned jar: 256x256) */
	{"misc/pumpkinblur.png", {"misc/pumpkinblur.png", NULL}, 256, 256},
	{"misc/shadow.png", {"misc/shadow.png", NULL}, 64, 64},
	{"misc/water.png", {"misc/water.png", NULL}, 16, 16},
	{"mob/char.png", {"mob/char.png", NULL}, 64, 32},
	{"mob/chicken.png", {"mob/chicken.png", NULL}, 64, 32},
	{"mob/cow.png", {"mob/cow.png", NULL}, 64, 32},
	{"mob/creeper.png", {"mob/creeper.png", NULL}, 64, 32},
	{"mob/ghast.png", {"mob/ghast.png", NULL}, 64, 32},
	{"mob/ghast_fire.png", {"mob/ghast_fire.png", NULL}, 64, 32},
	{"mob/pig.png", {"mob/pig.png", NULL}, 64, 32},
	{"mob/pigzombie.png", {"mob/pigzombie.png", NULL}, 64, 32},
	{"mob/sheep.png", {"mob/sheep.png", NULL}, 64, 32},
	{"mob/sheep_fur.png", {"mob/sheep_fur.png", NULL}, 64, 32},
	{"mob/skeleton.png", {"mob/skeleton.png", NULL}, 64, 32},
	{"mob/slime.png", {"mob/slime.png", NULL}, 64, 32},
	{"mob/spider.png", {"mob/spider.png", NULL}, 64, 32},
	{"mob/spider_eyes.png", {"mob/spider_eyes.png", NULL}, 64, 32},
	{"mob/squid.png", {"mob/squid.png", NULL}, 64, 32},
	{"mob/wolf.png", {"mob/wolf.png", NULL}, 64, 32},
	{"mob/wolf_angry.png", {"mob/wolf_angry.png", NULL}, 64, 32},
	{"mob/wolf_tame.png", {"mob/wolf_tame.png", NULL}, 64, 32},
	{"mob/zombie.png", {"mob/zombie.png", NULL}, 64, 32},
	{"particles.png", {"particles.png", NULL}, 128, 128},
	{"terrain.png", {"terrain.png", NULL}, 256, 256},
	{"terrain/moon.png", {"terrain/moon.png", NULL}, 32, 32},
	{"terrain/sun.png", {"terrain/sun.png", NULL}, 32, 32},
};

/* ---- zip reader ---------------------------------------------------------- */

#define ZIP_EOCD_SIG 0x06054b50u
#define ZIP_CDH_SIG 0x02014b50u
#define ZIP_LFH_SIG 0x04034b50u
#define ZIP_MAX_CD (4u << 20)	   /* central directory bytes */
#define ZIP_MAX_ENTRY (32u << 20)  /* helper limits.file_bytes */
#define ZIP_MAX_RATIO 200u		   /* helper limits.ratio */
#define ZIP_CHUNK 16384u

struct bi_zip {
	FILE* f;
	long file_size;
	uint8_t* cd;	  /* central directory bytes */
	uint32_t* offs;	  /* entry i starts at cd + offs[i] */
	size_t count;
};

static uint16_t rd16(const uint8_t* p) {
	return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t rd32(const uint8_t* p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
		| ((uint32_t)p[3] << 24);
}

const char* bi_zip_err_str(enum bi_zip_err e) {
	switch(e) {
		case BI_ZIP_OK: return "ok";
		case BI_ZIP_IO: return "the file could not be read";
		case BI_ZIP_NOT_ZIP: return "it is not a jar/zip file";
		case BI_ZIP_ZIP64: return "it uses a zip format Beta jars never use";
		case BI_ZIP_BAD_CD: return "its file list is damaged";
		case BI_ZIP_TOO_BIG: return "an entry is too large";
		case BI_ZIP_ENCRYPTED: return "it is encrypted";
		case BI_ZIP_METHOD: return "it uses an unsupported compression";
		case BI_ZIP_BAD_LOCAL: return "an entry header is damaged";
		case BI_ZIP_CORRUPT: return "it is damaged (checksum mismatch)";
		case BI_ZIP_SINK:
			return storage_message("the SD card write failed",
								   "the USB drive write failed");
		case BI_ZIP_CANCELLED: return "cancelled";
	}
	return "unknown error";
}

void bi_zip_close(bi_zip* z) {
	if(!z)
		return;
	if(z->f)
		fclose(z->f);
	free(z->cd);
	free(z->offs);
	free(z);
}

enum bi_zip_err bi_zip_open(const char* path, bi_zip** out) {
	*out = NULL;
	bi_zip* z = calloc(1, sizeof(*z));
	if(!z)
		return BI_ZIP_IO;
	enum bi_zip_err err = BI_ZIP_IO;
	z->f = fopen(path, "rb");
	if(!z->f || fseek(z->f, 0, SEEK_END) != 0)
		goto fail;
	z->file_size = ftell(z->f);
	if(z->file_size < 22) {
		err = BI_ZIP_NOT_ZIP;
		goto fail;
	}
	/* EOCD: last 22 bytes + up to 64 KB comment. */
	long tail = z->file_size < 22 + 65535 ? z->file_size : 22 + 65535;
	uint8_t* buf = malloc((size_t)tail);
	if(!buf)
		goto fail;
	if(fseek(z->f, z->file_size - tail, SEEK_SET) != 0
	   || fread(buf, 1, (size_t)tail, z->f) != (size_t)tail) {
		free(buf);
		goto fail;
	}
	long eocd = -1;
	for(long i = tail - 22; i >= 0; i--) {
		if(rd32(buf + i) == ZIP_EOCD_SIG
		   && i + 22 + rd16(buf + i + 20) == tail) {
			eocd = i;
			break;
		}
	}
	if(eocd < 0) {
		free(buf);
		err = BI_ZIP_NOT_ZIP;
		goto fail;
	}
	const uint8_t* e = buf + eocd;
	uint16_t disk = rd16(e + 4), cd_disk = rd16(e + 6);
	uint16_t n_disk = rd16(e + 8), n_total = rd16(e + 10);
	uint32_t cd_size = rd32(e + 12), cd_off = rd32(e + 16);
	free(buf);
	if(disk || cd_disk || n_disk != n_total || n_total == 0xFFFF
	   || cd_size == 0xFFFFFFFFu || cd_off == 0xFFFFFFFFu) {
		err = BI_ZIP_ZIP64;
		goto fail;
	}
	if(cd_size > ZIP_MAX_CD) {
		err = BI_ZIP_TOO_BIG;
		goto fail;
	}
	uint64_t file_sz = z->file_size > 0 ? (uint64_t)z->file_size : 0u;
	if(file_sz < 22u || (uint64_t)cd_off > (uint64_t)LONG_MAX
	   || (uint64_t)cd_off + (uint64_t)cd_size > file_sz - 22u) {
		err = BI_ZIP_BAD_CD;
		goto fail;
	}
	z->cd = malloc(cd_size ? cd_size : 1);
	z->offs = malloc(sizeof(uint32_t) * (n_total ? n_total : 1));
	if(!z->cd || !z->offs)
		goto fail;
	if(fseek(z->f, (long)cd_off, SEEK_SET) != 0
	   || fread(z->cd, 1, cd_size, z->f) != cd_size)
		goto fail;
	uint32_t pos = 0;
	for(size_t i = 0; i < n_total; i++) {
		if(pos + 46 > cd_size || rd32(z->cd + pos) != ZIP_CDH_SIG) {
			err = BI_ZIP_BAD_CD;
			goto fail;
		}
		uint32_t len = 46u + rd16(z->cd + pos + 28) + rd16(z->cd + pos + 30)
			+ rd16(z->cd + pos + 32);
		if(pos + len > cd_size) {
			err = BI_ZIP_BAD_CD;
			goto fail;
		}
		z->offs[i] = pos;
		pos += len;
	}
	z->count = n_total;
	*out = z;
	return BI_ZIP_OK;
fail:
	bi_zip_close(z);
	return err;
}

size_t bi_zip_count(const bi_zip* z) {
	return z ? z->count : 0;
}

bool bi_zip_entry_at(const bi_zip* z, size_t i, bi_zip_entry* out) {
	if(!z || i >= z->count)
		return false;
	const uint8_t* h = z->cd + z->offs[i];
	uint16_t name_len = rd16(h + 28);
	memset(out, 0, sizeof(*out));
	out->flags = rd16(h + 8);
	out->method = rd16(h + 10);
	out->crc = rd32(h + 16);
	out->csize = rd32(h + 20);
	out->usize = rd32(h + 24);
	out->local_offset = rd32(h + 42);
	size_t n = name_len < sizeof(out->name) - 1 ? name_len : sizeof(out->name) - 1;
	memcpy(out->name, h + 46, n);
	out->name[n] = '\0';
	/* A name that does not fit or embeds NUL can never match a texture. */
	if(name_len >= sizeof(out->name) || strlen(out->name) != name_len)
		out->name[0] = '\0';
	return true;
}

enum bi_zip_err bi_zip_extract(bi_zip* z, const bi_zip_entry* e,
							   bi_zip_sink sink, void* user,
							   const bool* cancel) {
	if(e->flags & 1u)
		return BI_ZIP_ENCRYPTED;
	if(e->method != 0 && e->method != 8)
		return BI_ZIP_METHOD;
	if(e->usize > ZIP_MAX_ENTRY)
		return BI_ZIP_TOO_BIG;
	if(e->csize == 0 ? e->usize != 0
					 : e->usize / ZIP_MAX_RATIO > e->csize)
		return BI_ZIP_TOO_BIG; /* helper "compression_bomb" */
	/* The input ceiling (BLUR-TOPUP r5; Astra r3 + r4). Compressed bytes are
	 * read and inflated before the size/CRC check can refuse anything, so
	 * the amount is bounded up front by ABSOLUTE limits only:
	 * - ZIP_MAX_ENTRY, the per-entry maximum this reader already applies to
	 *   the uncompressed size (helper limits.file_bytes); and
	 * - the archive's own size: an entry can't hold more bytes than the file.
	 * Deliberately NOT a csize-to-usize ratio. Round 4 tried
	 * usize + usize/8 + 1024 and it refused legitimate entries: deflate has
	 * no upper bound on its output (every flush adds a valid block; Astra
	 * measured 512 bytes -> 3,586 with sync flushes), so odd zip tools in
	 * player-made packs could trip it. The worst case is therefore a 32 MB
	 * read, on the import's worker thread with cancel; the one read that
	 * runs on the main thread (bi_jar_read_texture_rgba) has its own 1 MB
	 * cap. */
	if(e->csize > ZIP_MAX_ENTRY)
		return BI_ZIP_TOO_BIG;
	uint64_t file_sz = z->file_size > 0 ? (uint64_t)z->file_size : 0u;
	if((uint64_t)e->csize > file_sz)
		return BI_ZIP_BAD_LOCAL;
	if(e->method == 0 && e->csize != e->usize)
		return BI_ZIP_CORRUPT;

	if((uint64_t)e->local_offset > (uint64_t)LONG_MAX
	   || (uint64_t)e->local_offset + 30u > file_sz)
		return BI_ZIP_BAD_LOCAL;
	uint8_t lfh[30];
	if(fseek(z->f, (long)e->local_offset, SEEK_SET) != 0
	   || fread(lfh, 1, 30, z->f) != 30)
		return BI_ZIP_IO;
	if(rd32(lfh) != ZIP_LFH_SIG || rd16(lfh + 8) != e->method)
		return BI_ZIP_BAD_LOCAL;
	uint64_t data = (uint64_t)e->local_offset + 30u + (uint64_t)rd16(lfh + 26)
					+ (uint64_t)rd16(lfh + 28);
	if(data > (uint64_t)LONG_MAX || data + (uint64_t)e->csize > file_sz)
		return BI_ZIP_BAD_LOCAL;
	if(fseek(z->f, (long)data, SEEK_SET) != 0)
		return BI_ZIP_IO;

	enum bi_zip_err err = BI_ZIP_OK;
	uint8_t* in = malloc(ZIP_CHUNK);
	uint8_t* outb = malloc(ZIP_CHUNK);
	z_stream zs;
	memset(&zs, 0, sizeof(zs));
	bool inflating = false;
	if(!in || !outb) {
		err = BI_ZIP_IO;
		goto done;
	}
	if(e->method == 8) {
		if(inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
			err = BI_ZIP_IO;
			goto done;
		}
		inflating = true;
	}
	uint32_t remaining = e->csize, produced = 0;
	uLong crc = crc32(0L, Z_NULL, 0);
	bool stream_end = e->method == 0;
	while(remaining > 0 || (e->method == 8 && !stream_end)) {
		if(cancel && __atomic_load_n(cancel, __ATOMIC_ACQUIRE)) {
			err = BI_ZIP_CANCELLED;
			goto done;
		}
		uint32_t want = remaining < ZIP_CHUNK ? remaining : ZIP_CHUNK;
		if(want && fread(in, 1, want, z->f) != want) {
			err = BI_ZIP_IO;
			goto done;
		}
		remaining -= want;
		if(e->method == 0) {
			produced += want;
			crc = crc32(crc, in, want);
			if(!sink(user, in, want)) {
				err = BI_ZIP_SINK;
				goto done;
			}
			continue;
		}
		zs.next_in = in;
		zs.avail_in = want;
		do {
			zs.next_out = outb;
			zs.avail_out = ZIP_CHUNK;
			int r = inflate(&zs, Z_NO_FLUSH);
			if(r != Z_OK && r != Z_STREAM_END && r != Z_BUF_ERROR) {
				err = BI_ZIP_CORRUPT;
				goto done;
			}
			size_t got = ZIP_CHUNK - zs.avail_out;
			if(got) {
				if(produced + got > e->usize) {
					err = BI_ZIP_CORRUPT;
					goto done;
				}
				produced += (uint32_t)got;
				crc = crc32(crc, outb, (uInt)got);
				if(!sink(user, outb, got)) {
					err = BI_ZIP_SINK;
					goto done;
				}
			}
			if(r == Z_STREAM_END) {
				stream_end = true;
				break;
			}
			if(r == Z_BUF_ERROR && got == 0)
				break; /* needs more input */
		} while(zs.avail_in > 0 || zs.avail_out == 0);
		if(!stream_end && remaining == 0) {
			err = BI_ZIP_CORRUPT; /* compressed data ran out early */
			goto done;
		}
	}
	if(produced != e->usize || (uint32_t)crc != e->crc)
		err = BI_ZIP_CORRUPT;
done:
	if(inflating)
		inflateEnd(&zs);
	free(in);
	free(outb);
	return err;
}

/* ---- texture extraction --------------------------------------------------- */

static void ctx_fail(bi_ctx* ctx, const char* fmt, const char* a,
					 const char* b) {
	char msg[400]; /* bi_progress_set keeps the first 127 chars */
	snprintf(msg, sizeof(msg), fmt, a ? a : "", b ? b : "");
	bi_progress_set(ctx, BI_FAILED, ctx->p.done, ctx->p.total, msg);
}

static bool name_ieq(const char* a, const char* b) {
	for(; *a && *b; a++, b++)
		if(tolower((unsigned char)*a) != tolower((unsigned char)*b))
			return false;
	return *a == *b;
}

static bool name_has_prefix_i(const char* s, const char* prefix) {
	for(; *prefix; s++, prefix++)
		if(!*s || tolower((unsigned char)*s) != tolower((unsigned char)*prefix))
			return false;
	return true;
}

static bool name_ends_i(const char* s, const char* suffix) {
	size_t n = strlen(s), m = strlen(suffix);
	return n >= m && name_ieq(s + n - m, suffix);
}

struct file_sink {
	FILE* f;
};

static bool file_sink_write(void* user, const uint8_t* data, size_t n) {
	struct file_sink* s = user;
	return fwrite(data, 1, n, s->f) == n;
}

/* Create dir/rel's parent folders, then open it for writing. */
static FILE* open_out(const char* dir, const char* rel, char* path,
					  size_t path_len) {
	int n = snprintf(path, path_len, "%s/%s", dir, rel);
	if(n < 0 || (size_t)n >= path_len)
		return NULL;
	char parent[BI_PATH_MAX];
	snprintf(parent, sizeof(parent), "%s", path);
	char* slash = strrchr(parent, '/');
	if(slash) {
		*slash = '\0';
		if(!bi_mkdirs(parent))
			return NULL;
	}
	return fopen(path, "wb");
}

/* conversion._png_dimensions + _decode for a canonical-size pass-through:
 * PNG signature, IHDR first, exact canonical size, no APNG animation
 * (Pillow n_frames != 1 is refused by the helper), and a full decode. */
static bool png_validate(const char* path, unsigned w, unsigned h,
						 char* why, size_t why_len) {
	FILE* f = fopen(path, "rb");
	if(!f) {
		snprintf(why, why_len, "cannot be read back");
		return false;
	}
	static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
	uint8_t hdr[24];
	bool ok = fread(hdr, 1, 24, f) == 24 && memcmp(hdr, sig, 8) == 0
		&& rd32(hdr + 8) == 0x0d000000u && memcmp(hdr + 12, "IHDR", 4) == 0;
	if(!ok) {
		fclose(f);
		snprintf(why, why_len, "is not a real PNG image");
		return false;
	}
	unsigned pw = ((unsigned)hdr[16] << 24) | ((unsigned)hdr[17] << 16)
		| ((unsigned)hdr[18] << 8) | hdr[19];
	unsigned ph = ((unsigned)hdr[20] << 24) | ((unsigned)hdr[21] << 16)
		| ((unsigned)hdr[22] << 8) | hdr[23];
	if(pw != w || ph != h) {
		fclose(f);
		snprintf(why, why_len, "is %ux%u, not %ux%u", pw, ph, w, h);
		return false;
	}
	/* Walk chunk headers: refuse acTL (animated PNG). */
	long pos = 8;
	for(;;) {
		uint8_t ch[8];
		if(fseek(f, pos, SEEK_SET) != 0 || fread(ch, 1, 8, f) != 8)
			break;
		uint32_t len = ((uint32_t)ch[0] << 24) | ((uint32_t)ch[1] << 16)
			| ((uint32_t)ch[2] << 8) | ch[3];
		if(memcmp(ch + 4, "acTL", 4) == 0) {
			fclose(f);
			snprintf(why, why_len, "is an animated PNG");
			return false;
		}
		if(memcmp(ch + 4, "IEND", 4) == 0 || len > (1u << 30))
			break;
		pos += 12 + (long)len;
	}
	fclose(f);
	size_t dw = 0, dh = 0;
	enum tex_png_decode_status st;
	uint8_t* px = tex_png_decode32_bounded(path, w, h, &dw, &dh, &st);
	if(!px) {
		snprintf(why, why_len, "is damaged (PNG decode failed)");
		return false;
	}
	free(px);
	return true;
}

/* IMPORT-LODEPNG-OOM: encoded with the shared zlib PNG writer
 * (png_write.c png_encode_rgba8), not lodepng's encoder. Under memory pressure
 * lodepng's encoder could write a damaged PNG and still report success
 * (lodepng.c WRITEBIT drops bits when its allocation fails) or crash
 * (bpmnode_sort uses an unchecked malloc); zlib reports every allocation
 * failure. *oom tells "out of memory" from a write failure; either fails the
 * import, which keeps the previous pack. The decoded pixels are unchanged
 * (test_beta_import_e2e compares them with the Pack Helper's). */
static bool write_png_rgba(const char* dir, const char* rel,
						   const uint8_t* rgba, bool* oom) {
	size_t len = 0;
	uint8_t* png = png_encode_rgba8(rgba, TEX_BETA_CANON, TEX_BETA_CANON,
									&len, oom);
	if(!png)
		return false;
	char path[BI_PATH_MAX];
	FILE* f = open_out(dir, rel, path, sizeof(path));
	bool ok = f && fwrite(png, 1, len, f) == len;
	if(f && fclose(f) != 0)
		ok = false;
	free(png);
	return ok;
}

static bool copy_file(const char* src, const char* dir, const char* rel) {
	FILE* in = fopen(src, "rb");
	if(!in)
		return false;
	char path[BI_PATH_MAX];
	FILE* out = open_out(dir, rel, path, sizeof(path));
	bool ok = out != NULL;
	uint8_t buf[4096];
	size_t n;
	while(ok && (n = fread(buf, 1, sizeof(buf), in)) > 0)
		ok = fwrite(buf, 1, n, out) == n;
	if(ferror(in))
		ok = false;
	fclose(in);
	if(out && fclose(out) != 0)
		ok = false;
	return ok;
}

/* Central-directory fingerprints read from the maintainer's local b1.7.3.jar.
 * No jar contents are embedded. Extraction still verifies actual payload CRCs. */
static bool jar_beta_textures(bi_zip* z) {
	bool terrain = false, items = false;
	bi_zip_entry e;
	for(size_t i = 0; i < bi_zip_count(z); i++) {
		if(!bi_zip_entry_at(z, i, &e)) return false;
		if(name_ieq(e.name, "terrain.png")) {
			if(e.crc != UINT32_C(0xa27c8dc3)) return false;
			terrain = true;
		}
		if(name_ieq(e.name, "gui/items.png")) {
			if(e.crc != UINT32_C(0xcd9bfaca)) return false;
			items = true;
		}
	}
	return terrain && items;
}

bool bi_jar_is_beta(const char* path) {
	bi_zip* z = NULL;
	if(bi_zip_open(path, &z) != BI_ZIP_OK) return false;
	bool ok = jar_beta_textures(z);
	bi_zip_close(z);
	return ok;
}

/* ---- BLUR-TOPUP r3: one importer texture read from the jar into memory ----
 * Read-only: the jar is opened "rb" by the zip reader and nothing is created,
 * written, renamed or deleted anywhere. Same steps as the import of that
 * file: Beta fingerprint, last matching entry, the CRC- and size-checked
 * stream, then png_validate's rules and the bounded decode -- on bytes in
 * memory instead of a staged file. */

/* The most bytes one sheet may be, as a PNG (usize) AND as stored in the jar
 * (csize); checked before anything is read, because this runs on the main
 * thread inside the pack load with no cancel. Why 1 MB: the sheets read this
 * way are 256x256. Raw, that is 262,400 bytes as 8-bit RGBA and 524,544 as
 * 16-bit RGBA (scanlines + filter bytes), and a PNG that does not compress
 * at all is that plus well under 1% (zlib stored blocks, chunk headers). So
 * no valid 256x256 PNG needs more than about 530 KB. The jar's deflate
 * layer normally adds 0.03% + 13 bytes; a tool that flushes often adds more
 * (deflate has no hard bound), which the rest of the 1 MB absorbs: about
 * double the largest honest PNG. An entry over it is refused and the bundled
 * view is used. The worst read is thus 1 MB of card I/O. */
#define BI_MEM_TEXTURE_MAX (1024u * 1024u)

struct mem_sink {
	uint8_t* data;
	size_t len, cap;
};

static bool mem_sink_write(void* user, const uint8_t* data, size_t n) {
	struct mem_sink* s = user;
	if(n > s->cap - s->len)
		return false;
	memcpy(s->data + s->len, data, n);
	s->len += n;
	return true;
}

/* png_validate for bytes in memory (keep the two in step): signature, IHDR
 * first, exact canonical size, no acTL, full bounded decode. Returns the
 * RGBA8 pixels (caller frees) or NULL with why set. */
static uint8_t* png_validate_decode_mem(const uint8_t* d, size_t n, unsigned w,
										unsigned h, char* why, size_t why_len) {
	static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
	if(n < 24 || memcmp(d, sig, 8) != 0 || rd32(d + 8) != 0x0d000000u
	   || memcmp(d + 12, "IHDR", 4) != 0) {
		snprintf(why, why_len, "is not a real PNG image");
		return NULL;
	}
	unsigned pw = ((unsigned)d[16] << 24) | ((unsigned)d[17] << 16)
		| ((unsigned)d[18] << 8) | d[19];
	unsigned ph = ((unsigned)d[20] << 24) | ((unsigned)d[21] << 16)
		| ((unsigned)d[22] << 8) | d[23];
	if(pw != w || ph != h) {
		snprintf(why, why_len, "is %ux%u, not %ux%u", pw, ph, w, h);
		return NULL;
	}
	/* Walk chunk headers: refuse acTL (animated PNG). */
	size_t pos = 8;
	while(pos <= n && n - pos >= 8) {
		const uint8_t* ch = d + pos;
		uint32_t len = ((uint32_t)ch[0] << 24) | ((uint32_t)ch[1] << 16)
			| ((uint32_t)ch[2] << 8) | ch[3];
		if(memcmp(ch + 4, "acTL", 4) == 0) {
			snprintf(why, why_len, "is an animated PNG");
			return NULL;
		}
		if(memcmp(ch + 4, "IEND", 4) == 0 || len > (1u << 30))
			break;
		pos += 12 + (size_t)len;
	}
	size_t dw = 0, dh = 0;
	enum tex_png_decode_status st;
	uint8_t* px = tex_png_decode32_bounded_mem(d, n, w, h, &dw, &dh, &st);
	if(!px)
		snprintf(why, why_len, "is damaged (PNG decode failed)");
	return px;
}

uint8_t* bi_jar_read_texture_rgba(const char* jar, const char* dest, size_t* w,
								  size_t* h, bool* no_entry, char* why,
								  size_t why_len) {
	*no_entry = false;
	why[0] = '\0';
	size_t t = 0;
	while(t < BI_TEXTURE_COUNT && strcmp(bi_textures[t].dest, dest) != 0)
		t++;
	if(t == BI_TEXTURE_COUNT) {
		snprintf(why, why_len, "%s is not an importer texture", dest);
		return NULL;
	}
	bi_zip* z = NULL;
	enum bi_zip_err err = bi_zip_open(jar, &z);
	if(err != BI_ZIP_OK) {
		snprintf(why, why_len, "can't read the jar: %s", bi_zip_err_str(err));
		return NULL;
	}
	if(!jar_beta_textures(z)) {
		bi_zip_close(z);
		snprintf(why, why_len, "the jar is not Beta 1.7.3");
		return NULL;
	}
	/* Same pick as the import: last matching entry in archive order. */
	long pick = -1;
	bi_zip_entry e;
	for(size_t i = 0; i < bi_zip_count(z); i++) {
		bi_zip_entry_at(z, i, &e);
		for(int s = 0; s < 2; s++)
			if(bi_textures[t].source[s] && name_ieq(e.name, bi_textures[t].source[s]))
				pick = (long)i;
	}
	if(pick < 0) {
		bi_zip_close(z);
		*no_entry = true;
		snprintf(why, why_len, "the jar has no %s", dest);
		return NULL;
	}
	bi_zip_entry_at(z, (size_t)pick, &e);
	struct mem_sink sink = {NULL, 0, e.usize};
	if(e.usize == 0 || e.usize > BI_MEM_TEXTURE_MAX
	   || e.csize > BI_MEM_TEXTURE_MAX || !(sink.data = malloc(e.usize))) {
		bi_zip_close(z);
		snprintf(why, why_len, "%s: %lu bytes (%lu in the jar) can't be held",
				 e.name, (unsigned long)e.usize, (unsigned long)e.csize);
		return NULL;
	}
	err = bi_zip_extract(z, &e, mem_sink_write, &sink, NULL);
	bi_zip_close(z);
	uint8_t* px = NULL;
	if(err != BI_ZIP_OK || sink.len != e.usize) {
		snprintf(why, why_len, "%s: %s", e.name,
				 err != BI_ZIP_OK ? bi_zip_err_str(err) : "short entry");
	} else {
		char pv[64];
		px = png_validate_decode_mem(sink.data, sink.len, bi_textures[t].w,
									 bi_textures[t].h, pv, sizeof(pv));
		if(!px)
			snprintf(why, why_len, "%s %s", e.name, pv);
	}
	free(sink.data);
	if(px) {
		*w = bi_textures[t].w;
		*h = bi_textures[t].h;
	}
	return px;
}

bool bi_jar_extract_textures(const char* jar, const char* staging_dir,
							 bi_ctx* ctx) {
	bi_zip* z = NULL;
	enum bi_zip_err err = bi_zip_open(jar, &z);
	if(err != BI_ZIP_OK) {
		ctx_fail(ctx, "Can't read the jar: %s.", bi_zip_err_str(err), NULL);
		return false;
	}
	if(!jar_beta_textures(z)) {
		bi_zip_close(z);
		ctx_fail(ctx, "This jar is not Beta 1.7.3", NULL, NULL);
		return false;
	}
	const size_t total = BI_TEXTURE_COUNT + 4; /* + splashes, gui_2, anim, pointer */
	bi_progress_set(ctx, BI_TEXTURES, 0, (int)total, "Reading textures");

	/* Pass 1: classify. Modern jar refusal comes first (helper order), then
	 * "is this a client jar", then which entry supplies each texture -- last
	 * one in archive order wins, like the helper's sequential writes. */
	long pick[BI_TEXTURE_COUNT];
	long splash_pick = -1;
	for(size_t t = 0; t < BI_TEXTURE_COUNT; t++)
		pick[t] = -1;
	bool has_class = false;
	static const char* const modern[] = {"assets/minecraft/", "textures/block/",
										 "textures/item/", "textures/blocks/",
										 "textures/items/"};
	bi_zip_entry e;
	for(size_t i = 0; i < bi_zip_count(z); i++) {
		bi_zip_entry_at(z, i, &e);
		if(name_ieq(e.name, "title/splashes.txt"))
			splash_pick = (long)i;
		for(size_t m = 0; m < sizeof(modern) / sizeof(*modern); m++) {
			if(name_has_prefix_i(e.name, modern[m])) {
				bi_zip_close(z);
				ctx_fail(ctx, "This jar isn't Beta 1.7.3 (it's a newer "
						 "version). Use b1.7.3.jar.", NULL, NULL);
				return false;
			}
		}
		if(name_ends_i(e.name, ".class"))
			has_class = true;
		for(size_t t = 0; t < BI_TEXTURE_COUNT; t++)
			for(int s = 0; s < 2; s++)
				if(bi_textures[t].source[s]
				   && name_ieq(e.name, bi_textures[t].source[s]))
					pick[t] = (long)i;
	}
	if(!has_class) {
		bi_zip_close(z);
		ctx_fail(ctx,
				 storage_message(
					 "This is not the Beta 1.7.3 jar. Copy b1.7.3.jar to "
					 "sd:/apps/cavex-recrafted/beta/.",
					 "This is not the Beta 1.7.3 jar. Copy b1.7.3.jar to "
					 "usb:/apps/cavex-recrafted/beta/."),
				 NULL, NULL);
		return false;
	}
	size_t missing = 0;
	const char* first_missing = NULL;
	for(size_t t = 0; t < BI_TEXTURE_COUNT; t++) {
		if(pick[t] < 0) {
			if(!first_missing)
				first_missing = bi_textures[t].dest;
			missing++;
		}
	}
	if(missing) {
		char n[24];
		snprintf(n, sizeof(n), "%zu", missing);
		bi_zip_close(z);
		ctx_fail(ctx, "Jar is missing %s textures (%s). Damaged or modded.",
				 n, first_missing);
		return false;
	}

	/* Pass 2: stream textures and optional pack text. Only PNGs are decoded. */
	for(size_t t = 0; t <= BI_TEXTURE_COUNT; t++) {
		if(bi_cancel_requested(ctx)) {
			bi_zip_close(z);
			return false;
		}
		long selected = t < BI_TEXTURE_COUNT ? pick[t] : splash_pick;
		if(selected < 0)
			continue;
		const char* dest = t < BI_TEXTURE_COUNT ? bi_textures[t].dest
												  : "title/splashes.txt";
		bi_zip_entry_at(z, (size_t)selected, &e);
		char path[BI_PATH_MAX];
		FILE* f = open_out(staging_dir, dest, path, sizeof(path));
		if(!f) {
			bi_zip_close(z);
			ctx_fail(ctx,
					 storage_message("Can't write %s to the SD card.",
									 "Can't write %s to the USB drive."),
					 dest, NULL);
			return false;
		}
		setvbuf(f, NULL, _IOFBF, 16384);
		struct file_sink sink = {f};
		err = bi_zip_extract(z, &e, file_sink_write, &sink, &ctx->cancel);
		if(fclose(f) != 0 && err == BI_ZIP_OK)
			err = BI_ZIP_SINK;
		if(err == BI_ZIP_CANCELLED) {
			bi_zip_close(z);
			return false;
		}
		if(err != BI_ZIP_OK) {
			bi_zip_close(z);
			ctx_fail(ctx, "%s: %s.", e.name, bi_zip_err_str(err));
			return false;
		}
		char why[64];
		if(t < BI_TEXTURE_COUNT
		   && !png_validate(path, bi_textures[t].w, bi_textures[t].h, why,
							 sizeof(why))) {
			bi_zip_close(z);
			if(strstr(why, " not "))
				ctx_fail(ctx, "%s %s. Use the PC Pack Helper for HD packs.",
						 e.name, why);
			else
				ctx_fail(ctx, "%s %s.", e.name, why);
			return false;
		}
		bi_progress_step(ctx, (int)t + 1);
	}
	bi_zip_close(z);

	/* Compositions, exactly the helper's (tex_beta_compose.c). */
	const char* assets = ctx->assets_dir;
	uint8_t* gui2 = tex_beta_compose_gui2(staging_dir, assets, NULL);
#ifdef PLATFORM_WII
	if(!gui2 && strcmp(assets, storage_file(STORAGE_ASSETS)) == 0)
		gui2 = tex_beta_compose_gui2(staging_dir, "assets", NULL);
#endif
	bool oom = false;
	bool ok = gui2 && write_png_rgba(staging_dir, "gui_2.png", gui2, &oom);
	free(gui2);
	if(!ok) {
		ctx_fail(ctx, oom ? "Not enough memory to build the HUD sheet "
							"(gui_2.png). Nothing was changed."
						  : "Can't build the HUD sheet (gui_2.png). Reinstall "
							"CavEX if this repeats.", NULL, NULL);
		return false;
	}
	bi_progress_step(ctx, BI_TEXTURE_COUNT + 2);
	if(bi_cancel_requested(ctx))
		return false;

	char anim_base[BI_PATH_MAX];
	snprintf(anim_base, sizeof(anim_base), "%s/%s", assets, TEX_BETA_BASE_ANIM);
	uint8_t* anim = tex_beta_compose_anim(staging_dir, anim_base, NULL);
#ifdef PLATFORM_WII
	if(!anim && strcmp(assets, storage_file(STORAGE_ASSETS)) == 0)
		anim = tex_beta_compose_anim(staging_dir, "assets/" TEX_BETA_BASE_ANIM,
									 NULL);
#endif
	oom = false;
	ok = anim && write_png_rgba(staging_dir, "anim.png", anim, &oom);
	free(anim);
	if(!ok) {
		ctx_fail(ctx, oom ? "Not enough memory to build the animation sheet "
							"(anim.png). Nothing was changed."
						  : "Can't build the animation sheet (anim.png). Reinstall "
							"CavEX if this repeats.", NULL, NULL);
		return false;
	}
	bi_progress_step(ctx, BI_TEXTURE_COUNT + 3);

	char pointer[BI_PATH_MAX];
	snprintf(pointer, sizeof(pointer), "%s/pointer.png", assets);
	bool copied = copy_file(pointer, staging_dir, "pointer.png");
#ifdef PLATFORM_WII
	if(!copied && strcmp(assets, storage_file(STORAGE_ASSETS)) == 0)
		copied = copy_file("assets/pointer.png", staging_dir, "pointer.png");
#endif
	if(!copied) {
		ctx_fail(ctx, "Can't copy the pointer. Reinstall CavEX if this "
				 "repeats.", NULL, NULL);
		return false;
	}
	bi_progress_step(ctx, (int)total);
	return true;
}
