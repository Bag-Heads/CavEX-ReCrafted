"""RELOADBEAT r2: compile main.c's loader-service code verbatim into a test.

Slices, unchanged, the s_wait_hb state, loader_services_set,
boot_gate_apply_service, boot_gate_loaders_after_boot and
apply_heartbeat_service out of source/main.c (the precedent is
slice_packbg_main.py); tests/test_reload_heartbeat.c supplies the few main.c
statics they read (s_gate, s_anchor, emit_hw_heartbeat, ...).
"""
from pathlib import Path
import sys

root, output = map(Path, sys.argv[1:])
source = (root / "source/main.c").read_text(encoding="utf-8")


def between(start, end):
    if source.count(start) != 1 or source.count(end) != 1:
        raise SystemExit(f"RELOADBEAT slice markers changed or ambiguous: {start!r}")
    body = source.split(start, 1)[1]
    if end not in body:
        raise SystemExit(f"RELOADBEAT slice end not after start: {end!r}")
    return start + body.split(end, 1)[0]


parts = [
    between("static struct {\n\tbool armed;\n\tuint32_t* tick;", "/* RELOADBEAT (B69"),
    between("void audio_music_set_scan_service(void (*fn)(void*), void* ctx);\n"
            "void texturepacks_set_service(void (*fn)(void*), void* ctx);\n"
            "static void loader_services_set(",
            "static void boot_gate_preinit(void) {"),
    between("static void apply_heartbeat_service(void);\n"
            "static void boot_gate_apply_service(void* ctx) {",
            "/* BOOTGATE: a world load started while the cards were up"),
    between("static void boot_gate_loaders_after_boot(void) {",
            "/* True while the title screen must not see input"),
    between("static void apply_heartbeat_service(void) {",
            "static bool wait_spawn_probes("),
]
output.write_text("/* Generated verbatim from source/main.c; do not edit. */\n"
                  + "\n".join(parts), encoding="utf-8")
