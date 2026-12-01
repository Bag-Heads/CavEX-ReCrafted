/* GPL-3.0-or-later. Soak-only route admission and movement-command contract.
 * This is a unit proof of reader/commands, not simulated movement or Wii proof.
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "game/soak_waypoint.h"
#include "support/test_fixture_dir.h"
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir(p, 0777)
#endif

static char fixture[256], path[320];
static const char* flat = "0 64 0\n1 64 0\n2 64 0\n";

static void write_route(const char* header, const char* body) {
	FILE* f = fopen(path, "w");
	assert(f);
	assert(fprintf(f, "%s\n%s", header, body) > 0);
	assert(fclose(f) == 0);
}

static void write_bent_route(void) {
	FILE* f = fopen(path, "w");
	assert(f);
	assert(fputs("CWSOAK_ROUTE 1 build-A 12345 1 0 660 1321\n"
		"0 64 0\n1 65 0\n1 62 1\n", f) >= 0);
	for(unsigned i = 3; i < 1321; i++)
		assert(fprintf(f, "%u 62 1\n", i - 1) > 0);
	assert(fclose(f) == 0);
}

static bool open_route(struct soak_waypoint* s, unsigned seconds) {
	return soak_waypoint_open(s, path, "build-A", 12345, 1, 0, seconds);
}

enum { LONG_ROUTE_POINTS = 1605, LONG_ROUTE_ROW = 321 };

static void long_route_point(unsigned index, int* x, int* z) {
	unsigned row = index / LONG_ROUTE_ROW, column = index % LONG_ROUTE_ROW;
	*x = -2000 + (int)(row & 1 ? LONG_ROUTE_ROW - 1 - column : column);
	*z = 101 + (int)row;
}

/* Write literal bytes: fopen("w") would turn LF fixtures into CRLF on
 * Windows and hide the reader's physical-offset/text-mode regression. */
static long write_long_route_bytes(const char* newline) {
	FILE* f = fopen(path, "wb");
	assert(f);
	assert(fprintf(f, "CWSOAK_ROUTE 1 build-A 12345 1 0 660 %u%s",
		(unsigned)LONG_ROUTE_POINTS, newline) > 0);
	long first_offset = -1;
	for(unsigned i = 0; i < LONG_ROUTE_POINTS; i++) {
		int x, z;
		long_route_point(i, &x, &z);
		assert(fprintf(f, "%d 64 %d%s", x, z, newline) > 0);
		if(i == 0)
			first_offset = ftell(f);
	}
	assert(ftell(f) > BUFSIZ);
	assert(fclose(f) == 0);
	/* The token reader consumes its first terminating whitespace byte. CRLF
	 * therefore leaves LF pending after each Z token; LF leaves none. */
	return first_offset - (long)(strlen(newline) - 1);
}

static void test_binary_written_newlines_and_seek_restore(void) {
	const char* newlines[] = {"\n", "\r\n"};
	for(unsigned form = 0; form < sizeof newlines / sizeof newlines[0]; form++) {
		long first_offset = write_long_route_bytes(newlines[form]);
		struct soak_waypoint s;
		/* open scans the entire long file, reaches EOF, then seeks back and
		 * reads point zero. Both explicit newline encodings must survive. */
		assert(open_route(&s, 660));
		assert(s.count == LONG_ROUTE_POINTS && s.index == 1 && !s.failed);
		assert(ftell(s.file) == first_offset);
		for(unsigned i = 0; i < LONG_ROUTE_POINTS; i++) {
			int x, z;
			long_route_point(i, &x, &z);
			assert(s.index == i + 1 && s.x == x && s.y == 64 && s.z == z);
			long saved = ftell(s.file);
			assert(saved >= 0);
			/* The recovery reader peeks at up to sixteen successors using
			 * integer reads, then restores this same FILE's saved offset. */
			for(unsigned j = 1; j <= 16 && i + j < LONG_ROUTE_POINTS; j++) {
				int next_x, next_z;
				int64_t vx, vy, vz;
				long_route_point(i + j, &next_x, &next_z);
				assert(soak_waypoint_integer(s.file, -30000000, 30000000, &vx));
				assert(soak_waypoint_integer(s.file, 1, 124, &vy));
				assert(soak_waypoint_integer(s.file, -30000000, 30000000, &vz));
				assert(vx == next_x && vy == 64 && vz == next_z);
			}
			assert(fseek(s.file, saved, SEEK_SET) == 0);
			assert(ftell(s.file) == saved);
			assert(s.index == i + 1 && s.x == x && s.y == 64 && s.z == z);
			if(i + 1 < LONG_ROUTE_POINTS)
				assert(soak_waypoint_read(&s));
		}
		soak_waypoint_close(&s);
	}
}

static bool target(struct soak_waypoint* s, float x, float y, float z,
	uint32_t now, bool grounded, float* yaw, bool* forward, bool* jump,
	bool* sneak, bool* recover) {
	return soak_waypoint_target(s, 0, x, y, z, now, grounded,
		yaw, forward, jump, sneak, recover);
}

static void test_identity(void) {
	struct soak_waypoint s;
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 1800 3", flat);
	assert(!soak_waypoint_open(&s, path, "build-B", 12345, 1, 0, 1800));
	assert(s.failed && !s.file);
	assert(!soak_waypoint_open(&s, path, "build-A", 42, 1, 0, 1800));
	assert(!soak_waypoint_open(&s, path, "build-A", 12345, 0, 0, 1800));
	assert(!soak_waypoint_open(&s, path, "build-A", 12345, 1, -1, 1800));
	assert(!soak_waypoint_open(&s, path, "build-A", 12345, 1, 0, 660));
	assert(open_route(&s, 1800));
	soak_waypoint_close(&s);
	write_route("CWSOAK_ROUTE 2 build-A 12345 1 0 1800 3", flat);
	assert(!open_route(&s, 1800));
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 659 3", flat);
	assert(!open_route(&s, 659));
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 10801 3", flat);
	assert(!open_route(&s, 10801));
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 1800 100001", flat);
	assert(!open_route(&s, 1800));
}

static void test_bad_points(void) {
	struct soak_waypoint s;
	write_route("CWSOAK_ROUTE 1 build-A 12345", flat);
	assert(!open_route(&s, 1800));
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 1800 3", "0 0 0\n");
	assert(!open_route(&s, 1800));
	const char* bad[] = {
		"0 64 0\n",                       /* truncated second point */
		"0 64 0\n1 nope 0\n",             /* malformed coordinate */
		"0 64 0\n1 64 1\n",               /* diagonal corner cut */
		"0 64 0\n0 64 0\n",               /* repeated point */
		"0 64 0\n2 64 0\n",               /* skipped block */
		"0 64 0\n1 66 0\n",               /* ascent exceeds one */
		"0 64 0\n1 60 0\n",               /* drop exceeds three */
		"0 64 0\n30000001 64 0\n",         /* outside Beta bounds */
	};
	for(unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 1800 3", bad[i]);
		assert(!open_route(&s, 1800));
		assert(s.failed && !s.file);
	}
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 1800 3",
		"0 64 0\n1 64 0\n2 64 0\n3 64 0\n");
	assert(!open_route(&s, 1800));
	char padding[1024];
	memset(padding, ' ', sizeof padding - 1);
	padding[sizeof padding - 1] = 0;
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 1800 3", padding);
	assert(!open_route(&s, 1800));
}

static void test_overflow_tokens_refused_before_movement(void) {
	struct soak_waypoint s;
	const char* headers[] = {
		"CWSOAK_ROUTE 4294967297 build-A 12345 1 0 1800 3",
		"CWSOAK_ROUTE 18446744073709551617 build-A 12345 1 0 1800 3",
		"CWSOAK_ROUTE +3e20 build-A 12345 1 0 1800 3",
		"CWSOAK_ROUTE 1 build-A 18446744073709563961 1 0 1800 3",
		"CWSOAK_ROUTE 1 build-A 9223372036854775808 1 0 1800 3",
		"CWSOAK_ROUTE 1 build-A -9223372036854775809 1 0 1800 3",
		"CWSOAK_ROUTE 1 build-A +3e20 1 0 1800 3",
		"CWSOAK_ROUTE 1 build-A 9999999999999999999999999999999999999999999999999999999999999999999999999999999999 1 0 1800 3",
		"CWSOAK_ROUTE 1 build-A 12345 4294967297 0 1800 3",
		"CWSOAK_ROUTE 1 build-A 12345 1 4294967296 1800 3",
		"CWSOAK_ROUTE 1 build-A 12345 1 0 4294969096 3",
		"CWSOAK_ROUTE 1 build-A 12345 1 0 1800 4294967299",
		"CWSOAK_ROUTE 1 build-A 12345 1 0 1800 -4294967293",
		"CWSOAK_ROUTE 1 build-A 12345 1 0 1800 +3e20",
	};
	for(unsigned i = 0; i < sizeof headers/sizeof headers[0]; i++) {
		write_route(headers[i], flat);
		assert(!open_route(&s, 1800));
		assert(s.failed && !s.file && !s.started);
	}
	const char* points[] = {
		"4294967296 64 0\n1 64 0\n2 64 0\n",
		"-4294967296 64 0\n1 64 0\n2 64 0\n",
		"0 4294967360 0\n1 64 0\n2 64 0\n",
		"0 64 4294967296\n1 64 0\n2 64 0\n",
		"9223372036854775808 64 0\n1 64 0\n2 64 0\n",
		"-9223372036854775809 64 0\n1 64 0\n2 64 0\n",
		"+3e20 64 0\n1 64 0\n2 64 0\n",
		"0 +3e20 0\n1 64 0\n2 64 0\n",
		"0 64 +3e20\n1 64 0\n2 64 0\n",
		"9999999999999999999999999999999999999999999999999999999999999999999999999999999999 64 0\n1 64 0\n2 64 0\n",
	};
	for(unsigned i = 0; i < sizeof points/sizeof points[0]; i++) {
		write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 1800 3", points[i]);
		assert(!open_route(&s, 1800));
		assert(s.failed && !s.file && !s.started);
	}
}

static void test_commands_and_pacing(void) {
	struct soak_waypoint s;
	float yaw = 0;
	bool forward, jump, sneak, recover;
	write_bent_route();
	assert(open_route(&s, 660));
	assert(target(&s, .5F, 64, .5F, 1000, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(forward && jump && !recover && fabsf(yaw - 1.570796327F) < .001F);
	/* Arriving quickly pauses at the checked corner until its scheduled edge. */
	assert(target(&s, 1.5F, 65, .5F, 1250, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(!forward && !jump && !recover && s.index == 2);
	/* The bent prefix has radius1/max hypot(1319,1), so its first
	 * radial deadline is500.379ms rather than the old500ms index deadline. */
	assert(target(&s, 1.5F, 65, .5F, 1510, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(forward && !jump && !recover && fabsf(yaw) < .001F);
	assert(target(&s, 1.5F, 64, 1.0F, 1550, false,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(forward && !jump && sneak);
	for(unsigned i = 2; i <= 1320; i++) {
		bool active = target(&s, (float)i - .5F, 62, 1.5F,
			1000 + i * 500, true, &yaw, &forward, &jump, &sneak, &recover);
		assert(active == (i < 1320));
		assert(!recover);
	}
	assert(s.ended && !s.failed && !s.file);
	/* A geometrically reachable end cannot turn a short walk into full proof. */
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 1800 2", "0 64 0\n1 64 0\n");
	assert(open_route(&s, 1800));
	assert(target(&s, .5F, 64, .5F, 0, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(!target(&s, 1.5F, 64, .5F, 1000, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(s.failed && !strcmp(s.error, "route_exhausted_early"));
	/* Wrong current start is refusal, with no relocation command. */
	assert(open_route(&s, 1800));
	assert(!target(&s, 3.5F, 64, .5F, 0, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(s.failed && !strcmp(s.error, "route_start_mismatch") && !forward);
}

static void write_detoured_route(void) {
	static const int prefix[][2] = {
		{0,0}, {1,0}, {1,1}, {0,1}, {0,2}, {1,2}, {2,2}, {2,1}, {3,1}
	};
	FILE* f = fopen(path, "w");
	assert(f);
	assert(fputs("CWSOAK_ROUTE 1 build-A 12345 1 0 660 1326\n", f) >= 0);
	for(unsigned i = 0; i < sizeof prefix/sizeof prefix[0]; i++)
		assert(fprintf(f, "%d 64 %d\n", prefix[i][0], prefix[i][1]) > 0);
	for(unsigned x = 4; x <= 1320; x++) assert(fprintf(f, "%u 64 1\n", x) > 0);
	assert(fclose(f) == 0);
}

static void test_radial_detour_deadlines_and_prefix(void) {
	struct soak_waypoint s;
	float yaw;
	bool forward, jump, sneak, recover;
	write_detoured_route();
	assert(open_route(&s, 660));
	assert(s.origin_x == 0 && s.origin_z == 0 && s.pace_radius == 0);
	assert(fabs(s.max_radius - hypot(1320.0, 1.0)) < 1e-9);
	assert(target(&s, .5F, 64, .5F, 1000, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(target(&s, 1.5F, 64, .5F, 1510, true,
		&yaw, &forward, &jump, &sneak, &recover));
	/* sqrt2 radius gives a707.107ms deadline. The old edge-index pace
	 * would wait996.226ms at this second edge, delaying outward progress. */
	assert((uint64_t)750*(s.count-1) < (uint64_t)2*660000);
	assert(target(&s, 1.5F, 64, 1.5F, 1750, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(forward && s.index == 4 && s.x == 0 && s.z == 1);
	assert(fabs(s.pace_radius - sqrt(2.0)) < 1e-12);
	soak_waypoint_close(&s);

	assert(open_route(&s, 660));
	assert(target(&s, .5F, 64, .5F, 1000, true,
		&yaw, &forward, &jump, &sneak, &recover));
	/* The recovery seam advances with read(), while its peeks only use the
	 * integer decoder. Skipping across an inward turn retains prefix max and
	 * never resets the original run/progress/stall clocks. */
	assert(soak_waypoint_read(&s) && soak_waypoint_read(&s));
	assert(s.index == 4 && s.x == 0 && s.z == 1);
	assert(fabs(s.pace_radius - sqrt(2.0)) < 1e-12);
	assert(s.started_ms == 1000 && s.progress_ms == 1000 && s.real_progress_ms == 1000);
	assert(target(&s, .5F, 64, 1.5F, 1600, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(!forward && !jump && !recover && s.index == 4);
	assert(s.started_ms == 1000 && s.real_progress_ms == 1000);
	assert(target(&s, .5F, 64, 1.5F, 1708, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(forward && s.index == 5 && s.pace_radius == 2.0 && s.started_ms == 1000);
	soak_waypoint_close(&s);

	/* A cursor skip does not escape the original60s no-progress ceiling. */
	assert(open_route(&s, 660));
	assert(target(&s, .5F, 64, .5F, 0, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(soak_waypoint_read(&s) && soak_waypoint_read(&s));
	assert(!target(&s, .5F, 64, 1.5F, 60001, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(s.failed && !strcmp(s.error, "waypoint_stall_over60s") && !s.file);
}

static void test_radial_maximum_and_dimension_units(void) {
	struct soak_waypoint s;
	FILE* f = fopen(path, "w");
	assert(f);
	assert(fputs("CWSOAK_ROUTE 1 build-A 12345 1 0 660 2641\n", f) >= 0);
	for(int x = 0; x <= 1320; x++) assert(fprintf(f, "%d 64 0\n", x) > 0);
	for(int x = 1319; x >= 0; x--) assert(fprintf(f, "%d 64 0\n", x) > 0);
	assert(fclose(f) == 0);
	assert(open_route(&s, 660));
	assert(s.max_radius == 1320.0 && s.pace_radius == 0);
	for(unsigned i = 1; i < s.count; i++) {
		double previous = s.pace_radius;
		assert(soak_waypoint_read(&s));
		assert(s.pace_radius >= previous);
	}
	assert(s.x == 0 && s.z == 0 && s.pace_radius == 1320.0);
	soak_waypoint_close(&s);

	/* Large valid world origins and a radius squared beyond INT32_MAX.
	 * Dimension -1 keeps its own block units, with no OW8:1 conversion. */
	f = fopen(path, "w");
	assert(f);
	assert(fputs("CWSOAK_ROUTE 1 build-A -9223372036854775808 1 -1 660 50001\n", f) >= 0);
	for(int x = -30000000; x <= -29950000; x++)
		assert(fprintf(f, "%d 64 30000000\n", x) > 0);
	assert(fclose(f) == 0);
	assert(soak_waypoint_open(&s, path, "build-A", INT64_MIN, 1, -1, 660));
	assert(s.origin_x == -30000000 && s.origin_z == 30000000);
	assert(s.max_radius == 50000.0 && s.pace_radius == 0 && s.dimension == -1);
	assert(soak_waypoint_read(&s) && s.pace_radius == 1.0);
	soak_waypoint_close(&s);
	assert(!soak_waypoint_open(&s, path, "build-A", INT64_MIN, 1, 0, 660));
	assert(s.failed && !strcmp(s.error, "route_identity_mismatch"));
	/* Existing cardinal grammar already forbids every zero-radius route. */
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 660 2", "0 64 0\n0 65 0\n");
	assert(!open_route(&s, 660) && s.failed && !s.file);
}

static void test_straight_deadlines_and_grounded_gate_unchanged(void) {
	FILE* f = fopen(path, "w");
	assert(f);
	assert(fputs("CWSOAK_ROUTE 1 build-A 12345 1 0 660 1321\n", f) >= 0);
	for(unsigned x = 0; x <= 1320; x++) assert(fprintf(f, "%u 64 0\n", x) > 0);
	assert(fclose(f) == 0);
	struct soak_waypoint s;
	float yaw;
	bool forward, jump, sneak, recover;
	assert(open_route(&s, 660));
	assert(s.max_radius == 1320.0 && s.pace_radius == 0);
	assert(target(&s, .5F, 64, .5F, 1000, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(target(&s, 1.5F, 64, .5F, 1499, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(!forward && s.index == 2);
	assert(target(&s, 1.5F, 64, .5F, 1500, false,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(!forward && sneak && s.index == 2); /* no airborne advance */
	assert(target(&s, 1.5F, 64, .5F, 1500, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(forward && !jump && !recover && s.index == 3);
	for(unsigned x = 2; x <= 1320; x++) {
		bool active = target(&s, (float)x + .5F, 64, .5F, 1000 + x*500, true,
			&yaw, &forward, &jump, &sneak, &recover);
		assert(active == (x < 1320) && !recover && s.started_ms == 1000);
	}
	assert(s.ended && !s.failed && !s.file);
}

static void test_blocked_wallclock(void) {
	struct soak_waypoint s;
	float yaw;
	bool forward, jump, sneak, recover;
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 1800 3", flat);
	assert(open_route(&s, 1800));
	assert(target(&s, .5F, 64, .5F, 1000, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(target(&s, .5F, 64, .5F, 8999, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(!recover);
	for(unsigned i = 1; i <= 6; i++) {
		assert(target(&s, .5F, 64, .5F, 1000 + 8000 * i, true,
			&yaw, &forward, &jump, &sneak, &recover));
		assert(recover && s.recoveries == i);
	}
	assert(!target(&s, .5F, 64, .5F, 57000, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(s.failed && !strcmp(s.error, "too_many_local_replans"));
	/* At 660s the equivalent rate permits TWO recoveries (2.2 floored),
	 * never three; minimum-one policy only matters below 300s. */
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 660 3", flat);
	assert(open_route(&s, 660));
	assert(target(&s, .5F, 64, .5F, 0, true,
		&yaw, &forward, &jump, &sneak, &recover));
	for(unsigned i = 1; i <= 2; i++)
		assert(target(&s, .5F, 64, .5F, 8000 * i, true,
			&yaw, &forward, &jump, &sneak, &recover));
	assert(!target(&s, .5F, 64, .5F, 24000, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(s.failed);
	/* A sparse update after a loading/TPS stall cannot reset the original
	 * sixty-second no-progress deadline merely by requesting one recovery. */
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 10800 3", flat);
	assert(open_route(&s, 10800));
	assert(target(&s, .5F, 64, .5F, 0, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(!target(&s, .5F, 64, .5F, 60001, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(s.failed);
}

static void test_live_dimension_mismatch_fails_neutral(void) {
	struct soak_waypoint s;
	float yaw = 1.25F;
	bool forward = true, jump = true, sneak = true, recover = true;
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 1800 3", flat);
	assert(open_route(&s, 1800));
	assert(s.file && !s.failed);
	assert(!soak_waypoint_target(&s, -1, .5F, 64, .5F, 1000, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(s.failed && !s.file && !strcmp(s.error, "route_dimension_mismatch"));
	assert(!forward && !jump && !sneak && !recover);
}

static void test_closed_nether_loop_walks_until_duration(void) {
	struct soak_waypoint s;
	float yaw;
	bool forward, jump, sneak, recover;
	const char* closed = "0 68 0\n1 68 0\n0 68 0\n";
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 -1 1800 3", closed);
	assert(soak_waypoint_open(&s, path, "build-A", 12345, 1, -1, 1800));
	assert(s.loop && s.index == 1);
	for(uint32_t now = 0; now < 1800000; now += 1000) {
		float x = s.x + .5F, z = s.z + .5F;
		assert(soak_waypoint_target(&s, -1, x, 68, z, now, true,
			&yaw, &forward, &jump, &sneak, &recover));
		assert(!s.failed && !s.ended && !recover);
		/* At a wrap the first point is reread, then ordinary input resumes
		 * on the next frame. Neither clock nor local progress is reset. */
		if(s.index == 1) assert(s.started_ms == 0);
	}
	assert(s.file && !s.failed);
	assert(!soak_waypoint_target(&s, -1, s.x + .5F, 68, s.z + .5F,
		1800000, true, &yaw, &forward, &jump, &sneak, &recover));
	assert(s.ended && !s.failed && !s.file);

	/* A nonclosed Nether route and a closed Overworld route still pace by
	 * their radial prefix, so the new behavior is geometry and dimension bound. */
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 -1 1800 3",
		"0 68 0\n1 68 0\n2 68 0\n");
	assert(soak_waypoint_open(&s, path, "build-A", 12345, 1, -1, 1800));
	assert(!s.loop);
	assert(soak_waypoint_target(&s, -1, .5F, 68, .5F, 0, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(soak_waypoint_target(&s, -1, 1.5F, 68, .5F, 1000, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(!forward && s.index == 2);
	soak_waypoint_close(&s);
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 1800 3", closed);
	assert(open_route(&s, 1800) && !s.loop);
	assert(target(&s, .5F, 68, .5F, 0, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(target(&s, 1.5F, 68, .5F, 1000, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(!forward && s.index == 2);
	soak_waypoint_close(&s);
}

static const char* prefix_loop =
	"0 68 0\n1 68 0\n2 68 0\n2 68 1\n1 68 1\n1 68 0\n"
	"LOOP_START 1\n";

static void test_nether_prefix_runs_once_then_repeats_suffix(void) {
	struct soak_waypoint s;
	float yaw;
	bool forward, jump, sneak, recover;
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 -1 1800 6", prefix_loop);
	assert(soak_waypoint_open(&s, path, "build-A", 12345, 1, -1, 1800));
	assert(s.loop && s.loop_start_index == 1 && s.index == 1);
	assert(soak_waypoint_target(&s, -1, .5F, 68, .5F, 0, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(s.index == 2 && s.x == 1 && s.z == 0);
	assert(soak_waypoint_target(&s, -1, 1.5F, 68, .5F, 1000, true,
		&yaw, &forward, &jump, &sneak, &recover));
	for(unsigned cycle=0; cycle<3; cycle++) {
		const int x[] = {2,2,1,1};
		const int z[] = {0,1,1,0};
		for(unsigned i=0; i<4; i++) {
			assert(s.x == x[i] && s.z == z[i]);
			assert(soak_waypoint_target(&s, -1, x[i]+.5F, 68, z[i]+.5F,
				2000+cycle*4000+i*1000, true,
				&yaw, &forward, &jump, &sneak, &recover));
		}
		/* The replay successor is after the anchor; point zero never returns. */
		assert(s.index == 3 && s.x == 2 && s.z == 0);
		assert(s.started_ms == 0 && !s.failed && !s.ended);
	}
	for(uint32_t now=14000; now<1800000; now+=1000)
		assert(soak_waypoint_target(&s, -1, s.x+.5F, 68, s.z+.5F,
			now, true, &yaw, &forward, &jump, &sneak, &recover));
	assert(!soak_waypoint_target(&s, -1, s.x+.5F, 68, s.z+.5F,
		1800000, true, &yaw, &forward, &jump, &sneak, &recover));
	assert(s.ended && !s.failed && !s.file);

	/* A blocked prefix retains the original 60-second no-progress deadline. */
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 -1 1800 6", prefix_loop);
	assert(soak_waypoint_open(&s, path, "build-A", 12345, 1, -1, 1800));
	assert(soak_waypoint_target(&s, -1, .5F, 68, .5F, 0, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(!soak_waypoint_target(&s, -1, .5F, 68, .5F, 60001, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(s.failed && !strcmp(s.error,"waypoint_stall_over60s"));
	/* A rewind also cannot hide a 60-second stall at the next suffix edge. */
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 -1 1800 6", prefix_loop);
	assert(soak_waypoint_open(&s, path, "build-A", 12345, 1, -1, 1800));
	assert(soak_waypoint_target(&s, -1, .5F, 68, .5F, 0, true,
		&yaw, &forward, &jump, &sneak, &recover));
	const int x[] = {1,2,2,1,1}, z[] = {0,0,1,1,0};
	for(unsigned i=0; i<5; i++)
		assert(soak_waypoint_target(&s, -1, x[i]+.5F, 68, z[i]+.5F,
			1000+i*1000, true, &yaw, &forward, &jump, &sneak, &recover));
	assert(s.index == 3 && s.x == 2 && s.z == 0);
	assert(!soak_waypoint_target(&s, -1, 1.5F, 68, .5F, 65002, true,
		&yaw, &forward, &jump, &sneak, &recover));
	assert(s.failed && !strcmp(s.error,"waypoint_stall_over60s"));
}

static void test_nether_prefix_metadata_fails_closed(void) {
	struct soak_waypoint s;
	const char* bad[] = {
		"LOOP_START 0\n", "LOOP_START 4\n", "LOOP_START 2\n",
		"LOOP_START nope\n", "LOOP_START 4294967297\n",
		"LOOP_START 1\nLOOP_START 1\n", "LOOP_START 1 extra\n"
	};
	const char* points = "0 68 0\n1 68 0\n2 68 0\n2 68 1\n1 68 1\n1 68 0\n";
	char body[256];
	for(unsigned i=0; i<sizeof bad/sizeof bad[0]; i++) {
		assert(snprintf(body,sizeof body,"%s%s",points,bad[i]) > 0);
		write_route("CWSOAK_ROUTE 1 build-A 12345 1 -1 1800 6", body);
		assert(!soak_waypoint_open(&s,path,"build-A",12345,1,-1,1800));
		assert(s.failed && !s.file && !s.started);
	}
	write_route("CWSOAK_ROUTE 1 build-A 12345 1 0 1800 6", prefix_loop);
	assert(!open_route(&s,1800) && s.failed && !s.file);
}

int main(void) {
	test_fixture_dir("test_soak_waypoint", fixture, sizeof fixture);
	assert(MKDIR(fixture) == 0);
	snprintf(path, sizeof path, "%s/route.txt", fixture);
	test_identity();
	test_bad_points();
	test_overflow_tokens_refused_before_movement();
	test_binary_written_newlines_and_seek_restore();
	test_commands_and_pacing();
	test_radial_detour_deadlines_and_prefix();
	test_radial_maximum_and_dimension_units();
	test_straight_deadlines_and_grounded_gate_unchanged();
	test_blocked_wallclock();
	test_live_dimension_mismatch_fails_neutral();
	test_closed_nether_loop_walks_until_duration();
	test_nether_prefix_runs_once_then_repeats_suffix();
	test_nether_prefix_metadata_fails_closed();
	test_fixture_dir_cleanup(fixture);
	puts("PASS soak waypoint identity/edges/commands/pacing/wallclock recovery");
	return 0;
}
