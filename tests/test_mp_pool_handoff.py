"""Literal Wii hand-back -> ordered queue -> C formatter -> real collector.

Only heap/lock/diagnostic dependencies are host stubs. Pool decisions, release,
restore, queue and formatting are production code, with no copied algorithms.
This is native evidence, not a Wii run or an mp_* certification.
"""
import copy
import json
import pathlib
import shutil
import subprocess
import tempfile

from test_anchor_pool_collector import base, collector, cur, feed, pool

ROOT = pathlib.Path(__file__).resolve().parents[1]


def literal(source, begin, end):
    return source[source.index(begin):source.index(end, source.index(begin))]


def c_rows():
    mem = (ROOT / "source/platform/mem2.c").read_text()
    hw = (ROOT / "source/platform/hw_telemetry.c").read_text()
    code = r'''
#include <assert.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "platform/mem2.h"
#include "platform/mem2_pool_evq.h"
static struct mem2_pool s_pool_column;
static struct mem2_pool_evq s_column_evq;
static bool mem2_ready = true, s_st_armed, s_column_restore_pending;
static unsigned s_st_refuse, s_column_shrink_fail;
static unsigned s_column_grow_fail_segments = UINT_MAX;
static unsigned held, live_blocks;
static bool refuse;
static void mem2_lock(void) { assert(!held); held = 1; }
static void mem2_unlock(void) { assert(held); held = 0; }
uint32_t mem2_diag_bad(void) { return 0; }
static void* carve(size_t n, void* ctx) {
    (void)ctx; void* p = malloc(n); assert(p); live_blocks++; return p;
}
static bool give_back(void* const* blocks, unsigned n, void* ctx) {
    (void)ctx; assert(held); if(refuse) return false;
    for(unsigned i = 0; i < n; i++) { free(blocks[i]); live_blocks--; }
    return true;
}
/* Observer plumbing is unrelated to pool policy; leave its real hook inert. */
carve_callback mem2_carve_observe;
static bool mem2_carve_walk_free_locked(size_t* f, size_t* l) {
    *f = *l = 32u << 20; return true;
}
static size_t mem2_carve_allocatable_of(size_t n) { return n; }
static void mem2_pool_note_segment(struct mem2_pool* p, const void* b) {
    (void)p; (void)b;
}
'''
    code += literal(hw, "static size_t append_format(", "/* colcap-1006 (ASTRA-CC-R3 item 2)")
    code += literal(hw, "size_t hw_telemetry_format_column_pool_grow(", "/* Original graded rows:")
    code += literal(hw, "size_t hw_telemetry_format_column_pool_shrink(", "bool hw_telemetry_emit_column_pool_shrink(")
    code += literal(mem, "static bool mem2_pool_column_return_locked(", "/* ci-1101/59 review fix: no carve here.")
    code += literal(mem, "static unsigned mem2_pool_column_restore_locked(", "static void* mem2_allocate_pooled(")
    code += r'''
static bool emit(const struct mem2_pool_ev* ev, void* ctx) {
    (void)ctx; char line[512];
    size_t n = ev->kind == MEM2_POOL_EV_GROW
        ? hw_telemetry_format_column_pool_grow(line, sizeof line, &ev->grow)
        : hw_telemetry_format_column_pool_shrink(line, sizeof line, &ev->shrink);
    assert(n && n < sizeof line); puts(line); return true;
}
static void flush(unsigned n) {
    assert(mem2_pool_evq_publish(&s_column_evq, mem2_lock, mem2_unlock,
        emit, NULL, MEM2_POOL_EVQ_SLOTS) == n);
    assert(!s_column_evq.lost && !mem2_pool_evq_pending(&s_column_evq));
}
int main(void) {
    mem2_pool_init_column(&s_pool_column, 256, 82176, 82432, 9,
        carve, give_back, NULL);
    for(unsigned i = 0; i < MEM2_POOL_COLUMN_BOOT_SLABS; i++)
        assert(mem2_pool_grow(&s_pool_column));
    assert(live_blocks == 16);
    /* Ordinary play never returns boot segments, even with no live columns. */
    mem2_lock(); mem2_pool_column_try_shrink_locked(); mem2_unlock();
    assert(!s_column_evq.seq && live_blocks == 16);
    /* Refused physical return cannot emit a hand-back or mutate the pool. */
    refuse = true; assert(!mem2_pool_column_release_idle()); refuse = false;
    assert(!s_column_evq.seq && live_blocks == 16 && s_column_shrink_fail == 1);
    /* Start the healthy event/snapshot scenario after this isolated refusal. */
    s_column_shrink_fail = 0;
    assert(mem2_pool_column_release_idle() == 4);
    assert(!live_blocks && !s_pool_column.slabs && s_column_evq.seq == 16);
    flush(16);
    /* The actual restore path recreates 16 segments with the same queue. */
    mem2_lock(); assert(mem2_pool_column_restore_locked() == 16); mem2_unlock();
    assert(live_blocks == 16 && s_pool_column.slabs == 4); flush(16);
    /* One ordinary growth/return after restoration: marker must not leak. */
    mem2_lock();
    struct mem2_pool_ev ev = {.kind = MEM2_POOL_EV_GROW};
    ev.grow.requested_bytes = 659712; ev.grow.slabs_before = 4;
    assert(mem2_pool_grow_segment(&s_pool_column));
    ev.grow.slabs_after = 5; ev.grow.segments_after = 17; ev.grow.success = true;
    assert(mem2_pool_evq_push_locked(&s_column_evq, &ev));
    mem2_pool_column_try_shrink_locked(); mem2_unlock(); flush(2);
    /* Cleanup without emitting rows into the test sequence. */
    assert(mem2_pool_column_release_idle() == 4); assert(!live_blocks);
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="mp-pool-handoff-") as td:
        src, exe = pathlib.Path(td) / "handoff.c", pathlib.Path(td) / "handoff.exe"
        src.write_text(code)
        cc = shutil.which("gcc")
        assert cc, "gcc required for literal production-path test"
        subprocess.run([cc, "-std=c99", "-O2", "-UNDEBUG", "-Wall", "-Wextra",
                        "-I" + str(ROOT / "source"), str(src), "-o", str(exe)], check=True)
        return [json.loads(line) for line in subprocess.check_output([str(exe)], text=True).splitlines()]


def ingest(rows, profile="split_play_8m"):
    return feed([json.dumps(dict(ev, run_id="mp-pool-handoff")) + "\n" for ev in rows],
                profile=profile, historical=False)


def test_handoff(rows):
    c = ingest(rows)
    # RED on 34b6f1ed1: all 16 real boot returns hit the unconditional floor.
    assert c.anchor.errors == [], c.anchor.errors
    p = c.anchor.pool
    assert (p.events, p.shrinks, p.grows_ok, p.slabs) == (34, 17, 17, 4)
    assert p.segment_counts == [4] * 4
    assert all(ev.get("remote_handoff") is True for ev in rows[:16])
    assert all("remote_handoff" not in ev for ev in rows[16:])
    # The exception is per event; it cannot stay armed after restoration.
    bad = copy.deepcopy(rows)
    bad.append(dict(rows[0], seq=35))
    bad[-1].pop("remote_handoff", None)
    assert "malformed column pool event" in ingest(bad).anchor.errors
    print("PASS: real boot16 hand-back + restore16 + ordinary grow/return; no sticky exception")


def test_negatives(rows):
    for label, change in (
        ("unmarked boot return during play", {"remote_handoff": False}),
        ("string marker", {"remote_handoff": "true"}),
        ("integer marker", {"remote_handoff": 1}),
        ("wrong return size", {"released_bytes": 2638848}),
        ("invalid slab", {"slab": 4}),
        ("premature detach", {"slabs_after": 3}),
    ):
        bad = copy.deepcopy(rows)
        bad[0].update(change)
        assert "malformed column pool event" in ingest(bad).anchor.errors, label
    bad = copy.deepcopy(rows)
    bad[0].pop("remote_handoff", None)
    assert "malformed column pool event" in ingest(bad).anchor.errors
    bad = copy.deepcopy(rows)
    bad[16]["remote_handoff"] = True  # only releases may carry the marker
    assert "malformed column pool event" in ingest(bad).anchor.errors
    bad = copy.deepcopy(rows)
    for ev in bad:
        ev["seq"] += 1
    assert "column pool event lost (sequence gap)" in ingest(bad).anchor.errors
    bad = copy.deepcopy(rows)
    del bad[1]
    assert ingest(bad).anchor.errors
    # A failed restore with unchanged state still trips the carve-failed gate.
    bad = copy.deepcopy(rows[:17])
    bad[-1].update(success=False, slabs_after=0, segments_after=0, total_reservation_bytes=0)
    assert "column pool slab carve failed (heap had no room for a slab)" in ingest(bad).anchor.errors
    print("PASS: unmarked/type/shape/lost/sequence/refused-restore negatives remain failures")


def test_mp_routing(rows):
    for profile in collector.PROFILES:
        if profile.startswith("mp_"):
            c = ingest(rows, profile)
            assert not c.done and not c.fail_reason, (profile, c.fail_reason)
            assert c.anchor.pool.events == 0 and not c.anchor.errors, profile
    print("PASS: actual mp_* ingest bypasses the pool floor gate (no mp false-FAIL reproduced)")


def test_snapshots(rows):
    h0 = cur(base(), slabs=4, cps=[0] * 4)
    h16 = cur(base(), slabs=0, cps=[], seq=16, shrinks=16)
    h20 = cur(base(), slabs=1, cps=[0], seq=20, shrinks=16)
    h34 = cur(base(), slabs=4, cps=[0] * 4, seq=34, shrinks=17)
    # Priority heartbeats can arrive before the allocator's event queue drains.
    for stream in ([h0, h16, h20, h34] + rows,
                   [h0] + rows[:16] + [h16] + rows[16:20] + [h20] + rows[20:] + [h34]):
        a = pool(stream)
        assert not a.errors and a.pool.resolved == 4, a.errors
        assert not a.pool.pending
    # A snapshot alone is never sufficient authority to drop the boot floor.
    assert pool([h16]).errors
    wrong = copy.deepcopy(h16)
    wrong.update(column_pool_slabs=1, cps=[0])
    assert pool(rows[:16] + [wrong]).errors
    assert pool(rows + [h34, dict(h34, cpe=[34, 17, 1, 0])]).errors
    assert pool(rows + [dict(h34, cpe=[34, 17, 0, 1])]).errors
    print("PASS: below-floor snapshots require exact stamped events, including overtaking; refusal/loss stay FAIL")


if __name__ == "__main__":
    events = c_rows()
    test_mp_routing(events)
    test_handoff(events)
    test_negatives(events)
    test_snapshots(events)
