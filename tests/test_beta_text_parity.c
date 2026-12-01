/* PARITY-TEXT: two Beta 1.7.3 text facts, checked through the REAL
 * gui_util.c font table and the REAL item registry.
 *
 * 1. Glyph advance [mcb173-retromcp FontRenderer.java:34-60]: for each atlas
 *    cell Beta scans columns 7..0 for the last one with a pixel whose blue
 *    byte is non-zero and sets charWidth = column + 2; the space (cell 32) is
 *    forced to column 2, so a space advances 4 [:55-59]. getStringWidth sums
 *    charWidth [:183-202]. Expected values below are derived by hand from
 *    those lines, never by running gui_util.c.
 *
 * 2. Item names [GuiContainer.java:67]: translateNamedKey(stack.getItemName())
 *    through the b1.7.3 jar's lang/en_US.lang. Keys come from Block.java /
 *    Item.java setBlockName/setItemName (Item adds "item.", Block "tile.");
 *    per-damage keys from ItemCloth.java:18-20 (~meta & 15 into
 *    ItemDye.dyeColors), ItemDye.java:17-19, ItemSlab.java:18-20
 *    (BlockStep.field_22037_a) and ItemCoal.java:10-12. A key missing from
 *    en_US.lang is "" [StringTranslate.java:33-35]. The table was generated
 *    from the jar's en_US.lang (scratch script), not from CaveWii. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "block/blocks.h"
#include "game/gui/chat_composer_model.h"
#include "game/gui/chat_hud.h"
#include "graphics/gui_util.h"
#include "item/items.h"
#include "platform/texture.h"

/* ---- 1. font ------------------------------------------------------------ */
/* Synthetic 128x128 atlas: cell -> which of its 8 columns hold ink. */
static uint8_t cell_cols[256];

void __wrap_tex_gfx_lookup(struct tex_gfx* t, int x, int y, uint8_t* rgba) {
	(void)t;
	(void)y;
	int cell = x / 8 + (y / 8) * 16;
	uint8_t on = (cell_cols[cell] >> (x % 8)) & 1 ? 255 : 0;
	rgba[0] = rgba[1] = rgba[2] = on;
	rgba[3] = 255;
}

static int check_font(void) {
	memset(cell_cols, 0, sizeof cell_cols);
	cell_cols[' '] = 0x0F; /* ink in the space cell must not matter */
	cell_cols['A'] = 0x1F; /* columns 0-4 -> 4 + 2 = 6 */
	cell_cols['i'] = 0x01; /* column 0 -> 2 */
	cell_cols['"'] = 0x05; /* columns 0 and 2: Beta scans from the right -> 4 */
	cell_cols['\''] = 0x02; /* column 1 only -> 3 */
	cell_cols['~'] = 0x80; /* column 7 -> 9 */
	struct tex_gfx tex = {0};
	tex.width = 128;
	tex.height = 128;
	gutil_reset_font(&tex);

	struct {
		const char* s;
		int scale, want;
	} cases[] = {
		{" ", 8, 4},
		{"A", 8, 6},
		{"A A", 8, 16},
		{"i i i", 8, 14},
		{"\"", 8, 4},
		{"'", 8, 3},
		{"~", 8, 9},
		{"\x01", 8, 1}, /* empty cell: -1 + 2 */
		{" ", 16, 8},  /* the 2x GUI: 2 px per Beta pixel */
		{"A A", 16, 32},
	};
	int bad = 0;
	for(size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
		int got = gutil_font_width(cases[k].s, cases[k].scale);
		if(got != cases[k].want) {
			printf("FAIL width(\"%s\", %d) = %d, Beta %d\n", cases[k].s,
				   cases[k].scale, got, cases[k].want);
			bad++;
		}
	}

	/* Chat wrap [GuiIngame.java:381-389 addChatMessage]: while the line is
	 * wider than 320, cut the longest prefix (at least 1 char) whose width is
	 * <= 320. 40 x "A " is 400 wide; each "A " is 6 + 4 = 10, so 32 pairs
	 * (64 chars) are exactly 320 and the 65th char would make 326: Beta
	 * splits 64 + 16. (The old 5-wide space split 59 + 21.) */
	char line[81] = "";
	for(int k = 0; k < 40; k++)
		strcat(line, "A ");
	char pieces[8][CHAT_LINE_BYTES];
	size_t n = chat_wrap(line, CHAT_WRAP_WIDTH, chat_hud_line_width, pieces, 8);
	size_t first = n > 0 ? strlen(pieces[0]) : 0;
	size_t second = n > 1 ? strlen(pieces[1]) : 0;
	if(n != 2 || first != 64 || second != 16) {
		printf("FAIL chat wrap: %u piece(s), %u + %u chars, Beta 64 + 16\n",
			   (unsigned)n, (unsigned)first, (unsigned)second);
		bad++;
	}
	printf("font: %d mismatch(es)\n", bad);
	return bad;
}

/* ---- 2. names ----------------------------------------------------------- */
static const struct {
	uint16_t id, meta;
	const char* name;
} beta_names[] = {
	{1, 0, "Stone"}, /* tile.stone */
	{2, 0, "Grass"}, /* tile.grass */
	{3, 0, "Dirt"}, /* tile.dirt */
	{4, 0, "Cobblestone"}, /* tile.stonebrick */
	{5, 0, "Wooden Planks"}, /* tile.wood */
	{6, 0, "Sapling"}, /* tile.sapling */
	{7, 0, "Bedrock"}, /* tile.bedrock */
	{8, 0, "Water"}, /* tile.water */
	{9, 0, "Water"}, /* tile.water */
	{10, 0, "Lava"}, /* tile.lava */
	{11, 0, "Lava"}, /* tile.lava */
	{12, 0, "Sand"}, /* tile.sand */
	{13, 0, "Gravel"}, /* tile.gravel */
	{14, 0, "Gold Ore"}, /* tile.oreGold */
	{15, 0, "Iron Ore"}, /* tile.oreIron */
	{16, 0, "Coal Ore"}, /* tile.oreCoal */
	{17, 0, "Wood"}, /* tile.log */
	{18, 0, "Leaves"}, /* tile.leaves */
	{19, 0, "Sponge"}, /* tile.sponge */
	{20, 0, "Glass"}, /* tile.glass */
	{21, 0, "Lapis Lazuli Ore"}, /* tile.oreLapis */
	{22, 0, "Lapis Lazuli Block"}, /* tile.blockLapis */
	{23, 0, "Dispenser"}, /* tile.dispenser */
	{24, 0, "Sandstone"}, /* tile.sandStone */
	{25, 0, "Note Block"}, /* tile.musicBlock */
	{26, 0, "Bed"}, /* tile.bed */
	{27, 0, "Powered Rail"}, /* tile.goldenRail */
	{28, 0, "Detector Rail"}, /* tile.detectorRail */
	{29, 0, "Sticky Piston"}, /* tile.pistonStickyBase */
	{30, 0, "Cobweb"}, /* tile.web */
	{31, 0, ""}, /* tile.tallgrass */
	{32, 0, ""}, /* tile.deadbush */
	{33, 0, "Piston"}, /* tile.pistonBase */
	{34, 0, ""}, /* (no setBlockName) */
	{35, 0, "Wool"}, /* tile.cloth.white (ItemCloth ~meta & 15) */
	{35, 1, "Orange Wool"}, /* tile.cloth.orange (ItemCloth ~meta & 15) */
	{35, 2, "Magenta Wool"}, /* tile.cloth.magenta (ItemCloth ~meta & 15) */
	{35, 3, "Light Blue Wool"}, /* tile.cloth.lightBlue (ItemCloth ~meta & 15) */
	{35, 4, "Yellow Wool"}, /* tile.cloth.yellow (ItemCloth ~meta & 15) */
	{35, 5, "Lime Wool"}, /* tile.cloth.lime (ItemCloth ~meta & 15) */
	{35, 6, "Pink Wool"}, /* tile.cloth.pink (ItemCloth ~meta & 15) */
	{35, 7, "Gray Wool"}, /* tile.cloth.gray (ItemCloth ~meta & 15) */
	{35, 8, "Light Gray Wool"}, /* tile.cloth.silver (ItemCloth ~meta & 15) */
	{35, 9, "Cyan Wool"}, /* tile.cloth.cyan (ItemCloth ~meta & 15) */
	{35, 10, "Purple Wool"}, /* tile.cloth.purple (ItemCloth ~meta & 15) */
	{35, 11, "Blue Wool"}, /* tile.cloth.blue (ItemCloth ~meta & 15) */
	{35, 12, "Brown Wool"}, /* tile.cloth.brown (ItemCloth ~meta & 15) */
	{35, 13, "Green Wool"}, /* tile.cloth.green (ItemCloth ~meta & 15) */
	{35, 14, "Red Wool"}, /* tile.cloth.red (ItemCloth ~meta & 15) */
	{35, 15, "Black Wool"}, /* tile.cloth.black (ItemCloth ~meta & 15) */
	{36, 0, ""}, /* (no setBlockName) */
	{37, 0, "Flower"}, /* tile.flower */
	{38, 0, "Rose"}, /* tile.rose */
	{39, 0, "Mushroom"}, /* tile.mushroom */
	{40, 0, "Mushroom"}, /* tile.mushroom */
	{41, 0, "Block of Gold"}, /* tile.blockGold */
	{42, 0, "Block of Iron"}, /* tile.blockIron */
	{43, 0, ""}, /* tile.stoneSlab */
	{44, 0, "Stone Slab"}, /* tile.stoneSlab.stone */
	{44, 1, "Sandstone Slab"}, /* tile.stoneSlab.sand */
	{44, 2, "Wooden Slab"}, /* tile.stoneSlab.wood */
	{44, 3, "Stone Slab"}, /* tile.stoneSlab.cobble */
	{45, 0, "Bricks"}, /* tile.brick */
	{46, 0, "TNT"}, /* tile.tnt */
	{47, 0, "Bookshelf"}, /* tile.bookshelf */
	{48, 0, "Moss Stone"}, /* tile.stoneMoss */
	{49, 0, "Obsidian"}, /* tile.obsidian */
	{50, 0, "Torch"}, /* tile.torch */
	{51, 0, "Fire"}, /* tile.fire */
	{52, 0, "Monster Spawner"}, /* tile.mobSpawner */
	{53, 0, "Wooden Stairs"}, /* tile.stairsWood */
	{54, 0, "Chest"}, /* tile.chest */
	{55, 0, "Redstone Dust"}, /* tile.redstoneDust */
	{56, 0, "Diamond Ore"}, /* tile.oreDiamond */
	{57, 0, "Block of Diamond"}, /* tile.blockDiamond */
	{58, 0, "Crafting Table"}, /* tile.workbench */
	{59, 0, "Crops"}, /* tile.crops */
	{60, 0, "Farmland"}, /* tile.farmland */
	{61, 0, "Furnace"}, /* tile.furnace */
	{62, 0, "Furnace"}, /* tile.furnace */
	{63, 0, "Sign"}, /* tile.sign */
	{64, 0, "Wooden Door"}, /* tile.doorWood */
	{65, 0, "Ladder"}, /* tile.ladder */
	{66, 0, "Rail"}, /* tile.rail */
	{67, 0, "Stone Stairs"}, /* tile.stairsStone */
	{68, 0, "Sign"}, /* tile.sign */
	{69, 0, "Lever"}, /* tile.lever */
	{70, 0, "Pressure Plate"}, /* tile.pressurePlate */
	{71, 0, "Iron Door"}, /* tile.doorIron */
	{72, 0, "Pressure Plate"}, /* tile.pressurePlate */
	{73, 0, "Redstone Ore"}, /* tile.oreRedstone */
	{74, 0, "Redstone Ore"}, /* tile.oreRedstone */
	{75, 0, "Redstone Torch"}, /* tile.notGate */
	{76, 0, "Redstone Torch"}, /* tile.notGate */
	{77, 0, "Button"}, /* tile.button */
	{78, 0, "Snow"}, /* tile.snow */
	{79, 0, "Ice"}, /* tile.ice */
	{80, 0, "Snow"}, /* tile.snow */
	{81, 0, "Cactus"}, /* tile.cactus */
	{82, 0, "Clay"}, /* tile.clay */
	{83, 0, "Sugar cane"}, /* tile.reeds */
	{84, 0, "Jukebox"}, /* tile.jukebox */
	{85, 0, "Fence"}, /* tile.fence */
	{86, 0, "Pumpkin"}, /* tile.pumpkin */
	{87, 0, "Netherrack"}, /* tile.hellrock */
	{88, 0, "Soul Sand"}, /* tile.hellsand */
	{89, 0, "Glowstone"}, /* tile.lightgem */
	{90, 0, "Portal"}, /* tile.portal */
	{91, 0, "Jack 'o' Lantern"}, /* tile.litpumpkin */
	{92, 0, "Cake"}, /* tile.cake */
	{93, 0, ""}, /* tile.diode */
	{94, 0, ""}, /* tile.diode */
	{95, 0, "Locked chest"}, /* tile.lockedchest */
	{96, 0, "Trapdoor"}, /* tile.trapdoor */
	{256, 0, "Iron Shovel"}, /* item.shovelIron */
	{257, 0, "Iron Pickaxe"}, /* item.pickaxeIron */
	{258, 0, "Iron Axe"}, /* item.hatchetIron */
	{259, 0, "Flint and Steel"}, /* item.flintAndSteel */
	{260, 0, "Apple"}, /* item.apple */
	{261, 0, "Bow"}, /* item.bow */
	{262, 0, "Arrow"}, /* item.arrow */
	{263, 0, "Coal"}, /* item.coal */
	{263, 1, "Charcoal"}, /* item.charcoal */
	{264, 0, "Diamond"}, /* item.emerald */
	{265, 0, "Iron Ingot"}, /* item.ingotIron */
	{266, 0, "Gold Ingot"}, /* item.ingotGold */
	{267, 0, "Iron Sword"}, /* item.swordIron */
	{268, 0, "Wooden Sword"}, /* item.swordWood */
	{269, 0, "Wooden Shovel"}, /* item.shovelWood */
	{270, 0, "Wooden Pickaxe"}, /* item.pickaxeWood */
	{271, 0, "Wooden Axe"}, /* item.hatchetWood */
	{272, 0, "Stone Sword"}, /* item.swordStone */
	{273, 0, "Stone Shovel"}, /* item.shovelStone */
	{274, 0, "Stone Pickaxe"}, /* item.pickaxeStone */
	{275, 0, "Stone Axe"}, /* item.hatchetStone */
	{276, 0, "Diamond Sword"}, /* item.swordDiamond */
	{277, 0, "Diamond Shovel"}, /* item.shovelDiamond */
	{278, 0, "Diamond Pickaxe"}, /* item.pickaxeDiamond */
	{279, 0, "Diamond Axe"}, /* item.hatchetDiamond */
	{280, 0, "Stick"}, /* item.stick */
	{281, 0, "Bowl"}, /* item.bowl */
	{282, 0, "Mushroom Stew"}, /* item.mushroomStew */
	{283, 0, "Golden Sword"}, /* item.swordGold */
	{284, 0, "Golden Shovel"}, /* item.shovelGold */
	{285, 0, "Golden Pickaxe"}, /* item.pickaxeGold */
	{286, 0, "Golden Axe"}, /* item.hatchetGold */
	{287, 0, "String"}, /* item.string */
	{288, 0, "Feather"}, /* item.feather */
	{289, 0, "Gunpowder"}, /* item.sulphur */
	{290, 0, "Wooden Hoe"}, /* item.hoeWood */
	{291, 0, "Stone Hoe"}, /* item.hoeStone */
	{292, 0, "Iron Hoe"}, /* item.hoeIron */
	{293, 0, "Diamond Hoe"}, /* item.hoeDiamond */
	{294, 0, "Golden Hoe"}, /* item.hoeGold */
	{295, 0, "Seeds"}, /* item.seeds */
	{296, 0, "Wheat"}, /* item.wheat */
	{297, 0, "Bread"}, /* item.bread */
	{298, 0, "Leather Cap"}, /* item.helmetCloth */
	{299, 0, "Leather Tunic"}, /* item.chestplateCloth */
	{300, 0, "Leather Pants"}, /* item.leggingsCloth */
	{301, 0, "Leather Boots"}, /* item.bootsCloth */
	{302, 0, "Chain Helmet"}, /* item.helmetChain */
	{303, 0, "Chain Chestplate"}, /* item.chestplateChain */
	{304, 0, "Chain Leggings"}, /* item.leggingsChain */
	{305, 0, "Chain Boots"}, /* item.bootsChain */
	{306, 0, "Iron Helmet"}, /* item.helmetIron */
	{307, 0, "Iron Chestplate"}, /* item.chestplateIron */
	{308, 0, "Iron Leggings"}, /* item.leggingsIron */
	{309, 0, "Iron Boots"}, /* item.bootsIron */
	{310, 0, "Diamond Helmet"}, /* item.helmetDiamond */
	{311, 0, "Diamond Chestplate"}, /* item.chestplateDiamond */
	{312, 0, "Diamond Leggings"}, /* item.leggingsDiamond */
	{313, 0, "Diamond Boots"}, /* item.bootsDiamond */
	{314, 0, "Golden Helmet"}, /* item.helmetGold */
	{315, 0, "Golden Chestplate"}, /* item.chestplateGold */
	{316, 0, "Golden Leggings"}, /* item.leggingsGold */
	{317, 0, "Golden boots"}, /* item.bootsGold */
	{318, 0, "Flint"}, /* item.flint */
	{319, 0, "Raw Porkchop"}, /* item.porkchopRaw */
	{320, 0, "Cooked Porkchop"}, /* item.porkchopCooked */
	{321, 0, "Painting"}, /* item.painting */
	{322, 0, "Golden Apple"}, /* item.appleGold */
	{323, 0, "Sign"}, /* item.sign */
	{324, 0, "Wooden Door"}, /* item.doorWood */
	{325, 0, "Bucket"}, /* item.bucket */
	{326, 0, "Water Bucket"}, /* item.bucketWater */
	{327, 0, "Lava bucket"}, /* item.bucketLava */
	{328, 0, "Minecart"}, /* item.minecart */
	{329, 0, "Saddle"}, /* item.saddle */
	{330, 0, "Iron Door"}, /* item.doorIron */
	{331, 0, "Redstone"}, /* item.redstone */
	{332, 0, "Snowball"}, /* item.snowball */
	{333, 0, "Boat"}, /* item.boat */
	{334, 0, "Leather"}, /* item.leather */
	{335, 0, "Milk"}, /* item.milk */
	{336, 0, "Brick"}, /* item.brick */
	{337, 0, "Clay"}, /* item.clay */
	{338, 0, "Sugar Canes"}, /* item.reeds */
	{339, 0, "Paper"}, /* item.paper */
	{340, 0, "Book"}, /* item.book */
	{341, 0, "Slimeball"}, /* item.slimeball */
	{342, 0, "Minecart with Chest"}, /* item.minecartChest */
	{343, 0, "Minecart with Furnace"}, /* item.minecartFurnace */
	{344, 0, "Egg"}, /* item.egg */
	{345, 0, "Compass"}, /* item.compass */
	{346, 0, "Fishing Rod"}, /* item.fishingRod */
	{347, 0, "Clock"}, /* item.clock */
	{348, 0, "Glowstone Dust"}, /* item.yellowDust */
	{349, 0, "Raw Fish"}, /* item.fishRaw */
	{350, 0, "Cooked Fish"}, /* item.fishCooked */
	{351, 0, "Ink Sac"}, /* item.dyePowder.black */
	{351, 1, "Rose Red"}, /* item.dyePowder.red */
	{351, 2, "Cactus Green"}, /* item.dyePowder.green */
	{351, 3, "Cocoa Beans"}, /* item.dyePowder.brown */
	{351, 4, "Lapis Lazuli"}, /* item.dyePowder.blue */
	{351, 5, "Purple Dye"}, /* item.dyePowder.purple */
	{351, 6, "Cyan Dye"}, /* item.dyePowder.cyan */
	{351, 7, "Light Gray Dye"}, /* item.dyePowder.silver */
	{351, 8, "Gray Dye"}, /* item.dyePowder.gray */
	{351, 9, "Pink Dye"}, /* item.dyePowder.pink */
	{351, 10, "Lime Dye"}, /* item.dyePowder.lime */
	{351, 11, "Dandelion Yellow"}, /* item.dyePowder.yellow */
	{351, 12, "Light Blue Dye"}, /* item.dyePowder.lightBlue */
	{351, 13, "Magenta Dye"}, /* item.dyePowder.magenta */
	{351, 14, "Orange Dye"}, /* item.dyePowder.orange */
	{351, 15, "Bone Meal"}, /* item.dyePowder.white */
	{352, 0, "Bone"}, /* item.bone */
	{353, 0, "Sugar"}, /* item.sugar */
	{354, 0, "Cake"}, /* item.cake */
	{355, 0, "Bed"}, /* item.bed */
	{356, 0, "Redstone Repeater"}, /* item.diode */
	{357, 0, "Cookie"}, /* item.cookie */
	{358, 0, "Map"}, /* item.map */
	{359, 0, "Shears"}, /* item.shears */
	{2256, 0, "Music Disc"}, /* item.record */
	{2257, 0, "Music Disc"}, /* item.record */
};

static int check_names(void) {
	blocks_init();
	items_init();
	int bad = 0, checked = 0;
	for(size_t k = 0; k < sizeof beta_names / sizeof beta_names[0]; k++) {
		struct item_data it = {.id = beta_names[k].id,
							   .durability = beta_names[k].meta};
		if(!item_get(&it))
			continue; /* not registered in CaveWii: nothing is shown */
		checked++;
		const char* got = item_display_name(&it);
		if(!got || strcmp(got, beta_names[k].name)) {
			printf("FAIL id %u:%u shows \"%s\", Beta \"%s\"\n", beta_names[k].id,
				   beta_names[k].meta, got ? got : "(null)", beta_names[k].name);
			bad++;
		}
	}
	/* Out-of-range damage: Beta indexes past the array (a crash); CaveWii
	 * shows the registry name instead of crashing. */
	struct item_data dye = {.id = ITEM_DYE, .durability = 16};
	assert(item_display_name(&dye) == item_get(&dye)->name);
	struct item_data none = {.id = 2000};
	assert(item_display_name(&none) == NULL);
	printf("names: %d checked, %d mismatch(es)\n", checked, bad);
	assert(checked >= 230);
	return bad;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	int font_bad = check_font();
	int names_bad = check_names();
	assert(font_bad == 0 && names_bad == 0);
	puts("test_beta_text_parity: PASS");
	return 0;
}
