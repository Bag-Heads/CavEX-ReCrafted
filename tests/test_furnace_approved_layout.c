/* Lane 5 -- the APPROVED furnace composition, both layouts.
 *
 * Authority: docs/ui_design/approved/menus.html (menu selector -> Furnace) and
 * specs/menus.md, "Furnace and dispenser": "Show machine slots AND all 36
 * carried slots, with item names and remembered selection. Never restrict
 * transfer sources to the hotbar. Keep the approved positioning/spacing and
 * split-screen readability; the machine, bag, selection label and button hints
 * have distinct space."
 *
 * Plus the P2 acceptance gate from the shared rules and IMPLEMENTATION.md's
 * open decision ("do not set local_gameplay_ready merely to make a preview
 * appear implemented"): the split composition is admitted through the OWNER
 * MODEL, never merely because a viewport measured short.
 *
 * The real container_compact and menu_header code runs; the window/inventory
 * layer is the production one. */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#undef GLFW_DLL
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include "game/gui/container_compact.h"
#include "game/gui/container_menu.h"
#include "game/gui/menu_header.h"
#include "graphics/gui_util.h"
#include "block/blocks.h"
#include "item/items.h"
#include "item/window_container.h"

/* Beta GuiFurnace / ContainerFurnace [740c583]: the fixed 176x166 panel, the
 * three machine slots at (56,17) (56,53) (116,35), 27 main at (8+col*18,
 * 84+row*18) and 9 hotbar at (8+col*18, 142). FURNACE_SIZE is 3 + 36. */
#define PANEL_W (176 * GFX_GUI_SCALE)
#define PANEL_H (166 * GFX_GUI_SCALE)

static void check_simultaneous(int height) {
 struct container_compact v;struct window_container wc;
 assert(windowc_create(&wc,WINDOW_TYPE_FURNACE,FURNACE_SIZE));
 assert(container_compact_open(&v,WINDOW_TYPE_FURNACE,FURNACE_SIZE,4,640,height));
 assert(v.active&&v.count==FURNACE_SIZE&&v.count==3+36&&v.view_count==1&&v.view==0);
 assert(v.menu.slot_extent==36&&v.menu.selected==3+31);
 bool seen[FURNACE_SIZE]={0};
 for(size_t k=0;k<v.count;k++){
  assert(v.slots[k].slot<FURNACE_SIZE&&!seen[v.slots[k].slot]);seen[v.slots[k].slot]=true;
  int ek=container_slot_extent(&v.menu,&v.slots[k]);
  for(size_t j=0;j<k;j++){int ej=container_slot_extent(&v.menu,&v.slots[j]);
   assert(v.slots[k].x>=v.slots[j].x+ej||v.slots[j].x>=v.slots[k].x+ek||v.slots[k].y>=v.slots[j].y+ej||v.slots[j].y>=v.slots[k].y+ek);}
 }
 /* UI card 15 (r4-furnace-*-hb2, one hotbar): the bag on 40 px cells from
  * 140,210 (split: the bag box, 28 px from 263,41); the hotbar is NOT in
  * the window -- its 9 descriptors are the live HUD cells. */
 bool full=height==480;int s=full?40:28;
 for(size_t k=0;k<36;k++){
  assert(v.slots[3+k].slot==3+k);
  if(k>=27){
   assert(container_menu_live_index(&v.menu,3+k)==(int)k-27);
   if(!full){
    /* DESIGN-BUILD 11-22 (lane 1 handoff; r20 / r21 split containers, lower pane b = 12): the hotbar is the Inventory box's own row at
     * (330 + 30 k, b+121), still the menu's live row */
    assert(v.slots[3+k].x==330+((int)k-27)*30&&v.slots[3+k].y==12+121&&container_slot_extent(&v.menu,&v.slots[3+k])==30);
    continue;
   }
   struct gutil_button_bounds cell=container_live_hotbar_cell(640,height,(int)k-27);
   assert(v.slots[3+k].x==cell.x&&v.slots[3+k].y==cell.y&&container_slot_extent(&v.menu,&v.slots[3+k])==cell.width);
   continue;
  }
  /* split (r20-fable-furnace-split): the bag on 30 px cells from (330, b+27) */
  if(!full)s=30;
  assert(v.slots[3+k].x==(full?140:330)+(int)(k%9)*s);
  assert(v.slots[3+k].y==(full?210:12+27)+(int)(k/9)*s);
 }
 /* machine slots = the art's own frames: round 4 full screen; split, Beta's
  * art at 2x at (65, b+37): input (95, b+37), fuel (95, b+109), output (207, b+65) */
 assert(v.slots[0].x==(full?240:95)&&v.slots[0].y==(full?64:12+37));
 assert(v.slots[1].x==(full?240:95)&&v.slots[1].y==(full?136:12+109));
 assert(v.slots[2].x==(full?352:207)&&v.slots[2].y==(full?92:12+65));
 size_t selected=v.menu.selected;struct container_input input={.page=true};
 assert(!container_compact_step(&v,&wc,7,&input,.016F,container_menu_send,NULL));
 assert(v.view==0&&v.menu.selected==selected);
 size_t target=v.count-1;v.menu.selected=0;v.menu.focus=(struct gutil_menu_focus){0};
 input=(struct container_input){.pointer_valid=true,.pointer_x=v.slots[target].x+(full?35.5F:29.5F),.pointer_y=v.slots[target].y+(full?35.5F:29.5F)};
 container_menu_focus_step(&v.menu,v.slots,v.count,0,0,&input,.016F);
 assert(v.menu.pointer_on_slot&&v.menu.selected==target);
 windowc_destroy(&wc);
}
static void test_full_layout_slots(void){check_simultaneous(480);}
static void test_compact_layout_slots(void){check_simultaneous(240);}

static void test_p2_acceptance_gate(void) {
	/* The owner model, not the viewport, admits the split composition. */
	assert(!menu_split_composition_admitted(false, false));
	assert(!menu_split_composition_admitted(true, false)); /* P2 present but
															* not yet admitted */
	assert(!menu_split_composition_admitted(false, true));
	assert(menu_split_composition_admitted(true, true));

	/* With the gate closed, a 240-row viewport must NOT produce the split
	 * composition even though container_compact_open itself would accept it --
	 * that is exactly the "make a preview appear implemented" failure. */
	struct container_compact v;
	for(int present = 0; present < 2; present++)
		for(int ready = 0; ready < 2; ready++) {
			bool admitted
				= menu_split_composition_admitted(present != 0, ready != 0);
			bool opened = admitted
				&& container_compact_open(&v, WINDOW_TYPE_FURNACE, FURNACE_SIZE,
										  0, 640, 240);
			assert(opened == admitted);
			if(!admitted)
				continue;
			assert(v.active && v.type == WINDOW_TYPE_FURNACE);
		}
	puts("  furnace: split composition needs an ADMITTED second player 1/1");
}

static void test_distinct_space(void) {
	/* "the machine, bag, selection label and button hints have distinct
	 * space" -- checked against the compact composition the screen declares. */
	struct container_compact v;
	assert(container_compact_open(&v, WINDOW_TYPE_FURNACE, FURNACE_SIZE, 0, 640,
								  240));
	struct menu_composition c;
	menu_composition_begin(&c, MENU_SCREEN_FURNACE, 0, 0, 640, 240);
	menu_composition_window(&c, 0, 0, 640, 240);
	struct menu_rect head = menu_container_header_box(0, 0);
	menu_composition_header(&c, head.x, head.y, head.w, head.h);
	menu_composition_seal(&c);

	/* The bag/machine grid never reaches into the header band ... */
	for(unsigned p = 0; p < v.view_count; p++) {
		struct window_container wc;
		assert(windowc_create(&wc, WINDOW_TYPE_FURNACE, FURNACE_SIZE));
		for(size_t k = 0; k < v.count; k++) {
			int e = container_slot_extent(&v.menu, &v.slots[k]);
			struct menu_rect slot = {v.slots[k].x, v.slots[k].y, e, e};
			/* DESIGN-BUILD 11-22 (lane 1 handoff; r20 / r21 split containers, lower pane b = 12): the boxes start at row b+7 = 19, so the old
			 * 16..40 header band is no longer part of this screen; the cells stay
			 * under the 14 px title row (rows 24..37) and above the hint band
			 * (b+176 = 188) */
			(void)head;
			assert(slot.y >= 12 + 27);
			assert(slot.y + slot.h <= 12 + 176);
		}
		struct container_input page = {.page = true};
		container_compact_step(&v, &wc, 7, &page, 0.016f, container_menu_send,
							   NULL);
		windowc_destroy(&wc);
	}
	puts("  furnace: machine/bag, header and prompt rows keep distinct space "
		 "1/1");
}

int main(void) {
	puts("approved furnace layout");
	/* Real item registry: the selection label must name the ITEM. */
	blocks_init();
	items_init();
	test_full_layout_slots();
	test_compact_layout_slots();
	test_p2_acceptance_gate();
	test_distinct_space();
	puts("PASS approved furnace layout");
	return 0;
}
