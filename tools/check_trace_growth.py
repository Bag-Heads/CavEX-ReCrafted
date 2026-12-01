"""Offline T20 before/after cw_*trace* evidence for a NON-journey boot."""
import argparse
import json
from pathlib import Path
from new_player_fixtures import safe, sha, tree


def traces(card):
    card = safe(card)
    tree(card)  # reject links and casefold collisions throughout the fake/card tree
    return {p.relative_to(card).as_posix(): dict(size=p.stat().st_size, sha256=sha(p.read_bytes()))
            for p in sorted(card.rglob("*")) if p.is_file()
            and p.name.casefold().startswith("cw_") and "trace" in p.name.casefold()[3:]}


def run(phase, card, manifest, run_id, dry_run=False):
    card, manifest = safe(card), safe(manifest)
    if not card.is_dir() or manifest == card or card in manifest.parents:
        raise ValueError("existing card and manifest outside card required")
    now = traces(card)
    if phase == "before":
        if manifest.exists():
            raise ValueError("trace manifest already exists")
        result = dict(card=str(card), run_id=run_id, traces=now)
        if not dry_run:
            with manifest.open("x", encoding="utf-8") as f:
                json.dump(result, f, indent=2)
    else:
        before = json.loads(manifest.read_text(encoding="utf-8"))
        if before["run_id"] != run_id or before["card"] != str(card):
            raise ValueError("wrong trace run/card")
        changed = {n: dict(before=before["traces"].get(n), after=now.get(n))
                   for n in set(now) | set(before["traces"]) if now.get(n) != before["traces"].get(n)}
        if changed:
            raise ValueError("cw_*trace* changed: " + json.dumps(changed, sort_keys=True))
        result = dict(traces=now, unchanged=True)
    return dict(status="DRY_RUN" if dry_run else "PASS", **result)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("phase", choices=("before", "after"))
    p.add_argument("--card", type=Path, required=True)
    p.add_argument("--manifest", type=Path, required=True)
    p.add_argument("--run-id", required=True)
    p.add_argument("--dry-run", action="store_true")
    a = p.parse_args()
    print(json.dumps(run(a.phase, a.card, a.manifest, a.run_id, a.dry_run), sort_keys=True))


if __name__ == "__main__":
    main()
