"""Compile the shipping split death-view arbitration (main.c) without copying
its policy: local_session_gameplay_active + local_death_arbitrate, verbatim."""
from pathlib import Path
import sys

root, output = map(Path, sys.argv[1:])
source = (root / "source/main.c").read_text(encoding="utf-8")


def function(head):
    if source.count(head) != 1:
        raise SystemExit("death arbitration slice marker changed or ambiguous: " + head)
    start = source.index(head)
    end = source.index("\n}\n", start) + 3
    return source[start:end]


output.write_text(
    "/* Generated directly from source/main.c; do not edit. */\n"
    + function("static bool local_session_gameplay_active(")
    + function("static bool local_death_arbitrate("), encoding="utf-8")
