"""Compile the real journey shutdown gate with the production pending batch.

The fake power callback sets quit before the extracted main-loop branch, as
power_quit_frame does. No sockets, sleeps, game world or controller mutations.
"""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
source = (Path(sys.argv[2]) if len(sys.argv) > 2 else root / "source/main.c").read_text(encoding="utf-8")
start = source.index("\t\tif(s_power_quit.ready) {", source.index("resume_main_loop:"))
end, depth = source.index("{", start) + 1, 1
while depth:
    depth += (source[end] == "{") - (source[end] == "}")
    end += 1
gate = source[start:end]
program = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "game/hw_run.h"
static struct { bool ready; } s_power_quit;
static struct { bool armed; } new_player_journey;
static struct { bool reported; } s_npj;
static struct { bool quit; } gstate;
static struct hw_run_npj_emit pending;
static int frames, drain_at, hw_run, server;
static const char* permanent;
static const char* emit(const char* line) {
    assert(!strcmp(line,"{\"event\":\"npj\",\"step\":\"power_quit\"}"));
    return permanent ? permanent : frames >= drain_at ? NULL : "telemetry_ring_full";
}
static void new_player_frame(const void* cfg,const void* sv) {
    (void)cfg; (void)sv;
    if(hw_run_npj_emit_pump(&pending,(frames-1)*1000u,emit) || pending.failure)
        s_npj.reported=true;
}
static void run(int drain, const char* refusal, bool armed) {
    memset(&pending,0,sizeof pending);
    assert(hw_run_npj_emit_queue(&pending,"{\"event\":\"npj\",\"step\":\"power_quit\"}"));
    drain_at=drain; permanent=refusal; frames=0;
    s_npj.reported=false; gstate.quit=false;
    new_player_journey.armed=armed; s_power_quit.ready=true;
    while(!gstate.quit) {
        assert(++frames<=12);
        gstate.quit=true; /* actual POWER_QUIT_READY side effect */
''' + gate + r'''
    }
}
int main(void) {
    run(4,NULL,true);
    assert(s_npj.reported && !pending.failure && frames==4);
    run(100,NULL,true);
    assert(s_npj.reported && frames==11);
    assert(!strcmp(pending.failure,"telemetry_ring_full_timeout"));
    run(100,"telemetry_stopped",true);
    assert(s_npj.reported && frames==1 && !strcmp(pending.failure,"telemetry_stopped"));
    run(100,NULL,false);
    assert(frames==1 && !s_npj.reported); /* ordinary power shutdown unchanged */
    puts("PASS actual journey shutdown gate: pending tail keeps frames alive; drain=4 frames; timeout=10s; permanent=immediate; unarmed=unchanged");
}
'''
with tempfile.TemporaryDirectory(prefix="cw-npj-emit-") as temp:
    src, exe = Path(temp) / "npj.c", Path(temp) / "npj.exe"
    src.write_text(program, encoding="utf-8")
    subprocess.run([sys.argv[1], "-std=c99", "-UNDEBUG", "-I" + str(root / "source"),
                    str(src), str(root / "source/game/hw_run.c"), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# Exercise the shipping gameplay adapter at lc_jr/lc_jr2's ledge position.
# Pickup geometry/drop physics are checked by the native row-5 probe; here
# assert the actual controller outputs, including waiting before jumping.
control_start = source.index("\tautopilot_script_walk(s->out.walk, 180);")
control_end = source.index("#ifdef PLATFORM_WII", control_start)
controls = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "game/new_player_journey.h"
#define GLM_PI 3.14159265358979323846f
#define PLAYER_EYE_HEIGHT 1.62F
enum { IB_ACTION1, IB_ACTION2, IB_JUMP, IB_FORWARD, IB_COUNT };
enum { WINDOWC_INVENTORY };
struct item_data { unsigned id, count, durability; };
struct body { float pos[3]; };
struct player {
    void* windows[1]; struct body* local_player;
    struct { bool hit; int x,y,z,side; } camera_hit;
};
static struct { bool dig_target, broken, place_target; int dx,dy,dz,px,py,pz;
    unsigned block,meta,dug_block,dug_meta,held_frames,use_frames,target_before,target_meta; } s_npj;
static struct block { bool place_ignore; } water={true}, solid={false};
static struct block* blocks[256]={[8]=&water,[9]=&water,[1]=&solid};
static struct item_data inventory;
static bool levels_seen[IB_COUNT];
static float yaw;
static uint32_t cell_id,cell_meta;
static bool dig_diag;
static void autopilot_script_walk(bool on,int heading) { (void)on;(void)heading; }
static void autopilot_script_aim(bool on,int a,int b) { (void)on;(void)a;(void)b; }
static void autopilot_script_look(bool on,float a,float b) { assert(on);yaw=a;(void)b; }
static void autopilot_script_buttons(bool armed,const bool* levels) {
    for(int i=0;i<IB_COUNT;i++) levels_seen[i]=armed && levels[i];
}
static void* windowc_get_latest(void* w) { return w; }
static bool inventory_get_hotbar_item(void* w,struct item_data* held) {
    assert(w); *held=inventory; return inventory.count!=0;
}
static void blocks_side_offset(int side,int* x,int* y,int* z) {
    assert(side==0);*x=0;*y=1;*z=0;
}
static bool sr_hook_block_at(void* unused,int x,int y,int z,
    uint32_t* id,uint32_t* meta) {
    (void)unused;(void)x;(void)y;(void)z;*id=cell_id;*meta=cell_meta;return true;
}
static void hw_boot_trace_write(const char* tag,const void* cfg,const char* detail,bool flag) {
    (void)cfg;(void)flag;
    if(!strcmp(tag,"npj_dig_target")) { assert(strstr(detail,"block=2/0"));dig_diag=true; }
}
static void drive(struct npj_state* s,struct npj_obs o,struct player* p) {
    uint32_t id=0,meta=0;const void* cfg=NULL;
''' + source[control_start:control_end] + r'''
}
int main(void) {
    setvbuf(stdout,NULL,_IONBF,0);
    struct npj_state s;
    npj_init(&s,true,(struct npj_options){.new_world=true,.jar=NPJ_JAR_ABSENT,
        .cancel_at=-1,.play_seconds=120});
    s.phase=NPJ_PLACE;s.phase_ms=s.play_ms=1000;
    s_npj.dig_target=s_npj.broken=true;
    s_npj.dx=-3;s_npj.dy=63;s_npj.dz=-131;
    struct body body={.pos={-2.48f,65.62f,-130.18f}};
    struct player p={.windows={&inventory},.local_player=&body,
        .camera_hit={.hit=true,.x=-3,.y=62,.z=-131,.side=0}};
    struct npj_obs o={.ms=2000,.loaded=true,.screen=NPJ_GAME_SCREEN,.broken=true};
    npj_tick(&s,&o);drive(&s,o,&p);
    assert(levels_seen[IB_FORWARD] && !levels_seen[IB_JUMP] && !levels_seen[IB_ACTION2]);
    assert(fabsf(sinf(yaw)*.32f+.02f)<.002f && cosf(yaw)<0);
    assert(!s_npj.place_target);
    body.pos[0]=-2.5f;body.pos[2]=-130.5f;
    npj_tick(&s,&o);drive(&s,o,&p);
    assert(!levels_seen[IB_FORWARD] && !levels_seen[IB_JUMP] && !levels_seen[IB_ACTION2]);
    inventory=(struct item_data){.id=3,.count=1};
    npj_tick(&s,&o);drive(&s,o,&p);
    assert(!levels_seen[IB_FORWARD] && levels_seen[IB_JUMP] && levels_seen[IB_ACTION2]);
    assert(s_npj.place_target && s_npj.px==-3 && s_npj.py==63 && s_npj.pz==-131);
    assert(s_npj.block==3 && !s_npj.meta);
    /* A delayed drop is already collected in BOTH cases. At this generated
     * shore water may flow into the hole before USE; ordinary placement
     * consumes dirt in water as well as AIR. The old AIR-only latch emits
     * USE but never records the water->dirt delta: held=0 at its deadline. */
    const unsigned destinations[]={0,8,9};
    for(unsigned flooded=0; flooded<3; flooded++) {
        s_npj.place_target=false;cell_id=destinations[flooded];cell_meta=cell_id==8 ? 1 : 0;
        inventory=(struct item_data){.id=3,.count=1};
        npj_tick(&s,&o);drive(&s,o,&p);
        printf("destination=%u/%u held=%u/%u use=%d latched=%d\n",
            cell_id,cell_meta,inventory.id,inventory.count,
            levels_seen[IB_ACTION2],s_npj.place_target);
        assert(s_npj.place_target && "legal water replacement must be tracked before USE");
        assert(levels_seen[IB_ACTION2]);
        cell_id=3;cell_meta=0;inventory.count=0; /* reacting authority's placement result */
        o.placed=s_npj.place_target && cell_id==s_npj.block;
        npj_tick(&s,&o);assert(s.phase==NPJ_SETTLE);
        s.phase=NPJ_PLACE;o.placed=false;
    }
    /* Room, rather than an absolute clock window, controls the USE edge.
     * These frames land outside the old 150ms pulse: the first collides
     * with the proposed cube and the next has ordinary jump clearance. */
    s_npj.place_target=true;s_npj.py=63;inventory.count=1;o.ms=2250;
    body.pos[1]=64.62f;npj_tick(&s,&o);drive(&s,o,&p);
    assert(levels_seen[IB_JUMP] && !levels_seen[IB_ACTION2]);
    body.pos[1]=65.87f;npj_tick(&s,&o);drive(&s,o,&p);
    assert(levels_seen[IB_JUMP] && levels_seen[IB_ACTION2]);
    body.pos[1]=65.62f;
    /* A stale/missing pick or a solid destination must never consume an
     * unrecorded block, even if the render pass refreshes the ray later. */
    for(unsigned solid_target=0; solid_target<2; solid_target++) {
        s_npj.place_target=false;cell_id=solid_target ? 1 : 0;
        p.camera_hit.hit=solid_target;inventory.count=1;
        npj_tick(&s,&o);drive(&s,o,&p);
        assert(!s_npj.place_target && !levels_seen[IB_ACTION2]);
        assert(levels_seen[IB_JUMP]);
    }
    p.camera_hit.hit=true;cell_id=0;
    inventory.count=0;
    /* No fabricated pickup/placement: a missing drop still reaches the same deadline. */
    o.ms=s.phase_ms+20000;npj_tick(&s,&o);
    assert(s.phase==NPJ_FAIL && !strcmp(s.failure,"no_block_placed"));
    memset(&s.out,0,sizeof s.out);drive(&s,o,&p);
    for(int i=0;i<IB_COUNT;i++) assert(!levels_seen[i]);
    s_npj.dig_target=false;s.out.dig=true;p.camera_hit.y=63;cell_id=2;
    drive(&s,o,&p);
    assert(s_npj.dig_target && s_npj.dug_block==2 && !s_npj.dug_meta && dig_diag);
    puts("PASS water/air consuming placement is tracked; missing/solid pick cannot USE; actual journey controls: ledge->dug-cell input; empty hand waits without jump/use; held block enables ordinary placement; deadline retained");
}
'''
with tempfile.TemporaryDirectory(prefix="cw-npj-controls-") as temp:
    src, exe = Path(temp) / "controls.c", Path(temp) / "controls.exe"
    src.write_text(controls, encoding="utf-8")
    subprocess.run([sys.argv[1], "-std=c99", "-UNDEBUG", "-I" + str(root / "source"),
                    str(src), str(root / "source/game/new_player_journey.c"), "-lm", "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# PERF-REDS: the adapter is new_player_frame's own body, up to its closing
# column-0 brace. The old end marker ("\nint main(") assumed the function sat
# right above main(); SPLITMENU-PERF put its own (test-profile) engine half
# in between, and that code's emit hook legitimately uses the observer retry.
adapter_start = source.index("static void new_player_frame(")
adapter = source[adapter_start:source.index("\n}\n", adapter_start) + 3]
assert "\nreport:" in adapter and "\nstatic " not in adapter[1:]
assert "if(!s->armed || s_npj.reported) return;" in adapter
assert "hw_telemetry_emit_observer_retry" not in adapter
assert adapter.count("hw_run_npj_emit_queue(&s_npj.telemetry, line)") == 7  # +row-5 npj_place_diag
assert adapter.index("hw_run_npj_emit_pump") < adapter.index("npj_tick(s, &o)")
assert adapter.rindex("hw_run_npj_emit_pump") < adapter.index("\nreport:")

# Compile the actual navigation functions and observation wiring, then feed
# their outputs to the real state machine. The UI suite separately drives the
# actual screens/controllers against the eleven migrated world directories.
nav_start = source.index("static enum npj_button npj_title_navigation(")
nav_end = source.index("static void new_player_frame(", nav_start)
obs_start = source.index("\tint title_goal =", nav_end)
obs_end = source.index("\tuint32_t id =", obs_start)
navigation = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "game/new_player_journey.h"
enum { SCREEN_TITLE_FOCUS_PACKS, SCREEN_TITLE_FOCUS_PLAY, SCREEN_TITLE_FOCUS_TUTORIAL };
enum { SCREEN_SWORLD_FOCUS_CREATE, SCREEN_SWORLD_FOCUS_TAB_CREATE, SCREEN_SWORLD_FOCUS_TAB_JOIN,
       SCREEN_SWORLD_FOCUS_TAB_LOAD, SCREEN_SWORLD_FOCUS_LIST, SCREEN_SWORLD_FOCUS_PLAY };
static int screen_select_world, screen_create_world;
static int title_focus, world_focus, selected, row;
static bool settled, ready, editing, details, list_failed;
static struct { char folder[128]; } s_npj;
static int screen_title_focused_row(void) { return title_focus; }
static int screen_sworld_focus_target(void) { return world_focus; }
static bool screen_sworld_settled(void) { return settled; }
static bool screen_sworld_list_failed(void) { return list_failed; }
static int screen_sworld_selected_row(void) { return selected; }
static int screen_sworld_row_of_directory(const char* name) {
    return !strcmp(name,"Fixture 7") ? row : -1;
}
static bool screen_cworld_create_ready(void) { return ready; }
static bool screen_cworld_editing(void) { return editing; }
static bool screen_cworld_details_open(void) { return details; }
''' + source[nav_start:nav_end] + r'''
static struct npj_obs observe(struct npj_state* s, const void* cur) {
    struct npj_obs o={.ms=1000};
''' + source[obs_start:obs_end] + r'''
    return o;
}
int main(void) {
    struct npj_state state;
    npj_init(&state,true,(struct npj_options){.new_world=true,.jar=NPJ_JAR_ABSENT,.cancel_at=-1,.play_seconds=60});
    state.phase=NPJ_WORLD;
    struct npj_obs o=observe(&state,&screen_create_world);
    o.screen=NPJ_CREATE_SCREEN;
    npj_tick(&state,&o); assert(state.out.button==NPJ_DOWN);
    editing=true; o=observe(&state,&screen_create_world); o.screen=NPJ_CREATE_SCREEN;
    o.ms=1400; npj_tick(&state,&o); assert(!state.out.button);
    editing=false; ready=true; o=observe(&state,&screen_create_world); o.screen=NPJ_CREATE_SCREEN;
    o.ms=1800; npj_tick(&state,&o); assert(state.out.button==NPJ_CLICK); /* UI card 04: A on Create world */
    state.options.new_world=false; state.options.open_world="Fixture 7";
    title_focus=SCREEN_TITLE_FOCUS_PLAY;
    world_focus=SCREEN_SWORLD_FOCUS_LIST; selected=0; row=3; settled=true;
    o=observe(&state,&screen_select_world);
    assert(o.title_button==NPJ_CLICK && o.world_button==NPJ_DOWN && !o.world_failure);
    world_focus=SCREEN_SWORLD_FOCUS_TAB_CREATE;
    o=observe(&state,&screen_select_world); assert(o.world_button==NPJ_DOWN);
    world_focus=SCREEN_SWORLD_FOCUS_TAB_JOIN;
    o=observe(&state,&screen_select_world); assert(o.world_button==NPJ_DOWN);
    world_focus=SCREEN_SWORLD_FOCUS_LIST;
    selected=3; o=observe(&state,&screen_select_world); assert(o.world_button==NPJ_CLICK);
    row=-1; settled=false; o=observe(&state,&screen_select_world);
    assert(!o.world_button && !o.world_failure);
    settled=true; o=observe(&state,&screen_select_world);
    assert(!o.world_button && !strcmp(o.world_failure,"world_directory_absent"));
    o.screen=NPJ_WORLD_SCREEN; o.ms=2200; npj_tick(&state,&o);
    assert(state.phase==NPJ_FAIL && !strcmp(state.failure,"world_directory_absent"));
    state.phase=NPJ_WORLD; list_failed=true;
    o=observe(&state,&screen_select_world);
    assert(!strcmp(o.world_failure,"world_list_unreadable"));
    o.screen=NPJ_WORLD_SCREEN; o.ms=2600; npj_tick(&state,&o);
    assert(state.phase==NPJ_FAIL && !strcmp(state.failure,"world_list_unreadable") && !state.out.button);
    list_failed=false;
    state.phase=NPJ_REOPEN; strcpy(s_npj.folder,"Fixture 7");
    state.options.open_world="original requested name"; row=3;
    o=observe(&state,&screen_select_world); assert(o.world_button==NPJ_CLICK && !o.world_failure);
    state.phase=NPJ_WORLD; state.options.open_world=NULL;
    world_focus=SCREEN_SWORLD_FOCUS_TAB_CREATE;
    o=observe(&state,&screen_select_world); assert(o.world_button==NPJ_CLICK);
    puts("PASS actual main journey wiring: Name->DOWN, editor neutral, Create->PAGE; exact named open; absent fails; reopen captured directory; legacy Create navigation");
}
'''
with tempfile.TemporaryDirectory(prefix="cw-npj-nav-") as temp:
    src, exe = Path(temp) / "nav.c", Path(temp) / "nav.exe"
    src.write_text(navigation, encoding="utf-8")
    subprocess.run([sys.argv[1], "-std=c99", "-UNDEBUG", "-I" + str(root / "source"),
                    str(src), str(root / "source/game/new_player_journey.c"), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# C39 NPJTORCH: the shipping "placed" latch (row 5). Beta ItemBlock.onItemUse
# (ItemBlock.java:65-68) stores getPlacedBlockMetadata(damage), then
# onBlockPlaced may rewrite it: BlockTorch.onBlockPlaced (BlockTorch.java:
# 68-123) stores 5 on a floor. Real Wii b23b_pj6b: want=50/0 now=50/5.
latch_start = source.index("static bool npj_place_latch(")
latch_end, depth = source.index("{", latch_start) + 1, 1
while depth:
    depth += (source[latch_end] == "{") - (source[latch_end] == "}")
    latch_end += 1
latch = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
''' + source[latch_start:latch_end] + r'''
static bool try_latch(uint32_t want_id, uint32_t want_meta, uint32_t before_id,
    uint32_t before_meta, uint32_t id, uint32_t meta, uint32_t* recorded) {
    *recorded = want_meta;
    return npj_place_latch(want_id, recorded, before_id, before_meta, id, meta);
}
int main(void) {
    uint32_t m;
    /* Torch on a floor: held damage 0, placement stores meta 5 (Wii pj6b). */
    bool torch = try_latch(50, 0, 0, 0, 50, 5, &m);
    printf("torch held=50/0 now=50/5 latched=%d recorded=%u\n", torch, (unsigned)m);
    assert(torch && "a placed torch (meta from onBlockPlaced) must latch");
    assert(m == 5 && "reload verify must compare the meta actually placed");
    /* Furnace/stairs/pumpkin-style placement meta, and dirt into water. */
    assert(try_latch(61, 0, 0, 0, 61, 3, &m) && m == 3);
    assert(try_latch(3, 0, 9, 0, 3, 0, &m) && m == 0);
    /* Never a wrong block, and never an unchanged cell. */
    assert(!try_latch(50, 0, 0, 0, 0, 0, &m) && m == 0);
    assert(!try_latch(50, 0, 0, 0, 4, 0, &m) && m == 0);
    assert(!try_latch(78, 0, 78, 0, 78, 0, &m));
    /* Wool/log/sapling/slab keep the item damage (ItemCloth/ItemLog/
     * ItemSapling/ItemSlab.getPlacedBlockMetadata return it): exact meta. */
    assert(try_latch(35, 14, 0, 0, 35, 14, &m) && m == 14);
    assert(!try_latch(35, 14, 0, 0, 35, 0, &m) && m == 14);
    assert(!try_latch(17, 2, 0, 0, 17, 1, &m));
    assert(!try_latch(6, 1, 0, 0, 6, 2, &m));
    assert(!try_latch(44, 3, 0, 0, 44, 0, &m));
    assert(try_latch(44, 3, 0, 0, 44, 3, &m) && m == 3);
    puts("PASS actual journey place latch: torch 50/0 -> 50/5 latches and records 5; placement meta accepted; wrong id/unchanged cell refused; wool/log/sapling/slab exact meta");
}
'''
with tempfile.TemporaryDirectory(prefix="cw-npj-latch-") as temp:
    src, exe = Path(temp) / "latch.c", Path(temp) / "latch.exe"
    src.write_text(latch, encoding="utf-8")
    subprocess.run([sys.argv[1], "-std=c99", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                    str(src), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
