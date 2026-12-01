/* Copyright (c) 2026 CavEX contributors. GPL-3.0-or-later. */
#ifndef PORTAL_NOTICE_H
#define PORTAL_NOTICE_H
#include <stdbool.h>
#include <stdint.h>

/* One local server producer; main renders; the display backend acknowledges.
 * Zero is inactive. Bit 0 identifies Nether; the other bits identify THIS
 * checkpoint, so a queued frame from an older transfer cannot release it. */
void portal_notice_enable(bool enabled);
uint32_t portal_notice_begin(bool nether);
void portal_notice_end(uint32_t token);
uint32_t portal_notice_active(void);
void portal_notice_displayed(uint32_t token);
uint32_t portal_notice_late_count(void);
#include "../test_profiles.h"
#if CW_TEST_PROFILES
/* TRAVEL-FIX diagnostic (test builds only). The display backend calls this
 * once per retrace (Wii: interrupt): fresh is the token of a notice frame the
 * display latched for the FIRST time on this retrace, else 0 (the same
 * framebuffer scanned again is not a new frame). It counts frames and the
 * longest gap of the active checkpoint and takes at most three scheduler
 * samples; portal_notice_end stages one travel_present telemetry row. It
 * never changes when a checkpoint starts, runs or ends. */
void portal_notice_retrace(uint32_t fresh);
/* PRESENT-FIX: main only, once per main-loop pass (portal_notice_frame). Puts
 * the oldest finished travel_present row into the diagnostic mailbox when
 * that is empty; rows wait in order, so none is refused while a later one
 * waits. Telemetry only. */
void portal_notice_pump(void);
#endif

/* Main only. No world/RPC, allocation, mutex or server snapshot access.
 * Draw returns to the full-screen GUI state used at the main-loop boundary. */
void portal_notice_draw(uint32_t token, unsigned views);
bool portal_notice_frame(unsigned views);
#endif
