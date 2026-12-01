"""Execute production console setup and path-notice rendering with fake Wii I/O."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
main = (Path(sys.argv[2]) if len(sys.argv) > 2 else root / "source/main.c").read_text(encoding="utf-8")

def function(name):
    match = re.search(r"^static (?:void|bool) " + name + r"\([^;]+?\)\s*\{", main, re.M)
    assert match, name
    end, depth = match.end(), 1
    while depth:
        depth += (main[end] == "{") - (main[end] == "}")
        end += 1
    return main[match.start():end]

console = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { int fbWidth, xfbHeight, viTVMode; } GXRModeObj;
static GXRModeObj mode = {640,480,1};
static uint32_t pixels[640*576/2+2];
static int allocations, selected, black=1, vi_reset;
static void* s_storage_screen_fb;
/* UI card 17: setup also hands the XFB to the upgrade screen (padded line). */
static struct storage_migrate_screen_fb { void* pixels; int width, height, stride; } s_storage_screen;
#define VIDEO_PadFramebufferWidth(w) (((w) + 15) & ~15)
#define MEM_K0_TO_K1(p) (p)
#define VI_DISPLAY_PIX_SZ 2
#define VI_NON_INTERLACE 1
static void VIDEO_Init(void) {}
static GXRModeObj* VIDEO_GetPreferredMode(void* p) { return &mode; }
static void* SYS_AllocateFramebuffer(GXRModeObj* p) { allocations++; return pixels+1; }
static void console_init(void* fb,int x,int y,int w,int h,int stride) {
    /* Borders and every bottom line must already be black before attachment. */
    uint32_t* frame=fb;
    for(int i=0;i<stride*mode.xfbHeight/4;i++) assert(frame[i]==UINT32_C(0x10801080));
    assert(pixels[0]==UINT32_C(0xa5a5a5a5));
    assert(frame[stride*mode.xfbHeight/4]==UINT32_C(0xa5a5a5a5));
    selected++;
}
static void VIDEO_Configure(GXRModeObj* p) {}
static void VIDEO_SetNextFramebuffer(void* fb) {}
static void VIDEO_SetBlack(bool value) { black=value; }
static void VIDEO_Flush(void) {}
static void VIDEO_WaitVSync(void) {}
/* UI card 17 r3: setup first waits out replayed warnings (B4 runs the real one). */
static void storage_notes_hold(void) {}
static void storage_stripe_remove(void) {} /* UI card 17b: the retrace hook is B3/B4's */
''' + function("storage_console_setup").replace("*(vu16*)0xCC002002 = 0;", "vi_reset = 0;") + r'''
int main(void) {
    for(int height=480;height<=576;height+=48) {
        mode.xfbHeight=height;
        memset(pixels,0xa5,sizeof(pixels));
        assert(storage_console_setup() && !black);
    }
    assert(allocations==1 && selected==3);
    puts("PASS G1: full YUV black, all NTSC/PAL lines, reuse, no overwrite");
}
'''

notice_start = main.index("\t\tif(s_storage_path_notice && !boot_gate_blocks_title())") if "\t\tif(s_storage_path_notice && !boot_gate_blocks_title())" in main else main.index("\t\tif(s_storage_path_notice &&", main.index("boot_gate_draw(); /* BOOT-CREDITS"))
notice = main[notice_start:main.index("#endif", notice_start)]
notice_program = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
static const char* s_storage_path_notice="Unavailable data paths reset";
static int screen_title, screen_game, screen_options;
static struct { struct { void* current_screen; } players[1]; } gstate;
static bool blocked;
static uint64_t now_ms;
static unsigned draws;
static bool boot_gate_blocks_title(void) { return blocked; }
static uint64_t cw_mob_cost_now_ns(void) { return now_ms*UINT64_C(1000000); }
static void gfx_mode_gui(void) {}
static int gfx_height(void) { return 480; }
static void gutil_text(int x,int y,const char* text,int size,bool shadow) { draws++; }
static void render(void) {
''' + notice + r'''
}
int main(void) {
    gstate.players[0].current_screen=&screen_game;
    for(now_ms=1000;now_ms<21000;now_ms+=1000) render();
    assert(!draws && s_storage_path_notice && "autoload must defer the one-time notice");
    gstate.players[0].current_screen=&screen_title; blocked=true; render();
    assert(!draws && s_storage_path_notice);
    blocked=false; render(); assert(draws==1);
    gstate.players[0].current_screen=&screen_options;
    now_ms+=1000; render(); assert(draws==1);
    gstate.players[0].current_screen=&screen_game; render(); assert(draws==1);
    gstate.players[0].current_screen=&screen_title;
    now_ms+=15000; render(); assert(!s_storage_path_notice);
    now_ms+=1000; render(); assert(draws==1);
    puts("PASS G2: autoload/gameplay/options silent; pending until visible title; expires once");
}
'''

with tempfile.TemporaryDirectory(prefix="cw-uifix-") as temp:
    for label, program in (("G1", console), ("G2", notice_program)):
        if len(sys.argv)>3 and label != sys.argv[3]:
            continue
        src, exe = Path(temp)/(label+".c"), Path(temp)/(label+".exe")
        src.write_text(program, encoding="utf-8")
        subprocess.run([sys.argv[1], "-std=c99", "-UNDEBUG", str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

    if len(sys.argv) <= 3 or sys.argv[3] == "B3":
        display = main[main.index("struct storage_progress_display {"):main.index("static bool storage_mount_retry_screen")]
        # UI card 17 r2: the console detach / keep / reattach helpers, verbatim.
        panel = main[main.index("/* UI card 17 r2: while the upgrade panel owns the XFB"):main.index("static bool storage_console_setup(void) {")]
        program = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <sys/types.h>
/* The shipping pacing rule and message buffer are compiled in; only the
 * pixel writer is replaced by the recorder below. */
/* UI card 17b r2: every STORAGE_STRIPE_BARRIER() of the shipping code (the
 * stripe functions and main.c) is recorded: 'H' = hold was set at the
 * barrier, 'h' = it was clear; the fake pixel writer adds 'D' per bars paint. */
static void barrier_seen(void);
#define STORAGE_STRIPE_BARRIER() barrier_seen()
#define storage_migrate_screen_draw storage_real_screen_draw
#include "platform/storage_migrate_screen.c"
#undef storage_migrate_screen_draw
typedef uint64_t ptime_t;
static ptime_t now;
static unsigned paints, frames[16];
static int scopes[16];
static uint8_t steps[16];
static char frame[1024];
/* Fake libogc: one console that draws on the XFB, attached to stdout and
 * stderr through devoptab_list exactly as console_init does it. */
struct _reent;
typedef struct { const char* name; ssize_t (*write_r)(struct _reent*, void*, const char*, size_t); } devoptab_t;
enum { STD_IN, STD_OUT, STD_ERR };
static bool panel_on_screen, draw_ok = true;
static unsigned console_writes, setups;
static char console_text[4096];
static ssize_t console_write(struct _reent* r, void* fd, const char* bytes, size_t n) {
    (void)r; (void)fd;
    assert(!panel_on_screen && "the console drew over the upgrade panel");
    console_writes++;
    size_t used = strlen(console_text);
    assert(used + n < sizeof(console_text));
    memcpy(console_text + used, bytes, n); console_text[used + n] = 0;
    return (ssize_t)n;
}
static const devoptab_t console_tab = {"stdout", console_write};
static const devoptab_t* devoptab_list[3] = {NULL, &console_tab, &console_tab};
/* What printf / fprintf(stderr) do on the Wii: unbuffered, through the table. */
static int out_print(const char* fmt, ...) {
    char text[2048]; va_list args; va_start(args,fmt); int n = vsnprintf(text,sizeof(text),fmt,args); va_end(args);
    assert(n >= 0 && (size_t)n < sizeof(text));
    return (int)devoptab_list[STD_OUT]->write_r(NULL, NULL, text, (size_t)n);
}
static void err_print(const char* text) { devoptab_list[STD_ERR]->write_r(NULL, NULL, text, strlen(text)); }
/* UI card 17: the callback paints the upgrade screen; record each paint. */
static uint32_t xfb[640*480/2];
static struct storage_migrate_screen_fb s_storage_screen = {xfb, 640, 480, 1280};
static uint8_t console_font_8x16[4096];
/* UI card 17b: fake VI retrace hook slot. vi_fields() = that many fields. */
typedef uint32_t u32;
typedef void (*VIRetraceCallback)(u32);
static VIRetraceCallback vi_hook, vi_previous;
static VIRetraceCallback VIDEO_SetPreRetraceCallback(VIRetraceCallback hook) {
    VIRetraceCallback old = vi_hook; vi_hook = hook; return old;
}
static void vi_fields(VIRetraceCallback hook, unsigned n) { for(unsigned i = 0; i < n; i++) hook(i); }
static uint32_t xfb_was[640*480/2];
static struct storage_migrate_screen_stripe s_storage_stripe;
static char order[64];
static unsigned order_n;
static void order_add(char what) { if(order_n + 1 >= sizeof(order)) order_n = 0; order[order_n++] = what; order[order_n] = 0; }
static void barrier_seen(void) { order_add(s_storage_stripe.hold ? 'H' : 'h'); }
/* One call of the progress callback. When it painted the bars: a barrier
 * with the hook held off stands directly before the first pixel store and
 * directly after the last one, and one more stands after the release, so no
 * pixel store can be moved out of the held stretch. */
static void storage_migration_display(const struct storage_migration_progress* p, void* user);
static void report(const struct storage_migration_progress* p, void* user) {
    order_n = 0; order[0] = 0;
    storage_migration_display(p, user);
    char* drawn = strchr(order, 'D');
    if(!drawn) return;
    assert(!strchr(drawn + 1, 'D'));
    assert(drawn > order && drawn[-1] == 'H' && "no barrier between taking the bar (hold) and the first pixel store");
    assert(drawn[1] == 'H' && "no barrier between the last pixel store and the release of the bar");
    assert(order[order_n - 1] == 'h' && !s_storage_stripe.hold && "no barrier after the release of the bar");
}
bool storage_migrate_screen_draw(const struct storage_migrate_screen_fb* fb, const uint8_t* font,
    const struct storage_migration_progress* p, const char* build, unsigned n, int scope) {
    assert(fb == &s_storage_screen && font == console_font_8x16 && paints < 16);
    /* 17b: while the main thread paints the bars the hook is held off:
     * fields that come in the middle of the repaint write nothing. */
    assert(!(scope & STORAGE_SCREEN_SAME_THIS) || ((scope & STORAGE_SCREEN_BARS) && scope != (STORAGE_SCREEN_FULL | STORAGE_SCREEN_SAME_THIS)
        && storage_migrate_screen_stripe_same(&s_storage_stripe, p)));
    if(scope & STORAGE_SCREEN_BARS) {
        assert(s_storage_stripe.hold && "the bars are painted without holding the retrace hook off");
        order_add('D');
        if(vi_hook && vi_hook != vi_previous) {
            unsigned moves = s_storage_stripe.moves;
            memcpy(xfb_was, xfb, sizeof(xfb));
            vi_fields(vi_hook, 200);
            assert(!memcmp(xfb_was, xfb, sizeof(xfb)) && s_storage_stripe.moves == moves);
        }
    }
    if(!draw_ok) return false;
    snprintf(frame,sizeof(frame),"%s %llu/%llu %s",p->item,(unsigned long long)p->copied_bytes,
        (unsigned long long)p->total_bytes,build);
    if(scope == STORAGE_SCREEN_FULL) panel_on_screen = true;
    steps[paints]=p->step; frames[paints]=n; scopes[paints++]=scope; return true;
}
static ptime_t time_get(void) { return now; }
static bool time_reached(ptime_t a,ptime_t b) { return a>=b; }
static ptime_t time_add_ms(ptime_t a,unsigned ms) { return a+ms; }
static unsigned vsyncs;
static void VIDEO_WaitVSync(void) { now += 17; assert(++vsyncs < 100000); }
#define CW_BUILD_ID "uifix-native"
#define printf out_print
""" + panel + r"""
/* The real setup clears the whole XFB and runs console_init on it (G1 and
 * test_startup_path_repair execute that); here: same effect on the fakes. */
static bool storage_console_setup(void) {
    assert(vi_hook == vi_previous && "the retrace hook is still installed when the console takes the XFB");
    setups++; panel_on_screen = false; console_text[0] = 0;
    devoptab_list[STD_OUT] = devoptab_list[STD_ERR] = &console_tab;
    return true;
}
""" + display + r"""
static void pacing(void) {
    struct storage_progress_display display={0};
    struct storage_migration_progress p={.item="Test World",.phase="Copying",.step=STORAGE_STEP_COPYING,
        .item_index=1,.item_total=2,.total_bytes=1000};
    storage_migration_display(&p,&display); assert(paints==1 && scopes[0]==STORAGE_SCREEN_FULL && frames[0]==0);
    now=499; p.copied_bytes=499; storage_migration_display(&p,&display); assert(paints==1);
    now=500; p.copied_bytes=500; storage_migration_display(&p,&display);
    assert(paints==2 && strstr(frame,"Test World 500/1000") && strstr(frame,"Build uifix-native"));
    assert(scopes[1]==STORAGE_SCREEN_BARS && frames[1]==1);
    now=999; storage_migration_display(&p,&display); assert(paints==2);
    /* 17c r2: same bytes = same fill: the tick comes, the This item bar is not painted again. */
    now=1000; storage_migration_display(&p,&display); assert(paints==3 && scopes[2]==(STORAGE_SCREEN_BARS|STORAGE_SCREEN_SAME_THIS));
    /* r2 D1: the copier flips Copying/Checking per file. Nothing is painted
     * for a new step until the shown one has been up for 500 ms. */
    for(now=1001; now<1500; now++) {
        p.step = now % 2 ? STORAGE_STEP_CHECKING : STORAGE_STEP_COPYING;
        storage_migration_display(&p,&display);
    }
    assert(paints==3);
    now=1500; p.step=STORAGE_STEP_CHECKING; storage_migration_display(&p,&display);
    assert(paints==4 && scopes[3]==STORAGE_SCREEN_STEP && steps[3]==STORAGE_STEP_CHECKING && frames[3]==3);
    now=1501; p.step=STORAGE_STEP_COPYING; storage_migration_display(&p,&display); assert(paints==4);
    /* A new item between two ticks: its name at once, drawn with the step
     * word that is on screen; the bars wait for the tick. */
    now=1600; p.item_index=2; p.item="Next World"; storage_migration_display(&p,&display);
    assert(paints==5 && scopes[4]==STORAGE_SCREEN_NAME && steps[4]==STORAGE_STEP_CHECKING);
    assert(strstr(frame,"Next World"));
    now=1999; storage_migration_display(&p,&display); assert(paints==5);
    now=2000; storage_migration_display(&p,&display);
    assert(paints==6 && scopes[5]==STORAGE_SCREEN_STEP && steps[5]==STORAGE_STEP_COPYING && frames[5]==4);
    now=2499; storage_migration_display(&p,&display); assert(paints==6);
    now=2500; storage_migration_display(&p,&display); assert(paints==7 && scopes[6]==(STORAGE_SCREEN_BARS|STORAGE_SCREEN_SAME_THIS));
    storage_panel_release();
    puts("PASS B3 upgrade screen: full paint once, bars at 500ms, step word and bar mode held 500ms against per-file flips, new item name at once, build stamp, no wait");
}
/* R-UI17a P2-1: nothing prints over the panel, and nothing printed is lost. */
static void console_detached(void) {
    static const char warning[] = "[migration] not finished, the card refused a write (errno=28); the game starts, retried next start\n";
    struct storage_progress_display display={0};
    struct storage_migration_progress p={.item="World",.item_index=1,.item_total=1};
    now=0; paints=0; setups=0; console_writes=0; console_text[0]=0; panel_on_screen=false;
    out_print("Checking verified legacy data; originals are kept.\n");
    assert(console_writes==1);
    /* The panel takes the XFB: stdout and stderr leave the console. */
    storage_migration_display(&p,&display);
    assert(paints==1 && panel_on_screen);
    assert(devoptab_list[STD_OUT]!=&console_tab && devoptab_list[STD_ERR]!=&console_tab);
    /* storage_migrate.c: the card refuses a bookkeeping write after the copy
     * started (console_write asserts if this reaches the console now). */
    err_print(warning); out_print("stdout %d\n", 7);
    assert(console_writes==1 && panel_on_screen);
    now=500; storage_migration_display(&p,&display); assert(paints==2 && panel_on_screen);
    /* The copier is back: the XFB is cleared, the console reattached on it,
     * and the kept text printed whole, in order. */
    storage_panel_release();
    assert(setups==1 && !panel_on_screen);
    assert(devoptab_list[STD_OUT]==&console_tab && devoptab_list[STD_ERR]==&console_tab);
    assert(strstr(console_text, warning) && strstr(console_text, "stdout 7\n"));
    assert(strstr(console_text, warning) < strstr(console_text, "stdout 7\n"));
    assert(!strstr(console_text, "not kept"));
    storage_panel_release(); assert(setups==1); /* once */
    /* Retry: the next pass paints whole again and takes the console again.
     * r3: a panel painted over replayed warnings first leaves them up 3 s.
     * Nothing printed this time: the panel is still cleared off the XFB and
     * the console comes back empty (one hand-back point), with no wait. */
    display=(struct storage_progress_display){0}; paints=0; console_writes=0;
    ptime_t before=now;
    storage_migration_display(&p,&display);
    assert(now-before>=3000 && now-before<3100);
    assert(paints==1 && panel_on_screen && devoptab_list[STD_ERR]!=&console_tab);
    before=now; storage_panel_release();
    assert(setups==2 && !panel_on_screen && now==before && devoptab_list[STD_OUT]==&console_tab
        && devoptab_list[STD_ERR]==&console_tab);
    assert(!strstr(console_text, "[migration]"));
    display=(struct storage_progress_display){0}; paints=0;
    storage_migration_display(&p,&display); assert(now==before); /* nothing to hold */
    /* More text than the buffer holds: the first part whole, and a line
     * that says how much more was printed. */
    for(int i=0;i<40;i++) err_print(warning);
    storage_panel_release();
    char said[96];
    size_t each=sizeof(warning)-1;
    snprintf(said,sizeof(said),"\n[migration] %u more byte(s) in %u line(s) were printed and not kept\n",
        (unsigned)(40*each-1023),(unsigned)(40-1023/each));
    assert(setups==3 && strstr(console_text, warning) && strstr(console_text, said));
    /* A framebuffer the screen cannot draw on: the console text stays, so
     * the console keeps stdout and stderr. */
    display=(struct storage_progress_display){0}; paints=0; draw_ok=false; console_writes=0;
    storage_migration_display(&p,&display);
    assert(!paints && devoptab_list[STD_OUT]==&console_tab && devoptab_list[STD_ERR]==&console_tab);
    err_print(warning); assert(console_writes==1);
    storage_panel_release(); assert(setups==3);
    puts("PASS B3 console: detached from the first full paint, a migration warning never draws over the panel, it is printed whole after the copier returns (XFB cleared + console reattached), the panel is cleared also when nothing was printed, overflow is said in bytes and lines, undrawable screen keeps the console");
}
/* UI card 17b: the VI retrace hook. Installed after the first full paint,
 * moves the stripe when the copier is silent, taken out (the previous hook
 * back) before the panel hands the XFB back; never writes after that. */
static void other_hook(u32 n) { (void)n; }
static void retrace_stripe(void) {
    struct storage_progress_display display={0};
    struct storage_migration_progress p={.item="UPG Stress OW",.item_index=14,.item_total=22};
    struct storage_migrate_screen_rect bar;
    assert(storage_migrate_screen_at(&s_storage_screen, STORAGE_SCREEN_AT_THIS_BAR, &bar));
    now=0; paints=0; setups=0; draw_ok=true; console_text[0]=0;
    vi_hook=vi_previous=other_hook;
    memset(xfb,0,sizeof(xfb));
    report(&p,&display);
    assert(paints==1 && scopes[0]==STORAGE_SCREEN_FULL && panel_on_screen);
    VIRetraceCallback ours=vi_hook;
    assert(ours && ours!=other_hook && "no hook after the first full paint");
    for(size_t i=0;i<sizeof(xfb)/sizeof(*xfb);i++) assert(!xfb[i]);
    /* 15.5 s without a report (930 fields at 60 Hz): first move at field 36,
     * then every 24 = 38 moves, every written pixel inside the "This item" bar. */
    vi_fields(ours,35); assert(!s_storage_stripe.moves);
    vi_fields(ours,1); assert(s_storage_stripe.moves==1);
    vi_fields(ours,930-36);
    assert(s_storage_stripe.moves==38);
    unsigned written=0;
    for(int y=0;y<480;y++) for(int x=0;x<640;x+=2) {
        if(!xfb[y*320+x/2]) continue;
        written++;
        assert(x>=bar.x+16 && x<bar.x+bar.w-16 && y>=bar.y && y<bar.y+bar.h);
    }
    assert(written);
    /* The next report repaints the bars (hook held, see the fake draw) and
     * the stripe goes on from where the hook left it. */
    now+=15500; report(&p,&display);
    assert(paints==2 && scopes[1]==STORAGE_SCREEN_BARS && frames[1]==1+38);
    assert(!s_storage_stripe.hold);
    vi_fields(ours,35); assert(s_storage_stripe.moves==38);
    /* The copier returns: the previous hook is back BEFORE the console gets
     * the XFB (the fake storage_console_setup asserts it), and a late call
     * of our hook writes nothing. r2: the hook is switched off (bar = NULL)
     * in front of a barrier, before anyone else writes to the XFB. */
    order_n=0; order[0]=0;
    storage_panel_release();
    assert(setups==1 && vi_hook==other_hook);
    assert(order_n && order[order_n-1]=='H' && !s_storage_stripe.bar && "no barrier after the hook was switched off");
    memcpy(xfb_was,xfb,sizeof(xfb));
    vi_fields(ours,5000);
    assert(!memcmp(xfb_was,xfb,sizeof(xfb)) && s_storage_stripe.moves==38);
    /* A retried pass installs it again and takes it out again. */
    display=(struct storage_progress_display){0}; paints=0;
    report(&p,&display);
    assert(vi_hook==ours && !s_storage_stripe.moves);
    vi_fields(ours,36); assert(s_storage_stripe.moves==1);
    storage_panel_release();
    assert(setups==2 && vi_hook==other_hook);
    /* A framebuffer the screen cannot draw on: no panel, no hook. */
    display=(struct storage_progress_display){0}; paints=0; draw_ok=false;
    report(&p,&display);
    assert(vi_hook==other_hook);
    storage_panel_release(); assert(setups==2 && vi_hook==other_hook);
    draw_ok=true; vi_hook=vi_previous=NULL;
    puts("PASS B3 retrace stripe (17b): hook installed after the first full paint, first move 36 fields after the last repaint, 38 moves in 15.5 s of silence all inside the This item bar, held off during the main repaint with a barrier at both ends of the held stretch and after the release and the switch-off (r2), stripe continues from the hook's place, previous hook restored before the console gets the XFB, nothing written after release, reinstalled per pass, never on an undrawable screen");
}
/* UI card 17b r2 (Sol R-UI17Ba): how long the picture can stand still, in
 * milliseconds of console time, at 60 and at 50 fields per second, with the
 * real progress callback and the real hook. One loop step = 1 ms; the fields
 * that fall into it come first, then the report (if any) of that ms.
 * "Change" = a bars paint of the main thread or a move of the hook. */
struct cadence { unsigned hz, fields, changed_at, longest, hook_moves; ptime_t t0; VIRetraceCallback hook;
    struct storage_progress_display display; struct storage_migration_progress p; };
static void cadence_changed(struct cadence* c) {
    if((unsigned)now - c->changed_at > c->longest) c->longest = (unsigned)now - c->changed_at;
    c->changed_at = (unsigned)now;
}
/* Advance to `until` ms; a report in every ms where every && ms % every == 0. */
static void cadence_run(struct cadence* c, unsigned until, unsigned every) {
    while(now < until) {
        now++;
        unsigned due = (unsigned)((now - c->t0) * c->hz / 1000);
        for(; c->fields < due; c->fields++) {
            unsigned moves = s_storage_stripe.moves;
            c->hook(c->fields);
            if(s_storage_stripe.moves != moves) { c->hook_moves++; cadence_changed(c); }
        }
        if(every && now % every == 0) {
            paints = 0; report(&c->p, &c->display);
            if(paints) cadence_changed(c);
        }
    }
}
static bool cadence_report(struct cadence* c) {
    paints = 0; report(&c->p, &c->display);
    if(paints) cadence_changed(c);
    return paints != 0;
}
static void cadence(unsigned hz) {
    struct cadence c = {.hz = hz, .p = {.item="UPG Stress OW",.item_index=14,.item_total=22}};
    paints=0; setups=0; draw_ok=true; console_text[0]=0;
    vi_hook=vi_previous=other_hook;
    assert(cadence_report(&c) && scopes[0]==STORAGE_SCREEN_FULL);
    c.t0 = now; c.changed_at = (unsigned)now; c.longest = 0; /* the field clock starts at the first paint */
    c.hook = vi_hook; assert(c.hook != other_hook);
    unsigned limit = STORAGE_STRIPE_QUIET * 1000 / hz + 1; /* 601 ms at 60 Hz, 721 ms at 50 Hz */
    assert(limit <= 1000);
    /* 1. A healthy copy, one report per 16 ms for 20 s: the main thread
     * repaints on its 500 ms tick and the hook never moves in front of it. */
    cadence_run(&c, 20000, 16);
    assert(!c.hook_moves && c.longest <= 500 + 16);
    /* 2. Worst case for the old rule: after a repaint the reports go on
     * until 1 ms before the next 500 ms tick (they paint nothing), then the
     * copier stalls for 15.5 s. For every such last-report moment r: the
     * picture never stands still for more than `limit`, whatever r is. The
     * 2,003 ms between two rounds also walk the repaint through every phase
     * of the field clock. */
    unsigned worst = 0;
    for(unsigned r = 1; r <= 499; r++) {
        cadence_run(&c, (unsigned)now + 2003, 0);       /* a stall (also: the tick is long past) */
        assert(cadence_report(&c));                     /* the report that ends it repaints */
        unsigned repainted = (unsigned)now, moves = c.hook_moves;
        c.longest = 0;
        cadence_run(&c, repainted + r, 0);
        assert(!cadence_report(&c) && "a report before the 500 ms tick painted");
        assert(c.hook_moves == moves);
        cadence_run(&c, repainted + (r == 499 ? 15500 : 1500), 0);
        assert(c.hook_moves > moves);
        if(c.longest > limit) fprintf(stdout, "  %u Hz: last report %u ms after the repaint -> picture unchanged for %u ms\n", hz, r, c.longest);
        assert(c.longest <= limit && "a report just before the 500 ms tick lengthened the freeze");
        if(c.longest > worst) worst = c.longest;
    }
    /* 3. A 15.5 s stall straight out of 20 healthy seconds (the last repaint
     * and the last report then come from the 16 ms report rhythm). */
    cadence_run(&c, (unsigned)now + 600, 0); assert(cadence_report(&c));
    c.longest = 0;
    unsigned start = (unsigned)now;
    cadence_run(&c, start + 20000, 16);
    cadence_run(&c, (unsigned)now + 15500, 0);
    assert(c.longest <= limit);
    if(c.longest > worst) worst = c.longest;
    fprintf(stdout, "  %u Hz: picture never unchanged for more than %u ms (limit %u ms)\n", hz, worst, limit);
    /* 4. Card 17c (real Wii UI17BW, item 5 of 22: whole frame unchanged for
     * 1.68 s while reports came). A Copying item whose bytes do not grow by a
     * pixel pair, with the first report after each 500 ms tick 560 ms after
     * the last paint: every bars repaint paints the fill that is already on
     * screen. Such a paint is NOT a change of the picture; only the hook's
     * mark is. 10 s of it: the mark comes after 36 fields and keeps going. */
    c.p.step = STORAGE_STEP_COPYING; c.p.total_bytes = 100000; c.p.copied_bytes = 43000;
    cadence_run(&c, (unsigned)now + 600, 0); assert(cadence_report(&c)); /* the Copying fill is up */
    unsigned same_from = (unsigned)now, same_moves = c.hook_moves, same_longest = 0, same_changed = (unsigned)now;
    for(unsigned k = 1; k <= 18; k++) {
        while(now < same_from + k * 560) {
            unsigned moves = c.hook_moves;
            cadence_run(&c, (unsigned)now + 1, 0);
            if(c.hook_moves != moves) {
                if((unsigned)now - same_changed > same_longest) same_longest = (unsigned)now - same_changed;
                same_changed = (unsigned)now;
            }
        }
        /* r2 (Astra R-UI17Ca): the tick comes, but the This item bar is not
         * painted again (SAME_THIS), so the mark is never cleared in the XFB. */
        assert(cadence_report(&c) && scopes[0] == (STORAGE_SCREEN_BARS | STORAGE_SCREEN_SAME_THIS)
            && "a same-fill tick repainted the This item bar (the mark would be cleared in the displayed XFB)");
        if(k == 3 && c.hook_moves == same_moves)
            fprintf(stdout, "  %u Hz: 3 Copying repaints of the same fill, 560 ms apart: picture unchanged for %u ms\n",
                hz, (unsigned)now - same_from);
    }
    if((unsigned)now - same_changed > same_longest) same_longest = (unsigned)now - same_changed;
    assert(same_longest <= limit && "reports that repaint the same fill keep the hook's mark away (UI17BW item 5: 1.68 s)");
    assert(c.hook_moves - same_moves >= 20 && s_storage_stripe.marked);
    fprintf(stdout, "  %u Hz: same fill repainted every 560 ms for 10 s: picture never unchanged for more than %u ms\n", hz, same_longest);
    /* The fill grows again: the mark is gone and the 36 fields start anew. */
    c.p.copied_bytes = 60000;
    cadence_run(&c, (unsigned)now + 560, 0); assert(cadence_report(&c) && scopes[0] == STORAGE_SCREEN_BARS);
    assert(!s_storage_stripe.marked && s_storage_stripe.wait == STORAGE_STRIPE_QUIET);
    storage_panel_release();
    assert(vi_hook==other_hook);
    vi_hook=vi_previous=NULL;
}
static void retrace_cadence(void) {
    cadence(60);
    cadence(50);
    puts("PASS B3 retrace cadence (17b r2): 60 Hz and 50 Hz, real callback + real hook, 1 ms steps: healthy copy (a report per 16 ms) = no hook move at all; last report 1..499 ms after a repaint and then a stall = picture never unchanged for more than 36 fields (0.6 s / 0.72 s), then a move every 24 fields; 17c: a Copying fill repainted unchanged every 560 ms does not hold the mark off");
}
int main(void) {
    pacing();
    console_detached();
    retrace_stripe();
    retrace_cadence();
}
"""
        src, exe = Path(temp)/"B3.c", Path(temp)/"B3.exe"
        src.write_text(program, encoding="utf-8")
        subprocess.run([sys.argv[1], "-std=c99", "-UNDEBUG", "-I"+str(root/"source"), str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

    # UI card 17 r3 (Sol R-UI17b): the real call order of main.c. The panel
    # helpers, storage_console_setup, the progress callback, the retry/notice
    # screen, the migration loop and the blanking after it are compiled
    # verbatim; only libogc, the pixel writer and the copier are fakes.
    if len(sys.argv) <= 3 or sys.argv[3] == "B4":
        display = main[main.index("struct storage_progress_display {"):main.index("static bool storage_mount_retry_screen")]
        panel = main[main.index("/* UI card 17 r2: while the upgrade panel owns the XFB"):main.index("static bool storage_console_setup(void) {")]
        setup = function("storage_console_setup").replace("*(vu16*)0xCC002002 = 0;", "vi_reset = 0;")
        retry = function("storage_mount_retry_screen")
        boot = main[main.index("    /* Canonical CWD is established;"):main.index("\t/* Selection and all diagnostic filenames are now frozen. */")]
        program = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/types.h>
#define storage_migrate_screen_draw storage_real_screen_draw
#include "platform/storage_migrate_screen.c"
#undef storage_migrate_screen_draw
typedef uint64_t ptime_t;
static ptime_t now;
static ptime_t time_get(void) { return now; }
static bool time_reached(ptime_t a,ptime_t b) { return a>=b; }
static ptime_t time_add_ms(ptime_t a,unsigned ms) { return a+ms; }
/* What is on the XFB. Anything that would take replayed warnings off the
 * screen (a clear, a console clear code, the panel, VI black) comes through
 * erased(): it fails when they were up for less than 3 s. */
static const char warning[] = "[migration] not finished, the card refused a write (errno=28); the game starts, retried next start\n";
static bool panel_on_screen, warning_shown, blanked;
static void gone(void);
static ptime_t warning_at;
static unsigned held, setups, vsyncs, console_writes;
static char console_text[8192];
static void erased(void) {
    if(warning_shown) { assert(now - warning_at >= 3000 && "replayed warnings were erased before 3 s"); held++; }
    warning_shown = false;
}
struct _reent;
typedef struct { const char* name; ssize_t (*write_r)(struct _reent*, void*, const char*, size_t); } devoptab_t;
enum { STD_IN, STD_OUT, STD_ERR };
static ssize_t console_write(struct _reent* r, void* fd, const char* bytes, size_t n) {
    (void)r; (void)fd;
    char text[4096];
    assert(n < sizeof(text)); memcpy(text, bytes, n); text[n] = 0;
    assert(!panel_on_screen && "the console drew over the upgrade panel");
    assert(!blanked);
    gone();
    console_writes++;
    if(strstr(text, "\x1b[2J")) { erased(); console_text[0] = 0; }
    size_t used = strlen(console_text);
    assert(used + n < sizeof(console_text));
    memcpy(console_text + used, text, n + 1);
    if(strstr(text, "[migration] not finished")) { warning_shown = true; warning_at = now; }
    return (ssize_t)n;
}
static const devoptab_t console_tab = {"stdout", console_write};
static const devoptab_t* devoptab_list[3];
static void gone(void);
static int out_print(const char* fmt, ...) {
    char text[4096]; va_list args; va_start(args,fmt); int n = vsnprintf(text,sizeof(text),fmt,args); va_end(args);
    assert(n >= 0 && (size_t)n < sizeof(text));
    return (int)devoptab_list[STD_OUT]->write_r(NULL, NULL, text, (size_t)n);
}
static void err_print(const char* text) { devoptab_list[STD_ERR]->write_r(NULL, NULL, text, strlen(text)); }
/* Fake VI and console_init. */
typedef struct { int fbWidth, xfbHeight, viTVMode; } GXRModeObj;
static GXRModeObj tv = {640,480,1};
static uint32_t xfb[640*480/2];
static int vi_reset;
#define VIDEO_PadFramebufferWidth(w) (((w) + 15) & ~15)
#define MEM_K0_TO_K1(p) (p)
#define VI_DISPLAY_PIX_SZ 2
#define VI_NON_INTERLACE 1
static void VIDEO_Init(void) {}
static GXRModeObj* VIDEO_GetPreferredMode(void* p) { (void)p; return &tv; }
static void* SYS_AllocateFramebuffer(GXRModeObj* p) { (void)p; return xfb; }
/* UI card 17b: fake VI retrace hook slot. gone(): the hook is out, and a
 * late call of it writes nothing. */
typedef uint32_t u32;
typedef void (*VIRetraceCallback)(u32);
static VIRetraceCallback vi_hook, vi_ours;
static unsigned installs;
static VIRetraceCallback VIDEO_SetPreRetraceCallback(VIRetraceCallback hook) {
    VIRetraceCallback old = vi_hook; vi_hook = hook;
    if(hook) { vi_ours = hook; installs++; }
    return old;
}
static uint32_t xfb_was[640*480/2];
static void gone(void) {
    assert(!vi_hook && "the retrace hook is still installed");
    if(!vi_ours) return;
    memcpy(xfb_was, xfb, sizeof(xfb));
    for(unsigned i = 0; i < 300; i++) vi_ours(i);
    assert(!memcmp(xfb_was, xfb, sizeof(xfb)) && "the retrace hook wrote after it was taken out");
}
static void console_init(void* fb,int x,int y,int w,int h,int stride) {
    (void)x; (void)y; (void)w; (void)h; (void)stride;
    gone();
    assert(fb == xfb && xfb[0] == UINT32_C(0x10801080)); /* the whole XFB was cleared first */
    erased(); setups++; panel_on_screen = false; console_text[0] = 0;
    devoptab_list[STD_OUT] = devoptab_list[STD_ERR] = &console_tab;
}
static void consoleSelect(void* p) { (void)p; }
static void VIDEO_Configure(GXRModeObj* p) { (void)p; }
static void VIDEO_SetNextFramebuffer(void* fb) { (void)fb; }
static void VIDEO_SetBlack(bool value) { gone(); if(value) erased(); blanked = value; }
static void VIDEO_Flush(void) {}
static void VIDEO_WaitVSync(void) { now += 17; assert(++vsyncs < 100000); }
/* Pads: the player presses A at once. */
enum { WPAD_BUTTON_A=1, WPAD_BUTTON_B=2, WPAD_BUTTON_HOME=4, WPAD_CLASSIC_BUTTON_A=8, WPAD_CLASSIC_BUTTON_B=16,
    WPAD_CLASSIC_BUTTON_HOME=32, PAD_BUTTON_A=1, PAD_BUTTON_B=2, PAD_BUTTON_START=4 };
static unsigned prompts;
static void WPAD_Init(void) {}
static void PAD_Init(void) {}
static void WPAD_ScanPads(void) {}
static void PAD_ScanPads(void) {}
static void WPAD_Shutdown(void) {}
static char prompt_text[8192];
static uint32_t WPAD_ButtonsDown(int pad) { (void)pad; gone(); prompts++; strcpy(prompt_text, console_text); return WPAD_BUTTON_A; }
static uint32_t PAD_ButtonsDown(int pad) { (void)pad; return 0; }
static void storage_failure_diagnosis(char* out, size_t size) { snprintf(out, size, "diagnosis"); }
static const char* storage_device_name(void) { return "SD"; }
static const char* storage_root(void) { return "sd:"; }
static const char* storage_home(void) { return "sd:/apps/cavex-recrafted"; }
static const char* storage_other_root(void) { return "usb:"; }
static struct { bool enabled; } hw_run;
static bool storage_pretend_usb_armed(const void* run) { (void)run; return false; }
enum { BOOT_PAINT_GREEN };
static void boot_phase_paint(int colour, int n) { (void)colour; (void)n; }
static void* s_storage_screen_fb;
static struct storage_migrate_screen_fb s_storage_screen;
static uint8_t console_font_8x16[4096];
static const char* s_storage_detail;
static bool s_storage_note;
static char s_storage_left_note[2][80];
static unsigned paints;
bool storage_migrate_screen_draw(const struct storage_migrate_screen_fb* fb, const uint8_t* font,
    const struct storage_migration_progress* p, const char* build, unsigned n, int scope) {
    (void)p; (void)build; (void)n;
    assert(fb == &s_storage_screen && fb->pixels == xfb && font == console_font_8x16);
    if(scope == STORAGE_SCREEN_FULL) { erased(); panel_on_screen = true; xfb[0] = 0; }
    paints++; return true;
}
#define CW_BUILD_ID "uifix-native"
#define printf out_print
""" + panel + setup + "\n" + display + retry + r"""
/* The copier: what one pass does, per scenario. */
static unsigned attempts, left, warnings[2];
static bool paint[2], done[2], pending;
bool storage_migration_left_text(const struct storage_migration* r,
    char* line1, size_t size1, char* line2, size_t size2) {
    *line1 = *line2 = 0;
    if(!r->left_pending) return false;
    snprintf(line1, size1, "%u left", r->worlds_left);
    snprintf(line2, size2, "%s", r->left_folder); return true;
}
bool storage_migration_notice_shown(const char* home) { (void)home; pending = false; return true; }
bool storage_migrate_devices(const char* a, const char* b, const char* other, const char* c,
    struct storage_migration* r, FILE* f, storage_migration_progress_fn callback, void* user) {
    (void)a; (void)b; (void)other; (void)c; (void)f;
    unsigned pass = attempts++;
    assert(pass < 2);
    struct storage_migration_progress p = {.item="World",.item_index=1,.item_total=1};
    assert(!vi_hook);
    if(paint[pass]) {
        callback(&p, user); assert(panel_on_screen);
        /* 17b: the hook is in from the first full paint; 15.5 s without a
         * report move the stripe 38 times (r2: field 36, then every 24). */
        assert(vi_hook && vi_hook == vi_ours && installs == pass + 1);
        for(unsigned i = 0; i < 930; i++) vi_hook(i);
        assert(s_storage_stripe.moves == 38);
    }
    /* storage_migrate.c prints its warnings after the copy started. */
    for(unsigned i = 0; i < warnings[pass]; i++) err_print(warning);
    if(paint[pass]) {
        now += 500; callback(&p, user); assert(panel_on_screen && vi_hook == vi_ours);
        /* Still moving while the copier finishes without a report (r2: 36
         * fields after that repaint, and 24 after its own move). */
        for(unsigned i = 0; i < 60; i++) vi_hook(i);
        assert(s_storage_stripe.moves == 40);
    }
    *r = (struct storage_migration){.notice_pending = done[pass] && pending, .error = done[pass] ? 0 : 5,
        .worlds_left = left, .left_folders = left ? 1 : 0, .left_pending = left != 0, .left_folder = "sd:/saves"};
    return done[pass];
}
static int boot(void) {
""" + boot + r"""
    return 0;
}
static void start(bool rig, bool notice, unsigned worlds_left, bool paint0, unsigned warn0, bool done0) {
    hw_run.enabled = rig; pending = notice; left = worlds_left;
    paint[0] = paint0; warnings[0] = warn0; done[0] = done0;
    paint[1] = true; warnings[1] = 0; done[1] = true;
    now = 0; attempts = prompts = held = setups = vsyncs = paints = console_writes = installs = 0;
    blanked = warning_shown = false; prompt_text[0] = 0; vi_ours = NULL;
    assert(boot() == 0);
    assert(blanked && !panel_on_screen && !warning_shown);
    gone();
    assert(installs == (paint0 ? done0 ? 1u : 2u : 0u));
    assert(devoptab_list[STD_OUT] == &console_tab && devoptab_list[STD_ERR] == &console_tab);
}
static const char* at(const char* text) { const char* found = strstr(console_text, text); assert(found); return found; }
int main(void) {
    /* (a) + (c) Rig, nothing printed under the panel: the panel is cleared
     * off the XFB before the rig lines print (console_write asserts), and
     * nothing waits. */
    start(true, true, 2, true, 0, true);
    assert(attempts == 1 && setups == 2 && !held && !prompts && now < 700);
    assert(at("[migration] 2 world(s) not moved: sd:/saves\n") < at("[migration] rig acknowledged startup notice"));
    assert(!strstr(console_text, "Checking verified legacy data"));
    /* (b) + (c) Rig, a warning under the panel: replayed first on the clean
     * console, the rig lines after it, and VI black waits 3 s (erased()). */
    start(true, true, 2, true, 1, true);
    assert(setups == 2 && held == 1 && now >= 3500 && now < 3700);
    assert(console_text[0] == '\x1b' && at(warning) == strstr(console_text, "[migration]"));
    assert(at(warning) < at("world(s) not moved") && at("world(s) not moved") < at("rig acknowledged"));
    /* Same without a notice: straight to VI black, after the 3 s. */
    start(true, false, 0, true, 1, true);
    assert(setups == 2 && held == 1 && now >= 3500 && now < 3700 && at(warning));
    /* (b) Player, a warning, then the one-time note: the note's clear waits
     * the 3 s; the prompt is on a clean console; VI black then waits no more. */
    start(false, true, 0, true, 1, true);
    assert(setups == 3 && held == 1 && prompts == 1 && now >= 3500 && now < 3800);
    assert(strstr(prompt_text, "A: Continue") && !strstr(prompt_text, "[migration]"));
    /* Player, nothing printed: no wait anywhere. */
    start(false, true, 0, true, 0, true);
    assert(setups == 3 && !held && prompts == 1 && now < 800 && strstr(prompt_text, "A: Continue"));
    start(false, false, 0, true, 0, true);
    assert(setups == 2 && !held && !prompts && now < 700);
    /* Nothing to copy (no panel): the console is left as it was. */
    start(true, true, 2, false, 0, true);
    assert(setups == 1 && !held && !paints && at("Checking verified legacy data") < at("world(s) not moved"));
    /* A pass that fails with a warning, the player retries: the retry
     * screen's clear waits; the second pass paints the panel and hands the
     * XFB back once more, with nothing to wait for. */
    start(false, false, 0, true, 2, false);
    assert(attempts == 2 && setups == 4 && held == 1 && prompts == 1 && paints == 4);
    assert(strstr(prompt_text, "A: Retry") && !strstr(prompt_text, "[migration]"));
    assert(now >= 4000 && now < 4400 && !strstr(console_text, "[migration]"));
    /* More than the buffer holds: said in bytes and lines, still held. */
    start(true, false, 0, true, 40, true);
    char said[96];
    size_t each = sizeof(warning) - 1;
    snprintf(said, sizeof(said), "\n[migration] %u more byte(s) in %u line(s) were printed and not kept\n",
        (unsigned)(40*each-1023), (unsigned)(40-1023/each));
    assert(held == 1 && at(warning) < at(said));
    puts("PASS B4 hand-back: the panel leaves the XFB once when the copier returns (clear + console), kept warnings print first, rig lines / note / retry print after on the clean console, a clear or VI black over replayed warnings waits 3 s, no warnings = no wait; 17b: the retrace hook is in only while the panel is up and is out (and silent) before every console write, console setup, prompt and VI black");
}
"""
        src, exe = Path(temp)/"B4.c", Path(temp)/"B4.exe"
        src.write_text(program, encoding="utf-8")
        subprocess.run([sys.argv[1], "-std=c99", "-UNDEBUG", "-I"+str(root/"source"), str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
