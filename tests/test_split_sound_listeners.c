/* SPLIT-SOUND: in local split-screen, one listener per pane, tagged by the
 * world that pane shows. A positional sound is matched only against the
 * listeners of ITS world, with Beta's 16*max(1,vol) linear falloff, and the
 * louder single result plays (never a sum), panned by that player's look.
 * The shared 16-voice pool steals the quietest voice, with a per-listener
 * floor so one player's sound storm cannot evict the other player.
 * One listener (full screen, online) must stay bit-identical to the
 * pre-change camera-relative math and the round-robin steal.
 *
 * Runs the REAL shared voice logic (audio.c compiled into this TU behind a
 * recording backend double, the test_menu_sound_events pattern).
 *
 * RED/GREEN: the shims below let the same test build on
 *  - the base tree (no split listener at all: every split call is a no-op,
 *    which is today's behaviour, audio listens only at player 1), and
 *  - the round-1 tree (one untagged P2 listener, live only while both panes
 *    show the same world, exactly as round 1's main.c wired it; round-robin
 *    stealing).
 * Each failing section prints RED and the run exits 1. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "platform/audio.h"
#include "platform/audio_mix.h"
#undef PLATFORM_PC
static uint32_t audio_backend_music_last_dur_ms(void) { return 0; }
#include "../source/platform/audio.c"
#include "support/audio_deferred_stubs.h"

#if !defined(AUDIO_SPLIT_LISTENERS)
#define SPLIT_SOUND_TREE "base (no split listener)"
static bool shim_split;
static void audio_split_listeners_set(bool active, const void* w0, vec3 pos1,
	float yaw1, const void* w1) {
	(void)w0, (void)pos1, (void)yaw1, (void)w1;
	shim_split = active;
}
static void audio_set_world_resolver(const void* (*fn)(void)) { (void)fn; }
static void audio_play3d_world(const void* w, uint16_t id, vec3 pos, float vol,
	float pitch) {
	(void)w;
	audio_play3d(id, pos, vol, pitch);
}
#elif !defined(AUDIO_SPLIT_VOICE_SHARE)
#define SPLIT_SOUND_TREE "round 1 (one untagged P2 listener, same world only)"
static void audio_split_listeners_set(bool active, const void* w0, vec3 pos1,
	float yaw1, const void* w1) {
	audio_split_listener_set(active && w0 == w1, pos1, yaw1);
}
static void audio_set_world_resolver(const void* (*fn)(void)) { (void)fn; }
static void audio_play3d_world(const void* w, uint16_t id, vec3 pos, float vol,
	float pitch) {
	(void)w;
	audio_play3d(id, pos, vol, pitch);
}
#else
#define SPLIT_SOUND_TREE "round 2 (per-pane world-tagged listeners)"
#endif

#define AUDIO_SPLIT_VOICE_SHARE_TEST 4 /* the floor the round-2 design promises */
static unsigned starts;
static int last_slot = -1;
static float last_l, last_r;
static float gain_l[16], gain_r[16];
static int slot_tag[16]; /* who the test says each voice belongs to */
static int cur_tag;
static unsigned reds;

static bool audio_backend_init(void) { return true; }
static void audio_backend_shutdown(void) {}
static void audio_backend_voice_start(int slot, const struct audio_sample* smp,
	float rate, float l, float r) {
	assert(slot >= 0 && slot < 16 && smp && rate == 48000.0F);
	starts++;
	last_slot = slot;
	last_l = gain_l[slot] = l;
	last_r = gain_r[slot] = r;
	slot_tag[slot] = cur_tag;
}
static void audio_backend_voice_gain(int slot, float l, float r) {
	gain_l[slot] = l;
	gain_r[slot] = r;
}
static bool audio_backend_voice_playing(int slot) { (void)slot; return true; }
static void audio_backend_stop_all(void) {}
static void audio_backend_music_start(const int16_t* pcm, uint32_t frames, float rate, float gain) {
	(void)pcm, (void)frames, (void)rate, (void)gain;
}
static void audio_backend_music_gain(float gain) { (void)gain; }
static bool audio_backend_music_playing(void) { return false; }
static bool audio_backend_music_drained(void) { return true; }
static void audio_backend_music_stop(void) {}
static uint32_t audio_backend_music_native_rate(void) { return 0; }
void audio_registry_note_voice_started(int slot, const struct audio_sample* smp) {
	(void)slot, (void)smp;
}
void audio_registry_load(void) {}
const struct audio_sample* audio_registry_pick(uint16_t id) {
	(void)id;
	static const int16_t pcm[] = {0, 1, 0};
	static const struct audio_sample sample = {.pcm = pcm, .frames = 3, .rate = 48000};
	return &sample;
}

/* The pre-change formula, written out independently: gain and pan against ONE
 * camera. Single-listener results must equal this bit for bit. */
static void ref_gains(vec3 cam, float yaw_deg, vec3 pos, float vol, float master,
	float* l, float* r) {
	float dx = pos[0] - cam[0], dy = pos[1] - cam[1], dz = pos[2] - cam[2];
	float dist = sqrtf(dx * dx + dy * dy + dz * dz);
	float gain = audio_loudness(vol, master) * audio_distance_gain(dist, vol);
	audio_pan_gains(audio_pan(dx, dz, glm_rad(yaw_deg)), gain, l, r);
}

/* Two worlds (the dimension payloads' terrain pointers, opaque tags). */
static const int WORLD_A_OBJ = 1, WORLD_B_OBJ = 2;
static const void* const WORLD_A = &WORLD_A_OBJ;
static const void* const WORLD_B = &WORLD_B_OBJ;
static const void* s_selected_world; /* the "world view" a local play is in */
static const void* selected_world(void) { return s_selected_world; }

static void play(vec3 pos, float vol) {
	audio_play3d(SOUND_RANDOM_CLICK, pos, vol, 1.0F);
}

#define RED_IF(cond, ...) do { if(cond) { printf("RED: " __VA_ARGS__); \
	printf("\n"); reds++; goto section_end; } } while(0)

static vec3 p1 = {0.0F, 64.0F, 0.0F};
static vec3 p2 = {200.0F, 40.0F, -150.0F}; /* P2 off mining, 250 blocks away */
static const float yaw1 = 30.0F, yaw2 = -100.0F;

static void reset_audio(void) {
	audio_stop_all();
	starts = 0;
	memset(slot_tag, 0, sizeof slot_tag);
	audio_split_listeners_set(false, NULL, p2, yaw2, NULL);
	audio_update(p1, yaw1);
}

/* A. One listener + same-world split (round-1 scope). */
static void section_same_world(void) {
	reset_audio();
	float rl, rr;
	vec3 s1 = {5.0F, 66.0F, -3.0F};
	play(s1, 1.0F);
	assert(starts == 1);
	ref_gains(p1, yaw1, s1, 1.0F, 1.0F, &rl, &rr);
	assert(last_l == rl && last_r == rr);
	vec3 s2 = {-40.0F, 70.0F, 20.0F};
	play(s2, 4.0F); /* explosion range 64 */
	assert(starts == 2);
	ref_gains(p1, yaw1, s2, 4.0F, 1.0F, &rl, &rr);
	assert(last_l == rl && last_r == rr);
	vec3 near_p2 = {p2[0] + 2.0F, p2[1], p2[2] + 1.0F};
	play(near_p2, 1.0F); /* split off: culled beyond 16 of P1 */
	assert(starts == 2);

	audio_split_listeners_set(true, WORLD_A, p2, yaw2, WORLD_A);
	audio_update(p1, yaw1);
	play(near_p2, 1.0F);
	RED_IF(starts != 3, "same world: P2-only sound silent (starts=%u, want 3)", starts);
	int v_p2 = last_slot;
	ref_gains(p2, yaw2, near_p2, 1.0F, 1.0F, &rl, &rr);
	assert(last_l == rl && last_r == rr);
	play(s1, 1.0F); /* nearer P1 -> exactly P1's old result */
	ref_gains(p1, yaw1, s1, 1.0F, 1.0F, &rl, &rr);
	assert(last_l == rl && last_r == rr);
	/* loudest, never a sum; tie -> P1 */
	vec3 mid = {6.0F, 64.0F, 0.0F}, p2b = {9.0F, 64.0F, 0.0F}, p2c = {12.0F, 64.0F, 0.0F};
	audio_split_listeners_set(true, WORLD_A, p2b, yaw2, WORLD_A);
	audio_update(p1, yaw1);
	play(mid, 1.0F);
	ref_gains(p2b, yaw2, mid, 1.0F, 1.0F, &rl, &rr);
	assert(last_l == rl && last_r == rr && fmaxf(last_l, last_r) <= 1.0F);
	audio_split_listeners_set(true, WORLD_A, p2c, yaw2, WORLD_A);
	audio_update(p1, yaw1);
	play(mid, 1.0F);
	ref_gains(p1, yaw1, mid, 1.0F, 1.0F, &rl, &rr);
	assert(last_l == rl && last_r == rr);
	/* per-frame follow: P2 walks 30 away -> the voice fades to 0 */
	audio_split_listeners_set(true, WORLD_A, p2, yaw2, WORLD_A);
	audio_update(p1, yaw1);
	ref_gains(p2, yaw2, near_p2, 1.0F, 1.0F, &rl, &rr);
	assert(gain_l[v_p2] == rl && gain_r[v_p2] == rr);
	vec3 p2_far = {p2[0] + 30.0F, p2[1], p2[2]};
	audio_split_listeners_set(true, WORLD_A, p2_far, yaw2, WORLD_A);
	audio_update(p1, yaw1);
	assert(gain_l[v_p2] == 0.0F && gain_r[v_p2] == 0.0F);
	unsigned before = starts;
	vec3 nowhere = {-500.0F, 64.0F, 500.0F};
	play(nowhere, 1.0F);
	assert(starts == before);
	/* split off again: the exact single-listener result */
	audio_split_listeners_set(false, NULL, p2, yaw2, NULL);
	audio_update(p1, yaw1);
	ref_gains(p1, yaw1, near_p2, 1.0F, 1.0F, &rl, &rr);
	assert(gain_l[v_p2] == rl && gain_r[v_p2] == rr);
	play(near_p2, 1.0F);
	assert(starts == before);
	/* UI path ignores listeners */
	audio_split_listeners_set(true, WORLD_A, p2, yaw2, WORLD_A);
	audio_update(p1, yaw1);
	audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
	assert(last_l == audio_ui_loudness(1.0F, 1.0F) && last_r == last_l);
	puts("ok A same world: 1 listener bit-identical, P2 heard at P2's distance+pan, "
		 "loudest-not-sum, tie->P1, per-frame follow, cull, UI unchanged");
section_end:;
}

/* B. Different dimensions: each player hears ITS world, panned by its look. */
static void section_dimensions(void) {
	reset_audio();
	float rl, rr;
	audio_set_world_resolver(selected_world);
	audio_split_listeners_set(true, WORLD_A, p2, yaw2, WORLD_B);
	audio_update(p1, yaw1);
	/* B1. P2's OWN mining tick (client-local audio_play3d, world view B) at
	 * P2's raw Nether coordinates: heard at P2's distance and P2's pan. */
	vec3 dig = {p2[0] + 1.5F, p2[1] + 0.5F, p2[2] - 1.0F};
	s_selected_world = WORLD_B;
	play(dig, 0.25F);
	RED_IF(starts != 1, "other dimension: P2's own dig tick silent (starts=%u, want 1)", starts);
	ref_gains(p2, yaw2, dig, 0.25F, 1.0F, &rl, &rr);
	assert(last_l == rl && last_r == rr);
	/* B2. A server sound applied into world B: real position, P2's pan
	 * (round 1 re-expressed it into P1's frame and kept P1's yaw). */
	vec3 brk = {p2[0] - 3.0F, p2[1], p2[2] + 2.0F};
	audio_play3d_world(WORLD_B, SOUND_RANDOM_CLICK, brk, 1.0F, 1.0F);
	RED_IF(starts != 2, "other dimension: server sound in P2's world silent");
	ref_gains(p2, yaw2, brk, 1.0F, 1.0F, &rl, &rr);
	RED_IF(last_l != rl || last_r != rr, "other dimension: server sound not panned by P2's look");
	/* B3. Isolation: P1 stands in world A at the very coordinates of a
	 * world-B sound; P1 must not hear it, P2 (far) must not hear world A. */
	vec3 p2_here = {0.0F, 64.0F, 0.0F};
	audio_split_listeners_set(true, WORLD_A, p2_here, yaw2, WORLD_B);
	audio_update(p1, yaw1);
	vec3 at_p1 = {3.0F, 64.0F, 1.0F};
	audio_play3d_world(WORLD_B, SOUND_RANDOM_CLICK, at_p1, 1.0F, 1.0F);
	ref_gains(p2_here, yaw2, at_p1, 1.0F, 1.0F, &rl, &rr);
	RED_IF(last_l != rl || last_r != rr, "isolation: world-B sound used P1 (world A) for gain/pan");
	audio_split_listeners_set(true, WORLD_A, p2, yaw2, WORLD_B);
	audio_update(p1, yaw1);
	unsigned before = starts;
	vec3 near_p2_in_a = {p2[0] + 1.0F, p2[1], p2[2]};
	audio_play3d_world(WORLD_A, SOUND_RANDOM_CLICK, near_p2_in_a, 1.0F, 1.0F);
	RED_IF(starts != before, "isolation: world-A sound heard by P2 in world B");
	s_selected_world = WORLD_A;
	play(near_p2_in_a, 1.0F);
	RED_IF(starts != before, "isolation: local world-A play heard by P2 in world B");
	/* B4. Per-frame re-gain keeps the world binding. */
	int v = -1;
	s_selected_world = WORLD_B;
	play(dig, 1.0F);
	v = last_slot;
	vec3 p1_on_dig = {dig[0], dig[1], dig[2]}; /* P1 walks onto the same coords in A */
	audio_update(p1_on_dig, yaw1);
	ref_gains(p2, yaw2, dig, 1.0F, 1.0F, &rl, &rr);
	RED_IF(gain_l[v] != rl || gain_r[v] != rr, "per-frame: world-B voice re-gained against P1 in world A");
	puts("ok B dimensions: P2's own dig + server sounds heard at P2's distance and pan "
		 "in P2's world; no cross-world hearing (trigger or per-frame)");
section_end:
	s_selected_world = NULL;
	audio_set_world_resolver(NULL);
}

static unsigned count_tag(int tag) {
	unsigned n = 0;
	for(int k = 0; k < 16; k++)
		n += s_voices[k].active && slot_tag[k] == tag;
	return n;
}

/* C. Saturation fairness on the shared 16-voice pool. */
static void section_saturation(void) {
	reset_audio();
	audio_split_listeners_set(true, WORLD_A, p2, yaw2, WORLD_A);
	audio_update(p1, yaw1);
	/* P1 has 6 sounds going near P1. */
	cur_tag = 1;
	for(int i = 0; i < 6; i++)
		play((vec3) {1.0F + i, 64.0F, 0.0F}, 1.0F);
	/* P2 mines/fights: 60 loud sounds right at P2. */
	cur_tag = 2;
	for(int i = 0; i < 60; i++)
		play((vec3) {p2[0] + 0.5F, p2[1], p2[2] + (float)(i % 3)}, 1.0F);
	unsigned kept = count_tag(1);
	RED_IF(kept < AUDIO_SPLIT_VOICE_SHARE_TEST, "saturation: P2 spam left P1 %u voices (floor %u)",
		   kept, (unsigned)AUDIO_SPLIT_VOICE_SHARE_TEST);
	/* P1 still gets a new sound in, by stealing P2's quietest. */
	cur_tag = 1;
	unsigned n0 = starts;
	play((vec3) {0.5F, 64.0F, 0.5F}, 1.0F);
	RED_IF(starts != n0 + 1 || slot_tag[last_slot] != 1 || count_tag(1) < kept,
		   "saturation: new P1 sound did not get a voice");
	puts("ok C saturation: P1 keeps its floor under a P2 storm and can still start");
	/* Quietest-first: fill with P2 voices of rising distance, then one more. */
	reset_audio();
	audio_split_listeners_set(true, WORLD_A, p2, yaw2, WORLD_A);
	audio_update(p1, yaw1);
	cur_tag = 2;
	int quiet = -1;
	for(int i = 0; i < 16; i++) {
		play((vec3) {p2[0] + (i == 9 ? 15.0F : 1.0F + 0.1F * i), p2[1], p2[2]}, 1.0F);
		if(i == 9)
			quiet = last_slot;
	}
	cur_tag = 3;
	play((vec3) {p2[0], p2[1], p2[2] + 0.5F}, 1.0F);
	RED_IF(last_slot != quiet, "saturation: stole slot %d, not the quietest %d", last_slot, quiet);
	puts("ok C quietest voice is stolen first");

	/* C3 (Astra r2): a UI/global cue is never preferentially evicted by a
	 * positional sound. 16 loud positional voices near P1, then a UI cue
	 * (fixed gain 0.25 -- quieter than all of them), then more positional
	 * sounds: the cue must survive every one of them. */
	reset_audio();
	audio_split_listeners_set(true, WORLD_A, p2, yaw2, WORLD_A);
	audio_update(p1, yaw1);
	cur_tag = 1;
	for(int i = 0; i < 16; i++)
		play((vec3) {1.0F + 0.1F * i, 64.0F, 0.0F}, 1.0F);
	cur_tag = 9;
	audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
	int ui = last_slot;
	assert(!s_voices[ui].positional && last_l == audio_ui_loudness(1.0F, 1.0F));
	cur_tag = 1;
	for(int i = 0; i < 40; i++) {
		play((vec3) {0.5F, 64.0F, 0.1F * (float)(i % 5)}, 1.0F);
		RED_IF(last_slot == ui, "saturation: positional sound #%d stole the UI/global cue", i);
	}
	assert(s_voices[ui].active && !s_voices[ui].positional && slot_tag[ui] == 9);
	/* A pool of ONLY UI voices: a positional start falls back to the old
	 * round-robin steal (still gets a voice; no -1 slot). */
	reset_audio();
	audio_split_listeners_set(true, WORLD_A, p2, yaw2, WORLD_A);
	audio_update(p1, yaw1);
	cur_tag = 9;
	for(int i = 0; i < 16; i++)
		audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
	unsigned n1 = starts;
	cur_tag = 1;
	play((vec3) {1.0F, 64.0F, 0.0F}, 1.0F);
	assert(starts == n1 + 1 && last_slot >= 0 && last_slot < 16);
	puts("ok C3 UI/global cue survives a positional storm; all-UI pool falls back to round-robin");
section_end:;
}

/* D. Pure helpers. (Cost is counted, not timed: PC wall-clock is no Wii
 * instrument -- see merge/SPLIT-SOUND-RESULT.md.) */
#ifdef AUDIO_SPLIT_VOICE_SHARE
static void section_helpers(void) {
	struct audio_listener ls[2] = {
		{.pos = {p1[0], p1[1], p1[2]}, .yaw_rad = glm_rad(yaw1), .world_tag = WORLD_A},
		{.pos = {p2[0], p2[1], p2[2]}, .yaw_rad = glm_rad(yaw2), .world_tag = WORLD_B},
	};
	float ml, mr, rl, rr;
	vec3 s1 = {5.0F, 66.0F, -3.0F};
	assert(audio_listeners_gains(ls, 1, NULL, s1, 1.0F, 1.0F, &ml, &mr) == 0);
	ref_gains(p1, yaw1, s1, 1.0F, 1.0F, &rl, &rr);
	assert(ml == rl && mr == rr);
	vec3 n2 = {p2[0] + 1.0F, p2[1], p2[2]};
	assert(audio_listeners_gains(ls, 2, WORLD_B, n2, 1.0F, 0.5F, &ml, &mr) == 1);
	ref_gains(p2, yaw2, n2, 1.0F, 0.5F, &rl, &rr);
	assert(ml == rl && mr == rr);
	assert(audio_listeners_gains(ls, 2, WORLD_A, n2, 1.0F, 1.0F, &ml, &mr) == -1);
	assert(ml == 0.0F && mr == 0.0F);
	/* steal pick: free first; floor; quietest; oldest on tie */
	struct audio_steal_voice v[16];
	for(int k = 0; k < 16; k++)
		v[k] = (struct audio_steal_voice) {.active = true, .owner = k < 4 ? 0 : 1,
			.gain = k < 4 ? 0.01F : 0.5F, .seq = (uint32_t)k};
	assert(audio_steal_pick(v, 16, 1, 4) >= 4); /* P1's 4 quiet voices protected */
	assert(audio_steal_pick(v, 16, 0, 4) == 0); /* P1 may replace its own quietest */
	v[7].gain = 0.2F;
	assert(audio_steal_pick(v, 16, 1, 4) == 7);
	v[5].gain = 0.2F; v[5].seq = 100;
	assert(audio_steal_pick(v, 16, 1, 4) == 7); /* tie -> older */
	v[11].active = false;
	assert(audio_steal_pick(v, 16, 1, 4) == 11);
#ifdef AUDIO_SPLIT_STEAL_SPARES_GLOBAL
	v[11].active = true;
	v[3].global = true; v[3].owner = -1; v[3].gain = 0.0F; /* quietest of all, but UI */
	v[4].owner = 0; /* P1 now 4 voices (0,1,2,4): protected from P2 */
	assert(audio_steal_pick(v, 16, 1, 4) == 7);
	for(int k = 0; k < 16; k++)
		v[k].global = true;
	assert(audio_steal_pick(v, 16, 1, 4) == -1); /* caller: round-robin */
#endif
	puts("ok D helpers: n=1 == old formula, world filter, steal floor/quietest/oldest/free");
}
#endif

int main(void) {
	printf("tree: %s\n", SPLIT_SOUND_TREE);
	audio_init(true, 100);
	section_same_world();
	section_dimensions();
	section_saturation();
#ifdef AUDIO_SPLIT_VOICE_SHARE
	section_helpers();
#endif
	audio_shutdown();
	if(reds) {
		printf("RED sections: %u\n", reds);
		return 1;
	}
	puts("PASS split sound: same world, dimensions, saturation fairness, helpers");
	return 0;
}
