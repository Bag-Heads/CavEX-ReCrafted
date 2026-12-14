/* Copyright (c) 2026 CaveWii contributors. GPL-3.0-or-later. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../../graphics/gui_util.h"
#include "hud_survival_row.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/render_model.h"
#include "../../platform/gfx.h"
#include "../../platform/menu_sound.h"
#include "../../platform/input_glyph.h"
#include "../../platform/input_owner.h"
#include "../../platform/texture.h"
#include "../game_state.h"
#include "container_compact.h"
#include "local_menu_host.h"
#include "menu_header.h"
#include "portrait_look.h"
#include "screen.h"

/* ONE authority for "is this the compact/split composition": menu_header.c,
 * which the header/notice composition and its golden also use. */
enum container_layout_mode container_layout_for_height(int height) {
	return menu_screen_layout_for(640, height) == MENU_SCREEN_FULL ?
		CONTAINER_LAYOUT_FULL :
		CONTAINER_LAYOUT_COMPACT;
}

_Static_assert(CONTAINER_COMPACT_SLOTS >= 27 + 27 + 9,
	"one view: a chest half + the bag + the live hotbar");
_Static_assert(CONTAINER_COMPACT_SLOTS >= DISPENSER_SIZE,
	"the dispenser view: 9 + 27 + 9 live");

static void add_slot(struct container_compact* v, int x, int y, size_t slot) {
	assert(v->count < sizeof(v->slots) / sizeof(v->slots[0]));
	v->slots[v->count++] = (struct container_slot) {
		x + (v->width - 640) / 2, y + (v->height - 240) / 2, slot, 0,
	};
}

/* ---- DESIGN-BUILD 11-22: the r20 / r21 split look (container_compact.h) -- */
int container_compact_pane_base(const struct container_compact* v) {
	/* the kit's pane base: 24 in the upper half, 12 in the lower */
	return menu_pane_base(v && v->pane == CONTAINER_COMPACT_PANE_UPPER ? MENU_PANE_TOP
		: MENU_PANE_BOTTOM);
}
bool container_compact_split20(const struct container_compact* v) {
	return v && v->active && v->height < 480 && (v->type == WINDOW_TYPE_CHEST
		|| v->type == WINDOW_TYPE_FURNACE || v->type == WINDOW_TYPE_DISPENSER);
}
/* pane-local origin of the design frame: x of design column 0, y of row b */
static void split20_origin(const struct container_compact* v, int* ox, int* by) {
	*ox = (v->width - 640) / 2;
	*by = (v->height - 240) / 2 + container_compact_pane_base(v);
}
struct gutil_button_bounds container_compact_split20_band(
	const struct container_compact* v) {
	int ox, by;
	split20_origin(v, &ox, &by);
	return (struct gutil_button_bounds) {ox + 32, by + 176, 576,
		GUTIL_HINT_STRIP_H};
}
struct gutil_button_bounds container_compact_split20_name(
	const struct container_compact* v) {
	int ox, by;
	if(!v || v->type != WINDOW_TYPE_CHEST)
		return (struct gutil_button_bounds) {0, 0, 0, 0};
	split20_origin(v, &ox, &by);
	return (struct gutil_button_bounds) {ox + 40, by + 121, 270, 30};
}
/* The player's 27 slots and, 4 px under them like Beta's inventory, the
 * box's OWN hotbar row: 30 px cells from (bx, by). The 9 hotbar descriptors
 * are the view's last 9 (the menu's live row). */
static void split20_bag(struct container_compact* v, int bx, int by) {
	for(size_t k = 0; k < 27; k++)
		v->slots[v->count++] = (struct container_slot) {bx + (int)(k % 9) * 30,
			by + (int)(k / 9) * 30, v->main_base + k, 30};
	for(size_t k = 0; k < 9; k++)
		v->slots[v->count++] = (struct container_slot) {bx + (int)k * 30,
			by + 94, v->main_base + 27 + k, 30};
}

static void fill_slots(struct container_compact* v) {
 v->count=0;
 if(v->type==WINDOW_TYPE_INVENTORY){
  for(size_t k=0;k<36;k++)add_slot(v,272+(k%9)*36,40+(k/9)*36+(k>=27?4:0),v->main_base+k);
  /* ui-build-1026/T13, approved V1 split page (design-round-1026e
   * v1-5-split-inventory): armor, portrait, the REAL 2x2 craftMatrix and its
   * output share ONE page in the 44..268 column on 26 px cells, so the
   * Crafting page (PAGE_SWAP) is the only other page. */
  for(size_t k=0;k<4;k++){add_slot(v,44,46+(int)k*26,INVENTORY_SLOT_ARMOR+k);v->slots[v->count-1].extent=26;}
  for(size_t k=0;k<4;k++){add_slot(v,138+(int)(k%2)*26,64+(int)(k/2)*26,INVENTORY_SLOT_CRAFTING+k);v->slots[v->count-1].extent=26;}
  add_slot(v,220,76,INVENTORY_SLOT_OUTPUT);v->slots[v->count-1].extent=26;
  return;
 }
 if(v->type==WINDOW_TYPE_DISPENSER) {
  /* UI card 02 (bD-fable-dispenser-hb2 / -split-hb2, one hotbar): the box
   * holds Beta's 3x3 (ContainerDispenser slots 0..8) and the 27 main slots
   * (9..35) on 40 px cells full screen -- bag column k straight above live
   * hotbar cell k -- or 28 px cells in a split pane (machine box left, bag
   * box right, the same rows). The hotbar (36..44) is NOT in the box: its
   * 9 descriptors are the live HUD cells. Index == wire slot.
   * Round 2 (lead ruling, Sol R-UI02a P2-3): the split boxes start at the
   * pane's outer margin (row 24), so 3 rows + a 14 px title fit above the
   * hearts (131) only on 28 px cells: slots from row 41, ending at 125. */
  bool full=v->height>=480;int ox=(v->width-640)/2,oy=(v->height-(full?480:240))/2;
  if(!full) {
   /* r21-fable-dispenser-split-2: a small box sized to nine 40 px slots
    * from (115, b+31); the Inventory box's cells from (255, b+27). */
   int b;split20_origin(v,&ox,&b);
   for(size_t k=0;k<9;k++)v->slots[v->count++]=(struct container_slot){ox+115+(int)(k%3)*40,b+31+(int)(k/3)*40,k,40};
   split20_bag(v,ox+255,b+27);
   return;
  }
  int s=full?40:28,mx=ox+(full?260:142),my=oy+(full?58:41),bx=ox+(full?140:263),by=oy+(full?204:41);
  /* Each descriptor carries its own size; menu.slot_extent stays the
   * machine default (test_sort_presentation pins it). */
  for(size_t k=0;k<9;k++)v->slots[v->count++]=(struct container_slot){mx+(int)(k%3)*s,my+(int)(k/3)*s,k,(uint8_t)s};
  for(size_t k=0;k<27;k++)v->slots[v->count++]=(struct container_slot){bx+(int)(k%9)*s,by+(int)(k/9)*s,v->main_base+k,(uint8_t)s};
  container_live_hotbar_slots(v->slots+v->count,v->width,v->height,v->main_base+27);
  v->count+=9;
  return;
 }
 if(v->type==WINDOW_TYPE_FURNACE) {
  /* UI card 15 (r4-furnace-*-hb2.png, one hotbar): full screen, the round 4
   * art -- Beta's furnace.png (40,12)..(150,76) at 2x, 220 x 128 -- at
   * 210,56 in the 388 px box (rows 24..343); each machine descriptor is the
   * art's own slot frame (input / fuel 36 px, the big output 52 px), so the
   * item sits where GuiFurnace draws it ((56,17) (56,53) (116,35) -> 242,66
   * 242,138 362,102). Bag 40 px from 140,210 on the live hotbar's columns.
   * Split: machine box left (input over flame over fuel, arrow, output) and
   * bag box right, 28 px cells in pane rows 24..128 (the dispenser's boxes).
   * The hotbar (main_base + 27 ..) is NOT in a box: its 9 descriptors are
   * the owner's live HUD cells. Wire ids unchanged. */
  bool full=v->height>=480;int ox=(v->width-640)/2,oy=(v->height-(full?480:240))/2;
  int s=full?40:28,bx=ox+(full?140:263),by=oy+(full?210:41);
  if(!full) {
   /* r20-fable-furnace-split: Beta's furnace art (40,16) 110x56 at 2x at
    * (65, b+37); each machine descriptor is the art's own slot frame
    * (input (55,16) and fuel (55,52) 18 px -> 36, output (111,30) 26 px ->
    * 52), so a 32 px item sits where GuiFurnace draws it. */
   int b;split20_origin(v,&ox,&b);
   v->slots[v->count++]=(struct container_slot){ox+95,b+37,FURNACE_SLOT_INPUT,36};
   v->slots[v->count++]=(struct container_slot){ox+95,b+109,FURNACE_SLOT_FUEL,36};
   v->slots[v->count++]=(struct container_slot){ox+207,b+65,FURNACE_SLOT_OUTPUT,52};
   split20_bag(v,ox+330,b+27);
   return;
  }
  if(full) {
   v->slots[v->count++]=(struct container_slot){ox+240,oy+64,FURNACE_SLOT_INPUT,36};
   v->slots[v->count++]=(struct container_slot){ox+240,oy+136,FURNACE_SLOT_FUEL,36};
   v->slots[v->count++]=(struct container_slot){ox+352,oy+92,FURNACE_SLOT_OUTPUT,52};
  } else {
   v->slots[v->count++]=(struct container_slot){ox+130,oy+41,FURNACE_SLOT_INPUT,28};
   v->slots[v->count++]=(struct container_slot){ox+130,oy+97,FURNACE_SLOT_FUEL,28};
   v->slots[v->count++]=(struct container_slot){ox+210,oy+69,FURNACE_SLOT_OUTPUT,28};
  }
  for(size_t k=0;k<27;k++)v->slots[v->count++]=(struct container_slot){
   bx+(int)(k%9)*s,by+(int)(k/9)*s,v->main_base+k,(uint8_t)s};
  container_live_hotbar_slots(v->slots+v->count,v->width,v->height,v->main_base+27);
  v->count+=9;
  return;
 }
	/* UI card 15 (r6-chest-*-hb2, bE-fable-dchest*-hb2, one hotbar, Q7):
	 * ONE view per 27-slot storage half (single chest: 1 view, Large Chest:
	 * Chest 1 / Chest 2), each holding the half, ALL 27 bag slots and the 9
	 * live HUD hotbar cells = 63 descriptors, the same geometry in both
	 * halves. Full: one 388 px box, storage 140,58 and bag 140,204 on 40 px
	 * cells (bag column k straight above live cell k). Split: storage box
	 * left (57,41) and Inventory box right (330,41) on 28 px cells, pane rows
	 * 24..128. Wire ids: storage half*27 + k, main main_base + k, hotbar
	 * main_base + 27 + k (chest_layout.c's bases; 54 / 81). */
	if(v->type == WINDOW_TYPE_CHEST) {
		bool full = v->height >= 480;
		int ox = (v->width - 640) / 2, oy = (v->height - (full ? 480 : 240)) / 2;
		int s = full ? 40 : 28;
		int sx = ox + (full ? 140 : 57), sy = oy + (full ? 58 : 41);
		int bx = ox + (full ? 140 : 330), by = oy + (full ? 204 : 41);
		size_t first = (size_t)v->view * 27;
		if(!full) {
			/* r20-fable-chest-split / -dchest-split: storage from (40, b+27),
			 * the Inventory box's cells from (330, b+27), 30 px. */
			int b;
			split20_origin(v, &ox, &b);
			for(size_t k = 0; k < 27; k++)
				v->slots[v->count++] = (struct container_slot) {
					ox + 40 + (int)(k % 9) * 30, b + 27 + (int)(k / 9) * 30,
					first + k, 30};
			split20_bag(v, ox + 330, b + 27);
			v->selection[v->view] = v->menu.selected;
			if(v->view_count > 1)
				/* the "1" "2" tabs, 26 x 17, at the right end of the title
				 * row (render_r20_fable.py chest_split: x 254 / 282, y b+9) */
				v->tabs = (struct container_compact_tabs) {(int16_t)(ox + 254),
					(int16_t)(b + 9), 54, 17, 2, 0, {26, 26}};
			return;
		}
		for(size_t k = 0; k < 27; k++)
			v->slots[v->count++] = (struct container_slot) {sx + (int)(k % 9) * s,
				sy + (int)(k / 9) * s, first + k, (uint8_t)s};
		for(size_t k = 0; k < 27; k++)
			v->slots[v->count++] = (struct container_slot) {bx + (int)(k % 9) * s,
				by + (int)(k / 9) * s, v->main_base + k, (uint8_t)s};
		container_live_hotbar_slots(v->slots + v->count, v->width, v->height,
			v->main_base + 27);
		v->count += 9;
		/* Both halves have the same cells, so the highlight keeps its cell
		 * across -/+ (as the 0.1.1 full-screen Q7 chest did): the step saves
		 * selection[old] and restores selection[new] right after this fill. */
		v->selection[v->view] = v->menu.selected;
		if(v->view_count > 1) {
			/* the Chest 1 / Chest 2 tabs: full screen at the right of the
			 * title row (82 px cards); split "1" "2" right after "Chest" */
			if(full)
				v->tabs = (struct container_compact_tabs) {(int16_t)(ox + 332),
					(int16_t)(oy + 30), 168, 26, 4, 0, {82, 82}};
			else
				v->tabs = (struct container_compact_tabs) {(int16_t)(ox + 59
					+ gutil_font_width("Chest", 14) + 6), (int16_t)(oy + 25), 38, 16,
					2, 0, {18, 18}};
		}
		return;
	}
	if(v->view == 0) {
		for(size_t k = 0; k < 27; k++)
			add_slot(v, 160 + (k % 9) * 36, 44 + (k / 9) * 36, v->main_base + k);
	} else if(v->storage_count) {
		size_t first = (v->view - 1) * 27;
		int columns = v->type == WINDOW_TYPE_DISPENSER ? 3 : 9;
		int left = columns == 3 ? 268 : 160;
		for(size_t k = first; k < v->storage_count && k < first + 27; k++)
			add_slot(v, left + ((k - first) % columns) * 36,
				44 + ((k - first) / columns) * 36, k);
	} else if(v->type == WINDOW_TYPE_INVENTORY) {
		for(size_t k = 0; k < 4; k++)
			add_slot(v, 172 + k * 36, 44, INVENTORY_SLOT_ARMOR + k);
		for(size_t k = 0; k < 4; k++)
			add_slot(v, 232 + (k % 2) * 36, 80 + (k / 2) * 36, INVENTORY_SLOT_CRAFTING + k);
		add_slot(v, 412, 98, INVENTORY_SLOT_OUTPUT);
	} else if(v->type == WINDOW_TYPE_WORKBENCH) {
		for(size_t k = 0; k < 9; k++)
			add_slot(v, 196 + (k % 3) * 36, 44 + (k / 3) * 36, CRAFTING_SLOT_INPUT + k);
		add_slot(v, 412, 80, CRAFTING_SLOT_OUTPUT);
	} else if(v->type == WINDOW_TYPE_FURNACE) {
		add_slot(v, 232, 44, FURNACE_SLOT_INPUT);
		add_slot(v, 232, 116, FURNACE_SLOT_FUEL);
		add_slot(v, 412, 80, FURNACE_SLOT_OUTPUT);
	}
	for(size_t k = 0; k < 9; k++)
		add_slot(v, 160 + k * 36, 156, v->main_base + 27 + k);
}

bool container_compact_open(struct container_compact* v,
	enum window_type type, size_t slot_count, size_t hotbar,
	int width, int height) {
	return container_compact_open_pane(v, type, slot_count, hotbar, width,
		height, CONTAINER_COMPACT_PANE_LOWER);
}

MENU_ONE_COPY bool container_compact_open_pane(struct container_compact* v,
	enum window_type type, size_t slot_count, size_t hotbar,
	int width, int height, unsigned pane) {
	*v = (struct container_compact) {0};
	v->pane = pane == CONTAINER_COMPACT_PANE_UPPER ? CONTAINER_COMPACT_PANE_UPPER
		: CONTAINER_COMPACT_PANE_LOWER;
 bool machine=type==WINDOW_TYPE_FURNACE||type==WINDOW_TYPE_DISPENSER;
 /* UI card 15: the chest is a locked view full screen too (one hotbar). */
 bool any_size=machine||type==WINDOW_TYPE_CHEST;
 if(width<640||height<240||(!any_size&&container_layout_for_height(height)!=CONTAINER_LAYOUT_COMPACT))return false;
	size_t main_base, storage = 0;
	switch(type) {
		case WINDOW_TYPE_INVENTORY: main_base = INVENTORY_SLOT_MAIN; break;
		case WINDOW_TYPE_WORKBENCH: main_base = CRAFTING_SLOT_MAIN; break;
		case WINDOW_TYPE_FURNACE: main_base = FURNACE_SLOT_MAIN; break;
		case WINDOW_TYPE_DISPENSER:
			main_base = storage = DISPENSER_SIZE_STORAGE; break;
		case WINDOW_TYPE_CHEST:
			if(slot_count != 63 && slot_count != 90) return false;
			main_base = storage = slot_count - 36; break;
		case WINDOW_TYPE_IRON_CHEST:
			main_base = storage = IRON_CHEST_SIZE_STORAGE; break;
		default: return false;
	}
	if(slot_count != main_base + 36)
		return false;
	v->active = true;
	v->type = type;
	v->width = width; v->height = height;
	v->main_base = main_base; v->storage_count = storage;
	v->view_count = storage ? 1 + (storage + 26) / 27
		: type == WINDOW_TYPE_INVENTORY ? 1 : 2;
	v->view = type == WINDOW_TYPE_INVENTORY ? 0 : 1;
	if(type == WINDOW_TYPE_CHEST) { /* card 15: one view per Q7 half */
		v->view_count = storage > 27 ? 2 : 1;
		v->view = 0;
	}
	v->selection[0] = 27 + (hotbar < 9 ? hotbar : 0);
	fill_slots(v);
	/* r20 split: the hotbar row is in the Inventory box (container_menu.h) */
	v->menu.live_in_box = container_compact_split20(v);
 if(machine){
  v->view_count=1;v->view=0;v->menu.slot_extent=36;
  v->selection[0]=(type==WINDOW_TYPE_FURNACE?3:9)+27+(hotbar<9?hotbar:0);
 }
 if(type==WINDOW_TYPE_DISPENSER){
  /* Card 02: the last 9 descriptors are the live hotbar. Opening focus
   * stays the held slot, where the gameplay frame was. */
  v->menu.live_first=9+27;v->menu.live_count=9;
 }
 if(type==WINDOW_TYPE_FURNACE){
  /* Card 15: 3 machine + 27 bag, then the 9 live cells; opening focus the
   * held slot, a live cell now (the frame does not jump at open). */
  v->menu.live_first=3+27;v->menu.live_count=9;
 }
 if(type==WINDOW_TYPE_CHEST){
  /* Card 15: 27 storage + 27 bag, then the 9 live cells. */
  v->menu.live_first=27+27;v->menu.live_count=9;
  v->selection[0]=v->selection[1]=27+27+(hotbar<9?hotbar:0);
 }
 if(type==WINDOW_TYPE_INVENTORY)v->menu.slot_extent=36;
 v->menu.selected=v->selection[v->view];
	container_compact_sort_layout(v, NULL);
	return true;
}

/* T12 fix r1: put directional focus on one window slot, switching to the
 * compact view that shows it (the personal 2x2 grid lives on view 1). */
bool container_compact_focus_slot(struct container_compact* v, size_t slot) {
	if(!v || !v->active) return false;
	unsigned original = v->view;
	v->selection[v->view] = v->menu.selected;
	for(unsigned n = 0; n < v->view_count; n++) {
		v->view = (original + n) % v->view_count;
		fill_slots(v);
		for(size_t k = 0; k < v->count; k++) {
			if(v->slots[k].slot != slot) continue;
			v->menu.selected = k;
			v->menu.selection_origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
			v->menu.focus = (struct gutil_menu_focus) {.initialized = true};
			v->menu.repeat = (struct gutil_menu_repeat) {0};
			v->menu.pointer_on_slot = false;
			v->menu.live_return = 0; /* placed, not walked down to */
			return true;
		}
	}
	v->view = original;
	fill_slots(v);
	v->menu.selected = v->selection[v->view] < v->count ? v->selection[v->view] : 0;
	return false;
}

/* Card 15: the box title. "Large Chest" full screen for the 54-slot window
 * (the half is the tab strip), "Chest" otherwise (split: the "1" "2" tabs
 * follow it). Never "Inventory": the bag has its own box title now. */
static const char* chest_title(const struct container_compact* v) {
	return v->storage_count > 27 ? "Large Chest" : "Chest";
}

void container_compact_notice_bounds(const struct container_compact* v,
 const struct window_container* wc, int desired, struct gutil_button_bounds* out) {
 *out=(struct gutil_button_bounds){0};
 if(!v||!wc||!v->active||v->height>=480||desired<=0)return;
 int ox=(v->width-640)/2,oy=(v->height-240)/2;
 if(v->type==WINDOW_TYPE_DISPENSER) {
  /* Card 02: the split boxes have no header band; a controller notice
   * composes into the bag box's title row, after "Inventory" (the item
   * name gives the row up while a notice is shown). */
  struct gutil_button_bounds box[2];
  if(container_compact_boxes(v,box)<2)return;
  int l=box[1].x+9+gutil_font_width("Inventory",14)+8,r=box[1].x+box[1].width-9;
  int room=r>l?r-l:0,nw=desired<room?desired:room;
  /* r20: the 14 px title row is rows box+5..box+18; the cells start at
   * box+20 */
  *out=(struct gutil_button_bounds){r-nw,box[1].y+3,nw,16};
  return;
 }
 if(v->type==WINDOW_TYPE_CHEST||v->type==WINDOW_TYPE_FURNACE) {
  /* Card 15: as the dispenser -- the split boxes have no header band; a
   * controller notice composes into the Inventory box's title row, after
   * "Inventory" (the item name gives the row up while a notice is shown). */
  struct gutil_button_bounds box[2];
  if(container_compact_boxes(v,box)<2)return;
  int l=box[1].x+9+gutil_font_width("Inventory",14)+8,r=box[1].x+box[1].width-9;
  int room=r>l?r-l:0,nw=desired<room?desired:room;
  *out=(struct gutil_button_bounds){r-nw,box[1].y+3,nw,16};
  return;
 }
 int left=ox+44,right=ox+596;
 if(v->menu.sort_open)left+=gutil_font_width("Sort",16)+8;
 else if(v->type==WINDOW_TYPE_INVENTORY)left=ox+44+container_page_header_width(false)+8;
 else if(v->type==WINDOW_TYPE_DISPENSER)
  left+=gutil_font_width("Dispenser",16)+8;
 else {struct menu_rect next=menu_container_next_box(ox,oy);left=next.x+next.w+8;}
 if(!v->menu.sort_open&&!v->menu.sort_disabled&&container_menu_sort_supported(wc)) {
  struct container_menu layout=v->menu;struct gutil_button_bounds entry;
  container_menu_sort_layout(&layout,v->width,v->height,wc);
  container_menu_sort_entry_bounds(&layout,wc,0,0,&entry);right=entry.x-8;
 }
 int available=right>left?right-left:0,w=desired<available?desired:available;
 *out=(struct gutil_button_bounds){right-w,oy+16,w,24};
}

#define glyph_frame container_compact_glyph_frame
static enum container_row_kind compact_row_kind(const struct container_compact* v);

bool container_compact_step(struct container_compact* v,
	struct window_container* wc, uint8_t window,
	const struct container_input* input, float dt,
	container_send_fn send, void* user) {
	if(!v->active || !wc || wc->type != v->type
	   || wc->slot_count != v->main_base + 36)
		return false;
	if(!gstate.remote_session && window == WINDOWC_MINECART_CHEST
	   && wc->type == WINDOW_TYPE_CHEST && wc->slot_count == CHEST_SIZE)
		v->menu.sort_disabled = true;
	struct container_input local = *input;
	container_menu_sort_layout(&v->menu, v->width, v->height, wc);
	container_compact_sort_layout(v, wc);
	local.pointer_valid = local.pointer_valid && local.pointer_x >= 0
		&& local.pointer_x < v->width && local.pointer_y >= 0
		&& local.pointer_y < v->height;
	bool locked = container_compact_locked(v);
	int tab = -1; /* a tab the pointer pressed: show that page */
	if(locked) {
		/* Card 02 round 2: a locked view's hint row, tab strip and Sort entry
		 * are pointer targets under the pointer rule (container_menu.h): the
		 * control the pointer is on comes from the layout the painter
		 * draws, with the OWNER's glyphs, and it acts only on a fresh A
		 * after the pointer rested on it for a full frame -- never as a
		 * slot click. The tracker is fed every step, pointer or not. */
		int control = CONTAINER_CONTROL_NONE;
		enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
		if(!v->menu.sort_open && local.pointer_valid && !local.suspended) {
			unsigned owner = 0;
			if(v->menu.sort_owner && local_menu_host_active(v->menu.sort_owner))
				owner = v->menu.sort_owner->menu_host.player;
			struct container_glyphs g;
			container_compact_owner_glyphs(owner, &g);
			struct input_player_frame frame;
			glyph_frame(&g, &frame);
			control = container_compact_control_at(v,
				inventory_get_picked_item(windowc_get_latest(wc), NULL), &frame,
				local.pointer_x, local.pointer_y, actions);
		}
		int pressed = container_menu_control_press(&v->menu, &local, control);
		if(pressed >= CONTAINER_COMPACT_CONTROL_TAB)
			tab = pressed - CONTAINER_COMPACT_CONTROL_TAB;
		else if(pressed == CONTAINER_COMPACT_CONTROL_PREV)
			local.previous = true;
		else if(pressed == CONTAINER_COMPACT_CONTROL_NEXT)
			local.page = true;
		else if(pressed == CONTAINER_COMPACT_CONTROL_SORT && !local.close
			&& !local.suspended && !v->menu.close_requested) {
			windowc_sort_interrupt(wc);
			container_menu_sort_open_panel(&v->menu, v->slots, v->count, wc);
			audio_menu_event(MENU_SOUND_SECTION, time_get());
			return false;
		} else if(pressed >= CONTAINER_COMPACT_CONTROL_ROW)
			container_row_apply_locked(actions[pressed - CONTAINER_COMPACT_CONTROL_ROW], &local);
		else if(control == CONTAINER_COMPACT_CONTROL_SORT && local.pick)
			local.pick = false; /* unsettled arrival press on Sort */
		/* A tab or arrow press needs no consuming: the page change below
		 * returns before any slot is stepped, and when it is refused
		 * (closing) the pointer rule finds no slot under a tab. */
	}
	/* The bottom hint row is a pointer target (WIRING-PLAN Q2), resolved
	 * from the same layout the painter uses, with the OWNER's glyphs. */
	if(!locked && !v->menu.sort_open && (v->menu.focus.pointer_owner || !v->menu.focus.initialized)) {
		unsigned owner = 0;
		if(v->menu.sort_owner && local_menu_host_active(v->menu.sort_owner))
			owner = v->menu.sort_owner->menu_host.player;
		struct container_glyphs g;
		container_compact_owner_glyphs(owner, &g);
		struct input_player_frame frame;
		glyph_frame(&g, &frame);
		container_row_click(compact_row_kind(v),
			inventory_get_picked_item(windowc_get_latest(wc), NULL), v->view_count > 1,
			&frame, 0, 0, v->width, v->height, &local);
	}
	/* The labelled previous/next controls also have IR/mouse hit targets --
	 * the LEGACY header boxes, for views that have not moved to the locked
	 * look (a locked view's tabs are the strip above). */
	if(!locked && v->view_count > 1 && !v->menu.sort_open && local.pick && local.pointer_valid
	   && (v->menu.focus.pointer_owner || !v->menu.focus.initialized)
	   && !local.up && !local.down && !local.left && !local.right) {
		float px = local.pointer_x - (v->width - 640) / 2;
		float py = local.pointer_y - (v->height - 240) / 2;
		if(v->type == WINDOW_TYPE_CHEST) {
			struct gutil_button_bounds r[4];
			container_chest_header_rects(32, 8, 576, chest_title(v), r);
			local.previous |= gutil_button_hit(&r[0], px, py);
			local.page |= gutil_button_hit(&r[2], px, py);
		} else if(py >= 16 && py < 48) {
			/* Hit targets follow the shared header boxes, so the pointer can
			 * never activate Next through the reserved notice slot. */
			struct menu_rect prev = menu_container_prev_box(0, 0);
			struct menu_rect next = menu_container_next_box(0, 0);
			local.previous |= px >= prev.x && px < prev.x + prev.w;
			bool sort_hit = container_menu_sort_supported(wc)
				&& px >= 596 - gutil_font_width("Sort", 16) - 12 && px < 596
				&& py < 40;
			local.page |= px >= next.x && px < next.x + next.w && !sort_hit;
		}
	}
	if(tab >= 0 && (unsigned)tab >= v->view_count) tab = -1;
	if(v->view_count > 1 && !v->menu.sort_open && (local.page || local.previous || tab >= 0) && !local.close && !local.suspended
	   && !v->menu.close_requested) {
		windowc_sort_interrupt(wc);
		v->menu.sort_focus = false;
		v->selection[v->view] = v->menu.selected;
		unsigned shown = v->view;
		/* Card 02: one press, one tab (menu_tab_step; wraps, both = stay);
		 * round 2: a pressed tab shows its own page. */
		v->view = tab >= 0 ? (unsigned)tab
			: menu_tab_step(v->view, v->view_count, local.previous, local.page);
		if(tab >= 0 ? v->view != shown : local.page != local.previous)
			audio_menu_event(MENU_SOUND_SECTION, time_get());
		v->menu.live_return = 0;
		v->menu.settle_valid = false; /* new slots under a resting pointer */
		fill_slots(v);
		v->menu.selected = v->selection[v->view] < v->count ? v->selection[v->view] : 0;
		v->menu.selection_origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
		v->menu.focus = (struct gutil_menu_focus) {.initialized = true};
		v->menu.repeat = (struct gutil_menu_repeat) {0};
		v->menu.pointer_on_slot = false;
		return false; /* Switching views never also clicks, drops or transfers. */
	}
	/* T13: the one-page split inventory keeps Previous/Next as the SAME
	 * section jump the full inventory uses (container_menu_update), never a
	 * page change -- PAGE_SWAP is the only way to Crafting. */
	if(v->type==WINDOW_TYPE_INVENTORY&&v->view_count==1) {
		if(!v->menu.sort_open&&(local.page||local.previous)&&!local.close)windowc_sort_interrupt(wc);
		if(!local.suspended&&!v->menu.close_requested
		   &&container_menu_section_step(&v->menu,v->slots,v->count,v->main_base,&local))
			return false;
	}
	/* Card 15: a one-page view (the single chest now) has no page to change,
	 * but -/+ is still an input that ends a running sort, as before. */
	if(v->view_count==1){if(!v->menu.sort_open&&(local.page||local.previous)&&!local.close)windowc_sort_interrupt(wc);local.page=local.previous=false;}
	return container_menu_step(&v->menu, v->slots, v->count, 0, 0,
		wc, window, &local, dt, send, user);
}

/* Sol review 10-31 item 1: the split inventory's "Crafting" row cell is a
 * page swap, but local_menu_host_update tests page_swap BEFORE
 * container_compact_step resolves the row click, so the click was eaten.
 * This pure query answers "does this frame's pointer press hit that cell",
 * from the same layout the painter and the step use, for the host to OR into
 * its page_swap test. */
bool container_compact_row_page_swap(const struct container_compact* v,
	const struct window_container* wc, const struct container_glyphs* glyphs,
	const struct container_input* in) {
	if(!v || !v->active || !wc || !glyphs || !in || v->type != WINDOW_TYPE_INVENTORY
	   || v->menu.sort_open || !(v->menu.focus.pointer_owner || !v->menu.focus.initialized))
		return false;
	struct container_input local = *in;
	local.pointer_valid = local.pointer_valid && local.pointer_x >= 0
		&& local.pointer_x < v->width && local.pointer_y >= 0 && local.pointer_y < v->height;
	struct input_player_frame frame;
	glyph_frame(glyphs, &frame);
	return container_row_click(CONTAINER_ROW_INVENTORY,
		inventory_get_picked_item(windowc_get_latest((struct window_container*)wc), NULL),
		false, &frame, 0, 0, v->width, v->height, &local) == CONTAINER_ROW_PAGE_SWAP;
}

void container_compact_player_glyphs(struct container_glyphs* glyphs,
	const struct input_player_frame* frame) {
	const enum input_button actions[] = {IB_GUI_QUICK_MOVE, IB_GUI_CLICK,
		IB_GUI_SPLIT, IB_GUI_DROP, IB_INVENTORY, IB_GUI_PREVIOUS, IB_GUI_PAGE,
		IB_GUI_PAGE_SWAP, IB_GUI_UP, IB_GUI_DOWN, IB_GUI_LEFT, IB_GUI_RIGHT};
	_Static_assert(sizeof(actions) / sizeof(actions[0]) == CONTAINER_PROMPT_COUNT,
		"one input role per container prompt");
	for(int k = 0; k < CONTAINER_PROMPT_COUNT; k++)
		/* The owner retains its last known controller through connection loss. */
		glyphs->symbols[k] = frame ? frame->glyphs[actions[k]] : -1;
}

void container_compact_owner_glyphs(unsigned player,
	struct container_glyphs* glyphs) {
	struct input_player_frame frame;
	input_prompt_frame(player, &frame);
	container_compact_player_glyphs(glyphs, &frame);
}

/* The global (player 1) container screens. Split panes go through
 * local_menu_host with their owner's frame (container_compact_owner_glyphs /
 * container_compact_player_glyphs). */
void container_compact_active_glyphs(struct container_glyphs* glyphs) {
	container_compact_owner_glyphs(0, glyphs);
}

/* The owner's resolved glyphs as a prompt frame for the shared hint row. */
void container_compact_glyph_frame(const struct container_glyphs* glyphs,
	struct input_player_frame* prompts) {
	*prompts = (struct input_player_frame) {0};
	for(int b = 0; b < IB_COUNT; b++) prompts->glyphs[b] = -1;
	prompts->glyphs[IB_GUI_CLICK] = glyphs->symbols[CONTAINER_PROMPT_PICK];
	prompts->glyphs[IB_INVENTORY] = glyphs->symbols[CONTAINER_PROMPT_BACK];
	prompts->glyphs[IB_GUI_SPLIT] = glyphs->symbols[CONTAINER_PROMPT_SPLIT];
	prompts->glyphs[IB_GUI_QUICK_MOVE] = glyphs->symbols[CONTAINER_PROMPT_QUICK];
	prompts->glyphs[IB_GUI_DROP] = glyphs->symbols[CONTAINER_PROMPT_DROP];
	prompts->glyphs[IB_GUI_PREVIOUS] = glyphs->symbols[CONTAINER_PROMPT_PREVIOUS];
	prompts->glyphs[IB_GUI_PAGE] = glyphs->symbols[CONTAINER_PROMPT_NEXT];
	prompts->glyphs[IB_GUI_PAGE_SWAP] = glyphs->symbols[CONTAINER_PROMPT_PAGE_SWAP];
	prompts->glyphs[IB_GUI_UP] = glyphs->symbols[CONTAINER_PROMPT_UP];
	prompts->glyphs[IB_GUI_DOWN] = glyphs->symbols[CONTAINER_PROMPT_DOWN];
	prompts->glyphs[IB_GUI_LEFT] = glyphs->symbols[CONTAINER_PROMPT_LEFT];
	prompts->glyphs[IB_GUI_RIGHT] = glyphs->symbols[CONTAINER_PROMPT_RIGHT];
}

/* The row's kind for this compact view. Chests and the paged generic views
 * (workbench) show the Section pair only when there is a section to change. */
static enum container_row_kind compact_row_kind(const struct container_compact* v) {
	if(v->type == WINDOW_TYPE_INVENTORY) return CONTAINER_ROW_INVENTORY;
	if(v->type == WINDOW_TYPE_FURNACE || v->type == WINDOW_TYPE_DISPENSER)
		return CONTAINER_ROW_MACHINE;
	return CONTAINER_ROW_STORAGE;
}

MENU_ONE_COPY static void rect(int x, int y, int width, int height,
	uint8_t gray, uint8_t alpha) {
	gfx_texture(false);
	gutil_texquad_col(x, y, 0, 0, 0, 0, width, height, gray, gray, gray, alpha);
	gfx_texture(true);
}

static void sidebar(int x, int y, const char* text) {
	int bottom = y + 114;
	while(*text) {
		char line[128];
		size_t n = 0, word = 0;
		while(text[n] && n < sizeof(line) - 1) {
			line[n] = text[n]; line[n + 1] = '\0';
			if(gutil_font_width(line, 16) > 112) break;
			if(text[n] == ' ') word = n;
			n++;
		}
		if(text[n] && word) n = word;
		if(!n) n = 1;
		line[n] = '\0';
		gutil_text(x, y, line, 16, true);
		text += n;
		while(*text == ' ') text++;
		y += 18;
		if(y > bottom) break;
	}
}

/* Approved machine layouts retain the work area and all 36 carried slots. */
static void machine_panel(int x,int y,int w,int h) {
 rect(x-2,y-2,w+4,h+4,17,255);
 gfx_bind_texture(&texture_gui_crafting);
 for(int yy=0;yy<h;yy+=32)for(int xx=0;xx<w;xx+=32){
  int dw=w-xx<32?w-xx:32,dh=h-yy<32?h-yy:32;
  gutil_texquad(x+xx,y+yy,150,62,(dw+1)/2,(dh+1)/2,dw,dh);
 }
 rect(x,y,w,3,255,153);rect(x,y,3,h,255,153);
 rect(x,y+h-3,w,3,85,255);rect(x+w-3,y,3,h,85,255);
}

/* Ellipsize in place so a long item name (either pack font) stays inside its
 * column instead of running under the slots. `label` has room for "...". */
MENU_ONE_COPY static void container_fit_label(char* label,int width) {
 if(gutil_font_width(label,14)<=width)return;
 size_t n=strlen(label);int dots=gutil_font_width("...",14);
 while(n&&gutil_font_width(label,14)>width-dots)label[--n]=0;
 memcpy(label+n,"...",4);
}

/* T13 page header (design-round-1026e render_cavex.py pagehdr, V1 with the
 * maintainer's 2026-10-27 change: no lead glyph). Light: active page yellow
 * 255,255,160 + shadow + 2 px underline, other page and bar grey 150. Ink:
 * active ink 64 on a pale plate + underline, other page and bar grey 128. */
static void rect_rgb(int x,int y,int w,int h,uint8_t r,uint8_t g,uint8_t b,uint8_t a) {
 gfx_texture(false);gutil_texquad_col(x,y,0,0,0,0,w,h,r,g,b,a);gfx_texture(true);
}
int container_page_header_width(bool light) {
 int gap=light?10:6;
 return gutil_font_width("Inventory",16)+gap+gutil_font_width("|",16)+gap
  +gutil_font_width("Crafting",16);
}
int container_page_header_y(bool full) {
 return full?24:20;
}
int container_page_header(int x,int y,bool crafting,bool light) {
 static const char* names[2]={"Inventory","Crafting"};
 int gap=light?10:6,at=x;
 uint8_t dim=light?150:128;
 for(int k=0;k<2;k++) {
  int w=gutil_font_width(names[k],16);bool active=(k==1)==crafting;
  if(active&&!light)rect(at-3,y-3,w+6,22,255,110);
  if(active&&light)gutil_text_rgb(at,y,names[k],16,true,255,255,160);
  else if(active)gutil_text_rgb(at,y,names[k],16,false,64,64,64);
  else gutil_text_rgb(at,y,names[k],16,light,dim,dim,dim);
  if(active)rect_rgb(at,y+18,w,2,light?255:64,light?255:64,light?160:64,255);
  at+=w;
  if(!k){at+=gap;gutil_text_rgb(at,y,"|",16,light,dim,dim,dim);at+=gutil_font_width("|",16)+gap;}
 }
 return at-x;
}

/* DESIGN-BUILD 11-22: the armour placeholder glyph (container_compact.h). */
void container_armour_ghost(int x, int y, int extent, int piece) {
	static const uint8_t* seen_data;
	static uint32_t seen_generation;
	static bool seen, outline;
	uint32_t generation = tex_map_live_generation();
	if(!seen || seen_data != texture_items.data || seen_generation != generation) {
		seen = true;
		seen_data = texture_items.data;
		seen_generation = generation;
		outline = false;
		/* the pack has Beta's outlines when all four cells hold pixels */
		if(texture_items.data && texture_items.width >= 16 && texture_items.height >= 16) {
			int s = (int)texture_items.width / 16;
			outline = true;
			for(int k = 0; k < 4 && outline; k++) {
				bool any = false;
				for(int v = 0; v < s && !any; v++)
					for(int u = 0; u < s && !any; u++) {
						uint8_t c[4];
						tex_gfx_lookup(&texture_items, 15 * s + u, k * s + v, c);
						any = c[3] >= 128;
					}
				outline = any;
			}
		}
	}
	if(piece < 0 || piece > 3)
		return;
	gfx_bind_texture(&texture_items);
	if(outline)
		/* SPLITINV-MATCH: the pack's own outline art in its own colour, as
		 * the pictures (hb_full.py armour: DARK 25,32,34 = Beta's texels).
		 * It was tinted 66/255, which made Beta's dark art near black. */
		gutil_texquad_col(x + 3, y + 3, 240, 16 * piece, 16, 16, extent - 6, extent - 6, 255, 255, 255, 255);
	else {
		gfx_blending(MODE_BLEND);
		gutil_texquad_col(x + 3, y + 3, 32, 16 * piece, 16, 16, extent - 6, extent - 6, 70, 70, 70, 150);
		gfx_blending(MODE_OFF);
	}
}

/* The inventory portrait box, viewport-local: full = Beta's 80x112 box,
 * split (T13 V1) = 58x104 beside the 26 px armour column. */
static void inventory_portrait_box(const struct container_compact* v,int* x,int* y,int* w,int* h) {
 bool full=v->height>=480;
 *x=(v->width-640)/2+(full?228:74);
 *y=(v->height-(full?480:240))/2+(full?63:46);
 *w=full?80:58;*h=full?112:104;
}

void container_inventory_look(const struct container_compact* v,struct portrait_look* out) {
 int x,y,w,h;inventory_portrait_box(v,&x,&y,&w,&h);
 bool has=false;float tx=0,ty=0;
 if(v->menu.pointer_available&&v->menu.focus.pointer_owner){
  has=true;tx=v->menu.pointer_x;ty=v->menu.pointer_y;
 } else if(v->menu.selected<v->count){
  const struct container_slot* slot=&v->slots[v->menu.selected];
  float half=container_slot_extent(&v->menu,slot)*0.5F;
  has=true;tx=slot->x+half;ty=slot->y+half;
 }
 *out=portrait_look_at(portrait_frame_of(x,y,w,h),has,tx,ty);
}

/* Full: Beta's 80x112 box. Split (T13 V1): 58x104 next to the 26 px armor
 * column, the model scaled by height so the whole figure stays inside. */
/* UI card 13: the portrait painter itself, with the look given by the caller
 * (the crafting station computes it from its own focus). Wave 2 (11-22): it
 * paints the FIGURE only; the caller draws what stands behind it (black in
 * the inventory and the station, the kit's grey well on the full-screen
 * creative Inventory tab). */
void container_inventory_portrait(struct window_container* wc,int x,int y,int w,int h,const struct portrait_look* look) {
#ifdef GFX_3D_ELEMENTS
 struct inventory* inv=windowc_get_latest(wc);
 /* GuiInventory.java:40-52: translate to the FEET, scale, pitch the whole
  * figure about the feet, then (RenderLiving.java:39 rotateCorpse) turn the
  * body. At rest this is the old matrix (feet 18 skin px below the old
  * centre, lifted back by 28 = 18 + the old 10). */
 struct portrait_frame f=portrait_frame_of(x,y,w,h);
 mat4 view;glm_translate_make(view,(vec3){f.feet_x,f.feet_y,0});
 glm_scale(view,(vec3){f.scale,-f.scale,1});
 glm_rotate_x(view,glm_rad(look->figure_pitch),view);glm_rotate_y(view,glm_rad(look->body_yaw),view);
 glm_translate(view,(vec3){0,28,0});
 struct item_data held,helmet,chest,legs,boots;
 gfx_depth_range(0.1F,0.2F);
 gfx_write_buffers(true,true,true);
 render_model_player(view,look->head_pitch,look->head_yaw,0,0,
  inventory_get_hotbar_item(inv,&held)?&held:NULL,
  inventory_get_slot(inv,INVENTORY_SLOT_ARMOR,&helmet)?&helmet:NULL,
  inventory_get_slot(inv,INVENTORY_SLOT_ARMOR+1,&chest)?&chest:NULL,
  inventory_get_slot(inv,INVENTORY_SLOT_ARMOR+2,&legs)?&legs:NULL,
  inventory_get_slot(inv,INVENTORY_SLOT_ARMOR+3,&boots)?&boots:NULL,
  /* SKINS: the doll wears the skin of the profile owning this inventory. */
  tex_player_skin(wc==gstate.players[1].windows[WINDOWC_INVENTORY]));
 gfx_write_buffers(true,false,false);gfx_depth_range(0.0F,1.0F);
 gfx_matrix_modelview(GLM_MAT4_IDENTITY);
#else
 (void)wc;(void)x;(void)y;(void)w;(void)h;(void)look;
#endif
}
/* Full: Beta's 80x112 box. Split (T13 V1): 58x104 next to the 26 px armor
 * column, the model scaled by height so the whole figure stays inside. */
static void inventory_portrait(const struct container_compact* v,struct window_container* wc,struct inventory* inv,int x,int y,int w,int h) {
 (void)inv; /* the portrait reads the window itself */
 struct portrait_look look;container_inventory_look(v,&look);
 rect(x,y,w,h,0,255);
 container_inventory_portrait(wc,x,y,w,h,&look);
}

void container_inventory_render(const struct container_compact* v,struct window_container* wc,
 int x,int y,const struct input_player_frame* prompts) {
 bool full=v->height>=480;
 int ox=x+(v->width-640)/2,oy=y+(v->height-(full?480:240))/2;
 struct inventory* inv=windowc_get_latest(wc);bool held=inventory_get_picked_item(inv,NULL);
 rect(x,y,v->width,v->height,0,180);
 /* ci-1101/07: the full panel starts at 46 (B3 had 30) so the header above
  * it is TV-safe (y 24..44); it ends at 361 so machine_panel's 2 px outer
  * border (rect y-2 .. y+h+2) stops at 363, the hearts row, without touching
  * it (Sol R2) -- its top 16 px held nothing (the armour column starts at 63). */
 machine_panel(ox+(full?134:32),oy+(full?46:8),full?372:576,full?315:188);
 /* T13 approved V1: the page header replaces the in-panel title. Full: centred
  * over the washed world above the panel; split: inside the panel at 44,20. */
 if(full)container_page_header(ox+320-container_page_header_width(true)/2,oy+container_page_header_y(true),false,true);
 else container_page_header(ox+44,oy+container_page_header_y(false),false,false);
 if(full)inventory_portrait(v,wc,inv,ox+228,oy+63,80,112);
 else inventory_portrait(v,wc,inv,ox+74,oy+46,58,104);
 gfx_bind_texture(&texture_gui_crafting);
 if(full)gutil_texquad(ox+386,oy+95,90,35,22,15,28,20);
 else gutil_texquad(ox+194,oy+80,90,35,22,15,22,16);
 /* T12: no "Recipes" button; PAGE_SWAP opens the Crafting page. */
 for(size_t k=0;k<v->count;k++){
  int sx=x+v->slots[k].x,sy=y+v->slots[k].y,extent=container_slot_extent(&v->menu,&v->slots[k]);
  gfx_bind_texture(&texture_gui_crafting);gutil_texquad(sx,sy,29,16,18,18,extent,extent);
  struct item_data item;
  if((k!=v->menu.selected||!held||(v->menu.pointer_available&&v->menu.pointer_on_slot))&&inventory_get_slot(inv,v->slots[k].slot,&item))
   gutil_draw_item_sized(&item,sx+2,sy+2,extent-4,1);
 }
 const struct container_slot* sel=&v->slots[v->menu.selected];int extent=container_slot_extent(&v->menu,sel);
 struct gutil_button_bounds bounds={x+sel->x,y+sel->y,extent,extent};
 if(!v->menu.sort_focus)gutil_menu_focus_border(&bounds);
 struct item_data item;
 if(inventory_get_picked_item(inv,&item)){
  if(v->menu.pointer_available&&v->menu.pointer_on_slot)gutil_draw_item(&item,x+v->menu.pointer_x-16,y+v->menu.pointer_y-16,0);
  else gutil_draw_item_sized(&item,bounds.x+2,bounds.y+2,extent-4,0);
 }
 char label[128];container_menu_label(&v->menu,wc,sel->slot,label,sizeof label);
 char* wear=full?NULL:strstr(label," - Wear ");
 int lw=full?324:204;
 if(wear){*wear=0;wear+=3;container_fit_label(wear,lw);gutil_text_rgb(ox+44+(204-gutil_font_width(wear,14))/2,oy+174,wear,14,false,GUTIL_INK_RGB);}
 container_fit_label(label,lw);
 gutil_text_rgb(ox+(full?158:44)+(lw-gutil_font_width(label,14))/2,oy+(full?179:156),label,14,false,GUTIL_INK_RGB);
 container_row_draw(CONTAINER_ROW_INVENTORY,held,false,prompts,x,y,v->width,v->height);
 container_menu_sort_render(&v->menu,wc,x,y,v->width,v->height,prompts);
}
/* ---- UI card 02: the dispenser (one hotbar) ------------------------------ */
int container_compact_boxes(const struct container_compact* v,
	struct gutil_button_bounds* out) {
	if(!v || !v->active)
		return 0;
	bool full = v->height >= 480;
	int ox = (v->width - 640) / 2, oy = (v->height - (full ? 480 : 240)) / 2;
	if(v->type == WINDOW_TYPE_CHEST || v->type == WINDOW_TYPE_FURNACE) {
		/* UI card 15: the dispenser's 388 px box full screen (the furnace's
		 * is 6 rows taller for the whole round 4 art: rows 24..343); split,
		 * two boxes in pane rows 24..128 -- the chest's two 9-wide boxes
		 * centred, the furnace on the dispenser's machine + bag boxes. */
		if(full) {
			out[0] = (struct gutil_button_bounds) {ox + 126, oy + 24, 388,
				v->type == WINDOW_TYPE_FURNACE ? 320 : 314};
			out[1] = (struct gutil_button_bounds) {0, 0, 0, 0};
			return 1;
		}
		/* r20-fable-chest-split / -furnace-split: two 284 x 158 boxes,
		 * 6 px apart, centred, on rows b+7 .. b+164 */
		oy += container_compact_pane_base(v);
		out[0] = (struct gutil_button_bounds) {ox + 33, oy + 7, 284, 158};
		out[1] = (struct gutil_button_bounds) {ox + 323, oy + 7, 284, 158};
		return 2;
	} else if(v->type != WINDOW_TYPE_DISPENSER)
		return 0;
	if(full) {
		/* 388 wide on the hotbar's columns, rows 24..337: TV-safe top, and
		 * the bottom edge 25 px above the hearts (363). */
		out[0] = (struct gutil_button_bounds) {ox + 126, oy + 24, 388, 314};
		out[1] = (struct gutil_button_bounds) {0, 0, 0, 0};
		return 1;
	}
	/* r21-fable-dispenser-split-2: a 134 px box for the nine 40 px slots and
	 * the chest's 284 px Inventory box, 6 px apart, centred, rows b+7..b+164 */
	oy += container_compact_pane_base(v);
	out[0] = (struct gutil_button_bounds) {ox + 108, oy + 7, 134, 158};
	out[1] = (struct gutil_button_bounds) {ox + 248, oy + 7, 284, 158};
	return 2;
}

/* ---- UI card 02 round 2: a locked view's pointer controls ---------------- */
bool container_compact_locked(const struct container_compact* v) {
	return v && v->active && v->menu.live_count != 0;
}

static void compact_fill_sort_menu(const struct container_compact* v,
	const struct window_container* wc, struct container_menu* out) {
	out->sort_entry_x = out->sort_entry_y = out->sort_entry_w = out->sort_entry_h = 0;
	out->sort_panel_x = out->sort_panel_y = out->sort_panel_w = out->sort_panel_h = 0;
	out->sort_entry_font = 0;
	if(!v || !v->active || !container_compact_locked(v)
	   || v->type != WINDOW_TYPE_CHEST || out->sort_disabled)
		return;
	if(wc) {
		if(!container_menu_sort_enabled(out, wc))
			return;
	} else {
		struct window_container probe = {.type = v->type, .slot_count = v->main_base + 36};
		if(!container_menu_sort_enabled(out, &probe))
			return;
	}
	if(v->height >= 480) {
		/* Full-screen chest (storage_render): light card 388x314 at ox+126, oy+24.
		 * Large Chest tabs sit at ox+332..ox+500, oy+30..oy+56; title ends at
		 * ox+266 ("Large Chest") or ox+198 ("Chest"). Sort sits cleanly left of
		 * tabs (ox+270) for Large Chest or right-aligned (ox+444) for Single Chest. */
		int ox = (v->width - 640) / 2, oy = (v->height - 480) / 2;
		int sw = gutil_font_width("Sort", 16) + 12;
		out->sort_compact = false;
		out->sort_entry_x = v->view_count > 1 ? ox + 332 - 6 - sw : ox + 500 - sw;
		out->sort_entry_y = oy + 32;
		out->sort_entry_w = sw;
		out->sort_entry_h = 24;
		out->sort_entry_font = 16;
		out->sort_panel_x = ox + 146;
		out->sort_panel_y = oy + 68;
		out->sort_panel_w = 348;
		out->sort_panel_h = 224;
		return;
	}
	/* Split-screen chest (split20_render): box[0] 284x158 at ox+33, b+7.
	 * Large Chest "1"/"2" tabs sit at ox+254..ox+308, b+9..b+26; title ends at
	 * ox+146 ("Large Chest") or ox+89 ("Chest"). Sort sits cleanly left of
	 * tabs (ox+201) for Large Chest or right-aligned (ox+261) for Single Chest. */
	int ox, by;
	split20_origin(v, &ox, &by);
	int sw = gutil_font_width("Sort", 14) + 10;
	out->sort_compact = true;
	out->sort_entry_x = v->view_count > 1 ? ox + 254 - 6 - sw : ox + 308 - sw;
	out->sort_entry_y = by + 9;
	out->sort_entry_w = sw;
	out->sort_entry_h = 17;
	out->sort_entry_font = 14;
	out->sort_panel_x = ox + 146;
	out->sort_panel_y = by + 7;
	out->sort_panel_w = 348;
	out->sort_panel_h = 164;
}

void container_compact_sort_layout(struct container_compact* v,
	const struct window_container* wc) {
	if(!v) return;
	compact_fill_sort_menu(v, wc, &v->menu);
}

bool container_compact_tab_strip(const struct container_compact* v, int x,
	int y, struct menu_tab_strip* out) {
	if(!out)
		return false;
	*out = (struct menu_tab_strip) {0};
	if(!container_compact_locked(v) || v->view_count <= 1
	   || v->view_count > CONTAINER_COMPACT_VIEWS || v->tabs.w <= 0)
		return false;
	int widths[CONTAINER_COMPACT_VIEWS];
	for(unsigned k = 0; k < v->view_count; k++)
		widths[k] = v->tabs.width[k];
	return menu_tab_strip_layout((struct menu_rect) {x + v->tabs.x,
		y + v->tabs.y, v->tabs.w, v->tabs.h}, widths, (int)v->view_count,
		(int)v->view, v->tabs.gap, v->tabs.flags, out);
}

/* r20 split: the locked row in the pane's band (glyphs b+178 .. b+201); the
 * Large Chest's paged pair reads "Chest 1 / 2". ONE layout for the painter
 * and the pointer. (x, y) = the pane's origin. */
static int split20_row(const struct container_compact* v, bool held,
	const struct input_player_frame* frame, int x, int y,
	struct gutil_hint_row* row,
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS]) {
	struct gutil_button_bounds band = container_compact_split20_band(v);
	band.x += x;
	band.y += y;
	return container_row_layout_band(compact_row_kind(v), held,
		v->view_count > 1, v->type == WINDOW_TYPE_CHEST ? "Chest 1 / 2" : NULL,
		frame, band, true, row, actions);
}

static struct gutil_button_bounds compact_bounds(struct menu_rect r) {
	return (struct gutil_button_bounds) {r.x, r.y, r.w, r.h};
}

int container_compact_control_at(const struct container_compact* v, bool held,
	const struct input_player_frame* frame, float px, float py,
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS]) {
	if(!container_compact_locked(v))
		return CONTAINER_CONTROL_NONE;
	struct menu_tab_strip strip;
	if(container_compact_tab_strip(v, 0, 0, &strip)) {
		/* CHESTTAB: the pointer takes a tab's drawn FACE, never its layout
		 * rectangle. The kit painter (gutil_tab_strip_draw, full screen)
		 * draws a closed tab GUTIL_TAB_DROP rows lower, so the rows above it
		 * are empty ground (the kit's own rule: gutil_tab_face). The split
		 * "1" "2" tabs are painted here over their whole rectangle. */
		if(!container_compact_split20(v))
			for(int k = 0; k < strip.count; k++) {
				struct gutil_button_bounds f = gutil_tab_face(
					compact_bounds(strip.tabs[k]), k == strip.active);
				strip.tabs[k] = (struct menu_rect) {f.x, f.y, f.width, f.height};
			}
		/* round 3: a tall kit tab is hit only on its painted pixels (the
		 * frame's notched top corners are ground); the small split "1" "2"
		 * tabs are whole rectangles */
		bool faces = !container_compact_split20(v) && strip.count > 0
			&& strip.tabs[strip.active].h >= GUTIL_TAB_JOIN_MIN_H;
		int hit = faces ? menu_tab_strip_hit_faces(&strip, px, py)
			: menu_tab_strip_hit(&strip, px, py);
		if(hit == MENU_TAB_HIT_PREV)
			return CONTAINER_COMPACT_CONTROL_PREV;
		if(hit == MENU_TAB_HIT_NEXT)
			return CONTAINER_COMPACT_CONTROL_NEXT;
		if(hit >= 0)
			return CONTAINER_COMPACT_CONTROL_TAB + hit;
	}
	if(!v->menu.sort_open && v->menu.sort_entry_w > 0 && v->menu.sort_entry_h > 0
	   && gutil_button_hit(&(struct gutil_button_bounds) {v->menu.sort_entry_x,
		v->menu.sort_entry_y, v->menu.sort_entry_w, v->menu.sort_entry_h}, px, py))
		return CONTAINER_COMPACT_CONTROL_SORT;
	if(container_compact_split20(v)) {
		/* r20: the same row, in the pane's own band (split20_row) */
		struct gutil_hint_row row;
		if(!split20_row(v, held, frame, 0, 0, &row, actions))
			return CONTAINER_CONTROL_NONE;
		int hit = gutil_hint_row_hit(&row, px, py);
		return hit >= 0 && hit < CONTAINER_ROW_LOCKED_ITEMS
			&& actions[hit] != CONTAINER_ROW_MOVE
			? CONTAINER_COMPACT_CONTROL_ROW + hit : CONTAINER_CONTROL_NONE;
	}
	int item = container_row_hit_locked(compact_row_kind(v), held,
		v->view_count > 1, frame, 0, 0, v->width, v->height, px, py, actions);
	return item >= 0 ? CONTAINER_COMPACT_CONTROL_ROW + item
					 : CONTAINER_CONTROL_NONE;
}

void container_compact_controls_draw(const struct container_compact* v,
	bool held, const struct input_player_frame* frame, int x, int y,
	const char* const* labels) {
	if(!container_compact_locked(v))
		return;
	if(container_compact_split20(v)) {
		struct gutil_hint_row row;
		enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
		if(split20_row(v, held, frame, x, y, &row, actions))
			gutil_hint_row_draw(&row);
		/* r20-fable-dchest-split: the "1" "2" tabs are small INSET tabs in the
		 * title row (FD.tab, 26 x 17): dark top / left, light bottom / right,
		 * the shown half's face light (206) with dark ink, the other mid grey
		 * (139) with white shadowed ink; 14 px digits. The same rects the
		 * pointer hit-tests (container_compact_tab_strip). */
		struct menu_tab_strip tabs;
		if(container_compact_tab_strip(v, x, y, &tabs)) {
			int e = GFX_GUI_SCALE;
			for(int k = 0; k < tabs.count; k++) {
				struct menu_rect r = tabs.tabs[k];
				bool lit = k == tabs.active;
				uint8_t face = lit ? 206 : 139;
				gfx_texture(false);
				gutil_texquad_col(r.x, r.y, 0, 0, 0, 0, r.w, r.h, 0x37, 0x37, 0x37, 255);
				gutil_texquad_col(r.x + e, r.y + e, 0, 0, 0, 0, r.w - e, r.h - e, 255, 255, 255, 255);
				gutil_texquad_col(r.x + e, r.y + e, 0, 0, 0, 0, r.w - 2 * e, r.h - 2 * e, face, face, face, 255);
				gfx_texture(true);
				if(!labels || !labels[k])
					continue;
				int tx = r.x + (r.w - gutil_font_width(labels[k], 14)) / 2;
				if(lit) gutil_text_rgb(tx, r.y + 1, labels[k], 14, false, 56, 56, 56);
				else gutil_text(tx, r.y + 1, labels[k], 14, true);
			}
			/* a strip that declares arrows or page dots keeps the shared ones */
			struct gutil_button_bounds none = {0, 0, 0, 0}, dots[CONTAINER_COMPACT_VIEWS];
			for(int k = 0; k < tabs.dot_count; k++)
				dots[k] = compact_bounds(tabs.dots[k]);
			gutil_tab_strip_draw(&(struct gutil_tab_strip) {.count = 0, .active = tabs.active,
				.focus = -1, .tabs = &none, .prev = compact_bounds(tabs.prev),
				.next = compact_bounds(tabs.next), .dots = dots, .dot_count = tabs.dot_count});
		}
		return;
	}
	container_row_draw_locked(compact_row_kind(v), held, v->view_count > 1,
		frame, x, y, v->width, v->height);
	struct menu_tab_strip strip;
	if(!container_compact_tab_strip(v, x, y, &strip))
		return;
	struct gutil_button_bounds tabs[CONTAINER_COMPACT_VIEWS],
		dots[CONTAINER_COMPACT_VIEWS];
	for(int k = 0; k < strip.count; k++) {
		tabs[k] = compact_bounds(strip.tabs[k]);
		dots[k] = compact_bounds(strip.dots[k]);
	}
	gutil_tab_strip_draw(&(struct gutil_tab_strip) {.count = strip.count,
		.active = strip.active, .focus = -1, .tabs = tabs, .labels = labels,
		.prev = compact_bounds(strip.prev), .next = compact_bounds(strip.next),
		.dots = dots, .dot_count = strip.dot_count});
}

MENU_ONE_COPY static void dispenser_fit(char* label, int size, int width) {
	if(gutil_font_width(label, size) <= width) return;
	size_t n = strlen(label);
	int dots = gutil_font_width("...", size);
	while(n && gutil_font_width(label, size) > width - dots) label[--n] = 0;
	memcpy(label + n, "...", 4);
}

/* The owner of this view: the session that opened it (local_menu_host_open
 * and the player 1 screen adapter both set menu.sort_owner). */
static const struct client_session* compact_owner(const struct container_compact* v) {
	return v->menu.sort_owner ? v->menu.sort_owner : &gstate.players[0];
}
static unsigned compact_owner_index(const struct container_compact* v) {
	return v->menu.sort_owner == &gstate.players[1] ? 1 : 0;
}

static void dispenser_render(const struct container_compact* v, struct window_container* wc,
	int x, int y, const struct input_player_frame* prompts) {
	/* FULL SCREEN only: a split pane's dispenser is split20_render (r21), so
	 * the old split branches of this painter were unreachable and are gone
	 * (size pass, DESIGN-BUILD 11-22). */
	struct gutil_button_bounds box[2];
	int boxes = container_compact_boxes(v, box);
	for(int k = 0; k < boxes; k++) {
		box[k].x += x; box[k].y += y;
		gutil_light_card(&box[k]);
	}
	const int title = 16;
	gutil_text_rgb(box[0].x + 16, box[0].y + 12, "Dispenser", 16, false, GUTIL_INK_RGB);
	int bag_title_x = box[0].x + 16, bag_title_y = box[0].y + 160;
	int name_right = box[0].x + box[0].width - 16;
	gutil_text_rgb(bag_title_x, bag_title_y, "Inventory", title, false, GUTIL_INK_RGB);

	struct inventory* inv = windowc_get_latest(wc);
	bool held = inventory_get_picked_item(inv, NULL);
	bool on_pointer = v->menu.pointer_available && v->menu.pointer_on_slot;
	/* The box draws its 36 cells; the 9 live descriptors belong to the HUD. */
	for(size_t k = 0; k < v->count; k++) {
		if(container_menu_live_index(&v->menu, k) >= 0) continue;
		int sx = x + v->slots[k].x, sy = y + v->slots[k].y;
		int extent = container_slot_extent(&v->menu, &v->slots[k]);
		gfx_bind_texture(&texture_gui_crafting);
		gutil_texquad(sx, sy, 29, 16, 18, 18, extent, extent);
		struct item_data item;
		if((k != v->menu.selected || !held || on_pointer)
		   && inventory_get_slot(inv, v->slots[k].slot, &item)) {
			if(extent >= 36) gutil_draw_item(&item, sx + (extent - 32) / 2, sy + (extent - 32) / 2, 1);
			else gutil_draw_item_sized(&item, sx + 2, sy + 2, extent - 4, 1);
		}
	}
	const struct container_slot* sel = &v->slots[v->menu.selected];
	int extent = container_slot_extent(&v->menu, sel);
	int live = container_menu_live_index(&v->menu, v->menu.selected);
	/* The item name. Full screen, machine slot: Beta's tooltip plate beside
	 * the 3x3 (as drawn). Everything else -- bag and live slots, status
	 * lines, a name too long for the plate -- goes to the right end of the
	 * Inventory row, so nothing ever covers the hearts. */
	char label[128];
	container_menu_label(&v->menu, wc, sel->slot, label, sizeof label);
	if(label[0]) {
		int tip_x = box[0].x + 264, tip_y = box[0].y + 38, tip_room = box[0].x + box[0].width - 14 - tip_x - 12;
		if(sel->slot < v->main_base && gutil_font_width(label, 16) <= tip_room) {
			int tw = gutil_font_width(label, 16) + 12;
			gfx_texture(false);
			/* [740c583 GuiContainer.drawScreen tooltip]: 0xF0100010 plate,
			 * 0x505000FF -> 0x5028007F border (flat mid tone here). */
			gutil_texquad_col(tip_x, tip_y, 0, 0, 0, 0, tw, 24, 16, 0, 16, 255);
			gutil_texquad_col(tip_x + 2, tip_y + 2, 0, 0, 0, 0, tw - 4, 20, 60, 0, 191, 255);
			gutil_texquad_col(tip_x + 4, tip_y + 4, 0, 0, 0, 0, tw - 8, 16, 16, 0, 16, 255);
			gfx_texture(true);
			gutil_text(tip_x + 6, tip_y + 4, label, 16, true);
		} else {
			int room = name_right - bag_title_x - gutil_font_width("Inventory", title) - 10;
			dispenser_fit(label, title, room);
			gutil_text_rgb(name_right - gutil_font_width(label, title), bag_title_y, label, title, false, GUTIL_INK_RGB);
		}
	}
	/* The hint row (and a paged view's tab strip): the layout the step
	 * hit-tests (container_compact_control_at). */
	container_compact_controls_draw(v, held, prompts, x, y, NULL);
	/* ONE hotbar: the owner's live HUD, showing THIS window's hotbar, with
	 * the highlight when the focus is on it and no held-slot frame. */
	struct hud_menu_hotbar bar = {.x = x, .y = y, .window = wc,
		.hotbar_base = (unsigned)(v->main_base + 27), .focus = live,
		.hide_item = held && live >= 0 && !on_pointer ? live : -1};
	hud_menu_draw_hotbar(compact_owner(v), v->width, v->height, &bar);
	if(live < 0) gutil_slot_frame(x + sel->x, y + sel->y, extent);
	struct item_data item;
	if(inventory_get_picked_item(inv, &item)) {
		if(on_pointer) gutil_draw_item(&item, x + v->menu.pointer_x - 16, y + v->menu.pointer_y - 16, 0);
		else if(extent >= 36) gutil_draw_item(&item, x + sel->x + (extent - 32) / 2, y + sel->y + (extent - 32) / 2, 0);
		else gutil_draw_item_sized(&item, x + sel->x + 2, y + sel->y + 2, extent - 4, 0);
	}
}

/* ---- UI card 15: chest, Large Chest and furnace (one hotbar) -------------
 * The item name. Full screen, a box slot holding an item with no status
 * line: Beta's tooltip plate beside the slot (bE-fable-dchest-2-hb2: right
 * of the slot, 6 px down) when it fits inside the box. Everything else --
 * live hotbar cells (a plate there would cover the hearts), a held stack,
 * a status line, a name too long, every split pane -- goes to the right end
 * of the "Inventory" title, so nothing covers the hearts or the hotbar.
 * Formatted and fitted only when what it shows CHANGES (one cache per
 * owner), never per frame. */
struct storage_name {
	uint32_t key;
	char text[128];
	int16_t x, y, w;
	uint8_t size;
	bool plate;
};
static struct storage_name storage_names[2];
static const struct storage_name* storage_name(const struct container_compact* v,
	struct window_container* wc, const struct gutil_button_bounds* inv_title,
	const struct gutil_button_bounds* box) {
	struct storage_name* n = &storage_names[compact_owner_index(v)];
	struct inventory* inv = windowc_get_latest(wc);
	const struct container_slot* sel = &v->slots[v->menu.selected];
	struct item_data item = {0}, held = {0};
	bool has = inventory_get_slot(inv, sel->slot, &item);
	bool holding = inventory_get_picked_item(inv, &held);
	uint32_t h = 2166136261u;
#define MIX(x) do { h ^= (uint32_t)(x); h *= 16777619u; } while(0)
	MIX(v->type); MIX(v->view); MIX(v->menu.selected); MIX(v->width); MIX(v->height);
	MIX(sel->slot); MIX(has ? item.id : 0xFFFF); MIX(has ? item.durability : 0);
	MIX(holding ? held.id : 0xFFFF); MIX(holding ? held.durability : 0);
	MIX(v->menu.suspended); MIX(v->menu.close_requested); MIX(v->menu.return_blocked);
	MIX(v->menu.send_failed); MIX(v->menu.server_wait); MIX(wc->sort.status);
	MIX(wc->quick_pending); MIX(wc->correction_pending); MIX(wc->transaction_reply_pending);
	MIX(inv_title->x); MIX(inv_title->y); MIX(inv_title->width); MIX(inv_title->height);
#undef MIX
	if(h == n->key)
		return n;
	n->key = h;
	container_menu_label(&v->menu, wc, sel->slot, n->text, sizeof n->text);
	bool status = v->menu.suspended || v->menu.close_requested || v->menu.return_blocked
		|| v->menu.send_failed || wc->quick_pending || wc->sort.status != WINDOW_SORT_IDLE;
	n->plate = false;
	if(v->height >= 480 && has && !holding && !status
	   && container_menu_live_index(&v->menu, v->menu.selected) < 0) {
		int e = container_slot_extent(&v->menu, sel);
		int tw = gutil_font_width(n->text, 16) + 12;
		int tx = sel->x + e + 4, ty = sel->y + 6;
		if(tx + tw <= box->x + box->width - 6) {
			n->plate = true;
			n->x = (int16_t)tx; n->y = (int16_t)ty; n->w = (int16_t)tw; n->size = 16;
			return n;
		}
	}
	/* the Inventory title row: the name right-aligned after "Inventory" */
	n->size = (uint8_t)inv_title->height;
	int room = inv_title->width - gutil_font_width("Inventory", n->size) - 10;
	dispenser_fit(n->text, n->size, room > 0 ? room : 0);
	n->w = (int16_t)gutil_font_width(n->text, n->size);
	n->x = (int16_t)(inv_title->x + inv_title->width - n->w);
	n->y = (int16_t)inv_title->y;
	return n;
}

/* The flame and the arrow, server values only (display; Bucket A timing is
 * the server's). Beta GuiFurnace.drawGuiContainerBackgroundLayer
 * (GuiFurnace.java:26-32): while burning, the flame is the burn time scaled
 * to 12 px and revealed bottom-up (two rows extra) in the 14-px box at
 * (56, 36), sprite column 176; the arrow is the cook progress scaled to
 * 24 px and revealed left-to-right (one column extra) at (79, 34), sprite
 * (176, 14). TileEntityFurnace.java:89-98 scales cook time by 200 and
 * burn time by the current item's burn time (200 when that is 0). Clamped
 * to the sprite (a stale window value must not draw outside it). */
static int furnace_flame(const struct window_container* wc) {
	int cibt = wc->furnace_current_item_burn ? wc->furnace_current_item_burn : 200;
	int flame = wc->furnace_burn_time * 12 / cibt;
	return flame < 0 ? 0 : flame > 12 ? 12 : flame;
}
static int furnace_arrow(const struct window_container* wc) {
	int arrow = wc->furnace_cook_time * 24 / 200;
	return arrow < 0 ? 0 : arrow > 24 ? 24 : arrow;
}
static void furnace_progress(const struct container_compact* v,
	struct window_container* wc, int x, int y) {
	bool full = v->height >= 480;
	int ox = x + (v->width - 640) / 2, oy = y + (v->height - (full ? 480 : 240)) / 2;
	int flame = furnace_flame(wc), arrow = furnace_arrow(wc);
	gfx_bind_texture(&texture_gui_furnace);
	if(full) {
		/* the whole round 4 art: furnace.png (40,12)..(150,76) at 2x, 210,56 */
		int ax = ox + 210, ay = oy + 56;
		gutil_texquad(ax, ay, 40, 12, 110, 64, 220, 128);
		if(wc->furnace_burn_time > 0)
			gutil_texquad(ax + (56 - 40) * 2, ay + (36 + 12 - flame - 12) * 2,
				176, 12 - flame, 14, flame + 2, 28, (flame + 2) * 2);
		gutil_texquad(ax + (79 - 40) * 2, ay + (34 - 12) * 2, 176, 14,
			arrow + 1, 16, (arrow + 1) * 2, 32);
		return;
	}
	/* split (r20-fable-furnace-split): Beta's art furnace.png (40,16) 110x56
	 * at 2x at (65, b+37) -- the three slot frames, the empty flame and the
	 * empty arrow are the art's own -- then GuiFurnace's two sprites at 2x,
	 * exactly as full screen (the art's first row is 16 here, 12 there) */
	int ax = ox + 65, ay = oy + container_compact_pane_base(v) + 37;
	gutil_texquad(ax, ay, 40, 16, 110, 56, 220, 112);
	if(wc->furnace_burn_time > 0)
		gutil_texquad(ax + (56 - 40) * 2, ay + (36 + 12 - flame - 16) * 2,
			176, 12 - flame, 14, flame + 2, 28, (flame + 2) * 2);
	gutil_texquad(ax + (79 - 40) * 2, ay + (34 - 16) * 2, 176, 14,
		arrow + 1, 16, (arrow + 1) * 2, 32);
}

static void storage_render(const struct container_compact* v, struct window_container* wc,
	int x, int y, const struct input_player_frame* prompts) {
	/* FULL SCREEN only (a split pane's chest / furnace is split20_render):
	 * the old split branches were unreachable and are gone (size pass). */
	bool furnace = v->type == WINDOW_TYPE_FURNACE;
	struct gutil_button_bounds box[2] = {{0}};
	int boxes = container_compact_boxes(v, box);
	for(int k = 0; k < boxes; k++)
		gutil_light_card(&(struct gutil_button_bounds) {x + box[k].x, y + box[k].y,
			box[k].width, box[k].height});
	const char* title = furnace ? "Furnace" : chest_title(v);
	/* the Inventory title row, pane-local: in the box above the bag */
	gutil_text_rgb(x + box[0].x + 16, y + box[0].y + 12, title, 16, false, GUTIL_INK_RGB);
	struct gutil_button_bounds inv_title = {box[0].x + 16,
		box[0].y + (furnace ? 166 : 160), box[0].width - 32, 16};
	gutil_text_rgb(x + inv_title.x, y + inv_title.y, "Inventory", inv_title.height,
		false, GUTIL_INK_RGB);
	if(furnace)
		furnace_progress(v, wc, x, y);

	struct inventory* inv = windowc_get_latest(wc);
	bool held = inventory_get_picked_item(inv, NULL);
	bool on_pointer = v->menu.pointer_available && v->menu.pointer_on_slot;
	/* The boxes draw their cells; the 9 live descriptors belong to the HUD.
	 * The full-screen furnace art already has its three slot frames. */
	for(size_t k = 0; k < v->count; k++) {
		if(container_menu_live_index(&v->menu, k) >= 0) continue;
		int sx = x + v->slots[k].x, sy = y + v->slots[k].y;
		int extent = container_slot_extent(&v->menu, &v->slots[k]);
		if(!(furnace && v->slots[k].slot < v->main_base)) {
			gfx_bind_texture(&texture_gui_crafting);
			gutil_texquad(sx, sy, 29, 16, 18, 18, extent, extent);
		}
		struct item_data item;
		if((k != v->menu.selected || !held || on_pointer)
		   && inventory_get_slot(inv, v->slots[k].slot, &item)) {
			if(extent >= 36) gutil_draw_item(&item, sx + (extent - 32) / 2, sy + (extent - 32) / 2, 1);
			else gutil_draw_item_sized(&item, sx + 2, sy + 2, extent - 4, 1);
		}
	}
	const struct container_slot* sel = &v->slots[v->menu.selected];
	int extent = container_slot_extent(&v->menu, sel);
	int live = container_menu_live_index(&v->menu, v->menu.selected);
	/* the name */
	const struct storage_name* name = storage_name(v, wc, &inv_title, &box[0]);
	if(name->text[0] && !name->plate)
		gutil_text_rgb(x + name->x, y + name->y, name->text, name->size, false, GUTIL_INK_RGB);
	/* the hint row (and the Large Chest's tab strip) -- the layout the step
	 * hit-tests (container_compact_control_at) */
	static const char* const tabs_full[2] = {"Chest 1", "Chest 2"};
	container_compact_controls_draw(v, held, prompts, x, y, tabs_full);
	/* ONE hotbar: the owner's live HUD, showing THIS window's hotbar, with
	 * the highlight when the focus is on it and no held-slot frame. */
	struct hud_menu_hotbar bar = {.x = x, .y = y, .window = wc,
		.hotbar_base = (unsigned)(v->main_base + 27),
		.focus = (v->menu.sort_focus || v->menu.sort_open) ? -1 : live,
		.hide_item = held && live >= 0 && !on_pointer ? live : -1};
	hud_menu_draw_hotbar(compact_owner(v), v->width, v->height, &bar);
	if(live < 0 && !v->menu.sort_focus && !v->menu.sort_open)
		gutil_slot_frame(x + sel->x, y + sel->y, extent);
	if(name->text[0] && name->plate && !v->menu.sort_open) {
		/* [GuiContainer.drawScreen tooltip]: 0xF0100010 plate, 0x505000FF ->
		 * 0x5028007F border (flat mid tone, as the dispenser) */
		int tx = x + name->x, ty = y + name->y, tw = name->w;
		gfx_texture(false);
		gutil_texquad_col(tx, ty, 0, 0, 0, 0, tw, 24, 16, 0, 16, 255);
		gutil_texquad_col(tx + 2, ty + 2, 0, 0, 0, 0, tw - 4, 20, 60, 0, 191, 255);
		gutil_texquad_col(tx + 4, ty + 4, 0, 0, 0, 0, tw - 8, 16, 16, 0, 16, 255);
		gfx_texture(true);
		gutil_text(tx + 6, ty + 4, name->text, 16, true);
	}
	struct item_data item;
	if(inventory_get_picked_item(inv, &item)) {
		if(on_pointer) gutil_draw_item(&item, x + v->menu.pointer_x - 16, y + v->menu.pointer_y - 16, 0);
		else if(extent >= 36) gutil_draw_item(&item, x + sel->x + (extent - 32) / 2, y + sel->y + (extent - 32) / 2, 0);
		else gutil_draw_item_sized(&item, x + sel->x + 2, y + sel->y + 2, extent - 4, 0);
	}
	struct container_menu sort_menu = v->menu;
	compact_fill_sort_menu(v, wc, &sort_menu);
	container_menu_sort_render(&sort_menu, wc, x, y, v->width, v->height, prompts);
}

/* ---- DESIGN-BUILD 11-22: the r20 / r21 split painter ---------------------
 * Chest, Large Chest, furnace, dispenser in a split pane. Draws exactly the
 * descriptors the step hit-tests (all of them: the hotbar row is in the
 * Inventory box), ONE highlight, no HUD hotbar. The name is formatted and
 * fitted only when what it shows changes (one cache per owner). */
struct split20_name {
	uint32_t key;
	char text[128], right[16];
	int16_t x, y, rx;
	uint8_t size;
};
static struct split20_name split20_names[2];
static const struct split20_name* split20_label(const struct container_compact* v,
	struct window_container* wc, const struct gutil_button_bounds box[2]) {
	struct split20_name* n = &split20_names[compact_owner_index(v)];
	struct inventory* inv = windowc_get_latest(wc);
	const struct container_slot* sel = &v->slots[v->menu.selected];
	struct item_data item = {0}, held = {0};
	bool has = inventory_get_slot(inv, sel->slot, &item);
	bool holding = inventory_get_picked_item(inv, &held);
	uint32_t h = 2166136261u;
#define MIX(x) do { h ^= (uint32_t)(x); h *= 16777619u; } while(0)
	MIX(v->type); MIX(v->view); MIX(v->menu.selected); MIX(v->width); MIX(v->height);
	MIX(v->pane); MIX(sel->slot);
	MIX(has ? item.id : 0xFFFF); MIX(has ? item.durability : 0); MIX(has ? item.count : 0);
	MIX(holding ? held.id : 0xFFFF); MIX(holding ? held.durability : 0); MIX(holding ? held.count : 0);
	MIX(v->menu.suspended); MIX(v->menu.close_requested); MIX(v->menu.return_blocked);
	MIX(v->menu.send_failed); MIX(v->menu.server_wait); MIX(wc->sort.status);
	MIX(wc->quick_pending); MIX(wc->correction_pending); MIX(wc->transaction_reply_pending);
	MIX(box[0].x); MIX(box[0].y); MIX(box[1].x);
#undef MIX
	if(h == n->key)
		return n;
	n->key = h;
	container_menu_label(&v->menu, wc, sel->slot, n->text, sizeof n->text);
	/* "x N" only next to an item's own name, never next to a status line */
	bool status = v->menu.suspended || v->menu.close_requested || v->menu.return_blocked
		|| v->menu.send_failed || wc->quick_pending || wc->sort.status != WINDOW_SORT_IDLE;
	unsigned count = status ? 0 : holding ? held.count : has ? item.count : 0;
	n->right[0] = 0;
	if(count && n->text[0])
		snprintf(n->right, sizeof n->right, "x %u", count);
	if(v->type == WINDOW_TYPE_CHEST) {
		/* the name strip: name left, "x N" right (pale) */
		struct gutil_button_bounds strip = container_compact_split20_name(v);
		int rw = n->right[0] ? gutil_font_width(n->right, 16) : 0;
		n->size = 16;
		dispenser_fit(n->text, 16, strip.width - 16 - (rw ? rw + 10 : 0));
		n->x = (int16_t)(strip.x + 8);
		n->y = (int16_t)(strip.y + 8);
		n->rx = (int16_t)(strip.x + strip.width - 8 - rw);
		return n;
	}
	/* furnace: the name right-aligned in its own title row. Dispenser: name
	 * and count right-aligned in the Inventory title row. */
	const struct gutil_button_bounds* b = &box[v->type == WINDOW_TYPE_FURNACE ? 0 : 1];
	const char* title = v->type == WINDOW_TYPE_FURNACE ? "Furnace" : "Inventory";
	if(v->type == WINDOW_TYPE_DISPENSER && n->right[0]) {
		size_t len = strlen(n->text);
		snprintf(n->text + len, sizeof n->text - len, " %s", n->right);
	}
	n->right[0] = 0;
	n->size = 14;
	dispenser_fit(n->text, 14, b->width - 19 - gutil_font_width(title, 14) - 10);
	n->x = (int16_t)(b->x + b->width - 10 - gutil_font_width(n->text, 14));
	n->y = (int16_t)(b->y + 5);
	n->rx = 0;
	return n;
}

static void split20_cell(struct item_data* item, int x, int y, int e, int layer) {
	if(e >= 36) gutil_draw_item(item, x + (e - 32) / 2, y + (e - 32) / 2, layer);
	else gutil_draw_item_sized(item, x + 2, y + 2, e - 4, layer);
}

static void split20_render(const struct container_compact* v, struct window_container* wc,
	int x, int y, const struct input_player_frame* prompts) {
	bool furnace = v->type == WINDOW_TYPE_FURNACE, chest = v->type == WINDOW_TYPE_CHEST;
	struct gutil_button_bounds box[2] = {{0}};
	container_compact_boxes(v, box);
	for(int k = 0; k < 2; k++)
		gutil_light_card(&(struct gutil_button_bounds) {x + box[k].x, y + box[k].y,
			box[k].width, box[k].height});
	/* titles: 14 px ink (the kit material's) at (box + 9, box + 5) */
	const uint8_t* ink = menu_material_get()->ink;
	gutil_text_rgb(x + box[0].x + 9, y + box[0].y + 5,
		furnace ? "Furnace" : chest ? chest_title(v) : "Dispenser", 14, false, ink[0], ink[1], ink[2]);
	gutil_text_rgb(x + box[1].x + 9, y + box[1].y + 5, "Inventory", 14, false, ink[0], ink[1], ink[2]);
	if(furnace)
		furnace_progress(v, wc, x, y);
	struct inventory* inv = windowc_get_latest(wc);
	struct item_data held_item;
	bool held = inventory_get_picked_item(inv, &held_item);
	bool on_pointer = v->menu.pointer_available && v->menu.pointer_on_slot;
	for(size_t k = 0; k < v->count; k++) {
		int sx = x + v->slots[k].x, sy = y + v->slots[k].y;
		int extent = container_slot_extent(&v->menu, &v->slots[k]);
		/* the furnace art already has its three slot frames */
		if(!(furnace && v->slots[k].slot < v->main_base)) {
			gfx_bind_texture(&texture_gui_crafting);
			gutil_texquad(sx, sy, 29, 16, 18, 18, extent, extent);
		}
		struct item_data item;
		if((k != v->menu.selected || !held || on_pointer)
		   && inventory_get_slot(inv, v->slots[k].slot, &item))
			split20_cell(&item, sx, sy, extent, 1);
	}
	/* the name (a controller notice takes the Inventory title row, where
	 * the dispenser's name is) */
	bool notice = !chest && !furnace
		&& gutil_connection_notice_width(compact_owner_index(v), true, true) > 0;
	const struct split20_name* name = split20_label(v, wc, box);
	if(chest) {
		struct gutil_button_bounds strip = container_compact_split20_name(v);
		strip.x += x;
		strip.y += y;
		/* the kit's name strip: name left, "x N" pale right (the same places
		 * split20_label fitted the name for) */
		gutil_name_strip(&strip, name->text, name->right);
	} else if(name->text[0] && !notice)
		gutil_text_rgb(x + name->x, y + name->y, name->text, 14, false, ink[0], ink[1], ink[2]);
	/* the hint row (and the Large Chest's "1" "2" tabs) -- the layout the
	 * step hit-tests (container_compact_control_at) */
	static const char* const tabs[2] = {"1", "2"};
	container_compact_controls_draw(v, held, prompts, x, y, tabs);
	const struct container_slot* sel = &v->slots[v->menu.selected];
	int extent = container_slot_extent(&v->menu, sel);
	if(!v->menu.sort_focus && !v->menu.sort_open)
		gutil_slot_frame(x + sel->x, y + sel->y, extent);
	if(held) {
		if(on_pointer) gutil_draw_item(&held_item, x + v->menu.pointer_x - 16, y + v->menu.pointer_y - 16, 0);
		else split20_cell(&held_item, x + sel->x, y + sel->y, extent, 0);
	}
	struct container_menu sort_menu = v->menu;
	compact_fill_sort_menu(v, wc, &sort_menu);
	container_menu_sort_render(&sort_menu, wc, x, y, v->width, v->height, prompts);
}

void container_compact_render(const struct container_compact* v,
	struct window_container* wc, int x, int y,
	const struct container_glyphs* glyphs) {
	if(!v->active || !wc || wc->type != v->type
	   || wc->slot_count != v->main_base + 36)
		return;
	struct inventory* inv = windowc_get_latest(wc);
	int bx = x + (v->width - 640) / 2;
	int by = y + (v->height - 240) / 2;
	/* Match the full native container: dim the live world around an opaque
	 * inventory panel. Never replace the viewport with a solid background. */
	struct input_player_frame prompts;
	glyph_frame(glyphs, &prompts);
	if(v->type==WINDOW_TYPE_INVENTORY){container_inventory_render(v,wc,x,y,&prompts);return;}
	rect(x,y,v->width,v->height,0,180);
	if(container_compact_split20(v)){split20_render(v,wc,x,y,&prompts);return;} /* r20 / r21 split */
	if(v->type==WINDOW_TYPE_DISPENSER){dispenser_render(v,wc,x,y,&prompts);return;}
	if(v->type==WINDOW_TYPE_FURNACE||v->type==WINDOW_TYPE_CHEST){storage_render(v,wc,x,y,&prompts);return;} /* card 15 */
	if(v->menu.sort_open) {
		container_menu_sort_render(&v->menu, wc, x, y, v->width, v->height, &prompts);
		return;
	}
	rect(bx + 152, by + 40, 336, 152, 192, 255);
	const char* auxiliary = v->type == WINDOW_TYPE_INVENTORY ? "Craft / Armor"
		: v->type == WINDOW_TYPE_WORKBENCH ? "Crafting"
		: v->type == WINDOW_TYPE_FURNACE ? "Furnace"
		: v->type == WINDOW_TYPE_DISPENSER ? "Dispenser"
		: v->view_count == 3 ? "Chest 1" : "Chest";
	const char* names[] = {"Inventory", auxiliary, "Chest 2"};
	int widths[3], total = 0;
	for(unsigned k = 0; k < v->view_count; k++) {
		widths[k] = gutil_font_width(names[k], 16) + 24;
		total += widths[k];
	}
	/* Approved compact header: Prev / tab row / Next all live LEFT of the
	 * reserved MENU_HEADER_NOTICE_W slot, so a controller notice composing
	 * into this header (menu_header.h) can never cover one of them and their
	 * positions never shift when one arrives or expires. The tab row is
	 * centred inside its own fixed box rather than across the whole 640 px,
	 * which is what used to push a wide label under the Next prompt. */
	struct menu_rect tabs = menu_container_tab_box(bx, by);
	struct menu_rect prev_box = menu_container_prev_box(bx, by);
	struct menu_rect next_box = menu_container_next_box(bx, by);
	int tx = tabs.x + (tabs.w - total) / 2;
	if(tx < tabs.x)
		tx = tabs.x;
	for(unsigned k = 0; k < v->view_count; k++) {
		if(tx + widths[k] > tabs.x + tabs.w)
			break; /* clipped to the box; never drawn over a prompt */
		if(k == v->view) rect(tx, tabs.y, widths[k], tabs.h, 80, 255);
		gutil_text(tx + 12, tabs.y + 3, names[k], 16, true);
		tx += widths[k];
	}
	/* Maintainer 2026-10-31 (Q2): plain arrows on the same pointer targets;
	 * the Section L+R prompt is in the bottom row. */
	struct gutil_button_bounds prev_arrow = {prev_box.x, prev_box.y, 32, prev_box.h};
	struct gutil_button_bounds next_arrow = {next_box.x, next_box.y, 32, next_box.h};
	container_menu_arrow(&prev_arrow, "<");
	container_menu_arrow(&next_arrow, ">");
	bool held = inventory_get_picked_item(inv, NULL);
	for(size_t k = 0; k < v->count; k++) {
		int sx = x + v->slots[k].x, sy = y + v->slots[k].y;
		rect(sx - 2, sy - 2, 36, 36, 64, 255);
		rect(sx, sy, 34, 34, 240, 255);
		rect(sx, sy, 32, 32, 139, 255);
		struct item_data item;
		if((k != v->menu.selected || !held)
		   && inventory_get_slot(inv, v->slots[k].slot, &item))
			gutil_draw_item(&item, sx, sy, 1);
	}
	if(v->view && v->type == WINDOW_TYPE_FURNACE) {
		gfx_bind_texture(&texture_gui_furnace);
		if(wc->furnace_burn_time > 0) {
			int burn = wc->furnace_current_item_burn ? wc->furnace_current_item_burn : 200;
			int flame = wc->furnace_burn_time * 12 / burn;
			if(flame > 12) flame = 12;
			gutil_texquad(bx + 232, by + 80 + (12 - flame) * 2,
				176, 12 - flame, 14, flame + 2, 28, (flame + 2) * 2);
		}
		int arrow = wc->furnace_cook_time * 24 / 200;
		if(arrow > 24) arrow = 24;
		gutil_texquad(bx + 324, by + 80, 176, 14, arrow + 1, 16, (arrow + 1) * 2, 32);
	} else if(v->view && !v->storage_count) {
		gutil_text(bx + 352, by + 88, "\2478>", 16, false);
	}
	const struct container_slot* selected = &v->slots[v->menu.selected];
	struct gutil_button_bounds bounds = {x + selected->x, y + selected->y, 32, 32};
	if(!v->menu.sort_focus) gutil_menu_focus_border(&bounds);
	struct item_data item;
	if(inventory_get_picked_item(inv, &item))
		gutil_draw_item(&item, bounds.x, bounds.y, 0);
	char label[128];
	container_menu_label(&v->menu, wc, selected->slot, label, sizeof(label));
	sidebar(bx + 24, by + 60, label);
	if(!held) {
		const char* destination = v->storage_count
			? (selected->slot < v->main_base ? "To inventory" : "To chest")
			: selected->slot < v->main_base || selected->slot >= v->main_base + 27
				? "To inventory" : "To hotbar";
		if(!container_menu_sort_supported(wc)) sidebar(bx + 512, by + 60, destination);
	} else {
		if(!container_menu_sort_supported(wc)) sidebar(bx + 512, by + 60, "Switch tabs to place");
	}
	container_menu_sort_render(&v->menu, wc, x, y, v->width, v->height, &prompts);
	container_row_draw(compact_row_kind(v), held, v->view_count > 1, &prompts,
		x, y, v->width, v->height);
}

bool container_compact_screen_open(struct container_compact* v,
	uint8_t window, int width, int height) {
	struct window_container* wc = gstate.players[0].windows[window];
	v->active = false;
	if(!wc)
		return false;
	/* player 1's pane is the upper one (its top is the TV's top edge) */
	if(!container_compact_open_pane(v, wc->type, wc->slot_count,
		inventory_get_hotbar(windowc_get_latest(gstate.players[0].windows[WINDOWC_INVENTORY])),
		width, height, CONTAINER_COMPACT_PANE_UPPER))
		return false;
	v->menu.sort_owner = &gstate.players[0];
	if(!gstate.remote_session && window == WINDOWC_MINECART_CHEST) {
		v->menu.sort_disabled = true;
		container_compact_sort_layout(v, wc);
	}
	return true;
}

void container_compact_screen_update(struct container_compact* v,
	uint8_t window, float dt) {
	v->menu.sort_owner = &gstate.players[0];
	struct container_input input;
	container_menu_read_input(&input, 0, 0, v->width, v->height);
	if(container_compact_step(v, gstate.players[0].windows[window], window, &input, dt,
		container_menu_send, NULL))
		screen_set(&screen_ingame);
}

/* See the header: the split page header's right edge - 32, so the notice
 * reservation (this + 24 + 8) starts 8 px after the header. One header for
 * both pages, so the page no longer changes it. */
int container_compact_inventory_next_x(bool crafting_view) {
	(void)crafting_view;
	return 44 + container_page_header_width(false) - 24;
}

void container_compact_screen_render(struct container_compact* v, uint8_t window) {
	struct container_glyphs glyphs;
	container_compact_active_glyphs(&glyphs);
	if(!v->menu.sort_owner) v->menu.sort_owner = &gstate.players[0];
	container_compact_render(v, gstate.players[0].windows[window], 0, 0, &glyphs);
	/* Card 02 / 15: a locked view (dispenser, chest, furnace) draws its own
	 * live hotbar, full screen and split -- exactly one hotbar. */
	if(container_compact_locked(v)) return;
	/* B3 (10-31): a full-screen container keeps the hearts + hotbar exactly
	 * where gameplay draws them (the panels end above the hearts, the row
	 * sits under the hotbar). Card 15: every chest, the Large Chest too, is
	 * a locked view above (Q7 halves keep it above the hearts). */
	if(v->active && v->height >= 480)
		hud_menu_draw_owned(&gstate.players[0], v->width, v->height);
}

/* ---- the Manual Grid (UI card 13 r2, R-UI13a H1) --------------------------
 * The crafting station's window-box look: one light box, the REAL grid +
 * output, the 27 bag slots; the owner's live HUD hotbar is the hotbar row.
 * Full: box rows 58..343 (the station's), centred. Split: rows 24..111 of
 * the owner's pane, the bag where the station's split bag is (322,39 at
 * 24 px), so opening the Manual Grid does not move the bag. */
void manual_grid_layout(unsigned grid,int width,int height,struct manual_grid_layout* L) {
 *L=(struct manual_grid_layout){0};
 bool full=height>=480,three=grid!=2;
 int ox=(width-640)/2,oy=(height-(full?480:240))/2;
 if(full) {
  L->box_x=ox+162;L->box_y=oy+58;L->box_w=316;L->box_h=286;
  L->title_x=ox+174;L->title_y=oy+70;L->title_w=292;L->title_h=28;L->title_size=16;
  L->input_cell=L->output_cell=36;
  L->input_x=ox+(three?206:224);L->input_y=oy+(three?110:128);
  L->arrow_x=ox+(three?334:316);L->arrow_y=oy+149;L->arrow_w=44;L->arrow_h=30;
  L->output_x=ox+(three?398:380);L->output_y=oy+146;
  L->bag_x=ox+176;L->bag_y=oy+244;L->bag_cell=32;
  L->bag_title_x=L->bag_title_y=-1;
  return;
 }
 L->box_x=ox+36;L->box_y=oy+24;L->box_w=509;L->box_h=88;
 L->title_x=ox+44;L->title_y=oy+25;L->title_size=14;
 L->input_cell=L->output_cell=24;
 L->input_x=ox+(three?44:56);L->input_y=oy+(three?39:51);
 L->arrow_x=ox+124;L->arrow_y=oy+67;L->arrow_w=22;L->arrow_h=15;
 L->output_x=ox+152;L->output_y=oy+63;
 L->bag_x=ox+322;L->bag_y=oy+39;L->bag_cell=24;
 L->bag_title_x=ox+322;L->bag_title_y=oy+25;
}
static void manual_grid_slots(struct manual_grid* v) {
 struct manual_grid_layout L;manual_grid_layout(v->grid,v->width,v->height,&L);
 unsigned n=v->grid;v->count=0;
 /* wire ids unchanged: grid 1..n*n, result 0, bag main_base.., hotbar main_base+27.. */
 for(unsigned k=0;k<n*n;k++)v->slots[v->count++]=(struct container_slot){L.input_x+(int)(k%n)*L.input_cell,
  L.input_y+(int)(k/n)*L.input_cell,k+1,(uint8_t)L.input_cell};
 v->slots[v->count++]=(struct container_slot){L.output_x,L.output_y,0,(uint8_t)L.output_cell};
 size_t base=v->grid==2?INVENTORY_SLOT_MAIN:CRAFTING_SLOT_MAIN;
 for(unsigned k=0;k<27;k++)v->slots[v->count++]=(struct container_slot){L.bag_x+(int)(k%9)*L.bag_cell,
  L.bag_y+(int)(k/9)*L.bag_cell,base+k,(uint8_t)L.bag_cell};
 v->menu.live_first=v->count;v->menu.live_count=9;
 container_live_hotbar_slots(v->slots+v->count,v->width,v->height,base+27u);
 v->count+=9;
 if(v->menu.selected>=v->count)v->menu.selected=0;
}
void manual_grid_open(struct manual_grid* v,const struct client_session* owner,unsigned grid,int width,int height) {
 *v=(struct manual_grid){.grid=grid==2?2:3,.width=width,.height=height,.active=true,.owner=owner,
  .settle_action=-1,.status_key=0xFFFFFFFFu,
  .menu={.slot_extent=36,.return_only=true,.sort_disabled=true,.focus={.initialized=true}}};
 manual_grid_slots(v);
}
/* The Manual Grid row is card 02's LOCKED container row, kind MANUAL: Move
 * (legend) | Pick | Split | Quick move, or Drop while holding | Recipes.
 * The third cell SWAPS; the Quick Move BINDING stays live (the step never
 * filters the button, only a pressed hint cell is mapped). */

/* Measurement seam for the tests: the DRAWN row's action cells
 * (viewport-local, the Move legend skipped), from the same layout the
 * painter and the pointer use. */
size_t manual_grid_footer_probe(const struct manual_grid* v,
 const struct container_glyphs* g,bool held,
 struct gutil_button_bounds bounds[4],int symbols[4],const char* labels[4]);
size_t manual_grid_footer_probe(const struct manual_grid* v,
 const struct container_glyphs* g,bool held,
 struct gutil_button_bounds bounds[4],int symbols[4],const char* labels[4]) {
 struct input_player_frame f;glyph_frame(g,&f);
 struct gutil_hint_row row;enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
 int n=container_row_layout_locked(CONTAINER_ROW_MANUAL,held,false,&f,0,0,v->width,v->height,&row,actions);
 size_t out=0;
 for(int k=0;k<n&&out<4;k++) {
  if(actions[row.cells[k].item]==CONTAINER_ROW_MOVE)continue;
  bounds[out]=row.cells[k].rect;symbols[out]=row.cells[k].glyph[0];labels[out]=row.cells[k].label;out++;
 }
 return out;
}
static void manual_fit(char* text,size_t cap,int size,int width) {
 if(gutil_font_width(text,size)<=width)return;
 size_t n=strlen(text);int dots=gutil_font_width("...",size);
 while(n&&gutil_font_width(text,size)>width-dots)text[--n]=0;
 if(n+3<cap)memcpy(text+n,"...",4);
}
/* The status line (return blocked, waiting, sorting ...) is formatted only
 * when one of container_menu_label's inputs changes, never per frame. */
static void manual_grid_status(struct manual_grid* v,struct window_container* wc) {
 if(!(v->menu.close_requested||v->menu.return_blocked||v->menu.send_failed)) {
  v->status[0]=0;v->status_key=0xFFFFFFFFu; /* nothing to say: the open state */
  return;
 }
 struct inventory* inv=windowc_get_latest(wc);
 uint32_t h=2166136261u;
#define MIX(x) do{h^=(uint32_t)(x);h*=16777619u;}while(0)
 MIX(v->menu.close_requested);MIX(v->menu.return_blocked);MIX(v->menu.send_failed);
 MIX(v->menu.server_wait);MIX(v->menu.suspended);MIX(wc->sort.status);MIX(wc->quick_pending);
 MIX(wc->correction_pending);MIX(wc->transaction_reply_pending);
 MIX(inv?inv->picked_item.id:0);MIX(v->width);MIX(v->height);
#undef MIX
 if(h==v->status_key)return;
 v->status_key=h;
 char label[128];
 container_menu_label(&v->menu,wc,v->slots[v->menu.selected<v->count?v->menu.selected:0].slot,label,sizeof label);
 struct manual_grid_layout L;manual_grid_layout(v->grid,v->width,v->height,&L);
 int size=L.title_size,right=L.box_x+L.box_w-(v->height>=480?20:7);
 int left=v->height>=480?L.title_x+12+gutil_font_width("Manual Grid",16)+12
  :L.bag_title_x+gutil_font_width("Inventory",14)+8;
 manual_fit(label,sizeof label,size,right-left);
 snprintf(v->status,sizeof v->status,"%s",label);
 v->status_x=(int16_t)(right-gutil_font_width(v->status,size));
}
bool manual_grid_step(struct manual_grid* v,struct window_container* wc,uint8_t window,
 const struct container_input* input,const struct container_glyphs* glyphs,float dt,container_send_fn send,void* user) {
 if(!v->active||!wc)return false;
 struct container_input in=*input;
 bool held=inventory_get_picked_item(windowc_get_latest(wc),NULL);
 struct input_player_frame frame;glyph_frame(glyphs,&frame);
 bool pointer=!in.suspended&&in.pointer_valid&&in.pointer_x>=0&&in.pointer_x<v->width
  &&in.pointer_y>=0&&in.pointer_y<v->height;
 v->pointer_valid=pointer;
 if(pointer){v->pointer_x=in.pointer_x;v->pointer_y=in.pointer_y;v->pointer_angle=in.pointer_angle;}
 /* r3 (R-UI13b L2): controller loss forgets the hint-cell settle, as the
  * station does -- a cell rested on BEFORE the loss never acts after the
  * reconnect without a new full settled frame. */
 if(in.suspended){v->settle=(struct gutil_settle){0};v->settle_action=-1;}
 if(!in.suspended&&!v->menu.suspended) {
  /* The hint cells follow THE settled-pointer rule (menu_focus.h): a cell
   * acts only when the pointer rested on it a full frame and A is a fresh
   * press with no direction; the arrival frame, the loss frame and the
   * reacquire frame act on nothing; blank space and the Move legend are no
   * target. A cell's ACTION is what was rested on: when the row changes
   * under the pointer (Quick move <-> Drop), it is unsettled again. */
  bool lost=gutil_settle_lost(&v->settle,pointer);
  if(lost)in.up=in.down=in.left=in.right=false; /* the loss frame moves nothing */
  bool dir=in.up||in.down||in.left||in.right;
  enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
  for(int k=0;k<CONTAINER_ROW_LOCKED_ITEMS;k++)actions[k]=CONTAINER_ROW_MOVE;
  int hovered=container_row_hit_locked(CONTAINER_ROW_MANUAL,held,false,&frame,0,0,v->width,v->height,
   pointer?in.pointer_x:-1.0F,pointer?in.pointer_y:-1.0F,actions);
  if(!pointer)hovered=GUTIL_SETTLE_NONE;
  if(v->settle.armed&&v->settle.target>=0&&(v->settle.target>=CONTAINER_ROW_LOCKED_ITEMS
     ||(int)actions[v->settle.target]!=v->settle_action))
   v->settle.armed=false;
  int act=gutil_settled_activate(&v->settle,pointer,hovered,NULL,in.pick&&!dir,in.pick,GUTIL_SETTLE_NONE,0u);
  v->settle_action=v->settle.target>=0&&v->settle.target<CONTAINER_ROW_LOCKED_ITEMS?(int)actions[v->settle.target]:-1;
  if(act>=0&&act<CONTAINER_ROW_LOCKED_ITEMS)container_row_apply_locked(actions[act],&in);
  else if(hovered>=0)in.pick=in.split=in.quick_move=false; /* a hint cell is never a slot click */
  if(in.close||v->menu.close_requested) {
   if(container_menu_step(&v->menu,v->slots,v->count,0,0,wc,window,&in,dt,send,user)){v->active=false;return true;}
   manual_grid_status(v,wc);
   return false;
  }
 }
 in.close=false;in.previous=in.page=false;in.page_swap=false;
 container_menu_step(&v->menu,v->slots,v->count,0,0,wc,window,&in,dt,send,user);
 manual_grid_status(v,wc);
 return false;
}
static void manual_cell(struct item_data* item,int x,int y,int e,int layer) {
 if(e>=36)gutil_draw_item(item,x+(e-32)/2,y+(e-32)/2,layer);
 else gutil_draw_item_sized(item,x+2,y+2,e-4,layer);
}
void manual_grid_render(const struct manual_grid* v,struct window_container* wc,int x,int y,
 const struct container_glyphs* glyphs) {
 if(!v->active||!wc)return;
 bool full=v->height>=480;
 struct manual_grid_layout L;manual_grid_layout(v->grid,v->width,v->height,&L);
 struct inventory* inv=windowc_get_latest(wc);
 struct item_data held_item;bool held=inventory_get_picked_item(inv,&held_item);
 bool on_pointer=v->menu.pointer_available&&v->menu.pointer_on_slot;
 rect(x,y,v->width,v->height,0,full?150:160);
 gutil_light_card(&(struct gutil_button_bounds){x+L.box_x,y+L.box_y,L.box_w,L.box_h});
 if(full)gutil_title_strip(&(struct gutil_button_bounds){x+L.title_x,y+L.title_y,L.title_w,L.title_h},"Manual Grid");
 else {
  gutil_text_rgb(x+L.title_x,y+L.title_y,"Manual Grid",14,false,GUTIL_INK_RGB);
  gutil_text_rgb(x+L.bag_title_x,y+L.bag_title_y,"Inventory",14,false,GUTIL_INK_RGB);
 }
 if(v->status[0]) {
  if(full)gutil_text_rgb(x+v->status_x,y+L.title_y+6,v->status,16,true,255,255,255);
  else gutil_text_rgb(x+v->status_x,y+L.bag_title_y,v->status,14,false,GUTIL_INK_RGB);
 }
 for(size_t k=0;k<v->count;k++) {
  if(container_menu_live_index(&v->menu,k)>=0)continue; /* the owner's HUD draws them */
  const struct container_slot* cell=&v->slots[k];int sz=cell->extent,sx=x+cell->x,sy=y+cell->y;
  gfx_bind_texture(&texture_gui_crafting);gutil_texquad(sx,sy,29,16,18,18,sz,sz);
  struct item_data item;
  if((k!=v->menu.selected||!held||on_pointer)&&inventory_get_slot(inv,cell->slot,&item))manual_cell(&item,sx,sy,sz,1);
 }
 gfx_bind_texture(&texture_gui_crafting);gutil_texquad(x+L.arrow_x,y+L.arrow_y,90,35,22,15,L.arrow_w,L.arrow_h);
 struct input_player_frame frame;glyph_frame(glyphs,&frame);
 container_row_draw_locked(CONTAINER_ROW_MANUAL,held,false,&frame,x,y,v->width,v->height);
 /* ONE hotbar: the OWNER's live HUD with this window's hotbar; its own
  * selector is the highlight when the focus is on it, else no frame. */
 int live=v->menu.selected<v->count?container_menu_live_index(&v->menu,v->menu.selected):-1;
 hud_menu_draw_hotbar(v->owner?v->owner:&gstate.players[0],v->width,v->height,&(struct hud_menu_hotbar){
  .x=x,.y=y,.window=wc,.hotbar_base=(unsigned)((v->grid==2?INVENTORY_SLOT_MAIN:CRAFTING_SLOT_MAIN)+27u),
  .focus=live,.hide_item=held&&live>=0&&!on_pointer?live:-1});
 if(v->menu.selected<v->count) {
  const struct container_slot* cell=&v->slots[v->menu.selected];
  if(live<0)gutil_slot_frame(x+cell->x,y+cell->y,cell->extent);
  if(held) {
   if(on_pointer)gutil_draw_item(&held_item,x+(int)v->menu.pointer_x-16,y+(int)v->menu.pointer_y-16,0);
   else manual_cell(&held_item,x+cell->x,y+cell->y,cell->extent,0);
  }
 }
 if(v->pointer_valid){gfx_bind_texture(&texture_pointer);gutil_texquad_rt_any(x+v->pointer_x,y+v->pointer_y,glm_rad(v->pointer_angle),0,0,256,256,48,48);}
}
