/* UI card 06: Options and Controls for each player. GPL-3.0-or-later.
 *
 * Drives the production code (input.c's owner preferences, the pane options
 * pages, local_pause's routing, the shared-settings gate) through the shared
 * test pools; only config_save (counted, can be made to fail) and the menu
 * sound are doubled.
 *
 *  A  an old config file loads with the same effective Player 1 values
 *  A2 the old flat keys are bound to ONE profile on load; nobody borrows
 *     them; a guest follows the host's attack assist until it picks its own
 *  B  two different owners' settings save and reload, each under its own keys
 *     (profile "player1" = the flat controls.* keys every release used)
 *  C  a returning guest gets their values back BY SAVED PROFILE, not by seat
 *  D  each pad's look uses its own values
 *  E  both players edit at the same time; a switch is saved when it changes
 *     (Beta), nothing is left for the world's teardown
 *  W  a failed write changes nothing: live == file, no partial config
 *  S  the volume in a pane: 5% steps, clamped, no wrap, saved on leaving
 *  P  the pointer rule: A changes only the cell the pointer has rested on
 *  F  Player 2 is refused every shared write (API and UI)
 *  G  the pick call gets the pane owner's assist level; the online gate holds
 *  H  the split Game menu opens each player's own options; Split-screen row
 *     and the Texture packs row (shown, disabled)
 *  H2 back from Options with the pointer lowered: no stale cursor, no
 *     phantom pointer loss on the first D-pad / Select frame
 *  H3 the same for the return from Achievements
 *  L  the pane pages keep inside the pane's safe rows, cells never overlap */
#include <assert.h>
#include "support/test_source_path.h" /* CCACHE-FILEPATH: fixtures via CW_SOURCE_DIR */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks.h"
#include "config.h"
#include "game/attack_assist.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/local_pause.h"
#include "game/gui/menu_header.h"
#include "game/gui/screen.h"
#include "item/items.h"
#include "network/client_interface.h"
#include "network/server_interface.h"
#include "particle.h"
#include "platform/input.h"
#include "platform/input_owner.h"
#include "platform/menu_sound.h"
#include "world.h"

void __wrap_audio_menu_event(enum menu_sound_event event, ptime_t now) {
	(void)event;
	(void)now;
}
static unsigned saves;
static bool save_ok = true;
bool __wrap_config_save(struct config* c, const char* filename) {
	(void)c;
	(void)filename;
	saves++;
	return save_ok;
}

extern struct input_owner_prefs screen_owner_options_test_draft(unsigned owner);
extern bool screen_owner_options_test_save_failed(unsigned owner);

static void config_from(const char* json) {
	if(gstate.config_user.root)
		json_value_free(gstate.config_user.root);
	gstate.config_user.root = json_parse_string(json);
	assert(gstate.config_user.root);
	input_owner_prefs_reload();
}

static bool prefs_eq(struct input_owner_prefs a, int speed, bool invert,
					 int assist, int hints) {
	return a.look_sensitivity == speed && a.invert_look == invert
		&& a.attack_assist == assist && a.button_hints == hints;
}

static double num(const char* key) {
	JSON_Object* o = json_object(gstate.config_user.root);
	assert(json_object_dothas_value_of_type(o, key, JSONNumber));
	return json_object_dotget_number(o, key);
}

static bool has(const char* key) {
	return json_object_dothas_value(json_object(gstate.config_user.root), key);
}

/* ---- A ------------------------------------------------------------------ */
static char* tree_text(void) {
	char* text = json_serialize_to_string(gstate.config_user.root);
	assert(text);
	return text;
}

static void test_old_config(void) {
	/* A 0.1.1 file: only the three Player 1 keys exist. */
	config_from("{\"controls\":{\"look_sensitivity\":5,\"invert_look\":1,"
				"\"attack_assist\":2}}");
	assert(prefs_eq(input_owner_prefs(0), 5, true, 2, INPUT_HINTS_ALWAYS));
	assert(input_primary_look_sensitivity() == 5
		   && input_primary_look_inverted()
		   && input_attack_assist_level() == 2);
	/* Round 2, P1-2 + P2-6: Player 2 never inherits the look of Player 1.
	 * The attack assist is the one value a new guest follows, as in every
	 * earlier release (both panes used the switch of Player 1). */
	assert(prefs_eq(input_owner_prefs(1), 3, false, 2, INPUT_HINTS_ALWAYS));
	/* The load bound the old keys to the first player of that moment, once,
	 * and changed nothing else in the tree. */
	assert(!strcmp(json_object_dotget_string(
		json_object(gstate.config_user.root), "controls.profile"), "player1"));
	assert(json_object_dotremove(json_object(gstate.config_user.root),
								 "controls.profile") == JSONSuccess);
	char* loaded = tree_text();
	assert(!strcmp(loaded, "{\"controls\":{\"look_sensitivity\":5,"
						   "\"invert_look\":1,\"attack_assist\":2}}"));
	json_free_serialized_string(loaded);
	/* An empty file: the native defaults, Button hints Always. */
	config_from("{}");
	assert(prefs_eq(input_owner_prefs(0), 3, false, 0, INPUT_HINTS_ALWAYS));
	assert(prefs_eq(input_owner_prefs(1), 3, false, 0, INPUT_HINTS_ALWAYS));
	/* Out-of-range, fractional and non-numeric values keep the defaults. */
	config_from("{\"controls\":{\"look_sensitivity\":9,\"invert_look\":\"x\","
				"\"attack_assist\":1.5,\"players\":{\"player2\":{"
				"\"look_sensitivity\":0,\"button_hints\":3,"
				"\"attack_assist\":-1}}}}");
	assert(prefs_eq(input_owner_prefs(0), 3, false, 0, INPUT_HINTS_ALWAYS));
	assert(prefs_eq(input_owner_prefs(1), 3, false, 0, INPUT_HINTS_ALWAYS));
	puts("PASS A old config: the pre-0.1.2 keys give Player 1 the same values and are bound to that profile on load; Player 2 gets the default look and follows the first player's attack assist; bad values fall back");
}

/* ---- A2: round 2, P1-2 - nobody borrows the old flat keys ---------------- */
static void test_legacy_binding(void) {
	/* A 0.1.1-style file whose first player was already renamed. The old
	 * keys are HER values: same effective Player 1 values as before. */
	config_from("{\"profile\":{\"player1\":\"anna\"},\"controls\":{"
				"\"look_sensitivity\":4,\"invert_look\":1,"
				"\"attack_assist\":1}}");
	assert(!strcmp(input_owner_profile(0), "anna"));
	assert(prefs_eq(input_owner_prefs(0), 4, true, 1, INPUT_HINTS_ALWAYS));
	assert(!strcmp(json_object_dotget_string(
		json_object(gstate.config_user.root), "controls.profile"), "anna"));
	/* Another profile takes the first seat. It has no values of its own:
	 * the defaults, NOT the old keys (the leak of round 1). */
	assert(config_set_string(&gstate.config_user, "profile.player1", "zoe"));
	input_owner_prefs_reload();
	assert(!strcmp(input_owner_profile(0), "zoe"));
	assert(prefs_eq(input_owner_prefs(0), 3, false, 0, INPUT_HINTS_ALWAYS)
		   && "an unconfigured profile borrowed the old Player 1 keys");
	/* The binding is made once: it still names anna. */
	assert(!strcmp(json_object_dotget_string(
		json_object(gstate.config_user.root), "controls.profile"), "anna"));
	/* Her first edit saves only her own values; the old keys are untouched
	 * and still readable by an older build. */
	char* before = tree_text();
	struct input_owner_prefs zoe = {2, false, 0, INPUT_HINTS_OFF};
	assert(input_owner_prefs_set(0, &zoe) && input_owner_prefs_store(0, &zoe));
	assert(num("controls.players.zoe.look_sensitivity") == 2
		   && num("controls.players.zoe.button_hints") == INPUT_HINTS_OFF);
	assert(num("controls.look_sensitivity") == 4
		   && num("controls.invert_look") == 1
		   && num("controls.attack_assist") == 1);
	assert(json_object_dotremove(json_object(gstate.config_user.root),
								 "controls.players") == JSONSuccess);
	char* without = tree_text();
	assert(!strcmp(before, without));
	json_free_serialized_string(before);
	json_free_serialized_string(without);
	assert(input_owner_prefs_store(0, &zoe));
	/* Anna comes back as the GUEST: her saved values, in the second seat. */
	assert(config_set_string(&gstate.config_user, "profile.player2", "anna"));
	input_owner_prefs_reload();
	assert(prefs_eq(input_owner_prefs(0), 2, false, 0, INPUT_HINTS_OFF));
	assert(prefs_eq(input_owner_prefs(1), 4, true, 1, INPUT_HINTS_ALWAYS));

	/* The default ids, a 0.1.1 file: the guest "player2" has no entry. */
	config_from("{\"controls\":{\"look_sensitivity\":5,\"invert_look\":1,"
				"\"attack_assist\":2}}");
	assert(prefs_eq(input_owner_prefs(1), 3, false, 2, INPUT_HINTS_ALWAYS));
	/* Round 2, P2-6: the guest follows the host's switch live ... */
	assert(input_owner_attack_assist(1) == 2);
	assert(input_attack_assist_set(1) && input_owner_attack_assist(1) == 1);
	assert(input_attack_assist_set(2));
	/* ... and the guest's first edit (look speed) saves only the guest's own
	 * values: no assist key is written, the old keys do not move. */
	struct input_owner_prefs guest = input_owner_prefs(1);
	guest.look_sensitivity = 1;
	assert(input_owner_prefs_set(1, &guest) && input_owner_prefs_store(1, &guest));
	assert(num("controls.players.player2.look_sensitivity") == 1
		   && num("controls.players.player2.invert_look") == 0
		   && num("controls.players.player2.button_hints") == 0);
	assert(!has("controls.players.player2.attack_assist")
		   && "a guest's look edit pinned the attack assist it only follows");
	assert(num("controls.look_sensitivity") == 5
		   && num("controls.invert_look") == 1
		   && num("controls.attack_assist") == 2);
	assert(input_attack_assist_set(0) && input_owner_attack_assist(1) == 0);
	assert(input_attack_assist_set(2) && input_owner_attack_assist(1) == 2);
	/* Once the guest chooses a level it is the guest's own, saved under the
	 * guest's key, and no longer follows. */
	guest.attack_assist = 1;
	assert(input_owner_prefs_set(1, &guest) && input_owner_prefs_store(1, &guest));
	assert(num("controls.players.player2.attack_assist") == 1);
	assert(input_attack_assist_set(0) && input_owner_attack_assist(1) == 1);
	input_owner_prefs_reload();
	assert(prefs_eq(input_owner_prefs(1), 1, false, 1, INPUT_HINTS_ALWAYS));
	assert(prefs_eq(input_owner_prefs(0), 5, true, 2, INPUT_HINTS_ALWAYS));
	/* A host whose switch is Off: a new guest starts Off. */
	config_from("{\"controls\":{\"look_sensitivity\":2}}");
	assert(prefs_eq(input_owner_prefs(1), 3, false, 0, INPUT_HINTS_ALWAYS));
	puts("PASS A2 legacy keys: bound once to the first player's profile of the load (0.1.1 file, renamed or not); another profile in that seat gets the defaults and its first edit writes only its own keys; a guest follows the host's attack assist until it picks its own");
}

/* ---- B ------------------------------------------------------------------ */
static void test_save_reload(void) {
	config_from("{\"audio\":{\"volume\":80}}");
	struct input_owner_prefs p1 = {2, false, 1, INPUT_HINTS_OFF};
	struct input_owner_prefs p2 = {4, true, 2, INPUT_HINTS_FIRST_MINUTES};
	assert(input_owner_prefs_store(0, &p1));
	char* after_p1 = json_serialize_to_string(gstate.config_user.root);
	/* Profile "player1" lives in the keys every release has used (so an older
	 * build reads the same values back), plus the new hints key. */
	assert(num("controls.look_sensitivity") == 2
		   && num("controls.invert_look") == 0
		   && num("controls.attack_assist") == 1
		   && num("controls.button_hints") == INPUT_HINTS_OFF);
	assert(!has("controls.players"));
	assert(input_owner_prefs_store(1, &p2));
	assert(num("controls.players.player2.look_sensitivity") == 4
		   && num("controls.players.player2.invert_look") == 1
		   && num("controls.players.player2.attack_assist") == 2
		   && num("controls.players.player2.button_hints")
			   == INPUT_HINTS_FIRST_MINUTES);
	assert(num("audio.volume") == 80);
	/* Player 2's store touched only Player 2's keys: without them the file
	 * is byte-identical to the one before. */
	assert(json_object_dotremove(json_object(gstate.config_user.root),
								 "controls.players") == JSONSuccess);
	char* without_p2 = json_serialize_to_string(gstate.config_user.root);
	assert(!strcmp(after_p1, without_p2)
		   && "Player 2's store changed a key that is not Player 2's");
	json_free_serialized_string(after_p1);
	json_free_serialized_string(without_p2);
	assert(input_owner_prefs_store(1, &p2));
	/* ... and Player 1's store leaves Player 2's alone. */
	char* both = json_serialize_to_string(gstate.config_user.root);
	p1.look_sensitivity = 1;
	assert(input_owner_prefs_store(0, &p1));
	assert(num("controls.players.player2.look_sensitivity") == 4);
	p1.look_sensitivity = 2;
	assert(input_owner_prefs_store(0, &p1));
	char* again = json_serialize_to_string(gstate.config_user.root);
	assert(!strcmp(both, again));
	json_free_serialized_string(both);
	json_free_serialized_string(again);
	/* Round trip through the serialized file text. */
	char* text = json_serialize_to_string(gstate.config_user.root);
	config_from("{}");
	assert(prefs_eq(input_owner_prefs(0), 3, false, 0, INPUT_HINTS_ALWAYS));
	config_from(text);
	json_free_serialized_string(text);
	assert(prefs_eq(input_owner_prefs(0), 2, false, 1, INPUT_HINTS_OFF));
	assert(prefs_eq(input_owner_prefs(1), 4, true, 2,
					INPUT_HINTS_FIRST_MINUTES));
	/* Out-of-range values are refused whole: nothing set, nothing stored. */
	struct input_owner_prefs bad = {6, false, 0, 0};
	assert(!input_owner_prefs_set(0, &bad) && !input_owner_prefs_store(0, &bad));
	bad = (struct input_owner_prefs) {3, false, 3, 0};
	assert(!input_owner_prefs_set(1, &bad));
	bad = (struct input_owner_prefs) {3, false, 0, INPUT_HINTS_COUNT};
	assert(!input_owner_prefs_set(1, &bad) && !input_owner_prefs_set(2, &p1));
	assert(prefs_eq(input_owner_prefs(0), 2, false, 1, INPUT_HINTS_OFF));
	puts("PASS B save/reload: two different owners' settings round-trip, each under its own keys (the default first player in the keys every release used); neither store touches the other's; bad values refused");
}

/* ---- C ------------------------------------------------------------------ */
static void test_saved_profile(void) {
	config_from("{\"profile\":{\"player2\":\"anna\"}}");
	assert(!strcmp(input_owner_profile(0), "player1")
		   && !strcmp(input_owner_profile(1), "anna"));
	struct input_owner_prefs anna = {5, true, 1, INPUT_HINTS_OFF};
	assert(input_owner_prefs_set(1, &anna) && input_owner_prefs_store(1, &anna));
	assert(num("controls.players.anna.look_sensitivity") == 5);
	struct input_owner_prefs first = {2, false, 2, INPUT_HINTS_FIRST_MINUTES};
	assert(input_owner_prefs_store(0, &first)); /* profile "player1" */
	/* Somebody else takes the second pad: Anna's values do not follow the
	 * seat. */
	assert(config_set_string(&gstate.config_user, "profile.player2", "ben"));
	input_owner_prefs_reload();
	assert(!strcmp(input_owner_profile(1), "ben"));
	/* The default look; the attack assist follows the first player's (2)
	 * until Ben picks his own (round 2, P2-6). */
	assert(prefs_eq(input_owner_prefs(1), 3, false, 2, INPUT_HINTS_ALWAYS));
	struct input_owner_prefs ben = {1, false, 0, INPUT_HINTS_FIRST_MINUTES};
	assert(input_owner_prefs_store(1, &ben));
	/* Anna comes back: her own values, untouched by Ben's. */
	assert(config_set_string(&gstate.config_user, "profile.player2", "anna"));
	input_owner_prefs_reload();
	assert(prefs_eq(input_owner_prefs(1), 5, true, 1, INPUT_HINTS_OFF));
	/* ... and she can sit in the FIRST seat with them too. */
	assert(config_set_string(&gstate.config_user, "profile.player1", "anna"));
	assert(config_set_string(&gstate.config_user, "profile.player2", "ben"));
	input_owner_prefs_reload();
	assert(prefs_eq(input_owner_prefs(0), 5, true, 1, INPUT_HINTS_OFF));
	assert(prefs_eq(input_owner_prefs(1), 1, false, 0,
					INPUT_HINTS_FIRST_MINUTES));
	/* The default first player moved to the SECOND seat keeps their values
	 * too: the profile, not the seat, owns them. */
	assert(config_set_string(&gstate.config_user, "profile.player2", "player1"));
	input_owner_prefs_reload();
	assert(!strcmp(input_owner_profile(1), "player1"));
	assert(prefs_eq(input_owner_prefs(0), 5, true, 1, INPUT_HINTS_OFF));
	assert(prefs_eq(input_owner_prefs(1), 2, false, 2,
					INPUT_HINTS_FIRST_MINUTES));
	/* A refused profile pair (duplicate, bad characters, too long) falls back
	 * to the default ids instead of losing the preferences. */
	assert(config_set_string(&gstate.config_user, "profile.player2", "anna"));
	input_owner_prefs_reload();
	assert(!strcmp(input_owner_profile(0), "player1")
		   && !strcmp(input_owner_profile(1), "player2"));
	assert(config_set_string(&gstate.config_user, "profile.player2", "Ben!"));
	input_owner_prefs_reload();
	assert(!strcmp(input_owner_profile(1), "player2"));
	assert(config_set_string(&gstate.config_user, "profile.player2",
							 "abcdefghijklmnopq"));
	input_owner_prefs_reload();
	assert(!strcmp(input_owner_profile(0), "player1")
		   && !strcmp(input_owner_profile(1), "player2"));
	puts("PASS C saved profile: a returning guest's values come back by profile id in either seat, never by seat; a refused id pair falls back to the default ids");
}

/* ---- D ------------------------------------------------------------------ */
static void test_look_per_pad(void) {
	config_from("{}");
	struct input_owner_prefs p1 = {5, false, 0, 0}, p2 = {1, true, 0, 0};
	assert(input_owner_prefs_set(0, &p1) && input_owner_prefs_set(1, &p2));
	float x = 2.0F, y = -4.0F;
	input_owner_look_apply(0, &x, &y);
	assert(x == 3.0F && y == -6.0F); /* level 5: x1.5 */
	x = 2.0F, y = -4.0F;
	input_owner_look_apply(1, &x, &y);
	assert(x == 1.0F && y == 2.0F); /* level 1: x0.5, inverted */
	/* The Player 1 wrapper is Player 1's values. */
	x = 2.0F, y = -4.0F;
	input_primary_look_apply(&x, &y);
	assert(x == 3.0F && y == -6.0F);
	/* Level 3, not inverted = the native response, signed zero included. */
	struct input_owner_prefs native = input_owner_prefs_default();
	assert(input_owner_prefs_set(1, &native));
	x = -0.0F, y = 0.25F;
	input_owner_look_apply(1, &x, &y);
	assert(x == 0.0F && signbit(x) && y == 0.25F);
	/* A slot that does not exist changes nothing. */
	x = 2.0F, y = -4.0F;
	input_owner_look_apply(2, &x, &y);
	assert(x == 2.0F && y == -4.0F);
	puts("PASS D look per pad: each owner's look delta gets its own speed and invert; level 3 is bit-identical; Player 1's wrapper unchanged");
}

/* ---- pane helpers --------------------------------------------------------- */
#define PANE_W 640
#define PANE_H 240
static enum owner_options_result pane_press(unsigned owner, int button) {
	struct input_player_frame f = {.connected = true,
		.category = INPUT_CAT_NUNCHUK};
	if(button >= 0)
		f.pressed[button] = true;
	return screen_owner_options_update(owner, &f, 0, owner ? PANE_H : 0, PANE_W,
									   PANE_H);
}

/* ---- E ------------------------------------------------------------------ */
static void test_simultaneous_edits(void) {
	config_from("{}");
	saves = 0;
	screen_owner_options_open(0);
	screen_owner_options_open(1);
	assert(screen_owner_options_page(0) == OWNER_OPTIONS_MINE
		   && screen_owner_options_page(1) == OWNER_OPTIONS_MINE);
	assert(screen_owner_options_test_focus(0) == 0
		   && screen_owner_options_test_focus(1) == 0);
	/* Interleaved frames: P2 raises look speed twice, P1 once, P2 inverts. */
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(input_owner_prefs(1).look_sensitivity == 4
		   && input_owner_prefs(0).look_sensitivity == 3);
	/* Round 2, P1-3: a switch is saved when it changes (Beta's
	 * setOptionValue -> saveOptions), not at the world's teardown. */
	assert(saves == 1 && "a pane change was not written to the file at once");
	assert(pane_press(0, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(pane_press(1, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY);
	assert(screen_owner_options_test_focus(1) == 1
		   && screen_owner_options_test_focus(0) == 0);
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(saves == 4);
	/* In force for each pad ... */
	assert(prefs_eq(input_owner_prefs(0), 4, false, 0, INPUT_HINTS_ALWAYS));
	assert(prefs_eq(input_owner_prefs(1), 5, true, 0, INPUT_HINTS_ALWAYS));
	float x = 1.0F, y = 1.0F;
	input_owner_look_apply(1, &x, &y);
	assert(x == 1.5F && y == -1.5F);
	/* ... each draft is its own ... */
	assert(screen_owner_options_test_draft(0).look_sensitivity == 4
		   && screen_owner_options_test_draft(1).look_sensitivity == 5);
	/* ... in the config under each owner's keys ... */
	assert(num("controls.look_sensitivity") == 4
		   && num("controls.players.player2.look_sensitivity") == 5
		   && num("controls.players.player2.invert_look") == 1
		   && num("controls.invert_look") == 0);
	/* ... and the D-pad never changed a value (the highlight moved). */
	assert(pane_press(0, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY
		   && pane_press(0, IB_GUI_LEFT) == OWNER_OPTIONS_STAY);
	assert(input_owner_prefs(0).look_sensitivity == 4
		   && !input_owner_prefs(0).invert_look && saves == 4);
	/* Look speed wraps 5 -> 1; Button hints cycles Always/First minutes/Off. */
	assert(pane_press(1, IB_GUI_LEFT) == OWNER_OPTIONS_STAY);
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(input_owner_prefs(1).look_sensitivity == 1);
	assert(pane_press(1, IB_GUI_DOWN) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(1) == 2);
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(input_owner_button_hints(1) == INPUT_HINTS_FIRST_MINUTES
		   && input_owner_button_hints(0) == INPUT_HINTS_ALWAYS);
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(input_owner_button_hints(1) == INPUT_HINTS_ALWAYS);
	/* Controls: opens in the same pane, names the same draft, Back returns. */
	assert(pane_press(1, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(1) == 3);
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY
		   && screen_owner_options_page(1) == OWNER_OPTIONS_CONTROLS);
	assert(pane_press(1, IB_GUI_DOWN) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(1) == 2);
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(input_owner_attack_assist(1) == 1
		   && input_owner_attack_assist(0) == 0);
	assert(num("controls.players.player2.attack_assist") == 1);
	assert(pane_press(1, IB_INVENTORY) == OWNER_OPTIONS_STAY
		   && screen_owner_options_page(1) == OWNER_OPTIONS_MINE
		   && screen_owner_options_test_focus(1) == 3);
	/* Skins in a pane opens card 07's picker (test_ui_lock_skin_picker R);
	 * Down from Controls keeps its column: Done. */
	assert(screen_owner_options_test_enabled(1, 4));
	assert(pane_press(1, IB_GUI_DOWN) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(1) == 5);
	unsigned before_leave = saves;
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_DONE);
	assert(pane_press(0, IB_HOME) == OWNER_OPTIONS_DONE);
	/* Leaving writes nothing more, and nothing is left for the teardown. */
	assert(saves == before_leave);
	assert(screen_options_split_flush() && saves == before_leave
		   && "a pane change was left for the world's teardown");
	/* An untouched visit writes nothing. */
	screen_owner_options_open(0);
	assert(pane_press(0, IB_GUI_DOWN) == OWNER_OPTIONS_STAY);
	assert(pane_press(0, IB_INVENTORY) == OWNER_OPTIONS_DONE);
	assert(saves == before_leave);
	puts("PASS E simultaneous edits: two owners change their own look speed / invert / hints / assist in interleaved frames, each in force and in the file at once under its own keys; nothing is left for the world's teardown");
}

/* ---- W: round 2, P1-3 - a failed write changes nothing -------------------- */
static void test_write_failure(void) {
	config_from("{\"audio\":{\"volume\":60},\"music\":{\"volume\":40},"
				"\"render\":{\"view_bobbing\":1},\"controls\":{"
				"\"look_sensitivity\":2}}");
	gstate.remote_session = false;
	gstate.config.view_bobbing = true;
	saves = 0;
	screen_owner_options_open(0);
	screen_owner_options_open(1);
	char* before = tree_text();
	save_ok = false;
	/* Player 2's look speed: the write fails. Live == file: nothing is in
	 * force, the page shows the old value, the config is byte-identical (no
	 * half-written controls.players object), and the page says so. */
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY && saves == 1);
	assert(prefs_eq(input_owner_prefs(1), 3, false, 0, INPUT_HINTS_ALWAYS)
		   && "a change the file refused is in force");
	assert(screen_owner_options_test_draft(1).look_sensitivity == 3);
	assert(screen_owner_options_test_save_failed(1)
		   && !screen_owner_options_test_save_failed(0));
	char* after = tree_text();
	assert(!strcmp(before, after) && "a failed write left a partial config");
	json_free_serialized_string(after);
	assert(!has("controls.players"));
	/* Player 1's own switch, and Player 1's shared switch: the same. */
	assert(pane_press(0, IB_GUI_CLICK) == OWNER_OPTIONS_STAY && saves == 2);
	assert(input_owner_prefs(0).look_sensitivity == 2
		   && screen_owner_options_test_save_failed(0));
	assert(pane_press(0, IB_GUI_PAGE) == OWNER_OPTIONS_STAY
		   && screen_owner_options_page(0) == OWNER_OPTIONS_GAME
		   && !screen_owner_options_test_save_failed(0));
	assert(pane_press(0, IB_GUI_DOWN) == OWNER_OPTIONS_STAY
		   && pane_press(0, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(0) == 3);
	assert(pane_press(0, IB_GUI_CLICK) == OWNER_OPTIONS_STAY && saves == 3);
	assert(gstate.config.view_bobbing
		   && screen_owner_options_test_save_failed(0));
	assert(screen_options_shared_change(0, OPTIONS_SHARED_DIFFICULTY)
		   == OPTIONS_SHARED_SAVE_FAILED);
	after = tree_text();
	assert(!strcmp(before, after));
	json_free_serialized_string(after);
	/* A volume slider is live at once and written when the page is left.
	 * The write fails on Done: both volumes go back to the file's values,
	 * live and in the config, the page stays up once and says so. */
	assert(pane_press(0, IB_GUI_UP) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(0) == 1);
	assert(pane_press(0, IB_GUI_LEFT) == OWNER_OPTIONS_STAY);
	assert(screen_options_shared_percent(OPTIONS_SHARED_SOUND) == 55
		   && config_read_int(&gstate.config_user, "audio.volume", -1) == 55);
	assert(saves == 4 && !screen_owner_options_test_save_failed(0));
	assert(pane_press(0, IB_INVENTORY) == OWNER_OPTIONS_STAY && saves == 5);
	assert(screen_owner_options_test_save_failed(0));
	assert(screen_options_shared_percent(OPTIONS_SHARED_SOUND) == 60);
	after = tree_text();
	assert(!strcmp(before, after) && "a failed slider save left the file and the config apart");
	json_free_serialized_string(after);
	/* The next Done has nothing left to save and leaves (no trap on a card
	 * that keeps refusing writes). */
	assert(pane_press(0, IB_INVENTORY) == OWNER_OPTIONS_DONE && saves == 5);
	/* The card works again: the same presses now stick. */
	save_ok = true;
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY && saves == 6);
	assert(input_owner_prefs(1).look_sensitivity == 4
		   && !screen_owner_options_test_save_failed(1)
		   && num("controls.players.player2.look_sensitivity") == 4);
	assert(pane_press(1, IB_INVENTORY) == OWNER_OPTIONS_DONE);
	json_free_serialized_string(before);
	puts("PASS W write failure: a refused write changes nothing - the value in force, the page and the config stay the file's (byte-identical, no partial object), the page says Could not save, a slider goes back on Done, and the next press works once the card does");
}

/* ---- S: round 2, P2-5 + P1-3 - the volume in a pane ----------------------- */
static void test_pane_volume(void) {
	config_from("{\"audio\":{\"volume\":100},\"music\":{\"volume\":10}}");
	saves = 0;
	screen_owner_options_open(0);
	assert(pane_press(0, IB_GUI_PAGE) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(0) == 0);
	char label[64];
	/* Music 10%: Left steps 5% and stops at 0 (OFF); never below, no wrap. */
	assert(pane_press(0, IB_GUI_LEFT) == OWNER_OPTIONS_STAY);
	assert(screen_options_shared_percent(OPTIONS_SHARED_MUSIC) == 5);
	assert(pane_press(0, IB_GUI_LEFT) == OWNER_OPTIONS_STAY);
	assert(pane_press(0, IB_GUI_LEFT) == OWNER_OPTIONS_STAY);
	assert(screen_options_shared_percent(OPTIONS_SHARED_MUSIC) == 0);
	screen_options_shared_label(OPTIONS_SHARED_MUSIC, label, sizeof(label));
	assert(!strcmp(label, "Music: OFF"));
	/* The highlight stays on the slider; A is the old "+": up 5%. */
	assert(screen_owner_options_test_focus(0) == 0);
	assert(pane_press(0, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(pane_press(0, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY);
	assert(screen_options_shared_percent(OPTIONS_SHARED_MUSIC) == 10);
	/* Sound 100%: A and Right stay at 100% (no wrap to OFF). Down/Up reach
	 * the other column through the next row. */
	assert(pane_press(0, IB_GUI_DOWN) == OWNER_OPTIONS_STAY
		   && pane_press(0, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY
		   && pane_press(0, IB_GUI_UP) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(0) == 1);
	assert(pane_press(0, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(pane_press(0, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY);
	assert(screen_options_shared_percent(OPTIONS_SHARED_SOUND) == 100
		   && "the volume wrapped at 100%");
	assert(pane_press(0, IB_GUI_LEFT) == OWNER_OPTIONS_STAY);
	assert(screen_options_shared_percent(OPTIONS_SHARED_SOUND) == 95
		   && config_read_int(&gstate.config_user, "audio.volume", -1) == 95);
	/* Sliders are saved when the page is left, once (Beta: GuiOptions Done). */
	assert(saves == 0);
	assert(pane_press(0, IB_GUI_PREVIOUS) == OWNER_OPTIONS_STAY
		   && screen_owner_options_page(0) == OWNER_OPTIONS_MINE && saves == 1);
	assert(pane_press(0, IB_INVENTORY) == OWNER_OPTIONS_DONE && saves == 1);
	assert(screen_options_split_flush() && saves == 1);
	/* Player 2 cannot move a volume: Left/Right there change nothing. */
	screen_owner_options_open(1);
	assert(pane_press(1, IB_GUI_PAGE) == OWNER_OPTIONS_STAY);
	assert(pane_press(1, IB_GUI_LEFT) == OWNER_OPTIONS_STAY
		   && pane_press(1, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY);
	assert(!screen_options_shared_volume(1, OPTIONS_SHARED_SOUND, 20));
	assert(screen_options_shared_percent(OPTIONS_SHARED_SOUND) == 95
		   && saves == 1);
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_DONE && saves == 1);
	/* A pane closed from outside (the pause went away) still saves. */
	screen_owner_options_open(0);
	assert(pane_press(0, IB_GUI_PAGE) == OWNER_OPTIONS_STAY);
	assert(pane_press(0, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY && saves == 1);
	screen_owner_options_close(0);
	assert(saves == 2
		   && config_read_int(&gstate.config_user, "music.volume", -1) == 15);
	/* ... and so does one whose pause is reset under it (local_pause_reset). */
	struct client_session h = {0};
	assert(local_pause_open(&h.pause, true));
	h.pause.selected = 2;
	{
		struct input_player_frame f = {.connected = true,
			.category = INPUT_CAT_NUNCHUK};
		f.pressed[IB_GUI_CLICK] = true;
		(void)local_pause_update(&h.pause, &h, &f, 0, 0, PANE_W, PANE_H);
	}
	assert(h.pause.page == LOCAL_PAUSE_OWNER_OPTIONS);
	assert(pane_press(0, IB_GUI_PAGE) == OWNER_OPTIONS_STAY);
	assert(pane_press(0, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY && saves == 2);
	local_pause_reset(&h.pause);
	assert(saves == 3 && !h.pause.open
		   && config_read_int(&gstate.config_user, "music.volume", -1) == 20);
	/* The teardown flush is only a net: nothing pending, nothing written;
	 * a change that did get past every leave path is still written there. */
	assert(screen_options_split_flush() && saves == 3);
	assert(screen_options_shared_volume(0, OPTIONS_SHARED_MUSIC, 25));
	assert(screen_options_split_flush() && saves == 4);
	assert(screen_options_split_flush() && saves == 4);
	puts("PASS S pane volume: 5% steps by Left/Right and A (+), clamped at 0 and 100, never wrapped; live at once and written once when the page is left or closed; Player 2 cannot move it");
}

/* ---- S2: round 2, P2-6 - a guest follows the host's assist, page open ----- */
static void test_follow_live(void) {
	config_from("{}");
	saves = 0;
	screen_owner_options_open(0);
	screen_owner_options_open(1); /* the guest's page shows Off, following */
	/* Player 1: Controls -> Attack assist -> Low, in their own pane. */
	assert(pane_press(0, IB_GUI_DOWN) == OWNER_OPTIONS_STAY
		   && pane_press(0, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(0) == 3);
	assert(pane_press(0, IB_GUI_CLICK) == OWNER_OPTIONS_STAY
		   && screen_owner_options_page(0) == OWNER_OPTIONS_CONTROLS);
	assert(pane_press(0, IB_GUI_DOWN) == OWNER_OPTIONS_STAY
		   && pane_press(0, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(input_owner_attack_assist(0) == 1
		   && input_owner_attack_assist(1) == 1);
	/* The guest, whose page was open all along, changes look speed: that
	 * writes the guest's look keys and no assist key, and the guest keeps
	 * following (a stale page must not pin the old level). */
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(num("controls.players.player2.look_sensitivity") == 4);
	assert(!has("controls.players.player2.attack_assist")
		   && "the guest's open page pinned an attack assist it only follows");
	assert(screen_owner_options_test_draft(1).attack_assist == 1);
	assert(pane_press(0, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(input_owner_attack_assist(0) == 2
		   && input_owner_attack_assist(1) == 2);
	assert(pane_press(0, IB_INVENTORY) == OWNER_OPTIONS_STAY);
	assert(pane_press(0, IB_INVENTORY) == OWNER_OPTIONS_DONE);
	assert(pane_press(1, IB_INVENTORY) == OWNER_OPTIONS_DONE);
	puts("PASS S2 follow: a guest with no level of its own follows Player 1's attack assist while both pages are open; the guest's look edit writes no assist key");
}

/* ---- P: round 2, P1-1 - the pointer rule in a pane ------------------------ */
static enum owner_options_result pane_point(unsigned owner, int button,
											float px, float py) {
	struct input_player_frame f = {.connected = true,
		.category = INPUT_CAT_NUNCHUK, .pointer_valid = true, .pointer_x = px,
		.pointer_y = py + (owner ? PANE_H : 0)};
	if(button >= 0)
		f.pressed[button] = true;
	return screen_owner_options_update(owner, &f, 0, owner ? PANE_H : 0, PANE_W,
									   PANE_H);
}

static void test_pointer_rule(void) {
	config_from("{}");
	saves = 0;
	struct gutil_button_bounds card, c[7];
	int count = 0;
	assert(screen_owner_options_test_layout(OWNER_OPTIONS_MINE, 0, 0, PANE_W,
											PANE_H, &card, c, &count)
		   && count == 6);
	float sx = c[0].x + 20.0F, sy = c[0].y + 10.0F; /* Look speed */
	float ix = c[1].x + 20.0F, iy = c[1].y + 10.0F; /* Invert look */
	screen_owner_options_open(1);
	/* The D-pad puts the highlight on Invert look while the pointer is off
	 * screen; then the pointer comes to rest on Look speed. */
	assert(pane_press(1, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(1) == 1);
	/* The frame the pointer appears: A does nothing. */
	assert(pane_point(1, IB_GUI_CLICK, sx, sy) == OWNER_OPTIONS_STAY);
	assert(prefs_eq(input_owner_prefs(1), 3, false, 0, INPUT_HINTS_ALWAYS)
		   && saves == 0);
	/* Rested one frame, fresh A: Look speed changes - the cell the pointer
	 * is on - and Invert look, where the D-pad left the highlight, does not. */
	assert(pane_point(1, -1, sx, sy) == OWNER_OPTIONS_STAY);
	assert(pane_point(1, IB_GUI_CLICK, sx, sy) == OWNER_OPTIONS_STAY);
	assert(prefs_eq(input_owner_prefs(1), 4, false, 0, INPUT_HINTS_ALWAYS)
		   && "A changed the D-pad's cell although the pointer rests elsewhere");
	assert(screen_owner_options_test_focus(1) == 0 && saves == 1);
	/* The D-pad moves the highlight to Invert look again; the pointer still
	 * rests on Look speed: A is the pointer's. */
	assert(pane_point(1, IB_GUI_RIGHT, sx, sy) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(1) == 1);
	assert(pane_point(1, IB_GUI_CLICK, sx, sy) == OWNER_OPTIONS_STAY);
	assert(prefs_eq(input_owner_prefs(1), 5, false, 0, INPUT_HINTS_ALWAYS));
	/* Blank space: the card's paper between the cells, the pane outside the
	 * card. A does nothing even with a setting highlighted. */
	float bx = c[0].x + c[0].width + 3.0F, by = c[0].y + 10.0F;
	assert(pane_point(1, IB_GUI_RIGHT, bx, by) == OWNER_OPTIONS_STAY);
	assert(pane_point(1, -1, bx, by) == OWNER_OPTIONS_STAY);
	assert(pane_point(1, IB_GUI_CLICK, bx, by) == OWNER_OPTIONS_STAY);
	assert(pane_point(1, -1, 20.0F, 4.0F) == OWNER_OPTIONS_STAY);
	assert(pane_point(1, IB_GUI_CLICK, 20.0F, 4.0F) == OWNER_OPTIONS_STAY);
	assert(prefs_eq(input_owner_prefs(1), 5, false, 0, INPUT_HINTS_ALWAYS)
		   && "A over blank space changed a setting");
	/* Moved onto a cell in the very frame of the press: not rested. */
	assert(pane_point(1, IB_GUI_CLICK, ix, iy) == OWNER_OPTIONS_STAY);
	assert(!input_owner_prefs(1).invert_look);
	/* A disabled cell (Skins in a remote session, card 07's online gate):
	 * nothing. Offline the rested Skins cell asks for the picker. */
	float kx = c[4].x + 20.0F, ky = c[4].y + 10.0F;
	gstate.remote_session = true;
	assert(pane_point(1, -1, kx, ky) == OWNER_OPTIONS_STAY);
	assert(pane_point(1, IB_GUI_CLICK, kx, ky) == OWNER_OPTIONS_STAY);
	gstate.remote_session = false;
	assert(screen_owner_options_page(1) == OWNER_OPTIONS_MINE);
	assert(pane_point(1, IB_GUI_CLICK, kx, ky) == OWNER_OPTIONS_SKINS);
	/* A direction held with A: nothing. */
	assert(pane_point(1, -1, ix, iy) == OWNER_OPTIONS_STAY);
	{
		struct input_player_frame f = {.connected = true,
			.category = INPUT_CAT_NUNCHUK, .pointer_valid = true,
			.pointer_x = ix, .pointer_y = iy + PANE_H};
		f.pressed[IB_GUI_CLICK] = f.pressed[IB_GUI_DOWN] = true;
		assert(screen_owner_options_update(1, &f, 0, PANE_H, PANE_W, PANE_H)
			   == OWNER_OPTIONS_STAY);
	}
	assert(!input_owner_prefs(1).invert_look);
	/* The frame the pointer is lost: nothing. Then, pointer OFF screen, the
	 * D-pad and A work. */
	assert(pane_point(1, -1, ix, iy) == OWNER_OPTIONS_STAY);
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(!input_owner_prefs(1).invert_look
		   && "A acted in the frame the pointer was lost");
	assert(pane_press(1, IB_GUI_UP) == OWNER_OPTIONS_STAY);
	assert(pane_press(1, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(1) == 1);
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(input_owner_prefs(1).invert_look);
	/* Player 1's volume slider under the pointer: A puts the handle there
	 * (Beta's GuiSlider mapping on 5% steps), only once rested. */
	screen_owner_options_open(0);
	assert(pane_press(0, IB_GUI_PAGE) == OWNER_OPTIONS_STAY);
	assert(screen_owner_options_test_layout(OWNER_OPTIONS_GAME, 0, 0, PANE_W,
											PANE_H, &card, c, &count)
		   && count == 7);
	float mx = c[1].x + 8.0F + (c[1].width - 16.0F) / 2.0F, my = c[1].y + 10.0F;
	assert(pane_point(0, IB_GUI_CLICK, mx, my) == OWNER_OPTIONS_STAY);
	assert(screen_options_shared_percent(OPTIONS_SHARED_SOUND) == 100);
	assert(pane_point(0, IB_GUI_CLICK, mx, my) == OWNER_OPTIONS_STAY);
	assert(screen_options_shared_percent(OPTIONS_SHARED_SOUND) == 50);
	/* UI-HANDSON 3 (ruling 2026-11-23): "Texture packs..." is Player 1's:
	 * a rested pointer + A asks for the pane list (the page stays open). */
	float tx = c[4].x + 20.0F, ty = c[4].y + 10.0F;
	assert(pane_point(0, -1, tx, ty) == OWNER_OPTIONS_STAY);
#ifndef SCREEN_PACKS_PANE_API /* RED against 266e4dd03 */
	assert(!"UI-HANDSON 3: Texture packs is nobody's to open from a pane");
#else
	assert(pane_point(0, IB_GUI_CLICK, tx, ty) == OWNER_OPTIONS_PACKS
		   && screen_owner_options_page(0) == OWNER_OPTIONS_GAME);
#endif
	assert(screen_owner_options_page(0) == OWNER_OPTIONS_GAME);
	assert(pane_press(0, -1) == OWNER_OPTIONS_STAY);
	assert(pane_press(0, IB_INVENTORY) == OWNER_OPTIONS_DONE);
	assert(pane_press(1, IB_INVENTORY) == OWNER_OPTIONS_DONE);
	puts("PASS P pointer rule (pane): with the pointer on screen A changes only the cell it has rested on (fresh A, one frame); blank space, a disabled cell, a held direction and the frame the pointer appears or is lost change nothing; with it off screen the D-pad and A work");
}

/* ---- F ------------------------------------------------------------------ */
static void test_shared_refused(void) {
	config_from("{\"audio\":{\"volume\":60},\"music\":{\"volume\":40},"
				"\"render\":{\"view_bobbing\":1}}");
	saves = 0;
	gstate.remote_session = false;
	gstate.config.view_bobbing = true;
	screen_options_shared_refresh();
	char* before = json_serialize_to_string(gstate.config_user.root);
	static const enum options_shared all[] = {OPTIONS_SHARED_MUSIC,
		OPTIONS_SHARED_SOUND, OPTIONS_SHARED_DIFFICULTY,
		OPTIONS_SHARED_BOBBING, OPTIONS_SHARED_SPLIT, OPTIONS_SHARED_PACKS};
	for(size_t k = 0; k < sizeof(all) / sizeof(all[0]); k++)
		assert(screen_options_shared_change(1, all[k]) == OPTIONS_SHARED_REFUSED
			   && screen_options_shared_change(2, all[k])
				   == OPTIONS_SHARED_REFUSED
			   && !screen_options_shared_volume(1, all[k], 0));
	/* Through the UI: Player 2's Game options has ONE focus stop, Done.
	 * Round 2, P2-4: the Texture packs row is there (cell 4), disabled. */
	screen_owner_options_open(1);
	assert(pane_press(1, IB_GUI_PAGE) == OWNER_OPTIONS_STAY
		   && screen_owner_options_page(1) == OWNER_OPTIONS_GAME);
	for(int cell = 0; cell < 6; cell++)
		assert(!screen_owner_options_test_enabled(1, cell));
	assert(screen_owner_options_test_enabled(1, 6)
		   && screen_owner_options_test_focus(1) == 6);
	static const int moves[] = {IB_GUI_UP, IB_GUI_LEFT, IB_GUI_DOWN,
		IB_GUI_RIGHT};
	for(size_t k = 0; k < sizeof(moves) / sizeof(moves[0]); k++)
		assert(pane_press(1, moves[k]) == OWNER_OPTIONS_STAY
			   && screen_owner_options_test_focus(1) == 6);
	char* after = json_serialize_to_string(gstate.config_user.root);
	assert(!strcmp(before, after) && gstate.config.view_bobbing);
	json_free_serialized_string(after);
	char label[64];
	screen_options_shared_label(OPTIONS_SHARED_SOUND, label, sizeof(label));
	assert(!strcmp(label, "Sound: 60%"));
	screen_options_shared_label(OPTIONS_SHARED_PACKS, label, sizeof(label));
	assert(!strcmp(label, "Texture packs..."));
	/* -/+ goes back to My options; Done leaves. */
	assert(pane_press(1, IB_GUI_PREVIOUS) == OWNER_OPTIONS_STAY
		   && screen_owner_options_page(1) == OWNER_OPTIONS_MINE);
	assert(pane_press(1, IB_GUI_PAGE) == OWNER_OPTIONS_STAY);
	assert(pane_press(1, IB_GUI_CLICK) == OWNER_OPTIONS_DONE);
	assert(saves == 0 && screen_options_split_flush() && saves == 0);
	/* Player 1 CAN: view bobbing flips live and in the file at once, and
	 * Player 2's page shows the new value. UI-HANDSON 3: the Texture packs
	 * cell is Player 1's too (it opens the pane list; it is not a value, so
	 * the shared-change call still refuses it). */
	screen_owner_options_open(0);
	assert(pane_press(0, IB_GUI_PAGE) == OWNER_OPTIONS_STAY
		   && screen_owner_options_page(0) == OWNER_OPTIONS_GAME
		   && screen_owner_options_test_focus(0) == 0);
	assert(screen_owner_options_test_enabled(0, 4)
		   && screen_owner_options_test_enabled(0, 5)
		   && screen_options_shared_enabled(OPTIONS_SHARED_PACKS)
		   && screen_options_shared_change(0, OPTIONS_SHARED_PACKS)
			   == OPTIONS_SHARED_REFUSED
		   && "Texture packs is not Player 1's to open in split");
	assert(pane_press(0, IB_GUI_DOWN) == OWNER_OPTIONS_STAY
		   && pane_press(0, IB_GUI_RIGHT) == OWNER_OPTIONS_STAY
		   && screen_owner_options_test_focus(0) == 3);
	assert(pane_press(0, IB_GUI_CLICK) == OWNER_OPTIONS_STAY);
	assert(!gstate.config.view_bobbing
		   && config_read_int(&gstate.config_user, "render.view_bobbing", 9)
			   == 0);
	screen_options_shared_label(OPTIONS_SHARED_BOBBING, label, sizeof(label));
	assert(!strcmp(label, "View bobbing: OFF"));
	assert(saves == 1 && screen_options_split_flush() && saves == 1);
	assert(pane_press(0, IB_INVENTORY) == OWNER_OPTIONS_DONE && saves == 1);
	/* The remote Difficulty gate (W1F) holds for Player 1 here too. */
	gstate.remote_session = true;
	assert(!screen_options_shared_enabled(OPTIONS_SHARED_DIFFICULTY)
		   && screen_options_shared_change(0, OPTIONS_SHARED_DIFFICULTY)
			   == OPTIONS_SHARED_REFUSED);
	screen_options_shared_label(OPTIONS_SHARED_DIFFICULTY, label,
								sizeof(label));
	assert(!strcmp(label, "Controlled by server"));
	gstate.remote_session = false;
	assert(screen_options_shared_enabled(OPTIONS_SHARED_DIFFICULTY));
	json_free_serialized_string(before);
	gstate.config.view_bobbing = true;
	puts("PASS F shared settings: Player 2 is refused every shared write (API and UI: Done is the only focus stop, the config is byte-identical); the Texture packs row is Player 1's (it opens the pane list) and disabled for Player 2; Player 1 changes one, live and saved at once; the remote Difficulty gate holds");
}

/* ---- G ------------------------------------------------------------------ */
static void test_assist_gate(void) {
	config_from("{}");
	struct input_owner_prefs with = {3, false, 2, 0}, without = {3, false, 0, 0};
	assert(input_owner_prefs_set(0, &without) && input_owner_prefs_set(1, &with));
	/* Each pane's level is its owner's own. */
	assert(attack_assist_half_angle_deg(input_owner_attack_assist(0), false)
		   == 0.0F);
	assert(attack_assist_half_angle_deg(input_owner_attack_assist(1), false)
		   > 0.0F);
	/* The existing online gate: never on a remote server, whoever asks. */
	assert(attack_assist_half_angle_deg(input_owner_attack_assist(1), true)
		   == 0.0F);
	assert(input_owner_attack_assist(2) == 0);
	/* main.c's per-pane pick call passes THIS pane's owner and still passes
	 * the remote flag (the one main.c edit of this card). */
	char path[1024];
	TEST_SOURCE_PATH(path, "source/main.c");
	FILE* f = fopen(path, "rb");
	assert(f && "source/main.c not found next to tests/");
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* text = malloc((size_t)size + 1);
	assert(text && fread(text, 1, (size_t)size, f) == (size_t)size);
	text[size] = 0;
	fclose(f);
	char* call = strstr(text, "attack_pick_world(");
	assert(call && !strstr(call + 1, "attack_pick_world("));
	char* end = strchr(call, ';');
	assert(end);
	*end = 0;
	assert(strstr(call, "input_owner_attack_assist(v)")
		   && strstr(call, "gstate.remote_session")
		   && !strstr(call, "input_attack_assist_level"));
	free(text);
	puts("PASS G attack assist: each pane's pick gets its own owner's level; the remote gate still zeroes it; main.c's one pick call passes both");
}

/* ---- H ------------------------------------------------------------------ */
static enum local_pause_result pause_press(struct client_session* s, int button) {
	struct input_player_frame f = {.connected = true,
		.category = INPUT_CAT_GAMECUBE};
	if(button >= 0)
		f.pressed[button] = true;
	return local_pause_update(&s->pause, s, &f, 0, 240, PANE_W, PANE_H);
}

static void test_pause_route(void) {
	config_from("{}");
	/* GUEST: the Options row is a real row now and opens the guest's own. */
	struct client_session g = {.local_ticket = 3, .local_generation = 4,
		.local_bound = true, .local_phase = CLIENT_GUEST_ATTACHED};
	assert(local_pause_open(&g.pause, false));
	pause_press(&g, IB_GUI_DOWN); /* STATS-SCREEN: Back -> Achievements -> Options */
	pause_press(&g, IB_GUI_DOWN);
	assert(g.pause.selected == 2);
	assert(pause_press(&g, IB_GUI_CLICK) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_OWNER_OPTIONS);
	assert(screen_owner_options_page(1) == OWNER_OPTIONS_MINE);
	/* The guest's A lands on the guest's own value, through local_pause. */
	assert(pause_press(&g, IB_GUI_CLICK) == LOCAL_PAUSE_NONE);
	assert(input_owner_prefs(1).look_sensitivity == 4
		   && input_owner_prefs(0).look_sensitivity == 3);
	/* Done / Close return to the Game menu on the Options row; the pause
	 * stays open and the session is untouched. */
	assert(pause_press(&g, IB_INVENTORY) == LOCAL_PAUSE_NONE
		   && g.pause.open && g.pause.page == LOCAL_PAUSE_MENU
		   && g.pause.selected == 2);
	assert(g.local_phase == CLIENT_GUEST_ATTACHED && !g.local_pending);
	assert(pause_press(&g, IB_HOME) == LOCAL_PAUSE_BACK && !g.pause.open);
	/* HOST: the same row; Game options' Split-screen row leads to the
	 * existing host page (its confirmed turn-off flow is unchanged). */
	struct client_session h = {0};
		assert(local_pause_open(&h.pause, true));
	pause_press(&h, IB_GUI_DOWN);
	pause_press(&h, IB_GUI_DOWN);
	assert(pause_press(&h, IB_GUI_CLICK) == LOCAL_PAUSE_NONE
		   && h.pause.page == LOCAL_PAUSE_OWNER_OPTIONS
		   && screen_owner_options_page(0) == OWNER_OPTIONS_MINE);
	assert(pause_press(&h, IB_GUI_PAGE) == LOCAL_PAUSE_NONE
		   && screen_owner_options_page(0) == OWNER_OPTIONS_GAME);
	/* Down, Down from Music: Difficulty, then Texture packs (4). UI-HANDSON
	 * 3: A opens Player 1's pack list in the pane; Back returns to this
	 * cell; Right is Split-screen (5). Player 2's pane is never touched. */
	pause_press(&h, IB_GUI_DOWN);
	pause_press(&h, IB_GUI_DOWN);
	assert(screen_owner_options_test_enabled(0, 4));
	assert(screen_owner_options_test_focus(0) == 4);
#ifndef SCREEN_PACKS_PANE_API /* RED against 266e4dd03 */
	assert(!"UI-HANDSON 3: no pack list page in the split pause");
#else
	assert(pause_press(&h, IB_GUI_CLICK) == LOCAL_PAUSE_NONE
		   && h.pause.page == LOCAL_PAUSE_OWNER_PACKS
		   && screen_packs_pane_active() && !screen_packs_pane_switching());
	assert(pause_press(&h, IB_INVENTORY) == LOCAL_PAUSE_NONE
		   && h.pause.page == LOCAL_PAUSE_OWNER_OPTIONS
		   && !screen_packs_pane_active()
		   && screen_owner_options_page(0) == OWNER_OPTIONS_GAME
		   && screen_owner_options_test_focus(0) == 4);
	pause_press(&h, IB_GUI_RIGHT);
#endif
	assert(screen_owner_options_test_focus(0) == 5);
	assert(pause_press(&h, IB_GUI_CLICK) == LOCAL_PAUSE_NONE
		   && h.pause.page == LOCAL_PAUSE_OPTIONS && h.pause.selected == 0);
	assert(pause_press(&h, IB_INVENTORY) == LOCAL_PAUSE_NONE
		   && h.pause.page == LOCAL_PAUSE_MENU && h.pause.selected == 2);
	/* The guest's Split-screen row is shown and does nothing. */
		assert(local_pause_open(&g.pause, false));
	pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, IB_GUI_CLICK);
	pause_press(&g, IB_GUI_PAGE);
	assert(g.pause.page == LOCAL_PAUSE_OWNER_OPTIONS
		   && !screen_owner_options_test_enabled(1, 4)
		   && !screen_owner_options_test_enabled(1, 5));
	assert(pause_press(&g, IB_GUI_CLICK) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_MENU && g.pause.selected == 2);
	(void)screen_options_split_flush();
	puts("PASS H Game menu route: host and guest each open their OWN options from their pane's Options row; Done returns to that row; Player 1's Split-screen row reaches the existing host page; Player 2's does nothing");
}

/* ---- H2: UIINTEG-FIX1 - back from Options with the pointer lowered ------- */
static enum local_pause_result pause_point(struct client_session* s, int button,
										   bool valid, float px, float py) {
	struct input_player_frame f = {.connected = true,
		.category = INPUT_CAT_NUNCHUK, .pointer_valid = valid,
		.pointer_x = px, .pointer_y = py + 240};
	if(button >= 0)
		f.pressed[button] = true;
	return local_pause_update(&s->pause, s, &f, 0, 240, PANE_W, PANE_H);
}

/* Opens the guest's own Options with the POINTER (rest one frame on the
 * Options cell, fresh A), lowers the Remote on that page, then Close. */
static void open_options_by_pointer_then_close(struct client_session* g) {
	struct menu_composition c;
	local_pause_compose(&c, 0, 0, PANE_W, PANE_H, 0, LOCAL_PAUSE_MENU_ROWS);
	float ox = c.actions[2].x + 20.0F, oy = c.actions[2].y + 10.0F;
	assert(local_pause_open(&g->pause, false));
	/* The sprite appears over blank space, then moves onto Options (a move
	 * past the jitter gives the pointer the highlight) and rests there. */
	assert(pause_point(g, -1, true, 20.0F, 4.0F) == LOCAL_PAUSE_NONE
		   && g->pause.pointer_target == -1);
	assert(pause_point(g, -1, true, ox, oy) == LOCAL_PAUSE_NONE
		   && g->pause.pointer_target == 2 && g->pause.selected == 2);
	assert(pause_point(g, IB_GUI_CLICK, true, ox, oy) == LOCAL_PAUSE_NONE
		   && g->pause.page == LOCAL_PAUSE_OWNER_OPTIONS);
	/* The Remote is lowered on the Options page, then Close. */
	assert(pause_point(g, -1, false, 0, 0) == LOCAL_PAUSE_NONE
		   && g->pause.page == LOCAL_PAUSE_OWNER_OPTIONS);
	assert(pause_point(g, IB_INVENTORY, false, 0, 0) == LOCAL_PAUSE_NONE
		   && g->pause.page == LOCAL_PAUSE_MENU && g->pause.selected == 2);
	/* The return frame draws no cursor cached from before Options. */
	assert(!g->pause.pointer_available && g->pause.pointer_target == -1
		   && "Pause kept the cursor cached from before Options");
}

static void test_pause_options_return_pointer(void) {
	config_from("{}");
	struct client_session g = {.local_ticket = 3, .local_generation = 4,
		.local_bound = true, .local_phase = CLIENT_GUEST_ATTACHED};
	/* D-pad on the first frame back: Options -> Leave game (split grid), not
	 * swallowed as a pointer-loss frame that resets to Back to game. */
	open_options_by_pointer_then_close(&g);
	assert(pause_point(&g, IB_GUI_RIGHT, false, 0, 0) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_MENU);
	assert(g.pause.selected == 3
		   && "the first D-pad press after Options was treated as pointer loss");
	assert(pause_point(&g, IB_HOME, false, 0, 0) == LOCAL_PAUSE_BACK
		   && !g.pause.open);
	/* Select on the first frame back acts on the focused Options row. */
	open_options_by_pointer_then_close(&g);
	assert(pause_point(&g, IB_GUI_CLICK, false, 0, 0) == LOCAL_PAUSE_NONE);
	assert(g.pause.page == LOCAL_PAUSE_OWNER_OPTIONS
		   && "the first Select after Options was discarded");
	assert(pause_point(&g, IB_INVENTORY, false, 0, 0) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_MENU && g.pause.selected == 2);
	/* The pointer raised again after the return must settle before A acts
	 * (rule 2): its first frame never activates. */
	struct menu_composition c;
	local_pause_compose(&c, 0, 0, PANE_W, PANE_H, 0, LOCAL_PAUSE_MENU_ROWS);
	float ax = c.actions[1].x + 20.0F, ay = c.actions[1].y + 10.0F;
	assert(pause_point(&g, IB_GUI_CLICK, true, ax, ay) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_MENU);
	assert(pause_point(&g, IB_HOME, true, ax, ay) == LOCAL_PAUSE_BACK);
	(void)screen_options_split_flush();
	puts("PASS H2 back from Options (pointer): Options opened by the pointer, Remote lowered, Close -> the Game menu draws no stale cursor and its first D-pad / Select frame works (no phantom pointer loss); a raised pointer settles again");
}

/* ---- H3: UIINTEG-FIX1b - back from Achievements, pointer lowered ------- */
static void open_achievements_by_pointer_then_close(struct client_session* g) {
	struct menu_composition c;
	local_pause_compose(&c, 0, 0, PANE_W, PANE_H, 0, LOCAL_PAUSE_MENU_ROWS);
	float ax = c.actions[1].x + 20.0F, ay = c.actions[1].y + 10.0F;
	assert(local_pause_open(&g->pause, false));
	assert(pause_point(g, -1, true, 20.0F, 4.0F) == LOCAL_PAUSE_NONE);
	assert(pause_point(g, -1, true, ax, ay) == LOCAL_PAUSE_NONE
		   && g->pause.pointer_target == 1 && g->pause.selected == 1);
	assert(pause_point(g, IB_GUI_CLICK, true, ax, ay) == LOCAL_PAUSE_NONE
		   && g->pause.page == LOCAL_PAUSE_ACHIEVEMENTS);
	assert(pause_point(g, -1, false, 0, 0) == LOCAL_PAUSE_NONE
		   && g->pause.page == LOCAL_PAUSE_ACHIEVEMENTS);
	assert(pause_point(g, IB_INVENTORY, false, 0, 0) == LOCAL_PAUSE_NONE
		   && g->pause.page == LOCAL_PAUSE_MENU && g->pause.selected == 1);
	assert(!g->pause.pointer_available && g->pause.pointer_target == -1
		   && "Pause kept the cursor cached from before Achievements");
}

static void test_pause_achievements_return_pointer(void) {
	config_from("{}");
	struct client_session g = {.local_ticket = 3, .local_generation = 4,
		.local_bound = true, .local_phase = CLIENT_GUEST_ATTACHED};
		/* D-pad on the first frame back: Achievements -> Options (STATS-SCREEN:
	 * the cell under it), not eaten as a pointer loss that resets to Back
	 * to game. */
	open_achievements_by_pointer_then_close(&g);
	assert(pause_point(&g, IB_GUI_DOWN, false, 0, 0) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_MENU);
	assert(g.pause.selected == 2
		   && "the first D-pad press after Achievements was treated as pointer loss");
	assert(pause_point(&g, IB_HOME, false, 0, 0) == LOCAL_PAUSE_BACK
		   && !g.pause.open);
	/* Select on the first frame back acts on the focused Achievements row. */
	open_achievements_by_pointer_then_close(&g);
	assert(pause_point(&g, IB_GUI_CLICK, false, 0, 0) == LOCAL_PAUSE_NONE);
	assert(g.pause.page == LOCAL_PAUSE_ACHIEVEMENTS
		   && "the first Select after Achievements was discarded");
	assert(pause_point(&g, IB_HOME, false, 0, 0) == LOCAL_PAUSE_BACK
		   && !g.pause.open);
	puts("PASS H3 back from Achievements (pointer): opened by the pointer, Remote lowered, Close -> the Game menu draws no stale cursor and its first D-pad / Select frame works (no phantom pointer loss)");
}

/* ---- L ------------------------------------------------------------------ */
static bool inside(struct gutil_button_bounds in, struct gutil_button_bounds out) {
	return in.x >= out.x && in.y >= out.y && in.x + in.width <= out.x + out.width
		&& in.y + in.height <= out.y + out.height;
}

static void test_layout(void) {
	static const enum owner_options_page pages[] = {OWNER_OPTIONS_MINE,
		OWNER_OPTIONS_GAME, OWNER_OPTIONS_CONTROLS};
	static const int heights[] = {240, 480};
	for(int hk = 0; hk < 2; hk++)
		for(int pk = 0; pk < 3; pk++)
			for(int oy = 0; oy <= 240; oy += 240) {
				int h = heights[hk];
				struct gutil_button_bounds card, cells[7];
				int count = 0;
				assert(screen_owner_options_test_layout(pages[pk], 0, oy, 640, h,
														&card, cells, &count));
				/* Game options: the drawing's six cells + Split-screen. */
				assert(count == (pages[pk] == OWNER_OPTIONS_CONTROLS ? 4
					: pages[pk] == OWNER_OPTIONS_GAME ? 7 : 6));
				/* The safe area (x 32..607; y from each pane's own margin:
				 * 24 under the screen edge, and since DESIGN-BUILD 11-22 12
				 * under the seam for the bottom pane), less the hint band at
				 * its bottom. */
				int top = h == 240 && oy ? 12 : 24;
				struct gutil_button_bounds safe = {32, oy + top, 576,
					h - 24 - top - MENU_CONFIRM_HINT_BAND_H};
				/* r20: a pane's box may use the pane's box rows b .. b+171
				 * (the hint row's glyphs start at b+178). */
				if(h == 240)
					safe.height = 172;
				assert(inside(card, safe));
				for(int a = 0; a < count; a++) {
					assert(inside(cells[a], card));
					/* r20: cells are whole GUI units of any count (the
					 * pack's button row with unstretched ends). */
					assert(cells[a].width % GFX_GUI_SCALE == 0);
					for(int b = a + 1; b < count; b++)
						assert(cells[a].x + cells[a].width <= cells[b].x
							   || cells[b].x + cells[b].width <= cells[a].x
							   || cells[a].y + cells[a].height <= cells[b].y
							   || cells[b].y + cells[b].height <= cells[a].y);
				}
			}
	puts("PASS L layout: My options / Game options / Controls sit inside the safe area above the hint band in a 240-row pane (top and bottom) and full screen; cells never overlap");
}

/* ---- R20: DESIGN-BUILD 11-22, r20-fable-options-split.png ----------------
 * GEOMETRY pins; numbers from render_r20_fable.py options_split(). The pane
 * base b is 24 in the top pane and 12 in the bottom pane (y names the pane:
 * 0 top, 240 bottom; rects come back offset by y). RED on 8c14f1301. */
static bool r20_is(struct gutil_button_bounds r, int x, int y, int w, int h) {
	return r.x == x && r.y == y && r.width == w && r.height == h;
}
static void test_r20_layout(void) {
	struct gutil_button_bounds card, cells[7];
	int count = 0;
	for(int width = 640; width <= 802; width += 162) {
		int ox = (width - 640) / 2;
		for(int pane = 0; pane < 2; pane++) {
			int py = pane * 240, b = py + (pane ? 12 : 24);
			/* My options: box (42,b+2,556,168); six cells 260x34 at x 56 /
			 * 324 on rows b+48, b+86, b+124; Done is the last cell. */
			assert(screen_owner_options_test_layout(OWNER_OPTIONS_MINE, 0, py,
				width, 240, &card, cells, &count));
			assert(count == 6 && r20_is(card, ox + 42, b + 2, 556, 168)
				&& "r20 My options: the box is not (42,b+2,556,168)");
			for(int k = 0; k < 6; k++)
				assert(r20_is(cells[k], ox + (k % 2 ? 324 : 56),
							  b + 48 + 38 * (k / 2), 260, 34)
					&& "r20 My options: a cell is off the picture");
			/* the box stays in the pane's box rows b .. b+171 */
			assert(card.y >= b && card.y + card.height <= b + 172);
			/* Game options (seven cells, no r20 picture) and the pane's
			 * Controls page live in the SAME box, cells inside its face. */
			static const enum owner_options_page others[] = {
				OWNER_OPTIONS_GAME, OWNER_OPTIONS_CONTROLS};
			for(int pk = 0; pk < 2; pk++) {
				assert(screen_owner_options_test_layout(others[pk], 0, py,
					width, 240, &card, cells, &count));
				assert(count == (pk ? 4 : 7)
					&& r20_is(card, ox + 42, b + 2, 556, 168));
				for(int k = 0; k < count; k++)
					assert(cells[k].x >= card.x + 6
						&& cells[k].x + cells[k].width <= card.x + card.width - 6
						&& cells[k].y >= card.y + 6
						&& cells[k].y + cells[k].height
							<= card.y + card.height - 6);
			}
		}
		/* full-screen Controls: r20-fable-controls.png */
		assert(screen_owner_options_test_layout(OWNER_OPTIONS_CONTROLS, 0, 0,
			width, 480, &card, cells, &count));
		assert(count == 4 && r20_is(card, ox + 84, 58, 472, 296));
		for(int k = 0; k < 3; k++)
			assert(r20_is(cells[k], ox + 98, 142 + 46 * k, 444, 40));
		assert(r20_is(cells[3], ox + 324, 300, 218, 40));
	}
	puts("PASS R20 split options: My options box (42,b+2,556,168), cells "
		 "260x34 at x 56/324 rows b+48/86/124 (b 24 top, 12 bottom), 640 + "
		 "802; Game options and Controls in the same box; full Controls "
		 "(84,58,472,296)");
}

int main(void) {
	test_r20_layout();
	test_old_config();
	test_legacy_binding();
	test_save_reload();
	test_saved_profile();
	test_look_per_pad();
	test_simultaneous_edits();
	test_write_failure();
	test_pane_volume();
	test_follow_live();
	test_pointer_rule();
	test_shared_refused();
	test_assist_gate();
	test_pause_route();
	test_pause_options_return_pointer();
	test_pause_achievements_return_pointer();
	test_layout();
	config_from("{}");
	json_value_free(gstate.config_user.root);
	gstate.config_user.root = NULL;
	puts("test_ui_lock_owner_options: ALL PASS");
	return 0;
}
