/*
	Copyright (c) 2026 CaveWii_v2 contributors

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

#ifndef PLATFORM_AUDIO_MIX_H
#define PLATFORM_AUDIO_MIX_H

/*
	S0 playback math — Beta 1.7.3 rules, pure and header-only so both
	backends share one implementation and test_audio_env pins the exact
	production formulas (the combat.h precedent). Decompile 740c583 is the
	spec for every constant.
*/

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

/* Audible range: 16 blocks, LINEARLY extended by volume above 1.0 — volume
   over 1 is a RANGE multiplier, never a gain (explosion vol 4.0F = 64
   blocks). [740c583: SoundManager.playSound "rolloff = 16, if vol > 1
   rolloff *= vol"; RenderGlobal.playSound culls at the same 16*max(1,vol)] */
static inline float audio_range(float vol) {
	return 16.0F * (vol > 1.0F ? vol : 1.0F);
}

/* Linear fade to zero at the range — paulscode attenuation MODEL 2 (linear),
   not inverse-square. [740c583: SoundManager.playSound attModel 2] */
static inline float audio_distance_gain(float dist, float vol) {
	float range = audio_range(vol);
	float g = 1.0F - dist / range;
	return g < 0.0F ? 0.0F : (g > 1.0F ? 1.0F : g);
}

/* Playback loudness: volume clamped to 1.0 THEN scaled by the master option.
   [740c583: SoundManager.playSound "if(volume > 1) volume = 1; volume *=
   options.soundVolume"] */
static inline float audio_loudness(float vol, float master) {
	if(vol > 1.0F)
		vol = 1.0F;
	if(vol < 0.0F)
		vol = 0.0F;
	return vol * master;
}

/* The 2D/UI FX path: clamp to 1, then QUARTER volume, then master — playing
   random.click through the world path would be 4x too loud.
   [740c583: SoundManager.playSoundFX "volume *= 0.25F"] */
static inline float audio_ui_loudness(float vol, float master) {
	return audio_loudness(vol, master) * 0.25F;
}

/* Pitch is UNCLAMPED: playback rate = native rate * pitch. Call-site
   formulas legitimately exceed 2.0 (fizz ~2.6-3.4, pop up to ~3.4) — the
   0.5..2.0 clamp is from later versions, not b1.7.3.
   [740c583: SoundManager.playSound sets source pitch with no clamp] */
static inline float audio_playback_rate(float native_rate, float pitch) {
	return native_rate * pitch;
}

/* Camera-relative pan in [-1, 1] from the horizontal offset to the sound and
   the camera azimuth (engine convention: forward = (sin yaw, cos yaw), the
   camera_ray_pick basis in main.c). 0 = centered (also for a sound at the
   listener). Beta ran a real 3D panner; this azimuth sin is the documented
   mono+pan T2 stand-in (docs/deviations.md). */
static inline float audio_pan(float dx, float dz, float cam_yaw_rad) {
	if(dx * dx + dz * dz < 1.0e-6F)
		return 0.0F;
	/* Handedness (adversarial review F2): forward = (sin rx, ., cos rx) and
	 * cglm's RIGHT-handed lookat makes screen-right s = f x up =
	 * (-cos rx, 0, sin rx), so a sound's screen-rightness is
	 * d.s = -sin(atan2(dx,dz) - rx). The unnegated form panned every sound
	 * to the WRONG side; pinned by the facing-+Z/-X-source test assertion. */
	return sinf(cam_yaw_rad - atan2f(dx, dz));
}

/* Split one gain into L/R by pan. SUBTLE by design: the far ear is dimmed by
   at most AUDIO_PAN_DEPTH, the near ear stays at the full mono gain, so the
   mix never gets louder than the faithful mono loudness. */
#define AUDIO_PAN_DEPTH 0.5F
static inline void audio_pan_gains(float pan, float gain, float* l, float* r) {
	if(pan > 1.0F)
		pan = 1.0F;
	if(pan < -1.0F)
		pan = -1.0F;
	*l = gain * (pan > 0.0F ? 1.0F - AUDIO_PAN_DEPTH * pan : 1.0F);
	*r = gain * (pan < 0.0F ? 1.0F + AUDIO_PAN_DEPTH * pan : 1.0F);
}

/* SPLIT-SOUND (local split-screen only; an ADDITION -- Beta has no split).
   Beta's SoundManager has ONE listener: the player. With two local players
   sharing one speaker pair there is one listener PER PANE, tagged with the
   world (dimension payload) that pane shows. A positional sound carries the
   world it happened in and is matched ONLY against listeners in that world;
   each match is evaluated with the SAME Beta rule above (16*max(1,vol)
   range, linear model-2 falloff, min(vol,1)*master loudness) and the
   LOUDEST single result is played, panned by THAT listener's look -- never
   a sum, so a sound is never louder than the faithful mono loudness at the
   nearest player. A tie keeps the lower listener index (player 1). A NULL
   world on either side matches everything (an untagged caller).
   Panes are stacked top/bottom, so a per-pane L/R bias would carry no
   spatial meaning; the winner's own azimuth pan is used instead.
   The single-listener path (full screen, online) never calls these: audio.c
   keeps its original camera expressions behind one branch. */
#define AUDIO_SPLIT_LISTENERS 2
/* Fairness floor for the shared 16-voice pool: a listener holding this many
   voices or fewer is never robbed by the OTHER listener's sounds. */
#define AUDIO_SPLIT_VOICE_SHARE 4
struct audio_listener {
	float pos[3];
	float yaw_rad;
	const void* world_tag; /* opaque world tag, equality only */
};
struct audio_listener_pick {
	int winner;	/* -1: no listener is in this sound's world */
	bool heard;	/* some matching listener is inside the Beta range */
	float gain, dx, dz, yaw_rad; /* the winner's (pan inputs) */
};
static inline bool audio_listener_hears(const struct audio_listener* l,
										const void* world) {
	return !world || !l->world_tag || l->world_tag == world;
}
/* Gain only, no pan (all the trigger cull needs). */
static inline struct audio_listener_pick
audio_listeners_pick(const struct audio_listener* ls, unsigned n,
					 const void* world, const float pos[3], float vol,
					 float master) {
	struct audio_listener_pick p = {.winner = -1};
	for(unsigned i = 0; i < n && i < AUDIO_SPLIT_LISTENERS; i++) {
		if(!audio_listener_hears(&ls[i], world))
			continue;
		float dx = pos[0] - ls[i].pos[0];
		float dy = pos[1] - ls[i].pos[1];
		float dz = pos[2] - ls[i].pos[2];
		float dist = sqrtf(dx * dx + dy * dy + dz * dz);
		float gain = audio_loudness(vol, master) * audio_distance_gain(dist, vol);
		if(p.winner < 0 || gain > p.gain) {
			p.winner = (int)i;
			p.gain = gain;
			p.dx = dx;
			p.dz = dz;
			p.yaw_rad = ls[i].yaw_rad;
		}
		if(dist < audio_range(vol))
			p.heard = true;
	}
	return p;
}
/* Gain plus the winner's pan. Returns the winning listener, or -1 when no
   listener of the sound's world has it inside the Beta range (the
   RenderGlobal.playSound trigger cull); l and r are always written (zero
   gain when no listener is in that world). */
static inline int audio_listeners_gains(const struct audio_listener* ls,
										unsigned n, const void* world,
										const float pos[3], float vol,
										float master, float* l, float* r) {
	struct audio_listener_pick p
		= audio_listeners_pick(ls, n, world, pos, vol, master);
	if(p.winner < 0) {
		*l = *r = 0.0F;
		return -1;
	}
	audio_pan_gains(audio_pan(p.dx, p.dz, p.yaw_rad), p.gain, l, r);
	return p.heard ? p.winner : -1;
}

/* Voice stealing for a POSITIONAL sound with two listeners (the
   single-listener pool, and every UI/global start, keep the round-robin
   SoundManager sound_N cycle untouched). A free slot is taken first (lowest
   index, as before). Otherwise the QUIETEST eligible positional voice is
   stolen (oldest on a tie). Never eligible:
     - a NON-POSITIONAL (UI/global: menu cue, portal trigger) voice -- a
       positional sound never preferentially evicts one (the old allocator
       treated it like any other slot, and still does as the fallback);
     - a voice whose owner (the listener hearing it loudest) is the OTHER
       listener while that listener holds no more than `share` voices: one
       player's sound storm can never evict the other player's last voices.
   A positional voice no listener hears (owner < 0) is eligible (gain 0).
   Returns -1 when nothing is eligible (e.g. a pool of UI voices): the
   caller then uses the original round-robin steal. */
#define AUDIO_SPLIT_STEAL_SPARES_GLOBAL 1
struct audio_steal_voice {
	bool active;
	bool global; /* non-positional (UI/FX path) */
	int owner;
	float gain;
	uint32_t seq;
};
static inline bool audio_steal_quieter(const struct audio_steal_voice* a,
									   const struct audio_steal_voice* b) {
	return a->gain < b->gain
		|| (a->gain == b->gain && (int32_t)(a->seq - b->seq) < 0);
}
static inline int audio_steal_pick(const struct audio_steal_voice* v,
								   unsigned n, int requester, unsigned share) {
	unsigned count[AUDIO_SPLIT_LISTENERS] = {0};
	for(unsigned k = 0; k < n; k++) {
		if(!v[k].active)
			return (int)k;
		if(!v[k].global && v[k].owner >= 0 && v[k].owner < AUDIO_SPLIT_LISTENERS)
			count[v[k].owner]++;
	}
	int best = -1;
	for(unsigned k = 0; k < n; k++) {
		if(v[k].global)
			continue; /* UI/global: never preferentially evicted */
		int o = v[k].owner;
		if(o >= 0 && o < AUDIO_SPLIT_LISTENERS && o != requester
		   && count[o] <= share)
			continue; /* the other player's protected floor */
		if(best < 0 || audio_steal_quieter(&v[k], &v[best]))
			best = (int)k;
	}
	return best;
}

#endif
