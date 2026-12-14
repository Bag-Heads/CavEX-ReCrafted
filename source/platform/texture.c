/*
	Copyright (c) 2023 ByteBit/xtreme8000

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	CavEX is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with CavEX.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "../util.h"
#include <assert.h>
#include <m-lib/m-string.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../config.h"
#include "../daytime.h"
#include "../game/game_state.h"
#include "../graphics/biome_color.h"
#include "../graphics/compass_fx.h"
#include "../graphics/portal_fx.h"
#include "../graphics/dynamic_texture_fx.h"
#include "../graphics/flame_fx.h" // anim.png fire+16 strip fallback
#include "../graphics/gui_util.h"
#include "../graphics/texture_atlas.h"
#include "../graphics/water_fx.h"
#include "../game/seasonal.h" /* SEASONAL-CODE */
#include "../graphics/watch_fx.h"
#include "../network/client_world_payload.h" /* ci-1101/31: P2 view world */
#include "time.h" /* ci-1101/31: time_get for the P2 view clock */
#include "mem2.h"
#include "texture.h"
#include "gfx.h" /* gfx_tint_mask: the leaf light tint mask */
#include "texture_cache.h" /* pack-cache-0927: opt-in pre-baked textures */
#include "tex_beta_compose.h" /* raw-jar pack safety net */
#include "texture_decode.h"
#include "png_write.h" /* LODEPNG-ENCODER-SWEEP: the checked PNG encoder */
#include "texture_mip.h" /* SEASONAL leaf lights: which sampler the atlas gets */
#include "beta_import_season.h" /* read-only holiday fallback for Beta imports */
#include "player_skin.h"
#include "thread.h"
#include "../game/gui/backdrop_bake.h" /* BACKDROP_BAKE_* recipe/output constants only */
#include "../lodepng/lodepng.h"
#include <dirent.h> /* SEASONAL-OVERLAY-GEN: tile folders */
#include <limits.h>
#include <stdio.h>
#include <sys/stat.h>
#include <errno.h>
#include <zlib.h> /* SEASONAL-OVERLAY-GEN r4: the budgeted inflate */
#ifdef _WIN32
#include <direct.h>
#endif

static tex_load_service_fn s_load_service;
static void* s_load_service_ctx;
#ifdef PLATFORM_PC
static pthread_t s_load_service_thread;
#else
static lwp_t s_load_service_thread;
#endif
static bool s_servicing;
static enum tex_ready s_ready = TEX_LOADING;
static const char* s_failure = "";

void tex_set_load_service(tex_load_service_fn fn, void* ctx) {
	s_load_service = fn;
	s_load_service_ctx = ctx;
#ifdef PLATFORM_PC
	s_load_service_thread = pthread_self();
#else
	s_load_service_thread = LWP_GetSelf();
#endif
}

static void tex_load_service(void) {
	if(!s_load_service) return;
#ifdef PLATFORM_PC
	if(!pthread_equal(pthread_self(), s_load_service_thread)) return;
#else
	if(LWP_GetSelf() != s_load_service_thread) return;
#endif
	if(s_servicing) return;
	s_servicing = true;
	s_load_service(s_load_service_ctx);
	s_servicing = false;
}

enum tex_ready tex_ready_state(void) { return s_ready; }
const char* tex_failure_reason(void) { return s_failure; }

struct tex_gfx texture_fog;
struct tex_gfx texture_terrain;
/* SEASONAL leaf lights (one quad per face): the tint mask of texture_terrain
 * (gfx_tint_mask), loaded only while that atlas carries raw-oak leaf lights. */
struct tex_gfx texture_leaf_light_mask;
uint8_t texture_sign_color[3] = {149,115,72};
struct tex_gfx texture_particles;
struct tex_gfx texture_items;
struct tex_gfx texture_arrow;
struct tex_gfx texture_minecart;
struct tex_gfx texture_boat;
struct tex_gfx texture_painting;
struct tex_gfx texture_creeper;
struct tex_gfx texture_zombie;
struct tex_gfx texture_skeleton;
struct tex_gfx texture_spider;
struct tex_gfx texture_spider_eyes;
struct tex_gfx texture_pig;
struct tex_gfx texture_wolf;
struct tex_gfx texture_wolf_tame;
struct tex_gfx texture_wolf_angry;
struct tex_gfx texture_cow;
struct tex_gfx texture_chicken;
struct tex_gfx texture_sheep;
struct tex_gfx texture_sheep_fur;
struct tex_gfx texture_squid;
struct tex_gfx texture_pigzombie;
struct tex_gfx texture_ghast;
struct tex_gfx texture_ghast_fire;
struct tex_gfx texture_slime;
struct tex_gfx texture_font;
struct tex_gfx texture_anim;
struct tex_gfx texture_gui_inventory;
struct tex_gfx texture_gui_crafting;
struct tex_gfx texture_gui_furnace;
struct tex_gfx texture_gui_chest;
struct tex_gfx texture_gui_dispenser;
struct tex_gfx texture_gui_iron_chest;
struct tex_gfx texture_gui2;
struct tex_gfx texture_icons;
struct tex_gfx texture_gui_widgets;
struct tex_gfx texture_controls;
struct tex_gfx texture_nether_background;
struct tex_gfx texture_menu_background; // optional scenic front-end backdrop
struct tex_gfx texture_title_logo; // optional bundled title branding
static void tex_title_logo_frames_load(void); /* SEASONAL-EASTER-LOGOS */
static bool tex_leaf_light_mask_sink(uint8_t* mask, size_t mw, size_t mh);
static struct tex_gfx s_cut_mask;
static void tex_leaf_light_mask_install(struct tex_gfx* cut);
static void seas_hold(size_t n);
static void seas_drop(size_t n);
static struct tex_seasonal_stats s_seas_stats; /* defined below (tentative) */
struct tex_gfx texture_menu_reception; // optional original 9-frame server status sheet
struct tex_gfx texture_approved_controls;
struct tex_gfx texture_controller_pictures;
struct tex_gfx texture_pointer;
struct tex_gfx texture_clouds;
struct tex_gfx texture_rain;
struct tex_gfx texture_snow;
struct tex_gfx texture_sun;
struct tex_gfx texture_moon;
struct tex_gfx texture_shadow;
struct tex_gfx texture_map_bg;   // held-map frame (optional asset)
struct tex_gfx texture_map_icons;
struct tex_gfx texture_map_live; // held-map live 128x128 surface (viewport 0)
struct tex_gfx texture_map_live_split; // same, split viewport 1 (ci-1101/23)
struct tex_gfx texture_water;
struct tex_gfx texture_pumpkin_blur; // Beta misc/pumpkinblur.png (optional; see texture.h)
struct tex_gfx texture_dial; // TextureWatchFX dial ring (optional; see texture.h)

struct tex_gfx texture_mob_char;

struct tex_gfx texture_armor_chain1;
struct tex_gfx texture_armor_chain2;
struct tex_gfx texture_armor_cloth1;
struct tex_gfx texture_armor_cloth2;
struct tex_gfx texture_armor_gold1;
struct tex_gfx texture_armor_gold2;
struct tex_gfx texture_armor_iron1;
struct tex_gfx texture_armor_iron2;
struct tex_gfx texture_armor_diamond1;
struct tex_gfx texture_armor_diamond2;

#define distance_2d(x1, y1, x2, y2)                                            \
	(((x1) - (x2)) * ((x1) - (x2)) + ((y1) - (y2)) * ((y1) - (y2)))

static void gen_texture_fog(uint8_t* img, size_t size) {
	// Radial fog ramp sampled by world distance (TEXMTX1 in wii/gfx.c maps the far edge R
	// to radius size/2). Beta 1.7.3 terrain fog = GL_LINEAR start 0.25*R, end R
	// (EntityRenderer.setupFog, 740c583): fade over the outer 75% for a smooth terrain->sky
	// dissolve. The old (size/2 - 9)/8 form was an 8-texel hard edge window => abrupt horizon.
	// LOCKSTEP with the PC shader (resources/fragment.shader): identical 0.25R..R remap.
	const float R = size / 2.0F;
	for(size_t y = 0; y < size; y++) {
		for(size_t x = 0; x < size; x++) {
			float d = (sqrt(distance_2d(R, R, x + 0.5F, y + 0.5F)) - R * 0.25F)
				/ (R * 0.75F);

			uint8_t* pixel = img + (x + y * size) * 4;
			pixel[0] = pixel[1] = pixel[2]
				= roundf(glm_clamp(d * 255.0F, 0.0F, 255.0F));
			pixel[3] = 255;
		}
	}
}

/* menus.html signFace(): stable luminance-order median of the plank tile.
 * Read once per pack load, retaining no source image or per-frame allocation. */
static void sign_color_init(void) {
 size_t width=0,height=0;uint8_t* image=tex_read("terrain.png",&width,&height);
 texture_sign_color[0]=149;texture_sign_color[1]=115;texture_sign_color[2]=72;
 if(!image)return;
 if(width>=256&&height>=256&&width%16==0&&height%16==0) {
  uint8_t colors[256][3];size_t tile=width/16;
  for(size_t k=0;k<256;k++) {
   size_t x=4*tile+(k%16)*tile/16,y=(k/16)*(height/16)/16;
   memcpy(colors[k],image+4*(y*width+x),3);
   /* Stable insertion preserves the source order for equal luminance. */
   size_t at=k;uint8_t color[3];memcpy(color,colors[k],3);
   unsigned sum=(unsigned)color[0]+color[1]+color[2];
   while(at&&sum<(unsigned)colors[at-1][0]+colors[at-1][1]+colors[at-1][2]) {
    memcpy(colors[at],colors[at-1],3);at--;
   }
   memcpy(colors[at],color,3);
  }
  memcpy(texture_sign_color,colors[128],3);
 }
 free(image);
}

/* Raw-jar pack helpers (defined after the pack-root resolver below). */
static tex_pack_blur_fn s_pack_blur_source;

void tex_set_pack_blur_source(tex_pack_blur_fn fn) {
	s_pack_blur_source = fn;
}
static bool tex_raw_jar_pack_has(const char* filename);
static bool tex_pack_is_default(void);
static const char* tex_selected_pack(void);
static bool tex_raw_jar_pack(void);
static uint8_t* tex_raw_jar_compose(bool anim);
static bool tex_raw_jar_pack_has(const char* filename);

/* The pack load proper: every file-backed texture, the sign colour, the
   biome colormaps and both atlases, in the original order. pack-cache-0927:
   each load site reports its slot (tex_cache_note_slot, a no-op unless a
   cache-on miss is being recorded). */
/* UI-HANDSON: defined with tex_scene_background_load (a backdrop the pack
 * has but the last load could not show). A cache restore installs both
 * slots itself, so each load starts from "nothing lost". */
static bool s_bg_lost[2];

static bool tex_load_pack(void) {
	bool loaded_ok = true;
	sign_color_init();

	// Beta biome grass/foliage colormaps: now consumed by the chunk mesher to
	// tint grass/leaf faces (#77b). Loaded from the active texture pack
	// (misc/grasscolor.png, misc/foliagecolor.png); if the pack omits them the
	// lookups return white (no tint), so this stays graceful.
	biome_color_init();

	size_t w = 0, h = 0;
	/* SEASONAL leaf lights: the cut uploads its light mask through the sink
	 * before it lights any oak cell (see tex_leaf_light_mask_sink). */
#ifdef PLATFORM_WII
	tex_atlas_light_mask_limit(TEX_LEAF_LIGHT_MASK_WII_LIMIT);
#endif
	tex_atlas_light_mask_sink(tex_leaf_light_mask_sink);
	void* output = tex_atlas_block("terrain.png", &w, &h);
	tex_atlas_light_mask_sink(NULL);
	if(output) {
		struct tex_atlas_grid grid;
		bool grid_ok = tex_atlas_grid_init(&grid, w, h);
		assert(grid_ok);
		if(!grid_ok) {
			free(output);
			output = NULL;
		}
		/* SEASONAL leaf lights: the atlas and its light mask are ONE pair.
		 * The mask of this cut (s_cut_mask, if the cut has oak lights) is
		 * already uploaded, beside the pair on screen. Only when the atlas
		 * upload succeeds does the new pair replace the old one; when it
		 * fails the new mask is dropped and the previous pair stays. */
		if(output) {
			if(tex_gfx_load_atlas(&texture_terrain, output, w, h,
								  TEX_FMT_RGBA16, &grid)) {
				tex_leaf_light_mask_install(&s_cut_mask);
			} else {
				loaded_ok = false;
			}
		}
	}
	if(s_cut_mask.data) /* a mask whose atlas was not installed */
		tex_gfx_clear(&s_cut_mask);
	s_cut_mask = (struct tex_gfx) {0};
	if(!output) {
		/* no atlas could be cut: nothing on screen keeps a mask either */
		tex_leaf_light_mask_install(NULL);
		tex_gfx_clear(&texture_terrain);
		loaded_ok = false;
	}
	/* what is on screen now, whichever way the load went */
	s_seas_stats.leaf_mask_bytes = texture_leaf_light_mask.data
		? texture_leaf_light_mask.data_bytes : 0;
	tex_cache_note_slot(&texture_terrain);

	// Beta-standard paths (so a real Beta pack fully overrides; the bundled
	// fCavEX assets are laid out to match). Font: Beta font/default.png.
#define TEX_LOAD_FILE(tex, filename, type, linear)                             \
	do {                                                                         \
		if(!tex_gfx_load_file((tex), (filename), (type), (linear))) {               \
			loaded_ok = false;                                                       \
			if(!s_failure[0]) s_failure = "Required texture unavailable: " filename;   \
		}                                                                          \
		tex_cache_note_slot(tex);                                                  \
	} while(0)
	TEX_LOAD_FILE(&texture_font, "font/default.png", TEX_FMT_I8, false);
	// A failed first load leaves zero dimensions. gutil_reset_font divides by
	// the per-character width, so only rebuild metrics from a usable texture.
	if(texture_font.data && texture_font.width >= 16 && texture_font.height >= 16)
		gutil_reset_font(&texture_font);

	// anim.png: tex_gfx_load_file's body, open-coded so the decoded RGBA can be
	// repaired before tex_gfx_load takes ownership of it: a pack without
	// Beta's second fire strip (cols 6 & 13 transparent or the old magenta
	// placeholder) gets cols 3/10 copied there, so every fire+16 user can
	// sample cols 6/13 unconditionally -- including chunk display lists
	// baked under the previous pack (packs can be applied in-game).
	// A raw b1.7.3.jar unzip (tex_beta_compose.h) has no anim.png: build the
	// Pack Helper's one -- beta-base Beta colours + the pack's own ice --
	// instead of falling back to the Earth & Ash sheet.
	const bool raw_jar = tex_raw_jar_pack();
	{
		size_t aw = 0, ah = 0;
		uint8_t* anim = NULL;
		if(raw_jar && !tex_raw_jar_pack_has("anim.png")
		   && tex_raw_jar_pack_has("terrain.png")) {
			anim = tex_raw_jar_compose(true);
			if(anim)
				aw = ah = TEX_BETA_CANON;
		}
		if(!anim)
			anim = tex_read_gfx("anim.png", &aw, &ah, TEX_FMT_RGBA32);
		if(anim)
			flame_fx_anim_prepare_pack_atlas(anim, aw, ah);
		if(!anim)
			tex_gfx_clear(&texture_anim); // optional asset: same as load_file
		else if(!tex_gfx_load(&texture_anim, anim, aw, ah, TEX_FMT_RGBA32,
							  false))
			loaded_ok = false;
		tex_cache_note_slot(&texture_anim);
	}

	size_t pw = 0, ph = 0;
	void* pout = tex_atlas_particles("particles.png", &pw, &ph);
	if(pout) {
		struct tex_atlas_grid grid;
		bool grid_ok = tex_atlas_grid_init(&grid, pw, ph);
		assert(grid_ok);
		if(!grid_ok) {
			free(pout);
			pout = NULL;
		}
		if(pout
		   && !tex_gfx_load_atlas(&texture_particles, pout, pw, ph,
							  TEX_FMT_RGBA16, &grid))
			loaded_ok = false;
	}
	if(!pout) {
		tex_gfx_clear(&texture_particles);
		loaded_ok = false;
	}
	tex_cache_note_slot(&texture_particles);

	TEX_LOAD_FILE(&texture_gui_inventory, "gui/inventory.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_gui_crafting, "gui/crafting.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_gui_furnace, "gui/furnace.png", TEX_FMT_RGBA16,
				  false);
	// A raw jar names the chest sheet gui/container.png (the Pack Helper's
	// source_names for gui/chest.png); same 1x pass-through as the helper.
	{
		bool chest_done = false;
		if(raw_jar) {
			size_t cw = 0, ch = 0;
			void* img = tex_read_gfx("gui/container.png", &cw, &ch,
									 TEX_FMT_RGBA16);
			if(img) {
				if(!tex_gfx_load(&texture_gui_chest, img, cw, ch,
								 TEX_FMT_RGBA16, false))
					loaded_ok = false;
				tex_cache_note_slot(&texture_gui_chest);
				chest_done = true;
			}
		}
		if(!chest_done)
			TEX_LOAD_FILE(&texture_gui_chest, "gui/chest.png", TEX_FMT_RGBA16,
						  false);
	}
	// Beta GuiDispenser's background sheet [decompile 740c583:
	// GuiDispenser.drawGuiContainerBackgroundLayer -- "/gui/trap.png", the
	// same "Trap" naming holdover as the TileEntity NBT id]. NOT YET present
	// in this repo's default (Isabella-II-derived) asset pack -- neither
	// assets/gui/ nor a supplied texture pack currently ships it, so this
	// loads as the documented-optional NULL/cleared case (tex_gfx_load_file
	// above) and the dispenser GUI's background renders blank until the
	// asset is supplied (the project's tmp/beta_pack workflow, or a future
	// art-import pass) -- functionally complete (slots/clicks/items all
	// work), cosmetically incomplete. Flagged, not silent.
	TEX_LOAD_FILE(&texture_gui_dispenser, "gui/trap.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_gui_iron_chest, "gui/iron_chest.png", TEX_FMT_RGBA16,
				  false);
	// A raw jar has no gui_2.png: compose the helper's HUD sheet (bundled
	// gui_2.png + the pack's gui.png/icons.png regions) rather than show the
	// Earth & Ash hotbar. Any failure is logged and keeps the bundled sheet.
	{
		uint8_t* gui2 = NULL;
		if(raw_jar && !tex_raw_jar_pack_has("gui_2.png")
		   && tex_raw_jar_pack_has("gui/gui.png")
		   && tex_raw_jar_pack_has("gui/icons.png"))
			gui2 = tex_raw_jar_compose(false);
		if(gui2) {
			if(!tex_gfx_load(&texture_gui2, gui2, TEX_BETA_CANON,
							 TEX_BETA_CANON, TEX_FMT_RGBA16, false))
				loaded_ok = false;
			tex_cache_note_slot(&texture_gui2);
		} else {
			TEX_LOAD_FILE(&texture_gui2, "gui_2.png", TEX_FMT_RGBA16, false);
		}
	}
	// Beta's standard HUD-icon sheet (hearts, air bubbles, ...). The repo ships a
	// fCavEX-art default at gui/icons.png; a real Beta pack's gui/icons.png drops
	// in and the hearts/bubbles become authentically Beta with no code change.
	TEX_LOAD_FILE(&texture_icons, "gui/icons.png", TEX_FMT_RGBA16, false);
	// Beta's hotbar/widgets sheet (real gui/gui.png); fCavEX-art default shipped
	// at assets/gui/gui.png so a fresh checkout still renders a hotbar.
	TEX_LOAD_FILE(&texture_gui_widgets, "gui/gui.png", TEX_FMT_RGBA16, false);
	// Items: Beta keeps the item atlas at gui/items.png (not items.png) -- this is
	// what makes flint & steel etc. refresh with a Beta pack instead of staying
	// fCavEX.
	TEX_LOAD_FILE(&texture_items, "gui/items.png", TEX_FMT_RGBA16, false);
	// RenderArrow uses the separate Beta sheet, not the GUI item icon.
	TEX_LOAD_FILE(&texture_arrow, "item/arrows.png", TEX_FMT_RGBA16, false);
	// Entities: Beta puts the minecart at item/cart.png and mobs under mob/.
	TEX_LOAD_FILE(&texture_minecart, "item/cart.png", TEX_FMT_RGBA16, false);
	TEX_LOAD_FILE(&texture_boat, "item/boat.png", TEX_FMT_RGBA16, false);
	// Painting motive atlas [740c583: RenderPainting.func_158_a
	// `loadTexture("/art/kz.png")`]. The REAL Beta kz.png is Mojang IP and is
	// never committed here; the bundled default pack instead ships an
	// ORIGINAL CC0 replacement at assets/art/kz.png (tools/gen_kz_
	// placeholder.py -- see assets/README.md), tiled at every EnumArt
	// offset/size so paintings render with real, distinguishable pixels out
	// of the box. The pack-first lookup above still means a user's own real
	// Beta texture pack's art/kz.png wins automatically. entity_painting_
	// render still checks texture_painting.data itself (a corrupt/missing
	// bundled file is still a documented, graceful miss like gui/trap.png).
	TEX_LOAD_FILE(&texture_painting, "art/kz.png", TEX_FMT_RGBA16, false);
	TEX_LOAD_FILE(&texture_creeper, "mob/creeper.png", TEX_FMT_RGBA16, false);
	// Beta zombie skin. The bundled fCavEX pack has no mob/zombie.png, so this
	// stays unloaded (texture_zombie.data == NULL) and render_entity_zombie falls
	// back to the creeper texture; a real Beta 1.7.3 pack supplies it.
	TEX_LOAD_FILE(&texture_zombie, "mob/zombie.png", TEX_FMT_RGBA16, false);
	// Beta skeleton + spider skins (mob/skeleton.png, mob/spider.png; both 64x32
	// in the beta-1.7.3 pack). If a pack omits them the renderers fall back to the
	// creeper skin so the model still draws.
	TEX_LOAD_FILE(&texture_skeleton, "mob/skeleton.png", TEX_FMT_RGBA16, false);
	TEX_LOAD_FILE(&texture_spider, "mob/spider.png", TEX_FMT_RGBA16, false);
	// Emissive eye overlay (transparent except the eye pixels). RGBA16 keeps the
	// 1-bit alpha the alpha-test cutout needs. Absent in the bundled fcavex pack ->
	// .data stays NULL and the glow pass is skipped; a real Beta pack supplies it.
	TEX_LOAD_FILE(&texture_spider_eyes, "mob/spider_eyes.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_pig, "mob/pig.png", TEX_FMT_RGBA16, false);
	TEX_LOAD_FILE(&texture_wolf, "mob/wolf.png", TEX_FMT_RGBA16, false);
	TEX_LOAD_FILE(&texture_wolf_tame, "mob/wolf_tame.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_wolf_angry, "mob/wolf_angry.png", TEX_FMT_RGBA16,
				  false);
	// Beta cow + chicken skins (mob/cow.png, mob/chicken.png; 64x32). Absent from the
	// bundled legal pack (only char/creeper/pig ship), so these stay unloaded (.data==NULL)
	// and render_entity_cow/chicken fall back to the creeper skin; a real Beta pack supplies them.
	TEX_LOAD_FILE(&texture_cow, "mob/cow.png", TEX_FMT_RGBA16, false);
	TEX_LOAD_FILE(&texture_chicken, "mob/chicken.png", TEX_FMT_RGBA16, false);
	// Beta sheep: the bare body skin (mob/sheep.png) + the grayscale wool overlay
	// (mob/sheep_fur.png, tinted by the fleece colour). Both 64x32. Absent -> creeper fallback.
	TEX_LOAD_FILE(&texture_sheep, "mob/sheep.png", TEX_FMT_RGBA16, false);
	TEX_LOAD_FILE(&texture_sheep_fur, "mob/sheep_fur.png", TEX_FMT_RGBA16,
				  false);
	// Beta squid (64x32, ships in the bundled pack) + slime (64x32, ABSENT until
	// the legal pack lands -- NULL .data falls back to the creeper skin; do NOT
	// commit the copyrighted Beta slime.png). RGBA16's alpha carries the gel
	// translucency once a real pack overlays mob/slime.png.
	TEX_LOAD_FILE(&texture_squid, "mob/squid.png", TEX_FMT_RGBA16, false);
	TEX_LOAD_FILE(&texture_slime, "mob/slime.png", TEX_FMT_RGBA16, false);
	// Nether natives (batch 1b): mob/pigzombie.png (64x32 biped) + the ghast
	// pair (64x32; ghast_fire.png swaps in while the attack counter > 10).
	// Absent -> creeper fallback (pigzombie/ghast) or the base ghast skin
	// (ghast_fire), so a partial pack still renders.
	TEX_LOAD_FILE(&texture_pigzombie, "mob/pigzombie.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_ghast, "mob/ghast.png", TEX_FMT_RGBA16, false);
	TEX_LOAD_FILE(&texture_ghast_fire, "mob/ghast_fire.png", TEX_FMT_RGBA16,
				  false);


	TEX_LOAD_FILE(&texture_controls, "controls.png", TEX_FMT_RGBA16, false);
	// The scenic front-end backdrop: the same pack-first/bundled-fallback
	// resolution and the same reload lifecycle as every entry above, but
	// deliberately NOT through TEX_LOAD_FILE, because that macro's call sites
	// are also the PACK REQUIREMENT MANIFEST -- artwork/cc0-pack's
	// verify_full_pack.py builds `required` by scanning them, so a
	// TEX_LOAD_FILE here declares that every complete standalone pack must
	// ship a backdrop. It must not: the backdrop is OPTIONAL, a pack that
	// omits it falls back to the bundled assets/gui/menu-background.png (and
	// with neither, fep_backdrop draws nothing and the screen takes the
	// tiled-dirt menu background). A pack that DOES ship one still overrides
	// the bundled file through the same resolution, with no folder-theme
	// detection anywhere.
	// A genuinely FAILED load still fails loudly: tex_gfx_load_file returns
	// true only for the absent-asset case; an image that is present but whose
	// GPU upload/alloc is refused returns false and clears loaded_ok, exactly
	// as the macro would.
	/* BG-BAKE-1028/3: author art, else this pack's verified generated
	 * backdrop, else NONE (pack dirt) -- never the bundled scenery for a
	 * non-default pack. See tex_menu_background_load below. */
	if(!tex_scene_background_load(true)) loaded_ok = false;
	tex_cache_note_slot(&texture_nether_background);
	if(!tex_menu_background_load())
		loaded_ok = false;
	tex_cache_note_slot(&texture_menu_background);
	/* UI-HANDSON: a load that lost a backdrop the pack has (s_bg_lost: no
	 * memory to decode it beside a world) is complete for play but must
	 * never become this pack's cached load -- the empty slot would be
	 * restored as its backdrop on every later boot. */
	if(s_bg_lost[0] || s_bg_lost[1])
		tex_cache_veto("a backdrop the pack has could not be loaded");
	if(!tex_gfx_load_file(&texture_title_logo, "gui/title-logo.png",
						  TEX_FMT_RGBA32, false))
		loaded_ok = false;
	tex_cache_note_slot(&texture_title_logo);
	tex_title_logo_frames_load(); /* SEASONAL-EASTER-LOGOS; season NONE: no-op */
	if(!tex_gfx_load_file(&texture_menu_reception, "gui/reception.png",
						  TEX_FMT_RGBA16, false))
		loaded_ok = false;
	tex_cache_note_slot(&texture_menu_reception);
	TEX_LOAD_FILE(&texture_approved_controls, "gui/approved-controls.png",
		TEX_FMT_RGBA32, false);
	TEX_LOAD_FILE(&texture_controller_pictures, "gui/controller-pictures.png",
		TEX_FMT_RGBA32, false);
	TEX_LOAD_FILE(&texture_pointer, "pointer.png", TEX_FMT_RGBA16, false);
	TEX_LOAD_FILE(&texture_clouds, "environment/clouds.png", TEX_FMT_IA4, false);
	// render-slice (RENDER_DISPATCH.md): the partial-pack trap's THIRD
	// occurrence -- environment/ only ever shipped clouds.png (see
	// make_beta_pack.ps1's now-fixed $map). rain.png is genuinely
	// blue-tinted (RGBA16, verified non-grayscale against the owned jar);
	// snow.png is exhaustively grayscale (IA4, matches clouds.png's own
	// format choice, lossless). Both need vertical WRAP: renderRainSnow's V
	// coordinate (column Y / 4 + drift) routinely exceeds [0,1] for any
	// column more than 4 blocks tall.
	TEX_LOAD_FILE(&texture_rain, "environment/rain.png", TEX_FMT_RGBA16,
				  false);
	if(texture_rain.data)
		tex_gfx_wrap_mode(&texture_rain, true);
	TEX_LOAD_FILE(&texture_snow, "environment/snow.png", TEX_FMT_IA4, false);
	if(texture_snow.data)
		tex_gfx_wrap_mode(&texture_snow, true);
	TEX_LOAD_FILE(&texture_sun, "terrain/sun.png", TEX_FMT_RGB16, false);
	TEX_LOAD_FILE(&texture_moon, "terrain/moon.png", TEX_FMT_RGB16, false);
	TEX_LOAD_FILE(&texture_shadow, "misc/shadow.png", TEX_FMT_IA4, false);
	/* Held-map render slice (2026-08-26): Beta binds /misc/mapbg.png for the
	 * in-hand map frame [740c583 ItemRenderer.renderItemInFirstPerson].
	 * Optional like the other misc/ entries (absent = frame renders blank,
	 * the texture_gui_dispenser precedent). */
	TEX_LOAD_FILE(&texture_map_bg, "misc/mapbg.png", TEX_FMT_RGBA16, false);
	/* MapItemRenderer.java:78,86-101: 4x4 sheet of 8x8 icons. */
	TEX_LOAD_FILE(&texture_map_icons, "misc/mapicons.png", TEX_FMT_RGBA16, false);
	if(!texture_map_icons.data)
		fprintf(stderr, "[map] misc/mapicons.png absent; player icons unavailable\n");
	tex_map_live_init();
	TEX_LOAD_FILE(&texture_water, "misc/water.png", TEX_FMT_RGBA16, false);
	if(texture_water.data)
		tex_gfx_wrap_mode(&texture_water, true);
	/* PARITY-HANDSON: the worn-pumpkin blur [GuiIngame.java:270 binds
	 * "%blur%/misc/pumpkinblur.png": the %blur% prefix is linear filtering,
	 * RenderEngine.java:59-62]. The pack's own file wins. BLUR-TOPUP r3: a
	 * pack without it asks the registered source once per pack load (an
	 * older imported Beta pack gets the sheet from the player's jar, decoded
	 * in memory; nothing is written). Otherwise the usual pack-then-bundled
	 * read (pack first, then the bundled Earth & Ash view, EA-PUMPKINBLUR);
	 * with no file anywhere no blur is drawn. */
	{
		size_t bw = 0, bh = 0;
		bool importer_pack = false;
		uint8_t* blur = NULL;
		if(s_pack_blur_source && !tex_pack_is_default()
		   && !tex_raw_jar_pack_has("misc/pumpkinblur.png")) {
			/* The answer depends on the pack's manifest: record it as a
			 * source of this load (the helper notes the read). */
			(void)tex_raw_jar_pack_has(".cavewii-pack.json");
			tex_load_service();
			blur = s_pack_blur_source(tex_selected_pack(), &bw, &bh,
									  &importer_pack);
			tex_load_service();
		}
		/* The jar is not a pack file the cache can re-check: such a load is
		 * used but never published (texture_cache.h). */
		if(importer_pack)
			tex_cache_refuse_publish();
		if(blur && bw == 256 && bh == 256) {
			if(!tex_gfx_load(&texture_pumpkin_blur, blur, bw, bh,
							 TEX_FMT_RGBA16, true))
				loaded_ok = false;
			tex_cache_note_slot(&texture_pumpkin_blur);
		} else {
			free(blur);
			TEX_LOAD_FILE(&texture_pumpkin_blur, "misc/pumpkinblur.png", TEX_FMT_RGBA16, true);
		}
	}
	// TextureWatchFX's dial ring [740c583: `ImageIO.read(.../misc/dial.png)`].
	// Optional/Mojang-IP like texture_painting's art/kz.png -- see texture.h.
	TEX_LOAD_FILE(&texture_dial, "misc/dial.png", TEX_FMT_RGBA16, false);

	TEX_LOAD_FILE(&texture_armor_chain1, "armor/chain_1.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_armor_chain2, "armor/chain_2.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_armor_cloth1, "armor/cloth_1.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_armor_cloth2, "armor/cloth_2.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_armor_gold1, "armor/gold_1.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_armor_gold2, "armor/gold_2.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_armor_iron1, "armor/iron_1.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_armor_iron2, "armor/iron_2.png", TEX_FMT_RGBA16,
				  false);
	TEX_LOAD_FILE(&texture_armor_diamond1, "armor/diamond_1.png",
				  TEX_FMT_RGBA16, false);
	TEX_LOAD_FILE(&texture_armor_diamond2, "armor/diamond_2.png",
				  TEX_FMT_RGBA16, false);

	TEX_LOAD_FILE(&texture_mob_char, "mob/char.png", TEX_FMT_RGBA16, false);
#undef TEX_LOAD_FILE
	return loaded_ok;
}

/* The LIVE 128x128 map surface, created once from a zeroed image and
 * re-filled through tex_gfx_subimage whenever the client's held-map
 * mirror version changes (render_item_map). Format is per-platform by
 * tex_gfx_subimage's own hard contract: PC updates assume an RGBA32
 * CPU mirror; Wii updates require TEX_FMT_RGBA16 (RGB5A3) -- the same
 * quantization deviation the terrain atlas already carries, documented
 * with the slice. */
static uint32_t s_map_live_generation;

uint32_t tex_map_live_generation(void) { return s_map_live_generation; }

void tex_map_live_init(void) {
	/* ci-1101/23 R5: every (re)creation zero-fills both surfaces, so the
	 * render-side per-viewport upload gate must forget what it uploaded or
	 * an unchanged held map stays blank until its version moves. */
	s_map_live_generation++;
	/* OWNERSHIP: tex_gfx_load takes `zero` on every path -- the Wii
	 * impl frees it after converting to RGB5A3, the PC impl keeps it
	 * as the tex->data CPU mirror. The original slice freed it here
	 * too: on Wii that was a double-free on the newlib heap in the
	 * middle of gfx_setup (BREAKER #2 -- the 2026-08-26 held-map
	 * boot-death, root-caused 2026-08-27 by remote content bisect:
	 * this init block alone reproduced the no-telemetry death), and
	 * on PC it left tex->data dangling for every later
	 * tex_gfx_subimage mirror write. Do NOT free zero here.
	 *
	 * ci-1101/23: one surface PER split viewport, created the same way
	 * (fresh `zero` each, same ownership rule). Both viewports render in
	 * one GX frame and an upload never waits for the other viewport's
	 * queued draw, so sharing one surface showed P2's map in P1's hands. */
	struct tex_gfx* surfaces[] = {&texture_map_live, &texture_map_live_split};
	for(size_t i = 0; i < sizeof(surfaces) / sizeof(surfaces[0]); i++) {
		uint8_t* zero = calloc(1, 128 * 128 * 4);
		if(!zero) continue;
#ifdef PLATFORM_WII
		tex_gfx_load(surfaces[i], zero, 128, 128, TEX_FMT_RGBA16, false);
#else
		tex_gfx_load(surfaces[i], zero, 128, 128, TEX_FMT_RGBA32, false);
#endif
	}
}

/* ---- SKINS (0.1.2): client-side player skins, see texture.h ---------- */
static struct tex_gfx s_skin[PLAYER_SKIN_SLOTS];
/* UI card 07: one face sheet per picker (player_skin.h), empty until the
 * first face of an open picker is decoded, freed when the picker closes. */
static struct tex_gfx s_skin_faces[PLAYER_SKIN_PICKERS];

/* Every skin texture upload (slot or face sheet) goes through here. Test
 * pools can make the next n uploads fail as an out-of-memory upload does
 * (pc/texture.c is #included below, so a link --wrap cannot reach it). */
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
static unsigned s_skin_upload_fail;
void tex_player_skin_test_fail_uploads(unsigned n) { s_skin_upload_fail = n; }
unsigned tex_player_skin_test_fail_left(void) { return s_skin_upload_fail; }
#endif
static bool skin_upload(struct tex_gfx* tex, uint8_t* img) {
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	if(s_skin_upload_fail) {
		s_skin_upload_fail--;
		free(img);
		return false;
	}
#endif
	return tex_gfx_load(tex, img, PLAYER_SKIN_W, PLAYER_SKIN_H, TEX_FMT_RGBA16,
						false);
}

struct tex_gfx* tex_player_skin(int slot) {
	return slot >= 0 && slot < PLAYER_SKIN_SLOTS && s_skin[slot].data
		? &s_skin[slot] : &texture_mob_char;
}

const char* tex_player_skin_dir(char* buf, size_t cap) {
#ifdef PLATFORM_WII
	const char* d = path_from_root(PLAYER_SKIN_DIR, buf, cap);
	return d ? d : PLAYER_SKIN_DIR;
#else
	(void)buf;
	(void)cap;
	return PLAYER_SKIN_DIR;
#endif
}

const char* tex_player_skin_extra_dir(char* buf, size_t cap) {
#ifdef PLATFORM_WII
	if(buf && cap) {
		int n = snprintf(buf, cap, "%s/%s", storage_root(),
						 PLAYER_SKIN_EXTRA_DIR);
		if(n > 0 && (size_t)n < cap)
			return buf;
	}
	return PLAYER_SKIN_EXTRA_DIR;
#else
	(void)buf;
	(void)cap;
	return PLAYER_SKIN_EXTRA_DIR;
#endif
}

bool tex_player_skin_resolve(const char* file, char* out, size_t cap) {
	if(!out || !cap || !player_skin_name_ok(file)) {
		if(out && cap)
			out[0] = '\0';
		return false;
	}
	char dir[128];
	const char* primary = tex_player_skin_dir(dir, sizeof(dir));
	int n = snprintf(out, cap, "%s/%s", primary, file);
	if(n <= 0 || (size_t)n >= cap) {
		out[0] = '\0';
		return false;
	}
	struct stat st;
	if(stat(out, &st) == 0 && S_ISREG(st.st_mode))
		return true;
	char extra_dir[128];
	const char* extra = tex_player_skin_extra_dir(extra_dir, sizeof(extra_dir));
	if(extra && extra[0] && strcmp(extra, primary) != 0) {
		char alt[PLAYER_SKIN_NAME_CAP + 128];
		int m = snprintf(alt, sizeof(alt), "%s/%s", extra, file);
		if(m > 0 && (size_t)m < sizeof(alt)
		   && stat(alt, &st) == 0 && S_ISREG(st.st_mode)) {
			if((size_t)m >= cap) {
				out[0] = '\0';
				return false;
			}
			memcpy(out, alt, (size_t)m + 1);
			return true;
		}
	}
	return true;
}

/* The frame in flight may still sample the slot being replaced: the same
 * GX fence tex_init takes (tex_init_pre), then the fog rebind it ends with. */
static void skin_fence_end(void) {
	if(texture_fog.data)
		tex_init_post();
}

/* One bounded decode of a resolved skin file (64x32 RGBA8, caller frees), or NULL. */
static uint8_t* skin_decode(const char* file, enum player_skin_status* why) {
	*why = PLAYER_SKIN_MISSING;
	char path[PLAYER_SKIN_NAME_CAP + 128];
	if(!tex_player_skin_resolve(file, path, sizeof(path)))
		return NULL;
	return player_skin_read(path, why);
}

/* The row's face into its cell of the picker's sheet: head front, then the
 * hat front over it where the hat is opaque. In place (no allocation once
 * the sheet exists); the cell was never drawn before, so the frame in flight
 * cannot be sampling it. */
static bool skin_face_put(unsigned picker, unsigned cell, const uint8_t* img) {
	if(picker >= PLAYER_SKIN_PICKERS || cell >= PLAYER_SKIN_MAX)
		return false;
	struct tex_gfx* sheet = &s_skin_faces[picker];
	if(!sheet->data) {
		uint8_t* blank = calloc(1, PLAYER_SKIN_W * PLAYER_SKIN_H * 4);
		if(!blank || !skin_upload(sheet, blank))
			return false; /* no memory; tex_gfx_load owns blank on every path */
	}
	uint8_t face[PLAYER_SKIN_FACE * PLAYER_SKIN_FACE * 4];
	for(int y = 0; y < PLAYER_SKIN_FACE; y++)
		for(int x = 0; x < PLAYER_SKIN_FACE; x++) {
			const uint8_t* head
				= img + ((size_t)(8 + y) * PLAYER_SKIN_W + 8 + x) * 4;
			const uint8_t* hat
				= img + ((size_t)(8 + y) * PLAYER_SKIN_W + 40 + x) * 4;
			memcpy(face + ((size_t)y * PLAYER_SKIN_FACE + x) * 4,
				   hat[3] >= 128 ? hat : head, 4);
			face[((size_t)y * PLAYER_SKIN_FACE + x) * 4 + 3] = 255;
		}
	tex_gfx_subimage(sheet, (int)(cell % PLAYER_SKIN_FACE_COLS) * PLAYER_SKIN_FACE,
					 (int)(cell / PLAYER_SKIN_FACE_COLS) * PLAYER_SKIN_FACE,
					 PLAYER_SKIN_FACE, PLAYER_SKIN_FACE, face);
	return true;
}

/* Shared by the boot load, Default and the picker: decode once; the face
 * cell (when asked for) and the slot come from the same pixels. */
static enum tex_skin_result skin_load(int slot, const char* file, int picker,
									  int cell, bool* face_cached) {
	assert(slot >= 0 && slot < PLAYER_SKIN_SLOTS);
	if(face_cached)
		*face_cached = false;
	if(slot < 0 || slot >= PLAYER_SKIN_SLOTS)
		return TEX_SKIN_BAD_FILE;
	tex_init_pre();
	tex_gfx_clear(&s_skin[slot]);
	enum tex_skin_result res = TEX_SKIN_OK;
	if(file && file[0]) {
		enum player_skin_status why;
		uint8_t* img = skin_decode(file, &why);
		if(!img) {
			res = TEX_SKIN_BAD_FILE;
		} else {
			if(picker >= 0) {
				bool face = skin_face_put((unsigned)picker, (unsigned)cell, img);
				if(face_cached)
					*face_cached = face;
			}
			/* tex_gfx_load owns img on every path (frees it on failure). A
			 * failure here is the upload/allocation, never the file. */
			if(!skin_upload(&s_skin[slot], img))
				res = TEX_SKIN_NO_MEMORY;
		}
		if(res != TEX_SKIN_OK)
			fprintf(stderr, "[skin] %s: using Default (%s, reason %d)\n",
					file, res == TEX_SKIN_NO_MEMORY ? "no memory" : "bad file",
					(int)why);
	}
	skin_fence_end();
	return res;
}

bool tex_player_skin_load(int slot, const char* file) {
	return skin_load(slot, file, -1, 0, NULL) == TEX_SKIN_OK;
}

enum tex_skin_result tex_player_skin_preview(unsigned picker, unsigned cell,
											 const char* file,
											 bool* face_cached) {
	if(face_cached)
		*face_cached = false;
	if(picker >= PLAYER_SKIN_PICKERS)
		return TEX_SKIN_BAD_FILE;
	return skin_load(player_skin_preview_slot(picker), file, (int)picker,
					 (int)cell, face_cached);
}

enum tex_skin_result tex_player_skin_face_load(unsigned picker, unsigned cell,
											   const char* file) {
	if(picker >= PLAYER_SKIN_PICKERS || cell >= PLAYER_SKIN_MAX || !file
	   || !file[0])
		return TEX_SKIN_BAD_FILE;
	enum player_skin_status why;
	uint8_t* img = skin_decode(file, &why);
	if(!img)
		return TEX_SKIN_BAD_FILE;
	bool face = skin_face_put(picker, cell, img);
	free(img);
	return face ? TEX_SKIN_OK : TEX_SKIN_NO_MEMORY;
}

struct tex_gfx* tex_player_skin_faces(unsigned picker) {
	return picker < PLAYER_SKIN_PICKERS && s_skin_faces[picker].data
		? &s_skin_faces[picker] : NULL;
}

void tex_player_skin_picker_free(unsigned picker) {
	if(picker >= PLAYER_SKIN_PICKERS)
		return;
	int preview = player_skin_preview_slot(picker);
	if(!s_skin_faces[picker].data && !s_skin[preview].data)
		return;
	tex_init_pre();
	tex_gfx_clear(&s_skin_faces[picker]);
	tex_gfx_clear(&s_skin[preview]);
	skin_fence_end();
}

void tex_player_skin_take(int slot, int from) {
	if(slot < 0 || slot >= PLAYER_SKIN_SLOT_PREVIEW || from < PLAYER_SKIN_SLOT_PREVIEW
	   || from >= PLAYER_SKIN_SLOTS)
		return;
	tex_init_pre();
	tex_gfx_clear(&s_skin[slot]);
	s_skin[slot] = s_skin[from];
	s_skin[from] = (struct tex_gfx) {0};
	skin_fence_end();
}

void tex_player_skin_take_preview(int slot) {
	tex_player_skin_take(slot, PLAYER_SKIN_SLOT_PREVIEW);
}

/* pack-cache-0927: what the fresh load does between its load sites that is
   not a texture, replayed after a cache restore: the font metrics and the
   three vertical-wrap textures (both depend only on restored slots), and
   the generated live map surface. */
/* SEASONAL leaf lights: the tint mask of the atlas being cut. The atlas
 * module calls this sink during the cut, BEFORE it lights any oak cell
 * (tex_atlas_light_mask_sink): the mask is uploaded into s_cut_mask beside
 * the pair on screen. False = it could not be uploaded; the cut then carries
 * no oak lights and needs no mask, so the load goes on with plain oak leaves
 * (a cosmetic texture never fails a load). The plane is counted as
 * seasonal-held memory while it lives. */
static struct tex_gfx s_cut_mask;

static bool tex_leaf_light_mask_sink(uint8_t* mask, size_t mw, size_t mh) {
	if(s_cut_mask.data)
		tex_gfx_clear(&s_cut_mask);
	s_cut_mask = (struct tex_gfx) {0};
	const size_t bytes = mw * mh;
	seas_hold(bytes);
	/* tex_gfx_load owns the image from here, on success or failure */
	bool ok = tex_gfx_load(&s_cut_mask, mask, mw, mh, TEX_FMT_I8_PLANE, false);
	seas_drop(bytes);
	if(!ok)
		s_cut_mask = (struct tex_gfx) {0};
	return ok;
}

/* Replace the mask on screen by `cut` (NULL or zeroed = none). Called only
 * once the atlas it belongs to is installed (or gone), inside the reload's
 * GPU fence (tex_init_pre), so the old mask texture is no longer sampled. */
static void tex_leaf_light_mask_install(struct tex_gfx* cut) {
	gfx_tint_mask(NULL, NULL); /* before the old texture goes */
	if(texture_leaf_light_mask.data)
		tex_gfx_clear(&texture_leaf_light_mask);
	if(!cut || !cut->data)
		return;
	texture_leaf_light_mask = *cut;
	*cut = (struct tex_gfx) {0};
	gfx_tint_mask(&texture_leaf_light_mask, &texture_terrain);
}

static void tex_after_restore(void) {
	/* a restored (cached) atlas is never a seasonal one: no leaf light mask */
	free(tex_atlas_light_mask_take(NULL, NULL));
	tex_leaf_light_mask_install(NULL);
	s_seas_stats.leaf_mask_bytes = 0;
	if(texture_font.data && texture_font.width >= 16 && texture_font.height >= 16)
		gutil_reset_font(&texture_font);
	if(texture_rain.data)
		tex_gfx_wrap_mode(&texture_rain, true);
	if(texture_snow.data)
		tex_gfx_wrap_mode(&texture_snow, true);
	tex_map_live_init();
	if(texture_water.data)
		tex_gfx_wrap_mode(&texture_water, true);
}

/* ---- DESIGN-BUILD 11-22: the pack's own menu look (texture.h) ------------- */
static bool tex_sheet_sampled(const struct tex_gfx* t) {
	bool ok = t->data && t->width >= 256 && t->width == t->height
		&& t->width % 256 == 0;
#ifdef PLATFORM_WII
	/* tex_gfx_lookup decodes RGB5A3 / I8 / IA4 only; the GUI sheets are
	 * RGB5A3 (TEX_LOAD_FILE ... TEX_FMT_RGBA16). */
	ok = ok && t->fmt == TEX_FMT_RGBA16;
#endif
	return ok;
}

void tex_menu_material_refresh(void) {
	uint8_t rgba[MENU_MATERIAL_SAMPLES][4];
	bool valid[MENU_MATERIAL_SAMPLES];
	memset(rgba, 0, sizeof(rgba));
	memset(valid, 0, sizeof(valid));
	struct tex_gfx* t = &texture_gui_crafting;
	if(tex_sheet_sampled(t)) {
		int scale = (int)(t->width / 256);
		for(int f = 0; f < MENU_MATERIAL_SAMPLES; f++) {
			tex_gfx_lookup(t, menu_material_sample_at[f][0] * scale,
						   menu_material_sample_at[f][1] * scale, rgba[f]);
			valid[f] = true;
		}
	}
	struct menu_material m;
	menu_material_from_samples(rgba, valid, &m);
	menu_material_set(&m);
}

/* Alpha at or above this counts as outline art (RGB5A3 keeps 3 alpha bits:
 * 96 is its level 3 of 7). */
#define TEX_ARMOUR_ALPHA_MIN 96
bool tex_armour_strip_cut(const uint8_t* rgba, size_t width, size_t height,
						  uint8_t* out) {
	if(!rgba || width < 256 || width != height || width % 256 != 0)
		return false;
	size_t scale = width / 256;
	bool art = false;
	for(size_t y = 0; y < TEX_ARMOUR_STRIP_H; y++)
		for(size_t x = 0; x < TEX_ARMOUR_STRIP_W; x++) {
			const uint8_t* p
				= rgba + ((y * scale) * width + (240 + x) * scale) * 4;
			art = art || p[3] >= TEX_ARMOUR_ALPHA_MIN;
			if(out)
				memcpy(out + (y * TEX_ARMOUR_STRIP_W + x) * 4, p, 4);
		}
	return art;
}

/* ARMOUR-PEAK: the bundled outlines are read from their own 16 x 64 sheet
 * (gui/armour-outlines.png, the four items.png cells again; the generator
 * cuts it from the items sheet and tests pin the two equal). Decoding the
 * whole 256 x 256 items.png for these 1,024 texels held more than 600 KB for
 * a moment; this holds a few KB (tests/test_armour_outline_peak.c).
 * True = the file is a readable PNG no larger than the strip: this root
 * decides. *rgba = its texels (the caller owns them) when it is exactly
 * 16 x 64 and holds outline art, else NULL. False = no such file here. */
bool tex_armour_strip_load(const char* strip_png, uint8_t** rgba) {
	*rgba = NULL;
	size_t w = 0, h = 0;
	enum tex_png_decode_status status;
	uint8_t* img = tex_png_decode32_bounded(strip_png, TEX_ARMOUR_STRIP_W,
											 TEX_ARMOUR_STRIP_H, &w, &h, &status);
	if(!img)
		return false;
	bool art = false;
	if(w == TEX_ARMOUR_STRIP_W && h == TEX_ARMOUR_STRIP_H)
		for(size_t k = 0; k < TEX_ARMOUR_STRIP_W * TEX_ARMOUR_STRIP_H; k++)
			art = art || img[k * 4 + 3] >= TEX_ARMOUR_ALPHA_MIN;
	if(art)
		*rgba = img;
	else
		free(img);
	return true;
}

/* The fallback strip: its own small texture (16x64 RGB5A3, 2 KB), outside
 * the pack-cache slot set -- it is rebuilt here after every load, cached or
 * not, and only exists while the active pack has no outline art. */
static struct tex_gfx texture_armour_strip;
static bool tex_pack_is_default(void); /* defined with tex_selected_pack */
void tex_armour_outline_refresh(void) {
	menu_armour_outline_set_strip(NULL);
	if(texture_armour_strip.data)
		tex_gfx_clear(&texture_armour_strip);
	struct tex_gfx* items = &texture_items;
	if(!tex_sheet_sampled(items))
		return;
	size_t scale = items->width / 256;
	for(size_t y = 0; y < TEX_ARMOUR_STRIP_H; y++)
		for(size_t x = 0; x < TEX_ARMOUR_STRIP_W; x++) {
			uint8_t px[4];
			tex_gfx_lookup(items, (int)((240 + x) * scale), (int)(y * scale),
						   px);
			if(px[3] >= TEX_ARMOUR_ALPHA_MIN)
				return; /* the pack has its own outlines */
		}
	/* The bundled pack IS the active pack: nothing else to fall back to. */
	if(tex_pack_is_default())
		return;
	const char* roots[2];
	size_t count = tex_bundled_roots(roots, 2);
	for(size_t k = 0; k < count; k++) {
		tex_load_service();
		string_t tmp;
		string_init_printf(tmp, "%s/gui/armour-outlines.png", roots[k]);
		uint8_t* strip = NULL;
		bool found = tex_armour_strip_load(string_get_cstr(tmp), &strip);
		string_clear(tmp);
		tex_load_service();
		if(!found)
			continue;
		/* tex_gfx_load owns `strip` from here (it frees it on failure). */
		if(strip && tex_gfx_load(&texture_armour_strip, strip,
								 TEX_ARMOUR_STRIP_W, TEX_ARMOUR_STRIP_H,
								 TEX_FMT_RGBA16, false))
			menu_armour_outline_set_strip(&texture_armour_strip);
		return; /* the first bundled root that has the sheet decides */
	}
}

bool tex_init() {
	if(s_servicing) return false;
	s_ready = TEX_LOADING;
	s_failure = "";
	s_bg_lost[0] = s_bg_lost[1] = false;
	/* SEASONAL-CODE: read the season once per pack load (boot included),
	 * before the pack cache is keyed -- never per frame. */
	tex_seasonal_refresh();
	tex_load_service();
	tex_init_pre();
	/* SEASONAL-EASTER-LOGOS: the previous logo frames are freed first,
	 * inside the fence (the frame in flight may still sample them). */
	tex_title_logo_frames_drop();
	bool loaded_ok = true;
	/* pack-cache-0927: OFF (the default) = tex_cache_try_restore returns
	   false without touching anything and tex_cache_after_load returns at
	   once -- the fresh load below is the whole of it, as before. */
	if(tex_cache_try_restore()) {
		tex_after_restore();
	} else {
		loaded_ok = tex_load_pack();
		tex_cache_after_load(loaded_ok);
	}
	tex_menu_material_refresh();
	tex_armour_outline_refresh();

	size_t fog_size = 128;
	uint8_t* fog = malloc(fog_size * fog_size * 4);
	if(fog) { // skip the fog texture on OOM rather than gen_texture_fog() writing through NULL
		gen_texture_fog(fog, fog_size);
		if(!tex_gfx_load(
			   &texture_fog, fog, fog_size, fog_size, TEX_FMT_I8, true))
			loaded_ok = false;
	} else
		loaded_ok = false;

	// Beta TextureWaterFX: prime the animated water tile now that the block atlas
	// (and the captured water slot) exist. Re-runs on pack reload (tex_init re-entry).
	//
	// Gated to match its tick partner (main.c: `#ifndef GFX_FANCY_LIQUIDS
	// water_fx_anim_tick();`). Under fancy liquids -- which the shipping Wii
	// build defines -- water renders from anim.png, so this terrain-atlas tile is
	// never sampled: priming it was pure dead work AND it left that atlas cell's
	// LOD0 out of sync with LOD1-3 of the mip chain (the subimage writes LOD0
	// only). The tick half was gated in f3e3911; the init half was missed.
#ifndef GFX_FANCY_LIQUIDS
	water_fx_anim_init();
#endif

	// Beta TextureCompassFX/TextureWatchFX: capture the static compass/clock icon
	// cells (and the optional dial ring) now that texture_items/texture_dial exist.
	// Unconditional (unlike the liquids gate above -- items.png always samples this
	// atlas, GFX_FANCY_LIQUIDS or not); the per-tick update itself stays behind the
	// "gfx.item_needle_anim" config gate (main.c), so capturing here costs nothing
	// when the toggle is off. Re-runs on pack reload like every capture above.
	item_needle_fx_init();
	loaded_ok = portal_fx_anim_init() && loaded_ok;
	loaded_ok = dynamic_fx_anim_init() && loaded_ok;

	// Some backends keep fixed texture-map bindings outside normal draw calls.
	// Reload those only after every replacement object is fully initialized.
	if(texture_fog.data)
		tex_init_post();

	// These are not optional: terrain and fog are persistent GX bindings, while
	// font and clouds are read on the CPU and require non-zero dimensions.
	loaded_ok = loaded_ok && texture_terrain.data && texture_font.data
		&& texture_font.width >= 16
		&& texture_font.height >= 16 && texture_clouds.data && texture_fog.data;
	/* SKINS: the saved choices, once per boot (a pack reload keeps them). */
	static bool skins_loaded;
	for(unsigned p = 0; !skins_loaded && p < 2; p++) {
		const char* file = config_read_string(&gstate.config_user,
											  player_skin_config_key(p), "");
		if(file && file[0])
			tex_player_skin_load((int)p, file);
	}
	skins_loaded = true;
	tex_load_service();
	s_ready = loaded_ok ? TEX_READY : TEX_FAILED;
	if(!loaded_ok && !s_failure[0])
		s_failure = "Required texture missing, invalid or upload failed.";
	return loaded_ok;
}

/* [Beta TexturePortalFX constructor/onTick; RenderEngine.registerTextureFX
 * and updateDynamicTextures]. Vanilla overrides the pack's placeholder,
 * unconditionally. Keep the frame clock independent of the legacy strip's
 * 8.75 Hz UV scroll and of per-world clocks (split viewports share the FX).
 * One 18x18 cell, including its gutters, is uploaded only when sampled with
 * a different frame. No allocation/generation on tick or render paths. */
/* One strict-MEM2 allocation owns the portal frames followed by the live
 * states/control block. Reuse the existing portal pointer so even the new
 * bookkeeping adds zero MEM1 .bss (the two blocks share a client lifetime). */
struct dynamic_texture_runtime {
	struct dynamic_texture_fx fx;
	uint8_t* patch;
	size_t capacity;
	bool uploaded, ready;
};
static uint8_t* s_portal_frames;
static unsigned s_portal_frame = 1; // registerTextureFX calls onTick once
static uint8_t s_portal_uploaded[28];
static uint8_t* s_portal_patch;
static size_t s_portal_patch_capacity;

static struct dynamic_texture_runtime* dynamic_texture_runtime(void) {
	return s_portal_frames ?
		(struct dynamic_texture_runtime*)(s_portal_frames
										  + PORTAL_FX_FRAMES
											  * PORTAL_FX_BYTES) :
		NULL;
}
bool portal_fx_anim_init(void) {
	memset(s_portal_uploaded, 255, sizeof(s_portal_uploaded));
	mem2_free(s_portal_patch);
	s_portal_patch = NULL;
	s_portal_patch_capacity = 0;
	if(!s_portal_frames) {
		uint8_t* frames = mem2_alloc_strict_tagged(PORTAL_FX_FRAMES * PORTAL_FX_BYTES
			+ sizeof(struct dynamic_texture_runtime), MEM2_T_FX);
		if(!frames) return false;
		if(!portal_fx_generate(frames)) {
			mem2_free(frames);
			return false;
		}
		memset(frames + PORTAL_FX_FRAMES * PORTAL_FX_BYTES, 0,
			   sizeof(struct dynamic_texture_runtime));
		s_portal_frames = frames;
	}
	if(!texture_anim.data) return true;
	/* Decode already bounds dimensions to 1024. Use the same pixel-centre
	 * mapping as the fire strips for non-256 packs, including rectangular
	 * sheets; +2 is gutter origin, +3 is the 16-texel content origin. */
	size_t w = (18 * texture_anim.width + 255) / 256 + 1;
	size_t h = (18 * texture_anim.height + 255) / 256 + 1;
	s_portal_patch_capacity = w * h * 4;
	s_portal_patch = mem2_alloc_strict_tagged(s_portal_patch_capacity, MEM2_T_FX);
	return s_portal_patch != NULL;
}

void portal_fx_anim_tick(void) {
	s_portal_frame = (s_portal_frame + 1) & 31;
}

void portal_fx_anim_prepare(unsigned strip) {
	if(strip >= 28 || !s_portal_patch || !texture_anim.data
	   || s_portal_uploaded[strip] == s_portal_frame)
		return;
	size_t u = (strip / 14) * 126 + 2;
	size_t v = (strip % 14) * 18 + 2;
	size_t x0 = flame_fx_anim_px_from(u, texture_anim.width);
	size_t y0 = flame_fx_anim_px_from(v, texture_anim.height);
	size_t x1 = flame_fx_anim_px_from(u + 18, texture_anim.width);
	size_t y1 = flame_fx_anim_px_from(v + 18, texture_anim.height);
	size_t w = x1 - x0, h = y1 - y0;
	if(!w || !h || w * h * 4 > s_portal_patch_capacity) return;
	const uint8_t* frame = s_portal_frames + s_portal_frame * PORTAL_FX_BYTES;
	for(size_t y = 0; y < h; y++) {
		int sy = (int)(((y0 + y) * 2 + 1) * 128 / texture_anim.height)
			- (int)v - 1;
		if(sy < 0) sy = 0;
		if(sy > 15) sy = 15;
		for(size_t x = 0; x < w; x++) {
			int sx = (int)(((x0 + x) * 2 + 1) * 128 / texture_anim.width)
				- (int)u - 1;
			if(sx < 0) sx = 0;
			if(sx > 15) sx = 15;
			memcpy(s_portal_patch + (y * w + x) * 4,
				frame + (sy * 16 + sx) * 4, 4);
		}
	}
	tex_gfx_subimage(&texture_anim, (int)x0, (int)y0, (int)w, (int)h,
		s_portal_patch);
	s_portal_uploaded[strip] = (uint8_t)s_portal_frame;
}

/* Beta RenderEngine: independent live simulations and scale-aware upload
 * scratch in strict MEM2. No MEM1 arrays/metadata or tick/draw allocation. */
bool dynamic_fx_anim_init(void) {
	if(!s_portal_frames && !portal_fx_anim_init())
		return false;
	struct dynamic_texture_runtime* rt = dynamic_texture_runtime();
	rt->uploaded = false;
	mem2_free(rt->patch);
	rt->patch = NULL;
	rt->capacity = 0;
	if(!rt->ready) {
		dynamic_texture_fx_init(&rt->fx, 100);
		rt->ready = true;
	}
	if(!texture_anim.data)
		return true;
	size_t w = (18 * texture_anim.width + 255) / 256 + 1;
	size_t h = (18 * texture_anim.height + 255) / 256 + 1;
	rt->capacity = w * h * 4;
	rt->patch = mem2_alloc_strict_tagged(rt->capacity, CARVE_TEXTURE);
	return rt->patch != NULL;
}

void dynamic_fx_anim_tick(void) {
	struct dynamic_texture_runtime* rt = dynamic_texture_runtime();
	if(!rt || !rt->ready)
		return;
	dynamic_texture_fx_tick(&rt->fx);
	rt->uploaded = false;
}

void dynamic_fx_anim_prepare(void) {
	struct dynamic_texture_runtime* rt = dynamic_texture_runtime();
	if(!rt || !rt->ready)
		return;
	if(rt->uploaded || !rt->patch || !texture_anim.data)
		return;
	/* Fixed cells replace the wall-clock strip scroll. Column9 was lava's
	 * second strip bank and is now the independent flowing-lava cell. Ice
	 * remains at col4; portal owns col0. */
	static const unsigned columns[DYNAMIC_TEXTURE_COUNT] = {2, 1, 5, 9, 3, 6};
	for(unsigned k = 0; k < DYNAMIC_TEXTURE_COUNT; k++) {
		size_t u = columns[k] * 18 + 2, v = 2;
		size_t x0 = flame_fx_anim_px_from(u, texture_anim.width);
		size_t y0 = flame_fx_anim_px_from(v, texture_anim.height);
		size_t x1 = flame_fx_anim_px_from(u + 18, texture_anim.width);
		size_t y1 = flame_fx_anim_px_from(v + 18, texture_anim.height);
		size_t w = x1 - x0, h = y1 - y0;
		if(!w || !h || w * h * 4 > rt->capacity)
			continue;
		const uint8_t* frame = rt->fx.rgba[k];
		for(size_t y = 0; y < h; y++) {
			int sy = (int)(((y0 + y) * 2 + 1) * 128 / texture_anim.height)
				- (int)v - 1;
			if(sy < 0)
				sy = 0;
			if(sy > 15)
				sy = 15;
			for(size_t x = 0; x < w; x++) {
				int sx = (int)(((x0 + x) * 2 + 1) * 128 / texture_anim.width)
					- (int)u - 1;
				if(sx < 0)
					sx = 0;
				if(sx > 15)
					sx = 15;
				memcpy(rt->patch + (y * w + x) * 4, frame + (sy * 16 + sx) * 4,
					   4);
			}
		}
		tex_gfx_subimage(&texture_anim, (int)x0, (int)y0, (int)w, (int)h,
						 rt->patch);
	}
	rt->uploaded = true;
}
// --- Beta 1.7.3 TextureWaterFX animated still-water (graphics/water_fx.*) ---
// One ripple-field sim feeding the captured terrain-atlas water slot in place each
// 20Hz client tick. Render-layer only; NO allocation on the tick path (the upload
// writes into the already-sized atlas buffer), so it can't touch the MEM2 free-list.
static struct water_fx s_water_fx;
static bool s_water_fx_ready = false;

void water_fx_anim_init(void) {
	// Fixed seed: water FX is render-layer / non-parity, so a stable seed just keeps
	// boots reproducible. Drive it only when the live slot was captured AND the atlas
	// tile is the 16x16 the FX produces (HD packs: skip -> water keeps its static tile).
	water_fx_init(&s_water_fx, 0x9E3779B9u);
	s_water_fx_ready = (g_water_atlas_x >= 0 && g_water_atlas_y >= 0
						&& g_water_atlas_tile == WATER_FX_DIM && texture_terrain.data);
	if(s_water_fx_ready) {
		water_fx_tick(&s_water_fx); // prime so the first frame isn't the flat tile
		tex_gfx_subimage(&texture_terrain, g_water_atlas_x, g_water_atlas_y,
						 WATER_FX_DIM, WATER_FX_DIM, water_fx_pixels(&s_water_fx));
	}
}

void water_fx_anim_tick(void) {
	if(!s_water_fx_ready)
		return;
	water_fx_tick(&s_water_fx);
	tex_gfx_subimage(&texture_terrain, g_water_atlas_x, g_water_atlas_y, WATER_FX_DIM,
					 WATER_FX_DIM, water_fx_pixels(&s_water_fx));
}

// --- Beta 1.7.3 TextureCompassFX / TextureWatchFX item-needle FX -----------
// (graphics/compass_fx.*, graphics/watch_fx.*). Two 16x16 sub-uploads into the
// already-resident item atlas, once per 20Hz client tick, gated end-to-end by
// the "gfx.item_needle_anim" config toggle (default ON on PC and Wii;
// opt out with gfx.item_needle_anim=0).
//
// items.png is loaded as a PLAIN (non-atlas) 256x256, 16px-cell texture (the
// TEX_LOAD_FILE call above, no tex_gfx_load_atlas margin/grid remap) --
// render_item_flat already reads it the same direct way (`s = texture_x*16;
// t = texture_y*16;`), so the compass/clock cell origins below are exactly
// Beta's iconCoord * 16 [740c583: Item.java `compass.setIconCoord(6,3)`,
// `pocketSundial.setIconCoord(6,4)`; also cited at item_types.h's ITEM_COMPASS/
// ITEM_CLOCK]. A non-vanilla (HD, non-16px-grid) items.png cannot be safely
// indexed this way, so init() below refuses to arm unless the atlas is exactly
// the vanilla 256x256 layout -- the same "only the FX's own tile size" guard
// water_fx_anim_init applies to the terrain atlas.
#define ITEM_NEEDLE_ATLAS_DIM 256 // vanilla items.png: 16x16 cells of 16px
#define ITEM_NEEDLE_COMPASS_TX 6
#define ITEM_NEEDLE_COMPASS_TY 3
#define ITEM_NEEDLE_CLOCK_TX 6
#define ITEM_NEEDLE_CLOCK_TY 4

// ci-1101/31: one spring state PER local player (Beta has one client, one
// player; split screen has two of each). Index = viewport = slot in
// gstate.players. Viewport 0 keeps the pre-existing atlas-cell upload; viewport
// 1 composites into the private pair below (see texture.h).
static struct compass_fx_state s_compass_fx_state[CLIENT_LOCAL_PLAYERS];
static struct watch_fx_state s_watch_fx_state[CLIENT_LOCAL_PLAYERS];
static uint8_t s_compass_fx_base[COMPASS_FX_BYTES];
static uint8_t s_watch_fx_base[WATCH_FX_BYTES];
static uint8_t s_watch_fx_dial[WATCH_FX_BYTES];
static bool s_item_needle_ready = false;      // compass+clock cells captured
static bool s_item_needle_dial_ready = false; // + a real dial.png loaded
// Viewport 1's private 16x16 compass / clock surfaces (1 KB RGBA8 each on PC,
// 512 B RGB5A3 on Wii), created at init as copies of the static cells, so a
// disabled FX or a not-yet-ticked frame shows exactly the atlas icon.
static struct tex_gfx s_needle_split_compass;
static struct tex_gfx s_needle_split_clock;
static bool s_needle_split_ready = false;   // both surfaces created
static bool s_needle_split_written = false; // an enabled tick wrote viewport 1

static void item_needle_capture_cell(struct tex_gfx* tex, int cell_x,
									 int cell_y, uint8_t* out /* *_BYTES */) {
	for(int y = 0; y < 16; y++) {
		for(int x = 0; x < 16; x++) {
			tex_gfx_lookup(tex, cell_x * 16 + x, cell_y * 16 + y,
						  out + (y * 16 + x) * 4);
		}
	}
}

// Same ownership rule as tex_map_live_init: tex_gfx_load TAKES `copy` on every
// path (Wii frees it after the RGB5A3 convert, PC keeps it as the CPU mirror),
// and a reload replaces the previous surface itself (both backends free the
// old storage inside tex_gfx_load). Never free `copy` here.
static bool item_needle_split_create(struct tex_gfx* tex,
									 const uint8_t* base /* 16x16 RGBA8 */) {
	uint8_t* copy = malloc(COMPASS_FX_BYTES);
	if(!copy)
		return false;
	memcpy(copy, base, COMPASS_FX_BYTES);
#ifdef PLATFORM_WII
	return tex_gfx_load(tex, copy, 16, 16, TEX_FMT_RGBA16, false);
#else
	return tex_gfx_load(tex, copy, 16, 16, TEX_FMT_RGBA32, false);
#endif
}

void item_needle_fx_init(void) {
	s_item_needle_ready = false;
	s_item_needle_dial_ready = false;
	s_needle_split_ready = false;
	s_needle_split_written = false;

	if(!texture_items.data || texture_items.width != ITEM_NEEDLE_ATLAS_DIM
	   || texture_items.height != ITEM_NEEDLE_ATLAS_DIM)
		return; // non-vanilla atlas layout: keep the static icons, no crash.

	for(unsigned v = 0; v < CLIENT_LOCAL_PLAYERS; v++) {
		compass_fx_state_init(&s_compass_fx_state[v]);
		watch_fx_state_init(&s_watch_fx_state[v]);
	}
	item_needle_capture_cell(&texture_items, ITEM_NEEDLE_COMPASS_TX,
							 ITEM_NEEDLE_COMPASS_TY, s_compass_fx_base);
	item_needle_capture_cell(&texture_items, ITEM_NEEDLE_CLOCK_TX,
							 ITEM_NEEDLE_CLOCK_TY, s_watch_fx_base);
	s_item_needle_ready = true;

	if(texture_dial.data && texture_dial.width == WATCH_FX_DIM
	   && texture_dial.height == WATCH_FX_DIM) {
		item_needle_capture_cell(&texture_dial, 0, 0, s_watch_fx_dial);
		s_item_needle_dial_ready = true;
	}

	// ci-1101/31: viewport 1's private surfaces. A failed create (OOM) leaves
	// the split path off: viewport 1 then samples the atlas cell (player 1's
	// needle), the pre-fix behaviour, never a zeroed texture.
	s_needle_split_ready
		= item_needle_split_create(&s_needle_split_compass, s_compass_fx_base)
		&& item_needle_split_create(&s_needle_split_clock, s_watch_fx_base);
}

struct tex_gfx* item_needle_fx_split_texture(unsigned viewport, bool clock) {
	if(viewport == 0 || viewport >= CLIENT_LOCAL_PLAYERS)
		return NULL;
	if(!s_item_needle_ready || !s_needle_split_ready || !s_needle_split_written)
		return NULL;
	return clock ? &s_needle_split_clock : &s_needle_split_compass;
}

// One player's view of the needle inputs Beta reads from `mc`: whether a
// world+player exist, the dimension and the celestial angle. Viewport 0 reads
// exactly what the pre-split code read (gstate.world.dimension,
// daytime_get_time()); viewport 1 reads
// ITS view's world (split-dims: the guest may be in another dimension with
// its own clock -- flag OFF, clin_world_view_enter hands back gstate's).
struct item_needle_view {
	bool has_target;
	bool is_nether;
	double celestial_angle; // valid when has_target
	const struct entity* player;
};

static double item_needle_celestial(float raw_ticks) {
	// [740c583: World.getCelestialAngle(1.0F)] -- the same wrapped day
	// fraction main.c already derives for the sky renderer, via the
	// shared daytime_celestial_angle() helper (daytime.h/.c).
	float wrapped = fmodf(raw_ticks, (float)DAY_LENGTH_TICKS);
	if(wrapped < 0.0F)
		wrapped += (float)DAY_LENGTH_TICKS;
	return (double)daytime_celestial_angle(wrapped / (float)DAY_LENGTH_TICKS);
}

static void item_needle_view_of(unsigned viewport,
								struct item_needle_view* out) {
	memset(out, 0, sizeof(*out));
	// has_target mirrors Beta's `mc.theWorld != null && mc.thePlayer != null`;
	// game_state_client_entities_active is this engine's equivalent "world is
	// actually loaded and playable" gate (game_state.h).
	out->player = gstate.players[viewport].local_player;
	out->has_target
		= game_state_client_entities_active(&gstate) && out->player != NULL;
	struct clin_view_world scope;
	if(clin_world_view_enter(viewport, &scope)) {
		out->is_nether = scope.dimension == WORLD_DIM_NETHER;
		// R7: the SAME units as daytime_get_time()'s fractional tick
		// expression over this view's clock (clin_frame_daytime returns a
		// day FRACTION, which item_needle_celestial would wrap /24000 again).
		if(out->has_target)
			out->celestial_angle = item_needle_celestial(
				daytime_render_ticks(scope.clock.world_time,
					time_diff_s(scope.clock.world_time_start, time_get())
						* 1000.0F / DAY_TICK_MS));
		clin_world_view_leave(&scope);
	} else {
		out->is_nether = gstate.world.dimension == WORLD_DIM_NETHER;
		if(out->has_target)
			out->celestial_angle = item_needle_celestial(daytime_get_time());
	}
}

static void item_needle_fx_tick_view(unsigned viewport,
									 const struct item_needle_view* view,
									 struct tex_gfx* compass_out, int compass_x,
									 int compass_y, struct tex_gfx* clock_out,
									 int clock_x, int clock_y) {
	bool has_target = view->has_target;
	bool is_nether = view->is_nether;
	// Caller-drawn RNG for the (rare, cosmetic-only) nether spin branch -- see
	// compass_fx.h/watch_fx.h's two-RNG-rule header comment. rand() is already
	// used elsewhere in this codebase for non-parity client-only cosmetics.
	// Drawn per player, so each nether compass spins on its own.
	double nether_rand01
		= is_nether ? (double)rand() / ((double)RAND_MAX + 1.0) : 0.0;

	double spawn_x = 0.0, spawn_z = 0.0, player_x = 0.0, player_z = 0.0;
	double player_yaw_rad = 0.0;
	if(has_target) {
		spawn_x = (double)gstate.world_spawn_x;
		spawn_z = (double)gstate.world_spawn_z;
		player_x = (double)view->player->pos[0];
		player_z = (double)view->player->pos[2];
		// [740c583: EntityPlayer.rotationYaw]. local_player->orient[0] is
		// ALREADY rotationYaw*PI/180 in Beta's own atan2(dz,dx) convention (see
		// compass_fx.h's header comment + entity_boat.c's turn-toward-motion
		// citation) -- no extra scale/offset needed here.
		player_yaw_rad = (double)view->player->orient[0];
	}

	uint8_t compass_frame[COMPASS_FX_BYTES];
	compass_fx_tick(&s_compass_fx_state[viewport], s_compass_fx_base,
					has_target, is_nether, nether_rand01, spawn_x, spawn_z,
					player_x, player_z, player_yaw_rad, compass_frame);
	tex_gfx_subimage(compass_out, compass_x, compass_y, COMPASS_FX_DIM,
					 COMPASS_FX_DIM, compass_frame);

	// Clock: skip entirely (no sim, no upload) until a real dial.png exists --
	// there is nothing to redraw over the static icon otherwise (watch_fx_tick
	// would just re-upload an unchanged copy every tick for free, which is the
	// "bounded, only when it can change anything" discipline this FX is gated
	// on in the first place).
	if(s_item_needle_dial_ready) {
		uint8_t clock_frame[WATCH_FX_BYTES];
		watch_fx_tick(&s_watch_fx_state[viewport], s_watch_fx_base,
					  s_watch_fx_dial, has_target, is_nether, nether_rand01,
					  view->celestial_angle, clock_frame);
		tex_gfx_subimage(clock_out, clock_x, clock_y, WATCH_FX_DIM,
						 WATCH_FX_DIM, clock_frame);
	}
}

void item_needle_fx_tick(bool enabled) {
	if(!enabled || !s_item_needle_ready)
		return;

	// Viewport 0: the atlas cells, exactly as before this FX went per player.
	struct item_needle_view view;
	item_needle_view_of(0, &view);
	item_needle_fx_tick_view(0, &view, &texture_items,
							 ITEM_NEEDLE_COMPASS_TX * 16,
							 ITEM_NEEDLE_COMPASS_TY * 16, &texture_items,
							 ITEM_NEEDLE_CLOCK_TX * 16,
							 ITEM_NEEDLE_CLOCK_TY * 16);

	// Viewport 1 (split partner): its own spring, its own surfaces. Only
	// while that player has a body -- single player never touches them and
	// never draws the extra rand() for a nether P2.
	if(!s_needle_split_ready || !gstate.players[1].local_player) {
		s_needle_split_written = false;
		return;
	}
	item_needle_view_of(1, &view);
	item_needle_fx_tick_view(1, &view, &s_needle_split_compass, 0, 0,
							 &s_needle_split_clock, 0, 0);
	s_needle_split_written = true;
}

// Default (bundled) texture pack. A selected pack only needs to override the
// files it ships; everything it omits falls back to here.
#define TEX_DEFAULT_PACK "assets"

/* pack-cache-0927: NULL except while a cache-on miss is being recorded. */
static tex_read_observer_fn s_read_observer;

void tex_set_read_observer(tex_read_observer_fn fn) {
	s_read_observer = fn;
}

const char* tex_root_for_tag(int root_tag) {
	if(root_tag == 0)
		return config_read_path(&gstate.config_user, "paths.texturepack",
								TEX_DEFAULT_PACK);
#ifdef PLATFORM_WII
	if(root_tag == 2)
		return storage_file(STORAGE_ASSETS);
#endif
	return TEX_DEFAULT_PACK;
}

enum tex_read_kind {
	TEX_READ_ANY,
	TEX_READ_GFX,
	TEX_READ_ATLAS,
};

static bool tex_source_dimensions_valid(enum tex_read_kind kind,
										unsigned width, unsigned height,
										enum tex_format type) {
	if(!tex_image_dimensions_valid(width, height))
		return false;
	if(kind == TEX_READ_ANY)
		return true;
	if(!tex_gfx_dimensions_valid(width, height, type))
		return false;
	return kind != TEX_READ_ATLAS
		|| (width == height && width >= 16 && (width % 16) == 0);
}

/* Original title branding is optional and bundled-only, like the shared art.
 * The three controller-art sheets: bundled-only (selected-root assets/ on Wii). They
 * stay on the loader list (the macro call sites) so every tool keeps an
 * explicit policy for them; the Pack Helper's conversion_map marks each one
 * "bundled_only", required false, so no pack is asked to ship or generate
 * them, and a pack copy is ignored here. */
/* The Wii hand is shared across packs; font/default.png remains pack-first.
 * The cache key includes this policy for every slot, invalidating old arrows. */
static const char* const tex_bundled_only_files[] = {
	"pointer.png",
	"gui/title-logo.png",
	"controls.png",
	"gui/approved-controls.png",
	"gui/controller-pictures.png",
};

bool tex_bundled_only(const char* filename) {
	for(size_t k = 0; filename && k < sizeof(tex_bundled_only_files)
			/ sizeof(tex_bundled_only_files[0]); k++)
		if(strcmp(filename, tex_bundled_only_files[k]) == 0)
			return true;
	return false;
}

/* Bundled Wii assets live only in the selected ReCrafted app home.
 * Try that immutable absolute path first, then the relative "assets" name.
 * The relative name supports shared texture-loading calls; Wii startup
 * establishes the same canonical app CWD before loading config or textures.
 * Both forms therefore address the selected application's bundled files.
 * Shared-root assets and launcher CWD are never fallback data locations.
 * PC retains its one relative bundled root.
 * Boot credits (main.c) use this same list. */
size_t tex_bundled_roots_for(bool wii, const char** roots, size_t max) {
	const char* const wii_roots[]
		= {storage_file(STORAGE_ASSETS), TEX_DEFAULT_PACK};
	static const char* const pc_roots[] = {TEX_DEFAULT_PACK};
	const char* const* src = wii ? wii_roots : pc_roots;
	size_t n = wii ? sizeof(wii_roots) / sizeof(wii_roots[0])
				   : sizeof(pc_roots) / sizeof(pc_roots[0]);
	if(n > max)
		n = max;
	for(size_t k = 0; k < n; k++)
		roots[k] = src[k];
	return n;
}

size_t tex_bundled_roots(const char** roots, size_t max) {
#ifdef PLATFORM_WII
	return tex_bundled_roots_for(true, roots, max);
#else
	return tex_bundled_roots_for(false, roots, max);
#endif
}

/* ---- Raw-jar packs (tex_beta_compose.h). Every probe and read is reported
 * to the pack-cache observer so a cached load is invalidated when the player
 * adds, removes or edits any file the decision looked at. ---- */
static const char* tex_selected_pack(void) {
	return config_read_path(&gstate.config_user, "paths.texturepack",
							TEX_DEFAULT_PACK);
}
static bool tex_pack_is_default(void) {
	return strcmp(tex_selected_pack(), TEX_DEFAULT_PACK) == 0;
}

static bool tex_raw_jar_pack_has(const char* filename) {
	if(s_read_observer)
		s_read_observer(0, filename);
	return tex_beta_file_exists(tex_selected_pack(), filename);
}

static bool tex_raw_jar_pack(void) {
	const char* pack = tex_selected_pack();
	if(strcmp(pack, TEX_DEFAULT_PACK) == 0)
		return false;
	if(s_read_observer) {
		s_read_observer(0, "gui/container.png");
		s_read_observer(0, "gui/chest.png");
	}
	bool raw = tex_beta_raw_jar_layout(pack);
	if(raw)
		fprintf(stderr, "[texture] %s is an unconverted Beta jar layout: "
				"chest <- gui/container.png, gui_2.png/anim.png composed "
				"at load (Pack Helper transforms)\n", pack);
	return raw;
}

/* anim: beta-base anim.png + pack terrain.png ice; else gui_2: bundled
 * gui_2.png + pack gui/gui.png + gui/icons.png. Caller owns the 256x256
 * RGBA result; NULL (already logged) means use the bundled sheet. */
static uint8_t* tex_raw_jar_compose(bool anim) {
	const char* pack = tex_selected_pack();
	if(s_read_observer) {
		if(anim) {
			s_read_observer(0, "terrain.png");
			s_read_observer(1, TEX_BETA_BASE_ANIM);
		} else {
			s_read_observer(0, "gui/gui.png");
			s_read_observer(0, "gui/icons.png");
			s_read_observer(1, "gui_2.png");
		}
	}
	uint8_t* out;
	if(anim) {
		out = tex_beta_compose_anim(pack, TEX_DEFAULT_PACK "/" TEX_BETA_BASE_ANIM,
									tex_load_service);
	} else {
		out = tex_beta_compose_gui2(pack, TEX_DEFAULT_PACK, tex_load_service);
	}
	fprintf(stderr, "[texture] raw-jar %s %s\n", anim ? "anim.png" : "gui_2.png",
			out ? "composed" : "NOT composed; bundled sheet used");
	return out;
}

/* ci-1101/62: a pack's gui/gui.png that carries no button art (Isabella II
 * ships only the hotbar + crosshair) drew every menu button as a flat grey
 * box. Beta's button strips (y=46..106, 200 wide: disabled/idle/hover) are
 * pasted from the bundled sheet when the pack's cells are fully transparent.
 * Only a fully transparent block triggers it; a pack that draws any texel
 * there keeps its own art. Scale-aware (square sheet, w/256 px per unit). */
static void tex_gui_buttons_fallback(uint8_t* img, size_t w, size_t h,
									 const char* bundled_root) {
	if(!img || w < 256 || w != h || w % 256 != 0)
		return;
	size_t sc = w / 256, x1 = 200 * sc, y0 = 46 * sc, y1 = 106 * sc;
	for(size_t y = y0; y < y1; y++)
		for(size_t x = 0; x < x1; x++)
			if(img[(y * w + x) * 4 + 3])
				return;
	string_t tmp;
	string_init_printf(tmp, "%s/gui/gui.png", bundled_root);
	size_t bw = 0, bh = 0;
	enum tex_png_decode_status st;
	uint8_t* def = tex_png_decode32_bounded(string_get_cstr(tmp), 1024, 1024,
											&bw, &bh, &st);
	string_clear(tmp);
	if(def && bw == w && bh == h) {
		for(size_t y = y0; y < y1; y++)
			memcpy(img + (y * w) * 4, def + (y * w) * 4, x1 * 4);
		fprintf(stderr, "[texture] pack gui/gui.png has no button art; "
						"using bundled buttons\n");
	}
	free(def);
}

/* SEASONAL-EASTER-LOGOS: the title logo's animation frames (cosmetic only;
 * seasonal.h, seasonal_logo_anim.h). Frame 0 is texture_title_logo itself;
 * s_logo_frames hold frames 1..n, all or none (atomic), loaded once per
 * tex_init from the root that supplied the seasonal static logo, never
 * re-uploaded, decoded or read per frame. */
static struct tex_gfx s_logo_frames[SEASONAL_LOGO_EXTRA_FRAMES];
static unsigned s_logo_frames_n;
static char s_logo_root[256]; /* "" = the static logo is not seasonal */
static uint32_t s_logo_alpha; /* FNV-1a of the static logo's alpha channel */
static uint32_t tex_logo_alpha_hash(const uint8_t* img, size_t w, size_t h) {
	uint32_t x = 2166136261u;
	for(size_t k = 0; k < w * h; k++) {
		x ^= img[k * 4 + 3];
		x *= 16777619u;
	}
	return x;
}

/* SEASONAL-OVERLAY-GEN (defined below tex_seasonal_refresh). */
static uint8_t* tex_seasonal_whole(const char* root, const char* filename,
								   const char* sub, size_t width, size_t height);
static bool tex_seasonal_whole_present(const char* root, const char* sub,
									   size_t width, size_t height);
static bool tex_seasonal_beta_whole_available(const char* root, const char* sub);
static bool tex_seasonal_beta_whole_fallback(const char* root,
											 const char* filename,
											 const char* sub, uint8_t** img_io,
											 size_t width, size_t height);
static void tex_seasonal_tiles(const char* root, const char* sub,
							   uint8_t* image, size_t width, size_t height);

/* EASTER-TEXTURES r2: does the selected pack ship ANY seasonal mob skin for
 * the snapshot season? Asked once per tex_init (cached until the next
 * tex_seasonal_refresh); read-only fopen probes of the rows' own paths. */
static int s_pack_mob_set = -1; /* -1 = not asked in this load */
static bool tex_pack_seasonal_mob_set(const char* pack_root) {
	if(s_pack_mob_set >= 0)
		return s_pack_mob_set != 0;
	static const char* const mobs[] = {"mob/sheep.png", "mob/sheep_fur.png",
									   "mob/chicken.png"};
	const char* dir = seasonal_dir_name(seasonal_current());
	s_pack_mob_set = 0;
	for(size_t k = 0; dir && k < sizeof mobs / sizeof mobs[0] && !s_pack_mob_set; k++) {
		const char* sub = NULL;
		if(seasonal_resource(mobs[k], &sub) != SEASONAL_RES_WHOLE || !sub)
			continue;
		string_t path;
		string_init_printf(path, "%s/seasonal/%s/%s", pack_root, dir, sub);
		FILE* f = fopen(string_get_cstr(path), "rb");
		if(f) {
			fclose(f);
			s_pack_mob_set = 1;
		}
		string_clear(path);
	}
	for(size_t k = 0; dir && k < sizeof mobs / sizeof mobs[0] && !s_pack_mob_set; k++) {
		const char* sub = NULL;
		if(seasonal_resource(mobs[k], &sub) != SEASONAL_RES_WHOLE || !sub)
			continue;
		if(tex_seasonal_beta_whole_available(pack_root, sub))
			s_pack_mob_set = 1;
	}
	return s_pack_mob_set != 0;
}

static uint8_t* tex_read_impl(const char* filename, size_t* width,
								   size_t* height, enum tex_read_kind kind,
								   enum tex_format type) {
	assert(filename && width && height);
	if(!filename || !width || !height)
		return NULL;
	*width = 0;
	*height = 0;

	const char* pack
		= config_read_path(&gstate.config_user, "paths.texturepack",
						   TEX_DEFAULT_PACK);
	/* Title branding and controller art are shared UI contracts: the button
	 * cells (old or themed sheets can omit families or change the fixed 32px
	 * cell layout) AND the approved controller pictures (a pack redrawing
	 * them broke "unchanged controller artwork across packs"; Astra
	 * pack-0926 #1). Always the bundled sheets; a pack copy is ignored. */
	bool shared_controls = tex_bundled_only(filename);
	const char* candidates[2] = {pack, TEX_DEFAULT_PACK};
	size_t count = strcmp(pack, TEX_DEFAULT_PACK) == 0 ? 1 : 2;
	if(shared_controls) {
		/* Bundled roots only (selected device root, then the app-folder copy on Wii). */
		count = tex_bundled_roots(candidates, 2);
	}
	/* SEASONAL-OVERLAY-GEN: in a season, a file with a seasonal counterpart
	 * (seasonal_resource) takes it from the SAME root that supplies the
	 * normal file -- the source-root rule. Off / NONE: never looked up, so
	 * the load is the parent's exactly. Only the loader reads (GFX / ATLAS);
	 * plain tex_read (the sign colour's terrain probe) stays normal. */
	const char* seas_sub = NULL;
	enum seasonal_res_kind seas_kind = SEASONAL_RES_NONE;
	if(kind != TEX_READ_ANY && seasonal_current() != SEASON_NONE)
		seas_kind = seasonal_resource(filename, &seas_sub);
	for(size_t k = 0; k < count; k++) {
		tex_load_service();
		uint8_t* img = NULL;
		size_t w = 0, h = 0;
		if(s_read_observer) {
			/* 2 = the bundled-only root (tex_root_for_tag(2): <root>/assets on
			 * Wii, assets/ on PC), 1 = the bundled default "assets" -- which
			 * the Wii app-folder fallback IS, so the cache hashes the exact
			 * file it read -- 0 = the selected pack. */
			int tag = shared_controls ? (k == 0 ? 2 : 1) : (k ? 1 : 0);
			s_read_observer(tag, filename);
		}
		string_t tmp;
		string_init_printf(tmp, "%s/%s", candidates[k], filename);
		enum tex_png_decode_status decode_status;
		img = tex_png_decode32_bounded(
			string_get_cstr(tmp), 1024, 1024, &w, &h, &decode_status);
		tex_load_service();
		if(img && k == 0 && count > 1 && strcmp(filename, "gui/gui.png") == 0)
			tex_gui_buttons_fallback(img, w, h, candidates[1]);
		bool accepted = img && tex_source_dimensions_valid(kind, w, h, type);
		/* SEASONAL-OVERLAY-GEN r2: a whole-image counterpart is considered
		 * only once the normal file has passed the FULL normal acceptance
		 * above (decoded + validated), so a corrupt normal file falls back
		 * to the next root exactly as without a season. The normal image is
		 * freed BEFORE the seasonal one is decoded (never both at once); if
		 * the seasonal file is refused, the normal file is decoded again
		 * and must pass the same check. */
		/* EASTER-TEXTURES r2, the mob skins (rows marked pack_override; lead
		 * amendment 2026-11-24 + part B rule): when the SELECTED pack ships
		 * ANY seasonal/<season>/mob/*.png, its skins are a set -- each skin
		 * it ships replaces the normal one (even when that normal skin came
		 * from the bundled fallback), and each skin it does NOT ship stays
		 * the NORMAL skin (never the bundled seasonal one: no bundled lamb
		 * body under a Beta-pack bow fur). Only a pack with no seasonal mob
		 * file at all gets the bundled seasonal skins over its bundled
		 * fallback (the source-root rule, unchanged). Same size check. */
		bool pack_whole_file = false;
		const char* seas_root = candidates[k];
		if(accepted && seas_kind == SEASONAL_RES_WHOLE && !shared_controls
		   && count > 1 && seasonal_resource_pack_override(filename)
		   && tex_pack_seasonal_mob_set(candidates[0])) {
			pack_whole_file = tex_seasonal_whole_present(candidates[0], seas_sub, w, h);
			seas_root = (pack_whole_file
						 || tex_seasonal_beta_whole_available(candidates[0], seas_sub))
				? candidates[0] : NULL;
		} else if(accepted && seas_kind == SEASONAL_RES_WHOLE && seas_root) {
			pack_whole_file = tex_seasonal_whole_present(seas_root, seas_sub, w, h);
		}
		if(accepted && seas_kind == SEASONAL_RES_WHOLE && seas_root
		   && pack_whole_file) {
			size_t bw = w, bh = h;
			free(img);
			img = tex_seasonal_whole(seas_root, filename, seas_sub, bw, bh);
			if(img) {
				string_clear(tmp);
				*width = bw;
				*height = bh;
				return img;
			}
			img = tex_png_decode32_bounded(
				string_get_cstr(tmp), 1024, 1024, &w, &h, &decode_status);
			tex_load_service();
			accepted = img && w == bw && h == bh
				&& tex_source_dimensions_valid(kind, w, h, type);
		} else if(accepted && seas_kind == SEASONAL_RES_WHOLE && !shared_controls
				  && seas_root && tex_seasonal_beta_whole_available(seas_root, seas_sub)) {
			size_t bw = w, bh = h;
			if(tex_seasonal_beta_whole_fallback(seas_root, filename, seas_sub,
												&img, bw, bh)) {
				if(img) {
					string_clear(tmp);
					*width = bw;
					*height = bh;
					return img;
				}
				img = tex_png_decode32_bounded(
					string_get_cstr(tmp), 1024, 1024, &w, &h, &decode_status);
				tex_load_service();
				accepted = img && w == bw && h == bh
					&& tex_source_dimensions_valid(kind, w, h, type);
			}
		}
		string_clear(tmp);
		if(accepted) {
			/* Tile counterparts go into the normal sheet in place, before
			 * the atlas is cut / the texture uploaded (same size). */
			if(seas_kind == SEASONAL_RES_TILES)
				tex_seasonal_tiles(candidates[k], seas_sub, img, w, h);
			*width = w;
			*height = h;
			return img;
		}
		if(img || decode_status == TEX_PNG_DECODE_FILE_TOO_LARGE
		   || decode_status == TEX_PNG_DECODE_INVALID_DIMENSIONS)
			fprintf(stderr,
					"[texture] rejecting %s/%s at %zux%zu (status %d); "
					"trying bundled fallback\n",
					candidates[k], filename, w, h, (int)decode_status);
		free(img);
	}
	return NULL;
}

uint8_t* tex_read(const char* filename, size_t* width, size_t* height) {
	return tex_read_impl(
		filename, width, height, TEX_READ_ANY, TEX_FMT_RGBA32);
}

uint8_t* tex_read_gfx(const char* filename, size_t* width, size_t* height,
					  enum tex_format type) {
	return tex_read_impl(filename, width, height, TEX_READ_GFX, type);
}

uint8_t* tex_read_atlas(const char* filename, size_t* width, size_t* height) {
	/* SEASONAL-OVERLAY-GEN: terrain tiles are applied inside tex_read_impl,
	 * to the SOURCE image before tex_atlas_block cuts it (borders and mips
	 * come from the festive tiles), from the root that supplied it. */
	return tex_read_impl(
		filename, width, height, TEX_READ_ATLAS, TEX_FMT_RGBA16);
}

/* SEASONAL-CODE + SEASONAL-OVERLAY-GEN (approved non-Beta ADDITION,
 * cosmetic only; source/game/seasonal.h, docs/seasonal_looks.md).
 *
 * Every seasonal file is opened read-only ("rb" / opendir) and only while
 * tex_init runs; nothing here writes, creates or renames anything on the
 * card. Each file is bounded before use: its encoded size against
 * seasonal_encoded_cap (before any pixel buffer exists), its chunk list
 * screened (no compressed or copied ancillary chunk -- iCCP / zTXt / iTXt /
 * eXIf -- so the decoder's only inflate is the image itself, into a buffer
 * of exactly its IHDR size, and nothing else scales with the file), its
 * IHDR against the exact slot size (lodepng refuses a larger image before
 * decoding), tile indices < 256, splashes.txt <= SEASONAL_SPLASH_MAX_FILE. */

static struct tex_seasonal_stats s_seas_stats;
static size_t s_seas_live; /* bytes the seasonal code holds right now */

const struct tex_seasonal_stats* tex_seasonal_stats(void) {
	return &s_seas_stats;
}

static void seas_hold(size_t n) {
	s_seas_live += n;
	if(s_seas_live > s_seas_stats.peak_bytes)
		s_seas_stats.peak_bytes = s_seas_live;
}

static void seas_drop(size_t n) {
	s_seas_live = n > s_seas_live ? 0 : s_seas_live - n;
}

enum seas_read {
	SEAS_READ_OK,
	SEAS_READ_ABSENT,
	SEAS_READ_TOO_LARGE,
	SEAS_READ_ERROR,
};

/* The whole file into a fresh buffer of at most `cap` bytes (the size is
 * checked first, so an oversized file never gets a buffer). */
static enum seas_read seas_read_capped(const char* path, size_t cap,
									   uint8_t** out, size_t* size) {
	*out = NULL;
	*size = 0;
	FILE* f = fopen(path, "rb");
	if(!f)
		return SEAS_READ_ABSENT;
	s_seas_stats.files_opened++;
	enum seas_read r = SEAS_READ_ERROR;
	long end = -1;
	if(fseek(f, 0, SEEK_END) == 0)
		end = ftell(f);
	if(end <= 0 || fseek(f, 0, SEEK_SET) != 0)
		goto done;
	if((unsigned long)end > cap) {
		r = SEAS_READ_TOO_LARGE;
		goto done;
	}
	uint8_t* buf = malloc((size_t)end);
	if(!buf)
		goto done;
	if(fread(buf, 1, (size_t)end, f) != (size_t)end) {
		free(buf);
		goto done;
	}
	*out = buf;
	*size = (size_t)end;
	s_seas_stats.bytes_read += (size_t)end;
	r = SEAS_READ_OK;
done:
	fclose(f);
	return r;
}

/* Chunk screen before lodepng sees the bytes: a well-formed chunk list
 * (every length inside the file) with no compressed ancillary chunk. The
 * shared decoder allows a 1 MiB ICC profile and would inflate a few KiB of
 * iCCP into it; the seasonal path never needs ICC, text or any other
 * compressed metadata, so such a file is refused whole. */
static bool seas_png_screen(const uint8_t* p, size_t n) {
	static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
	if(n < 8 || memcmp(p, sig, 8) != 0)
		return false;
	size_t pos = 8;
	while(pos + 12 <= n) {
		uint32_t len = ((uint32_t)p[pos] << 24) | ((uint32_t)p[pos + 1] << 16)
			| ((uint32_t)p[pos + 2] << 8) | p[pos + 3];
		const uint8_t* type = p + pos + 4;
		if(len > n - pos - 12)
			return false;
		if(!memcmp(type, "iCCP", 4) || !memcmp(type, "zTXt", 4)
		   || !memcmp(type, "iTXt", 4) || !memcmp(type, "eXIf", 4))
			return false;
		if(!memcmp(type, "IEND", 4))
			return true;
		pos += 12 + (size_t)len;
	}
	return false;
}

/* ---- the budgeted decoder (round 4, Astra r3) --------------------------
 * The approved hard ceiling for seasonal memory held BESIDE the normal
 * images during a load (contract part A: transient MEM1 64 KiB) is enforced
 * on the decoder's REAL allocations, not on an estimate:
 *   - the file itself (n bytes, held throughout);
 *   - lodepng's copy of the IDAT data: malloc(n);
 *   - the inflated scanlines: ONE buffer of exactly the size the IHDR
 *     implies (seas_inflate_exact below). lodepng's own inflater instead
 *     grows its vector 1.5x near the end of every Huffman stream, and by a
 *     stored block's claimed length before checking it, so its peak cannot
 *     be bounded by the image size;
 *   - zlib's inflate state: one allocation of at most
 *     SEAS_INFLATE_STATE_BUDGET, the ONLY one the inflater is granted (the
 *     32 KiB sliding window is refused; a stream inflated in one call into
 *     a full-size buffer needs none, and a stream that does not end there
 *     fails);
 *   - the unfiltered image, and its RGBA8 conversion when the file is not
 *     RGBA8 (exact sizes);
 *   - SEAS_DECODER_SLACK for lodepng's palette (1 KiB). The chunk screen
 *     refuses every chunk that makes lodepng allocate by file content.
 * tests/test_seasonal_decode_peak.c measures the real peak with a wrapped
 * allocator and requires real <= this figure <= the ceiling. */
#define SEAS_TRANSIENT_CEILING (64u * 1024u)
#define SEAS_INFLATE_STATE_BUDGET (10u * 1024u)
#define SEAS_DECODER_SLACK 2048u

struct seas_inflate {
	size_t expected; /* inflated IDAT bytes the IHDR implies */
	unsigned grants; /* allocations handed to zlib (at most one) */
};

static voidpf seas_zalloc(voidpf opaque, uInt items, uInt size) {
	struct seas_inflate* z = opaque;
	if(z->grants || size == 0 || items > SEAS_INFLATE_STATE_BUDGET / size)
		return Z_NULL;
	z->grants++;
	return malloc((size_t)items * size);
}

static void seas_zfree(voidpf opaque, voidpf p) {
	(void)opaque;
	free(p);
}

/* lodepng's custom_zlib hook: the whole IDAT stream into one buffer of
 * exactly `expected` bytes, in one inflate call. Anything else (a stream
 * that is longer, shorter, corrupt, or that wants the sliding window)
 * fails with nothing allocated left behind. */
static unsigned seas_inflate_exact(unsigned char** out, size_t* outsize,
								   const unsigned char* in, size_t insize,
								   const LodePNGDecompressSettings* settings) {
	struct seas_inflate* z = (struct seas_inflate*)settings->custom_context;
	if(!z || *out || *outsize || !z->expected || z->expected > UINT_MAX
	   || insize > UINT_MAX)
		return 1;
	unsigned char* buf = malloc(z->expected);
	if(!buf)
		return 83;
	z_stream s;
	memset(&s, 0, sizeof(s));
	s.zalloc = seas_zalloc;
	s.zfree = seas_zfree;
	s.opaque = z;
	if(inflateInit(&s) != Z_OK) {
		free(buf);
		return 1;
	}
	s.next_in = (Bytef*)in;
	s.avail_in = (uInt)insize;
	s.next_out = buf;
	s.avail_out = (uInt)z->expected;
	bool ok = inflate(&s, Z_FINISH) == Z_STREAM_END
		&& s.total_out == z->expected;
	inflateEnd(&s);
	if(!ok) {
		free(buf);
		return 1;
	}
	*out = buf;
	*outsize = z->expected;
	return 0;
}

/* The inflated IDAT size of a w x h image at bpp bits per pixel: one filter
 * byte per scanline; Adam7 is the sum of its seven sub-images (the same
 * rule lodepng applies, so a mismatch can only refuse a file). */
static size_t seas_idat_rows(size_t w, size_t h, unsigned bpp) {
	return h * (1 + (w * bpp + 7) / 8);
}

static size_t seas_idat_size(size_t w, size_t h, unsigned bpp, bool adam7) {
	if(!adam7)
		return seas_idat_rows(w, h, bpp);
	size_t n = seas_idat_rows((w + 7) >> 3, (h + 7) >> 3, bpp);
	if(w > 4)
		n += seas_idat_rows((w + 3) >> 3, (h + 7) >> 3, bpp);
	n += seas_idat_rows((w + 3) >> 2, (h + 3) >> 3, bpp);
	if(w > 2)
		n += seas_idat_rows((w + 1) >> 2, (h + 3) >> 2, bpp);
	n += seas_idat_rows((w + 1) >> 1, (h + 1) >> 2, bpp);
	if(w > 1)
		n += seas_idat_rows(w >> 1, (h + 1) >> 1, bpp);
	return n + seas_idat_rows(w, h >> 1, bpp);
}

/* One seasonal PNG of EXACTLY w x h, or NULL with *why set. `beside`: the
 * buffers coexist with an already-decoded normal image (tiles, layers,
 * legacy set), so they count toward stats.peak_bytes and the decode is
 * refused, before it allocates, when its real peak plus what is already
 * held would pass the ceiling. A whole image is decoded INSTEAD of its
 * normal file (which was freed first), so its peak is recorded apart
 * (whole_decoder_peak_bytes): it replaces the parent's own decode. */
static uint8_t* seas_decode_exact_checked(const char* path, size_t w, size_t h,
										  bool beside, const char* expected_sha256,
										  const char** why) {
	uint8_t* enc = NULL;
	size_t n = 0;
	size_t cap = seasonal_encoded_cap(w, h);
	bool clamped = false;
	if(beside) {
		/* the file bytes themselves never pass the ceiling either */
		size_t room = s_seas_live < SEAS_TRANSIENT_CEILING
			? SEAS_TRANSIENT_CEILING - s_seas_live : 0;
		if(cap > room) {
			cap = room;
			clamped = true;
		}
	}
	enum seas_read r = seas_read_capped(path, cap, &enc, &n);
	if(r != SEAS_READ_OK) {
		if(r == SEAS_READ_TOO_LARGE && clamped)
			s_seas_stats.ceiling_refusals++;
		*why = r == SEAS_READ_ABSENT	? NULL
			: r != SEAS_READ_TOO_LARGE ? "unreadable"
			: clamped				   ? "over the 64 KiB transient ceiling"
									   : "encoded file over the cap";
		return NULL;
	}
	if(beside && s_seas_live + n > s_seas_stats.decoder_peak_bytes)
		s_seas_stats.decoder_peak_bytes = s_seas_live + n;
	if(expected_sha256 && !bi_season_fb_sha256_ok(enc, n, expected_sha256)) {
		free(enc);
		*why = "not the approved layer";
		return NULL;
	}
	if(!seas_png_screen(enc, n)) {
		free(enc);
		*why = "not a plain PNG (bad chunk list, ICC, EXIF or compressed text)";
		return NULL;
	}
	LodePNGState st;
	lodepng_state_init(&st);
	unsigned pw = 0, ph = 0;
	if(lodepng_inspect(&pw, &ph, &st, enc, n) != 0) {
		lodepng_state_cleanup(&st);
		free(enc);
		*why = "not a PNG";
		return NULL;
	}
	if(pw != w || ph != h) {
		lodepng_state_cleanup(&st);
		free(enc);
		*why = "wrong size";
		return NULL;
	}
	const unsigned bpp = lodepng_get_bpp(&st.info_png.color);
	const bool rgba8 = st.info_png.color.colortype == LCT_RGBA
		&& st.info_png.color.bitdepth == 8;
	struct seas_inflate z = {
		.expected = seas_idat_size(w, h, bpp, st.info_png.interlace_method != 0)};
	const size_t raw = (w * h * bpp + 7) / 8, rgba = w * h * 4;
	/* the three moments of the decode (see the block comment above) */
	size_t peak = n + z.expected + SEAS_INFLATE_STATE_BUDGET;
	if(z.expected + raw > peak)
		peak = z.expected + raw;
	if(!rgba8 && raw + rgba > peak)
		peak = raw + rgba;
	const size_t dec = n + peak + SEAS_DECODER_SLACK;
	if(beside && s_seas_live + dec > SEAS_TRANSIENT_CEILING) {
		lodepng_state_cleanup(&st);
		free(enc);
		s_seas_stats.ceiling_refusals++;
		*why = "over the 64 KiB transient ceiling";
		return NULL;
	}
	if(beside) {
		if(s_seas_live + dec > s_seas_stats.decoder_peak_bytes)
			s_seas_stats.decoder_peak_bytes = s_seas_live + dec;
		seas_hold(dec);
	} else if(dec > s_seas_stats.whole_decoder_peak_bytes) {
		s_seas_stats.whole_decoder_peak_bytes = dec;
	}
#ifdef LODEPNG_COMPILE_ANCILLARY_CHUNKS
	st.decoder.read_text_chunks = 0;
#endif
	st.decoder.zlibsettings.custom_zlib = seas_inflate_exact;
	st.decoder.zlibsettings.custom_context = &z;
	st.info_raw.colortype = LCT_RGBA;
	st.info_raw.bitdepth = 8;
	unsigned char* img = NULL;
	unsigned dw = 0, dh = 0;
	unsigned err = lodepng_decode(&img, &dw, &dh, &st, enc, n);
	lodepng_state_cleanup(&st);
	free(enc);
	if(err || dw != w || dh != h) {
		free(img);
		img = NULL;
		*why = "corrupt PNG";
	}
	if(beside) {
		seas_drop(dec);
		if(img)
			seas_hold(rgba);
	}
	tex_load_service();
	return img;
}

static uint8_t* seas_decode_exact(const char* path, size_t w, size_t h,
								  bool beside, const char** why) {
	return seas_decode_exact_checked(path, w, h, beside, NULL, why);
}

/* ---- Read-only holiday fallback for upgraded (0.1.0-0.1.2) & PC Beta packs ----
 * Combines the pack's own Beta PNGs with our shipped CC0 layers under
 * <bundled>/seasonal/beta-layers/ in memory (zero disk writes, zero Mojang art,
 * strictly bounded by SEAS_TRANSIENT_CEILING). Never runs on non-Beta packs or
 * packs that already ship <root>/seasonal/<season_dir>. */
static int s_beta_fb_state = -1; /* -1 = unprobed, 0 = no, 1 = yes */
static char s_beta_fb_root[256];
static char s_beta_layers_root[256];

static const char* tex_beta_seasonal_layers(const char* root) {
	if(!root || !root[0] || strcmp(root, TEX_DEFAULT_PACK) == 0)
		return NULL;
	if(s_beta_fb_state < 0 || strcmp(s_beta_fb_root, root) != 0) {
		snprintf(s_beta_fb_root, sizeof(s_beta_fb_root), "%s", root);
		s_beta_layers_root[0] = '\0';
		s_beta_fb_state = 0;
		if(bi_pack_needs_season_fallback(root)) {
			const char* roots[2];
			size_t n = tex_bundled_roots(roots, 2);
			for(size_t k = 0; k < n; k++) {
				char probe[384];
				int nw = snprintf(probe, sizeof(probe), "%s/seasonal/beta-layers",
								  roots[k]);
				struct stat st;
				if(nw > 0 && (size_t)nw < sizeof(probe) && stat(probe, &st) == 0
				   && S_ISDIR(st.st_mode)) {
					int ns = snprintf(s_beta_layers_root,
									  sizeof(s_beta_layers_root), "%s/seasonal",
									  roots[k]);
					if(ns > 0 && (size_t)ns < sizeof(s_beta_layers_root))
						s_beta_fb_state = 1;
					break;
				}
			}
		}
	}
	return s_beta_fb_state == 1 ? s_beta_layers_root : NULL;
}

static bool tex_seasonal_dir_absent(const char* root, const char* dir) {
	if(!root || !dir)
		return false;
	char probe[384];
	int n = snprintf(probe, sizeof(probe), "%s/seasonal/%s", root, dir);
	if(n <= 0 || (size_t)n >= sizeof(probe))
		return false;
	struct stat st;
	return stat(probe, &st) != 0;
}

/* Streaming scanline compositor for 256x256 RGBA8 non-interlaced CC0 art/kz
 * layers (~782 B encoded): inflates one 1025-byte scanline at a time directly
 * onto dst_img, holding at most ~40 KiB of zlib state+window beside dst_img
 * (strictly under the 64 KiB SEAS_TRANSIENT_CEILING). */
#define SEAS_KZ_ENC_CAP 16384u
#define SEAS_KZ_ZLIB_BUDGET (44u * 1024u)

struct seas_kz_zbudget {
	size_t used, limit;
};

static voidpf seas_kz_zalloc(voidpf opaque, uInt items, uInt size) {
	struct seas_kz_zbudget* b = opaque;
	if(!b || size == 0 || items > (b->limit - b->used) / size)
		return Z_NULL;
	size_t bytes = (size_t)items * size;
	void* p = malloc(bytes);
	if(p)
		b->used += bytes;
	return p;
}

static void seas_kz_zfree(voidpf opaque, voidpf p) {
	(void)opaque;
	free(p);
}

static bool seas_png_unfilter_rgba(uint8_t filter, const uint8_t* raw,
								   const uint8_t* prev, uint8_t* cur,
								   size_t row_bytes) {
	if(filter > 4)
		return false;
	for(size_t i = 0; i < row_bytes; i++) {
		unsigned a = i >= 4 ? cur[i - 4] : 0;
		unsigned b = prev[i];
		unsigned c = i >= 4 ? prev[i - 4] : 0;
		unsigned pred = 0;
		switch(filter) {
			case 0: pred = 0; break;
			case 1: pred = a; break;
			case 2: pred = b; break;
			case 3: pred = (a + b) >> 1; break;
			case 4: {
				int p = (int)a + (int)b - (int)c;
				int pa = p >= (int)a ? p - (int)a : (int)a - p;
				int pb = p >= (int)b ? p - (int)b : (int)b - p;
				int pc = p >= (int)c ? p - (int)c : (int)c - p;
				pred = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
				break;
			}
		}
		cur[i] = (uint8_t)((raw[i] + pred) & 0xFFu);
	}
	return true;
}

static bool seas_beta_composite_kz_stream(const char* path,
										  const char* expected_sha256,
										  uint8_t* dst_img) {
	size_t cap = SEAS_KZ_ENC_CAP;
	size_t room = s_seas_live < SEAS_TRANSIENT_CEILING
		? SEAS_TRANSIENT_CEILING - s_seas_live : 0;
	if(cap > room)
		cap = room;
	uint8_t* enc = NULL;
	size_t n = 0;
	if(seas_read_capped(path, cap, &enc, &n) != SEAS_READ_OK)
		return false;
	if((expected_sha256 && !bi_season_fb_sha256_ok(enc, n, expected_sha256))
	   || !seas_png_screen(enc, n) || n < 33u) {
		free(enc);
		return false;
	}
	/* IHDR at offset 8 must be 256x256, 8-bit RGBA, non-interlaced. */
	uint32_t ihdr_len = ((uint32_t)enc[8] << 24) | ((uint32_t)enc[9] << 16)
		| ((uint32_t)enc[10] << 8) | enc[11];
	uint32_t pw = ((uint32_t)enc[16] << 24) | ((uint32_t)enc[17] << 16)
		| ((uint32_t)enc[18] << 8) | enc[19];
	uint32_t ph = ((uint32_t)enc[20] << 24) | ((uint32_t)enc[21] << 16)
		| ((uint32_t)enc[22] << 8) | enc[23];
	if(ihdr_len != 13u || memcmp(enc + 12, "IHDR", 4) != 0 || pw != 256u
	   || ph != 256u || enc[24] != 8 || enc[25] != 6 || enc[26] != 0
	   || enc[27] != 0 || enc[28] != 0) {
		free(enc);
		return false;
	}
	const size_t dec = n + SEAS_KZ_ZLIB_BUDGET;
	if(s_seas_live + dec > SEAS_TRANSIENT_CEILING) {
		free(enc);
		s_seas_stats.ceiling_refusals++;
		return false;
	}
	if(s_seas_live + dec > s_seas_stats.decoder_peak_bytes)
		s_seas_stats.decoder_peak_bytes = s_seas_live + dec;
	seas_hold(dec);

	struct seas_kz_zbudget zb = {0, SEAS_KZ_ZLIB_BUDGET};
	z_stream zs;
	memset(&zs, 0, sizeof(zs));
	zs.zalloc = seas_kz_zalloc;
	zs.zfree = seas_kz_zfree;
	zs.opaque = &zb;
	bool ok = inflateInit(&zs) == Z_OK;
	uint8_t raw_row[1 + 256 * 4];
	uint8_t prev_row[256 * 4];
	uint8_t cur_row[256 * 4];
	memset(prev_row, 0, sizeof(prev_row));
	zs.next_out = raw_row;
	zs.avail_out = sizeof(raw_row);
	unsigned row_y = 0;
	bool stream_end = false;
	size_t pos = 8;
	while(ok && !stream_end && pos + 12 <= n) {
		uint32_t len = ((uint32_t)enc[pos] << 24) | ((uint32_t)enc[pos + 1] << 16)
			| ((uint32_t)enc[pos + 2] << 8) | enc[pos + 3];
		const uint8_t* type = enc + pos + 4;
		if(len > n - pos - 12) {
			ok = false;
			break;
		}
		if(memcmp(type, "IDAT", 4) == 0 && len > 0) {
			zs.next_in = (Bytef*)(enc + pos + 8);
			zs.avail_in = (uInt)len;
			while(!stream_end) {
				int zret = inflate(&zs, Z_NO_FLUSH);
				if(zret != Z_OK && zret != Z_STREAM_END && zret != Z_BUF_ERROR) {
					ok = false;
					break;
				}
				if(zs.avail_out == 0) {
					if(row_y >= 256u
					   || !seas_png_unfilter_rgba(raw_row[0], raw_row + 1,
												  prev_row, cur_row, 256u * 4u)) {
						ok = false;
						break;
					}
					bi_season_fb_over_rgba(dst_img + (size_t)row_y * 256u * 4u,
										   cur_row, 256u);
					memcpy(prev_row, cur_row, sizeof(prev_row));
					row_y++;
					zs.next_out = raw_row;
					zs.avail_out = sizeof(raw_row);
					if(zret == Z_STREAM_END) {
						stream_end = true;
						break;
					}
					continue;
				}
				if(zret == Z_STREAM_END) {
					stream_end = true;
					break;
				}
				if(zs.avail_in == 0)
					break;
			}
		} else if(memcmp(type, "IEND", 4) == 0) {
			break;
		}
		pos += 12 + (size_t)len;
	}
	inflateEnd(&zs);
	free(enc);
	seas_drop(dec);
	tex_load_service();
	return ok && stream_end && row_y == 256u && zs.avail_out == sizeof(raw_row);
}

static bool tex_seasonal_beta_whole_available(const char* root, const char* sub) {
	const char* dir = seasonal_dir_name(seasonal_current());
	if(!dir || !root || !sub)
		return false;
	if(!tex_beta_seasonal_layers(root) || !tex_seasonal_dir_absent(root, dir))
		return false;
	struct bi_season_fb_row row;
	return bi_season_fb_whole_row(dir, sub, &row);
}

/* Returns true when the fallback acted (replacing or modifying *img_io, or
 * freeing *img_io to NULL so the caller re-decodes normal). */
static bool tex_seasonal_beta_whole_fallback(const char* root,
											 const char* filename,
											 const char* sub, uint8_t** img_io,
											 size_t width, size_t height) {
	const char* dir = seasonal_dir_name(seasonal_current());
	const char* layers = tex_beta_seasonal_layers(root);
	if(!dir || !layers || !sub || !img_io || !*img_io
	   || !tex_seasonal_dir_absent(root, dir))
		return false;
	struct bi_season_fb_row row;
	if(!bi_season_fb_whole_row(dir, sub, &row))
		return false;
	if(row.rule == BI_SFB_OWN) {
		if(!row.layer || width != row.index || height != row.index)
			return false;
		string_t path;
		string_init_printf(path, "%s/%s", layers, row.layer);
		struct stat st;
		bool present = stat(string_get_cstr(path), &st) == 0
			&& S_ISREG(st.st_mode);
		if(!present) {
			string_clear(path);
			return false;
		}
		free(*img_io);
		*img_io = NULL;
		const char* why = NULL;
		uint8_t* rep = seas_decode_exact_checked(string_get_cstr(path), width,
												 height, false, row.sha256,
												 &why);
		if(rep) {
			*img_io = rep;
			s_seas_stats.whole_applied++;
			fprintf(stderr, "[seasonal] beta-layers fallback %s replaces %s/%s "
					"(%zux%zu)\n", string_get_cstr(path), root, filename, width,
					height);
		} else if(why) {
			s_seas_stats.whole_refused++;
			fprintf(stderr, "[seasonal] beta-layers fallback %s refused (%s): "
					"normal %s\n", string_get_cstr(path), why, filename);
		}
		string_clear(path);
		return true;
	}
	if(row.rule == BI_SFB_CHICK) {
		if(width != 64u || height != 32u)
			return false;
		const size_t scratch = width * height * sizeof(uint32_t);
		if(s_seas_live + scratch > SEAS_TRANSIENT_CEILING) {
			s_seas_stats.ceiling_refusals++;
			return false;
		}
		seas_hold(scratch);
		bool ok = bi_season_fb_apply_chick(*img_io, (unsigned)width,
										   (unsigned)height);
		seas_drop(scratch);
		if(ok) {
			s_seas_stats.whole_applied++;
			fprintf(stderr, "[seasonal] beta-layers fallback chick tint on %s/%s\n",
					root, filename);
		}
		return ok;
	}
	if(row.rule == BI_SFB_OVER && row.layer) {
		string_t path;
		string_init_printf(path, "%s/%s", layers, row.layer);
		if(width == 64u && height == 32u) {
			const char* why = NULL;
			uint8_t* lay = seas_decode_exact_checked(string_get_cstr(path),
													 width, height, true,
													 row.sha256, &why);
			if(lay) {
				bi_season_fb_over_rgba(*img_io, lay, width * height);
				free(lay);
				seas_drop(width * height * 4u);
				s_seas_stats.whole_applied++;
				fprintf(stderr, "[seasonal] beta-layers fallback %s over %s/%s\n",
						string_get_cstr(path), root, filename);
				string_clear(path);
				return true;
			}
			if(why)
				s_seas_stats.whole_refused++;
		} else if(width == 256u && height == 256u
				  && strcmp(sub, "art/kz.png") == 0) {
			if(seas_beta_composite_kz_stream(string_get_cstr(path), row.sha256,
											 *img_io)) {
				s_seas_stats.whole_applied++;
				fprintf(stderr, "[seasonal] beta-layers streaming fallback %s "
						"over %s/%s\n", string_get_cstr(path), root, filename);
				string_clear(path);
				return true;
			}
		}
		string_clear(path);
	}
	return false;
}

static void tex_seasonal_beta_tiles_fallback(const char* root, const char* dir,
											 const char* sub, uint8_t* image,
											 size_t width, size_t height) {
	const char* layers = tex_beta_seasonal_layers(root);
	if(!layers || width != 256u || height != 256u)
		return;
	struct bi_season_fb_row rows[32];
	size_t n = bi_season_fb_tile_rows(dir, sub, rows, 32);
	if(n == 0)
		return;
	unsigned applied = 0, refused = 0;
	for(size_t i = 0; i < n;) {
		size_t j = i + 1;
		if(rows[i].group)
			while(j < n && rows[j].group == rows[i].group)
				j++;
		enum { MAXG = 8 };
		uint8_t* lay[MAXG] = {0};
		bool usable = (j - i) <= MAXG;
		for(size_t k = i; usable && k < j; k++) {
			if(!rows[k].layer)
				continue;
			string_t p;
			string_init_printf(p, "%s/%s", layers, rows[k].layer);
			const char* why = NULL;
			lay[k - i] = seas_decode_exact_checked(string_get_cstr(p), 16, 16,
												   true, rows[k].sha256, &why);
			string_clear(p);
			if(!lay[k - i])
				usable = false;
		}
		for(size_t k = i; k < j; k++) {
			if(usable
			   && bi_season_fb_apply_tile(image, width, height, rows[k].index,
										  rows[k].rule, lay[k - i]))
				applied++;
			else
				refused++;
		}
		for(size_t k = 0; k < MAXG; k++) {
			if(lay[k]) {
				seas_drop(16u * 16u * 4u);
				free(lay[k]);
			}
		}
		i = j;
	}
	s_seas_stats.tiles_applied += applied;
	s_seas_stats.tiles_refused += refused;
	if(applied || refused)
		fprintf(stderr, "[seasonal] beta-layers fallback %s/%s: %u tile(s) "
				"applied, %u refused\n", dir, sub, applied, refused);
}

/* Round 3 (W5): is there a seasonal file to try at all? Only then is the
 * accepted normal image given up (freed before the seasonal decode, never
 * both at once); with no file -- the usual case -- the normal image is used
 * as it is, decoded once. A file over the size cap is refused here. */
static bool tex_seasonal_whole_present(const char* root, const char* sub,
									   size_t width, size_t height) {
	const char* dir = seasonal_dir_name(seasonal_current());
	if(!dir || !root || !sub)
		return false;
	string_t path;
	string_init_printf(path, "%s/seasonal/%s/%s", root, dir, sub);
	bool present = false;
	FILE* f = fopen(string_get_cstr(path), "rb");
	if(f) {
		s_seas_stats.files_opened++;
		long end = -1;
		if(fseek(f, 0, SEEK_END) == 0)
			end = ftell(f);
		fclose(f);
		present = end > 0 && (unsigned long)end <= seasonal_encoded_cap(width, height);
		if(!present) {
			s_seas_stats.whole_refused++;
			fprintf(stderr, "[seasonal] %s refused (%s): normal image kept\n",
					string_get_cstr(path),
					end > 0 ? "encoded file over the cap" : "unreadable");
		}
	}
	string_clear(path);
	return present;
}

/* The normal file has already passed the full normal acceptance at
 * exactly width x height (tex_read_impl) and has been freed. */
static uint8_t* tex_seasonal_whole(const char* root, const char* filename,
								   const char* sub, size_t width, size_t height) {
	const char* dir = seasonal_dir_name(seasonal_current());
	if(!dir || !root || !sub)
		return NULL;
	string_t path;
	string_init_printf(path, "%s/seasonal/%s/%s", root, dir, sub);
	const char* why = NULL;
	uint8_t* img = seas_decode_exact(string_get_cstr(path), width, height,
									 false, &why);
	if(img) {
		s_seas_stats.whole_applied++;
		fprintf(stderr, "[seasonal] %s replaces %s/%s (%zux%zu)\n",
				string_get_cstr(path), root, filename, width, height);
		/* SEASONAL-EASTER-LOGOS: the animation frames come from the root
		 * that supplied this static logo, and must share its alpha. */
		if(strcmp(filename, "gui/title-logo.png") == 0) {
			snprintf(s_logo_root, sizeof s_logo_root, "%s", root);
			s_logo_alpha = tex_logo_alpha_hash(img, width, height);
		}
	} else if(why) {
		s_seas_stats.whole_refused++;
		fprintf(stderr, "[seasonal] %s refused (%s; slot %zux%zu): normal %s\n",
				string_get_cstr(path), why, width, height, filename);
	}
	string_clear(path);
	return img;
}

/* Swap one RGBA8 tile buffer with tile idx of the sheet (the same cell
 * seasonal_tile_apply writes). After the swap the buffer holds the cell's
 * previous pixels, so swapping again puts them back exactly. False, and
 * nothing changed, for a sheet that is not a square 16x16 grid of `side`
 * tiles or an idx >= 256. */
static bool seas_tile_exchange(uint8_t* image, size_t width, size_t height,
							   unsigned idx, uint8_t* tile, size_t side) {
	if(!image || !tile || width != height || width < 16 || width % 16 != 0
	   || idx >= 256u || side != width / 16)
		return false;
	size_t tx = (idx % 16u) * side, ty = (idx / 16u) * side;
	for(size_t y = 0; y < side; y++) {
		uint8_t* a = image + ((ty + y) * width + tx) * 4;
		uint8_t* b = tile + y * side * 4;
		for(size_t k = 0; k < side * 4; k++) {
			uint8_t t = a[k];
			a[k] = b[k];
			b[k] = t;
		}
	}
	return true;
}

/* The legacy all-or-nothing chest set <root>/seasonal/christmas_<n>.png
 * (SEASONAL-CODE r3), kept for packs made before the new layout.
 * Round 4 (Astra r3): atomic again. All seven tiles are read, decoded and
 * held first; nothing touches the sheet until every one of them is in
 * memory, and from then on no step can fail on a file or an allocation.
 * The apply itself swaps each tile with its sheet cell, so the buffers hold
 * the normal pixels and a step that did fail would put every earlier cell
 * back (rollback). The seven held tiles count toward the 64 KiB ceiling
 * like everything else: a set that does not fit (64 px tiles: 7 x 16 KiB)
 * is refused whole -- normal chests, logged and counted. */
static void tex_seasonal_legacy_chests(const char* root, uint8_t* image,
									   size_t width, size_t height,
									   size_t side) {
	uint8_t* tile[SEASONAL_CHEST_TILES] = {0};
	bool any = false, all = true;
	const char* reason = "missing tile(s)";
	for(size_t k = 0; k < SEASONAL_CHEST_TILES && all; k++) {
		char name[64];
		seasonal_chest_tile_file(k, name, sizeof(name));
		string_t path;
		string_init_printf(path, "%s/%s", root, name);
		const char* why = NULL;
		tile[k] = seas_decode_exact(string_get_cstr(path), side, side, true,
									&why);
		string_clear(path);
		if(tile[k] || why)
			any = true;
		if(!tile[k]) {
			all = false;
			if(why)
				reason = why;
		}
	}
	size_t done = 0;
	for(; all && done < SEASONAL_CHEST_TILES; done++)
		if(!seas_tile_exchange(image, width, height,
							   seasonal_chest_tile_index[done], tile[done],
							   side)) {
			all = false;
			reason = "tile does not fit the sheet";
			break;
		}
	if(!all)
		while(done-- > 0) /* rollback: every applied cell gets its pixels back */
			(void)seas_tile_exchange(image, width, height,
									 seasonal_chest_tile_index[done],
									 tile[done], side);
	for(size_t k = 0; k < SEASONAL_CHEST_TILES; k++)
		if(tile[k]) {
			seas_drop(side * side * 4);
			free(tile[k]);
		}
	if(all)
		s_seas_stats.legacy_sets_applied++;
	if(any || all)
		fprintf(stderr, "[seasonal] legacy christmas chest tiles from %s/seasonal: "
				"%s%s\n", root, all ? "applied" : "normal chests, set refused whole: ",
				all ? "" : reason);
}

/* ---- leaf lights (round 2): untinted light layers for the leaf tiles ----
 * <root>/seasonal/christmas/terrain-lights/<52|53|132|133>.png, read by
 * name from the root that supplied terrain.png, held only until the block
 * atlas is cut (tex_atlas_block takes them, then releases them). */
/* EASTER-TEXTURES: layer 4 (TEX_ATLAS_LIGHT_GRASS) is the grass top, Beta
 * tile 0; which layers a season reads is seasonal_light_tile_allowed
 * (Christmas: the four leaf tiles, as before; Easter: those + tile 0), and
 * the folder is that season's own (<root>/seasonal/<season>/terrain-lights). */
static const uint8_t s_leaf_tile[TEX_ATLAS_LEAF_LAYERS] = {52, 53, 132, 133, 0};

/* The layers are handed to the atlas module (tex_atlas_leaf_layers_give),
 * which frees them right after cutting the block atlas -- a few KiB beside
 * the terrain sheet, counted held until the next refresh (conservative). */
static void tex_seasonal_leaf_layers_load(const char* root, const char* dir,
										  size_t side, const uint8_t* sheet,
										  size_t sw, size_t sh) {
	struct tex_atlas_leaf_light* list[TEX_ATLAS_LEAF_LAYERS] = {0};
	size_t count[TEX_ATLAS_LEAF_LAYERS] = {0};
	size_t held = 0;
	unsigned got = 0;
	bool skip = side > TEX_ATLAS_LEAF_MAX_SIDE;
	/* Round 3 (W4): one layer at a time -- decoded, reduced to its light
	 * texels (5 B each, at most 256 a layer), freed -- so the transient is
	 * one decode plus the small lists, whatever the tile size. A layer the
	 * ceiling refuses means NO leaf lights for this pack (normal look):
	 * partial lights would light some leaf kinds and not others. */
	for(size_t k = 0; k < TEX_ATLAS_LEAF_LAYERS && !skip; k++) {
		if(!seasonal_light_tile_allowed(seasonal_current(), s_leaf_tile[k]))
			continue; /* never opened */
		string_t path;
		string_init_printf(path, "%s/seasonal/%s/terrain-lights/%u.png",
						   root, dir, (unsigned)s_leaf_tile[k]);
		const char* why = NULL;
		uint8_t* img = seas_decode_exact(string_get_cstr(path), side, side, true, &why);
		if(img) {
			size_t n = 0;
			for(size_t i = 0; i < side * side; i++)
				n += img[i * 4 + 3] >= 128;
			if(n == 0 || n > TEX_ATLAS_LEAF_MAX_LIGHTS) {
				why = n ? "more than 256 light texels: not a lights layer"
						: "no light texel";
			} else if((list[k] = malloc(n * sizeof(*list[k])))) {
				seas_hold(n * sizeof(*list[k]));
				held += n * sizeof(*list[k]);
				for(size_t i = 0; i < side * side; i++)
					if(img[i * 4 + 3] >= 128) {
						struct tex_atlas_leaf_light* l = &list[k][count[k]++];
						l->x = (uint8_t)(i % side);
						l->y = (uint8_t)(i / side);
						l->r = img[i * 4 + 0];
						l->g = img[i * 4 + 1];
						l->b = img[i * 4 + 2];
					}
				got++;
			} else {
				why = "no memory";
			}
			free(img);
			seas_drop(side * side * 4);
		}
		if(why) {
			s_seas_stats.tiles_refused++;
			fprintf(stderr, "[seasonal] %s refused (%s): no lights on leaf tile %u\n",
					string_get_cstr(path), why, (unsigned)s_leaf_tile[k]);
			if(!strcmp(why, "over the 64 KiB transient ceiling"))
				skip = true;
		}
		string_clear(path);
	}
	if(got == 0 && !skip && side == 16u && sheet && sw == 256u && sh == 256u
	   && tex_seasonal_dir_absent(root, dir)) {
		const char* layers = tex_beta_seasonal_layers(root);
		if(layers) {
			struct bi_season_fb_row rows[8];
			size_t nrows = bi_season_fb_tile_rows(dir, "terrain-lights", rows, 8);
			for(size_t k = 0; k < TEX_ATLAS_LEAF_LAYERS && !skip; k++) {
				if(!seasonal_light_tile_allowed(seasonal_current(), s_leaf_tile[k]))
					continue;
				const struct bi_season_fb_row* r = NULL;
				for(size_t j = 0; j < nrows; j++)
					if(rows[j].index == (unsigned)s_leaf_tile[k]) {
						r = &rows[j];
						break;
					}
				if(!r || !r->layer)
					continue;
				string_t path;
				string_init_printf(path, "%s/%s", layers, r->layer);
				const char* why = NULL;
				uint8_t* img = seas_decode_exact_checked(string_get_cstr(path),
														 16, 16, true, r->sha256,
														 &why);
				if(img) {
					uint8_t masked[16 * 16 * 4];
					const uint8_t* src = img;
					if(r->rule == BI_SFB_LIGHTS) {
						(void)bi_season_fb_mask_lights(sheet, sw, sh, r->index,
													   img, masked);
						src = masked;
					}
					size_t n = 0;
					for(size_t i = 0; i < 16u * 16u; i++)
						n += src[i * 4 + 3] >= 128;
					if(n > 0 && n <= TEX_ATLAS_LEAF_MAX_LIGHTS) {
						if((list[k] = malloc(n * sizeof(*list[k])))) {
							seas_hold(n * sizeof(*list[k]));
							held += n * sizeof(*list[k]);
							for(size_t i = 0; i < 16u * 16u; i++)
								if(src[i * 4 + 3] >= 128) {
									struct tex_atlas_leaf_light* l
										= &list[k][count[k]++];
									l->x = (uint8_t)(i % 16u);
									l->y = (uint8_t)(i / 16u);
									l->r = src[i * 4 + 0];
									l->g = src[i * 4 + 1];
									l->b = src[i * 4 + 2];
								}
							got++;
						}
					}
					free(img);
					seas_drop(16u * 16u * 4u);
				} else if(why && !strcmp(why, "over the 64 KiB transient ceiling")) {
					skip = true;
				}
				string_clear(path);
			}
		}
	}
	if(skip) {
		for(size_t k = 0; k < TEX_ATLAS_LEAF_LAYERS; k++)
			free(list[k]);
		seas_drop(held);
		s_seas_stats.leaf_skipped++;
		fprintf(stderr, "[seasonal] %s: leaf lights skipped for this pack (a "
				"layer exceeds the 64 KiB transient ceiling at %zu px tiles); "
				"normal leaves\n", root, side);
		return;
	}
	for(size_t k = 0; k < TEX_ATLAS_LEAF_LAYERS; k++)
		if(list[k]) {
			tex_atlas_leaf_lights_give((unsigned)k, list[k], count[k], side);
			s_seas_stats.leaf_layers++;
		}
	if(got)
		fprintf(stderr, "[seasonal] %s/seasonal/%s/terrain-lights: %u "
				"leaf light layer(s)\n", root, dir, got);
}

/* Round 4 (Astra r3; scope cut authorised by the lead): is the terrain atlas
 * of a width x height sheet sampled with LINEAR filtering? The same rule as
 * both uploaders (pc/texture.c and wii/texture.c, tex_gfx_load_atlas):
 * render.mipmaps on AND a grid that can carry mip levels -> GL
 * LINEAR_MIPMAP_LINEAR / GX_LIN_MIP_LIN over LOD0..LOD1; otherwise one
 * level, GL_NEAREST / GX_NEAR (Beta's sampler, the default). A leaf light
 * is a cut-out hole in the tinted raw-oak texel with the untinted baked
 * texel under it: exact under nearest sampling, but between texel centres a
 * linear filter blends the hole's alpha 0 with its opaque neighbours, the
 * tinted face passes the alpha test (0.0625) again and covers the light.
 * Dilating the hole would show the baked default green around every light
 * in every biome whose foliage colour differs, and a separate light-only
 * pass needs atlas cells that do not exist (196/196) or a second texture
 * (contract: 0 extra upload bytes). So with linear filtering the leaves
 * stay normal: no layer is read, no hole, no under-quad. */
static bool tex_seasonal_terrain_filtered(size_t width, size_t height) {
	struct tex_atlas_grid grid;
	return config_read_flag(&gstate.config_user, "render.mipmaps", false)
		&& tex_atlas_grid_init(&grid, width, height)
		&& tex_atlas_mip_levels(&grid) > 1;
}

static void tex_seasonal_tiles(const char* root, const char* sub,
							   uint8_t* image, size_t width, size_t height) {
	enum seasonal_season season = seasonal_current();
	const char* dir = seasonal_dir_name(season);
	if(!dir || !root || !sub || !image)
		return;
	const bool terrain = strcmp(sub, "terrain") == 0;
	if(width != height || width < 16 || width % 16 != 0) {
		fprintf(stderr, "[seasonal] %s/%s sheet %zux%zu is not a 16x16 tile "
				"grid: no seasonal tiles\n", root, sub, width, height);
		return;
	}
	const size_t side = width / 16;
	/* r2: the WHOLE folder is listed (no entry cap), so no number of stray
	 * names can hide a tile or a new-layout chest file. Work stays bounded
	 * per entry (a name check into a 32-byte set); the load service runs
	 * every 64 entries. */
	uint8_t present[32] = {0};
	unsigned ignored = 0, entries = 0;
	string_t path;
	string_init_printf(path, "%s/seasonal/%s/%s", root, dir, sub);
	DIR* d = opendir(string_get_cstr(path));
	if(d) {
		s_seas_stats.files_opened++;
		struct dirent* e;
		while((e = readdir(d))) {
			if((++entries & 63u) == 0)
				tex_load_service();
			unsigned idx;
			if(seasonal_tile_name_parse(e->d_name, &idx))
				present[idx >> 3] |= (uint8_t)(1u << (idx & 7u));
			else if(e->d_name[0] != '.')
				ignored++;
		}
		closedir(d);
	}
	tex_load_service();
	unsigned legacy_before = s_seas_stats.legacy_sets_applied;
	/* The legacy set only where the new layout has no chest file at all. */
	if(season == SEASON_CHRISTMAS && terrain) {
		bool any_new = false;
		for(size_t k = 0; k < SEASONAL_CHEST_TILES; k++) {
			unsigned idx = seasonal_chest_tile_index[k];
			any_new = any_new || (present[idx >> 3] >> (idx & 7u)) & 1u;
		}
		if(!any_new)
			tex_seasonal_legacy_chests(root, image, width, height, side);
	}
	unsigned applied = 0, refused = 0;
	for(unsigned idx = 0; idx < 256; idx++) {
		if(!((present[idx >> 3] >> (idx & 7u)) & 1u))
			continue;
		string_t tile_path;
		string_init_printf(tile_path, "%s/%u.png", string_get_cstr(path), idx);
		const char* why = NULL;
		uint8_t* tile = seas_decode_exact(string_get_cstr(tile_path), side,
										  side, true, &why);
		if(tile && seasonal_tile_apply(image, width, height, idx, tile, side,
									   side)) {
			applied++;
		} else {
			refused++;
			fprintf(stderr, "[seasonal] %s refused (%s): normal tile %u\n",
					string_get_cstr(tile_path), why ? why : "vanished", idx);
		}
		if(tile)
			seas_drop(side * side * 4);
		free(tile);
		string_clear(tile_path);
	}
	s_seas_stats.tiles_applied += applied;
	s_seas_stats.tiles_refused += refused;
	s_seas_stats.names_ignored += ignored;
	if(d)
		fprintf(stderr, "[seasonal] %s: %u tile(s) applied, %u refused, %u "
				"other name(s) ignored\n", string_get_cstr(path), applied,
				refused, ignored);
	string_clear(path);
	if(!d && applied == 0 && s_seas_stats.legacy_sets_applied == legacy_before
	   && width == 256u && height == 256u
	   && tex_seasonal_dir_absent(root, dir))
		tex_seasonal_beta_tiles_fallback(root, dir, sub, image, width, height);
	if((season == SEASON_CHRISTMAS || season == SEASON_EASTER) && terrain) {
		if(tex_seasonal_terrain_filtered(width, height)) {
			s_seas_stats.leaf_skipped++;
			fprintf(stderr, "[seasonal] %s: leaf lights off while render.mipmaps "
					"filters the terrain atlas (a light needs the nearest "
					"sampler); normal leaves\n", root);
		} else {
			tex_seasonal_leaf_layers_load(root, dir, side, image, width, height);
		}
	}
}

/* splashes.txt: the selected pack's own, else the bundled one (the same
 * pack-then-bundled order as title/splashes.txt); parsed once into the
 * snapshot (seasonal_splashes_set), so the title never reads the card. */
static void tex_seasonal_splashes(enum seasonal_season season) {
	const char* dir = seasonal_dir_name(season);
	size_t lines = 0;
	/* SEASONAL-EASTER-LOGOS: Holy Week / Easter lines are the per-day table
	 * in seasonal.c (seasonal_day_splash); no file is opened for them. */
	if(season == SEASON_HOLYWEEK || season == SEASON_EASTER)
		dir = NULL;
	if(dir) {
		const char* pack = tex_selected_pack();
		const char* roots[2] = {pack, TEX_DEFAULT_PACK};
		size_t count = strcmp(pack, TEX_DEFAULT_PACK) == 0 ? 1 : 2;
		for(size_t k = 0; k < count && lines == 0; k++) {
			string_t path;
			string_init_printf(path, "%s/seasonal/%s/splashes.txt", roots[k], dir);
			uint8_t* text = NULL;
			size_t n = 0;
			enum seas_read r = seas_read_capped(string_get_cstr(path),
												SEASONAL_SPLASH_MAX_FILE, &text, &n);
			if(r == SEAS_READ_OK) {
				seas_hold(n);
				lines = seasonal_splashes_set(season, (const char*)text, n);
				free(text);
				seas_drop(n);
			}
			if(r != SEAS_READ_ABSENT)
				fprintf(stderr, "[seasonal] %s: %s\n", string_get_cstr(path),
						r == SEAS_READ_TOO_LARGE ? "over the size cap, refused"
						: r != SEAS_READ_OK		 ? "unreadable"
						: lines				 ? "splash lines loaded"
												 : "no usable line");
			string_clear(path);
		}
	}
	if(lines == 0)
		seasonal_splashes_set(season, NULL, 0); /* built-in lines */
	s_seas_stats.splash_lines = (unsigned)lines;
}

void tex_seasonal_refresh(void) {
	/* SEASONAL-ALWAYS-ON (maintainer 2026-11-25): the looks always follow the
	 * date; there is no player switch, and the old config key is never read
	 * (a leftover in config.json is ignored). The force date is debug-only. */
	seasonal_configure(
		config_read_int(&gstate.config_user, "debug.seasonal_force_date", 0));
	enum seasonal_season season = seasonal_refresh();
	tex_atlas_leaf_layers_drop();
	memset(&s_seas_stats, 0, sizeof(s_seas_stats));
	s_seas_live = 0;
	s_seas_stats.season = (int)season;
	s_logo_root[0] = 0;
	s_pack_mob_set = -1; /* EASTER-TEXTURES r2: asked again in this load */
	s_beta_fb_state = -1;
	s_beta_fb_root[0] = '\0';
	s_beta_layers_root[0] = '\0';
	fprintf(stderr, "[seasonal] season %d (0 none, 1 halloween, 2 christmas, "
			"3 holyweek, 4 easter), day class %d\n", (int)season,
			(int)seasonal_current_day_class());
	tex_seasonal_splashes(season);
}

/* ---- SEASONAL-EASTER-LOGOS: title logo frames ---- */

void tex_title_logo_frames_drop(void) {
	for(unsigned k = 0; k < SEASONAL_LOGO_EXTRA_FRAMES; k++)
		if(s_logo_frames[k].data)
			tex_gfx_clear(&s_logo_frames[k]);
	s_logo_frames_n = 0;
}

static void tex_title_logo_frames_load(void) {
	enum seasonal_day_class c = seasonal_current_day_class();
	unsigned n = seasonal_logo_frame_count(c);
	const char* dir = seasonal_dir_name(seasonal_current());
	tex_title_logo_frames_drop();
	if(n < 2 || !dir || !s_logo_root[0] || !texture_title_logo.data)
		return; /* static class, Off, or the static logo is not seasonal */
	size_t w = texture_title_logo.width, h = texture_title_logo.height;
	for(unsigned k = 1; k < n; k++) {
		string_t path;
		string_init_printf(path, "%s/seasonal/%s/%s", s_logo_root, dir,
						   seasonal_logo_frame_sub(c, k));
		const char* why = NULL;
		uint8_t* img = seas_decode_exact(string_get_cstr(path), w, h, false, &why);
		s_seas_stats.files_opened++;
		bool ok = img != NULL;
		if(ok && tex_logo_alpha_hash(img, w, h) != s_logo_alpha) {
			why = "alpha differs from the static logo";
			ok = false;
		}
		if(ok) {
			/* tex_gfx_load owns img from here, on success or failure */
			ok = tex_gfx_load(&s_logo_frames[k - 1], img, w, h, TEX_FMT_RGBA32,
							  false);
			img = NULL;
			if(!ok)
				why = "upload failed (out of memory)";
		}
		free(img);
		if(!ok) {
			fprintf(stderr, "[seasonal] logo frame %s refused (%s): static logo "
					"only\n", string_get_cstr(path), why ? why : "absent");
			string_clear(path);
			tex_title_logo_frames_drop(); /* atomic: all frames or none */
			s_seas_stats.whole_refused++;
			return;
		}
		string_clear(path);
	}
	s_logo_frames_n = n - 1;
	fprintf(stderr, "[seasonal] logo animation: %u frames resident (%zu B extra)\n",
			n, (size_t)(n - 1) * w * h * 4);
}

unsigned tex_title_logo_frame_count(void) {
	if(!texture_title_logo.data)
		return 0;
	return 1 + s_logo_frames_n;
}

const struct tex_gfx* tex_title_logo_frame(unsigned k) {
	if(k == 0)
		return texture_title_logo.data ? &texture_title_logo : NULL;
	if(k <= s_logo_frames_n)
		return &s_logo_frames[k - 1];
	return NULL;
}

bool tex_gfx_load_file(struct tex_gfx* tex, const char* filename,
					   enum tex_format type, bool linear) {
	assert(filename);

	size_t width, height;
	void* img = tex_read_gfx(filename, &width, &height, type);

	if(!img) {
		/* Optional assets intentionally stay NULL when neither pack has them.
		 * Clear a prior pack's image instead of silently mixing packs. */
		tex_gfx_clear(tex);
		return true;
	}

	/* Beta 1.7.3 (RenderGlobal.java:1322) runs ImageBufferDownload.parseUserSkin
	 * only on custom/user skins, never on pack mob/char.png. */
	return tex_gfx_load(tex, img, width, height, type, linear);
}

/* The pack selector's per-row thumbnail. See texture.h for the contract; the
 * two things this file has to get exactly right are the ROOT and the BUFFER.
 *
 * ROOT: `pack_root` is used verbatim -- no config read, no TEX_DEFAULT_PACK
 * fallback chain. A row that names the bundled pack passes "assets" itself, so
 * a pack that ships neither file falls back to the caller's neutral tile
 * instead of quietly showing the DEFAULT pack's art under another pack's name.
 *
 * BUFFER: the decoded image is ours until we hand `small` to tex_gfx_load,
 * which OWNS it from that call on -- PC keeps it as tex->data, Wii converts it
 * and free()s it, and BOTH free it on every failure path. So `small` is never
 * touched after the call, on either outcome, and the only buffer we free is
 * the full-size decode. */
void tex_preview_source(bool atlas, size_t width, size_t height, size_t* x,
						size_t* y, size_t* w, size_t* h) {
	*x = *y = 0;
	*w = width;
	*h = height;
	if(atlas) {
		/* Beta's terrain.png: column 3, row 0 = the grass block's side. */
		*w = width / 16;
		*h = height / 16;
		*x = 3 * *w;
	}
}

/* One texel of atlas cell `cell` at 16ths (u, v), nearest. */
static const uint8_t* preview_cell_texel(const uint8_t* atlas, size_t width,
										 size_t height, int cell, int u, int v) {
	size_t cw = width / 16, ch = height / 16;
	size_t x = (size_t)(cell % 16) * cw + (size_t)u * cw / 16;
	size_t y = (size_t)(cell / 16) * ch + (size_t)v * ch / 16;
	return atlas + (y * width + x) * 4;
}

/* Which texel each pixel of the 32 x 32 block shows: 0xFFFF = outside the
 * block, else face << 8 | v << 4 | u (face 0 = top, 1 = left, 2 = right; u, v
 * in 16ths of the face). It is the pictures' renderer itself, tabulated:
 * creative-disc-1111/render.py iso() draws every face texel as a filled quad
 * (half width 15, top face 7.5 rows deep, sides 16.5 rows tall; top, left,
 * right, a later quad wins), and this is the texel left on each pixel. */
static const uint16_t preview_block_map[32 * 32] = {
	0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x0020, 0x0010, 0x0011, 0x0002, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
	0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x0040, 0x0030, 0x0031, 0x0021, 0x0022, 0x0013, 0x0003, 0x0004, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
	0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x0060, 0x0050, 0x0051, 0x0041, 0x0042, 0x0032, 0x0033, 0x0024, 0x0014, 0x0015, 0x0005, 0x0006, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
	0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x0080, 0x0070, 0x0071, 0x0061, 0x0062, 0x0052, 0x0053, 0x0043, 0x0044, 0x0035, 0x0025, 0x0026, 0x0016, 0x0017, 0x0007, 0x0008, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
	0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x00A0, 0x0090, 0x0091, 0x0081, 0x0082, 0x0072, 0x0073, 0x0063, 0x0064, 0x0054, 0x0055, 0x0046, 0x0036, 0x0037, 0x0027, 0x0028, 0x0018, 0x0019, 0x0009, 0x000A, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
	0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x00C0, 0x00B0, 0x00B1, 0x00A1, 0x00A2, 0x0092, 0x0093, 0x0083, 0x0084, 0x0074, 0x0075, 0x0065, 0x0066, 0x0057, 0x0047, 0x0048, 0x0038, 0x0039, 0x0029, 0x002A, 0x001A, 0x001B, 0x000B, 0x000C, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
	0xFFFF, 0xFFFF, 0x00E0, 0x00D0, 0x00D1, 0x00C1, 0x00C2, 0x00B2, 0x00B3, 0x00A3, 0x00A4, 0x0094, 0x0095, 0x0085, 0x0086, 0x0076, 0x0077, 0x0068, 0x0058, 0x0059, 0x0049, 0x004A, 0x003A, 0x003B, 0x002B, 0x002C, 0x001C, 0x001D, 0x000D, 0x000E, 0xFFFF, 0xFFFF,
	0xFFFF, 0x0101, 0x00F1, 0x00F2, 0x00E2, 0x00E3, 0x00D3, 0x00D4, 0x00C4, 0x00C5, 0x00B5, 0x00B6, 0x00A6, 0x00A7, 0x0097, 0x0098, 0x0089, 0x0079, 0x007A, 0x006A, 0x006B, 0x005B, 0x005C, 0x004C, 0x004D, 0x003D, 0x003E, 0x002E, 0x002F, 0x001F, 0x020F, 0x020F,
	0xFFFF, 0x0110, 0x0102, 0x0103, 0x00F3, 0x00F4, 0x00E4, 0x00E5, 0x00D5, 0x00D6, 0x00C6, 0x00C7, 0x00B7, 0x00B8, 0x00A8, 0x00A9, 0x009A, 0x008A, 0x008B, 0x007B, 0x007C, 0x006C, 0x006D, 0x005D, 0x005E, 0x004E, 0x004F, 0x003F, 0x020D, 0x020E, 0x020F, 0x021F,
	0xFFFF, 0x0120, 0x0112, 0x0113, 0x0104, 0x0105, 0x00F5, 0x00F6, 0x00E6, 0x00E7, 0x00D7, 0x00D8, 0x00C8, 0x00C9, 0x00B9, 0x00BA, 0x00AB, 0x009B, 0x009C, 0x008C, 0x008D, 0x007D, 0x007E, 0x006E, 0x006F, 0x005F, 0x020B, 0x020C, 0x021D, 0x021E, 0x021F, 0x022F,
	0xFFFF, 0x0130, 0x0122, 0x0123, 0x0114, 0x0115, 0x0106, 0x0107, 0x00F7, 0x00F8, 0x00E8, 0x00E9, 0x00D9, 0x00DA, 0x00CA, 0x00CB, 0x00BC, 0x00AC, 0x00AD, 0x009D, 0x009E, 0x008E, 0x008F, 0x007F, 0x0209, 0x020A, 0x021B, 0x021C, 0x022D, 0x022E, 0x022F, 0x023F,
	0xFFFF, 0x0140, 0x0132, 0x0123, 0x0124, 0x0125, 0x0116, 0x0117, 0x0108, 0x0109, 0x00F9, 0x00FA, 0x00EA, 0x00EB, 0x00DB, 0x00DC, 0x00CD, 0x00BD, 0x00BE, 0x00AE, 0x00AF, 0x009F, 0x0207, 0x0208, 0x0219, 0x021A, 0x022B, 0x022C, 0x022D, 0x023E, 0x023F, 0x024F,
	0xFFFF, 0x0150, 0x0142, 0x0133, 0x0134, 0x0135, 0x0126, 0x0127, 0x0118, 0x0119, 0x010A, 0x010B, 0x00FB, 0x00FC, 0x00EC, 0x00ED, 0x00DE, 0x00CE, 0x00CF, 0x00BF, 0x0205, 0x0206, 0x0217, 0x0218, 0x0229, 0x022A, 0x023B, 0x023C, 0x023D, 0x024E, 0x024F, 0x025F,
	0xFFFF, 0x0160, 0x0152, 0x0143, 0x0144, 0x0145, 0x0136, 0x0137, 0x0128, 0x0129, 0x011A, 0x011B, 0x010C, 0x010D, 0x00FD, 0x00FE, 0x00EF, 0x00DF, 0x0203, 0x0204, 0x0215, 0x0216, 0x0227, 0x0228, 0x0239, 0x023A, 0x024B, 0x024C, 0x024D, 0x025E, 0x025F, 0x026F,
	0xFFFF, 0x0170, 0x0162, 0x0153, 0x0154, 0x0145, 0x0146, 0x0147, 0x0138, 0x0139, 0x012A, 0x012B, 0x011C, 0x011D, 0x010E, 0x010F, 0x0201, 0x0202, 0x0213, 0x0214, 0x0225, 0x0226, 0x0237, 0x0238, 0x0249, 0x024A, 0x024B, 0x025C, 0x025D, 0x026E, 0x026F, 0x027F,
	0xFFFF, 0x0180, 0x0172, 0x0163, 0x0164, 0x0155, 0x0156, 0x0157, 0x0148, 0x0149, 0x013A, 0x013B, 0x012C, 0x012D, 0x011E, 0x011F, 0x0211, 0x0212, 0x0223, 0x0224, 0x0235, 0x0236, 0x0247, 0x0248, 0x0259, 0x025A, 0x025B, 0x026C, 0x026D, 0x027E, 0x027F, 0x028F,
	0xFFFF, 0x0190, 0x0182, 0x0173, 0x0174, 0x0165, 0x0166, 0x0167, 0x0158, 0x0159, 0x014A, 0x014B, 0x013C, 0x013D, 0x012E, 0x012F, 0x0221, 0x0222, 0x0233, 0x0234, 0x0245, 0x0246, 0x0257, 0x0258, 0x0269, 0x026A, 0x026B, 0x027C, 0x027D, 0x028E, 0x028F, 0x029F,
	0xFFFF, 0x01A0, 0x0192, 0x0183, 0x0184, 0x0175, 0x0176, 0x0167, 0x0168, 0x0169, 0x015A, 0x015B, 0x014C, 0x014D, 0x013E, 0x013F, 0x0231, 0x0232, 0x0243, 0x0244, 0x0255, 0x0256, 0x0267, 0x0268, 0x0269, 0x027A, 0x027B, 0x028C, 0x028D, 0x029E, 0x029F, 0x02AF,
	0xFFFF, 0x01B0, 0x01A2, 0x0193, 0x0194, 0x0185, 0x0186, 0x0177, 0x0178, 0x0179, 0x016A, 0x016B, 0x015C, 0x015D, 0x014E, 0x014F, 0x0241, 0x0242, 0x0253, 0x0254, 0x0265, 0x0266, 0x0277, 0x0278, 0x0279, 0x028A, 0x028B, 0x029C, 0x029D, 0x02AE, 0x02AF, 0x02BF,
	0xFFFF, 0x01C0, 0x01B2, 0x01A3, 0x01A4, 0x0195, 0x0196, 0x0187, 0x0188, 0x0189, 0x017A, 0x017B, 0x016C, 0x016D, 0x015E, 0x015F, 0x0251, 0x0252, 0x0263, 0x0264, 0x0275, 0x0276, 0x0287, 0x0288, 0x0289, 0x029A, 0x029B, 0x02AC, 0x02AD, 0x02BE, 0x02BF, 0x02CF,
	0xFFFF, 0x01D0, 0x01C2, 0x01B3, 0x01B4, 0x01A5, 0x01A6, 0x0197, 0x0198, 0x0189, 0x018A, 0x018B, 0x017C, 0x017D, 0x016E, 0x016F, 0x0261, 0x0262, 0x0273, 0x0274, 0x0285, 0x0286, 0x0287, 0x0298, 0x0299, 0x02AA, 0x02AB, 0x02BC, 0x02BD, 0x02CE, 0x02CF, 0x02DF,
	0xFFFF, 0x01E0, 0x01D2, 0x01C3, 0x01C4, 0x01B5, 0x01B6, 0x01A7, 0x01A8, 0x0199, 0x019A, 0x019B, 0x018C, 0x018D, 0x017E, 0x017F, 0x0271, 0x0272, 0x0283, 0x0284, 0x0295, 0x0296, 0x0297, 0x02A8, 0x02A9, 0x02BA, 0x02BB, 0x02CC, 0x02CD, 0x02DE, 0x02DF, 0x02EF,
	0xFFFF, 0x01F0, 0x01E2, 0x01D3, 0x01D4, 0x01C5, 0x01C6, 0x01B7, 0x01B8, 0x01A9, 0x01AA, 0x01AB, 0x019C, 0x019D, 0x018E, 0x018F, 0x0281, 0x0282, 0x0293, 0x0294, 0x02A5, 0x02A6, 0x02A7, 0x02B8, 0x02B9, 0x02CA, 0x02CB, 0x02DC, 0x02DD, 0x02EE, 0x02EF, 0x02FF,
	0xFFFF, 0x01F1, 0x01F2, 0x01E3, 0x01E4, 0x01D5, 0x01D6, 0x01C7, 0x01C8, 0x01B9, 0x01BA, 0x01AB, 0x01AC, 0x01AD, 0x019E, 0x019F, 0x0291, 0x0292, 0x02A3, 0x02A4, 0x02A5, 0x02B6, 0x02B7, 0x02C8, 0x02C9, 0x02DA, 0x02DB, 0x02EC, 0x02ED, 0x02FE, 0x02FF, 0x02FF,
	0xFFFF, 0x01F1, 0x01F2, 0x01F3, 0x01F4, 0x01E5, 0x01E6, 0x01D7, 0x01D8, 0x01C9, 0x01CA, 0x01BB, 0x01BC, 0x01BD, 0x01AE, 0x01AF, 0x02A1, 0x02A2, 0x02B3, 0x02B4, 0x02B5, 0x02C6, 0x02C7, 0x02D8, 0x02D9, 0x02EA, 0x02EB, 0x02FC, 0x02FD, 0x02FE, 0x02FF, 0x02FF,
	0xFFFF, 0xFFFF, 0xFFFF, 0x01F3, 0x01F4, 0x01F5, 0x01F6, 0x01E7, 0x01E8, 0x01D9, 0x01DA, 0x01CB, 0x01CC, 0x01CD, 0x01BE, 0x01BF, 0x02B1, 0x02B2, 0x02C3, 0x02C4, 0x02C5, 0x02D6, 0x02D7, 0x02E8, 0x02E9, 0x02FA, 0x02FB, 0x02FC, 0x02FD, 0xFFFF, 0xFFFF, 0xFFFF,
	0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x01F5, 0x01F6, 0x01F7, 0x01F8, 0x01E9, 0x01EA, 0x01DB, 0x01DC, 0x01CD, 0x01CE, 0x01CF, 0x02C1, 0x02C2, 0x02C3, 0x02D4, 0x02D5, 0x02E6, 0x02E7, 0x02F8, 0x02F9, 0x02FA, 0x02FB, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
	0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x01F7, 0x01F8, 0x01F9, 0x01FA, 0x01EB, 0x01EC, 0x01DD, 0x01DE, 0x01DF, 0x02D1, 0x02D2, 0x02D3, 0x02E4, 0x02E5, 0x02F6, 0x02F7, 0x02F8, 0x02F9, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
	0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x01F9, 0x01FA, 0x01FB, 0x01FC, 0x01ED, 0x01EE, 0x01EF, 0x02E1, 0x02E2, 0x02E3, 0x02F4, 0x02F5, 0x02F6, 0x02F7, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
	0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x01FB, 0x01FC, 0x01FD, 0x01FE, 0x01EF, 0x02E1, 0x02F2, 0x02F3, 0x02F4, 0x02F5, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
	0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x01FD, 0x01FE, 0x01FF, 0x02F1, 0x02F2, 0x02F3, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
	0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x01FF, 0x02F1, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
};

void tex_preview_block(const uint8_t* atlas, size_t width, size_t height,
					   uint8_t* out) {
	assert(atlas && out && TEX_PREVIEW_DIM == 32);
	static const uint8_t grass[3] = {124, 189, 80};
	memset(out, 0, 32 * 32 * 4);
	for(int k = 0; k < 32 * 32; k++) {
		uint16_t m = preview_block_map[k];
		if(m == 0xFFFF)
			continue;
		int face = m >> 8, u = m & 15, v = (m >> 4) & 15;
		const uint8_t* t = preview_cell_texel(atlas, width, height,
											  face == 0 ? 0 : 3, u, v);
		if(t[3] < 128)
			continue;
		uint8_t* o = out + k * 4;
		for(int c = 0; c < 3; c++)
			/* the grass top is a grey map the game tints; the renderer's
			 * side shades are int(p * 0.80) and int(p * 0.60) */
			o[c] = (uint8_t)(face == 0 ? t[c] * grass[c] / 255
							 : face == 1 ? t[c] * 4 / 5 : t[c] * 3 / 5);
		o[3] = 255;
	}
}

bool tex_preview_load(struct tex_gfx* tex, const char* pack_root) {
	assert(tex);
	if(!tex)
		return false;
	tex_gfx_clear(tex);
	if(!pack_root || !*pack_root)
		return false;

	static const char* const preview_names[2] = {"pack.png", "terrain.png"};
	for(size_t k = 0; k < 2; k++) {
		string_t path;
		string_init_printf(path, "%s/%s", pack_root, preview_names[k]);
		size_t w = 0, h = 0;
		enum tex_png_decode_status status;
		uint8_t* img = tex_png_decode32_bounded(string_get_cstr(path), 1024, 1024,
												&w, &h, &status);
		string_clear(path);
		if(!img)
			continue; /* absent or rejected: try the next name, then give up */
		if(!tex_image_dimensions_valid(w, h)) {
			free(img);
			continue;
		}
		/* WHAT we downsample, per the approved prototype (studio.css:36-37,
		 * pack-style.css:24): the card shows ONE BLOCK, not a mosaic.
		 *
		 * pack.png is the pack author's DELIBERATE cover art -- a whole picture
		 * composed for this slot -- so it is scaled in full. That is the native
		 * adaptation of the prototype's <img> thumbnail: the web mock had a
		 * single authored image per card, and a pack that ships one gets it
		 * shown as authored, overriding the atlas-cell rule below.
		 *
		 * terrain.png is the FALLBACK and is an atlas, never cover art. A
		 * whole-atlas thumbnail reads as noise, so only ONE cell of the 16x16
		 * grid is sampled: the grass block's SIDE (tex_preview_source; r20 P20
		 * packs draws a grass block on every row -- the top-left cell used
		 * before is Beta's grass TOP, a grey map the game tints, and read as
		 * grey noise for Beta and Isabella II). A sheet whose extent is not a
		 * multiple of 16 is not that grid; it is skipped rather than sliced at
		 * a wrong stride. No global/active atlas is consulted: the bytes come
		 * from THIS row's own file. */
		size_t src_x = 0, src_y = 0, src_w = w, src_h = h;
		bool atlas = strcmp(preview_names[k], "terrain.png") == 0;
		if(atlas && (w % 16 != 0 || h % 16 != 0)) {
			free(img);
			continue;
		}
		size_t dim = (size_t)TEX_PREVIEW_DIM;
		uint8_t* small = malloc(dim * dim * 4);
		if(!small) {
			free(img);
			return false;
		}
		if(atlas) {
			/* DESIGN-GAPS-2 round 2: the picture's grass BLOCK, baked from
			 * this pack's own sheet (it was the flat side cell) */
			tex_preview_block(img, w, h, small);
			free(img);
			return tex_gfx_load(tex, small, dim, dim, TEX_FMT_RGBA16, false);
		}
		/* NEAREST, not a box filter: block art is blocky on purpose, averaging
		 * only muddies it -- and this must stay cheap enough to run on a menu
		 * transition. Both indices stay strictly inside the sampled region
		 * (y < dim => src_y + y*src_h/dim < src_y + src_h <= h); the row stride
		 * below is the full image width. */
		for(size_t y = 0; y < dim; y++) {
			size_t sy = src_y + y * src_h / dim;
			for(size_t x = 0; x < dim; x++) {
				size_t sx = src_x + x * src_w / dim;
				memcpy(small + (y * dim + x) * 4, img + (sy * w + sx) * 4, 4);
			}
		}
		free(img);
		/* 32x32 satisfies GX's 4-aligned RGB5A3 tiles (tex_gfx_dimensions_valid);
		 * nonmipmap + GX_NEAR keeps the blocky pack look the card wants. */
		return tex_gfx_load(tex, small, dim, dim, TEX_FMT_RGBA16, false);
	}
	return false;
}

/* ---- BG-BAKE-1028 task 3: generated menu-backdrop cache ------------------
 *
 * Resolution of gui/menu-background.png (texture_menu_background):
 *   1. the bundled pack ("assets"): its own file, unchanged behaviour;
 *   2. any other pack that ships gui/menu-background.png: that AUTHOR art,
 *      verbatim -- never replaced, never written;
 *   3. otherwise this pack's GENERATED backdrop, only if its identity
 *      verifies (below);
 *   4. otherwise nothing: the screens draw the pack's own dirt (gutil_bg).
 *      The bundled scenery is never shown under another pack's name.
 *
 * The generated cache lives apart from author art, in
 *   <pack>/.cavewii/backdrop/menu-background.png   (the 1024x576 bake)
 *   <pack>/.cavewii/backdrop/menu-background.id    (its identity record)
 * The identity record marks the PNG as generated and binds it to
 *   recipe version (BACKDROP_BAKE_RECIPE_VERSION) + output size + an FNV-1a
 *   digest over the pack-resolved bytes of every file the bake's frame
 *   samples (TEX_BACKDROP_INPUTS) + the PNG's own size and digest.
 * A record that is missing, unparsable, for another recipe/pack content, or
 * whose PNG is absent/short/different is rejected (state STALE/CORRUPT/
 * MISSING), so an interrupted publication can never be shown after reboot.
 *
 * Publication (tex_backdrop_publish): encode in memory; write png.tmp and
 * id.tmp with every fwrite/fflush/fclose checked; then set the old .id and
 * the old .png aside as .bak (the cache is now invalid, never half-valid),
 * rename the new .png in, and the new .id last -- the .id rename is the
 * single commit point. Any failure puts the old pair back, removes the
 * temporaries and reports a reason; nothing is retried here (see bd_rename
 * and bd_settle_pair for the states a failure or a power cut can leave). */

#define TEX_BACKDROP_DIR ".cavewii/backdrop"
#define TEX_BACKDROP_PNG TEX_BACKDROP_DIR "/menu-background.png"
#define TEX_BACKDROP_ID TEX_BACKDROP_DIR "/menu-background.id"
#define TEX_BACKDROP_AUTHOR_FILE "gui/menu-background.png"
#define TEX_BACKDROP_ID_MAGIC "CWBACKDROP generated 1"

/* Every pack file the bake's frame samples: the terrain atlas, the liquid
 * animation strip, the biome colormaps, clouds, sun and moon. A byte change
 * in any of them (or in the bundled file it falls back to) changes the
 * identity and invalidates the cache. */
static const char* const tex_backdrop_inputs[] = {
	"terrain.png",
	"anim.png",
	"misc/grasscolor.png",
	"misc/foliagecolor.png",
	"environment/clouds.png",
	"terrain/sun.png",
	"terrain/moon.png",
};

enum tex_backdrop_state {
	TEX_BACKDROP_BUNDLED = 0, /* the bundled pack: its own shipped art */
	TEX_BACKDROP_AUTHOR,      /* pack ships gui/menu-background.png */
	TEX_BACKDROP_CACHED,      /* verified generated backdrop */
	TEX_BACKDROP_MISSING,     /* nothing generated yet */
	TEX_BACKDROP_STALE,       /* generated for another recipe/pack content */
	TEX_BACKDROP_CORRUPT,     /* record/PNG pair incomplete or mismatched */
};

enum tex_backdrop_publish_result {
	TEX_BACKDROP_PUBLISHED = 0,
	TEX_BACKDROP_ERR_AUTHOR,  /* refused: the pack ships its own art */
	TEX_BACKDROP_ERR_INPUT,   /* wrong size / no pixels */
	TEX_BACKDROP_ERR_ALLOC,   /* encode workspace */
	TEX_BACKDROP_ERR_DIR,     /* cannot create the cache folder */
	TEX_BACKDROP_ERR_OPEN,    /* cannot create a file (read-only card) */
	TEX_BACKDROP_ERR_WRITE,   /* short write / flush failure (card full) */
	TEX_BACKDROP_ERR_CLOSE,   /* close failed (data not committed) */
	TEX_BACKDROP_ERR_RENAME,  /* publish step failed */
};

/* Runtime-armed test seam: fail the n-th file operation of the given kind
 * (0 = off), or stop a publication after `stop_after` completed steps
 * (texture.h, tex_backdrop_test_stop_after; 0 = off) to model a power cut
 * at each boundary. Never armed by the engine. */
enum tex_backdrop_test_op {
	TEX_BACKDROP_OP_ALLOC,
	TEX_BACKDROP_OP_OPEN,
	TEX_BACKDROP_OP_WRITE,
	TEX_BACKDROP_OP_CLOSE,
	TEX_BACKDROP_OP_RENAME,
	TEX_BACKDROP_OP_COUNT,
};
static unsigned s_bd_fail_at[TEX_BACKDROP_OP_COUNT];
static unsigned s_bd_stop_after;
void tex_backdrop_test_fail(int op, unsigned nth) {
	if(op >= 0 && op < TEX_BACKDROP_OP_COUNT) s_bd_fail_at[op] = nth;
}
void tex_backdrop_test_stop_after(unsigned step) {
	s_bd_stop_after = step;
}
static bool bd_op_ok(enum tex_backdrop_test_op op) {
	if(!s_bd_fail_at[op]) return true;
	return --s_bd_fail_at[op] != 0;
}

static uint64_t bd_fnv(uint64_t h, const void* data, size_t n) {
	const uint8_t* p = data;
	for(size_t i = 0; i < n; i++) {
		h ^= p[i];
		h *= UINT64_C(0x100000001b3);
	}
	return h;
}
#define BD_FNV_INIT UINT64_C(0xcbf29ce484222325)

static uint64_t bd_fnv_u32(uint64_t h, uint32_t v) {
	uint8_t b[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8),
					(uint8_t)v};
	return bd_fnv(h, b, 4);
}

/* Size + digest of one file; false if it cannot be opened. */
static bool bd_hash_file(const char* path, uint32_t* size, uint64_t* digest) {
	FILE* f = fopen(path, "rb");
	if(!f) return false;
	static uint8_t buf[4096];
	uint64_t h = BD_FNV_INIT;
	uint32_t n = 0;
	size_t got;
	while((got = fread(buf, 1, sizeof(buf), f)) > 0) {
		h = bd_fnv(h, buf, got);
		n += (uint32_t)got;
		tex_load_service();
	}
	bool ok = !ferror(f);
	fclose(f);
	*size = n;
	*digest = h;
	return ok;
}

static bool bd_is_default(const char* pack) {
	return !pack || !*pack || strcmp(pack, TEX_DEFAULT_PACK) == 0;
}

static void bd_path(char* out, size_t size, const char* pack, const char* rel) {
	snprintf(out, size, "%s/%s", pack, rel);
}

static bool bd_exists(const char* path) {
	FILE* f = fopen(path, "rb");
	if(!f) return false;
	fclose(f);
	return true;
}

/* The pack's content identity for the bake: recipe + output size + every
 * input as the loader resolves it (pack copy first, else the bundled one). */
uint64_t tex_backdrop_identity(const char* pack) {
	uint64_t h = bd_fnv(BD_FNV_INIT, "CWBD", 4);
	h = bd_fnv_u32(h, BACKDROP_BAKE_RECIPE_VERSION);
	h = bd_fnv_u32(h, BACKDROP_BAKE_OUT_W);
	h = bd_fnv_u32(h, BACKDROP_BAKE_OUT_H);
	for(size_t k = 0; k < sizeof(tex_backdrop_inputs)
			/ sizeof(tex_backdrop_inputs[0]); k++) {
		const char* name = tex_backdrop_inputs[k];
		h = bd_fnv(h, name, strlen(name) + 1);
		const char* roots[2] = {pack, TEX_DEFAULT_PACK};
		uint32_t tag = 0xFFFFFFFFu, size = 0;
		uint64_t digest = 0;
		for(uint32_t r = 0; r < 2; r++) {
			char path[700];
			bd_path(path, sizeof(path), roots[r], name);
			if(bd_hash_file(path, &size, &digest)) {
				tag = r;
				break;
			}
		}
		h = bd_fnv_u32(h, tag);
		h = bd_fnv_u32(h, size);
		h = bd_fnv(h, &digest, sizeof(digest));
	}
	return h;
}

static bool bd_author_present(const char* pack, bool nether) {
	char path[700];
	bd_path(path, sizeof(path), pack, nether ? "gui/nether-background.png" : TEX_BACKDROP_AUTHOR_FILE);
	return bd_exists(path);
}

/* Public entry points (texture.h) take/return int: enum tex_backdrop_state. */
int tex_scene_backdrop_state_of(const char* pack, bool nether) {
	if(bd_is_default(pack)) return TEX_BACKDROP_BUNDLED;
	if(bd_author_present(pack, nether)) return TEX_BACKDROP_AUTHOR;
	char id_path[700], png_path[700];
	bd_path(id_path, sizeof(id_path), pack, nether ? TEX_BACKDROP_DIR "/nether-background.id" : TEX_BACKDROP_ID);
	bd_path(png_path, sizeof(png_path), pack, nether ? TEX_BACKDROP_DIR "/nether-background.png" : TEX_BACKDROP_PNG);
	FILE* f = fopen(id_path, "rb");
	if(!f)
		return bd_exists(png_path) ? TEX_BACKDROP_CORRUPT : TEX_BACKDROP_MISSING;
	char magic[64] = {0};
	unsigned recipe = 0, w = 0, h = 0;
	unsigned long png_size = 0;
	unsigned long long pack_id = 0, png_digest = 0;
	bool parsed = fgets(magic, sizeof(magic), f) != NULL
		&& fscanf(f, "recipe %u\nsize %ux%u\npack %16llx\npng %lu %16llx\n",
				  &recipe, &w, &h, &pack_id, &png_size, &png_digest) == 6;
	fclose(f);
	size_t ml = strlen(magic);
	while(ml && (magic[ml - 1] == '\n' || magic[ml - 1] == '\r')) magic[--ml] = 0;
	if(!parsed || strcmp(magic, TEX_BACKDROP_ID_MAGIC) != 0)
		return TEX_BACKDROP_CORRUPT;
	if(recipe != BACKDROP_BAKE_RECIPE_VERSION || w != BACKDROP_BAKE_OUT_W
	   || h != BACKDROP_BAKE_OUT_H
	   || (uint64_t)pack_id != tex_backdrop_identity(pack))
		return TEX_BACKDROP_STALE;
	uint32_t size = 0;
	uint64_t digest = 0;
	if(!bd_hash_file(png_path, &size, &digest) || size != png_size
	   || digest != (uint64_t)png_digest)
		return TEX_BACKDROP_CORRUPT;
	return TEX_BACKDROP_CACHED;
}

const char* tex_backdrop_publish_reason(int r) {
	switch((enum tex_backdrop_publish_result)r) {
		case TEX_BACKDROP_PUBLISHED: return "Background saved.";
		case TEX_BACKDROP_ERR_AUTHOR: return "This pack has its own background.";
		case TEX_BACKDROP_ERR_INPUT: return "Background picture was incomplete.";
		case TEX_BACKDROP_ERR_ALLOC: return "Not enough memory to save the background.";
		case TEX_BACKDROP_ERR_DIR:
		case TEX_BACKDROP_ERR_OPEN:
			return storage_message("SD card is locked or full.",
								   "USB drive is locked or full.");
		case TEX_BACKDROP_ERR_WRITE:
		case TEX_BACKDROP_ERR_CLOSE:
			return storage_message("SD card is full or failed to write.",
								   "USB drive is full or failed to write.");
		case TEX_BACKDROP_ERR_RENAME:
			return storage_message("SD card refused to save the background.",
								   "USB drive refused to save the background.");
	}
	return "Background could not be saved.";
}

static bool bd_mkdir(const char* path) {
#ifdef _WIN32
	int r = _mkdir(path);
#else
	int r = mkdir(path, 0777);
#endif
	if(r == 0) return true;
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static enum tex_backdrop_publish_result bd_write_file(const char* path,
	const void* data, size_t len) {
	if(!bd_op_ok(TEX_BACKDROP_OP_OPEN)) return TEX_BACKDROP_ERR_OPEN;
	FILE* f = fopen(path, "wb");
	if(!f) return TEX_BACKDROP_ERR_OPEN;
	bool ok = true;
	for(size_t off = 0; off < len && ok;) {
		size_t n = len - off;
		if(n > 16384) n = 16384;
		ok = bd_op_ok(TEX_BACKDROP_OP_WRITE)
			&& fwrite((const uint8_t*)data + off, 1, n, f) == n;
		off += n;
		tex_load_service();
	}
	ok = (fflush(f) == 0) && ok;
	tex_load_service();
	bool closed = bd_op_ok(TEX_BACKDROP_OP_CLOSE);
	closed = (fclose(f) == 0) && closed;
	tex_load_service();
	if(!ok) return TEX_BACKDROP_ERR_WRITE;
	if(!closed) return TEX_BACKDROP_ERR_CLOSE;
	return TEX_BACKDROP_PUBLISHED;
}

/* LODEPNG-SWEEP (Astra r1-r3, r4): rename() cannot replace an existing file
 * on MSVCRT or libfat, so a commit never renames onto an existing name and
 * never deletes the previous pair before the new one is complete:
 *   1 .id -> .id.bak   2 .png -> .png.bak   3 .png.tmp -> .png
 *   4 .id.tmp -> .id   5 remove .png.bak     6 remove .id.bak
 * Three rules make every state on the card decidable from which of the four
 * names exist (bd_settle_pair), with no flags carried in memory:
 * - a .bak only ever holds a file of the OLD pair, and .id.bak is only made
 *   while the old PNG exists (a stray .id with no PNG is removed, not set
 *   aside), so a new PNG is in place only beside .png.bak or with no .bak;
 * - a .id is the LAST file to arrive, both ways: the new .id after the new
 *   PNG (step 4), the old .id after the old PNG is back (rollback). So
 *   "PNG and .id both in place" always means a complete, matching pair;
 * - a file is deleted only when it is the uncommitted new one standing in
 *   the way of its own .bak, or a .bak beside a complete pair. */
static bool bd_rename(const char* from, const char* to) {
	return bd_op_ok(TEX_BACKDROP_OP_RENAME) && rename(from, to) == 0;
}

/* Existence that tells "absent" from "could not tell" (EIO, ENOMEM, ...). */
enum bd_probe { BD_ABSENT, BD_PRESENT, BD_UNKNOWN };
static enum bd_probe bd_probe(const char* path) {
	struct stat st;
	errno = 0;
	if(stat(path, &st) == 0)
		return BD_PRESENT;
	return errno == ENOENT ? BD_ABSENT : BD_UNKNOWN;
}

/* Leftovers of an interrupted or failed commit, settled as a PAIR. It is
 * also the commit's own rollback, and safe to run again after stopping at
 * any point (a power cut, or a step that failed):
 * - no .bak: nothing to do.
 * - PNG and .id both in place: that pair is complete (the .id arrives
 *   last); the .bak files are older copies -> both dropped.
 * - otherwise the commit did not finish -> every .bak goes back to its
 *   name. A file standing in the way of its own .bak is the uncommitted new
 *   one and is removed first; a file with no .bak is never touched. Order:
 *   .id out of the way, PNG out of the way, PNG back, and the .id back
 *   LAST, only once the PNG is right (r4, Astra r3: an old .id put back
 *   over a missing PNG read as "complete" on the next run, which then
 *   dropped .png.bak, the only copy of the old PNG).
 * Any probe that cannot tell, or any step that fails, stops at once and
 * reports failure: nothing is renamed over an existing or unknown name. */
static bool bd_settle_pair(const char* png, const char* png_bak,
	const char* id, const char* id_bak) {
	enum bd_probe pb = bd_probe(png_bak), ib = bd_probe(id_bak);
	if(pb == BD_UNKNOWN || ib == BD_UNKNOWN) return false;
	if(pb == BD_ABSENT && ib == BD_ABSENT) return true; /* nothing to settle */
	enum bd_probe p = bd_probe(png), i = bd_probe(id);
	if(p == BD_UNKNOWN || i == BD_UNKNOWN) return false;
	if(p == BD_PRESENT && i == BD_PRESENT) { /* complete: the backups are older */
		if(pb == BD_PRESENT && remove(png_bak) != 0) return false;
		if(ib == BD_PRESENT && remove(id_bak) != 0) return false;
		return true;
	}
	/* not complete: back to the old pair, the .id last */
	if(ib == BD_PRESENT && i == BD_PRESENT && remove(id) != 0) return false;
	if(pb == BD_PRESENT) {
		if(p == BD_PRESENT && remove(png) != 0) return false; /* the new, uncommitted one */
		if(rename(png_bak, png) != 0) return false;
	}
	if(ib == BD_PRESENT && rename(id_bak, id) != 0) return false;
	return true;
}

/* A serviced PNG uses lossless RGBA8 / filter 0 / stored DEFLATE blocks.
 * Each row is one IDAT chunk, so encoding + writing never needs a whole-image
 * workspace or an uninterrupted compressor call. Disk cost is ~2.37 MB at
 * the fixed recipe size (larger than the ordinary compressed cache). lodepng
 * still owns PNG chunk construction/CRC, and the decoder sees identical RGBA.
 * Scratch is one 4110-byte row plus one <=4122-byte chunk. No new dependency. */
static bool bd_png_part(FILE* f, const uint8_t* p, size_t n,
	uint32_t* size, uint64_t* digest) {
	bool ok = bd_op_ok(TEX_BACKDROP_OP_WRITE) && fwrite(p, 1, n, f) == n;
	if(ok) {
		*size += (uint32_t)n;
		*digest = bd_fnv(*digest, p, n);
	}
	tex_load_service();
	return ok;
}

static void bd_be32(uint8_t* p, uint32_t n) {
	p[0] = (uint8_t)(n >> 24); p[1] = (uint8_t)(n >> 16);
	p[2] = (uint8_t)(n >> 8); p[3] = (uint8_t)n;
}

static bool bd_png_chunk(FILE* f, const char* type, const uint8_t* p, size_t n,
	uint32_t* size, uint64_t* digest, bool* alloc_failed) {
	uint8_t* chunk = NULL;
	size_t len = 0;
	bool ok = lodepng_chunk_create(&chunk, &len, (unsigned)n, type, p) == 0;
	if(!ok) *alloc_failed = true;
	if(ok) ok = bd_png_part(f, chunk, len, size, digest);
	free(chunk);
	return ok;
}

static enum tex_backdrop_publish_result bd_write_png_serviced(const char* path,
	const uint8_t* rgba, unsigned width, unsigned height,
	uint32_t* size, uint64_t* digest) {
	unsigned raw_len = width * 4 + 1;
	unsigned strip_rows = raw_len > 0 ? 65535u / raw_len : 0;
	if(strip_rows == 0) return TEX_BACKDROP_ERR_INPUT;
	if(strip_rows > height) strip_rows = height > 0 ? height : 1;
	size_t max_block = (size_t)strip_rows * raw_len;
	if(!bd_op_ok(TEX_BACKDROP_OP_ALLOC)) return TEX_BACKDROP_ERR_ALLOC;
	/* One reusable PNG IDAT chunk buffer: 4 len + 4 "IDAT" + 2 zlib hdr
	 * + 5 DEFLATE stored hdr + max_block + 4 Adler-32 + 4 CRC-32. */
	uint8_t* chunk = malloc(max_block + 23);
	if(!chunk) return TEX_BACKDROP_ERR_ALLOC;
	if(!bd_op_ok(TEX_BACKDROP_OP_OPEN)) { free(chunk); return TEX_BACKDROP_ERR_OPEN; }
	FILE* f = fopen(path, "wb");
	if(!f) { free(chunk); return TEX_BACKDROP_ERR_OPEN; }
	*size = 0;
	*digest = BD_FNV_INIT;
	static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
	uint8_t ihdr[13] = {0};
	bd_be32(ihdr, width); bd_be32(ihdr + 4, height);
	ihdr[8] = 8; ihdr[9] = 6; /* RGBA8, noninterlaced */
	bool alloc_failed = false;
	bool ok = bd_png_part(f, sig, sizeof(sig), size, digest)
		&& bd_png_chunk(f, "IHDR", ihdr, sizeof(ihdr), size, digest, &alloc_failed);
	uint32_t a = 1, b = 0;
	for(unsigned y = 0; y < height && ok; ) {
		unsigned rows = height - y;
		if(rows > strip_rows) rows = strip_rows;
		unsigned y_end = y + rows;
		uint16_t block_len = (uint16_t)(rows * raw_len);
		size_t at = 4;
		memcpy(chunk + at, "IDAT", 4);
		at += 4;
		if(y == 0) { chunk[at++] = 0x78; chunk[at++] = 0x01; }
		chunk[at++] = y_end == height ? 1 : 0; /* BFINAL, stored block */
		chunk[at++] = (uint8_t)block_len;
		chunk[at++] = (uint8_t)(block_len >> 8);
		chunk[at++] = (uint8_t)~block_len;
		chunk[at++] = (uint8_t)(~block_len >> 8);
		for(unsigned r = 0; r < rows; r++) {
			size_t raw = at;
			chunk[at++] = 0; /* filter: None */
			memcpy(chunk + at, rgba + (size_t)(y + r) * width * 4, width * 4);
			at += width * 4;
			for(size_t k = raw; k < at; k++) { a += chunk[k]; b += a; }
			a %= 65521; b %= 65521;
			tex_load_service();
		}
		if(y_end == height) { bd_be32(chunk + at, (b << 16) | a); at += 4; }
		size_t data_len = at - 8;
		bd_be32(chunk, (uint32_t)data_len);
		bd_be32(chunk + at, (uint32_t)lodepng_crc32(chunk + 4, data_len + 4));
		at += 4;
		ok = bd_png_part(f, chunk, at, size, digest);
		y = y_end;
	}
	if(ok) ok = bd_png_chunk(f, "IEND", NULL, 0, size, digest, &alloc_failed);
	ok = (fflush(f) == 0) && ok;
	tex_load_service();
	bool closed = bd_op_ok(TEX_BACKDROP_OP_CLOSE);
	closed = (fclose(f) == 0) && closed;
	tex_load_service();
	free(chunk);
	return alloc_failed ? TEX_BACKDROP_ERR_ALLOC : !ok ? TEX_BACKDROP_ERR_WRITE
		: !closed ? TEX_BACKDROP_ERR_CLOSE : TEX_BACKDROP_PUBLISHED;
}

int tex_scene_backdrop_publish(const char* pack, const uint8_t* rgba,
	unsigned width, unsigned height, bool nether) {
	if(bd_is_default(pack) || bd_author_present(pack, nether))
		return TEX_BACKDROP_ERR_AUTHOR;
	if(!rgba || width != BACKDROP_BAKE_OUT_W || height != BACKDROP_BAKE_OUT_H)
		return TEX_BACKDROP_ERR_INPUT;
	char dir[700], png_path[700], id_path[700], png_tmp[720], id_tmp[720];
	bd_path(dir, sizeof(dir), pack, ".cavewii");
	if(!bd_mkdir(dir)) return TEX_BACKDROP_ERR_DIR;
	bd_path(dir, sizeof(dir), pack, TEX_BACKDROP_DIR);
	if(!bd_mkdir(dir)) return TEX_BACKDROP_ERR_DIR;
	bd_path(png_path, sizeof(png_path), pack, nether ? TEX_BACKDROP_DIR "/nether-background.png" : TEX_BACKDROP_PNG);
	bd_path(id_path, sizeof(id_path), pack, nether ? TEX_BACKDROP_DIR "/nether-background.id" : TEX_BACKDROP_ID);
	snprintf(png_tmp, sizeof(png_tmp), "%s.tmp", png_path);
	snprintf(id_tmp, sizeof(id_tmp), "%s.tmp", id_path);
	char png_bak[720], id_bak[720];
	snprintf(png_bak, sizeof(png_bak), "%s.bak", png_path);
	snprintf(id_bak, sizeof(id_bak), "%s.bak", id_path);
	/* First, leftovers of an interrupted earlier commit, as a pair. */
	if(!bd_settle_pair(png_path, png_bak, id_path, id_bak))
		return TEX_BACKDROP_ERR_RENAME;

	unsigned char* png = NULL;
	size_t png_len = 0;
	uint64_t digest = BD_FNV_INIT;
	enum tex_backdrop_publish_result r;
	if(s_load_service) {
		uint32_t bytes = 0;
		r = bd_write_png_serviced(png_tmp, rgba, width, height, &bytes, &digest);
		png_len = bytes;
	} else {
		/* LODEPNG-ENCODER-SWEEP: png_write.c (zlib), never lodepng's
		 * encoder, which can return success with a damaged stream when an
		 * allocation fails -- that file would then be renamed into place. */
		if(!bd_op_ok(TEX_BACKDROP_OP_ALLOC)
		   || !(png = png_encode_rgba8(rgba, width, height, &png_len, NULL))) {
			return TEX_BACKDROP_ERR_ALLOC;
		}
		digest = bd_fnv(BD_FNV_INIT, png, png_len);
		r = bd_write_file(png_tmp, png, png_len);
		free(png);
	}
	char record[256];
	int rn = snprintf(record, sizeof(record),
		"%s\nrecipe %u\nsize %ux%u\npack %016llx\npng %lu %016llx\n",
		TEX_BACKDROP_ID_MAGIC, (unsigned)BACKDROP_BAKE_RECIPE_VERSION,
		width, height, (unsigned long long)tex_backdrop_identity(pack),
		(unsigned long)png_len, (unsigned long long)digest);
	if(r == TEX_BACKDROP_PUBLISHED && s_bd_stop_after == 1) return r;
	if(r == TEX_BACKDROP_PUBLISHED)
		r = bd_write_file(id_tmp, record, (size_t)rn);
	if(r == TEX_BACKDROP_PUBLISHED && s_bd_stop_after == 2) return r;
	if(r != TEX_BACKDROP_PUBLISHED) {
		remove(png_tmp);
		remove(id_tmp);
		return r;
	}
	/* Commit (steps 1-6 above). The settle already ran, so no .bak exists. */
	enum bd_probe hp = bd_probe(png_path), hi = bd_probe(id_path);
	bool ok = hp != BD_UNKNOWN && hi != BD_UNKNOWN;
	/* A .id with no PNG is not a pair (the state check reads it as corrupt)
	 * and describes no file: it is removed, never set aside, so .id.bak
	 * always has the old PNG it belongs to (the rules above). */
	if(ok && hi == BD_PRESENT && hp == BD_ABSENT) {
		ok = remove(id_path) == 0;
		hi = BD_ABSENT;
	}
	if(!ok) {
		remove(png_tmp);
		remove(id_tmp);
		return TEX_BACKDROP_ERR_RENAME;
	}
	bool had_png = hp == BD_PRESENT, had_id = hi == BD_PRESENT;
	bool png_in = false;
	if(had_id) ok = bd_rename(id_path, id_bak);
	if(ok && s_bd_stop_after == 5) return r;
	if(ok && had_png) ok = bd_rename(png_path, png_bak);
	if(ok && s_bd_stop_after == 3) return r;
	if(ok) ok = png_in = bd_rename(png_tmp, png_path);
	if(ok && s_bd_stop_after == 4) return r;
	if(ok) ok = bd_rename(id_tmp, id_path);
	if(ok && s_bd_stop_after == 6) return r;
	if(!ok) {
		/* Roll back. With an old PNG the settle does it, from the files on
		 * the card, stopping at its first failure (the next publish's settle
		 * carries on from there). With no old PNG there is no .bak: the new
		 * PNG, if it went in, is the only thing to take out. */
		if(had_png) (void)bd_settle_pair(png_path, png_bak, id_path, id_bak);
		else if(png_in) remove(png_path);
		remove(png_tmp);
		remove(id_tmp);
		return TEX_BACKDROP_ERR_RENAME;
	}
	if(had_png) (void)remove(png_bak); /* best effort: older copies; a */
	if(ok && s_bd_stop_after == 7) return r;
	if(had_id) (void)remove(id_bak);   /* leftover is settled next time */
	return TEX_BACKDROP_PUBLISHED;
}

/* UI-HANDSON (2026-11-23, maintainer hands-on: "switching packs: the menu
 * background reverts to dirt"). s_bg_lost[scene]: the pack HAS a backdrop
 * (bundled / author art / a verified generated one) but the last load left
 * the slot empty -- its decode or upload was refused. On the console that is
 * a pack switch with a world resident: the 1024x576 PNG needs ~7.1 MB of
 * MEM1 to decode (hw1028c). The slot then shows the pack's dirt, and the
 * backdrop job, which only looks at the files ("cached"), never loaded it
 * again. The job asks tex_menu_background_lost and reloads at the title; a
 * load that lost a backdrop is never published to the pack cache (an empty
 * slot there would be restored as this pack's backdrop on every later boot). */
static bool s_bg_lost[2];
static unsigned s_bg_fail_decode; /* test seam: fail the n-th decode (0 off) */
void tex_backdrop_test_fail_decode(unsigned nth) { s_bg_fail_decode = nth; }
static bool s_bg_keep; /* see texture.h: tex_backdrop_keep_previous */
void tex_backdrop_keep_previous(bool on) { s_bg_keep = on; }
void tex_scene_background_shown(bool nether) { s_bg_lost[nether ? 1 : 0] = false; }
bool tex_menu_background_lost(void) { return s_bg_lost[0]; }
bool tex_scene_background_lost(bool nether) { return s_bg_lost[nether ? 1 : 0]; }

/* r3 (Astra r1): provenance comes from the UPLOAD's own result, never from
 * the slot's data pointer. A refused upload (no room for the converted
 * texels on the console, a GL refusal on PC) leaves the OLD picture in the
 * slot, and that picture is not the selected pack's: the slot is lost.
 * Inside a world (keep) it stays on screen and the load is not a failed
 * pack switch; otherwise it is dropped and the failed upload is reported. */
static bool bd_uploaded(struct tex_gfx* tex, bool* lost, bool keep, bool ok) {
	if(ok && tex->data) {
		*lost = false;
		return true;
	}
	*lost = true;
	if(keep && tex->data)
		return true;
	tex_gfx_clear(tex);
	return false;
}
/* r3 (Astra r1): the pack cache is about to restore an ABSENT backdrop slot
 * (a cached pack without backdrop art). Inside a world the picture on the
 * GPU stays, as in a fresh load: true = leave the slot alone (it is lost). */
bool tex_backdrop_keep_absent(struct tex_gfx* tex) {
	int scene = tex == &texture_menu_background ? 0
		: tex == &texture_nether_background ? 1 : -1;
	if(scene < 0 || !s_bg_keep || !tex->data)
		return false;
	s_bg_lost[scene] = true;
	return true;
}

/* Resolve and load texture_menu_background (see the top of this section).
 * Same contract as tex_gfx_load_file: true when the slot is loaded OR
 * deliberately empty, false only when present art failed to upload. */
bool tex_scene_background_load(bool nether) {
	struct tex_gfx* tex = nether ? &texture_nether_background : &texture_menu_background;
	const char* author = nether ? "gui/nether-background.png" : TEX_BACKDROP_AUTHOR_FILE;
	const char* id = nether ? TEX_BACKDROP_DIR "/nether-background.id" : TEX_BACKDROP_ID;
	const char* png = nether ? TEX_BACKDROP_DIR "/nether-background.png" : TEX_BACKDROP_PNG;
	const char* pack = config_read_path(&gstate.config_user,
		"paths.texturepack", TEX_DEFAULT_PACK);
	bool* lost = &s_bg_lost[nether ? 1 : 0];
	/* The picture already on the GPU may stay where the new one cannot be
	 * shown (texture.h, tex_backdrop_keep_previous): inside a world only. */
	bool keep = s_bg_keep && tex->data != NULL;
	*lost = false;
	if(bd_is_default(pack)) {
		/* tex_gfx_load_file's steps, minus its clear of the slot when the
		 * file cannot be read: that is decided below. */
		size_t w = 0, h = 0;
		void* img = tex_read_gfx(author, &w, &h, TEX_FMT_RGBA16);
		if(img)
			return bd_uploaded(tex, lost, keep,
							   tex_gfx_load(tex, img, w, h, TEX_FMT_RGBA16,
											false));
		/* The bundled art exists but could not be read: lost, not absent. */
		const char* roots[2];
		size_t count = tex_bundled_roots(roots, 2);
		for(size_t k = 0; k < count; k++) {
			char path[700];
			bd_path(path, sizeof(path), roots[k], author);
			if(bd_exists(path))
				*lost = true;
		}
		if(*lost && keep)
			return true; /* the previous picture stays on screen */
		tex_gfx_clear(tex);
		return true;
	}
	/* texture_cache dependency record: both candidate files of this pack. */
	if(s_read_observer) {
		s_read_observer(0, author);
		s_read_observer(0, id);
		s_read_observer(0, png);
	}
	const char* rel = NULL;
	int st = tex_scene_backdrop_state_of(pack, nether);
	if(st == TEX_BACKDROP_AUTHOR) rel = author;
	else if(st == TEX_BACKDROP_CACHED) rel = png;
	if(rel) {
		char path[700];
		bd_path(path, sizeof(path), pack, rel);
		size_t w = 0, h = 0;
		enum tex_png_decode_status status;
		uint8_t* img = NULL;
		if(s_bg_fail_decode && --s_bg_fail_decode == 0)
			status = TEX_PNG_DECODE_IO_ERROR; /* test seam */
		else
			img = tex_png_decode32_bounded(path, 1024, 1024, &w, &h, &status);
		if(img && tex_source_dimensions_valid(TEX_READ_GFX, w, h,
											  TEX_FMT_RGBA16))
			return bd_uploaded(tex, lost, keep,
							   tex_gfx_load(tex, img, w, h, TEX_FMT_RGBA16,
											false));
		fprintf(stderr, "[texture] rejecting %s (status %d); %s until it "
						"loads again\n",
				path, (int)status,
				keep ? "the previous picture stays" : "pack dirt shown");
		free(img);
		/* The pack's own verified backdrop exists and is not shown. */
		*lost = true;
	}
	if(keep) {
		/* In a world: this pack's picture cannot be shown now (not decoded,
		 * or not made yet). The one on the GPU stays; it is not this
		 * pack's, so the slot is lost until the title loads the truth. */
		*lost = true;
		return true;
	}
	tex_gfx_clear(tex);
	return true;
}

int tex_backdrop_state_of(const char* pack) { return tex_scene_backdrop_state_of(pack, false); }
int tex_backdrop_publish(const char* pack, const uint8_t* rgba, unsigned w, unsigned h) {
 return tex_scene_backdrop_publish(pack, rgba, w, h, false);
}
bool tex_menu_background_load(void) { return tex_scene_background_load(false); }

#ifdef PLATFORM_WII
#include "wii/texture.c"
#endif

#ifdef PLATFORM_PC
#include "pc/texture.c"
#endif
