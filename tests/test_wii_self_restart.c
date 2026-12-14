/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * Host unit tests for Wii post-update self-restart planning & validation
 * (source/platform/wii_self_restart.c + tools/wii_stage_server/source/
 * dol_runprep.c + dol_launch.c):
 *   1. Path/argv0 builder: accepts sd:/ and usb:/ home dirs, trims trailing
 *      slash, rejects traversal/control chars/relative paths/overlong paths.
 *   2. Staging layout math: 32-byte alignment of [ctx][dol][stub][32KiB stack],
 *      16-byte aligned stack top, exact containment in CavEX's 38.5 MiB MEM2
 *      carve (0x90000800..0x92680800), rejects under-sized/overflowing inputs.
 *   3. DOL MEM2 arena safety: accepts MEM1-only and in-bounds MEM2 sections,
 *      rejects any section or BSS reaching/exceeding Arena2Hi (IOS58 boundary).
 *   4. End-to-end integration with real cw_dol_prepare_launch_context +
 *      cw_dol_launch_reserved_range_is_safe: builds a valid launch context
 *      carrying argv0="sd:/apps/cavex-recrafted/boot.dol" and proves the MEM2
 *      staging range is completely disjoint from MEM1 DOL sections/BSS/argv.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dol_launch.h"
#include "platform/wii_self_restart.h"

static void put_be32(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void make_minimal_dol(uint8_t* buf, size_t size, uint32_t text_addr,
							 uint32_t bss_addr, uint32_t bss_len) {
	memset(buf, 0, size);
	/* Single text section at file offset 0x100, length size - 0x100. */
	uint32_t text_len = (uint32_t)(size - 0x100u);
	put_be32(buf + 0x00u, 0x100u);     /* text0 file offset */
	put_be32(buf + 0x48u, text_addr);  /* text0 load addr */
	put_be32(buf + 0x90u, text_len);   /* text0 length */
	put_be32(buf + 0xD8u, bss_addr);   /* bss addr */
	put_be32(buf + 0xDCu, bss_len);    /* bss len */
	put_be32(buf + 0xE0u, text_addr);  /* entry point */
	/* Valid libogc __argv marker at text_addr + 4 -> file offset 0x104. */
	put_be32(buf + 0x100u + CW_DOL_ARGV_MARKER_OFFSET, CW_DOL_ARGV_MAGIC);
}

static void test_build_paths(void) {
	char dol[128], args[128];

	assert(wii_self_restart_build_paths("sd:/apps/cavex-recrafted", dol,
										sizeof(dol), args, sizeof(args)));
	assert(strcmp(dol, "sd:/apps/cavex-recrafted/boot.dol") == 0);
	assert(strcmp(args, "argv0=sd:/apps/cavex-recrafted/boot.dol\n") == 0);

	assert(wii_self_restart_build_paths("usb:/apps/cavex-recrafted/", dol,
										sizeof(dol), args, sizeof(args)));
	assert(strcmp(dol, "usb:/apps/cavex-recrafted/boot.dol") == 0);
	assert(strcmp(args, "argv0=usb:/apps/cavex-recrafted/boot.dol\n") == 0);

	/* Reject bad prefixes, traversal, whitespace, and overlong paths. */
	assert(!wii_self_restart_build_paths(NULL, dol, sizeof(dol), args,
										 sizeof(args)));
	assert(!wii_self_restart_build_paths("", dol, sizeof(dol), args,
										 sizeof(args)));
	assert(!wii_self_restart_build_paths("sd:/", dol, sizeof(dol), args,
										 sizeof(args)));
	assert(!wii_self_restart_build_paths("sd:///", dol, sizeof(dol), args,
										 sizeof(args)));
	assert(!wii_self_restart_build_paths("/apps/cavex-recrafted", dol,
										 sizeof(dol), args, sizeof(args)));
	assert(!wii_self_restart_build_paths("sd:/apps/../boot", dol, sizeof(dol),
										 args, sizeof(args)));
	assert(!wii_self_restart_build_paths("sd:/apps/cavex recrafted", dol,
										 sizeof(dol), args, sizeof(args)));
	assert(!wii_self_restart_build_paths("sd:/apps/cavex\n", dol, sizeof(dol),
										 args, sizeof(args)));
	assert(!wii_self_restart_build_paths(
		"sd:/apps/this_directory_name_is_far_too_long_for_the_64_byte_argv0_cap",
		dol, sizeof(dol), args, sizeof(args)));
	puts("PASS T1 wii_self_restart_build_paths");
}

static void test_compute_layout(void) {
	struct wii_self_restart_layout l;
	const uintptr_t carve_base = 0x90000800u;
	const size_t carve_size = 38u * 1024u * 1024u + 512u * 1024u;
	const size_t game_size = 6780852u; /* real CaveWii_v2.dol size */
	const size_t stub_size = 240u;

	assert(wii_self_restart_compute_layout(
		carve_base, carve_size, sizeof(cw_dol_launch_context), game_size,
		stub_size, &l));
	assert((l.base & 31u) == 0);
	assert((l.dol_addr & 31u) == 0);
	assert((l.stub_addr & 31u) == 0);
	assert((l.stack_top & 15u) == 0);
	assert(l.base >= carve_base);
	assert(l.base + l.total <= carve_base + carve_size);
	assert(l.dol_addr == l.base + l.ctx_size);
	assert(l.stub_addr == l.dol_addr + l.dol_size);
	assert(l.stack_top == l.stub_addr + l.stub_aligned + l.stack_size);
	assert(l.stack_size == WII_SELF_RESTART_STACK_BYTES);

	/* Reject too-small region, tiny DOL, oversized DOL, zero stub. */
	assert(!wii_self_restart_compute_layout(
		carve_base, game_size, sizeof(cw_dol_launch_context), game_size,
		stub_size, &l));
	assert(!wii_self_restart_compute_layout(
		carve_base, carve_size, sizeof(cw_dol_launch_context), 128u, stub_size,
		&l));
	assert(!wii_self_restart_compute_layout(
		carve_base, carve_size, sizeof(cw_dol_launch_context),
		WII_SELF_RESTART_MAX_DOL_BYTES + 1u, stub_size, &l));
	assert(!wii_self_restart_compute_layout(
		carve_base, carve_size, sizeof(cw_dol_launch_context), game_size, 0u,
		&l));
	puts("PASS T2 wii_self_restart_compute_layout");
}

static void test_dol_mem2_safe(void) {
	uint8_t dol[512];
	const uintptr_t arena2_hi = 0x933E0000u;

	/* Pure MEM1 DOL -> safe. */
	make_minimal_dol(dol, sizeof(dol), 0x80004000u, 0x80500000u, 0x00400000u);
	assert(wii_self_restart_dol_mem2_safe(dol, sizeof(dol), arena2_hi));

	/* MEM2 section strictly below arena2_hi -> safe. */
	put_be32(dol + 0x48u + 4u, 0x90100000u);
	put_be32(dol + 0x90u + 4u, 0x00100000u);
	assert(wii_self_restart_dol_mem2_safe(dol, sizeof(dol), arena2_hi));

	/* MEM2 section crossing into IOS58 (>= arena2_hi) -> REJECT! */
	put_be32(dol + 0x48u + 4u, 0x933D0000u);
	put_be32(dol + 0x90u + 4u, 0x00020000u);
	assert(!wii_self_restart_dol_mem2_safe(dol, sizeof(dol), arena2_hi));

	/* MEM2 BSS crossing arena2_hi -> REJECT! */
	make_minimal_dol(dol, sizeof(dol), 0x80004000u, 0x933DF000u, 0x00002000u);
	assert(!wii_self_restart_dol_mem2_safe(dol, sizeof(dol), arena2_hi));

	/* Section below 0x80003100 (Wii exception vectors) -> REJECT! */
	make_minimal_dol(dol, sizeof(dol), 0x80004000u, 0x80500000u, 0x1000u);
	put_be32(dol + 0x48u + 4u, 0x80001000u);
	put_be32(dol + 0x90u + 4u, 0x1000u);
	assert(!wii_self_restart_dol_mem2_safe(dol, sizeof(dol), arena2_hi));

	/* Section spanning MEM1 into unmapped [0x81800000, 0x90000000) hole -> REJECT! */
	make_minimal_dol(dol, sizeof(dol), 0x80004000u, 0x80500000u, 0x1000u);
	put_be32(dol + 0x48u + 4u, 0x817FF000u);
	put_be32(dol + 0x90u + 4u, 0x2000u);
	assert(!wii_self_restart_dol_mem2_safe(dol, sizeof(dol), arena2_hi));

	/* Unaligned entry point -> REJECT! */
	make_minimal_dol(dol, sizeof(dol), 0x80004000u, 0x80500000u, 0x1000u);
	put_be32(dol + 0xE0u, 0x80004002u);
	assert(!wii_self_restart_dol_mem2_safe(dol, sizeof(dol), arena2_hi));

	/* Out-of-range arena2_hi (> 0x94000000, e.g. 64-bit truncation) -> REJECT! */
	make_minimal_dol(dol, sizeof(dol), 0x80004000u, 0x80500000u, 0x1000u);
	assert(!wii_self_restart_dol_mem2_safe(dol, sizeof(dol), 0x94000001u));
	puts("PASS T3 wii_self_restart_dol_mem2_safe");
}

static void test_launch_context_integration(void) {
	uint8_t dol[4096];
	make_minimal_dol(dol, sizeof(dol), 0x80004000u, 0x80800000u, 0x00200000u);

	char dol_path[128], args_text[128];
	assert(wii_self_restart_build_paths("sd:/apps/cavex-recrafted", dol_path,
										sizeof(dol_path), args_text,
										sizeof(args_text)));

	struct wii_self_restart_layout l;
	assert(wii_self_restart_compute_layout(
		0x90000800u, 38u * 1024u * 1024u, sizeof(cw_dol_launch_context),
		sizeof(dol), 256u, &l));

	cw_dol_launch_context ctx;
	char reason[96] = {0};
	assert(wii_self_restart_prepare_context(
		dol, sizeof(dol), dol_path, (uint32_t)l.dol_addr,
		(uint32_t)l.stack_top, &ctx, reason, sizeof(reason)));
	assert(ctx.magic == CW_DOL_LAUNCH_CONTEXT_MAGIC);
	assert(ctx.entry_point == 0x80004000u);
	assert(ctx.argv_argc == 1u);
	assert(ctx.command_line_bytes == strlen(dol_path) + 2u);
	assert(strcmp(ctx.command_line, "sd:/apps/cavex-recrafted/boot.dol") == 0);
	assert(ctx.command_line[strlen(dol_path) + 1u] == '\0');
	assert(cw_dol_launch_reserved_range_is_safe(
		&ctx, (uint32_t)l.base, (uint32_t)l.total, reason, sizeof(reason)));

	/* PC build reports non-Wii runtime & exec fails safely to false. */
	assert(!wii_self_restart_supported());
	assert(!wii_self_restart_exec("sd:/apps/cavex-recrafted"));
	puts("PASS T4 cw_dol_prepare_launch_context + reserved range safety");
}

int main(void) {
	test_build_paths();
	test_compute_layout();
	test_dol_mem2_safe();
	test_launch_context_integration();
	puts("PASS test_wii_self_restart");
	return 0;
}
