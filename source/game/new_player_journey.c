/* Copyright (c) 2026 CaveWii_v2 contributors. No IO or engine mutations. */
#include "new_player_journey.h"
#include <string.h>
struct npj_state new_player_journey;
unsigned npj_dupe_request, npj_dupe_status;
unsigned npj_dupe_id, npj_dupe_count, npj_dupe_results, npj_dupe_uses;
const char* npj_dupe_failure;

void npj_init(struct npj_state* s, bool armed, struct npj_options options) {
	memset(s, 0, sizeof *s);
	s->armed = armed;
	s->options = options;
}
static void enter(struct npj_state* s, const struct npj_obs* o,
	enum npj_phase phase, const char* step, const char* reason) {
	s->phase = phase;
	s->phase_ms = o->ms;
	s->out.step = step;
	s->out.reason = reason;
	s->out.ok = phase != NPJ_FAIL;
	if(phase == NPJ_FAIL) s->failure = reason;
}
static void tap(struct npj_state* s, const struct npj_obs* o, enum npj_button b) {
	/* Each tap has neutral frames, including between navigation and activation. */
	if(b && (!s->last_press_ms || o->ms - s->last_press_ms >= 350)) {
		s->out.button = b;
		s->last_press_ms = o->ms ? o->ms : 1;
	}
}
void npj_tick(struct npj_state* s, const struct npj_obs* o) {
	memset(&s->out, 0, sizeof s->out);
	if(!s->armed || s->phase >= NPJ_DONE) return;
	if(o->recovery_notice) s->recovery_seen = true;
	if((s->options.jar != NPJ_JAR_PRESENT && s->options.jar != NPJ_JAR_ABSENT)
		|| (s->options.cancel_at >= 0 && s->options.jar != NPJ_JAR_PRESENT)) {
		enter(s, o, NPJ_FAIL, "boot_title", "invalid_jar_expectation");
		return;
	}
	if(o->power_ready && s->phase != NPJ_POWER) {
		enter(s, o, NPJ_FAIL, "power_quit", "power_ready_before_journey_done");
		return;
	}
	uint32_t age = o->ms - s->phase_ms;
	uint32_t cap = s->phase == NPJ_IMPORT ? 600000u
		: s->phase == NPJ_APPLY ? 300000u
		: s->phase == NPJ_PLAY ? 301000u : 120000u;
	if(age > cap || o->ms > 1800000u) {
		static const char* steps[] = {"boot_title", "open_texture_packs", "import_terminal",
			"apply_pack", "open_world", "play", "play", "play", "play",
			"save_quit", "save_quit", "reload", "reload", "power_quit"};
		enter(s, o, NPJ_FAIL, s->phase == NPJ_CHECKS ? "rig_checks" : steps[s->phase], "phase_deadline");
		return;
	}
	if(s->phase >= NPJ_PLAY && s->phase <= NPJ_SETTLE
		&& o->ms - s->play_ms > (uint32_t)s->options.play_seconds * 1000u + 1000u) {
		enter(s, o, NPJ_FAIL, "play", "play_window_expired");
		return;
	}
	switch(s->phase) {
	case NPJ_TITLE:
		if(o->unexpected_screen) enter(s, o, NPJ_FAIL, "boot_title", o->unexpected_screen);
		else if(o->screen == NPJ_TITLE_SCREEN && o->title_ready)
			enter(s, o, NPJ_PACKS, "boot_title", "title_reached");
		else if(o->screen == NPJ_CREDITS_SCREEN) tap(s, o, NPJ_CLICK);
		else if(o->screen != NPJ_TITLE_SCREEN)
			enter(s, o, NPJ_FAIL, "boot_title", "unexpected_screen");
		break;
	case NPJ_PACKS:
		if(o->screen == NPJ_PACKS_SCREEN)
			enter(s, o, NPJ_IMPORT, "open_texture_packs", "packs_reached");
		else if(o->title_ready) tap(s, o, o->title_button);
		break;
	case NPJ_IMPORT:
		if(s->no_jar) {
			enter(s, o, NPJ_APPLY, "import_terminal", "no_jar_message");
		} else if(o->screen == NPJ_PACKS_SCREEN && !s->imported) {
			if(s->options.jar == NPJ_JAR_ABSENT && o->import_available) {
				enter(s, o, NPJ_FAIL, "start_import", "unexpected_import_row");
			} else if(!o->import_available && s->options.jar == NPJ_JAR_PRESENT) {
				enter(s, o, NPJ_FAIL, "start_import", "required_import_row_missing");
			} else if(s->options.jar == NPJ_JAR_ABSENT && o->no_jar_message) {
				s->no_jar = true;
				s->out.step = "start_import";
				s->out.reason = "no_jar_message_observed";
				s->out.ok = true;
			} else if(s->options.jar == NPJ_JAR_PRESENT)
				/* r20 packs (DESIGN-BUILD 11-22): Import is the left button
				 * UNDER the list. DOWN past the last pack reaches it, and the
				 * button row clamps, so further DOWNs stay on it; UP can
				 * never reach it. */
				tap(s, o, o->import_focused ? NPJ_CLICK : NPJ_DOWN);
		} else if(o->screen == NPJ_IMPORT_SCREEN) {
			if(s->options.jar != NPJ_JAR_PRESENT) {
				enter(s, o, NPJ_FAIL, "start_import", "unexpected_import_screen");
				break;
			}
			if(!s->imported) {
				s->imported = true; /* UI entry, not a successful import. */
				s->out.step = "start_import";
				s->out.reason = "progress_screen";
				s->out.ok = true;
				break; /* preserve the start marker even if already terminal */
			}
			if(o->import_state == NPJ_IMPORT_FAILED) {
				enter(s, o, NPJ_FAIL, "import_terminal", "import_failed");
			} else if(o->import_state == NPJ_IMPORT_DONE
				|| o->import_state == NPJ_IMPORT_CANCELLED) {
				bool cancelled = o->import_state == NPJ_IMPORT_CANCELLED;
				if(cancelled && !s->cancel_sent)
					enter(s, o, NPJ_FAIL, "import_terminal", "cancel_not_sent_by_driver");
				else if(cancelled != (s->options.cancel_at >= 0))
					enter(s, o, NPJ_FAIL, "import_terminal",
						cancelled ? "unexpected_cancel" : "cancel_threshold_missed");
				else enter(s, o, NPJ_APPLY, "import_terminal",
					cancelled ? "cancelled" : "success");
			} else if(!s->cancel_sent && s->options.cancel_at >= 0
				&& o->percent >= s->options.cancel_at) {
				tap(s, o, NPJ_CLICK);
				if(s->out.button) {
					s->cancel_sent = true;
					s->out.cancel_dispatched = true;
				}
			}
		}
		break;
	case NPJ_APPLY:
		if(o->backdrop_failed) {
			enter(s, o, NPJ_FAIL, "apply_pack", "backdrop_failed");
		} else if(o->screen == NPJ_IMPORT_SCREEN) tap(s, o, NPJ_CLICK);
		else if(o->screen == NPJ_PACKS_SCREEN && !o->busy && age >= 1000u) {
			bool skipped = s->no_jar || s->cancel_sent;
			if(!skipped && !o->applied)
				enter(s, o, NPJ_FAIL, "apply_pack", "imported_pack_not_applied");
			else {
				s->apply_checked = true;
				/* The pack screen queues the bake for the title. Close through
				 * normal input before waiting for its readiness below. */
				tap(s, o, NPJ_CLOSE);
			}
		} else if(o->screen == NPJ_TITLE_SCREEN && s->apply_checked
			&& o->backdrop_ready) {
			enter(s, o, NPJ_WORLD, "apply_pack", s->no_jar || s->cancel_sent
				? "active_pack_retained" : "imported_pack_and_backdrop_ready");
		}
		break;
	case NPJ_WORLD:
		if(o->world_failure) enter(s, o, NPJ_FAIL, "open_world", o->world_failure);
		else if(o->loaded && o->screen == NPJ_GAME_SCREEN) {
			s->play_ms = o->ms;
			enter(s, o, (s->options.dupe_check || s->options.expect_recovery)
				? NPJ_CHECKS : NPJ_PLAY, "open_world", "world_loaded");
		} else if(o->screen == NPJ_PACKS_SCREEN) tap(s, o, NPJ_CLOSE);
		else if(o->title_ready) tap(s, o, o->title_button);
		else if(o->screen == NPJ_CREATE_SCREEN) {
			if(s->options.open_world && s->options.open_world[0]) {
				enter(s, o, NPJ_FAIL, "open_world", "unexpected_create_screen");
				break;
			}
			/* The real form starts at Name. Its readiness observer requires
			 * Create focus; walk the normal rows before using the footer. */
			if(o->create_details) tap(s, o, NPJ_CLOSE);
			else if(!o->create_editing)
				tap(s, o, o->world_button ? o->world_button : NPJ_DOWN);
		}
		else tap(s, o, o->world_button);
		break;
	case NPJ_CHECKS:
		if(!o->loaded || o->screen != NPJ_GAME_SCREEN || o->checks_failed) {
			enter(s, o, NPJ_FAIL, "rig_checks", o->checks_reason
				? o->checks_reason : "fixture_or_recovery_failed");
			break;
		}
		if(s->options.expect_recovery && (!s->recovery_seen || !o->recovery_bytes)) break;
		if(s->options.dupe_check && !o->dupe_ready) { s->out.dupe_request = true; break; }
		if(s->options.dupe_check && (o->dupe_id || o->dupe_count
			|| o->dupe_results != 1 || o->dupe_uses != 2)) {
			enter(s, o, NPJ_FAIL, "rig_checks", "dupe_slot_or_result_mismatch");
			break;
		}
		s->play_ms = o->ms;
		enter(s, o, NPJ_PLAY, "rig_checks", "fixture_and_recovery_verified");
		break;
	case NPJ_PLAY:
		if(!o->loaded || o->screen != NPJ_GAME_SCREEN)
			enter(s, o, NPJ_FAIL, "play", "gameplay_interrupted");
		/* Reserve forty seconds inside the play window for dig/place/settle. */
		else if(o->ms - s->play_ms >= (uint32_t)(s->options.play_seconds - 40) * 1000u)
			enter(s, o, NPJ_DIG, NULL, NULL);
		else s->out.walk = true;
		break;
	case NPJ_DIG:
		if(!o->loaded || o->screen != NPJ_GAME_SCREEN) {
			enter(s, o, NPJ_FAIL, "play", "gameplay_interrupted"); break;
		}
		s->out.aim = true;
		if(o->broken) enter(s, o, NPJ_PLACE, NULL, NULL);
		else if(age >= 15000u) enter(s, o, NPJ_FAIL, "play", "no_block_broken");
		else if(age >= 1000u) s->out.dig = true;
		break;
	case NPJ_PLACE:
		if(!o->loaded || o->screen != NPJ_GAME_SCREEN) {
			enter(s, o, NPJ_FAIL, "play", "gameplay_interrupted"); break;
		}
		s->out.aim = true;
		if(o->placed) enter(s, o, NPJ_SETTLE, NULL, NULL);
		else if(age >= 20000u) enter(s, o, NPJ_FAIL, "play", "no_block_placed");
		else s->out.place = true;
		break;
	case NPJ_SETTLE:
		if(age >= 3000u && o->ms - s->play_ms >= (uint32_t)s->options.play_seconds * 1000u) {
			s->out.snapshot = true;
			enter(s, o, NPJ_PAUSE, "play", "walk_break_place_observed");
		}
		break;
	case NPJ_PAUSE:
		if(s->quit_sent && !o->loaded && o->title_ready)
			enter(s, o, NPJ_REOPEN, "save_quit", "saved_at_title");
		else if(o->exit_pending && s->quit_sent) enter(s, o, NPJ_SAVING, NULL, NULL);
		else if(o->screen == NPJ_GAME_SCREEN) tap(s, o, NPJ_HOME);
		else if(o->screen == NPJ_PAUSE_SCREEN) {
			tap(s, o, o->exit_focused ? NPJ_CLICK : NPJ_DOWN);
			if(s->out.button == NPJ_CLICK) s->quit_sent = true;
		}
		break;
	case NPJ_SAVING:
		if(!o->loaded && o->title_ready)
			enter(s, o, NPJ_REOPEN, "save_quit", "saved_at_title");
		break;
	case NPJ_REOPEN:
		if(o->world_failure) enter(s, o, NPJ_FAIL, "reload", o->world_failure);
		else if(o->loaded && o->screen == NPJ_GAME_SCREEN)
			enter(s, o, NPJ_VERIFY, NULL, NULL);
		else if(o->title_ready) tap(s, o, o->title_button);
		else tap(s, o, o->world_button);
		break;
	case NPJ_VERIFY:
		if(o->verify_failed) enter(s, o, NPJ_FAIL, "reload", "persistence_diff");
		else if(o->verified) enter(s, o, s->options.power_quit ? NPJ_POWER : NPJ_DONE,
			"reload", "position_and_placed_block_survived");
		break;
	case NPJ_POWER:
		if(o->power_ready) enter(s, o, NPJ_DONE, "power_quit", "shutdown_ready");
		else if(age >= 35000u) enter(s, o, NPJ_FAIL, "power_quit", "shutdown_not_ready");
		else if(!s->power_sent) {
			s->out.power_request = true;
			s->power_sent = true;
		}
		break;
	default: break;
	}
}
