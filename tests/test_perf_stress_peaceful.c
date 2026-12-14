#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/hw_run.h"

/* Regression test for AGENTS.md §8 / Fable follow-up #2:
 * perf_stress_5m intentionally spawns MOB_SPAWN_CAP hostile mobs at midnight
 * around the stationary host, so hw_run_profile_forces_peaceful() MUST stay
 * false (Peaceful would delete every stress mob on tick 1 and neuter
 * debug.sleep_spawn_stress). Unattended survival is instead saved with the
 * profile in tools/stage_wii_dol.ps1 via debug.perf_stress_hold_health_int=1
 * and experimental.local_splitscreen=0. */
static void test_stage_script_profile_defaults(void) {
	FILE* f = fopen("tools/stage_wii_dol.ps1", "rb");
	assert(f != NULL);
	assert(fseek(f, 0, SEEK_END) == 0);
	long sz = ftell(f);
	assert(sz > 0);
	rewind(f);
	char* buf = malloc((size_t)sz + 1);
	assert(buf != NULL);
	assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
	buf[sz] = '\0';
	fclose(f);

	assert(strstr(buf,
				  "if($Profile -eq \"perf_stress_5m\" -and -not $ServiceDiagnostic)")
		   != NULL);
	assert(strstr(buf, "--cw-set debug.perf_stress_hold_health_int=1") != NULL);
	assert(strstr(buf, "--cw-set experimental.local_splitscreen=0") != NULL);
	free(buf);
}

int main(void) {
	enum hw_run_profile profile;
	assert(hw_run_profile_from_name("perf_stress_5m", &profile));
	assert(profile == HW_RUN_PROFILE_PERF_STRESS_5M);
	assert(!hw_run_profile_forces_peaceful(HW_RUN_PROFILE_PERF_STRESS_5M));

	/* Existing Peaceful profiles stay Peaceful. */
	assert(hw_run_profile_forces_peaceful(HW_RUN_PROFILE_SPLIT_DIMS_6M));
	assert(hw_run_profile_forces_peaceful(HW_RUN_PROFILE_SPLIT_NETHER_DEATH_3M));

	/* Non-Peaceful profiles remain unchanged. */
	assert(!hw_run_profile_forces_peaceful(HW_RUN_PROFILE_FAR_WALK_6M));
	assert(!hw_run_profile_forces_peaceful(HW_RUN_PROFILE_FAR_IDLE_2M));
	assert(!hw_run_profile_forces_peaceful(HW_RUN_PROFILE_SPLIT_PLAY_8M));
	assert(!hw_run_profile_forces_peaceful(HW_RUN_PROFILE_REDSTONE_CLOCK_2M));

	test_stage_script_profile_defaults();

	printf("test_perf_stress_peaceful: PASS\n");
	return 0;
}
