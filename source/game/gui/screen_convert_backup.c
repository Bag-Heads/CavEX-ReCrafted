/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.

	CaveWii_v2 is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* ui-build-1026/T09: "Back up this world?" before a Minecraft Beta world is
 * loaded (and so converted by server_local's save-version chain). Approved
 * design: tmp/jobs/design-round-1026b/convert (Sol's dialog, Cancel focused;
 * Beta LoadingScreenRenderer bar while copying; Cancel-focused error).
 *
 * UI card 09 (2026-11-19, DESIGN-LOCK "Backup + convert old world"): the
 * light card of card 01 -- Astra's choice (bB-astra-convert.png: Back up &
 * convert / Convert only / Back in one row, Back focused), Fable's progress
 * and done cards (bB-fable-convert-{progress,done}.png: the world's row, the
 * stage over a bar, "Backup copy  Saved" and the real folder). Only layout,
 * focus and words changed; the copy/convert sequencing below is untouched.
 * "Cancel"/"Convert without backup" below now read "Back"/"Convert only".
 *
 * Three states:
 *   ASK      Back up & convert / Convert without backup / Cancel (Cancel
 *            first). Nothing is touched on disk until Back up is chosen, so
 *            Cancel never leaves an empty "(backup)" reservation.
 *   COPYING  one world_copy_step per frame (world_copy bounds the entries and
 *            bytes per step), real progress = copied_bytes / bytes.
 *            WAVE 2 (plan DESIGN-BUILD-1122 R2.6, AUDIT-A "Converting: no
 *            Cancel button and no hint row; approved has both"): while the
 *            card is checked and the backup is copied (Step 1) ONE Cancel
 *            button and the hint row Move / Select / Cancel are shown, as
 *            bB-fable-convert-progress.png. Cancel is world_copy_cancel: the
 *            copy removes its own unfinished tree in the same bounded steps
 *            (CLEANING, no answers), then the screen returns to the list.
 *            The original world is only ever READ by the copy. Step 2 (the
 *            conversion itself) still has no Cancel: the chain cannot be
 *            stopped half way.
 *   ERROR    "Couldn't back up world": Convert without backup / Cancel
 *            (Cancel first). A failed backup NEVER loads or converts on its
 *            own.
 *   CLEANING "Cleaning up..." after a failure: world_copy removes its temp
 *            tree in the same one-step-per-frame budget; only when it reports
 *            FAILED/CANCELLED is the object destroyed (nothing left to walk).
 *            No answers, not even Back, until then. A failed cleanup shows a
 *            truthful error with Cancel only.
 * ui-build-1026/T10: after a published backup (or Convert without backup)
 * the screen runs the T09a/T09b convert-only step (client_session_convert_*,
 * the unchanged migration chain on the server thread, no world entered):
 *   CONVERTING   "Converting world". The only measured fraction is the
 *                chain's read-only chunk survey (server_local_import_
 *                progress); every other stage has no denominator and shows
 *                an indeterminate bar, never a percent. No answers.
 *   DONE         SUCCEEDED: "World converted", Play world / Back to worlds.
 *   SAVE_PENDING its own receipt: the chain left a normalization for the
 *                first checkpoint, so it is NOT Done ("Finishes when you
 *                play"); Play world / Back to worlds.
 *   CONVERT_ERROR every other receipt (or a refused start): an honest
 *                error with Back to worlds only. may_have_changed=true is
 *                never worded "not changed".
 * The original backup folder is named in this text only when this flow
 * published it AND it still exists. Play runs the opener's unchanged load
 * of the ORIGINAL path exactly once; Back returns to the list (which
 * re-seats the remembered row). Nothing plays automatically. */

#include "../../util.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>

#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../item/items.h"
#include "../../network/server_interface.h"
#include "../../network/server_local.h"
#include "../../network/world_copy.h"
#include "../../platform/audio.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/input_glyph.h"
#include "../../platform/texture.h"
#include "../game_state.h"
#include "frontend_presentation.h"
#include "import_convert_notice.h"
#include "menu_header.h"
#include "screen.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/statvfs.h>
#endif

/* Appended states keep the T09 ordinals the tests pin. */
enum cb_state {
	CB_ASK,
	CB_VOLUME,
	CB_COPYING,
	CB_ERROR,
	CB_CLEANING,
	CB_CONVERTING,
	CB_DONE,
	CB_SAVE_PENDING,
	CB_CONVERT_ERROR,
};

/* ui-build-1026/T10 text (approved convert-done; the other result screens
 * reuse its language). */
#define CB_CONVERTING_TITLE "Converting world"
#define CB_DONE_TITLE "World converted"
#define CB_SAVE_PENDING_TITLE "Finishes when you play"
#define CB_CONVERT_ERROR_TITLE "Couldn't convert world"
#define CB_CONVERT_STOPPED_TITLE "Conversion stopped"
#define CB_BUTTON_PLAY "Play world"
#define CB_BUTTON_BACK "Back" /* UI card 09: bB-fable-convert-done.png */
#define CB_BUTTON_STOP "Cancel" /* wave 2: bB-fable-convert-progress.png */
#define CB_KEPT_TITLE "Backup saved" /* Cancel after the backup was published */
/* Wave 2: the world's icon in its row (bB-fable-convert-*.png info_row). */
#define CB_ICON 32
#define CB_ICON_PAD 6
#define CB_ICON_TEXT_GAP 8


/* Why the backup failed, as the error screen words it. */
enum cb_fail {
	CB_FAIL_NONE,
	CB_FAIL_VOLUME,	   /* free space / cluster size unreadable */
	CB_FAIL_NO_MEMORY, /* world_copy_survey_begin returned NULL */
	CB_FAIL_COPY,	   /* world_copy reported an error (cb_copy_error) */
	CB_FAIL_CLEANUP,   /* ... and then could not remove its own temp tree */
	/* Review r1 (Opus nb1): Cancel arrived after the backup was already
	 * published (complete folder, no marker). Not a failure: the backup is
	 * KEPT and the card says so; nothing was converted. */
	CB_FAIL_KEPT,
};

static enum cb_state cb_state = CB_ASK;
static enum cb_fail cb_fail = CB_FAIL_NONE;
static enum world_copy_error cb_copy_error = WORLD_COPY_OK;
static char cb_path[512];
static char cb_name[160];
static bool (*cb_proceed)(const char* path);
static struct world_copy* cb_copy;
static uint64_t cb_free_bytes;
static uint32_t cb_cluster_bytes;
static uint64_t cb_done_bytes, cb_total_bytes;
static bool cb_surveying;
/* Wave 2: the player pressed Cancel during Step 1; the copy is cleaning up
 * and the screen leaves for the list when cleanup reports its end. */
static bool cb_stop_requested;
/* Review r1 (Astra): there is NO time guard on Cancel. The press that chose
 * "Back up & convert" is one input EDGE, consumed by the frame that started
 * the backup (that update returns at once), so it can never also be a
 * Cancel; every later, fresh A / Back / Home is taken from the first working
 * frame on. Cancel is never drawn ready while it would be ignored.
 *
 * cb_recovery_clean: world_copy is removing an EARLIER abandoned backup it
 * found during its survey (state CLEANING with no error and no Cancel of
 * ours). The card says so, Cancel stays offered, and when the removal ends
 * the card goes back to the copy (review r1, Opus nb3: it used to stay on
 * "Cleaning up..." with no Cancel for the rest of the copy). */
static bool cb_recovery_clean;
/* The world-type icon on the world's row (creative = crafting table,
 * survival = cobblestone; the opener arms gstate.config_creative first). */
static bool cb_creative;
/* ui-build-1026/T16a: the volume facts this flow used, kept after the copy
 * object is released (read by screen_convert_backup_volume). */
static uint64_t cb_required_bytes;
static bool cb_volume_known;
/* T16a rig-only seams. Armed ONLY by main.c's hw_run world_copy_convert
 * block (screen_convert_backup_rig_arm_fault / _rig_interrupt); zero/false in
 * every other run, where each use below is a no-op branch. */
static int cb_rig_fault; /* 0 none, 1 low space, 2 write error */
static bool cb_rig_parked; /* interrupt: copy abandoned, no SD work */

/* ui-build-1026/T10: the convert-only receipt and the backup this flow
 * published (if any). */
static bool cb_backup_published;  /* world_copy reported DONE this flow */
static bool cb_backup_named;	  /* ... and the folder exists at the result */
static char cb_backup_path[WORLD_COPY_PATH_MAX];
/* CONVERT-BACKUP-GONE r3: world_copy's identity of the published backup. */
static bool cb_backup_fingerprinted;
static struct world_copy_fingerprint cb_backup_fingerprint;
static char cb_backup_folder[WORLD_COPY_PATH_MAX];
static bool cb_convert_admitted;
static enum svin_convert_outcome cb_convert_outcome = SVIN_CONVERT_PENDING;
static bool cb_convert_changed;
static unsigned cb_anim_frames; /* indeterminate bar motion only */
/* hw1028b: world_copy_start was called on this backup (world_copy's own
 * `started`), and -- once the copy reported FAILED/CANCELLED -- whether its
 * cleanup provably ran to the end: started (so copy_fail armed cleanup), no
 * cleanup_error (the only clean exit from CLEANING), and the destination it
 * named absent on disk (one stat, at the result only). A failure whose whole
 * cleanup fits inside the failing world_copy_step (a few FAT entries, well
 * under WORLD_COPY_STEP_MAX) never shows CB_CLEANING for a frame; this is
 * the evidence that it still cleaned up. */
static bool cb_copy_started;
static bool cb_cleanup_done;

static int cb_selected;
static enum gutil_menu_origin cb_origin;
static struct gutil_menu_focus cb_focus;
static bool cb_pointer_available;
static float cb_pointer_x, cb_pointer_y, cb_pointer_angle;
/* UI09 r2 (Sol R-UI09a P1-1, card 01's destructive rule): the button the
 * PREVIOUS frame ended settled on -- pointer valid, the sprite on it, A up --
 * or -1. Written every answering frame; -1 on every state entry. */
static int cb_settled = -1;

/* ---- the free-space query -------------------------------------------------
 * world_copy needs the target volume's cluster size (survey) and free bytes
 * (start). Both come from ONE query at the moment the player chooses Back up:
 * libfat's statvfs may scan the FAT, so it is made once, on its own frame
 * (CB_VOLUME, drawn as "Checking the SD card"). The reservation the survey
 * then makes is counted in world_copy's required_bytes. */
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
static int cb_volume_override; /* 0 real, 1 forced values, -1 forced failure */
static uint64_t cb_override_free;
static uint32_t cb_override_cluster;
#endif

static bool cb_volume_query(const char* path, uint64_t* free_bytes,
							uint32_t* cluster_bytes) {
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	if(cb_volume_override) {
		*free_bytes = cb_override_free;
		*cluster_bytes = cb_override_cluster;
		return cb_volume_override > 0;
	}
#endif
#ifdef _WIN32
	char full[MAX_PATH], root[MAX_PATH];
	DWORD n = GetFullPathNameA(path, sizeof(full), full, NULL);
	if(!n || n >= sizeof(full) || !GetVolumePathNameA(full, root, sizeof(root)))
		return false;
	DWORD per_cluster, per_sector, free_clusters, total_clusters;
	ULARGE_INTEGER avail;
	if(!GetDiskFreeSpaceA(root, &per_cluster, &per_sector, &free_clusters,
						  &total_clusters)
	   || !GetDiskFreeSpaceExA(full, &avail, NULL, NULL))
		return false;
	uint64_t cluster = (uint64_t)per_cluster * per_sector;
	*free_bytes = avail.QuadPart;
#else
	struct statvfs v;
	if(statvfs(path, &v) != 0)
		return false;
	uint64_t cluster = v.f_frsize ? (uint64_t)v.f_frsize : (uint64_t)v.f_bsize;
	if(cluster && (uint64_t)v.f_bavail > UINT64_MAX / cluster)
		return false;
	*free_bytes = (uint64_t)v.f_bavail * cluster;
#endif
	if(cluster < 512 || cluster > UINT32_MAX || (cluster & (cluster - 1)))
		return false;
	*cluster_bytes = (uint32_t)cluster;
	return true;
}

/* ---- buttons --------------------------------------------------------------- */
enum cb_action {
	CB_ACT_BACKUP,
	CB_ACT_NO_BACKUP,
	CB_ACT_CANCEL,
	CB_ACT_PLAY,
	CB_ACT_BACK,
	CB_ACT_STOP, /* wave 2: Cancel while the backup is copied */
};

static bool cb_is_result(void) {
	return cb_state == CB_DONE || cb_state == CB_SAVE_PENDING
		|| cb_state == CB_CONVERT_ERROR;
}

static int cb_button_count(void) {
	switch(cb_state) {
		case CB_ASK: return 3;
		/* After a failed cleanup only Cancel is offered: nothing more is
		 * done to the SD card from this screen. */
		case CB_ERROR: return cb_fail == CB_FAIL_CLEANUP ? 1 : 2;
		case CB_DONE:
		case CB_SAVE_PENDING: return 2; /* Play world / Back to worlds */
		case CB_CONVERT_ERROR: return 1; /* Back to worlds only */
		case CB_VOLUME:
		case CB_COPYING: return cb_stop_requested ? 0 : 1; /* Cancel */
		/* removing an EARLIER abandoned backup: Cancel still offered */
		case CB_CLEANING: return cb_recovery_clean && !cb_stop_requested ? 1 : 0;
		case CB_CONVERTING: return 0;
	}
	return 0;
}

static enum cb_action cb_button_action(int k) {
	if(cb_state == CB_ASK)
		return (enum cb_action)k;
	if(cb_state == CB_DONE || cb_state == CB_SAVE_PENDING)
		return k == 0 ? CB_ACT_PLAY : CB_ACT_BACK;
	if(cb_state == CB_CONVERT_ERROR)
		return CB_ACT_BACK;
	if(cb_state == CB_VOLUME || cb_state == CB_COPYING
	   || cb_state == CB_CLEANING)
		return CB_ACT_STOP;
	return k == 0 && cb_button_count() == 2 ? CB_ACT_NO_BACKUP : CB_ACT_CANCEL;
}

static const char* cb_button_label(int k) {
	switch(cb_button_action(k)) {
		case CB_ACT_BACKUP: return CONVERT_BACKUP_BUTTON_BACKUP;
		case CB_ACT_NO_BACKUP: return CONVERT_BACKUP_BUTTON_NO_BACKUP;
		case CB_ACT_PLAY: return CB_BUTTON_PLAY;
		case CB_ACT_BACK: return CB_BUTTON_BACK;
		case CB_ACT_STOP: return CB_BUTTON_STOP;
		case CB_ACT_CANCEL: break;
	}
	return CONVERT_BACKUP_BUTTON_CANCEL;
}

/* Cancel / Back to worlds: the answer that starts nothing (last button). */
static int cb_safe_button(void) { return cb_button_count() - 1; }

/* The approved focus: Cancel on the ask and the backup error; Play world on
 * the done screen (convert-done "focus": 0); Back on a conversion error. */
static int cb_default_button(void) {
	return cb_state == CB_DONE || cb_state == CB_SAVE_PENDING
		? 0 : cb_safe_button();
}

/* ---- UI card 09 layout (DESIGN-LOCK "Backup + convert old world": Astra's
 * choice bB-astra-convert.png, Fable's progress/done bB-fable-convert-
 * {progress,done}.png; card 01's light card, title strip, Beta button rows
 * and locked hint row). ONE geometry authority (cb_layout) for the draw, the
 * pointer hit-test and the test hooks. Full-screen pixels, centred in the
 * frame; split has no conversion entry point. */
/* wave 2b: the pictures' own boxes (they were one 540 x 288 box at row 88).
 * The choice is Astra's (bB-astra-convert.png: 544 x 264 at row 100); every
 * other state is Fable's job card (bB-fable-convert-{progress,done}.png,
 * render_bB.py job(): 520 x 290 at row 91). In both, the strip, the rows and
 * the buttons stand CB_INSET inside the box and the button row starts
 * CB_BUTTON_UP rows above its bottom. */
#define CB_ASK_W 544
#define CB_ASK_H 264
#define CB_CARD_W 520
#define CB_CARD_H 290
#define CB_INSET 14
#define CB_BUTTON_UP 54
/* review r2 (Astra): the choice card's own rows, from the picture's renderer
 * (bB/astra/render_settings.py convert("ask") + world_header): the world row
 * is 56 high with the 32-px icon 12 in and the name 20 px at +58,+17; the two
 * lines stand 127 and 158 rows under the box's top, 4 px inside the row. */
#define CB_ASK_ROW_H 56
#define CB_ASK_ICON_PAD 12
#define CB_ASK_NAME_DX 58
#define CB_ASK_NAME_DY 17
#define CB_ASK_NAME_SIZE 20
#define CB_ASK_BODY_Y 127
#define CB_ASK_LINE_PITCH 31
#define CB_ASK_BODY_DX 4
#define CB_PAD 12
#define CB_STRIP_H 28
#define CB_ROW_H 44
#define CB_ROW_GAP 4
#define CB_TEXT_INSET 14
#define CB_BODY_GAP 18 /* the choice: row bottom -> first line */
#define CB_JOB_GAP 12  /* a job card: row bottom -> step line / first line */
#define CB_LINE_PITCH 24
#define CB_BAR_H 12
#define CB_BAR_GAP 26  /* step line top -> bar top */
#define CB_BAR_BELOW 16 /* bar bottom -> first line */
#define CB_BUTTON_H (20 * GFX_GUI_SCALE)

struct cb_layout {
	struct menu_rect safe, card, title, name, backup;
	struct menu_rect stage, bar; /* working states only (h 0 otherwise) */
	int body_x, body_w, body_y;	 /* first body line top */
	int line_pitch;
	int buttons;
	struct menu_rect button[3];
};

/* The backup row ("Backup copy  Saved") is shown on the result screens. */
static bool cb_has_backup_row(void) { return cb_is_result(); }

static bool cb_is_working(void) {
	return cb_state == CB_VOLUME || cb_state == CB_COPYING
		|| cb_state == CB_CLEANING || cb_state == CB_CONVERTING;
}

static void cb_layout(int width, int height, struct cb_layout* l) {
	*l = (struct cb_layout) {0};
	l->safe = menu_safe_rect(MENU_PANE_FULL, 0, 0, width, height);
	bool ask = cb_state == CB_ASK;
	int cw = ask ? CB_ASK_W : CB_CARD_W, ch = ask ? CB_ASK_H : CB_CARD_H;
	l->card = (struct menu_rect) {(width - cw) / 2,
								  (height - ch) / 2 - (ask ? 8 : 4), cw, ch};
	int ix = l->card.x + CB_INSET, iw = l->card.w - 2 * CB_INSET;
	l->title = (struct menu_rect) {ix, l->card.y + CB_PAD, iw, CB_STRIP_H};
	l->name = (struct menu_rect) {ix, l->title.y + CB_STRIP_H + CB_PAD, iw,
								  ask ? CB_ASK_ROW_H : CB_ROW_H};
	int below = l->name.y + l->name.h;
	l->line_pitch = ask ? CB_ASK_LINE_PITCH : CB_LINE_PITCH;
	if(cb_has_backup_row()) {
		l->backup = (struct menu_rect) {ix, below + CB_ROW_GAP, iw, CB_ROW_H};
		below = l->backup.y + CB_ROW_H;
	}
	l->body_x = ix + (ask ? CB_ASK_BODY_DX : 2);
	l->body_w = iw - 2 * (ask ? CB_ASK_BODY_DX : 2);
	l->body_y = ask ? l->card.y + CB_ASK_BODY_Y : below + CB_JOB_GAP;
	if(cb_is_working()) {
		/* Stage label, the bar, then the body lines under the bar. */
		l->stage = (struct menu_rect) {l->body_x, l->body_y, l->body_w,
									   8 * GFX_GUI_SCALE};
		l->bar = (struct menu_rect) {ix + 4, l->stage.y + CB_BAR_GAP, iw - 8,
									 CB_BAR_H};
		l->body_y = l->bar.y + CB_BAR_H + CB_BAR_BELOW;
	}
	/* One row of buttons along the card's bottom, actions left to right in
	 * enum order (the safe answer last = rightmost). Widths are even GUI
	 * units <= 200 (gutil_menu_row_draw). Three: the picture's 200/192/104;
	 * two: halves; one: the right half. */
	l->buttons = cb_button_count();
	int by = l->card.y + l->card.h - CB_BUTTON_UP;
	static const int w3[3] = {200, 192, 104};
	int gap3 = (iw - w3[0] - w3[1] - w3[2]) / 2;
	int half = (iw - CB_PAD) / 2 / (2 * GFX_GUI_SCALE) * (2 * GFX_GUI_SCALE);
	for(int k = 0; k < l->buttons && k < 3; k++) {
		int x, w;
		if(l->buttons == 3) {
			w = w3[k];
			x = ix + (k > 0 ? w3[0] + gap3 : 0) + (k > 1 ? w3[1] + gap3 : 0);
		} else if(cb_is_working()) {
			/* wave 2: the working card's one Cancel, the card's width */
			w = iw;
			x = ix;
		} else {
			w = half;
			x = l->buttons == 2 && k == 0 ? ix : ix + iw - half;
		}
		l->button[k] = (struct menu_rect) {x, by, w, CB_BUTTON_H};
	}
}

static struct fep_rect cb_button_rect(int width, int height, int k) {
	struct cb_layout l;
	cb_layout(width, height, &l);
	if(k < 0 || k >= l.buttons || k >= 3)
		return fep_rect(0, 0, 0, 0);
	return fep_rect(l.button[k].x, l.button[k].y, l.button[k].w,
					l.button[k].h);
}

static int cb_pointer_button(void) {
	if(!cb_pointer_available)
		return GUTIL_MENU_TARGET_NONE;
	for(int k = 0; k < cb_button_count(); k++)
		if(fep_rect_hit(cb_button_rect(gfx_width(), gfx_height(), k),
						cb_pointer_x, cb_pointer_y))
			return k;
	return GUTIL_MENU_TARGET_NONE;
}

static void cb_enter_buttons(enum cb_state state) {
	cb_state = state;
	cb_selected = cb_default_button();
	cb_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	cb_focus = (struct gutil_menu_focus) {0};
	cb_settled = -1; /* a new state's first pointer frame never settles */
}

/* ---- the copy -------------------------------------------------------------- */
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
static unsigned cb_test_steps_this_tick;
static size_t cb_test_step_budget; /* 0 = the real WORLD_COPY_STEP_MAX */
static bool cb_test_temp_left_at_destroy;
static enum world_copy_fault cb_test_fault = WORLD_COPY_FAULT_NONE;
static size_t cb_test_fault_after;
#endif

/* Release a copy whose cleanup already ran to its end in bounded per-frame
 * steps (CB_CLEANING). world_copy_destroy always re-arms cleanup, but with the
 * temp tree already removed that re-run is O(1): at most the rmdir of an
 * EMPTY reservation/temp of a copy that failed before start (copied_tree
 * false) -- never a tree walk and never copy work. */
static void cb_release_copy(void) {
	if(!cb_copy)
		return;
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	{
		const struct world_copy_result* r = world_copy_get_result(cb_copy);
		struct stat st;
		cb_test_temp_left_at_destroy
			= r->temporary[0] && stat(r->temporary, &st) == 0;
	}
#endif
	enum world_copy_error e = world_copy_destroy(cb_copy);
	cb_copy = NULL;
	if(e != WORLD_COPY_OK)
		fprintf(stderr, "[convert-backup] release: %s\n",
				world_copy_error_name(e));
}

/* A failure with no copy object (volume query / allocation). */
static void cb_fail_with(enum cb_fail fail) {
	cb_fail = fail;
	cb_copy_error = WORLD_COPY_OK;
	cb_enter_buttons(CB_ERROR);
}

/* The opener's unchanged load of the ORIGINAL world path, run only by the
 * player's Play world. cb_proceed is cleared first, so it runs at most once
 * per setup. When nothing could be sent or parked the player is back on the
 * list (which re-seats the remembered selection). */
static void cb_run_proceed(void) {
	bool (*proceed)(const char*) = cb_proceed;
	char path[sizeof(cb_path)];
	snprintf(path, sizeof(path), "%s", cb_path);
	cb_proceed = NULL;
	if(!proceed || !path[0] || !proceed(path))
		screen_set(&screen_select_world);
}

static void cb_begin_backup(void) {
	cb_state = CB_VOLUME;
	cb_done_bytes = cb_total_bytes = 0;
	cb_surveying = true;
	cb_stop_requested = false;
	cb_recovery_clean = false;
	cb_selected = 0; /* the working card's one button */
	cb_copy_started = cb_cleanup_done = false;
}

/* ---- the convert-only step (ui-build-1026/T10) ---------------------------- */

/* Name the backup on the result screens only if this flow published it AND
 * that folder still holds it now: no .incomplete marker and its level.dat
 * re-reads to the identity world_copy recorded at publish -- the same test
 * the convert worker makes (CONVERT-BACKUP-GONE r3). Two stats and one read
 * of level.dat at the result, never per frame. */
static void cb_settle_backup_name(void) {
	struct stat st;
	char probe[WORLD_COPY_PATH_MAX + 16];
	struct world_copy_fingerprint got;
	cb_backup_named = cb_backup_published && cb_backup_fingerprinted
		&& cb_backup_path[0] && stat(cb_backup_path, &st) == 0
		&& S_ISDIR(st.st_mode);
	if(cb_backup_named) {
		snprintf(probe, sizeof(probe), "%s/.incomplete", cb_backup_path);
		cb_backup_named = stat(probe, &st) != 0;
	}
	if(cb_backup_named) {
		snprintf(probe, sizeof(probe), "%s/level.dat", cb_backup_path);
		cb_backup_named = world_copy_fingerprint_file(probe, &got)
			&& world_copy_fingerprint_equal(&got, &cb_backup_fingerprint);
	}
}

/* CONVERT-BACKUP-GONE (Sol R-UI09a P1-2; r3): a Back up & convert request is
 * the typed svin_convert_request: the ORIGINAL world path, the backup folder
 * this flow published and that backup's identity (world_copy's fingerprint
 * of the level.dat it wrote). server_local_convert_service re-checks it
 * immediately before its first write and refuses -- original untouched --
 * when it is gone, unfinished or not that backup. Convert only (explicit
 * consent) sends no backup, exactly as before. A request that cannot carry
 * the backup is never sent without it. */
static void cb_begin_convert(void) {
	cb_convert_outcome = SVIN_CONVERT_PENDING;
	cb_convert_changed = false;
	cb_anim_frames = 0;
	static struct svin_convert_request req; /* ~1 KB: kept off the stack */
	bool encoded = cb_backup_published
		? cb_backup_fingerprinted
			&& svin_convert_request_encode(&req, cb_path, cb_backup_path,
										   cb_backup_fingerprint.size,
										   cb_backup_fingerprint.sha256)
		: svin_convert_request_encode(&req, cb_path, NULL, 0, NULL);
	cb_convert_admitted = encoded
		&& client_session_convert_start_typed(&gstate.players[0], &req);
	if(!cb_convert_admitted) {
		fprintf(stderr, "[convert-backup] convert-only not admitted: %s\n",
				cb_path);
		cb_settle_backup_name();
		cb_enter_buttons(CB_CONVERT_ERROR);
		return;
	}
	fprintf(stderr, "[convert-backup] convert-only started: %s\n", cb_path);
	cb_state = CB_CONVERTING;
}

/* One poll per frame. The receipt is settled exactly once (client_session
 * consumes one matching completion); the screen stays here, with no answers,
 * until it is. Every outcome is named: SAVE_PENDING is never folded into
 * Done or an error. */
static void cb_convert_tick(void) {
	cb_anim_frames++;
	struct client_session* session = &gstate.players[0];
	if(!client_session_convert_poll(session))
		return;
	cb_convert_outcome = session->convert.outcome;
	cb_convert_changed = session->convert.may_have_changed;
	fprintf(stderr, "[convert-backup] convert-only receipt: outcome=%u "
			"may_have_changed=%u\n",
			(unsigned)cb_convert_outcome, (unsigned)cb_convert_changed);
	cb_settle_backup_name();
	switch(cb_convert_outcome) {
		case SVIN_CONVERT_SUCCEEDED: cb_enter_buttons(CB_DONE); return;
		case SVIN_CONVERT_SAVE_PENDING: cb_enter_buttons(CB_SAVE_PENDING); return;
		case SVIN_CONVERT_PENDING: /* a settled receipt is never PENDING */
		case SVIN_CONVERT_FAILED:
		case SVIN_CONVERT_CANCELLED:
		case SVIN_CONVERT_WORLD_ACTIVE:
		case SVIN_CONVERT_JOURNAL_REFUSED:
		case SVIN_CONVERT_OPEN_FAILED:
		case SVIN_CONVERT_PROVIDER_STOPPED:
			cb_enter_buttons(CB_CONVERT_ERROR);
			return;
	}
	cb_enter_buttons(CB_CONVERT_ERROR); /* an unknown receipt is not Done */
}

/* The convert stage label and its measured percent, or -1 when the running
 * stage has no denominator (the bar is then indeterminate). Only the chain's
 * read-only chunk survey reports a fraction (server_local_import_progress). */
static int cb_convert_stage(const char** label) {
	uint32_t pct = UINT32_MAX;
	bool running = server_local_import_progress(&pct);
	if(running && pct <= 100) {
		*label = "Checking chunks";
		return (int)pct;
	}
	*label = running ? "Converting chunks" : "Converting world files";
	return -1;
}

/* Is `destination` a PUBLISHED backup: the folder exists and carries no
 * ".incomplete" marker (world_copy.h: the marker is the publication gate)?
 * Two stats, only when a Cancel has just ended. */
static bool cb_backup_complete(const char* destination) {
	struct stat st;
	char marker[WORLD_COPY_PATH_MAX + 16];
	if(!destination || !destination[0] || stat(destination, &st) != 0
	   || !S_ISDIR(st.st_mode))
		return false;
	snprintf(marker, sizeof(marker), "%s/.incomplete", destination);
	return stat(marker, &st) != 0 && errno == ENOENT;
}

/* One frame of copy work: at most ONE world_copy_step (bounded entries and
 * bytes, world_copy.h) or one start. A failed copy cleans its owned temp tree
 * in the same bounded steps (world_copy enters CLEANING itself once started);
 * this screen shows that as CB_CLEANING and keeps stepping until cleanup
 * reports FAILED/CANCELLED, so destroy never has a tree left to walk. */
static void cb_copy_tick(void) {
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	cb_test_steps_this_tick = 0;
#endif
	if(cb_state == CB_VOLUME) {
		if(!cb_volume_query(cb_path, &cb_free_bytes, &cb_cluster_bytes)) {
			fprintf(stderr, "[convert-backup] free-space query failed: %s\n",
					cb_path);
			cb_fail_with(CB_FAIL_VOLUME);
			return;
		}
		cb_volume_known = true;
		if(cb_rig_fault == 1) {
			/* T16a rig: below any world's required_bytes */
			fprintf(stderr, "[convert-backup] RIG low-space: free %" PRIu64
					" -> 4096\n", cb_free_bytes);
			cb_free_bytes = 4096;
		}
		cb_copy = world_copy_survey_begin(cb_path, cb_cluster_bytes);
		if(!cb_copy) {
			cb_fail_with(CB_FAIL_NO_MEMORY);
			return;
		}
		if(cb_rig_fault == 2) /* T16a rig: fail the second write */
			world_copy_test_fail_after(cb_copy, WORLD_COPY_FAULT_WRITE, 1);
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
		if(cb_test_fault != WORLD_COPY_FAULT_NONE)
			world_copy_test_fail_after(cb_copy, cb_test_fault,
									   cb_test_fault_after);
#endif
		cb_state = CB_COPYING;
		return;
	}
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	cb_test_steps_this_tick++;
#endif
	size_t budget = WORLD_COPY_STEP_MAX;
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	if(cb_test_step_budget)
		budget = cb_test_step_budget; /* boundary sweep: one unit a frame */
#endif
	enum world_copy_state st = world_copy_step(cb_copy, budget);
	if(st == WORLD_COPY_READY) {
		cb_surveying = false;
		cb_copy_started = true;
		st = world_copy_start(cb_copy, cb_free_bytes);
	}
	const struct world_copy_result* r = world_copy_get_result(cb_copy);
	cb_required_bytes = r->required_bytes;
	cb_done_bytes = r->copied_bytes;
	cb_total_bytes = r->bytes;
	if(st == WORLD_COPY_DONE) {
		fprintf(stderr,
				"[convert-backup] backup published: %s (%" PRIu64 " files, %"
				PRIu64 " bytes)\n",
				r->destination, r->files, r->bytes);
		snprintf(cb_backup_path, sizeof(cb_backup_path), "%s", r->destination);
		const char* slash = strrchr(cb_backup_path, '/');
		snprintf(cb_backup_folder, sizeof(cb_backup_folder), "%s",
				 slash ? slash + 1 : cb_backup_path);
		cb_backup_published = true;
		cb_backup_fingerprinted = r->level_fingerprinted;
		cb_backup_fingerprint = r->level_fingerprint;
		cb_release_copy();
		cb_begin_convert();
		return;
	}
	if(st == WORLD_COPY_CLEANING) {
		if(cb_state != CB_CLEANING) {
			/* No error and no Cancel of ours: world_copy found an EARLIER
			 * abandoned backup and is removing it before it copies. */
			cb_recovery_clean = r->error == WORLD_COPY_OK && !cb_stop_requested;
			if(cb_recovery_clean)
				fprintf(stderr, "[convert-backup] removing an earlier "
						"unfinished backup\n");
			else if(cb_stop_requested)
				fprintf(stderr, "[convert-backup] cancelled by the player; "
						"cleaning up\n");
			else
				fprintf(stderr,
						"[convert-backup] backup failed: %s at '%s' (errno "
						"%d); cleaning up\n",
						world_copy_error_name(r->error), r->error_path,
						r->system_error);
			cb_state = CB_CLEANING;
		}
		return;
	}
	if(cb_state == CB_CLEANING
	   && (st == WORLD_COPY_SURVEYING || st == WORLD_COPY_COPYING)) {
		/* The earlier abandoned backup is gone: back to this copy's own
		 * card (its stage line, its bar, its Cancel). */
		cb_recovery_clean = false;
		cb_state = CB_COPYING;
		return;
	}
	if((st == WORLD_COPY_FAILED || st == WORLD_COPY_CANCELLED)
	   && cb_stop_requested && !r->cleanup_error) {
		cb_recovery_clean = false;
		if(cb_backup_complete(r->destination)) {
			/* Review r1 (Opus nb1): Cancel came after the backup was
			 * published. world_copy keeps a published folder (it only
			 * retires its journal), so the card must not say "cancelled":
			 * the backup is kept and named, nothing was converted, and the
			 * player chooses again (Convert only / Back, Back focused). */
			fprintf(stderr, "[convert-backup] cancelled after the backup was "
					"published: %s kept, nothing converted\n", r->destination);
			snprintf(cb_backup_path, sizeof(cb_backup_path), "%s",
					 r->destination);
			const char* slash = strrchr(cb_backup_path, '/');
			snprintf(cb_backup_folder, sizeof(cb_backup_folder), "%s",
					 slash ? slash + 1 : cb_backup_path);
			cb_backup_published = true;
			cb_backup_fingerprinted = r->level_fingerprinted;
			cb_backup_fingerprint = r->level_fingerprint;
			cb_release_copy();
			cb_settle_backup_name(); /* named only if it is really there */
			cb_stop_requested = false;
			cb_fail = CB_FAIL_KEPT;
			cb_enter_buttons(CB_ERROR);
			return;
		}
		/* The player's own Cancel, cleaned up. Nothing was converted and
		 * the original was only read: back to the list. */
		fprintf(stderr, "[convert-backup] backup cancelled by the player; "
				"unfinished copy removed\n");
		cb_release_copy();
		cb_stop_requested = false;
		cb_proceed = NULL;
		screen_set(&screen_select_world);
		return;
	}
	if(st == WORLD_COPY_FAILED || st == WORLD_COPY_CANCELLED) {
		cb_stop_requested = false;
		cb_fail = CB_FAIL_COPY;
		cb_copy_error = r->error;
		if(cb_copy_started && !r->cleanup_error && r->destination[0]) {
			struct stat dst;
			cb_cleanup_done = stat(r->destination, &dst) != 0 && errno == ENOENT;
		}
		fprintf(stderr, "[convert-backup] cleanup %s (started=%d "
				"cleanup_error=%d shown=%d)\n",
				cb_cleanup_done ? "verified" : "NOT verified",
				(int)cb_copy_started, r->cleanup_error,
				(int)(cb_state == CB_CLEANING));
		if(r->cleanup_error) {
			/* Leave the journal/tree for recovery without retrying disk work. */
			fprintf(stderr,
					"[convert-backup] cleanup failed (errno %d) at '%s'; "
					"leftover kept for recovery, copy object released\n",
					r->cleanup_error, r->error_path);
			world_copy_release(cb_copy);
			cb_copy = NULL;
			cb_fail = CB_FAIL_CLEANUP;
		} else {
			fprintf(stderr, "[convert-backup] backup failed: %s at '%s' "
					"(errno %d)\n",
					world_copy_error_name(r->error), r->error_path,
					r->system_error);
			cb_release_copy();
		}
		cb_enter_buttons(CB_ERROR);
	}
}

/* Percent of world bytes copied, or -1 while the survey has no total yet. */
static int cb_progress_percent(void) {
	if(cb_state != CB_COPYING || cb_surveying)
		return -1;
	if(!cb_total_bytes)
		return 100; /* an empty world has nothing left to copy */
	uint64_t done = cb_done_bytes > cb_total_bytes ? cb_total_bytes
												   : cb_done_bytes;
	return (int)(done * 100 / cb_total_bytes);
}

/* ---- text -------------------------------------------------------------------- */
/* Every word on the card comes from this block, read by render2D and by the
 * test hooks alike. Nothing is guessed: the backup folder is named only from
 * world_copy's published destination (cb_backup_folder) and only while it
 * still exists at the result (cb_backup_named); a failure names its reason. */
#define CB_WARNING \
	storage_message("Don't turn off the Wii or remove the SD card.", \
					"Don't turn off the Wii or remove the USB drive.")
#define CB_STEP1 "Step 1 of 2: "
#define CB_STEP2 "Step 2 of 2: "

/* A line naming the published folder, `before` "<folder>" `after`, fitted
 * to the card's body width (UI09 r2, Sol R-UI09a P2-4): when it is too wide
 * the folder's BASE name is cut with "..." before its " (backup N)" suffix,
 * so the suffix (and the place after it) always shows -- the draw's own
 * fit, which cuts the end, then has nothing left to cut. */
static void cb_folder_line(char* out, size_t cap, const char* before,
						   const char* after) {
	int font = 8 * GFX_GUI_SCALE, room = CB_CARD_W - 2 * CB_INSET - 4; /* cb_layout's body_w */
	const char* folder = cb_backup_folder;
	char line[WORLD_COPY_PATH_MAX + 96];
	snprintf(line, sizeof(line), "%.40s\"%s\"%.40s", before, folder, after);
	if(gutil_font_width(line, font) > room) {
		const char* tail = NULL;
		for(const char* at = strstr(folder, " (backup"); at;
			at = strstr(at + 1, " (backup"))
			tail = at;
		if(!tail)
			tail = folder + strlen(folder);
		for(int base = (int)(tail - folder); base-- > 0;) {
			snprintf(line, sizeof(line), "%.40s\"%.*s...%s\"%.40s", before,
					 base, folder, tail, after);
			if(gutil_font_width(line, font) <= room)
				break;
		}
	}
	size_t n = strlen(line);
	if(cap == 0)
		return;
	if(n >= cap)
		n = cap - 1;
	memcpy(out, line, n);
	out[n] = '\0';
}

/* Lines naming the backup on a result screen; returns how many it wrote
 * (at most `room`, which is 1 or more). */
static int cb_backup_lines(char (*lines)[192], int room) {
	if(cb_backup_named) {
		if(room >= 2) {
			snprintf(lines[0], 192, "The backup is the folder");
			cb_folder_line(lines[1], 192, "",
						   storage_message(" on the SD card.",
										   " on the USB drive."));
			return 2;
		}
		cb_folder_line(lines[0], 192, "Backup folder: ", "");
		return 1;
	}
	if(cb_backup_published)
		snprintf(lines[0], 192, "%s",
				 storage_message(
					 "The backup folder is no longer on the SD card.",
					 "The backup folder is no longer on the USB drive."));
	else
		snprintf(lines[0], 192, "No backup of the original was made.");
	return 1;
}

static void cb_title_and_lines(const char** title, char lines[3][192],
							   int* count) {
	switch(cb_state) {
		case CB_ASK:
			*title = CONVERT_BACKUP_TITLE;
			snprintf(lines[0], 192,
					 "This world needs converting before you can play.");
			snprintf(lines[1], 192,
					 "A backup keeps a copy you can still open on PC.");
			*count = 2;
			return;
		case CB_CLEANING:
			*title = CONVERT_BACKUP_CLEANING_TITLE;
			snprintf(lines[0], 192, "%s", cb_stop_requested
					 ? "The backup was cancelled."
					 : cb_recovery_clean
						 ? "An earlier unfinished backup is being removed."
						 : "The backup couldn't be finished.");
			snprintf(lines[1], 192, "%s", CB_WARNING);
			*count = 2;
			return;
		case CB_VOLUME:
		case CB_COPYING:
			*title = CONVERT_BACKUP_COPYING_TITLE;
			snprintf(lines[0], 192, "%s", CB_WARNING);
			*count = 1;
			return;
		case CB_CONVERTING:
			*title = CB_CONVERTING_TITLE;
			snprintf(lines[0], 192, "%s", CB_WARNING);
			*count = 1;
			if(cb_backup_published) {
				cb_folder_line(lines[1], 192, "Backup saved as ", ".");
				*count = 2;
			}
			return;
		case CB_DONE:
			*title = CB_DONE_TITLE;
			/* wave 2 (AUDIT-A "Converted": an extra third line): the two
			 * lines of bB-fable-convert-done.png and no more; the ask
			 * already says what the backup is for */
			*count = cb_backup_lines(lines, 2);
			return;
		case CB_SAVE_PENDING:
			/* The chain converted the world but left one normalization for
			 * the first save, which convert-only deliberately never makes. */
			*title = CB_SAVE_PENDING_TITLE;
			snprintf(lines[0], 192,
					 "The last step is saved when you play the world.");
			*count = 1 + cb_backup_lines(lines + 1, 2);
			return;
		case CB_CONVERT_ERROR: {
			bool stopped = cb_convert_admitted
				&& cb_convert_outcome == SVIN_CONVERT_CANCELLED;
			*title = stopped ? CB_CONVERT_STOPPED_TITLE : CB_CONVERT_ERROR_TITLE;
			const char* why = "The world couldn't be converted.";
			/* CONVERT-BACKUP-GONE: the worker's refusal is the one FAILED
			 * that never entered the chain (may_have_changed false). */
			bool backup_gone = cb_convert_admitted && cb_backup_published
				&& cb_convert_outcome == SVIN_CONVERT_FAILED
				&& !cb_convert_changed;
			if(backup_gone)
				why = "The backup copy is gone, so nothing was converted.";
			else if(!cb_convert_admitted)
				why = "The converter couldn't be started.";
			else
				switch(cb_convert_outcome) {
					case SVIN_CONVERT_CANCELLED:
						why = "The conversion was stopped.";
						break;
					case SVIN_CONVERT_WORLD_ACTIVE:
						why = "Another world is still open.";
						break;
					case SVIN_CONVERT_JOURNAL_REFUSED:
						why = "An unfinished save must be repaired first.";
						break;
					case SVIN_CONVERT_OPEN_FAILED:
						why = "The world's level.dat couldn't be read.";
						break;
					case SVIN_CONVERT_PROVIDER_STOPPED:
						why = "The converter stopped before it started.";
						break;
					case SVIN_CONVERT_PENDING:
					case SVIN_CONVERT_FAILED:
					case SVIN_CONVERT_SUCCEEDED:
					case SVIN_CONVERT_SAVE_PENDING: break;
				}
			snprintf(lines[0], 192, "%s", why);
			/* may_have_changed: the unchanged chain was entered, so disk can
			 * no longer be promised unchanged (this is not a rollback). */
			if(cb_convert_changed && stopped)
				snprintf(lines[1], 192, "The world may already be converted.");
			else if(cb_convert_changed)
				snprintf(lines[1], 192, "\"%s\" may be partly converted.",
						 cb_name);
			else
				snprintf(lines[1], 192, "\"%s\" was not changed.", cb_name);
			*count = 2 + cb_backup_lines(lines + 2, 1);
			return;
		}
		case CB_ERROR: break;
	}
	if(cb_fail == CB_FAIL_KEPT) {
		/* Cancel after the backup was already published: say what is true. */
		*title = CB_KEPT_TITLE;
		snprintf(lines[0], 192,
				 "The backup was already finished, so it was kept.");
		*count = 1 + cb_backup_lines(lines + 1, 1);
		snprintf(lines[(*count)++], 192, "\"%s\" was not changed.", cb_name);
		return;
	}
	*title = CONVERT_BACKUP_ERROR_TITLE;
	bool full = cb_fail == CB_FAIL_COPY && cb_copy_error == WORLD_COPY_LOW_SPACE;
	const char* why
		= storage_message("The backup couldn't be written to the SD card.",
						  "The backup couldn't be written to the USB drive.");
	if(full)
		why = storage_message("The SD card is full.", "The USB drive is full.");
	else if(cb_fail == CB_FAIL_CLEANUP)
		why = "The unfinished backup couldn't be removed.";
	else if(cb_fail == CB_FAIL_VOLUME)
		why = storage_message("The SD card's free space couldn't be read.",
							  "The USB drive's free space couldn't be read.");
	else if(cb_fail == CB_FAIL_NO_MEMORY)
		why = "There wasn't enough memory to start the backup.";
	else if(cb_copy_error == WORLD_COPY_PATH_TOO_LONG)
		why = "The world's folder path is too long to copy.";
	else if(cb_copy_error == WORLD_COPY_UNSUPPORTED_DEPTH
			|| cb_copy_error == WORLD_COPY_UNSUPPORTED_LINK
			|| cb_copy_error == WORLD_COPY_UNSUPPORTED_TYPE)
		why = "The world folder has items CavEX can't copy.";
	else if(cb_copy_error == WORLD_COPY_INVALID_LEVEL)
		why = "The world's level.dat couldn't be read.";
	else if(cb_copy_error == WORLD_COPY_NAME_EXHAUSTED
			|| cb_copy_error == WORLD_COPY_COLLISION)
		why = "No free name was left for the backup folder.";
	snprintf(lines[0], 192, "%s", why);
	snprintf(lines[1], 192, "\"%s\" was not changed.", cb_name);
	snprintf(
		lines[2], 192, "%s",
		cb_fail == CB_FAIL_CLEANUP ?
			storage_message(
				"Some leftover backup files may remain on the SD card.",
				"Some leftover backup files may remain on the USB drive.") :
			full ? "Free some space, or choose Convert only." :
				   "Try again, or choose Convert only.");
	*count = 3;
}

/* The status words on the light rows (Fable's done picture): the world
 * row's ("Ready to play" ...) and the backup row's ("Saved" ...); text NULL
 * when the row carries none. ink: 0 white, 1 green, 2 red. */
struct cb_status {
	const char* text;
	int ink;
};
static struct cb_status cb_name_status(void) {
	struct cb_status st = {NULL, 0};
	if(cb_state == CB_DONE)
		st = (struct cb_status) {"Ready to play", 1};
	else if(cb_state == CB_SAVE_PENDING)
		st = (struct cb_status) {"Almost ready", 0};
	else if(cb_state == CB_CONVERT_ERROR)
		st = (struct cb_status) {"Not ready", 2};
	return st;
}
static struct cb_status cb_backup_status(void) {
	struct cb_status st = {NULL, 0};
	if(!cb_has_backup_row())
		return st;
	if(cb_backup_named)
		st = (struct cb_status) {"Saved", 1};
	else if(cb_backup_published)
		st = (struct cb_status) {"Not found", 2};
	else
		st = (struct cb_status) {"None made", 0};
	return st;
}
#define CB_BACKUP_ROW_LABEL "Backup copy"

/* The working stage exactly as drawn above the bar, with its measured
 * percent, -1 when the running stage has no denominator, or -2 (empty
 * label) outside the working states. Reads only state the update already
 * holds: drawing it never steps the copy, queries the volume or stats. */
static int cb_stage_label(char* buf, size_t cap) {
	int pct = -2;
	buf[0] = '\0';
	switch(cb_state) {
		case CB_VOLUME:
			pct = -1;
			snprintf(buf, cap, CB_STEP1 "%s",
					 storage_message("Checking the SD card",
									 "Checking the USB drive"));
			break;
		case CB_COPYING:
			pct = cb_progress_percent();
			/* wave 2 (AUDIT-A "percent is added to the step line"): the
			 * bar carries the measured fraction; the line names the step */
			if(pct < 0)
				snprintf(buf, cap, CB_STEP1 "Reading world files");
			else
				snprintf(buf, cap, CB_STEP1 "Saving a backup copy");
			break;
		case CB_CLEANING:
			pct = -1;
			snprintf(buf, cap, "Removing the unfinished backup...");
			break;
		case CB_CONVERTING: {
			const char* stage;
			pct = cb_convert_stage(&stage);
			const char* step = cb_backup_published ? CB_STEP2 : "";
			if(pct >= 0)
				snprintf(buf, cap, "%s%s", step, stage);
			else
				snprintf(buf, cap, "%s%s...", step, stage);
			break;
		}
		case CB_ASK:
		case CB_ERROR:
		case CB_DONE:
		case CB_SAVE_PENDING:
		case CB_CONVERT_ERROR: break;
	}
	return pct;
}

/* ---- screen ---------------------------------------------------------------- */
bool screen_convert_backup_setup(const char* world_path, const char* world_name,
								 bool (*proceed)(const char* path)) {
	assert(world_path && proceed);
	/* T10: never re-arm while a convert-only receipt is still unsettled
	 * (the screen only leaves CONVERTING once it settled, so this is a
	 * guard, not a path). */
	if(cb_copy || cb_state == CB_CONVERTING
	   || gstate.players[0].convert_pending
	   || strlen(world_path) >= sizeof(cb_path))
		return false;
	snprintf(cb_path, sizeof(cb_path), "%s", world_path);
	snprintf(cb_name, sizeof(cb_name), "%s",
			 world_name && world_name[0] ? world_name : "World");
	cb_proceed = proceed;
	cb_creative = gstate.config_creative;
	cb_stop_requested = false;
	cb_fail = CB_FAIL_NONE;
	cb_copy_error = WORLD_COPY_OK;
	cb_done_bytes = cb_total_bytes = 0;
	cb_required_bytes = 0;
	cb_volume_known = false;
	cb_rig_parked = false;
	cb_copy_started = cb_cleanup_done = false;
	cb_backup_published = cb_backup_named = false;
	cb_backup_path[0] = cb_backup_folder[0] = '\0';
	cb_backup_fingerprinted = false;
	memset(&cb_backup_fingerprint, 0, sizeof(cb_backup_fingerprint));
	cb_convert_admitted = false;
	cb_convert_outcome = SVIN_CONVERT_PENDING;
	cb_convert_changed = false;
	cb_enter_buttons(CB_ASK);
	return true;
}

static void screen_cb_reset(struct screen* s, int width, int height) {
	(void)s;
	(void)width;
	(void)height;
	assert(cb_proceed); /* setup() must precede screen_set */
	input_pointer_enable(true);
	cb_pointer_available = false;
	/* Entry always re-arms the safe answer (Back). */
	cb_enter_buttons(CB_ASK);
}

static void cb_activate(enum cb_action action) {
	switch(action) {
		case CB_ACT_BACKUP: cb_begin_backup(); break;
		case CB_ACT_NO_BACKUP: cb_begin_convert(); break;
		case CB_ACT_PLAY: cb_run_proceed(); break; /* the ONE load */
		case CB_ACT_STOP:
			if((cb_state == CB_COPYING || cb_state == CB_CLEANING) && cb_copy) {
				/* the copy cleans its own tree; cb_copy_tick leaves */
				world_copy_cancel(cb_copy);
				cb_stop_requested = true;
				break;
			}
			if(cb_state != CB_VOLUME)
				break;
			/* nothing was started on the card yet: leave at once */
			/* fall through */
		case CB_ACT_CANCEL:
		case CB_ACT_BACK:
			cb_proceed = NULL;
			screen_set(&screen_select_world);
			break;
	}
}

static void screen_cb_update(struct screen* s, float dt) {
	(void)s;
	(void)dt;
	if(cb_rig_parked)
		return; /* T16a rig interrupt: frozen, no copy step, no answers */
	cb_pointer_available
		= input_pointer(&cb_pointer_x, &cb_pointer_y, &cb_pointer_angle);
	if(cb_state == CB_VOLUME || cb_state == CB_COPYING
	   || cb_state == CB_CLEANING) {
		/* Wave 2: Step 1's one answer is Cancel -- A with the highlight on
		 * it (pointer off screen, or the sprite ON the drawn button), or the
		 * owner's Back / Home -- from the first working frame on, whenever
		 * the button is drawn (review r1: no time guard; see
		 * cb_recovery_clean's note). Never during the cleanup of a failed or
		 * cancelled copy, never twice. Cancel never skips the cleanup: it
		 * asks the copy to clean up and keeps stepping. */
		if(cb_button_count() == 1) {
			bool on = cb_pointer_button() == 0;
			if(input_pressed(IB_INVENTORY) || input_pressed(IB_HOME)
			   || (input_pressed(IB_GUI_CLICK)
				   && (!cb_pointer_available || on))) {
				audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
				cb_activate(CB_ACT_STOP);
				if(gstate.players[0].current_screen != &screen_convert_backup
				   || !cb_proceed)
					return; /* left for the list */
			}
		}
		cb_copy_tick();
		return; /* Back can never skip the cleanup */
	}
	if(cb_state == CB_CONVERTING) {
		cb_convert_tick();
		return; /* no answers until the receipt settles (approved design:
				 * Beta progress screens have no buttons) */
	}

	int count = cb_button_count();
	/* UI card 09: the buttons are one row, so Left/Right move along it; Up/
	 * Down keep moving it too (previous/next, wrapping) -- the
	 * world_copy_convert route walks with Up and Down. */
	bool prev = input_pressed(IB_GUI_UP) || input_pressed(IB_GUI_LEFT);
	bool next = input_pressed(IB_GUI_DOWN) || input_pressed(IB_GUI_RIGHT);
	bool navigating = prev || next;
	/* UI card 09 (card 01's rule, R-UI01b P1-1): on the frame the pointer is
	 * LOST, the ask and the backup error go back to their safe answer (Back)
	 * and a direction pressed on that frame is ignored, so a sprite that
	 * reappears over Back up & convert / Convert only needs its own new
	 * press (gutil_menu_activate_decide's FOCUS_ONLY) -- losing and
	 * regaining the pointer never starts a job. The result screens start no
	 * job and keep their highlight. */
	if(!cb_is_result() && cb_focus.pointer_valid && !cb_pointer_available) {
		cb_selected = cb_safe_button();
		cb_origin = GUTIL_MENU_ORIGIN_DEFAULT;
		prev = next = navigating = false;
	}
	bool pointer_owner = gutil_menu_pointer_focus(
		&cb_focus, cb_pointer_available, cb_pointer_x, cb_pointer_y, navigating);
	int hovered = cb_pointer_button();
	/* The job buttons' settle state: `settled_before` = the previous frame
	 * ended with the pointer valid on that button and A up; this frame's
	 * value is kept for the next. */
	int settled_before = cb_settled;
	cb_settled = cb_pointer_available && hovered != GUTIL_MENU_TARGET_NONE
			&& !input_held(IB_GUI_CLICK)
		? hovered : -1;
	if(pointer_owner && hovered != GUTIL_MENU_TARGET_NONE) {
		cb_selected = hovered;
		cb_origin = GUTIL_MENU_ORIGIN_POINTER;
	}
	if(navigating) {
		cb_selected = (cb_selected + (next ? 1 : count - 1)) % count;
		cb_origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
	}

	/* screen_confirm's D1 rule: on the declared safe answer (Cancel) a plain
	 * A answers it; the exception never travels to the other answers, which
	 * both lead to conversion. The T10 result screens convert nothing more:
	 * Play world and Back are ordinary (non-destructive) menu buttons. */
	int safe = cb_safe_button();
	bool result = cb_is_result();
	enum gutil_menu_origin decide_origin
		= cb_selected == safe ? GUTIL_MENU_ORIGIN_DIRECTIONAL : cb_origin;
	bool pressed = input_pressed(IB_GUI_CLICK);
	struct gutil_menu_decision decision
		= gutil_menu_activate_decide((struct gutil_menu_activate_state) {
			.pressed = pressed,
			.navigated = navigating,
			.pointer_valid = cb_pointer_available,
			.selection_origin = decide_origin,
			.hovered = hovered,
			.hovered_enabled = hovered != GUTIL_MENU_TARGET_NONE,
			.selected = cb_selected,
			.selected_enabled = true,
			.selected_destructive = !result && cb_selected != safe,
			.destructive_dialog = !result,
		});
	/* UI09 r2 (Sol R-UI09a P1-1; maintainer's card-01 rule for destructive /
	 * job-starting answers): on the ask and the backup error, Back up &
	 * convert and Convert only fire with the pointer ON screen only when the
	 * sprite is on that button AND already rested there for one full frame
	 * with A up (so A was released and pressed fresh). The first pointer
	 * sample of the ask, the first frame of the error (cb_enter_buttons
	 * clears the settle state; the pointer history too, which used to make a
	 * reacquire look like a first acquisition), a reacquire after any loss,
	 * a held A, or A over the card / a hint / the backdrop only move the
	 * highlight or do nothing. With the pointer OFF screen the D-pad + A
	 * still start them. Back and the result screens are unchanged. */
	if(!result && decision.action == GUTIL_MENU_ACTIVATE
	   && decision.target != safe && cb_pointer_available
	   && (hovered != decision.target || settled_before != decision.target))
		decision.action = GUTIL_MENU_NOTHING;
	if(decision.action == GUTIL_MENU_FOCUS_ONLY) {
		cb_selected = decision.selected;
		cb_origin = decision.selection_origin;
	}
	if(decision.action == GUTIL_MENU_ACTIVATE) {
		audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
		cb_activate(cb_button_action(decision.target));
		return;
	}
	if(pressed)
		return; /* R-C: a consumed press reaches nothing else */
	if(input_pressed(IB_INVENTORY) || input_pressed(IB_HOME))
		cb_activate(result ? CB_ACT_BACK : CB_ACT_CANCEL);
}

static struct gutil_button_bounds cb_bounds(struct menu_rect r) {
	return (struct gutil_button_bounds) {r.x, r.y, r.w, r.h};
}

/* The hint row: Move (a legend, only when there is something to move to),
 * Select, Back -- the pictures' three, under card 01's locked policy inside
 * the frame's safe rectangle, from player 0's own prompt frame (remaps
 * included). Move shows the Left/Right bindings that move along the row.
 * Working states draw no row: nothing can be answered there. */
static bool cb_hint_row(const struct input_player_frame* f,
						const struct cb_layout* l, struct gutil_hint_row* row) {
	if(l->buttons <= 0)
		return false;
	bool one = f->glyphs[IB_GUI_LEFT] == f->glyphs[IB_GUI_RIGHT];
	struct gutil_hint_item hints[3];
	int n = 0;
	unsigned legends = 0;
	if(l->buttons > 1) {
		hints[n] = (struct gutil_hint_item) {
			{IB_GUI_LEFT, IB_GUI_RIGHT}, one ? 1 : 2, "Move", 0, false};
		legends |= 1u << n;
		n++;
	}
	else if(cb_is_working()) {
		/* wave 2: the working card's row is the picture's Move / Select /
		 * Cancel (as the Connecting card, whose one button has it too) */
		bool pad = f->glyphs[IB_GUI_UP] == f->glyphs[IB_GUI_DOWN];
		hints[n] = (struct gutil_hint_item) {
			{IB_GUI_UP, IB_GUI_DOWN}, pad ? 1 : 2, "Move", 0, false};
		legends |= 1u << n;
		n++;
	}
	hints[n++] = (struct gutil_hint_item) {{IB_GUI_CLICK}, 1, "Select", 1, false};
	hints[n++] = (struct gutil_hint_item) {
		{IB_INVENTORY}, 1, cb_is_working() ? "Cancel" : "Back", 2, true};
	return gutil_hint_row_layout_locked(f, cb_bounds(l->safe), false,
										GUTIL_HINT_ALIGN_CENTRE, hints, n,
										legends, row);
}

/* A light row (the title strip's inset) with `left` in white and an optional
 * status word right-aligned in its colour. */
/* Where the row's words start: after the icon when the row has one. */
static int cb_row_text_dx(bool icon) {
	return icon ? CB_ICON_PAD + CB_ICON + CB_ICON_TEXT_GAP : 3 * GFX_GUI_SCALE;
}
/* The world row's icon inset, name place and name size: the choice card's
 * taller row (review r2), or a job card's 44-px row. */
struct cb_row_text {
	int icon_dx, name_dx, name_dy, name_size;
};
static struct cb_row_text cb_row_text_of(struct menu_rect r, bool icon) {
	int font = 8 * GFX_GUI_SCALE;
	if(icon && r.h == CB_ASK_ROW_H)
		return (struct cb_row_text) {CB_ASK_ICON_PAD, CB_ASK_NAME_DX,
									 CB_ASK_NAME_DY, CB_ASK_NAME_SIZE};
	return (struct cb_row_text) {CB_ICON_PAD, cb_row_text_dx(icon),
								 (r.h - font) / 2, font};
}
static void cb_status_row(struct menu_rect r, const char* left,
						  struct cb_status st, bool icon) {
	int e = GFX_GUI_SCALE, font = 8 * e;
	int status_w = st.text ? gutil_font_width(st.text, font) : 0;
	struct cb_row_text rt = cb_row_text_of(r, icon);
	int dx = rt.name_dx;
	int room = r.w - 3 * e - dx - (st.text ? status_w + 6 * e + 4 * e : 3 * e);
	char fitted[192];
	fep_text_fit(fitted, sizeof(fitted), left, rt.name_size, room);
	struct gutil_button_bounds b = cb_bounds(r);
	gutil_title_strip(&b, NULL);
	if(icon) {
		/* Beta ids: cobblestone 4, crafting table 58 -- the pack's own art
		 * through the item renderer, as the Load list's rows. */
		struct item_data item = {0};
		item.id = cb_creative ? 58 : 4;
		item.count = 1;
		gutil_draw_item_sized(&item, r.x + rt.icon_dx,
							  r.y + (r.h - CB_ICON) / 2, CB_ICON, 0);
	}
	gutil_text(r.x + dx, r.y + rt.name_dy, fitted, rt.name_size, true);
	if(st.text) {
		uint8_t cr = 0xFF, cg = 0xFF, cb = 0xFF;
		if(st.ink == 1)
			cr = 0x80, cb = 0x80; /* green 0x80FF80 (Beta's progress fill) */
		else if(st.ink == 2)
			cg = 0x80, cb = 0x80; /* red 0xFF8080 */
		gutil_text_rgb(r.x + r.w - 3 * e - status_w, r.y + (r.h - font) / 2,
					   st.text, font, true, cr, cg, cb);
	}
}

/* The size a body line is drawn at: 16 px, or the largest smaller size
 * (down to 12) at which it fits the card's text column. */
static int cb_body_size(const char* line, int room) {
	int size = 8 * GFX_GUI_SCALE;
	while(size > 12 && gutil_font_width(line, size) > room)
		size -= 2;
	return size;
}
static void screen_cb_render2D(struct screen* s, int width, int height) {
	(void)s;
	int e = GFX_GUI_SCALE, font = 8 * e;
	if(!fep_backdrop(width, height, FEP_BACKDROP_WASH_MENU))
		gutil_bg();
	struct cb_layout l;
	cb_layout(width, height, &l);
	struct gutil_button_bounds card = cb_bounds(l.card);
	gutil_light_card(&card);

	const char* title;
	char lines[3][192];
	int count = 0;
	cb_title_and_lines(&title, lines, &count);
	char fitted[192];
	fep_text_fit(fitted, sizeof(fitted), title, font, l.title.w - 6 * e);
	struct gutil_button_bounds strip = cb_bounds(l.title);
	gutil_title_strip(&strip, fitted);
	cb_status_row(l.name, cb_name, cb_name_status(), true);
	if(l.backup.h > 0)
		cb_status_row(l.backup, CB_BACKUP_ROW_LABEL, cb_backup_status(), false);

	if(l.bar.h > 0) {
		/* The stage and its bar (Beta LoadingScreenRenderer inks: a 0x808080
		 * track, a 0x80FF80 fill), in Fable's progress card. Only a measured
		 * stage fills; the convert chain's stages without a denominator
		 * sweep a block (a liveness cue, never a completion claim). */
		char label[96];
		int pct = cb_stage_label(label, sizeof(label));
		fep_text_fit(fitted, sizeof(fitted), label, font, l.stage.w);
		gutil_text_rgb(l.stage.x, l.stage.y, fitted, font, false, GUTIL_INK_RGB);
		struct menu_rect b = l.bar;
		fep_fill(fep_rect(b.x, b.y, b.w, b.h), 0x00, 0x00, 0x00, 0xFF);
		fep_fill(fep_rect(b.x + e, b.y + e, b.w - 2 * e, b.h - 2 * e), 0x80,
				 0x80, 0x80, 0xFF);
		int tw = b.w - 2 * e;
		if(pct > 0) {
			fep_fill(fep_rect(b.x + e, b.y + e, tw * pct / 100, b.h - 2 * e),
					 0x80, 0xFF, 0x80, 0xFF);
		} else if(pct == -1 && cb_state == CB_CONVERTING) {
			int seg = tw / 5, span = tw - seg;
			int period = 2 * 60; /* frames for one sweep there and back */
			int t = (int)(cb_anim_frames % (unsigned)period);
			int off = t < period / 2 ? t : period - t;
			fep_fill(fep_rect(b.x + e + span * off / (period / 2), b.y + e, seg,
							  b.h - 2 * e),
					 0x80, 0xFF, 0x80, 0xFF);
		}
	}
	/* Body lines: Beta's container-title grey on the light card. */
	for(int k = 0; k < count; k++) {
		/* wave 2b: a line wider than the text column is drawn smaller (14,
		 * then 12 px: the kit's pause_lock_line rule) before it is ever cut;
		 * "Some leftover backup files may remain on the SD card." was cut
		 * with "..." even in the wider box. */
		int size = cb_body_size(lines[k], l.body_w);
		fep_text_fit(fitted, sizeof(fitted), lines[k], size, l.body_w);
		gutil_text_rgb(l.body_x, l.body_y + k * l.line_pitch + (font - size) / 2,
					   fitted, size, false, GUTIL_INK_RGB);
	}

	/* The buttons at the bounds the pointer hit-tests (cb_button_rect);
	 * ONE highlight: the blue Beta hover row with yellow ink. */
	for(int k = 0; k < l.buttons && k < 3; k++) {
		char label[64];
		fep_text_fit(label, sizeof(label), cb_button_label(k), font,
					 l.button[k].w - 4 * e);
		struct gutil_button_bounds b = cb_bounds(l.button[k]);
		if(cb_is_working()) {
			/* The working card's one Cancel is the card's width, wider than
			 * a Beta button row (200 units): the pack's focused row
			 * stretched over the rectangle the pointer hits, yellow ink --
			 * the one highlight, as the Connecting card's Cancel. */
			fep_widget(fep_rect(b.x, b.y, b.width, b.height), true);
			gutil_text_rgb(b.x + (b.width - gutil_font_width(label, font)) / 2,
						   b.y + (b.height - font) / 2, label, font, true, 0xFF,
						   0xFF, 0xA0);
			continue;
		}
		gutil_menu_row_draw(&b, label, true, cb_selected == k);
	}
	struct input_player_frame prompts;
	input_prompt_frame(0, &prompts);
	struct gutil_hint_row row;
	if(cb_hint_row(&prompts, &l, &row))
		gutil_hint_row_draw(&row);

	if(cb_pointer_available && l.buttons > 0) {
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(cb_pointer_x, cb_pointer_y,
							 glm_rad(cb_pointer_angle), 0, 0, 256, 256,
							 48 * GFX_GUI_SCALE, 48 * GFX_GUI_SCALE);
	}
}

struct screen screen_convert_backup = {
	.reset = screen_cb_reset,
	.update = screen_cb_update,
	.render2D = screen_cb_render2D,
	.render3D = NULL,
	.render_world = false,
};

/* ui-build-1026/T16a: read-only observers for the world_copy_convert proof
 * route (menu_autopilot copy hooks). No side effects. */
int screen_convert_backup_state(void) { return (int)cb_state; }
int screen_convert_backup_focused_action(void) {
	return cb_button_count() ? (int)cb_button_action(cb_selected) : -1;
}
int screen_convert_backup_fail(void) { return (int)cb_fail; }
int screen_convert_backup_copy_error(void) { return (int)cb_copy_error; }
int screen_convert_backup_percent(void) { return cb_progress_percent(); }
bool screen_convert_backup_volume(uint64_t* free_bytes, uint32_t* cluster,
								  uint64_t* required) {
	*free_bytes = cb_free_bytes;
	*cluster = cb_cluster_bytes;
	*required = cb_required_bytes;
	return cb_volume_known;
}
int screen_convert_backup_convert_outcome(void) {
	return (int)cb_convert_outcome;
}
bool screen_convert_backup_backup_published(void) {
	return cb_backup_published;
}
bool screen_convert_backup_cleanup_done(void) { return cb_cleanup_done; }

/* T16a rig-only seams: called ONLY from main.c's hw_run world_copy_convert
 * block. Unarmed (every other run) they are never reached. */
void screen_convert_backup_rig_arm_fault(int mode) {
	cb_rig_fault = mode == 1 || mode == 2 ? mode : 0;
}
void screen_convert_backup_rig_interrupt(void) {
	if(cb_state != CB_COPYING || !cb_copy)
		return;
	/* No cleanup: the journal and temp tree stay, the power-cut shape. */
	world_copy_release(cb_copy);
	cb_copy = NULL;
	cb_rig_parked = true;
	fprintf(stderr, "[convert-backup] RIG interrupt: copy abandoned without "
			"cleanup\n");
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* Force the free-space query: mode 1 = these values, -1 = query fails,
 * 0 = the real volume. */
void screen_convert_backup_test_set_volume(int mode, uint64_t free_bytes,
										   uint32_t cluster_bytes) {
	cb_volume_override = mode;
	cb_override_free = free_bytes;
	cb_override_cluster = cluster_bytes;
}

/* 0 ask, 1 checking volume, 2 copying, 3 error, 4 cleaning up,
 * 5 converting, 6 done, 7 save pending, 8 conversion error. */
int screen_convert_backup_test_state(void) { return (int)cb_state; }

/* The live text exactly as render2D draws it, the button labels, and the
 * highlighted button. Returns the line count. */
int screen_convert_backup_test_text(const char** title, char lines[3][192],
									const char* labels[3], int* button_count,
									int* selected) {
	int count = 0;
	cb_title_and_lines(title, lines, &count);
	int n = cb_button_count();
	for(int k = 0; k < 3; k++)
		labels[k] = k < n ? cb_button_label(k) : NULL;
	*button_count = n;
	*selected = cb_selected;
	return count;
}

/* Activate button `k` exactly as a decided press does. */
bool screen_convert_backup_test_press(int k) {
	if(k < 0 || k >= cb_button_count())
		return false;
	cb_activate(cb_button_action(k));
	return true;
}

/* One frame of copy or convert work (the update's own calls). */
void screen_convert_backup_test_tick(void) {
	if(cb_state == CB_VOLUME || cb_state == CB_COPYING
	   || cb_state == CB_CLEANING)
		cb_copy_tick();
	else if(cb_state == CB_CONVERTING)
		cb_convert_tick();
}

/* The convert stage label exactly as render2D words it (UI card 09: with
 * "Step 2 of 2: " after a published backup); returns its percent, or -1
 * when the stage is indeterminate. */
int screen_convert_backup_test_convert_stage(char* label, size_t cap) {
	char buf[96];
	int pct;
	if(cb_state == CB_CONVERTING) {
		pct = cb_stage_label(buf, sizeof(buf));
	} else {
		const char* stage;
		pct = cb_convert_stage(&stage);
		if(pct >= 0)
			snprintf(buf, sizeof(buf), "%s %d%%", stage, pct);
		else
			snprintf(buf, sizeof(buf), "%s...", stage);
	}
	if(label && cap)
		snprintf(label, cap, "%s", buf);
	return pct;
}

/* The hint row's leave label as render2D draws it (UI card 09: Back on
 * every screen with buttons -- Back leaves, nothing here is a Cancel). */
const char* screen_convert_backup_test_footer_back(void) { return "Back"; }
/* Wave 2: the world row's icon (item id, 0 = none) and where its name
 * starts, as cb_status_row draws them; and the Cancel press guard. */
int screen_convert_backup_test_row_icon(int* icon_x, int* icon_size,
										int* text_x);
int screen_convert_backup_test_row_icon(int* icon_x, int* icon_size,
										int* text_x) {
	struct cb_layout l;
	cb_layout(gfx_width(), gfx_height(), &l);
	struct cb_row_text rt = cb_row_text_of(l.name, true);
	*icon_x = l.name.x + rt.icon_dx;
	*icon_size = CB_ICON;
	*text_x = l.name.x + rt.name_dx;
	return cb_creative ? 58 : 4;
}
/* review r2: {icon x, name x, name y, name size, body line pitch}. */
void screen_convert_backup_test_name(int width, int height, int out[5]);
void screen_convert_backup_test_name(int width, int height, int out[5]) {
	struct cb_layout l;
	cb_layout(width, height, &l);
	struct cb_row_text rt = cb_row_text_of(l.name, true);
	out[0] = l.name.x + rt.icon_dx;
	out[1] = l.name.x + rt.name_dx;
	out[2] = l.name.y + rt.name_dy;
	out[3] = rt.name_size;
	out[4] = l.line_pitch;
}
/* Capture harness only: show one state of the card without any disk work
 * (2 = copying at 40 %, 6 = done with the backup named; 100 = "Backup saved",
 * the card after a Cancel that came too late; 101 = the backup's cleanup
 * failed; others as they are). Never used by the game. */
void screen_convert_backup_test_show(int state);
void screen_convert_backup_test_show(int state) {
	cb_fail = CB_FAIL_COPY;
	cb_copy_error = WORLD_COPY_IO_ERROR;
	if(state == 100 || state == 101) {
		cb_fail = state == 100 ? CB_FAIL_KEPT : CB_FAIL_CLEANUP;
		cb_backup_published = cb_backup_named = state == 100;
		snprintf(cb_backup_folder, sizeof(cb_backup_folder), "%.120s (backup)",
				 cb_name);
		state = CB_ERROR;
	}
	cb_state = (enum cb_state)state;
	cb_stop_requested = false;
	cb_pointer_available = false;
	if(cb_state == CB_COPYING) {
		cb_surveying = false;
		cb_done_bytes = 40;
		cb_total_bytes = 100;
		cb_selected = 0;
	} else if(cb_state == CB_DONE) {
		cb_backup_published = cb_backup_named = true;
		snprintf(cb_backup_folder, sizeof(cb_backup_folder), "%.120s (backup)",
				 cb_name);
		cb_selected = cb_default_button();
	} else {
		cb_selected = cb_default_button();
	}
}
/* Review r1: the copy units one frame may run (0 = the real budget). The
 * boundary sweep sets 1, so a Cancel can land between any two units. */
void screen_convert_backup_test_set_step_budget(size_t units);
void screen_convert_backup_test_set_step_budget(size_t units) {
	cb_test_step_budget = units;
}

/* UI card 09 hooks. The working stage as drawn above the bar (-2 and "" when
 * not working), the two row status words (NULL = none drawn), and the
 * layout that BOTH render2D and the pointer hit-test use. */
int screen_convert_backup_test_stage(char* label, size_t cap) {
	char buf[96];
	int pct = cb_stage_label(buf, sizeof(buf));
	if(label && cap)
		snprintf(label, cap, "%s", buf);
	return pct;
}
void screen_convert_backup_test_rows(const char** name, const char** name_status,
									 const char** backup_status) {
	*name = cb_name;
	*name_status = cb_name_status().text;
	*backup_status = cb_backup_status().text;
}
/* rects: card, title, name row, backup row, bar, then button 0..2, each
 * {x, y, w, h}; returns the button count. */
int screen_convert_backup_test_layout(int width, int height, int rects[8][4]) {
	struct cb_layout l;
	cb_layout(width, height, &l);
	const struct menu_rect* r[8] = {&l.card,	  &l.title,		&l.name,
									&l.backup,	  &l.bar,		&l.button[0],
									&l.button[1], &l.button[2]};
	for(int k = 0; k < 8; k++) {
		rects[k][0] = r[k]->x;
		rects[k][1] = r[k]->y;
		rects[k][2] = r[k]->w;
		rects[k][3] = r[k]->h;
	}
	return l.buttons;
}
/* wave 2b: {body x, first body line top, body width, step line top}. */
void screen_convert_backup_test_body(int width, int height, int out[4]);
void screen_convert_backup_test_body(int width, int height, int out[4]) {
	struct cb_layout l;
	cb_layout(width, height, &l);
	out[0] = l.body_x;
	out[1] = l.body_y;
	out[2] = l.body_w;
	out[3] = l.stage.y;
}
/* wave 2b: the size body line k of the card on screen is drawn at, and
 * whether it is drawn whole at that size. */
int screen_convert_backup_test_line_size(int width, int height, int k, bool* whole);
int screen_convert_backup_test_line_size(int width, int height, int k, bool* whole) {
	struct cb_layout l;
	cb_layout(width, height, &l);
	const char* title;
	char lines[3][192];
	int count = 0;
	cb_title_and_lines(&title, lines, &count);
	if(k < 0 || k >= count)
		return 0;
	int size = cb_body_size(lines[k], l.body_w);
	*whole = gutil_font_width(lines[k], size) <= l.body_w;
	return size;
}
/* The button the pointer hit-test answers at (x, y), or -1. */
int screen_convert_backup_test_hit(float x, float y) {
	bool was = cb_pointer_available;
	float px = cb_pointer_x, py = cb_pointer_y;
	cb_pointer_available = true;
	cb_pointer_x = x;
	cb_pointer_y = y;
	int k = cb_pointer_button();
	cb_pointer_available = was;
	cb_pointer_x = px;
	cb_pointer_y = py;
	return k == GUTIL_MENU_TARGET_NONE ? -1 : k;
}
/* The hint row as laid out for `f` at the frame size: label per cell. */
int screen_convert_backup_test_hints(const struct input_player_frame* f,
									 int width, int height,
									 const char* labels[5], bool* fits) {
	struct cb_layout l;
	cb_layout(width, height, &l);
	struct gutil_hint_row row;
	bool ok = cb_hint_row(f, &l, &row);
	*fits = ok;
	if(!ok)
		return 0;
	static const char* names[3];
	/* Re-derive the caller items' labels in the order cb_hint_row built. */
	int n = 0;
	if(l.buttons > 1 || cb_is_working())
		names[n++] = "Move";
	names[n++] = "Select";
	names[n++] = cb_is_working() ? "Cancel" : "Back";
	for(int k = 0; k < row.count && k < 5; k++)
		labels[k] = row.cells[k].item >= 0 && row.cells[k].item < n
			? names[row.cells[k].item] : NULL;
	return row.count;
}

int screen_convert_backup_test_percent(void) { return cb_progress_percent(); }

/* Arm a world_copy fault seam on the NEXT copy this screen creates. */
void screen_convert_backup_test_set_fault(int fault, size_t successes) {
	cb_test_fault = (enum world_copy_fault)fault;
	cb_test_fault_after = successes;
}

/* world_copy_step calls made by the last tick (the per-frame bound). */
unsigned screen_convert_backup_test_steps_last_tick(void) {
	return cb_test_steps_this_tick;
}

/* Did the temp tree still exist when the copy object was destroyed? */
bool screen_convert_backup_test_temp_left_at_destroy(void) {
	return cb_test_temp_left_at_destroy;
}
#endif
