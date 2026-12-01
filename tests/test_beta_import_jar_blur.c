/* BLUR-TOPUP r3: an older imported Beta pack without misc/pumpkinblur.png
 * gets the worn-pumpkin sheet read from the player's own jar at texture
 * load, decoded in memory (source/platform/beta_import.c
 * bi_pack_blur_from_jar, beta_import_jar.c bi_jar_read_texture_rgba).
 * NOTHING is written: no journal, temp, rename or delete.
 *
 * Every fixture is synthetic: seeded-noise PNGs and a jar whose Beta identity
 * is only the two central-directory fingerprint CRCs (as test_beta_import.c's
 * jar-identity fixture). No Mojang file is read or embedded.
 *
 * Cases: jar present; jar missing; corrupt jar (not a zip, not Beta, sheet
 * fails its CRC, wrong size, not a PNG, cut short, oversized compressed
 * entry); the jar has no
 * pumpkinblur entry; the pack's own sheet wins; the pack is not
 * importer-made (seven manifests + none); a read-only card (every file
 * read-only). After EVERY call the whole fixture tree, jar included, is
 * byte-for-byte what it was. Plus the public entry point, the PC time per
 * pack load, and the wiring (registered before the texture load, asked at
 * one place inside the pack load, the per-frame draw reads no file). */

#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#include "lodepng/lodepng.h"
#include "platform/beta_import_internal.h"

#ifdef _WIN32
#include <direct.h>
#define mkdir1(p) _mkdir(p)
#else
#define mkdir1(p) mkdir((p), 0777)
#endif

static int failures;
#define CHECK(c)                                                               \
	do {                                                                       \
		if(!(c)) {                                                             \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);       \
			failures++;                                                        \
		}                                                                      \
	} while(0)

#define BLUR "misc/pumpkinblur.png"

/* ---- fixtures ------------------------------------------------------------- */

static uint8_t* noise_png(unsigned w, unsigned h, unsigned seed, size_t* len) {
	uint8_t* px = malloc((size_t)w * h * 4);
	assert(px);
	uint32_t x = seed * 2654435761u + 1u;
	for(size_t i = 0; i < (size_t)w * h * 4; i++) {
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		px[i] = (uint8_t)x;
	}
	unsigned char* png = NULL;
	assert(lodepng_encode32(&png, len, px, w, h) == 0 && png);
	free(px);
	return png;
}

struct zent {
	const char* name;
	const uint8_t* data;
	size_t len;
	int method;			   /* 0 store, 8 deflate */
	uint32_t crc_override; /* CD-only fingerprint */
	size_t pad_blocks;	   /* deflate only: empty stored blocks put in front
							* of the stream (5 compressed bytes each, 0 out) */
	size_t flush_every;	   /* deflate only: Z_SYNC_FLUSH after every this
							* many input bytes (a legitimate, bulky stream) */
	uint32_t csize_cd;	   /* central directory claims this compressed size */
};

static void w16(FILE* f, unsigned v) {
	fputc(v & 255, f);
	fputc((v >> 8) & 255, f);
}
static void w32(FILE* f, uint32_t v) {
	w16(f, v & 0xffff);
	w16(f, v >> 16);
}

static void write_zip(const char* path, const struct zent* e, size_t n) {
	FILE* f = fopen(path, "wb");
	assert(f);
	uint32_t offs[16], crcs[16], csz[16];
	assert(n <= 16);
	for(size_t i = 0; i < n; i++) {
		uint8_t* comp = NULL;
		size_t clen = e[i].len;
		if(e[i].method == 8) {
			size_t pad = e[i].pad_blocks * 5;
			uLongf cap = compressBound((uLong)e[i].len) + 16;
			if(e[i].flush_every) /* each flush adds a few bytes of blocks */
				cap += (uLongf)(e[i].len / e[i].flush_every + 1) * 16;
			comp = malloc(cap + pad);
			/* A non-final stored block of length 0: 00, LEN 0000, NLEN ffff.
			 * Valid deflate that costs input and produces nothing. */
			for(size_t k = 0; k < e[i].pad_blocks; k++)
				memcpy(comp + k * 5, "\x00\x00\x00\xff\xff", 5);
			z_stream zs;
			memset(&zs, 0, sizeof(zs));
			assert(deflateInit2(&zs, 6, Z_DEFLATED, -MAX_WBITS, 8,
								Z_DEFAULT_STRATEGY) == Z_OK);
			zs.next_in = (Bytef*)e[i].data;
			zs.next_out = comp + pad;
			zs.avail_out = (uInt)cap;
			for(size_t left = e[i].len; e[i].flush_every && left;) {
				size_t step = left < e[i].flush_every ? left : e[i].flush_every;
				zs.avail_in = (uInt)step;
				assert(deflate(&zs, Z_SYNC_FLUSH) == Z_OK && zs.avail_in == 0);
				left -= step;
			}
			if(!e[i].flush_every)
				zs.avail_in = (uInt)e[i].len;
			assert(deflate(&zs, Z_FINISH) == Z_STREAM_END);
			clen = zs.total_out + pad;
			deflateEnd(&zs);
		}
		uint32_t crc = (uint32_t)crc32(0, e[i].data, (uInt)e[i].len);
		crcs[i] = e[i].crc_override ? e[i].crc_override : crc;
		csz[i] = e[i].csize_cd ? e[i].csize_cd : (uint32_t)clen;
		offs[i] = (uint32_t)ftell(f);
		w32(f, 0x04034b50u);
		w16(f, 20);
		w16(f, 0);
		w16(f, (unsigned)e[i].method);
		w16(f, 0);
		w16(f, 0);
		w32(f, crc);
		w32(f, (uint32_t)clen);
		w32(f, (uint32_t)e[i].len);
		w16(f, (unsigned)strlen(e[i].name));
		w16(f, 0);
		fwrite(e[i].name, 1, strlen(e[i].name), f);
		fwrite(comp ? comp : e[i].data, 1, clen, f);
		free(comp);
	}
	uint32_t cd = (uint32_t)ftell(f);
	for(size_t i = 0; i < n; i++) {
		w32(f, 0x02014b50u);
		w16(f, 20);
		w16(f, 20);
		w16(f, 0);
		w16(f, (unsigned)e[i].method);
		w16(f, 0);
		w16(f, 0);
		w32(f, crcs[i]);
		w32(f, csz[i]);
		w32(f, (uint32_t)e[i].len);
		w16(f, (unsigned)strlen(e[i].name));
		w16(f, 0);
		w16(f, 0);
		w16(f, 0);
		w16(f, 0);
		w32(f, 0);
		w32(f, offs[i]);
		fwrite(e[i].name, 1, strlen(e[i].name), f);
	}
	uint32_t cd_end = (uint32_t)ftell(f);
	w32(f, 0x06054b50u);
	w16(f, 0);
	w16(f, 0);
	w16(f, (unsigned)n);
	w16(f, (unsigned)n);
	w32(f, cd_end - cd);
	w32(f, cd);
	w16(f, 0);
	assert(fclose(f) == 0);
}

static void put(const char* dir, const char* rel, const void* data, size_t n) {
	char path[BI_PATH_MAX], parent[BI_PATH_MAX];
	snprintf(path, sizeof(path), "%s/%s", dir, rel);
	snprintf(parent, sizeof(parent), "%s", path);
	*strrchr(parent, '/') = 0;
	assert(bi_mkdirs(parent));
	FILE* f = fopen(path, "wb");
	assert(f);
	fwrite(data, 1, n, f);
	assert(fclose(f) == 0);
}

static uint8_t* slurp(const char* dir, const char* rel, size_t* n) {
	char path[BI_PATH_MAX];
	snprintf(path, sizeof(path), "%s/%s", dir, rel);
	FILE* f = fopen(path, "rb");
	if(!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long len = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t* b = malloc((size_t)len + 1);
	*n = fread(b, 1, (size_t)len, f);
	fclose(f);
	return b;
}

/* Sorted "rel size crc" lines of every file under root: the pack's state. */
struct snap {
	char* lines[256];
	size_t n;
};
static void snap_walk(struct snap* s, const char* root, const char* rel) {
	char dir[BI_PATH_MAX];
	snprintf(dir, sizeof(dir), "%s%s%s", root, rel[0] ? "/" : "", rel);
	DIR* d = opendir(dir);
	if(!d)
		return;
	struct dirent* e;
	while((e = readdir(d))) {
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char sub[BI_PATH_MAX], full[BI_PATH_MAX];
		snprintf(sub, sizeof(sub), "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
		snprintf(full, sizeof(full), "%s/%s", root, sub);
		struct stat st;
		assert(stat(full, &st) == 0);
		if(S_ISDIR(st.st_mode)) {
			snap_walk(s, root, sub);
			continue;
		}
		size_t n = 0;
		uint8_t* b = slurp(root, sub, &n);
		char line[BI_PATH_MAX + 40];
		snprintf(line, sizeof(line), "%s %zu %08lx", sub, n,
				 (unsigned long)crc32(0, b, (uInt)n));
		free(b);
		assert(s->n < 256);
		s->lines[s->n++] = strdup(line);
	}
	closedir(d);
}
static int cmp_line(const void* a, const void* b) {
	return strcmp(*(char* const*)a, *(char* const*)b);
}
static char* snapshot(const char* root) {
	struct snap s = {{0}, 0};
	snap_walk(&s, root, "");
	qsort(s.lines, s.n, sizeof(char*), cmp_line);
	size_t total = 1;
	for(size_t i = 0; i < s.n; i++)
		total += strlen(s.lines[i]) + 1;
	char* out = calloc(1, total);
	for(size_t i = 0; i < s.n; i++) {
		strcat(out, s.lines[i]);
		strcat(out, "\n");
		free(s.lines[i]);
	}
	return out;
}

/* ---- scene ------------------------------------------------------------------ */

static char s_root[256];
static struct bi_paths s_paths;
static char s_pack[BI_PATH_MAX];
static uint8_t* s_blur;
static size_t s_blur_len;

enum jar_kind {
	JAR_GOOD,
	JAR_GARBAGE,
	JAR_NOT_BETA,
	JAR_NO_BLUR,
	JAR_WRONG_SIZE,
	JAR_BAD_CRC,	  /* the sheet's bytes do not match the directory CRC */
	JAR_NOT_PNG,	  /* the entry is there but is not a PNG */
	JAR_TRUNCATED_PNG, /* a PNG cut in half (its own CRC is right) */
	/* The right sheet, right size and CRC, but its deflate stream is padded
	 * with empty blocks: the entry inflates to the same bytes while costing
	 * far more compressed input than any 256x256 PNG can. */
	JAR_PAD_OVER_CAP,  /* +4 MB of padding: over the sheet reader's cap */
	JAR_PAD_UNDER_CAP, /* +100 KB of padding: bulky, but inside the cap */
	JAR_PAD_OVER_ENTRY_MAX, /* +33 MB: over the zip reader's per-entry max */
	JAR_CSIZE_OVER_FILE,	/* the directory claims more than the file holds */
	JAR_SYNC_SHEET,	   /* the sheet, legitimately sync-flushed every 4 KB */
	JAR_SYNC_TINY	   /* 512 bytes sync-flushed after EVERY byte: a valid
						* stream several times its own size (Astra r4) */
};

static void make_jar(enum jar_kind kind) {
	char path[BI_PATH_MAX];
	snprintf(path, sizeof(path), "%s/b1.7.3.jar", s_paths.beta_dir);
	assert(bi_mkdirs(s_paths.beta_dir));
	if(kind == JAR_GARBAGE) {
		put(s_paths.beta_dir, "b1.7.3.jar", "not a zip at all, just bytes", 28);
		return;
	}
	static const uint8_t tag[] = "synthetic CRC directory only";
	static const uint8_t text[] = "this is not a png, only some text";
	size_t small_len = 0;
	uint8_t* small = noise_png(64, 64, 9, &small_len);
	struct zent blur = {BLUR, s_blur, s_blur_len, 8, 0, 0, 0, 0};
	if(kind == JAR_WRONG_SIZE) {
		blur.data = small;
		blur.len = small_len;
	} else if(kind == JAR_BAD_CRC) {
		blur.crc_override = 0xdeadbeefu;
	} else if(kind == JAR_NOT_PNG) {
		blur.data = text;
		blur.len = sizeof(text);
	} else if(kind == JAR_TRUNCATED_PNG) {
		blur.len = s_blur_len / 2;
	} else if(kind == JAR_PAD_OVER_CAP) {
		blur.pad_blocks = (4u << 20) / 5;
	} else if(kind == JAR_PAD_UNDER_CAP) {
		blur.pad_blocks = (100u << 10) / 5;
	} else if(kind == JAR_PAD_OVER_ENTRY_MAX) {
		blur.pad_blocks = (33u << 20) / 5;
	} else if(kind == JAR_CSIZE_OVER_FILE) {
		blur.csize_cd = 8u << 20; /* the whole jar is well under 1 MB */
	} else if(kind == JAR_SYNC_SHEET) {
		blur.flush_every = 4096;
	} else if(kind == JAR_SYNC_TINY) {
		blur.len = 512; /* not a PNG: only the zip layer is under test */
		blur.flush_every = 1;
	}
	struct zent e[4] = {
		{"terrain.png", tag, sizeof(tag), 0,
		 kind == JAR_NOT_BETA ? 0x12345678u : 0xa27c8dc3u, 0, 0, 0},
		{"gui/items.png", tag, sizeof(tag), 0, 0xcd9bfacau, 0, 0, 0},
		{"Minecraft.class", tag, sizeof(tag), 0, 0, 0, 0, 0},
		blur,
	};
	write_zip(path, e, kind == JAR_NO_BLUR ? 3 : 4);
	free(small);
}

static void remove_jar(void) {
	char path[BI_PATH_MAX];
	snprintf(path, sizeof(path), "%s/b1.7.3.jar", s_paths.beta_dir);
	remove(path);
}

/* ---- importer-shaped manifest (beta_import.c write_manifest) ---------------- */

enum manifest_kind {
	MAN_IMPORTER,	   /* exactly what the in-game importer writes */
	MAN_EMPTY_OBJECT,  /* "{}" */
	MAN_ROUND1_STUB,   /* files [] + name + schema, no source */
	MAN_HELPER,		   /* the PC Pack Helper's: source carries a sha256 */
	MAN_OTHER_NAME,	   /* importer shape, but another pack's name */
	MAN_NO_TERRAIN,	   /* importer shape, terrain.png row missing */
	MAN_TERRAIN_SIZE,  /* importer shape, terrain.png row has a wrong size */
	MAN_CUT_SHORT	   /* importer manifest with its tail cut off */
};

static void put_manifest(const char* pack, enum manifest_kind kind) {
	if(kind == MAN_EMPTY_OBJECT) {
		put(pack, BI_MANIFEST, "{}", 2);
		return;
	}
	if(kind == MAN_ROUND1_STUB) {
		const char m[] = "{\n  \"files\": [],\n  \"name\": \"Beta 1.7.3\",\n"
						 "  \"schema_version\": 1\n}\n";
		put(pack, BI_MANIFEST, m, sizeof(m) - 1);
		return;
	}
	char p[BI_PATH_MAX];
	snprintf(p, sizeof(p), "%s/" BI_MANIFEST, pack);
	remove(p);
	char* listing = snapshot(pack); /* sorted "rel size crc" lines */
	size_t cap = strlen(listing) * 4 + 1024, len = 0;
	char* out = malloc(cap);
	len += (size_t)snprintf(out + len, cap - len, "{\n  \"files\": [\n");
	size_t rows = 0, total = 0;
	for(const char* l = listing; *l; l = strchr(l, '\n') + 1)
		total++;
	for(const char* l = listing; *l; l = strchr(l, '\n') + 1) {
		char rel[BI_PATH_MAX];
		unsigned long size = 0;
		assert(sscanf(l, "%511s %lu", rel, &size) == 2);
		rows++;
		if(kind == MAN_NO_TERRAIN && !strcmp(rel, "terrain.png"))
			continue;
		if(kind == MAN_TERRAIN_SIZE && !strcmp(rel, "terrain.png"))
			size++;
		bool last = rows == total;
		len += (size_t)snprintf(
			out + len, cap - len,
			"    {\n      \"path\": \"%s\",\n      \"sha256\": \"%064d\",\n"
			"      \"size\": %lu\n    }%s\n",
			rel, 0, size, last ? "" : ",");
	}
	len += (size_t)snprintf(
		out + len, cap - len,
		"  ],\n  \"look\": \"crisp\",\n  \"name\": \"%s\",\n"
		"  \"schema_version\": 1,\n  \"source\": {\n"
		"    \"kind\": \"zip\",\n    \"name\": \"b1.7.3\"%s\n  }\n}\n",
		kind == MAN_OTHER_NAME ? "Faithful 32x" : BI_PACK_DISPLAY,
		kind == MAN_HELPER ? ",\n    \"sha256\": \"00ff\"" : "");
	if(kind == MAN_CUT_SHORT)
		len -= 40;
	put(pack, BI_MANIFEST, out, len);
	free(out);
	free(listing);
}

/* An importer-made pack from BEFORE v2: manifest, textures, sounds, no blur. */
static void make_old_pack(const char* folder) {
	char pack[BI_PATH_MAX];
	snprintf(pack, sizeof(pack), "%s/%s", s_paths.packs_dir, folder);
	bi_rmtree(pack);
	assert(bi_mkdirs(pack));
	size_t n = 0;
	uint8_t* t = noise_png(256, 256, 1, &n);
	put(pack, "terrain.png", t, n);
	free(t);
	t = noise_png(64, 64, 2, &n);
	put(pack, "misc/shadow.png", t, n);
	free(t);
	put(pack, "sound/step/grass1.ogg", "OggS fake sound", 15);
	put(pack, "music/calm1.ogg", "OggS fake music", 15);
	put_manifest(pack, MAN_IMPORTER);
}

static void reset_scene(void) {
	bi_rmtree(s_root);
	assert(bi_mkdirs(s_paths.packs_dir));
	make_old_pack(BI_PACK_NAME);
	snprintf(s_pack, sizeof(s_pack), "%s/%s", s_paths.packs_dir, BI_PACK_NAME);
}

/* ---- helpers ---------------------------------------------------------------- */

static uint8_t* s_blur_px; /* s_blur decoded: what the game must get */

/* The whole fixture tree (jar, packs, everything) must be byte-identical
 * after the call: nothing created, written, renamed or deleted. */
static uint8_t* read_unchanged(enum bi_blur_src want, size_t* w, size_t* h,
							   const char* label) {
	char* before = snapshot(s_root);
	enum bi_blur_src src = (enum bi_blur_src)-1;
	uint8_t* px = bi_pack_blur_from_jar(&s_paths, s_pack, w, h, &src);
	char* after = snapshot(s_root);
	if(src != want)
		fprintf(stderr, "  %s: source %d, want %d\n", label, (int)src,
				(int)want);
	CHECK(src == want);
	CHECK(strcmp(before, after) == 0);
	CHECK((px != NULL) == (want == BI_BLUR_FROM_JAR));
	free(before);
	free(after);
	return px;
}

static void expect_fallback(enum bi_blur_src want, const char* label) {
	size_t w = 7, h = 7;
	uint8_t* px = read_unchanged(want, &w, &h, label);
	CHECK(!px && w == 0 && h == 0);
	free(px);
	printf("PASS %s -> bundled fallback\n", label);
}

static void expect_jar_pixels(const char* label) {
	size_t w = 0, h = 0;
	uint8_t* px = read_unchanged(BI_BLUR_FROM_JAR, &w, &h, label);
	CHECK(px && w == 256 && h == 256);
	CHECK(px && memcmp(px, s_blur_px, 256 * 256 * 4) == 0);
	free(px);
	printf("PASS %s -> the jar's own pixels, memory only\n", label);
}

/* chmod every file (and, off Windows, folder) under root. */
static void chmod_tree(const char* dir, bool read_only) {
	DIR* d = opendir(dir);
	if(!d)
		return;
	struct dirent* e;
	while((e = readdir(d))) {
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char full[BI_PATH_MAX];
		snprintf(full, sizeof(full), "%s/%s", dir, e->d_name);
		struct stat st;
		assert(stat(full, &st) == 0);
		if(S_ISDIR(st.st_mode)) {
			chmod_tree(full, read_only);
#ifndef _WIN32
			chmod(full, read_only ? 0555 : 0777);
#endif
		} else {
			chmod(full, read_only ? S_IREAD : S_IREAD | S_IWRITE);
		}
	}
	closedir(d);
}

/* ---- cases ------------------------------------------------------------------ */

static void test_jar_present(void) {
	reset_scene();
	make_jar(JAR_GOOD);
	expect_jar_pixels("jar present, old importer pack without the sheet");
	/* The legacy folder name is the same pack as far as this goes. */
	reset_scene();
	bi_rmtree(s_pack);
	make_old_pack(BI_LEGACY_NAME);
	snprintf(s_pack, sizeof(s_pack), "%s/%s", s_paths.packs_dir, BI_LEGACY_NAME);
	make_jar(JAR_GOOD);
	expect_jar_pixels("jar present, legacy \"Beta 1.7.3\" folder");
}

static void test_jar_missing(void) {
	reset_scene();
	expect_fallback(BI_BLUR_NO_JAR, "jar missing");
	/* It was there for the import and was taken off the card afterwards. */
	make_jar(JAR_GOOD);
	remove_jar();
	expect_fallback(BI_BLUR_NO_JAR, "jar removed after the import");
}

static void test_corrupt_jar(void) {
	reset_scene();
	/* A file under the fixed jar name is taken as "the jar" by bi_find_jar;
	 * the read then refuses it. */
	make_jar(JAR_GARBAGE);
	expect_fallback(BI_BLUR_BAD_JAR, "corrupt jar: not a zip at all");
	make_jar(JAR_NOT_BETA);
	expect_fallback(BI_BLUR_BAD_JAR, "corrupt jar: not Beta 1.7.3");
	make_jar(JAR_BAD_CRC);
	expect_fallback(BI_BLUR_BAD_JAR, "corrupt jar: sheet fails its CRC");
	make_jar(JAR_WRONG_SIZE);
	expect_fallback(BI_BLUR_BAD_JAR, "corrupt jar: sheet is 64x64");
	make_jar(JAR_NOT_PNG);
	expect_fallback(BI_BLUR_BAD_JAR, "corrupt jar: sheet is not a PNG");
	make_jar(JAR_TRUNCATED_PNG);
	expect_fallback(BI_BLUR_BAD_JAR, "corrupt jar: sheet PNG is cut short");
}

/* The zip reader alone on the jar's sheet entry (what the import uses for
 * every file): result code, and the bytes when it succeeds. */
struct take_sink {
	uint8_t* data;
	size_t len, cap;
};
static bool take_write(void* user, const uint8_t* data, size_t n) {
	struct take_sink* s = user;
	if(n > s->cap - s->len)
		return false;
	memcpy(s->data + s->len, data, n);
	s->len += n;
	return true;
}
static enum bi_zip_err zip_extract_sheet(uint8_t** out, size_t* out_len,
										 uint32_t* csize, uint32_t* usize) {
	char path[BI_PATH_MAX];
	snprintf(path, sizeof(path), "%s/b1.7.3.jar", s_paths.beta_dir);
	bi_zip* z = NULL;
	assert(bi_zip_open(path, &z) == BI_ZIP_OK);
	bi_zip_entry e;
	bool found = false;
	for(size_t i = 0; i < bi_zip_count(z) && !found; i++) {
		bi_zip_entry_at(z, i, &e);
		found = strcmp(e.name, BLUR) == 0;
	}
	assert(found);
	*csize = e.csize;
	*usize = e.usize;
	struct take_sink sink = {malloc(e.usize + 1), 0, e.usize};
	enum bi_zip_err err = bi_zip_extract(z, &e, take_write, &sink, NULL);
	bi_zip_close(z);
	*out = sink.data;
	*out_len = sink.len;
	return err;
}

/* Astra r3 + r4. The work is bounded by ABSOLUTE compressed-size ceilings,
 * checked before any byte is read: 1 MB for the sheet read at pack load,
 * and the zip reader's per-entry maximum (or the archive's own size) for
 * everything else. There is no compressed-to-uncompressed ratio rule: a
 * legitimate stream may be many times its own size. Every jar here holds
 * genuine bytes with a correct CRC. */
static void test_compressed_size_limits(void) {
	uint8_t* got = NULL;
	size_t n = 0;
	uint32_t csize = 0, usize = 0;
	reset_scene();

	/* Sheet path refuses the padded entry over its 1 MB cap ... */
	make_jar(JAR_PAD_OVER_CAP);
	expect_fallback(BI_BLUR_BAD_JAR,
					"sheet path: +4 MB of empty deflate blocks refused");
	/* ... while the zip reader takes that same entry: it is valid, and
	 * bounded by the per-entry maximum, not by a ratio. */
	CHECK(zip_extract_sheet(&got, &n, &csize, &usize) == BI_ZIP_OK);
	CHECK(csize > (4u << 20) && n == s_blur_len
		  && memcmp(got, s_blur, n) == 0);
	free(got);
	puts("PASS zip reader: the +4 MB padded entry is valid and bounded");

	/* A padded entry inside the sheet cap is simply read (bounded work). */
	make_jar(JAR_PAD_UNDER_CAP);
	expect_jar_pixels("sheet path: +100 KB of padding, inside the 1 MB cap");

	/* The zip reader's absolute ceilings, both refused unread. */
	make_jar(JAR_PAD_OVER_ENTRY_MAX);
	CHECK(zip_extract_sheet(&got, &n, &csize, &usize) == BI_ZIP_TOO_BIG);
	CHECK(csize > (32u << 20) && n == 0);
	free(got);
	expect_fallback(BI_BLUR_BAD_JAR, "sheet path: +33 MB padded entry refused");
	puts("PASS zip reader: compressed size over the per-entry maximum refused");
	make_jar(JAR_CSIZE_OVER_FILE);
	enum bi_zip_err over = zip_extract_sheet(&got, &n, &csize, &usize);
	CHECK(over == BI_ZIP_BAD_LOCAL && n == 0);
	free(got);
	expect_fallback(BI_BLUR_BAD_JAR,
					"sheet path: compressed size larger than the jar refused");
	puts("PASS zip reader: compressed size larger than the archive refused");

	/* Legitimate bulky streams are ACCEPTED (Astra r4: 512 bytes became
	 * 3,586 with sync flushes, and the round-4 ratio rule refused it). */
	make_jar(JAR_SYNC_TINY);
	CHECK(zip_extract_sheet(&got, &n, &csize, &usize) == BI_ZIP_OK);
	CHECK(usize == 512 && csize > 512 + 512 / 8 + 1024); /* over r4's rule */
	CHECK(n == 512 && memcmp(got, s_blur, 512) == 0);
	printf("PASS zip reader: 512 bytes sync-flushed into %lu compressed "
		   "bytes are accepted\n", (unsigned long)csize);
	free(got);
	make_jar(JAR_SYNC_SHEET);
	expect_jar_pixels("sheet path: sync-flushed sheet");
	make_jar(JAR_GOOD);
	expect_jar_pixels("sheet path: honest incompressible sheet");
}

static void test_no_entry(void) {
	reset_scene();
	make_jar(JAR_NO_BLUR);
	expect_fallback(BI_BLUR_NO_ENTRY, "jar has no pumpkinblur entry");
}

static void test_pack_sheet_wins(void) {
	reset_scene();
	make_jar(JAR_GOOD);
	/* Any file under the name is the pack's own: never replaced by the jar,
	 * never judged here (the texture loader reads it as it always did). */
	size_t n = 0;
	uint8_t* own = noise_png(256, 256, 99, &n);
	put(s_pack, BI_BLUR_DEST, own, n);
	free(own);
	expect_fallback(BI_BLUR_PACK_HAS, "pack has its own sheet: it wins");
	put(s_pack, BI_BLUR_DEST, "", 0);
	expect_fallback(BI_BLUR_PACK_HAS, "pack has an empty file under the name");
}

static void test_not_importer_made(void) {
	const struct {
		enum manifest_kind kind;
		const char* label;
	} not_ours[] = {
		{MAN_EMPTY_OBJECT, "not importer-made: manifest is {}"},
		{MAN_ROUND1_STUB, "not importer-made: manifest without files/source"},
		{MAN_HELPER, "not importer-made: Pack Helper manifest (source sha256)"},
		{MAN_OTHER_NAME, "not importer-made: another pack's name"},
		{MAN_NO_TERRAIN, "not importer-made: terrain.png not listed"},
		{MAN_TERRAIN_SIZE, "not importer-made: terrain.png size differs"},
		{MAN_CUT_SHORT, "not importer-made: manifest cut short"},
	};
	for(size_t i = 0; i < sizeof(not_ours) / sizeof(not_ours[0]); i++) {
		reset_scene();
		make_jar(JAR_GOOD);
		put_manifest(s_pack, not_ours[i].kind);
		expect_fallback(BI_BLUR_NOT_IMPORTER, not_ours[i].label);
	}
	reset_scene();
	make_jar(JAR_GOOD);
	char p[BI_PATH_MAX];
	snprintf(p, sizeof(p), "%s/" BI_MANIFEST, s_pack);
	remove(p);
	expect_fallback(BI_BLUR_NOT_IMPORTER, "not importer-made: no manifest");
}

static void test_read_only_card(void) {
	reset_scene();
	make_jar(JAR_GOOD);
	chmod_tree(s_root, true);
	/* Proof the fixture really refuses writes (files on every platform). */
	char p[BI_PATH_MAX];
	snprintf(p, sizeof(p), "%s/terrain.png", s_pack);
	FILE* f = fopen(p, "r+b");
	CHECK(f == NULL);
	if(f)
		fclose(f);
	expect_jar_pixels("read-only card, jar present");
	chmod_tree(s_root, false);
	remove_jar();
	chmod_tree(s_root, true);
	expect_fallback(BI_BLUR_NO_JAR, "read-only card, jar missing");
	chmod_tree(s_root, false);
}

/* The public entry point (default paths, relative to the working folder). */
static void test_public_entry(void) {
	reset_scene();
	make_jar(JAR_GOOD);
	char cwd[BI_PATH_MAX];
	assert(getcwd(cwd, sizeof(cwd)));
	assert(chdir(s_root) == 0);
	size_t w = 0, h = 0;
	bool importer_pack = false;
	uint8_t* px = beta_import_pack_blur("texturepacks/" BI_PACK_NAME, &w, &h,
										&importer_pack);
	CHECK(px && w == 256 && h == 256 && importer_pack);
	CHECK(px && memcmp(px, s_blur_px, 256 * 256 * 4) == 0);
	free(px);
	/* No jar: still an importer pack without the sheet (the texture cache
	 * is told so), but no pixels. */
	remove("beta/b1.7.3.jar");
	importer_pack = false;
	px = beta_import_pack_blur("texturepacks/" BI_PACK_NAME, &w, &h,
							   &importer_pack);
	CHECK(!px && importer_pack);
	/* Own sheet, or not importer-made: not an importer pack for this. */
	put("texturepacks/" BI_PACK_NAME, BI_BLUR_DEST, "x", 1);
	importer_pack = true;
	px = beta_import_pack_blur("texturepacks/" BI_PACK_NAME, &w, &h,
							   &importer_pack);
	CHECK(!px && !importer_pack);
	assert(chdir(cwd) == 0);
	puts("PASS public entry: pixels + importer_pack flag");
}

/* PC cost of one pack load's worth of work (information only). */
static double now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
static double time_case(int n) {
	double t0 = now_ms();
	for(int i = 0; i < n; i++) {
		size_t w, h;
		enum bi_blur_src src;
		free(bi_pack_blur_from_jar(&s_paths, s_pack, &w, &h, &src));
	}
	return (now_ms() - t0) / n;
}
static void measure(void) {
	reset_scene();
	make_jar(JAR_GOOD);
	double jar = time_case(100);
	remove_jar();
	double nojar = time_case(100);
	put_manifest(s_pack, MAN_EMPTY_OBJECT);
	double foreign = time_case(100);
	put(s_pack, BI_BLUR_DEST, "x", 1);
	double own = time_case(100);
	printf("INFO PC time per pack load (ms, mean of 100; synthetic %zu-byte "
		   "sheet in a 4-entry jar): read from jar %.3f, importer pack + no "
		   "jar %.3f, not importer-made %.3f, pack has its own sheet %.4f\n",
		   s_blur_len, jar, nojar, foreign, own);
}

/* main.c registers the source before the first texture load; texture.c asks
 * it at exactly one place, inside the pack load (never per frame). */
static char* read_text(const char* path) {
	FILE* f = fopen(path, "rb");
	if(!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* s = malloc((size_t)n + 1);
	s[fread(s, 1, (size_t)n, f)] = 0;
	fclose(f);
	return s;
}
static void test_wiring(const char* src_dir) {
	char p[BI_PATH_MAX];
	snprintf(p, sizeof(p), "%s/main.c", src_dir);
	char* m = read_text(p);
	CHECK(m != NULL);
	if(m) {
		const char* reg = strstr(m, "\ttex_set_pack_blur_source(beta_import_pack_blur);");
		const char* gfx = strstr(m, "if(!gfx_setup())");
		CHECK(reg && gfx && reg < gfx);
		/* Round 1/2's boot write path is gone. */
		CHECK(!strstr(m, "beta_import_topup"));
		free(m);
	}
	snprintf(p, sizeof(p), "%s/platform/texture.c", src_dir);
	char* t = read_text(p);
	CHECK(t != NULL);
	if(t) {
		const char* call = strstr(t, "s_pack_blur_source(");
		CHECK(call && !strstr(call + 1, "s_pack_blur_source("));
		const char* load = strstr(t, "static bool tex_load_pack(void) {");
		CHECK(load && call && load < call);
		free(t);
	}
	snprintf(p, sizeof(p), "%s/graphics/pumpkin_blur.c", src_dir);
	char* b = read_text(p);
	CHECK(b && !strstr(b, "beta_import") && !strstr(b, "fopen"));
	free(b);
	puts("PASS wiring: registered before the texture load, asked once per "
		 "pack load, the per-frame draw reads no file");
}

int main(int argc, char** argv) {
	const char* src_dir = argc > 1 ? argv[1] : "source";
	snprintf(s_root, sizeof(s_root), "test_beta_import_jar_blur_tmp_%d",
			 (int)getpid());
	snprintf(s_paths.beta_dir, sizeof(s_paths.beta_dir), "%s/beta", s_root);
	snprintf(s_paths.resources_dir, sizeof(s_paths.resources_dir),
			 "%s/beta/resources", s_root);
	snprintf(s_paths.packs_dir, sizeof(s_paths.packs_dir), "%s/texturepacks",
			 s_root);
	snprintf(s_paths.assets_dir, sizeof(s_paths.assets_dir), "%s/assets", s_root);
	s_blur = noise_png(256, 256, 7, &s_blur_len);
	unsigned dw = 0, dh = 0;
	assert(lodepng_decode32(&s_blur_px, &dw, &dh, s_blur, s_blur_len) == 0
		   && dw == 256 && dh == 256);

	test_jar_present();
	test_jar_missing();
	test_corrupt_jar();
	test_compressed_size_limits();
	test_no_entry();
	test_pack_sheet_wins();
	test_not_importer_made();
	test_read_only_card();
	test_public_entry();
	measure();
	test_wiring(src_dir);

	chmod_tree(s_root, false);
	bi_rmtree(s_root);
	free(s_blur);
	free(s_blur_px);
	if(failures) {
		fprintf(stderr, "test_beta_import_jar_blur: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_beta_import_jar_blur: PASS\n");
	return 0;
}
