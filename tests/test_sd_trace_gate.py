"""T20: run the actual Wii appender bodies on PC with a recorded stdio boundary.

Only SDK/thread identity and storage lookup are substituted. The guards, budget,
formatting and flush/close code are read verbatim from production, including the
real header-only canary helper. Socket SDK calls are audited separately.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def function(path, name):
    text = (ROOT / path).read_text(encoding="utf-8")
    match = re.search(r"^static void " + name + r"\([^;]+?\)\s*\{", text, re.M)
    assert match, name
    end = match.end()
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[match.start():end]


def main():
    main_source = (ROOT / "source/main.c").read_text(encoding="utf-8")
    assert "volatile bool g_cw_sd_trace_off = true;" in main_source
    startup = main_source[main_source.index("int main(int argc,"):]
    assignment = "g_cw_sd_trace_off = !hw_run.enabled;"
    assert startup.index(assignment) < startup.index('hw_boot_trace_write(')
    staged = startup.index('"sd:/cw_run_args.txt"')
    assert staged < startup.index(assignment, staged) < startup.index("watchdog_install_fault_handler()")
    boot_trace = function("source/main.c", "hw_boot_trace_write")
    assert boot_trace.index("CW_SD_TRACE_OFF()") < boot_trace.index("fopen(")

    # Each socket trace must check the switch before opening, on ALL three
    # paths: connect, read and write. util.c supplies paths, not appenders.
    socket = (ROOT / "source/platform/wii/net_socket.c").read_text(encoding="utf-8")
    for kind in ("CONNECTOR", "READ", "WRITE"):
        opened = socket.index("fopen(storage_file(STORAGE_TRACE_" + kind + ")")
        assert "CW_SD_TRACE_OFF()" in socket[opened-150:opened], kind

    functions = [
        ("source/network/server_remote.c", "cw_pump_lock_trace"),
        ("source/network/server_remote_protocol.c", "cw_dispatch_trace"),
        ("source/network/server_remote_protocol.c", "cw_dispatch_trace_bare"),
        ("source/network/server_remote_transport.c", "cw_decode_trace"),
        ("source/network/server_remote_transport.c", "cw_lock_trace"),
        ("source/network/server_remote_transport.c", "cw_write_trace"),
        ("source/network/client_interface.c", "cw_reset_trace_budgeted"),
        ("source/network/client_interface.c", "cw_clin_trace"),
    ]
    bodies = "\n".join(function(path, name) for path, name in functions)
    harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static unsigned opens;
static char output[256];
static char transcript[2048];
static FILE* trace_open(const char* path, const char* mode) {
    assert(!strcmp(mode, "a")); (void)path;
    opens++; return tmpfile();
}
static int trace_close(FILE* f) {
    rewind(f); size_t n = fread(output, 1, sizeof(output)-1, f);
    output[n] = 0;
    assert(strlen(transcript) + n < sizeof(transcript));
    strcat(transcript, output); return fclose(f);
}
#define fopen trace_open
#define fclose trace_close
#define PLATFORM_WII
#include "platform/cw_canary.h"
volatile bool g_cw_sd_trace_off = true;
enum {STORAGE_BOOT_TRACE, STORAGE_TRACE_READ, STORAGE_TRACE_WRITE};
static const char* storage_file(int kind) { (void)kind; return "recorded"; }
#define LWP_GetSelf() 42u
''' + bodies + r'''
static void call_all(unsigned* budget) {
    cw_pump_lock_trace("pump", 7); cw_dispatch_trace(1, 2);
    cw_dispatch_trace_bare("dispatch"); cw_decode_trace(3);
    cw_lock_trace("lock", 4); cw_write_trace("write", 5, 6);
    cw_reset_trace_budgeted(budget, "reset"); cw_clin_trace("client");
}
int main(void) {
    unsigned budget = 1;
    struct cw_canary c; cw_canary_paint(&c); c.words[0] = 0;
    for(unsigned i = 0; i < 500; i++) call_all(&budget);
    assert(cw_canary_scan("unused", "test", &c, &budget) == 0);
    assert(opens == 0 && budget == 1);
    g_cw_sd_trace_off = false;
    call_all(&budget);
    assert(opens == 8 && budget == 0);
    assert(!strcmp(transcript,
        "pump n=7\nprocess_event kind=1 ptype=2\ndispatch\n"
        "decode_event type=3\nlock type=4\nwrite a=5 b=6\n"
        "world_reset_reset\nclin=client who=0000002a\n"));
    assert(!strcmp(output, "clin=client who=0000002a\n"));
    budget = 1;
    assert(cw_canary_scan("unused", "test", &c, &budget) == 0);
    assert(opens == 9 && budget == 0);
    assert(strstr(output, "CANARY_CLOBBER label=test idx=0"));
    cw_write_trace("next", 8, 9);
    assert(opens == 10 && !strcmp(output, "next a=8 b=9\n"));
    puts("PASS trace off: zero opens and budgets retained; on: all 8 appenders, canary and exact line bytes retained");
}
'''
    with tempfile.TemporaryDirectory(prefix="cw_trace_gate_") as temp:
        source = Path(temp) / "trace.c"
        exe = Path(temp) / "trace.exe"
        source.write_text(harness)
        subprocess.run([sys.argv[1], "-std=c99", "-Wall", "-Wextra", "-Werror",
                        "-I" + str(ROOT / "source"), str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS boot default/argument ordering and all three SDK socket trace guards")


if __name__ == "__main__":
    main()
