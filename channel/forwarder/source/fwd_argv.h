/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * CavEX: ReCrafted Wii Menu forwarder - argv0-only launch context.
 *
 * The stage server's launch API (tools/wii_stage_server/source/dol_runprep.c)
 * refuses an argument text with no tokens on purpose, so it cannot express the
 * plain HBC launch "argv[0] = path, argc = 1". This wrapper reuses that API
 * unchanged for every DOL check and for the section / argv placement, and then
 * replaces only the command line with the argv0-only HBC form.
 *
 * Plain C with no libogc dependency, so it also builds on a PC.
 */
#ifndef CAVEX_FWD_ARGV_H
#define CAVEX_FWD_ARGV_H

#include <stddef.h>
#include <stdint.h>

#include "dol_launch.h"

/* Fills *ctx for the loader stub (dol_loader_stub.S) so that the launched DOL
 * sees the HBC-style __argv block
 *     argvMagic   = 0x5f617267 ("_arg", CW_DOL_ARGV_MAGIC)
 *     commandLine = ctx->command_line_address  (just past the image end,
 *                                               32-byte aligned)
 *     length      = strlen(argv0) + 2
 *     argc        = 1
 * with the command line bytes "<argv0>\0\0". The stub copies the command line
 * to commandLine, writes the six __argv words at entry + 8, then flushes and
 * invalidates [min_address, max_address), which covers both.
 *
 * argv0 must be exactly FWD_SD_PATH or FWD_USB_PATH (fwd_device.h).
 * `dol` is the whole DOL file (at least CW_DOL_HEADER_SIZE bytes).
 * Returns 1 on success; on failure returns 0 with a short reason. */
int fwd_prepare_argv0_context(const unsigned char* dol, unsigned long dol_size,
							  const char* argv0, uint32_t dol_image_address,
							  uint32_t stack_top, cw_dol_launch_context* ctx,
							  char* reason, size_t reason_size);

#endif
