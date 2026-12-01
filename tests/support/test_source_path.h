#ifndef TEST_SOURCE_PATH_H
#define TEST_SOURCE_PATH_H

/*
	Find a file in the source tree from a test (CCACHE-FILEPATH, 2026-11-23).

	PROBLEM: tests used to find their fixtures (and the source files they
	read as wiring guards) by cutting the path out of __FILE__. __FILE__ is
	whatever path the compiler was given, after any -ffile-prefix-map /
	-fmacro-prefix-map. In the cached focused builds (wii-job-lanes
	configure-focus.sh) ccache's base_dir rewrites the source argument to a
	path relative to the build dir and -ffile-prefix-map maps the clone root
	to "..", so __FILE__ is the RELATIVE "..\tests\x.c". That only resolves
	while the CWD is the build dir one level below the source root: it broke
	for test_hw_telemetry, which chdirs into its per-process sandbox, and
	would for an out-of-tree build dir (tools/ci.sh CI_VERIFY_DIR) or any
	WORKING_DIRECTORY.

	FIX: CMakeLists.txt gives every ctest test the environment variable
	CW_SOURCE_DIR=<source root> (an absolute path known at configure time).
	It is runtime-only: no compile command changes, so the compiler cache
	still hits across clones. This helper tries, in order, and returns the
	first candidate that exists:
	  1. $CW_SOURCE_DIR/<rel>             (every ctest run)
	  2. <root taken from __FILE__>/<rel> (an exe run by hand, absolute
	                                       __FILE__ or CWD = the build dir)
	  3. <rel>, ../<rel>, ../../<rel>, ../../../<rel> (an exe run by hand
	                                       from the root or a build dir)
	When nothing exists it returns candidate 1 (else 2, else <rel>) and
	prints every place it looked, so a fixture that is really missing still
	fails the caller's own assert/fopen with a cause on stderr. Callers that
	treat a missing file as optional pass quiet=1.

	<rel> is relative to the SOURCE ROOT, e.g. "tests/fixtures/x.ndjson" or
	"source/main.c". Header-only, static inline (test_fixture_dir.h's
	convention).
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static inline int test_source_path_exists(const char* p) {
	struct stat st;
	return stat(p, &st) == 0;
}

/* Source root from a test's __FILE__: everything before the LAST "tests"
   path component (".../tests/x.c" -> "...", "tests/x.c" -> ".").
   Returns 0 when __FILE__ has no tests/ component. */
static inline int test_source_root_from_file(const char* file, char* out,
											 size_t n) {
	const char* best = NULL;
	for(const char* p = strstr(file, "tests"); p; p = strstr(p + 1, "tests")) {
		int start = p == file || p[-1] == '/' || p[-1] == '\\';
		int end = p[5] == '/' || p[5] == '\\';
		if(start && end)
			best = p;
	}
	if(!best)
		return 0;
	size_t len = (size_t)(best - file);
	while(len > 0 && (file[len - 1] == '/' || file[len - 1] == '\\'))
		len--;
	if(len == 0) {
		if(best == file) {
			snprintf(out, n, ".");
			return 1;
		}
		len = 1; /* "/tests/x.c": root is "/" */
	}
	if(len >= n)
		return 0;
	memcpy(out, file, len);
	out[len] = 0;
	return 1;
}

static inline const char* test_source_path_at(char* out, size_t n,
											  const char* file,
											  const char* rel, int quiet) {
	char cand[8][1024];
	unsigned c = 0;
	const char* env = getenv("CW_SOURCE_DIR");
	if(env && *env)
		snprintf(cand[c++], sizeof cand[0], "%.700s/%s", env, rel);
	char root[768];
	if(test_source_root_from_file(file, root, sizeof root))
		snprintf(cand[c++], sizeof cand[0], "%.700s/%s", root, rel);
	static const char* const up[] = {"", "../", "../../", "../../../"};
	for(unsigned k = 0; k < sizeof up / sizeof up[0]; k++)
		snprintf(cand[c++], sizeof cand[0], "%s%.900s", up[k], rel);
	for(unsigned k = 0; k < c; k++) {
		if(test_source_path_exists(cand[k])) {
			snprintf(out, n, "%s", cand[k]);
			return out;
		}
	}
	if(!quiet) {
		fprintf(stderr,
				"test_source_path: %s not found (CW_SOURCE_DIR=%s, __FILE__=%s); "
				"looked at:\n",
				rel, env ? env : "(unset)", file);
		for(unsigned k = 0; k < c; k++)
			fprintf(stderr, "  %s\n", cand[k]);
	}
	snprintf(out, n, "%s", cand[0]);
	return out;
}

/* TEST_SOURCE_PATH(buf, "tests/fixtures/x") -> buf (a char array). */
#define TEST_SOURCE_PATH(buf, rel)                                            \
	test_source_path_at((buf), sizeof(buf), __FILE__, (rel), 0)
/* Same, but a missing file is expected (optional input): no stderr list. */
#define TEST_SOURCE_PATH_OPTIONAL(buf, rel)                                   \
	test_source_path_at((buf), sizeof(buf), __FILE__, (rel), 1)

#endif
