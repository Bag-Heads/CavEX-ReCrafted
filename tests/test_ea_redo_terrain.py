#!/usr/bin/env python3
# Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
"""EA-REDO: the Earth & Ash redo generator's --check must catch any changed texel.

artwork/cc0-pack/ea_redo_terrain.py --check rebuilds the atlas from the woodcut generator and the six re-derived
seasonal tiles from their hash-pinned originals, then compares the shipped files with that result. This test
proves the check is independent of the shipped files (Astra review 2026-11-25: a corrupted seasonal texel used to
pass, because the tile was regenerated from itself):

  1. the shipped assets pass;
  2. Christmas door tile 81, texel (1,0) set to (1,2,3,255)        -> FAIL naming that file and texel;
  3. the same texel made transparent (a mask change)                -> FAIL;
  4. atlas cell 81, texel (1,0) changed                             -> FAIL naming cell 81;
  5. a changed pinned original (the input)                          -> refused, the hash does not match;
  6. a changed leaf-light layer                                     -> refused, the hash does not match.

Every corruption is made in a throw-away copy; the repository is only read.
Run from the repo root:  python tests/test_ea_redo_terrain.py
"""
import os, shutil, subprocess, sys, tempfile
from pathlib import Path
from PIL import Image

REPO = Path(__file__).resolve().parents[1]
GEN = REPO / "artwork" / "cc0-pack" / "ea_redo_terrain.py"
SEASONAL = ["seasonal/christmas/terrain/35.png", "seasonal/christmas/terrain/49.png", "seasonal/christmas/terrain/81.png",
            "seasonal/christmas/terrain/84.png", "seasonal/easter/terrain/81.png", "seasonal/holyweek/terrain/81.png"]
LIGHTS = ["seasonal/christmas/terrain-lights/52.png", "seasonal/christmas/terrain-lights/132.png",
          "seasonal/easter/terrain-lights/52.png"]
fails = []


def check(cond, what):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond: fails.append(what)


def run(repo, assets):
    p = subprocess.run([sys.executable, "-B", str(Path(repo) / "artwork/cc0-pack/ea_redo_terrain.py"), "--repo", str(repo),
                        "--assets", str(assets), "--check"], capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


def copy_assets(dst):
    for rel in ["terrain.png"] + SEASONAL + LIGHTS:
        t = Path(dst) / rel; t.parent.mkdir(parents=True, exist_ok=True); shutil.copy2(REPO / "assets" / rel, t)
    return Path(dst)


def poke(path, xy, colour):
    im = Image.open(path).convert("RGBA"); im.putpixel(xy, colour); im.save(path)


with tempfile.TemporaryDirectory() as tmp:
    a = copy_assets(Path(tmp) / "a0")
    rc, out = run(REPO, a)
    check(rc == 0 and "CHECK OK" in out, "1. the shipped assets pass --check")

    a = copy_assets(Path(tmp) / "a1"); poke(a / "seasonal/christmas/terrain/81.png", (1, 0), (1, 2, 3, 255))
    rc, out = run(REPO, a)
    check(rc != 0 and "seasonal/christmas/terrain/81.png differs at texels [(1, 0)]" in out,
          "2. Christmas tile 81 texel (1,0) = (1,2,3) is caught")

    a = copy_assets(Path(tmp) / "a2"); poke(a / "seasonal/christmas/terrain/81.png", (1, 0), (0, 0, 0, 0))
    rc, out = run(REPO, a)
    check(rc != 0 and "seasonal/christmas/terrain/81.png differs" in out, "3. the same texel made transparent is caught")

    a = copy_assets(Path(tmp) / "a3"); poke(a / "terrain.png", (81 % 16 * 16 + 1, 81 // 16 * 16), (1, 2, 3, 255))
    rc, out = run(REPO, a)
    check(rc != 0 and "terrain.png differs in cells [81]" in out, "4. atlas cell 81 texel (1,0) changed is caught")

    # 5: a changed INPUT. Needs a copy of the generator's own folder (it reads its inputs beside itself).
    r2 = Path(tmp) / "repo"; (r2 / "artwork").mkdir(parents=True)
    shutil.copytree(REPO / "artwork" / "cc0-pack", r2 / "artwork" / "cc0-pack",
                    ignore=shutil.ignore_patterns("*.zip", "full-pc-captures", "isometric-catalog", "__pycache__", "native-proof*", "followup-proof", "switch-audit"))
    src = r2 / "artwork/cc0-pack/ea-redo-seasonal-src/christmas-81.png"
    poke(src, (1, 0), (1, 2, 3, 255))
    rc, out = run(r2, copy_assets(Path(tmp) / "a5"))
    check(rc != 0 and "is not the pinned original" in out, "5. a changed pinned original is refused")

    a = copy_assets(Path(tmp) / "a6"); poke(a / "seasonal/christmas/terrain-lights/52.png", (0, 0), (9, 9, 9, 255))
    rc, out = run(REPO, a)
    check(rc != 0 and "is not the pinned light layer" in out, "6. a changed leaf-light layer is refused")

print("test_ea_redo_terrain: " + ("PASS" if not fails else "%d FAILED" % len(fails)))
sys.exit(1 if fails else 0)
