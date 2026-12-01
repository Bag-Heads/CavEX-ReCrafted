"""Extract the actual test-profile refill adapter for native inventory tests."""
from pathlib import Path
import sys

root, output = map(Path, sys.argv[1:])
source = (root / "source/main.c").read_text(encoding="utf-8")
head = 'static __attribute__((noinline, optimize("Os", "no-unroll-loops")))\nbool snd_refill('
if source.count(head) != 1:
    raise SystemExit("snd_refill slice marker changed or ambiguous")
start = source.index(head)
end = source.index("\n}\n", start) + 3
output.write_text("/* Generated from source/main.c; do not edit. */\n"
                  + source[start:end], encoding="utf-8")
