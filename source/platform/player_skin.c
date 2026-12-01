/*
	Copyright (c) 2026 CaveWii_v2 contributors

	Client-side custom player skins: folder scan, header check and bounded
	decode. See player_skin.h. Cold paths only (picker open, boot, Use).
*/

#if defined(PLATFORM_WII) && defined(__GNUC__)
/* SKINS size: menu/boot-time code only (never per frame in play), compiled
 * for size inside the __bss_end ceiling, as storage_migrate.c is. Same C,
 * same results; PC builds unchanged. */
#pragma GCC optimize("Os")
#endif

#include "player_skin.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "texture_decode.h"

bool player_skin_name_ok(const char* file) {
	if(!file || !file[0] || file[0] == '.'
	   || strlen(file) >= PLAYER_SKIN_NAME_CAP)
		return false;
	return !strpbrk(file, "/\\:");
}

static bool skin_png_name(const char* name) {
	size_t n = strlen(name);
	return n > 4 && !strcasecmp(name + n - 4, ".png");
}

enum player_skin_status player_skin_check(const char* path) {
	FILE* f = path ? fopen(path, "rb") : NULL;
	if(!f)
		return PLAYER_SKIN_MISSING;
	uint8_t h[24];
	long size = -1;
	bool head = fread(h, 1, sizeof(h), f) == sizeof(h);
	if(fseek(f, 0, SEEK_END) == 0)
		size = ftell(f);
	fclose(f);
	if(size < 0)
		return PLAYER_SKIN_MISSING;
	if((unsigned long)size > PLAYER_SKIN_FILE_MAX)
		return PLAYER_SKIN_TOO_BIG;
	/* PNG signature, then the IHDR chunk: width/height big-endian. */
	if(!head || memcmp(h, "\x89PNG\r\n\x1a\n", 8) || memcmp(h + 12, "IHDR", 4))
		return PLAYER_SKIN_NOT_PNG;
	uint32_t w = (uint32_t)h[16] << 24 | (uint32_t)h[17] << 16
		| (uint32_t)h[18] << 8 | h[19];
	uint32_t ht = (uint32_t)h[20] << 24 | (uint32_t)h[21] << 16
		| (uint32_t)h[22] << 8 | h[23];
	return w == PLAYER_SKIN_W && ht == PLAYER_SKIN_H ? PLAYER_SKIN_OK
													 : PLAYER_SKIN_WRONG_SIZE;
}

uint8_t* player_skin_read(const char* path, enum player_skin_status* why) {
	enum player_skin_status s = player_skin_check(path);
	uint8_t* img = NULL;
	if(s == PLAYER_SKIN_OK) {
		size_t w, h;
		enum tex_png_decode_status ds;
		img = tex_png_decode32_bounded(path, PLAYER_SKIN_W, PLAYER_SKIN_H, &w,
									   &h, &ds);
		if(img && (w != PLAYER_SKIN_W || h != PLAYER_SKIN_H)) {
			free(img);
			img = NULL;
		}
		if(!img)
			s = PLAYER_SKIN_BROKEN;
	}
	if(why)
		*why = s;
	return img;
}

static int skin_name_cmp(const char* a, const char* b) {
	int c = strcasecmp(a, b);
	return c ? c : strcmp(a, b);
}

void player_skin_scan(const char* dir, struct player_skin_list* out) {
	if(!out)
		return;
	out->count = 0;
	DIR* d = dir ? opendir(dir) : NULL;
	if(!d)
		return;
	struct dirent* de;
	while((de = readdir(d))) {
		const char* name = de->d_name;
		if(!skin_png_name(name) || !player_skin_name_ok(name))
			continue;
		/* Keep the first PLAYER_SKIN_MAX names in order (readdir is not). */
		unsigned at = out->count;
		if(at == PLAYER_SKIN_MAX) {
			at = PLAYER_SKIN_MAX - 1;
			if(skin_name_cmp(name, out->e[at].file) >= 0)
				continue;
		} else {
			out->count++;
		}
		while(at > 0 && skin_name_cmp(out->e[at - 1].file, name) > 0) {
			out->e[at] = out->e[at - 1];
			at--;
		}
		snprintf(out->e[at].file, PLAYER_SKIN_NAME_CAP, "%s", name);
	}
	closedir(d);
	for(unsigned k = 0; k < out->count; k++) {
		char path[PLAYER_SKIN_NAME_CAP + 256];
		snprintf(path, sizeof(path), "%s/%s", dir, out->e[k].file);
		out->e[k].status = (uint8_t)player_skin_check(path);
		if(out->e[k].status)
			fprintf(stderr, "[skin] %s: not usable (reason %d)\n", path,
					out->e[k].status);
	}
}

void player_skin_display_name(const char* file, char* out, size_t cap) {
	if(!out || !cap)
		return;
	snprintf(out, cap, "%s", file ? file : "");
	size_t n = strlen(out);
	if(skin_png_name(out))
		out[n - 4] = '\0';
	for(char* p = out; *p; p++)
		if(*p == '_')
			*p = ' ';
}

const char* player_skin_reason(enum player_skin_status s) {
	/* REDTEAM 13: the size hint only for a wrong size. */
	return s == PLAYER_SKIN_WRONG_SIZE ? "Can't use: skins must be 64 by 32."
		: s == PLAYER_SKIN_OK          ? ""
									   : "Can't use this picture.";
}

const char* player_skin_config_key(unsigned player) {
	return player ? "profile.player2_skin" : "profile.player1_skin";
}
