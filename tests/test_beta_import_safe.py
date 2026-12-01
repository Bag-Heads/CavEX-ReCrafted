"""IMPORT-SAFE-SLIM (maintainer ruling 2026-11-17 "Slim: never delete"): the
on-Wii Beta import can never lose a pack's textures, sounds, music or records,
including on a power cut.

Rules under test (merge/BRIEF-IMPORT-SAFE-SLIM.md):
  1. RESOLVE ONCE, before staging: the pack root is scanned to the end and
     every case-folded "Beta-1.7.3" match is stat'ed. A stat error on a match
     (EIO, or ENOENT for a listed entry), more than one match, or a match that
     is not a folder refuses the import: "Nothing was changed", trees
     byte-identical. Carry and swap use only the recorded path; a late stat
     error can no longer make the swap pick a different case variant.
  2. NEVER DELETE: the previous pack is renamed to Beta-1.7.3-old-<N> (next
     free N) and kept whole. The legacy "Beta 1.7.3" is left as it is, and so
     is everything an earlier version hid (.beta-import-old/-legacy/-tmp).
  3. RECOVERY: a marker file (magic line + transaction id) written before the
     first rename names the archive and the exact old spelling. If the pack
     slot is empty at boot the archive is renamed back under that spelling,
     and only after that is verified is the marker removed. If both names
     exist both are kept. A marker file that is not provably the importer's
     is never touched and blocks the import; so does a recovery error.
     Recovery deletes no folder, also not one that only looks like scratch
     (a torn FAT rename can leave two names for ONE folder).
  4. A power cut in each rename window, and a failed install or rollback
     rename, loses no file: every file is hashed before and after.

Usage: python -B tests/test_beta_import_safe.py --probe <beta_import_probe>
"""

from __future__ import annotations

import argparse
import collections
import hashlib
import os
import random
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import test_beta_import as tbi  # noqa: E402  (fixture jar builders)
import test_beta_import_keep_sounds as keep  # noqa: E402  (write_pack, snapshot)

core = tbi.core
PACK = tbi.PACK
MARKER = ".beta-import-swap"
MARKER_TEXT = ("CavEX-import-swap 1\nid=0123456789abcdef\n"
               "archive=Beta-1.7.3-old-1\noriginal={}\n")
FAILURES: list[str] = []


def check(cond: bool, what: str) -> None:
    if not cond:
        FAILURES.append(what)
        print("FAIL:", what)


def run(probe: str, mode: str, root: Path, **env: str) -> tuple[int, str]:
    proc = subprocess.run([probe, mode, str(root)], capture_output=True, text=True,
                          timeout=300, env=dict(os.environ, **env))
    return proc.returncode, proc.stdout + proc.stderr


def old_files(seed: int) -> dict[str, bytes]:
    """A previous Beta pack: a texture the jar replaces, one it does not have,
    and sound, music and a record. Every file has unique bytes."""
    rng = random.Random(seed)
    return {rel: rel.encode() + rng.randbytes(48) for rel in (
        "terrain.png", "extra/my-own-texture.png", "sound/step/grass1.wav",
        "sound/random/bow.wav", "music/calm1.ogg", "records/13.ogg")}


def all_files(root: Path, skip: tuple[str, ...] = ()) -> collections.Counter:
    """Every file under texturepacks/ and saves/, the marker included, as a
    multiset of (path inside its pack or save folder, sha256). A pack may be
    renamed whole, so the top folder name is left out of the path; two
    identical files in different packs still count twice. `skip` names
    texturepacks entries that are aliases (not walked)."""
    found: collections.Counter = collections.Counter()
    for top in (root / "texturepacks", root / "saves"):
        for folder, dirs, names in os.walk(top):
            if Path(folder) == top:
                dirs[:] = [d for d in dirs if d not in skip]
            for name in names:
                path = Path(folder) / name
                inside = path.relative_to(top).parts
                rel = "/".join(inside[1:]) if len(inside) > 1 else "/" + inside[0]
                found[(top.name + ":" + rel,
                       hashlib.sha256(path.read_bytes()).hexdigest())] += 1
    return found


def lost(before: collections.Counter, root: Path, skip: tuple[str, ...] = (),
         marker_replaced: bool = False) -> list[str]:
    """Files of `before` that no longer exist with the same bytes (per copy).
    marker_replaced: an import took over its own settled marker (checked
    separately by the caller)."""
    gone = before - all_files(root, skip)
    return sorted(rel for (rel, _), n in gone.items() for _ in range(n)
                  if not (marker_replaced and rel == "texturepacks:/" + MARKER))


def marker_bytes(root: Path) -> bytes | None:
    path = root / "texturepacks" / MARKER
    return path.read_bytes() if path.is_file() else None


def listing(root: Path) -> list[str]:
    return sorted(os.listdir(root / "texturepacks"))


def make_card(tmp: Path, label: str, pack_name: str | None, seed: int,
              manifest: bool = True) -> tuple[Path, dict[str, bytes]]:
    """A card with a previous Beta pack (spelled pack_name), another pack, the
    legacy "Beta 1.7.3" folder, a save, and a jar to import."""
    root = tbi.make_root(tmp, label)
    packs = root / "texturepacks"
    packs.mkdir(parents=True, exist_ok=True)
    old = old_files(seed)
    if pack_name:
        if manifest:
            keep.write_pack(packs / pack_name, old)
        else:
            for rel, data in old.items():
                (packs / pack_name / rel).parent.mkdir(parents=True, exist_ok=True)
                (packs / pack_name / rel).write_bytes(data)
    keep.write_pack(packs / "Other Pack", {"terrain.png": b"other" + bytes([seed]),
                                           "sound/step/grass1.wav": b"other grass"})
    keep.write_pack(packs / "Beta 1.7.3", {"terrain.png": b"legacy terrain",
                                           "records/cat.ogg": b"legacy cat"})
    (root / "saves" / "World").mkdir(parents=True)
    (root / "saves" / "World" / "level.dat").write_bytes(b"level" + bytes([seed]))
    tbi.write_jar(root / "beta" / "b1.7.3.jar", tbi.jar_entries(seed), descriptors=False)
    return root, old


def make_alias(link: Path, target: Path) -> None:
    """A second NAME for the same folder, like a torn FAT rename leaves."""
    if os.name == "nt":
        import _winapi
        _winapi.CreateJunction(str(target.resolve()), str(link))
    else:
        os.symlink(target.name, link)


def pack_equals(folder: Path, files: dict[str, bytes]) -> bool:
    if not folder.is_dir():
        return False
    now = keep.snapshot(folder)
    now.pop(core.MANIFEST_NAME, None)
    return now == files


# ---- rule 1: resolve once --------------------------------------------------

def test_stat_error_on_match(probe: str, tmp: Path) -> None:
    for label, errno_s in (("eio", "5"), ("listed-enoent", "2")):
        root, _ = make_card(tmp, "stat-" + label, PACK, 21)
        before = keep.snapshot(root / "texturepacks")
        code, out = run(probe, "sync", root, CW_STAT_FAULT_NAME=PACK,
                        CW_STAT_FAULT_ERRNO=errno_s)
        check(code != 0 and "STAT_FAULTS 1" in out
              and "(can't look for the old pack). Nothing was changed." in out,
              f"stat {label} on the matching entry: import refused, fault hit ({out.strip()})")
        check(keep.snapshot(root / "texturepacks") == before,
              f"stat {label}: texturepacks byte-identical, no leftovers")


def two_variants(tmp: Path, label: str) -> tuple[Path, dict, list[str]]:
    root, _ = make_card(tmp, label, "beta-1.7.3", 22)
    packs = root / "texturepacks"
    env: dict[str, str] = {}
    try:
        (packs / PACK).mkdir()
        keep.write_pack(packs / PACK, old_files(23))
        second = PACK
    except FileExistsError:  # case-insensitive host: list the folder twice
        second = "BETA-1.7.3"
        env.update(CW_FAKE_DIRENT_DIR="texturepacks", CW_FAKE_DIRENT_NAME=second)
    return root, env, ["beta-1.7.3", second]


def test_two_case_variants_late_error(probe: str, tmp: Path) -> None:
    """The R181 blocker: with two case variants listed, a one-shot EIO on a
    later stat of the first one (the old swap re-lookup) made the swap replace
    the other variant. Now every listed variant is stat'ed exactly once,
    before anything is staged:
      * an EIO on EITHER variant's stat fires and refuses (also on the one
        listed after a valid match);
      * a fault armed for a 2nd/3rd/4th stat of a variant can never fire
        (asserted: 0 hits) because no later stat exists, and the import is
        still refused for the two spellings."""
    for which in (0, 1):
        root, env, variants = two_variants(tmp, f"two-variants-v{which}")
        packs = root / "texturepacks"
        before, names = keep.snapshot(packs), listing(root)
        code, out = run(probe, "sync", root, CW_STAT_FAULT_NAME=variants[which],
                        CW_STAT_FAULT_EXACT="1", **env)
        check(code != 0 and "STAT_FAULTS 1" in out and "ARCHIVED []" in out
              and "(can't look for the old pack). Nothing was changed." in out,
              f"two variants, EIO on '{variants[which]}': fault fired, refused ({out.strip()})")
        check(keep.snapshot(packs) == before and listing(root) == names,
              f"two variants, EIO on '{variants[which]}': trees byte-identical, no leftovers")
    for nth in (2, 3, 4):
        root, env, variants = two_variants(tmp, f"two-variants-n{nth}")
        packs = root / "texturepacks"
        before, names = keep.snapshot(packs), listing(root)
        code, out = run(probe, "sync", root, CW_STAT_FAULT_NAME=PACK,
                        CW_STAT_FAULT_NTH=str(nth), **env)
        check(code != 0 and "STAT_FAULTS 0" in out and "ARCHIVED []" in out
              and "differ only in capitals). Nothing was changed." in out,
              f"two variants, fault armed for stat {nth}: no such stat, refused ({out.strip()})")
        check(keep.snapshot(packs) == before and listing(root) == names,
              f"two variants (stat {nth}): trees byte-identical, same names, no leftovers")


def test_single_pack_late_error(probe: str, tmp: Path) -> None:
    """One lowercase pack, a one-shot EIO on its Nth stat. The lookup (1) and
    the re-check right before the swap (2) must both refuse; an error is never
    read as 'no old pack'. Later stats do not exist: the path is recorded."""
    hits = []
    for nth in (1, 2, 3, 4):
        root, old = make_card(tmp, f"late-eio-{nth}", "beta-1.7.3", 24)
        before, names = keep.snapshot(root / "texturepacks"), listing(root)
        everything = all_files(root)
        code, out = run(probe, "sync", root, CW_STAT_FAULT_NAME=PACK,
                        CW_STAT_FAULT_NTH=str(nth))
        if "STAT_FAULTS 1" in out:
            hits.append(nth)
            check(code != 0 and "Nothing was changed." in out,
                  f"EIO on stat {nth} of the one old pack: import refused ({out.strip()})")
            check(keep.snapshot(root / "texturepacks") == before and listing(root) == names,
                  f"EIO on stat {nth}: texturepacks byte-identical, exact spelling, no leftovers")
        else:
            check(code == 0 and lost(everything, root) == [],
                  f"stat {nth} never happens: import done, no file lost ({out.strip()})")
    check(hits == [1, 2], f"the pack path is stat'ed exactly twice: lookup + re-check ({hits})")


def test_wrong_type(probe: str, tmp: Path) -> None:
    root, _ = make_card(tmp, "wrong-type", None, 25)
    (root / "texturepacks" / PACK).write_bytes(b"a file named like the pack")
    before = keep.snapshot(root / "texturepacks")
    code, out = run(probe, "sync", root)
    check(code != 0 and "Nothing was changed." in out,
          f"Beta-1.7.3 is a file: import refused ({out.strip()})")
    check(keep.snapshot(root / "texturepacks") == before, "wrong type: nothing changed")


# ---- rule 2: never delete --------------------------------------------------

def test_archive(probe: str, tmp: Path) -> None:
    root, old = make_card(tmp, "archive", PACK, 31)
    packs = root / "texturepacks"
    # What an earlier version hid stays where it is (never deleted).
    keep.write_pack(packs / ".beta-import-legacy", {"records/far.ogg": b"hidden far"})
    keep.write_pack(packs / ".beta-import-old", {"music/hal4.ogg": b"hidden hal4"})
    before = all_files(root)
    code, out = run(probe, "sync", root)
    check(code == 0 and "ARCHIVED [Beta-1.7.3-old-1]" in out,
          f"re-import: DONE, says where the old pack was kept ({out.strip()})")
    check(pack_equals(packs / "Beta-1.7.3-old-1", old),
          "re-import: the whole old pack is kept as Beta-1.7.3-old-1, byte-identical")
    check(lost(before, root) == [], f"re-import: no file lost ({lost(before, root)})")
    new = keep.snapshot(packs / PACK)
    check(new.get("terrain.png") not in (None, old["terrain.png"])
          and "extra/my-own-texture.png" not in new
          and new.get("music/calm1.ogg") == old["music/calm1.ogg"],
          "re-import: new pack = the jar's textures + the carried sounds")
    check(listing(root) == sorted([".beta-import-legacy", ".beta-import-old", "Beta 1.7.3",
                                   PACK, "Beta-1.7.3-old-1", "Other Pack"]),
          f"re-import: legacy and hidden folders kept, no marker or staging left ({listing(root)})")

    # Again: next free N; names taken by a file or folder are skipped.
    (packs / "Beta-1.7.3-old-2").write_bytes(b"a file with the next name")
    first_new = keep.snapshot(packs / PACK)
    first_new.pop(core.MANIFEST_NAME)
    tbi.write_jar(root / "beta" / "b1.7.3.jar", tbi.jar_entries(32), descriptors=False)
    before = all_files(root)
    code, out = run(probe, "async", root)
    check(code == 0 and "ARCHIVED [Beta-1.7.3-old-3]" in out
          and "SELECTED texturepacks/Beta-1.7.3" in out,
          f"second re-import: next free archive name ({out.strip()})")
    check(pack_equals(packs / "Beta-1.7.3-old-3", first_new)
          and pack_equals(packs / "Beta-1.7.3-old-1", old),
          "second re-import: both earlier packs kept whole")
    check(lost(before, root) == [], f"second re-import: no file lost ({lost(before, root)})")
    check((packs / "Beta 1.7.3" / "terrain.png").is_file()
          and (packs / "Beta 1.7.3" / "terrain.png").read_bytes() == b"legacy terrain",
          "the legacy 'Beta 1.7.3' is not retired or hidden after selection")

    # A pack the importer did not write (no manifest) is kept the same way.
    root, old = make_card(tmp, "archive-foreign", PACK, 33, manifest=False)
    code, out = run(probe, "sync", root)
    check(code == 0 and "ARCHIVED [Beta-1.7.3-old-1]" in out
          and pack_equals(root / "texturepacks" / "Beta-1.7.3-old-1", old),
          f"manifest-less pack: kept as Beta-1.7.3-old-1 ({out.strip()})")

    # First import: nothing to archive, nothing left over.
    root, _ = make_card(tmp, "first-import", None, 34)
    before = all_files(root)
    code, out = run(probe, "sync", root)
    check(code == 0 and "ARCHIVED []" in out and lost(before, root) == []
          and listing(root) == sorted(["Beta 1.7.3", PACK, "Other Pack"]),
          f"first import: no archive, no leftovers ({out.strip()} {listing(root)})")


# ---- rules 3 + 4: failed renames, power cuts, recovery ------------------------

def test_rename_failures(probe: str, tmp: Path) -> None:
    # Backup rename fails: nothing moved.
    root, old = make_card(tmp, "backup-fails", "beta-1.7.3", 41)
    before, names = keep.snapshot(root / "texturepacks"), listing(root)
    code, out = run(probe, "sync", root, CW_RENAME_FAIL_FROM="1", CW_RENAME_FAIL_COUNT="1")
    check(code != 0 and "RENAME_FAULTS 1" in out and "ARCHIVED []" in out,
          f"backup rename fails: import FAILED ({out.strip()})")
    check(keep.snapshot(root / "texturepacks") == before and listing(root) == names,
          "backup rename fails: texturepacks byte-identical, no marker left")

    # Install fails, rollback works: the old pack is back under its exact spelling.
    root, old = make_card(tmp, "install-fails", "beta-1.7.3", 42)
    before = all_files(root)
    code, out = run(probe, "sync", root, CW_RENAME_FAIL_FROM="2", CW_RENAME_FAIL_COUNT="1")
    check(code != 0 and "RENAME_FAULTS 1" in out and "ARCHIVED []" in out
          and "Your previous pack is unchanged." in out,
          f"install rename fails: FAILED, rolled back ({out.strip()})")
    check("beta-1.7.3" in listing(root) and marker_bytes(root) is None
          and pack_equals(root / "texturepacks" / "beta-1.7.3", old),
          f"install fails: old pack whole under its exact spelling, marker gone ({listing(root)})")
    check(lost(before, root) == [], f"install fails: no file lost ({lost(before, root)})")

    # Install AND rollback fail: the pack stays archived, the player is told
    # where, the marker stays, and the next boot's recovery puts the pack back
    # under its exact spelling and only then removes the marker.
    root, old = make_card(tmp, "install-rollback-fail", "beta-1.7.3", 43)
    before = all_files(root)
    code, out = run(probe, "sync", root, CW_RENAME_FAIL_FROM="2")
    check(code != 0 and "RENAME_FAULTS 2" in out and "ARCHIVED [Beta-1.7.3-old-1]" in out
          and "Beta-1.7.3-old-1" in out.split("ARCHIVED")[0],
          f"install + rollback fail: FAILED, message names the archive ({out.strip()})")
    check(pack_equals(root / "texturepacks" / "Beta-1.7.3-old-1", old)
          and lost(before, root) == [] and marker_bytes(root) is not None,
          "install + rollback fail: old pack whole in the archive, marker kept, no file lost")
    for attempt in (1, 2):
        code, out = run(probe, "recover", root)
        names = listing(root)
        check(code == 0 and "RECOVERED 0" in out and "beta-1.7.3" in names
              and "Beta-1.7.3-old-1" not in names and MARKER not in names
              and pack_equals(root / "texturepacks" / "beta-1.7.3", old),
              f"recovery {attempt}: old pack restored as 'beta-1.7.3' ({names} {out.strip()})")
        check(lost(before, root) == [], f"recovery {attempt}: no file lost")


def test_power_cuts(probe: str, tmp: Path) -> None:
    """Cut after step 1 (marker written, nothing renamed), 2 (old pack renamed
    to the archive, slot empty) and 3 (new pack in place, marker still there).
    After every cut, after recovery (run twice) and after the next import,
    every file that was on the card still exists with the same bytes. The
    marker is removed by recovery only after a verified restore (step 2);
    otherwise it stays byte-identical until the next import replaces it."""
    for step, spelling in ((1, PACK), (2, PACK), (2, "beta-1.7.3"), (3, PACK)):
        label = f"cut{step}-{'exact' if spelling == PACK else 'lower'}"
        root, old = make_card(tmp, label, spelling, 50 + step)
        packs = root / "texturepacks"
        before = all_files(root)
        code, out = run(probe, f"sync-crash-{step}", root)
        check(lost(before, root) == [],
              f"{label}: no file lost at the cut ({lost(before, root)} {out.strip()})")
        at_cut = marker_bytes(root)
        check(at_cut is not None and at_cut.startswith(b"CavEX-import-swap 1\nid=")
              and f"\noriginal={spelling}\n".encode() in at_cut,
              f"{label}: an owned marker with the exact spelling is on the card ({at_cut!r})")
        after_first = None
        for attempt in (1, 2):
            code, out = run(probe, "recover", root)
            check(code == 0 and "RECOVERED 0" in out and lost(before, root) == [],
                  f"{label}: no file lost after recovery {attempt} ({lost(before, root)})")
            names = listing(root)
            if after_first is None:
                after_first = names
            check(names == after_first, f"{label}: recovery is repeatable ({names})")
            check(marker_bytes(root) == (None if step == 2 else at_cut),
                  f"{label}: marker removed only after the verified restore "
                  f"(recovery {attempt}: {marker_bytes(root)!r})")
        if step < 3:
            check(spelling in names and pack_equals(packs / spelling, old)
                  and "Beta-1.7.3-old-1" not in names,
                  f"{label}: old pack live again under its exact spelling ({names})")
        else:
            check(pack_equals(packs / "Beta-1.7.3-old-1", old)
                  and (packs / PACK / "terrain.png").read_bytes() != old["terrain.png"],
                  f"{label}: new pack live, old pack kept as Beta-1.7.3-old-1 ({names})")
        code, out = run(probe, "sync", root)
        check(code == 0 and lost(before, root, marker_replaced=True) == [],
              f"{label}: the next import works and loses nothing ({out.strip()})")
        check(marker_bytes(root) is None,
              f"{label}: the next import took over its own settled marker and cleared it")
        check(any(pack_equals(p, old) for p in packs.glob("Beta-1.7.3-old-*")),
              f"{label}: after the next import the old pack is whole in an archive")


def test_recovery_errors(probe: str, tmp: Path) -> None:
    """R182 P1-b / P2-c. State: cut after step 2 (pack in the archive, slot
    empty, marker on the card). A transient 'not found' or a scan error must
    neither erase the marker nor let an import run; the next clean recovery
    still restores the pack."""
    root, old = make_card(tmp, "recover-enoent", PACK, 81)
    packs = root / "texturepacks"
    run(probe, "sync-crash-2", root)
    before, snap = all_files(root), keep.snapshot(packs)
    check(marker_bytes(root) is not None and pack_equals(packs / "Beta-1.7.3-old-1", old),
          "recover-enoent: fixture is the step-2 state")
    code, out = run(probe, "recover", root, CW_STAT_FAULT_NAME="Beta-1.7.3-old-1",
                    CW_STAT_FAULT_ERRNO="2")
    check("RECOVERED 2 STAT_FAULTS 1" in out and keep.snapshot(packs) == snap,
          f"transient ENOENT on the archive: recovery reports an error, marker and "
          f"archive byte-identical ({out.strip()})")
    code, out = run(probe, "sync", root, CW_STAT_FAULT_NAME="Beta-1.7.3-old-1",
                    CW_STAT_FAULT_ERRNO="2")
    check(code != 0 and "STAT_FAULTS 1" in out and "Nothing was changed." in out
          and keep.snapshot(packs) == snap,
          f"transient ENOENT on the archive: the import is blocked, nothing changed ({out.strip()})")
    code, out = run(probe, "recover", root, CW_STAT_FAULT_NAME="Beta-1.7.3-old-1")
    check("RECOVERED 2 STAT_FAULTS 1" in out and keep.snapshot(packs) == snap,
          f"EIO on the archive: recovery reports an error, nothing changed ({out.strip()})")
    code, out = run(probe, "sync-fail-readdir", root, CW_FAULT_DIR="texturepacks",
                    CW_FAULT_AFTER="1", CW_FAULT_ARM="1")
    check(code != 0 and "READDIR_FAULTS 1" in out and "Nothing was changed." in out
          and "interrupted import could not be repaired" in out
          and keep.snapshot(packs) == snap,
          f"recovery scan error: the import is blocked, nothing changed ({out.strip()})")
    code, out = run(probe, "recover", root)
    check("RECOVERED 0" in out and pack_equals(packs / PACK, old)
          and marker_bytes(root) is None and lost(before, root)
          == ["texturepacks:/" + MARKER],
          f"clean recovery afterwards: pack restored, then the marker removed ({listing(root)})")


def test_missing_archive_message(probe: str, tmp: Path) -> None:
    """IMPSAFE-MSG (R183 P2). State: our own marker, an empty pack slot, and
    the archive the marker names is gone for good (removed on a PC, say).
    Recovery cannot restore anything and keeps the marker (R182), so every
    later import is refused. The refusal must tell the player which folder
    is missing and how to get going again, and still change nothing."""
    root, old = make_card(tmp, "missing-archive", PACK, 83)
    packs = root / "texturepacks"
    run(probe, "sync-crash-2", root)
    shutil.rmtree(packs / "Beta-1.7.3-old-1")
    marker = marker_bytes(root)
    before, names = keep.snapshot(packs), listing(root)
    check(marker is not None and not (packs / PACK).exists(),
          "missing-archive: fixture is own marker + empty slot + no archive")
    code, out = run(probe, "sync", root)
    state = next((l for l in out.splitlines() if l.startswith("STATE ")), "")
    check(code != 0 and "Beta-1.7.3-old-1" in state and MARKER in state
          and "Nothing was changed." in state,
          f"missing-archive: the refusal names the missing backup and the marker file ({state})")
    check(keep.snapshot(packs) == before and listing(root) == names
          and marker_bytes(root) == marker,
          "missing-archive: nothing changed, marker kept byte-identical")


def test_manifest_walk_errors(probe: str, tmp: Path) -> None:
    """R182 P2-d: while the staged pack is listed for its manifest, a readdir
    error is not the end of a folder and a failed stat is not a file."""
    root, old = make_card(tmp, "walk-readdir", PACK, 85)
    before = keep.snapshot(root / "texturepacks")
    code, out = run(probe, "sync-fail-readdir", root, CW_FAULT_AFTER="1",
                    CW_FAULT_DIR="texturepacks/.beta-import-tmp/sound")
    check(code != 0 and "READDIR_FAULTS 1" in out and "ARCHIVED []" in out,
          f"readdir error inside staging: import FAILED ({out.strip()})")
    check(keep.snapshot(root / "texturepacks") == before,
          "readdir error inside staging: texturepacks byte-identical, staging removed")
    root, old = make_card(tmp, "walk-stat", PACK, 86)
    before = keep.snapshot(root / "texturepacks")
    # bow.wav in staging: stat 1 = the carry's "already there?", stat 2 = the walk.
    code, out = run(probe, "sync", root, CW_STAT_FAULT_NAME="bow.wav", CW_STAT_FAULT_NTH="2")
    check(code != 0 and "STAT_FAULTS 1" in out and "ARCHIVED []" in out,
          f"stat error on a staged file: import FAILED ({out.strip()})")
    check(keep.snapshot(root / "texturepacks") == before,
          "stat error on a staged file: texturepacks byte-identical, staging removed")


def test_aliases(probe: str, tmp: Path) -> None:
    """Two NAMES for one folder, as a torn FAT rename could leave them (the
    real mid-rename FAT behaviour is left to the Wii power-cut proof). Deleting
    through either name would destroy the shared files: nothing is deleted."""
    # Torn install: the staging name and the live pack are one folder.
    root, old = make_card(tmp, "alias-staging", PACK, 61)
    packs = root / "texturepacks"
    make_alias(packs / ".beta-import-tmp", packs / PACK)
    before = all_files(root, skip=(".beta-import-tmp",))
    code, out = run(probe, "recover", root)
    check(code == 0 and pack_equals(packs / PACK, old),
          f"staging alias: recovery leaves the live pack whole ({out.strip()})")
    code, out = run(probe, "sync", root)
    check(code == 0 and lost(before, root, skip=(".beta-import-tmp",)) == [],
          f"staging alias: the next import loses nothing "
          f"({lost(before, root, skip=('.beta-import-tmp',))} {out.strip()})")
    check(any(pack_equals(p, old) for p in packs.glob("Beta-1.7.3-old-*")),
          "staging alias: the old pack is whole in an archive")

    # Torn backup rename: the archive name and the live pack are one folder.
    root, old = make_card(tmp, "alias-archive", PACK, 62)
    packs = root / "texturepacks"
    make_alias(packs / "Beta-1.7.3-old-1", packs / PACK)
    (packs / MARKER).write_bytes(MARKER_TEXT.format(PACK).encode())
    before = all_files(root, skip=("Beta-1.7.3-old-1",))
    for attempt in (1, 2):
        code, out = run(probe, "recover", root)
        names = listing(root)
        check(code == 0 and PACK in names and "Beta-1.7.3-old-1" in names
              and pack_equals(packs / PACK, old)
              and lost(before, root, skip=("Beta-1.7.3-old-1",)) == [],
              f"archive alias: recovery {attempt} keeps both names and the marker "
              f"({names} {out.strip()})")
    code, out = run(probe, "sync", root)
    check(code == 0 and "ARCHIVED [Beta-1.7.3-old-2]" in out and marker_bytes(root) is None
          and lost(before, root, skip=("Beta-1.7.3-old-1",), marker_replaced=True) == [],
          f"archive alias: the next import uses a fresh name, loses nothing ({out.strip()})")


def test_marker_and_prefix_states(probe: str, tmp: Path) -> None:
    # R182 P1-a: a file at the marker path that is not provably ours (no magic
    # + id, torn, a path, a foreign name) authorizes nothing, is never
    # rewritten or removed, and blocks the import -- with and without a pack.
    unowned = {
        "torn": MARKER_TEXT.format(PACK)[:-4],
        "no-magic": "archive=Beta-1.7.3-old-1\noriginal=Beta-1.7.3\n",
        "bad-id": MARKER_TEXT.format(PACK).replace("0123456789abcdef", "0123"),
        "escape": MARKER_TEXT.format(PACK).replace("Beta-1.7.3-old-1", "../saves"),
        "wrong-original": MARKER_TEXT.format("Other Pack"),
        "someone-elses": "my notes about this card\n",
    }
    for label, text in unowned.items():
        for with_pack in (False, True):
            root, old = make_card(tmp, f"marker-{label}-{int(with_pack)}",
                                  PACK if with_pack else None, 71)
            packs = root / "texturepacks"
            keep.write_pack(packs / "Beta-1.7.3-old-1", old)
            (packs / MARKER).write_bytes(text.encode())
            before, names = keep.snapshot(packs), listing(root)
            code, out = run(probe, "recover", root)
            check("RECOVERED 1" in out and keep.snapshot(packs) == before
                  and listing(root) == names,
                  f"{label} marker (pack={with_pack}): recovery changes nothing ({out.strip()})")
            code, out = run(probe, "sync", root)
            check(code != 0 and "ARCHIVED []" in out
                  and "(an unknown .beta-import-swap file is in the way). "
                      "Nothing was changed." in out,
                  f"{label} marker (pack={with_pack}): the import is refused ({out.strip()})")
            check(keep.snapshot(packs) == before and listing(root) == names,
                  f"{label} marker (pack={with_pack}): file left byte-identical, nothing staged")

    # Cut by an EARLIER version between its two renames: its hidden backup is
    # the only copy of the pack. Put it back; delete nothing.
    root, old = make_card(tmp, "prefix-old", None, 72)
    packs = root / "texturepacks"
    keep.write_pack(packs / ".beta-import-old", old)
    keep.write_pack(packs / ".beta-import-legacy", {"records/far.ogg": b"hidden far"})
    keep.write_pack(packs / ".beta-import-tmp", {"terrain.png": b"stale staging"})
    before = all_files(root)
    for attempt in (1, 2):
        code, out = run(probe, "recover", root)
        check(code == 0 and pack_equals(packs / PACK, old) and lost(before, root) == [],
              f"pre-fix backup: recovery {attempt} restores it as Beta-1.7.3, loses nothing "
              f"({listing(root)} {out.strip()})")
    code, out = run(probe, "sync", root)
    check(code == 0 and lost(before, root) == [],
          f"pre-fix leftovers: the next import loses nothing ({lost(before, root)} {out.strip()})")


def main() -> int:
    os.environ[core.NO_LAUNCHER_SEARCH_ENV] = "1"
    ap = argparse.ArgumentParser()
    ap.add_argument("--probe", required=True)
    args = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="beta-import-safe-",
                                     dir=Path(args.probe).resolve().parent) as tmp_s:
        tmp = Path(tmp_s)
        test_stat_error_on_match(args.probe, tmp)
        test_two_case_variants_late_error(args.probe, tmp)
        test_single_pack_late_error(args.probe, tmp)
        test_wrong_type(args.probe, tmp)
        test_archive(args.probe, tmp)
        test_rename_failures(args.probe, tmp)
        test_power_cuts(args.probe, tmp)
        test_recovery_errors(args.probe, tmp)
        test_missing_archive_message(args.probe, tmp)
        test_manifest_walk_errors(args.probe, tmp)
        test_aliases(args.probe, tmp)
        test_marker_and_prefix_states(args.probe, tmp)
    if FAILURES:
        print(f"test_beta_import_safe.py: {len(FAILURES)} failure(s)")
        return 1
    print("test_beta_import_safe.py: PASS (resolve once: stat EIO/ENOENT on the match, two "
          "case variants + late EIO, wrong type refused; old pack kept as Beta-1.7.3-old-N; "
          "failed backup/install/rollback renames, power cuts at 3 windows, two-name "
          "aliases, unowned markers, recovery ENOENT/EIO/scan errors, manifest-walk errors "
          "and pre-fix leftovers lose no file, checked per path)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
