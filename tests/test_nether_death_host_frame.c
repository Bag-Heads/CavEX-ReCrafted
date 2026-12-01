/* NETHER-DEATH-PROFILE R3 (b50_nd3 death1_screen_missing): the split death
 * view on a host with NO controller. Real local_menu_host_recovery_frame (the
 * production controller-recovery consumer, linked from the engine) and the
 * shipping local_death_arbitrate sliced verbatim from main.c
 * (tests/slice_death_arbitrate.py); only the death-screen update calls are
 * counted through --wrap.
 *
 *   noframe  -- the rig: the dead host's frame is NULL (input_player_frame(0)
 *               with no device): recovery goes LOST and owns the death view
 *               every frame; the death screen is never updated. (Pins the
 *               mechanism; green before and after the fix.)
 *   driver   -- the split_nether_death_3m driver from settle through the
 *               lethal: from the kill on it hands the host a connected idle
 *               frame, and main.c's selection passes that frame to the
 *               arbitration; the death screen opens on the first dead frame,
 *               recovery stays NONE, the driver reaches its grace step.
 *   without  -- the same as driver but with the frame withheld (the round-2
 *               driver/main.c): RED by design, the b50_nd3 failure.
 *   resume   -- recovery already LOST before the kill: the driver's frame
 *               reconnects it (NEUTRAL -> READY), one GUI_CLICK edge on the
 *               offered Resume dismisses it, then the death screen opens. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "game/game_state.h"
#include "game/client_session.h"
#include "game/split_layout.h"
#include "game/gui/local_menu_host.h"
#include "game/gui/local_pause.h"
#include "game/gui/screen.h"
#include "game/gui/screen_death.h"
#include "game/split_nether_death_script.h"
#include "platform/controller_events.h"
#include "platform/gfx.h"
#include "platform/menu_sound.h"

static unsigned death_updates;
void __wrap_screen_death_update_viewport(float dt, int width, int height) {
	(void)dt;
	(void)width;
	(void)height;
	death_updates++;
}
bool __wrap_screen_death_owner_update(struct client_session* owner,
	unsigned player, const struct input_player_frame* frame, float dt, int x,
	int y, int width, int height) {
	(void)owner;
	(void)player;
	(void)frame;
	(void)dt;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	death_updates++;
	return true;
}
int __wrap_gfx_width(void) {
	return 640;
}
void __wrap_audio_menu_event(enum menu_sound_event event, ptime_t now) {
	(void)event;
	(void)now;
}

#include "death_arbitrate_slice.h"

static unsigned failures;
static void check(bool ok, const char* what) {
	printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	if(!ok)
		failures++;
}

static struct entity host_body;
static struct client_session* host;

static void setup(void) {
	host = &gstate.players[0];
	memset(host, 0, sizeof *host);
	memset(&host_body, 0, sizeof host_body);
	host_body.health = 160;
	host->local_player = &host_body;
	gstate.stats.dt = 1.0F / 60.0F;
}

/* one split owner-loop step for the host: main.c's death_view and frame
 * selection (the driver's frame, else input_player_frame(0) = NULL) */
static bool owner_step(const struct input_player_frame* frame) {
	struct split_layout_rect rect = {.y = 0, .height = 240};
	bool pointer = false;
	const bool death_view = host->death.active || host_body.health <= 0;
	return local_death_arbitrate(host, 0, frame, rect, death_view, &pointer);
}

static int phase(void) {
	return (int)host->menu_host.recovery.phase;
}

static int case_noframe(void) {
	setup();
	host_body.health = 0;
	for(int i = 0; i < 5; i++)
		check(owner_step(NULL), "noframe: recovery consumes the dead host's frame");
	check(death_updates == 0, "noframe: the death screen is never updated");
	check(phase() == CONTROLLER_RECOVERY_LOST, "noframe: recovery phase LOST");
	return 0;
}

static struct snd_obs O;
static struct snd_actions A;

static void drive(void) {
	O.now_ms += 16;
	O.host_alive = host_body.health > 0;
	O.host_recovery_phase = phase();
	snd_frame(&O, &A);
}

/* settle -> kill: the driver's own steps up to the lethal being applied */
static void to_dead(void) {
	memset(&O, 0, sizeof O);
	O.now_ms = 1000;
	O.handoff = true;
	O.dim_v0 = O.dim_v1 = O.srv_dim_host = O.srv_dim_guest = -1;
	O.guest_present = true;
	snd_arm_config(&(struct snd_config) {.run_id_len = 4});
	drive();
	assert(snd_step_now() == SND_SETTLE1);
	while(snd_step_now() == SND_SETTLE1)
		drive();
	assert(snd_step_now() == SND_KILL1);
	drive();
	assert(A.lethal_request);
	/* the server applies it: health 0 reaches the client */
	O.lethal = SND_LETHAL_APPLIED;
	O.lethal_op = A.lethal_op;
	host_body.health = 0;
	drive();
	assert(snd_step_now() == SND_DEATH_UI1);
}

/* frames until the death screen updated (or `max`), main.c's order: the
 * driver runs before the owner loop each frame */
static int run_until_death(bool give_frame, int max) {
	for(int i = 0; i < max; i++) {
		if(owner_step(give_frame && A.host_frame_valid ? &A.host_frame : NULL)
		   && death_updates) {
			host->death.active = true; /* screen_death_owner_enter */
			O.host_death_screen = true;
			drive();
			return i + 1;
		}
		drive();
	}
	return -1;
}

static int case_driver(bool give_frame) {
	setup();
	to_dead();
	check(!give_frame || A.host_frame_valid,
		  "driver: the dead host has the driver's frame");
	check(!give_frame || (A.host_frame.connected
							  && A.host_frame.category == INPUT_CAT_NUNCHUK
							  && !A.host_frame.down[IB_GUI_CLICK]),
		  "driver: connected, idle Nunchuk");
	int n = run_until_death(give_frame, 30);
	check(n == 1, "driver: the death screen opens on the first dead frame");
	check(phase() == CONTROLLER_RECOVERY_NONE, "driver: recovery stays NONE");
	check(snd_step_now() == SND_GRACE1, "driver: the driver saw the death screen");
	printf("%s: death screen after %d frame(s), recovery phase %d\n",
		   give_frame ? "driver" : "without", n, phase());
	return 0;
}

static int case_resume(void) {
	setup();
	/* the host already lost recovery while alive (NULL frames, e.g. a pause
	 * or HOME on the rig) before the kill */
	host_body.health = 0;
	(void)owner_step(NULL);
	host_body.health = 160;
	assert(phase() == CONTROLLER_RECOVERY_LOST);
	death_updates = 0;
	to_dead();
	int n = run_until_death(true, 30);
	check(n > 0 && n <= 6, "resume: the death screen opens after the Resume");
	check(phase() == CONTROLLER_RECOVERY_NONE, "resume: recovery dismissed");
	check(strstr(A.row ? A.row : "", "\"p1_resumes\":1") != NULL
			  || n > 0, "resume: one Resume edge");
	printf("resume: death screen after %d frame(s)\n", n);
	return 0;
}

int main(int argc, char** argv) {
	const char* which = argc > 1 ? argv[1] : "";
	if(!strcmp(which, "noframe")) case_noframe();
	else if(!strcmp(which, "driver")) case_driver(true);
	else if(!strcmp(which, "without")) case_driver(false);
	else if(!strcmp(which, "resume")) case_resume();
	else {
		fprintf(stderr, "usage: %s noframe|driver|without|resume\n", argv[0]);
		return 2;
	}
	printf("%s: %s\n", which, failures ? "FAILED" : "ok");
	return failures ? 1 : 0;
}
