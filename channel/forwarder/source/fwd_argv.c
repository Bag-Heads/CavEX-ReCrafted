/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * CavEX: ReCrafted Wii Menu forwarder - argv0-only launch context.
 * See fwd_argv.h.
 */
#include "fwd_argv.h"

#include <stdio.h>
#include <string.h>

#include "fwd_device.h"

/* One throw-away token so dol_runprep accepts the text ("args_no_tokens"
 * otherwise). It is removed again below; the game never sees it. */
#define FWD_PROBE_TOKEN "fwd"

static void set_reason(char* reason, size_t reason_size, const char* text) {
	if(reason && reason_size)
		snprintf(reason, reason_size, "%s", text);
}

int fwd_prepare_argv0_context(const unsigned char* dol, unsigned long dol_size,
							  const char* argv0, uint32_t dol_image_address,
							  uint32_t stack_top, cw_dol_launch_context* ctx,
							  char* reason, size_t reason_size) {
	if(reason && reason_size)
		reason[0] = '\0';
	if(!dol || !argv0 || !ctx) {
		set_reason(reason, reason_size, "fwd_bad_argument");
		return 0;
	}
	if(strcmp(argv0, FWD_SD_PATH) != 0 && strcmp(argv0, FWD_USB_PATH) != 0) {
		set_reason(reason, reason_size, "fwd_argv0_not_allowed");
		return 0;
	}
	if(dol_size < CW_DOL_HEADER_SIZE) {
		set_reason(reason, reason_size, "dol_too_small");
		return 0;
	}

	const size_t argv0_len = strlen(argv0);
	char probe[sizeof("argv0=") + CW_RUN_ARGV0_MAX_BYTES +
			   sizeof(FWD_PROBE_TOKEN) + 1u];
	int probe_len = snprintf(probe, sizeof(probe), "argv0=%s\n%s", argv0,
							 FWD_PROBE_TOKEN);
	if(probe_len <= 0 || (size_t)probe_len >= sizeof(probe)) {
		set_reason(reason, reason_size, "fwd_probe_overflow");
		return 0;
	}

	/* Header, section, entry, bss and argv-slot checks, the section list and
	 * the command-line address all come from the hardware-proven API. */
	if(!cw_dol_prepare_launch_context(dol, dol_size, probe, (size_t)probe_len,
									  dol_image_address, stack_top, ctx,
									  reason, reason_size))
		return 0;

	/* Expect exactly "<argv0>\0fwd\0\0", argc 2. Anything else means the
	 * shared API changed shape; refuse rather than guess. */
	const size_t probe_cmd_bytes = argv0_len + 1u + sizeof(FWD_PROBE_TOKEN) + 1u;
	if(ctx->argv_argc != 2u || ctx->command_line_bytes != probe_cmd_bytes ||
	   memcmp(ctx->command_line, argv0, argv0_len + 1u) != 0 ||
	   memcmp(ctx->command_line + argv0_len + 1u, FWD_PROBE_TOKEN,
			  sizeof(FWD_PROBE_TOKEN)) != 0 ||
	   ctx->command_line[probe_cmd_bytes - 1u] != '\0') {
		memset(ctx, 0, sizeof(*ctx));
		set_reason(reason, reason_size, "fwd_context_shape_drift");
		return 0;
	}

	/* HBC argv0-only form: "<argv0>\0\0", argc 1. command_line_address is
	 * unchanged (32-byte aligned, just past the image end); max_address
	 * still covers it because the probe line was longer. */
	memset(ctx->command_line + argv0_len + 1u, 0,
		   sizeof(ctx->command_line) - (argv0_len + 1u));
	ctx->command_line_bytes = (uint32_t)(argv0_len + 2u);
	ctx->argv_argc = 1u;
	return 1;
}
