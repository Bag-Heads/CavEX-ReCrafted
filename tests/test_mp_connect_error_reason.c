/* Audit 2026-12-07 S3: verify screen_multiplayer_connect_error() exposes
 * local validation errors (missing/default/overlong mp.username, invalid
 * mp.server) so heartbeat telemetry reports a non-empty mp_end_reason instead
 * of a silent empty string, AND clears back to NULL when leaving the screen. */
#include "config.h"
#include "game/game_state.h"
#include "game/gui/screen.h"
#include "parson/parson.h"
#include "platform/audio.h"
#include "platform/input.h"

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static bool s_press_alt;
static int s_screen_set_calls;

bool __wrap_input_pressed(enum input_button b) {
	if(s_press_alt && b == IB_GUI_CLICK_ALT)
		return true;
	return false;
}
void __wrap_screen_set(struct screen* s) {
	(void)s;
	s_screen_set_calls++;
}
void __wrap_audio_play_ui(uint16_t id, float gain, float pitch) {
	(void)id; (void)gain; (void)pitch;
}

static void set_config_json(const char* json) {
	if(gstate.config_user.root) {
		json_value_free(gstate.config_user.root);
		gstate.config_user.root = NULL;
	}
	gstate.config_user.root = json_parse_string(json);
	assert(gstate.config_user.root != NULL);
}

int main(void) {
	memset(&gstate, 0, sizeof(gstate));

	/* Initially not in error state. */
	assert(screen_multiplayer_connect_error() == NULL);

	/* 1. Empty mp.username -> non-NULL error mentioning player name. */
	set_config_json("{\"mp\":{\"server\":\"127.0.0.1:25565\",\"username\":\"\"}}");
	screen_multiplayer_connect_impl.reset(&screen_multiplayer_connect_impl, 640, 480);
	const char* err1 = screen_multiplayer_connect_error();
	assert(err1 != NULL && strstr(err1, "player name") != NULL);

	/* 2. Legacy default "CaveWii" mp.username -> rejected with non-NULL error. */
	set_config_json("{\"mp\":{\"server\":\"127.0.0.1:25565\",\"username\":\"CaveWii\"}}");
	screen_multiplayer_connect_impl.reset(&screen_multiplayer_connect_impl, 640, 480);
	const char* err2 = screen_multiplayer_connect_error();
	assert(err2 != NULL && strstr(err2, "player name") != NULL);

	/* 3. Missing/invalid mp.server with valid username -> server address error. */
	set_config_json("{\"mp\":{\"server\":\"\",\"username\":\"Tester\"}}");
	screen_multiplayer_connect_impl.reset(&screen_multiplayer_connect_impl, 640, 480);
	const char* err3 = screen_multiplayer_connect_error();
	assert(err3 != NULL && strstr(err3, "server address") != NULL);

	/* 4. Over-16-char mp.username -> rejected by mp_username_chosen(). */
	set_config_json("{\"mp\":{\"server\":\"127.0.0.1:25565\",\"username\":\"WayTooLongName12345\"}}");
	screen_multiplayer_connect_impl.reset(&screen_multiplayer_connect_impl, 640, 480);
	const char* err4 = screen_multiplayer_connect_error();
	assert(err4 != NULL && strstr(err4, "player name") != NULL);

	/* 5. Leaving the error screen (B / Back) MUST clear the error so stale
	 *    reasons never leak into later heartbeats. */
	s_screen_set_calls = 0;
	s_press_alt = true;
	screen_multiplayer_connect_impl.update(&screen_multiplayer_connect_impl, 0.016f);
	s_press_alt = false;
	assert(s_screen_set_calls == 1);
	assert(screen_multiplayer_connect_error() == NULL);

	json_value_free(gstate.config_user.root);
	gstate.config_user.root = NULL;
	printf("test_mp_connect_error_reason: PASS\n");
	return 0;
}
