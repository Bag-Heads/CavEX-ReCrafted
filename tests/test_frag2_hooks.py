"""Compile the actual local zlib/FILE/fallback counter sites on the host.
Wii address filtering, allocator placement and cost still need hardware proof.
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", required=True)
    ap.add_argument("--red", choices=("zlib", "stdio", "fallback"))
    args = ap.parse_args()
    mem = (ROOT / "source/platform/mem2.c").read_text()
    region = (ROOT / "source/network/region_archive.c").read_text()
    census = mem[mem.index("static uint32_t s_mem1_owner_bytes"):
                 mem.index("void mem1_owner_acquire(")]
    hooks = "\n".join(function(region, sig) for sig in (
        "static FILE* region_churn_fopen(", "static int region_churn_fclose(",
        "static voidpf region_block_zalloc(", "static void region_block_zfree("))
    start = mem.index("\tif(!p && fallback) {")
    fallback = mem[start:mem.index("\n\tmem2_canary_fill(p, size)", start)]
    release = function(mem, "void mem2_free(void* ptr) {")
    start = release.index("\telse {\n\t\t/* This API")
    release = release[start + len("\telse {"):release.index("\n\tcarve_note", start)]
    # Take only the literal outside-carve branch, retaining its final brace.
    code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <zlib.h>
#include "platform/mem2.h"
static bool mem2_ready = true, fail_alloc;
static unsigned s_mem2_carve_spill, s_mem2_last_spill_bytes, s_mem2_oom;
static void* memalign(size_t align, size_t n) { (void)align; return fail_alloc ? NULL : malloc(n); }
void* mem2_alloc(size_t n) { return fail_alloc ? NULL : malloc(n); }
void mem2_free(void* p) { free(p); }
/* FILEBUF (faab40f77/c48d0bf32): the extracted region_churn_fopen/fclose call
 * the stdio buffer-pool hooks. Inert stubs here, like mem2_alloc/memalign
 * above: this test counts churn only; the pool has test_region_filebuf_pool. */
static void region_filebuf_attach(FILE* f) { (void)f; }
static int region_filebuf_detach(FILE* f) { (void)f; return -1; }
static void region_filebuf_release(int k) { (void)k; }
'''+census+hooks+'''
static void* fallback_test(void* p, bool fallback, size_t guarded) {
'''+fallback+'''
return p;
}
static void release_test(void* ptr) { if(!ptr) return;
'''+release+r'''
int main(void) {
    struct mem1_churn dormant_before[MEM1_CHURN_SITES], dormant_after[MEM1_CHURN_SITES];
    mem1_churn_snapshot(dormant_before);
    for(unsigned i = MEM1_CHURN_ZLIB; i < MEM1_CHURN_SITES; i++) {
        mem1_churn_diag_acquire(i, dormant_before, 123);
        mem1_churn_diag_release(i, dormant_before);
    }
    mem1_churn_snapshot(dormant_after);
    assert(!memcmp(dormant_before, dormant_after, sizeof dormant_before));
    mem1_churn_diag_enable(true);
    struct mem1_churn rows[MEM1_CHURN_SITES];
    FILE* f = region_churn_fopen("counter-fixture.tmp", "wb"); assert(f);
    assert(!region_churn_fclose(f)); assert(!remove("counter-fixture.tmp"));
    assert(!region_churn_fopen("missing-frag2-dir/missing", "rb"));
    mem1_churn_snapshot(rows);
    assert(rows[MEM1_CHURN_REGION_FILE].allocs == 1 && rows[MEM1_CHURN_REGION_FILE].frees == 1);
    assert(rows[MEM1_CHURN_REGION_FILE].requested == 0);
    void* p = region_block_zalloc(NULL, 7, 32); assert(p);
    region_block_zfree(NULL, p); region_block_zfree(NULL, NULL);
    fail_alloc = true; assert(!region_block_zalloc(NULL, 1, 1)); fail_alloc = false;
    mem1_churn_snapshot(rows);
    assert(rows[MEM1_CHURN_ZLIB].allocs == 1 && rows[MEM1_CHURN_ZLIB].frees == 1);
    assert(rows[MEM1_CHURN_ZLIB].requested == 224);
    p = fallback_test(NULL, true, 123); assert(p); release_test(p);
    fail_alloc = true; assert(!fallback_test(NULL, true, 123)); fail_alloc = false;
    assert(!fallback_test(NULL, false, 123)); release_test(NULL);
    mem1_churn_snapshot(rows);
    assert(rows[MEM1_CHURN_MEM2_LIBC].allocs == 1 && rows[MEM1_CHURN_MEM2_LIBC].frees == 1);
    assert(rows[MEM1_CHURN_MEM2_LIBC].requested == 123);
    puts("PASS actual zlib, FILE and memalign fallback hooks: acquisitions, frees, bytes, NULL/failure exclusions");
}
'''
    if args.red:
        site = dict(zlib="ZLIB", stdio="REGION_FILE", fallback="MEM2_LIBC")[args.red]
        code, removed = re.subn(r"mem1_churn_diag_(?:acquire|release)\(MEM1_CHURN_"+site+r",[^;]*;", "", code)
        assert removed == 2
    with tempfile.TemporaryDirectory() as td:
        path = Path(td)
        (path / "hooks.c").write_text(code)
        subprocess.run([args.cc, "-std=c99", "-UNDEBUG", "-I"+str(ROOT / "source"),
                        "-I"+str(ROOT / "third_party"), str(path / "hooks.c"),
                        "-o", str(path / "hooks.exe")], check=True)
        subprocess.run([str(path / "hooks.exe")], cwd=path, check=True)


if __name__ == "__main__":
    main()
