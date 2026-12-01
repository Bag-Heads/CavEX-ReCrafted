/* C82 PERF-PARTICLE-DIAG: telemetry only, no gameplay or timing change.
 *
 * Per heartbeat window (1 s) the client particle path reports what it really
 * costs on the Wii, as the heartbeat tail piece "pfx" (hw_telemetry.h):
 * particle-ticks by particle TYPE, admitted spawns and collision-path
 * particle-ticks by EMITTER site, the entity scan inside the particle
 * collision path (calls, entities visited, wall us, longest list), block-vs-
 * scan collision us, and main's executed client ticks / capped catch-up /
 * discarded tick debt.
 *
 * COMPILE-TIME SWITCH (round 2): CW_PARTICLE_DIAG, default 0. With 0 (every
 * release and dev build, the PC game) this header declares nothing and every
 * hook in particle.c / particle.h / entity.c / main.c / hw_telemetry.c/.h is
 * preprocessed away: those translation units are the base code (proof:
 * C82-RESULT.md "Round 2", preprocessed + Wii object compare). A diagnostic
 * Wii build passes it through the Makefile: `EXTRA_DEFS=-DCW_PARTICLE_DIAG=1`;
 * the CMake test pools and test_hw_telemetry define it 1.
 *
 * With 1, it is armed at run time only on perf_stress_5m (main.c, next to
 * mob_motion_cost_enable); every other profile keeps its bytes and results.
 * Armed or not: no allocation, no sorting, no RNG or order change.
 *
 * Timing (round 2): every timed interval reads one injected monotonic ns
 * clock (main.c cw_mob_cost_now_ns), accumulated in ns (no per-interval us
 * truncation). Each particle_update also times PFX_CAL_PAIRS EMPTY pairs of
 * the same clock (PDS_CAL_PAIRS / PDS_CAL_NS) so the report can subtract the
 * clock-read cost the intervals contain. All intervals are WALL time: they
 * include any preemption; they are not CPU shares.
 *
 * Header has no dependencies: hw_telemetry.h includes it for the window. */
#ifndef CW_PARTICLE_DIAG_H
#define CW_PARTICLE_DIAG_H
#ifndef CW_PARTICLE_DIAG
#define CW_PARTICLE_DIAG 0
#endif
#if CW_PARTICLE_DIAG
#include <stdbool.h>
#include <stdint.h>

/* Particle TYPE, classified from the live particle's own fields when it is
 * updated (no per-particle tag). The comment names the collision path:
 * [scan] = entity_try_move x3 -> entity_clip_axis -> entity scan. */
enum particle_diag_type {
	PDT_OTHER = 0,     /* none of the below (should stay 0) */
	PDT_TERRAIN,       /* block break / block hit (terrain atlas, digging) */
	PDT_PORTAL,        /* EntityPortalFX path, no collision */
	PDT_SPAWNER_FLAME, /* spawner_fx 2: furnace / mob spawner flame, no collision */
	PDT_BETA_SMOKE,    /* spawner_fx 1: smoke / largesmoke [scan] */
	PDT_REDDUST,       /* spawner_fx 1 + dust: reddust [scan] */
	PDT_LAVA,          /* extra_fx 1: lava pop [scan] */
	PDT_SPLASH,        /* extra_fx 2: splash / rain-splash class [scan] */
	PDT_EXPLODE,       /* extra_fx 3: mob death explode [scan] */
	PDT_ITEM_CRACK,    /* extra_fx 4: slime / snowball / egg crack [scan] */
	PDT_BUBBLE,        /* extra_fx 5: EntityBubbleFX (arrow, water entry, fish) [scan] */
	PDT_DROWN_BUBBLE,  /* drown bubbles (bubble flag, old integrator) */
	PDT_FLAME,         /* torch flame sprite (old integrator) */
	PDT_EMBER,         /* explosion flash ember (old integrator) */
	PDT_HEART,         /* wolf tame hearts */
	PDT_NOTE,          /* note block */
	PDT_RAIN_DROP,     /* rain drop (render_weather, gravity) */
	PDT_WOLF_SPLASH,   /* wolf shake splash */
	PDT_SMOKE_PLAIN,   /* old-integrator smoke: explosion smoke, TNT fuse,
	                      legacy puff, redstone torch/wire, rain-over-lava */
	PDT_COUNT
};

/* EMITTER site: the OUTERMOST particle_generate_* call (or the external
 * particle_add caller class), split by main's watchdog phase where one
 * generator is reached both from the RPC drain and from the client tick. */
enum particle_diag_emitter {
	PDE_EXTERNAL = 0,     /* particle_add from outside particle.c: rain over lava smoke, dispenser smoke */
	PDE_RAIN,             /* particle_add with a rain drop tile (render_weather) */
	PDE_NOTE,             /* particle_add with the note tile (note block) */
	PDE_BLOCK_BREAK,      /* particle_generate_block */
	PDE_BLOCK_HIT,        /* particle_generate_side (digging) */
	PDE_EXPLOSION,        /* explosion_flash / explosion_smoke (CRPC_ENTITY_EXPLODE) */
	PDE_TNT_FUSE,         /* tnt_smoke */
	PDE_MOB_DEATH,        /* beta_death */
	PDE_WATER_ENTRY,      /* beta_water_entry (bubbles + splashes) */
	PDE_BOAT_WAKE,        /* beta_boat_wake */
	PDE_LAVA_POP,         /* beta_lava (lava display tick) */
	PDE_LAVA_TRAIL,       /* smoke a live lava particle emits (particle_update) */
	PDE_TORCH,            /* particle_generate_torch */
	PDE_REDSTONE_TORCH,   /* particle_generate_redstone_torch */
	PDE_REDSTONE_WIRE,    /* particle_generate_redstone_wire */
	PDE_PORTAL,           /* particle_generate_portal */
	PDE_FURNACE_SPAWNER,  /* particle_generate_spawner (furnace display tick, mob spawner) */
	PDE_WOLF_FX,          /* wolf tame hearts / smoke */
	PDE_WOLF_SPLASH,      /* wolf shake */
	PDE_DROWN,            /* drown bubbles (CRPC_DROWN_BUBBLES) */
	PDE_SLIME,            /* beta_slime (slime landing) */
	PDE_SNOWBALL,         /* beta_fragment called directly (snowball / egg) */
	PDE_SMOKE_PUFF,       /* legacy particle_generate_smoke (RPC default puff) */
	PDE_BUBBLE_TICK,      /* beta_bubble outside the RPC drain: arrow / fireball in water */
	PDE_BUBBLE_RPC,       /* beta_bubble in the RPC drain: server bubble, fish bite */
	PDE_SPLASH_TICK,      /* beta_splash outside the RPC drain */
	PDE_SPLASH_RPC,       /* beta_splash in the RPC drain: server splash, fish bite */
	PDE_SMOKE_TICK,       /* beta_smoke outside the RPC drain: fire largesmoke, fireball */
	PDE_SMOKE_RPC,        /* beta_smoke in the RPC drain: smoke, largesmoke, lava fizz, burnout */
	PDE_DUST,             /* beta_dust (repeater / glowing ore display tick) */
	PDE_COUNT
};

/* Scalar part of the window, wire array "s" (index = meaning, fixed). */
enum particle_diag_scalar {
	PDS_VERSION = 0,       /* layout version, 2 (round 2: + CAL_PAIRS, CAL_NS) */
	PDS_WINDOW,            /* window sequence since enable (gaps = left-out pieces) */
	PDS_CLIENT_TICKS,      /* unpaused 20 Hz client ticks executed (main catch-up passes) */
	PDS_LIMIT_FRAMES,      /* frames whose catch-up loop hit MAIN_CATCH_UP_LIMIT */
	PDS_CAPPED,            /* frames that discarded the remaining tick debt */
	PDS_DISCARDED_MS,      /* tick debt discarded there, ms (rounded) */
	PDS_PU_CALLS,          /* particle_update calls (one per live payload per tick) */
	PDS_PU_MAX_US,         /* longest single particle_update call, us */
	PDS_PARTICLE_TICKS,    /* particles updated (sum over calls) */
	PDS_COLL_UPDATES,      /* particle updates that took the 3-axis collision path */
	PDS_COLL_US,           /* wall us inside those 3 entity_try_move calls (blocks + scan),
	                          summed in ns, incl. 1 clock read each + 2 per nested scan */
	PDS_SCAN_CALLS,        /* calls that reached the entity scan (entity_boat_boxes_visit) */
	PDS_SCAN_VISITS,       /* client entities visited by those scans */
	PDS_SCAN_US,           /* wall us inside the scans (subset of PDS_COLL_US), summed
	                          in ns, incl. 1 clock read each */
	PDS_SCAN_MAX_LIST,     /* longest entity list one scan walked */
	PDS_SCAN_BOATS,        /* live boats met by those scans */
	PDS_PU_SRV_RAN,        /* particle_update calls during which the server loop counters
	                          advanced: a COUNT, not a duration; never a decision input
	                          (libogc has no per-thread CPU time / switch count) */
	PDS_SPAWN_CULLED,      /* spawns refused by the 16-block admission cull */
	PDS_SPAWN_EVICTED,     /* admitted spawns that overwrote the oldest (4000 cap) */
	PDS_ENTITIES,          /* client entity count (primary payload) at window end */
	PDS_CAL_PAIRS,         /* empty timed clock pairs (PFX_CAL_PAIRS per particle_update) */
	PDS_CAL_NS,            /* their summed ns: mean = one interval's clock-read cost */
	PDS_COUNT
};

struct particle_diag_window {
	uint32_t s[PDS_COUNT];
	uint32_t t[PDT_COUNT];   /* particle-ticks by type */
	uint32_t es[PDE_COUNT];  /* admitted spawns by emitter */
	uint32_t ec[PDE_COUNT];  /* collision-path particle-ticks by emitter */
};

/* Empty timed pairs per particle_update (the calibration). */
#define PFX_CAL_PAIRS 2u

/* The injected monotonic ns clock (main.c: cw_mob_cost_now_ns). */
typedef uint64_t (*particle_diag_clock_fn)(void);

/* particle.c (main thread). enable arms the counters and the entity scan
 * hook with the clock (on requires a clock); take adds this window's
 * particle-side counters into *out (fields PDS_PU_CALLS..PDS_SPAWN_EVICTED,
 * PDS_CAL_PAIRS, PDS_CAL_NS, t, es, ec) and resets them. */
void particle_diag_enable(bool on, particle_diag_clock_fn now_ns);
bool particle_diag_enabled(void);
void particle_diag_take(struct particle_diag_window* out);
/* main.c around one particle_update() call (diag on only). */
void particle_diag_note_update(uint32_t us, bool server_ran);

/* entity.c: the entity half of the particle collision path. NULL (default)
 * = off, one predictable branch in entity_boat_boxes_visit. particle.c sets
 * it only around its own particle_update. Main thread only. */
struct entity_scan_diag {
	particle_diag_clock_fn now_ns;
	uint64_t ns;
	uint32_t calls, visits, max_list, boats;
};
void entity_scan_diag_set(struct entity_scan_diag* d);

#endif /* CW_PARTICLE_DIAG */
#endif
