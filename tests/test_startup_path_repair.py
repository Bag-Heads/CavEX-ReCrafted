"""Compile and run the actual main.c post-config startup block without Wii I/O."""
import argparse
from pathlib import Path
import subprocess
import tempfile

p = argparse.ArgumentParser()
p.add_argument("--cc", required=True)
p.add_argument("--source", required=True)
a = p.parse_args()
repo = Path(a.source)
main = (repo / "source/main.c").read_text(encoding="utf-8")
block = main.split('hw_boot_trace_write("config_load_ok", &hw_run, "", false);', 1)[1]
block = block.split("// --cw-set overrides", 1)[0]
program = r'''
#include <assert.h>
#include <sys/stat.h>
#include <string.h>
#include "config.h"
#include "util.h"
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir(p, 0700)
#endif
const char* __real_path_from_root(const char*, char*, size_t);
const char* __wrap_path_from_root(const char* path, char* buf, size_t size) {
    const char* home = "sd:/apps/cavex-recrafted/";
    const char* resolved = __real_path_from_root(path,buf,size);
    /* Keep the production containment/bounds check, then address the native
     * fixture directory instead of attempting a Windows filename with ':'. */
    return resolved && !strncmp(resolved,home,strlen(home))
        ? resolved + strlen(home) : resolved;
}
static struct { struct config config_user; } gstate;
static const char* s_storage_detail;
static bool s_storage_note;
static const char* s_storage_path_notice;
static unsigned waits;
static bool storage_mount_retry_screen(void) { waits++; return true; }
int main(void) {
    gstate.config_user.root = json_parse_string("{\"paths\":{\"worlds\":\"sd:/apps/CaveWii_v2/saves\",\"texturepack\":\"texturepacks/beta-1.7.3\",\"audiopack\":\"sd:/texturepacks/beta-1.7.3\"},\"keep\":42}");
    assert(config_save(&gstate.config_user,"config.json"));
''' + block + r'''
    assert(waits == 0 && "startup must never wait for path repair");
    const char* keys[] = {"paths.worlds","paths.texturepack","paths.audiopack"};
    const char* expected[] = {"saves","assets","assets"};
    struct config disk = {0}; assert(config_create(&disk,"config.json"));
    for(unsigned i=0;i<3;i++) {
        assert(!strcmp(json_object_dotget_string(json_object(gstate.config_user.root),keys[i]),expected[i]));
        assert(!strcmp(json_object_dotget_string(json_object(disk.root),keys[i]),expected[i]));
    }
    assert(config_read_int(&disk,"keep",0) == 42);
    assert(s_storage_path_notice);
    config_destroy(&gstate.config_user);
    gstate.config_user = disk;
    s_storage_path_notice = NULL;
''' + block + r'''
    assert(!waits && !s_storage_path_notice);
    /* A real in-home selection survives; foreign/traversal/missing values
     * and types are repaired together without dropping unrelated settings. */
    assert(MKDIR("texturepacks") == 0);
    assert(MKDIR("texturepacks/picked") == 0);
    config_set_string(&gstate.config_user,"paths.texturepack","sd:/apps/cavex-recrafted/texturepacks/picked");
    config_set_string(&gstate.config_user,"paths.audiopack","../foreign");
    unsigned repaired;
    assert(config_repair_storage_paths(&gstate.config_user,"config.json",&repaired,stderr));
    assert(repaired == 1);
    assert(!strcmp(json_object_dotget_string(json_object(gstate.config_user.root),"paths.audiopack"),"sd:/apps/cavex-recrafted/texturepacks/picked"));
    /* SNDSTICK: an in-home Beta sound choice whose folder is missing at boot
     * (card swapped, folder renamed/damaged) is KEPT -- the audio resolver
     * plays built-in sounds for the session; only the player changes it. */
    config_set_string(&gstate.config_user,"paths.audiopack","sd:/apps/cavex-recrafted/texturepacks/beta-1.7.3");
    assert(config_save(&gstate.config_user,"config.json"));
    assert(config_repair_storage_paths(&gstate.config_user,"config.json",&repaired,stderr));
    assert(repaired == 0 && "boot repair rewrote a missing in-home audio pack choice");
    assert(!strcmp(json_object_dotget_string(json_object(gstate.config_user.root),"paths.audiopack"),"sd:/apps/cavex-recrafted/texturepacks/beta-1.7.3"));
    { struct config kept = {0}; assert(config_create(&kept,"config.json"));
      assert(!strcmp(json_object_dotget_string(json_object(kept.root),"paths.audiopack"),"sd:/apps/cavex-recrafted/texturepacks/beta-1.7.3"));
      config_destroy(&kept); }
    /* SNDSTICK r2 (Sol P2): a path that IS a regular file was never a pack
     * folder; it is rejected like any other bad value. */
    { FILE* f = fopen("texturepacks/afile","wb"); assert(f); fputs("x",f); fclose(f); }
    config_set_string(&gstate.config_user,"paths.audiopack","sd:/apps/cavex-recrafted/texturepacks/afile");
    assert(config_repair_storage_paths(&gstate.config_user,"config.json",&repaired,stderr));
    assert(repaired == 1 && "boot repair kept an audio choice that points at a file");
    assert(!strcmp(json_object_dotget_string(json_object(gstate.config_user.root),"paths.audiopack"),"sd:/apps/cavex-recrafted/texturepacks/picked"));
    json_object_dotset_number(json_object(gstate.config_user.root),"paths.worlds",42);
    config_set_string(&gstate.config_user,"paths.texturepack","");
    config_set_string(&gstate.config_user,"paths.audiopack","usb:/elsewhere");
    assert(config_save(&gstate.config_user,"config.json"));
    assert(remove("config.json") == 0 && MKDIR("config.json") == 0);
''' + block + r'''
    assert(!waits && strstr(s_storage_path_notice,"could not be saved"));
    assert(!strcmp(json_object_dotget_string(json_object(gstate.config_user.root),"paths.worlds"),"saves"));
    assert(!strcmp(json_object_dotget_string(json_object(gstate.config_user.root),"paths.texturepack"),"assets"));
    assert(!strcmp(json_object_dotget_string(json_object(gstate.config_user.root),"paths.audiopack"),"assets"));
    config_destroy(&gstate.config_user);
    puts("PASS production startup block: no modal wait, defaults persisted, next boot silent, valid home retained, write failure nonmodal");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="cw-startup-path-") as tmp:
    src = Path(tmp) / "startup.c"
    exe = Path(tmp) / "startup.exe"
    src.write_text(program)
    cmd = [a.cc, "-std=c99", "-UNDEBUG", "-DPLATFORM_WII", "-I" + str(repo / "source"),
           "-I" + str(repo / "third_party"), str(src),
           *[str(repo / "source" / f) for f in ("config.c", "util.c", "parson/parson.c")],
           "-o", str(exe), "-Wl,--wrap=path_from_root", "-lm"]
    subprocess.run(cmd, check=True)
    subprocess.run([str(exe)], cwd=tmp, check=True)

    # Exercise the actual setup twice, including the precise teardown that
    # hid the old retry prompt. Replace only the direct cold-reset register.
    setup = main.split("static bool storage_console_setup(void) {",1)[1]
    setup = "static bool storage_console_setup(void) {" + setup.split("static bool storage_mount_retry_screen",1)[0]
    setup = setup.split("struct storage_progress_display",1)[0]
    setup = setup.replace("*(vu16*)0xCC002002 = 0;", "vi_reset = 0;")
    console = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
typedef struct { int fbWidth, xfbHeight, viTVMode; } GXRModeObj;
static GXRModeObj mode = {640,480,1};
static uint32_t pixels[640*480/2];
static int allocation, selected, configured, visible_fb, black=1, vi_reset, syncs;
static void* s_storage_screen_fb;
/* UI card 17: setup also hands the XFB to the upgrade screen (padded line). */
static struct storage_migrate_screen_fb { void* pixels; int width, height, stride; } s_storage_screen;
#define VIDEO_PadFramebufferWidth(w) (((w) + 15) & ~15)
#define MEM_K0_TO_K1(p) (p)
#define VI_DISPLAY_PIX_SZ 2
#define VI_NON_INTERLACE 1
static void VIDEO_Init(void) {}
static GXRModeObj* VIDEO_GetPreferredMode(void* p) { return &mode; }
static void* SYS_AllocateFramebuffer(GXRModeObj* p) { allocation++; return pixels; }
static void console_init(void* fb,int x,int y,int w,int h,int stride) { assert(fb == pixels); selected=1; }
static void VIDEO_Configure(GXRModeObj* p) { configured=1; }
static void VIDEO_SetNextFramebuffer(void* fb) { assert(fb == pixels); visible_fb=1; }
static void VIDEO_SetBlack(bool value) { black=value; }
static void VIDEO_Flush(void) {}
static void VIDEO_WaitVSync(void) { syncs++; }
/* UI card 17 r3: setup first waits out replayed warnings (none here;
 * test_uifix_main B4 runs the real hold in the real call order). */
static void storage_notes_hold(void) {}
static void storage_stripe_remove(void) {} /* UI card 17b: the retrace hook is B3/B4's */
''' + setup + r'''
int main(void) {
    assert(storage_console_setup());
    assert(selected && !black && configured && visible_fb && syncs);
    selected=configured=visible_fb=syncs=0; black=1;
    assert(storage_console_setup());
    assert(allocation == 1 && selected && !black && configured && visible_fb && syncs);
    assert(s_storage_screen.pixels == pixels && s_storage_screen.width == 640
        && s_storage_screen.height == 480 && s_storage_screen.stride == 1280);
    puts("PASS reused console XFB reattaches stdout and restores visible VI before retry wait");
}
'''
    src.write_text(console, encoding="utf-8")
    subprocess.run([a.cc,"-std=c99","-UNDEBUG",str(src),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],cwd=tmp,check=True)

# Missing-soak admission must reach the settled accept/main loop, then report.
admission = main[main.index('\t\tif(hw_run.soak_route[0] && hw_run.autoload_name[0]'):].split('\n\t\t// --cw-seed', 1)[0]
program = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#define CW_BUILD_ID "test"
typedef char string_t[512];
static void string_init_printf(char* s, const char* fmt, ...) { va_list a; va_start(a,fmt); vsnprintf(s,512,fmt,a); va_end(a); }
#define string_get_cstr(s) (s)
#define string_clear(s) ((void)0)
static struct { struct { int unused; } config_user; } gstate;
static struct { char soak_route[64], autoload_name[64]; int64_t seed; bool split_guest; } hw_run = {"planned","PlannedSoak42S3",42,true};
static const char* s_autoload_failure;
static unsigned premature_done;
static const char* config_read_string(void* c,const char* k,const char* d) { return "missing-saves"; }
static bool hw_run_config_set_string(void* c,const char* k,const char* v) { return true; }
static void hw_boot_trace_write(const char* p,void* h,const char* d,bool b) {}
static void hw_telemetry_emit_profile_done(const char* reason) { premature_done++; }
enum soak_world_identity { SOAK_WORLD_MATCH, SOAK_WORLD_TREE_REFUSED };
static enum soak_world_identity soak_world_provenance_check(const char* w,const char* p,const char* b,int64_t s,unsigned a,const char* l) { return SOAK_WORLD_TREE_REFUSED; }
static enum soak_world_identity soak_world_seed_check(const char* p,int64_t s) { assert(0); return SOAK_WORLD_MATCH; }
static int startup(void) {
''' + admission + r'''
return 0; }
int main(void) {
    assert(startup() == 0 && "missing world must reach settled accept/title, not return from main");
    assert(!premature_done && "profile_done before accept cannot reach collector");
    assert(s_autoload_failure && "retain explicit terminal refusal for the frame loop");
    puts("PASS missing named soak reaches settled accept/title with pending terminal refusal");
}
'''
with tempfile.TemporaryDirectory(prefix="cw-autoload-") as tmp:
    src=Path(tmp)/"autoload.c"; exe=Path(tmp)/"autoload.exe"
    src.write_text(program,encoding="utf-8")
    subprocess.run([a.cc,"-std=c99","-UNDEBUG",str(src),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],cwd=tmp,check=True)

# Execute the shipped missing-name menu branch, including an empty save list.
world_source=(repo/"source/game/gui/screen_select_world.c").read_text(encoding="utf-8")
menu=world_source[world_source.index('\tif(!autoload_done && autoload_name && autoload_name[0]'):].split('\n\t// Debug ("debug.texpack_reload_test"',1)[0]
program=r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
static int autoload_done;
static char sworld_status[128];
static const char* autoload_name="deleted-world";
static unsigned count, loads;
enum { WORLD_ROW_PENDING, WORLD_ROW_OK };
struct world_option { const char *directory, *path; int state; };
static struct world_option rows[1]={{"retained-world","saves/retained-world",WORLD_ROW_OK}};
static struct { void* data; } list={rows}, *worlds=&list;
static size_t screen_sworld_count(void) { return count; }
/* Every stub row is resolved (WORLD_ROW_OK), so the list is settled. */
static bool screen_sworld_settled(void) { return true; }
#define string_get_cstr(s) (s)
#define LOAD_SAVE 0
static int screen_select_world;
static void sworld_arm_client_creative(const struct world_option* p,void* n) {}
static void loading_reason_begin(int p,int r) {}
static void loading_reason_end(int p) {}
static bool loading_notice_gate_load_world(const char* p,void* s) { loads++; return true; }
static void tick(void) {
''' + menu + r'''
}
int main(void) {
    for(count=0;count<=1;count++) {
        autoload_done=0; sworld_status[0]=0; tick();
        assert(autoload_done && strstr(sworld_status,"not found") && !loads);
        tick(); assert(!loads);
    }
    autoload_name="retained-world"; autoload_done=0; count=1; tick(); assert(loads==1);
    puts("PASS missing player autoload: empty/nonempty saves show message, latch once, never load another world; valid name still loads");
}
'''
with tempfile.TemporaryDirectory(prefix="cw-autoload-menu-") as tmp:
    src=Path(tmp)/"menu.c"; exe=Path(tmp)/"menu.exe"
    src.write_text(program,encoding="utf-8")
    subprocess.run([a.cc,"-std=c99","-UNDEBUG",str(src),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],cwd=tmp,check=True)

# Terminal admission retries under backpressure only after the normal accept.
frame=main[main.index('\t\tif(s_autoload_failure && !hw_profile_done_sent'):].split('\n\t\tpower_quit_consume_requests();',1)[0]
program=r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
static const char* s_autoload_failure="autoload_world_missing";
static bool hw_profile_done_sent;
static unsigned hw_profile_done_at, tries, quiesces;
static struct { float auto_exit_grace_seconds; } hw_run;
static unsigned time_get(void) { return 42; }
static bool hw_telemetry_try_emit_profile_done(const char* why) { return ++tries > 1; }
static void hw_telemetry_quiesce(void) { quiesces++; }
static void frame(void) {
''' + frame + r'''
}
int main(void) {
    frame(); assert(!hw_profile_done_sent && !quiesces);
    frame(); assert(hw_profile_done_sent && quiesces==1 && hw_profile_done_at==42);
    frame(); assert(tries==2 && quiesces==1 && hw_run.auto_exit_grace_seconds==5.0F);
    puts("PASS terminal refusal retries admission, quiesces once after success");
}
'''
with tempfile.TemporaryDirectory(prefix="cw-autoload-terminal-") as tmp:
    src=Path(tmp)/"terminal.c"; exe=Path(tmp)/"terminal.exe"
    src.write_text(program,encoding="utf-8")
    subprocess.run([a.cc,"-std=c99","-UNDEBUG",str(src),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],cwd=tmp,check=True)
