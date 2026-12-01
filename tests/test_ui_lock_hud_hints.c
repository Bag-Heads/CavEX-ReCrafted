/* UI card 11 (ui-overhaul-1117 BUILD-PLAN): button hints during play.
 * "Button hints: Always / First minutes / Off" (the option is card 06's;
 * this card reads input_owner_button_hints and decides the draw).
 *
 * Everything below runs the PRODUCTION screen_ingame_render2D_owned through
 * the shared test pools; only the gfx leaf, the clock (time_get), the config
 * readers (counted) and the allocator (counted) are doubled. A frame is
 * judged by what it draws:
 *   - HINT  quads: at or below the hint row's top, left of the chat socket;
 *   - CHAT  quads: online only, the socket's column (x >= 512, hotbar height
 *     down; the play row always ends left of it);
 *   - OTHER quads + item draws: hearts, hotbar, Sneak marker, crosshair, ...
 * Each class has a count and an FNV-1a digest of every vertex, colour, UV,
 * bound texture and blend state. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "block/blocks.h"
#include "game/game_state.h"
#include "game/split_layout.h"
#include "game/gui/loading_notice.h"
#include "game/gui/local_menu_host.h"
#include "game/gui/container_compact.h"
#include "game/gui/hud_survival_row.h"
#include "game/gui/local_pause.h"
#include "game/gui/screen_stats_save.h"
#include "network/server_interface.h"
#include "game/gui/screen.h"
#include "graphics/gfx_settings.h"
#include "graphics/gui_util.h"
#include "item/items.h"
#include "platform/controller_events.h"
#include "platform/gfx.h"
#include "platform/input.h"
#include "platform/input_glyph.h"
#include "platform/texture.h"
#include "platform/time.h"

extern int screen_ingame_hint_row(const struct screen_ingame_hint_ctx* c,
	struct screen_ingame_hint out[SCREEN_INGAME_HINT_MAX]);
extern bool screen_ingame_gameplay_hint_layout(
	const struct input_player_frame* input, int width, int height,
	bool chat_socket, const struct screen_ingame_hint* hints, int count,
	struct gutil_hint_row* row);

/* ---- doubles -------------------------------------------------------------- */
enum { Q_HINT, Q_CHAT, Q_OTHER, Q_CLASSES };
static struct frame_stats {
	unsigned quads[Q_CLASSES];
	uint64_t digest[Q_CLASSES];
	unsigned hotbar_bodies, rails, items, sockets;
	unsigned icon_quads; /* SPLITHUD-S r2: hearts/armour/air (icons.png) */
} F;
static bool texture_enabled = true;
static struct tex_gfx* bound_texture;
static enum gfx_blend blend_mode = MODE_BLEND;
static int view_h = 480;
/* Section M: on a frame that must draw NO socket the socket's column is not
 * set apart, so the play row can be compared with the offline row whole. */
static bool chat_column = true;

static void fnv(uint64_t* h, const void* data, size_t n) {
	const uint8_t* p = data;
	for(size_t i = 0; i < n; i++) {
		*h ^= p[i];
		*h *= 1099511628211ull;
	}
}
static int texture_id(const struct tex_gfx* t) {
	return t == &texture_gui_widgets ? 1 : t == &texture_icons ? 2
		: t == &texture_controls ? 3 : t == &texture_approved_controls ? 4
		: t == &texture_font ? 5 : t == &texture_pointer ? 6 : 7;
}
void __wrap_gfx_bind_texture(struct tex_gfx* t);
void __wrap_gfx_bind_texture(struct tex_gfx* t) { bound_texture = t; }
void __wrap_gfx_texture(bool enabled);
void __wrap_gfx_texture(bool enabled) { texture_enabled = enabled; }
void __wrap_gfx_blending(enum gfx_blend mode);
void __wrap_gfx_blending(enum gfx_blend mode) { blend_mode = mode; }
void __wrap_gfx_alpha_test(bool enabled);
void __wrap_gfx_alpha_test(bool enabled) { (void)enabled; }
int __wrap_gfx_width(void);
int __wrap_gfx_width(void) { return 640; }
int __wrap_gfx_height(void);
int __wrap_gfx_height(void) { return 480; }
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c,
	const uint16_t* uv);
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c,
	const uint16_t* uv) {
	struct screen_ingame_hud_layout L;
	screen_ingame_hud_layout(640, view_h, &L);
	for(size_t q = 0; q + 4 <= n; q += 4) {
		int x0 = v[q * 3], y0 = v[q * 3 + 1];
		for(size_t i = q; i < q + 4; i++) {
			if(v[i * 3] < x0) x0 = v[i * 3];
			if(v[i * 3 + 1] < y0) y0 = v[i * 3 + 1];
		}
		/* SPLITHUD-S: a split PLAY pane draws its hint row at design S's
		 * own rows (glyph cells from height - 46, shadows one row lower),
		 * above the menus' band; full screen keeps the band. */
		int hint_top = screen_ingame_split_pane(view_h)
			? view_h - SCREEN_INGAME_SPLIT_S_GLYPH_UP : L.row.y;
		int cls = gstate.remote_session && chat_column && x0 >= 512
				&& y0 >= L.hotbar.y ? Q_CHAT
			: y0 >= hint_top ? Q_HINT : Q_OTHER;
		int state[3] = {texture_enabled ? texture_id(bound_texture) : 0,
			(int)blend_mode, (int)texture_enabled};
		F.quads[cls]++;
		fnv(&F.digest[cls], state, sizeof state);
		fnv(&F.digest[cls], v + q * 3, 12 * sizeof *v);
		fnv(&F.digest[cls], c + q * 4, 16);
		fnv(&F.digest[cls], uv + q * 2, 8 * sizeof *uv);
		int width = v[q * 3 + 3] - v[q * 3];
		if(texture_enabled && bound_texture == &texture_gui_widgets
		   && uv[q * 2] == 0 && uv[q * 2 + 1] == 0
		   && (width == 182 * GFX_GUI_SCALE
			   /* SPLITHUD-S: split PLAY's body is scale 1 (menus and the
			    * controller card keep the scale-2 menu hotbar) */
			   || (screen_ingame_split_pane(view_h)
				   && width == 182 * SCREEN_INGAME_SPLIT_S_SCALE)))
			F.hotbar_bodies++;
		if(texture_enabled && bound_texture == &texture_gui_widgets
		   && uv[q * 2] == 1 && uv[q * 2 + 1] == 23)
			F.rails++;
		if(texture_enabled && bound_texture == &texture_icons)
			F.icon_quads++;
		/* The socket frame: gui.png (0,22) at the socket's own column. */
		if(texture_enabled && bound_texture == &texture_gui_widgets
		   && uv[q * 2] == 0 && uv[q * 2 + 1] == 22 && v[q * 3] == 640 - 128)
			F.sockets++;
	}
}
void __wrap_gutil_draw_item(struct item_data* item, int x, int y, int layer);
void __wrap_gutil_draw_item(struct item_data* item, int x, int y, int layer) {
	int rec[6] = {item->id, item->count, item->durability, x, y, layer};
	fnv(&F.digest[Q_OTHER], rec, sizeof rec);
	F.items++;
}
static const int font_widths[256] = {5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,4,1,4,5,5,5,5,2,4,4,4,5,1,5,1,5,5,5,5,5,5,5,5,5,5,5,1,1,4,5,4,5,6,5,5,5,5,5,5,5,5,3,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,3,5,3,5,5,2,5,5,5,5,5,4,5,5,1,5,4,2,5,5,5,5,5,5,5,3,5,5,5,5,5,5,4,1,4,6,5};
void __wrap_tex_gfx_lookup(struct tex_gfx* t, int x, int y, uint8_t* rgba);
void __wrap_tex_gfx_lookup(struct tex_gfx* t, int x, int y, uint8_t* rgba) {
	assert(t == &texture_font);
	int k = x / 8 + (y / 8) * 16;
	memset(rgba, x % 8 < font_widths[k] ? 255 : 0, 4);
}

/* The clock the HUD reads: moved only by the test. */
static uint64_t now_ms = 1000000;
static uint64_t now_sub_us; /* fractional cadences (round 2, section L) */
ptime_t __wrap_time_get(void);
ptime_t __wrap_time_get(void) {
	uint64_t us = now_ms * 1000 + now_sub_us;
	return (ptime_t) {.tv_sec = (time_t)(us / 1000000),
		.tv_nsec = (long)(us % 1000000) * 1000L};
}
/* One rendered frame `ms` later: main.c advances render_frame_serial once
 * per frame, whether or not any play HUD is drawn on it. */
static void advance(uint64_t ms) {
	now_ms += ms;
	gstate.render_frame_serial++;
}
/* The next rendered frame, at `us` microseconds after now_ms. */
static void frame_at_us(uint64_t us) {
	now_sub_us = us;
	gstate.render_frame_serial++;
}
static void sub_us_fold(void) {
	now_ms += now_sub_us / 1000 + 1;
	now_sub_us = 0;
}

/* The local world-load send is refused here (no server thread in this rig);
 * the production gate must advance the play session all the same. */
static unsigned load_sends;
bool __wrap_svin_rpc_send(struct server_rpc* call);
bool __wrap_svin_rpc_send(struct server_rpc* call) {
	(void)call;
	load_sends++;
	return false;
}

/* Counted config readers and allocator (hot-path rules 1 and 2). */
static unsigned config_reads, heap_calls;
static bool counting;
int __real_config_read_int(struct config* c, const char* key, int fallback);
int __wrap_config_read_int(struct config* c, const char* key, int fallback);
int __wrap_config_read_int(struct config* c, const char* key, int fallback) {
	config_reads += counting;
	return __real_config_read_int(c, key, fallback);
}
bool __real_config_read_flag(const struct config* c, const char* key, bool fallback);
bool __wrap_config_read_flag(const struct config* c, const char* key, bool fallback);
bool __wrap_config_read_flag(const struct config* c, const char* key, bool fallback) {
	config_reads += counting;
	return __real_config_read_flag(c, key, fallback);
}
const char* __real_config_read_string(struct config* c, const char* key,
	const char* fallback);
const char* __wrap_config_read_string(struct config* c, const char* key,
	const char* fallback);
const char* __wrap_config_read_string(struct config* c, const char* key,
	const char* fallback) {
	config_reads += counting;
	return __real_config_read_string(c, key, fallback);
}
bool __real_config_read_int_array(struct config* c, const char* key, int* dest,
	size_t* length);
bool __wrap_config_read_int_array(struct config* c, const char* key, int* dest,
	size_t* length);
bool __wrap_config_read_int_array(struct config* c, const char* key, int* dest,
	size_t* length) {
	config_reads += counting;
	return __real_config_read_int_array(c, key, dest, length);
}
void* __real_malloc(size_t n);
void* __wrap_malloc(size_t n);
void* __wrap_malloc(size_t n) { heap_calls += counting; return __real_malloc(n); }
void* __real_calloc(size_t a, size_t b);
void* __wrap_calloc(size_t a, size_t b);
void* __wrap_calloc(size_t a, size_t b) { heap_calls += counting; return __real_calloc(a, b); }
void* __real_realloc(void* p, size_t n);
void* __wrap_realloc(void* p, size_t n);
void* __wrap_realloc(void* p, size_t n) { heap_calls += counting; return __real_realloc(p, n); }

/* ---- rig ------------------------------------------------------------------ */
static struct window_container inventory[2];
static struct input_player_frame pad[3]; /* Remote+Nunchuk, Classic, GameCube */
static const enum input_category pad_category[3] = {INPUT_CAT_NUNCHUK,
	INPUT_CAT_CLASSIC_CONTROLLER, INPUT_CAT_GAMECUBE};
static const char* const pad_name[3] = {"Remote+Nunchuk", "Classic", "GameCube"};

static void set_mode(unsigned player, int mode) {
	struct input_owner_prefs p = input_owner_prefs(player);
	p.button_hints = mode;
	assert(input_owner_prefs_set(player, &p));
	assert(input_owner_button_hints(player) == mode);
}

/* One production HUD frame for `player` in a pane `height` tall. */
static struct frame_stats frame(unsigned player, int height) {
	memset(&F, 0, sizeof F);
	for(int k = 0; k < Q_CLASSES; k++) F.digest[k] = 1469598103934665603ull;
	view_h = height;
	gfx_blending(MODE_BLEND);
	gfx_texture(true);
	screen_ingame_render2D_owned(&gstate.players[player], &pad[0], 640, height);
	return F;
}
/* `ms` of play for `player`, one HUD frame every `step` ms. */
static struct frame_stats play(unsigned player, int height, uint32_t ms,
	uint32_t step) {
	struct frame_stats last = {0};
	assert(ms % step == 0);
	for(uint32_t t = 0; t < ms; t += step) {
		advance(step);
		last = frame(player, height);
	}
	return last;
}
static void hold_item(unsigned player, int id) {
	struct inventory* inv = windowc_get_latest(&inventory[player]);
	struct item_data item = {.id = id, .count = id ? 1 : 0};
	inventory_set_hotbar(inv, 0);
	inventory_set_slot(inv, INVENTORY_SLOT_HOTBAR, item);
}
/* A new join. Player 2: a new local generation. Player 1: the play session
 * serial, as loading_notice.c / main.c advance it (section J drives the
 * production local-world gate itself). The achievement epoch is NOT touched:
 * it stays what rig_init made it for the whole run. */
static void new_session(unsigned player) {
	if(player) gstate.players[1].local_generation++;
	else gstate.play_session_serial++;
}
static bool same_other(const struct frame_stats* a, const struct frame_stats* b) {
	return a->quads[Q_OTHER] == b->quads[Q_OTHER]
		&& a->digest[Q_OTHER] == b->digest[Q_OTHER] && a->items == b->items
		&& a->hotbar_bodies == b->hotbar_bodies && a->rails == b->rails;
}

static void rig_init(void) {
	static uint8_t controls_texel[4];
	texture_controls.data = controls_texel;
	gstate.config_user.root = json_value_init_object();
	texture_font.width = texture_font.height = 128;
	gutil_reset_font(&texture_font);
	texture_gui_widgets.width = texture_gui_widgets.height = 256;
	texture_icons.width = texture_icons.height = 256;
	blocks_init();
	items_init();
	static struct entity body[2];
	for(unsigned p = 0; p < 2; p++) {
		body[p].health = 160;
		assert(windowc_create(&inventory[p], WINDOW_TYPE_INVENTORY,
							  INVENTORY_SIZE));
		gstate.players[p].windows[WINDOWC_INVENTORY] = &inventory[p];
		gstate.players[p].local_player = &body[p];
		gstate.players[p].menu_host.recovery.phase = CONTROLLER_RECOVERY_NONE;
	}
	gstate.players[0].achievement_epoch = 40;
	gstate.players[1].local_generation = 7;
	gstate.world_loaded = true;
	gstate.debug_overlay = false;
	gstate.remote_session = false;
	/* The Sneak marker is latched by the capture lever (the PC build has no
	 * toggle), exactly as the capture rig does it. */
	JSON_Object* root = json_object(gstate.config_user.root);
	assert(json_object_dotset_boolean(root, "ui.sneak_toggle_indicator", 1)
		   == JSONSuccess);
	assert(json_object_dotset_number(root, "debug.sneak_indicator_capture", 1)
		   == JSONSuccess);
	/* The three shipped pads' glyph frames, from config_wii.json through the
	 * production resolver. */
	struct config cfg;
	assert(config_create(&cfg, "config_wii.json"));
	static const struct { enum input_button b; const char* key; } keys[] = {
		{IB_OPEN_INVENTORY, "input.open_inventory"},
		{IB_JUMP, "input.player_jump"},
		{IB_ACTION1, "input.item_action_left"},
		{IB_ACTION2, "input.item_action_right"},
		{IB_HOME, "input.open_menu"},
		{IB_SNEAK, "input.player_sneak"},
		{IB_CHAT, "input.chat"}};
	static int map[IB_COUNT][INPUT_BINDINGS_PER_ACTION];
	static size_t lengths[IB_COUNT];
	for(size_t k = 0; k < sizeof keys / sizeof keys[0]; k++) {
		lengths[keys[k].b] = INPUT_BINDINGS_PER_ACTION;
		assert(config_read_int_array(&cfg, keys[k].key, map[keys[k].b],
									 &lengths[keys[k].b]));
	}
	for(int f = 0; f < 3; f++) {
		pad[f] = (struct input_player_frame) {.connected = true,
			.category = pad_category[f]};
		input_glyph_frame(&pad[f], map, lengths);
	}
	config_destroy(&cfg);
}

/* ---- A. Always (the default) draws what the parent drew -------------------
 * Digests of whole production frames for fixed inputs, taken on the parent
 * (a70b2678f, where this file's first run printed them) and required
 * unchanged here: full screen offline with an empty hand and with food, a
 * split pane, and online with the chat socket. */
static void check_always_identity(void) {
	static const struct {
		const char* what;
		unsigned player;
		int height, item;
		bool remote;
		uint64_t hint, chat, other;
		unsigned nh, nc, no;
	} golden[] = {
		/* DESIGN-BUILD 11-22 kit digest update (lane 3, plan R2.2): hint row
		 * style B -- every word and glyph of the full-screen row now has a
		 * black twin at (+2,+2) (4 / 5 more glyph quads) and the font grey
		 * shadow is gone, so the three FULL-SCREEN hint digests moved; chat
		 * and "other" (hearts, hotbar, rail) are unchanged, and so is the
		 * split pane (design S draws its own row). Old -> new on 24d5447ca:
		 * empty hand + online 0xf41bb26d4fb4725f/50 -> 0xc4556e5fbcd501db/54,
		 * bread 0xc9199e9ef9be7b69/57 -> 0x73e0eba52f57b87f/62. Pictures:
		 * merge/lane3/kit-pairs/ kit-hints (the same painter, bright and
		 * dark ground). */
		{"full, empty hand", 0, 480, 0, false, 0xc4556e5fbcd501dbull,
		 0x14650fb0739d0383ull, 0x6d249e81214c6dd7ull, 54, 0, 34},
		{"full, bread", 0, 480, ITEM_BREAD, false, 0x73e0eba52f57b87full,
		 0x14650fb0739d0383ull, 0xc945c440883879f2ull, 62, 0, 34},
		/* SPLITHUD-S (maintainer-approved design S, 2026-11-21): split PLAY
		 * is redrawn at Beta scale 1 by design, so this ONE golden moved
		 * (was 0x1a480be9d5cee32f / 0xfea2319e640a0c23, 50/0/34); the three
		 * full-screen goldens are unchanged. test_ui_geometry
		 * check_split_play_hud_s pins the new positions as literals. */
		{"split pane, player 2", 1, 240, 0, false, 0x1ba48ab6dc698283ull,
		 0x14650fb0739d0383ull, 0x59d6c0aea5a56da7ull, 54, 0, 34},
		{"online, empty hand", 0, 480, 0, true, 0xc4556e5fbcd501dbull,
		 0x9b62c7f39ea7b231ull, 0x6d249e81214c6dd7ull, 54, 11, 34},
	};
	assert(input_owner_button_hints(0) == INPUT_HINTS_ALWAYS
		   && input_owner_button_hints(1) == INPUT_HINTS_ALWAYS
		   && "Always is the default");
	bool ok = true;
	for(size_t k = 0; k < sizeof golden / sizeof golden[0]; k++) {
		hold_item(golden[k].player, golden[k].item);
		gstate.remote_session = golden[k].remote;
		advance(16);
		struct frame_stats s = frame(golden[k].player, golden[k].height);
		printf("  {\"%s\", %u, %d, %d, %s, 0x%016llxull, 0x%016llxull, "
			   "0x%016llxull, %u, %u, %u},\n", golden[k].what, golden[k].player,
			   golden[k].height, golden[k].item,
			   golden[k].remote ? "true" : "false",
			   (unsigned long long)s.digest[Q_HINT],
			   (unsigned long long)s.digest[Q_CHAT],
			   (unsigned long long)s.digest[Q_OTHER], s.quads[Q_HINT],
			   s.quads[Q_CHAT], s.quads[Q_OTHER]);
		ok &= s.digest[Q_HINT] == golden[k].hint
			&& s.digest[Q_CHAT] == golden[k].chat
			&& s.digest[Q_OTHER] == golden[k].other
			&& s.quads[Q_HINT] == golden[k].nh && s.quads[Q_CHAT] == golden[k].nc
			&& s.quads[Q_OTHER] == golden[k].no;
		assert(s.quads[Q_HINT] > 0 && s.hotbar_bodies == 1 && s.rails == 1);
		assert((s.sockets == 1) == golden[k].remote && s.sockets <= 1
			   && "the chat socket is drawn online, and only online");
	}
	gstate.remote_session = false;
	hold_item(0, 0);
	hold_item(1, 0);
	assert(ok && "Always no longer draws what the parent drew");
	printf("PASS A Always == parent: %zu whole-frame digests (full, food, "
		   "split pane, online socket)\n", sizeof golden / sizeof golden[0]);
}

/* ---- B. Off: no play hints; hearts, hotbar and Sneak do not move ---------- */
static void check_off(void) {
	static const int heights[2] = {480, 240};
	for(int v = 0; v < 2; v++) {
		unsigned player = (unsigned)v;
		set_mode(player, INPUT_HINTS_ALWAYS);
		advance(16);
		struct frame_stats on = frame(player, heights[v]);
		set_mode(player, INPUT_HINTS_OFF);
		advance(16);
		struct frame_stats off = frame(player, heights[v]);
		assert(on.quads[Q_HINT] > 0);
		assert(off.quads[Q_HINT] == 0 && "Off still draws play hints");
		assert(off.hotbar_bodies == 1 && off.rails == 1
			   && "one live hotbar and the Sneak marker stay");
		assert(same_other(&on, &off)
			   && "hearts / hotbar / Sneak marker changed when the hints went");
		struct screen_ingame_hud_layout a, b;
		screen_ingame_hud_layout(640, heights[v], &a);
		set_mode(player, INPUT_HINTS_ALWAYS);
		screen_ingame_hud_layout(640, heights[v], &b);
		assert(!memcmp(&a, &b, sizeof a));
	}
	/* Online: the Chat cell is the socket (card 16); Off hides the play
	 * hints only. */
	gstate.remote_session = true;
	set_mode(0, INPUT_HINTS_ALWAYS);
	advance(16);
	struct frame_stats on = frame(0, 480);
	set_mode(0, INPUT_HINTS_OFF);
	advance(16);
	struct frame_stats off = frame(0, 480);
	assert(on.sockets == 1 && off.sockets == 1
		   && on.quads[Q_CHAT] > 0 && off.quads[Q_CHAT] == on.quads[Q_CHAT]
		   && off.digest[Q_CHAT] == on.digest[Q_CHAT]
		   && "the online chat socket must stay exactly as it was");
	assert(off.quads[Q_HINT] == 0 && same_other(&on, &off));
	gstate.remote_session = false;
	set_mode(0, INPUT_HINTS_ALWAYS);
	puts("PASS B Off: no play hints (full, split pane, online); hearts, "
		 "hotbar, Sneak marker and the online chat socket identical");
}

/* ---- C. First minutes: 179.9 s shown, 180.0 s gone ------------------------ */
static void check_boundary(void) {
	new_session(0);
	set_mode(0, INPUT_HINTS_FIRST_MINUTES);
	advance(5000);
	struct frame_stats first = frame(0, 480); /* the clock starts here */
	assert(first.quads[Q_HINT] > 0);
	struct frame_stats s = play(0, 480, 179900, 100);
	assert(s.quads[Q_HINT] > 0 && "hints gone before 180 s of play");
	s = play(0, 480, 100, 100);
	assert(s.quads[Q_HINT] == 0 && "hints still drawn at 180.0 s of play");
	assert(same_other(&first, &s)
		   && "hearts / hotbar / Sneak marker moved when the hints ran out");
	s = play(0, 480, 60000, 100);
	assert(s.quads[Q_HINT] == 0);
	/* A 60 fps cadence reaches the same boundary (20 ms frames). */
	new_session(0);
	(void)frame(0, 480);
	s = play(0, 480, 179980, 20);
	assert(s.quads[Q_HINT] > 0);
	s = play(0, 480, 20, 20);
	assert(s.quads[Q_HINT] == 0);
	puts("PASS C First minutes: drawn at 179.9 s of play, gone at 180.0 s "
		 "(100 ms and 20 ms frames); nothing else moves");
}

/* ---- D. Only play counts --------------------------------------------------- */
static void check_suspension(void) {
	new_session(0);
	set_mode(0, INPUT_HINTS_FIRST_MINUTES);
	(void)frame(0, 480);
	(void)play(0, 480, 60000, 100);
	/* A menu, Pause, the death screen or a loading screen that owns the
	 * frame: this HUD is not drawn at all for ten minutes. */
	advance(600000);
	(void)frame(0, 480);
	/* The single-view Pause drawn OVER the HUD for five minutes. */
	gstate.players[0].pause.open = true;
	(void)play(0, 480, 300000, 100);
	gstate.players[0].pause.open = false;
	/* Dead in a split pane, then a respawn load, five minutes each. */
	gstate.players[0].death.active = true;
	(void)play(0, 480, 300000, 100);
	gstate.players[0].death.active = false;
	gstate.players[0].local_respawn_loading = true;
	(void)play(0, 480, 300000, 100);
	gstate.players[0].local_respawn_loading = false;
	/* This player's controller card. */
	gstate.players[0].menu_host.recovery.phase = CONTROLLER_RECOVERY_LOST;
	struct frame_stats card = play(0, 480, 300000, 100);
	assert(card.quads[Q_HINT] == 0 && "play hints under the controller card");
	gstate.players[0].menu_host.recovery.phase = CONTROLLER_RECOVERY_NONE;
	/* Back in play: the first frame restarts the count, then exactly the
	 * remaining 120 s are left. */
	(void)frame(0, 480);
	struct frame_stats s = play(0, 480, 119900, 100);
	assert(s.quads[Q_HINT] > 0
		   && "time in Pause / menus / death / loading was counted as play");
	s = play(0, 480, 100, 100);
	assert(s.quads[Q_HINT] == 0);
	puts("PASS D only play counts: a menu, Pause, death, loading and the "
		 "controller card stop the clock; 60 s + 120 s of play = 180 s");
}

/* ---- E. Each player has their own three minutes --------------------------- */
static void check_late_join(void) {
	set_mode(0, INPUT_HINTS_FIRST_MINUTES);
	set_mode(1, INPUT_HINTS_FIRST_MINUTES);
	new_session(0);
	(void)frame(0, 240);
	(void)play(0, 240, 170000, 100); /* player 1 alone: 170 s */
	new_session(1);                  /* player 2 joins late */
	struct frame_stats p1 = {0}, p2 = {0};
	(void)frame(0, 240);
	(void)frame(1, 240);
	for(int t = 0; t < 9900; t += 100) {
		advance(100);
		p1 = frame(0, 240);
		p2 = frame(1, 240);
	}
	assert(p1.quads[Q_HINT] > 0 && p2.quads[Q_HINT] > 0);
	advance(100);
	p1 = frame(0, 240);
	p2 = frame(1, 240);
	assert(p1.quads[Q_HINT] == 0 && "player 2's join restarted player 1");
	assert(p2.quads[Q_HINT] > 0 && "a late player 2 gets their own minutes");
	assert(p1.hotbar_bodies == 1 && p2.hotbar_bodies == 1);
	for(int t = 0; t < 169900; t += 100) {
		advance(100);
		p1 = frame(0, 240);
		p2 = frame(1, 240);
	}
	assert(p1.quads[Q_HINT] == 0 && p2.quads[Q_HINT] > 0);
	advance(100);
	p2 = frame(1, 240);
	assert(p2.quads[Q_HINT] == 0);
	/* Player 2 leaves and joins again: fresh minutes, player 1 unchanged. */
	new_session(1);
	advance(100);
	p1 = frame(0, 240);
	p2 = frame(1, 240);
	assert(p1.quads[Q_HINT] == 0 && p2.quads[Q_HINT] > 0);
	/* Player 1 starts a new world: fresh minutes, player 2 unchanged. */
	(void)play(1, 240, 180000, 100);
	new_session(0);
	advance(100);
	p1 = frame(0, 240);
	p2 = frame(1, 240);
	assert(p1.quads[Q_HINT] > 0 && p2.quads[Q_HINT] == 0);
	puts("PASS E own minutes: a late player 2 gets 180 s of their own, "
		 "player 1's clock is not restarted; a rejoin and a new world start "
		 "only their own player's clock");
}

/* ---- F. The option applies during play ------------------------------------ */
static void check_mode_change(void) {
	new_session(0);
	set_mode(0, INPUT_HINTS_FIRST_MINUTES);
	(void)frame(0, 480);
	(void)play(0, 480, 60000, 100);
	set_mode(0, INPUT_HINTS_OFF);
	struct frame_stats s = play(0, 480, 100, 100);
	assert(s.quads[Q_HINT] == 0 && "Off waited for a restart");
	set_mode(0, INPUT_HINTS_FIRST_MINUTES);
	s = play(0, 480, 100, 100);
	assert(s.quads[Q_HINT] > 0 && "First minutes waited for a restart");
	/* The minutes are play time whatever the option says meanwhile. */
	set_mode(0, INPUT_HINTS_OFF);
	(void)play(0, 480, 60000, 100);
	set_mode(0, INPUT_HINTS_ALWAYS);
	s = play(0, 480, 59600, 100);
	assert(s.quads[Q_HINT] > 0);
	set_mode(0, INPUT_HINTS_FIRST_MINUTES);
	s = play(0, 480, 100, 100); /* 179.9 s */
	assert(s.quads[Q_HINT] > 0);
	s = play(0, 480, 100, 100); /* 180.0 s */
	assert(s.quads[Q_HINT] == 0);
	set_mode(0, INPUT_HINTS_ALWAYS);
	s = play(0, 480, 100, 100);
	assert(s.quads[Q_HINT] > 0 && "Always waited for a restart");
	set_mode(0, INPUT_HINTS_FIRST_MINUTES);
	s = play(0, 480, 100, 100);
	assert(s.quads[Q_HINT] == 0 && "the minutes started again on a change");
	set_mode(0, INPUT_HINTS_ALWAYS);
	puts("PASS F the option applies at once, both ways, and never restarts "
		 "the minutes");
}

/* ---- G. Only what can be done now; 5 full / 4 split; each pad's glyphs ---- */
static bool row_has(const struct gutil_hint_row* row, const char* label) {
	for(int k = 0; k < row->count; k++)
		if(!strcmp(row->cells[k].label, label)) return true;
	return false;
}
static void check_content(void) {
	/* Held item, through the production frame. */
	set_mode(0, INPUT_HINTS_ALWAYS);
	hold_item(0, 0);
	advance(16);
	struct frame_stats empty = frame(0, 480);
	hold_item(0, ITEM_BREAD);
	advance(16);
	struct frame_stats food = frame(0, 480);
	assert(food.quads[Q_HINT] > empty.quads[Q_HINT]
		   && "held food did not add Eat");
	set_mode(0, INPUT_HINTS_OFF);
	advance(16);
	struct frame_stats off = frame(0, 480);
	assert(off.quads[Q_HINT] == 0);
	hold_item(0, 0);
	set_mode(0, INPUT_HINTS_ALWAYS);

	static const struct screen_ingame_hint_ctx ctxs[] = {
		{.target = SCREEN_INGAME_HINT_NONE},
		{.target = SCREEN_INGAME_HINT_NONE, .held = SCREEN_INGAME_HELD_FOOD},
		{.target = SCREEN_INGAME_HINT_BLOCK, .held = SCREEN_INGAME_HELD_BLOCK},
		{.target = SCREEN_INGAME_HINT_BLOCK, .block_usable = true},
		{.target = SCREEN_INGAME_HINT_BLOCK},
		{.target = SCREEN_INGAME_HINT_ENTITY, .entity_left = "Attack",
		 .entity_right = "Ride"},
		{.target = SCREEN_INGAME_HINT_ENTITY, .entity_left = "Attack"}};
	int rows = 0;
	for(int f = 0; f < 3; f++) {
		/* Each pad binds Sneak; the marker itself carries no glyph (glyphs
		 * live in the hint row only), so one marker serves all three. */
		assert(pad[f].glyphs[IB_SNEAK] >= 0 && "this pad has no Sneak binding");
		for(size_t c = 0; c < sizeof ctxs / sizeof ctxs[0]; c++) {
			struct screen_ingame_hint h[SCREEN_INGAME_HINT_MAX];
			int n = screen_ingame_hint_row(&ctxs[c], h);
			for(int view = 0; view < 3; view++) {
				int height = view == 1 ? 240 : 480;
				bool online = view == 2;
				int cap = height == 240 ? 4 : online ? 4 : 5;
				struct gutil_hint_row row;
				assert(screen_ingame_gameplay_hint_layout(&pad[f], 640, height,
					online, h, n, &row));
				if(row.count > cap || !row_has(&row, "Pause")) {
					printf("  FAIL %s ctx %zu view %d: %d cells (cap %d)\n",
						   pad_name[f], c, view, row.count, cap);
					assert(false && "over the cap, or Pause was dropped");
				}
				/* Jump goes first, then Inventory; the target's actions stay. */
				if(n > cap) assert(!row_has(&row, "Jump"));
				if(n <= cap && !online)
					assert(row.count == n && "a hint was dropped under the cap");
				if(ctxs[c].target == SCREEN_INGAME_HINT_BLOCK)
					assert(row_has(&row, "Mine"));
				if(ctxs[c].entity_left) assert(row_has(&row, "Attack"));
				if(ctxs[c].entity_right) assert(row_has(&row, "Ride"));
				/* This pad's own glyph on every cell. */
				for(int k = 0; k < row.count; k++) {
					assert(row.cells[k].glyph_count == 1
						   && row.cells[k].glyph[0] >= 0);
					bool found = false;
					for(int i = 0; i < n; i++)
						found |= !strcmp(h[i].label, row.cells[k].label)
							&& row.cells[k].glyph[0] == pad[f].glyphs[h[i].button];
					assert(found && "a cell shows another pad's glyph");
				}
				/* Inside the pane's safe area (x 32..607; y >= 24). */
				assert(row.strip.x >= 32
					   && row.strip.x + row.strip.width <= 608
					   && row.strip.y >= 24
					   && row.strip.y + row.strip.height
						   <= height - (height == 240 ? 16 : 24));
				rows++;
			}
		}
	}
	/* The three pads really differ (the row is not one pad's glyphs). */
	assert(pad[0].glyphs[IB_JUMP] != pad[1].glyphs[IB_JUMP]
		   && pad[1].glyphs[IB_JUMP] != pad[2].glyphs[IB_JUMP]);
	printf("PASS G content: held food adds Eat; %d rows (3 pads x 7 targets "
		   "x full / split / online) at most 5 full, 4 split, 4 + Chat "
		   "online, Pause kept, Jump first to go, own-pad glyphs, in the "
		   "safe area; every pad binds Sneak\n", rows);
}

/* ---- H. Hot path: no config read, no heap, no work when hidden ------------ */
static void check_hot_path(void) {
	set_mode(0, INPUT_HINTS_ALWAYS);
	(void)frame(0, 480); /* the read-once caches are filled before counting */
	unsigned always_quads = 0, hidden_quads = 0;
	for(int mode = 0; mode < INPUT_HINTS_COUNT; mode++) {
		set_mode(0, mode);
		set_mode(1, mode);
		new_session(0);
		new_session(1);
		config_reads = heap_calls = 0;
		counting = true;
		for(int k = 0; k < 600; k++) {
			advance(16);
			struct frame_stats a = frame(0, 240);
			struct frame_stats b = frame(1, 240);
			if(mode == INPUT_HINTS_ALWAYS)
				always_quads = a.quads[Q_HINT] + a.quads[Q_OTHER];
			if(mode == INPUT_HINTS_OFF)
				hidden_quads = a.quads[Q_HINT] + a.quads[Q_OTHER];
			(void)b;
		}
		counting = false;
		if(config_reads || heap_calls) {
			printf("  FAIL mode %d: %u config reads, %u heap calls in 600 "
				   "two-pane frames\n", mode, config_reads, heap_calls);
			assert(false && "the HUD read the config tree or the heap per frame");
		}
	}
	assert(hidden_quads < always_quads);
	printf("PASS H hot path: 0 config reads and 0 heap calls in 3 x 600 "
		   "two-pane frames (Always, First minutes, Off); a pane draws %u "
		   "quads with hints and %u without (none added)\n", always_quads,
		   hidden_quads);
	set_mode(0, INPUT_HINTS_ALWAYS);
	set_mode(1, INPUT_HINTS_ALWAYS);
}

/* ---- I. Controller card: one hotbar, no play hints ------------------------ */
static void check_recovery(void) {
	set_mode(1, INPUT_HINTS_ALWAYS);
	struct client_session* guest = &gstate.players[1];
	guest->menu_host.recovery.phase = CONTROLLER_RECOVERY_LOST;
	guest->menu_host.recovery.reason = CONTROLLER_EVENT_DISCONNECTED;
	advance(16);
	struct frame_stats hud = frame(1, 240);
	assert(hud.quads[Q_HINT] == 0 && hud.hotbar_bodies == 0
		   && "the play HUD drew under the controller card");
	/* main.c then paints the card, which carries the hearts and the hotbar. */
	memset(&F, 0, sizeof F);
	for(int k = 0; k < Q_CLASSES; k++) F.digest[k] = 1469598103934665603ull;
	local_menu_host_recovery_render(guest, &pad[0], 640, 240);
	/* SPLITHUD-S r2 (maintainer 2026-11-20 late: "in split they should only
	 * hide in menus"): the controller-lost card owns its split pane like a
	 * menu, so that pane shows NO hearts and NO hotbar under it (the real
	 * Wii #660d5ad64 still drew them at the old scale 2, ss13/ss23). */
	assert(F.hotbar_bodies == 0 && F.icon_quads == 0
		   && "a split controller card must hide the pane's hearts and hotbar");
	guest->menu_host.recovery.phase = CONTROLLER_RECOVERY_NONE;
	advance(16);
	hud = frame(1, 240);
	assert(hud.quads[Q_HINT] > 0 && hud.hotbar_bodies == 1);
	puts("PASS I controller card (split): no play hints, no hearts and no "
		 "hotbar under it while it is up, the play HUD back after it");
}

/* ======================= ROUND 2 (R-UI11a findings) ======================= */

/* ---- J. P1-1: player 1's minutes restart with every world / server session,
 * with achievements DOWN (epoch 0 the whole time) ------------------------- */
static void check_session_edge(void) {
	uint64_t saved_epoch = gstate.players[0].achievement_epoch;
	gstate.players[0].achievement_epoch = 0; /* achievements init FAILED */
	set_mode(0, INPUT_HINTS_FIRST_MINUTES);
	struct frame_stats s = {0};
	for(int world = 1; world <= 2; world++) {
		/* The production local-world gate (title / world list -> load). */
		uint32_t before = gstate.play_session_serial;
		unsigned sends = load_sends;
		(void)loading_notice_gate_load_world(world == 1 ? "saves/W1" : "saves/W2",
			&screen_select_world);
		assert(load_sends == sends + 1 && "the gate did not send the load");
		assert(gstate.play_session_serial == before + 1
			   && "a world load did not start a new play session");
		assert(gstate.players[0].achievement_epoch == 0);
		advance(3000); /* the loading screen */
		s = frame(0, 480);
		if(s.quads[Q_HINT] == 0) {
			printf("  FAIL J world %d (achievements down): no hints on the "
				   "first play frame - the minutes of the world before "
				   "carried over\n", world);
			assert(false && "player 1's minutes did not restart with the world");
		}
		s = play(0, 480, 179900, 100);
		assert(s.quads[Q_HINT] > 0);
		s = play(0, 480, 100, 100);
		assert(s.quads[Q_HINT] == 0 && "hints still drawn at 180.0 s");
		/* Achievements coming up late, or a portal / death, is not a join. */
		gstate.players[0].achievement_epoch = 0;
	}
	/* A server session (main.c's remote start advances the same serial). */
	gstate.play_session_serial++;
	gstate.remote_session = true;
	advance(3000);
	s = frame(0, 480);
	assert(s.quads[Q_HINT] > 0 && "a server session did not restart the minutes");
	s = play(0, 480, 179900, 100);
	assert(s.quads[Q_HINT] > 0);
	s = play(0, 480, 100, 100);
	assert(s.quads[Q_HINT] == 0);
	gstate.remote_session = false;
	/* The achievement epoch is no longer an edge: a change mid-session
	 * (achievements recovering, a reconnect of that system) restarts nothing. */
	gstate.players[0].achievement_epoch = 77;
	s = play(0, 480, 100, 100);
	assert(s.quads[Q_HINT] == 0 && "the achievement epoch restarted the minutes");
	gstate.players[0].achievement_epoch = saved_epoch;
	set_mode(0, INPUT_HINTS_ALWAYS);
	puts("PASS J session edge: with achievements down (epoch 0) world 1, "
		 "world 2 (production load gate) and a server session each give "
		 "player 1 a fresh 180 s; an epoch change restarts nothing");
}

/* ---- K. P1-2: short suspensions are never charged ------------------------
 * 60 Hz frames. Cycle: three play frames, then ONE frame that is not play.
 * Real play per cycle = the two intervals between the three consecutive play
 * frames (2/60 s); the cycle lasts 4/60 s. So 180 s of play need 360 s of
 * wall time; a clock that charges the short gaps runs out near 180 s. */
enum { SUSPEND_NOT_DRAWN, SUSPEND_PAUSE, SUSPEND_DEATH, SUSPEND_RESPAWN,
	SUSPEND_CARD, SUSPEND_KINDS };
static void suspend_set(unsigned player, int kind, bool on) {
	struct client_session* o = &gstate.players[player];
	if(kind == SUSPEND_PAUSE) o->pause.open = on;
	if(kind == SUSPEND_DEATH) o->death.active = on;
	if(kind == SUSPEND_RESPAWN) o->local_respawn_loading = on;
	if(kind == SUSPEND_CARD)
		o->menu_host.recovery.phase = on ? CONTROLLER_RECOVERY_LOST
										 : CONTROLLER_RECOVERY_NONE;
}
static void check_short_suspensions(void) {
	static const char* const kind_name[SUSPEND_KINDS + 1] = {"HUD not drawn "
		"(menu / split pause / loading pane)", "Pause over the HUD", "death",
		"respawn load", "controller card", "all five in turn"};
	for(int kind = 0; kind <= SUSPEND_KINDS; kind++) {
		new_session(0);
		set_mode(0, INPUT_HINTS_FIRST_MINUTES);
		uint64_t k = 0, played_us = 0, last_us = 0;
		bool last_play = false, shown = true;
		uint64_t gone_at_us = 0, wall_at_gone = 0;
		while(shown && k < 40000) {
			uint64_t t = k * 1000000 / 60;
			frame_at_us(t);
			bool play_frame = k % 4 != 3;
			int this_kind = kind < SUSPEND_KINDS ? kind : (int)(k / 4) % SUSPEND_KINDS;
			if(play_frame) {
				if(last_play) played_us += t - last_us;
				struct frame_stats s = frame(0, 480);
				shown = s.quads[Q_HINT] > 0;
				if(!shown) { gone_at_us = played_us; wall_at_gone = t; }
				last_us = t;
			} else if(this_kind != SUSPEND_NOT_DRAWN) {
				suspend_set(0, this_kind, true);
				struct frame_stats s = frame(0, 480);
				(void)s;
				suspend_set(0, this_kind, false);
			}
			last_play = play_frame;
			k++;
		}
		sub_us_fold();
		if(shown || gone_at_us < 180000000
		   || gone_at_us > 180000000 + 16667) {
			printf("  FAIL K %s: hints gone at %.6f s of play, %.3f s wall "
				   "(want 180 s of play +0/+1 frame)\n", kind_name[kind],
				   gone_at_us / 1e6, wall_at_gone / 1e6);
			assert(false && "play time charged != real play");
		}
		printf("  K %-52s gone at %.6f s of play, %.3f s wall\n",
			   kind_name[kind], gone_at_us / 1e6, wall_at_gone / 1e6);
	}
	/* Split: only the suspended owner stops. Player 2's pane is skipped
	 * every other frame (their own menu); player 1 plays every frame. */
	set_mode(1, INPUT_HINTS_FIRST_MINUTES);
	new_session(0);
	new_session(1);
	struct frame_stats p1 = {0}, p2 = {0};
	uint64_t k = 0;
	for(; k <= 10801; k++) {
		frame_at_us(k * 1000000 / 60);
		p1 = frame(0, 240);
		if(k % 2 == 0) p2 = frame(1, 240);
	}
	assert(p1.quads[Q_HINT] == 0 && "player 1 was slowed by player 2's menu");
	assert(p2.quads[Q_HINT] > 0);
	/* Player 2 never had two play frames in a row: nothing was charged, so
	 * a full 180 s of unbroken play still lies ahead of them. */
	uint64_t base = k;
	assert(base == 10802);
	for(; k < base + 10800; k++) {
		frame_at_us(k * 1000000 / 60);
		p2 = frame(1, 240);
	}
	assert(p2.quads[Q_HINT] > 0 && "a skipped frame was charged to player 2");
	frame_at_us(k * 1000000 / 60);
	p2 = frame(1, 240);
	assert(p2.quads[Q_HINT] == 0);
	sub_us_fold();
	set_mode(0, INPUT_HINTS_ALWAYS);
	set_mode(1, INPUT_HINTS_ALWAYS);
	puts("PASS K short suspensions: one skipped / paused / dead / loading / "
		 "card frame in every four, 60 Hz: hints end at 180 s of real play "
		 "(360 s of wall time), never earlier; a split owner's own skipped "
		 "frames stop only that owner");
}

/* ---- L. P2-3: no rounding loss at real frame rates ------------------------ */
static void check_cadence(void) {
	static const struct { const char* name; uint64_t num, den; } rate[] = {
		{"60 Hz (16.667 ms)", 1000000, 60},
		{"59.94 Hz (16.683 ms, NTSC Wii)", 1001000, 60},
		{"50 Hz (20 ms, PAL)", 1000000, 50},
		{"30 fps (33.333 ms)", 1000000, 30}};
	set_mode(0, INPUT_HINTS_FIRST_MINUTES);
	for(size_t r = 0; r < sizeof rate / sizeof rate[0]; r++) {
		new_session(0);
		/* The first frame at or after 180 s: ceil(180e6 * den / num). */
		uint64_t want = (180000000 * rate[r].den + rate[r].num - 1) / rate[r].num;
		uint64_t gone = 0;
		for(uint64_t k = 0; k <= want + 600 && !gone; k++) {
			frame_at_us(k * rate[r].num / rate[r].den);
			struct frame_stats s = frame(0, 480);
			if(s.quads[Q_HINT] == 0) gone = k;
		}
		sub_us_fold();
		if(gone < want || gone > want + 1) {
			printf("  FAIL L %s: hints gone at frame %llu = %.3f s (want "
				   "frame %llu = 180 s, at most one frame later)\n",
				   rate[r].name, (unsigned long long)gone,
				   gone ? gone * (double)rate[r].num / rate[r].den / 1e6 : -1.0,
				   (unsigned long long)want);
			assert(false && "180 s of play did not end at 180 s");
		}
		printf("  L %-32s gone at frame %llu (%.4f s)\n", rate[r].name,
			   (unsigned long long)gone,
			   gone * (double)rate[r].num / rate[r].den / 1e6);
	}
	set_mode(0, INPUT_HINTS_ALWAYS);
	puts("PASS L cadence: 60 Hz, 59.94 Hz, 50 Hz and 30 fps all end at 180 s "
		 "of play, +0 / +1 frame (time kept in microseconds)");
}

/* ---- M. P2-4: Chat takes a place only when its socket is drawn ------------ */
extern int screen_ingame_chat_socket_layout(
	const struct input_player_frame*, int, int, int, bool,
	struct gutil_button_bounds*, struct gutil_button_bounds*,
	struct gutil_button_bounds*, struct gutil_button_bounds*,
	struct gutil_button_bounds*, int[2], const char**);
static void check_chat_slot(void) {
	static const struct screen_ingame_hint_ctx five = {
		.target = SCREEN_INGAME_HINT_ENTITY, .entity_left = "Attack",
		.entity_right = "Ride"};
	struct screen_ingame_hint h[SCREEN_INGAME_HINT_MAX];
	int n = screen_ingame_hint_row(&five, h);
	assert(n == 5);
	for(int f = 0; f < 3; f++) {
		struct input_player_frame unbound = pad[f];
		unbound.glyphs[IB_CHAT] = -1; /* this pad binds no chat button */
		struct gutil_button_bounds socket;
		(void)screen_ingame_chat_socket_layout(&unbound, 640, 480, 0, true,
			NULL, &socket, NULL, NULL, NULL, NULL, NULL);
		assert(socket.width == 0 && "an unbound chat glyph has no socket");
		struct gutil_hint_row off, on, bound;
		assert(screen_ingame_gameplay_hint_layout(&unbound, 640, 480, false,
			h, n, &off));
		assert(screen_ingame_gameplay_hint_layout(&unbound, 640, 480, true,
			h, n, &on));
		if(on.count != off.count || off.count != 5) {
			printf("  FAIL M %s: online with NO chat socket shows %d cells, "
				   "offline %d (want 5 and 5)\n", pad_name[f], on.count,
				   off.count);
			assert(false && "an undrawn Chat socket took a hint's place");
		}
		assert(on.strip.x == off.strip.x && on.strip.width == off.strip.width
			   && on.strip.y == off.strip.y);
		for(int k = 0; k < on.count; k++)
			assert(!strcmp(on.cells[k].label, off.cells[k].label));
		/* Split pane, unbound: 4 (the pane cap), Chat takes none. */
		assert(screen_ingame_gameplay_hint_layout(&unbound, 640, 240, true,
			h, n, &on) && on.count == 4);
		/* Bound: the socket is drawn and is one of the five / four. */
		assert(pad[f].glyphs[IB_CHAT] >= 0);
		assert(screen_ingame_gameplay_hint_layout(&pad[f], 640, 480, true,
			h, n, &bound) && bound.count == 4 && row_has(&bound, "Pause")
			&& !row_has(&bound, "Jump"));
		assert(screen_ingame_gameplay_hint_layout(&pad[f], 640, 240, true,
			h, n, &bound) && bound.count == 3 && row_has(&bound, "Pause"));
	}
	/* Through the production frame. Online + bound: socket drawn. Online + unbound, online under Pause (socket hidden by
	 * the modal) and online on a join prompt: no socket, and the play row is
	 * the offline row, quad for quad. */
	set_mode(0, INPUT_HINTS_ALWAYS);
	hold_item(0, ITEM_BREAD);
	struct input_player_frame keep = pad[0];
	advance(16);
	struct frame_stats offline = frame(0, 480);
	gstate.remote_session = true;
	advance(16);
	struct frame_stats bound = frame(0, 480);
	assert(bound.sockets == 1);
	pad[0].glyphs[IB_CHAT] = -1;
	advance(16);
	chat_column = false;
	struct frame_stats unbound = frame(0, 480);
	assert(unbound.sockets == 0);
	if(unbound.quads[Q_HINT] != offline.quads[Q_HINT]
	   || unbound.digest[Q_HINT] != offline.digest[Q_HINT]) {
		printf("  FAIL M frame: online without a socket draws %u hint quads, "
			   "offline %u\n", unbound.quads[Q_HINT], offline.quads[Q_HINT]);
		assert(false && "an undrawn Chat socket changed the play row");
	}
	pad[0] = keep;
	gstate.players[0].pause.open = true; /* the modal hides the socket */
	advance(16);
	struct frame_stats modal = frame(0, 480);
	chat_column = true;
	gstate.players[0].pause.open = false;
	gstate.remote_session = false;
	gstate.players[0].pause.open = true;
	advance(16);
	struct frame_stats modal_offline = frame(0, 480);
	gstate.players[0].pause.open = false;
	assert(modal.sockets == 0);
	assert(modal.quads[Q_HINT] == modal_offline.quads[Q_HINT]
		   && modal.digest[Q_HINT] == modal_offline.digest[Q_HINT]
		   && "a socket hidden by Pause still took a hint's place");
	hold_item(0, 0);
	puts("PASS M chat slot: online with no chat socket drawn (unbound glyph, "
		 "or hidden by Pause) the play row is the offline row (5 full / 4 "
		 "split); with the socket drawn it is 4 + Chat full, 3 + Chat split");
}

/* ======================= SPLITMENU-HUD (maintainer 2026-11-20 late) ========
 * "in split they should only hide in menus": a split MENU hides that pane's
 * hearts and hotbar; full screen keeps them at the gameplay places. Real Wii
 * 15210d3 (split_recovery_6m, robot-rec-savequit-p2) drew P1's hearts and a
 * scale-2 hotbar under "Save and quit? Player 2 leaves the game too.". */

/* ---- N. Split menus: no hearts, no hotbar; full screen unchanged --------- */
static struct frame_stats menu_frame(int height, void (*draw)(int height)) {
	memset(&F, 0, sizeof F);
	for(int k = 0; k < Q_CLASSES; k++) F.digest[k] = 1469598103934665603ull;
	view_h = height;
	gfx_blending(MODE_BLEND);
	gfx_texture(true);
	draw(height);
	return F;
}
static struct local_pause n_pause;
static void draw_pause(int height) {
	local_pause_render(&n_pause, 0, &pad[0], 0, 0, 640, height);
}
static void draw_stats(int height) {
	screen_stats_save_render(0, &pad[0], 640, height);
}
static uint64_t n_digest(const struct frame_stats* s) {
	uint64_t h = 1469598103934665603ull;
	fnv(&h, s, sizeof *s);
	return h;
}
static void draw_windowed_bar(int height) {
	/* a container's live hotbar row: bar->window set (the selectable row) */
	hud_menu_draw_hotbar(&gstate.players[0], 640, height, &(struct hud_menu_hotbar) {
		.x = 0, .y = 0, .window = &inventory[0],
		.hotbar_base = INVENTORY_SLOT_HOTBAR, .focus = -1, .hide_item = -1});
}
static int n_failed;
static void n_expect_hidden(const char* what, int height, void (*draw)(int)) {
	struct frame_stats st = menu_frame(height, draw);
	printf("  %s h%d: %u hotbar bodies, %u icons.png quads, %u items\n", what,
		   height, st.hotbar_bodies, st.icon_quads, st.items);
	if(st.hotbar_bodies || st.icon_quads || st.items) {
		printf("  FAIL %s h%d drew the pane's hearts / hotbar\n", what, height);
		n_failed++;
	}
}
static void n_expect_kept(const char* what, void (*draw)(int), uint64_t pin) {
	struct frame_stats st = menu_frame(480, draw);
	uint64_t d = n_digest(&st);
	printf("  %s full: %u hotbar bodies, %u icons.png quads, %u items, digest %016llx\n",
		   what, st.hotbar_bodies, st.icon_quads, st.items, (unsigned long long)d);
	assert(st.hotbar_bodies == 1 && st.icon_quads > 0
		   && "full screen must keep the hearts and the live hotbar");
	/* r2 (c): empty hand -> the pinned whole frame, equal on 15210d361 (RED
	 * log) and after the fix: full screen byte-identical. */
	if(pin) assert(d == pin && "full-screen menu frame changed");
	else assert(st.items == 1 && "the held item is drawn full screen");
}
static void check_split_menus(void) {
	assert(gstate.players[1].local_player && "two local players: the split line");
	n_failed = 0;
	hold_item(0, 0);
	local_pause_reset(&n_pause);
	assert(local_pause_open(&n_pause, true));
	screen_stats_save_error(0, 3u, NULL, NULL);
	assert(screen_stats_save_active(0));
	advance(16);
	/* N1-N3 with an empty hand: split hidden, full screen pinned. PARITY-TEXT:
	 * the frames measure and draw labels with spaces ("Save and quit?",
	 * "Game menu", ...), so all three digests moved with the Beta space
	 * advance 4 (FontRenderer.java:55-59, was 5). */
	n_pause.page = LOCAL_PAUSE_HOST_CONFIRM;
	n_expect_hidden("N1 Save and quit?", 240, draw_pause);
	/* wave 2 (lane 3): the full-screen confirm card is 484 wide (it was 480;
	 * menu_confirm_layout, AUDIT-A "box 470 vs 484"), so this frame's box is 4
	 * px wider: 0x9795e833ac905bcf -> 0x120b2f08a7c4a454. Hearts and hotbar as
	 * before (the counts above). */
	/* SPLITINV-MATCH (2026-11-23): the confirm card is Beta's container frame
	 * (gutil_light_card: notched outline, 2-unit light and shadow bands), re-pinned
	 * BY DESIGN: 0x120b2f08a7c4a454 -> 0xeda191ed37eefa75. Hearts and hotbar as
	 * before (the counts above).
	 * PARITY-TEXT (INTEG-1122 batch 3, combined with the frame change): Beta
	 * space advance 4 moves the card's words: 0xeda191ed37eefa75 ->
	 * 0x017a78f78d49ed52 (PARITY-TEXT alone re-pinned the pre-SPLITINV value
	 * 0x120b2f08a7c4a454 -> 0x07aad202abefb0aa). */
	n_expect_kept("N1 Save and quit?", draw_pause, 0x017a78f78d49ed52ull);
	n_pause.page = LOCAL_PAUSE_MENU;
	n_expect_hidden("N2 Game menu", 240, draw_pause);
	/* DESIGN-BUILD 11-22 kit digest update (lane 3, plan R2.2): the Game
	 * menu frame carries a hint row, now painted in style B; hearts and
	 * hotbar (counted above) unchanged. 0x9de6c1c2d1c8a5bb ->
	 * 0x56cb091025ffa2a7 as printed on 24d5447ca. */
	/* SPLITINV-MATCH (2026-11-23): the frame change above, the Game menu's
	 * light cards: 0x56cb091025ffa2a7 -> 0x452d7c19234ccf72. */
	/* DESIGN-GAPS-2 re-pin 0x452d7c19234ccf72 -> 0xdbc7edb8c7036074. Reason:
	 * the solo Pause badge is the picture's box (r10-pause-wii-hb.png: 64 x 40
	 * at 542,25; it was 62 x 38 at 546,26) -- its card quads moved. Hearts,
	 * hotbar, rows and hints are the same quads (the counts printed above are
	 * unchanged: 1 hotbar body, 20 icons.png quads, 0 items).
	 * PARITY-TEXT (INTEG-1122 batch 3, combined with both changes above): Beta
	 * space advance 4 moves the menu's words: 0xdbc7edb8c7036074 ->
	 * 0x569f3fc3f713dcb9 (PARITY-TEXT alone: 0x56cb091025ffa2a7 ->
	 * 0x2698681b7b146509). */
		/* STATS-SCREEN (maintainer 2026-11-28, option B), re-pinned BY DESIGN:
	 * the Game menu has Beta's Statistics button right of Achievements (a
	 * fifth button; the rows are 308 px wide, were 292): 0x569f3fc3f713dcb9
	 * -> 0x9476153904cc75fb as printed after the change. Hearts and hotbar
	 * as before (the counts above). */
	n_expect_kept("N2 Game menu", draw_pause, 0x9476153904cc75fbull);
	n_expect_hidden("N3 achievements save card", 240, draw_stats);
	/* DESIGN-BUILD 11-22 lane 2 (HANDOFF 3, wave 2 "Save failed words",
	 * bC-astra-save-failed.png): the card's words and its Move / Select /
	 * Back row changed BY DESIGN; the hearts and the hotbar it keeps are
	 * counted above. Old 0x684445c858aaee81. */
	/* SPLITINV-MATCH (2026-11-23): the frame change above, the save card:
	 * 0x85ce36e30646c610 -> 0x6921d7ba63ae7755.
	 * PARITY-TEXT (INTEG-1122 batch 3, combined): Beta space advance 4 moves
	 * the card's words: 0x6921d7ba63ae7755 -> 0x145efb3d69c044fb (PARITY-TEXT
	 * alone: 0x85ce36e30646c610 -> 0x199b76499ae96cec). */
	n_expect_kept("N3 achievements save card", draw_stats, 0x145efb3d69c044fbull);
	/* r2 (d): an item in the hotbar, so the items count can fail */
	hold_item(0, ITEM_BREAD);
	n_pause.page = LOCAL_PAUSE_HOST_CONFIRM;
	n_expect_hidden("N4 Save and quit?, bread held", 240, draw_pause);
	n_expect_kept("N4 Save and quit?, bread held", draw_pause, 0);
	n_expect_hidden("N4 achievements save card, bread held", 240, draw_stats);
	/* r2 (b): the height < gfx_height() leg (a pane mid-slide, 241..479) */
	n_expect_hidden("N5 Save and quit? mid-slide", 300, draw_pause);
	n_expect_hidden("N5 achievements save card mid-slide", 300, draw_stats);
	/* r2 (a): a container's windowed row is its selectable hotbar: kept in
	 * a split pane (dropping `!bar->window` from the gate fails here). */
	struct frame_stats row = menu_frame(240, draw_windowed_bar);
	printf("  N6 split windowed bar (container row) h240: %u hotbar bodies, %u items\n",
		   row.hotbar_bodies, row.items);
	if(row.hotbar_bodies != 1 || row.items != 1) {
		puts("  FAIL N6 a split container's selectable hotbar row was hidden");
		n_failed++;
	}
	hold_item(0, 0);
	local_pause_reset(&n_pause);
	/* The stats dialog stays open: N runs last (no other section draws it). */
	assert(!n_failed && "split menu HUD rule broken");
	puts("PASS N split menus (Save and quit?, Game menu, achievements save "
		 "card; 240 and mid-slide 300): no hearts, no hotbar, no items in "
		 "the pane; a split container row (windowed bar) is kept; full "
		 "screen keeps one hotbar and the hearts, frames pinned");
}

/* ======================= SPLITMENU-HUD-2 (Fable red team B1 / NB2) =========
 * O1 a split container (the windowed hotbar row) draws NO hearts; the row
 *    itself is kept; full screen unchanged.
 * O2 the controller-lost card over an OPEN split container: no hearts and
 *    no hotbar show through the card in that pane.
 * O3 a collapsed split (the other pane gone, this pane 480 of 480): Pause is
 *    the full-screen Pause (hearts + hotbar under it), drawn and hit at the
 *    pane's own height; a real half pane keeps the 240 strip, HUD hidden. */
static char* o_read(const char* path) {
	FILE* f = fopen(path, "rb");
	if(!f) return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* b = __real_malloc((size_t)n + 1);
	size_t got = fread(b, 1, (size_t)n, f);
	fclose(f);
	b[got] = 0;
	return b;
}
static struct container_glyphs o_glyphs;
static void draw_guest_host(int height) {
	(void)height;
	local_menu_host_render(&gstate.players[1], &o_glyphs);
}
static void draw_guest_host_and_card(int height) {
	local_menu_host_render(&gstate.players[1], &o_glyphs);
	local_menu_host_recovery_render(&gstate.players[1], &pad[0], 640, height);
}
static void draw_windowed_full(int height) {
	hud_menu_draw_hotbar(&gstate.players[0], 640, height, &(struct hud_menu_hotbar) {
		.window = &inventory[0], .hotbar_base = INVENTORY_SLOT_HOTBAR,
		.focus = 3, .hide_item = -1});
}
static struct local_pause o_pause;
static void draw_guest_pause(int height) {
	local_pause_render(&o_pause, 1, &pad[0], 0, 0, 640, height);
}
static void check_split_containers(void) {
	int failed = 0;
	struct client_session* guest = &gstate.players[1];
	hold_item(1, ITEM_BREAD);
	container_compact_player_glyphs(&o_glyphs, &pad[0]);
	/* O1: a chest (27 + 36 slots) open in the guest's 240 pane; its hotbar
	 * row is the guest's live HUD hotbar (bar->window = the chest) */
	static struct window_container chest;
	assert(windowc_create(&chest, WINDOW_TYPE_CHEST, 63));
	/* DESIGN-BUILD 11-22 (lane 1 handoff; r20 / r21 split containers, lower pane b = 12): the split chest
	 * draws its hotbar as its OWN row inside the Inventory box
	 * (r20-fable-chest-split); the HUD hotbar is not drawn. The chest stays
	 * empty here: this rig doubles gutil_draw_item only, and the box draws a
	 * 30 px cell's item with gutil_draw_item_sized. */
	guest->windows[WINDOWC_CHEST] = &chest;
	assert(local_menu_host_open(guest, 1, WINDOWC_CHEST, 640, 240));
	advance(16);
	struct frame_stats st = menu_frame(240, draw_guest_host);
	printf("  O1 split chest open: %u hotbar bodies, %u icons.png quads, %u items\n",
		   st.hotbar_bodies, st.icon_quads, st.items);
	if(st.hotbar_bodies != 0 || st.icon_quads != 0) {
		puts("  FAIL O1 a split container draws no HUD hotbar (its row is in the box) and no hearts");
		failed++;
	}
	st = menu_frame(480, draw_windowed_full);
	uint64_t d = n_digest(&st);
	printf("  O1 full windowed bar: %u hotbar bodies, %u icons.png quads, digest %016llx\n",
		   st.hotbar_bodies, st.icon_quads, (unsigned long long)d);
	assert(st.hotbar_bodies == 1 && st.icon_quads > 0
		   && "a full-screen container keeps the hearts and the hotbar");
	/* full screen byte-identical: the 06ffa36b9 value (RED log) */
	assert(d == 0x48fc7c6a13fdfd09ull && "full-screen container hotbar frame changed");
	/* O2: the same container open, the guest's controller drops */
	guest->menu_host.recovery.phase = CONTROLLER_RECOVERY_LOST;
	guest->menu_host.recovery.reason = CONTROLLER_EVENT_DISCONNECTED;
	advance(16);
	st = menu_frame(240, draw_guest_host_and_card);
	printf("  O2 lost card over the open container: %u hotbar bodies, %u icons.png quads, %u items\n",
		   st.hotbar_bodies, st.icon_quads, st.items);
	if(st.hotbar_bodies || st.icon_quads || st.items) {
		puts("  FAIL O2 hearts / hotbar show through the split controller-lost card");
		failed++;
	}
	guest->menu_host.recovery.phase = CONTROLLER_RECOVERY_NONE;
	local_menu_host_reset(guest);
	guest->windows[WINDOWC_CHEST] = NULL;
	windowc_destroy(&chest);
	hold_item(1, 0);
	/* O3: main.c draws and hits Pause at the same pane height */
	char* main_src = o_read("source/main.c");
	assert(main_src);
	bool draw_pin = strstr(main_src, "split_layout_pause_strip(view_height, gfx_height())") != NULL;
	bool hit_pin = strstr(main_src, "split_layout_pause_strip(view_rect[p].height, gfx_height())") != NULL;
	free(main_src);
	printf("  O3 main.c Pause strip test shared by draw (%d) and input (%d)\n", draw_pin, hit_pin);
	if(!draw_pin || !hit_pin) {
		puts("  FAIL O3 main.c still forces a full-height split pane's Pause into the 240 strip");
		failed++;
	}
	/* the shared strip test: only a pane shorter than the screen is a strip */
	assert(!split_layout_pause_strip(480, 480) && "collapsed survivor: full-screen Pause");
	assert(split_layout_pause_strip(240, 480) && "split half: the 240 strip");
	assert(split_layout_pause_strip(300, 480) && "mid-slide: the 240 strip");
	/* both cases, drawn the way main.c now sizes them: the survivor's
	 * full-height pane (480) is the full-screen Pause with its HUD; a real
	 * split half (240) is the strip with no HUD */
	local_pause_reset(&o_pause);
	assert(local_pause_open(&o_pause, false));
	advance(16);
	struct frame_stats survivor = menu_frame(480, draw_guest_pause);
	struct frame_stats half = menu_frame(240, draw_guest_pause);
	printf("  O3 guest Pause, survivor pane 480: %u hotbar bodies, %u icons.png quads; "
		   "half pane 240: %u / %u\n", survivor.hotbar_bodies, survivor.icon_quads,
		   half.hotbar_bodies, half.icon_quads);
	assert(survivor.hotbar_bodies == 1 && survivor.icon_quads > 0
		   && half.hotbar_bodies == 0 && half.icon_quads == 0);
	local_pause_reset(&o_pause);
	assert(!failed && "split container / card / collapsed-split HUD rule broken");
	puts("PASS O split containers: no hearts, hotbar row kept; the lost card "
		 "over an open container shows no HUD; a collapsed split's survivor "
		 "gets the full-screen Pause with its HUD, a half pane the strip");
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	rig_init();
	/* `test_ui_lock_hud_hints J` runs one section alone (RED logs). */
	if(argc > 1) {
		for(const char* c = argv[1]; *c; c++) {
			if(*c == 'J') check_session_edge();
			else if(*c == 'K') check_short_suspensions();
			else if(*c == 'L') check_cadence();
			else if(*c == 'M') check_chat_slot();
			else if(*c == 'N') check_split_menus();
			else if(*c == 'O') check_split_containers();
			else return 2;
		}
		return 0;
	}
	check_always_identity();
	check_off();
	check_boundary();
	check_suspension();
	check_late_join();
	check_mode_change();
	check_content();
	check_hot_path();
	check_recovery();
	check_session_edge();
	check_short_suspensions();
	check_cadence();
	check_chat_slot();
	check_split_containers();
	check_split_menus();
	puts("PASS test_ui_lock_hud_hints");
	return 0;
}
