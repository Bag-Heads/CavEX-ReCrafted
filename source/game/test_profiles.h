#ifndef GAME_TEST_PROFILES_H
#define GAME_TEST_PROFILES_H

/* MEM1-HEADROOM item A: CW_TEST_PROFILES selects whether the test-only run
 * drivers are in the binary.
 *   1 (default here, every PC build, today's Wii build): host_vehicle_smoke_8m
 *     (vehicle_smoke_script.[ch] + the vehicle_smoke_probe producers) and
 *     split_nether_death_3m (split_nether_death_script.[ch] + its main.c half
 *     and server_local.c's test-only lethal hook) are compiled in.
 *   0 (the Wii Makefile's CW_TEST_PROFILES=0, the shipping .dol): those three
 *     .c files are not built, the headers below turn every "armed" predicate
 *     into a constant false (so each call site folds away) and the two
 *     profile names fail --cw-profile with "not in this build". Every other
 *     profile (split_dims_6m, split_play_8m, split_offer_piston_2m,
 *     perf_stress, far_*, mp_*, ...) is unchanged.
 * The Makefile gives a CW_TEST_PROFILES=1 Wii build its own object dir,
 * artifact name and a "-testprof" build-ID suffix (Makefile, CW_TEST_PROFILES
 * block). */
#ifndef CW_TEST_PROFILES
#define CW_TEST_PROFILES 1
#endif

/* pickup_reload_3m (PICKUP-WII-ROW, source/network/server_local.c): the
 * test-only stack one fresh-world run drops at the player, and its arm (main
 * only, from that profile). The collector contract names the same values
 * (tools/pickup_reload_evidence.py). */
#include <stdbool.h>
#define PICKUP_ROW_ID 264 /* ITEM_DIAMOND */
#define PICKUP_ROW_N 37
#if CW_TEST_PROFILES
void server_local_pickup_row_arm(bool on);
#else
static inline void server_local_pickup_row_arm(bool on) {
	(void)on;
}
#endif

/* split_menus_perf_5m (SPLITMENU-PERF, source/network/server_local.c): the
 * measurement robot's container row and filled bags, and its arm (main only,
 * from that profile). `rig_folder` is the one folder name the robot creates
 * (a static string; worlds whose folder does not start with it are refused);
 * NULL disarms. */
#if CW_TEST_PROFILES
void server_local_split_menus_perf_arm(const char* rig_folder);
#else
static inline void server_local_split_menus_perf_arm(const char* rig_folder) {
	(void)rig_folder;
}
#endif

#endif
