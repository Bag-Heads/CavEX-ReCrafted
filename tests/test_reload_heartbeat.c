/* RELOADBEAT (B69 b69b9_pj FAIL; diagnosis merge/PJHANG-DIAG.md; Sol r1 BLOCK).
 *
 * After an on-Wii import that brings sounds, the chained Sounds apply runs the
 * music scan (2549 ms on the Wii) and then the synchronous sound re-decode
 * (5917 ms, b69c2_pjdiag) on the main thread under WDM_PACK_RELOAD. Main's 1 Hz
 * heartbeat could not run and the collector's 5 s rule failed the journey.
 *
 * What runs here, verbatim from source/main.c (tests/slice_reloadbeat_main.py,
 * compiled in through reloadbeat_main.inc): s_wait_hb, loader_services_set,
 * boot_gate_apply_service, boot_gate_loaders_after_boot and
 * apply_heartbeat_service. The heartbeats leave through the REAL
 * hw_telemetry_emit_heartbeat -> heartbeat lane -> async sender -> transport
 * (test sink), i.e. the live ring path, on the real clock.
 *
 * Supplied here (cannot be linked on PC without the whole game): main.c's
 * emit_hw_heartbeat (a stand-in that fills the fields the checks read and
 * calls the real emitter), boot_gate_service (mirrors the real one's only
 * effect that matters here: it stamps WDM_IDLE), and the loader setters
 * (recorders standing in for audio_registry_set_service / tex_set_load_service
 * / audio_music_set_scan_service / texturepacks_set_service; the real
 * registrations are exercised in test_audio_music_env and test_texture_packs).
 *
 * Scenarios:
 *   unit       hw_telemetry_loader_beat_due cadence and phase gate.
 *   credits    P1: cards up -> boot service kept until admission; cards never
 *              up (credits failed) -> boot_gate_loaders_after_boot installs the
 *              apply service on every loader setter; without that call the
 *              old boot service stamps WDM_IDLE and a reload beats NOTHING.
 *   --rows     a 9 s reload in a measured split-screen anchor context: main
 *              frames 2 s, music scan 2549 ms (the registered music service
 *              pumped per key, ~140 ms), sound decode 6451 ms (the registered
 *              audio service every 66 ms, one 386 ms gap), main frames 2 s.
 *              Prints "<t_ms>\t<row>" for every row the sender delivered;
 *              tests/test_reload_heartbeat_collector.py replays them through
 *              the pinned collector's stale rule and HBDUP check. */
#include "platform/hw_telemetry.h"
#include "platform/thread.h"
#include "platform/time.h"
#include "platform/watchdog.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The narrow link set of test_hw_telemetry (formatter + sender only). */
uint32_t svin_dropped_count(void) { return 0; }
void tps_observer_close(bool complete) { (void)complete; }

/* ---- main.c statics the sliced code reads ---------------------------- */
struct server_local {
	int far_view_distance;
};
#define BOOT_GATE_PRESENT_MS 66
static struct {
	bool active, mem_window;
	ptime_t last_present;
} s_gate;
static struct hw_anchor_evidence s_anchor;
static ptime_t s_anchor_started;
static unsigned s_mem_samples, s_reload_frames;
static void boot_gate_mem_sample(void) { s_mem_samples++; }
void screen_texturepacks_reload_frame(void);
void screen_texturepacks_reload_frame(void) {
	/* The real one presents the activity frame and re-stamps the phase. */
	s_reload_frames++;
	watchdog_phase_main(WDM_PACK_RELOAD);
}
/* The real boot_gate_service ends every pass with watchdog_phase_main(WDM_IDLE)
 * (main.c, "The loaders run under WDM_IDLE"). */
static void boot_gate_service(void* ctx) {
	(void)ctx;
	watchdog_heartbeat();
	watchdog_phase_main(WDM_IDLE);
}

/* Recorders for the four loader setters main.c calls. */
static void (*s_audio_fn)(void*), (*s_tex_fn)(void*), (*s_music_fn)(void*),
	(*s_txn_fn)(void*);
void audio_registry_set_service(void (*fn)(void*), void* ctx);
void audio_registry_set_service(void (*fn)(void*), void* ctx) { (void)ctx; s_audio_fn = fn; }
void tex_set_load_service(void (*fn)(void*), void* ctx);
void tex_set_load_service(void (*fn)(void*), void* ctx) { (void)ctx; s_tex_fn = fn; }
void audio_music_set_scan_service(void (*fn)(void*), void* ctx);
void audio_music_set_scan_service(void (*fn)(void*), void* ctx) { (void)ctx; s_music_fn = fn; }
void texturepacks_set_service(void (*fn)(void*), void* ctx);
void texturepacks_set_service(void (*fn)(void*), void* ctx) { (void)ctx; s_txn_fn = fn; }

/* emit_hw_heartbeat stand-in: the fields the stale rule and HBDUP read, from
 * the same main state the real one reads, through the REAL emitter. */
static float s_gx = 10.5F, s_gz = -3.5F;
static void emit_hw_heartbeat(uint32_t tick, int far_view_distance,
							  int far_effective, uint32_t frame_counter) {
	(void)far_view_distance; (void)far_effective;
	struct hw_telemetry_heartbeat hb;
	memset(&hb, 0, sizeof hb);
	hb.tick = tick;
	hb.frame_counter = frame_counter;
	hb.wd_main = watchdog_phase_main_current();
	hb.world_loaded = true;
	hb.storage_enabled = true;
	hb.guest = true;
	hb.gx = s_gx;
	hb.gz = s_gz;
	hb.anchor = s_anchor;
	hw_telemetry_emit_heartbeat(&hb);
}

#include "reloadbeat_main.inc"

/* ---- live capture --------------------------------------------------------- */
static ptime_t s_t0;
static char s_rows[64][16384];
static int64_t s_row_t[64];
static volatile int s_nrows;
static bool capture_line(const char* line, void* user) {
	(void)user;
	if(!strstr(line, "\"event\":\"heartbeat\""))
		return true;
	int k = s_nrows;
	assert(k < 64);
	snprintf(s_rows[k], sizeof s_rows[k], "%s", line);
	s_row_t[k] = time_diff_ms(s_t0, time_get());
	__atomic_store_n(&s_nrows, k + 1, __ATOMIC_RELEASE);
	return true;
}

/* main's loop state, which s_wait_hb points at (main.c ~8630). */
static uint32_t hw_tick, hw_frame_counter;
static ptime_t hw_last_heartbeat;
static bool hw_heartbeat_sent;
static struct server_local server = {.far_view_distance = 8};
static unsigned s_emitted;

static void wait_delivered(unsigned want) {
	for(int spin = 0; spin < 2000; spin++) {
		if((unsigned)__atomic_load_n(&s_nrows, __ATOMIC_ACQUIRE) >= want)
			return;
		thread_msleep(1);
	}
	assert(!"the live sender did not deliver the heartbeat");
}

/* One main frame: its own anchor note and 1 Hz heartbeat (main.c ~9830). */
static void main_frame(void) {
	ptime_t now = time_get();
	hw_frame_counter++;
	s_gx += 0.07F; /* the guest walks while main runs */
	if(s_anchor.measuring)
		s_anchor.elapsed_ms = (uint32_t)time_diff_ms(s_anchor_started, now);
	watchdog_phase_main(WDM_SCREEN_UPDATE);
	if(!hw_heartbeat_sent || time_diff_ms(hw_last_heartbeat, now) >= 1000) {
		watchdog_phase_main(WDM_HEARTBEAT);
		emit_hw_heartbeat(hw_tick++, 8, server.far_view_distance, hw_frame_counter);
		wait_delivered(++s_emitted);
		hw_last_heartbeat = !hw_heartbeat_sent
			|| time_diff_ms(time_add_ms(hw_last_heartbeat, 1000), now) >= 1000
			? now : time_add_ms(hw_last_heartbeat, 1000);
		hw_heartbeat_sent = true;
	}
}

static void call_service(void (*fn)(void*)) {
	uint32_t before = hw_tick;
	fn(NULL);
	if(hw_tick != before)
		wait_delivered(s_emitted += hw_tick - before);
}

static void unit_rules(void) {
	assert(hw_telemetry_loader_beat_due(WDM_SCREEN_UPDATE, true, 5000)
		   == HW_LOADER_BEAT_NOT_DUE);
	assert(hw_telemetry_loader_beat_due(WDM_IDLE, true, 5000)
		   == HW_LOADER_BEAT_NOT_DUE);
	assert(hw_telemetry_loader_beat_due(WDM_PACK_RELOAD, false, 0)
		   == HW_LOADER_BEAT_DUE_RESET);
	assert(hw_telemetry_loader_beat_due(WDM_PACK_RELOAD, true, 999)
		   == HW_LOADER_BEAT_NOT_DUE);
	assert(hw_telemetry_loader_beat_due(WDM_PACK_RELOAD, true, 1000)
		   == HW_LOADER_BEAT_DUE_KEEP_PHASE);
	assert(hw_telemetry_loader_beat_due(WDM_PACK_RELOAD, true, 1999)
		   == HW_LOADER_BEAT_DUE_KEEP_PHASE);
	assert(hw_telemetry_loader_beat_due(WDM_PACK_RELOAD, true, 2000)
		   == HW_LOADER_BEAT_DUE_RESET);
	assert(hw_telemetry_loader_beat_due(WDM_PACK_RELOAD, true, -5)
		   == HW_LOADER_BEAT_NOT_DUE);
}

static void arm(void) {
	s_wait_hb.tick = &hw_tick;
	s_wait_hb.frame_counter = &hw_frame_counter;
	s_wait_hb.last = &hw_last_heartbeat;
	s_wait_hb.sent = &hw_heartbeat_sent;
	s_wait_hb.far_vd = 8;
	s_wait_hb.server = &server;
	s_wait_hb.armed = true;
}

/* P1: which service a later pack Apply gets, cards up vs never up. */
static void credits_paths(void) {
	arm();
	/* boot_gate_preinit: the boot service on every loader. */
	loader_services_set(boot_gate_service);
	assert(s_audio_fn == boot_gate_service && s_tex_fn == boot_gate_service
		   && s_music_fn == boot_gate_service && s_txn_fn == boot_gate_service);

	/* Credits failed and nothing called boot_gate_loaders_after_boot (the r1
	 * code): a declared reload under the boot service never beats -- it
	 * re-stamps WDM_IDLE after its first pass. */
	s_gate.active = false;
	uint32_t before = hw_tick;
	watchdog_phase_main(WDM_PACK_RELOAD);
	for(int k = 0; k < 5; k++)
		s_audio_fn(NULL);
	assert(hw_tick == before && watchdog_phase_main_current() == WDM_IDLE);

	/* Cards up: the gate keeps the boot service (admission or retirement
	 * installs the apply service later, unchanged code). */
	s_gate.active = true;
	boot_gate_loaders_after_boot();
	assert(s_audio_fn == boot_gate_service);

	/* Credits failed: before the main loop every loader gets the apply
	 * service. */
	s_gate.active = false;
	boot_gate_loaders_after_boot();
	assert(s_audio_fn == boot_gate_apply_service
		   && s_tex_fn == boot_gate_apply_service
		   && s_music_fn == boot_gate_apply_service
		   && s_txn_fn == boot_gate_apply_service);
	printf("PASS credits: cards up keep the boot service; credits failed -> "
		   "apply service on audio/tex/music/rollback (the boot service "
		   "re-stamped IDLE and beat 0 times)\n");
}

int main(int argc, char** argv) {
	bool rows = argc >= 2 && !strcmp(argv[1], "--rows");
	unit_rules();

	struct hw_telemetry_config cfg = {
		.enabled = true, .run_id = "rbeat", .profile = "split_play_8m",
		.host = "pull", .port = 39071, .pull = true,
	};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_set_sink(capture_line, NULL);
	s_t0 = time_get();

	credits_paths();
	if(!rows) {
		puts("PASS reloadbeat units + credits paths");
		hw_telemetry_shutdown();
		return 0;
	}
	assert(s_nrows == 0);

	/* Measured split-screen anchor window, as split_play_8m. */
	s_anchor.enabled = s_anchor.measuring = s_anchor.guest = true;
	s_anchor_started = time_get();

	ptime_t t = time_get();
	while(time_diff_ms(t, time_get()) < 2000) {
		main_frame();
		thread_msleep(16);
	}
	/* The pack Apply: declared phase, then music scan + sound decode, during
	 * which main's frame does not advance. */
	watchdog_phase_main(WDM_PACK_RELOAD);
	t = time_get();
	while(time_diff_ms(t, time_get()) < 2549) {
		call_service(s_music_fn); /* music_scan_pump, one key */
		thread_msleep(140);
	}
	t = time_get();
	unsigned calls = 0;
	while(time_diff_ms(t, time_get()) < 6451) {
		call_service(s_audio_fn); /* audio_load_service */
		thread_msleep(calls++ == 40 ? 386 : 66);
	}
	t = time_get();
	while(time_diff_ms(t, time_get()) < 2000) {
		main_frame();
		thread_msleep(16);
	}
	assert(s_reload_frames > 0);

	int64_t max_gap = 0;
	unsigned reload_beats = 0;
	for(int k = 0; k < s_nrows; k++) {
		if(strstr(s_rows[k], "\"wd_main\":21,"))
			reload_beats++;
		if(k && s_row_t[k] - s_row_t[k - 1] > max_gap)
			max_gap = s_row_t[k] - s_row_t[k - 1];
		printf("%lld\t%s\n", (long long)s_row_t[k], s_rows[k]);
	}
	/* 9 s of reload, every part pumped -> about one beat a second, never
	 * faster than main's 1 Hz. */
	assert(reload_beats >= 7 && reload_beats <= 11);
	assert(max_gap < 2500); /* scheduler slack; the rule is 5000 */
	fprintf(stderr, "PASS reloadbeat rows: %d heartbeats delivered by the live "
			"sender, %u named PACK_RELOAD, max gap %lld ms\n", s_nrows,
			reload_beats, (long long)max_gap);
	hw_telemetry_shutdown();
	return 0;
}
