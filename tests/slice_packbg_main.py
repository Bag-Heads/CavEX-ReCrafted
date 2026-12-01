"""Compile the shipping backdrop adapter and its registered hooks verbatim."""
from pathlib import Path
import sys

root, output = map(Path, sys.argv[1:])
source = (root / "source/main.c").read_text(encoding="utf-8")


def between(start, end):
    if source.count(start) != 1 or source.count(end) != 1:
        raise SystemExit("PACKBG adapter slice markers changed or ambiguous")
    return start + source.split(start, 1)[1].split(end, 1)[0]


adapter = between("static const char* bake_job_pack(void)",
                  "static void bake_host_register(bool selftest)")
hooks = between("\tstatic const struct backdrop_job_hooks job = {",
                "\tscreen_texturepacks_set_backdrop_hooks(&job);")
output.write_text(
    "/* Generated verbatim from source/main.c; do not edit. */\n"
    + adapter + "\nstatic void register_main_job(void) {\n" + hooks
    + "\tscreen_texturepacks_set_backdrop_hooks(&job);\n}\n", encoding="utf-8")
