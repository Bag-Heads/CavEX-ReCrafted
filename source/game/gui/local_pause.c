/* Copyright (c) 2026 CaveWii contributors. GPL-3.0-or-later. */
#include <stdio.h>
#include "local_pause.h"
#include "menu_header.h"
#include "../../graphics/gui_util.h"
#include "../../graphics/gfx_settings.h"
#include "../../platform/gfx.h"
#include "../../platform/input_inventory.h"
#include "../../platform/input_owner.h"
#include "../../platform/menu_sound.h"
#include "../../platform/texture.h"
#include "../../platform/time.h"
#include "../client_session.h"
#include "../game_state.h"
#include "screen.h"
#include "screen_achievements.h"
#include "screen_statistics.h"
#include "screen_stats_save.h"
#include "hud_survival_row.h"
#include "r20_paint.h"
#include "../achievements/achievements.h"
static int pause_rows(const struct local_pause* p) {
 return p&&p->page==LOCAL_PAUSE_MENU?LOCAL_PAUSE_MENU_ROWS:2;
}
static const char* pause_label(const struct local_pause* p,int row) {
 if(p->page==LOCAL_PAUSE_HOST_CONFIRM)return row?"Save and quit":"Back";
 if(p->page==LOCAL_PAUSE_OPTIONS)return row?"Back":screen_options_split_label();
 if(!row)return "Back to game";
 if(row==1)return "Achievements";
 if(row==2)return "Options...";
 /* STATS-SCREEN: Beta's gui.stats, the last action, right of Achievements */
 if(row==LOCAL_PAUSE_ROW_STATISTICS)return "Statistics";
 if(p->exit_failed)return p->host?"Retry save and quit":"Retry leave";
 return p->host?"Save and quit":"Leave game";
}
void local_pause_reset(struct local_pause* p) {
 if(!p)return;
 /* UI card 06 r2: an owner options page dropped with the pause still saves
  * the volume its player moved (never left for the world's teardown). */
 if(p->open&&p->page==LOCAL_PAUSE_OWNER_OPTIONS)screen_owner_options_close(p->host?0:1);
 /* UI card 07: a picker dropped with the pause frees its list, preview and
  * faces at once (nothing in it was ever saved without Use). */
 if(p->open&&p->page==LOCAL_PAUSE_OWNER_SKINS) {
  screen_skins_owner_close(p->host?0:1);screen_owner_options_close(p->host?0:1);
 }
 /* UI-HANDSON 3: the pack list dropped with the pause (never mid-switch for
  * long: an armed switch is simply not run). */
 if(p->open&&p->page==LOCAL_PAUSE_OWNER_PACKS) {
  screen_packs_pane_close();screen_owner_options_close(p->host?0:1);
 }
 *p=(struct local_pause){0};
}
/* UI card 07 r2: the owner's picker closed and freed now (its controller is
 * gone, or the world goes); the pause goes back to My options' Skins row.
 * Nothing in the picker was ever saved without Use. */
void local_pause_drop_skins(struct local_pause* p) {
 /* UI-HANDSON 3: the pack list goes the same way (controller lost, world
  * going): closed now, back on Game options' cell. */
 if(p&&p->open&&p->page==LOCAL_PAUSE_OWNER_PACKS) {
  screen_packs_pane_close();screen_owner_options_resume_packs(p->host?0:1);
  p->page=LOCAL_PAUSE_OWNER_OPTIONS;return;
 }
 if(!p||!p->open||p->page!=LOCAL_PAUSE_OWNER_SKINS)return;
 screen_skins_owner_close(p->host?0:1);screen_owner_options_resume_skins(p->host?0:1);
 p->page=LOCAL_PAUSE_OWNER_OPTIONS;
}
void local_pause_world_teardown(struct local_pause* p,int owner) {
 local_pause_drop_skins(p);
 if(owner>=0)screen_skins_owner_teardown((unsigned)owner);
}
bool local_pause_open(struct local_pause* p,bool host) {
 if(!p||p->open)return false;
 /* UI card 07: a pause cleared without local_pause_reset (a session reset
  * assigns it) may have left this owner's picker open: free it now. */
 screen_skins_owner_close(host?0:1);
 *p=(struct local_pause){.open=true,.host=host,.pointer_target=-1,.focus={.initialized=true}};
 audio_menu_event(MENU_SOUND_SECTION,time_get());return true;
}
bool local_pause_active(const struct local_pause* p) { return p&&p->open; }
/* HOME-PAUSE-CONTAINER: HOME opens the owner's Pause only from plain play.
 * While any of the owner's menus is up (container, recipes, manual grid,
 * sign, creative picker) the menu is drawn over the Pause, so a Pause opened
 * then was invisible yet took every later input. The press stays with the
 * menu, as on the full screen, and every menu reads it as its Close/Cancel
 * (HOME-CLOSE-MENU: containers, recipes and the manual grid through
 * container_menu_read_player_owned; the sign and the creative picker
 * themselves). The next HOME, menu gone, opens the Pause. */
bool local_pause_home_opens(const struct client_session* owner,const struct input_player_frame* f) {
 return owner&&f&&f->connected&&f->pressed[IB_HOME]&&!local_menu_host_active(owner);
}
/* UI card 10: the exit confirmation's geometry (local_pause.h). */
void local_pause_confirm_layout(int x,int y,int w,int h,struct menu_confirm_layout* out) {
 if(!out)return;
 if(pause_lock_full(w,h)) {menu_confirm_layout(MENU_PANE_FULL,x,y,w,h,out);return;}
 struct menu_confirm_layout l={0};
 struct gutil_button_bounds hs=pause_lock_hint_safe(x,y,w,h);
 int pw=MENU_CONFIRM_PANEL_W,bw=MENU_CONFIRM_BUTTON_UNITS*GFX_GUI_SCALE,pad=8;
 if(pw>hs.width)pw=hs.width;
 l.pane=MENU_PANE_TOP;l.text_size=8*GFX_GUI_SCALE;
 l.view=(struct menu_rect){x,y,w,h};
 l.safe=(struct menu_rect){hs.x,hs.y,hs.width,hs.height};
 l.hints=(struct menu_rect){hs.x,hs.y+hs.height-MENU_CONFIRM_HINT_BAND_H,hs.width,MENU_CONFIRM_HINT_BAND_H};
 l.panel=(struct menu_rect){x+(w-pw)/2,y+MENU_SAFE_OUTER_Y,pw,104};
 l.title=(struct menu_rect){l.panel.x+pad,l.panel.y+pad,pw-2*pad,20};
 l.subject=(struct menu_rect){l.panel.x+pad+10,l.title.y+20+6,pw-2*(pad+10),l.text_size};
 /* One text line fits above the buttons: the consequence shares it. */
 l.consequence=l.subject;
 l.buttons[0]=(struct menu_rect){l.panel.x+pad,l.panel.y+l.panel.h-pad-28,bw,28};
 l.buttons[1]=(struct menu_rect){l.panel.x+pw-pad-bw,l.buttons[0].y,bw,28};
 *out=l;
}
/* The confirmation as a composition: action 0 = the safe answer ("Back", the
 * RIGHT button), action 1 = "Save and quit" (left) -- the row numbers the
 * update logic has always used, on card 01's rectangles. */
static void confirm_compose(struct menu_composition* c,int x,int y,int w,int h) {
 struct menu_confirm_layout l;local_pause_confirm_layout(x,y,w,h,&l);
 menu_composition_begin(c,MENU_SCREEN_PAUSE,x,y,w,h);
 menu_composition_window(c,l.panel.x,l.panel.y,l.panel.w,l.panel.h);
 menu_composition_action(c,l.buttons[1].x,l.buttons[1].y,l.buttons[1].w,l.buttons[1].h);
 menu_composition_action(c,l.buttons[0].x,l.buttons[0].y,l.buttons[0].w,l.buttons[0].h);
 menu_composition_seal(c);
}
/* The pane this owner's Pause is drawn in: the host is Player 1 (top pane),
 * a guest Player 2 (bottom pane). Full screen ignores it. */
static enum menu_pane pause_pane(const struct local_pause* p) {
 return p->host?MENU_PANE_TOP:MENU_PANE_BOTTOM;
}
void local_pause_compose(struct menu_composition* c,int x,int y,int w,int h,int notice,int rows) {
 local_pause_compose_pane(c,x,y,w,h,notice,rows,MENU_PANE_TOP);
}
void local_pause_compose_pane(struct menu_composition* c,int x,int y,int w,int h,int notice,int rows,enum menu_pane pane) {
 /* UI card 10: the Pause menu on the locked picture's geometry
  * (local_pause.h; STATS-SCREEN: five actions, the last is Statistics). Two
  * rows = the Options page, unchanged here (card 06). */
 if(rows==LOCAL_PAUSE_MENU_ROWS) {
  pause_lock_compose_stats_pane(c,x,y,w,h,rows,notice,gutil_font_width("Game menu",
   pause_lock_full(w,h)?PAUSE_LOCK_FULL_TITLE:PAUSE_LOCK_SPLIT_TITLE),pane);
  return;
 }
 menu_composition_begin(c,MENU_SCREEN_PAUSE,x,y,w,h);
 if(c->layout==MENU_SCREEN_FULL) {
  menu_composition_window(c,x+(w-360)/2,y+44,360,rows>2?284+(rows-3)*48:268);
  menu_composition_header(c,x+(w-360)/2+12,y+56,336,40);
 } else {
  int pw=w>=854?720:576;
  menu_composition_window(c,x+(w-pw)/2,y+12,pw,216);
  menu_composition_header(c,x+(w-pw)/2+16,y+12,pw-32,24);
 }
 for(int k=0;k<rows;k++) {
  struct menu_rect r;
  if(c->layout==MENU_SCREEN_FULL)r=menu_pause_row(c,k);
  else if(rows==4) {
   int pw=w>=854?720:576,bw=(pw-44)/2;
   r=(struct menu_rect){x+(w-pw)/2+16+(k%2)*(bw+12),y+68+(k/2)*52,bw,44};
  } else r=(struct menu_rect){x+(w-288)/2,y+68+k*52,288,44};
  menu_composition_action(c,r.x,r.y,r.w,r.h);
 }
 menu_composition_header_notice(c,notice,gutil_font_width("Game menu",16));menu_composition_seal(c);
}
static void select_row(struct local_pause* p,int n,int rows) {
 if(n<0||n>=rows||n==p->selected)return;
 p->selected=n;audio_menu_event(MENU_SOUND_FOCUS,time_get());
}
static enum local_pause_result go_back(struct local_pause* p) {
 if(p->exit_pending)return LOCAL_PAUSE_NONE;
 if(p->page==LOCAL_PAUSE_OPTIONS) {
  if(screen_options_split_off_phase()!=SCREEN_SPLIT_OFF_IDLE)return LOCAL_PAUSE_NONE;
  p->page=LOCAL_PAUSE_MENU;p->selected=2;p->exit_failed=false;
  p->focus=(struct gutil_menu_focus){.initialized=true};
  p->selection_origin=GUTIL_MENU_ORIGIN_DEFAULT;
  audio_menu_event(MENU_SOUND_BACK,time_get());return LOCAL_PAUSE_NONE;
 }
 if(p->page==LOCAL_PAUSE_HOST_CONFIRM) {
  p->page=LOCAL_PAUSE_MENU;p->selected=3;p->exit_failed=false;
  audio_menu_event(MENU_SOUND_BACK,time_get());return LOCAL_PAUSE_NONE;
 }
 p->open=false;audio_menu_event(MENU_SOUND_BACK,time_get());return LOCAL_PAUSE_BACK;
}
static void guest_stats_saved(void* user, enum stats_exit_result result) {
 struct client_session* s = user;
 if(result == STATS_EXIT_BACK) return;
 if(result == STATS_EXIT_WITHOUT_SAVE) achievements_request_rescue(1);
 if(client_session_request_local_leave(s)) { s->pause.exit_pending = true; s->pause.exit_failed = false; }
 else s->pause.exit_failed = true;
}
static enum local_pause_result activate(struct local_pause* p,struct client_session* s) {
 if(p->exit_pending)return LOCAL_PAUSE_NONE;
 if(p->page==LOCAL_PAUSE_OPTIONS) {
  if(p->selected==1)return go_back(p);
  struct split_live_status live=screen_options_split_live_status();
  if(live.pending)return LOCAL_PAUSE_NONE;
  if(screen_options_split_set(!live.live)) {
   p->split_off_presented=screen_options_split_off_phase()!=SCREEN_SPLIT_OFF_IDLE;
   if(p->split_off_presented) {
    p->selected=0;p->focus=(struct gutil_menu_focus){0};
    p->modal_origin=GUTIL_MENU_ORIGIN_DEFAULT;
   }
   audio_menu_event(MENU_SOUND_SECTION,time_get());
  }
  return LOCAL_PAUSE_NONE;
 }
 if(p->page==LOCAL_PAUSE_HOST_CONFIRM) {
  if(!p->selected)return go_back(p);
  p->exit_pending=true;p->exit_failed=false;return LOCAL_PAUSE_HOST_EXIT;
 }
 if(!p->selected)return go_back(p);
 if(p->selected==1) {
  /* main opens host=true only for player 0; guest=false only for player 1.
   * The child shares that explicit owner and never changes the global screen. */
  unsigned owner=p->host?0:1;
  screen_achievements_open(screen_achievements_owner(owner),owner);
  p->page=LOCAL_PAUSE_ACHIEVEMENTS;return LOCAL_PAUSE_NONE;
 }
 if(p->selected==LOCAL_PAUSE_ROW_STATISTICS) {
  /* STATS-SCREEN: the owner's own counters, in the owner's own pane. */
  unsigned owner=p->host?0:1;
  screen_statistics_open(screen_statistics_owner(owner),owner);
  p->page=LOCAL_PAUSE_STATISTICS;return LOCAL_PAUSE_NONE;
 }
 if(p->selected==2) {
  /* UI card 06: each player opens their OWN options in their own pane. */
  screen_owner_options_open(p->host?0:1);
  p->page=LOCAL_PAUSE_OWNER_OPTIONS;p->exit_failed=false;
  audio_menu_event(MENU_SOUND_SECTION,time_get());return LOCAL_PAUSE_NONE;
 }
 if(p->host) {
  p->page=LOCAL_PAUSE_HOST_CONFIRM;p->selected=0;p->exit_failed=false;
  audio_menu_event(MENU_SOUND_SECTION,time_get());return LOCAL_PAUSE_NONE;
 }
 if(s) screen_stats_save_open(1, 2u, guest_stats_saved, s);
 else p->exit_failed=true;
 return LOCAL_PAUSE_NONE;
}
static struct menu_rect split_modal_panel(int w,int h) {
 int pw=w-168;if(pw>472)pw=472;if(pw<360)pw=360;
 int ph=h>=480?220:180;
 return (struct menu_rect){(w-pw)/2,(h-ph)/2,pw,ph};
}
static struct menu_rect split_modal_button(int w,int h,int index) {
 struct menu_rect p=split_modal_panel(w,h);int gap=28;
 int bw=(p.w-gap*3)/2,bh=h>=480?44:32;
 return (struct menu_rect){p.x+gap+index*(bw+gap),p.y+p.h-bh-24,bw,bh};
}
static bool frame_active(const struct input_player_frame* f) {
 if(!f)return false;
 for(int b=0;b<IB_COUNT;b++)if(f->down[b]||f->pressed[b]||f->released[b])return true;
 return false;
}
static bool split_modal_update(struct local_pause* p,
 const struct input_player_frame* f,int w,int h) {
 enum screen_options_split_off_phase phase=screen_options_split_off_phase();
 if(phase==SCREEN_SPLIT_OFF_IDLE) {
  if(p->split_off_presented) {
   p->split_off_presented=false;p->selected=0;
   p->focus=(struct gutil_menu_focus){.initialized=true};
   p->modal_origin=GUTIL_MENU_ORIGIN_DEFAULT;
  }
  return false;
 }
 p->split_off_presented=true;
 bool actionable=phase==SCREEN_SPLIT_OFF_CONFIRM
  ||phase==SCREEN_SPLIT_OFF_LEAVE_FAILED
  ||phase==SCREEN_SPLIT_OFF_REQUEST_FAILED;
 if(!actionable)return true;
 int first=phase==SCREEN_SPLIT_OFF_CONFIRM?0:1;
 if(first==1)p->selected=1;
 bool direction=f->pressed[IB_GUI_UP]||f->pressed[IB_GUI_DOWN]
  ||f->pressed[IB_GUI_LEFT]||f->pressed[IB_GUI_RIGHT];
 bool pointer_owns=gutil_menu_pointer_focus(&p->focus,p->pointer_available,
  p->pointer_x,p->pointer_y,direction);
 p->pointer_target=-1;
 if(p->pointer_available)for(int k=first;k<2;k++) {
  struct menu_rect r=split_modal_button(w,h,k);
  struct gutil_button_bounds b={r.x,r.y,r.w,r.h};
  if(gutil_button_hit(&b,p->pointer_x,p->pointer_y)) {
   p->pointer_target=k;
   if(pointer_owns) {select_row(p,k,2);p->modal_origin=GUTIL_MENU_ORIGIN_POINTER;}
   break;
  }
 }
 if(phase==SCREEN_SPLIT_OFF_CONFIRM&&direction) {
  select_row(p,(f->pressed[IB_GUI_RIGHT]||f->pressed[IB_GUI_DOWN])?1:0,2);
  p->modal_origin=GUTIL_MENU_ORIGIN_DIRECTIONAL;
 }
 bool click=f->pressed[IB_GUI_CLICK];
 struct gutil_menu_decision d=gutil_menu_activate_decide(
  (struct gutil_menu_activate_state){
   .pressed=click,.navigated=direction,.pointer_valid=p->pointer_available,
   .selection_origin=p->modal_origin,.hovered=p->pointer_target,
   .hovered_enabled=p->pointer_target>=first,.selected=p->selected,
   .selected_enabled=p->selected>=first,
   /* Turn off ends Player 2's session: destructive (R-D) and a destructive
    * confirmation (Astra D2-destructive ruling B). */
   .selected_destructive=phase==SCREEN_SPLIT_OFF_CONFIRM&&p->selected==1,
   .destructive_dialog=phase==SCREEN_SPLIT_OFF_CONFIRM});
 p->selected=d.selected;p->modal_origin=d.selection_origin;
 if(d.action==GUTIL_MENU_ACTIVATE) {
  if(d.target>=first&&d.target<2) {
   p->selected=d.target;
   if(phase==SCREEN_SPLIT_OFF_CONFIRM) {
    if(d.target==0)screen_options_split_off_cancel();
    else screen_options_split_off_confirm(&gstate.players[1]);
   } else (void)screen_options_split_off_retry(&gstate.players[1]);
   audio_menu_event(MENU_SOUND_SELECT,time_get());
  }
  return true;
 }
 if(phase==SCREEN_SPLIT_OFF_CONFIRM&&(f->pressed[IB_HOME]
   ||f->pressed[IB_GUI_CLICK_ALT]||f->pressed[IB_INVENTORY])) {
  screen_options_split_off_cancel();p->selected=0;
  audio_menu_event(MENU_SOUND_BACK,time_get());
 }
 return true;
}
/* UIINTEG-FIX1(b): a sub-page that runs its own update (Achievements, the
 * player's own Options) returns before the settle_page check below, so on
 * the way back page == settle_page and the reset would be skipped. The page
 * we return to starts unsettled, and the pointer state cached before the
 * sub-page is stale (the Remote may have been lowered there): clear it, so
 * the return frame draws no old cursor and the next frame is not taken for a
 * pointer loss that eats its D-pad / Select. */
static void return_unsettled(struct local_pause* p) {
 p->settle=(struct gutil_settle){0};p->settle_page=p->page;
 p->pointer_available=false;p->pointer_target=-1;
}
enum local_pause_result local_pause_update(struct local_pause* p,struct client_session* s,
 const struct input_player_frame* f,int x,int y,int w,int h) {
 /* UI card 07 r2: a frame without a controller closes the owner's picker. */
 /* UI-HANDSON 3: while the "Loading textures..." box is up the switch runs
  * on its own clock, with or without a controller frame. */
 if(p&&p->open&&p->page==LOCAL_PAUSE_OWNER_PACKS&&screen_packs_pane_switching()) {
  (void)screen_packs_pane_update(f,x,y,w,h);return LOCAL_PAUSE_NONE;
 }
 if(p&&p->open&&(!f||!f->connected))local_pause_drop_skins(p);
 if(!p||!p->open||!f||!f->connected)return LOCAL_PAUSE_NONE;
 if(p->page==LOCAL_PAUSE_ACHIEVEMENTS) {
  /* Input pixels use main's screen-space pane; painting uses its pane-local
   * projection. Preserve the caller's frame and translate only pixel IR. */
  struct input_player_frame child=*f;
  if(!child.pointer_normalized) {child.pointer_x-=x;child.pointer_y-=y;}
  enum achievements_action action=screen_achievements_update_owned(
   screen_achievements_owner(p->host?0:1),&child,0,0,w,h);
  if(action==ACHIEVEMENTS_RESUME) {
   p->open=false;audio_menu_event(MENU_SOUND_BACK,time_get());return LOCAL_PAUSE_BACK;
  }
  if(action==ACHIEVEMENTS_BACK) {
   p->page=LOCAL_PAUSE_MENU;p->selected=1;
   p->focus=(struct gutil_menu_focus){.initialized=true};
   p->selection_origin=GUTIL_MENU_ORIGIN_DEFAULT;
   return_unsettled(p);
  }
  return LOCAL_PAUSE_NONE;
 }
 if(p->page==LOCAL_PAUSE_STATISTICS) {
  /* As Achievements: screen-space pane for input pixels, pane-local paint. */
  struct input_player_frame child=*f;
  if(!child.pointer_normalized) {child.pointer_x-=x;child.pointer_y-=y;}
  enum statistics_action action=screen_statistics_update_owned(
   screen_statistics_owner(p->host?0:1),&child,0,0,w,h);
  if(action==STATISTICS_RESUME) {
   p->open=false;audio_menu_event(MENU_SOUND_BACK,time_get());return LOCAL_PAUSE_BACK;
  }
  if(action==STATISTICS_BACK) {
   p->page=LOCAL_PAUSE_MENU;p->selected=LOCAL_PAUSE_ROW_STATISTICS;
   p->focus=(struct gutil_menu_focus){.initialized=true};
   p->selection_origin=GUTIL_MENU_ORIGIN_DEFAULT;
   return_unsettled(p);
  }
  return LOCAL_PAUSE_NONE;
 }
 if(p->page==LOCAL_PAUSE_OWNER_SKINS) {
  /* r2: a picker already closed under the pause (forced) -> My options. */
  if(!screen_skins_owner_active(p->host?0:1)){local_pause_drop_skins(p);return LOCAL_PAUSE_NONE;}
  if(screen_skins_owner_update(p->host?0:1,f,x,y,w,h)==SKINS_OWNER_STAY)return LOCAL_PAUSE_NONE;
  screen_skins_owner_close(p->host?0:1);screen_owner_options_resume_skins(p->host?0:1);
  p->page=LOCAL_PAUSE_OWNER_OPTIONS;audio_menu_event(MENU_SOUND_BACK,time_get());
  return LOCAL_PAUSE_NONE;
 }
 if(p->page==LOCAL_PAUSE_OWNER_PACKS) {
  if(!screen_packs_pane_active()){local_pause_drop_skins(p);return LOCAL_PAUSE_NONE;}
  if(screen_packs_pane_update(f,x,y,w,h)==PACKS_PANE_STAY)return LOCAL_PAUSE_NONE;
  screen_packs_pane_close();screen_owner_options_resume_packs(p->host?0:1);
  p->page=LOCAL_PAUSE_OWNER_OPTIONS;
  return LOCAL_PAUSE_NONE;
 }
 if(p->page==LOCAL_PAUSE_OWNER_OPTIONS) {
  enum owner_options_result r=screen_owner_options_update(p->host?0:1,f,x,y,w,h);
  if(r==OWNER_OPTIONS_STAY)return LOCAL_PAUSE_NONE;
  if(r==OWNER_OPTIONS_PACKS) {
   /* UI-HANDSON 3: Player 1's pack list in this pane; Game options stays
    * open underneath and gets the focus back on its cell. */
   if(p->host&&screen_packs_pane_open()) {
    p->page=LOCAL_PAUSE_OWNER_PACKS;audio_menu_event(MENU_SOUND_SECTION,time_get());
   }
   return LOCAL_PAUSE_NONE;
  }
  if(r==OWNER_OPTIONS_SKINS) {
   /* UI card 07: the owner's own picker in this pane; the options page
    * stays open underneath and gets the focus back on its Skins row. */
   if(screen_skins_owner_open(p->host?0:1)) {
    p->page=LOCAL_PAUSE_OWNER_SKINS;audio_menu_event(MENU_SOUND_SECTION,time_get());
   }
   return LOCAL_PAUSE_NONE;
  }
  screen_owner_options_close(p->host?0:1);
  /* Done -> the Game menu's Options row. Player 1's Split-screen row -> the
   * existing host page with its confirmed turn-off flow. */
  p->page=r==OWNER_OPTIONS_SPLIT&&p->host?LOCAL_PAUSE_OPTIONS:LOCAL_PAUSE_MENU;
  p->selected=p->page==LOCAL_PAUSE_MENU?2:0;
  p->focus=(struct gutil_menu_focus){.initialized=true};
  p->selection_origin=GUTIL_MENU_ORIGIN_DEFAULT;
  return_unsettled(p);
  audio_menu_event(p->page==LOCAL_PAUSE_MENU?MENU_SOUND_BACK:MENU_SOUND_SECTION,time_get());
  return LOCAL_PAUSE_NONE;
 }
 if(!p->host&&p->exit_pending&&s) {
  if(s->local_phase==CLIENT_GUEST_FAILED) {p->exit_pending=false;p->exit_failed=true;p->selected=3;}
 }
 (void)pause_badge_observe(&p->badge,pause_badge_category(f),time_get());
 /* r3: one settle state per owner; a page starts unsettled. */
 if(p->settle_page!=p->page) {p->settle=(struct gutil_settle){0};p->settle_page=p->page;}
 int rows=pause_rows(p);
 struct menu_composition c;
 if(p->page==LOCAL_PAUSE_HOST_CONFIRM)confirm_compose(&c,0,0,w,h);
 else local_pause_compose_pane(&c,0,0,w,h,0,rows,pause_pane(p));
 p->pointer_target=-1;
 float px,py,a;p->pointer_available=input_owner_pointer(f,x,y,w,h,&px,&py,&a);
 if(p->pointer_available) {p->pointer_x=px;p->pointer_y=py;p->pointer_angle=a;}
 if(p->page==LOCAL_PAUSE_OPTIONS) {
  if(screen_options_split_off_rearm_step(frame_active(f)))return LOCAL_PAUSE_NONE;
  if(split_modal_update(p,f,w,h))return LOCAL_PAUSE_NONE;
 }
 /* UI card 10 r3 (Sol R-UI10b P1-1/P1-2): the menu page and the exit card
  * follow the shared settled-pointer rule (gutil_settled_activate). The
  * Options page keeps its own rule below (card 06). The frame the pointer is
  * lost ignores the D-pad and Select and puts the highlight back on the safe
  * row: "Back to game" / "Back" (row 0 on both pages). */
 bool settled_page=p->page!=LOCAL_PAUSE_OPTIONS;
 bool lost=settled_page&&gutil_settle_lost(&p->settle,p->pointer_available);
 bool direction=!lost&&(f->pressed[IB_GUI_UP]||f->pressed[IB_GUI_DOWN]||f->pressed[IB_GUI_LEFT]||f->pressed[IB_GUI_RIGHT]);
 bool pointer_owns=gutil_menu_pointer_focus(&p->focus,p->pointer_available,px,py,direction);
 if(p->pointer_available) {
  for(int k=0;k<rows;k++) {
   struct gutil_button_bounds b={c.actions[k].x,c.actions[k].y,c.actions[k].w,c.actions[k].h};
   if(gutil_button_hit(&b,p->pointer_x,p->pointer_y)) {
    p->pointer_target=k;
    if(pointer_owns&&!p->exit_pending) {
     select_row(p,k,rows);p->selection_origin=GUTIL_MENU_ORIGIN_POINTER;
    }
    break;
   }
  }
 }
 if(p->exit_pending)return LOCAL_PAUSE_NONE;
 bool grid=p->page==LOCAL_PAUSE_MENU&&h<480;
 bool menu=p->page==LOCAL_PAUSE_MENU;
 if(direction) {
  if(menu) {
   /* STATS-SCREEN: the D-pad over the drawn Game menu (pause_lock_stats_nav):
    * Up / Down first, then Left / Right, as before. */
   bool full=pause_lock_full(w,h);
   if(f->pressed[IB_GUI_UP])select_row(p,pause_lock_stats_nav(full,rows,p->selected,0,-1),rows);
   if(f->pressed[IB_GUI_DOWN])select_row(p,pause_lock_stats_nav(full,rows,p->selected,0,1),rows);
   if(f->pressed[IB_GUI_LEFT])select_row(p,pause_lock_stats_nav(full,rows,p->selected,-1,0),rows);
   if(f->pressed[IB_GUI_RIGHT])select_row(p,pause_lock_stats_nav(full,rows,p->selected,1,0),rows);
  } else {
   if(f->pressed[IB_GUI_UP])select_row(p,p->selected-1,rows);
   if(f->pressed[IB_GUI_DOWN])select_row(p,p->selected+1,rows);
  }
  if(p->page==LOCAL_PAUSE_HOST_CONFIRM) {
   /* The two answers sit side by side: "Save and quit" (row 1) left,
    * "Back" (row 0, the safe answer) right. */
   if(f->pressed[IB_GUI_LEFT])select_row(p,1,rows);
   if(f->pressed[IB_GUI_RIGHT])select_row(p,0,rows);
  }
  if(f->pressed[IB_GUI_UP]||f->pressed[IB_GUI_DOWN]||grid||menu
    ||p->page==LOCAL_PAUSE_HOST_CONFIRM)
   p->selection_origin=GUTIL_MENU_ORIGIN_DIRECTIONAL;
 }
 bool click=f->pressed[IB_GUI_CLICK];
 if(settled_page) {
  /* Pointer on screen: Select acts only on the row the pointer has rested
   * on for a full frame, on a fresh press -- never on the D-pad's row and
   * never from blank space, the card or the hint row. Pointer off screen:
   * D-pad + Select; "Save and quit" on the exit card ends the session (and
   * Player 2's with it), so it also needs its own fresh press. A frame that
   * moved the highlight does not also activate (R-B, as before). Since
   * UI card 06 the guest's Options cell is a real cell (its own page). */
  bool can_hover=p->pointer_target>=0&&p->pointer_target<rows;
  int focus=p->selected;
  int target=gutil_settled_activate(&p->settle,p->pointer_available,
   can_hover?p->pointer_target:GUTIL_SETTLE_NONE,&focus,click&&!direction,
   click||f->down[IB_GUI_CLICK],0,p->page==LOCAL_PAUSE_HOST_CONFIRM?1u<<1:0u);
  if(focus>=0&&focus<rows)p->selected=focus;
  if(lost)p->selection_origin=GUTIL_MENU_ORIGIN_DEFAULT;
  if(target>=0&&target<rows) {p->selected=target;return activate(p,s);}
 } else {
  struct gutil_menu_decision d=gutil_menu_activate_decide(
   (struct gutil_menu_activate_state){
    .pressed=click,.navigated=direction,.pointer_valid=p->pointer_available,
    .selection_origin=p->selection_origin,.hovered=p->pointer_target,
    .hovered_enabled=p->pointer_target>=0&&p->pointer_target<rows,
    .selected=p->selected,.selected_enabled=p->selected>=0&&p->selected<rows});
  if(d.action==GUTIL_MENU_FOCUS_ONLY)select_row(p,d.selected,rows);
  else p->selected=d.selected;
  p->selection_origin=d.selection_origin;
  if(d.action==GUTIL_MENU_ACTIVATE) {
   p->selected=d.target;return activate(p,s);
  }
 }
 if(click)return LOCAL_PAUSE_NONE;
 /* IB_INVENTORY is the CLOSE role (Remote 1 / Classic X / GameCube Y). This
  * screen used to IGNORE it, so the one button the rest of the UI closes with
  * did nothing in the only menu a split guest can open -- Astra menu review
  * 2026-09-19 MUST item 8, settled by the maintainer the same day: "Close =
  * Back / Resume, consistently; quitting only through the named menu row."
  * go_back() is the same Back the host confirmation page uses, so Close steps
  * back one page there rather than confirming anything, and the exit_pending
  * guard above keeps it inert while a save is in flight. */
 if(f->pressed[IB_HOME]||f->pressed[IB_GUI_CLICK_ALT]||f->pressed[IB_INVENTORY])
  return go_back(p);
 return LOCAL_PAUSE_NONE;
}
void local_pause_host_exit_settled(struct local_pause* p,bool accepted) {
 if(!p||!p->open||!p->host||!p->exit_pending)return;
 p->exit_pending=false;
 if(accepted) {p->open=false;audio_menu_event(MENU_SOUND_BACK,time_get());}
 else {p->page=LOCAL_PAUSE_MENU;p->selected=3;p->exit_failed=true;}
}
static void panel(const struct menu_rect* r) {
 gfx_texture(false);gutil_texquad_col(r->x-2,r->y-2,0,0,0,0,r->w+4,r->h+4,17,17,17,255);
 gfx_texture(true);gfx_bind_texture(&texture_gui_crafting);
 for(int yy=0;yy<r->h;yy+=32)for(int xx=0;xx<r->w;xx+=32) {
  int w=r->w-xx<32?r->w-xx:32,h=r->h-yy<32?r->h-yy:32;
  gutil_texquad_col(r->x+xx,r->y+yy,150,62,(w+1)/2,(h+1)/2,w,h,255,255,255,255);
 }
 gfx_texture(false);
 gutil_texquad_col(r->x,r->y,0,0,0,0,r->w,3,255,255,255,153);
 gutil_texquad_col(r->x,r->y,0,0,0,0,3,r->h,255,255,255,153);
 gutil_texquad_col(r->x,r->y+r->h-3,0,0,0,0,r->w,3,85,85,85,255);
 gutil_texquad_col(r->x+r->w-3,r->y,0,0,0,0,3,r->h,85,85,85,255);gfx_texture(true);
}
static void button(const struct menu_rect* r,const char* label,bool hover,bool enabled) {
 int half=r->w/GFX_GUI_SCALE/2,ty=hover&&enabled?86:66;uint8_t alpha=enabled?255:150;
 gfx_bind_texture(&texture_gui_widgets);
 gutil_texquad_col(r->x,r->y,0,ty,half,20,r->w/2,r->h,255,255,255,alpha);
 gutil_texquad_col(r->x+r->w/2,r->y,200-half,ty,half,20,r->w/2,r->h,255,255,255,alpha);
 int scale=16,tw=gutil_font_width(label,scale);uint8_t ink=enabled?(hover?255:224):160;
 gutil_text_rgb(r->x+(r->w-tw)/2,r->y+(r->h-scale)/2,label,scale,true,ink,ink,enabled&&hover?224:ink);
}
static const char* pause_status(const struct local_pause* p) {
 if(p->page==LOCAL_PAUSE_OPTIONS)return "Host setting - world continues";
 if(p->exit_pending)return p->host?"World continues - saving...":"World continues - leaving...";
 if(p->exit_failed)return p->host?"World continues - save failed; retry":"World continues - leave failed; retry";
 return "World continues";
}
/* DESIGN-BUILD 11-22 (r20 pause-split): the locked Game menu has no "World
 * continues" line IN A PANE. There its one status line is drawn only while a
 * leave is pending or has failed (those words are unchanged until the wave-2
 * "leaving" card); NULL = nothing to say. Full screen is unchanged. */
static const char* pause_lock_status_text(const struct local_pause* p,bool full) {
 return full||p->exit_pending||p->exit_failed?pause_status(p):NULL;
}
/* UI card 10: the owner's hearts and hotbar at their gameplay places in this
 * pane, over the dim (the pause content never reaches those rows). Full
 * screen only: in a split pane hud_menu_draw_hotbar draws nothing for this
 * display-only bar (SPLITMENU-HUD, maintainer 2026-11-20 late). */
static void pause_hud(unsigned player,int x,int y,int w,int h) {
 if(player>=CLIENT_LOCAL_PLAYERS)return;
 hud_menu_draw_hotbar(&gstate.players[player],w,h,&(struct hud_menu_hotbar){
  .x=x,.y=y,.window=NULL,.hotbar_base=0,.focus=HUD_MENU_FOCUS_HELD,.hide_item=-1});
}
static void pause_pointer(const struct local_pause* p,int x,int y) {
 if(!p->pointer_available)return;
 gfx_bind_texture(&texture_pointer);
 gutil_texquad_rt_any(p->pointer_x+x,p->pointer_y+y,glm_rad(p->pointer_angle),0,0,256,256,48*GFX_GUI_SCALE,48*GFX_GUI_SCALE);
}
/* The locked Pause menu (r10-pause-split-*-hb.png) and its exit confirmation
 * (bA-astra-confirm-leave.png). The Options page keeps its own painter below
 * (card 06). */
/* Wave 2 "leaving" (DESIGN-BUILD 11-22 R2.6; the r20 saving box): a PANE
 * whose owner has answered the exit -- the guest's "Leave game", the host's
 * "Save and quit" -- shows the r20 box in its pane instead of a greyed menu
 * with a status line: strip "Leaving" / "Leaving the game..." for a guest,
 * "Saving" / "Saving your world..." / the power line for the host. No
 * button, no highlight, no hint row (nothing can be chosen); the bar is the
 * busy bar. The box (420x150) sits at pane row b + 11, inside b..b+171. A
 * failed leave returns to the menu with its retry words, as before. */
static ptime_t leaving_since[CLIENT_LOCAL_PLAYERS];
static bool leaving_shown[CLIENT_LOCAL_PLAYERS];
struct gutil_button_bounds local_pause_leaving_box(int x,int y,int w,enum menu_pane pane) {
 return (struct gutil_button_bounds){x+(w-R20_SAVING_W)/2,
  y+menu_pane_base(pane)+11,R20_SAVING_W,R20_SAVING_H};
}
static void render_locked(const struct local_pause* p,unsigned player,
 const struct input_player_frame* f,int x,int y,int w,int h) {
 gfx_blending(MODE_BLEND);gfx_texture(false);gutil_texquad_col(x,y,0,0,0,0,w,h,0,0,0,180);gfx_texture(true);
 bool full=pause_lock_full(w,h);
 if(player<CLIENT_LOCAL_PLAYERS) {
  if(!p->exit_pending||full)leaving_shown[player]=false;
  else {
   if(!leaving_shown[player]) {leaving_shown[player]=true;leaving_since[player]=time_get();}
   struct gutil_button_bounds box=local_pause_leaving_box(x,y,w,pause_pane(p));
   r20_saving_box(box.x,box.y,p->host?"Saving":"Leaving",
    p->host?STATS_SAVING_LINE:"Leaving the game...",p->host?STATS_SAVING_NOTE:NULL,
    -1.0F,(int)time_diff_ms(leaving_since[player],time_get()));
   pause_pointer(p,x,y);
   return;
  }
 }
 if(p->page==LOCAL_PAUSE_HOST_CONFIRM) {
  struct menu_confirm_layout l;local_pause_confirm_layout(x,y,w,h,&l);
  struct gutil_button_bounds panel={l.panel.x,l.panel.y,l.panel.w,l.panel.h};
  struct gutil_button_bounds strip={l.title.x,l.title.y,l.title.w,l.title.h};
  gutil_light_card(&panel);gutil_title_strip(&strip,"Save and quit?");
  const char* line=gstate.players[1].local_player?"Player 2 leaves the game too."
   :"You go back to the title screen.";
  if(full) {
   gutil_text_rgb(l.subject.x,l.subject.y,"The world is saved first.",l.text_size,false,GUTIL_INK_RGB);
   gutil_text_rgb(l.consequence.x,l.consequence.y,line,l.text_size,false,GUTIL_INK_RGB);
  } else gutil_text_rgb(l.subject.x,l.subject.y,line,l.text_size,false,GUTIL_INK_RGB);
  for(int k=0;k<2;k++) {
   /* row 0 = "Back" on the right button, row 1 = "Save and quit" left */
   struct menu_rect r=l.buttons[1-k];
   struct gutil_button_bounds b={r.x,r.y,r.w,r.h};
   gutil_menu_row_draw(&b,pause_label(p,k),!p->exit_pending,p->selected==k);
  }
 } else {
  int rows=pause_rows(p);
  /* r2 (R-UI10a P2-4): the notice is the light-card toast in the height
   * the picture leaves -- the 18 px title band of a pane (the legacy header
   * strip needs 24 and drew nothing), one 32 px line full screen. */
  enum menu_pane pane=pause_pane(p);
  struct menu_composition c;local_pause_compose_pane(&c,x,y,w,h,
   gutil_connection_toast_width(player,true,true,PAUSE_LOCK_SPLIT_NOTICE_H),rows,pane);
  int ts=full?PAUSE_LOCK_FULL_TITLE:PAUSE_LOCK_SPLIT_TITLE;
  /* STATS-SCREEN: a pane's three rows leave no free line, so its one status
   * line (a failed leave) is drawn in the title's place. */
  const char* state=pause_lock_status_text(p,full);
  if(full||!state)gutil_text(pause_lock_title_x(x,w,gutil_font_width("Game menu",ts)),
   pause_lock_title_y_pane(y,w,h,pane),"Game menu",ts,true);
  for(int k=0;k<rows;k++) {
   struct gutil_button_bounds b={c.actions[k].x,c.actions[k].y,c.actions[k].w,c.actions[k].h};
   gutil_menu_row_draw(&b,pause_label(p,k),!p->exit_pending,p->selected==k);
  }
  enum input_category cat=f?f->category:INPUT_CAT_NONE;
  pause_lock_badge_draw(pause_lock_badge_pane(x,y,w,h,pane),
   controller_picture_of((struct input_device){0},cat),
   full?NULL:player?"P2":"P1",pause_badge_glow(&p->badge,time_get()));
  struct menu_rect st=pause_lock_stats_status_pane(x,y,w,h,pane);
  if(state)gutil_text(x+(w-gutil_font_width(state,st.h))/2,st.y,state,st.h,true);
  if(c.notice_in_header)(void)gutil_connection_toast(player,true,true,c.notice.x,c.notice.y,c.notice.w,c.notice.h);
  else {
   struct menu_rect badge=pause_lock_badge_pane(x,y,w,h,pane);int side=gutil_hint_row_margin(w);
   (void)gutil_connection_toast(player,true,true,x+side,y+MENU_SAFE_OUTER_Y,badge.x-8-(x+side),GUTIL_TOAST_LINE_H);
  }
 }
 pause_hud(player,x,y,w,h);
 struct gutil_hint_row row;
 bool confirm=p->page==LOCAL_PAUSE_HOST_CONFIRM;
 /* No owner frame (no controller bound to this pane yet): no hint row, as
  * before -- never another pad's glyphs. */
 /* r20: the Game menu's row follows its pane (hint style B rows); the
  * exit card keeps the shared rectangle until its wave-2 card. */
 if(f&&(confirm?pause_lock_hints(f,x,y,w,h,IB_INVENTORY,"Back",&row)
  :pause_lock_hints_pane(f,x,y,w,h,pause_pane(p),IB_HOME,"Close",&row)))
  gutil_hint_row_draw(&row);
 pause_pointer(p,x,y);
}
void local_pause_render(const struct local_pause* p,unsigned player,const struct input_player_frame* f,int x,int y,int w,int h) {
 if(!p||!p->open||w<=0||h<=0)return;
 if(p->page==LOCAL_PAUSE_ACHIEVEMENTS) {
  screen_achievements_render_owned(screen_achievements_owner(player),f,x,y,w,h);
  return;
 }
 if(p->page==LOCAL_PAUSE_STATISTICS) {
  screen_statistics_render_owned(screen_statistics_owner(player),f,x,y,w,h);
  return;
 }
 if(p->page==LOCAL_PAUSE_OWNER_OPTIONS) {
  /* UI card 06 page (its own locked layout), ahead of card 10's locked
   * Pause render so the owner page is never drawn as the Game menu. */
  gfx_blending(MODE_BLEND);gfx_texture(false);gutil_texquad_col(x,y,0,0,0,0,w,h,0,0,0,180);gfx_texture(true);
  screen_owner_options_render(player,f,x,y,w,h);
  return;
 }
 if(p->page==LOCAL_PAUSE_OWNER_PACKS) {
  /* UI-HANDSON 3: the pack list (the box over both panes is main's). */
  screen_packs_pane_render(f,x,y,w,h);
  return;
 }
 if(p->page==LOCAL_PAUSE_OWNER_SKINS) {
  /* UI card 07 picker, ahead of card 10's locked Pause render so the
   * Skins page is never drawn as the Game menu. */
  screen_skins_owner_render(p->host?0:1,f,x,y,w,h);
  return;
 }
 if(p->page!=LOCAL_PAUSE_OPTIONS) {render_locked(p,player,f,x,y,w,h);return;}
 gfx_blending(MODE_BLEND);gfx_texture(false);gutil_texquad_col(x,y,0,0,0,0,w,h,0,0,0,180);gfx_texture(true);
 int rows=pause_rows(p);
 struct menu_composition c;local_pause_compose(&c,x,y,w,h,gutil_connection_notice_width(player,true,true),rows);
 bool full=c.layout==MENU_SCREEN_FULL;if(!full)panel(&c.window);
 struct menu_rect head=full?c.header:menu_composition_header_content(&c);
 const char* title=p->page==LOCAL_PAUSE_HOST_CONFIRM?"Exit game?"
  :p->page==LOCAL_PAUSE_OPTIONS?"Options":"Game menu";
 int ts=full?26:16,tx=full?head.x+(head.w-gutil_font_width(title,ts))/2:head.x;
 if(full)gutil_text(tx,head.y+(head.h-ts)/2,title,ts,true);
 else gutil_text_rgb(tx,head.y+(head.h-ts)/2,title,ts,false,GUTIL_INK_RGB);
 for(int k=0;k<rows;k++)button(&c.actions[k],pause_label(p,k),p->selected==k,
  !p->exit_pending);
 struct menu_rect st=full?menu_pause_status(&c,rows)
  :(struct menu_rect){x,y+176,w,20};
 enum input_category cat=f?f->category:INPUT_CAT_NONE;const char* name=controller_family_name(cat);
 enum controller_picture pic=controller_picture_of((struct input_device){0},cat);
 if(full) {
  /* Picture + name centred as ONE group (maintainer 10-31): the old fixed
   * offsets left the pair off-centre for short or long family names. */
  int pw=gutil_controller_picture_width(pic,64),nw=gutil_font_width(name,14);
  int gx=st.x+(st.w-(pw+8+nw))/2;
  gutil_controller_picture(gx,st.y,pw,64,pic);
  gutil_text(gx+pw+8,st.y+25,name,14,true);
 } else {
  /* Approved split status: a 20 px text-only controller-name row, no
   * picture (menus.html:80/85/901, Astra ui1). */
  (void)pic;
 }
 const char* state=pause_status(p);
 if(full) gutil_text_rgb(x+(w-gutil_font_width(state,14))/2,st.y+26,state,14,false,GUTIL_INK_RGB);
 else {
  /* split: the hint row's strip (pane 196-224) takes the old second line,
   * so the state joins the controller name on the one 20 px status line. */
  char line[96];snprintf(line,sizeof line,"%s - %s",name,state);
  gutil_text_rgb(st.x+(st.w-gutil_font_width(line,14))/2,st.y+3,line,14,false,GUTIL_INK_RGB);
 }
 if(f) {
  /* The centred hint row (controller UI redesign 10-31, A1 helper). */
  static const struct gutil_hint_item items[]={
   {{IB_GUI_UP},1,"Move",0,false},{{IB_GUI_CLICK},1,"Select",1,false},
   {{IB_HOME},1,"Resume",2,true}};
  struct gutil_hint_row row;
  if(gutil_hint_row_layout(f,x,y,w,h,!full,GUTIL_HINT_ALIGN_CENTRE,items,3,&row))
   gutil_hint_row_draw(&row);
 }
 if(c.notice_in_header)gutil_connection_notices_in_header(player,true,c.notice.x,c.notice.y,c.notice.w,c.notice.h);
 /* gutil_connection_notices takes the EXPANDED rectangle (x-8,y-8,w+16,h+16),
  * the same adapter screen_render2D_notices applies; passing the bare
  * (24,8) x 28 rect left 12 px and suppressed the card (Astra ui1). */
 else gutil_connection_notices(player,true,c.notice.x-8,c.notice.y-8,c.notice.w+16,c.notice.h+16);
 enum screen_options_split_off_phase phase=screen_options_split_off_phase();
 if(p->page==LOCAL_PAUSE_OPTIONS&&phase!=SCREEN_SPLIT_OFF_IDLE) {
  gfx_blending(MODE_BLEND);gfx_texture(false);gutil_texquad_col(x,y,0,0,0,0,w,h,0,0,0,180);gfx_texture(true);
  struct menu_rect modal=split_modal_panel(w,h);modal.x+=x;modal.y+=y;panel(&modal);
  const char* body="Player 2 will leave the local session.";
  if(phase==SCREEN_SPLIT_OFF_LEAVE_PENDING)body="Waiting for Player 2 to leave...";
  else if(phase==SCREEN_SPLIT_OFF_LEAVE_FAILED)body="Player 2 could not leave. Retry to continue.";
  else if(phase==SCREEN_SPLIT_OFF_REQUEST_PENDING)body="Player 2 left. Turning split-screen off...";
  else if(phase==SCREEN_SPLIT_OFF_REQUEST_FAILED)body="Player 2 left. The server did not confirm Off.";
  int title_size=h>=480?23:18,body_size=h>=480?15:14;
  gutil_text_rgb(modal.x+24,modal.y+20,"Turn off split-screen?",title_size,false,GUTIL_INK_RGB);
  gutil_text_rgb(modal.x+24,modal.y+58,body,body_size,false,GUTIL_INK_RGB);
  if(phase==SCREEN_SPLIT_OFF_CONFIRM)for(int k=0;k<2;k++) {
   struct menu_rect r=split_modal_button(w,h,k);r.x+=x;r.y+=y;
   button(&r,k?"Turn off":"Keep on",p->selected==k,true);
  } else if(phase==SCREEN_SPLIT_OFF_LEAVE_FAILED
    ||phase==SCREEN_SPLIT_OFF_REQUEST_FAILED) {
   struct menu_rect r=split_modal_button(w,h,1);r.x+=x;r.y+=y;
   button(&r,phase==SCREEN_SPLIT_OFF_LEAVE_FAILED?"Retry leave":"Retry turn off",true,true);
  }
 }
 if(p->pointer_available) {
  gfx_bind_texture(&texture_pointer);
  gutil_texquad_rt_any(p->pointer_x+x,p->pointer_y+y,glm_rad(p->pointer_angle),0,0,256,256,48*GFX_GUI_SCALE,48*GFX_GUI_SCALE);
 }
}
