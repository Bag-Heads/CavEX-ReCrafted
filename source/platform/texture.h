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

#ifndef TEXTURE_H
#define TEXTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "texture_mip.h"

/* Main-thread loading service, with the same no-reentry/no-resource-free
 * contract as audio_registry_set_service. The frame must use independent
 * assets: textures are replaced in place during tex_init. Register before
 * tex_init and keep installed through backdrop publication/upload. It may run
 * several times per display frame; throttle actual presentation in the adapter.
 * Individual decode/upload and libc I/O calls remain measured by the adapter. */
typedef void (*tex_load_service_fn)(void* ctx);
void tex_set_load_service(tex_load_service_fn fn, void* ctx);
enum tex_ready { TEX_LOADING, TEX_READY, TEX_FAILED };
enum tex_ready tex_ready_state(void);
const char* tex_failure_reason(void);
/* Retry is the existing tex_init() entry; its bool and this state agree. */

#ifdef PLATFORM_WII
#include <gccore.h>
#endif

#ifdef PLATFORM_PC
#include <GL/glew.h>
#endif

enum tex_format {
	TEX_FMT_RGB16,
	TEX_FMT_RGBA16,
	TEX_FMT_RGBA32,
	TEX_FMT_I8,
	TEX_FMT_IA4,
	/* The image handed to tex_gfx_load is ONE byte per pixel (not RGBA) and is
	 * uploaded as it is: GX I8 / GL luminance. For generated masks, so a
	 * width x height mask costs width x height bytes at every step. */
	TEX_FMT_I8_PLANE,
};

struct tex_gfx {
#ifdef PLATFORM_WII
	GXTexObj obj;
#endif
#ifdef PLATFORM_PC
	GLuint id;
#endif
	size_t width, height;
	enum tex_format fmt;
	uint8_t* data;
	/* pack-cache-0927: what the loader produced, so the pack cache can
	   serialize it and replay the identical install. data_bytes = bytes at
	   `data` (Wii: GX texels incl. the mip chain; PC: width*height*4 RGBA);
	   lods = 1, or 4 for a Wii atlas mip chain (PC: 1, mips regenerated);
	   linear = the filter flag the load was made with. */
	size_t data_bytes;
	uint8_t lods;
	bool linear;
};

extern struct tex_gfx texture_fog;
extern struct tex_gfx texture_terrain;
/* Approved sign board median color, refreshed when the active pack loads. */
extern uint8_t texture_sign_color[3];
extern struct tex_gfx texture_particles;
extern struct tex_gfx texture_items;
/* Beta RenderArrow item/arrows.png. Optional pack art: NULL keeps the
 * existing item-model fallback when neither selected nor bundled pack supplies it. */
extern struct tex_gfx texture_arrow;
extern struct tex_gfx texture_minecart;
extern struct tex_gfx texture_boat;
// Beta's painting motive atlas ("/art/kz.png" [740c583: RenderPainting.
// func_158_a]), 256x256. Absent from the bundled fCavEX pack (Mojang IP,
// same policy as every other Beta-exclusive asset) -- .data stays NULL until
// a real Beta pack supplies it; entity_painting.c's render function checks
// .data itself and draws nothing rather than garbage when it is unloaded.
extern struct tex_gfx texture_painting;
extern struct tex_gfx texture_creeper;
extern struct tex_gfx texture_zombie;
extern struct tex_gfx texture_skeleton;
extern struct tex_gfx texture_spider;
// Beta 1.7.3 mob/spider_eyes.png: the EMISSIVE eye OVERLAY, transparent except the
// glowing eye pixels. Drawn full-bright over the head with alpha-test so ONLY the
// eyes glow (not the surrounding face). NULL .data when a pack omits it -> no glow.
extern struct tex_gfx texture_spider_eyes;
extern struct tex_gfx texture_pig;
extern struct tex_gfx texture_wolf;
extern struct tex_gfx texture_wolf_tame;
extern struct tex_gfx texture_wolf_angry;
extern struct tex_gfx texture_cow;
extern struct tex_gfx texture_chicken;
extern struct tex_gfx texture_sheep;
extern struct tex_gfx texture_sheep_fur;
// Beta squid (mob/squid.png -- ships in the bundled pack) + slime
// (mob/slime.png -- ABSENT until the legal pack lands; NULL .data -> the
// renderers fall back to the creeper skin; RGBA16 keeps the gel's alpha when
// a real Beta pack overlays it).
extern struct tex_gfx texture_squid;
extern struct tex_gfx texture_slime;
// Nether natives (batch 1b): pigzombie biped skin + the ghast pair (base +
// fire attack variant). Absent from a pack -> the usual creeper fallback.
extern struct tex_gfx texture_pigzombie;
extern struct tex_gfx texture_ghast;
extern struct tex_gfx texture_ghast_fire;
extern struct tex_gfx texture_font;
extern struct tex_gfx texture_anim;
extern struct tex_gfx texture_gui_inventory;
extern struct tex_gfx texture_gui_crafting;
extern struct tex_gfx texture_gui_furnace;
extern struct tex_gfx texture_gui_chest;
extern struct tex_gfx texture_gui_dispenser; // Beta gui/trap.png (GuiDispenser)
extern struct tex_gfx texture_gui_iron_chest;
extern struct tex_gfx texture_gui2;
// Beta gui/icons.png (hearts, armour, air bubbles, ...). Kept separate from the
// combined gui_2 atlas so a genuine Beta texture pack supplies its authentic
// HUD icons -- see screen_ingame.c.
extern struct tex_gfx texture_icons;
// Beta gui/gui.png (hotbar widget + selected-slot highlight). Kept separate from
// fCavEX's gui_2 atlas so a genuine Beta pack supplies its authentic hotbar.
extern struct tex_gfx texture_gui_widgets;
extern struct tex_gfx texture_controls;
/* OPTIONAL scenic front-end backdrop (gui/menu-background.png). Resolved by the
 * ORDINARY pack-first/bundled-fallback path -- a pack that ships one themes the
 * front end, a pack that does not falls back to the bundled art, and a build
 * with neither leaves .data NULL. It is NOT a cache and NOT a per-pack
 * thumbnail: one texture object, replaced on every tex_init() like every other
 * entry here, so it inherits the same GPU fence/lifecycle. Consumers MUST check
 * .data (frontend_presentation.h's fep_backdrop does) and fall back to the
 * tiled-dirt menu background when it is absent. */
extern struct tex_gfx texture_menu_background, texture_nether_background;
/* Original title logo + subtitle tablet; bundled-only, optional, exact RGBA8. */
extern struct tex_gfx texture_title_logo;
extern struct tex_gfx texture_menu_reception;
extern struct tex_gfx texture_approved_controls;
extern struct tex_gfx texture_controller_pictures;
extern struct tex_gfx texture_pointer;
extern struct tex_gfx texture_clouds;
// render-slice (RENDER_DISPATCH.md): EntityRenderer.renderRainSnow's two
// precipitation textures [740c583]. Verified against the owned jar
// (eae3353f): snow.png is exhaustively grayscale (IA4 lossless); rain.png is
// genuinely blue-tinted RGBA (max per-channel delta 125 among visible
// texels) -- IA4 would silently discard that tint, so it stays RGBA16.
extern struct tex_gfx texture_rain;
extern struct tex_gfx texture_snow;
extern struct tex_gfx texture_sun;
extern struct tex_gfx texture_moon;
extern struct tex_gfx texture_shadow;
// Held-map render slice: the Beta misc/mapbg.png frame (optional asset) and
// the live 128x128 colour surface render_item_map re-uploads on change.
extern struct tex_gfx texture_map_bg;
extern struct tex_gfx texture_map_icons; /* optional pack misc/mapicons.png */
extern struct tex_gfx texture_map_live;
// ci-1101/23: the SECOND split viewport's live map surface. Both viewports
// draw in one GX frame, and a texture upload does not wait for the queued
// draw of the other viewport, so each viewport owns its own 128x128 surface
// (render_item_map_live_texture(viewport)). Single player uses texture_map_live.
extern struct tex_gfx texture_map_live_split;
// (Re)create both live map surfaces zero-filled (pack load, cache restore,
// pack reload) and bump the generation the held-map upload gate keys on.
void tex_map_live_init(void);
uint32_t tex_map_live_generation(void);
extern struct tex_gfx texture_water;
// PARITY-HANDSON: Beta 1.7.3 misc/pumpkinblur.png, the worn-pumpkin
// first-person blur (graphics/pumpkin_blur.h). A Beta pack draws the sheet
// from the player's own jar. Earth & Ash has its own CC0 view since
// EA-PUMPKINBLUR (assets/misc/pumpkinblur.png) and the Isabella II pack
// carries its own; a pack without the file (an older Beta import) gets the
// Earth & Ash one through the bundled fallback. .data stays NULL
// only when no root has the file, and pumpkin_blur_draw then draws nothing.
extern struct tex_gfx texture_pumpkin_blur;
// Beta 1.7.3 misc/dial.png -- TextureWatchFX's rotated dial-ring texture. Mojang
// IP, never bundled (same policy as every other Beta-exclusive asset absent from
// the fCavEX pack, e.g. texture_painting's art/kz.png); .data stays NULL until a
// real Beta pack supplies it. item_needle_fx_tick() gates the clock-needle FX on
// this being non-NULL and a real 16x16, exactly like texture_painting's render
// function checking .data before drawing (see compass_fx.h / watch_fx.h).
extern struct tex_gfx texture_dial;

extern struct tex_gfx texture_mob_char;
/* SKINS (0.1.2, client-side only): one texture per local profile plus the
 * picker previews (player_skin.h slots), 64x32 RGBA16 = 4,096 B each, held
 * only for a non-Default choice. Never part of the pack or its cache, so a
 * pack change keeps them; an empty slot (Default, or any bad file) resolves
 * to texture_mob_char, which follows the pack. Loads are menu/boot-time and
 * fenced like tex_init. tex_player_skin(PLAYER_SKIN_SLOT_PACK) is the pack
 * skin; network players always draw that. */
struct tex_gfx* tex_player_skin(int slot);
/* file "" or NULL = Default. False (slot left empty, one log line) on any
 * bad file. Saved choices load once, at the end of the first tex_init. */
bool tex_player_skin_load(int slot, const char* file);
/* Move a preview texture (`from`, a preview slot) into a profile slot
 * without another read; _take_preview = from the first picker's preview. */
void tex_player_skin_take(int slot, int from);
void tex_player_skin_take_preview(int slot);
/* UI card 07, the pickers (picker 0 = solo or Player 1's pane, 1 = Player
 * 2's pane). _preview: ONE bounded decode of `file` into that picker's
 * preview slot, also filling list entry `cell`'s face. _face_load: ONE
 * bounded decode for the face only. TEX_SKIN_BAD_FILE: the file cannot be
 * used (nothing kept); TEX_SKIN_NO_MEMORY: the file decoded but a texture
 * (preview slot / face sheet) could not be allocated -- try again later,
 * never "Can't use" (r2). *face_cached: the face cell was written.
 * (A decode-internal allocation failure inside the shared PNG decoder still
 * reads as a bad file: the decoder does not report it apart.)
 * _faces: the picker's face sheet (8x8 cell per entry, player_skin.h), NULL
 * while no face is decoded. _picker_free: the sheet and the preview slot go
 * (fenced); called on every close, forced ones included. */
enum tex_skin_result { TEX_SKIN_OK, TEX_SKIN_BAD_FILE, TEX_SKIN_NO_MEMORY };
enum tex_skin_result tex_player_skin_preview(unsigned picker, unsigned cell,
											 const char* file,
											 bool* face_cached);
enum tex_skin_result tex_player_skin_face_load(unsigned picker, unsigned cell,
											   const char* file);
struct tex_gfx* tex_player_skin_faces(unsigned picker);
void tex_player_skin_picker_free(unsigned picker);
/* "<home>/skins" on Wii (launcher-independent), "skins" on PC. */
const char* tex_player_skin_dir(char* buf, size_t cap);
/* "<storage_root()>/CavEX/skins" on Wii (SD or USB), "CavEX/skins" on PC. */
const char* tex_player_skin_extra_dir(char* buf, size_t cap);
/* Resolve a validated skin filename across primary (skins/) then extra
 * (CavEX/skins/). Primary wins when both exist; falls back to the primary
 * path if neither exists on disk. Returns false on invalid name or overflow. */
bool tex_player_skin_resolve(const char* file, char* out, size_t cap);

extern struct tex_gfx texture_armor_chain1;
extern struct tex_gfx texture_armor_chain2;
extern struct tex_gfx texture_armor_cloth1;
extern struct tex_gfx texture_armor_cloth2;
extern struct tex_gfx texture_armor_gold1;
extern struct tex_gfx texture_armor_gold2;
extern struct tex_gfx texture_armor_iron1;
extern struct tex_gfx texture_armor_iron2;
extern struct tex_gfx texture_armor_diamond1;
extern struct tex_gfx texture_armor_diamond2;

/* Called ONCE at the top of tex_init(), before any texture object is replaced.
   Backend setup, and on Wii also a GPU FENCE: tex_init is re-entrant (the
   texture-pack screen and world-select both call it at runtime, from the screen
   update that runs immediately BEFORE gfx_flip_buffers) and the reload frees each
   old texel buffer with mem2_free while the previous frame's draws may still be
   reading it. That memory goes straight back to the heap the display lists churn
   through, so the GP can end up streaming display-list bytes as texels. One fence
   per reload, not one per texture. */
void tex_init_pre(void);
void tex_init_post(void);
// Returns false when a core texture needed for safe rendering did not load.
// Optional pack assets may remain absent without failing initialization.
bool tex_init(void);

/* DESIGN-BUILD 11-22 (plan R2.3 / R3.2; standing rule: every texture pack
 * has its own menu textures, which switch with the pack). Both run once at
 * the end of every pack load in tex_init -- after a fresh load AND after a
 * pack-cache restore, so the two give the same result -- and read only
 * texture slots that load just filled:
 *   tex_menu_material_refresh  samples the active pack's own gui/crafting.png
 *     (through tex_gfx_lookup, never the raw data: GX texels on the Wii, RGBA
 *     on PC) and sets the menu material (gui_util.h menu_material_*). A
 *     sheet that is missing, not a multiple of 256 or transparent at a
 *     sample keeps the neutral values.
 *   tex_armour_outline_refresh  if the active pack's items.png has no armour
 *     slot outlines (column 15, rows 0..3), loads the BUNDLED pack's outlines
 *     from its 16x64 sheet gui/armour-outlines.png (the same four cells; the
 *     whole items.png is never decoded for them) and hands the texture to
 *     the painters (menu_armour_outline_set_strip); otherwise, or when the
 *     bundled set has no such sheet, the painters keep using the pack's own
 *     sheet.
 * tex_armour_strip_cut is the pure half: true when an RGBA items sheet (256
 * grid, any integer scale; HD sheets are point-sampled) holds outline art
 * there, and with `out` (16 * 64 * 4 bytes) the four cells cut top to
 * bottom. */
#define TEX_ARMOUR_STRIP_W 16
#define TEX_ARMOUR_STRIP_H 64
void tex_menu_material_refresh(void);
void tex_armour_outline_refresh(void);
bool tex_armour_strip_cut(const uint8_t* rgba, size_t width, size_t height,
						  uint8_t* out);
/* The bundled outline sheet's reader: see tex_armour_strip_load in
 * texture.c. Exposed for tests/test_armour_outline_peak.c. */
bool tex_armour_strip_load(const char* strip_png, uint8_t** rgba);

uint8_t* tex_read(const char* filename, size_t* width, size_t* height);
/* True for the controller-art sheets that always load from the bundled
 * assets (selected-root assets/ on Wii) and never from a texture pack. */
bool tex_bundled_only(const char* filename);
/* The roots a bundled-only file (and the boot credits) is looked up in, in
   order: Wii {"<root>/assets", "assets"} (the app-folder copy when the player
   installed only apps/cavex-recrafted/), PC {"assets"}. Returns the count written
   (at most `max`). The _for variant takes the platform explicitly so a PC
   test can check the Wii list. */
size_t tex_bundled_roots_for(bool wii, const char** roots, size_t max);
size_t tex_bundled_roots(const char** roots, size_t max);
uint8_t* tex_read_gfx(const char* filename, size_t* width, size_t* height,
					  enum tex_format type);
uint8_t* tex_read_atlas(const char* filename, size_t* width, size_t* height);
/* SEASONAL-CODE + SEASONAL-OVERLAY-GEN (addition, cosmetic only;
 * docs/seasonal_looks.md): tex_init reads the season once per pack load
 * (tex_seasonal_refresh, before the pack cache is keyed) and parses that
 * season's splashes.txt. During that load, every file with a seasonal
 * counterpart (seasonal_resource) takes it from the root that supplied the
 * normal file: tiles are copied into the normal sheet before the atlas is
 * cut / the texture uploaded, whole images are decoded instead of the
 * normal one at exactly its size. Off / NONE: nothing seasonal is opened. */
void tex_seasonal_refresh(void);

/* What the last tex_init's seasonal pass did (tests / measurement only; no
 * behaviour reads it). peak_bytes = the most bytes the seasonal code held at
 * once (encoded + decoded buffers it allocated; lodepng's internal scratch
 * is measured separately by tests/test_seasonal_real_packs.c). */
struct tex_seasonal_stats {
	int season;
	unsigned files_opened; /* files + folders opened, all read-only */
	unsigned tiles_applied, tiles_refused, names_ignored;
	unsigned whole_applied, whole_refused;
	unsigned legacy_sets_applied;
	unsigned splash_lines;
	unsigned leaf_layers; /* leaf light layers loaded (christmas) */
	/* The leaf light tint mask on screen: its uploaded bytes (one per atlas
	 * pixel; 0 = none). A resident texture beside the normal set; the plane
	 * it is uploaded from is counted in peak_bytes while it lives. */
	size_t leaf_mask_bytes;
	unsigned leaf_skipped; /* 1: no leaf lights (a layer passed the ceiling,
							  or render.mipmaps filters the atlas) */
	unsigned ceiling_refusals; /* decodes refused by the 64 KiB ceiling */
	size_t bytes_read;
	/* Incremental transient: the most bytes held at once beside the normal
	 * image (tiles, light layers, legacy set, splash text), the decoder's
	 * real allocation peak included (file + IDAT copy + exact scanline
	 * buffer + budgeted inflate state + image buffers; texture.c). */
	size_t peak_bytes;
	size_t decoder_peak_bytes; /* the largest single beside-decode, incl. held */
	/* A whole image is decoded INSTEAD of its normal file (freed first):
	 * its decoder peak replaces the parent's own decode of that file. */
	size_t whole_decoder_peak_bytes;
};
const struct tex_seasonal_stats* tex_seasonal_stats(void);

/* SEASONAL-EASTER-LOGOS: the title logo's frames (cosmetic only). Frame 0 is
 * texture_title_logo (the static logo: the normal one, or the day class's
 * seasonal one); frames 1.. are the class's precomposited animation frames,
 * resident all-or-none from tex_init (0 extra outside an animated class or
 * when any frame failed). Count 0 = no logo at all. */
unsigned tex_title_logo_frame_count(void);
const struct tex_gfx* tex_title_logo_frame(unsigned k);
/* Frees the animation frames (tex_init does it first, inside its fence). */
void tex_title_logo_frames_drop(void);

/* GX's converters consume fixed 4x4 or 8x4 tiles. Apply the same validation
 * on PC so a pack accepted there cannot fail only after it reaches a Wii. */
static inline bool tex_image_dimensions_valid(size_t width, size_t height) {
	return width > 0 && height > 0 && width <= 1024 && height <= 1024;
}

static inline bool tex_gfx_dimensions_valid(size_t width, size_t height,
										 enum tex_format type) {
	if(!tex_image_dimensions_valid(width, height))
		return false;
	size_t wmod = (type == TEX_FMT_I8 || type == TEX_FMT_IA4
		|| type == TEX_FMT_I8_PLANE) ? 8 : 4;
	return (width % wmod) == 0 && (height % 4) == 0;
}

bool tex_gfx_load(struct tex_gfx* tex, void* img, size_t width, size_t height,
				  enum tex_format type, bool linear);
// Atlas variant: tells the loader the exact origin and pitch of the logical
// cells (including the atlas builder's leading margin and edge padding).
// On Wii this triggers software
// generation of 4 mip levels with per-tile clamping so neighbouring
// tiles don't bleed into each other at small mips, and sets the texobj
// to GX_LIN_MIP_LIN trilinear filtering. On PC it currently behaves
// identically to tex_gfx_load with linear=true — adding mipmap support
// on the GL side is a follow-up.
bool tex_gfx_load_atlas(struct tex_gfx* tex, void* img, size_t width,
						size_t height, enum tex_format type,
						const struct tex_atlas_grid* grid);
/* Missing from both selected and default packs clears the previous optional
 * asset and succeeds. Decode/dimension/backend failures return false. */
bool tex_gfx_load_file(struct tex_gfx* tex, const char* filename,
					   enum tex_format type, bool linear);
/* ===== PER-PACK PREVIEW THUMBNAIL ======================================
 * The pack selector needs the image of the pack a ROW names, which is never
 * the pack the game is currently running. So this reads from an EXPLICIT
 * installed root -- the caller's own string, already platform-resolved -- and
 * touches neither paths.texturepack nor any global atlas: it cannot show one
 * pack's art on another pack's row, and it cannot disturb what is on screen.
 *
 * "<root>/pack.png" first (a pack that ships a deliberate preview), then
 * "<root>/terrain.png" (every real pack has one), decoded through the same
 * bounded/validated PNG path as the atlases and nearest-downsampled to a
 * TEX_PREVIEW_DIM square. Neither present, or either corrupt, is NOT a
 * failure of the screen: it returns false with `tex` CLEARED, and the caller
 * draws its neutral tile.
 *
 * LIFECYCLE, on the caller: `tex` is cleared FIRST, so the outcome is
 * unambiguous (the new preview, or empty -- never the previous row's image
 * behind a failed load). That free is the same hazard tex_init() has, so a
 * caller replacing a texture the frame in flight may still be reading must
 * bracket with tex_init_pre()/tex_init_post() exactly as tex_init does. */
/* DESIGN-GAPS-2 round 2: 32 (was 40) -- the pack row draws its tile 32 x 32
 * (r20 P20 packs), so the thumbnail is shown texel for texel. */
#define TEX_PREVIEW_DIM 32
bool tex_preview_load(struct tex_gfx* tex, const char* pack_root);
/* The terrain.png thumbnail: the picture's GRASS BLOCK (r20-fable-packs.png
 * draws one on every row), baked from THIS pack's own atlas -- never the live
 * one. `atlas` is the decoded RGBA terrain sheet (width and height multiples
 * of 16); `out` receives TEX_PREVIEW_DIM x TEX_PREVIEW_DIM RGBA: an
 * inventory-style block as the pictures' renderer builds it (creative-disc-
 * 1111/render.py iso(): half width 15, top face 7.5 rows deep, sides 16.5
 * rows tall) from cell 0 (the grass top, tinted 124,189,80) and cell 3 (the
 * grass side: left face x 0.80, right face x 0.60). Pixels outside the
 * block are fully transparent. Pure: no file, no texture, no allocation. */
void tex_preview_block(const uint8_t* atlas, size_t width, size_t height,
					   uint8_t* out);
/* The region of a preview source that is scaled into the thumbnail: the
 * whole image of a pack.png (the author's cover), or for terrain.png (`atlas`)
 * the ONE cell of its 16x16 grid that shows the grass block's side. Pure. */
void tex_preview_source(bool atlas, size_t width, size_t height, size_t* x,
						size_t* y, size_t* w, size_t* h);
void tex_gfx_clear(struct tex_gfx* tex);
/* Optional pack-owned Nether scene. Never falls back to another pack. */
int tex_scene_backdrop_state_of(const char* pack, bool nether);
int tex_scene_backdrop_publish(const char* pack, const uint8_t* rgba, unsigned w, unsigned h, bool nether);
bool tex_scene_background_load(bool nether);
#define TEX_BACKDROP_LOST_API 1
/* UI-HANDSON: the pack HAS a backdrop for that scene (bundled, author art or
 * a verified generated one) but the last load left the slot empty (decode or
 * upload refused, e.g. no memory while a world is resident). Cleared by the
 * next load of that scene. tex_menu_background_lost is the Overworld scene. */
#define TEX_BACKDROP_KEEP_API 1
/* UI-HANDSON r2: while ON (set around a pack reload that runs with a world
 * resident), a backdrop load that cannot show the NEW pack's picture -- its
 * decode failed, or the pack has none yet -- KEEPS the picture already on
 * the GPU instead of clearing the slot, so a loading screen inside the world
 * (respawn, split start, portal) never falls back to dirt. The slot is then
 * reported lost (it is not this pack's picture); the title loads the right
 * one with keep OFF. tex_scene_background_shown: the caller uploaded the
 * pack's picture itself (the bake's pixels), nothing is lost. */
void tex_backdrop_keep_previous(bool on);
/* For the pack cache's restore of an absent backdrop slot: true = keep is ON
 * and the slot holds a picture; leave it (it is now reported lost). False for
 * any other texture. */
bool tex_backdrop_keep_absent(struct tex_gfx* tex);
void tex_scene_background_shown(bool nether);
bool tex_menu_background_lost(void);
bool tex_scene_background_lost(bool nether);
/* Test seam: the n-th generated-backdrop decode from now fails (0 = off). */
void tex_backdrop_test_fail_decode(unsigned nth);
/* pack-cache-0927 backend hooks (texture_cache.c). The texel buffer a cache
   hit reads into is allocated where the backend's own loader would put it
   (Wii: MEM2 CARVE_TEXTURE; PC: malloc). tex_gfx_restore installs it exactly
   as the matching load would finish -- Wii: `data` is the GX bytes and the
   GXTexObj is initialised with the same calls; PC: `data` is the RGBA image
   and goes through tex_gfx_load / tex_gfx_load_atlas (atlas mips rebuilt
   from the identical LOD 0). Ownership of `data` passes on every path. */
void* tex_cache_texel_alloc(size_t bytes);
void tex_cache_texel_free(void* p);
bool tex_gfx_restore(struct tex_gfx* tex, void* data, size_t data_bytes,
					 size_t width, size_t height, enum tex_format type,
					 unsigned lods, bool linear, bool atlas);
/* The texture-read observer (texture_cache.c records every file a recorded
   load examines). root_tag: 0 = the selected pack, 1 = the bundled default,
   2 = the bundled-only controller-art root. NULL = none (the default). */
typedef void (*tex_read_observer_fn)(int root_tag, const char* filename);
void tex_set_read_observer(tex_read_observer_fn fn);
/* BLUR-TOPUP r3: where a pack WITHOUT its own misc/pumpkinblur.png may get
   the sheet from (main.c registers beta_import_pack_blur: an older imported
   Beta pack reads it from the player's jar, in memory). Asked once per fresh
   pack load, never for the bundled pack and never when the pack has the
   file. Returns malloc'd width*height*4 RGBA (ownership passes to the
   loader) or NULL = load the pack/bundled file as usual. *importer_pack =
   the answer depends on a jar outside the pack, so this load is not
   published to the pack cache. NULL = none (the default; tests). */
typedef uint8_t* (*tex_pack_blur_fn)(const char* pack_dir, size_t* width,
									 size_t* height, bool* importer_pack);
void tex_set_pack_blur_source(tex_pack_blur_fn fn);
/* Resolved path of a root tag for the CURRENT configuration. */
const char* tex_root_for_tag(int root_tag);
void tex_gfx_bind(struct tex_gfx* tex, int slot);
void tex_gfx_lookup(struct tex_gfx* tex, int x, int y, uint8_t* color);
void tex_gfx_wrap_mode(struct tex_gfx* tex, bool repeat);

// In-place update of a w*h RGBA8 region at atlas pixel (x,y) -- used by the animated
// water FX. PC: glTexSubImage2D + CPU-mirror update. Wii: RGB5A3 quantize + GX 4x4
// swizzle into LOD0 + DCStoreRange(touched range) + GX_InvalidateTexAll (the loader's
// flush-then-invalidate discipline; in-place, no allocation on the hot path).
void tex_gfx_subimage(struct tex_gfx* tex, int x, int y, int w, int h,
					  const uint8_t* rgba);

// Beta 1.7.3 TextureWaterFX animated still-water. water_fx_anim_init() runs after the
// block atlas is built (it reads the captured water slot); water_fx_anim_tick() advances
// one 20Hz client tick (drive it gated by !paused). No-op until the slot is captured.
void water_fx_anim_init(void);
void water_fx_anim_tick(void);

/* Beta TexturePortalFX. Tick once per unpaused client tick; prepare the
 * currently sampled anim.png strip cell immediately before pass 1 draws.
 * The 28-slot scroll remains for other materials; portal uses all 32 Beta
 * frames at 20 Hz. Pack reload resets the upload tags, not the clock. */
bool portal_fx_anim_init(void);
void portal_fx_anim_tick(void);
void portal_fx_anim_prepare(unsigned strip);

/* Beta live lava/water/fire: strict-MEM2 states, registration tick once,
 * primary client clock only. Prepare uploads current fixed cells once per
 * tick before any world/entity/first-person consumer samples anim.png. */
bool dynamic_fx_anim_init(void);
void dynamic_fx_anim_tick(void);
void dynamic_fx_anim_prepare(void);

// Beta 1.7.3 TextureCompassFX / TextureWatchFX animated item-icon needles (see
// source/graphics/compass_fx.h and watch_fx.h for the ported algorithms).
// item_needle_fx_init() runs after texture_items (and the optional texture_dial)
// are loaded -- captures the static compass/clock icon cells (and the dial ring,
// if present) and resets the damped-spring smoothing state; safe to call again on
// every tex_init() re-entry (pack reload / world select), like water_fx_anim_init.
// item_needle_fx_tick(enabled) advances one 20Hz client tick and re-uploads the
// two 16x16 cells in place via tex_gfx_subimage; `enabled` is the caller's
// "gfx.item_needle_anim" config gate (main.c) -- false is a cheap no-op (no
// capture, no upload), matching water_fx_anim_tick's !paused gate shape. A
// missing/oversized items.png (non-vanilla atlas layout) or a missing dial.png
// degrade gracefully to the pre-existing static icon, never a crash.
void item_needle_fx_init(void);
void item_needle_fx_tick(bool enabled);
// ci-1101/31: split screen. Every local player (gstate.players[v]) has its own
// damped-spring needle state. Viewport 0 keeps writing the atlas cells exactly
// as before (single player and viewport 0 are byte-identical). Viewport 1's
// compass and clock are composited into a PRIVATE 16x16 texture pair instead
// (the atlas cell cannot be rewritten between the two viewport passes: both
// draw in one GX frame and tex_gfx_subimage never waits for the queued draw --
// the same hazard as the held map, ci-1101/23). The item draw path
// (render_item_flat) binds that texture, whole, for a compass/clock drawn in
// viewport 1. Returns NULL for viewport 0, for an unarmed FX, for a viewport
// whose player has no body, or before the first enabled tick wrote it -- the
// caller then samples the atlas cell as usual.
struct tex_gfx* item_needle_fx_split_texture(unsigned viewport, bool clock);

/* BG-BAKE-1028/3: the pack's menu backdrop (texture.c). States/results are
 * int-valued: tex_backdrop_state_of returns 0 bundled, 1 author art,
 * 2 verified generated cache, 3 missing, 4 stale, 5 corrupt;
 * tex_backdrop_publish returns 0 when published, else a reason code for
 * tex_backdrop_publish_reason. The generated cache lives in
 * <pack>/.cavewii/backdrop/ and never replaces author art. */
int tex_backdrop_state_of(const char* pack);
uint64_t tex_backdrop_identity(const char* pack);
int tex_backdrop_publish(const char* pack, const uint8_t* rgba, unsigned width,
	unsigned height);
const char* tex_backdrop_publish_reason(int r);
/* Reload texture_menu_background by the backdrop resolution (fence first). */
bool tex_menu_background_load(void);
/* Runtime-armed test seams (never armed by the engine). */
void tex_backdrop_test_fail(int op, unsigned nth);
/* Test-only power cut: the publish stops dead after step N. 1 png.tmp
 * written, 2 id.tmp written, 5 old .id aside, 3 old PNG aside, 4 new PNG
 * in, 6 new .id in, 7 .png.bak removed. 0 = off. */
void tex_backdrop_test_stop_after(unsigned step);

#endif
