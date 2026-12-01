"""Compile the shipping S3 guest input block without copying its policy."""
from pathlib import Path
import sys

root, output = map(Path, sys.argv[1:])
source = (root / "source/main.c").read_text(encoding="utf-8")
start = "if((hw_run.enabled && hw_run.split_guest_walk"
end = "/* SPLIT_ACTION_SCRIPT (S1-d)"
if source.count(start) != 1 or source.count(end) != 1:
    raise SystemExit("S3 guest input slice markers changed or ambiguous")
block = source.split(start, 1)[1].split(end, 1)[0]
output.write_text(
    "/* Generated directly from source/main.c; do not edit. */\n"
    "static struct input_player_frame replay_guest_input(struct hw_run_config hw_run) {\n"
    "struct input_player_frame guest_frame = {0};\n"
    + start + block
    + "\nreturn guest_frame;\n}\n", encoding="utf-8")
