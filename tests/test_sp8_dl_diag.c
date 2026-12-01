#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "world.h"

static struct chunk_dl_diag sample(void) {
	struct chunk_dl_diag d;
	unsigned frames = 0;
	while(!chunk_dl_diag_step(&d)) assert(++frames < 10000);
	return d;
}

int main(void) {
	struct world w;
	world_create(&w);
	struct chunk* c = chunk_alloc();
	assert(c);
	chunk_init(c, &w, 0, 0, 0);
	chunk_ref(c);
	/* A finalized installed-list fixture: no GL context or actual rendering. */
	c->has_displist[0] = true;
	c->mesh[0] = (struct displaylist){.accounted = true, .length = 96};
	chunk_mesh_note_installed(c, 7);
	c->dirty_generation = 7;
	struct chunk_dl_diag d = sample();
	assert(d.orphan_lists == 1 && d.orphan_bytes == 96);
	assert(d.old_lists == 0 && d.old_bytes == 0);
	struct world_section section = {0};
	section.column[0] = c;
	dict_wsection_set_at(w.sections, SECTION_TO_ID(0, 0), section);
	d = sample();
	assert(d.orphan_lists == 0 && d.old_lists == 0);
	struct world_dl_census census;
	world_dl_census(&w, 0, &census);
	assert(census.max_column_lists == 1 && census.columns_over_twice_bound == 0);
	c->dirty_generation = 8;
	d = sample();
	assert(d.old_lists == 1 && d.old_bytes == 96 && !d.orphan_lists);
	/* Current replacement retires the old generation marker. */
	chunk_mesh_note_installed(c, 8);
	d = sample();
	assert(!d.old_lists && !d.orphan_lists);
	/* Same coordinate, DIFFERENT shell is still an orphan, not resident. */
	struct chunk replacement = {0};
	section.column[0] = &replacement;
	dict_wsection_set_at(w.sections, SECTION_TO_ID(0, 0), section);
	d = sample();
	assert(d.orphan_lists == 1 && d.orphan_bytes == 96);
	dict_wsection_erase(w.sections, SECTION_TO_ID(0, 0));
	/* A retained owner may outlive its world's dictionary/payload. */
	world_destroy(&w);
	d = sample();
	assert(d.orphan_lists == 1 && d.orphan_bytes == 96);
	/* Do not destroy the synthetic, unallocated list or stack shell. */
	c->has_displist[0] = false;
	chunk_unref(c);
	d = sample();
	assert(!d.orphan_lists && !d.old_lists);
	puts("PASS SP8: detached/replaced owner 1 list/96 B; old generation 1/96; retirement 0");
	return 0;
}
