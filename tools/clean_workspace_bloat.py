#!/usr/bin/env python3
"""Audit and safely clean CaveWii_v2 workspace disk bloat (dry-run by default).

Usage:
  python tools/clean_workspace_bloat.py            # dry-run report only
  python tools/clean_workspace_bloat.py --apply    # remove leaked fixture dirs + stray build_* dirs

Never deletes tracked files, saves/, or tmp/jobs/ (tmp/jobs/ is reported with
top offenders and safe archive-to-D: instructions because it holds historical
logs and proof captures).
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]

LEAKED_FIXTURE_PREFIXES = (
    "test_",
    "spawner_visual_burst_",
    "map_fill_",
    "map_gen_admission_",
    "mem2_owner_",
    "save_level_",
    "g9x_dirty_reload_",
    ".cw-client-maps-",
    "tutorial_world_load_tmp_",
)

# Canonical build dirs allowed by CLAUDE.md / AGENTS.md:
#   build/        -> Wii release .dol
#   build-dev/    -> Wii dev .dol
#   build-focus/  -> PC focused coder builds (dev / test)
#   build-verify/ -> PC lead full-suite verification
CANONICAL_BUILD_DIRS = {
    "build",
    "build-dev",
    "build-ship",
    "build-testprof",
    "build-focus",
    "build-verify",
}


def dir_size(path: Path) -> int:
    total = 0
    if not path.exists():
        return 0
    stack = [path]
    while stack:
        cur = stack.pop()
        try:
            with os.scandir(cur) as it:
                for entry in it:
                    if entry.is_dir(follow_symlinks=False):
                        stack.append(Path(entry.path))
                    elif entry.is_file(follow_symlinks=False):
                        total += entry.stat().st_size
        except OSError:
            pass
    return total


def fmt_mb(nbytes: int) -> str:
    if nbytes >= 1024 * 1024 * 1024:
        return f"{nbytes / (1024 ** 3):7.2f} GB"
    return f"{nbytes / (1024 ** 2):7.1f} MB"


def git_tracked_prefixes() -> set[str]:
    out = subprocess.check_output(["git", "ls-files"], cwd=REPO_ROOT).decode("utf-8", "replace")
    return {line.split("/", 1)[0] for line in out.splitlines() if "/" in line}


def main() -> int:
    ap = argparse.ArgumentParser(description="Audit and clean CaveWii_v2 disk bloat.")
    ap.add_argument("--apply", action="store_true",
                    help="Actually delete leaked root test-fixture dirs and stray non-canonical build_* dirs.")
    args = ap.parse_args()

    tracked_roots = git_tracked_prefixes()

    print("=== Drive Space ===")
    for drv in ("C:/", "D:/"):
        try:
            u = shutil.disk_usage(drv)
            warn = " [BELOW 40 GB FLOOR!]" if drv == "C:/" and u.free < 40 * (1024 ** 3) else ""
            print(f"  {drv}  free {u.free / (1024 ** 3):6.1f} GB / {u.total / (1024 ** 3):6.1f} GB{warn}")
        except OSError:
            pass

    leaked_dirs: list[tuple[int, Path]] = []
    stray_build_dirs: list[tuple[int, Path]] = []
    canonical_build_dirs: list[tuple[int, Path]] = []

    for entry in os.scandir(REPO_ROOT):
        if not entry.is_dir(follow_symlinks=False):
            continue
        name = entry.name
        p = Path(entry.path)
        if name in tracked_roots:
            continue
        if name.startswith(LEAKED_FIXTURE_PREFIXES):
            leaked_dirs.append((dir_size(p), p))
        elif name in CANONICAL_BUILD_DIRS:
            canonical_build_dirs.append((dir_size(p), p))
        elif name.startswith("build") or name.startswith(".buildtmp"):
            stray_build_dirs.append((dir_size(p), p))

    print("\n=== Canonical Build Dirs (kept) ===")
    for sz, p in sorted(canonical_build_dirs, reverse=True):
        print(f"  {fmt_mb(sz)}  {p.name}/")

    print(f"\n=== Stray Non-Canonical Build Dirs ({len(stray_build_dirs)}) ===")
    stray_total = sum(sz for sz, _ in stray_build_dirs)
    for sz, p in sorted(stray_build_dirs, reverse=True):
        print(f"  {fmt_mb(sz)}  {p.name}/")

    leaked_total = sum(sz for sz, _ in leaked_dirs)
    print(f"\n=== Leaked Root Test-Fixture Dirs: {len(leaked_dirs)} ({fmt_mb(leaked_total).strip()}) ===")

    tmp_jobs = REPO_ROOT / "tmp" / "jobs"
    if tmp_jobs.is_dir():
        rows = sorted(
            ((dir_size(Path(e.path)) if e.is_dir(follow_symlinks=False) else e.stat().st_size, e.name)
             for e in os.scandir(tmp_jobs)),
            reverse=True,
        )
        jobs_total = sum(s for s, _ in rows)
        print(f"\n=== Historical tmp/jobs/ (NOT auto-deleted): {fmt_mb(jobs_total).strip()} ===")
        for sz, name in rows[:10]:
            print(f"  {fmt_mb(sz)}  tmp/jobs/{name}")
        print("  Tip: archive old tmp/jobs/<job> folders to D:/cavewii-archive/ once closed.")

    if not args.apply:
        print(f"\nDry-run only. Re-run with --apply to reclaim {fmt_mb(leaked_total + stray_total).strip()}.")
        return 0

    reclaimed = 0
    for sz, p in leaked_dirs + stray_build_dirs:
        shutil.rmtree(p, ignore_errors=True)
        if not p.exists():
            reclaimed += sz
            print(f"  REMOVED {p.name}/ ({fmt_mb(sz).strip()})")
    print(f"\nDone. Reclaimed {fmt_mb(reclaimed).strip()}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
