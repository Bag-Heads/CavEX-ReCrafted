/* Read-only rig witness. Called only by an armed expect_recovery journey. */
#ifndef NEW_PLAYER_RECOVERY_H
#define NEW_PLAYER_RECOVERY_H
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int npj_recovery_files(const char* world) {
	/* Main-thread-only witness; keep these off the Wii frame stack. */
	static char path[1024], found[1024];
	unsigned count = 0;
	for(int dim = 0; dim < 2; dim++) {
		if(snprintf(path, sizeof path, "%s/quarantine/%s", world, dim ? "DIM-1" : "DIM0") >= (int)sizeof path) return -1;
		DIR* dir = opendir(path);
		if(!dir) { if(errno != ENOENT) return -1; continue; }
		struct dirent* entry;
		while((entry = readdir(dir))) {
			size_t n = strlen(entry->d_name);
			if(n >= 4 && !strcmp(entry->d_name+n-4, ".bin")) {
				count++;
				if(snprintf(found, sizeof found, "%s/%s", path, entry->d_name) >= (int)sizeof found) {
					closedir(dir); return -1;
				}
			}
		}
		closedir(dir);
	}
	if(count != 1) return count ? -1 : 0;
	if(snprintf(path, sizeof path, "%s/npj-damaged.bin", world) >= (int)sizeof path) return -1;
	FILE* expected = fopen(path, "rb");
	FILE* actual = fopen(found, "rb");
	if(!expected || !actual) {
		if(expected) fclose(expected);
		if(actual) fclose(actual);
		return -1;
	}
	static unsigned char a[512], b[512];
	bool same = true;
	size_t total = 0, na, nb;
	do {
		na = fread(a, 1, sizeof a, expected); nb = fread(b, 1, sizeof b, actual);
		total += na;
		if(na != nb || memcmp(a, b, na)) same = false;
	} while(same && na == sizeof a);
	if(ferror(expected) || ferror(actual)) same = false;
	if(fclose(expected)) same = false;
	if(fclose(actual)) same = false;
	return same && total ? 1 : -1;
}

struct npj_recovery_poll {
	uint32_t last_ms;
	int result;
	bool polled;
};
static int npj_recovery_poll(struct npj_recovery_poll* poll,
	const char* world, uint32_t ms) {
	if(!poll->polled || ms - poll->last_ms >= 1000u) {
		poll->polled = true;
		poll->last_ms = ms;
		poll->result = npj_recovery_files(world);
	}
	return poll->result;
}
#endif
