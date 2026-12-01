/* Controller menu state without renderer/texture dependencies. */
#ifndef MENU_FOCUS_H
#define MENU_FOCUS_H
#include <stdbool.h>
#include <stdint.h>

/* Pointer loss retains selection; navigation wins until the pointer moves. */
struct gutil_menu_focus {
	bool initialized, pointer_valid, pointer_owner;
	float x, y;
};
bool gutil_menu_pointer_focus(struct gutil_menu_focus* focus, bool valid,
	float x, float y, bool navigating);

/* POINTER-FOCUS: has the sprite ARRIVED since the last direction press?
 * gutil_menu_pointer_focus above deliberately gives a pointer that becomes
 * valid after directional use no ownership ("validity alone never steals"),
 * and measures movement only from where it re-appeared. So a Remote that was
 * pointed away during the D-pad presses and is then aimed at a list row kept
 * the DIRECTIONAL origin, and one click fired the focused Play / Apply
 * instead of choosing the row under the sprite.
 * This tracker answers the narrower question the list screens need: true
 * once the sprite, after the last direction press, RE-APPEARED (invalid ->
 * valid) at least GUTIL_MENU_POINTER_JITTER away from where it was last seen
 * -- or was never seen on this screen. An IR dropout with the sprite
 * unmoved is therefore NOT an arrival (the rule above holds), a re-appearance
 * on the direction frame itself is not one either, and a direction press
 * clears it. A sprite that stays valid is not this tracker's business: the
 * movement threshold above already covers it. Zero-initialise on entry. */
struct gutil_menu_arrival {
	bool seen, pointer_valid, arrived;
	float x, y;
};
bool gutil_menu_pointer_arrived(struct gutil_menu_arrival* arrival, bool valid,
	float x, float y, bool navigating);

struct gutil_menu_repeat {
	int direction;
	float remaining;
};
/* Direction 0 releases. First repeat after 350ms, then 10Hz. */
int gutil_menu_repeat_step(struct gutil_menu_repeat* repeat, int direction,
	float dt);

/* ---- THE SETTLED-POINTER RULE, built once (UI card 10 r3, lead decision
 * 2026-11-19; the standard for cards 11-16). ADDITIVE: nothing above changes.
 *
 * One `struct gutil_settle` per OWNER and per screen/dialog (zero it when the
 * screen or dialog opens; a split pane keeps its own). Call
 * gutil_settled_activate ONCE per frame, after the caller's D-pad navigation,
 * with this frame's facts. It returns the index to activate, or -1.
 *
 *   hovered  the enabled target under the pointer, or -1 (blank space, the
 *            card, the hint row, a legend, a disabled target)
 *   focused  in/out: the caller's ONE highlight. Written only on a loss frame
 *            (-> safe) and on a settled pointer press (-> the hovered target).
 *   safe     the declared safe target (Back / Try again / Resume ...), or -1
 *            for "keep the highlight" on a loss frame
 *   destructive_mask  bit k set = target k loses data or ends a session
 *
 * The whole pointer checklist:
 *  1. Pointer valid: ONLY the hovered target may act, and only when the
 *     pointer already rested on it at the end of the previous frame with A up
 *     (>= 1 full settled frame) and this frame's A is a fresh press. The
 *     D-pad-focused target never acts while the pointer is on screen: when
 *     the highlight is NOT on the hovered target (the D-pad moved it away),
 *     that press only brings the highlight back under the pointer and acts
 *     on nothing (Astra D2-destructive ruling B, kept for every target);
 *     the next fresh press acts on it.
 *  2. The frame the pointer enters a target (or is first seen, or comes
 *     back) never activates, whatever A does.
 *  3. Pointer valid over no target: -1. No directional fallback.
 *  4. The LOSS frame (valid last frame, invalid now): A and the D-pad are
 *     ignored, the highlight ends on `safe`, and nothing activates until A has
 *     been seen up again. gutil_settle_lost() tells the caller BEFORE its
 *     navigation that this is that frame, so the D-pad moves nothing. After
 *     a reacquire the pointer must settle again (rule 2).
 *  5. Pointer invalid (Remote lowered, Classic, GameCube): A activates the
 *     focused target. A destructive one also needs to have been the focused
 *     target at the end of the previous pointer-less frame with A up (a
 *     D-pad move and A in one frame never answer it).
 *  6. Split: per-owner state -- one struct per owner, fed only that owner's
 *     frame and pane-local pointer.
 * Pure: reads and writes only its arguments. */
struct gutil_settle {
	bool pointer_valid; /* last frame's pointer validity */
	bool armed;			/* last frame ended valid, on `target`, A up */
	bool focus_armed;	/* last frame ended pointer-less (not the loss frame),
						 * `focus` highlighted, A up */
	bool need_release;	/* a loss happened; A not seen up since */
	int target;			/* last frame's hovered target, -1 none */
	int focus;			/* last frame's highlight while pointer-less */
};
#define GUTIL_SETTLE_NONE (-1)
/* gutil_settle_lost: true on the pointer-loss frame; ask before applying
 * D-pad navigation. Both are static inline (pure, no renderer), so every
 * narrow test pool that compiles a screen gets them without a link
 * dependency on gui_util.c. */
static inline bool gutil_settle_lost(const struct gutil_settle* settle, bool pointer_valid) {
	return settle && settle->pointer_valid && !pointer_valid;
}

static inline int gutil_settled_activate(struct gutil_settle* settle, bool pointer_valid,
						   int hovered_index, int* focused_index,
						   bool a_pressed, bool a_held,
						   int declared_safe_index, uint32_t destructive_mask) {
	if(!settle)
		return GUTIL_SETTLE_NONE;
	bool a_up = !a_pressed && !a_held;
	int focused = focused_index ? *focused_index : GUTIL_SETTLE_NONE;
	int result = GUTIL_SETTLE_NONE;

	if(gutil_settle_lost(settle, pointer_valid)) {
		/* (4) the loss frame: nothing acts, the highlight is the safe one */
		if(focused_index && declared_safe_index >= 0)
			*focused_index = declared_safe_index;
		*settle = (struct gutil_settle) {
			.pointer_valid = false, .need_release = !a_up,
			.target = GUTIL_SETTLE_NONE, .focus = GUTIL_SETTLE_NONE};
		return GUTIL_SETTLE_NONE;
	}
	if(a_up)
		settle->need_release = false;

	if(pointer_valid) {
		/* (1) (2) (3): only a target the pointer already rested on */
		if(a_pressed && !settle->need_release && hovered_index >= 0
		   && settle->pointer_valid && settle->armed
		   && settle->target == hovered_index) {
			/* the highlight is elsewhere (the D-pad moved it): this press
			 * only brings it back under the pointer */
			if(focused_index && *focused_index != hovered_index)
				*focused_index = hovered_index;
			else
				result = hovered_index;
		}
		settle->armed = hovered_index >= 0 && a_up;
		settle->target = hovered_index >= 0 ? hovered_index : GUTIL_SETTLE_NONE;
		settle->focus_armed = false;
		settle->focus = GUTIL_SETTLE_NONE;
	} else {
		/* (5) D-pad + A */
		bool destructive = focused >= 0 && focused < 32
			&& (destructive_mask & ((uint32_t)1 << focused));
		if(a_pressed && !settle->need_release && focused >= 0
		   && (!destructive
			   || (settle->focus_armed && settle->focus == focused)))
			result = focused;
		settle->focus_armed = focused >= 0 && a_up;
		settle->focus = focused;
		settle->armed = false;
		settle->target = GUTIL_SETTLE_NONE;
	}
	settle->pointer_valid = pointer_valid;
	return result;
}
#endif
