# Copyright (c) 2026 CaveWii_v2 contributors
"""Native proxies for the actual Wii startup loop and migration frame budget."""
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
CC = sys.argv.pop(1) if len(sys.argv) > 1 else "gcc"


def block(text, anchor):
    start = text.index(anchor)
    brace = text.index("{", start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


class Startup(unittest.TestCase):
    def test_stage_non_baked_loader(self):
        stage = ROOT / "tools/wii_stage_server/source"
        loader = block((stage / "main.c").read_text(encoding="utf-8"),
                       "static void load_stage_token(void)")
        adapter = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "stage_auth.h"
#include "stage_token_bootstrap.h"
static int selected, open_error, missing_error, read_error, opened, sentinel;
static FILE* fixture_open(const char* path, const char* mode) {
    const char* paths[] = {CW_STAGE_TOKEN_PATH, CW_STAGE_TOKEN_LEGACY_PATH,
        CW_STAGE_TOKEN_OLD_CAVEX_PATH};
    assert(opened < 3 && !strcmp(path, paths[opened]) && !strcmp(mode, "rb"));
    if(opened++ != selected) { errno = missing_error; return NULL; }
    if(open_error) { errno = open_error; return NULL; }
    return (FILE*)&sentinel;
}
#define fopen fixture_open
#include "stage_token_file.h"
#undef fopen
static size_t fixture_read(void* dst, size_t size, size_t count, FILE* f) {
    assert(f == (FILE*)&sentinel && size == 1 && count >= 12);
    memcpy(dst, "safe-secret\n", 12);
    return read_error == 3 ? 3 : 12;
}
static int fixture_ferror(FILE* f) { (void)f; return read_error == 1; }
static int fixture_feof(FILE* f) { (void)f; return read_error != 3; }
static int fixture_close(FILE* f) { (void)f; return read_error == 2; }
#define fread fixture_read
#define ferror fixture_ferror
#define feof fixture_feof
#define fclose fixture_close
static char g_stage_token[CW_STAGE_TOKEN_MAX_BYTES + 2];
static int g_stage_token_provisioned, g_stage_token_locked;
''' + loader + r'''
int main(void) {
    for(int missing = 0; missing < 2; missing++) {
        missing_error = missing ? ENOTDIR : ENOENT;
        selected = -1; open_error = read_error = opened = 0;
        load_stage_token();
        assert(opened == 3 && !g_stage_token_locked && !g_stage_token_provisioned);
        for(selected = 0; selected < 3; selected++) {
            for(int failure = 0; failure < 6; failure++) {
                opened = 0;
                open_error = failure == 1 ? EACCES : failure == 2 ? EIO : 0;
                read_error = failure >= 3 ? failure - 2 : 0;
                load_stage_token();
                assert(opened == selected + 1);
                assert(g_stage_token_locked == (failure != 0));
                assert(g_stage_token_provisioned == (failure == 0));
                assert(failure ? !g_stage_token[0]
                               : !strcmp(g_stage_token, "safe-secret"));
            }
        }
    }
    puts("PASS shipping non-baked loader: all 3 paths, open/read/close/short errors lock; ENOENT/ENOTDIR missing");
}
'''
        with tempfile.TemporaryDirectory(prefix="cw-astra-stage-") as td:
            src = pathlib.Path(td) / "stage.c"
            exe = pathlib.Path(td) / "stage.exe"
            src.write_text(adapter)
            subprocess.run([CC, "-std=c99", "-Wall", "-Wextra", "-Werror",
                            "-I" + str(stage), str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_notice_boot_adapter(self):
        source = (ROOT / "source/main.c").read_text(encoding="utf-8")
        loop = block(source[source.index("/* Canonical CWD is established;"):], "for(;;)")
        display = (block(source, "struct storage_progress_display {") + ";\n"
                   + block(source, "static void storage_migration_display("))
        # Compile the shipping loop verbatim: a rig must not need the physical
        # input adapter. A player still sees/acknowledges the same one-time note.
        adapter = r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
/* UI card 17 r2: the shipping pacing rule (storage_migrate_screen_pace) is
 * compiled in; only the pixel writer is replaced by the stub below. */
#define storage_migrate_screen_draw storage_real_screen_draw
#include "platform/storage_migrate_screen.c"
#undef storage_migrate_screen_draw
typedef uint64_t ptime_t;
/* UI card 17: the progress callback paints the upgrade screen. */
static struct storage_migrate_screen_fb s_storage_screen;
static uint8_t console_font_8x16[4096];
static unsigned screen_paints;
/* r2: the first paint detaches the console; the loop reattaches it (and
 * prints what was held back) right after the copier returns. */
static unsigned panel_takes, panel_releases, attempts;
static void storage_panel_take(void) { assert(screen_paints == 1); panel_takes++; }
static void storage_panel_release(void) { assert(attempts == 1 && panel_takes == 1); panel_releases++; }
/* r3: the whole-screen paint first waits out replayed warnings (none here;
 * test_uifix_main B4 runs the real hold, release and loop together). */
static void storage_notes_hold(void) { assert(!screen_paints); }
/* UI card 17b: the retrace hook goes in right after the panel took the screen. */
static struct storage_migrate_screen_stripe s_storage_stripe;
static void storage_stripe_install(void) { assert(panel_takes == 1 && !panel_releases); }
bool storage_migrate_screen_draw(const struct storage_migrate_screen_fb* fb, const uint8_t* font,
    const struct storage_migration_progress* p, const char* build, unsigned frame, int scope) {
    (void)p; (void)frame;
    assert(fb == &s_storage_screen && font == console_font_8x16 && scope == STORAGE_SCREEN_FULL);
    assert(!strcmp(build, "Build native-startup-proxy"));
    screen_paints++; return true;
}
static ptime_t time_get(void) { return 0; }
static bool time_reached(ptime_t a, ptime_t b) { return a >= b; }
static ptime_t time_add_ms(ptime_t a, unsigned ms) { return a + ms; }
#define CW_BUILD_ID "native-startup-proxy"
static struct { bool enabled; } hw_run;
static bool s_storage_note;
static const char* s_storage_detail;
static unsigned prompts, acknowledgements;
static bool pending;
/* UPGFIX: the loop also hands over the other device and keeps the two lines
 * of the worlds-not-moved note for the title. */
static unsigned left, alias_armed;
static const char* other_seen;
static char s_storage_left_note[2][80];
static bool storage_pretend_usb_armed(const void* run) { (void)run; return alias_armed; }
static const char* storage_other_root(void) { return "usb:"; }
bool storage_migration_left_text(const struct storage_migration* r,
    char* line1, size_t size1, char* line2, size_t size2) {
    *line1 = *line2 = 0;
    if(!r->left_pending) return false;
    snprintf(line1, size1, "%u left", r->worlds_left);
    snprintf(line2, size2, "%s", r->left_folder); return true;
}
static const char* storage_root(void) { return "sd:"; }
static const char* storage_home(void) { return "sd:/apps/cavex-recrafted"; }
void storage_migration_format_progress(char* out, size_t size,
    const struct storage_migration_progress* p) {
    snprintf(out, size, "%s", p->item);
}
''' + display + r'''
bool storage_migrate_devices(const char* a, const char* b, const char* other, const char* c,
    struct storage_migration* r, FILE* f,
    storage_migration_progress_fn callback, void* user) {
    (void)a; (void)b; (void)c; (void)f;
    other_seen = other;
    assert(++attempts == 1);
    assert(callback == storage_migration_display && user);
    struct storage_progress_display* state = user;
    assert(!state->initialized);
    callback(&(struct storage_migration_progress){.item = "fixture"}, user);
    assert(state->initialized && screen_paints == 1 && panel_takes == 1 && !panel_releases);
    *r = (struct storage_migration){.notice_pending = pending,
        .worlds_left = left, .left_folders = left ? 1 : 0, .left_pending = left != 0,
        .left_folder = "sd:/saves"};
    return true;
}
static bool storage_mount_retry_screen(void) {
    /* The console is back before any prompt is printed. */
    prompts++; assert(s_storage_note && s_storage_detail && panel_releases == 1); return true;
}
bool storage_migration_notice_shown(const char* home) {
    (void)home; acknowledgements++; pending = false; return true;
}
static void boot(bool rig, bool notice) {
    hw_run.enabled = rig; pending = notice;
    prompts = acknowledgements = attempts = 0;
    screen_paints = panel_takes = panel_releases = 0;
''' + loop + r'''
    assert(attempts == 1);
    assert(panel_takes == 1 && panel_releases == 1);
    assert(acknowledgements == (unsigned)notice);
    assert(prompts == (unsigned)(notice && !rig));
    assert(!pending);
    /* The other device is offered unless usb: is the rig alias of the SD card. */
    assert(alias_armed ? !other_seen : other_seen && !strcmp(other_seen, "usb:"));
    /* Worlds left behind never add a console prompt or an acknowledgement
     * here: the note is handed to the title, also when nothing was copied. */
    if(left) assert(!strcmp(s_storage_left_note[0], "2 left")
        && !strcmp(s_storage_left_note[1], "sd:/saves"));
    else assert(!s_storage_left_note[0][0] && !s_storage_left_note[1][0]);
}
int main(void) {
    for(left = 0; left <= 2; left += 2) {
        for(alias_armed = 0; alias_armed < 2; alias_armed++) {
            boot(true, true); boot(false, true);
            boot(true, false); boot(false, false);
        }
    }
    puts("PASS compiled boot loop: rig auto-ack, physical player acknowledgement retained; other device offered (never the rig alias); worlds-not-moved note handed to the title");
}
'''
        with tempfile.TemporaryDirectory(prefix="cw-astra-boot-") as td:
            src = pathlib.Path(td) / "boot.c"
            exe = pathlib.Path(td) / "boot.exe"
            src.write_text(adapter)
            subprocess.run([CC, "-std=c99", "-Wall", "-Wextra", "-Werror",
                            "-I" + str(ROOT / "source"), str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_hash_frame(self):
        with tempfile.TemporaryDirectory(prefix="cw-astra-stack-") as td:
            obj = pathlib.Path(td) / "migration.o"
            subprocess.run([CC, "-std=c99", "-O2", "-fno-inline", "-fstack-usage",
                            "-DPLATFORM_PC", "-I" + str(ROOT / "source"),
                            "-I" + str(ROOT / "third_party"), "-c",
                            str(ROOT / "source/platform/storage_migrate.c"),
                            "-o", str(obj)], check=True)
            rows = obj.with_suffix(".su").read_text().splitlines()
            frames = [int(row.split("\t")[1]) for row in rows
                      if re.search(r":hash_file(?:\.|\t)", row)]
            self.assertTrue(frames, "production hash_file must have a stack-usage record")
            self.assertLessEqual(max(frames), 1024, "hash scratch must not occupy the Wii stack")
            print("PASS native production hash_file frame:", max(frames), "bytes (PC proxy)")

    def test_bounded_strings(self):
        migration = (ROOT / "source/platform/storage_migrate.c").read_text(encoding="utf-8")
        with self.subTest("hex digest"):
            self.assertNotRegex(block(migration, "static void hex_digest"), r"\bsprintf\s*\(")
        region = (ROOT / "source/network/region_archive.c").read_text(encoding="utf-8")
        with self.subTest("quarantine path"):
            self.assertFalse(re.search(r"\bstrcat\s*\(",
                                      block(region, "static bool region_quarantine_slot_impl")),
                             "quarantine path must use bounded formatting")

    def test_documented_launch_paths(self):
        doc = (ROOT / "docs/new_player_journey.md").read_text(encoding="utf-8")
        paths = re.findall(r"-Argv0\s+((?:sd:|usb:)?/?apps/[^\s'\"`]+/boot\.dol)", doc)
        self.assertGreaterEqual(len(paths), 4)
        self.assertTrue(all(p.endswith("apps/cavex-recrafted/boot.dol") for p in paths), paths)


if __name__ == "__main__":
    unittest.main()
