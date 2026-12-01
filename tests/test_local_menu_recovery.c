/* Real inventory neutral gate and retained owner menus. GPL-3.0-or-later. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "block/blocks.h"
#include "game/client_session.h"
#include "game/split_layout.h"
#include "platform/input_inventory.h"
#include "platform/menu_sound.h"
#include "game/gui/container_compact.h"
#include "game/gui/local_menu_host.h"
#include "game/gui/local_pause.h" /* recovery_lock_layout (UI card 10 r2) */
#include "graphics/gui_util.h"
#include "game/menu_autopilot.h"
static unsigned sends,back_cues;
static struct input_inventory devices;
static struct input_device device={INPUT_DEVICE_WPAD,1};
static bool bound;
bool __wrap_input_player_device(unsigned player,struct input_device* out) {
 if(player!=1||!out||!bound)return false;
 *out=device;return true;
}
const struct input_inventory* __wrap_input_devices(void) {return &devices;}
static int rpc_log[8];static unsigned rpc_logged;
static bool capture(void* user,struct server_rpc* rpc) {
 (void)user;if(rpc_logged<8)rpc_log[rpc_logged++]=(int)rpc->type;sends++;return true;
}
void __wrap_audio_menu_event(enum menu_sound_event event,ptime_t now) {(void)now;if(event==MENU_SOUND_BACK)back_cues++;}
static void latch(struct input_owner* owner,bool connected,bool confirm) {
 struct input_player_frame sample={.connected=connected,.category=INPUT_CAT_GAMECUBE};
 sample.down[IB_GUI_CLICK]=confirm;
 for(int b=0;b<IB_COUNT;b++)sample.glyphs[b]=-1;
 input_owner_latch(owner,&sample);
}
static void recover_mode(enum local_menu_mode mode) {
 struct client_session s={.local_generation=111,.local_ticket=222,.visible_window=-1};
 struct window_container inventory,workbench;
 assert(windowc_create(&inventory,WINDOW_TYPE_INVENTORY,INVENTORY_SIZE));
 assert(windowc_create(&workbench,WINDOW_TYPE_WORKBENCH,CRAFTING_SIZE));
 s.windows[0]=&inventory;s.windows[1]=&workbench;
 uint8_t window=mode==LOCAL_MENU_CONTAINER?0:1;s.visible_window=window?window:-1;
 assert(local_menu_host_open(&s,1,window,640,240));
 if(mode==LOCAL_MENU_MANUAL) {
  manual_grid_open(&s.manual_grid,&s,3,640,240);s.manual_grid.owner_index=1;
  s.recipes.active=false;s.menu_host.mode=LOCAL_MENU_MANUAL;
 }
 /* UI card 13 (lead OK 2026-11-20): the personal inventory (window 0)
  * opens as the crafting station, presented in RECIPES mode; the window,
  * its slots and the held stack are what this case protects. */
 if(mode==LOCAL_MENU_CONTAINER)mode=LOCAL_MENU_RECIPES;
 assert(s.menu_host.mode==mode);
 struct inventory* items=windowc_get_latest(s.windows[window]);
 items->items[items->capacity-1]=(struct item_data){.id=BLOCK_DIRT,.count=17};
 items->picked_item=(struct item_data){.id=BLOCK_STONE,.count=3};
 struct container_compact compact=s.container;struct recipe_browser recipes=s.recipes;struct manual_grid manual=s.manual_grid;
 uint32_t generation=s.windows[window]->generation;
 struct input_owner owner={0};assert(input_owner_bind(&owner,1,0,(struct input_device){INPUT_DEVICE_GAMECUBE,1}));
 latch(&owner,true,false);assert(!local_menu_host_recovery_frame(&s,1,&owner.frame,0,240,640,240));
 latch(&owner,false,true);assert(local_menu_host_frame(&s,1,&owner.frame,0,240,640,240,.016F,capture,NULL));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_LOST);
 latch(&owner,true,true);assert(!owner.frame.pressed[IB_GUI_CLICK]);
 assert(local_menu_host_frame(&s,1,&owner.frame,0,240,640,240,.016F,capture,NULL));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY);
 latch(&owner,true,true);assert(!owner.frame.pressed[IB_GUI_CLICK]);
 assert(local_menu_host_frame(&s,1,&owner.frame,0,240,640,240,.016F,capture,NULL));
 latch(&owner,true,false);assert(local_menu_host_frame(&s,1,&owner.frame,0,240,640,240,.016F,capture,NULL));
 latch(&owner,true,true);assert(owner.frame.pressed[IB_GUI_CLICK]);
 assert(local_menu_host_frame(&s,1,&owner.frame,0,240,640,240,.016F,capture,NULL));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_NONE&&s.menu_host.mode==mode);
 assert(s.windows[window]->generation==generation&&s.local_generation==111&&s.local_ticket==222);
 assert(items->items[items->capacity-1].count==17&&items->picked_item.count==3);
 assert(!memcmp(&s.container,&compact,sizeof compact)&&!memcmp(&s.recipes,&recipes,sizeof recipes)&&!memcmp(&s.manual_grid,&manual,sizeof manual));
 assert(!sends);windowc_destroy(&workbench);windowc_destroy(&inventory);
}
static void test_physical_neutral(void) {
 struct input_owner owners[2]={0};assert(input_owner_bind(owners,2,1,device));bound=true;
 struct input_identity identity={true,INPUT_CAT_NUNCHUK};ptime_t now={0};
 input_inventory_poll(&devices,device,identity,true,true,true,now,owners,2);
 input_inventory_poll(&devices,device,identity,true,true,true,time_add_ms(now,250),owners,2);
 const struct input_device_status* status=input_inventory_device(&devices,device);
 assert(status->published.connected&&status->armed);
 struct client_session s={0};struct input_player_frame frame={.connected=true,.category=INPUT_CAT_NUNCHUK};
 assert(!local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 identity.connected=false;
 input_inventory_poll(&devices,device,identity,false,false,false,time_add_ms(now,300),owners,2);
 frame.connected=false;assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_LOST);
 assert(s.menu_host.recovery.reason==CONTROLLER_EVENT_DISCONNECTED);
 input_inventory_poll(&devices,device,identity,false,false,false,time_add_ms(now,550),owners,2);
 frame.connected=false;assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_LOST);
 identity=(struct input_identity){true,INPUT_CAT_NUNCHUK};
 input_inventory_poll(&devices,device,identity,true,true,false,time_add_ms(now,600),owners,2);
 input_inventory_poll(&devices,device,identity,true,true,false,time_add_ms(now,850),owners,2);
 assert(status->published.connected&&!status->armed);
 frame.pressed[IB_GUI_CLICK]=true;assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_NEUTRAL);
 input_inventory_poll(&devices,device,identity,true,true,true,time_add_ms(now,900),owners,2);assert(status->armed);
 frame.connected=true;frame.pressed[IB_GUI_CLICK]=false;
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY);
	/* R-B: a direction and A in the same report cannot dismiss recovery. */
	frame.pressed[IB_GUI_DOWN]=frame.pressed[IB_GUI_CLICK]=true;
	assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
	assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY);
	frame.pressed[IB_GUI_DOWN]=frame.pressed[IB_GUI_CLICK]=false;
 /* A pointer press outside Resume must not dismiss; a deliberate hit does. */
 frame.pointer_valid=true;frame.pointer_x=10;frame.pointer_y=250;
 local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240);frame.pointer_x=20;
 frame.pressed[IB_GUI_CLICK]=true;local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240);
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY);
 /* UI card 10 r2 (R-UI10a P2-2): Resume is the locked controller card's row;
  * in a split pane it sits INSIDE the card (pane rows 24..127), above the
  * pane's hearts (131) and hotbar (151). Aim at the centre of the rectangle
  * its one layout returns (pane at y 240). */
 {struct controller_recovery_card card;struct recovery_lock_layout l;
  assert(controller_recovery_card(&s.menu_host.recovery,frame.category,true,&card));
  recovery_lock_layout(0,0,640,240,true,&card,true,frame.glyphs[IB_GUI_CLICK],&l);
  assert(l.has_button&&l.button.width>0);
  assert(l.card.y>=24&&l.card.y+l.card.height<=131&&l.button.y+l.button.height<l.card.y+l.card.height);
  frame.pointer_x=l.button.x+l.button.width/2.0F;frame.pointer_y=240+l.button.y+l.button.height/2.0F;}
 /* UI card 10 r3 (Sol R-UI10b P1-3 / P2-4): the pointer ARRIVING on Resume
  * with Select down does not resume. It must rest there a full frame with
  * Select up, and the press must be fresh. A pointer lost for one frame
  * (a direction and Select on that frame) and reacquired over Resume has to
  * settle again. */
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY&&"resumed on the frame the pointer arrived");
 frame.pressed[IB_GUI_CLICK]=false;frame.down[IB_GUI_CLICK]=true;
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 frame.pressed[IB_GUI_CLICK]=true;
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY&&"resumed without a released Select");
 frame.pressed[IB_GUI_CLICK]=frame.down[IB_GUI_CLICK]=false;
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 frame.pointer_valid=false;frame.pressed[IB_GUI_DOWN]=frame.pressed[IB_GUI_CLICK]=frame.down[IB_GUI_CLICK]=true;
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY&&"the loss frame resumed");
 frame.pointer_valid=true;frame.pressed[IB_GUI_DOWN]=false;
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY&&"resumed on the frame the pointer came back");
 frame.pressed[IB_GUI_CLICK]=frame.down[IB_GUI_CLICK]=false;
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 frame.pressed[IB_GUI_CLICK]=frame.down[IB_GUI_CLICK]=true;
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_NONE);
 frame.pressed[IB_GUI_CLICK]=frame.down[IB_GUI_CLICK]=false;
 /* A spare channel already published connected is disarmed by its claim.
  * Even without an observed LOST frame it must enter deliberate recovery. */
 s.menu_host.recovery=(struct controller_recovery){0};
 devices.devices[device.channel].armed=false;frame.connected=false;
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,480,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_NEUTRAL);
 bound=false;
 puts("PASS physical recovery: published reconnect remains neutral-gated until armed; fresh Resume hit required");
}
static void test_attachment_transition_frame(void) {
 struct input_owner owners[2]={0};assert(input_owner_bind(owners,2,1,device));bound=true;
 struct input_identity identity={true,INPUT_CAT_CLASSIC_CONTROLLER};ptime_t now={0};
 input_inventory_poll(&devices,device,identity,true,true,true,now,owners,2);
 input_inventory_poll(&devices,device,identity,true,true,true,time_add_ms(now,250),owners,2);
 const struct input_device_status* status=input_inventory_device(&devices,device);
 assert(status->armed);
 struct client_session s={.local_ticket=8,.local_generation=9,.local_bound=true,
  .local_phase=CLIENT_GUEST_ATTACHED};
 assert(local_pause_open(&s.pause,false));s.pause.selected=0;
 s.pause.exit_pending=true;
 struct input_player_frame playable={.connected=true,.category=INPUT_CAT_CLASSIC_CONTROLLER};
 assert(!local_menu_host_recovery_frame(&s,1,&playable,0,240,640,240));
 s.pause.exit_pending=false; /* an authoritative Leave alone never suspends */
 /* The extension-loss report itself is hostile: it carries Down+Click and a
  * held gameplay action. Recovery must own it before Pause or gameplay can. */
 identity.category=INPUT_CAT_WIIMOTE;
 input_inventory_poll(&devices,device,identity,true,true,false,time_add_ms(now,300),owners,2);
 assert(!status->armed);
 struct input_player_frame frame={.connected=true,.category=INPUT_CAT_WIIMOTE};
 frame.down[IB_GUI_DOWN]=frame.down[IB_GUI_CLICK]=frame.down[IB_ACTION1]=true;
 frame.pressed[IB_GUI_DOWN]=frame.pressed[IB_GUI_CLICK]=frame.pressed[IB_ACTION1]=true;
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_LOST);
 assert(s.pause.selected==0&&!s.pause.exit_pending&&s.local_phase==CLIENT_GUEST_ATTACHED);
 /* A playable-family transition may re-arm from a genuinely neutral report;
  * the following press is then necessarily a fresh deliberate input. */
 identity.category=INPUT_CAT_NUNCHUK;
 input_inventory_poll(&devices,device,identity,true,true,true,time_add_ms(now,350),owners,2);
 assert(status->armed);
 frame=(struct input_player_frame){.connected=true,.category=INPUT_CAT_NUNCHUK};
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY);
 frame.pressed[IB_GUI_CLICK]=true;
 assert(local_menu_host_recovery_frame(&s,1,&frame,0,240,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_NONE);
 bound=false;
 puts("PASS attachment transition: hostile loss frame suppressed; neutral then fresh Resume required");
}
static void test_collapsed_resume(void) {
 struct client_session s={.local_generation=99,.local_ticket=7};
 struct split_layout layout;split_layout_reset(&layout);
 bool lost[2]={false,false};
 split_layout_step(&layout,true,lost,0);split_layout_step(&layout,true,lost,.35F);
 assert(local_menu_host_recovery_frame(&s,1,NULL,0,480,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_LOST);
 lost[1]=true;split_layout_step(&layout,true,lost,0);
 split_layout_step(&layout,true,lost,5);split_layout_step(&layout,true,lost,.35F);
 assert(layout.boundary==1 && s.local_generation==99 && s.local_ticket==7);
 struct input_player_frame f={.connected=true};
 assert(local_menu_host_recovery_frame(&s,1,&f,0,480,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY);
 split_layout_step(&layout,true,lost,1);assert(layout.boundary==1);
 f.pressed[IB_GUI_CLICK]=true;
 assert(local_menu_host_recovery_frame(&s,1,&f,0,480,640,240));
 assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_NONE);
 lost[1]=false;split_layout_step(&layout,true,lost,0);
 split_layout_step(&layout,true,lost,.35F);assert(layout.boundary==.5F);
 assert(s.local_generation==99 && s.local_ticket==7);
 puts("PASS collapsed recovery: missing frame suspends; neutral plus fresh Resume restores the same session");
}
static void test_recovery_last_input_wins(void) {
	struct client_session s={0};
	s.menu_host.recovery.phase=CONTROLLER_RECOVERY_READY;
	struct input_player_frame f={.connected=true,.pointer_valid=true,
		.pointer_x=20,.pointer_y=250}; /* outside Resume */
	assert(local_menu_host_recovery_frame(&s,1,&f,0,240,640,240));
	f.pressed[IB_GUI_DOWN]=true;
	assert(local_menu_host_recovery_frame(&s,1,&f,0,240,640,240));
	/* UI card 10 r3 (Sol R-UI10b P1-3, lead decision 2026-11-19): with the
	 * pointer in the pane and NOT on Resume, Select never resumes -- a
	 * direction press before it changes nothing (there is no directional
	 * fallback while the pointer is on screen). Re-pins "ring Resume". */
	f.pressed[IB_GUI_DOWN]=false;f.pressed[IB_GUI_CLICK]=f.down[IB_GUI_CLICK]=true;
	assert(local_menu_host_recovery_frame(&s,1,&f,0,240,640,240));
	assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY);
	/* A moved sprite on blank space cannot Resume either. */
	f.pressed[IB_GUI_CLICK]=f.down[IB_GUI_CLICK]=false;f.pointer_x=20;
	assert(local_menu_host_recovery_frame(&s,1,&f,0,240,640,240));
	f.pointer_x=40;f.pressed[IB_GUI_CLICK]=f.down[IB_GUI_CLICK]=true;
	assert(local_menu_host_recovery_frame(&s,1,&f,0,240,640,240));
	assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY);
	/* Pointer off the pane (Remote lowered): the loss frame is inert, then
	 * a fresh Select resumes. */
	f.pointer_valid=false;
	assert(local_menu_host_recovery_frame(&s,1,&f,0,240,640,240));
	assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY);
	f.pressed[IB_GUI_CLICK]=f.down[IB_GUI_CLICK]=false;
	assert(local_menu_host_recovery_frame(&s,1,&f,0,240,640,240));
	f.pressed[IB_GUI_CLICK]=f.down[IB_GUI_CLICK]=true;
	assert(local_menu_host_recovery_frame(&s,1,&f,0,240,640,240));
	assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_NONE);
	puts("PASS recovery pointer rule: a pointer off Resume blocks Select (moved or not, D-pad or not); pointer off resumes on a fresh Select");
}
/* UI card 10 r3 (Sol R-UI10b P1-3, lead decision 2026-11-19) REVERSES Fable
 * G4 review item 4: a sprite resting over blank space when the controller
 * comes back no longer leaves Select on Resume. The pointer is on screen, so
 * Select acts only on what it rests on; lowering the Remote (or a Classic /
 * GameCube pad) resumes with Select. READY is still entered unsettled. */
static void test_recovery_unmoved_blank_sprite_resumes(void) {
	struct client_session s={0};
	s.menu_host.recovery.phase=CONTROLLER_RECOVERY_NEUTRAL;
	struct input_player_frame f={.connected=true,.pointer_valid=true,
		.pointer_x=20,.pointer_y=250}; /* outside Resume */
	assert(local_menu_host_recovery_frame(&s,1,&f,0,240,640,240));
	assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY);
	assert(local_menu_host_recovery_frame(&s,1,&f,0,240,640,240));
	f.pressed[IB_GUI_CLICK]=f.down[IB_GUI_CLICK]=true;
	local_menu_host_recovery_frame(&s,1,&f,0,240,640,240);
	assert(s.menu_host.recovery.phase==CONTROLLER_RECOVERY_READY
		&& "Select with an unmoved sprite over blank space resumed");
	puts("PASS recovery unmoved blank sprite: Select over blank space does not resume");
}
/* critique-1028 glyph gaps: the disconnected-controller wording follows the
 * LOST family (GameCube is wired; every WPAD family uses 1+2); a split
 * pane's container prompts come from that pane's own frame; the walker's
 * glyph-proof family key. */
static void test_device_wording_and_owner_glyphs(void) {
 assert(!strcmp(local_menu_host_reconnect_hint(INPUT_CAT_GAMECUBE),"Plug the controller back in."));
 assert(!strcmp(local_menu_host_reconnect_hint(INPUT_CAT_NUNCHUK),"Press 1 and 2 on the Wii Remote."));
 assert(!strcmp(local_menu_host_reconnect_hint(INPUT_CAT_CLASSIC_CONTROLLER),"Press 1 and 2 on the Wii Remote."));
 assert(!strstr(local_menu_host_reconnect_hint(INPUT_CAT_GAMECUBE),"1+2"));
 struct input_player_frame p1={.connected=true,.category=INPUT_CAT_NUNCHUK},p2={.connected=true,.category=INPUT_CAT_GAMECUBE};
 for(int b=0;b<IB_COUNT;b++){p1.glyphs[b]=100+b;p2.glyphs[b]=200+b;}
 struct container_glyphs g1,g2;
 container_compact_player_glyphs(&g1,&p1);container_compact_player_glyphs(&g2,&p2);
 assert(g2.symbols[1]==200+IB_GUI_CLICK&&g1.symbols[1]==100+IB_GUI_CLICK);
 for(int k=0;k<CONTAINER_PROMPT_COUNT;k++)assert(g2.symbols[k]>=200&&g1.symbols[k]<200);
 assert(menu_autopilot_device_parse("gamecube")==INPUT_CAT_GAMECUBE);
 assert(menu_autopilot_device_parse("gc")==INPUT_CAT_GAMECUBE);
 assert(menu_autopilot_device_parse("classic")==INPUT_CAT_CLASSIC_CONTROLLER);
 assert(menu_autopilot_device_parse("nunchuk")==INPUT_CAT_NUNCHUK);
 assert(menu_autopilot_device_parse(NULL)==INPUT_CAT_NUNCHUK);
 assert(menu_autopilot_device_parse("bogus")==INPUT_CAT_NUNCHUK);
 puts("PASS device wording (GC wired vs 1+2), per-owner container glyphs, walker family key");
}

/* HOME-CLOSE-MENU (maintainer 2026-11-28, option A; replaces HOME-PAUSE-
 * CONTAINER's "HOME does nothing"): a split owner's HOME press while one of
 * its menus is up (chest container, inventory station, workbench recipes,
 * manual grid) is that menu's own Close role -- Beta's Esc in a container
 * (GuiContainer.java:156-160: keyTyped closes the player's screen). It
 * never opens the owner-local Pause over or under the menu; the NEXT HOME,
 * with the menu gone, opens the Pause (Minecraft.java:761-765,
 * displayInGameMenu only when currentScreen == null). route() is main.c's
 * split owner loop order ("bool opening=" .. local_menu_host_frame): the
 * Pause sees the frame first when it is open or this press opens it. */
static bool route_owner(struct client_session* s,unsigned player,const struct input_player_frame* f) {
 if(local_pause_active(&s->pause)||local_pause_home_opens(s,f)) {
  if(!local_pause_active(&s->pause)){local_pause_open(&s->pause,player==0);return true;}
  return true; /* the Pause owns the frame */
 }
 return local_menu_host_frame(s,player,f,0,player?240:0,640,240,.016F,capture,NULL);
}
static bool route(struct client_session* s,const struct input_player_frame* f) {return route_owner(s,1,f);}
struct home_case {uint8_t window,type;size_t size;bool manual;const char* what;};
struct home_seen {bool active,pause,consumed;enum local_menu_mode mode;int visible;unsigned sends;int rpcs[8];};
/* Every slot and the cursor stack of every window the owner has. */
static bool home_items_same(const struct client_session* a,const struct client_session* b) {
 for(int w=0;w<2;w++) {
  if(!a->windows[w]!=!b->windows[w])return false;
  if(!a->windows[w])continue;
  const struct inventory* x=windowc_get_latest(a->windows[w]),*y=windowc_get_latest(b->windows[w]);
  if(x->capacity!=y->capacity||x->picked_item.id!=y->picked_item.id||x->picked_item.count!=y->picked_item.count)return false;
  for(size_t k=0;k<x->capacity;k++)
   if(x->items[k].id!=y->items[k].id||x->items[k].count!=y->items[k].count)return false;
 }
 return true;
}
static void home_open(struct client_session* s,unsigned player,struct window_container* inventory,
 struct window_container* other,const struct home_case* c,bool held) {
 *s=(struct client_session){.local_generation=5,.local_ticket=6,.visible_window=-1};
 assert(windowc_create(inventory,WINDOW_TYPE_INVENTORY,INVENTORY_SIZE));
 s->windows[0]=inventory;
 if(c->window){assert(windowc_create(other,c->type,c->size));s->windows[1]=other;s->visible_window=1;}
 assert(local_menu_host_open(s,player,c->window,640,240));
 if(c->manual){manual_grid_open(&s->manual_grid,s,3,640,240);s->manual_grid.owner_index=(uint8_t)player;s->recipes.active=false;s->menu_host.mode=LOCAL_MENU_MANUAL;}
 assert(s->menu_host.mode!=LOCAL_MENU_NONE&&s->menu_host.mode!=LOCAL_MENU_CREATIVE);
 /* real contents: one stack in the open window (for the workbench: in its
  * crafting grid), one in the player's own inventory, and with `held` one
  * on the cursor */
 struct inventory* shown=windowc_get_latest(s->windows[c->window]);
 struct inventory* own=windowc_get_latest(s->windows[0]);
 if(held)shown->picked_item=(struct item_data){.id=BLOCK_STONE,.count=3};
 shown->items[1]=(struct item_data){.id=BLOCK_DIRT,.count=17};
 own->items[own->capacity-1]=(struct item_data){.id=BLOCK_DIRT,.count=5};
}
static struct home_seen home_press(struct client_session* s,enum input_button button) {
 struct input_player_frame f={.connected=true,.category=INPUT_CAT_NUNCHUK};
 for(int b=0;b<IB_COUNT;b++)f.glyphs[b]=-1;
 unsigned before=sends;rpc_logged=0;
 f.pressed[button]=f.down[button]=true;
 struct home_seen seen={.consumed=route(s,&f)};
 seen.active=local_menu_host_active(s);seen.pause=local_pause_active(&s->pause);
 seen.mode=s->menu_host.mode;seen.visible=s->visible_window;seen.sends=sends-before;
 for(unsigned k=0;k<8;k++)seen.rpcs[k]=k<rpc_logged?rpc_log[k]:-1;
 /* the button comes up again before the next press */
 f.pressed[button]=f.down[button]=false;f.released[button]=true;
 if(!seen.pause)route(s,&f);
 return seen;
}
static bool home_same(const struct home_seen* a,const struct home_seen* b) {
 return a->active==b->active&&a->pause==b->pause&&a->consumed==b->consumed
  &&a->mode==b->mode&&a->visible==b->visible&&a->sends==b->sends
  &&!memcmp(a->rpcs,b->rpcs,sizeof a->rpcs); /* the same requests, in order */
}
static void test_home_with_menu_open(void) {
 const struct home_case cases[]={
  {1,WINDOW_TYPE_CHEST,CHEST_SIZE,false,"chest"},
  {0,WINDOW_TYPE_INVENTORY,INVENTORY_SIZE,false,"inventory station"},
  {1,WINDOW_TYPE_WORKBENCH,CRAFTING_SIZE,false,"workbench recipes"},
  {1,WINDOW_TYPE_WORKBENCH,CRAFTING_SIZE,true,"manual grid"}};
 for(size_t k=0;k<sizeof cases/sizeof cases[0];k++) {
  /* HOME and the menu's own Close role (IB_INVENTORY), press by press, on
   * twin sessions (Player 2, lower pane), each with slot contents. The other player (Player 1, upper pane) has the same
   * menu up and is routed its own untouched frame in the same frames; a
   * fourth session keeps what that player started with. */
  struct client_session home,close,other,kept;
  struct window_container hi,ho,ci,co,oi,oo,ki,ko;
  home_open(&home,1,&hi,&ho,&cases[k],false);home_open(&close,1,&ci,&co,&cases[k],false);
  home_open(&other,0,&oi,&oo,&cases[k],true);home_open(&kept,0,&ki,&ko,&cases[k],true);
  enum local_menu_mode other_mode=other.menu_host.mode;int other_visible=other.visible_window;
  struct input_player_frame idle={.connected=true,.category=INPUT_CAT_NUNCHUK};
  for(int b=0;b<IB_COUNT;b++)idle.glyphs[b]=-1;
  assert(home_items_same(&home,&close));
  unsigned presses=0;
  for(;;) {
   struct home_seen h=home_press(&home,IB_HOME);
   unsigned other_before=sends;
   assert(route_owner(&other,0,&idle)&&sends==other_before);
   struct home_seen c=home_press(&close,IB_INVENTORY);
   presses++;
   if(!home_items_same(&home,&close))
    fprintf(stderr,"FAIL %s press %u: HOME left other slot/cursor contents than Close\n",cases[k].what,presses);
   if(h.pause)fprintf(stderr,"FAIL %s: HOME with the menu up opened the owner Pause\n",cases[k].what);
   assert(!h.pause && "HOME with a menu up opened a Pause");
   if(!home_same(&h,&c))
    fprintf(stderr,"FAIL %s press %u: HOME active=%d mode=%d visible=%d sends=%u, Close active=%d mode=%d visible=%d sends=%u\n",
     cases[k].what,presses,h.active,h.mode,h.visible,h.sends,c.active,c.mode,c.visible,c.sends);
   assert(home_same(&h,&c) && "HOME with a menu up is not that menu's Close");
   assert(home_items_same(&home,&close) && "HOME and Close leave different items");
   assert(h.consumed);
   if(!h.active)break;
   assert(presses<3 && "the menu never closed");
  }
  /* one press closes; the manual grid's Close is Back to its recipes first */
  assert(presses==(cases[k].manual?2u:1u));
  assert(home.visible_window<0&&home.menu_host.mode==LOCAL_MENU_NONE);
  /* the other player's menu is untouched */
  assert(local_menu_host_active(&other)&&other.menu_host.mode==other_mode&&other.visible_window==other_visible
   &&!local_pause_active(&other.pause)&&home_items_same(&other,&kept));
  /* the next HOME, menu gone, opens the Game menu and nothing reopens */
  struct home_seen again=home_press(&home,IB_HOME);
  assert(again.pause&&!again.active&&!again.sends);
  local_menu_host_reset(&home);local_menu_host_reset(&close);local_menu_host_reset(&other);local_menu_host_reset(&kept);
  if(cases[k].window){windowc_destroy(&ho);windowc_destroy(&co);windowc_destroy(&oo);windowc_destroy(&ko);}
  windowc_destroy(&hi);windowc_destroy(&ci);windowc_destroy(&oi);windowc_destroy(&ki);
 }
 /* A stack on the cursor: Close does not drop the menu at once, it starts
  * the return-the-stack-then-close steps and waits for the server
  * (container_menu_close_step), or refuses when the stack has no room.
  * HOME does exactly that: same state, same requests, same items, and
  * still no Pause. */
 {
  struct client_session home,close;struct window_container hi,ho,ci,co;
  home_open(&home,1,&hi,&ho,&cases[0],true);home_open(&close,1,&ci,&co,&cases[0],true);
  assert(home.menu_host.mode==LOCAL_MENU_CONTAINER&&!home.container.menu.close_requested);
  struct home_seen h=home_press(&home,IB_HOME),c=home_press(&close,IB_INVENTORY);
  /* Close took the press (a return click sent, the close waiting, or the
   * "no room for the held stack" refusal) -- and so did HOME. */
  bool close_took=close.container.menu.close_requested||close.container.menu.return_blocked
   ||close.container.menu.send_failed||c.sends||!c.active;
  bool home_took=home.container.menu.close_requested||home.container.menu.return_blocked
   ||home.container.menu.send_failed||h.sends||!h.active;
  assert(close_took);
  if(!home_took)
   fprintf(stderr,"FAIL chest with a held stack: HOME did not start the menu's close steps\n");
  assert(home_took);
  assert(home.container.menu.close_requested==close.container.menu.close_requested
   &&home.container.menu.send_failed==close.container.menu.send_failed);
  assert(home.container.menu.close_force==close.container.menu.close_force
   &&home.container.menu.return_steps==close.container.menu.return_steps
   &&home.container.menu.server_wait==close.container.menu.server_wait
   &&home.container.menu.return_blocked==close.container.menu.return_blocked);
  assert(!h.pause&&home_same(&h,&c)&&home_items_same(&home,&close));
  local_menu_host_reset(&home);local_menu_host_reset(&close);
  windowc_destroy(&ho);windowc_destroy(&co);windowc_destroy(&hi);windowc_destroy(&ci);
 }
 /* Full screen reads the same owner frame at the full height, for either
  * player and every controller family: HOME alone is the Close role. */
 const enum input_category families[]={INPUT_CAT_NUNCHUK,INPUT_CAT_CLASSIC_CONTROLLER,INPUT_CAT_GAMECUBE};
 for(size_t k=0;k<sizeof families/sizeof families[0];k++)for(unsigned player=0;player<2;player++) {
  struct input_player_frame full={.connected=true,.category=families[k]};
  struct container_input in;
  container_menu_read_player_owned(&in,player,&full,0,0,640,480);
  assert(!in.close);
  full.pressed[IB_HOME]=true;
  container_menu_read_player_owned(&in,player,&full,0,0,640,480);
  if(!in.close)fprintf(stderr,"FAIL full screen: HOME is not the Close role (player %u)\n",player);
  assert(in.close&&!in.pick&&!in.split&&!in.drop&&!in.quick_move&&!in.page&&!in.previous);
  full.pressed[IB_HOME]=false;full.down[IB_HOME]=true; /* held: no second close */
  container_menu_read_player_owned(&in,player,&full,0,0,640,480);
  assert(!in.close);
 }
 /* Plain play is unchanged: HOME opens the Pause. */
 struct client_session s={.visible_window=-1};
 struct input_player_frame f={.connected=true};f.pressed[IB_HOME]=true;
 assert(local_pause_home_opens(&s,&f));
 f.connected=false;assert(!local_pause_home_opens(&s,&f));
 assert(!local_pause_home_opens(&s,NULL));
 /* The creative picker keeps HOME as its own Close (unchanged). */
 f.connected=true;s.menu_host.mode=LOCAL_MENU_CREATIVE;assert(!local_pause_home_opens(&s,&f));
 puts("PASS HOME with a menu up (chest, inventory, workbench, manual grid; slot contents, chest also with a cursor stack): same requests and items as that menu's Close, no Pause; the next HOME opens the Game menu; the other player's routed menu and items untouched; full-height owner frame: HOME is Close");
}

int main(void) {
 recover_mode(LOCAL_MENU_CONTAINER);recover_mode(LOCAL_MENU_RECIPES);recover_mode(LOCAL_MENU_MANUAL);assert(back_cues==3);
 test_physical_neutral();
 test_attachment_transition_frame();
 test_collapsed_resume();
	test_recovery_last_input_wins();
	test_recovery_unmoved_blank_sprite_resumes();
	test_device_wording_and_owner_glyphs();
	test_home_with_menu_open();
 puts("PASS owned recovery: retained items, cursors, menu focus and generations; held reconnect inert; no gameplay/window sends");return 0;
}
