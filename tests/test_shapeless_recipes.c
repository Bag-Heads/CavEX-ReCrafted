/*
	Batch C / FH-09, FH-10, FH-11: the shapeless recipe engine (Beta
	ShapelessRecipes.matches) + RecipesDyes' 31 recipes (16-iteration wool
	recolour loop + 15 dye-mix recipes), plus the two shaped recipes that
	round out the batch: cookie (RecipesFood) and the fishing rod
	(CraftingManager). All shapes/outputs transcribed from the recovered
	decompile (740c583); see the citations inline.

	recipe_match/recipe_match_shapeless are pure id+durability matching (no
	item registry, no rendering), so this links only recipe.c -- the same
	minimal convention as test_piston_recipe.c / test_sign_recipe.c /
	test_compass_clock_recipe.c's sibling minimal tests.
*/

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "block/blocks_data.h"
#include "item/items.h"
#include "item/recipe.h"

static void clear_grid(struct item_data slots[9], bool empty[9]) {
	for(int i = 0; i < 9; i++) {
		slots[i] = (struct item_data) {0};
		empty[i] = true;
	}
}

static void place(struct item_data slots[9], bool empty[9], int idx,
				  uint16_t id, uint16_t durability) {
	slots[idx]
		= (struct item_data) {.id = id, .durability = durability, .count = 1};
	empty[idx] = false;
}

/* A5: output goldens, transcribed from the Beta 1.7.3 RetroMCP CLIENT
 * minecraft/src_original/net/minecraft/src/ in a local RetroMCP checkout.
 * Sources: CraftingManager constructor; RecipesTools/RecipesWeapons/
 * RecipesIngots/RecipesFood/RecipesCrafting/RecipesArmor/RecipesDyes.addRecipes.
 * Item.java: shiftedIndex = 256 + constructor id; Block.java: blockID = id.
 * ItemStack constructors: omitted count = 1, omitted damage = 0.
 * BlockCloth.func_21035_d: wool damage = ~dye & 15.
 *
 * Columns are literal output {id, damage, count}, NEVER engine constants or
 * values copied from recipe.c. Rows follow CaveWii's registry order, not
 * Beta's sorted order; every registered row must have exactly one golden.
 * CM below means CraftingManager. Iron chest is the existing non-Beta
 * addition: explicitly pinned separately from the Beta parity claim.
 * CaveWii folds CM's coal/charcoal torches into one wildcard recipe.
 */
struct output_golden {
	unsigned id, damage, count;
};

static const struct output_golden shaped_outputs[] = {
	{261, 0, 1}, /* RecipesWeapons: bow */
	{41, 0, 1}, /* RecipesIngots: gold block */
	{42, 0, 1}, /* RecipesIngots: iron block */
	{57, 0, 1}, /* RecipesIngots: diamond block */
	{22, 0, 1}, /* RecipesIngots: lapis block */
	{54, 0, 1}, /* RecipesCrafting: chest */
	{200, 0, 1}, /* CaveWii addition: iron chest, NO Beta equivalent */
	{61, 0, 1}, /* RecipesCrafting: furnace */
	{84, 0, 1}, /* CM: jukebox */
	{25, 0, 1}, /* CM: note block */
	{47, 0, 1}, /* CM: bookshelf */
	{46, 0, 1}, /* CM: TNT */
	{65, 0, 2}, /* CM: ladder */
	{328, 0, 1}, /* CM: minecart */
	{342, 0, 1}, /* CM: chest minecart */
	{343, 0, 1}, /* CM: furnace minecart */
	{333, 0, 1}, /* CM: boat */
	{325, 0, 1}, /* CM: bucket */
	{354, 0, 1}, /* CM: cake */
	{66, 0, 16}, /* CM: rail */
	{27, 0, 6}, /* CM: powered rail */
	{28, 0, 6}, /* CM: detector rail */
	{53, 0, 4}, /* CM: wooden stairs */
	{67, 0, 4}, /* CM: cobblestone stairs */
	{322, 0, 1}, /* CM: golden apple */
	{347, 0, 1}, /* CM: clock */
	{345, 0, 1}, /* CM: compass */
	{358, 0, 1}, /* CM: map (allocation is outside this registry test) */
	{23, 0, 1}, /* CM: dispenser */
	{85, 0, 2}, /* CM: fence */
	{324, 0, 1}, /* CM: wooden door */
	{96, 0, 2}, /* CM: trapdoor */
	{323, 0, 1}, /* CM: sign ITEM */
	{330, 0, 1}, /* CM: iron door */
	{281, 0, 4}, /* CM: bowls */
	{355, 0, 1}, /* CM: bed */
	{359, 0, 1}, /* RecipesTools: shears */
	{58, 0, 1}, /* RecipesCrafting: workbench */
	{24, 0, 1}, /* RecipesCrafting: sandstone */
	{80, 0, 1}, /* CM: snow block */
	{82, 0, 1}, /* CM: clay block */
	{45, 0, 1}, /* CM: bricks */
	{89, 0, 1}, /* CM: glowstone */
	{35, 0, 1}, /* CM: white wool from string */
	{259, 0, 1}, /* CM: flint and steel */
	{262, 0, 4}, /* RecipesWeapons: arrows */
	{282, 0, 1}, /* RecipesFood: red/brown mushroom stew */
	{282, 0, 1}, /* RecipesFood: brown/red mushroom stew */
	{339, 0, 3}, /* CM: paper */
	{340, 0, 1}, /* CM: book */
	{44, 3, 3}, /* CM: cobblestone slabs */
	{44, 0, 3}, /* CM: stone slabs */
	{44, 1, 3}, /* CM: sandstone slabs */
	{44, 2, 3}, /* CM: wooden slabs */
	{297, 0, 1}, /* CM: bread */
	{280, 0, 4}, /* CM: sticks */
	{50, 0, 4}, /* CM: torches (coal or charcoal) */
	{91, 0, 1}, /* CM: jack-o-lantern */
	{321, 0, 1}, /* CM: painting */
	{69, 0, 1}, /* CM: lever */
	{76, 0, 1}, /* CM: redstone torch */
	{356, 0, 1}, /* CM: repeater ITEM */
	{33, 0, 1}, /* CM: piston */
	{29, 0, 1}, /* CM: sticky piston */
	{70, 0, 1}, /* CM: stone pressure plate */
	{77, 0, 1}, /* CM: stone button */
	{72, 0, 1}, /* CM: wooden pressure plate */
	{266, 0, 9}, /* RecipesIngots: gold ingots */
	{265, 0, 9}, /* RecipesIngots: iron ingots */
	{264, 0, 9}, /* RecipesIngots: diamonds */
	{351, 4, 9}, /* RecipesIngots: lapis dye */
	{353, 0, 1}, /* CM: sugar */
	{5, 0, 4}, /* CM: planks */
	{357, 0, 8}, /* RecipesFood: cookies */
	{346, 0, 1}, /* CM: fishing rod */
	/* RecipesWeapons sword + RecipesTools pickaxe/shovel/axe/hoe for each
	 * material. Each uses ItemStack(Item): one item, zero damage. */
	{268, 0, 1}, /* wood sword */
	{270, 0, 1}, /* wood pickaxe */
	{269, 0, 1}, /* wood shovel */
	{271, 0, 1}, /* wood axe */
	{290, 0, 1}, /* wood hoe */
	{272, 0, 1}, /* stone sword */
	{274, 0, 1}, /* stone pickaxe */
	{273, 0, 1}, /* stone shovel */
	{275, 0, 1}, /* stone axe */
	{291, 0, 1}, /* stone hoe */
	{283, 0, 1}, /* gold sword */
	{285, 0, 1}, /* gold pickaxe */
	{284, 0, 1}, /* gold shovel */
	{286, 0, 1}, /* gold axe */
	{294, 0, 1}, /* gold hoe */
	{267, 0, 1}, /* iron sword */
	{257, 0, 1}, /* iron pickaxe */
	{256, 0, 1}, /* iron shovel */
	{258, 0, 1}, /* iron axe */
	{292, 0, 1}, /* iron hoe */
	{276, 0, 1}, /* diamond sword */
	{278, 0, 1}, /* diamond pickaxe */
	{277, 0, 1}, /* diamond shovel */
	{279, 0, 1}, /* diamond axe */
	{293, 0, 1}, /* diamond hoe */
	/* RecipesArmor: helmet/chestplate/leggings/boots, including fire chain. */
	{298, 0, 1}, /* leather helmet */
	{299, 0, 1}, /* leather chestplate */
	{300, 0, 1}, /* leather leggings */
	{301, 0, 1}, /* leather boots */
	{302, 0, 1}, /* chain helmet */
	{303, 0, 1}, /* chain chestplate */
	{304, 0, 1}, /* chain leggings */
	{305, 0, 1}, /* chain boots */
	{306, 0, 1}, /* iron helmet */
	{307, 0, 1}, /* iron chestplate */
	{308, 0, 1}, /* iron leggings */
	{309, 0, 1}, /* iron boots */
	{314, 0, 1}, /* gold helmet */
	{315, 0, 1}, /* gold chestplate */
	{316, 0, 1}, /* gold leggings */
	{317, 0, 1}, /* gold boots */
	{310, 0, 1}, /* diamond helmet */
	{311, 0, 1}, /* diamond chestplate */
	{312, 0, 1}, /* diamond leggings */
	{313, 0, 1}, /* diamond boots */
};

/* RecipesDyes.addRecipes: all 16 recolours, then all 15 dye sources/mixes.
 * Repeated output colours have DIFFERENT batch counts: pin each row. */
static const struct output_golden shapeless_outputs[] = {
	{35, 15, 1}, {35, 14, 1}, {35, 13, 1}, {35, 12, 1},
	{35, 11, 1}, {35, 10, 1}, {35, 9, 1}, {35, 8, 1},
	{35, 7, 1}, {35, 6, 1}, {35, 5, 1}, {35, 4, 1},
	{35, 3, 1}, {35, 2, 1}, {35, 1, 1}, {35, 0, 1},
	{351, 11, 2}, /* yellow flower */
	{351, 1, 2}, /* rose */
	{351, 15, 3}, /* bone meal */
	{351, 9, 2}, /* pink */
	{351, 14, 2}, /* orange */
	{351, 10, 2}, /* lime */
	{351, 8, 2}, /* gray */
	{351, 7, 2}, /* light gray: gray + white */
	{351, 7, 3}, /* light gray: black + white + white */
	{351, 12, 2}, /* light blue */
	{351, 6, 2}, /* cyan */
	{351, 5, 2}, /* purple */
	{351, 13, 2}, /* magenta: purple + pink */
	{351, 13, 3}, /* magenta: blue + red + pink */
	{351, 13, 4}, /* magenta: blue + red + red + white */
};

static void check_output(const char* kind, size_t index,
	const struct item_data* actual, const struct output_golden* expected) {
	if(actual->id != expected->id || actual->durability != expected->damage
		|| actual->count != expected->count) {
		fprintf(stderr, "A5 %s[%zu]: got id=%u damage=%u count=%u; "
			"expected id=%u damage=%u count=%u\n", kind, index,
			(unsigned)actual->id, (unsigned)actual->durability,
			(unsigned)actual->count, expected->id, expected->damage,
			expected->count);
		exit(EXIT_FAILURE);
	}
}

static void check_all_recipe_outputs(void) {
	const size_t shaped_count = sizeof(shaped_outputs) / sizeof(shaped_outputs[0]);
	const size_t shapeless_count
		= sizeof(shapeless_outputs) / sizeof(shapeless_outputs[0]);
	assert(array_recipe_size(recipes_crafting) == shaped_count);
	assert(array_recipe_shapeless_size(recipes_crafting_shapeless) == shapeless_count);
	for(size_t i = 0; i < shaped_count; i++)
		check_output("shaped", i, &array_recipe_cget(recipes_crafting, i)->result,
			&shaped_outputs[i]);
	for(size_t i = 0; i < shapeless_count; i++)
		check_output("shapeless", i,
			&array_recipe_shapeless_cget(recipes_crafting_shapeless, i)->result,
			&shapeless_outputs[i]);
	puts("  A5: all 151 registered outputs pinned (120 shaped + 31 shapeless); "
		"150 Beta outputs + 1 explicit iron-chest addition");
}

int main(void) {
	recipe_init();
	check_all_recipe_outputs();

	struct item_data slots[9];
	bool empty[9];
	struct item_data out;

	// ==========================================================================
	// Engine semantics (ShapelessRecipes.matches, [740c583 ShapelessRecipes.java])
	// ==========================================================================

	// 1) Any-position match: "3 bone -> 3 bonemeal" needs exactly one bone,
	// ANYWHERE in the grid -- place it in the bottom-right corner (slot 8),
	// nowhere near the top-left the shaped engine would require.
	clear_grid(slots, empty);
	place(slots, empty, 8, ITEM_BONE, 0);
	out = (struct item_data) {0};
	assert(recipe_match_shapeless(recipes_crafting_shapeless, slots, empty,
								  &out));
	assert(out.id == ITEM_DYE && out.durability == 15 && out.count == 3);
	puts("  engine: any-position match (bone in slot 8 -> 3 bonemeal)");

	// 2) No-extras rejection: the same bone, plus an unrelated stick in
	// another slot. Beta's matches() fails the WHOLE recipe the moment one
	// non-empty grid slot has no unmatched required ingredient left --
	// no shapeless recipe in this port pairs bone with a stick, so the
	// match must fail outright (not fall through to a different recipe).
	clear_grid(slots, empty);
	place(slots, empty, 8, ITEM_BONE, 0);
	place(slots, empty, 0, ITEM_STICK, 0);
	out = (struct item_data) {0};
	assert(!recipe_match_shapeless(recipes_crafting_shapeless, slots, empty,
								   &out));
	puts("  engine: no-extras rejection (bone + stray stick -> no match)");

	// 3) Leftover-ingredient rejection: "dye5+dye9 -> 2x dye13" (magenta)
	// with only ONE of its two required dyes present. Every grid slot that
	// IS filled matches something, but the recipe's required list is not
	// fully consumed -- matches() returns false while required items remain [ShapelessRecipes.java:46].
	clear_grid(slots, empty);
	place(slots, empty, 0, ITEM_DYE, 5);
	out = (struct item_data) {0};
	assert(!recipe_match_shapeless(recipes_crafting_shapeless, slots, empty,
								   &out));
	puts("  engine: leftover-ingredient rejection (half a 2-dye recipe)");

	// 4) Meta-sensitive matching: dye(meta 6) + white wool must yield wool
	// meta ~6&15==9, the DYE-6 recolour recipe -- never wool meta 10 (which
	// is what dye meta 5 would produce). Proves durability is part of the
	// match, not just item id.
	clear_grid(slots, empty);
	place(slots, empty, 0, ITEM_DYE, 6);
	place(slots, empty, 1, BLOCK_WOOL, 0);
	out = (struct item_data) {0};
	assert(recipe_match_shapeless(recipes_crafting_shapeless, slots, empty,
								  &out));
	assert(out.id == BLOCK_WOOL && out.durability == 9 && out.count == 1);
	puts("  engine: meta-sensitive matching (dye6 -> wool9, not wool10)");

	// A genuinely wrong meta pairing (dye1 + dye12, no such recipe exists --
	// the real recipe is dye1+dye11 -> dye14) must not match anything.
	clear_grid(slots, empty);
	place(slots, empty, 0, ITEM_DYE, 1);
	place(slots, empty, 1, ITEM_DYE, 12);
	out = (struct item_data) {0};
	assert(!recipe_match_shapeless(recipes_crafting_shapeless, slots, empty,
								   &out));
	puts("  engine: meta-sensitive matching (dye1+dye12 -> no recipe)");

	// 5) 2x2 vs 3x3: the same wool-recolour recipe placed entirely inside
	// the player's 2x2 crafting corner (slots 0,1 -- the mapping
	// inventory_player.c uses), and again using slots reachable ONLY in a
	// 3x3 workbench grid (2 and 6). Shapeless recipes ignore position
	// entirely, so both must match identically.
	clear_grid(slots, empty);
	place(slots, empty, 0, ITEM_DYE, 2);
	place(slots, empty, 1, BLOCK_WOOL, 0);
	out = (struct item_data) {0};
	assert(recipe_match_shapeless(recipes_crafting_shapeless, slots, empty,
								  &out));
	assert(out.id == BLOCK_WOOL && out.durability == ((~2) & 15));

	clear_grid(slots, empty);
	place(slots, empty, 2, ITEM_DYE, 2);
	place(slots, empty, 6, BLOCK_WOOL, 0);
	out = (struct item_data) {0};
	assert(recipe_match_shapeless(recipes_crafting_shapeless, slots, empty,
								  &out));
	assert(out.id == BLOCK_WOOL && out.durability == ((~2) & 15));
	puts("  engine: 2x2-corner and 3x3-only-slot placements both match");

	// ==========================================================================
	// FH-09 golden: the 16-iteration wool-recolour loop.
	// [740c583 RecipesDyes.java loop; BlockCloth.getDyeFromBlock/getBlockFromDye]
	// ==========================================================================
	for(int n = 0; n < 16; n++) {
		clear_grid(slots, empty);
		place(slots, empty, 0, ITEM_DYE, (uint16_t)n);
		place(slots, empty, 1, BLOCK_WOOL, 0);
		out = (struct item_data) {0};
		assert(recipe_match_shapeless(recipes_crafting_shapeless, slots,
									  empty, &out));
		assert(out.id == BLOCK_WOOL && out.count == 1);
		assert(out.durability == (uint16_t)((~n) & 15));
	}
	puts("  golden: all 16 wool recolours (dye N + white wool -> wool ~N&15)");

	// ==========================================================================
	// FH-09 golden: the 15 dye-mix / dye-source recipes, verbatim decompile
	// order. [740c583 RecipesDyes.java]
	// ==========================================================================

	// dyePowder 2 meta 11 <- plantYellow (BLOCK_FLOWER)
	clear_grid(slots, empty);
	place(slots, empty, 0, BLOCK_FLOWER, 0);
	out = (struct item_data) {0};
	assert(recipe_match_shapeless(recipes_crafting_shapeless, slots, empty,
								  &out));
	assert(out.id == ITEM_DYE && out.durability == 11 && out.count == 2);

	// dyePowder 2 meta 1 <- plantRed (BLOCK_ROSE)
	clear_grid(slots, empty);
	place(slots, empty, 0, BLOCK_ROSE, 0);
	out = (struct item_data) {0};
	assert(recipe_match_shapeless(recipes_crafting_shapeless, slots, empty,
								  &out));
	assert(out.id == ITEM_DYE && out.durability == 1 && out.count == 2);

	// dyePowder 3 meta 15 <- bone (already exercised above for engine
	// semantics; re-check the golden values explicitly here too)
	clear_grid(slots, empty);
	place(slots, empty, 0, ITEM_BONE, 0);
	out = (struct item_data) {0};
	assert(recipe_match_shapeless(recipes_crafting_shapeless, slots, empty,
								  &out));
	assert(out.id == ITEM_DYE && out.durability == 15 && out.count == 3);
	puts("  golden: plantYellow->2x dye11, plantRed->2x dye1, bone->3x dye15");

	// The 12 remaining dye+dye recipes, table-driven.
	struct dye_mix_case {
		int n_in;
		int in_dur[4];
		int out_dur;
		int out_count;
	};

	const struct dye_mix_case cases[] = {
		{2, {1, 15}, 9, 2},		  // dye1+dye15 -> 2x dye9  (pink)
		{2, {1, 11}, 14, 2},	  // dye1+dye11 -> 2x dye14 (orange)
		{2, {2, 15}, 10, 2},	  // dye2+dye15 -> 2x dye10 (lime)
		{2, {0, 15}, 8, 2},		  // dye0+dye15 -> 2x dye8  (light blue... per decompile order)
		{2, {8, 15}, 7, 2},		  // dye8+dye15 -> 2x dye7  (light gray)
		{3, {0, 15, 15}, 7, 3},	  // dye0+dye15+dye15 -> 3x dye7
		{2, {4, 15}, 12, 2},	  // dye4+dye15 -> 2x dye12
		{2, {4, 2}, 6, 2},		  // dye4+dye2  -> 2x dye6
		{2, {4, 1}, 5, 2},		  // dye4+dye1  -> 2x dye5
		{2, {5, 9}, 13, 2},		  // dye5+dye9  -> 2x dye13
		{3, {4, 1, 9}, 13, 3},	  // dye4+dye1+dye9 -> 3x dye13
		{4, {4, 1, 1, 15}, 13, 4}, // dye4+dye1+dye1+dye15 -> 4x dye13
	};

	for(size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
		clear_grid(slots, empty);
		for(int k = 0; k < cases[c].n_in; k++)
			place(slots, empty, k, ITEM_DYE, (uint16_t)cases[c].in_dur[k]);
		out = (struct item_data) {0};
		assert(recipe_match_shapeless(recipes_crafting_shapeless, slots,
									  empty, &out));
		assert(out.id == ITEM_DYE);
		assert(out.durability == (uint16_t)cases[c].out_dur);
		assert(out.count == (uint8_t)cases[c].out_count);
	}
	puts("  golden: all 12 remaining dye-mix recipes (count + meta exact)");

	// ==========================================================================
	// FH-10: cookie (SHAPED -- "#X#", # = wheat, X = dyePowder meta 3 cocoa).
	// The existing shaped engine's match_durability field already handles a
	// meta-sensitive ingredient (see the lapis-cast recipe in recipe.c), so
	// no engine change was needed for this one. [740c583 RecipesFood.java]
	// ==========================================================================
	clear_grid(slots, empty);
	place(slots, empty, 0, ITEM_WHEAT, 0);
	place(slots, empty, 1, ITEM_DYE, 3);
	place(slots, empty, 2, ITEM_WHEAT, 0);
	out = (struct item_data) {0};
	assert(recipe_match(recipes_crafting, slots, empty, &out));
	assert(out.id == ITEM_COOKIE && out.count == 8);

	// Negative: wrong dye meta (4 == lapis lazuli, not cocoa) must not match.
	clear_grid(slots, empty);
	place(slots, empty, 0, ITEM_WHEAT, 0);
	place(slots, empty, 1, ITEM_DYE, 4);
	place(slots, empty, 2, ITEM_WHEAT, 0);
	out = (struct item_data) {0};
	bool m = recipe_match(recipes_crafting, slots, empty, &out);
	assert(!m || out.id != ITEM_COOKIE);
	puts("  FH-10: cookie #X# (wheat/cocoa dye3/wheat) -> 8x cookie; "
		 "wrong dye meta rejected");

	// ==========================================================================
	// FH-11: fishing rod (SHAPED -- "  #", " #X", "# X"; # = stick, X = silk
	// == ITEM_STRING). [740c583 CraftingManager.java: fishingRod recipe]
	// ==========================================================================
	clear_grid(slots, empty);
	place(slots, empty, 2, ITEM_STICK, 0);	 // row0 col2
	place(slots, empty, 4, ITEM_STICK, 0);	 // row1 col1
	place(slots, empty, 5, ITEM_STRING, 0); // row1 col2
	place(slots, empty, 6, ITEM_STICK, 0);	 // row2 col0
	place(slots, empty, 8, ITEM_STRING, 0); // row2 col2
	out = (struct item_data) {0};
	assert(recipe_match(recipes_crafting, slots, empty, &out));
	assert(out.id == ITEM_FISHING_ROD && out.count == 1);

	// Negative: drop one of the two required strings -- must not match.
	clear_grid(slots, empty);
	place(slots, empty, 2, ITEM_STICK, 0);
	place(slots, empty, 4, ITEM_STICK, 0);
	place(slots, empty, 6, ITEM_STICK, 0);
	place(slots, empty, 8, ITEM_STRING, 0);
	out = (struct item_data) {0};
	m = recipe_match(recipes_crafting, slots, empty, &out);
	assert(!m || out.id != ITEM_FISHING_ROD);
	puts("  FH-11: fishing rod (3 stick diagonal + 2 string) -> 1x rod; "
		 "missing string rejected");

	printf("test_shapeless_recipes: OK (FH-09 engine + 31 dye recipes, "
		   "FH-10 cookie, FH-11 fishing rod)\n");
	return 0;
}
