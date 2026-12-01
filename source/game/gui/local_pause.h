/* Copyright (c) 2026 CaveWii contributors. GPL-3.0-or-later. */
#ifndef LOCAL_PAUSE_H
#define LOCAL_PAUSE_H
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "../../graphics/gui_util.h"
#include "../../platform/gfx.h"
#include "../../platform/input_owner.h"
#include "../../platform/time.h"
#include "../../platform/controller_events.h"
#include "menu_header.h"
/* UI card 10: the controller badge of the Pause picture. It pulses ONCE when
 * the owner's controller family changes while Pause is open and never on
 * open; no texture, no heap -- one tint by elapsed time. */
struct pause_badge {
 bool seen,pulsing;
 int category;
 ptime_t since;
 unsigned pulses; /* pulses started since open (tests, telemetry) */
};
struct client_session;
struct input_player_frame;
enum local_pause_result { LOCAL_PAUSE_NONE, LOCAL_PAUSE_BACK, LOCAL_PAUSE_HOST_EXIT };
enum local_pause_page {
 LOCAL_PAUSE_MENU,
 LOCAL_PAUSE_OPTIONS,
 LOCAL_PAUSE_HOST_CONFIRM,
 LOCAL_PAUSE_ACHIEVEMENTS,
 /* UI card 06: this player's own Options / Controls pages
  * (screen_owner_options_*). LOCAL_PAUSE_OPTIONS stays the host's
  * Split-screen page, reached from there. */
 LOCAL_PAUSE_OWNER_OPTIONS,
 /* UI card 07: this player's own skin picker (screen_skins_owner_*),
  * reached from LOCAL_PAUSE_OWNER_OPTIONS' Skins row, back to it. */
 LOCAL_PAUSE_OWNER_SKINS,
 /* UI-HANDSON 3: Player 1's texture pack list (screen_packs_pane_*), reached
  * from Game options' "Texture packs..." cell, back to it. */
 LOCAL_PAUSE_OWNER_PACKS,
 /* STATS-SCREEN: this player's own Statistics (screen_statistics_*_owned),
  * reached from the Game menu's Statistics cell, back to it. */
 LOCAL_PAUSE_STATISTICS
};
/* The owner-local Game menu: 0 Back to game, 1 Achievements, 2 Options...,
 * 3 exit, and (STATS-SCREEN) 4 Statistics, drawn right of Achievements. */
#define LOCAL_PAUSE_MENU_ROWS 5
#define LOCAL_PAUSE_ROW_STATISTICS 4
struct local_pause {
 enum local_pause_page page;
 bool open,host,exit_pending,exit_failed,split_off_presented;
 int selected,pointer_target;
 struct gutil_menu_focus focus;
 enum gutil_menu_origin selection_origin;
 enum gutil_menu_origin modal_origin;
 bool pointer_available;
 float pointer_x,pointer_y,pointer_angle;
 struct pause_badge badge; /* UI card 10 */
 /* UI card 10 r3: the settled-pointer rule's state (gutil_settled_activate,
  * gui_util.h) for the menu page and the exit card -- one per owner, zeroed
  * whenever the page changes (settle_page). */
 struct gutil_settle settle;
 enum local_pause_page settle_page;
};
void local_pause_reset(struct local_pause*);
bool local_pause_open(struct local_pause*,bool host);
/* UI card 07 r2, forced closes: _drop_skins closes the owner's skin picker
 * (controller lost) and returns to My options; _world_teardown also frees
 * owner `owner`'s picker (-1: unknown owner) when the world goes. */
void local_pause_drop_skins(struct local_pause*);
void local_pause_world_teardown(struct local_pause*,int owner);
bool local_pause_active(const struct local_pause*);
/* HOME-PAUSE-CONTAINER: true when this frame's HOME press opens the owner-local
 * Pause (main.c's split owner loop and local_pause_frame use this one rule). */
bool local_pause_home_opens(const struct client_session* owner,const struct input_player_frame* f);
void local_pause_compose(struct menu_composition*,int x,int y,int width,int height,int notice_width,int rows);
/* The same for a named pane (DESIGN-BUILD 11-22: the bottom pane's content
 * starts 12 rows under the seam, the top pane's 24 under the screen edge);
 * local_pause_compose is the top pane. Panes are composed in pane-local rows. */
void local_pause_compose_pane(struct menu_composition*,int x,int y,int width,int height,int notice_width,int rows,enum menu_pane pane);
enum local_pause_result local_pause_update(struct local_pause*,struct client_session*,const struct input_player_frame*,int x,int y,int width,int height);
/* HOST_EXIT is intent only. A rejected enqueue retains a visible retry. */
void local_pause_host_exit_settled(struct local_pause*,bool accepted);
void local_pause_render(const struct local_pause*,unsigned player,const struct input_player_frame*,int x,int y,int width,int height);
/* Wave 2 "leaving": the r20 saving box a PANE shows while its owner's exit is
 * pending (420x150, centred, pane row b + 11). */
struct gutil_button_bounds local_pause_leaving_box(int x,int y,int width,enum menu_pane pane);

/* ---- UI card 10: the locked Pause picture (r10-pause-*-hb.png) ------------
 * ONE geometry for the solo Pause (screen_pause.c) and the owner-local Pause
 * (local_pause.c), draw == hit. Pure and static inline like menu_header.h's
 * card 01 helpers, so every narrow test pool that compiles a pause screen
 * gets it. Full screen: a column of 292x38 rows 46 apart from y 115, title at
 * 62, nothing below row 337 but the one status line (344..357) -- the hearts
 * (363) and the hotbar (383) stay where gameplay draws them.
 *
 * DESIGN-BUILD 11-22, split pane (r20-fable-pause-split.png, -p1.png), in the
 * 640 frame centred in the pane, rows from the pane base b (24 under the
 * screen top for the top pane, 12 under the seam for the bottom pane): title
 * "Game menu" 20 px at b+4, centred; a 2x2 grid of 200x40 buttons 8 apart at
 * x 116 / 324, rows b+58 and b+106; the badge (510,b,96,40). No "World
 * continues" line: the one status line (b+154, 14 px) is drawn only while a
 * leave is pending or has failed. The hint row keeps the gameplay strip. */
#define PAUSE_LOCK_FULL_ROW_W 292
#define PAUSE_LOCK_FULL_ROW_H 38
#define PAUSE_LOCK_FULL_ROW_Y 115
#define PAUSE_LOCK_FULL_PITCH 46
#define PAUSE_LOCK_FULL_TITLE_Y 62
#define PAUSE_LOCK_FULL_TITLE 26
#define PAUSE_LOCK_FULL_STATUS_Y 344
/* Split: offsets from the pane base b (pause_lock_base). */
#define PAUSE_LOCK_SPLIT_ROW_W 200
#define PAUSE_LOCK_SPLIT_ROW_H 40
#define PAUSE_LOCK_SPLIT_GAP_X 8
#define PAUSE_LOCK_SPLIT_ROW_Y 58
#define PAUSE_LOCK_SPLIT_PITCH 48
#define PAUSE_LOCK_SPLIT_TITLE_Y 4
#define PAUSE_LOCK_SPLIT_TITLE 20
#define PAUSE_LOCK_SPLIT_STATUS_Y 154
#define PAUSE_LOCK_STATUS_TEXT 14
/* DESIGN-GAPS-2: the solo badge is the picture's box (r10-pause-wii-hb.png,
 * render_astra.py controller(): 64 x 40 at x 606 - 64, y 25); it was 62 x 38
 * at (546,26). */
#define PAUSE_LOCK_BADGE_Y 25
#define PAUSE_LOCK_BADGE_H 40
#define PAUSE_LOCK_BADGE_W_FULL 64
#define PAUSE_LOCK_BADGE_RIGHT 2 /* its right edge, inside the safe area's */
#define PAUSE_LOCK_SPLIT_BADGE_X 510 /* in the 640 frame */
#define PAUSE_LOCK_SPLIT_BADGE_W 96
#define PAUSE_LOCK_SPLIT_BADGE_H 40
#define PAUSE_BADGE_PULSE_MS 600
#define PAUSE_BADGE_GLOW_MAX 200

/* Height of the compact Pause's notice slot: the title band (b+4..b+23). */
#define PAUSE_LOCK_SPLIT_NOTICE_H PAUSE_LOCK_SPLIT_TITLE
static inline bool pause_lock_full(int w,int h) {
 return menu_screen_layout_for(w,h)==MENU_SCREEN_FULL;
}
/* A split pane's first content row b (plan section 0 rule 2): the top pane
 * keeps 24 rows under the screen edge, the bottom pane 12 under the seam.
 * Panes are drawn in pane-LOCAL rows (vy is 0 in both), so the pane is an
 * argument: every pause_lock_* helper below has a _pane form, and the plain
 * form is the top pane (and full screen, where the pane does not matter). */
static inline int pause_lock_base(enum menu_pane pane) {
 return pane==MENU_PANE_BOTTOM?menu_pane_base(MENU_PANE_BOTTOM):menu_pane_base(MENU_PANE_TOP);
}
/* Row k of the Pause menu in the pane at (vx,vy) of size vw x vh. */
static inline struct menu_rect pause_lock_row_pane(int vx,int vy,int vw,int vh,
 enum menu_pane pane,int k) {
 if(k<0)return (struct menu_rect){0,0,0,0};
 if(pause_lock_full(vw,vh))
  return (struct menu_rect){vx+(vw-PAUSE_LOCK_FULL_ROW_W)/2,
   vy+PAUSE_LOCK_FULL_ROW_Y+k*PAUSE_LOCK_FULL_PITCH,
   PAUSE_LOCK_FULL_ROW_W,PAUSE_LOCK_FULL_ROW_H};
 int total=2*PAUSE_LOCK_SPLIT_ROW_W+PAUSE_LOCK_SPLIT_GAP_X;
 return (struct menu_rect){vx+(vw-total)/2
   +(k%2)*(PAUSE_LOCK_SPLIT_ROW_W+PAUSE_LOCK_SPLIT_GAP_X),
  vy+pause_lock_base(pane)+PAUSE_LOCK_SPLIT_ROW_Y+(k/2)*PAUSE_LOCK_SPLIT_PITCH,
  PAUSE_LOCK_SPLIT_ROW_W,PAUSE_LOCK_SPLIT_ROW_H};
}
/* ---- STATS-SCREEN (maintainer 2026-11-28, option B) ----------------------
 * The Game menu with Beta's Statistics button RIGHT OF Achievements
 * (GuiIngameMenu.java:18-19: ids 5 and 6 share one row). `n` actions; the
 * LAST one (n-1) is Statistics, so every older action keeps its index (0 Back
 * to game, 1 Achievements, 2 Options..., [Texture packs...,] exit) for the
 * robots and tests that read it.
 *   full screen  the column of rows 46 apart from y 115, now 308 wide (was
 *     292) so "Achievements" keeps 10 px side margins in its half; row 1 is
 *     two 152 px halves 4 apart: Achievements | Statistics;
  *   split pane   three rows of 38 (the full-screen row height), 8 apart,
 *     from pane row b+42 -- under the badge (b..b+39), which the wide row
 *     would otherwise run into -- to b+171, the pane's last box row:
 *     Back to game (one wide row, 400 px) / Achievements | Statistics /
 *     Options... | exit (200 px halves over 408 px). The one status line (only while a leave is
 *     pending or failed) takes the title's place: there is no free row.
 * pause_lock_stats_nav: the D-pad over that picture. Up / Down walk the old
 * rows (Statistics is entered with Right from Achievements; Down from it goes
 * on down its own side), so a walk that pressed Down N times still lands on
 * the same row. */
#define PAUSE_LOCK_STATS_FULL_ROW_W 308
#define PAUSE_LOCK_STATS_PAIR_GAP 4
#define PAUSE_LOCK_STATS_SPLIT_ROW_Y 42
#define PAUSE_LOCK_STATS_SPLIT_ROW_H 38
#define PAUSE_LOCK_STATS_SPLIT_PITCH 46
#define PAUSE_LOCK_STATS_SPLIT_WIDE_W 400
static inline struct menu_rect pause_lock_stats_row_pane(int vx,int vy,int vw,int vh,
 enum menu_pane pane,int k,int n) {
 if(k<0||k>=n)return (struct menu_rect){0,0,0,0};
 if(pause_lock_full(vw,vh)) {
  int x0=vx+(vw-PAUSE_LOCK_STATS_FULL_ROW_W)/2;
  int half=(PAUSE_LOCK_STATS_FULL_ROW_W-PAUSE_LOCK_STATS_PAIR_GAP)/2;
  int row=k==n-1?1:k,y0=vy+PAUSE_LOCK_FULL_ROW_Y+row*PAUSE_LOCK_FULL_PITCH;
  if(k==n-1)return (struct menu_rect){x0+half+PAUSE_LOCK_STATS_PAIR_GAP,y0,half,PAUSE_LOCK_FULL_ROW_H};
  return (struct menu_rect){x0,y0,k==1?half:PAUSE_LOCK_STATS_FULL_ROW_W,PAUSE_LOCK_FULL_ROW_H};
 }
 int total=2*PAUSE_LOCK_SPLIT_ROW_W+PAUSE_LOCK_SPLIT_GAP_X,x0=vx+(vw-total)/2;
 int top=vy+pause_lock_base(pane)+PAUSE_LOCK_STATS_SPLIT_ROW_Y;
 int col,row;
 /* the wide row is the kit's widest button (gutil_menu_row_draw: 200 units =
  * 400 px, Beta's own button width), centred over the 408 px of the two
  * cells under it */
 if(k==0)return (struct menu_rect){x0+(total-PAUSE_LOCK_STATS_SPLIT_WIDE_W)/2,top,
    PAUSE_LOCK_STATS_SPLIT_WIDE_W,PAUSE_LOCK_STATS_SPLIT_ROW_H};
 if(k==n-1){col=1;row=1;}
 else if(k==1){col=0;row=1;}
 else {col=(k-2)%2;row=2+(k-2)/2;}
 return (struct menu_rect){x0+col*(PAUSE_LOCK_SPLIT_ROW_W+PAUSE_LOCK_SPLIT_GAP_X),
    top+row*PAUSE_LOCK_STATS_SPLIT_PITCH,PAUSE_LOCK_SPLIT_ROW_W,PAUSE_LOCK_STATS_SPLIT_ROW_H};
}
static inline int pause_lock_stats_nav(bool full,int n,int sel,int dx,int dy) {
 int s=n-1;
 if(sel<0||sel>=n||n<3)return sel;
 if(full) {
  if(dy) {
   if(sel==s)return dy<0?0:2<s?2:sel;
   int next=sel+dy;
   return next<0||next>=s?sel:next;
  }
  if(dx>0&&sel==1)return s;
  if(dx<0&&sel==s)return 1;
  return sel;
 }
 /* split: [0] / [1 | s] / [2 | 3] */
 if(dy<0)return sel==1||sel==s?0:sel==2?1:sel==3?s:sel;
 if(dy>0)return sel==0?1:sel==1?(2<s?2:sel):sel==s?(3<s?3:2<s?2:sel):sel;
 if(dx>0)return sel==1?s:sel==2&&3<s?3:sel;
 if(dx<0)return sel==s?1:sel==3?2:sel;
 return sel;
}
/* The one status line of the Statistics layout: full screen as before; in a
 * pane the title's band (14 px text centred in the 20 px title rows). */
static inline struct menu_rect pause_lock_stats_status_pane(int vx,int vy,int vw,int vh,
 enum menu_pane pane) {
 if(pause_lock_full(vw,vh))
  return (struct menu_rect){vx,vy+PAUSE_LOCK_FULL_STATUS_Y,vw,PAUSE_LOCK_STATUS_TEXT};
 return (struct menu_rect){vx,vy+pause_lock_base(pane)+PAUSE_LOCK_SPLIT_TITLE_Y
  +(PAUSE_LOCK_SPLIT_TITLE-PAUSE_LOCK_STATUS_TEXT)/2,vw,PAUSE_LOCK_STATUS_TEXT};
}
static inline struct menu_rect pause_lock_row(int vx,int vy,int vw,int vh,int k) {
 return pause_lock_row_pane(vx,vy,vw,vh,MENU_PANE_TOP,k);
}
/* The title's top row: full screen 62; a pane b+4. */
static inline int pause_lock_title_y_pane(int vy,int vw,int vh,enum menu_pane pane) {
 return vy+(pause_lock_full(vw,vh)?PAUSE_LOCK_FULL_TITLE_Y
  :pause_lock_base(pane)+PAUSE_LOCK_SPLIT_TITLE_Y);
}
static inline int pause_lock_title_y(int vy,int vw,int vh) {
 return pause_lock_title_y_pane(vy,vw,vh,MENU_PANE_TOP);
}
/* The badge box. Full screen: right edge on the safe area's right edge. A
 * pane (r20): (510,b,96,40) in the 640 frame centred in the pane. */
static inline struct menu_rect pause_lock_badge_pane(int vx,int vy,int vw,int vh,
 enum menu_pane pane) {
 int side=(vw*5+99)/100; /* menu_safe_local's side margin: 32 at 640 */
 if(!pause_lock_full(vw,vh))
  return (struct menu_rect){vx+(vw-640)/2+PAUSE_LOCK_SPLIT_BADGE_X,
   vy+pause_lock_base(pane),PAUSE_LOCK_SPLIT_BADGE_W,PAUSE_LOCK_SPLIT_BADGE_H};
 return (struct menu_rect){vx+vw-side-PAUSE_LOCK_BADGE_RIGHT-PAUSE_LOCK_BADGE_W_FULL,
  vy+PAUSE_LOCK_BADGE_Y,PAUSE_LOCK_BADGE_W_FULL,PAUSE_LOCK_BADGE_H};
}
static inline struct menu_rect pause_lock_badge(int vx,int vy,int vw,int vh) {
 return pause_lock_badge_pane(vx,vy,vw,vh,MENU_PANE_TOP);
}
/* The one status line (saving / save failed / world continues). */
static inline struct menu_rect pause_lock_status_pane(int vx,int vy,int vw,int vh,
 enum menu_pane pane) {
 return (struct menu_rect){vx,vy+(pause_lock_full(vw,vh)
  ?PAUSE_LOCK_FULL_STATUS_Y:pause_lock_base(pane)+PAUSE_LOCK_SPLIT_STATUS_Y),vw,
  PAUSE_LOCK_STATUS_TEXT};
}
static inline struct menu_rect pause_lock_status(int vx,int vy,int vw,int vh) {
 return pause_lock_status_pane(vx,vy,vw,vh,MENU_PANE_TOP);
}
/* The rectangle the locked hint row is laid out in. Its bottom edge is the
 * gameplay hint strip's (24 px above the frame, 16 px in a split pane), so
 * the row never moves when Pause opens and never covers the hotbar. */
static inline struct gutil_button_bounds pause_lock_hint_safe(int vx,int vy,int vw,int vh) {
 int side=(vw*5+99)/100,bottom=pause_lock_full(vw,vh)?MENU_SAFE_OUTER_Y:GUTIL_HINT_BOTTOM_SPLIT;
 return (struct gutil_button_bounds){vx+side,vy+MENU_SAFE_OUTER_Y,vw-2*side,
  vh-MENU_SAFE_OUTER_Y-bottom};
}
/* The whole Pause composition: `rows` actions, the title band as the header
 * (it ends before the badge, and in a split pane a controller notice composes
 * into its right end without reaching the centred title of width title_w). */
static inline void pause_lock_compose_layout(struct menu_composition* c,int x,int y,
 int w,int h,int rows,int notice,int title_w,enum menu_pane pane,bool stats) {
 menu_composition_begin(c,MENU_SCREEN_PAUSE,x,y,w,h);
 bool full=c->layout==MENU_SCREEN_FULL;
 int side=(w*5+99)/100;
 struct menu_rect badge=pause_lock_badge_pane(x,y,w,h,pane);
 menu_composition_window(c,x+side,y+MENU_SAFE_OUTER_Y,w-2*side,
  h-MENU_SAFE_OUTER_Y-(full?MENU_SAFE_OUTER_Y:GUTIL_HINT_BOTTOM_SPLIT));
 if(full)menu_composition_header(c,x+side,y+PAUSE_LOCK_FULL_TITLE_Y,
  badge.x-8-(x+side),PAUSE_LOCK_FULL_TITLE);
 else menu_composition_header(c,x+side,pause_lock_title_y_pane(y,w,h,pane),
  badge.x-8-(x+side),PAUSE_LOCK_SPLIT_NOTICE_H);
 for(int k=0;k<rows;k++) {
  struct menu_rect r=stats?pause_lock_stats_row_pane(x,y,w,h,pane,k,rows)
   :pause_lock_row_pane(x,y,w,h,pane,k);
  menu_composition_action(c,r.x,r.y,r.w,r.h);
 }
 /* The title is centred in the pane: what the notice must clear is the
  * header's left edge up to the title's right end. */
 menu_composition_header_notice(c,notice,(w+title_w)/2-side);
 menu_composition_seal(c);
}
static inline void pause_lock_compose_pane(struct menu_composition* c,int x,int y,
 int w,int h,int rows,int notice,int title_w,enum menu_pane pane) {
 pause_lock_compose_layout(c,x,y,w,h,rows,notice,title_w,pane,false);
}
/* STATS-SCREEN: the Game menu; action rows-1 is Statistics. */
static inline void pause_lock_compose_stats_pane(struct menu_composition* c,int x,int y,
 int w,int h,int rows,int notice,int title_w,enum menu_pane pane) {
 pause_lock_compose_layout(c,x,y,w,h,rows,notice,title_w,pane,true);
}
static inline void pause_lock_compose(struct menu_composition* c,int x,int y,
 int w,int h,int rows,int notice,int title_w) {
 pause_lock_compose_pane(c,x,y,w,h,rows,notice,title_w,MENU_PANE_TOP);
}
/* The title's left x: centred in the pane, both layouts. */
static inline int pause_lock_title_x(int vx,int vw,int title_w) {
 return vx+(vw-title_w)/2;
}

/* The badge state machine. `category` is the owner's controller family this
 * frame (an enum input_category), or -1 while no controller reports for
 * the owner (pause_badge_category): those frames are ignored, so losing and
 * re-connecting the SAME family is not a change. The first family seen after
 * open is recorded silently. Returns true on the frame a pulse starts. */
static inline int pause_badge_category(const struct input_player_frame* f) {
 return f&&f->connected&&f->category!=INPUT_CAT_NONE?(int)f->category:-1;
}
static inline bool pause_badge_observe(struct pause_badge* b,int category,ptime_t now) {
 if(!b||category<0)return false;
 if(!b->seen) {b->seen=true;b->category=category;return false;}
 if(b->category==category)return false;
 b->category=category;b->pulsing=true;b->since=now;b->pulses++;
 return true;
}
/* 0 (no tint) .. PAUSE_BADGE_GLOW_MAX: one rise and fall over
 * PAUSE_BADGE_PULSE_MS after the change, then 0 for good. */
static inline int pause_badge_glow(const struct pause_badge* b,ptime_t now) {
 if(!b||!b->pulsing)return 0;
 int32_t ms=time_diff_ms(b->since,now);
 if(ms<0||ms>=PAUSE_BADGE_PULSE_MS)return 0;
 int half=PAUSE_BADGE_PULSE_MS/2,up=ms<half?ms:PAUSE_BADGE_PULSE_MS-ms;
 return up*PAUSE_BADGE_GLOW_MAX/half;
}
/* The player's own label on a kit box ("P1" / "P2" in the split badge,
 * "Player N" on the controller card): Beta-blue (30,70,140) while the pack's
 * box is light enough to carry it -- the kit's own ink rule (menu_material.c:
 * the box at least MENU_MATERIAL_INK_CONTRAST luma above the word) -- and the
 * pack's ink on a box that is not (Isabella II's dark box: the blue was dim
 * there). The neutral material and every light pack keep the blue. */
#define PAUSE_PLAYER_LABEL_R 30
#define PAUSE_PLAYER_LABEL_G 70
#define PAUSE_PLAYER_LABEL_B 140
static inline int pause_label_luma(const uint8_t c[3]) {
 return (299*c[0]+587*c[1]+114*c[2])/1000;
}
static inline void pause_player_label_rgb(uint8_t out[3]) {
 const struct menu_material* m=menu_material_get();
 out[0]=PAUSE_PLAYER_LABEL_R;out[1]=PAUSE_PLAYER_LABEL_G;out[2]=PAUSE_PLAYER_LABEL_B;
 if(pause_label_luma(m->panel)-pause_label_luma(out)<MENU_MATERIAL_INK_CONTRAST)
  memcpy(out,m->ink,3);
}
/* The badge as drawn: the light card, the owner's controller SILHOUETTE (and
 * "P1"/"P2" in a split pane), then the pulse as ONE white quad over it.
 * DESIGN-GAPS-2 (r10 pause / r20 pause-split: render_astra.py controller()):
 * the silhouette at its own size, centred on the column 32 px inside the
 * box's right edge and on the box's middle row; the tag 16 px at (+8, +13).
 * A box without a tag carries it in its middle. Maintainer call 6: the art
 * is at most 28 rows, so in the 40-row badge it keeps the 6-row edge bands
 * clear above and below. */
static inline struct menu_rect pause_lock_badge_art(struct menu_rect r,int picture,bool tag) {
 int w=0,h=0;
 if(!gutil_controller_silhouette_size(picture,&w,&h))return (struct menu_rect){0,0,0,0};
 int cx=tag?r.x+r.w-32:r.x+r.w/2;
 return (struct menu_rect){cx-w/2,r.y+(r.h-h)/2,w,h};
}
static inline void pause_lock_badge_draw(struct menu_rect r,int picture,
 const char* tag,int glow) {
 struct gutil_button_bounds box={r.x,r.y,r.w,r.h};
 gutil_light_card(&box);
 if(tag) {uint8_t ink[3];pause_player_label_rgb(ink);gutil_text_rgb(r.x+8,r.y+13,tag,16,false,ink[0],ink[1],ink[2]);}
 struct menu_rect art=pause_lock_badge_art(r,picture,tag!=NULL);
 if(art.w>0)gutil_controller_silhouette(art.x,art.y,picture);
 if(glow>0) {
  gfx_texture(false);
  gutil_texquad_col(r.x,r.y,0,0,0,0,r.w,r.h,255,255,255,(uint8_t)glow);
  gfx_texture(true);
 }
}
/* The solo Pause's badge observers (screen_pause.c): pulses started since it
 * opened, and the tint drawn at `now`. */
unsigned screen_pause_badge_pulses(void);
int screen_pause_badge_glow(ptime_t now);
/* The owner-local exit confirmation (LOCAL_PAUSE_HOST_CONFIRM): card 01's
 * card full screen; in a split pane the same card fitted into pane rows
 * 24..128 so the hearts and the hotbar stay visible. buttons[0] is the
 * confirming answer (left), buttons[1] the safe one (right), as card 01. */
void local_pause_confirm_layout(int x,int y,int w,int h,struct menu_confirm_layout* out);
/* The solo Pause's pointer sprite this frame (false: none). screen.c draws
 * it after the hearts and the hotbar, so the sprite is never under them. */
bool screen_pause_pointer(float* x,float* y,float* angle);

/* ---- UI card 10: the controller card (bC-astra-lost*.png) -----------------
 * ONE layout for the solo modal (screen.c) and a split pane's own recovery
 * (local_menu_host.c): a light card with a title strip (what happened), the
 * controller picture, "Player N" (who), and two plain lines. Full screen the
 * card is rows 134..309; in a split pane rows 24..127, above the hearts and
 * the hotbar, which stay visible. Once the controller is back and has
 * reported neutral, ONE Resume row is added, and the drawn rectangle IS the
 * hit rectangle. Full screen it is centred on the button of the earlier card
 * (recovery_card_layout, gui_util.h), so the place the player aims at is
 * unchanged. In a split pane (r2, R-UI10a P2-2) the card does NOT grow: the
 * row takes the second text line's place INSIDE rows 24..127, under
 * "Player N can keep playing." in the text column, so the pane's hearts
 * (131) and hotbar (151) stay visible on the Resume card too. */
#define RECOVERY_LOCK_W 460
#define RECOVERY_LOCK_BUTTON_W 160
#define RECOVERY_LOCK_BUTTON_H 32
#define RECOVERY_LOCK_SPLIT_BUTTON_H 26
struct recovery_lock_layout {
 struct gutil_button_bounds card,strip,picture,button;
 /* wave 2 (lane 3 request): the picture's framed box (width 0: none, the
  * Resume card keeps the bare picture) and where the second line starts */
 struct gutil_button_bounds frame;
 int line1_x;
 int text_x,name_y,name_size,line_y[2];
 bool has_button;
 int lines; /* text lines drawn under the name: 2, or 1 beside a split Resume */
};
/* recovery_lock_layout_in: `lower` = the card is in the LOWER split pane
 * (player 2's; ignored full screen). recovery_lock_layout = the upper pane
 * or full screen. */
static inline void recovery_lock_layout_in(int x,int y,int w,int h,bool split,bool lower,
 const struct controller_recovery_card* c,bool resume,int glyph,
 struct recovery_lock_layout* out) {
 struct recovery_lock_layout l={0};
 if(!out)return;
 if(!c){*out=l;return;}
 int cw=RECOVERY_LOCK_W,ph=split?40:48;
 int pw=c->picture==CONTROLLER_PICTURE_NONE?0:gutil_controller_picture_width(c->picture,ph);
 if(split) {
  l.card=(struct gutil_button_bounds){x+(w-cw)/2,y+MENU_SAFE_OUTER_Y,cw,104};
  l.strip=(struct gutil_button_bounds){l.card.x+8,l.card.y+6,cw-16,20};
  l.picture=(struct gutil_button_bounds){l.card.x+14,l.card.y+34,pw,pw?ph:0};
  l.text_x=l.card.x+14+(pw?pw+12:0);l.name_size=16;l.name_y=l.card.y+30;
  l.line_y[0]=l.card.y+50;l.line_y[1]=l.card.y+70;
 } else {
  l.card=(struct gutil_button_bounds){x+(w-cw)/2,y+(h-176)/2-18,cw,176};
  l.strip=(struct gutil_button_bounds){l.card.x+10,l.card.y+10,cw-20,28};
  l.picture=(struct gutil_button_bounds){l.card.x+18,l.card.y+52,pw,pw?ph:0};
  l.text_x=l.card.x+18+(pw?pw+16:0);l.name_size=24;l.name_y=l.card.y+48;
  l.line_y[0]=l.card.y+78;l.line_y[1]=l.card.y+98;
 }
 l.line1_x=l.text_x;
 if(!resume&&pw) {
  /* The card while the controller is gone = the pictures, number for number
   * (DESIGN-GAPS-2; draw_batch_c.py recovery(), hb_split.py lost_split()):
   *   full screen  card {87,133,466,180}; strip (+12,+12, 442 x 30); the
   *     framed silhouette 54 x 48 at (+20,+57); "Player N" 24 px 70 px
   *     right of the frame's left edge, level with its top; line 1 32 rows
   *     under that; the instruction 29 rows above the card's bottom at the
   *     frame's left edge;
   *   split pane   card {87,b,466,117}, b = 12 in the LOWER pane (rows
   *     252..368 of the picture) and 24 in the UPPER one (its top is the TV
   *     top edge: the r20 rule every split box follows); strip the same;
   *     the frame at (+20,+46); "Player N" one row above the frame's top;
   *     lines 29 and 49 rows under the frame's top, in the text column.
   *     The card owns its pane (no hearts, no hotbar under it). */
  int ch=split?117:180;
  l.card=(struct gutil_button_bounds){x+(w-466)/2,split?y+(lower?12:24):y+(h-ch)/2-17,466,ch};
  l.strip=(struct gutil_button_bounds){l.card.x+12,l.card.y+12,466-24,30};
  l.frame=(struct gutil_button_bounds){l.card.x+20,l.card.y+(split?46:57),
   GUTIL_PICTURE_FRAME_W,GUTIL_PICTURE_FRAME_H};
  l.text_x=l.frame.x+70;l.name_size=24;
  if(split){l.name_y=l.frame.y-1;l.line_y[0]=l.frame.y+29;l.line_y[1]=l.frame.y+49;l.line1_x=l.text_x;}
  else{l.name_y=l.frame.y;l.line_y[0]=l.frame.y+32;l.line_y[1]=l.card.y+ch-29;l.line1_x=l.frame.x;}
  l.picture=gutil_picture_frame_inner(&l.frame,c->picture);
 }
 l.lines=2;
 if(resume&&split) {
  /* rows 92..118 of the 24..127 card: the second line's place */
  l.has_button=true;l.lines=1;
  l.button=(struct gutil_button_bounds){l.text_x,l.card.y+68,
   RECOVERY_LOCK_BUTTON_W,RECOVERY_LOCK_SPLIT_BUTTON_H};
 } else if(resume) {
  struct recovery_card_layout old;
  recovery_card_layout(x,y,w,h,split,c,true,glyph,&old);
  l.has_button=true;
  l.button=(struct gutil_button_bounds){old.button.x+old.button.width/2-RECOVERY_LOCK_BUTTON_W/2,
   old.button.y,RECOVERY_LOCK_BUTTON_W,RECOVERY_LOCK_BUTTON_H};
  int need=l.button.y+l.button.height+8-l.card.y;
  if(need>l.card.height)l.card.height=need;
 }
 *out=l;
}
static inline void recovery_lock_layout(int x,int y,int w,int h,bool split,
 const struct controller_recovery_card* c,bool resume,int glyph,
 struct recovery_lock_layout* out) {
 recovery_lock_layout_in(x,y,w,h,split,false,c,resume,glyph,out);
}
/* A card line at 16 px, or the largest smaller size (down to 12) at which it
 * ends inside the card: a long line is never drawn past the card's edge. */
static inline void pause_lock_line(int x,int y,int right,const char* text) {
 int size=16;
 while(size>12&&x+gutil_font_width(text,size)>right)size-=2;
 gutil_text_rgb(x,y+(16-size)/2,text,size,false,GUTIL_INK_RGB);
}
static inline void recovery_lock_draw(const struct recovery_lock_layout* l,
 const struct controller_recovery_card* c,unsigned player,const char* line0,
 const char* line1,bool focus) {
 if(!l||!c||l->card.width<=0)return;
 gutil_light_card(&l->card);
 if(l->strip.height>=30) {
  /* DESIGN-GAPS-2: the pictures' 30 px strip (U.strip): the title at (+10, +8) */
  gutil_title_strip(&l->strip,NULL);
  gutil_text_rgb(l->strip.x+10,l->strip.y+8,c->title,16,true,0xFF,0xFF,0xFF);
 } else gutil_title_strip(&l->strip,c->title);
 if(l->frame.width)gutil_picture_frame(&l->frame,c->picture);
 else if(l->picture.width)gutil_controller_picture(l->picture.x,l->picture.y,
  l->picture.width,l->picture.height,c->picture);
 char name[16];snprintf(name,sizeof name,"Player %u",player+1);
 uint8_t name_ink[3];pause_player_label_rgb(name_ink);
 gutil_text_rgb(l->text_x,l->name_y,name,l->name_size,false,name_ink[0],name_ink[1],name_ink[2]);
 int right=l->card.x+l->card.width-10;
 if(line0&&line0[0])pause_lock_line(l->text_x,l->line_y[0],right,line0);
 if(l->lines>1&&line1&&line1[0])pause_lock_line(l->line1_x,l->line_y[1],right,line1);
 if(l->has_button)gutil_menu_row_draw(&l->button,"Resume",true,focus);
}
/* The card's one hint, only once Resume is offered: the owner's own Select
 * glyph + "Resume" in the gameplay hint strip (glyphs only there). */
static inline bool recovery_lock_hint(const struct input_player_frame* f,int x,
 int y,int w,int h,struct gutil_hint_row* row) {
 const struct gutil_hint_item items[]={{{IB_GUI_CLICK},1,"Resume",0,true}};
 return f&&gutil_hint_row_layout_locked(f,pause_lock_hint_safe(x,y,w,h),
  !pause_lock_full(w,h),GUTIL_HINT_ALIGN_CENTRE,items,1,0u,row);
}
/* wave 2: while the controller is gone, the Remote's own "1 2 Reconnect"
 * (kit; none for a GameCube controller, which is plugged back in). */
static inline bool recovery_lock_lost_hint(enum input_category family,int x,
 int y,int w,int h,struct gutil_hint_row* row) {
 return gutil_reconnect_hint_layout(family,pause_lock_hint_safe(x,y,w,h),
  !pause_lock_full(w,h),row);
}
/* The Pause hint row: Move (a legend), Select and the kept exit. */
static inline bool pause_lock_hints_in(const struct input_player_frame* f,
 struct gutil_button_bounds safe,bool split,enum input_button exit_role,
 const char* exit_label,struct gutil_hint_row* row) {
 bool one=f->glyphs[IB_GUI_UP]==f->glyphs[IB_GUI_DOWN];
 const struct gutil_hint_item items[]={
  {{IB_GUI_UP,IB_GUI_DOWN},one?1:2,"Move",0,false},
  {{IB_GUI_CLICK},1,"Select",1,false},
  {{exit_role},1,exit_label,2,true}};
 return gutil_hint_row_layout_locked(f,safe,split,GUTIL_HINT_ALIGN_CENTRE,
  items,3,1u,row);
}
static inline bool pause_lock_hints(const struct input_player_frame* f,int x,
 int y,int w,int h,enum input_button exit_role,const char* exit_label,
 struct gutil_hint_row* row) {
 return pause_lock_hints_in(f,pause_lock_hint_safe(x,y,w,h),
  !pause_lock_full(w,h),exit_role,exit_label,row);
}
/* DESIGN-BUILD 11-22: the split Game menu's row stands at the bottom of the
 * PANE's safe rectangle (kit, hint style B: glyph rows b+178..b+201, words
 * from b+182 -- screen rows 430.. in the bottom pane). Full screen is
 * pause_lock_hints. */
static inline bool pause_lock_hints_pane(const struct input_player_frame* f,
 int x,int y,int w,int h,enum menu_pane pane,enum input_button exit_role,
 const char* exit_label,struct gutil_hint_row* row) {
 if(pause_lock_full(w,h))
  return pause_lock_hints(f,x,y,w,h,exit_role,exit_label,row);
 struct menu_rect s=menu_safe_local(pane,w,h);
 return pause_lock_hints_in(f,(struct gutil_button_bounds){x+s.x,y+s.y,s.w,s.h},
  true,exit_role,exit_label,row);
}
#endif
