/*
	CAVEWII_AGENT bridge ACT-half regression test.

	Drives agent_input's parser + frame-latch directly (no thread, no stdin) and asserts
	the exact edge semantics the engine relies on:
	  - HOLD buttons (FORWARD/MINE) -> input_held level + a single rising edge on press;
	  - PULSE buttons (PLACE) -> exactly one input_pressed rising edge per command, with
	    a release frame between queued pulses so N commands == N distinct presses (the
	    must-fix: forcing a hold never re-fires an input_pressed-gated place);
	  - non-owned buttons fall through (hooks return false);
	  - absolute LOOK maps degrees -> radians on the authored axes only.

	Arms the bridge via the CAVEWII_AGENT env (set before the first armed check) so the
	real arming path is exercised, not a test back door.
*/

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>

#include "game/agent_input.h"
#include "game/gui/chat_composer_model.h"
#include "platform/input.h"
#include "graphics/menu_focus.h"

/* UI10-DRV: this standalone test does not link input.c; record the pointer
 * script the bridge installs, and model PC input_pointer's order (the
 * script first, then the GLFW cursor, valid whenever it is in the window). */
static input_pointer_script_fn g_pointer_script;
static unsigned g_pointer_sets;
void input_pointer_set_script(input_pointer_script_fn script) {
	g_pointer_script = script;
	g_pointer_sets++;
}
static bool pc_pointer_valid(bool cursor_in_window) {
	float x = 1.0f, y = 1.0f, a = 1.0f;
	bool available = true;
	if(g_pointer_script && g_pointer_script(&x, &y, &a, &available))
		return available;
	return cursor_in_window;
}

/* The pause screen's call order (screen_pause_update) under card 10's
 * settled-pointer rule. Rows 0 Back to game .. 3 Save and quit / Leave. */
struct pause_model {
	struct gutil_settle settle;
	int focus;
	bool acted;
};
static void pause_model_frame(struct pause_model* p, bool valid, int hovered,
							  bool down, bool click) {
	bool lost = gutil_settle_lost(&p->settle, valid);
	down = down && !lost;
	if(down)
		p->focus = (p->focus + 1) % 4;
	int focus = p->focus;
	int target = gutil_settled_activate(&p->settle, valid,
		valid ? hovered : -1, &focus, click && !down, click, 0, 0u);
	p->focus = focus;
	if(target == 3)
		p->acted = true;
}
static bool menu_pressed(enum input_button b) {
	bool v = false;
	return agent_input_pressed(b, &v) && v;
}
/* The agent's pause -> Save and quit / Leave walk: HOME, three GUI_DOWN
 * taps, GUI_CLICK, one command per frame, with the cursor in the window
 * resting on row `hover` (-1 = blank). True iff row 3 acted. */
static bool agent_pause_walk(int hover) {
	static const char* const script[] = {
		"HOME=1", "", "GUI_DOWN=1", "GUI_DOWN=0", "GUI_DOWN=1", "GUI_DOWN=0",
		"GUI_DOWN=1", "GUI_DOWN=0", "", "GUI_CLICK=1", "", ""};
	struct pause_model pm = {.focus = 0};
	bool paused = false;
	for(unsigned k = 0; k < sizeof script / sizeof *script; k++) {
		if(script[k][0])
			agent_input_feed_line(script[k]);
		agent_input_poll();
		if(paused)
			pause_model_frame(&pm, pc_pointer_valid(true), hover,
							  menu_pressed(IB_GUI_DOWN),
							  menu_pressed(IB_GUI_CLICK));
		if(menu_pressed(IB_HOME))
			paused = true;
	}
	agent_input_feed_line("RESET");
	agent_input_poll();
	return pm.acted;
}

static bool held(enum input_button b) {
	bool v = false;
	bool owned = agent_input_held(b, &v);
	assert(owned); // every button queried here is agent-owned
	return v;
}

static bool pressed(enum input_button b) {
	bool v = false;
	bool owned = agent_input_pressed(b, &v);
	assert(owned);
	return v;
}

static bool released(enum input_button b) {
	bool v = false;
	bool owned = agent_input_released(b, &v);
	assert(owned);
	return v;
}

int main(void) {
	// Arm BEFORE the first armed check (cached on first read).
	static char env[] = "CAVEWII_AGENT=1";
	putenv(env);
	assert(agent_input_armed());

	// ---- HOLD button: FORWARD ----
	agent_input_feed_line("FORWARD=1");
	agent_input_poll();
	assert(held(IB_FORWARD));
	assert(pressed(IB_FORWARD));   // rising edge on the first latched frame
	assert(!released(IB_FORWARD));

	agent_input_poll();            // still held, no new edge
	assert(held(IB_FORWARD));
	assert(!pressed(IB_FORWARD));
	assert(!released(IB_FORWARD));

	agent_input_feed_line("FORWARD=0");
	agent_input_poll();
	assert(!held(IB_FORWARD));
	assert(released(IB_FORWARD));   // falling edge exactly once
	agent_input_poll();
	assert(!released(IB_FORWARD));

	// ---- HOLD button: MINE (== left click held, IB_ACTION1) ----
	agent_input_feed_line("MINE=1");
	agent_input_poll();
	assert(held(IB_ACTION1));
	assert(pressed(IB_ACTION1));    // one rising edge (the left-click entity hit)
	agent_input_poll();
	assert(held(IB_ACTION1));       // stays held -> the dig loop keeps breaking
	assert(!pressed(IB_ACTION1));
	agent_input_feed_line("MINE=0");
	agent_input_poll();
	assert(!held(IB_ACTION1));
	assert(released(IB_ACTION1));

	// ---- PULSE button: PLACE (IB_ACTION2) -> one press, idempotent within the frame ----
	agent_input_feed_line("PLACE=1");
	agent_input_poll();
	assert(pressed(IB_ACTION2));
	assert(pressed(IB_ACTION2));    // idempotent: same value no matter how many reads
	assert(held(IB_ACTION2));       // a pulse is momentarily down for its one press frame
	agent_input_poll();
	assert(!pressed(IB_ACTION2));   // exactly one frame of press
	assert(!held(IB_ACTION2));      // back up the very next frame
	assert(released(IB_ACTION2));

	// ---- two queued PLACE pulses -> two DISTINCT presses (release frame between) ----
	agent_input_feed_line("PLACE=1 PLACE=1"); // multiple commands on one line
	agent_input_poll();
	assert(pressed(IB_ACTION2));     // press #1
	agent_input_poll();
	assert(!pressed(IB_ACTION2));    // forced release so the next can re-edge
	agent_input_poll();
	assert(pressed(IB_ACTION2));     // press #2
	agent_input_poll();
	assert(!pressed(IB_ACTION2));

	// PLACE=0 is a no-op for a pulse button (no phantom press queued).
	agent_input_feed_line("PLACE=0");
	agent_input_poll();
	assert(!pressed(IB_ACTION2));

	// ---- non-owned button falls through (hook returns false) ----
	{
		bool v = false;
		assert(!agent_input_held(IB_HOME, &v));
		assert(!agent_input_pressed(IB_HOME, &v));
		assert(!agent_input_pressed(IB_DEBUG_OVERLAY, &v));
	}

	// ---- absolute LOOK: degrees in -> radians out, only authored axes touched ----
	{
		float rx = 1.0f, ry = 2.0f;
		assert(!agent_input_apply_look(&rx, &ry)); // nothing authored yet
		assert(rx == 1.0f && ry == 2.0f);

		agent_input_feed_line("YAW=90");
		assert(agent_input_apply_look(&rx, &ry));   // yaw authored
		assert(fabsf(rx - (float)(M_PI / 2.0)) < 1e-4f);
		assert(ry == 2.0f);                          // pitch axis untouched

		agent_input_feed_line("PITCH=45");
		rx = ry = 0.0f;
		assert(agent_input_apply_look(&rx, &ry));
		assert(fabsf(rx - (float)(M_PI / 2.0)) < 1e-4f);
		assert(fabsf(ry - (float)(M_PI / 4.0)) < 1e-4f);
	}

	// ---- RESET clears held levels and pending pulses ----
	agent_input_feed_line("FORWARD=1 PLACE=1");
	agent_input_feed_line("RESET");
	agent_input_poll();
	assert(!held(IB_FORWARD));
	assert(!pressed(IB_ACTION2));

	// ---- MENU buttons (2026-09-17): owned ONLY once a command has named them ----
	agent_input_feed_line("RESET");
	agent_input_poll();
	{
		bool v = true;
		// Never commanded: NOT owned, so native menu input stays in charge.
		assert(!agent_input_pressed(IB_CHAT, &v));
		assert(!agent_input_held(IB_GUI_UP, &v));
		assert(!agent_input_pressed(IB_GUI_CLICK, &v));
	}
	/* B1b: an armed rig that has only walked the player has NOT claimed the
	 * menu surface, so the chat composer keeps ordinary PC text entry. */
	assert(!agent_input_menu_claimed());
	/* The composer cannot call into this app-only file (it compiles into the
	 * core pool without CAVEWII_AGENT_BRIDGE), so the bridge WRITES a
	 * core-owned flag instead. Unclaimed, nothing has written it. */
	assert(!chat_controller_mode_requested());
	agent_input_feed_line("CHAT=1");  // PULSE: exactly one pressed frame
	agent_input_poll();
	assert(pressed(IB_CHAT));
	/* ... and now it has, so the composer may enter controller mode. */
	assert(agent_input_menu_claimed());
	assert(chat_controller_mode_requested()
		   && "claiming a menu button must request the controller mode");
	agent_input_poll();
	assert(!held(IB_CHAT) && !pressed(IB_CHAT));
	agent_input_feed_line("GUI_UP=1"); // LEVEL: held until released (key-repeat)
	agent_input_poll();
	assert(pressed(IB_GUI_UP) && held(IB_GUI_UP));
	agent_input_poll();
	assert(held(IB_GUI_UP) && !pressed(IB_GUI_UP));
	agent_input_feed_line("GUI_UP=0");
	agent_input_poll();
	assert(released(IB_GUI_UP) && !held(IB_GUI_UP));
	agent_input_feed_line("GUI_CLICK=1 GUI_SEND=1 GUI_BACK=1 GUI_PAGE=1 GUI_PREVIOUS=1 HOME=1");
	agent_input_poll();
	assert(pressed(IB_GUI_CLICK) && pressed(IB_GUI_QUICK_MOVE)
		   && pressed(IB_GUI_CLICK_ALT) && pressed(IB_GUI_PAGE)
		   && pressed(IB_GUI_PREVIOUS) && pressed(IB_HOME));
	{
		bool v = true;
		// A menu button nobody named is still native, even now.
		assert(!agent_input_held(IB_GUI_DOWN, &v));
		// RESET hands every menu button back to native input.
		agent_input_feed_line("RESET");
		agent_input_poll();
		assert(!agent_input_pressed(IB_CHAT, &v));
		assert(agent_input_held(IB_FORWARD, &v) && !v); // gameplay stays owned
		/* B1b mode EXIT: with the menu surface released the composer goes back
		 * to ordinary PC text entry on its next open. */
		assert(!agent_input_menu_claimed());
		assert(!chat_controller_mode_requested()
			   && "RESET must withdraw the controller-mode request");
	}

	/* ---- UI10-DRV (card 10 merge gate H1): the menu-driving window answers
	 * "no pointer", so the agent's D-pad + Select act under the settled-
	 * pointer rule even with the GLFW cursor inside the window. ---- */
	assert(!agent_input_menu_claimed());
	assert(g_pointer_script == NULL); /* RESET removed it */
	{
		unsigned sets = g_pointer_sets;
		agent_input_feed_line("FORWARD=1"); /* gameplay only: seam untouched */
		agent_input_poll();
		agent_input_feed_line("FORWARD=0");
		agent_input_poll();
		assert(g_pointer_sets == sets && g_pointer_script == NULL);
		agent_input_feed_line("HOME=1");
		agent_input_poll(); /* first claimed frame installs the script */
		assert(g_pointer_script != NULL && g_pointer_sets == sets + 1);
		float x = 5.0f, y = 5.0f, a = 5.0f;
		bool available = true;
		assert(g_pointer_script(&x, &y, &a, &available) && !available);
		agent_input_poll(); /* steady: no re-install per frame */
		assert(g_pointer_sets == sets + 1);
		agent_input_feed_line("RESET");
		agent_input_poll();
		assert(g_pointer_script == NULL && g_pointer_sets == sets + 2);
		/* Directly: not claimed -> the native pointer path. */
		assert(!agent_input_pointer_script(&x, &y, &a, &available));
	}
	/* The walk acts with the cursor on blank space or on another row. */
	assert(agent_pause_walk(-1));
	assert(agent_pause_walk(1));
	/* The dependency: the same walk with the seam ignored does not act. */
	{
		struct pause_model pm = {.focus = 3};
		/* settled on blank: Select acts on nothing */
		pause_model_frame(&pm, true, -1, false, false);
		pause_model_frame(&pm, true, -1, false, true);
		assert(!pm.acted);
		/* settled on row 1 with the highlight on 3: Select only moves it */
		pm = (struct pause_model) {.focus = 3};
		pause_model_frame(&pm, true, 1, false, false);
		pause_model_frame(&pm, true, 1, false, true);
		assert(!pm.acted && pm.focus == 1);
		/* pointer off screen: the same Select acts */
		pm = (struct pause_model) {.focus = 3};
		pause_model_frame(&pm, false, -1, false, false);
		pause_model_frame(&pm, false, -1, false, true);
		assert(pm.acted);
	}

	/* ---- UI10-DRV r2 P2 (Sol R-UI10DRV): the claim is a per-frame snapshot.
	 * A command landing between the frame latch and the frame's readers
	 * changes neither the press ownership nor the pointer answer until the
	 * next poll, so both always agree for the frame. Single-threaded, so the
	 * race window is hit deterministically by feeding between poll and read. */
	agent_input_feed_line("RESET");
	agent_input_poll();
	assert(g_pointer_script == NULL && !agent_input_menu_claimed());
	{
		bool v = true;
		agent_input_feed_line("GUI_CLICK=1"); /* first claim lands mid-frame */
		assert(!agent_input_menu_claimed());
		assert(!agent_input_pressed(IB_GUI_CLICK, &v)); /* native this frame */
		assert(pc_pointer_valid(true));					 /* ... and so is the pointer */
		agent_input_poll();								 /* next frame: both switch */
		assert(agent_input_menu_claimed());
		assert(agent_input_pressed(IB_GUI_CLICK, &v) && v);
		assert(!pc_pointer_valid(true));
		agent_input_feed_line("RESET"); /* RESET lands mid-frame */
		assert(agent_input_menu_claimed());
		assert(agent_input_pressed(IB_GUI_CLICK, &v) && v); /* still the agent's */
		assert(!pc_pointer_valid(true));					/* still no pointer */
		float x, y, a;
		bool available = true;
		assert(agent_input_pointer_script(&x, &y, &a, &available) && !available);
		agent_input_poll(); /* next frame: both handed back together */
		assert(!agent_input_menu_claimed());
		assert(!agent_input_pressed(IB_GUI_CLICK, &v));
		assert(pc_pointer_valid(true) && g_pointer_script == NULL);
	}

	/* ---- UI10-DRV r2 P1 (Sol R-UI10DRV): the "no pointer" window ends with
	 * the MENU ROUTE, not only on RESET. Pause opened and closed by the agent,
	 * then a container opened from play: the real mouse works there with no
	 * RESET in between. ---- */
	{
		bool v = false;
		agent_input_note_ingame(true);
		agent_input_feed_line("HOME=1"); /* in play: the route opens */
		agent_input_poll();
		assert(agent_input_pressed(IB_HOME, &v) && v);
		assert(!pc_pointer_valid(true));
		agent_input_note_ingame(false); /* the pause screen is up */
		agent_input_poll();
		assert(!pc_pointer_valid(true));
		agent_input_poll(); /* idle frames in the pause keep the route */
		assert(!pc_pointer_valid(true));
		agent_input_feed_line("GUI_CLICK=1"); /* Back to game */
		agent_input_poll();
		assert(agent_input_pressed(IB_GUI_CLICK, &v) && v);
		assert(!pc_pointer_valid(true)); /* the click frame is still the route's */
		agent_input_note_ingame(true);	 /* the pause closed */
		agent_input_poll();
		assert(g_pointer_script == NULL && pc_pointer_valid(true));
		assert(agent_input_menu_claimed()); /* buttons stay claimed: no RESET */
		/* a container opened from play (OPEN_INVENTORY is a gameplay button) */
		agent_input_feed_line("OPEN_INVENTORY=1");
		agent_input_poll();
		agent_input_note_ingame(false); /* the chest / inventory screen */
		for(int k = 0; k < 4; k++) {
			agent_input_poll();
			assert(g_pointer_script == NULL);
			assert(pc_pointer_valid(true)); /* the container mouse check works */
		}
		agent_input_note_ingame(true);
		agent_input_poll();
	}

	/* ---- UI10-DRV r3 (Sol R-UI10DRVb): a RELEASE is not a menu command.
	 * GUI_DOWN=0 / GUI_CLICK=0 landing after the Resume click but before the
	 * first gameplay poll must not reopen the route, or the container opened
	 * next would have no mouse pointer. ---- */
	{
		bool v = false;
		agent_input_note_ingame(true);
		agent_input_feed_line("HOME=1"); /* in play: the route opens */
		agent_input_poll();
		assert(!pc_pointer_valid(true));
		agent_input_note_ingame(false); /* the pause screen is up */
		agent_input_feed_line("GUI_DOWN=1");
		agent_input_poll();
		agent_input_feed_line("GUI_CLICK=1"); /* Resume */
		agent_input_poll();
		assert(agent_input_pressed(IB_GUI_CLICK, &v) && v);
		assert(!pc_pointer_valid(true));
		/* releases arrive before the first gameplay poll */
		agent_input_feed_line("GUI_DOWN=0");
		agent_input_feed_line("GUI_CLICK=0");
		agent_input_note_ingame(true); /* the pause closed */
		agent_input_poll();
		assert(g_pointer_script == NULL && pc_pointer_valid(true));
		assert(!agent_input_pressed(IB_GUI_DOWN, &v) || !v);
		/* a container opened from play: the mouse pointer is available */
		agent_input_feed_line("OPEN_INVENTORY=1");
		agent_input_poll();
		agent_input_note_ingame(false);
		for(int k = 0; k < 4; k++) {
			agent_input_poll();
			assert(g_pointer_script == NULL);
			assert(pc_pointer_valid(true));
		}
		agent_input_note_ingame(true);
		agent_input_poll();
		/* a release alone in play never opens a route either */
		agent_input_feed_line("GUI_UP=0");
		agent_input_feed_line("GUI_PAGE=0");
		agent_input_poll();
		assert(g_pointer_script == NULL && pc_pointer_valid(true));
		/* ... while a real press still does */
		agent_input_feed_line("GUI_UP=1");
		agent_input_poll();
		assert(!pc_pointer_valid(true));
		agent_input_feed_line("RESET");
		agent_input_poll();
		assert(pc_pointer_valid(true) && g_pointer_script == NULL);
	}

	/* The rejoin route: pause -> Save and quit -> title -> Load -> Join ->
	 * connect -> world. The pointer stays "none" through every front-end
	 * screen, including idle frames between commands, and comes back the
	 * frame the world is in play again. */
	{
		static const char* const route[] = {
			"HOME=1", "GUI_DOWN=1", "GUI_DOWN=0", "GUI_CLICK=1", /* pause */
			"", "GUI_CLICK=1", "", "GUI_RIGHT=1", "GUI_RIGHT=0", /* title/Load */
			"GUI_CLICK=1", "", "", ""};							 /* Join, connect */
		agent_input_note_ingame(true);
		for(unsigned k = 0; k < sizeof route / sizeof *route; k++) {
			if(route[k][0])
				agent_input_feed_line(route[k]);
			agent_input_poll();
			assert(!pc_pointer_valid(true));
			agent_input_note_ingame(false); /* off play from the pause on */
		}
		agent_input_note_ingame(true); /* the rejoined world */
		agent_input_poll();
		assert(g_pointer_script == NULL && pc_pointer_valid(true));
	}
	/* A menu command while a non-play screen is up (no return to play yet)
	 * keeps the route open until play comes back. */
	{
		agent_input_note_ingame(false);
		agent_input_feed_line("GUI_UP=1");
		agent_input_poll();
		assert(!pc_pointer_valid(true));
		agent_input_feed_line("GUI_UP=0");
		agent_input_poll();
		assert(!pc_pointer_valid(true));
		agent_input_note_ingame(true);
		agent_input_poll();
		assert(pc_pointer_valid(true));
		/* RESET still ends everything */
		agent_input_feed_line("HOME=1");
		agent_input_poll();
		assert(!pc_pointer_valid(true));
		agent_input_feed_line("RESET");
		agent_input_poll();
		assert(pc_pointer_valid(true) && g_pointer_script == NULL);
	}

	return 0;
}
