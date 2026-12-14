/* Copyright (c) 2026 CaveWii contributors. GPL-3.0-or-later. */
/* Console Workbench / Pocket Ledger recipe guide -- see recipe_browser.h. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "recipe_browser.h"
#include "../../network/inventory_crafting.h"
#include "container_compact.h"
#include "hud_survival_row.h"
#include "../game_state.h"
#include "../../config.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../block/blocks_data.h"
#include "../../item/items.h"
#include "../../item/recipe.h"
#include "../../platform/gfx.h"
#include "../../platform/input_glyph.h"
#include "../../platform/input_owner.h"
#include "../../platform/menu_sound.h"
#include "../../platform/time.h"
#include "../client_session.h"

#define CATALOG_NO_ALT RECIPE_CATALOG_NO_ALT

/* ---------------------------------------------------------- the catalog -- */

/* Approved catalog (docs/ui_design/approved/menus.html #recipe-catalog,
 * recipe.c sha256 62171042ac17355e70c878cab13e02fb3505948b8d2f4e68049d86ae9c046b15).
 * Entries are flat registry indices in the recipe_craft.h numbering, so a
 * selection made here names the same registration on the server with no
 * translation table. tests/test_recipe_ui.c re-derives the counts, the
 * exclusions and the stew merge from the live registry. */
static const struct recipe_catalog_entry catalog_entries[RECIPE_CATALOG_ENTRIES] = {
	{71,CATALOG_NO_ALT}, {50,CATALOG_NO_ALT}, {51,CATALOG_NO_ALT}, {52,CATALOG_NO_ALT}, {49,CATALOG_NO_ALT}, {21,CATALOG_NO_ALT},
	{22,CATALOG_NO_ALT}, {42,CATALOG_NO_ALT}, {134,CATALOG_NO_ALT}, {133,CATALOG_NO_ALT}, {132,CATALOG_NO_ALT}, {131,CATALOG_NO_ALT},
	{130,CATALOG_NO_ALT}, {129,CATALOG_NO_ALT}, {128,CATALOG_NO_ALT}, {127,CATALOG_NO_ALT}, {126,CATALOG_NO_ALT}, {125,CATALOG_NO_ALT},
	{124,CATALOG_NO_ALT}, {123,CATALOG_NO_ALT}, {122,CATALOG_NO_ALT}, {121,CATALOG_NO_ALT}, {120,CATALOG_NO_ALT}, {119,CATALOG_NO_ALT},
	{37,CATALOG_NO_ALT}, {40,CATALOG_NO_ALT}, {38,CATALOG_NO_ALT}, {39,CATALOG_NO_ALT}, {28,CATALOG_NO_ALT}, {29,CATALOG_NO_ALT},
	{32,CATALOG_NO_ALT}, {30,CATALOG_NO_ALT}, {11,CATALOG_NO_ALT}, {36,CATALOG_NO_ALT}, {6,CATALOG_NO_ALT}, {5,CATALOG_NO_ALT},
	{34,CATALOG_NO_ALT}, {55,CATALOG_NO_ALT}, {41,CATALOG_NO_ALT}, {56,CATALOG_NO_ALT}, {9,CATALOG_NO_ALT}, {57,CATALOG_NO_ALT},
	{31,CATALOG_NO_ALT}, {7,CATALOG_NO_ALT}, {75,CATALOG_NO_ALT}, {80,CATALOG_NO_ALT}, {90,CATALOG_NO_ALT}, {95,CATALOG_NO_ALT},
	{85,CATALOG_NO_ALT}, {76,CATALOG_NO_ALT}, {81,CATALOG_NO_ALT}, {91,CATALOG_NO_ALT}, {96,CATALOG_NO_ALT}, {86,CATALOG_NO_ALT},
	{77,CATALOG_NO_ALT}, {82,CATALOG_NO_ALT}, {92,CATALOG_NO_ALT}, {97,CATALOG_NO_ALT}, {87,CATALOG_NO_ALT}, {78,CATALOG_NO_ALT},
	{83,CATALOG_NO_ALT}, {93,CATALOG_NO_ALT}, {98,CATALOG_NO_ALT}, {88,CATALOG_NO_ALT}, {35,CATALOG_NO_ALT}, {16,CATALOG_NO_ALT},
	{73,CATALOG_NO_ALT}, {43,CATALOG_NO_ALT}, {25,CATALOG_NO_ALT}, {24,CATALOG_NO_ALT}, {26,CATALOG_NO_ALT}, {74,CATALOG_NO_ALT},
	{79,CATALOG_NO_ALT}, {89,CATALOG_NO_ALT}, {94,CATALOG_NO_ALT}, {84,CATALOG_NO_ALT}, {0,CATALOG_NO_ALT}, {44,CATALOG_NO_ALT},
	{99,CATALOG_NO_ALT}, {107,CATALOG_NO_ALT}, {115,CATALOG_NO_ALT}, {111,CATALOG_NO_ALT}, {100,CATALOG_NO_ALT}, {108,CATALOG_NO_ALT},
	{116,CATALOG_NO_ALT}, {112,CATALOG_NO_ALT}, {101,CATALOG_NO_ALT}, {109,CATALOG_NO_ALT}, {117,CATALOG_NO_ALT}, {113,CATALOG_NO_ALT},
	{102,CATALOG_NO_ALT}, {110,CATALOG_NO_ALT}, {118,CATALOG_NO_ALT}, {114,CATALOG_NO_ALT}, {59,CATALOG_NO_ALT}, {60,CATALOG_NO_ALT},
	{58,CATALOG_NO_ALT}, {64,CATALOG_NO_ALT}, {65,CATALOG_NO_ALT}, {63,CATALOG_NO_ALT}, {61,CATALOG_NO_ALT}, {62,CATALOG_NO_ALT},
	{27,CATALOG_NO_ALT}, {8,CATALOG_NO_ALT}, {10,CATALOG_NO_ALT}, {18,CATALOG_NO_ALT}, {19,CATALOG_NO_ALT}, {20,CATALOG_NO_ALT},
	{12,CATALOG_NO_ALT}, {13,CATALOG_NO_ALT}, {14,CATALOG_NO_ALT}, {15,CATALOG_NO_ALT}, {53,CATALOG_NO_ALT}, {45,46},
	{72,CATALOG_NO_ALT}, {17,CATALOG_NO_ALT}, {23,CATALOG_NO_ALT}, {70,CATALOG_NO_ALT}, {33,CATALOG_NO_ALT}, {54,CATALOG_NO_ALT},
	{47,CATALOG_NO_ALT}, {48,CATALOG_NO_ALT}, {136,CATALOG_NO_ALT}, {146,CATALOG_NO_ALT}, {145,CATALOG_NO_ALT}, {142,CATALOG_NO_ALT},
	{143,CATALOG_NO_ALT}, {141,CATALOG_NO_ALT}, {138,CATALOG_NO_ALT}, {140,CATALOG_NO_ALT}, {135,CATALOG_NO_ALT}, {144,CATALOG_NO_ALT},
	{147,CATALOG_NO_ALT}, {148,CATALOG_NO_ALT}, {149,CATALOG_NO_ALT}, {139,CATALOG_NO_ALT}, {137,CATALOG_NO_ALT}, {2,CATALOG_NO_ALT},
	{1,CATALOG_NO_ALT}, {3,CATALOG_NO_ALT}, {4,CATALOG_NO_ALT}, {67,CATALOG_NO_ALT}, {66,CATALOG_NO_ALT}, {68,CATALOG_NO_ALT},
	{69,CATALOG_NO_ALT},
};

static const struct recipe_catalog_family catalog_families[RECIPE_CATALOG_FAMILIES] = {
	{"Planks", 0, 1}, {"Slabs", 1, 4}, {"Stairs", 5, 2}, {"Wool", 7, 17},
	{"Sandstone", 24, 1}, {"Bricks", 25, 1}, {"Snow", 26, 1}, {"Clay", 27, 1},
	{"Fences", 28, 1}, {"Doors", 29, 2}, {"Trapdoors", 31, 1}, {"Ladders", 32, 1},
	{"Workbench", 33, 1}, {"Furnace", 34, 1}, {"Chests", 35, 1}, {"Bed", 36, 1},
	{"Torches", 37, 1}, {"Glowstone", 38, 1}, {"Jack o'lantern", 39, 1},
	{"Bookshelf", 40, 1}, {"Painting", 41, 1}, {"Sign", 42, 1}, {"Jukebox", 43, 1},
	{"Pickaxes", 44, 5}, {"Shovels", 49, 5}, {"Axes", 54, 5}, {"Hoes", 59, 5},
	{"Shears", 64, 1}, {"Bucket", 65, 1}, {"Fishing rod", 66, 1},
	{"Flint and steel", 67, 1}, {"Compass", 68, 1}, {"Clock", 69, 1}, {"Map", 70, 1},
	{"Swords", 71, 5}, {"Bow", 76, 1}, {"Arrows", 77, 1}, {"Helmets", 78, 4},
	{"Chestplates", 82, 4}, {"Leggings", 86, 4}, {"Boots", 90, 4},
	{"Redstone torch", 94, 1}, {"Repeater", 95, 1}, {"Lever", 96, 1},
	{"Button", 97, 1}, {"Pressure plates", 98, 2}, {"Pistons", 100, 2},
	{"Dispenser", 102, 1}, {"Note block", 103, 1}, {"TNT", 104, 1},
	{"Rails", 105, 3}, {"Minecarts", 108, 3}, {"Boat", 111, 1},
	{"Bread", 112, 1}, {"Stew", 113, 1}, {"Cookies", 114, 1}, {"Cake", 115, 1},
	{"Golden apple", 116, 1}, {"Sugar", 117, 1}, {"Bowls", 118, 1},
	{"Sticks", 119, 1}, {"Paper", 120, 1}, {"Books", 121, 1}, {"Dyes", 122, 15},
	{"Resource blocks", 137, 4}, {"Unpacking", 141, 4},
};

static const struct recipe_catalog_category catalog_categories[RECIPE_CATALOG_CATEGORIES] = {
	{"Building", 0, 12}, {"Home", 12, 11}, {"Tools", 23, 11}, {"Combat", 34, 7},
	{"Redstone", 41, 9}, {"Travel", 50, 3}, {"Food", 53, 7}, {"Materials", 60, 6},
};

/* Deliberate availability policy (crafting-chests.md): all four chainmail
 * registrations stay out of the menu (non-Beta BLOCK_IRON_CHEST recipe was
 * removed completely per maintainer 2026-12-12). Chainmail remains valid
 * inventory/chest content; this is not a claim about Beta mob drops. */
static const uint16_t catalog_excluded[] = {103, 104, 105, 106};

unsigned recipe_catalog_category_count(void) {
	return RECIPE_CATALOG_CATEGORIES;
}

const char* recipe_catalog_category_name(unsigned category) {
	return category < RECIPE_CATALOG_CATEGORIES
		? catalog_categories[category].name : "";
}

unsigned recipe_catalog_family_count(unsigned category) {
	return category < RECIPE_CATALOG_CATEGORIES
		? catalog_categories[category].count : 0;
}

static const struct recipe_catalog_family* family_of(unsigned category,
	unsigned family) {
	if(category >= RECIPE_CATALOG_CATEGORIES
	   || family >= catalog_categories[category].count) return NULL;
	return catalog_families + catalog_categories[category].first + family;
}

const char* recipe_catalog_family_name(unsigned category, unsigned family) {
	const struct recipe_catalog_family* f = family_of(category, family);
	return f ? f->name : "";
}

unsigned recipe_catalog_variant_count(unsigned category, unsigned family) {
	const struct recipe_catalog_family* f = family_of(category, family);
	return f ? f->count : 0;
}

bool recipe_catalog_lookup(unsigned category, unsigned family, unsigned variant,
	struct recipe_catalog_entry* out) {
	const struct recipe_catalog_family* f = family_of(category, family);
	if(!f || variant >= f->count) return false;
	if(out) *out = catalog_entries[f->first + variant];
	return true;
}

bool recipe_catalog_excluded(uint16_t recipe) {
	for(size_t k = 0; k < sizeof(catalog_excluded) / sizeof(catalog_excluded[0]); k++)
		if(catalog_excluded[k] == recipe) return true;
	return false;
}

/* ------------------------------------------------- registry decode/names -- */

void recipe_browser_name(struct item_data item, bool exact, char* name, size_t capacity) {
	/* PARITY-TEXT: an exact-metadata name is Beta's own per-damage name
	 * (item_display_name: en_US.lang through getItemNameIS -- "Yellow Wool",
	 * "Bone Meal", "Charcoal", "Wooden Slab"); a wildcard ingredient shows
	 * the registry name. */
	struct item* def = item_get(&item);
	const char* shown = !def ? "Unknown"
		: exact ? item_display_name(&item) : def->name;
	snprintf(name, capacity, "%s", shown);
}

bool recipe_browser_entry_at(uint16_t index, struct recipe_browser_entry* e) {
	*e = (struct recipe_browser_entry){0};
	size_t shaped = array_recipe_size(recipes_crafting);
	size_t k_index = index;
	if(k_index < shaped) {
		const struct recipe* r = array_recipe_cget(recipes_crafting, k_index);
		e->result = r->result; e->width = (unsigned)r->width; e->height = (unsigned)r->height;
		for(size_t k = 0; k < r->width * r->height; k++) {
			size_t cell = k / r->width * 3 + k % r->width;
			e->cells[cell] = r->shape[k].item;
			e->exact[cell] = r->shape[k].match_durability;
		}
	} else {
		k_index -= shaped;
		if(k_index >= array_recipe_shapeless_size(recipes_crafting_shapeless)) return false;
		const struct recipe_shapeless* r
			= array_recipe_shapeless_cget(recipes_crafting_shapeless, k_index);
		e->result = r->result; e->shapeless = true;
		e->width = 3; e->height = (unsigned)((r->count + 2) / 3);
		for(size_t k = 0; k < r->count; k++) {
			e->cells[k] = r->ingredients[k].item;
			e->exact[k] = r->ingredients[k].match_durability;
		}
	}
	/* Registry ingredient counts describe one occupied grid cell, not a stack
	 * recipe. Normalize the preview to the one item consumed from each cell. */
	for(unsigned k = 0; k < 9; k++) if(e->cells[k].id) e->cells[k].count = 1;
	return true;
}

static unsigned clamp_family(const struct recipe_browser* b) {
	unsigned f = b->family[b->category < RECIPE_CATALOG_CATEGORIES ? b->category : 0];
	unsigned count = recipe_catalog_family_count(b->category);
	return count && f < count ? f : 0;
}

static unsigned clamp_variant(const struct recipe_browser* b, unsigned family) {
	unsigned flat = catalog_categories[b->category].first + family;
	unsigned v = b->variant[flat];
	unsigned count = catalog_families[flat].count;
	return v < count ? v : 0;
}

static bool selected_entry(const struct recipe_browser* b,
	struct recipe_catalog_entry* out) {
	if(b->category >= RECIPE_CATALOG_CATEGORIES) return false;
	unsigned family = clamp_family(b);
	return recipe_catalog_lookup(b->category, family, clamp_variant(b, family), out);
}

uint16_t recipe_browser_selected_index(const struct recipe_browser* b) {
	struct recipe_catalog_entry entry;
	/* Always the MAIN registration of a merged entry: it is the one Beta's
	 * CraftingManager resolves first, so it is the one the server can honour. */
	return selected_entry(b, &entry) ? entry.recipe : RECIPE_CRAFT_INDEX_NONE;
}

bool recipe_browser_selected(const struct recipe_browser* b, unsigned arrangement,
	struct recipe_browser_entry* out) {
	struct recipe_catalog_entry entry;
	if(!selected_entry(b, &entry)) return false;
	uint16_t index = entry.recipe;
	if(arrangement && entry.alternate != RECIPE_CATALOG_NO_ALT)
		index = entry.alternate;
	return recipe_browser_entry_at(index, out);
}

bool recipe_browser_fits(const struct recipe_browser_entry* e, unsigned grid) {
	if(grid != 2 && grid != 3) return false;
	if(!e->shapeless) return e->width <= grid && e->height <= grid;
	unsigned count = 0;
	for(unsigned k = 0; k < 9; k++) count += e->cells[k].id != 0;
	return count <= grid * grid;
}

size_t recipe_browser_stock(const struct recipe_browser_entry* e,
	const struct inventory* inv, size_t base, struct recipe_browser_stock stock[9]) {
	size_t count = 0;
	memset(stock, 0, sizeof(*stock) * 9);
	for(unsigned k = 0; k < 9; k++) {
		if(!e->cells[k].id) continue;
		size_t j = 0;
		while(j < count && !(stock[j].item.id == e->cells[k].id
			&& stock[j].exact == e->exact[k]
			&& (!e->exact[k] || stock[j].item.durability == e->cells[k].durability))) j++;
		if(j == count) {
			stock[count].item = e->cells[k];
			stock[count++].exact = e->exact[k];
		}
		stock[j].need++;
	}
	/* Reserve only what each exact requirement needs. Surplus remains available
	 * to wildcard rows. This is display accounting, never an inventory mutation. */
	if(inv && (base > inv->capacity || inv->capacity - base < 36)) inv = NULL;
	unsigned reserved[36] = {0};
	for(unsigned pass = 0; pass < 2; pass++) for(size_t j = 0; j < count; j++) {
		if(stock[j].exact != (pass == 0)) continue;
		unsigned remaining = stock[j].need;
		for(size_t k = 0; inv && k < 36; k++) {
			struct item_data item;
			if(!inventory_get_slot((struct inventory*)inv, base + k, &item)
			   || item.id != stock[j].item.id
			   || (stock[j].exact && item.durability != stock[j].item.durability)) continue;
			unsigned available = item.count > reserved[k] ? item.count - reserved[k] : 0;
			stock[j].have += available;
			unsigned take = available < remaining ? available : remaining;
			reserved[k] += take; remaining -= take;
		}
	}
	return count;
}

/* ------------------------------------------------------------- lifecycle -- */

void recipe_browser_open(struct recipe_browser* b, unsigned grid) {
	b->active = true;
 b->close_status[0]=0;
	b->availability_busy=false;
	b->availability_reason=RECIPE_CRAFT_BUSY;
	b->availability_index=RECIPE_CRAFT_INDEX_NONE;
	b->suspended = false;
	b->details = false;
	b->blocked = false;
	b->pending = false;
	b->close_after_craft = false;
	b->has_reason = false;
	b->detail_page = 0;
	b->detail_shape = 0;
	b->detail_timer = 0.0F;
	b->grid = (uint8_t)(grid == 2 ? 2 : 3);
	b->focus = (struct gutil_menu_focus){.initialized=true};
	b->footer_selected = 0; /* Craft is the ring's action. */
	b->footer_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	b->repeat = (struct gutil_menu_repeat){0};
	if(b->category >= RECIPE_CATALOG_CATEGORIES) b->category = 0;
	/* Read once per open, never per frame: the alternation is a presentation
	 * preference, and the config tree is a JSON walk. */
	b->reduced_motion = config_read_int(&gstate.config_user,
		"gui.reduced_motion", 0) != 0;
}

void recipe_browser_refresh_availability(struct recipe_browser* b,struct window_container* wc,bool session_busy) {
 b->availability_index=recipe_browser_selected_index(b);
 b->availability_reason=wc?inventory_crafting_one_batch_preflight(windowc_get_latest(wc),wc->type,b->availability_index):RECIPE_CRAFT_INVALID_REQUEST;
 b->availability_busy=session_busy||(wc&&(windowc_actions_pending(wc)||wc->quick_pending||wc->correction_pending||wc->transaction_reply_pending));
 if(b->availability_busy)b->availability_reason=RECIPE_CRAFT_BUSY;
}

void recipe_browser_craft_reply(struct recipe_browser* b,
	enum recipe_craft_reason reason) {
	if(!b) return;
	b->pending = false;
	b->reason = reason;
	/* A completed craft says nothing; only a rejection needs a line, and it is
	 * shown silently (sound-events.md: failed actions are silent). */
	b->has_reason = reason != RECIPE_CRAFT_OK;
}

/* ------------------------------------------------------------------ step -- */

/* The guide's prompts are the shared bottom hint row (controller UI
 * redesign 2026-10-31, part B): no glyph is drawn inside the panel. This is
 * the row's top in the 640x480 / 640x240 design box (geometry seam). */
static int footer_y(unsigned grid,int h) {
 (void)grid;
 return h>=480 ? 480-GUTIL_HINT_BOTTOM_FULL-GUTIL_HINT_STRIP_H : 240-GUTIL_HINT_BOTTOM_SPLIT-GUTIL_HINT_STRIP_H;
}
/* What a footer cell DOES, independent of where it sits in the row: the
 * pointer and the painter share the row, and the step code dispatches on
 * this, never on a cell's position. */
enum recipe_footer_action { RECIPE_FOOTER_CRAFT, RECIPE_FOOTER_DETAILS,
 RECIPE_FOOTER_MANUAL, RECIPE_FOOTER_CLOSE, RECIPE_FOOTER_PAGE, RECIPE_FOOTER_LEGEND };
/* An ACTION cell of the row (the one legend cell -- Category -- names the
 * L+R pair but is not a pointer target). `cell` indexes row->cells.
 * Sol review 10-31 item 2: "Inventory" (the page swap back) IS an action
 * cell: the callers' page_swap test reads it through
 * recipe_browser_row_page_swap before the step runs. */
struct recipe_footer_item { int cell; enum recipe_footer_action action; };
/* WIRING-PLAN B2: personal Crafting page Inventory | Category (L+R) |
 * Craft xN | Details | Close; the workbench guide Category | Craft xN |
 * Details | Manual Grid | Close (its quick = Manual Grid behaviour stays).
 * Details: Craft | (Manual Grid) | Back, plus Inventory on the page.
 * "Inventory" is the PAGE_SWAP binding and "Category" the PREVIOUS+PAGE
 * pair; an unbound role is left out by the row helper. Returns the number of
 * action cells. */
static size_t recipe_footer(const struct recipe_browser* b,
 const struct container_glyphs* glyphs, unsigned count,int x,int y,int width,int height,
 struct gutil_hint_row* row, struct recipe_footer_item out[4], char craft[32]) {
 if(count>1)snprintf(craft,32,"Craft x%u",count);else snprintf(craft,32,"Craft");
 struct gutil_hint_item items[6];enum recipe_footer_action acts[6];int n=0;
 bool page=b->grid==2;
 if(page){items[n]=(struct gutil_hint_item){.roles={IB_GUI_PAGE_SWAP},.label="Inventory",.priority=2};acts[n++]=RECIPE_FOOTER_PAGE;}
 if(!b->details){items[n]=(struct gutil_hint_item){.roles={IB_GUI_PREVIOUS,IB_GUI_PAGE},.role_count=2,.label="Category",.priority=1};acts[n++]=RECIPE_FOOTER_LEGEND;}
 items[n]=(struct gutil_hint_item){.roles={IB_GUI_CLICK},.label=craft,.priority=6};acts[n++]=RECIPE_FOOTER_CRAFT;
 if(!b->details){items[n]=(struct gutil_hint_item){.roles={IB_GUI_SPLIT},.label="Details",.priority=5};acts[n++]=RECIPE_FOOTER_DETAILS;}
 if(!page){items[n]=(struct gutil_hint_item){.roles={IB_GUI_QUICK_MOVE},.label="Manual Grid",.priority=3};acts[n++]=RECIPE_FOOTER_MANUAL;}
 items[n]=(struct gutil_hint_item){.roles={IB_INVENTORY},.label=b->details?"Back":"Close",.keep=true};acts[n++]=RECIPE_FOOTER_CLOSE;
 struct input_player_frame frame;container_compact_glyph_frame(glyphs,&frame);
 if(!gutil_hint_row_layout(&frame,x,y,width,height,height<480,GUTIL_HINT_ALIGN_LEFT,items,n,row))return 0;
 /* Action order: Craft first (footer_selected 0 is the default A target),
  * the Inventory page cell LAST although it leads the drawn row. */
 size_t m=0;
 for(int k=0;k<row->count&&m<4;k++)if(acts[row->cells[k].item]!=RECIPE_FOOTER_LEGEND&&acts[row->cells[k].item]!=RECIPE_FOOTER_PAGE)
  out[m++]=(struct recipe_footer_item){k,acts[row->cells[k].item]};
 for(int k=0;k<row->count&&m<4;k++)if(acts[row->cells[k].item]==RECIPE_FOOTER_PAGE)
  out[m++]=(struct recipe_footer_item){k,RECIPE_FOOTER_PAGE};
 return m;
}
/* Measurement seam for the tests: the DRAWN row (viewport-local), from the
 * same helper the painter and the pointer use. `page_x` is the Inventory
 * legend cell's x, or -1; xs/widths are the ACTION cells. */
size_t recipe_browser_footer_probe(const struct recipe_browser* b,
 const struct container_glyphs* glyphs,unsigned count,int* page_x,int* page_w,
 int xs[4],int widths[4]);
size_t recipe_browser_footer_probe(const struct recipe_browser* b,
 const struct container_glyphs* glyphs,unsigned count,int* page_x,int* page_w,
 int xs[4],int widths[4]) {
 struct gutil_hint_row row;struct recipe_footer_item items[4];char craft[32];
 size_t n=recipe_footer(b,glyphs,count,0,0,640,480,&row,items,craft);
 *page_x=-1;*page_w=0;
 for(int k=0;k<row.count;k++)if(!strcmp(row.cells[k].label,"Inventory")){*page_x=row.cells[k].rect.x;*page_w=row.cells[k].rect.width;}
 for(size_t k=0;k<n;k++){xs[k]=row.cells[items[k].cell].rect.x;widths[k]=row.cells[items[k].cell].rect.width;}
 return n;
}
static int recipe_footer_hit(const struct gutil_hint_row* row,const struct recipe_footer_item* items,size_t n,float x,float y) {
 int cell=-1;
 for(int k=0;k<row->count;k++)if(gutil_button_hit(&row->cells[k].rect,x,y))cell=k;
 for(size_t k=0;k<n;k++)if(items[k].cell==cell)return (int)k;
 return -1;
}
bool recipe_browser_row_page_swap(const struct recipe_browser* b,
 const struct container_glyphs* glyphs,const struct container_input* in,int width,int height) {
 if(!b||!glyphs||!in||!b->active||b->grid!=2||b->suspended||in->suspended||!in->pick
  ||!in->pointer_valid||in->up||in->down||in->left||in->right)return false;
 if(in->pointer_x<0||in->pointer_x>=width||in->pointer_y<0||in->pointer_y>=height)return false;
 struct recipe_browser_entry entry={0};recipe_browser_selected(b,0,&entry);
 struct recipe_footer_item items[4];char craft[32];struct gutil_hint_row row;
 size_t n=recipe_footer(b,glyphs,entry.result.count,0,0,width,height,&row,items,craft);
 int hit=recipe_footer_hit(&row,items,n,in->pointer_x,in->pointer_y);
 return hit>=0&&items[hit].action==RECIPE_FOOTER_PAGE;
}


#define CATEGORY_TAB_X 80
#define CATEGORY_TAB_STEP 36
static const uint16_t category_icons[RECIPE_CATALOG_CATEGORIES]={
 BLOCK_BRICKS,ITEM_BED,ITEM_IRON_PICKAXE,ITEM_IRON_SWORD,
 ITEM_REDSTONE,ITEM_MINECART,ITEM_BREAD,ITEM_IRON};
void recipe_browser_geometry(int height,unsigned family,unsigned count,
 unsigned variant,unsigned variants,struct recipe_browser_geometry* g) {
 recipe_browser_geometry_grid(3,height,family,count,variant,variants,g);
}
MENU_ONE_COPY void recipe_browser_geometry_grid(unsigned grid,int height,unsigned family,unsigned count,
 unsigned variant,unsigned variants,struct recipe_browser_geometry* g) {
 *g=(struct recipe_browser_geometry){0};
 bool full=height>=480,page=grid==2;
 /* ci-1101/07: the full Crafting page's panel starts at 46 (was 32) so the
  * page header above it sits in the TV-safe band (24..44, see
  * container_page_header_y); it still ends at 362, above the hearts. */
 g->panel_y=full ? (page?46:24) : (page?8:16);g->footer_y=footer_y(grid,height);
 /* 2026-10-31 part B: the prompts left the panel for the bottom hint row,
  * so the panel ends above it -- full screen also above the gameplay hearts
  * (y 363); the content's lowest row (inventory grid / costs, to panel+308)
  * still fits. */
 g->panel_h=full ? (page?316:320) : page ? 184 : 176;
 /* Split Crafting page: the header row (y 20) pushes tabs/strip down by
  * 28 px and the name row up against the strip (approved v1-6). */
 bool split_page=page&&!full;
 g->category_y=g->panel_y+(split_page?34:8);
 g->family_y=g->panel_y+(split_page?78:58);
 g->name_y=g->panel_y+(split_page?126:116);
 /* T13 fix r1: the split page has 2 px between rows, so its chevrons hug
  * the strip; elsewhere the frozen approved offsets stay. */
 g->variant_up_y=g->family_y-(split_page?10:16);
 g->variant_down_y=g->family_y+38;
 g->band_top=g->family_y-(split_page?10:18);
 g->band_bottom=g->family_y+(split_page?46:54);
 g->visible=count<7 ? count : 7;
 if(!g->visible)return;
 g->first=family>g->visible/2 ? family-g->visible/2 : 0;
 if(g->first+g->visible>count)g->first=count-g->visible;
 char counter[24];snprintf(counter,sizeof counter,"%u/%u",variant+1,variants);
 int extra=variants>1 ? gutil_font_width(counter,16)+6 : 0;
 int total=(int)g->visible*56+((int)g->visible-1)*6+extra;
 int at=72+(496-total)/2;
 for(unsigned k=0;k<g->visible;k++) {
  g->tile_x[k]=at+10;g->cell_width[k]=56+(k+g->first==family ? extra : 0);
  at+=g->cell_width[k]+6;
 }
}
void recipe_browser_pattern_cells(const struct recipe_browser_entry* e,unsigned grid,
 bool blocked,struct item_data out[9]) {
 memset(out,0,sizeof(*out)*9);
 if(!e||blocked||(grid!=2&&grid!=3))return;
 if(grid==3){memcpy(out,e->cells,sizeof(*out)*9);return;}
 if(e->shapeless){unsigned at=0;for(unsigned k=0;k<9 && at<4;k++)if(e->cells[k].id)out[at++]=e->cells[k];}
 else {out[0]=e->cells[0];out[1]=e->cells[1];out[2]=e->cells[3];out[3]=e->cells[4];}
}

enum recipe_browser_action recipe_browser_step(struct recipe_browser* b,
 const struct container_input* in,int width,int height,float dt) {
 struct container_glyphs glyphs;container_compact_active_glyphs(&glyphs);
 return recipe_browser_step_owned(b,in,&glyphs,width,height,dt);
}
enum recipe_browser_action recipe_browser_step_owned(struct recipe_browser* b,
 const struct container_input* in,const struct container_glyphs* glyphs,int width,int height,float dt) {
	if(in->suspended) {
		b->suspended = true;
		b->focus.pointer_owner = false;
		b->repeat = (struct gutil_menu_repeat){0};
		return RECIPE_BROWSER_NONE;
	}
	/* Recovery consumes the first reconnected frame: a button still held from
	 * before the loss must not act. */
	if(b->suspended) { b->suspended = false; return RECIPE_BROWSER_NONE; }
	if(b->category >= RECIPE_CATALOG_CATEGORIES) b->category = 0;

	int direction = in->left ? -2 : in->right ? 2 : in->up ? -1 : in->down ? 1 : 0;
	bool pointer = in->pointer_valid && in->pointer_x >= 0 && in->pointer_x < width
		&& in->pointer_y >= 0 && in->pointer_y < height;
	bool owns = gutil_menu_pointer_focus(&b->focus, pointer,
		in->pointer_x, in->pointer_y, direction != 0);
	b->pointer_x = in->pointer_x;
	b->pointer_y = in->pointer_y;
	int px = (int)in->pointer_x - (width - 640) / 2;
	int py = (int)in->pointer_y - (height - (height >= 480 ? 480 : 240)) / 2;
	struct recipe_browser_entry footer_entry={0};recipe_browser_selected(b,0,&footer_entry);
	struct recipe_footer_item actions[4];char craft_label[32];struct gutil_hint_row footer_row;
	size_t action_count=recipe_footer(b,glyphs,footer_entry.result.count,0,0,width,height,&footer_row,actions,craft_label);
	int footer_hit=pointer?recipe_footer_hit(&footer_row,actions,action_count,in->pointer_x,in->pointer_y):-1;
	bool navigating=direction!=0||in->previous||in->page;
	if(navigating){b->footer_selected=0;b->footer_origin=GUTIL_MENU_ORIGIN_DIRECTIONAL;}
	/* Over blank the pointer keeps the last REAL target (Fable G4 review 1):
	 * pointing the Remote away then fires it under rule (3), as in
	 * screen_pause.c / container_menu.c. */
	else if(owns){if(footer_hit>=0)b->footer_selected=footer_hit;
		b->footer_origin=GUTIL_MENU_ORIGIN_POINTER;}
	struct gutil_menu_decision footer_decision=gutil_menu_activate_decide(
		(struct gutil_menu_activate_state){.pressed=in->pick,.navigated=navigating,
		 .pointer_valid=pointer,.selection_origin=b->footer_origin,
		 .hovered=footer_hit,.hovered_enabled=footer_hit>=0,
		 .selected=b->footer_selected,.selected_enabled=b->footer_selected>=0});
	b->footer_selected=footer_decision.selected;
	b->footer_origin=footer_decision.selection_origin;
	int footer_action=footer_decision.action==GUTIL_MENU_ACTIVATE
		&&footer_decision.target>=0&&(size_t)footer_decision.target<action_count?
		(int)actions[footer_decision.target].action:-1;

 if(b->close_after_craft && !b->pending){b->close_after_craft=false;return RECIPE_BROWSER_CLOSE;}
 /* The Inventory cell is the page swap, consumed by the caller's page_swap
  * test (recipe_browser_row_page_swap) before this step; here it is inert. */
 if(footer_action==RECIPE_FOOTER_PAGE)return RECIPE_BROWSER_NONE;
 if(b->pending) {
  if(in->close || footer_action==RECIPE_FOOTER_CLOSE)b->close_after_craft=true;
  b->repeat=(struct gutil_menu_repeat){0};
  return RECIPE_BROWSER_NONE;
 }

	if(b->details) {
		/* The merged stew entry keeps its main pattern still and alternates the
		 * two arrangements HERE, once a second. A reduced-motion preference
		 * pins it to the first arrangement. */
		struct recipe_catalog_entry entry;
		bool merged = selected_entry(b, &entry)
			&& entry.alternate != RECIPE_CATALOG_NO_ALT;
		if(merged && !b->reduced_motion) {
			b->detail_timer += dt;
			while(b->detail_timer >= 1.0F) {
				b->detail_timer -= 1.0F;
				b->detail_shape ^= 1;
			}
		} else {
			b->detail_timer = 0.0F;
			b->detail_shape = 0;
		}
		if(in->close || footer_action==RECIPE_FOOTER_CLOSE) {
			b->details=false;b->footer_selected=0;
			b->footer_origin=GUTIL_MENU_ORIGIN_DEFAULT;
			return RECIPE_BROWSER_NONE;
		}
		if(b->pending)return RECIPE_BROWSER_NONE;
		if(in->quick_move || footer_action==RECIPE_FOOTER_MANUAL)return RECIPE_BROWSER_MANUAL;
		if(footer_action==RECIPE_FOOTER_CRAFT)goto craft;
		return RECIPE_BROWSER_NONE;
	}

	if(in->close) return RECIPE_BROWSER_CLOSE;

	unsigned families = recipe_catalog_family_count(b->category);
	unsigned family = clamp_family(b);
	unsigned flat_family = catalog_categories[b->category].first + family;
	unsigned variants = catalog_families[flat_family].count;
	unsigned variant = clamp_variant(b, family);

	/* Minus/Plus or L/R: category. Left/right: family. Up/down: variant. */
	if(in->previous != in->page) {
		b->category=(uint8_t)((b->category+(in->previous?RECIPE_CATALOG_CATEGORIES-1:1))%RECIPE_CATALOG_CATEGORIES);
		b->has_reason = false;
		return RECIPE_BROWSER_NONE;
	}

	int step = gutil_menu_repeat_step(&b->repeat, direction, dt);
	if(step == -2 && family) family--;
	if(step == 2 && family + 1 < families) family++;
	if(step == -2 || step == 2) {
		b->family[b->category] = (uint8_t)family;
		flat_family = catalog_categories[b->category].first + family;
		variants = catalog_families[flat_family].count;
		variant = clamp_variant(b, family);
		b->has_reason = false;
	}
	if(step == -1 && variant) variant--;
	if(step == 1 && variant + 1 < variants) variant++;
	if(step == -1 || step == 1) b->has_reason = false;
	b->family[b->category] = (uint8_t)family;
	b->variant[flat_family] = (uint8_t)variant;
 if(step)return RECIPE_BROWSER_NONE;

 if(owns && pointer) {
  struct recipe_browser_geometry g;
  recipe_browser_geometry_grid(b->grid,height,family,families,variant,variants,&g);
  if(in->pick && py>=g.category_y && py<g.category_y+32) {
   if(px>=80 && px<368 && (px-80)%36<32)b->category=(uint8_t)((px-80)/36);
   else if(px>=44&&px<76)b->category=(uint8_t)((b->category+7)%8);
   else if(px>=372&&px<404)b->category=(uint8_t)((b->category+1)%8);
   b->has_reason=false;return RECIPE_BROWSER_NONE;
  }
  if(in->pick && py>=g.band_top&&py<g.band_bottom) {
   if(px>=44&&px<72){if(family){b->family[b->category]--;b->has_reason=false;}return RECIPE_BROWSER_NONE;}
   if(px>=568&&px<596){if(family+1<families){b->family[b->category]++;b->has_reason=false;}return RECIPE_BROWSER_NONE;}
  }
  for(unsigned k=0;k<g.visible;k++)if(px>=g.tile_x[k]&&px<g.tile_x[k]+36&&py>=g.family_y&&py<g.family_y+36){
   if(b->family[b->category]!=g.first+k){b->family[b->category]=(uint8_t)(g.first+k);b->has_reason=false;}return RECIPE_BROWSER_NONE;
  }
  int tx=g.tile_x[family-g.first];
  if(in->pick&&variants>1&&px>=tx&&px<tx+36) {
   if(py>=g.band_top&&py<g.family_y){if(variant){b->variant[flat_family]--;b->has_reason=false;}return RECIPE_BROWSER_NONE;}
   if(py>=g.family_y+36&&py<g.band_bottom){if(variant+1<variants){b->variant[flat_family]++;b->has_reason=false;}return RECIPE_BROWSER_NONE;}
  }
  if(in->pick&&footer_action<0)return RECIPE_BROWSER_NONE;
 }
	if(footer_action==RECIPE_FOOTER_CRAFT)goto craft;
	if(footer_action==RECIPE_FOOTER_DETAILS){b->details=true;b->footer_selected=0;
		b->footer_origin=GUTIL_MENU_ORIGIN_DEFAULT;return RECIPE_BROWSER_NONE;}
	if(footer_action==RECIPE_FOOTER_MANUAL)return RECIPE_BROWSER_MANUAL;
	if(footer_action==RECIPE_FOOTER_CLOSE)return RECIPE_BROWSER_CLOSE;

	if(in->split) { b->details = true; b->detail_page = 0;
		b->footer_selected=0;b->footer_origin=GUTIL_MENU_ORIGIN_DEFAULT;
		return RECIPE_BROWSER_NONE; }
	if(in->quick_move) return RECIPE_BROWSER_MANUAL;
	return RECIPE_BROWSER_NONE;
craft:;
	/* A crafts one batch -- never the Manual Grid. A recipe the station cannot
	 * hold is browsable but not executable ("Needs crafting table"). */
	struct recipe_browser_entry e;
	if(b->has_reason || b->availability_busy || b->availability_index!=recipe_browser_selected_index(b) || b->availability_reason!=RECIPE_CRAFT_OK || !recipe_browser_selected(b, 0, &e) || !recipe_browser_fits(&e, b->grid))
		return RECIPE_BROWSER_NONE;
	return RECIPE_BROWSER_CRAFT;
}

/* ---------------------------------------------------------------- render -- */
MENU_ONE_COPY static void rect(int x,int y,int w,int h,uint8_t gray,uint8_t alpha) {
 gfx_texture(false);gutil_texquad_col(x,y,0,0,0,0,w,h,gray,gray,gray,alpha);gfx_texture(true);
}
static void text_fit(int x,int y,const char* text,int width) {
 char copy[128];snprintf(copy,sizeof copy,"%s",text);
 if(gutil_font_width(copy,16)>width){size_t n=strlen(copy);int dots=gutil_font_width("...",16);
  while(n&&gutil_font_width(copy,16)>width-dots)copy[--n]='\0';
  if(n+3<sizeof copy)memcpy(copy+n,"...",4);
 }
 gutil_text_rgb(x,y,copy,16,false,GUTIL_INK_RGB);
}
void recipe_ui_panel(int x,int y,int w,int h) {
 gfx_bind_texture(&texture_gui_crafting);
 for(int dy=6;dy<h-6;dy+=32)for(int dx=6;dx<w-6;dx+=32){
  int dw=w-6-dx<32?w-6-dx:32,dh=h-6-dy<32?h-6-dy:32;
  gutil_texquad(x+dx,y+dy,150,62,(dw+1)/2,(dh+1)/2,dw,dh);
 }
 gutil_texquad(x,y,0,0,3,3,6,6);
 gutil_texquad(x+6,y,3,0,170,3,w-12,6);
 gutil_texquad(x+w-6,y,173,0,3,3,6,6);
 gutil_texquad(x,y+6,0,3,3,160,6,h-12);
 gutil_texquad(x+w-6,y+6,173,3,3,160,6,h-12);
 gutil_texquad(x,y+h-6,0,163,3,3,6,6);
 gutil_texquad(x+6,y+h-6,3,163,170,3,w-12,6);
 gutil_texquad(x+w-6,y+h-6,173,163,3,3,6,6);
}
/* Scaled recipe illustrations omit stack/durability overlays; the adjacent
 * ledger gives exact counts. Normal inventory slots retain gutil_draw_item. */
static void illustration(struct item_data item,int x,int y,int size) {
 struct item* it=item_get(&item);if(!it||!item.id)return;
 mat4 model;glm_translate_make(model,(vec3){x,y,0});
 float scale=(float)size/(16*GFX_GUI_SCALE);glm_scale(model,(vec3){scale,scale,1});
 gfx_depth_range(.1F,.2F);gfx_write_buffers(true,true,true);
 it->renderItem(it,&item,model,true,R_ITEM_ENV_INVENTORY);
 gfx_write_buffers(true,false,false);gfx_depth_range(0,1);
}
MENU_ONE_COPY static void slot(struct item_data item,int x,int y,bool output) {
 int size=output?52:36;gfx_bind_texture(&texture_gui_crafting);
 gutil_texquad(x,y,output?119:29,output?30:16,output?26:18,output?26:18,size,size);
 if(item.id)gutil_draw_item(&item,x+(size-32)/2,y+(size-32)/2,1);
}
void recipe_ui_chevron(int x,int y,int dx,int dy,bool enabled) {
 for(int k=-3;k<=3;k++){int a=k<0?-k:k;
  int px=dx?x+(dx>0?2*(3-a):2*a):x+6+k*2;
  int py=dy?y+(dy>0?2*(3-a):2*a):y+6+k*2;
  rect(px,py,2,2,enabled?64:160,255);
 }
}
static void pattern(const struct recipe_browser_entry* e,unsigned grid,int x,int y) {
 bool blocked=!recipe_browser_fits(e,grid);struct item_data cells[9];
 recipe_browser_pattern_cells(e,grid,blocked,cells);
 int pad=grid==2?18:0;
 for(unsigned k=0;k<grid*grid;k++)slot(cells[k],x+pad+(int)(k%grid)*36,y+pad+(int)(k/grid)*36,false);
 gfx_bind_texture(&texture_gui_crafting);gutil_texquad(x+112,y+39,90,35,22,15,44,30);
 slot(blocked?(struct item_data){0}:e->result,x+164,y+28,true);
}
static void costs(const struct recipe_browser_stock* stock,size_t n,int x,int y,bool full) {
 gutil_text_rgb(x,full?y:y+8,"Have/Need",16,false,GUTIL_INK_RGB);
 int at=full?x:x+gutil_font_width("Have/Need",16)+12,row=y+18;
 for(size_t k=0;k<n;k++) {
  bool missing=stock[k].have<stock[k].need;
  char text[24];snprintf(text,sizeof text,"%u/%u%s",stock[k].have,stock[k].need,missing?"!":"");
  int width=21+gutil_font_width(text,16);
  if(full&&at!=x&&at+width>x+216){at=x;row+=18;}
  int yy=full?row:y+7;
  illustration(stock[k].item,at,yy,18);
  gutil_text_rgb(at+21,yy+1,text,16,false,missing?170:menu_material_get()->ink[0],missing?0:menu_material_get()->ink[1],missing?0:menu_material_get()->ink[2]);
  at+=width+10;
 }
}
static const char* reason_text(enum recipe_craft_reason reason) {
	switch(reason) {
		case RECIPE_CRAFT_NO_CAPACITY: return "No room for the result";
		case RECIPE_CRAFT_MISSING_INGREDIENTS: return "Missing materials";
		case RECIPE_CRAFT_RECIPE_TOO_LARGE: return "Needs crafting table";
		case RECIPE_CRAFT_CREATE_FAILED: return "Could not create item";
		case RECIPE_CRAFT_NOT_ONE_BATCH: return "Craft refused";
		case RECIPE_CRAFT_BUSY: return "Clear the grid first";
		case RECIPE_CRAFT_TIMED_OUT:
		case RECIPE_CRAFT_STALE_SESSION: return "No reply; try again";
		default: return "Craft refused";
	}
}


MENU_ONE_COPY static void text_right(int right,int y,const char* text,bool missing) {
 gutil_text_rgb(right-gutil_font_width(text,16),y,text,16,false,missing?170:menu_material_get()->ink[0],missing?0:menu_material_get()->ink[1],missing?0:menu_material_get()->ink[2]);
}
static bool required_item(struct item_data item,const struct recipe_browser_stock* stock,size_t n) {
 for(size_t k=0;k<n;k++)if(item.id==stock[k].item.id&&(!stock[k].exact||item.durability==stock[k].item.durability))return true;
 return false;
}

void recipe_browser_render(const struct recipe_browser* b,const struct inventory* inv,size_t base,
 int x,int y,int width,int height,const struct container_glyphs* glyphs) {
 if(width<640||height<240||b->category>=RECIPE_CATALOG_CATEGORIES)return;
 bool full=height>=480;int bx=x+(width-640)/2,by=y+(height-(full?480:240))/2;
 unsigned families=recipe_catalog_family_count(b->category),family=clamp_family(b);
 unsigned flat=catalog_categories[b->category].first+family;
 unsigned variants=catalog_families[flat].count,variant=clamp_variant(b,family);
 struct recipe_browser_geometry g;recipe_browser_geometry_grid(b->grid,height,family,families,variant,variants,&g);
 int py=by+g.panel_y;
 rect(x,y,width,height,0,full?150:180);recipe_ui_panel(bx+32,py,576,g.panel_h);
 /* T13: the personal guide is the inventory's Crafting PAGE. */
 int header_w=0;
 if(b->grid==2) {
  if(full)header_w=container_page_header(bx+320-container_page_header_width(true)/2,by+container_page_header_y(true),true,true);
  else header_w=container_page_header(bx+44,by+container_page_header_y(false),true,false);
 }
 struct recipe_browser_entry e={0};bool valid=recipe_browser_selected(b,b->details?b->detail_shape:0,&e);
 struct recipe_browser_stock stock[9];size_t n=valid?recipe_browser_stock(&e,inv,base,stock):0;
 enum recipe_craft_reason available=b->availability_busy?RECIPE_CRAFT_BUSY:recipe_browser_selected_index(b)==b->availability_index?b->availability_reason:inventory_crafting_one_batch_preflight(inv,b->grid==2?WINDOW_TYPE_INVENTORY:WINDOW_TYPE_WORKBENCH,recipe_browser_selected_index(b));
 if(b->details&&valid) {
  /* Split Crafting page: the header owns row 20, so the name follows it. */
  int name_x=b->grid==2&&!full?bx+44+header_w+12:bx+44;
  char name[80];recipe_browser_name(e.result,true,name,sizeof name);text_fit(name_x,py+12,name,full?552:bx+480-name_x);
  pattern(&e,b->grid,bx+44,py+(full?98:34));
  int item_h=full?24:20,head=full?18:0,body_h=full?240:112;
  int my=py+32+(body_h-(head+(int)n*item_h))/2;
  if(full){text_fit(bx+272,my,"Ingredients",180);text_right(bx+538,my,"Have",false);text_right(bx+596,my,"Need",false);my+=18;}
  else {text_right(bx+538,py+12,"Have",false);text_right(bx+596,py+12,"Need",false);}
  for(size_t k=0;k<n;k++) {
   int yy=my+(int)k*item_h,ty=yy+(item_h-16)/2;
   illustration(stock[k].item,bx+272,yy,item_h);
   recipe_browser_name(stock[k].item,stock[k].exact,name,sizeof name);text_fit(bx+302,ty,name,178);
   bool missing=stock[k].have<stock[k].need;
   char q[24];snprintf(q,sizeof q,"%u%s",stock[k].have,missing?"!":"");text_right(bx+538,ty,q,missing);
   snprintf(q,sizeof q,"%u",stock[k].need);text_right(bx+596,ty,q,false);
  }
  struct recipe_catalog_entry selected;bool merged=selected_entry(b,&selected)&&selected.alternate!=RECIPE_CATALOG_NO_ALT;
  const char* status=b->pending?(b->close_after_craft?"Closing after craft...":"Crafting..."):
   !recipe_browser_fits(&e,b->grid)?"Needs crafting table":b->has_reason?reason_text(b->reason):
   available!=RECIPE_CRAFT_OK?reason_text(available):merged?"Either order":e.result.id==ITEM_CAKE?"Returns 3 empty buckets":NULL;
  if(b->close_status[0])status=b->close_status;
  if(status)text_fit(bx+44,py+(full?284:148),status,552);

 } else {
  int cy=by+g.category_y;
  /* Maintainer 2026-10-31 (Q2): plain arrows on the old -/+ pointer
   * targets; the Category L+R prompt is in the bottom row. */
  {struct gutil_button_bounds a={bx+44,cy,32,32};container_menu_arrow(&a,"<");}
  for(unsigned k=0;k<RECIPE_CATALOG_CATEGORIES;k++) {
   int tx=bx+80+(int)k*36,ty=cy+(k==b->category?0:4),th=k==b->category?32:28;
   rect(tx,ty,32,th,k==b->category?198:139,255);
   rect(tx,ty,32,2,255,255);rect(tx,ty,2,th,255,255);
   rect(tx+30,ty+2,2,th-2,112,255);
   if(k!=b->category)rect(tx+2,ty+th-2,30,2,112,255);
   illustration((struct item_data){.id=category_icons[k],.count=1},tx+3,cy+3,26);

  }
  {struct gutil_button_bounds a={bx+372,cy,32,32};container_menu_arrow(&a,">");}
  char category[64];snprintf(category,sizeof category,b->grid==2?"%s 2x2":"%s",recipe_catalog_category_name(b->category));
  text_fit(bx+408,cy+8,category,188);
  int fy=by+g.family_y;
  recipe_ui_chevron(bx+49,fy+11,-1,0,family>0);recipe_ui_chevron(bx+573,fy+11,1,0,family+1<families);
  for(unsigned k=0;k<g.visible;k++) {
   unsigned f=g.first+k;struct recipe_catalog_entry ce;struct recipe_browser_entry row={0};
   bool ok=recipe_catalog_lookup(b->category,f,f==family?variant:0,&ce)&&recipe_browser_entry_at(ce.recipe,&row);
   int tx=bx+g.tile_x[k];slot(row.result,tx,fy,false);
   if(f==family){struct gutil_button_bounds q={tx,fy,36,36};gutil_menu_focus_border(&q);
    if(variants>1){char counter[24];snprintf(counter,sizeof counter,"%u/%u",variant+1,variants);
     text_fit(tx+46,fy+8,counter,g.cell_width[k]-56);
     recipe_ui_chevron(tx+11,by+g.variant_up_y,0,-1,variant>0);recipe_ui_chevron(tx+11,by+g.variant_down_y,0,1,variant+1<variants);
    }
   }
   if(ok&&inventory_crafting_recipe_eligibility(inv,b->grid==2?WINDOW_TYPE_INVENTORY:WINDOW_TYPE_WORKBENCH,ce.recipe)!=RECIPE_CRAFT_OK){
    rect(tx+28,fy+28,10,12,124,255);gutil_text_rgb(tx+29,fy+27,"!",12,false,255,255,255);
   }
  }
  if(valid) {
   char name[80],label[96];recipe_browser_name(e.result,true,name,sizeof name);
   if(e.result.count>1)snprintf(label,sizeof label,"%s x%u",name,e.result.count);else snprintf(label,sizeof label,"%s",name);
   text_fit(bx+44,by+g.name_y,b->close_status[0]?b->close_status:label,b->close_status[0]?552:300);
   const char* notice=b->pending?(b->close_after_craft?"Closing after craft...":"Crafting..."):!recipe_browser_fits(&e,b->grid)?"Needs crafting table":b->has_reason?reason_text(b->reason):available!=RECIPE_CRAFT_OK?reason_text(available):NULL;
   if(notice&&!b->close_status[0])text_fit(bx+356,by+g.name_y,notice,240);
   if(full){
    pattern(&e,b->grid,bx+44,py+140);costs(stock,n,bx+44,py+248,true);
    text_fit(bx+272,py+138,"Inventory",324);
    for(unsigned k=0;k<36;k++){struct item_data item={0};if(inv)inventory_get_slot((struct inventory*)inv,base+k,&item);
     int sx=bx+272+(int)(k%9)*36,sy=py+158+(int)(k/9)*36+(k>=27?6:0);
     slot(item,sx,sy,false);
     if(required_item(item,stock,n))rect(sx+3,sy+3,30,30,255,18);
    }
   }else costs(stock,n,bx+44,py+136,false);
  }

 }
 struct recipe_footer_item actions[4];char craft[32];struct gutil_hint_row footer_row;
 size_t count=recipe_footer(b,glyphs,valid?e.result.count:0,x,y,width,height,&footer_row,actions,craft);
 gutil_hint_row_draw(&footer_row);
 /* Craft unavailable: its cell is dimmed (the reason is the status line). */
 for(size_t k=0;k<count;k++)if(actions[k].action==RECIPE_FOOTER_CRAFT&&(b->pending||b->has_reason||available!=RECIPE_CRAFT_OK)){
  const struct gutil_button_bounds* r=&footer_row.cells[actions[k].cell].rect;rect(r->x,r->y,r->width,r->height,0,120);}
 if(b->footer_origin!=GUTIL_MENU_ORIGIN_DEFAULT&&b->footer_selected>=0
    &&(size_t)b->footer_selected<count){
  struct gutil_button_bounds q=footer_row.cells[actions[b->footer_selected].cell].rect;gutil_menu_focus_border(&q);}
 if(full)hud_menu_draw_owned(&gstate.players[0],width,height); /* B3 (10-31) */
 if(b->blocked)text_fit(bx+44,by+g.name_y,"Clear grid and carried stack for recipes",552);
 if(b->suspended)text_fit(bx+44,by+g.name_y,"Reconnect controller",552);
 if(b->focus.pointer_owner&&b->focus.pointer_valid){gfx_bind_texture(&texture_pointer);
  gutil_texquad_rt_any(x+b->pointer_x,y+b->pointer_y,0,0,0,256,256,48,48);
 }
}

/* ======================================================================
 * UI card 13: the crafting STATION -- personal inventory and crafting table
 * as one screen of two boxes (recipe_browser.h, "the crafting STATION").
 * Pictures: bC-astra-inv2x2-hb2.png, r13-table-*-hb2.png,
 * r12-split-*-hb2.png (tmp/jobs/ui-overhaul-1117). Presentation and
 * navigation only.
 * ==================================================================== */

/* ---------------------------------------------------------- layout -- */
void recipe_station_layout(unsigned grid,int width,int height,struct recipe_station_layout* L) {
 recipe_station_layout_pane(grid,width,height,RECIPE_STATION_PANE_LOWER,L);
}
MENU_ONE_COPY void recipe_station_layout_pane(unsigned grid,int width,int height,unsigned pane,struct recipe_station_layout* L) {
 *L=(struct recipe_station_layout){0};
 bool full=height>=480,personal=grid==2;
 int ox=(width-640)/2,oy=(height-(full?480:240))/2;
 if(!full&&pane==RECIPE_STATION_PANE_UPPER)oy+=RECIPE_STATION_R20_UPPER_DY; /* r20: b = 24 (upper) / 12 (lower) */
 L->full=full;
 L->tab_w=32;L->name_size=16;L->hotbar_x=L->hotbar_y=-1;
 if(full) {
  /* Maintainer call 9 (2026-11-23, DESIGN-GAPS-2): the boxes are as tall
   * as the lock pictures' -- rows 58..353, 296 rows (they were 286, ending
   * above the HUD's armour / air row 345..362). The maintainer accepts
   * that a worn armour bar may be covered by the boxes' last 9 rows; the
   * hearts row (363) and the hotbar stay clear. */
  L->left=(struct menu_rect){ox+35,oy+58,244,296};
  L->right=(struct menu_rect){ox+289,oy+58,316,296};
  /* Maintainer call 3 (2026-11-23): the tabs are the pictures' RAIL wheel
   * (r13-table-wii-hb2 / bC-astra-inv2x2-hb2; render_r11_fable.py
   * tab_wheel + astra_rail, render_r7a.py picture_tabs) -- the same wheel
   * the split pane draws, on the pictures' full-screen numbers: a light
   * rail 236 x 32 from 24 rows above the box (39,34), five raised tabs 35
   * 35 36 35 35 wide, 2 apart, 26 px from the rail's left end (x 65), a
   * closed tab on rows 32..57, the open one 8 rows taller and running 6
   * rows on (24..63), and a bold chevron cut into each rail end (centres
   * 16 px inside the left end and 17 px inside the right, 9 rows above the
   * box). It was the kit's joined strip with two light "<" ">" buttons. */
  L->rail=(struct menu_rect){ox+39,oy+34,236,32};
  L->tabs=(struct menu_rect){ox+39,oy+32,236,26};
  L->tab_w=35;
  L->prev_arrow=(struct menu_rect){ox+45,oy+38,20,22};
  L->next_arrow=(struct menu_rect){ox+249,oy+38,20,22};
  L->title_left=(struct menu_rect){ox+47,oy+70,220,28};
  L->title_right=(struct menu_rect){ox+301,oy+70,292,28};
  L->title_size=16;
  L->cols=5;L->rows=6;L->cell=36;L->grid_x=ox+67;L->grid_y=oy+104;
  L->name_x=ox+47;L->name_y=oy+327;L->name_w=220;L->name_centre=true; /* the pictures' row (was 324 in the 286-row box) */
  L->dots_right=ox+260;L->dots_y=oy+70+11; /* the pictures: nine dots, x 182..259 */
  L->bag_x=ox+303;L->bag_y=oy+244;L->bag_cell=32;
  L->bag_title_x=-1;L->bag_title_y=-1;L->needs_x=L->needs_y=-1;
  if(personal) {
   L->armour_x=ox+303;L->armour_y=oy+110;L->armour_cell=30;
   L->portrait_x=ox+336;L->portrait_y=oy+110;L->portrait_w=70;L->portrait_h=120;
   L->label_x=ox+423;L->label_y=oy+113;
   L->input_x=ox+422;L->input_y=oy+144;L->input_cell=36;
   L->arrow_x=ox+503;L->arrow_y=oy+165;
   L->output_x=ox+557;L->output_y=oy+162;L->output_cell=36;
  } else {
   L->armour_x=L->armour_y=-1;L->portrait_x=L->portrait_y=-1;L->label_x=L->label_y=-1;
   L->input_x=ox+343;L->input_y=oy+120;L->input_cell=36;
   L->arrow_x=ox+461;L->arrow_y=oy+159;
   L->output_x=ox+515;L->output_y=oy+156;L->output_cell=36;
  }
  return;
 }
 /* Split pane = r20-fable-inventory-split / -crafting-split (maintainer
  * ruling 2026-11-22; recipe_browser.h). Numbers from render_r20_fable.py
  * craft_split, written here in LOWER-pane rows (b = 12; the upper pane
  * adds RECIPE_STATION_R20_UPPER_DY): the tab wheel as r12 drew it (rail
  * 240 x 32 behind five 36 px tabs, chevrons cut into its ends, the open
  * tab raised 8 rows), standing 24 rows above the recipe box. */
 L->rail=(struct menu_rect){ox+36,oy+26,240,32};
 L->tabs=(struct menu_rect){ox+36,oy+24,240,26};
 L->tab_w=36;
 L->prev_arrow=(struct menu_rect){ox+42,oy+30,20,22};
 L->next_arrow=(struct menu_rect){ox+250,oy+30,20,22};
 L->left=(struct menu_rect){ox+32,oy+50,249,130};
 L->right=(struct menu_rect){ox+289,oy+22,319,158};
 L->title_size=14;
 L->cols=6;L->rows=3;L->cell=25;L->grid_x=ox+40;L->grid_y=oy+58;
 L->name_well=(struct menu_rect){ox+40,oy+139,233,30};
 L->name_x=ox+48;L->name_y=oy+147;L->name_w=217;L->name_centre=false;L->name_size=16;
 L->dots_right=ox+271;L->dots_y=oy+118;
 L->needs_x=ox+198;L->needs_y=oy+58;L->needs_cell=25;
 L->input_x=L->input_y=-1;L->output_x=L->output_y=-1;L->label_x=L->label_y=-1;
 L->portrait_x=L->portrait_y=-1;
 L->arrow_x=L->arrow_y=-1;
 L->output_cell=25;
 /* the armour column: slots in the personal inventory, the same four
  * cells shown (display only) at the crafting table */
 L->armour_x=ox+296;L->armour_y=oy+42;L->armour_cell=30;L->armour_gap=4;
 L->bag_x=ox+331;L->bag_y=oy+42;L->bag_cell=30;
 L->hotbar_x=ox+331;L->hotbar_y=oy+136;L->hotbar_cell=30;
 L->bag_title_x=ox+333;L->bag_title_y=oy+27;
 /* the hint row: glyphs on rows b+178 .. b+201 (strip b+176 .. b+203) */
 int margin=gutil_hint_row_margin(width);
 L->row=(struct menu_rect){margin,oy+188,width-2*margin,GUTIL_HINT_STRIP_H};
}

unsigned recipe_station_tab_page(unsigned page,unsigned k) {
 return (page+RECIPE_STATION_PAGES+k-RECIPE_STATION_TABS/2)%RECIPE_STATION_PAGES;
}
MENU_ONE_COPY bool recipe_station_tab_strip(const struct recipe_station_layout* L,unsigned page,struct menu_tab_strip* out) {
 (void)page;
 int widths[RECIPE_STATION_TABS];
 for(int k=0;k<RECIPE_STATION_TABS;k++)widths[k]=L->tab_w+(L->full&&k==RECIPE_STATION_TABS/2); /* full: the open tab is 36 */
 bool ok=menu_tab_strip_layout(L->tabs,widths,RECIPE_STATION_TABS,RECIPE_STATION_TABS/2,2,MENU_TAB_ARROWS,out);
 /* the wheel (r12 split, and full screen since maintainer call 3): the open
  * tab stands 8 rows taller and runs 6 rows on past the closed tabs' foot
  * (in the split pane into the box top, full screen to the rail's last
  * rows). Every rectangle is the tab's DRAWN face (drawn = hit). */
 if(ok&&out->active>=0&&out->active<out->count){out->tabs[out->active].y-=8;out->tabs[out->active].h+=14;}
 if(ok&&out->arrows&&L->prev_arrow.w>0){out->prev=L->prev_arrow;out->next=L->next_arrow;}
 return ok;
}
/* One page dot per page, right-aligned at dots_right, on a 9 px pitch (r12
 * split and the full-screen lock pictures alike). */
MENU_ONE_COPY static struct menu_rect station_dot(const struct recipe_station_layout* L,unsigned k) {
 int total=RECIPE_STATION_PAGES*MENU_TAB_DOT+(RECIPE_STATION_PAGES-1)*3;
 return (struct menu_rect){L->dots_right-total+(int)k*(MENU_TAB_DOT+3),L->dots_y,MENU_TAB_DOT,MENU_TAB_DOT};
}

/* ------------------------------------------------------------ model -- */
static unsigned station_grid(const struct recipe_browser* b) { return b->grid==2?2:3; }
static void station_layout(const struct recipe_browser* b,struct recipe_station_layout* L) {
 recipe_station_layout_pane(station_grid(b),b->station.width,b->station.height,b->station.pane,L);
}
static enum window_type station_type(const struct recipe_browser* b) {
 return b->grid==2?WINDOW_TYPE_INVENTORY:WINDOW_TYPE_WORKBENCH;
}
MENU_ONE_COPY static void station_fill_list(struct recipe_browser* b) {
 struct recipe_station* s=&b->station;
 s->list_count=0;
 if(s->page==RECIPE_STATION_CAN_MAKE) {
  memcpy(s->list,s->can,s->can_count);s->list_count=s->can_count;return;
 }
 unsigned c=s->page-1u;if(c>=RECIPE_CATALOG_CATEGORIES)return;
 const struct recipe_catalog_category* cat=&catalog_categories[c];
 const struct recipe_catalog_family* first=&catalog_families[cat->first];
 const struct recipe_catalog_family* last=&catalog_families[cat->first+cat->count-1];
 for(unsigned e=first->first;e<(unsigned)last->first+last->count;e++)s->list[s->list_count++]=(uint8_t)e;
}
unsigned recipe_station_entry(const struct recipe_browser* b) {
 const struct recipe_station* s=&b->station;
 return s->open&&s->cell<s->list_count?s->list[s->cell]:RECIPE_STATION_NO_ENTRY;
}
uint16_t recipe_station_recipe(const struct recipe_browser* b) {
 unsigned e=recipe_station_entry(b);
 return e<RECIPE_CATALOG_ENTRIES?catalog_entries[e].recipe:RECIPE_CRAFT_INDEX_NONE;
}
/* Keep the catalog selection (category / family / variant) on the station's
 * entry, so recipe_browser_selected / _selected_index name the SAME
 * registration the station shows and requests. */
static void station_sync(struct recipe_browser* b) {
 unsigned e=recipe_station_entry(b);
 if(e>=RECIPE_CATALOG_ENTRIES)return;
 for(unsigned c=0;c<RECIPE_CATALOG_CATEGORIES;c++)for(unsigned f=0;f<catalog_categories[c].count;f++) {
  const struct recipe_catalog_family* fam=&catalog_families[catalog_categories[c].first+f];
  if(e>=fam->first&&e<(unsigned)fam->first+fam->count) {
   b->category=(uint8_t)c;b->family[c]=(uint8_t)f;
   b->variant[catalog_categories[c].first+f]=(uint8_t)(e-fam->first);return;
  }
 }
}
static void station_scroll(struct recipe_browser* b,unsigned cols,unsigned rows) {
 struct recipe_station* s=&b->station;
 unsigned row=s->cell/cols;
 if(row<s->scroll)s->scroll=(uint8_t)row;
 if(row>=s->scroll+rows)s->scroll=(uint8_t)(row-rows+1);
 unsigned total=(s->list_count+cols-1)/cols;
 if(total<=rows)s->scroll=0;
 else if(s->scroll+rows>total)s->scroll=(uint8_t)(total-rows);
}
static void station_select(struct recipe_browser* b,unsigned cell) {
 struct recipe_station* s=&b->station;
 if(!s->list_count){s->cell=0;s->scroll=0;return;}
 if(cell>=s->list_count)cell=s->list_count-1u;
 if(cell!=s->cell)b->has_reason=false;
 s->cell=(uint8_t)cell;
 struct recipe_station_layout L;station_layout(b,&L);
 station_scroll(b,(unsigned)L.cols,(unsigned)L.rows);
 station_sync(b);
}
void recipe_station_select(struct recipe_browser* b,unsigned cell) { station_select(b,cell); }
void recipe_station_set_page(struct recipe_browser* b,unsigned page) {
 struct recipe_station* s=&b->station;
 s->page=(uint8_t)(page%RECIPE_STATION_PAGES);
 station_fill_list(b);s->cell=0;s->scroll=0;b->has_reason=false;
 /* A page change re-arms the pointer rule: nothing on the new page has
  * been rested on yet (review finding 1). */
 s->settle=(struct gutil_settle){0};
 station_select(b,0);
}

uint32_t recipe_station_signature(struct window_container* wc) {
 if(!wc)return 0;
 struct inventory* inv=windowc_get_latest(wc);
 uint32_t h=2166136261u;
#define MIX(v) do{h^=(uint32_t)(v);h*=16777619u;}while(0)
 MIX(wc->type);MIX(wc->slot_count);MIX(wc->generation);
 MIX(windowc_actions_pending(wc));MIX(wc->quick_pending);MIX(wc->correction_pending);MIX(wc->transaction_reply_pending);
 if(inv) {
  /* r2 (R-UI13a M1): every input inventory_crafting_one_batch_preflight
   * reads -- also the import record (nbt_record: 255 = pinned, never
   * eligible; any other value changes what a result stack merges onto),
   * the server-side invalidation and Container.setCanCraft(false). */
  MIX(inv->capacity);MIX(inv->invalidated);MIX(inv->transaction_pending);
  MIX(inv->client_map_counter?*inv->client_map_counter:0u); /* a map's id in the dry run */
  for(size_t k=0;k<inv->capacity;k++){MIX(inv->items[k].id);MIX(inv->items[k].durability);MIX(inv->items[k].count);MIX(inv->items[k].nbt_record);}
  MIX(inv->picked_item.id);MIX(inv->picked_item.durability);MIX(inv->picked_item.count);MIX(inv->picked_item.nbt_record);
 }
#undef MIX
 return h;
}
/* r3 (R-UI13b C1): this pane's share of the per-frame preflight budget. A
 * split pane (height < 480) gets RECIPE_STATION_SLICE / CLIENT_LOCAL_PLAYERS,
 * so the owners stepped in one frame together run at most
 * RECIPE_STATION_SLICE preflights. */
static unsigned station_slice(const struct recipe_station* s) {
 unsigned k=s->height>=480?RECIPE_STATION_SLICE:RECIPE_STATION_SLICE/CLIENT_LOCAL_PLAYERS;
 return k?k:1u;
}
bool recipe_station_refresh(struct recipe_browser* b,struct window_container* wc) {
 struct recipe_station* s=&b->station;
 if(!s->open||!wc)return false;
 s->step_preflights=0;
 uint32_t sig=recipe_station_signature(wc);
 /* The shown list already describes this content: nothing to do (an idle
  * frame, or a change that went back to the shown content -- e.g. a
  * click's prediction then its acknowledgement -- drops the back sweep). */
 if(s->cache_valid&&sig==s->cache_signature){s->back_active=false;return false;}
 if(!s->back_active||s->back_signature!=sig) {
  /* a new dirty event restarts the back build; the shown list stays */
  s->back_active=true;s->back_signature=sig;s->back_next=0;s->back_can_count=0;s->back_starts++;
 }
 /* One slice. Every slice reads the content back_signature names (any
  * change since would have restarted the sweep above), so the swapped list
  * holds the verdicts of ONE inventory state. */
 struct inventory* inv=windowc_get_latest(wc);
 enum window_type type=station_type(b);
 for(unsigned n=station_slice(s);n&&s->back_next<RECIPE_CATALOG_ENTRIES;n--) {
  unsigned e=s->back_next++;
  enum recipe_craft_reason r=inventory_crafting_one_batch_preflight(inv,type,catalog_entries[e].recipe);
  s->back_reason[e]=(uint8_t)r;
  if(r==RECIPE_CRAFT_OK)s->back_can[s->back_can_count++]=(uint8_t)e;
  s->step_preflights++;
 }
 if(s->back_next<RECIPE_CATALOG_ENTRIES)return false;
 /* The sweep is complete: swap it in whole. */
 unsigned keep=recipe_station_entry(b);
 memcpy(s->cache_reason,s->back_reason,sizeof s->cache_reason);
 memcpy(s->can,s->back_can,s->back_can_count);s->can_count=s->back_can_count;
 s->cache_signature=sig;s->cache_valid=true;s->back_active=false;s->cache_builds++;
 if(s->page==RECIPE_STATION_CAN_MAKE) {
  /* Stable focus: the same entry if it is still listed, else the same
   * position (clamped). */
  unsigned at=s->cell;
  station_fill_list(b);
  for(unsigned k=0;k<s->list_count;k++)if(s->list[k]==keep){at=k;break;}
  station_select(b,at);
  /* a refusal shown for the recipe that left the highlight is not the new
   * recipe's (the stale-row A of r3 sets one) */
  if(recipe_station_entry(b)!=keep)b->has_reason=false;
 }
 if(s->open_auto) {
  /* SPLITINV-MATCH: the first finished sweep since a split personal open,
   * nothing pressed yet: the highlight takes the first recipe of "Can
   * make" (r20-fable-inventory-split). Nothing to make, another page, or
   * a held stack: it stays on the held hotbar slot. */
  s->open_auto=false;
  if(s->can_count&&s->page==RECIPE_STATION_CAN_MAKE&&s->slots_focus&&!b->details
   &&!inventory_get_picked_item(inv,NULL)) {
   s->slots_focus=false;s->live_from_recipes=false;s->scroll=0;station_select(b,0);
  }
 }
 return true;
}

/* ------------------------------------------------------------- slots -- */
static void station_view_update(struct recipe_browser* b,struct window_container* wc);
static void station_add(struct recipe_station* s,int x,int y,size_t slot,int extent) {
 assert(s->slot_count<RECIPE_STATION_SLOTS);
 s->slots[s->slot_count++]=(struct container_slot){x,y,slot,(uint8_t)extent};
}
bool recipe_station_open(struct recipe_browser* b,uint8_t window,struct window_container* wc,
 unsigned hotbar,int width,int height) {
 return recipe_station_open_pane(b,window,wc,hotbar,width,height,RECIPE_STATION_PANE_LOWER);
}
bool recipe_station_open_pane(struct recipe_browser* b,uint8_t window,struct window_container* wc,
 unsigned hotbar,int width,int height,unsigned pane) {
 if(!b||!wc||width<640||height<240)return false;
 bool personal=wc->type==WINDOW_TYPE_INVENTORY&&wc->slot_count==INVENTORY_SIZE;
 bool table=wc->type==WINDOW_TYPE_WORKBENCH&&wc->slot_count==CRAFTING_SIZE;
 if(!personal&&!table)return false;
 recipe_browser_open(b,personal?2:3);
 struct recipe_station* s=&b->station;
 *s=(struct recipe_station){.open=true,.window=window,.width=(int16_t)width,.height=(int16_t)height,
  .main_base=(uint16_t)(personal?INVENTORY_SLOT_MAIN:CRAFTING_SLOT_MAIN),.online=gstate.remote_session,
  .settle_key=0xFFFFFFFFu,.pane=(uint8_t)(pane==RECIPE_STATION_PANE_UPPER?pane:RECIPE_STATION_PANE_LOWER)};
 struct recipe_station_layout L;station_layout(b,&L);
 if(personal&&L.armour_x>=0)for(int k=0;k<4;k++)
  station_add(s,L.armour_x,L.armour_y+k*L.armour_cell+(k==3?L.armour_gap:0),INVENTORY_SLOT_ARMOR+(size_t)k,L.armour_cell);
 if(L.input_x>=0) {
  int n=personal?2:3;
  for(int k=0;k<n*n;k++)station_add(s,L.input_x+(k%n)*L.input_cell,L.input_y+(k/n)*L.input_cell,
   (size_t)(personal?INVENTORY_SLOT_CRAFTING:CRAFTING_SLOT_INPUT)+(size_t)k,L.input_cell);
  station_add(s,L.output_x,L.output_y,personal?INVENTORY_SLOT_OUTPUT:CRAFTING_SLOT_OUTPUT,L.output_cell);
 }
 for(int k=0;k<27;k++)station_add(s,L.bag_x+(k%9)*L.bag_cell,L.bag_y+(k/9)*L.bag_cell,s->main_base+(size_t)k,L.bag_cell);
 s->menu=(struct container_menu){.slot_extent=32,.sort_disabled=!personal};
 if(personal)container_menu_sort_station_layout(&s->menu,width,height,s->pane,wc);
 s->menu.live_first=s->slot_count;s->menu.live_count=9;
 if(L.hotbar_x>=0) {
  /* r12 split: the hotbar is the window box's 4th row -- the same 9 wire
   * slots, still the menu's live row (one-hotbar D-pad + pointer rule). */
  for(int k=0;k<9;k++)s->slots[s->slot_count+(size_t)k]=(struct container_slot){L.hotbar_x+k*L.hotbar_cell,
   L.hotbar_y,s->main_base+27u+(size_t)k,(uint8_t)L.hotbar_cell};
 } else container_live_hotbar_slots(s->slots+s->slot_count,width,height,s->main_base+27u);
 s->slot_count+=9;
 s->menu.selected=s->menu.live_first+(hotbar<9?hotbar:0);
 s->menu.focus=(struct gutil_menu_focus){.initialized=true};
 s->focus=(struct gutil_menu_focus){.initialized=true};
 /* Where the highlight opens (the locked pictures):
  *  - crafting table, full and split: the first recipe (r13-table-*,
  *    r20-fable-crafting-split);
  *  - personal, FULL screen: the held hotbar slot, where the gameplay frame
  *    was (bC-astra-inv2x2-hb2: "Move / Pick / Split / Tab / Close");
  *  - personal, SPLIT (SPLITINV-MATCH 2026-11-23): the first recipe of
  *    "Can make" (r20-fable-inventory-split: "Move / Craft / Tab / Close").
  *    The list is swept in slices (C1), so the box is still empty here and
  *    has no cell to carry a highlight: it starts on the held hotbar slot
  *    and takes the first recipe when the first sweep lands with something
  *    to make, unless the player pressed anything first (open_auto,
  *    recipe_station_refresh). With nothing to make it stays on the held
  *    slot -- ONE highlight, never on an empty box. */
 s->slots_focus=personal;
 s->open_auto=personal&&!L.full;
 recipe_station_refresh(b,wc); /* r3: the cold list's first slice (sliced like any rebuild) */
 recipe_station_set_page(b,RECIPE_STATION_CAN_MAKE);
 station_view_update(b,wc);
 return true;
}
bool recipe_station_recipes_focused(const struct recipe_browser* b) {
 return b&&b->station.open&&!b->station.slots_focus;
}

/* ------------------------------------------------------------ the row -- */
enum station_act { SA_MOVE, SA_CRAFT, SA_DETAILS, SA_TAB, SA_CLOSE, SA_BACK,
 SA_PICK, SA_SPLIT, SA_DROP, SA_QUICK, SA_MANUAL };
MENU_ONE_COPY static int station_row(const struct recipe_browser* b,bool held,const struct input_player_frame* frame,
 int width,int height,struct gutil_hint_row* row,uint8_t acts[8]) {
 const struct recipe_station* s=&b->station;
 struct gutil_hint_item items[8];int n=0;
 bool one=frame->glyphs[IB_GUI_UP]==frame->glyphs[IB_GUI_DOWN]
  &&frame->glyphs[IB_GUI_UP]==frame->glyphs[IB_GUI_LEFT]&&frame->glyphs[IB_GUI_UP]==frame->glyphs[IB_GUI_RIGHT];
 items[n]=(struct gutil_hint_item){.roles={IB_GUI_LEFT,IB_GUI_UP},.role_count=one?1:2,.label="Move",.priority=0};acts[n++]=SA_MOVE;
#define ITEM(role,text,prio,keep_,act) do{items[n]=(struct gutil_hint_item){.roles={role},.label=text,.priority=prio,.keep=keep_};acts[n++]=act;}while(0)
#define TAB() do{items[n]=(struct gutil_hint_item){.roles={IB_GUI_PREVIOUS,IB_GUI_PAGE},.role_count=2,.label="Tab",.priority=5};acts[n++]=SA_TAB;}while(0)
 /* GC-X-MANUAL-CRAFTING (maintainer 2026-11-26 "B"): a split pane draws no
  * grid, so Quick Move opening the Manual Grid popup is the only route to
  * the real slots there -- advertised exactly when the step would open it
  * (recipe box without a craft in flight, or Details). Full screen jumps to
  * its visible grid instead (screen level) and its full row has no room. */
 bool manual=height<480&&(b->details||!b->pending);
 int cap=0; /* 0: the locked policy's own cap (5 full / 4 split) */
 if(b->details) {
  ITEM(IB_GUI_CLICK,"Craft",6,false,SA_CRAFT);
  if(manual)ITEM(IB_GUI_QUICK_MOVE,"Manual grid",5,false,SA_MANUAL);
  ITEM(IB_INVENTORY,"Back",0,true,SA_BACK);
 } else if(s->slots_focus) {
  ITEM(IB_GUI_CLICK,held?"Place":"Pick",6,false,SA_PICK);
  ITEM(IB_GUI_SPLIT,held?"One":"Split",1,false,SA_SPLIT);
  /* r20 split (max 4): Move, Pick, Quick move, Close on the player's
   * slots -- a word for the pointer like Pick (the button acts on the
   * slot); full screen keeps its row */
  if(!held&&height<480){items[n]=(struct gutil_hint_item){.roles={IB_GUI_QUICK_MOVE},.label="Quick move",.priority=5};acts[n++]=SA_QUICK;}
  if(held)ITEM(IB_GUI_DROP,"Drop",4,false,SA_DROP);
  else{TAB();if(height<480)items[n-1].priority=3;}
  ITEM(IB_INVENTORY,"Close",0,true,SA_CLOSE);
 } else {
  ITEM(IB_GUI_CLICK,"Craft",6,false,SA_CRAFT);
  ITEM(IB_GUI_SPLIT,"Details",1,false,SA_DETAILS);
  /* split (maintainer 2026-11-26 "keep Tab shown"): Move, Craft, Tab,
   * Manual grid, Close -- this row alone may hold 5 cells in a split pane */
  TAB();
  if(manual){ITEM(IB_GUI_QUICK_MOVE,"Manual grid",4,false,SA_MANUAL);cap=GUTIL_HINT_CAP_FULL;}
  ITEM(IB_INVENTORY,"Close",0,true,SA_CLOSE);
 }
#undef ITEM
#undef TAB
 struct gutil_button_bounds band=screen_ingame_row_band(width,height);
 struct recipe_station_layout L;recipe_station_layout_pane(b->grid==2?2:3,width,height,b->station.pane,&L);
 if(L.row.w>0)band=(struct gutil_button_bounds){L.row.x,L.row.y,L.row.w,L.row.h}; /* r12 split: under the boxes */
 if(!gutil_hint_row_layout_locked_cap(frame,band,screen_ingame_split_pane(height),GUTIL_HINT_ALIGN_CENTRE,items,n,1u<<0,cap,row)) {
  memset(row,0,sizeof(*row));return 0;
 }
 return row->count;
}

_Static_assert(SA_MOVE==RECIPE_STATION_ACT_MOVE&&SA_CRAFT==RECIPE_STATION_ACT_CRAFT
 &&SA_CLOSE==RECIPE_STATION_ACT_CLOSE&&SA_MANUAL==RECIPE_STATION_ACT_MANUAL,"row action ids drifted");
/* GC-X-MANUAL-CRAFTING (option B): full screen, Quick Move on the recipe box
 * puts the focus on the first REAL crafting-grid slot on screen (2x2 or 3x3)
 * instead of a popup -- the personal inventory's T12 shortcut, shared with
 * the table. Leaves Details first so the grid takes input. False when no
 * grid slot is laid out (a split pane). */
bool recipe_station_focus_grid(struct recipe_browser* b) {
 if(!b||!b->station.open)return false;
 struct recipe_station* s=&b->station;
 size_t first=b->grid==2?INVENTORY_SLOT_CRAFTING:CRAFTING_SLOT_INPUT;
 for(size_t k=0;k<s->slot_count;k++)
  if(s->slots[k].slot==first) {
   b->details=false;s->settle=(struct gutil_settle){0};
   s->slots_focus=true;
   s->menu.selected=k;
   s->menu.selection_origin=GUTIL_MENU_ORIGIN_DIRECTIONAL;
   s->menu.live_return=0;
   s->live_from_recipes=false;
   return true;
  }
 return false;
}
int recipe_station_row_probe(const struct recipe_browser* b,const struct input_player_frame* frame,
 bool held,struct gutil_hint_row* row,uint8_t acts[8]) {
 return station_row(b,held,frame,b->station.width,b->station.height,row,acts);
}

/* ------------------------------------------------------ pointer targets -- */
#define ST_CELL 0
#define ST_TAB 64
#define ST_PREV 70
#define ST_NEXT 71
#define ST_ROW 80
/* The recipe-box control under (px, py) -- a visible recipe cell (its
 * index on screen), a tab, an arrow, or a hint-row action -- or -1. */
static int station_target(const struct recipe_browser* b,const struct recipe_station_layout* L,
 const struct gutil_hint_row* row,const uint8_t* acts,float px,float py) {
 const struct recipe_station* s=&b->station;
 int hit=gutil_hint_row_hit(row,px,py);
 if(hit>=0&&hit<8&&acts[hit]!=SA_MOVE)return ST_ROW+hit;
 struct menu_tab_strip strip;
 if(recipe_station_tab_strip(L,s->page,&strip)) {
  int t=menu_tab_strip_hit_faces(&strip,px,py); /* round 3: only a tab's painted pixels */
  if(t==MENU_TAB_HIT_PREV)return ST_PREV;
  if(t==MENU_TAB_HIT_NEXT)return ST_NEXT;
  if(t>=0)return ST_TAB+t;
 }
 if(b->details||px<L->grid_x||py<L->grid_y)return -1;
 int col=((int)px-L->grid_x)/L->cell,r=((int)py-L->grid_y)/L->cell;
 if(col>=L->cols||r>=L->rows)return -1;
 unsigned cell=(s->scroll+(unsigned)r)*(unsigned)L->cols+(unsigned)col;
 return cell<s->list_count?ST_CELL+r*L->cols+col:-1;
}
/* r2 (R-UI13a H2): WHAT a pointer target stands for this frame. Settlement
 * is earned on a thing, not on a screen spot: a cell is the catalog entry
 * under it, a tab the page it shows, an arrow the page it steps from, a
 * hint cell its action (Craft / Details also the highlighted entry they
 * act on). When a "Can make now" rebuild, a scroll or a row change puts
 * something else under the rested spot, the key differs and the rule is
 * re-armed (gutil_settle.armed = false), so A acts on nothing until the
 * pointer has rested one full frame on the new thing. */
static uint32_t station_key(const struct recipe_browser* b,const struct recipe_station_layout* L,
 const uint8_t* acts,int target) {
 const struct recipe_station* s=&b->station;
 if(target<0)return 0xFFFFFFFFu;
 if(target>=ST_ROW) {
  uint8_t a=acts[target-ST_ROW];
  return (4u<<24)|((uint32_t)a<<16)|(a==SA_CRAFT||a==SA_DETAILS?recipe_station_entry(b):0u);
 }
 if(target==ST_PREV||target==ST_NEXT)return (3u<<24)|((uint32_t)target<<8)|s->page;
 if(target>=ST_TAB)return (2u<<24)|recipe_station_tab_page(s->page,(unsigned)(target-ST_TAB));
 unsigned cell=s->scroll*(unsigned)L->cols+(unsigned)(target-ST_CELL);
 return (1u<<24)|(cell<s->list_count?s->list[cell]:RECIPE_STATION_NO_ENTRY);
}
static int slot_extent(const struct recipe_station* s,size_t k) {
 return s->slots[k].extent?s->slots[k].extent:s->menu.slot_extent;
}

/* PARITY-HANDSON: the personal station's figure looks like Beta's
 * GuiInventory figure (portrait_look.h): at the pointer while it owns the
 * focus, else at the centre of the focused slot, else straight ahead. */
struct portrait_look recipe_station_portrait_look(const struct recipe_station* s,int x,int y,int w,int h) {
 bool has=false;float tx=0,ty=0;
 if(s->pointer_valid&&s->focus.pointer_owner){has=true;tx=s->pointer_x;ty=s->pointer_y;}
 else if(s->slots_focus&&s->menu.selected<s->slot_count){
  float half=slot_extent(s,s->menu.selected)*0.5F;
  has=true;tx=s->slots[s->menu.selected].x+half;ty=s->slots[s->menu.selected].y+half;
 }
 return portrait_look_at(portrait_frame_of(x,y,w,h),has,tx,ty);
}
static int station_slot_at(const struct recipe_station* s,float px,float py) {
 for(size_t k=0;k<s->slot_count;k++){int e=slot_extent(s,k);
  if(px>=s->slots[k].x&&px<s->slots[k].x+e&&py>=s->slots[k].y&&py<s->slots[k].y+e)return (int)k;}
 return -1;
}
/* A box slot with no box slot to its left on the same rows: Left from it
 * crosses into the recipe box. */
static bool slot_left_edge(const struct recipe_station* s,size_t k) {
 if(container_menu_live_index(&s->menu,k)>=0)return false;
 const struct container_slot* a=&s->slots[k];int ea=slot_extent(s,k);
 for(size_t j=0;j<s->slot_count;j++) {
  if(j==k||container_menu_live_index(&s->menu,j)>=0)continue;
  const struct container_slot* o=&s->slots[j];int eo=slot_extent(s,j);
  if(o->x<a->x&&o->y<a->y+ea&&a->y<o->y+eo)return false;
 }
 return true;
}
/* Right from the recipe box: the leftmost box slot nearest the row. */
MENU_ONE_COPY static size_t slot_from_recipes(const struct recipe_station* s,int cy) {
 size_t best=s->menu.live_first;int best_d=1<<30,best_x=1<<30;
 for(size_t k=0;k<s->slot_count;k++) {
  if(container_menu_live_index(&s->menu,k)>=0)continue;
  int e=slot_extent(s,k),d=s->slots[k].y+e/2-cy;if(d<0)d=-d;
  if(d<best_d||(d==best_d&&s->slots[k].x<best_x)){best=k;best_d=d;best_x=s->slots[k].x;}
 }
 return best;
}
/* r12 split: the hotbar is the window box's 4th row and the boots sit
 * beside it, so the one-hotbar rule's "nearest box cell below" would send
 * Down from the bag's last row to the boots. The picture's grid instead:
 * Down from bag row 3 = the hotbar cell of that column, Up from a hotbar
 * cell = the bag slot straight above; boots Right = hotbar cell 0, hotbar
 * cell 0 Left = boots. SIZE_MAX = not a crossing (the container's rule
 * applies). */
static size_t split_cross(struct recipe_station* s,size_t sel,int live,int step) {
 size_t wire=s->slots[sel].slot;
 if(step==1&&live<0&&wire>=s->main_base+18u&&wire<s->main_base+27u) {
  s->menu.live_return=sel+1;
  return s->menu.live_first+(wire-(s->main_base+18u));
 }
 if(step==-1&&live>=0&&!(s->live_from_recipes&&s->list_count)) { /* r2: else back to the recipes (below) */
  /* Up from the box hotbar: the bag slot straight above (the armour
   * column on the bag rows would shift the card 02 row-column rule) */
  for(size_t k=0;k<s->slot_count;k++)if(s->slots[k].slot==s->main_base+18u+(size_t)live)return k;
 }
 for(size_t k=0;k<s->slot_count;k++) {
  if(s->slots[k].slot!=INVENTORY_SLOT_ARMOR+3u||s->main_base!=INVENTORY_SLOT_MAIN)continue;
  if(step==2&&k==sel)return s->menu.live_first;
  if(step==-2&&live==0)return k;
 }
 return SIZE_MAX;
}
static void station_to_slots(struct recipe_station* s,size_t index,bool to_live) {
 s->slots_focus=true;
 s->menu.selected=index;
 s->menu.selection_origin=GUTIL_MENU_ORIGIN_DIRECTIONAL;
 s->menu.live_return=0;
 s->live_from_recipes=to_live;
 s->menu.repeat=s->repeat; /* a held direction does not step again */
}

/* -------------------------------------------------------- craft / poll -- */
static bool station_busy(const struct client_session* owner,const struct window_container* wc) {
 return (owner&&(owner->craft_pending||owner->local_reply_failed))
  ||(wc&&(windowc_actions_pending(wc)||wc->quick_pending||wc->correction_pending||wc->transaction_reply_pending));
}
static void station_poll(struct recipe_browser* b,const struct client_session* owner) {
 if(!b->pending||!owner)return;
 if(owner->craft_pending&&owner->craft_reply_serial==b->pending_serial)return;
 recipe_browser_craft_reply(b,owner->craft_pending?RECIPE_CRAFT_TIMED_OUT:owner->craft_reason);
}
/* ONE request per A, for the highlighted entry; re-checked first (the
 * cache is never trusted for the send). Online routes through the lockstep
 * per-click ACK sequencer in client_session. */
static void station_craft(struct recipe_browser* b,struct client_session* owner,unsigned player,
 struct window_container* wc,container_send_fn send,void* user) {
 struct recipe_station* s=&b->station;
 uint16_t recipe=recipe_station_recipe(b);
 /* a displayed rejection disables Craft until navigation clears it (as the
  * guide did); the Craft cell is dimmed for it (station_can_craft) */
 if(recipe==RECIPE_CRAFT_INDEX_NONE||b->pending||b->has_reason||!owner)return;
 enum recipe_craft_reason r=station_busy(owner,wc)?RECIPE_CRAFT_BUSY
  :inventory_crafting_one_batch_preflight(windowc_get_latest(wc),station_type(b),recipe);
 if(r!=RECIPE_CRAFT_OK){recipe_browser_craft_reply(b,r);return;}
 if(client_session_recipe_craft_request(owner,player,s->window,recipe,send,user)) {
  b->pending=true;b->has_reason=false;b->pending_serial=owner->craft_reply_serial;
 } else recipe_browser_craft_reply(b,RECIPE_CRAFT_BUSY);
}
MENU_ONE_COPY static enum recipe_station_result station_close(struct recipe_browser* b,struct window_container* wc,
 float dt,container_send_fn send,void* user) {
 struct recipe_station* s=&b->station;
 struct container_input close={.close=!s->menu.close_requested};
 b->details=false;
 return container_menu_step(&s->menu,s->slots,s->slot_count,0,0,wc,s->window,&close,dt,send,user)
  ?RECIPE_STATION_CLOSED:RECIPE_STATION_NONE;
}

/* ------------------------------------------------------------- step -- */
static enum recipe_station_result station_step(struct recipe_browser* b,struct client_session* owner,
 unsigned player,struct window_container* wc,const struct container_input* in,
 const struct container_glyphs* glyphs,float dt,container_send_fn send,void* user);
enum recipe_station_result recipe_station_step(struct recipe_browser* b,struct client_session* owner,
 unsigned player,struct window_container* wc,const struct container_input* in,
 const struct container_glyphs* glyphs,float dt,container_send_fn send,void* user) {
 if(!b||!b->station.open||!wc||!in||!glyphs||!send)return RECIPE_STATION_NONE;
 /* any press ends the open rule: the highlight is the player's from here */
 if(in->up||in->down||in->left||in->right||in->close||in->pick||in->split||in->drop||in->page||in->previous
  ||in->quick_move||in->page_pressed||in->page_held||in->page_released||in->page_swap||in->page_hold)
  b->station.open_auto=false;
 /* round 3 (Opus nb1): so does a MOVING IR pointer -- no jump under it. The
  * first frame only records where the pointer is (open_px / open_py). */
 if(b->station.open_auto&&in->pointer_valid) {
  struct recipe_station* os=&b->station;
  if(os->open_pointer&&(in->pointer_x!=os->open_px||in->pointer_y!=os->open_py))os->open_auto=false;
  os->open_pointer=true;os->open_px=in->pointer_x;os->open_py=in->pointer_y;
 }
 enum recipe_station_result r=station_step(b,owner,player,wc,in,glyphs,dt,send,user);
 /* M2: the painter's view follows this frame's state, rebuilt only when
  * one of its inputs changed (an idle frame compares one key). */
 if(b->station.open)station_view_update(b,wc);
 return r;
}
static enum recipe_station_result station_step(struct recipe_browser* b,struct client_session* owner,
 unsigned player,struct window_container* wc,const struct container_input* in,
 const struct container_glyphs* glyphs,float dt,container_send_fn send,void* user) {
 struct recipe_station* s=&b->station;
 int W=s->width,H=s->height;
 if(in->suspended) {
  /* Controller loss: everything stops; the container forgets its pointer. */
  b->suspended=true;s->repeat=(struct gutil_menu_repeat){0};
  s->settle=(struct gutil_settle){0};s->pointer_valid=false;s->focus.pointer_owner=false;
  struct container_input z={.suspended=true};
  container_menu_step(&s->menu,s->slots,s->slot_count,0,0,wc,s->window,&z,dt,send,user);
  return RECIPE_STATION_NONE;
 }
 if(b->suspended){b->suspended=false;return RECIPE_STATION_NONE;} /* the reconnect frame acts on nothing */
 if(s->menu.close_requested)return station_close(b,wc,dt,send,user);
 if(owner)client_session_recipe_craft_step(owner,time_get(),send,user);
 station_poll(b,owner);
 if(b->close_after_craft&&!b->pending){b->close_after_craft=false;return station_close(b,wc,dt,send,user);}
 /* r2 (H2): a rebuild that put ANOTHER recipe under the highlight this
  * frame (the old one left "Can make now") makes this frame's A act on
  * nothing -- the player has not seen the new recipe yet. */
 unsigned shown_before=recipe_station_entry(b);
 recipe_station_refresh(b,wc);
 bool swapped=recipe_station_entry(b)!=shown_before;
 s->online=gstate.remote_session;

 struct recipe_station_layout L;station_layout(b,&L);
 struct input_player_frame frame;container_compact_glyph_frame(glyphs,&frame);
 struct inventory* inv=windowc_get_latest(wc);
 bool held=inventory_get_picked_item(inv,NULL);
 struct gutil_hint_row row;uint8_t acts[8]={0};station_row(b,held,&frame,W,H,&row,acts);

 bool pointer=in->pointer_valid&&in->pointer_x>=0&&in->pointer_x<W&&in->pointer_y>=0&&in->pointer_y<H;
 bool lost=gutil_settle_lost(&s->settle,pointer);
 int dir=in->left?-2:in->right?2:in->up?-1:in->down?1:0;
 if(lost)dir=0; /* the loss frame moves nothing */
 bool tabbing=in->previous!=in->page;
 bool owns=gutil_menu_pointer_focus(&s->focus,pointer,in->pointer_x,in->pointer_y,dir!=0||tabbing);
 s->pointer_valid=pointer;s->pointer_x=in->pointer_x;s->pointer_y=in->pointer_y;s->pointer_angle=in->pointer_angle;
 if(!b->pending&&!b->details&&container_menu_sort_station_step(&s->menu,owner,
  s->slots,s->slot_count,W,H,s->pane,wc,s->window,in,dt,send,user,&s->slots_focus))
  return RECIPE_STATION_NONE;
 int slot_hit=pointer?station_slot_at(s,in->pointer_x,in->pointer_y):-1;
 int target=pointer?station_target(b,&L,&row,acts,in->pointer_x,in->pointer_y):-1;
 /* The pointer that has moved since the last D-pad press owns the focus:
  * over a slot the window box has it, over a recipe the recipe box does and
  * the highlight follows it (preview, name and craft are that recipe).
  * Locked while a craft is pending so hover cannot switch focus onto slots
  * mid-sequence. */
 if(owns&&!lost&&!b->pending) {
  if(slot_hit>=0){if(!s->slots_focus)s->live_from_recipes=false;s->slots_focus=true;}
  else if(target>=ST_CELL&&target<ST_TAB) {
   s->slots_focus=false;
   station_select(b,(s->scroll*(unsigned)L.cols)+(unsigned)(target-ST_CELL));
  }
 }

 /* The recipe box's activation: THE settled-pointer rule (menu_focus.h,
  * card 10). Cells are their own highlight once the pointer chose them; a
  * tab, arrow or hint cell the pointer came to is its own highlight. */
 int focused=s->slots_focus||b->details?GUTIL_SETTLE_NONE
  :(int)(s->cell-(unsigned)s->scroll*(unsigned)L.cols);
 if(target>=ST_TAB&&owns)focused=target;
 int before=focused;
 bool a_press=in->pick&&!dir&&!swapped;
 /* the rested thing changed under the pointer: unsettled again (H2) */
 if(s->settle.armed&&s->settle.target>=0&&station_key(b,&L,acts,s->settle.target)!=s->settle_key)
  s->settle.armed=false;
 int act=gutil_settled_activate(&s->settle,pointer,target,&focused,a_press,in->pick,GUTIL_SETTLE_NONE,0u);
 s->settle_key=station_key(b,&L,acts,s->settle.target);
 if(focused!=before&&focused>=ST_CELL&&focused<ST_TAB&&!b->pending) {
  /* the press only brought the highlight back under the pointer */
  s->slots_focus=false;station_select(b,(s->scroll*(unsigned)L.cols)+(unsigned)(focused-ST_CELL));
 }
 if(!pointer)act=GUTIL_SETTLE_NONE; /* pointer off screen: the D-pad path below */
 /* With the pointer on screen A acts only through the rule above or on
  * the slot under it (the container's own rule) -- never as a fallback. */
 bool consumed=pointer&&slot_hit<0;

 enum recipe_station_result result=RECIPE_STATION_NONE;
 bool do_close=in->close,do_craft=false,do_tab_next=false,do_details=false,do_drop=!b->pending&&in->drop;
 int tab_to=-1;
 if(act>=ST_ROW) {
  switch(acts[act-ST_ROW]) {
  case SA_CRAFT:do_craft=!s->slots_focus||b->details;break;
  case SA_DETAILS:if(!b->pending)do_details=true;break;
  case SA_TAB:do_tab_next=true;break;
  case SA_CLOSE:case SA_BACK:do_close=true;break;
  case SA_DROP:if(!b->pending)do_drop=true;break;
  case SA_MANUAL:if(!b->pending)result=RECIPE_STATION_MANUAL;break; /* drawn only when the button opens it */
  default:break; /* Pick / Split cells are words for the pointer */
  }
 } else if(act==ST_PREV)tab_to=(int)menu_tab_step(s->page,RECIPE_STATION_PAGES,true,false);
 else if(act==ST_NEXT)do_tab_next=true;
 else if(act>=ST_TAB)tab_to=(int)recipe_station_tab_page(s->page,(unsigned)(act-ST_TAB));
 else if(act>=ST_CELL&&!s->slots_focus)do_craft=true;

 /* Close / Back. A craft in flight closes after its reply. */
 if(do_close) {
  if(b->details){b->details=false;s->settle=(struct gutil_settle){0};return RECIPE_STATION_NONE;}
  if(b->pending){b->close_after_craft=true;return RECIPE_STATION_NONE;}
  return station_close(b,wc,dt,send,user);
 }
 /* -/+ (or a tab / arrow / the Tab cell): one page, any focus. */
 if((tabbing||do_tab_next||tab_to>=0)&&!b->pending) {
  unsigned next=tab_to>=0?(unsigned)tab_to:do_tab_next?menu_tab_step(s->page,RECIPE_STATION_PAGES,false,true)
   :menu_tab_step(s->page,RECIPE_STATION_PAGES,in->previous,in->page);
  if(next!=s->page){recipe_station_set_page(b,next);b->details=false;audio_menu_event(MENU_SOUND_SECTION,time_get());}
  return RECIPE_STATION_NONE;
 }
 /* PAGE_SWAP: the focus jumps between the two boxes (C / ZL / C-stick).
  * Locked while a craft is pending so manual clicks cannot interleave. */
 if(in->page_swap&&!lost&&!b->details&&!b->pending) {
  if(s->slots_focus){s->slots_focus=false;s->repeat=(struct gutil_menu_repeat){0};} /* an empty box says why */
  else station_to_slots(s,s->menu.selected<s->slot_count?s->menu.selected:s->menu.live_first,false);
  audio_menu_event(MENU_SOUND_SECTION,time_get());
  return RECIPE_STATION_NONE;
 }

 struct container_input cin=*in;
 cin.close=cin.previous=cin.page=cin.page_swap=false;
 cin.pointer_valid=pointer;
 if(lost)cin.up=cin.down=cin.left=cin.right=false;
 cin.drop=do_drop;
 if(!s->slots_focus||b->details||consumed||b->pending){cin.pick=cin.split=cin.quick_move=false;}
 if(b->pending){cin.up=cin.down=cin.left=cin.right=false;cin.pointer_valid=false;}
 if(s->slots_focus&&!b->details&&!b->pending) {
  /* D-pad on the window box: the container's one-hotbar rule, except the
   * two crossings into the recipe box. The probe replays the container's
   * own key repeat, so a crossing happens exactly when it would step. */
  struct gutil_menu_repeat probe=s->menu.repeat;
  int cdir=cin.left||cin.right?2*((int)cin.right-(int)cin.left):(int)cin.down-(int)cin.up;
  int step=gutil_menu_repeat_step(&probe,cdir,dt);
  size_t sel=s->menu.selected<s->slot_count?s->menu.selected:0;
  int live=container_menu_live_index(&s->menu,sel);
  bool cross=false;
  size_t to=L.hotbar_x>=0&&step?split_cross(s,sel,live,step):SIZE_MAX;
  if(to<s->slot_count) {
   cross=true;
   s->menu.selected=to;s->menu.selection_origin=GUTIL_MENU_ORIGIN_DIRECTIONAL;s->live_from_recipes=false;
   audio_menu_event(MENU_SOUND_FOCUS,time_get());
  } else if(step==-2&&s->list_count&&slot_left_edge(s,sel)) {
   cross=true;
   int cy=s->slots[sel].y+slot_extent(s,sel)/2;
   int r=(cy-L.grid_y)/L.cell;if(r<0)r=0;if(r>=L.rows)r=L.rows-1;
   unsigned cell=(s->scroll+(unsigned)r)*(unsigned)L.cols+(unsigned)(L.cols-1);
   s->slots_focus=false;s->repeat=probe;station_select(b,cell);
  } else if(step==-1&&live>=0&&s->live_from_recipes&&s->list_count) {
   cross=true;
   unsigned cols=(unsigned)L.cols,rows_total=(s->list_count+cols-1)/cols;
   unsigned last=rows_total?rows_total-1:0;
   unsigned col=(unsigned)live<cols?(unsigned)live:cols-1;
   s->slots_focus=false;s->repeat=probe;s->live_from_recipes=false;
   station_select(b,last*cols+col);
  }
  if(cross) {
   s->menu.repeat=probe;
   cin.up=cin.down=cin.left=cin.right=false;cin.pick=cin.split=cin.quick_move=false;
  } else if(step&&(L.hotbar_x>=0||(step!=-2&&step!=2)))s->live_from_recipes=false;
  /* r3 split: a sideways step along the box hotbar also ends "came from
   * the recipes", so Up then goes to the bag slot above (split_cross) */
 } else {
  cin.up=cin.down=cin.left=cin.right=false;
  /* D-pad in the recipe box (Details: nothing to move). */
  int step=b->details?0:gutil_menu_repeat_step(&s->repeat,dir,dt);
  if(step&&!b->pending&&s->list_count) {
   unsigned cols=(unsigned)L.cols,cell=s->cell,col=cell%cols,r=cell/cols;
   unsigned rows_total=(s->list_count+cols-1)/cols;
   if(step==-2&&col)station_select(b,cell-1);
   else if(step==2) {
    if(col+1<cols&&cell+1<s->list_count)station_select(b,cell+1);
    else station_to_slots(s,slot_from_recipes(s,L.grid_y+(int)(r-s->scroll)*L.cell+L.cell/2),false);
   } else if(step==-1&&r)station_select(b,cell-cols);
   else if(step==1) {
    if(r+1<rows_total)station_select(b,cell+cols<s->list_count?cell+cols:s->list_count-1u);
    else station_to_slots(s,s->menu.live_first+(col<9?col:8),true);
   }
  } else if(step==1&&!b->pending&&!s->list_count)station_to_slots(s,s->menu.live_first,true);
  else if(step==2&&!b->pending&&!s->list_count)station_to_slots(s,slot_from_recipes(s,L.grid_y),false);
  /* Quick move = the Manual Grid: a screen-level route (no recipe is
   * acted on), so it works with the pointer on screen too, as before. */
  if(!b->pending&&!b->details&&!lost&&in->quick_move)result=RECIPE_STATION_MANUAL;
  if(!b->pending&&!b->details&&!pointer&&!lost) {
   if(in->split)do_details=true;
   if(a_press)do_craft=true; /* rule 5: pointer off screen, A = the highlight */
  }
 }
 if(b->details) {
  /* Details: the merged stew entry alternates its arrangements once a
   * second (reduced motion pins the first). A crafts as on the grid. */
  unsigned e=recipe_station_entry(b);
  bool merged=e<RECIPE_CATALOG_ENTRIES&&catalog_entries[e].alternate!=RECIPE_CATALOG_NO_ALT;
  if(merged&&!b->reduced_motion){b->detail_timer+=dt;while(b->detail_timer>=1.0F){b->detail_timer-=1.0F;b->detail_shape^=1;}}
  else{b->detail_timer=0.0F;b->detail_shape=0;}
  if(!pointer&&!lost&&a_press)do_craft=true;
  if(!b->pending&&in->quick_move&&!lost)result=RECIPE_STATION_MANUAL;
 }
 if(do_details&&recipe_station_entry(b)!=RECIPE_STATION_NO_ENTRY) {
  b->details=true;b->detail_page=0;b->detail_shape=0;b->detail_timer=0.0F;
  s->settle=(struct gutil_settle){0};
 }
 if(do_craft)station_craft(b,owner,player,wc,send,user);
 /* The window box: slots, the live hotbar, the held stack (container rule). */
 if(container_menu_step(&s->menu,s->slots,s->slot_count,0,0,wc,s->window,&cin,dt,send,user))
  return RECIPE_STATION_CLOSED;
 return result;
}

/* ----------------------------------------------------------- render -- */
static struct gutil_button_bounds bb(struct menu_rect r) {
 return (struct gutil_button_bounds){r.x,r.y,r.w,r.h};
}
MENU_ONE_COPY static void cell_bg(int x,int y,int e) {
 gfx_bind_texture(&texture_gui_crafting);gutil_texquad(x,y,29,16,18,18,e,e);
}
MENU_ONE_COPY static void cell_item(struct item_data* item,int x,int y,int e,int layer) {
 if(e>=36)gutil_draw_item(item,x+(e-32)/2,y+(e-32)/2,layer);
 else gutil_draw_item_sized(item,x+2,y+2,e-4,layer);
}
MENU_ONE_COPY static void fit_text(char* text,size_t cap,int size,int width) {
 if(gutil_font_width(text,size)<=width)return;
 size_t n=strlen(text);int dots=gutil_font_width("...",size);
 while(n&&gutil_font_width(text,size)>width-dots)text[--n]=0;
 if(n+3<cap)memcpy(text+n,"...",4);
}
/* The "Can make now" tab: a green tick (r12/bC pictures), two strokes. */
static void tick(int x,int y,int size) {
 /* the pictures' "Can make" tick (render_r7a.py picture_tabs: S.tick(ix + 4,
  * ty + 10 / 6, (26,132,52))): seven squares of size/4 in a size x 3/4 size
  * box that starts 2 rows under y, green 26,132,52. DESIGN-GAPS-2 (calls):
  * it was an own 3 + 5 stroke shape in 40,160,40, 2 px right of the
  * pictures' and 2 rows taller. */
 static const signed char pts[7][2]={{0,2},{1,3},{2,4},{3,3},{4,2},{5,1},{6,0}};
 int u=size/8>0?size/8:1;
 gfx_texture(false);
 for(int k=0;k<7;k++)gutil_texquad_col(x+pts[k][0]*u,y+2+pts[k][1]*u,0,0,0,0,2*u,2*u,26,132,52,255);
 gfx_texture(true);
}
/* The ONE highlight, full screen and split: the pack's own selector frame
 * (gui.png 0,22 24x24) around the cell, 48/36 of the cell's size -- 48 px
 * on a 36 px cell, 40 on 30, 33 on 25 (the pictures: R.selector, FD.cursor,
 * F12.Tabs.slot_focus = size + 8). SPLITINV-MATCH 2026-11-23: the split
 * pane drew two flat rings measured from the r12 picture; r20 draws the
 * selector art. */
MENU_ONE_COPY static void station_frame(const struct recipe_station_layout* L,int x,int y,int e) {
 (void)L;gutil_slot_frame(x,y,e);
}
/* Split only: a raised tab of the tab wheel is the TOP of the box's own
 * frame with no bottom edge (gutil_light_tab; render_r7a.py picture_tabs);
 * a closed one is the same tab in the veiled inks (light 190, fill 148,
 * shadow 63). The open tab's rectangle ends 6 rows inside the recipe box,
 * so its sides and fill run over the box's outline and light band: no seam. */
static void split_tab(const struct gutil_button_bounds* r,bool open) {
 gutil_light_tab(r,open); /* SPLITINV-MATCH: the frame's own top, as picture_tabs */
}
/* r3: r12's needs-row arrow (render_r10 ARROW_MASK at 18 x 14, ink 56):
 * a 2-row shaft 17 wide and a 5-wide head over 14 rows; (x, mid) = the
 * shaft's left end and its upper row. */
static void needs_arrow(int x,int mid) {
 static const uint8_t head[14]={1,2,3,4,5,5,0,0,5,5,4,3,2,1};
 gfx_texture(false);
 gutil_texquad_col(x,mid,0,0,0,0,17,2,56,56,56,255);
 for(int r=0;r<14;r++)if(head[r])gutil_texquad_col(x+11,mid-6+r,0,0,0,0,head[r],1,56,56,56,255);
 gfx_texture(true);
}
/* r12 split: the bold chevron cut into a rail end, centred in its ONE
 * rect (the strip's arrow, drawn = hit): 3 px strokes, 5 across x 10 down,
 * dark (69) over a light (248) copy one row lower. */
MENU_ONE_COPY static void chevron(struct menu_rect r,int dir) {
 if(r.w<=0)return;
 int cx=r.x+r.w/2,cy=r.y+r.h/2;
 gfx_texture(false);
 for(int pass=0;pass<2;pass++) {
  uint8_t ink=pass?69:248;int dy=pass?0:1;
  for(int k=0;k<=5;k++) {
   int x=cx+dir*(k-3)-(dir>0?2:1); /* r12 dark bbox x 48..55 / 254..261 */
   gutil_texquad_col(x,cy-5+k+dy-1,0,0,0,0,3,3,ink,ink,ink,255);
   gutil_texquad_col(x,cy+5-k+dy-1,0,0,0,0,3,3,ink,ink,ink,255);
  }
 }
 gfx_texture(true);
}
/* The faded preview's veil: slot grey at 140 of 255 OVER the pattern item,
 * so the recipe shows through, faded. The item painter and the slot frames
 * leave blending OFF, which made this veil opaque and hid the whole pattern
 * and the result (AUDIT-B, crafting table single, 8c14f1301): blending is
 * set here, and put back off. */
MENU_ONE_COPY static void preview_veil(int x,int y,int w,int h) {
 gfx_blending(MODE_BLEND);
 rect(x,y,w,h,139,140);
 gfx_blending(MODE_OFF);
}
/* Station icons go through the shared item painter (no model matrix). */
MENU_ONE_COPY static void icon(struct item_data item,int x,int y,int size) {
 if(item.id)gutil_draw_item_sized(&item,x,y,size,1);
}
static const char* station_status(const struct recipe_browser* b,bool* missing) {
 const struct recipe_station* s=&b->station;
 *missing=false;
 if(b->pending)return b->close_after_craft?"Closing after craft...":"Crafting...";
 unsigned e=recipe_station_entry(b);
 if(e>=RECIPE_CATALOG_ENTRIES)return s->page!=RECIPE_STATION_CAN_MAKE?NULL
  :s->cache_valid?"Nothing to make yet":"Checking recipes..."; /* r3: the cold sweep has not landed */
 if(b->has_reason){*missing=true;return reason_text(b->reason);}
 if(s->cache_valid&&s->cache_reason[e]!=RECIPE_CRAFT_OK){*missing=true;return reason_text((enum recipe_craft_reason)s->cache_reason[e]);}
 return NULL;
}
MENU_ONE_COPY static bool station_can_craft(const struct recipe_browser* b) {
 const struct recipe_station* s=&b->station;
 unsigned e=recipe_station_entry(b);
 return !b->pending&&!b->has_reason&&e<RECIPE_CATALOG_ENTRIES
  &&s->cache_valid&&s->cache_reason[e]==RECIPE_CRAFT_OK;
}

/* r2 (R-UI13a M2): everything the painter shows that costs a scan or a
 * string, keyed on its inputs. The key mixes the window's content signature
 * (every slot, the held stack, pending / correction / transaction state,
 * already computed by the refresh) with the station's own view state. */
static uint32_t station_view_key(const struct recipe_browser* b,struct window_container* wc) {
 const struct recipe_station* s=&b->station;
 uint32_t h=2166136261u;
#define MIX(v) do{h^=(uint32_t)(v);h*=16777619u;}while(0)
 MIX(s->cache_signature);MIX(s->cache_valid);MIX(s->page);MIX(s->cell);MIX(s->scroll);MIX(s->list_count);
 MIX(b->details);MIX(b->detail_shape);MIX(s->slots_focus);MIX(s->menu.selected);
 MIX(b->has_reason);MIX(b->reason);MIX(b->pending);MIX(b->close_after_craft);MIX(s->online);
 MIX(s->menu.close_requested);MIX(s->menu.return_blocked);MIX(s->menu.send_failed);MIX(s->menu.server_wait);
 MIX(s->menu.suspended);MIX(wc->sort.status);MIX(s->width);MIX(s->height);
#undef MIX
 return h;
}
static void station_view_update(struct recipe_browser* b,struct window_container* wc) {
 struct recipe_station* s=&b->station;
 struct recipe_station_view* v=&s->view;
 uint32_t key=station_view_key(b,wc);
 if(v->built&&v->key==key)return;
 s->view_builds++;
 struct recipe_station_layout L;station_layout(b,&L);
 struct inventory* inv=windowc_get_latest(wc);
 bool held=inventory_get_picked_item(inv,NULL);
 *v=(struct recipe_station_view){.key=key,.built=true};
 /* the visible recipe results */
 for(int r=0;r<L.rows;r++)for(int c=0;c<L.cols;c++) {
  int i=r*L.cols+c;if(i>=RECIPE_STATION_VIEW_CELLS)continue;
  unsigned k=(s->scroll+(unsigned)r)*(unsigned)L.cols+(unsigned)c;
  struct recipe_browser_entry ce;
  if(k<s->list_count&&recipe_browser_entry_at(catalog_entries[s->list[k]].recipe,&ce))v->cells[i]=ce.result;
 }
 /* the highlighted entry (Details alternates a merged pair) */
 unsigned entry=recipe_station_entry(b);
 v->entry_valid=entry<RECIPE_CATALOG_ENTRIES&&recipe_browser_entry_at(
  b->details&&b->detail_shape&&catalog_entries[entry].alternate!=RECIPE_CATALOG_NO_ALT
   ?catalog_entries[entry].alternate:catalog_entries[entry].recipe,&v->entry);
 int size=L.full?16:12;
 if(v->entry_valid) {
  /* the ingredient rows (Details, the split needs strip), one per row */
  struct recipe_browser_stock stock[9];size_t n=recipe_browser_stock(&v->entry,inv,s->main_base,stock);
  v->stock_count=(uint8_t)n;
  for(size_t k=0;k<n;k++) {
   char name[64];
   v->stock[k].item=stock[k].item;v->stock[k].missing=stock[k].have<stock[k].need;
   v->stock[k].need=(uint8_t)(stock[k].need<255u?stock[k].need:255u);
   recipe_browser_name(stock[k].item,stock[k].exact,name,sizeof name);fit_text(name,sizeof name,size,L.full?120:90);
   snprintf(v->stock[k].name,sizeof v->stock[k].name,"%.39s",name); /* fitted above; bound for -Wformat-truncation */
   snprintf(v->stock[k].qty,sizeof v->stock[k].qty,"%u/%u",stock[k].have,stock[k].need);
   v->stock[k].qty_x=(int16_t)(L.grid_x+(L.full?190:140)-gutil_font_width(v->stock[k].qty,size));
  }
  char name[80];recipe_browser_name(v->entry.result,true,name,sizeof name);
  fit_text(name,sizeof name,L.name_size,L.name_w);
  snprintf(v->name,sizeof v->name,"%s",name);
  v->name_x=(int16_t)(L.name_centre?L.name_x+(L.name_w-gutil_font_width(v->name,L.name_size))/2:L.name_x);
  v->preview_fits=recipe_browser_fits(&v->entry,station_grid(b));
  recipe_browser_pattern_cells(&v->entry,station_grid(b),!v->preview_fits,v->preview);
 }
 /* the faded preview shows only while the REAL grid is empty and nothing is held */
 v->grid_empty=!held;
 for(size_t k=0;k<s->slot_count&&v->grid_empty;k++) {
  size_t w=s->slots[k].slot;
  bool in_grid=b->grid==2?(w>=INVENTORY_SLOT_CRAFTING&&w<INVENTORY_SLOT_CRAFTING+4)||w==INVENTORY_SLOT_OUTPUT
   :(w>=CRAFTING_SLOT_INPUT&&w<CRAFTING_SLOT_INPUT+9)||w==CRAFTING_SLOT_OUTPUT;
  struct item_data it;if(in_grid&&inventory_get_slot(inv,w,&it))v->grid_empty=false;
 }
 /* the status line: a slot's name / the container's state, or the recipe box's */
 char label[128];label[0]=0;bool missing=false;
 if(s->menu.close_requested||s->menu.return_blocked||s->menu.send_failed)
  container_menu_label(&s->menu,wc,0,label,sizeof label);
 else if(L.full&&s->slots_focus&&s->menu.selected<s->slot_count) /* r12 split: no slot-name line */
  container_menu_label(&s->menu,wc,s->slots[s->menu.selected].slot,label,sizeof label);
 else {const char* st=station_status(b,&missing);if(st)snprintf(label,sizeof label,"%s",st);}
 v->label_missing=missing;
 if(L.full) {
  int room=L.title_right.w-24-gutil_font_width(b->grid==2?"Inventory":"Crafting",16);
  fit_text(label,sizeof label,16,room);
  /* DESIGN-GAPS-2 (hb2 two_box right_name): the name's LETTERS end 8 px
   * inside the strip (the font's width carries one trailing 2 px column) */
  v->label_x=(int16_t)(L.title_right.x+L.title_right.w-8-(label[0]?gutil_font_width(label,16)-2:0));
 } else {
  /* r20 split: the status (why Craft is off, Checking / Nothing to make,
   * Online, a container state) stands in the name well: at its right end
   * (12 px) beside the recipe's name, which gives it the room, or alone
   * from the name's place when no recipe is highlighted. */
  int room=L.name_well.w-16;
  if(v->entry_valid) {
   fit_text(label,sizeof label,12,room/2);
   int lw=gutil_font_width(label,12);
   if(label[0])fit_text(v->name,sizeof v->name,L.name_size,room-lw-10);
   v->label_x=(int16_t)(L.name_well.x+L.name_well.w-8-lw);
  } else {
   fit_text(label,sizeof label,12,room);
   v->label_x=(int16_t)L.name_x;
  }
 }
 snprintf(v->label,sizeof v->label,"%s",label);
}

void recipe_station_render(const struct recipe_browser* b,const struct client_session* owner,
 struct window_container* wc,const struct container_glyphs* glyphs) {
 const struct recipe_station* s=&b->station;
 if(!s->open||!wc||!glyphs)return;
 const struct recipe_station_view* v=&s->view; /* built by the step (M2) */
 int W=s->width,H=s->height;
 struct recipe_station_layout L;station_layout(b,&L);
 bool personal=b->grid==2;
 struct inventory* inv=windowc_get_latest(wc);
 struct item_data held_item;bool held=inventory_get_picked_item(inv,&held_item);
 bool on_pointer=s->menu.pointer_available&&s->menu.pointer_on_slot&&s->slots_focus;
 rect(0,0,W,H,0,L.full?150:160);

 /* the boxes, then the tab wheel on them: raised tabs on a light rail, the
  * open one taller; a bold chevron cut into each rail end, centred in the
  * strip's arrow rect (drawn = hit). Split (r12 / r20) and, since maintainer
  * call 3, full screen too -- one painter, the pictures' numbers each. */
 struct gutil_button_bounds card=bb(L.left);gutil_light_card(&card);
 card=bb(L.right);gutil_light_card(&card);
 card=bb(L.rail);gutil_light_card(&card);
 struct menu_tab_strip strip;
 if(recipe_station_tab_strip(&L,s->page,&strip)) {
  struct gutil_button_bounds tabs[RECIPE_STATION_TABS];
  for(int k=0;k<RECIPE_STATION_TABS;k++)tabs[k]=bb(strip.tabs[k]);
  for(int k=0;k<strip.count;k++)split_tab(&tabs[k],k==strip.active);
  chevron(strip.prev,-1);chevron(strip.next,1);
  for(int k=0;k<RECIPE_STATION_TABS;k++) {
   unsigned page=recipe_station_tab_page(s->page,(unsigned)k);
   bool open=k==strip.active,can=page==RECIPE_STATION_CAN_MAKE;
   /* picture_tabs (both views): a 24 px picture, 7 (open) / 2 rows down;
    * the tick 16 x 12, 4 px right of where the picture would start
    * (ix + 4) and 10 (open) / 6 rows down */
   int size=can?16:24;
   int ix=tabs[k].x+(tabs[k].width-24)/2+(can?4:0);
   int iy=tabs[k].y+(can?(open?10:6):(open?7:2));
   if(can)tick(ix,iy,size);
   else icon((struct item_data){.id=category_icons[page-1],.count=1},ix,iy,size);
  }
 }
 const char* page_name=s->page==RECIPE_STATION_CAN_MAKE?"Can make":recipe_catalog_category_name(s->page-1u);
 if(L.full) {
  /* DESIGN-GAPS-2 (bC-astra-inv2x2-hb2 / r13-table-wii-hb2, hb two_box:
   * F12.text_mid(sx + 8, mid)): the strip words' letters start 8 px in and
   * their capitals are centred on the strip's middle row (text top +7) */
  card=bb(L.title_left);gutil_title_strip(&card,NULL);
  gutil_text(card.x+RECIPE_STATION_FULL_TITLE_DX,card.y+RECIPE_STATION_FULL_TITLE_DY,page_name,16,true);
  card=bb(L.title_right);gutil_title_strip(&card,NULL);
  gutil_text(card.x+RECIPE_STATION_FULL_TITLE_DX,card.y+RECIPE_STATION_FULL_TITLE_DY,personal?"Inventory":"Crafting",16,true);
 }
 /* nine page dots, the open page's white and 2 rows taller; the others grey
  * (r12 split 96, the full-screen pictures 92 -- on the kit's dot painter
  * they were the strip's own 139: one dark dot, eight invisible) */
 gfx_texture(false);
 for(unsigned k=0;k<RECIPE_STATION_PAGES;k++) {
  struct menu_rect d=station_dot(&L,k);bool lit=k==s->page;
  uint8_t ink=lit?255:L.full?92:96;
  gutil_texquad_col(d.x,d.y-(lit?1:0),0,0,0,0,d.w,d.h+(lit?2:0),ink,ink,ink,255);
 }
 gfx_texture(true);

 /* the recipe cells, or Details -- read from the view, nothing decoded here */
 bool valid=v->entry_valid;
 int size=L.full?16:12;
 if(!b->details) {
  for(int r=0;r<L.rows;r++)for(int c=0;c<L.cols;c++) {
   int x=L.grid_x+c*L.cell,y=L.grid_y+r*L.cell,i=r*L.cols+c;
   cell_bg(x,y,L.cell);
   if(i<RECIPE_STATION_VIEW_CELLS&&v->cells[i].id) {
    struct item_data it=v->cells[i];
    it.count=1; /* no count on a recipe cell (r12 split: on the needs row's result; full: in the result slot) */
    cell_item(&it,x,y,L.cell,1);
   }
  }
  if(valid&&!s->slots_focus) {
   unsigned k=s->cell-(unsigned)s->scroll*(unsigned)L.cols;
   station_frame(&L,L.grid_x+(int)(k%(unsigned)L.cols)*L.cell,L.grid_y+(int)(k/(unsigned)L.cols)*L.cell,L.cell);
  }
 } else if(valid) {
  int rh=L.full?24:16;
  for(int k=0;k<v->stock_count&&k*rh<L.rows*L.cell;k++) {
   int y=L.grid_y+k*rh;
   icon(v->stock[k].item,L.grid_x-16,y,rh-2);
   gutil_text_rgb(L.grid_x+rh-12,y+(rh-size)/2,v->stock[k].name,size,false,GUTIL_INK_RGB);
   bool missing=v->stock[k].missing;
   gutil_text_rgb(v->stock[k].qty_x,y+(rh-size)/2,v->stock[k].qty,size,false,missing?170:menu_material_get()->ink[0],missing?0:menu_material_get()->ink[1],missing?0:menu_material_get()->ink[2]);
  }
 }
 if(L.name_well.w>0) {
  /* r20 split: the name well, the name white on it */
  gutil_title_strip(&(struct gutil_button_bounds){L.name_well.x,L.name_well.y,L.name_well.w,L.name_well.h},NULL);
  if(valid&&!b->suspended)gutil_text(v->name_x,L.name_y,v->name,L.name_size,true);
 } else if(valid)gutil_text_rgb(v->name_x,L.name_y,v->name,L.name_size,false,GUTIL_INK_RGB);
 /* r20 split: the window box's title */
 if(!L.full&&L.bag_title_x>=0)gutil_text_rgb(L.bag_title_x,L.bag_title_y,personal?"Inventory":"Crafting",14,false,GUTIL_INK_RGB);

 /* the window box */
 int grid_n=personal?2:3;
 for(size_t k=0;k<s->slot_count;k++) {
  if(L.hotbar_x<0&&container_menu_live_index(&s->menu,k)>=0)continue; /* full: the HUD draws them */
  int x=s->slots[k].x,y=s->slots[k].y,ext=slot_extent(s,k);
  cell_bg(x,y,ext);
  struct item_data it;
  bool have=inventory_get_slot(inv,s->slots[k].slot,&it);
  if((k!=s->menu.selected||!held||on_pointer||!s->slots_focus)&&have)cell_item(&it,x,y,ext,1);
  else if(!have&&personal&&s->slots[k].slot>=INVENTORY_SLOT_ARMOR&&s->slots[k].slot<INVENTORY_SLOT_ARMOR+4u) {
   /* an EMPTY armour slot shows its piece, split and full screen (ruling
    * 2026-11-22: never a blank placeholder) */
   container_armour_ghost(x,y,ext,(int)(s->slots[k].slot-INVENTORY_SLOT_ARMOR));
  }
 }
 if(!L.full&&!personal&&L.armour_x>=0) {
  /* r20 split crafting table: the four armour cells of the picture, display
   * only (the table's window has no armour slots): what the owner wears
   * (window 0), else Beta's slot outline -- never a blank cell */
  struct window_container* own=owner?owner->windows[WINDOWC_INVENTORY]:NULL;
  for(int k=0;k<4;k++) {
   int x=L.armour_x,y=L.armour_y+k*L.armour_cell+(k==3?L.armour_gap:0),ext=L.armour_cell;
   cell_bg(x,y,ext);
   struct item_data it;
   if(own&&inventory_get_slot(windowc_get_latest(own),INVENTORY_SLOT_ARMOR+(size_t)k,&it))cell_item(&it,x,y,ext,1);
   else container_armour_ghost(x,y,ext,k);
  }
 }
 /* The real grid shows the highlighted recipe as a faded preview while it
  * is empty (nothing is predicted, nothing is placed). */
 if(L.input_x>=0) {
  gfx_bind_texture(&texture_gui_crafting);gutil_texquad(L.arrow_x,L.arrow_y,90,35,22,15,44,30);
  if(valid&&v->grid_empty) {
   for(int k=0;k<grid_n*grid_n;k++)if(v->preview[k].id){
    int x=L.input_x+(k%grid_n)*L.input_cell,y=L.input_y+(k/grid_n)*L.input_cell;
    struct item_data it=v->preview[k];
    cell_item(&it,x,y,L.input_cell,1);preview_veil(x+2,y+2,L.input_cell-4,L.input_cell-4);
   }
   if(v->preview_fits){struct item_data r=v->entry.result;cell_item(&r,L.output_x,L.output_y,L.output_cell,1);
    preview_veil(L.output_x+2,L.output_y+2,L.output_cell-4,L.output_cell-4);}
  }
 }
 if(L.label_x>=0)gutil_text_rgb(L.label_x,L.label_y,"Crafting",16,false,GUTIL_INK_RGB);
 if(L.portrait_x>=0) {
  struct portrait_look look=recipe_station_portrait_look(s,L.portrait_x,L.portrait_y,L.portrait_w,L.portrait_h);
  /* DESIGN-GAPS-2 round 2 (bC-astra-inv2x2-hb2): the figure stands in an
   * inset well -- the kit's well frame (dark top / left, light bottom /
   * right) around a 24,24,24 ground; it was a flat black rectangle. The
   * painter draws the figure only. */
  card=(struct gutil_button_bounds){L.portrait_x,L.portrait_y,L.portrait_w,L.portrait_h};gutil_well(&card);
  rect(L.portrait_x+2,L.portrait_y+2,L.portrait_w-4,L.portrait_h-4,RECIPE_STATION_PORTRAIT_GROUND,255);
  container_inventory_portrait(wc,L.portrait_x,L.portrait_y,L.portrait_w,L.portrait_h,&look);
 }
 if(L.needs_x>=0&&valid&&!b->details) {
  /* r20 split: the needs COLUMN (hb_split.py needs_column) -- top row: one
   * 25 px slot per distinct ingredient with the count the recipe takes (a
   * missing one tinted red); second row: the dark arrow and the result
   * with its count. The picture has room for three; Beta's one recipe with
   * four (cake) gets four narrower cells in the same 79 px, never a cell
   * outside the box. */
  int y=L.needs_y,c=L.needs_cell;
  int n=v->stock_count<RECIPE_STATION_NEEDS_MAX?v->stock_count:RECIPE_STATION_NEEDS_MAX;
  int ic=n<=3?c:(3*c+4)/n;
  for(int k=0;k<n;k++) {
   int x=L.needs_x+k*ic;
   cell_bg(x,y,ic);
   struct item_data it=v->stock[k].item;it.count=v->stock[k].need;
   if(it.id)cell_item(&it,x,y,ic,1);
   if(v->stock[k].missing){gfx_blending(MODE_BLEND);gfx_texture(false);gutil_texquad_col(x+2,y+2,0,0,0,0,ic-4,ic-4,170,0,0,90);gfx_texture(true);}
  }
  needs_arrow(L.needs_x+14,y+c+c/2-1);
  cell_bg(L.needs_x+2*c,y+c,c);
  struct item_data r=v->entry.result;cell_item(&r,L.needs_x+2*c,y+c,c,1);
 }
 /* titles + the right-hand name / status (one place, never on the HUD) */
 bool missing=v->label_missing;
 if(L.full) {
  if(v->label[0])gutil_text_rgb(v->label_x,L.title_right.y+RECIPE_STATION_FULL_TITLE_DY,v->label,16,true,255,missing?160:255,missing?160:255);
 } else if(v->label[0]&&!b->suspended) /* r20 split: in the name well */
  gutil_text_rgb(v->label_x,L.name_well.y+9,v->label,12,true,255,missing?160:255,missing?160:255);
 if(b->suspended&&L.full)gutil_text_rgb(L.name_x,L.name_y,"Reconnect controller",size,false,170,0,0);
 else if(b->suspended)gutil_text_rgb(L.name_x,L.name_well.y+9,"Reconnect controller",12,true,255,160,160);

 /* the hint row (the layout the step hit-tests); Craft dimmed when A
  * would not send a request */
 struct input_player_frame frame;container_compact_glyph_frame(glyphs,&frame);
 struct gutil_hint_row row;uint8_t acts[8]={0};
 if(station_row(b,held,&frame,W,H,&row,acts)) {
  gutil_hint_row_draw(&row);
  for(int k=0;k<row.count;k++)if(acts[row.cells[k].item]==SA_CRAFT&&!station_can_craft(b))
   rect(row.cells[k].rect.x,row.cells[k].rect.y,row.cells[k].rect.width,row.cells[k].rect.height,0,120);
 }
 /* ONE hotbar: the owner's live HUD showing THIS window's hotbar; the
  * highlight is its selector when the focus is on it, never the held frame. */
 bool sort_hi=s->menu.sort_focus||s->menu.sort_open;
 int live=(s->slots_focus&&!sort_hi)?container_menu_live_index(&s->menu,s->menu.selected):-1;
 if(L.hotbar_x<0) {
  struct hud_menu_hotbar bar={.x=0,.y=0,.window=wc,.hotbar_base=(unsigned)(s->main_base+27u),.focus=live,
   .hide_item=held&&live>=0&&!on_pointer?live:-1};
  hud_menu_draw_hotbar(owner?owner:&gstate.players[0],W,H,&bar);
 }
 /* r12 split: no HUD hotbar or hearts in the pane (split menus hide them,
  * 2026-11-20 late); the box hotbar row is drawn above with the other
  * slots and takes the highlight like them. */
 if(s->slots_focus&&!sort_hi&&(live<0||L.hotbar_x>=0)&&s->menu.selected<s->slot_count)
  station_frame(&L,s->slots[s->menu.selected].x,s->slots[s->menu.selected].y,slot_extent(s,s->menu.selected));
 if(held) {
  if(on_pointer)gutil_draw_item(&held_item,(int)s->pointer_x-16,(int)s->pointer_y-16,0);
  else if(s->slots_focus&&s->menu.selected<s->slot_count)
   cell_item(&held_item,s->slots[s->menu.selected].x,s->slots[s->menu.selected].y,slot_extent(s,s->menu.selected),0);
 }
 container_menu_sort_station_render(&s->menu,wc,W,H,s->pane,&frame);
 if(s->pointer_valid) {
  gfx_bind_texture(&texture_pointer);
  gutil_texquad_rt_any(s->pointer_x,s->pointer_y,glm_rad(s->pointer_angle),0,0,256,256,48,48);
 }
}
