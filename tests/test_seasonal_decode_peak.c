/*
	SEASONAL-OVERLAY-GEN part A, round 4 (escalation; Astra r3 blockers 1 + 3).

	The REAL allocation peak of every seasonal decode held beside the normal
	terrain sheet, measured (not computed): malloc / calloc / realloc / free
	and fopen are wrapped (-Wl,--wrap). A measuring window opens at each
	fopen of a ".../seasonal/..." file and closes at the next fopen (or at
	the first allocation >= 128 KiB, which is the atlas itself, never a
	seasonal buffer). A realloc counts old + new together (a moving realloc
	holds both). The production path is used unchanged: tex_seasonal_refresh
	+ tex_atlas_block("terrain.png"), as tex_init does.

	  P1 a VALID 64x64 RGBA8 tile padded to exactly the encoded cap
	     (24,640 B): the real peak stays <= 64 KiB (refused and counted, the
	     sheet keeps its normal tile) -- Astra r3: input + lodepng's IDAT
	     copy + scanlines alone are 65,728 B.
	  P2 the same tile padded to 18,000 B is applied, real peak <= 64 KiB
	     and <= the bound the loader recorded (the bound is sound).
	  P3 files the loader accepts or refuses on its own: a noise tile
	     (Huffman stream, the inflater's end-of-stream growth), a palette
	     tile, a 16-bit grey tile, an interlaced tile, a stored block that
	     claims 65,535 more bytes at the end of the stream. Every real peak
	     <= 64 KiB; every applied one <= the recorded bound.
	  P4 the four 64 px light layers + a tile: whole-load real peak (lists
	     held) <= 64 KiB.
	  A1 legacy chest set, all-or-nothing under faults: the k-th open of a
	     legacy file fails (k = 1..15), then the N-th tile-sized allocation
	     fails (N = 1.. until no fault fires): the atlas is ALWAYS either the
	     no-chest atlas or the full-set atlas, never a mix.
*/
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

#include "config.h"
#include "game/game_state.h"
#include "game/seasonal.h"
#include "graphics/texture_atlas.h"
#include "lodepng/lodepng.h"
#include "platform/texture.h"
#include "support/test_fixture_dir.h"

#define CEILING (64u * 1024u)

static unsigned failures;
static void check(bool c, const char* label) {
	printf("%s %s\n", c ? "ok  " : "FAIL", label);
	if(!c)
		failures++;
}

/* ---- allocation + fopen wrappers ---- */
void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);
void __real_free(void*);
FILE* __real_fopen(const char*, const char*);

#define TBL_SIZE (1u << 18)
static void* s_ptr[TBL_SIZE];
static size_t s_size[TBL_SIZE];
#define TOMB ((void*)1)
static size_t s_live;
static bool s_track;

struct window {
	char name[96];
	size_t peak; /* over the live bytes when the file was opened */
};
static struct window s_win[64];
static size_t s_win_n;
static bool s_win_open;
static size_t s_win_base;
static bool s_span_open; /* first seasonal open of this load seen */
static size_t s_span_base, s_span_peak;

/* fault injection */
static const char* s_fail_open_match;
static int s_fail_open_at; /* 1-based among matching opens; 0 = off */
static int s_open_seen;
static int s_fail_alloc_at; /* 1-based among tile-sized allocs in the legacy span */
static int s_alloc_seen;
static bool s_fault_fired;
static bool s_in_legacy;

static size_t slot_of(void* p) {
	uintptr_t x = (uintptr_t)p;
	x ^= x >> 17;
	x *= 0xED5AD4BBu;
	x ^= x >> 11;
	return (size_t)(x & (TBL_SIZE - 1));
}
static void touch(size_t live) {
	if(!s_win_open)
		return;
	if(live > s_win_base && live - s_win_base > s_win[s_win_n - 1].peak)
		s_win[s_win_n - 1].peak = live - s_win_base;
	if(live > s_span_base && live - s_span_base > s_span_peak)
		s_span_peak = live - s_span_base;
}
static void note_alloc(void* p, size_t n) {
	if(!p)
		return;
	if(n >= 128u * 1024u)
		s_win_open = false; /* the atlas / sheet: the seasonal pass is over */
	size_t i = slot_of(p);
	while(s_ptr[i] && s_ptr[i] != TOMB)
		i = (i + 1) & (TBL_SIZE - 1);
	s_ptr[i] = p;
	s_size[i] = n;
	s_live += n;
	touch(s_live);
}
static size_t note_free(void* p) {
	if(!p)
		return 0;
	size_t i = slot_of(p);
	while(s_ptr[i]) {
		if(s_ptr[i] == p) {
			s_live -= s_size[i];
			s_ptr[i] = TOMB;
			return s_size[i];
		}
		i = (i + 1) & (TBL_SIZE - 1);
	}
	return 0;
}
static bool alloc_fault(size_t n) {
	if(!s_track || !s_in_legacy || !s_fail_alloc_at || n < 512 || n > CEILING)
		return false;
	if(++s_alloc_seen != s_fail_alloc_at)
		return false;
	s_fault_fired = true;
	return true;
}
void* __wrap_malloc(size_t n) {
	if(alloc_fault(n))
		return NULL;
	void* p = __real_malloc(n);
	if(s_track)
		note_alloc(p, n);
	return p;
}
void* __wrap_calloc(size_t a, size_t b) {
	if(alloc_fault(a * b))
		return NULL;
	void* p = __real_calloc(a, b);
	if(s_track)
		note_alloc(p, a * b);
	return p;
}
void* __wrap_realloc(void* old, size_t n) {
	if(alloc_fault(n))
		return NULL;
	void* p = __real_realloc(old, n);
	if(s_track && p) {
		size_t was = note_free(old);
		note_alloc(p, n);
		touch(s_live + was); /* a moving realloc holds old + new at once */
	}
	return p;
}
void __wrap_free(void* p) {
	if(s_track)
		note_free(p);
	__real_free(p);
}
FILE* __wrap_fopen(const char* path, const char* mode) {
	if(s_track && path) {
		bool seasonal = strstr(path, "/seasonal/") != NULL;
		s_win_open = false;
		s_in_legacy = strstr(path, "/seasonal/christmas_") != NULL;
		if(s_fail_open_match && s_fail_open_at && strstr(path, s_fail_open_match)
		   && ++s_open_seen == s_fail_open_at) {
			s_fault_fired = true;
			return NULL;
		}
		if(seasonal && s_win_n < sizeof(s_win) / sizeof(s_win[0])) {
			if(!s_span_open) {
				s_span_open = true;
				s_span_base = s_live;
				s_span_peak = 0;
			}
			struct window* w = &s_win[s_win_n++];
			const char* tail = strstr(path, "/seasonal/") + 10;
			snprintf(w->name, sizeof w->name, "%s", tail);
			w->peak = 0;
			s_win_base = s_live;
			s_win_open = true;
		}
	}
	return __real_fopen(path, mode);
}

static size_t win_peak(const char* name) {
	size_t best = 0;
	bool found = false;
	for(size_t k = 0; k < s_win_n; k++)
		if(strstr(s_win[k].name, name)) {
			found = true;
			if(s_win[k].peak > best)
				best = s_win[k].peak;
		}
	if(!found)
		printf("     (no open of %s seen)\n", name);
	return found ? best : (size_t)-1;
}

/* ---- fixture ---- */
static char g_fixture[160];

static void mkdir_p(const char* path) {
	char buf[400];
	snprintf(buf, sizeof buf, "%.399s", path);
	for(char* p = buf + 1; *p; p++)
		if(*p == '/') {
			*p = '\0';
			MKDIR(buf);
			*p = '/';
		}
	MKDIR(buf);
}
static void put_bytes(const char* pack, const char* rel, const void* p, size_t n) {
	char path[400], dir[400];
	snprintf(path, sizeof path, "%s/%s/%s", g_fixture, pack, rel);
	snprintf(dir, sizeof dir, "%s", path);
	*strrchr(dir, '/') = '\0';
	mkdir_p(dir);
	FILE* f = __real_fopen(path, "wb");
	assert(f);
	assert(fwrite(p, 1, n, f) == n);
	fclose(f);
}
static void rm(const char* pack, const char* rel) {
	char path[400];
	snprintf(path, sizeof path, "%s/%s/%s", g_fixture, pack, rel);
	remove(path);
}
static uint8_t* noise(unsigned w, unsigned h, uint32_t seed, unsigned bytes_px) {
	uint8_t* img = malloc((size_t)w * h * bytes_px);
	assert(img);
	uint32_t x = seed * 2654435761u + 7u;
	for(size_t k = 0; k < (size_t)w * h * bytes_px; k++) {
		x = x * 1103515245u + 12345u;
		img[k] = (uint8_t)(x >> 16);
		if(bytes_px == 4 && k % 4 == 3)
			img[k] = 255;
	}
	return img;
}
/* Encode with explicit PNG colour type / depth / interlace / deflate type. */
static unsigned char* encode(const uint8_t* img, unsigned w, unsigned h,
							 LodePNGColorType raw_ct, unsigned raw_depth,
							 LodePNGColorType png_ct, unsigned png_depth,
							 unsigned interlace, unsigned btype, size_t* n) {
	LodePNGState st;
	lodepng_state_init(&st);
	st.info_raw.colortype = raw_ct;
	st.info_raw.bitdepth = raw_depth;
	st.info_png.color.colortype = png_ct;
	st.info_png.color.bitdepth = png_depth;
	st.info_png.interlace_method = interlace;
	st.encoder.auto_convert = 0;
	st.encoder.zlibsettings.btype = btype;
	unsigned char* png = NULL;
	*n = 0;
	unsigned err = lodepng_encode(&png, n, img, w, h, &st);
	if(err)
		printf("     encode error %u: %s\n", err, lodepng_error_text(err));
	assert(!err);
	lodepng_state_cleanup(&st);
	return png;
}
/* A valid PNG grown to exactly `total` bytes with one ignorable ancillary
 * chunk ("juNk") in front of IEND. */
static unsigned char* pad_to(const unsigned char* png, size_t n, size_t total) {
	assert(total >= n + 12);
	size_t len = total - n - 12;
	unsigned char* data = calloc(1, len ? len : 1);
	unsigned char* chunk = NULL;
	size_t cn = 0;
	assert(lodepng_chunk_create(&chunk, &cn, (unsigned)len, "juNk", data) == 0);
	assert(cn == len + 12);
	unsigned char* out = malloc(total);
	memcpy(out, png, n - 12);
	memcpy(out + n - 12, chunk, cn);
	memcpy(out + n - 12 + cn, png + n - 12, 12);
	free(chunk);
	free(data);
	return out;
}
/* 64x64 RGBA8 whose zlib stream is: one stored block with every scanline,
 * then a FINAL stored block that claims 65,535 bytes it does not have. */
static unsigned char* overshoot_png(size_t* n) {
	enum { W = 64, H = 64, RAW = H * (1 + W * 4) };
	size_t zn = 2 + 5 + RAW + 5 + 8;
	unsigned char* z = calloc(1, zn);
	size_t o = 0;
	z[o++] = 0x78;
	z[o++] = 0x01;
	z[o++] = 0x00; /* BFINAL 0, stored */
	z[o++] = (unsigned char)(RAW & 0xFF);
	z[o++] = (unsigned char)(RAW >> 8);
	z[o++] = (unsigned char)(~RAW & 0xFF);
	z[o++] = (unsigned char)((~RAW >> 8) & 0xFF);
	o += RAW; /* zero scanlines: filter 0, transparent black */
	z[o++] = 0x01; /* BFINAL 1, stored */
	z[o++] = 0xFF;
	z[o++] = 0xFF;
	z[o++] = 0x00;
	z[o++] = 0x00;
	o += 8;
	assert(o == zn);
	static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
	unsigned char ihdr[13] = {0, 0, 0, W, 0, 0, 0, H, 8, 6, 0, 0, 0};
	unsigned char* out = malloc(8);
	memcpy(out, sig, 8);
	size_t on = 8;
	assert(lodepng_chunk_create(&out, &on, 13, "IHDR", ihdr) == 0);
	assert(lodepng_chunk_create(&out, &on, (unsigned)zn, "IDAT", z) == 0);
	assert(lodepng_chunk_create(&out, &on, 0, "IEND", NULL) == 0);
	free(z);
	*n = on;
	return out;
}

static uint8_t* g_atlas;
static size_t g_aw, g_ah;
static uint64_t fnv(const void* p, size_t n) {
	const uint8_t* b = p;
	uint64_t h = 1469598103934665603ull;
	for(size_t k = 0; k < n; k++)
		h = (h ^ b[k]) * 1099511628211ull;
	return h;
}
/* One December (or other) read of <pack>/terrain.png through the seasonal
 * pass and the atlas cut, measured. */
static uint64_t load(const char* pack, int mmdd) {
	char root[300];
	snprintf(root, sizeof root, "%s/%s", g_fixture, pack);
	assert(config_set_string(&gstate.config_user, "paths.texturepack", root));
	assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date", mmdd));
	tex_seasonal_refresh();
	free(g_atlas);
	g_atlas = NULL;
	s_win_n = 0;
	s_win_open = false;
	s_span_open = false;
	s_span_peak = 0;
	s_open_seen = 0;
	s_alloc_seen = 0;
	s_fault_fired = false;
	s_in_legacy = false;
	s_track = true;
	g_atlas = tex_atlas_block("terrain.png", &g_aw, &g_ah);
	s_track = false;
	s_win_open = false;
	assert(g_atlas);
	return fnv(g_atlas, g_aw * g_ah * 4);
}

static void put_sheet(const char* pack, unsigned side) {
	uint8_t* t = calloc((size_t)side * side, 4);
	unsigned tile = side / 16;
	for(size_t k = 0; k < (size_t)side * side; k++) {
		t[k * 4 + 0] = (uint8_t)((k % side) / tile * 16);
		t[k * 4 + 1] = (uint8_t)((k / side) / tile * 16);
		t[k * 4 + 2] = (uint8_t)(90 + (k % side) % tile);
		t[k * 4 + 3] = 255;
	}
	unsigned char* png = NULL;
	size_t n = 0;
	assert(lodepng_encode32(&png, &n, t, side, side) == 0);
	put_bytes(pack, "terrain.png", png, n);
	free(png);
	free(t);
}

/* One 64 px case: the file as terrain/81.png of a fresh look at pack p64. */
static void case64(const char* label, unsigned char* png, size_t n,
				   uint64_t normal, bool must_apply, bool must_refuse) {
	put_bytes("p64", "seasonal/christmas/terrain/81.png", png, n);
	uint64_t h = load("p64", 1215);
	const struct tex_seasonal_stats* st = tex_seasonal_stats();
	size_t real = win_peak("terrain/81.png");
	bool applied = st->tiles_applied == 1 && h != normal;
	bool refused = st->tiles_applied == 0 && h == normal;
	printf("     %-34s %6zu B file: real peak %6zu B, recorded bound %6zu B, %s, ceiling refusals %u\n",
		   label, n, real, st->decoder_peak_bytes,
		   applied ? "APPLIED" : refused ? "refused" : "MIXED?", st->ceiling_refusals);
	char msg[200];
	snprintf(msg, sizeof msg, "%s: real allocation peak <= 64 KiB", label);
	check(real <= CEILING, msg);
	snprintf(msg, sizeof msg, "%s: applied whole or refused whole (normal tile)", label);
	check(applied || refused, msg);
	if(applied) {
		snprintf(msg, sizeof msg, "%s: real peak <= the bound the loader recorded", label);
		check(real <= st->decoder_peak_bytes && st->decoder_peak_bytes <= CEILING, msg);
	}
	if(must_apply) {
		snprintf(msg, sizeof msg, "%s: applied", label);
		check(applied, msg);
	}
	if(must_refuse) {
		snprintf(msg, sizeof msg, "%s: refused", label);
		check(refused, msg);
	}
	rm("p64", "seasonal/christmas/terrain/81.png");
	free(png);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	char path[300];
	test_fixture_dir("test_seasonal_decode_peak", g_fixture, sizeof g_fixture);
	MKDIR(g_fixture);
	snprintf(path, sizeof path, "%s/config.json", g_fixture);
	FILE* cf = __real_fopen(path, "wb");
	assert(cf);
	fputs("{}", cf);
	fclose(cf);
	assert(config_create(&gstate.config_user, path));

	/* ---- 64 px pack ---- */
	put_sheet("p64", 1024);
	uint64_t normal64 = load("p64", 1215);
	size_t cap = seasonal_encoded_cap(64, 64);
	check(cap == 24640, "the 64 px encoded cap is 24,640 B");
	{
		uint8_t* img = noise(64, 64, 81, 4);
		size_t n = 0;
		/* stored blocks: the largest honest encoding of the tile */
		unsigned char* png = encode(img, 64, 64, LCT_RGBA, 8, LCT_RGBA, 8, 0, 0, &n);
		printf("     stored 64x64 RGBA8 tile: %zu B\n", n);
		case64("P1 padded to the cap", pad_to(png, n, cap), cap, normal64, false, false);
		case64("P2 padded to 18,000 B", pad_to(png, n, 18000), 18000, normal64, true, false);
		free(png);
		size_t hn = 0;
		unsigned char* huff = encode(img, 64, 64, LCT_RGBA, 8, LCT_RGBA, 8, 0, 2, &hn);
		case64("P3 noise tile (Huffman)", huff, hn, normal64, false, false);
		size_t in = 0;
		unsigned char* inter = encode(img, 64, 64, LCT_RGBA, 8, LCT_RGBA, 8, 1, 2, &in);
		case64("P3 interlaced noise tile", inter, in, normal64, false, false);
		free(img);
	}
	{
		/* palette: 4 colours, compressible */
		uint8_t* img = calloc(64 * 64, 4);
		for(int k = 0; k < 64 * 64; k++) {
			int c = (k / 7 + k / 64) & 3;
			img[k * 4 + 0] = (uint8_t)(c * 80);
			img[k * 4 + 1] = (uint8_t)(255 - c * 60);
			img[k * 4 + 2] = 30;
			img[k * 4 + 3] = 255;
		}
		LodePNGState st;
		lodepng_state_init(&st);
		st.info_raw.colortype = LCT_RGBA;
		st.info_raw.bitdepth = 8;
		st.info_png.color.colortype = LCT_PALETTE;
		st.info_png.color.bitdepth = 8;
		for(int c = 0; c < 4; c++)
			assert(lodepng_palette_add(&st.info_png.color, (unsigned char)(c * 80),
									   (unsigned char)(255 - c * 60), 30, 255) == 0);
		st.encoder.auto_convert = 0;
		unsigned char* png = NULL;
		size_t n = 0;
		assert(lodepng_encode(&png, &n, img, 64, 64, &st) == 0);
		lodepng_state_cleanup(&st);
		free(img);
		case64("P3 palette tile", png, n, normal64, true, false);
	}
	{
		uint8_t* img = noise(64, 64, 16, 2);
		size_t n = 0;
		unsigned char* png = encode(img, 64, 64, LCT_GREY, 16, LCT_GREY, 16, 0, 2, &n);
		free(img);
		case64("P3 16-bit grey noise tile", png, n, normal64, false, false);
	}
	{
		size_t n = 0;
		unsigned char* png = overshoot_png(&n);
		case64("P3 stored block claiming +65,535 B", png, n, normal64, false, true);
	}
	/* P4: four light layers + one tile, whole-load peak with the lists held */
	{
		static const char* const layer[4] = {"52", "53", "132", "133"};
		for(int k = 0; k < 4; k++) {
			uint8_t* img = calloc(64 * 64, 4);
			for(int b = 0; b < 9; b++) {
				int bx = 4 + (b % 3) * 20 + k, by = 6 + (b / 3) * 18;
				for(int y = 0; y < 4; y++)
					for(int x = 0; x < 4; x++) {
						uint8_t* p = img + ((by + y) * 64 + bx + x) * 4;
						p[0] = 240;
						p[1] = (uint8_t)(60 + 20 * b);
						p[2] = 30;
						p[3] = 255;
					}
			}
			unsigned char* png = NULL;
			size_t n = 0;
			assert(lodepng_encode32(&png, &n, img, 64, 64) == 0);
			char rel[96];
			snprintf(rel, sizeof rel, "seasonal/christmas/terrain-lights/%s.png", layer[k]);
			put_bytes("p64", rel, png, n);
			free(png);
			free(img);
		}
		uint8_t* img = noise(64, 64, 7, 4);
		for(int k = 0; k < 64 * 64 * 4; k++)
			img[k] &= 0xF0;
		unsigned char* png = NULL;
		size_t n = 0;
		assert(lodepng_encode32(&png, &n, img, 64, 64) == 0);
		put_bytes("p64", "seasonal/christmas/terrain/81.png", png, n);
		free(png);
		free(img);
		(void)load("p64", 1215);
		const struct tex_seasonal_stats* st = tex_seasonal_stats();
		printf("     P4 4 layers + tile (%zu B): whole-load real peak %zu B, recorded peak %zu B / decoder %zu B, layers %u, tiles %u\n",
			   n, s_span_peak, st->peak_bytes, st->decoder_peak_bytes, st->leaf_layers, st->tiles_applied);
		check(s_span_peak <= CEILING, "P4 64 px layers + tile: whole-load real peak <= 64 KiB");
		check(s_span_peak <= st->decoder_peak_bytes || s_span_peak <= st->peak_bytes,
			  "P4 the recorded peak covers the real one");
		check(st->leaf_layers == 4 && st->tiles_applied == 1, "P4 4 layers + the tile applied");
	}

	/* ---- A1 legacy chest set: all-or-nothing under faults ---- */
	static const unsigned chest[7] = {25, 26, 27, 41, 42, 57, 58};
	put_sheet("pl", 256);
	uint64_t none = load("pl", 1215);
	for(int k = 0; k < 7; k++) {
		uint8_t* img = noise(16, 16, 600 + chest[k], 4);
		unsigned char* png = NULL;
		size_t n = 0;
		assert(lodepng_encode32(&png, &n, img, 16, 16) == 0);
		char rel[64];
		snprintf(rel, sizeof rel, "seasonal/christmas_%u.png", chest[k]);
		put_bytes("pl", rel, png, n);
		free(png);
		free(img);
	}
	uint64_t all = load("pl", 1215);
	check(all != none && tex_seasonal_stats()->legacy_sets_applied == 1,
		  "A1 setup: the full legacy set applies");
	check(load("pl", 615) == none, "A1 setup: Off is the no-chest atlas");
	{
		unsigned mixed = 0, fired = 0, as_none = 0, as_all = 0;
		s_fail_open_match = "/seasonal/christmas_";
		for(int k = 1; k <= 15; k++) {
			s_fail_open_at = k;
			uint64_t h = load("pl", 1215);
			fired += s_fault_fired;
			as_none += h == none;
			as_all += h == all;
			if(h != none && h != all) {
				mixed++;
				printf("     open #%d of a legacy file fails: MIXED atlas (some chest tiles applied)\n", k);
			}
			if(s_fault_fired && h == none && tex_seasonal_stats()->legacy_sets_applied)
				mixed++;
		}
		s_fail_open_at = 0;
		s_fail_open_match = NULL;
		printf("     open faults: %u fired, %u -> no chests, %u -> full set, %u mixed\n",
			   fired, as_none, as_all, mixed);
		check(fired >= 7 && mixed == 0,
			  "A1 a failed open of any legacy file, at any point: all 7 tiles or none");
	}
	{
		unsigned mixed = 0, fired = 0, as_none = 0, as_all = 0;
		for(int n = 1; n < 2000; n++) {
			s_fail_alloc_at = n;
			uint64_t h = load("pl", 1215);
			if(!s_fault_fired)
				break;
			fired++;
			as_none += h == none;
			as_all += h == all;
			if(h != none && h != all) {
				mixed++;
				if(mixed <= 5)
					printf("     allocation #%d in the legacy pass fails: MIXED atlas\n", n);
			}
		}
		s_fail_alloc_at = 0;
		printf("     allocation faults: %u fired, %u -> no chests, %u -> full set, %u mixed\n",
			   fired, as_none, as_all, mixed);
		check(fired >= 7 && mixed == 0,
			  "A1 a failed allocation at any point of the legacy pass: all 7 tiles or none");
		check(load("pl", 1215) == all, "A1 no fault: the full set again");
	}

	free(g_atlas);
	test_fixture_dir_cleanup(g_fixture);
	printf("%s (%u failure%s)\n", failures ? "FAILED" : "test_seasonal_decode_peak: all passed",
		   failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
