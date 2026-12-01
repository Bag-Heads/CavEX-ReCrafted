"""IMPORT-KEEP-SOUNDS (maintainer ruling 2026-11-17 "Keep old sounds"): the
in-game Beta import never deletes the player's sounds.

Repro of merge/IMPORTER-AUDIT.md section 3: a Pack-Helper-layout Beta pack with
163 sound WAVs + 12 music + 2 records (the 11-17 audit's counts) is on the card,
then the on-Wii importer runs with the jar ONLY. Before the fix the swap
replaced the pack whole and left 0 / 0 / 0. Required now:
  * every old sound/, music/, records/ file survives byte-identical;
  * the jar's textures are installed (old textures replaced, not merged);
  * the manifest covers the kept files (helper _verify_prepared accepts it);
  * the result line says "Textures imported. Your existing Beta sounds were kept.";
  * another pack and saves/ are untouched.
Memory-skip: resources present, every Ogg sound decode fails its PCM
allocation (probe sync-oom-ogg, the real DEC_OOM path). The skipped keys keep
the OLD pack's files, files the new import wrote win (click1.wav, music,
records/13), and old files the new import lacks are kept (records/cat.ogg).

Usage: python -B tests/test_beta_import_keep_sounds.py --probe <beta_import_probe>
"""

from __future__ import annotations

import argparse
import hashlib
import json
import random
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import test_beta_import as tbi  # noqa: E402  (fixture jar + resources builders)

core = tbi.core
PACK = tbi.PACK
FAILURES: list[str] = []


def check(cond: bool, what: str) -> None:
    if not cond:
        FAILURES.append(what)
        print("FAIL:", what)


def snapshot(folder: Path) -> dict[str, bytes]:
    return {p.relative_to(folder).as_posix(): p.read_bytes()
            for p in sorted(folder.rglob("*")) if p.is_file()}


def write_pack(pack: Path, files: dict[str, bytes]) -> None:
    """A helper-layout pack: files + a .cavewii-pack.json listing them."""
    entries = []
    for rel, data in sorted(files.items()):
        path = pack / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        entries.append({"path": rel, "sha256": hashlib.sha256(data).hexdigest(),
                        "size": len(data)})
    (pack / core.MANIFEST_NAME).write_text(json.dumps(
        {"files": entries, "look": "crisp", "name": tbi.PACK_DISPLAY,
         "schema_version": core.SCHEMA_VERSION,
         "source": {"kind": "zip", "name": "b1.7.3"}}, indent=2, sort_keys=True))


def audit_pack_files() -> dict[str, bytes]:
    rng = random.Random(1117)
    files: dict[str, bytes] = {"terrain.png": b"old terrain"}
    for i in range(163):
        files[f"sound/k{i // 4:02d}/s{i % 4 + 1}.wav"] = b"RIFF" + rng.randbytes(64)
    music = ["calm1", "calm2", "calm3", "hal1", "hal2", "hal3", "hal4",
             "nuance1", "nuance2", "piano1", "piano2", "piano3"]
    for name in music:
        files[f"music/{name}.ogg"] = b"OggS" + rng.randbytes(64)
    for name in ("13", "cat"):
        files[f"records/{name}.ogg"] = b"OggS" + rng.randbytes(64)
    return files


def verify_manifest(pack: Path, label: str) -> None:
    try:
        core._verify_prepared(pack, core._read_manifest(pack))
    except Exception as exc:  # noqa: BLE001
        check(False, f"{label}: helper _verify_prepared accepts the new manifest ({exc})")


def test_jar_only(probe: str, tmp: Path) -> None:
    root = tbi.make_root(tmp, "audit-jar-only")
    old = audit_pack_files()
    write_pack(root / "texturepacks" / PACK, old)
    other = root / "texturepacks" / "Other Pack"
    write_pack(other, {"terrain.png": b"other", "sound/step/grass1.wav": b"other grass"})
    saves = root / "saves" / "World"
    saves.mkdir(parents=True)
    (saves / "level.dat").write_bytes(b"level")
    other_before, saves_before = snapshot(other), snapshot(root / "saves")
    tbi.write_jar(root / "beta" / "b1.7.3.jar", tbi.jar_entries(3), descriptors=False)
    code, out = tbi.run(probe, "sync", root)
    check(code == 0 and "STATE 5 Textures imported. Your existing Beta sounds were kept." in out
          and "KEPT 177 " in out,
          f"jar-only: DONE, result line says the sounds were kept, 177 kept ({out.strip()})")
    pack = root / "texturepacks" / PACK
    now = snapshot(pack)
    kept = {r: d for r, d in old.items() if r.split("/")[0] in ("sound", "music", "records")}
    wav = [r for r in now if r.startswith("sound/") and r.endswith(".wav")]
    mus = [r for r in now if r.startswith("music/")]
    rec = [r for r in now if r.startswith("records/")]
    check((len(wav), len(mus), len(rec)) == (163, 12, 2),
          f"jar-only: 163 wav / 12 music / 2 records survive ({len(wav)}/{len(mus)}/{len(rec)})")
    check(all(now.get(r) == d for r, d in kept.items()),
          "jar-only: every kept file byte-identical to the old pack")
    check(now.get("terrain.png") not in (None, old["terrain.png"]),
          "jar-only: the jar's terrain.png replaced the old one")
    verify_manifest(pack, "jar-only")
    check(snapshot(other) == other_before, "jar-only: other pack untouched")
    check(snapshot(root / "saves") == saves_before, "jar-only: saves untouched")
    left = sorted(p.name for p in (root / "texturepacks").iterdir())
    check(left == sorted(["Other Pack", PACK, "Beta-1.7.3-old-1"]),
          f"jar-only: no staging leftovers; the old pack is kept as -old-1 ({left})")
    archived = snapshot(root / "texturepacks" / "Beta-1.7.3-old-1")
    archived.pop(core.MANIFEST_NAME, None)
    check(archived == old, "jar-only: the archived old pack is whole (IMPORT-SAFE)")

    # The async (game) path: same keep, same line, and the selector still
    # gets texturepacks/Beta-1.7.3 (audiopack keeps naming the same folder).
    tbi.write_jar(root / "beta" / "b1.7.3.jar", tbi.jar_entries(4), descriptors=False)
    code, out = tbi.run(probe, "async", root)
    check(code == 0 and "Your existing Beta sounds were kept." in out and "KEPT 177" in out
          and "SELECTED texturepacks/Beta-1.7.3" in out,
          f"async jar-only: kept + selected ({out.strip()})")
    now = snapshot(pack)
    check(all(now.get(r) == d for r, d in kept.items()),
          "async jar-only: kept files still byte-identical after a second import")


def test_memory_skip(probe: str, tmp: Path) -> None:
    root = tbi.make_root(tmp, "memory-skip")
    old = {
        "terrain.png": b"old terrain",
        "sound/step/grass1.wav": b"old grass1",
        "sound/step/grass2.wav": b"old grass2",
        "sound/mob/zombiepig/zpig1.wav": b"old zpig1",
        "sound/random/click1.wav": b"old click1",
        "music/calm1.ogg": b"old calm1",
        "records/13.ogg": b"old 13",
        "records/cat.ogg": b"old cat",
    }
    write_pack(root / "texturepacks" / PACK, old)
    tbi.write_jar(root / "beta" / "b1.7.3.jar", tbi.jar_entries(5), descriptors=False)
    tbi.write_resources(root / "beta" / "resources")
    code, out = tbi.run(probe, "sync-oom-ogg", root)
    # Ogg sound sources: sound/step/grass1, grass2, newsound/mob/zombiepig/zpig1
    # (newsound/step/grass1 is a byte-dup, dropped before decode).
    check(code == 0 and "OOM_INJECTED 3" in out and "SKIPPED_MEMORY 3" in out,
          f"memory-skip: DONE with 3 real DEC_OOM skips ({out.strip()})")
    check("3 sounds were skipped: the Wii ran out of memory. Your existing Beta sounds were kept." in out,
          f"memory-skip: result line names the skip and the keep ({out.strip()})")
    pack = root / "texturepacks" / PACK
    now = snapshot(pack)
    for rel in ("sound/step/grass1.wav", "sound/step/grass2.wav",
                "sound/mob/zombiepig/zpig1.wav", "records/cat.ogg"):
        check(now.get(rel) == old[rel], f"memory-skip: old {rel} kept")
    check(now.get("sound/random/click1.wav", old["sound/random/click1.wav"])
          != old["sound/random/click1.wav"], "memory-skip: new click1.wav wins over the old")
    fx = tbi.SOUND_FIXTURES
    check(now.get("music/calm1.ogg") == (fx / "tone_stereo_22k.ogg").read_bytes()
          and now.get("records/13.ogg") == (fx / "tone_stereo_48k.ogg").read_bytes()
          and "music/hal1.ogg" in now,
          "memory-skip: the new import's music/records win per file")
    check("KEPT 4 " in out, f"memory-skip: exactly 4 old files carried ({out.strip()})")
    verify_manifest(pack, "memory-skip")


def fail_closed_root(tmp: Path, label: str, files: dict[str, bytes]) -> tuple[Path, dict]:
    root = tbi.make_root(tmp, label)
    write_pack(root / "texturepacks" / PACK, files)
    tbi.write_jar(root / "beta" / "b1.7.3.jar", tbi.jar_entries(6), descriptors=False)
    return root, snapshot(root / "texturepacks")


def test_fail_closed_and_big_copy(probe: str, tmp: Path) -> None:
    """R178: a carry I/O error fails the import and leaves the old pack
    byte-identical; too-deep folders fail closed; a file larger than the
    16 KiB copy buffer is copied whole (multi-chunk)."""
    rng = random.Random(178)
    big = rng.randbytes(150_001)  # 9 full 16 KiB chunks + a partial one
    files = {"terrain.png": b"old terrain", "sound/step/grass1.wav": b"old grass1",
             "music/big.ogg": big}

    root, before = fail_closed_root(tmp, "carry-read-fail", files)
    code, out = tbi.run(probe, "sync-fail-carry-read", root)
    check(code != 0 and "STATE 6 Can't keep your existing Beta sounds (copy failed" in out
          and "Nothing was changed." in out,
          f"read failure: import FAILED, says nothing was changed ({out.strip()})")
    check(snapshot(root / "texturepacks") == before,
          "read failure: old pack byte-identical, no staging/old leftovers")

    deep = dict(files)
    deep["sound/" + "/".join(f"d{i}" for i in range(12)) + "/x1.wav"] = b"deep"
    root, before = fail_closed_root(tmp, "carry-too-deep", deep)
    code, out = tbi.run(probe, "sync", root)
    check(code != 0 and "(folders nested too deep). Nothing was changed." in out,
          f"depth cap: import FAILED closed ({out.strip()})")
    check(snapshot(root / "texturepacks") == before,
          "depth cap: old pack byte-identical, no leftovers")

    root, _ = fail_closed_root(tmp, "carry-big", files)
    code, out = tbi.run(probe, "sync", root)
    pack = root / "texturepacks" / PACK
    check(code == 0 and "KEPT 2 " in out, f"big copy: DONE, 2 kept ({out.strip()})")
    check((pack / "music/big.ogg").is_file() and (pack / "music/big.ogg").read_bytes() == big,
          "big copy: 150,001-byte file byte-identical after a multi-chunk copy")
    verify_manifest(pack, "big copy")


def run_fault(probe: str, root: Path, fault_dir: str, after: int,
              arm_now: bool = False) -> tuple[int, str]:
    import os
    import subprocess
    env = dict(os.environ, CW_FAULT_DIR=fault_dir, CW_FAULT_AFTER=str(after))
    if arm_now:  # IMPORT-SAFE: the one pack lookup runs before staging exists
        env["CW_FAULT_ARM"] = "1"
    proc = subprocess.run([probe, "sync-fail-readdir", str(root)], capture_output=True,
                          text=True, timeout=300, env=env)
    return proc.returncode, proc.stdout + proc.stderr


def test_lookup_scan_and_clash(probe: str, tmp: Path) -> None:
    """R178 round 3: a lookup failure, a readdir failure in the middle of a
    scan, and a file/folder clash between the old pack and the new import
    each fail the import closed: old pack byte-identical, nothing left over."""
    files = {"terrain.png": b"old terrain", "music/calm1.ogg": b"old calm1"}
    files.update({f"sound/k/s{i}.wav": bytes([i]) * 40 for i in range(1, 7)})

    root, before = fail_closed_root(tmp, "lookup-fail", files)
    code, out = run_fault(probe, root, "texturepacks", 0, arm_now=True)
    check(code != 0 and "READDIR_FAULTS 1" in out
          and "STATE 6 Can't keep your existing Beta sounds (can't look for the old pack). "
              "Nothing was changed." in out,
          f"lookup failure: import FAILED closed ({out.strip()})")
    check(snapshot(root / "texturepacks") == before, "lookup failure: old pack byte-identical")

    root, before = fail_closed_root(tmp, "scan-fail", files)
    code, out = run_fault(probe, root, "texturepacks/" + PACK + "/sound/k", 4)
    check(code != 0 and "READDIR_FAULTS 1" in out
          and "(can't read a folder). Nothing was changed." in out,
          f"mid-scan readdir failure: import FAILED closed ({out.strip()})")
    check(snapshot(root / "texturepacks") == before, "mid-scan failure: old pack byte-identical")

    # Old FILE where the new import writes a FOLDER (sound/step/ from resources).
    clash = dict(files)
    clash["sound/step"] = b"old file named step"
    root, before = fail_closed_root(tmp, "clash-dir", clash)
    tbi.write_resources(root / "beta" / "resources")
    code, out = tbi.run(probe, "sync", root)
    check(code != 0 and "(a new folder is where your old file is). Nothing was changed." in out,
          f"new folder over old file: import FAILED closed ({out.strip()})")
    check(snapshot(root / "texturepacks") == before, "folder clash: old pack byte-identical")

    # Old FOLDER where the new import writes a FILE (sound/random/click1.wav).
    clash = dict(files)
    clash["sound/random/click1.wav/x1.wav"] = b"odd old folder"
    root, before = fail_closed_root(tmp, "clash-file", clash)
    tbi.write_resources(root / "beta" / "resources")
    code, out = tbi.run(probe, "sync", root)
    check(code != 0 and "(a new file is where your old folder is). Nothing was changed." in out,
          f"new file over old folder: import FAILED closed ({out.strip()})")
    check(snapshot(root / "texturepacks") == before, "file clash: old pack byte-identical")


def main() -> int:
    import os
    os.environ[core.NO_LAUNCHER_SEARCH_ENV] = "1"
    ap = argparse.ArgumentParser()
    ap.add_argument("--probe", required=True)
    args = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="beta-import-keep-",
                                     dir=Path(args.probe).resolve().parent) as tmp_s:
        tmp = Path(tmp_s)
        test_jar_only(args.probe, tmp)
        test_memory_skip(args.probe, tmp)
        test_fail_closed_and_big_copy(args.probe, tmp)
        test_lookup_scan_and_clash(args.probe, tmp)
    if FAILURES:
        print(f"test_beta_import_keep_sounds.py: {len(FAILURES)} failure(s)")
        return 1
    print("test_beta_import_keep_sounds.py: PASS (jar-only keeps 163/12/2, "
          "memory-skip keeps skipped keys, new files win, other pack + saves untouched, "
          "carry I/O error, depth cap, lookup/readdir errors and type clashes fail closed, "
          "multi-chunk copy)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
