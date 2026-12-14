/* Copyright (c) 2026 CaveWii_v2 contributors */
/*
 * #77 Mutex >10 ms Contention Telemetry:
 * Verifies:
 *   1. Uncontended lock/unlock records 0 contentions.
 *   2. Named mutex held ~25 ms by Thread A while Thread B calls
 *      thread_mutex_lock -> thread_mutex_contention_snapshot reports
 *      count >= 1, max_wait_us >= 10000, mutex_name == "test_slow_lock",
 *      mutex_ptr == (uintptr_t)&m, and holder_id != waiter_id (both nonzero).
 *   3. Non-stripe named mutex also reports its name in drain_wait_record
 *      (wait_stripe == 0, wait_mutex_name == "test_drain_named").
 *   4. Reset clears snapshot cleanly.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "platform/thread.h"
#include "platform/time.h"

struct holder_ctx {
	struct thread_mutex* lock;
	uint32_t ready;
	size_t hold_ms;
};

static void* holder_thread(void* arg) {
	struct holder_ctx* ctx = (struct holder_ctx*)arg;
	thread_mutex_lock(ctx->lock);
	__atomic_store_n(&ctx->ready, 1u, __ATOMIC_RELEASE);
	thread_msleep(ctx->hold_ms);
	thread_mutex_unlock(ctx->lock);
	return NULL;
}

static void test_uncontended(void) {
	struct thread_mutex m;
	assert(thread_mutex_init(&m));
	thread_mutex_set_name(&m, "test_fast_lock");

	struct thread_mutex_contention snap;
	(void)thread_mutex_contention_snapshot(NULL, true);

	for(int i = 0; i < 100; i++) {
		thread_mutex_lock(&m);
		thread_mutex_unlock(&m);
	}

	bool had = thread_mutex_contention_snapshot(&snap, false);
	assert(!had);
	assert(snap.count == 0);
	assert(snap.max_wait_us == 0);
	assert(snap.mutex_ptr == 0);
	assert(snap.mutex_name[0] == '\0');

	thread_mutex_destroy(&m);
	puts("PASS uncontended lock records 0 contentions");
}

static void test_contended_named(void) {
	struct thread_mutex m;
	assert(thread_mutex_init(&m));
	thread_mutex_set_name(&m, "test_slow_lock");

	(void)thread_mutex_contention_snapshot(NULL, true);

	struct holder_ctx ctx = {.lock = &m, .ready = 0, .hold_ms = 25};
	struct thread t;
	assert(thread_create(&t, holder_thread, &ctx, 64));
	while(!__atomic_load_n(&ctx.ready, __ATOMIC_ACQUIRE))
		thread_msleep(1);

	/* Contended acquire on main thread (not drain_owner!). */
	thread_mutex_lock(&m);
	thread_mutex_unlock(&m);
	thread_join(&t);

	struct thread_mutex_contention snap;
	bool had = thread_mutex_contention_snapshot(&snap, false);
	printf("contended snapshot: count=%u max_wait_us=%u name=\"%s\" "
		   "holder=%u waiter=%u\n",
		   (unsigned)snap.count, (unsigned)snap.max_wait_us, snap.mutex_name,
		   (unsigned)snap.holder_id, (unsigned)snap.waiter_id);
	assert(had);
	assert(snap.count >= 1u);
	assert(snap.max_wait_us >= THREAD_DRAIN_WAIT_ATTRIB_US);
	assert(snap.mutex_ptr == (uintptr_t)&m);
	assert(strcmp(snap.mutex_name, "test_slow_lock") == 0);
	assert(snap.holder_id != 0u);
	assert(snap.waiter_id != 0u);
	assert(snap.holder_id != snap.waiter_id);

	/* Reset via snapshot(..., true) returns the recorded data, then clears. */
	struct thread_mutex_contention snap2;
	assert(thread_mutex_contention_snapshot(&snap2, true));
	assert(snap2.count == snap.count);
	assert(snap2.max_wait_us == snap.max_wait_us);

	struct thread_mutex_contention after_reset;
	assert(!thread_mutex_contention_snapshot(&after_reset, false));
	assert(after_reset.count == 0u);
	assert(after_reset.max_wait_us == 0u);
	assert(after_reset.mutex_ptr == 0u);
	assert(after_reset.mutex_name[0] == '\0');

	thread_mutex_destroy(&m);
	puts("PASS contended named mutex captured and reset cleanly");
}

static void test_drain_fallback_name(void) {
	struct thread_mutex m;
	assert(thread_mutex_init(&m));
	/* NOT stripe-registered; named ONLY via thread_mutex_set_name. */
	thread_mutex_set_name(&m, "test_drain_named");
	(void)thread_mutex_contention_snapshot(NULL, true);

	struct holder_ctx ctx = {.lock = &m, .ready = 0, .hold_ms = 25};
	struct thread t;
	assert(thread_create(&t, holder_thread, &ctx, 64));
	while(!__atomic_load_n(&ctx.ready, __ATOMIC_ACQUIRE))
		thread_msleep(1);

	thread_drain_wait_begin();
	thread_mutex_lock(&m);
	thread_mutex_unlock(&m);
	struct thread_drain_waits waits;
	thread_drain_wait_end(&waits);
	thread_join(&t);

	printf("drain fallback: stripe=%u wait_us=%u name=\"%s\"\n",
		   (unsigned)waits.wait_stripe, (unsigned)waits.wait_us,
		   waits.wait_mutex_name);
	assert(waits.wait_stripe == 0u);
	assert(waits.wait_us >= THREAD_DRAIN_WAIT_ATTRIB_US);
	assert(strcmp(waits.wait_mutex_name, "test_drain_named") == 0);

	(void)thread_mutex_contention_snapshot(NULL, true);
	thread_mutex_destroy(&m);
	puts("PASS drain_wait_record falls back to thread_mutex name");
}

int main(void) {
	test_uncontended();
	test_contended_named();
	test_drain_fallback_name();
	puts("PASS test_mutex_contention");
	return 0;
}
