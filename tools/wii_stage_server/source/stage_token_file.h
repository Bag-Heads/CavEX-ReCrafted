/* Copyright (c) 2026 CaveWii_v2 contributors */
#ifndef WII_STAGE_TOKEN_FILE_H
#define WII_STAGE_TOKEN_FILE_H

#include <errno.h>
#include <stdio.h>

#include "stage_auth.h"
#include "stage_token_bootstrap.h"

static inline FILE* cw_stage_token_open(const char** path) {
	const char* paths[] = {CW_STAGE_TOKEN_PATH, CW_STAGE_TOKEN_LEGACY_PATH,
		CW_STAGE_TOKEN_OLD_CAVEX_PATH};
	for(size_t i = 0; i < sizeof paths / sizeof paths[0]; i++) {
		*path = paths[i];
		FILE* f = fopen(*path, "rb");
		/* An existing credential or a media/permission error owns priority. */
		if(f || !cw_stage_token_missing(errno))
			return f;
	}
	return NULL;
}

#endif
