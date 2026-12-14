/* IMPORTUX: read only the player's pre-1.6 asset store. Included by
 * beta_import.c so the scratch tree uses the importer's owned-tree cleanup.
 * JSON and objects are streamed; no index/object-sized allocation in MEM1.
 * Limits fail explicitly: 4 MiB index, 8192 entries, depth 16, 255-byte
 * strings, 64 MiB/object, 512 MiB total materialized audio. */

typedef struct {
	uint32_t h[5];
	uint64_t bytes;
	uint8_t block[64];
	size_t fill;
} asset_sha1;

static uint32_t asset_rol(uint32_t v, unsigned n) {
	return (v << n) | (v >> (32 - n));
}

static void asset_sha1_block(asset_sha1* s) {
	uint32_t w[80];
	for(unsigned i = 0; i < 16; i++) {
		const uint8_t* p = s->block + i * 4;
		w[i] = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
	}
	for(unsigned i = 16; i < 80; i++)
		w[i] = asset_rol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
	uint32_t a=s->h[0], b=s->h[1], c=s->h[2], d=s->h[3], e=s->h[4];
	for(unsigned i = 0; i < 80; i++) {
		uint32_t f, k;
		if(i < 20) { f=(b & c) | (~b & d); k=0x5a827999; }
		else if(i < 40) { f=b ^ c ^ d; k=0x6ed9eba1; }
		else if(i < 60) { f=(b & c) | (b & d) | (c & d); k=0x8f1bbcdc; }
		else { f=b ^ c ^ d; k=0xca62c1d6; }
		uint32_t t = asset_rol(a, 5) + f + e + k + w[i];
		e=d; d=c; c=asset_rol(b, 30); b=a; a=t;
	}
	s->h[0]+=a; s->h[1]+=b; s->h[2]+=c; s->h[3]+=d; s->h[4]+=e;
}

static void asset_sha1_add(asset_sha1* s, const uint8_t* p, size_t n) {
	s->bytes += n;
	while(n--) {
		s->block[s->fill++] = *p++;
		if(s->fill == 64) { asset_sha1_block(s); s->fill = 0; }
	}
}

static void asset_sha1_hex(asset_sha1* s, char out[41]) {
	uint64_t bits = s->bytes * 8;
	uint8_t pad = 0x80;
	asset_sha1_add(s, &pad, 1);
	pad = 0;
	while(s->fill != 56) asset_sha1_add(s, &pad, 1);
	for(int i = 7; i >= 0; i--) {
		uint8_t b = (uint8_t)(bits >> (i * 8));
		asset_sha1_add(s, &b, 1);
	}
	for(unsigned i = 0; i < 20; i++)
		sprintf(out + i * 2, "%02x", (unsigned)((s->h[i / 4] >> (24 - 8 * (i % 4))) & 255));
}

typedef struct {
	FILE* f;
	int c;
	unsigned bytes, entries;
	unsigned done, total;
	unsigned materialized, missing;
	uint64_t copied;
	bool ok;
	bool count_only;
	bi_ctx* ctx;
	const char* error;
} asset_json;

static bool asset_error(asset_json* j, const char* why) {
	j->ok = false;
	if(!j->error) j->error = why;
	return false;
}

static void asset_next(asset_json* j) {
	if(!j->ok) { j->c = EOF; return; }
	if(++j->bytes > 4u * 1024u * 1024u) {
		asset_error(j, "Asset index exceeds 4 MiB limit"); j->c = EOF; return;
	}
	if(!(j->bytes & 4095) && bi_cancel_requested(j->ctx)) {
		asset_error(j, "Import cancelled"); j->c = EOF; return;
	}
	j->c = fgetc(j->f);
}

static void asset_ws(asset_json* j) {
	while(j->c == ' ' || j->c == '\n' || j->c == '\r' || j->c == '\t') asset_next(j);
}

static bool asset_take(asset_json* j, int c) {
	asset_ws(j);
	if(!j->ok || j->c != c) return asset_error(j, "Malformed pre-1.6 asset index");
	asset_next(j);
	return j->ok;
}

static bool asset_string(asset_json* j, char out[256]) {
	if(!asset_take(j, '"')) return false;
	size_t n = 0;
	while(j->ok && j->c != '"') {
		int c = j->c;
		if(c < 32 || n == 255) return asset_error(j, "Invalid or oversized asset index string");
		asset_next(j);
		if(c == '\\') {
			c = j->c;
			asset_next(j);
			switch(c) {
				case '"': case '\\': case '/': break;
				case 'b': c='\b'; break; case 'f': c='\f'; break;
				case 'n': c='\n'; break; case 'r': c='\r'; break; case 't': c='\t'; break;
				case 'u': {
					unsigned v = 0;
					for(int i=0; i<4; i++) {
						int h = j->c;
						if(h >= '0' && h <= '9') h -= '0';
						else if(h >= 'a' && h <= 'f') h -= 'a' - 10;
						else if(h >= 'A' && h <= 'F') h -= 'A' - 10;
						else return asset_error(j, "Invalid asset index escape");
						v = v * 16 + h; asset_next(j);
					}
					/* The pre-1.6 logical paths/hash fields are ASCII. */
					if(!v || v > 127) return asset_error(j, "Unsupported asset index escape");
					c = (int)v; break;
				}
				default: return asset_error(j, "Invalid asset index escape");
			}
		}
		out[n++] = (char)c;
	}
	out[n] = 0;
	return asset_take(j, '"');
}

static bool asset_number(asset_json* j, char out[64]) {
	asset_ws(j);
	size_t n = 0;
	while(j->c > 0 && strchr("-+0123456789.eE", j->c)) {
		if(n == 63) return asset_error(j, "Oversized asset index number");
		out[n++] = (char)j->c; asset_next(j);
	}
	out[n] = 0;
	/* Validate JSON's number grammar, including skipped metadata. */
	const char* p = out;
	if(*p == '-') p++;
	if(*p == '0') p++;
	else { if(*p < '1' || *p > '9') return asset_error(j, "Invalid asset index number"); while(isdigit((unsigned char)*p)) p++; }
	if(*p == '.') { p++; if(!isdigit((unsigned char)*p)) return asset_error(j, "Invalid asset index number"); while(isdigit((unsigned char)*p)) p++; }
	if(*p == 'e' || *p == 'E') { p++; if(*p == '+' || *p == '-') p++; if(!isdigit((unsigned char)*p)) return asset_error(j, "Invalid asset index number"); while(isdigit((unsigned char)*p)) p++; }
	return !*p || asset_error(j, "Invalid asset index number");
}

static bool asset_skip(asset_json* j, unsigned depth) {
	if(depth > 16) return asset_error(j, "Asset index nesting exceeds 16");
	asset_ws(j);
	char token[256];
	if(j->c == '"') return asset_string(j, token);
	if(j->c == '{' || j->c == '[') {
		bool object = j->c == '{'; int close = object ? '}' : ']';
		asset_next(j); asset_ws(j);
		if(j->c == close) return asset_take(j, close);
		do {
			if(object && (!asset_string(j, token) || !asset_take(j, ':'))) return false;
			if(!asset_skip(j, depth + 1)) return false;
			asset_ws(j);
			if(j->c != ',') break;
			asset_next(j);
		} while(j->ok);
		return asset_take(j, close);
	}
	const char* word = j->c == 't' ? "true" : j->c == 'f' ? "false" : j->c == 'n' ? "null" : NULL;
	if(word) { while(*word) { if(j->c != *word++) return asset_error(j, "Malformed asset index value"); asset_next(j); } return j->ok; }
	char num[64]; return asset_number(j, num);
}

/* Only relative, short, shallow FAT-safe paths. Reject before filtering so
 * an unsafe key cannot silently turn an incomplete index into success. */
static bool asset_path_ok(const char* p) {
	unsigned depth = 0;
	while(*p) {
		const char* start = p;
		while(*p && *p != '/') {
			if((unsigned char)*p < 32 || strchr("\\:*?\"<>|", *p)) return false;
			p++;
		}
		size_t n = (size_t)(p - start);
		if(!n || n > 95 || start[0] == '.' || start[n-1] == '.' || start[n-1] == ' ' || ++depth > 8) return false;
		if(*p && !*++p) return false;
	}
	return depth > 0;
}

static bool asset_audio(const char* rel) {
	const char* const dirs[] = {"sound/", "newsound/", "music/", "newmusic/", "streaming/"};
	bool prefix = false;
	for(unsigned i=0; i<5; i++) if(!strncmp(rel, dirs[i], strlen(dirs[i]))) prefix = true;
	size_t n = strlen(rel);
	if(!prefix || n <= 4) return false;
	char ext[5];
	for(unsigned i=0; i<4; i++) ext[i] = (char)tolower((unsigned char)rel[n-4+i]);
	ext[4] = 0;
	return !strcmp(ext, ".ogg") || !strcmp(ext, ".wav");
}

static bool asset_copy(asset_json* j, const char* assets, const char* scratch,
					   const char* rel, const char* hash, uint64_t size, uint8_t* buf) {
	if(strlen(hash) != 40 || strspn(hash, "0123456789abcdef") != 40)
		return asset_error(j, "Invalid asset object SHA-1");
	if(size > 64u*1024u*1024u || j->copied + size > 512u*1024u*1024u)
		return asset_error(j, "Asset audio exceeds size limit");
	char src[BI_PATH_MAX], dst[BI_PATH_MAX], parent[BI_PATH_MAX];
	if(snprintf(src, sizeof(src), "%s/objects/%.2s/%s", assets, hash, hash) >= (int)sizeof(src)
	   || !join(dst, sizeof(dst), scratch, rel)) return asset_error(j, "Asset path too long");
	if(is_file(dst)) return asset_error(j, "Duplicate asset path in index");
	errno = 0;
	FILE* in = fopen(src, "rb");
	if(!in) {
		if(errno == ENOENT) {
			j->missing++;
			fprintf(stderr, "[beta_import] skipping missing asset object %s (%s)\n",
					hash, rel);
			return true;
		}
		return asset_error(j, "Cannot read/write indexed sound object");
	}
	snprintf(parent, sizeof(parent), "%s", dst);
	char* slash = strrchr(parent, '/'); *slash = 0;
	if(!bi_mkdirs(parent)) { fclose(in); return asset_error(j, "Cannot create asset scratch folder"); }
	FILE* out = fopen(dst, "wb");
	if(!out) { fclose(in); return asset_error(j, "Cannot read/write indexed sound object"); }
	asset_sha1 sha = {{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0}, 0, {0}, 0};
	uint64_t total = 0; size_t got;
	while(j->ok && (got = fread(buf, 1, 16384, in)) > 0) {
		if(bi_cancel_requested(j->ctx)) { asset_error(j, "Import cancelled"); break; }
		total += got;
		if(total > size) { asset_error(j, "Asset object size mismatch"); break; }
		asset_sha1_add(&sha, buf, got);
		if(fwrite(buf, 1, got, out) != got) asset_error(j, "Cannot write sound object (card full?)");
	}
	if(ferror(in)) asset_error(j, "Cannot read sound object");
	fclose(in);
	if(fclose(out)) asset_error(j, "Cannot close sound object (card full?)");
	char actual[41]; asset_sha1_hex(&sha, actual);
	if(j->ok && (total != size || strcmp(actual, hash)))
		asset_error(j, "Asset object SHA-1 or size mismatch");
	if(j->ok) j->materialized++;
	j->copied += total;
	return j->ok;
}

static bool asset_objects(asset_json* j, const char* assets, const char* scratch, uint8_t* buf) {
	if(!asset_take(j, '{')) return false;
	asset_ws(j);
	if(j->c == '}') return asset_take(j, '}');
	do {
		char rel[256], key[256], value[256], hash[41] = "";
		bool have_hash = false, have_size = false;
		uint64_t size = 0;
		if(++j->entries > 8192) return asset_error(j, "Asset index exceeds 8192 entries");
		if(!asset_string(j, rel) || !asset_path_ok(rel)) return asset_error(j, "Unsafe asset path in index");
		if(!asset_take(j, ':') || !asset_take(j, '{')) return false;
		asset_ws(j);
		if(j->c != '}') do {
			if(!asset_string(j, key) || !asset_take(j, ':')) return false;
			if(!strcmp(key, "hash")) {
				if(have_hash || !asset_string(j, value) || strlen(value) != 40) return asset_error(j, "Invalid/duplicate asset hash");
				memcpy(hash, value, 41); have_hash = true;
			} else if(!strcmp(key, "size")) {
				char num[64];
				if(have_size || !asset_number(j, num) || !num[0] || strspn(num, "0123456789") != strlen(num)) return asset_error(j, "Invalid/duplicate asset size");
				for(const char* p=num; *p; p++) { if(size > UINT32_MAX / 10u) return asset_error(j, "Asset size exceeds limit"); size = size*10 + *p-'0'; }
				have_size = true;
			} else if(!asset_skip(j, 1)) return false;
			asset_ws(j); if(j->c != ',') break; asset_next(j);
		} while(j->ok);
		if(!asset_take(j, '}')) return false;
		if(asset_audio(rel)) {
			if(!have_hash || !have_size) return asset_error(j, "Indexed sound lacks hash or size");
			if(j->count_only) {
				j->total++;
			} else {
				j->done++;
				bi_progress_set(j->ctx, BI_SOUNDS, (int)j->done, (int)j->total,
								"Verifying sounds in the asset store");
				if(!asset_copy(j, assets, scratch, rel, hash, size, buf)) return false;
			}
		}
		asset_ws(j); if(j->c != ',') break; asset_next(j);
	} while(j->ok);
	return asset_take(j, '}');
}

static void asset_parse_index(asset_json* j, const char* assets_dir,
							  const char* scratch, uint8_t* buf) {
	bool objects = false;
	asset_next(j);
	if(asset_take(j, '{')) {
		asset_ws(j);
		if(j->c != '}') do {
			char key[256];
			if(!asset_string(j, key) || !asset_take(j, ':')) break;
			if(!strcmp(key, "objects")) {
				if(objects) { asset_error(j, "Duplicate objects map in asset index"); break; }
				objects = true;
				if(!asset_objects(j, assets_dir, scratch, buf)) break;
			} else if(!asset_skip(j, 1)) break;
			asset_ws(j); if(j->c != ',') break; asset_next(j);
		} while(j->ok);
		asset_take(j, '}'); asset_ws(j);
		if(j->c != EOF || !objects) asset_error(j, "Malformed pre-1.6 asset index");
	}
}

int bi_assets_import(const char* assets_dir, const char* staging_dir, bi_ctx* ctx) {
	char path[BI_PATH_MAX], scratch[BI_PATH_MAX];
	if(!join(scratch, sizeof(scratch), staging_dir, ".beta-assets-read")) {
		bi_progress_set(ctx, BI_FAILED, 0, 0, "Asset path too long"); return -1;
	}
	static const char* const index_names[] = {"indexes/pre-1.6.json", "indexes/legacy.json"};
	FILE* f = NULL;
	for(size_t i = 0; i < 2; i++) {
		if(!join(path, sizeof(path), assets_dir, index_names[i])) {
			bi_progress_set(ctx, BI_FAILED, 0, 0, "Asset path too long"); return -1;
		}
		errno = 0;
		f = fopen(path, "rb");
		if(f) break;
		if(errno != ENOENT) {
			bi_progress_set(ctx, BI_FAILED, 0, 0, "Cannot read pre-1.6 asset index"); return -1;
		}
	}
	if(!f) return 0;
	uint8_t* buf = malloc(16384);
	asset_json j = {0}; j.f=f; j.ok=true; j.ctx=ctx; j.count_only=true;
	if(!buf || !bi_mkdirs(scratch)) asset_error(&j, "Cannot create asset scratch (memory/card full?)");
	if(j.ok) asset_parse_index(&j, assets_dir, scratch, buf);
	if(j.ok && j.total > 0) {
		if(fseek(f, 0, SEEK_SET) != 0) {
			asset_error(&j, "Cannot read asset index");
		} else {
			j.bytes = 0;
			j.entries = 0;
			j.done = 0;
			j.count_only = false;
			bi_progress_set(ctx, BI_SOUNDS, 0, (int)j.total,
							"Verifying sounds in the asset store");
			asset_parse_index(&j, assets_dir, scratch, buf);
		}
	}
	if(j.ok && j.materialized == 0 && j.missing > 0)
		asset_error(&j, "Cannot find indexed sound objects");
	if(ferror(f)) asset_error(&j, "Cannot read asset index");
	fclose(f); free(buf);
	int result = j.ok ? bi_sounds_import(scratch, staging_dir, ctx) : -1;
	if(!j.ok) bi_progress_set(ctx, bi_cancel_requested(ctx) ? BI_CANCELLED : BI_FAILED, 0, 0, j.error);
	if(ctx->before_asset_cleanup) ctx->before_asset_cleanup();
	if(!bi_rmtree(scratch)) { bi_progress_set(ctx, BI_FAILED, 0, 0, "Cannot remove asset scratch folder"); result = -1; }
	return result;
}
