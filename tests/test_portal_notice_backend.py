"""Compile the production receipt bodies with a fake VI/swap transport.

This proves exact-XFB identity and ordering without claiming real Wii scanout.
The native capture separately exercises the actual PC backend and drawing.
"""
import pathlib
import re
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]


def body(source, signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


wii = (ROOT / 'source/platform/wii/gfx.c').read_text(encoding='utf-8')
pc = (ROOT / 'source/platform/pc/gfx.c').read_text(encoding='utf-8')
main = (ROOT / 'source/main.c').read_text(encoding='utf-8')
finish = body(wii, 'void gfx_finish(bool vsync)')
assert finish.index('GX_CopyDisp(frame, GX_TRUE)') < finish.index('gfx_notice_submit(frame)')
assert finish.index('gfx_notice_submit(frame)') < finish.index('GX_SetDrawDone()')
assert '\tVIDEO_SetPostRetraceCallback(service_observer_vi);' in wii
flip = body(wii, 'void gfx_flip_buffers(float* gpu_wait, float* vsync_wait)')
assert flip.index('gfx_wait_drawdone_bounded()') < flip.index('gfx_notice_submit(frame)') < flip.index('fb_ring_push(&fb_to_vi, frame)')
assert 'if(g_gp_reset_count != resets_before)' in flip
loop = main[main.index('resume_main_loop:'):]
loop_code = re.sub(r'/\*.*?\*/', ' ', loop, flags=re.S)
loop_code = re.sub(r'//[^\n]*', '', loop_code)
assert loop_code.index('portal_notice_frame(portal_views)') < loop_code.index('SERVICE_OBSERVER(')
# Split-screen single-traveller portal checkpoint MUST NOT short-circuit the
# main loop with a frozen portal_stay snapshot (skipping input/clin_update/
# physics/camera/audio for the non-travelling partner). Instead, the normal
# live loop runs via portal_notice_live_split_check / portal_notice_split_decide,
# suppresses the traveller, draws portal_notice_draw_rect on the traveller's
# layout rect, places any fullscreen fallback BEFORE the F3/screenshot block,
# and acknowledges the token via gfx_frame_notice(split_portal_tok) before
# gfx_finish(true).
assert 'portal_stay' not in main, (
    'frozen portal_stay bypass still present in source/main.c (freezes partner during portal checkpoints)'
)
assert loop_code.index('portal_notice_live_split_check(') < loop_code.index('if(!split_portal_tok && portal_notice_frame(portal_views))')
assert loop_code.index('clin_update();') < loop_code.index('portal_notice_split_decide(')
assert loop_code.index('portal_notice_draw_rect(spf.pane_token[viewport], view_y, view_height);') < loop_code.index('portal_notice_draw(split_portal_tok, portal_views);')
assert loop_code.index('portal_notice_draw(split_portal_tok, portal_views);') < loop_code.index('input_pressed(IB_SCREENSHOT)')
assert loop_code.index('portal_notice_draw(split_portal_tok, portal_views);') < loop_code.index('gfx_frame_notice(split_portal_tok);')
assert loop_code.index('gfx_frame_notice(split_portal_tok);') < loop_code.index('gfx_finish(true);')
resume = body(loop, 'if(portal_had_frame)')
assert loop.index('hw_frame_evidence_note(&s_release_frames,') < loop.index('if(portal_had_frame)')
assert loop.index('if(portal_had_frame)') < loop.index('menu_autopilot_frame_tick()')

common = r'''
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <stddef.h>
typedef uint32_t u32;
static uint32_t acknowledged;
static void portal_notice_displayed(uint32_t tag) { if(tag) acknowledged = tag; }
'''
wii_test = common + r'''
#define CW_TEST_PROFILES 1
static unsigned retraces, fresh_frames;
static uint32_t fresh_last;
static void portal_notice_retrace(uint32_t fresh) {
    retraces++;
    if(fresh) { fresh_frames++; fresh_last = fresh; }
}
static void* frameBuffer[3] = {(void*)1, (void*)2, (void*)3};
static uint32_t s_notice_tag, s_notice_xfb[3];
static void* live;
static void* VIDEO_GetCurrentFramebuffer(void) { return live; }
#define SERVICE_OBSERVER(x) ((void)0)
''' + '\n'.join(body(wii, signature) for signature in (
    'void gfx_frame_notice(uint32_t token)',
    'static void gfx_notice_submit(void* buffer)',
    'static void service_observer_vi(u32 count)',
)) + r'''
int main(void) {
    gfx_frame_notice(3); gfx_notice_submit(frameBuffer[1]);
    assert(!acknowledged && !s_notice_tag);
    live = frameBuffer[0]; service_observer_vi(0); assert(!acknowledged);
    live = frameBuffer[2]; service_observer_vi(0); assert(!acknowledged);
    assert(retraces == 2 && !fresh_frames);
    live = frameBuffer[1]; service_observer_vi(0); assert(acknowledged == 3);
    assert(fresh_frames == 1 && fresh_last == 3);
    gfx_frame_notice(4); gfx_notice_submit(frameBuffer[2]);
    service_observer_vi(0); assert(acknowledged == 3);
    /* TRAVEL-FIX: the same XFB scanned again is a retrace, not a new frame. */
    service_observer_vi(0); service_observer_vi(0);
    assert(retraces == 6 && fresh_frames == 1);
    live = frameBuffer[2]; service_observer_vi(0); assert(acknowledged == 4);
    assert(fresh_frames == 2 && fresh_last == 4);
    service_observer_vi(0); assert(fresh_frames == 2 && retraces == 8);
    /* Ordinary reuse clears the tag; an old notice cannot alias new pixels. */
    gfx_notice_submit(frameBuffer[1]); acknowledged = 0;
    live = frameBuffer[1]; service_observer_vi(0); assert(!acknowledged);
    /* The production GPU-abort path submits a zero tag before VI enqueue. */
    gfx_frame_notice(7); gfx_notice_submit(frameBuffer[0]);
    s_notice_tag = 0; gfx_notice_submit(frameBuffer[0]);
    live = frameBuffer[0]; service_observer_vi(0); assert(!acknowledged);
    return 0;
}
'''
pc_test = common + r'''
static uint32_t s_notice_tag;
static void* window;
static unsigned swaps;
static void glfwSwapBuffers(void* w) { (void)w; assert(!acknowledged); swaps++; }
static void gfx_write_buffers(bool a, bool b, bool c) { assert(swaps && acknowledged == 9); }
static void glClear(int flags) {}
static void glfwPollEvents(void) {}
#define GL_DEPTH_BUFFER_BIT 1
#define GL_COLOR_BUFFER_BIT 2
''' + body(pc, 'void gfx_frame_notice(uint32_t token)') + '\n' + body(pc, 'void gfx_finish(bool vsync)') + r'''
int main(void) {
    gfx_frame_notice(9); assert(!acknowledged);
    gfx_finish(true); assert(swaps == 1 && acknowledged == 9 && !s_notice_tag);
    return 0;
}
'''
# The two platform arms each open a brace; use the column-zero function end.
def platform_body(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2]


input_source = (ROOT / 'source/platform/input.c').read_text(encoding='utf-8')
resume_test = common + r'''
#include <math.h>
#define SERVICE_OBSERVER(x) ((void)0)
#define INPUT_LOCAL_PLAYERS 2
struct input_player_frame { bool connected; float look_x, look_y; };
static struct input_player_frame held = {true, .5f, -.75f};
static const struct input_player_frame* input_player_frame(unsigned p) { return &held; }
static void input_native_joystick(float dt, float* x, float* y) { *x = dt; *y = dt; }
static void input_primary_look_apply(float* x, float* y) {}
static void input_owner_look_apply(unsigned player, float* x, float* y) {}
static float time_diff_s(double a, double b) { return (float)(b - a); }
''' + platform_body(input_source, 'void input_player_look(unsigned player, float dt, float* dx, float* dy)') + r'''
int main(void) {
    /* Two-second checkpoint with notice frames; preserve raw elapsed time,
     * then run the exact main resume block and actual owned-look consumer. */
    double portal_frame_time = 2.200, this_frame = 2.216;
    bool portal_had_frame = true;
    struct { struct { float dt; } stats; } gstate = {{2.216f}};
    float raw_observed = gstate.stats.dt;
''' + resume + r'''
    float x, y;
    input_player_look(1, gstate.stats.dt, &x, &y);
    assert(fabsf(x - .008f) < .00001f && fabsf(y + .012f) < .00001f);
    assert(raw_observed > 2 && !portal_had_frame);
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='portal-receipt-') as folder:
    folder = pathlib.Path(folder)
    for name, source in [('wii', wii_test), ('pc', pc_test), ('resume', resume_test)]:
        c = folder / (name + '.c')
        exe = folder / (name + '.exe')
        c.write_text(source)
        subprocess.run([sys.argv[1], '-std=c99', '-UNDEBUG', str(c), '-o', str(exe), '-lm'], check=True)
        subprocess.run([str(exe)], check=True)
        print(name + ' production receipt bodies PASS')
print('Standalone portal_notice_frame / live split-portal wiring / copy-fence-enqueue / GPU-abort PASS')
