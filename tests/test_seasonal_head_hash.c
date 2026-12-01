/* Copyright (c) 2026 CaveWii_v2 contributors
 * SEASONAL-CODE: the render-only Halloween head choice.
 *   - only zombie, skeleton and zombie pigman (the Beta mobs later Java gives
 *     a head; a spider-jockey rider is an ordinary skeleton entity);
 *   - only in SEASON_HALLOWEEN;
 *   - later-Java chances: 22.5% carved pumpkin, 2.5% jack-o'-lantern;
 *   - a pure function of (entity id, season): same answer every call, no
 *     hidden state, so nothing can be stored, sent or drawn from the world
 *     RNG. */
#include "game/seasonal.h"
#include "block/blocks_data.h"
#include "entity/monsters_object.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

static unsigned failures;
#define CHECK(c, label)                                                        \
	do {                                                                       \
		if(!(c)) {                                                             \
			printf("FAIL: %s (%s:%d)\n", label, __FILE__, __LINE__);           \
			failures++;                                                        \
		}                                                                      \
	} while(0)

int main(void) {
	/* Eligibility: exactly three monster ids. */
	unsigned eligible = 0;
	for(int id = -4; id < 64; id++)
		if(seasonal_mob_eligible(id))
			eligible++;
	CHECK(eligible == 3, "exactly three eligible mob ids");
	CHECK(seasonal_mob_eligible(MONSTER_ZOMBIE), "zombie");
	CHECK(seasonal_mob_eligible(MONSTER_SKELETON), "skeleton (incl. jockey rider)");
	CHECK(seasonal_mob_eligible(MONSTER_PIG_ZOMBIE), "zombie pigman");
	CHECK(!seasonal_mob_eligible(MONSTER_GIANT), "giant: no");
	CHECK(!seasonal_mob_eligible(MONSTER_CREEPER), "creeper: no");
	CHECK(!seasonal_mob_eligible(MONSTER_SPIDER), "spider: no");

	/* Distribution over 200k consecutive ids (ids are handed out in order). */
	const uint32_t N = 200000;
	unsigned pumpkin = 0, jack = 0;
	for(uint32_t id = 0; id < N; id++) {
		enum seasonal_head h = seasonal_mob_head(id, MONSTER_ZOMBIE, SEASON_HALLOWEEN);
		pumpkin += h == SEASONAL_HEAD_PUMPKIN;
		jack += h == SEASONAL_HEAD_JACK_O_LANTERN;
		CHECK(h == seasonal_mob_head(id, MONSTER_ZOMBIE, SEASON_HALLOWEEN),
			  "same id -> same head (pure)");
		CHECK(h == seasonal_mob_head(id, MONSTER_SKELETON, SEASON_HALLOWEEN),
			  "the head does not depend on which eligible mob it is");
		CHECK(seasonal_mob_head(id, MONSTER_ZOMBIE, SEASON_NONE) == SEASONAL_HEAD_NONE,
			  "no head outside Halloween");
		CHECK(seasonal_mob_head(id, MONSTER_ZOMBIE, SEASON_CHRISTMAS) == SEASONAL_HEAD_NONE,
			  "no head at Christmas");
		CHECK(seasonal_mob_head(id, MONSTER_CREEPER, SEASON_HALLOWEEN) == SEASONAL_HEAD_NONE,
			  "no head on a creeper");
		CHECK(seasonal_mob_head(id, MONSTER_GIANT, SEASON_HALLOWEEN) == SEASONAL_HEAD_NONE,
			  "no head on a giant");
		if(failures > 20)
			break;
	}
	double p = 100.0 * pumpkin / N, j = 100.0 * jack / N;
	printf("pumpkin %.3f%% (target 22.5), jack-o'-lantern %.3f%% (target 2.5)\n", p, j);
	CHECK(fabs(p - 22.5) < 0.5, "carved pumpkin within 0.5 pt of 22.5%");
	CHECK(fabs(j - 2.5) < 0.25, "jack-o'-lantern within 0.25 pt of 2.5%");

	/* Spread: in every block of 100 consecutive ids at least one head (no
	 * long all-plain or all-pumpkin runs from a weak hash). */
	unsigned worst_gap = 0, gap = 0;
	for(uint32_t id = 0; id < N; id++) {
		if(seasonal_mob_head(id, MONSTER_ZOMBIE, SEASON_HALLOWEEN) != SEASONAL_HEAD_NONE)
			gap = 0;
		else if(++gap > worst_gap)
			worst_gap = gap;
	}
	printf("longest run without a head: %u ids\n", worst_gap);
	CHECK(worst_gap < 100, "no 100-id run without a head");

	/* Head -> block: the pack's own pumpkin blocks, nothing else. */
	CHECK(seasonal_head_block(SEASONAL_HEAD_NONE) == 0, "none -> 0");
	CHECK(seasonal_head_block(SEASONAL_HEAD_PUMPKIN) == BLOCK_PUMPKIN, "pumpkin 86");
	CHECK(seasonal_head_block(SEASONAL_HEAD_JACK_O_LANTERN) == BLOCK_PUMPKIN_LIT,
		  "jack-o'-lantern 91");

	if(failures) {
		printf("test_seasonal_head_hash: %u FAILED\n", failures);
		return 1;
	}
	printf("test_seasonal_head_hash: PASS\n");
	return 0;
}
