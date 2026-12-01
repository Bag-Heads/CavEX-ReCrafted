/* Lane 5 -- the APPROVED dispenser composition, both layouts.
 *
 * Authority: docs/ui_design/approved/menus.html (menu selector -> Dispenser) and
 * specs/menus.md, "Dispenser and dispenser": "Show machine slots AND all 36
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

/* Beta GuiDispenser / ContainerDispenser [740c583]: the fixed 176x166 panel
 * (GuiDispenser overrides neither xSize nor ySize), the 3x3 storage grid at
 * (62+col*18, 17+row*18), 27 main at (8+col*18, 84+row*18) and 9 hotbar at
 * (8+col*18, 142). DISPENSER_SIZE is 9 + 36. */
#define PANEL_W (176 * GFX_GUI_SCALE)
#define PANEL_H (166 * GFX_GUI_SCALE)

static void check_simultaneous(int height) {
 struct container_compact v;struct window_container wc;
 assert(windowc_create(&wc,WINDOW_TYPE_DISPENSER,DISPENSER_SIZE));
 assert(container_compact_open(&v,WINDOW_TYPE_DISPENSER,DISPENSER_SIZE,4,640,height));
 assert(v.active&&v.count==DISPENSER_SIZE&&v.count==9+36&&v.view_count==1&&v.view==0);
 /* UI card 02 (maintainer 2026-11-19 "one hotbar"; bD-fable-dispenser-hb2 /
  * -split-hb2): 40 px cells full screen (machine 260,58; bag 140,204), 28 px
  * in a split pane (round 2, lead ruling: the pane keeps its outer margin,
  * boxes from row 24: machine 142,41; bag 263,41); the 9 hotbar descriptors
  * are the live HUD cells (x 140 + 40 k, y 385 / pane 153, 40 px), not a row
  * of the box. Wire slots are Beta's ContainerDispenser ids, unchanged. */
 /* DESIGN-BUILD 11-22 (lane 1 handoff; r20 / r21 split containers, lower pane b = 12): r21-fable-dispenser-split-2 -- the nine slots on
  * 40 px cells from (115, b+31), the bag on 30 px from (255, b+27) and the
  * hotbar as the Inventory box's own row at (255 + 30 k, b+121). */
 bool full=height==480;int cell=full?40:30;
 assert(v.menu.slot_extent==36&&v.menu.selected==9+31);
 for(size_t k=0;k<36;k++)assert(v.slots[k].extent==(k<9?40:cell));
 assert(v.menu.live_first==36&&v.menu.live_count==9);
 bool seen[DISPENSER_SIZE]={0};
 for(size_t k=0;k<v.count;k++){
  assert(v.slots[k].slot<DISPENSER_SIZE&&!seen[v.slots[k].slot]);seen[v.slots[k].slot]=true;
  int ek=container_slot_extent(&v.menu,&v.slots[k]);
  for(size_t j=0;j<k;j++){int ej=container_slot_extent(&v.menu,&v.slots[j]);
   assert(v.slots[k].x>=v.slots[j].x+ej||v.slots[j].x>=v.slots[k].x+ek||v.slots[k].y>=v.slots[j].y+ej||v.slots[j].y>=v.slots[k].y+ek);}
 }
 for(size_t k=0;k<27;k++){
  assert(v.slots[9+k].slot==9+k);
  assert(v.slots[9+k].x==(full?140:255)+(int)(k%9)*cell);
  assert(v.slots[9+k].y==(full?204:12+27)+(int)(k/9)*cell);
 }
 for(size_t k=0;k<9;k++){
  assert(v.slots[36+k].slot==36+k&&v.slots[36+k].extent==cell);
  if(!full){assert(v.slots[36+k].x==255+(int)k*30&&v.slots[36+k].y==12+121);continue;}
  assert(v.slots[36+k].x==140+(int)k*40&&v.slots[36+k].y==385);
  struct gutil_button_bounds live=container_live_hotbar_cell(640,height,(int)k);
  assert(live.x==v.slots[36+k].x&&live.y==v.slots[36+k].y&&live.width==40);
 }
 assert(v.slots[0].x==(full?260:115)&&v.slots[0].y==(full?58:12+31));
 size_t selected=v.menu.selected;struct container_input input={.page=true};
 assert(!container_compact_step(&v,&wc,7,&input,.016F,container_menu_send,NULL));
 assert(v.view==0&&v.menu.selected==selected);
 size_t target=v.count-1;v.menu.selected=0;v.menu.focus=(struct gutil_menu_focus){0};
 input=(struct container_input){.pointer_valid=true,.pointer_x=v.slots[target].x+cell-.5F,.pointer_y=v.slots[target].y+cell-.5F}; /* the last hotbar cell, last pixel */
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
				&& container_compact_open(&v, WINDOW_TYPE_DISPENSER, DISPENSER_SIZE,
										  0, 640, 240);
			assert(opened == admitted);
			if(!admitted)
				continue;
			assert(v.active && v.type == WINDOW_TYPE_DISPENSER);
		}
	puts("  dispenser: split composition needs an ADMITTED second player 1/1");
}

static void test_distinct_space(void) {
	/* "the machine, bag, selection label and button hints have distinct
	 * space" -- checked against the compact composition the screen declares. */
	struct container_compact v;
	assert(container_compact_open(&v, WINDOW_TYPE_DISPENSER, DISPENSER_SIZE, 0, 640,
								  240));
	/* UI card 02: the split dispenser is two light boxes (machine, bag) with
	 * a 14 px title row each (round 2: 17 rows, boxes from the pane's outer
	 * margin, row 24); there is no shared header band any more. Every
	 * box slot sits inside its box under the title row; a controller notice
	 * composes into the bag box's title row; the live hotbar cells are the
	 * HUD's, between the boxes and the hint strip (196). */
	struct gutil_button_bounds box[2], notice;
	assert(container_compact_boxes(&v, box) == 2);
	struct window_container wc;
	assert(windowc_create(&wc, WINDOW_TYPE_DISPENSER, DISPENSER_SIZE));
	container_compact_notice_bounds(&v, &wc, 100, &notice);
	/* DESIGN-BUILD 11-22 (lane 1 handoff; r20 / r21 split containers, lower pane b = 12): boxes from row b+7 = 19; the title row is rows
	 * box+5..box+18, the cells start at box+20 */
	assert(box[0].y >= 12 && box[1].y >= 12);
	assert(notice.width > 0 && notice.x >= box[1].x && notice.x + notice.width <= box[1].x + box[1].width
		   && notice.y >= box[1].y && notice.y + notice.height <= box[1].y + 20);
	struct menu_rect note = {notice.x, notice.y, notice.width, notice.height};
	for(size_t k = 0; k < v.count; k++) {
		int e = container_slot_extent(&v.menu, &v.slots[k]);
		struct menu_rect slot = {v.slots[k].x, v.slots[k].y, e, e};
		assert(!menu_rect_overlap(&slot, &note));
		/* ... nor into the hint band (r21: rows b+176 ..). */
		assert(slot.y + slot.h <= 12 + 176);
		/* r21: the hotbar row is inside the Inventory box like the bag */
		const struct gutil_button_bounds* home = &box[v.slots[k].slot < 9 ? 0 : 1];
		assert(slot.x >= home->x + 2 && slot.x + e <= home->x + home->width - 2);
		assert(slot.y >= home->y + 20 && slot.y + e <= home->y + home->height - 2);
	}
	struct container_input page = {.page = true};
	container_compact_step(&v, &wc, 7, &page, 0.016f, container_menu_send, NULL);
	windowc_destroy(&wc);
	puts("  dispenser: machine/bag, header and prompt rows keep distinct space "
		 "1/1");
}

int main(void) {
	puts("approved dispenser layout");
	/* Real item registry: the selection label must name the ITEM. */
	blocks_init();
	items_init();
	test_full_layout_slots();
	test_compact_layout_slots();
	test_p2_acceptance_gate();
	test_distinct_space();
	puts("PASS approved dispenser layout");
	return 0;
}
