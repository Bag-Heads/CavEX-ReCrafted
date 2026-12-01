"""TRAVEL-FIX equivalence: the loading notice changes nothing in the simulation
and nothing on the card (deterministic replay, round 2).

Runs the real split-screen guest travel of test_checkpoint_order through
test_travel_stall_diag (fixed wall clock and region clock) on the FIXED
schedule: every server update runs alone and is followed by exactly one
client drain, so each client reply is read by the next update. On that
schedule a run is fully repeatable, so no grouping or retry is needed and
none is done: the first run of every mode is compared.

Modes: notice off (run twice: the replay itself must be repeatable), notice
requested with no display (every request waits its full 100 ms) and notice
with a display thread that acknowledges and reports frames at its own pace.

All four runs of a case must be identical in
  - the ordered simulation stream: one line per server update (world time,
    the four session RNG states, each world's population RNG, both bodies'
    dimension, exact pose bits and item count) and the update count of every
    travel leg;
  - the ordered card stream: every card mutation, in order;
  - the whole saved world, every file, every byte, no mask.

The two streams are compared separately, each in full and in order. They are
written by two threads: outside a checkpoint a region publication runs on the
region I/O helper thread (region_archive.c region_io_entry), so the same
publication is logged just before or just after the neighbouring update line
from run to run (seen once in 12 notice-off runs under load: identical lines,
one of them one place earlier). That interleaving is thread timing of the
trace, not a different simulation or a different write.

Round 3: the game permits two reply orders (main drains the client inbox
beside the server, with no tick barrier): a client reply is read by the same
update's trailing network drain (schedule A, "fixed_same") or by the next
update (schedule B, "fixed_next"). Both are replayed. PASS needs all four runs
identical WITHIN each schedule. A against B is reported, never graded: a
difference there exists with the notice off and is the game's own dependence
on reply timing, not an effect of the notice.

Cases: the committed travel, a power cut inside the commit checkpoint (journal
left on the card) and a refused level.dat with its retry.
"""
import hashlib
import os
import pathlib
import subprocess
import sys
import tempfile

exe = sys.argv[1]
cases = ('guest_travel', 'guest_travel_cut', 'guest_travel_fail')
runs = (('off', 'off'), ('off again', 'off'), ('notice', 'notice'), ('notice_fast', 'notice_fast'))


def tree(root):
    out = {}
    for folder, _dirs, files in os.walk(root):
        for name in files:
            path = pathlib.Path(folder) / name
            out[path.relative_to(root).as_posix()] = hashlib.sha256(path.read_bytes()).hexdigest()
    return out


def first_difference(a, b):
    la, lb = a.splitlines(), b.splitlines()
    for i, (x, y) in enumerate(zip(la, lb)):
        if x != y:
            return 'line %d: %r != %r' % (i + 1, x[:160], y[:160])
    return 'length %d != %d lines' % (len(la), len(lb))


kept = {}
with tempfile.TemporaryDirectory(prefix='travel-notice-equiv-') as work:
    work = pathlib.Path(work)
    for case, schedule in [(c, sch) for c in cases for sch in ('fixed_same', 'fixed_next')]:
        base = None
        for index, (label, mode) in enumerate(runs):
            snap = work / ('%s-%s-%d' % (case, schedule, index))
            trace = work / ('%s-%s-%d.trace' % (case, schedule, index))
            done = subprocess.run([exe, case, mode, str(snap), str(trace), schedule],
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            if done.returncode != 0:
                print(done.stdout.decode('utf-8', 'replace'))
                raise SystemExit('%s %s: exit %d' % (case, label, done.returncode))
            files, text = tree(snap), trace.read_bytes()
            lines = text.splitlines()
            sim = [l for l in lines if l.startswith(b'sim ') or b' ticks ' in l]
            card = [l for l in lines if not (l.startswith(b'sim ') or b' ticks ' in l)]
            sims = sum(1 for l in sim if l.startswith(b'sim '))
            legs = [l.decode() for l in sim if b' ticks ' in l]
            assert card, (case, label, 'no card mutation traced')
            text = (b'\n'.join(sim), b'\n'.join(card))
            assert sims and legs and any(n.endswith('level.dat') for n in files) \
                and any(n.endswith('.mcr') for n in files), (case, label)
            if base is None:
                base = (files, text, sims, legs)
                continue
            assert text[0] == base[1][0], '%s: ordered simulation/RNG stream differs, %s vs off: %s' % (
                case, label, first_difference(base[1][0], text[0]))
            assert text[1] == base[1][1], '%s: ordered card mutation stream differs, %s vs off: %s' % (
                case, label, first_difference(base[1][1], text[1]))
            assert sorted(files) == sorted(base[0]), '%s: file list differs, %s vs off: %s' % (
                case, label, sorted(set(files) ^ set(base[0])))
            for name in sorted(files):
                assert files[name] == base[0][name], '%s: %s differs, %s vs off' % (case, name, label)
        final = [l for l in base[1][0].splitlines() if l.startswith(b'sim ')][-1].decode()
        kept.setdefault(case, {})[schedule] = (base[0], final, base[1][1])
        print('PASS %s [%s]: off = off again = notice = notice_fast: %d server updates (%s), '
              '%d card mutations and %d files identical' % (case, schedule, base[2], '; '.join(base[3]),
              base[1][1].count(b'\n') + 1, len(base[0])))
# Report only: schedule A against schedule B, notice-independent.
names = ('sim', 'index', 't', 'world_time', 'rng', 'rand_src', 'container_drop_rng',
         'dispenser_break_rng', 'entity_rng', 'hell', 'hell_rng[0]', 'hell_rng[1]', '|',
         'host.dim', 'host.x', 'host.y', 'host.z', 'host.items', '|',
         'guest.dim', 'guest.x', 'guest.y', 'guest.z', 'guest.items')
for case in cases:
    (fa, sa, ca), (fb, sb, cb) = kept[case]['fixed_same'], kept[case]['fixed_next']
    files = sorted(n for n in set(fa) | set(fb) if fa.get(n) != fb.get(n))
    ta, tb = sa.split(), sb.split()
    fields = ['%s %s != %s' % (names[i] if i < len(names) else i, x, y)
              for i, (x, y) in enumerate(zip(ta, tb)) if x != y and i != 1]
    print('REPORT %s schedule A (same update) vs B (next update): files differing %s; '
          'final state fields differing (update index excluded) %s; card mutation streams %s'
          % (case, files or 'none', fields or 'none',
             'identical' if ca == cb else 'differ (%d vs %d lines)' % (ca.count(b'\n') + 1, cb.count(b'\n') + 1)))
print('PASS travel notice equivalence (both fixed reply schedules)')
