/* Copyright (c) 2026 CaveWii contributors. GPL-3.0-or-later. */
#include "local_menu_host.h"
#include "../../graphics/gui_util.h"
#include "../client_session.h"
#include "../game_state.h"
#include "../achievements/game_event.h"
#include "container_compact.h"
#include "recipe_browser.h"
#include "../../platform/menu_sound.h"
#include "../../platform/time.h"
#include "../../platform/input_owner.h"
#include "../../platform/input_inventory.h"
#include "../../platform/input_glyph.h"
#include "../../platform/gfx.h"
#include "../../graphics/gfx_settings.h"
#include "hud_survival_row.h" /* UI card 10: hearts/hotbar on the controller card */

static bool recipe_window(const struct window_container* wc) {
 return wc&&((wc->type==WINDOW_TYPE_INVENTORY&&wc->slot_count==INVENTORY_SIZE)
  ||(wc->type==WINDOW_TYPE_WORKBENCH&&wc->slot_count==CRAFTING_SIZE));
}
static unsigned grid(const struct window_container* wc) { return wc->type==WINDOW_TYPE_INVENTORY?2:3; }
/* UI card 13: the personal inventory and the crafting table open as the
 * crafting STATION (recipe_browser.h) in the owner's pane. */
static bool open_recipes(struct client_session* s,struct window_container* wc,uint8_t window,int width,int height) {
 struct inventory* inv=windowc_get_latest(s->windows[WINDOWC_INVENTORY]);
 /* SPLITINV-R12 r2: player 1 (host, menu_host.player 0) owns the UPPER
  * pane, whose top is the TV top edge (DESIGN-LOCK line 6 margins) */
 if(!recipe_station_open_pane(&s->recipes,window,wc,inventory_get_hotbar(inv),width,height,
  s->menu_host.player==0?RECIPE_STATION_PANE_UPPER:RECIPE_STATION_PANE_LOWER))return false;
 s->recipes.active=true;s->menu_host.mode=LOCAL_MENU_RECIPES;return true;
}
void local_menu_host_reset(struct client_session* s) {
 if(!s)return;
 if(local_menu_host_active(s))input_menu_page_cancel(s->menu_host.player);
 struct local_menu_host old=s->menu_host;
 s->menu_host=(struct local_menu_host){.player=old.player,.recovery=old.recovery,
  .inventory_open=old.inventory_open,
  .recovery_focus=old.recovery_focus,.recovery_pointer=old.recovery_pointer,
  .recovery_x=old.recovery_x,.recovery_y=old.recovery_y,.recovery_angle=old.recovery_angle,
  .recovery_settle=old.recovery_settle};
 s->container.active=s->recipes.active=s->manual_grid.active=false;
 s->recipes.station.open=false; /* UI card 13: a forced close frees the station now */
}
bool local_menu_host_active(const struct client_session* s) { return s&&s->menu_host.mode!=LOCAL_MENU_NONE; }
void local_menu_host_inventory_opened(struct client_session* s, unsigned player) {
	/* Beta RetroMCP GuiInventory.java:13 awards at construction, once per
	 * logical open, not on compact/full presentation changes or containers.
	 * Beta has no creative picker: do not award there
	 * (nor its creative inventory route). ACH-1 MP choice (b): local only. */
	if(!s || player >= CLIENT_LOCAL_PLAYERS || gstate.remote_session
	   || gstate.config_creative || !s->achievement_epoch)
		return;
	if(s->menu_host.inventory_open) return;
	s->menu_host.inventory_open=true;
	game_event_emit(&(struct game_event){.kind = GE_INVENTORY_OPENED,
		.authority = GE_AUTH_CLIENT,
		.who = {.slot = player, .generation = s->achievement_epoch}});
}
void local_menu_host_inventory_closed(struct client_session* s) {
 if(s)s->menu_host.inventory_open=false;
}
static void retire_hidden_inventory(struct client_session* s) {
 /* RETURN_INGAME resets compact menus even when no global screen changes.
  * Retire at the next GUI frame/open. Full-screen reset and main's reverse
  * conversion already select screen_inventory before they reopen the host. */
 if(!local_menu_host_active(s)&&s->current_screen!=&screen_inventory)
  local_menu_host_inventory_closed(s);
}
bool local_menu_host_open(struct client_session* s,unsigned player,uint8_t window,int width,int height) {
 if(!s||player>=CLIENT_LOCAL_PLAYERS||width<640||height<240||height>=480
  ||!s->windows[window]||!s->windows[WINDOWC_INVENTORY])return false;
 retire_hidden_inventory(s);
 struct window_container* wc=s->windows[window];
 if(wc->type==WINDOW_TYPE_SIGN&&wc->slot_count==SIGN_OSK_SIZE) {
  if(s->sign.window_identity!=wc||s->sign.local_generation!=s->local_generation||s->sign.closed)
   if(!sign_editor_open(s,window))return false;
  local_menu_host_inventory_closed(s);
  local_menu_host_reset(s);
  s->container.width=width;s->container.height=height;
  s->menu_host.mode=LOCAL_MENU_SIGN;s->menu_host.player=(uint8_t)player;
  s->menu_host.window=window;s->menu_host.window_identity=wc;
  return true;
 }
 struct inventory* inv=windowc_get_latest(s->windows[WINDOWC_INVENTORY]);
 struct container_compact compact;
 /* DESIGN-BUILD 11-22: player 1 (host) owns the UPPER pane, as the station */
 if(!container_compact_open_pane(&compact,wc->type,wc->slot_count,inventory_get_hotbar(inv),width,height,
  player==0?CONTAINER_COMPACT_PANE_UPPER:CONTAINER_COMPACT_PANE_LOWER))return false;
 if(window!=WINDOWC_INVENTORY||wc->type!=WINDOW_TYPE_INVENTORY)
  local_menu_host_inventory_closed(s);
 local_menu_host_reset(s);s->container=compact;s->container.menu.sort_owner=s;
 input_menu_page_cancel(player);
 s->menu_host.mode=LOCAL_MENU_CONTAINER;s->menu_host.player=(uint8_t)player;
 s->menu_host.window=window;s->menu_host.window_identity=wc;
 if(recipe_window(wc))open_recipes(s,wc,window,width,height);
 if(window==WINDOWC_INVENTORY && wc->type==WINDOW_TYPE_INVENTORY)
  local_menu_host_inventory_opened(s,player);
 return true;
}
bool local_menu_host_open_creative(struct client_session* s,unsigned player,int width,int height) {
 if(!s||player>=CLIENT_LOCAL_PLAYERS||width<640||height<240||height>=480
  ||!creative_picker_access())return false; /* UI card 14: local creative only */
 local_menu_host_reset(s);
 creative_picker_open(&s->menu_host.picker,s,player,width,height);
 s->container.width=width;s->container.height=height;
 s->menu_host.mode=LOCAL_MENU_CREATIVE;s->menu_host.player=(uint8_t)player;
 s->menu_host.split_owned=true;
 return true;
}
static bool update_recipes(struct client_session* s,struct window_container* wc,
 const struct container_input* in,const struct container_glyphs* glyphs,float dt,container_send_fn send,void* user) {
 struct recipe_browser* b=&s->recipes;
 enum recipe_station_result r=recipe_station_step(b,s,s->menu_host.player,wc,in,glyphs,dt,send,user);
 if(r==RECIPE_STATION_CLOSED) {
  b->station.open=b->active=false;
  local_menu_host_inventory_closed(s);local_menu_host_reset(s);return true;
 }
 if(r==RECIPE_STATION_MANUAL) {
  /* No grid is on screen in a split pane: the Manual Grid is the route to
   * the REAL 2x2 / 3x3 slots, for both stations (ordinary window clicks). */
  manual_grid_open(&s->manual_grid,s,grid(wc),s->container.width,s->container.height);
  s->manual_grid.owner_index=s->menu_host.player;b->active=false;s->menu_host.mode=LOCAL_MENU_MANUAL;
  audio_menu_event(MENU_SOUND_SECTION,time_get());
 }
 return false;
}
bool local_menu_host_update(struct client_session* s,const struct container_input* in,
 const struct container_glyphs* glyphs,float dt,container_send_fn send,void* user) {
 if(!s||!in||!glyphs||!send||!local_menu_host_active(s)||s->menu_host.mode==LOCAL_MENU_SIGN||s->menu_host.mode==LOCAL_MENU_CREATIVE)return false;
 struct window_container* wc=s->windows[s->menu_host.window];
 if(!wc||wc!=s->menu_host.window_identity||wc->type!=s->container.type||wc->slot_count!=s->container.main_base+36){local_menu_host_inventory_closed(s);local_menu_host_reset(s);return false;}
 s->container.menu.sort_owner=s;
 /* Consume recovery before paging, recipe wrapping, or slot actions. Each
  * presentation clears its suspension with neutral input on reconnection. */
 bool was_suspended=s->menu_host.mode==LOCAL_MENU_RECIPES?s->recipes.suspended:
  s->menu_host.mode==LOCAL_MENU_MANUAL?s->manual_grid.menu.suspended:s->container.menu.suspended;
 struct container_input neutral={.suspended=in->suspended||s->local_reply_failed};
 if(neutral.suspended||was_suspended)in=&neutral;
 switch(s->menu_host.mode) {
 case LOCAL_MENU_CONTAINER:
  if(container_compact_step(&s->container,wc,s->menu_host.window,in,dt,send,user)){local_menu_host_inventory_closed(s);local_menu_host_reset(s);return true;}
  break;
 case LOCAL_MENU_RECIPES:return update_recipes(s,wc,in,glyphs,dt,send,user);
 case LOCAL_MENU_MANUAL:
  if(manual_grid_step(&s->manual_grid,wc,s->menu_host.window,in,glyphs,dt,send,user)) {
   s->recipes.active=true;s->recipes.details=false;s->menu_host.mode=LOCAL_MENU_RECIPES;
   s->recipes.station.settle=(struct gutil_settle){0}; /* back from a sub-page: unsettled */
   audio_menu_event(MENU_SOUND_BACK,time_get());
  }
  break;
 case LOCAL_MENU_CREATIVE:case LOCAL_MENU_SIGN:case LOCAL_MENU_NONE:break;
 }
 return false;
}
/* The local (split pane) card, from the same strings the render shows. */
MENU_ONE_COPY static bool local_recovery_card(struct local_menu_host* host,
 const struct input_player_frame* frame,struct controller_recovery_card* card) {
 /* wave 2: controller_recovery_card words the split instruction itself
  * (controller_reconnect_words, the locked "Press 1 and 2 on the Wii
  * Remote."); nothing is overridden here any more */
 return controller_recovery_card(&host->recovery,frame?frame->category:INPUT_CAT_NUNCHUK,true,card);
}
/* UI card 10: Resume's hit rectangle is the locked card's drawn button
 * (local_pause.h, recovery_lock_layout), centred where the earlier card's
 * button was. */
static struct gutil_button_bounds recovery_button(struct local_menu_host* host,
 const struct input_player_frame* frame,int width,int height) {
 struct controller_recovery_card card;struct recovery_lock_layout l;
 if(!local_recovery_card(host,frame,&card))return (struct gutil_button_bounds){0,0,0,0};
 recovery_lock_layout_in(0,0,width,height,true,host->player>0,&card,true,frame?frame->glyphs[IB_GUI_CLICK]:-1,&l);
 return l.button;
}
#ifdef PLATFORM_WII
static bool recovery_category_playable(enum input_category category) {
 return category==INPUT_CAT_NUNCHUK||category==INPUT_CAT_CLASSIC_CONTROLLER
  ||category==INPUT_CAT_GAMECUBE;
}
#endif
bool local_menu_host_recovery_frame(struct client_session* s,unsigned player,
 const struct input_player_frame* frame,int x,int y,int width,int height) {
 if(!s||player>=CLIENT_LOCAL_PLAYERS||width<=0||height<=0)return false;
 struct input_player_frame missing={0};
 if(!frame)frame=&missing;
 struct local_menu_host* host=&s->menu_host;host->player=(uint8_t)player;
 struct controller_recovery_input in={.paused=true}; /* local modal never pauses the world */
 struct controller_recovery next;struct input_device device;
 const struct input_device_status* status=input_player_device(player,&device)
  ?input_inventory_device(input_devices(),device):NULL;
 if(status) {
  in.present=status->observed.connected&&status->published.connected
   &&(status->observed.category==INPUT_CAT_NUNCHUK||status->observed.category==INPUT_CAT_CLASSIC_CONTROLLER||status->observed.category==INPUT_CAT_GAMECUBE)
   &&(status->published.category==INPUT_CAT_NUNCHUK||status->published.category==INPUT_CAT_CLASSIC_CONTROLLER||status->published.category==INPUT_CAT_GAMECUBE);
  in.neutral=status->armed;
  in.reason=status->observed.connected?CONTROLLER_EVENT_ATTACHMENT_MISSING:CONTROLLER_EVENT_DISCONNECTED;
 } else {
#ifdef PLATFORM_WII
  in.present=in.neutral=frame->connected&&recovery_category_playable(frame->category);
  in.reason=frame->connected?CONTROLLER_EVENT_ATTACHMENT_MISSING:CONTROLLER_EVENT_DISCONNECTED;
#else
  /* PC keyboard owners have no hardware inventory and carry INPUT_CAT_NONE. */
  in.present=in.neutral=frame->connected;
  in.reason=CONTROLLER_EVENT_DISCONNECTED;
#endif
 }
 /* A replacement channel can already be published as connected. Its
  * claim press disarms input; require Resume even if the old channel's
  * loss and the replacement claim occurred in the same input poll. */
 if(in.present&&!in.neutral&&host->recovery.phase==CONTROLLER_RECOVERY_NONE)
  host->recovery.phase=CONTROLLER_RECOVERY_NEUTRAL;
 bool gated=host->recovery.phase!=CONTROLLER_RECOVERY_NONE;
 host->recovery_pointer=input_owner_pointer(frame,x,y,width,height,
  &host->recovery_x,&host->recovery_y,&host->recovery_angle);
 /* UI card 10 r3 (Sol R-UI10b P1-3): Resume follows the shared
  * settled-pointer rule, with this owner's own state. Pointer on screen:
  * only with the pointer resting on the drawn Resume for a full frame and a
  * fresh Select; anywhere else in the pane Select does nothing. Pointer off
  * screen (Remote lowered, Classic, GameCube): Select resumes. The loss frame
  * never resumes; a frame with a direction press does not either (R-B). */
 bool resume=false;
 if(gated&&frame->connected&&host->recovery.phase==CONTROLLER_RECOVERY_READY) {
  bool direction=frame->pressed[IB_GUI_UP]||frame->pressed[IB_GUI_DOWN]
   ||frame->pressed[IB_GUI_LEFT]||frame->pressed[IB_GUI_RIGHT];
  struct gutil_button_bounds button=recovery_button(host,frame,width,height);
  int hovered=host->recovery_pointer&&gutil_button_hit(&button,
   host->recovery_x,host->recovery_y)?0:GUTIL_SETTLE_NONE;
  int focus=0;
  resume=gutil_settled_activate(&host->recovery_settle,host->recovery_pointer,
   hovered,&focus,frame->pressed[IB_GUI_CLICK]&&!direction,
   frame->pressed[IB_GUI_CLICK]||frame->down[IB_GUI_CLICK],0,0u)==0;
 } else {
  /* Zeroed on every frame before READY, so READY is entered unsettled. */
  host->recovery_settle=(struct gutil_settle){0};
 }
 host->recovery_origin=GUTIL_MENU_ORIGIN_DEFAULT;
 host->recovery_focus=(struct gutil_menu_focus){.initialized=true};
 in.resume=resume;
 enum controller_recovery_action action=controller_recovery_step(&host->recovery,in,&next);
 controller_recovery_commit(&host->recovery,&next,action,true);
 if(action==CONTROLLER_RECOVERY_ACT_DISMISS) {
  audio_menu_event(MENU_SOUND_BACK,time_get());host->recovery_focus=(struct gutil_menu_focus){.initialized=true};
  host->recovery_origin=GUTIL_MENU_ORIGIN_DEFAULT;
 }
 gated|=host->recovery.phase!=CONTROLLER_RECOVERY_NONE;
 /* UI card 07 r2: the recovery card owns this player's input; an open skin
  * picker under the pause is closed and freed, not left waiting. */
 if(gated)local_pause_drop_skins(&s->pause);
 if(gated)for(int button=0;button<IB_COUNT;button++)
  if(frame->down[button]||frame->pressed[button]||frame->released[button])
   input_player_block(player,(enum input_button)button);
 return gated;
}
bool local_menu_host_frame(struct client_session* s,unsigned player,
 const struct input_player_frame* frame,int x,int y,int width,int height,float dt,
 container_send_fn send,void* user) {
 if(!s||!send||player>=CLIENT_LOCAL_PLAYERS)return false;
 retire_hidden_inventory(s);
 bool consumed=local_menu_host_active(s);
 if(!frame)return consumed;
 if(consumed&&s->menu_host.mode!=LOCAL_MENU_CREATIVE) {
  uint8_t w=s->menu_host.window;
  bool visible=s->visible_window==w||(w==WINDOWC_INVENTORY&&s->visible_window<0);
  if(!visible||s->windows[w]!=s->menu_host.window_identity){local_menu_host_inventory_closed(s);local_menu_host_reset(s);}
 }
 if(local_menu_host_recovery_frame(s,player,frame,x,y,width,height)){
  /* UI card 14: a lost controller forgets the picker's settled pointer. */
  if(s->menu_host.mode==LOCAL_MENU_CREATIVE)creative_picker_suspend(&s->menu_host.picker);
  input_menu_page_cancel(player);return true;
 }
 if(!local_menu_host_active(s)) {
  int desired=s->visible_window;
  /* brief 07 C: the guest's GAMEPLAY OPEN, same role split as the host's. */
  if(desired<0&&frame->connected&&!s->local_reply_failed&&frame->pressed[screen_ingame_action_role[SCREEN_INGAME_ACT_OPEN_INVENTORY]]) {
   if(creative_picker_access())return local_menu_host_open_creative(s,player,width,height);
   desired=WINDOWC_INVENTORY;
  }
  if(desired>=0&&desired<=UINT8_MAX&&local_menu_host_open(s,player,(uint8_t)desired,width,height)){s->menu_host.split_owned=true;return true;}
  return consumed;
 }
 if(s->menu_host.mode==LOCAL_MENU_CREATIVE) {
  if(!s->local_reply_failed) {
   /* UI card 14: the Inventory tab is inside the picker (the real window 0). */
   if(creative_picker_update(&s->menu_host.picker,frame,x,y,width,height,dt,send,user)
     ==CREATIVE_PICKER_CLOSE)local_menu_host_reset(s);
  }
  return true;
 }
 if(s->menu_host.mode==LOCAL_MENU_SIGN) {
  uint8_t closing=s->menu_host.window;
  if(sign_editor_update(s,player,frame,x,y,width,height,dt,send,user)) {
   local_menu_host_reset(s);if(s->visible_window==closing)s->visible_window=-1;
  }
  return true;
 }
 struct container_input input;
 container_menu_read_player_owned(&input,player,frame,x,y,width,height);
 struct container_glyphs glyphs;container_compact_player_glyphs(&glyphs,frame);
 uint8_t closing=s->menu_host.window;
 if(local_menu_host_update(s,&input,&glyphs,dt,send,user)&&s->visible_window==closing)s->visible_window=-1;
 return true;
}
static void render_notices(struct client_session* s,struct window_container* wc) {
 unsigned player=s->menu_host.player;
 if(s->menu_host.mode==LOCAL_MENU_RECIPES||s->menu_host.mode==LOCAL_MENU_MANUAL) {
  gutil_connection_notices_mini(player,true,(s->container.width-640)/2+24,
   (s->container.height-240)/2,592,16);
 } else {
  struct gutil_button_bounds r;
  container_compact_notice_bounds(&s->container,wc,gutil_connection_notice_width(player,true,true),&r);
  gutil_connection_notices_in_header(player,true,r.x,r.y,r.width,r.height);
 }
}
void local_menu_host_render(struct client_session* s,const struct container_glyphs* glyphs) {
 if(!s||!glyphs||!local_menu_host_active(s))return;
 if(s->menu_host.mode==LOCAL_MENU_CREATIVE) {
  creative_picker_render(&s->menu_host.picker,s->menu_host.player,s->container.width,s->container.height);
  gutil_connection_notices_mini(s->menu_host.player,true,(s->container.width-640)/2+24,
   (s->container.height-240)/2,592,16);
  return;
 }
 struct window_container* wc=s->windows[s->menu_host.window];if(!wc||wc!=s->menu_host.window_identity)return;
 if(s->menu_host.mode==LOCAL_MENU_SIGN) {
  struct input_player_frame frame;input_prompt_frame(s->menu_host.player,&frame);
  sign_editor_render(s,s->menu_host.player,&frame,s->container.width,s->container.height);return;
 }
 switch(s->menu_host.mode) {
 case LOCAL_MENU_CONTAINER:container_compact_render(&s->container,wc,0,0,glyphs);break;
 case LOCAL_MENU_RECIPES:recipe_station_render(&s->recipes,s,wc,glyphs);break;
 case LOCAL_MENU_MANUAL:manual_grid_render(&s->manual_grid,wc,0,0,glyphs);break;
 case LOCAL_MENU_CREATIVE:case LOCAL_MENU_SIGN:case LOCAL_MENU_NONE:break;
 }
 render_notices(s,wc);
}

const char* local_menu_host_reconnect_hint(enum input_category category) {
 return controller_reconnect_words(category,true);
}

/* UI card 10: the locked controller card in the affected pane only
 * (bC-astra-lost-split-hb.png): it names the player and says the other one
 * can keep playing. SPLITHUD-S r2 (maintainer 2026-11-20 late, "in split
 * they should only hide in menus"): the card owns its split pane like a
 * menu, so that pane shows NO hearts and NO hotbar under it (the 11-19
 * "one hotbar" rule that kept them here is full screen only). This card is
 * drawn only with two views (main.c), so it is always a split pane. */
void local_menu_host_recovery_render(struct client_session* s,
 const struct input_player_frame* frame,int width,int height) {
 if(!s||width<640||height<240)return;
 struct local_menu_host* host=&s->menu_host;struct controller_recovery_card card;
 if(!local_recovery_card(host,frame,&card))return;
 bool ready=host->recovery.phase==CONTROLLER_RECOVERY_READY;
 int glyph=frame?frame->glyphs[IB_GUI_CLICK]:-1;
 struct recovery_lock_layout l;
 recovery_lock_layout_in(0,0,width,height,true,host->player>0,&card,ready,glyph,&l); /* player 2 = the lower pane */
 gfx_blending(MODE_BLEND);
 gfx_texture(false);
 gutil_texquad_col(0,0,0,0,0,0,width,height,0,0,0,153);
 gfx_texture(true);
 if(!screen_ingame_split_play_pane(height))hud_menu_draw_owned(s,width,height);
 /* r3: the ONE highlight shows what Select would act on -- Resume, unless
  * the pointer is in the pane and somewhere else. */
 bool focus=ready&&(!host->recovery_pointer
  ||gutil_button_hit(&l.button,host->recovery_x,host->recovery_y));
 unsigned player=host->player<CLIENT_LOCAL_PLAYERS?host->player:0;
 char other[40];snprintf(other,sizeof other,"Player %u can keep playing.",player?1u:2u);
 recovery_lock_draw(&l,&card,player,other,card.detail,focus);
 struct gutil_hint_row row;
 if(ready&&recovery_lock_hint(frame,0,0,width,height,&row))gutil_hint_row_draw(&row);
 else if(host->recovery.phase==CONTROLLER_RECOVERY_LOST
   &&host->recovery.reason==CONTROLLER_EVENT_DISCONNECTED
   &&recovery_lock_lost_hint(frame?frame->category:INPUT_CAT_NUNCHUK,0,0,width,height,&row))
  gutil_hint_row_draw(&row);
 if(host->recovery_pointer) {
  gfx_bind_texture(&texture_pointer);
  gutil_texquad_rt_any(host->recovery_x,host->recovery_y,glm_rad(host->recovery_angle),0,0,256,256,48,48);
 }
}
