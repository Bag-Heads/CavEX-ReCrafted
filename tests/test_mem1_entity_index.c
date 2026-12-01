/* GPL-3.0-or-later. Beta World.java:1323-1333 removes old section
 * membership before adding new; Chunk.java:381-390 removes the old entry.
 * Scalar stale IDs are not entities and must not retain visited sections.
 * The real native stream/mesh census is tools/mem1_stream.c. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "platform/mem2.h"

int main(void) {
	size_t entry_mem2 = mem2_stat_alloc_calls() - mem2_stat_free_calls();
	struct server_local* s = calloc(1, sizeof *s);
	assert(s);
	dict_entity_init(s->entities);
	s->player.has_pos = true;
	s->player.y = 65;
	size_t peak_lists = 0;
	for(unsigned step = 0; step <= 512; step++) {
		s->player.x = step * 16 + 0.5;
		server_local_refresh_player_membership(s);
		if(!(step % 64)) {
			size_t lists = dict_entity_sections_size(s->entity_sections[0]);
			if(lists > peak_lists) peak_lists = lists;
			fprintf(stderr, "INDEX blocks=%u lists=%zu metadata_bytes=%zu\n",
				step * 16, lists, lists * sizeof(struct server_entity_section));
		}
	}
	assert(peak_lists <= 1 && "stale entity sections grow with distance");
	server_local_entity_sections_reset(s);
	assert(mem2_stat_alloc_calls() - mem2_stat_free_calls() == entry_mem2);
	for(unsigned i = 0; i < SERVER_LOCAL_WORLD_SLOTS; i++)
		if(s->entity_sections_ready[i]) dict_entity_sections_clear(s->entity_sections[i]);
	dict_entity_clear(s->entities);
	free(s);
	return 0;
}
