#ifndef CAVEWII_STAGE_RUN_MODE_H
#define CAVEWII_STAGE_RUN_MODE_H

#include "stage_fetch_path.h"

/* Optional request-local metadata BEFORE the paths; never a game argument.
 * No flag delegates to the old parser, including its spaced-path rules. */
static inline int cw_stage_run_request(const char* line, char* dol,
									 size_t dol_cap, char* args, size_t args_cap,
									 int* have, int* ios_reload) {
	*ios_reload = 0;
	const char* p = cw_stage_skip_tokens(line, 1);
	if(p && strncmp(p, "ios_reload=", 11) == 0) {
		if(strncmp(p, "ios_reload=58", 13) != 0 ||
		   (p[13] && !cw_stage_is_blank(p[13])))
			return CW_FETCH_PATH_CONTROL;
		/* The flag takes the verb's place for the existing two-path parser. */
		int rc = cw_stage_two_paths(p, dol, dol_cap, args, args_cap, have);
		if(rc == CW_FETCH_PATH_OK)
			*ios_reload = 58;
		return rc;
	}
	return cw_stage_two_paths(line, dol, dol_cap, args, args_cap, have);
}

#endif
