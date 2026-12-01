/*
	Copyright (c) 2023 ByteBit/xtreme8000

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

#include <assert.h>
#include <stdlib.h>
#if defined(CW_PARTICLE_DIAG) && CW_PARTICLE_DIAG
#include <string.h>
#endif

#include "game/game_state.h"
#include "entity/monsters_object.h"
#include "graphics/render_block.h"
#include "particle.h"
#include "platform/gfx.h"
#include "platform/mem2.h"
#include "graphics/texture_atlas.h"
#include "platform/texture.h"
#include "network/client_world_payload.h"
#include "particle_diag.h" /* C82: CW_PARTICLE_DIAG (default 0) */
#if CW_PARTICLE_DIAG
#include "platform/watchdog.h"
#endif


#define PARTICLES_AREA 8
#define PARTICLES_VOLUME 64
#define PARTICLE_LAYER_LIMIT 4000
/* V2-FIX item 4. Beta EffectRenderer.addEffect:28-33 caps EVERY fxLayer at
 * 4000 (remove(0) then add). The item layer (EntitySlimeFX.getFXLayer()==2:
 * slime landings, snowball/egg impacts) keeps Beta's cap and oldest-first
 * eviction (maintainer 11-07: Beta-exact; ~288 KB MEM2 per system, lazily
 * filled). Bucket B, cosmetic only (client cosmetic RNG, no world/tick effect). */
#define PARTICLE_ITEM_LAYER_LIMIT PARTICLE_LAYER_LIMIT

struct particle_ring {
	struct particle* data;
	size_t capacity;
	size_t count;
	size_t head;
};

/* Split-dims B2: one particle SYSTEM per client world payload (the two
 * atlas layers, the spawn-cull camera and the world whose light/collision
 * the particles read). Every legacy particle_* entry point operates on the
 * SELECTED system; the primary system is selected unless the client owner
 * explicitly selects another around one world's work, and it is bound to
 * gstate.world, so a process that never creates a second system behaves
 * exactly as the old file-scope rings did (same storage layout per layer,
 * same RNG draws, same world reads). */
struct particle_system {
	struct particle_ring layers[PARTICLE_ATLAS_COUNT];
#ifdef CAVEWII_PARTICLE_TEST
	size_t evictions[PARTICLE_ATLAS_COUNT];
#endif
	vec3 camera;
	struct world* light_world;
};

static struct particle_system s_particle_primary = {.light_world = &gstate.world};
static struct particle_system* s_particles = &s_particle_primary;

/* The one collision body every colliding particle moves as (zero-initialised:
 * type 0 = ENTITY_LOCAL_PLAYER, client side; bound to the selected system's
 * world before each move). */
static struct entity s_particle_collision;

#if CW_PARTICLE_DIAG
/* C82 PERF-PARTICLE-DIAG (telemetry only, particle_diag.h). Main thread
 * only, like every particle call. s_pd_site is the outermost generator's
 * PDE_* + 1 while it runs (0 = none). Off: the update loop below is the
 * unchanged code; a generator / add pays one predictable branch. */
_Static_assert(sizeof(struct particle) == 72u,
			   "C82: pd_emit lives in spare bits, struct particle unchanged");
_Static_assert(PDE_COUNT <= 32, "PDE_* fits particle.pd_emit (5 bits)");
static bool s_pd_on;
static uint8_t s_pd_site;
static struct {
	uint32_t pu_calls, pu_max_us, pticks, coll_n, srv_ran, culled, evicted;
	uint32_t t[PDT_COUNT], es[PDE_COUNT], ec[PDE_COUNT];
} s_pd;
static struct entity_scan_diag s_pd_scan;
static particle_diag_clock_fn s_pd_clock;
static uint64_t s_pd_coll_ns, s_pd_cal_ns;
static uint32_t s_pd_cal_pairs;

/* Outermost generator only; the RPC/tick split reads main's watchdog phase
 * (WDM_CLIN_UPDATE = the RPC drain) only when the diagnostic is on. */
static inline bool pd_site_begin2(unsigned rpc_site, unsigned tick_site) {
	if(__builtin_expect(!s_pd_on, 1) || s_pd_site)
		return false;
	s_pd_site = (uint8_t)((watchdog_phase_main_current() == WDM_CLIN_UPDATE
							   ? rpc_site : tick_site) + 1u);
	return true;
}
static inline void pd_site_end(const bool* mine) {
	if(*mine)
		s_pd_site = 0;
}
/* The site macros carry their own ';' (written without one at the call),
 * so with CW_PARTICLE_DIAG 0 they leave no token at all behind. */
#define PD_SITE2(rpc, tick)                                                     \
	const bool pd_site_mine_ __attribute__((cleanup(pd_site_end), unused))      \
		= pd_site_begin2((rpc), (tick));
#define PD_SITE(site) PD_SITE2((site), (site))
#else
#define PD_SITE2(rpc, tick)
#define PD_SITE(site)
#endif

static struct particle* particle_ring_at(struct particle_ring* ring,
										 size_t logical_index) {
	assert(ring && logical_index < ring->count);
	return &ring->data[(ring->head + logical_index) % ring->count];
}

static size_t particle_layer_limit(particle_atlas_t atlas) {
	return atlas == TEXTURE_ATLAS_ITEMS ? PARTICLE_ITEM_LAYER_LIMIT
										: PARTICLE_LAYER_LIMIT;
}

static bool particle_ring_grow(struct particle_ring* ring, size_t needed,
							   size_t limit) {
	assert(ring && needed <= limit);
	if(needed <= ring->capacity)
		return true;

	size_t capacity = ring->capacity ? ring->capacity * 2 : 128;
	if(capacity < needed)
		capacity = needed;
	if(capacity > limit)
		capacity = limit;
	void* grown = mem2_realloc_tagged(
		ring->data, ring->capacity * sizeof(*ring->data),
		capacity * sizeof(*ring->data), MEM2_T_PARTICLE);
	if(!grown)
		return false;
	ring->data = grown;
	ring->capacity = capacity;
	return true;
}

static struct particle* particle_ring_append(struct particle_ring* ring,
										 particle_atlas_t atlas) {
	assert(ring && (atlas == TEXTURE_ATLAS_TERRAIN
					|| atlas == TEXTURE_ATLAS_PARTICLES || atlas == TEXTURE_ATLAS_ITEMS));
	size_t limit = particle_layer_limit(atlas);
	if(ring->count < limit) {
		/* head can become non-zero only while the ring is full. update() always
		 * linearizes before compacting below the cap. */
		assert(ring->head == 0);
		if(!particle_ring_grow(ring, ring->count + 1, limit))
			return NULL;
		return &ring->data[ring->count++];
	}

	/* Beta EffectRenderer removes layer index zero before appending. A ring
	 * overwrite is the same logical eviction/append in O(1), without shifting
	 * up to 3,999 particle structs for every TNT smoke puff. */
	struct particle* out = &ring->data[ring->head];
	ring->head = (ring->head + 1) % ring->count;
#if CW_PARTICLE_DIAG
	if(__builtin_expect(s_pd_on, 0))
		s_pd.evicted++;
#endif
#ifdef CAVEWII_PARTICLE_TEST
	s_particles->evictions[atlas]++;
#endif
	return out;
}

// M5: drop every live particle. Called by the client's CRPC_WORLD_RESET so a
// live dimension switch can't briefly render old-world particles at
// overlapping coordinates in the new world (memory-safe before, cosmetically
// wrong; the menu path's seconds of latency just hid it).
void particle_clear_all(void) {
	for(size_t i = 0; i < PARTICLE_ATLAS_COUNT; i++) {
		s_particles->layers[i].count = 0;
		s_particles->layers[i].head = 0;
#ifdef CAVEWII_PARTICLE_TEST
		s_particles->evictions[i] = 0;
#endif
	}
}

/* Beta 1.7.3 RenderGlobal.spawnParticle:1276-1282: inclusive 16-block
 * sphere. A split-world ring serves both views of that world. */
static const float SPAWN_CULL_RADIUS = 16.0f;
static const float SPAWN_CULL_RADIUS2 = SPAWN_CULL_RADIUS * SPAWN_CULL_RADIUS;

static const uint8_t redstone_colors[16][3] = {
    {111,   0,  0},  // 0
    {120,   3,  0},  // 1
    {130,   7,  0},  // 2
    {139,  10,  0},  // 3
    {149,  13,  0},  // 4
    {158,  16,  0},  // 5
    {167,  20,  0},  // 6
    {177,  23,  0},  // 7
    {186,  26,  0},  // 8
    {196,  29,  0},  // 9
    {205,  33,  0},  // 10
    {214,  36,  0},  // 11
    {224,  39,  0},  // 12
    {233,  42,  0},  // 13
    {243,  46,  0},  // 14
    {252,  49,  0}   // 15
};


void particle_init() {
	particle_clear_all();
}

void particle_set_camera(vec3 p) {
	glm_vec3_copy(p, s_particles->camera);
}

static float rnd(void) {
    return rand_gen_flt(&gstate.rand_src);
}

/* drown-fx-0927: particle_add's body, returning the added particle (NULL =
 * culled or refused) so a caller can set per-type motion. */
static struct particle* particle_add_admitted(vec3 pos,
                  vec3 vel,
                  uint8_t tex,
                  float size,
                  float lifetime,
                  bool gravity,
                  uint8_t r,
                  uint8_t g,
                  uint8_t b,
				  bool ignore_light,
                  particle_atlas_t atlas)
{
	if(atlas != TEXTURE_ATLAS_TERRAIN
	   && atlas != TEXTURE_ATLAS_PARTICLES && atlas != TEXTURE_ATLAS_ITEMS)
		return NULL;

    struct particle *p = particle_ring_append(&s_particles->layers[atlas], atlas);
    if (!p) return NULL;

    glm_vec3_copy(pos,    p->pos);
    glm_vec3_copy(pos,    p->pos_old);
    glm_vec3_copy(vel,    p->vel);

    p->tex      = tex;
    p->size     = size;
    p->age      = (int)lifetime;
    p->lifetime = (int)lifetime;
    p->gravity  = gravity;
    p->r = r;  p->g = g;  p->b = b;
    p->ignore_light = ignore_light;
    p->atlas    = atlas;
    p->bubble   = false;
    p->portal   = false;
	p->spawner_fx = 0;
	p->dust = false;
	p->extra_fx = 0; p->lava_emit = false;
    p->portal_y = 0.0F;

#if CW_PARTICLE_DIAG
    if(__builtin_expect(s_pd_on, 0)) {
        /* C82: the outermost generator, else the external caller's class. */
        unsigned e = PDE_EXTERNAL;
        if(s_pd_site)
            e = s_pd_site - 1u;
        else if(tex == tex_atlas_lookup_particle(TEXAT_PARTICLE_NOTE))
            e = PDE_NOTE;
        else
            for(unsigned k = 0; k < 5; k++)
                if(tex == tex_atlas_lookup_particle(
                       (enum tex_atlas_entry)(TEXAT_PARTICLE_DROP_TINY_0 + k)))
                    e = PDE_RAIN;
        p->pd_emit = e;
        s_pd.es[e]++;
    }
#endif

    if (atlas == TEXTURE_ATLAS_TERRAIN) {
        float fx = (TEX_OFFSET(TEXTURE_X(tex)) + rnd() * 12.0f) / 256.0f;
        float fy = (TEX_OFFSET(TEXTURE_Y(tex)) + rnd() * 12.0f) / 256.0f;
        p->tex_uv[0] = fx;
        p->tex_uv[1] = fy;
    } else {
        p->tex_uv[0] = p->tex_uv[1] = 0.0f;
    }
    return p;
}

static struct particle* particle_add_p(vec3 pos, vec3 vel, uint8_t tex,
									   float size, float lifetime, bool gravity,
									   uint8_t r, uint8_t g, uint8_t b,
									   bool ignore_light, particle_atlas_t atlas) {
	if(glm_vec3_distance2(pos, s_particles->camera) > SPAWN_CULL_RADIUS2) {
		struct clin_world_payload guest;
		const struct camera* c = &gstate.players[1].camera;
		vec3 eye = {c->x, c->y, c->z};
		if(!clin_world_payload_of_view(1, &guest)
		   || guest.terrain != s_particles->light_world
#if CW_PARTICLE_DIAG
		   || glm_vec3_distance2(pos, eye) > SPAWN_CULL_RADIUS2) {
			if(__builtin_expect(s_pd_on, 0))
				s_pd.culled++;
			return NULL;
		}
#else
		   || glm_vec3_distance2(pos, eye) > SPAWN_CULL_RADIUS2)
			return NULL;
#endif
	}
	return particle_add_admitted(pos, vel, tex, size, lifetime, gravity, r, g, b,
								 ignore_light, atlas);
}

void particle_add(vec3 pos, vec3 vel, uint8_t tex, float size, float lifetime,
				  bool gravity, uint8_t r, uint8_t g, uint8_t b,
				  bool ignore_light, particle_atlas_t atlas) {
	(void)particle_add_p(pos, vel, tex, size, lifetime, gravity, r, g, b,
						 ignore_light, atlas);
}

void particle_generate_portal(vec3 pos, vec3 vel) {
	PD_SITE(PDE_PORTAL) /* C82 */
	/* [Beta 1.7.3 EntityPortalFX.<init>]. The subclass overwrites the
	 * EntityFX base's motion/scale/age; only these final draws survive.
	 * Like existing cosmetics, use the client RNG, never gameplay RNG. */
	float brightness = rnd() * 0.6F + 0.4F;
	float scale = rnd() * 0.2F + 0.5F;
	int life = (int)(rnd() * 10.0F) + 40;
	int tile = (int)(rnd() * 8.0F);
	struct particle* p = particle_add_p(pos, vel,
		tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_0 + tile),
		0.1F * scale, (float)(life + 1), false,
		(uint8_t)(brightness * 0.9F * 255.0F),
		(uint8_t)(brightness * 0.3F * 255.0F),
		(uint8_t)(brightness * 255.0F), false, TEXTURE_ATLAS_PARTICLES);
	if(p) {
		p->portal = true;
		p->lifetime = life;
		p->tex_uv[0] = pos[0];
		p->tex_uv[1] = pos[2];
		p->portal_y = pos[1];
	}
}

/* The cell a break / hit particle samples: the block's own, except that a
 * cell with seasonal cut-out holes (leaf lights, grass flowers) is replaced
 * by its composited baked cell while the holes exist (tex_atlas_unholed;
 * lead 2026-11-24: no hole may show). Off: the block's own cell, exactly. */
uint8_t particle_block_texture(struct block_info* info, enum side s) {
	return tex_atlas_unholed(blocks[info->block->type]->getTextureIndex(info, s));
}

void particle_generate_block(struct block_info* info) {
	PD_SITE(PDE_BLOCK_BREAK) /* C82 */
    assert(info && info->block && info->neighbours);
    if (!blocks[info->block->type]) return;

    size_t count = blocks[info->block->type]->getBoundingBox(info, false, NULL);
    if (!count) return;

    struct AABB aabb[count];
    blocks[info->block->type]->getBoundingBox(info, false, aabb);

    float volume = (aabb->x2 - aabb->x1)
                 * (aabb->y2 - aabb->y1)
                 * (aabb->z2 - aabb->z1);
    uint8_t tex = particle_block_texture(info, SIDE_FRONT);

    for (int k = 0; k < volume * PARTICLES_VOLUME; k++) {
        float x = rand_gen_flt(&gstate.rand_src) * (aabb->x2 - aabb->x1) + aabb->x1;
        float y = rand_gen_flt(&gstate.rand_src) * (aabb->y2 - aabb->y1) + aabb->y1;
        float z = rand_gen_flt(&gstate.rand_src) * (aabb->z2 - aabb->z1) + aabb->z1;

        vec3 vel = {
            rand_gen_flt(&gstate.rand_src) - 0.5F,
            rand_gen_flt(&gstate.rand_src) - 0.5F,
            rand_gen_flt(&gstate.rand_src) - 0.5F
        };
        glm_vec3_normalize(vel);
        glm_vec3_scale(
            vel,
            (2.0F * rand_gen_flt(&gstate.rand_src) + 0.5F) * 0.05F,
            vel
        );

        vec3 pos = { info->x + x, info->y + y, info->z + z };
        float size = (rand_gen_flt(&gstate.rand_src) + 1.0F) * 0.03125F;
        float age  = 4.0F / (rand_gen_flt(&gstate.rand_src) * 0.9F + 0.1F);

        particle_add(pos, vel, tex, size, age, true, 255,255,255, false, TEXTURE_ATLAS_TERRAIN);
    }
}

void particle_generate_side(struct block_info* info, enum side s) {
	PD_SITE(PDE_BLOCK_HIT) /* C82 */
    assert(info && info->block && info->neighbours);
    if (!blocks[info->block->type]) return;

    size_t count = blocks[info->block->type]->getBoundingBox(info, false, NULL);
    if (!count) return;

    struct AABB aabb[count];
    blocks[info->block->type]->getBoundingBox(info, false, aabb);

    float area;
    switch (s) {
        case SIDE_RIGHT:
        case SIDE_LEFT:
            area = (aabb->y2 - aabb->y1) * (aabb->z2 - aabb->z1);
            break;
        case SIDE_BOTTOM:
        case SIDE_TOP:
            area = (aabb->x2 - aabb->x1) * (aabb->z2 - aabb->z1);
            break;
        case SIDE_FRONT:
        case SIDE_BACK:
            area = (aabb->x2 - aabb->x1) * (aabb->y2 - aabb->y1);
            break;
        default:
            return;
    }

    uint8_t tex = particle_block_texture(info, s);
    float offset = 0.0625F;

    for (int k = 0; k < area * PARTICLES_AREA; k++) {
        float x = rand_gen_flt(&gstate.rand_src) * (aabb->x2 - aabb->x1) + aabb->x1;
        float y = rand_gen_flt(&gstate.rand_src) * (aabb->y2 - aabb->y1) + aabb->y1;
        float z = rand_gen_flt(&gstate.rand_src) * (aabb->z2 - aabb->z1) + aabb->z1;

        switch (s) {
            case SIDE_LEFT:   x = aabb->x1 - offset; break;
            case SIDE_RIGHT:  x = aabb->x2 + offset; break;
            case SIDE_BOTTOM: y = aabb->y1 - offset; break;
            case SIDE_TOP:    y = aabb->y2 + offset; break;
            case SIDE_FRONT:  z = aabb->z1 - offset; break;
            case SIDE_BACK:   z = aabb->z2 + offset; break;
            default: return;
        }

        vec3 vel = {
            rand_gen_flt(&gstate.rand_src) - 0.5F,
            rand_gen_flt(&gstate.rand_src) - 0.5F,
            rand_gen_flt(&gstate.rand_src) - 0.5F
        };
        glm_vec3_normalize(vel);
        glm_vec3_scale(
            vel,
            (2.0F * rand_gen_flt(&gstate.rand_src) + 0.5F) * 0.05F,
            vel
        );

        vec3 pos = { info->x + x, info->y + y, info->z + z };
        float size = (rand_gen_flt(&gstate.rand_src) + 1.0F) * 0.03125F;
        float age  = 4.0F / (rand_gen_flt(&gstate.rand_src) * 0.9F + 0.1F);

        particle_add(pos, vel, tex, size, age, true, 255,255,255, false, TEXTURE_ATLAS_TERRAIN);
        }
}

void particle_generate_explosion_flash(vec3 center, float intensity) {
	PD_SITE(PDE_EXPLOSION) /* C82 */
    uint8_t tex_smoke_base = tex_atlas_lookup_particle(TEXAT_PARTICLE_EMBER);
    // roughly 12 smoke puffs per unit intensity
    int count = (int)ceilf(intensity * 12.0f);

    for (int i = 0; i < count; i++) {
        vec3 vel = {
            rnd()*2.0f - 1.0f,
            rnd()*2.0f - 1.0f,
            rnd()*2.0f - 1.0f
        };
        glm_vec3_normalize(vel);
        // give them a bit of speed outward
        glm_vec3_scale(vel, (0.3f + rnd()*0.2f) * intensity, vel);

        vec3 pos = {
            center[0] + (rnd()-0.5f)*0.2f,
            center[1] + (rnd()-0.5f)*0.2f,
            center[2] + (rnd()-0.5f)*0.2f
        };

        float size = 0.2f * intensity;

        float life = (8.0f + rnd()*8.0f) * intensity * 0.5f;

        uint8_t brightness = (uint8_t)(rnd() * 150.0f + 50.0f);

        //    no gravity => no damping, so they drift until age runs out
        particle_add(
            pos,
            vel,
            tex_smoke_base,            // start frame for smoke animation
            size,                      // particle size
            life,                      // lifetime in ticks
            false,                     // no gravity (no damping)
            brightness, brightness, brightness, // random gray brightness
			true,
            TEXTURE_ATLAS_PARTICLES    // use particle atlas
        );
    }
}

void particle_generate_redstone_torch(vec3 center) {
	PD_SITE(PDE_REDSTONE_TORCH) /* C82 */
    const int count = 3;  // particles per tick
    const uint8_t baseR = 252, baseG = 49, baseB = 0;

    for (int i = 0; i < count; ++i) {
        uint8_t frame     = (uint8_t)(rnd() * 8.0f);
        uint8_t tex_smoke = tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_0 + frame);

        float factor = 0.5f + rnd() * 0.5f;
        uint8_t r = (uint8_t)(baseR * factor);
        uint8_t g = (uint8_t)(baseG * factor);
        uint8_t b = (uint8_t)(baseB * factor);

        vec3 pos = {
            center[0] + (rnd() - 0.5f) * 0.1f,
            center[1],
            center[2] + (rnd() - 0.5f) * 0.1f
        };

        vec3 vel = {
            (rnd() - 0.5f) * 0.01f,
            0.02f           + rnd() * 0.01f,
            (rnd() - 0.5f) * 0.01f
        };

        float size = 0.15f + rnd() * 0.05f;
        float life = 10.0f  + rnd() * 10.0f;

        particle_add(
            pos, vel,
            tex_smoke,
            size, life,
            false,       // no gravity
            r, g, b,     // tinted by brightness factor
			false,		// light
            TEXTURE_ATLAS_PARTICLES
        );
    }
}

void particle_generate_redstone_wire(vec3 center, uint8_t power) {
	PD_SITE(PDE_REDSTONE_WIRE) /* C82 */
    if (power == 0) return;               // no puffs at zero

    float strength = (float)power / 15.0f;

    int count = 1 + (int)(3.0f * strength);
    for (int i = 0; i < count; ++i) {
        uint8_t frame     = (uint8_t)(rnd() * 8.0f);
        uint8_t tex_smoke = tex_atlas_lookup_particle(
            TEXAT_PARTICLE_SMOKE_0 + frame
        );

        const uint8_t *baseCol = redstone_colors[power];
        float brightFactor     = 0.6f + rnd() * 0.4f;  // 60–100%
        uint8_t r = (uint8_t)(baseCol[0] * brightFactor);
        uint8_t g = (uint8_t)(baseCol[1] * brightFactor);
        uint8_t b = (uint8_t)(baseCol[2] * brightFactor);

        vec3 pos = {
            center[0] + (rnd() - 0.5f) * 0.12f,
            center[1] + 0.125f + rnd() * 0.03f,
            center[2] + (rnd() - 0.5f) * 0.12f
        };

        float baseVel = 0.008f + 0.012f * strength;
        vec3 vel = {
            (rnd() - 0.5f) * baseVel,
            (0.015f + rnd() * 0.01f) * strength,
            (rnd() - 0.5f) * baseVel
        };

        // size & lifetime: small at low power, bigger at high power
        float size = (0.05f + rnd() * 0.04f) * (0.5f + 0.5f * strength);
        float life = (5.0f  + rnd() * 5.0f)  * (0.5f + 0.5f * strength);

        particle_add(
            pos, vel,
            tex_smoke,
            size, life,
            false,    // no gravity
            r, g, b,  // tint by power
			false,
            TEXTURE_ATLAS_PARTICLES
        );
    }
}

void particle_generate_explosion_smoke(vec3 center, float intensity) {
	PD_SITE(PDE_EXPLOSION) /* C82 */
    // number of smoke puffs
    int count = (int)ceilf(intensity * 12.0f);

    for (int i = 0; i < count; i++) {
        // 1) Choose a random smoke frame (0…7) for variety
        uint8_t frame = (uint8_t)(rnd() * 8.0f);
        uint8_t tex_smoke = tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_0 + frame);

        // 2) Random brightness between 100 (dark gray) and 255 (light gray)
        uint8_t brightness = (uint8_t)(rnd() * 155.0f + 100.0f);

        // 3) Random direction in a sphere
        vec3 vel = {
            rnd()*2.0f - 1.0f,
            rnd()*2.0f - 1.0f,
            rnd()*2.0f - 1.0f
        };
        glm_vec3_normalize(vel);
        // scale velocity so puffs stay reasonably close
        glm_vec3_scale(vel, (0.2f + rnd()*0.1f) * intensity, vel);

        // 4) Spawn very close to center, with small jitter
        vec3 pos = {
            center[0] + (rnd()-0.5f)*0.15f,
            center[1] + (rnd()-0.5f)*0.15f,
            center[2] + (rnd()-0.5f)*0.15f
        };

        // 5) Randomize lifetime between 10–20 ticks × intensity
        float life = (10.0f + rnd()*10.0f) * intensity;

        // 6) Add particle with no gravity (so no damping), random gray shade
        particle_add(
            pos,
            vel,
            tex_smoke,             // random smoke frame
            0.15f * intensity,     // size
            life,                  // lifetime
            false,                 // no gravity => no damping
            brightness,brightness,brightness,// random gray brightness
			false,
            TEXTURE_ATLAS_PARTICLES
        );
    }
}

/* Beta 1.7.3 EntityPortalFX.java:27-42 (RetroMCP b4968f5).
 * Size interpolates particleAge; brightness deliberately does not. Preserve
 * the original operation order, including the final size multiplication. */
float particle_portal_size(float size, int elapsed, int lifetime, float delta) {
	float t = ((float)elapsed + delta) / lifetime;
	t = 1.0F - t;
	return size * (1.0F - t * t);
}

float particle_portal_brightness(float brightness, int elapsed, int lifetime) {
	float t = (float)elapsed / lifetime;
	t *= t;
	t *= t;
	return brightness * (1.0F - t) + t;
}

// render single takes the brightness of a particle into account and is also used for animation of smoke particles
static void render_single(struct particle* p, vec3 camera, float delta) {
    // Cull any particles beyond 32 blocks
    if (glm_vec3_distance2(p->pos, camera) > 32.0f * 32.0f)
        return;

    // Interpolate position for smooth motion
    vec3 pos_lerp;
    glm_vec3_lerp(p->pos_old, p->pos, delta, pos_lerp);

    // Build billboarding axes
    vec3 view_dir, axis_s, axis_t;
    glm_vec3_sub(pos_lerp, camera, view_dir);
    glm_vec3_crossn(view_dir, (vec3){0,1,0}, axis_s);
    glm_vec3_crossn(view_dir, axis_s, axis_t);
    float size = p->size;
    if(p->extra_fx == 1) {
        float t=((float)(p->lifetime+1-p->age)+delta)/p->lifetime;
        size *= 1.0F-t*t;
    }
    if(p->portal) {
        size = particle_portal_size(size, p->lifetime + 1 - p->age,
                                   p->lifetime, delta);
    }
    glm_vec3_scale(axis_s, size, axis_s);
    glm_vec3_scale(axis_t, size, axis_t);

	if(p->spawner_fx) {
		float t = ((float)(p->lifetime + 1 - p->age) + delta) / p->lifetime;
		float scale = p->spawner_fx == 1 ? fminf(1.0F, fmaxf(0.0F, t * 32.0F)) :
										   1.0F - t * t * 0.5F;
		/* Undo the already applied base scale on the billboard axes. */
		glm_vec3_scale(axis_s, scale, axis_s);
		glm_vec3_scale(axis_t, scale, axis_t);
	}
	// Determine the correct texture tile (for animated smoke)
    uint8_t tile = p->tex;
	if(!p->portal && !p->spawner_fx && !p->extra_fx && p->atlas == TEXTURE_ATLAS_PARTICLES
	   && tile >= tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_0)
	   && tile <= tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_7)) {
		float t      = (float)p->age / (float)p->lifetime;  // 1.0→0.0
        int   frame  = (int)(t * 7.0f + 0.5f);
        tile         = tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_0 + frame);
	}

	if(p->spawner_fx == 1 || p->extra_fx == 3) {
		int elapsed = p->lifetime + 1 - p->age;
		int frame = elapsed ? 7 - elapsed * 8 / p->lifetime : 0;
		tile = tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_0
										 + (frame < 0 ? 0 : frame));
	}
	// Compute UV coordinates
    float u0, v0, u1, v1;
    if (p->atlas == TEXTURE_ATLAS_TERRAIN || p->atlas == TEXTURE_ATLAS_ITEMS) {
        u0 = p->tex_uv[0];
        v0 = p->tex_uv[1];
        u1 = u0 + (p->atlas == TEXTURE_ATLAS_ITEMS ? .999F/64.0F : 4.0F/256.0F);
        v1 = v0 + (p->atlas == TEXTURE_ATLAS_ITEMS ? .999F/64.0F : 4.0F/256.0F);
    } else {
        float uv[4];
        if (!tex_atlas_tile_uv(texture_particles.width, texture_particles.height,
                               tile, uv))
            return;
        u0 = uv[0];
        v0 = uv[1];
        u1 = uv[2];
        v1 = uv[3];
    }

    // Lookup world light at the particle's block position
    uint8_t light;
    if (p->ignore_light) {
        light = 255;  // full brightness
    } else {
        struct block_data in_block = world_get_block(
            s_particles->light_world,
            floorf(pos_lerp[0]),
            floorf(pos_lerp[1]),
            floorf(pos_lerp[2])
        );
        float brightness = gfx_lookup_light(
            (in_block.torch_light << 4) | in_block.sky_light);
        if(p->portal) {
            brightness = particle_portal_brightness(brightness,
                p->lifetime + 1 - p->age, p->lifetime);
		} else if(p->spawner_fx == 2) {
			float t = fminf(1.0F,
							fmaxf(0.0F,
								  ((float)(p->lifetime + 1 - p->age) + delta)
									  / p->lifetime));
			brightness = brightness * t + (1.0F - t);
		} else if(!p->spawner_fx && !p->extra_fx) {
			brightness *= 0.8F;
		}
		light = (uint8_t)roundf(brightness * 255.0F);
    }


    // Modulate our RGBA color by that light
    uint8_t cols[16];
    for (int i = 0; i < 4; ++i) {
        cols[i*4 + 0] = (p->r * light) >> 8;
        cols[i*4 + 1] = (p->g * light) >> 8;
        cols[i*4 + 2] = (p->b * light) >> 8;
        cols[i*4 + 3] = 255;
    }

    // Finally draw the quad
    gfx_draw_quads_flt(
        4,
        (float[]){
            -axis_s[0] - axis_t[0] + pos_lerp[0],
            -axis_s[1] - axis_t[1] + pos_lerp[1],
            -axis_s[2] - axis_t[2] + pos_lerp[2],

             axis_s[0] - axis_t[0] + pos_lerp[0],
             axis_s[1] - axis_t[1] + pos_lerp[1],
             axis_s[2] - axis_t[2] + pos_lerp[2],

             axis_s[0] + axis_t[0] + pos_lerp[0],
             axis_s[1] + axis_t[1] + pos_lerp[1],
             axis_s[2] + axis_t[2] + pos_lerp[2],

            -axis_s[0] + axis_t[0] + pos_lerp[0],
            -axis_s[1] + axis_t[1] + pos_lerp[1],
            -axis_s[2] + axis_t[2] + pos_lerp[2]
        },
        cols,
        (float[]){
            u0, v0,
            u1, v0,
            u1, v1,
            u0, v1
        }
    );
}


#if CW_PARTICLE_DIAG
/* C82: one body, two instantiations. diag is a compile-time constant at
 * each call, so particle_update_one (diag false) keeps the old code and only
 * particle_update_one_diag carries the collision-path timing. */
static inline __attribute__((always_inline)) bool
particle_update_one_impl(struct particle* p, const bool diag) {
#else
static bool particle_update_one(struct particle* p) {
#endif
	assert(p);
	glm_vec3_copy(p->pos, p->pos_old);

	if(p->portal) {
		/* EntityPortalFX.onUpdate: evaluate from the immutable origin;
		 * no collision, gravity or damping. Age is post-incremented. */
		int elapsed = p->lifetime + 1 - p->age;
		float t = (float)elapsed / p->lifetime;
		float curve = 1.0F - (-t + t * t * 2.0F);
		p->pos[0] = p->tex_uv[0] + p->vel[0] * curve;
		p->pos[1] = p->portal_y + p->vel[1] * curve + (1.0F - t);
		p->pos[2] = p->tex_uv[1] + p->vel[2] * curve;
		p->age--;
		return elapsed < p->lifetime;
	}


	if(p->spawner_fx || p->extra_fx) {
		bool ground=false;
		if(p->extra_fx==1) {
			/* EntityLavaFX emits before gravity/move; defer the append until
			 * compaction completes, so ring growth never invalidates p. */
			p->lava_emit=rnd()>(float)(p->lifetime+2-p->age)/p->lifetime;
			p->tex_uv[0]=p->vel[0]; p->tex_uv[1]=p->vel[2]; p->portal_y=p->vel[1];
		}
		if(p->spawner_fx==2) glm_vec3_add(p->pos,p->vel,p->pos);
		else {
			/* PERF-PARTICLE-FIX: file scope (was a function static), so
			 * particle_update can name it to entity_particle_boats_begin. */
			struct entity* const collision=&s_particle_collision;
			collision->on_server=false; entity_bind_world(collision,s_particles->light_world);
			/* EntityFX creates the .2 cube before EntityRainFX.setSize(.01).
			 * Entity.setSize:116-119 does not resize the existing AABB. */
			float half=.1F;
			struct AABB box={-half,-half,-half,half,half,half};
			bool horizontal=false;
			if(p->extra_fx==5) p->vel[1]+=.002F;
			else if(p->extra_fx==1) p->vel[1]-=.03F;
			else if(p->extra_fx==2 || p->extra_fx==4) p->vel[1]-=.04F;
			else if(!p->dust) p->vel[1]+=.004F;
#if CW_PARTICLE_DIAG
			uint64_t pd_t0 = diag ? s_pd_clock() : 0u;
#endif
			/* PFX-BLOCK (T1): the block boxes once per move, not per axis
			 * (inside the C82 collision interval: block time). */
			entity_particle_blocks_begin(collision,p->pos,p->vel,&box);
			entity_try_move(collision,p->pos,p->vel,&box,1,&horizontal,&ground);
			entity_try_move(collision,p->pos,p->vel,&box,0,&horizontal,&ground);
			entity_try_move(collision,p->pos,p->vel,&box,2,&horizontal,&ground);
			entity_particle_blocks_end();
#if CW_PARTICLE_DIAG
			if(diag) {
				s_pd_coll_ns += s_pd_clock() - pd_t0;
				s_pd.coll_n++;
				s_pd.ec[p->pd_emit < PDE_COUNT ? p->pd_emit : PDE_EXTERNAL]++;
			}
#endif
			if(p->spawner_fx==1 && p->pos[1]==p->pos_old[1]) {
				p->vel[0]*=1.1F; p->vel[2]*=1.1F;
			}
		}
		float drag=p->extra_fx==5?.85F:p->extra_fx==1?.999F:p->extra_fx==3?.9F:p->extra_fx?.98F:.96F;
		glm_vec3_scale(p->vel,drag,p->vel);
		if(ground) {
			if(p->extra_fx==2 && rnd()<.5F) return false;
			p->vel[0]*=.7F; p->vel[2]*=.7F;
		}
		if(p->extra_fx==5) {
			struct block_data b=world_get_block(s_particles->light_world,
				floorf(p->pos[0]),floorf(p->pos[1]),floorf(p->pos[2]));
			if(b.type!=BLOCK_WATER_FLOW && b.type!=BLOCK_WATER_STILL) return false;
		}
		if(p->extra_fx==2) {
			int y=(int)floorf(p->pos[1]);
			struct block_data b=world_get_block(s_particles->light_world,
				floorf(p->pos[0]),y,floorf(p->pos[2]));
			bool liquid=b.type==BLOCK_WATER_FLOW || b.type==BLOCK_WATER_STILL
				|| b.type==BLOCK_LAVA_FLOW || b.type==BLOCK_LAVA_STILL;
			int meta=b.metadata>=8?0:b.metadata;
			if((liquid || block_beta_material_is_solid(b.type))
				&& p->pos[1]<(float)(y+1)-(float)(meta+1)/9.0F) return false;
		}
		return --p->age>0;
	}
	/* Beta EntityBubbleFX.onUpdate: motionY += 0.002 BEFORE moveEntity. */
	if(p->bubble)
		p->vel[1] += 0.002F;

	vec3 new_pos;
	glm_vec3_add(p->pos, p->vel, new_pos);

	w_coord_t bx = floorf(new_pos[0]);
	w_coord_t by = floorf(new_pos[1]);
	w_coord_t bz = floorf(new_pos[2]);
	struct block_data in_block = world_get_block(s_particles->light_world, bx, by, bz);

    bool intersect = false;
	if(blocks[in_block.type]) {
		struct block_info blk = (struct block_info) {
			.block = &in_block,
			.neighbours = NULL,
			.x = bx,
			.y = by,
			.z = bz,
		};

		size_t count
			= blocks[in_block.type]->getBoundingBox(&blk, true, NULL);
		if(count > 0) {
			struct AABB aabb[count];
			blocks[in_block.type]->getBoundingBox(&blk, true, aabb);

			for(size_t k = 0; k < count; k++) {
				aabb_translate(aabb + k, bx, by, bz);
				intersect = aabb_intersection_point(aabb + k, new_pos[0],
													new_pos[1], new_pos[2]);
				if(intersect)
					break;
			}
		}
	}

	if(!intersect) {
		glm_vec3_copy(new_pos, p->pos);
	} else {
		glm_vec3_zero(p->vel);
	}

    if (p->gravity) {
        p->vel[1] -= 0.04F;
        glm_vec3_scale(p->vel, 0.98F, p->vel);
	}
	if(p->bubble) {
		/* ... motion *= 0.85F, then setEntityDead outside water. */
		glm_vec3_scale(p->vel, 0.85F, p->vel);
		struct block_data at = world_get_block(s_particles->light_world,
			(w_coord_t)floorf(p->pos[0]), (w_coord_t)floorf(p->pos[1]),
			(w_coord_t)floorf(p->pos[2]));
		if(at.type != BLOCK_WATER_STILL && at.type != BLOCK_WATER_FLOW)
			return false;
	}
	p->age--;
	return p->age > 0;
}

#if CW_PARTICLE_DIAG
static bool particle_update_one(struct particle* p) {
	return particle_update_one_impl(p, false);
}

static bool particle_update_one_diag(struct particle* p) {
	return particle_update_one_impl(p, true);
}
#endif

static void particle_swap(struct particle* a, struct particle* b) {
	struct particle tmp = *a;
	*a = *b;
	*b = tmp;
}

static void particle_ring_reverse(struct particle_ring* ring, size_t first,
										  size_t end) {
	while(first < end && first < --end)
		particle_swap(&ring->data[first++], &ring->data[end]);
}

static void particle_ring_linearize(struct particle_ring* ring) {
	assert(ring);
	if(ring->head == 0 || ring->count < 2)
		return;
	/* Rotate the wrapped ring left by head using three in-place reversals. This
	 * is O(N) once per update, replacing the old O(N) shift for every expired or
	 * cap-evicted particle. */
	particle_ring_reverse(ring, 0, ring->head);
	particle_ring_reverse(ring, ring->head, ring->count);
	particle_ring_reverse(ring, 0, ring->count);
	ring->head = 0;
}

// S5.3 hunt PROBE (temporary, ROUND 7 cycle 3): takes 26/27 (byte-identical
// traces) both died in the narrow gap between the "tick_iter" marker and the
// "tick_particle" marker -- i.e. inside this exact call -- with every canary
// clean and healthy stack headroom, twice. particle_update_one() calls
// world_get_block(&gstate.world, ...) for every LIVE particle with NO
// world_loaded guard (unlike client_display_tick's matching early-return),
// so the leading suspect is stale particles surviving the provider swap
// (never cleared, since CRPC_WORLD_RESET/particle_clear_all is proven to
// never run on this path -- MP_EVENT_LOGIN never fires here) touching a
// gstate.world that may be mid-teardown. This accessor answers the load-
// bearing question directly instead of guessing: are there actually any
// live particles at the moment of death? particle_test_count() below is
// CAVEWII_PARTICLE_TEST-gated (test-only); this is unconditionally built so
// main.c's probe can call it in a release/hardware build.
size_t particle_debug_total_count(void) {
	return s_particles->layers[0].count + s_particles->layers[1].count + s_particles->layers[2].count;
}

size_t particle_layer_count(unsigned layer) {
	return layer < PARTICLE_ATLAS_COUNT ? s_particles->layers[layer].count : 0u;
}

#if CW_PARTICLE_DIAG
/* C82: the type of a live particle from its own fields (diag only). */
static unsigned pd_classify(const struct particle* p) {
	if(p->portal) return PDT_PORTAL;
	if(p->atlas == TEXTURE_ATLAS_TERRAIN) return PDT_TERRAIN;
	if(p->spawner_fx == 2) return PDT_SPAWNER_FLAME;
	if(p->spawner_fx == 1) return p->dust ? PDT_REDDUST : PDT_BETA_SMOKE;
	switch(p->extra_fx) {
		case 1: return PDT_LAVA;
		case 2: return PDT_SPLASH;
		case 3: return PDT_EXPLODE;
		case 4: return PDT_ITEM_CRACK;
		case 5: return PDT_BUBBLE;
		default: break;
	}
	if(p->bubble) return PDT_DROWN_BUBBLE;
	uint8_t t = p->tex;
	if(t == tex_atlas_lookup_particle(TEXAT_PARTICLE_FLAME)) return PDT_FLAME;
	if(t == tex_atlas_lookup_particle(TEXAT_PARTICLE_EMBER)) return PDT_EMBER;
	if(t == tex_atlas_lookup_particle(TEXAT_PARTICLE_HEART)) return PDT_HEART;
	if(t == tex_atlas_lookup_particle(TEXAT_PARTICLE_NOTE)) return PDT_NOTE;
	if(t == tex_atlas_lookup_particle(TEXAT_PARTICLE_SPLASH_0)) return PDT_WOLF_SPLASH;
	for(unsigned k = 0; k < 5; k++)
		if(t == tex_atlas_lookup_particle(
			   (enum tex_atlas_entry)(TEXAT_PARTICLE_DROP_TINY_0 + k)))
			return PDT_RAIN_DROP;
	for(unsigned k = 0; k < 8; k++)
		if(t == tex_atlas_lookup_particle(
			   (enum tex_atlas_entry)(TEXAT_PARTICLE_SMOKE_0 + k)))
			return PDT_SMOKE_PLAIN;
	return PDT_OTHER;
}

/* C82: particle_update with the diagnostic on -- the same steps in the same
 * order (the same particle_update_one_impl body), plus per-type particle-
 * ticks, the collision-path timing and the entity scan hook. */
static __attribute__((noinline)) void particle_update_counted(void) {
	/* Calibration: PFX_CAL_PAIRS empty pairs of the same clock, in the same
	 * environment, so the report can subtract the clock-read cost each timed
	 * interval contains (the read-to-read time of an empty pair). */
	for(unsigned k = 0; k < PFX_CAL_PAIRS; k++) {
		uint64_t c0 = s_pd_clock();
		s_pd_cal_ns += s_pd_clock() - c0;
		s_pd_cal_pairs++;
	}
	entity_scan_diag_set(&s_pd_scan);
	for(size_t layer = 0; layer < PARTICLE_ATLAS_COUNT; layer++) {
		struct particle_ring* ring = &s_particles->layers[layer];
		particle_ring_linearize(ring);
		size_t survivors = 0;
		for(size_t i = 0; i < ring->count; i++) {
			struct particle* p = &ring->data[i];
			s_pd.t[pd_classify(p)]++;
			s_pd.pticks++;
			if(!particle_update_one_diag(p))
				continue;
			if(survivors != i)
				ring->data[survivors] = *p;
			survivors++;
		}
		ring->count = survivors;
	}
	struct particle_ring* fx=&s_particles->layers[TEXTURE_ATLAS_PARTICLES];
	for(size_t i=0;i<fx->count;) {
		struct particle* p=particle_ring_at(fx,i);
		if(p->extra_fx==1 && p->lava_emit) {
			vec3 at,v={p->tex_uv[0],p->portal_y,p->tex_uv[1]};
			glm_vec3_copy(p->pos_old,at); p->lava_emit=false;
			size_t head=fx->head, count=fx->count;
			s_pd_site = (uint8_t)(PDE_LAVA_TRAIL + 1u);
			particle_generate_beta_smoke(at,v,1.0F);
			s_pd_site = 0;
			if(fx->head!=head || fx->count!=count) {
				struct particle* q=particle_ring_at(fx,fx->count-1);
				s_pd.t[pd_classify(q)]++;
				s_pd.pticks++;
				(void)particle_update_one_diag(q);
			}
			if(fx->head!=head) continue;
		}
		i++;
	}
	entity_scan_diag_set(NULL);
}

#endif

/* PERF-PARTICLE-FIX (T1): at most one boat snapshot of the selected world's
 * client entity list per update, taken lazily at the first colliding move
 * (inside the C82 scan interval when the diag is on), instead of one full
 * list walk per nonzero-axis particle move (entity.h
 * entity_particle_boats_begin). The body is bound exactly as each move binds
 * it. */
static void particle_boats_begin(void) {
	s_particle_collision.on_server = false;
	entity_bind_world(&s_particle_collision, s_particles->light_world);
	entity_particle_boats_begin(&s_particle_collision);
}

void particle_update() {
	particle_boats_begin();
#if CW_PARTICLE_DIAG
	if(__builtin_expect(s_pd_on, 0)) {
		particle_update_counted();
		entity_particle_boats_end();
		return;
	}
#endif
	for(size_t layer = 0; layer < PARTICLE_ATLAS_COUNT; layer++) {
		struct particle_ring* ring = &s_particles->layers[layer];
		particle_ring_linearize(ring);
		size_t survivors = 0;
		for(size_t i = 0; i < ring->count; i++) {
			struct particle* p = &ring->data[i];
			if(!particle_update_one(p))
				continue;
			if(survivors != i)
				ring->data[survivors] = *p;
			survivors++;
		}
		ring->count = survivors;
	}
	struct particle_ring* fx=&s_particles->layers[TEXTURE_ATLAS_PARTICLES];
	for(size_t i=0;i<fx->count;) {
		struct particle* p=particle_ring_at(fx,i);
		if(p->extra_fx==1 && p->lava_emit) {
			vec3 at,v={p->tex_uv[0],p->portal_y,p->tex_uv[1]};
			glm_vec3_copy(p->pos_old,at); p->lava_emit=false;
			size_t head=fx->head, count=fx->count;
			particle_generate_beta_smoke(at,v,1.0F);
			/* EffectRenderer.updateEffects:36-43 reaches appended smoke in
			 * the same tick. Its first update draws no RNG. */
			if(fx->head!=head || fx->count!=count)
				(void)particle_update_one(particle_ring_at(fx,fx->count-1));
			if(fx->head!=head) continue; /* oldest eviction shifts logical i */
		}
		i++;
	}
	entity_particle_boats_end();
}

void particle_generate_smoke(vec3 center, float intensity) {
	PD_SITE(PDE_SMOKE_PUFF) /* C82 */
    int count = (int)ceilf(intensity * 4.0f);
    // always start at the largest smoke-frame
    uint8_t tex_smoke_base = tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_7);

    for (int i = 0; i < count; i++) {
        // Position jitter around center
        vec3 pos = {
            center[0] + (rnd() - 0.5f) * 0.3f,
            center[1] + 0.7f + rnd() * 0.2f,
            center[2] + (rnd() - 0.5f) * 0.3f
        };

        // Upward drift + slight horizontal drift
        vec3 vel = {
            (rnd() - 0.5f) * 0.01f,
            0.1f + rnd() * 0.02f,
            (rnd() - 0.5f) * 0.01f
        };

        // Shorter, randomized lifetime (10–20 ticks) × intensity
        float life = (10.0f + rnd() * 10.0f) * intensity;

        // Random gray shade: brightness between 50 (dark) and 200 (light)
        uint8_t brightness = (uint8_t)(rnd() * 150.0f + 50.0f);

        // Add particle without gravity (no damping), now with full RGBA:
        particle_add(
            pos,
            vel,
            tex_smoke_base,           // enum index for frame 7
            0.15f * intensity,        // size
            life,                     // lifetime in ticks
            false,                    // no gravity => no damping
            brightness,               // r
            brightness,               // g
            brightness,               // b
			false,
            TEXTURE_ATLAS_PARTICLES   // atlas
        );
    }
}

void particle_generate_wolf_tame_fx(vec3 center, bool hearts) {
	PD_SITE(PDE_WOLF_FX) /* C82 */
	/* Beta spawns SEVEN particles for EITHER outcome -- "heart" or "smoke" is
	 * the only difference, the position/velocity formula is shared:
	 *   x/z = pos +- width          (width == height == 0.8 for the wolf's
	 *                                 own box; EntityWolf ctor setSize(0.8F,
	 *                                 0.8F))
	 *   y   = pos + 0.5 .. pos + 0.5 + height
	 *   vel = independent zero-mean Gaussian(sigma=0.02) per axis
	 * drawn in Beta's own left-to-right argument-evaluation order: the three
	 * velocity gaussians (X,Y,Z) are locals assigned BEFORE the
	 * spawnParticle(...) call, then its position arguments are evaluated
	 * left-to-right (X,Y,Z) as part of that same call.
	 * [740c583: EntityWolf.showHeartsOrSmokeFX; EntityWolf ctor]
	 *
	 * (Prior code gave the smoke case an unrelated generic puff via
	 * particle_generate_smoke() and gave the heart case a too-narrow +-0.4
	 * uniform spread with an upward-biased, non-Gaussian velocity -- neither
	 * matched this method.) */
	const struct monster_def* wolf_def = monster_def_get(MONSTER_WOLF);
	float size = wolf_def->box_w; // == box_h, both 0.8F
	uint8_t tex = tex_atlas_lookup_particle(
		hearts ? TEXAT_PARTICLE_HEART : TEXAT_PARTICLE_SMOKE_7);
	for(int i = 0; i < 7; i++) {
		vec3 vel = {
			rand_gen_gaussian(&gstate.rand_src) * 0.02F,
			rand_gen_gaussian(&gstate.rand_src) * 0.02F,
			rand_gen_gaussian(&gstate.rand_src) * 0.02F,
		};
		vec3 pos = {
			center[0] + rnd() * size * 2.0F - size,
			center[1] + 0.5F + rnd() * size,
			center[2] + rnd() * size * 2.0F - size,
		};
		if(hearts) {
			particle_add(pos, vel, tex, 0.16F, 20.0F, false,
				255, 255, 255, true, TEXTURE_ATLAS_PARTICLES);
		} else {
			// Cosmetic-only (not Beta-cited): a random gray shade per puff,
			// matching the visual character the old particle_generate_smoke
			// delegate gave this branch, now under the correct geometry.
			uint8_t brightness = (uint8_t)(rnd() * 150.0F + 50.0F);
			particle_add(pos, vel, tex, 0.15F, 20.0F, false,
				brightness, brightness, brightness, false,
				TEXTURE_ATLAS_PARTICLES);
		}
	}
}

void particle_generate_wolf_splash(vec3 center, vec3 velocity, int count) {
	PD_SITE(PDE_WOLF_SPLASH) /* C82 */
	/* The local RPC boundary is not a trust boundary today, but cap the public
	 * helper at EntityWolf's mathematical maximum so a corrupt packet cannot
	 * turn one status event into an unbounded render-thread append burst. */
	if(count <= 0)
		return;
	if(count > WOLF_SHAKE_MAX_SPLASHES)
		count = WOLF_SHAKE_MAX_SPLASHES;
	uint8_t tex = tex_atlas_lookup_particle(TEXAT_PARTICLE_SPLASH_0);
	for(int i = 0; i < count; i++) {
		vec3 pos = {
			center[0] + (rnd() - 0.5F) * 0.8F,
			center[1] + 0.8F,
			center[2] + (rnd() - 0.5F) * 0.8F,
		};
		vec3 vel = {velocity[0], velocity[1], velocity[2]};
		particle_add(pos, vel, tex, 0.12F, 20.0F, true,
			255, 255, 255, false, TEXTURE_ATLAS_PARTICLES);
	}
}

void particle_generate_drown_bubbles(vec3 pos, vec3 vel) {
	PD_SITE(PDE_DROWN) /* C82 */
	uint8_t tex = tex_atlas_lookup_particle(TEXAT_PARTICLE_BUBBLE);
	for(int i = 0; i < DROWN_BUBBLE_COUNT; i++) {
		/* EntityLiving.onEntityUpdate:128-131: var2/var3/var4 = r - r, in
		 * Java's left-to-right order (C leaves `rnd() - rnd()` unsequenced,
		 * so every draw is its own statement). */
		float d[3];
		for(int k = 0; k < 3; k++) {
			float a = rnd();
			float b = rnd();
			d[k] = a - b;
		}
		vec3 at = {pos[0] + d[0], pos[1] + d[1], pos[2] + d[2]};
		/* EntityBubbleFX ctor: particleScale *= r*0.6+0.2 on the EntityFX
		 * base (r*0.5+0.5)*2 -- the 0.15 size unit maps particleScale 2.0,
		 * as particle_generate_tnt_smoke does. */
		float base = rnd() * 0.5F + 0.5F;
		float size = base * 0.15F * (rnd() * 0.6F + 0.2F);
		vec3 v;
		for(int k = 0; k < 3; k++)
			v[k] = vel[k] * 0.2F + (rnd() * 2.0F - 1.0F) * 0.02F;
		/* particleMaxAge = (int)(8/(r*0.8+0.2)); `if(particleMaxAge-- <= 0)`
		 * kills on update maxAge+1, our ring kills after `lifetime` updates. */
		int max_age = (int)(8.0F / (rnd() * 0.8F + 0.2F));
		struct particle* p = particle_add_p(at, v, tex, size,
			(float)(max_age + 1), false, 255, 255, 255, false,
			TEXTURE_ATLAS_PARTICLES);
		if(p)
			p->bubble = true;
	}
}

void particle_generate_tnt_smoke(vec3 entity_pos) {
	PD_SITE(PDE_TNT_FUSE) /* C82 */
	/*
		EntityTNTPrimed.onUpdate passes one zero-velocity "smoke" request at
		the exact entity position + 0.5Y. EntitySmokeFX then gives that particle
		a small randomized drift, dark-gray tint, 0.75..1.5 particle scale and
		an 8..40-tick lifetime. CaveWii's particle integrator is simpler than
		EntitySmokeFX, but matching the spawn count/origin and constructor
		distributions avoids the old four-puff, heavily-jittered trail.
	*/
	vec3 pos = {entity_pos[0], entity_pos[1] + 0.5f, entity_pos[2]};
	float mx = (rnd() * 2.0f - 1.0f) * 0.4f;
	float my = (rnd() * 2.0f - 1.0f) * 0.4f;
	float mz = (rnd() * 2.0f - 1.0f) * 0.4f;
	float speed = (rnd() + rnd() + 1.0f) * 0.15f;
	float length = sqrtf(mx * mx + my * my + mz * mz);
	if(length < 1.0e-7f) {
		mx = 0.0f;
		my = 1.0f;
		mz = 0.0f;
		length = 1.0f;
	}
	vec3 vel = {
		mx / length * speed * 0.04f,
		(my / length * speed * 0.4f + 0.1f) * 0.1f,
		mz / length * speed * 0.04f,
	};
	uint8_t gray = (uint8_t)(rnd() * 0.3f * 255.0f);
	float size = (rnd() * 0.5f + 0.5f) * 0.15f;
	float lifetime = 8.0f / (rnd() * 0.8f + 0.2f);

	particle_add(pos, vel,
				 tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_7), size,
				 lifetime, false, gray, gray, gray, false,
				 TEXTURE_ATLAS_PARTICLES);
}

#ifdef CAVEWII_PARTICLE_TEST
size_t particle_test_count(void) {
	return s_particles->layers[TEXTURE_ATLAS_TERRAIN].count
		+ s_particles->layers[TEXTURE_ATLAS_PARTICLES].count + s_particles->layers[TEXTURE_ATLAS_ITEMS].count;
}

bool particle_test_get(size_t index, struct particle* out) {
	if(!out)
		return false;
	for(size_t layer = 0; layer < PARTICLE_ATLAS_COUNT; layer++) {
		struct particle_ring* ring = &s_particles->layers[layer];
		if(index < ring->count) {
			*out = *particle_ring_at(ring, index);
			return true;
		}
		index -= ring->count;
	}
	return false;
}

size_t particle_test_evictions(particle_atlas_t atlas) {
	if(atlas != TEXTURE_ATLAS_TERRAIN
	   && atlas != TEXTURE_ATLAS_PARTICLES && atlas != TEXTURE_ATLAS_ITEMS)
		return 0;
	return s_particles->evictions[atlas];
}
#endif

/* EntityFX.<init>: base motion/scale, consumed in Java argument order.
 * Uses the established cosmetic client stream, never gameplay RNG. */
static void beta_particle_base(vec3 v, float* size) {
	for(int k = 0; k < 3; k++) v[k] = (rnd() * 2.0F - 1.0F) * .4F;
	float a = rnd(), b = rnd();
	float speed = (a + b + 1.0F) * .15F;
	float length = glm_vec3_norm(v);
	if(length > 0) glm_vec3_scale(v, speed * .4F / length, v);
	v[1] += .1F;
	(void)rnd(); (void)rnd();
	*size = (rnd() * .5F + .5F) * .2F;
	(void)rnd();
}

void particle_generate_beta_smoke(vec3 pos, vec3 velocity, float scale) {
	PD_SITE2(PDE_SMOKE_RPC, PDE_SMOKE_TICK) /* C82 */
	/* EntitySmokeFX.java:12-26; RenderGlobal:1302 largesmoke scale 2.5. */
	vec3 v; float size;
	beta_particle_base(v, &size);
	glm_vec3_scale(v, .1F, v); glm_vec3_add(v, velocity, v);
	uint8_t gray = (uint8_t)(rnd() * .3F * 255.0F);
	int life = (int)((float)(int)(8.0 / ((double)rnd() * .8 + .2)) * scale);
	struct particle* p = particle_add_p(pos,v,
		tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_0),size*.75F*scale,
		(float)life,false,gray,gray,gray,false,TEXTURE_ATLAS_PARTICLES);
	if(p) { p->spawner_fx = 1; p->age = life + 1; }
}

void particle_generate_beta_dust(vec3 pos) {
	PD_SITE(PDE_DUST) /* C82 */
	/* EntityReddustFX: zero red input is replaced by 1; green/blue 0.
	 * Same life/scale/animation as smoke, without smoke's buoyancy. */
	vec3 v; float size;
	beta_particle_base(v, &size); glm_vec3_scale(v, .1F, v);
	float brightness = rnd() * .4F + .6F;
	uint8_t red = (uint8_t)((rnd() * .2F + .8F) * brightness * 255.0F);
	(void)rnd(); (void)rnd();
	int life = (int)(8.0 / ((double)rnd() * .8 + .2));
	struct particle* p = particle_add_p(pos,v,
		tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_0),size*.75F,
		(float)life,false,red,0,0,false,TEXTURE_ATLAS_PARTICLES);
	if(p) { p->spawner_fx = 1; p->dust = true; p->age = life + 1; }
}

void particle_generate_beta_bubble(vec3 pos, vec3 velocity) {
	PD_SITE2(PDE_BUBBLE_RPC, PDE_BUBBLE_TICK) /* C82 */
	/* EntityBubbleFX.java:4-18; same class as drowning, one exact origin. */
	vec3 v; float size;
	beta_particle_base(v,&size);
	size *= rnd() * .6F + .2F;
	for(int k=0;k<3;k++) v[k]=velocity[k]*.2F+(rnd()*2.0F-1.0F)*.02F;
	int life=(int)(8.0/((double)rnd()*.8+.2));
	struct particle* p=particle_add_p(pos,v,tex_atlas_lookup_particle(TEXAT_PARTICLE_BUBBLE),
		size,(float)(life+1),false,255,255,255,false,TEXTURE_ATLAS_PARTICLES);
	if(p) { p->bubble=true; p->extra_fx=5; }
}

void particle_generate_beta_splash(vec3 pos, vec3 velocity) {
	PD_SITE2(PDE_SPLASH_RPC, PDE_SPLASH_TICK) /* C82 */
	/* EntityRainFX.<init>, EntitySplashFX.<init>: rain tile19..22 +1;
	 * incoming motion is used ONLY for a horizontal, zero-Y request. */
	vec3 v; float size;
	beta_particle_base(v,&size);
	v[0]*=.3F; v[2]*=.3F; v[1]=rnd()*.2F+.1F;
	int tile=rand_gen_int(&gstate.rand_src,4);
	int life=(int)(8.0/((double)rnd()*.8+.2));
	if(velocity[1]==0 && (velocity[0]!=0 || velocity[2]!=0)) {
		glm_vec3_copy(velocity,v); v[1]=.1F;
	}
	struct particle* p=particle_add_p(pos,v,
		tex_atlas_lookup_particle(TEXAT_PARTICLE_DROP_TINY_1+tile),
		size,(float)(life+1),false,255,255,255,false,TEXTURE_ATLAS_PARTICLES);
	if(p) p->extra_fx=2;
}

void particle_generate_beta_lava(vec3 pos) {
	PD_SITE(PDE_LAVA_POP) /* C82 */
	/* EntityLavaFX.java:6-20: tile49, full light, rising arc. */
	vec3 v; float size;
	beta_particle_base(v,&size); glm_vec3_scale(v,.8F,v);
	v[1]=rnd()*.4F+.05F; size*=rnd()*2.0F+.2F;
	int life=(int)(16.0/((double)rnd()*.8+.2));
	struct particle* p=particle_add_p(pos,v,tex_atlas_lookup_particle(TEXAT_PARTICLE_EMBER),
		size,(float)(life+1),false,255,255,255,true,TEXTURE_ATLAS_PARTICLES);
	if(p) { p->extra_fx=1; p->lifetime=life; }
}

static void particle_generate_beta_explode(vec3 pos,vec3 velocity) {
	/* EntityExplodeFX.java:5-14. Base draws precede subclass replacement. */
	vec3 v; float size;
	beta_particle_base(v,&size);
	for(int k=0;k<3;k++) v[k]=velocity[k]+(rnd()*2.0F-1.0F)*.05F;
	uint8_t gray=(uint8_t)((rnd()*.3F+.7F)*255.0F);
	float a=rnd(), b=rnd(); size=(a*b*6.0F+1.0F)*.1F;
	int life=(int)(16.0/((double)rnd()*.8+.2))+2;
	struct particle* p=particle_add_p(pos,v,tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_0),
		size,(float)(life+1),false,gray,gray,gray,false,TEXTURE_ATLAS_PARTICLES);
	if(p) { p->extra_fx=3; p->lifetime=life; }
}

void particle_generate_beta_death(vec3 pos,float width,float height) {
	PD_SITE(PDE_MOB_DEATH) /* C82 */
	/* EntityLiving.onEntityUpdate:160-166: twenty, velocity draws first. */
	for(int i=0;i<20;i++) {
		vec3 v,p;
		for(int k=0;k<3;k++) v[k]=rand_gen_gaussian(&gstate.rand_src)*.02F;
		p[0]=pos[0]+rnd()*width*2.0F-width;
		p[1]=pos[1]+rnd()*height;
		p[2]=pos[2]+rnd()*width*2.0F-width;
		particle_generate_beta_explode(p,v);
	}
}

void particle_generate_beta_fragment(vec3 pos,uint8_t item_tex) {
	PD_SITE(PDE_SNOWBALL) /* C82 */
	/* EntitySlimeFX: item atlas layer2, quarter-tile jitter, half scale,
	 * Block.blockSnow.blockParticleGravity (Block.java default1). */
	vec3 v;
	for(int k=0;k<3;k++) v[k]=(rnd()*2.0F-1.0F)*.4F;
	float a=rnd(),b=rnd(),speed=(a+b+1.0F)*.15F;
	float length=glm_vec3_norm(v);
	if(length>0) glm_vec3_scale(v,speed*.4F/length,v);
	v[1]+=.1F;
	float u=rnd()*3.0F, t=rnd()*3.0F;
	float size=(rnd()*.5F+.5F)*.1F;
	int life=(int)(4.0F/(rnd()*.9F+.1F));
	struct particle* p=particle_add_p(pos,v,item_tex,size,(float)(life+1),false,
		255,255,255,false,TEXTURE_ATLAS_ITEMS);
	if(p) {
		p->extra_fx=4; p->lifetime=life;
		p->tex_uv[0]=((item_tex%16)+u/4.0F)/16.0F;
		p->tex_uv[1]=((item_tex/16)+t/4.0F)/16.0F;
	}
}

void particle_generate_beta_slime(vec3 pos,int size) {
	PD_SITE(PDE_SLIME) /* C82 */
	/* EntitySlime.onUpdate:48-56; Item.java: slimeBall icon(14,1). */
	for(int i=0;i<size*8;i++) {
		float angle=rnd()*3.1415927F*2.0F, radius=rnd()*.5F+.5F;
		/* MathHelper.java:6-12, static initializer: evaluate the same table
		 * entries on demand; no shared lazy table initialization on threads. */
		int si=(int)(angle*10430.378F)&65535;
		int ci=(int)(angle*10430.378F+16384.0F)&65535;
		float sx=(float)sin((double)si*3.141592653589793*2.0/65536.0);
		float cz=(float)sin((double)ci*3.141592653589793*2.0/65536.0);
		vec3 p={pos[0]+sx*size*.5F*radius,pos[1],pos[2]+cz*size*.5F*radius};
		particle_generate_beta_fragment(p,30);
	}
}

void particle_generate_beta_water_entry(vec3 pos,float min_y,float width,vec3 velocity) {
	PD_SITE(PDE_WATER_ENTRY) /* C82 */
	/* Entity.onEntityUpdate:178-192: loop condition is float '<', hence
	 * ceil(1+width*20), not truncation. Bubble Y-velocity consumes a draw. */
	for(int kind=0;kind<2;kind++)
		for(int i=0;(float)i<1.0F+width*20.0F;i++) {
			float x=(rnd()*2.0F-1.0F)*width;
			float z=(rnd()*2.0F-1.0F)*width;
			vec3 p={pos[0]+x,floorf(min_y)+1.0F,pos[2]+z},v;
			glm_vec3_copy(velocity,v);
			if(kind==0) { v[1]-=rnd()*.2F; particle_generate_beta_bubble(p,v); }
			else particle_generate_beta_splash(p,v);
		}
}

void particle_generate_beta_boat_wake(vec3 pos,vec3 velocity,float yaw) {
	PD_SITE(PDE_BOAT_WAKE) /* C82 */
	/* EntityBoat.onUpdate:223-242: threshold>.15, ceil(1+speed*60).
	 * yaw is Beta rotationYaw in radians at the call boundary. */
	double speed=sqrt((double)velocity[0]*velocity[0]+(double)velocity[2]*velocity[2]);
	if(speed<=.15) return;
	double c=cos(yaw),s=sin(yaw);
	for(int i=0;(double)i<1.0+speed*60.0;i++) {
		double a=(double)(rnd()*2.0F-1.0F);
		double side=(rand_gen_int(&gstate.rand_src,2)*2-1)*.7;
		vec3 p; p[1]=pos[1]-.125F;
		if(rand_gen_int(&gstate.rand_src,2)!=0) {
			p[0]=pos[0]-c*a*.8+s*side; p[2]=pos[2]-s*a*.8-c*side;
		} else { p[0]=pos[0]+c+s*a*.7; p[2]=pos[2]+s-c*a*.7; }
		particle_generate_beta_splash(p,velocity);
	}
}

void particle_generate_spawner(vec3 pos) {
	PD_SITE(PDE_FURNACE_SPAWNER) /* C82 */
	/* EntityFX ctor then EntitySmokeFX / EntityFlameFX, Beta 1.7.3.
	 * Cosmetic RNG remains the client stream, never the world's gameplay RNG.
	 * EntityFlameFX's three jitter assignments are discarded (no effect). */
	for(int kind = 1; kind <= 2; kind++) {
		vec3 v;
		for(int k = 0; k < 3; k++)
			v[k] = (rnd() * 2.0F - 1.0F) * .4F;
		float a = rnd(), b = rnd();
		float speed = (a + b + 1.0F) * .15F;
		float length = glm_vec3_norm(v);
		if(length > 0)
			glm_vec3_scale(v, speed * .4F / length, v);
		v[1] += .1F;
		(void)rnd();
		(void)rnd(); /* sprite jitter */
		float size = (rnd() * .5F + .5F) * .2F;
		(void)rnd(); /* overridden base lifetime */
		glm_vec3_scale(v, kind == 1 ? .1F : .01F, v);
		uint8_t gray = 255;
		if(kind == 1) {
			gray = (uint8_t)(rnd() * .3F * 255.0F);
			size *= .75F;
		} else
			for(int k = 0; k < 6; k++)
				(void)rnd();
		int life = (int)(8.0 / ((double)rnd() * .8 + .2)) + (kind == 2 ? 4 : 0);
		/* Both ordinary display particles and successful-spawn bursts obey
		 * RenderGlobal's distance gate, including a nearby guest view. */
		struct particle* p = particle_add_p(
			pos, v,
			tex_atlas_lookup_particle(kind == 1 ? TEXAT_PARTICLE_SMOKE_0 :
												  TEXAT_PARTICLE_FLAME),
			size, (float)life, false, gray, gray, gray, false,
			TEXTURE_ATLAS_PARTICLES);
		if(p) {
			p->spawner_fx = (uint8_t)kind;
			p->age = life + 1;
		}
	}
}

void particle_generate_torch(vec3 pos) {
	PD_SITE(PDE_TORCH) /* C82 */
    uint8_t tex_flame      = tex_atlas_lookup_particle(TEXAT_PARTICLE_FLAME);
    uint8_t tex_smoke_base = tex_atlas_lookup_particle(TEXAT_PARTICLE_SMOKE_7);

    // spawn 2 sparks per call
    for (int i = 0; i < 2; i++) {
        // flickering flame spark
        vec3 vel_f = {
            (rnd() - 0.5f) * 0.015f,
            0.015f + rnd() * 0.01f,
            (rnd() - 0.5f) * 0.015f
        };
        float size_f = 0.04f + rnd() * 0.04f;   // size 0.04–0.08
        float life_f = 6.0f  + rnd() * 2.0f;    // lifetime 6–8 ticks

        particle_add(
            pos, vel_f,
            tex_flame,
            size_f, life_f,
            false,    // no gravity (no damping)
			255, 255, 255,     // full brightness for flame
			true,
            TEXTURE_ATLAS_PARTICLES
        );

        // occasional smoke: about 1 in 10 sparks
        if (rnd() < 0.1f) {
            // a) smaller smoke puff
            vec3 vel_s = {
                (rnd() - 0.5f) * 0.006f,
                0.008f + rnd() * 0.005f,
                (rnd() - 0.5f) * 0.006f
            };
            vec3 spawn = {
                pos[0] + (rnd() - 0.5f) * 0.03f,
                pos[1] + (rnd() - 0.5f) * 0.03f,
                pos[2] + (rnd() - 0.5f) * 0.03f
            };
            float size_s = 0.06f + rnd() * 0.04f;   // now 0.06–0.10
            float life_s = 10.0f + rnd() * 10.0f;
            uint8_t brightness_s = (uint8_t)(rnd() * 100.0f + 50.0f);

            particle_add(
                spawn, vel_s,
                tex_smoke_base,
                size_s, life_s,
                false,          // no gravity => no damping
	            brightness_s,               // r
	            brightness_s,               // g
	            brightness_s,               // b,   // varied gray brightness
				false,
                TEXTURE_ATLAS_PARTICLES
            );
        }
    }
}

void particle_render(mat4 view, vec3 camera, float delta) {
    gfx_matrix_modelview(view);
    gfx_lighting(false);

    // Terrain/block particles
    gfx_bind_texture(&texture_terrain);
	struct particle_ring* terrain
		= &s_particles->layers[TEXTURE_ATLAS_TERRAIN];
	for(size_t i = 0; i < terrain->count; i++)
		render_single(particle_ring_at(terrain, i), camera, delta);

    // Particle-atlas particles (sparks, smoke, etc)
    gfx_bind_texture(&texture_particles);
	struct particle_ring* fx
		= &s_particles->layers[TEXTURE_ATLAS_PARTICLES];
	for(size_t i = 0; i < fx->count; i++)
		render_single(particle_ring_at(fx, i), camera, delta);

	/* V2-FIX: no item-atlas bind on the (usual) frame with no fragments. */
	struct particle_ring* fragments=&s_particles->layers[TEXTURE_ATLAS_ITEMS];
	if(fragments->count) {
		gfx_bind_texture(&texture_items);
		for(size_t i=0;i<fragments->count;i++)
			render_single(particle_ring_at(fragments,i),camera,delta);
	}
    gfx_lighting(true);
}

/* ---- Split-dims B2: particle systems -------------------------------------- */

struct particle_system* particle_system_primary(void) {
	return &s_particle_primary;
}

struct particle_system* particle_system_create(struct world* w) {
	assert(w);
	struct particle_system* sys = calloc(1, sizeof(*sys));
	if(sys)
		sys->light_world = w;
	return sys;
}

void particle_system_destroy(struct particle_system* sys) {
	if(!sys)
		return;
	/* The primary is static storage bound to gstate.world for the process
	 * lifetime, and a selected system is still in use: refuse both. */
	assert(sys != &s_particle_primary && sys != s_particles);
	if(sys == &s_particle_primary || sys == s_particles)
		return;
	for(size_t i = 0; i < PARTICLE_ATLAS_COUNT; i++)
		mem2_free(sys->layers[i].data);
	free(sys);
}

struct particle_system* particle_system_select(struct particle_system* sys) {
	struct particle_system* previous = s_particles;
	s_particles = sys ? sys : &s_particle_primary;
	return previous;
}

struct particle_system* particle_system_selected(void) {
	return s_particles;
}

void particle_system_clear(struct particle_system* sys) {
	struct particle_system* previous = particle_system_select(sys);
	particle_clear_all();
	particle_system_select(previous);
}

size_t particle_system_count(const struct particle_system* sys) {
	return sys ? sys->layers[0].count + sys->layers[1].count + sys->layers[2].count : 0;
}

size_t particle_system_mem2_bytes(const struct particle_system* sys) {
	/* The rings are the system's only variable storage and they live in MEM2
	 * (mem2_realloc above); the fixed struct itself is counted by the owner
	 * that allocated it. Capacity, not count: rings never shrink. */
	return sys ? (sys->layers[0].capacity + sys->layers[1].capacity + sys->layers[2].capacity)
			* sizeof(struct particle)
			   : 0;
}

size_t particle_system_struct_bytes(void) {
	return sizeof(struct particle_system);
}

void particle_system_set_camera(struct particle_system* sys, vec3 p) {
	if(sys)
		glm_vec3_copy(p, sys->camera);
}

#if CW_PARTICLE_DIAG
/* C82 PERF-PARTICLE-DIAG (particle_diag.h). */
void particle_diag_enable(bool on, particle_diag_clock_fn now_ns) {
	assert(!on || now_ns);
	s_pd_on = on && now_ns;
	s_pd_site = 0;
	s_pd_clock = now_ns;
	memset(&s_pd, 0, sizeof s_pd);
	memset(&s_pd_scan, 0, sizeof s_pd_scan);
	s_pd_scan.now_ns = now_ns;
	s_pd_coll_ns = s_pd_cal_ns = 0;
	s_pd_cal_pairs = 0;
	entity_scan_diag_set(NULL);
}

bool particle_diag_enabled(void) {
	return s_pd_on;
}

void particle_diag_note_update(uint32_t us, bool server_ran) {
	s_pd.pu_calls++;
	if(us > s_pd.pu_max_us)
		s_pd.pu_max_us = us;
	s_pd.srv_ran += server_ran;
}

void particle_diag_take(struct particle_diag_window* out) {
	out->s[PDS_PU_CALLS] += s_pd.pu_calls;
	if(s_pd.pu_max_us > out->s[PDS_PU_MAX_US])
		out->s[PDS_PU_MAX_US] = s_pd.pu_max_us;
	out->s[PDS_PARTICLE_TICKS] += s_pd.pticks;
	out->s[PDS_COLL_UPDATES] += s_pd.coll_n;
	out->s[PDS_COLL_US] += (uint32_t)(s_pd_coll_ns / 1000u);
	out->s[PDS_SCAN_CALLS] += s_pd_scan.calls;
	out->s[PDS_SCAN_VISITS] += s_pd_scan.visits;
	out->s[PDS_SCAN_US] += (uint32_t)(s_pd_scan.ns / 1000u);
	if(s_pd_scan.max_list > out->s[PDS_SCAN_MAX_LIST])
		out->s[PDS_SCAN_MAX_LIST] = s_pd_scan.max_list;
	out->s[PDS_SCAN_BOATS] += s_pd_scan.boats;
	out->s[PDS_PU_SRV_RAN] += s_pd.srv_ran;
	out->s[PDS_SPAWN_CULLED] += s_pd.culled;
	out->s[PDS_SPAWN_EVICTED] += s_pd.evicted;
	out->s[PDS_CAL_PAIRS] += s_pd_cal_pairs;
	out->s[PDS_CAL_NS] += (uint32_t)(s_pd_cal_ns > UINT32_MAX ? UINT32_MAX : s_pd_cal_ns);
	for(unsigned k = 0; k < PDT_COUNT; k++)
		out->t[k] += s_pd.t[k];
	for(unsigned k = 0; k < PDE_COUNT; k++) {
		out->es[k] += s_pd.es[k];
		out->ec[k] += s_pd.ec[k];
	}
	memset(&s_pd, 0, sizeof s_pd);
	s_pd_scan.ns = 0;
	s_pd_scan.calls = s_pd_scan.visits = s_pd_scan.max_list = 0;
	s_pd_scan.boats = 0;
	s_pd_coll_ns = s_pd_cal_ns = 0;
	s_pd_cal_pairs = 0;
}
#endif
