/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * DESIGN-BUILD 11-22, pack material (plan B / R2.3 / R3.2; maintainer Q5 = A:
 * each pack's own art). The RESULTING material is asserted, not a decoder
 * tolerance:
 *   A  the unit's own 5-bit canonical form equals the real GX encoder's
 *      (tex_gx_rgb5a3 + tex_gx_rgb5a3_decode) for all 256 channel values, and
 *      its "opaque" test equals the encoder's RGB5 / RGB4A3 choice for all
 *      256 alphas;
 *   B  each fixture is built twice -- from RGBA, and from the same image
 *      encoded with the real RGB5A3 texel layout (tex_gx_encode) and read
 *      back texel by texel the way the Wii lookup reads it -- and the two
 *      materials are equal field by field;
 *   C  the Beta-coloured fixture (synthetic texels, no Mojang file) gives
 *      today's constants exactly, in both forms;
 *   D  Earth & Ash and Isabella II (the repo's own sheets) differ from Beta's
 *      and from each other, every sampled field is a fixed point of the
 *      round trip, and their values are pinned;
 *   E  a near-Beta sheet one 5-bit step away does not snap;
 *   F  a missing sheet gives the neutral set; a transparent texel leaves
 *      only that field neutral;
 *   G  ink: Beta's dark 0x40 on a light box, white on a dark one;
 *   H  set / get / neutral, and the armour outline strip pointer.
 * Run from the repo root (reads assets/gui/crafting.png and
 * packs/isabella-ii/gui/crafting.png). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "graphics/gui_util.h"
#include "lodepng/lodepng.h"
#include "platform/tex_gx_conv.h"

static int failed;
#define CHECK(cond, ...) \
	do { \
		if(!(cond)) { \
			printf("FAIL [pack material] " __VA_ARGS__); \
			printf("\n"); \
			failed++; \
		} \
	} while(0)

/* One RGB5A3 texel of a GX-encoded image, as wii/texture.c tex_gfx_lookup
 * reads it: 4x4 tiles, 16 big-endian texels each. */
static void wii_lookup(const uint8_t* gx, int width, int x, int y,
					   uint8_t rgba[4]) {
	size_t idx = (size_t)((y / 4) * (width / 4) + x / 4) * 16
		+ (size_t)(y % 4) * 4 + (size_t)(x % 4);
	uint16_t v = (uint16_t)((gx[idx * 2] << 8) | gx[idx * 2 + 1]);
	tex_gx_rgb5a3_decode(v, rgba);
}

struct sheet {
	uint8_t* rgba;
	unsigned w, h;
};

static void sample(const struct sheet* s, bool wii_form,
				   uint8_t out[MENU_MATERIAL_SAMPLES][4],
				   bool valid[MENU_MATERIAL_SAMPLES]) {
	int scale = (int)s->w / 256;
	uint8_t* gx = NULL;
	if(wii_form) {
		gx = malloc(tex_gx_bytes(TEX_FMT_RGBA16, s->w, s->h));
		assert(gx && tex_gx_encode(TEX_FMT_RGBA16, s->rgba, s->w, s->h, gx));
	}
	for(int f = 0; f < MENU_MATERIAL_SAMPLES; f++) {
		int x = menu_material_sample_at[f][0] * scale;
		int y = menu_material_sample_at[f][1] * scale;
		if(wii_form)
			wii_lookup(gx, (int)s->w, x, y, out[f]);
		else
			memcpy(out[f], s->rgba + ((size_t)y * s->w + (size_t)x) * 4, 4);
		valid[f] = true;
	}
	free(gx);
}

static struct menu_material build(const struct sheet* s, bool wii_form) {
	uint8_t px[MENU_MATERIAL_SAMPLES][4];
	bool valid[MENU_MATERIAL_SAMPLES];
	struct menu_material m;
	sample(s, wii_form, px, valid);
	menu_material_from_samples(px, valid, &m);
	return m;
}

static void print_material(const char* name, const struct menu_material* m) {
	printf("%-12s panel %02X%02X%02X light %02X%02X%02X shadow %02X%02X%02X "
		   "outline %02X%02X%02X strip %02X%02X%02X edge %02X%02X%02X "
		   "tab_closed %02X%02X%02X ink %02X%02X%02X\n",
		   name, m->panel[0], m->panel[1], m->panel[2], m->light[0], m->light[1],
		   m->light[2], m->shadow[0], m->shadow[1], m->shadow[2], m->outline[0],
		   m->outline[1], m->outline[2], m->strip[0], m->strip[1], m->strip[2],
		   m->strip_edge[0], m->strip_edge[1], m->strip_edge[2],
		   m->tab_closed[0], m->tab_closed[1], m->tab_closed[2], m->ink[0],
		   m->ink[1], m->ink[2]);
}

/* A Beta-COLOURED sheet: Beta's six container inks at the six sample places
 * on a flat 0xC6 ground. Synthetic texels; no Mojang file is read. */
static struct sheet beta_sheet(unsigned size) {
	static const uint8_t ink[MENU_MATERIAL_SAMPLES] = {
		[MENU_MATERIAL_SAMPLE_PANEL] = 0xC6, [MENU_MATERIAL_SAMPLE_LIGHT] = 0xFF,
		[MENU_MATERIAL_SAMPLE_SHADOW] = 0x55, [MENU_MATERIAL_SAMPLE_OUTLINE] = 0x00,
		[MENU_MATERIAL_SAMPLE_STRIP] = 0x8B, [MENU_MATERIAL_SAMPLE_STRIP_EDGE] = 0x37,
	};
	struct sheet s = {malloc((size_t)size * size * 4), size, size};
	assert(s.rgba);
	for(size_t k = 0; k < (size_t)size * size; k++) {
		memset(s.rgba + k * 4, 0xC6, 3);
		s.rgba[k * 4 + 3] = 255;
	}
	unsigned scale = size / 256;
	for(int f = 0; f < MENU_MATERIAL_SAMPLES; f++)
		for(unsigned dy = 0; dy < scale; dy++)
			for(unsigned dx = 0; dx < scale; dx++) {
				size_t at = ((size_t)(menu_material_sample_at[f][1] * scale + dy)
							 * size
							 + menu_material_sample_at[f][0] * scale + dx) * 4;
				memset(s.rgba + at, ink[f], 3);
			}
	return s;
}

static struct sheet load_sheet(const char* path) {
	struct sheet s = {0};
	unsigned err = lodepng_decode32_file(&s.rgba, &s.w, &s.h, path);
	if(err) {
		printf("cannot read %s (run from the repo root): %s\n", path,
			   lodepng_error_text(err));
		exit(2);
	}
	assert(s.w == s.h && s.w % 256 == 0);
	return s;
}

static bool fixed_point(const uint8_t c[3]) {
	for(int k = 0; k < 3; k++)
		if(menu_material_rgb5(c[k]) != c[k])
			return false;
	return true;
}

int main(void) {
	tex_gx_luts_init();
	struct menu_material neutral;
	menu_material_neutral(&neutral);

	/* A: the canonical form is the real encoder's. */
	int bad_rgb = 0, bad_alpha = 0;
	for(int v = 0; v < 256; v++) {
		uint8_t in[4] = {(uint8_t)v, (uint8_t)v, (uint8_t)v, 255}, back[4];
		tex_gx_rgb5a3_decode(tex_gx_rgb5a3(in), back);
		bad_rgb += back[0] != menu_material_rgb5((uint8_t)v);
		uint8_t a[4] = {0, 0, 0, (uint8_t)v};
		bool opaque_form = (tex_gx_rgb5a3(a) & 0x8000) != 0;
		bad_alpha += opaque_form != menu_material_opaque((uint8_t)v);
	}
	CHECK(bad_rgb == 0, "A: %d channel values differ from tex_gx_rgb5a3 + decode",
		  bad_rgb);
	CHECK(bad_alpha == 0, "A: %d alphas differ from the encoder's opaque form",
		  bad_alpha);
	CHECK(menu_material_rgb5(85) == 82 && menu_material_rgb5(139) == 140
		  && menu_material_rgb5(198) == 198 && menu_material_rgb5(55) == 57,
		  "A: 85 -> %d (82), 139 -> %d (140), 198 -> %d (198), 55 -> %d (57)",
		  menu_material_rgb5(85), menu_material_rgb5(139),
		  menu_material_rgb5(198), menu_material_rgb5(55));

	/* B + C: Beta-coloured, at 256 and as an HD 512 sheet. */
	for(unsigned size = 256; size <= 512; size *= 2) {
		struct sheet s = beta_sheet(size);
		struct menu_material pc = build(&s, false), wii = build(&s, true);
		CHECK(!memcmp(&pc, &wii, sizeof(pc)),
			  "B: Beta fixture %u: the RGBA and the RGB5A3 materials differ",
			  size);
		CHECK(!memcmp(&pc, &neutral, sizeof(pc)),
			  "C: Beta fixture %u (RGBA) is not today's constants", size);
		CHECK(!memcmp(&wii, &neutral, sizeof(wii)),
			  "C: Beta fixture %u (RGB5A3) is not today's constants", size);
		if(size == 256)
			print_material("beta", &pc);
		free(s.rgba);
	}

	/* B + D: the repo's own two packs. */
	struct sheet ea = load_sheet("assets/gui/crafting.png");
	struct sheet isa = load_sheet("packs/isabella-ii/gui/crafting.png");
	struct menu_material m_ea = build(&ea, false), m_ea_wii = build(&ea, true);
	struct menu_material m_isa = build(&isa, false), m_isa_wii = build(&isa, true);
	print_material("earth-ash", &m_ea);
	print_material("isabella", &m_isa);
	CHECK(!memcmp(&m_ea, &m_ea_wii, sizeof(m_ea)),
		  "B: Earth & Ash: the RGBA and the RGB5A3 materials differ");
	CHECK(!memcmp(&m_isa, &m_isa_wii, sizeof(m_isa)),
		  "B: Isabella II: the RGBA and the RGB5A3 materials differ");
	CHECK(memcmp(&m_ea, &neutral, sizeof(m_ea)) != 0,
		  "D: Earth & Ash has Beta's material");
	CHECK(memcmp(&m_isa, &neutral, sizeof(m_isa)) != 0,
		  "D: Isabella II has Beta's material");
	CHECK(memcmp(&m_ea, &m_isa, sizeof(m_ea)) != 0,
		  "D: Earth & Ash and Isabella II have the same material");
	CHECK(memcmp(m_ea.panel, neutral.panel, 3) != 0
		  && memcmp(m_isa.panel, neutral.panel, 3) != 0
		  && memcmp(m_ea.panel, m_isa.panel, 3) != 0,
		  "D: the three box fills are not three different colours");
	const struct menu_material* both[2] = {&m_ea, &m_isa};
	for(int k = 0; k < 2; k++) {
		const struct menu_material* m = both[k];
		CHECK(fixed_point(m->panel) && fixed_point(m->light)
			  && fixed_point(m->shadow) && fixed_point(m->outline)
			  && fixed_point(m->strip) && fixed_point(m->strip_edge),
			  "D: pack %d: a sampled field is not a fixed point of the RGB5 "
			  "round trip", k);
		CHECK(!memcmp(m->tab_open, m->panel, 3),
			  "D: pack %d: the open tab is not the box fill", k);
		for(int c = 0; c < 3; c++)
			CHECK(m->tab_closed[c] == m->panel[c] * 0x71 / 0xC6,
				  "D: pack %d: closed tab channel %d is %d", k, c,
				  m->tab_closed[c]);
	}
	/* The pinned values (the sheets in the repo at this commit; a new sheet
	 * re-pins them on purpose). Earth & Ash: a warm paper box. Isabella II:
	 * a dark grey box with dark edges, so its ink is white. */
	static const uint8_t ea_panel[3] = {198, 198, 181}, ea_strip[3] = {132, 132, 115};
	static const uint8_t isa_panel[3] = {115, 115, 115};
	CHECK(!memcmp(m_ea.panel, ea_panel, 3) && !memcmp(m_ea.strip, ea_strip, 3),
		  "D: Earth & Ash panel %d,%d,%d strip %d,%d,%d (pinned 198,198,181 / "
		  "132,132,115)", m_ea.panel[0], m_ea.panel[1], m_ea.panel[2],
		  m_ea.strip[0], m_ea.strip[1], m_ea.strip[2]);
	CHECK(!memcmp(m_isa.panel, isa_panel, 3),
		  "D: Isabella II panel %d,%d,%d (pinned 115,115,115)", m_isa.panel[0],
		  m_isa.panel[1], m_isa.panel[2]);

	/* G: ink. */
	CHECK(m_ea.ink[0] == 0x40 && m_ea.ink[1] == 0x40 && m_ea.ink[2] == 0x40,
		  "G: Earth & Ash ink is %02X%02X%02X, want Beta's 404040 on a light "
		  "box", m_ea.ink[0], m_ea.ink[1], m_ea.ink[2]);
	CHECK(m_isa.ink[0] == 0xFF && m_isa.ink[1] == 0xFF && m_isa.ink[2] == 0xFF,
		  "G: Isabella II ink is %02X%02X%02X, want white on its dark box",
		  m_isa.ink[0], m_isa.ink[1], m_isa.ink[2]);

	/* E: one 5-bit step from Beta's fill (0xC6 = level 24; 0xCE = level 25)
	 * is another pack's colour: it does not snap. */
	{
		struct sheet s = beta_sheet(256);
		size_t at = ((size_t)menu_material_sample_at[MENU_MATERIAL_SAMPLE_PANEL][1]
					 * 256
					 + menu_material_sample_at[MENU_MATERIAL_SAMPLE_PANEL][0]) * 4;
		memset(s.rgba + at, 0xCE, 3);
		struct menu_material pc = build(&s, false), wii = build(&s, true);
		CHECK(pc.panel[0] == 0xCE && !memcmp(&pc, &wii, sizeof(pc)),
			  "E: a fill one step from Beta's gave panel %02X (want CE, equal "
			  "in both forms)", pc.panel[0]);
		CHECK(!memcmp(pc.light, neutral.light, 3)
			  && !memcmp(pc.strip, neutral.strip, 3),
			  "E: the other fields of the near-Beta sheet left Beta's values");
		/* ...and a value INSIDE Beta's own 5-bit bucket snaps to the
		 * constant (0xC5 and 0xC9 read back 0xC6 on the Wii). */
		memset(s.rgba + at, 0xC9, 3);
		pc = build(&s, false);
		CHECK(pc.panel[0] == 0xC6, "E: 0xC9 gave panel %02X (want C6)",
			  pc.panel[0]);
		free(s.rgba);
	}

	/* F: no sheet -> neutral; one transparent texel -> that field neutral. */
	{
		struct menu_material m;
		memset(&m, 0xEE, sizeof(m));
		menu_material_from_samples(NULL, NULL, &m);
		CHECK(!memcmp(&m, &neutral, sizeof(m)), "F: no sheet is not neutral");
		uint8_t px[MENU_MATERIAL_SAMPLES][4];
		bool valid[MENU_MATERIAL_SAMPLES];
		sample(&ea, false, px, valid);
		for(int f = 0; f < MENU_MATERIAL_SAMPLES; f++)
			valid[f] = false;
		menu_material_from_samples(px, valid, &m);
		CHECK(!memcmp(&m, &neutral, sizeof(m)),
			  "F: six invalid samples are not neutral");
		sample(&ea, false, px, valid);
		px[MENU_MATERIAL_SAMPLE_STRIP][3] = 0;
		menu_material_from_samples(px, valid, &m);
		CHECK(!memcmp(m.strip, neutral.strip, 3)
			  && !memcmp(m.panel, m_ea.panel, 3),
			  "F: a transparent strip texel did not leave ONLY the strip "
			  "neutral");
		px[MENU_MATERIAL_SAMPLE_STRIP][3] = 200; /* RGB4A3 form: not opaque */
		menu_material_from_samples(px, valid, &m);
		CHECK(!memcmp(m.strip, neutral.strip, 3),
			  "F: a half-transparent texel (alpha 200) was sampled");
	}

	/* H: the setter copies, NULL restores neutral; the outline strip. */
	menu_material_set(&m_isa);
	CHECK(!memcmp(menu_material_get(), &m_isa, sizeof(m_isa)), "H: set / get");
	menu_material_set(NULL);
	CHECK(!memcmp(menu_material_get(), &neutral, sizeof(neutral)),
		  "H: set(NULL) is not neutral");
	CHECK(menu_armour_outline_strip() == NULL, "H: an outline strip at start");
	struct tex_gfx* fake = (struct tex_gfx*)&neutral;
	menu_armour_outline_set_strip(fake);
	CHECK(menu_armour_outline_strip() == fake, "H: outline strip set / get");
	menu_armour_outline_set_strip(NULL);
	CHECK(sizeof(struct menu_material) == 27, "H: the material is %u bytes",
		  (unsigned)sizeof(struct menu_material));

	/* I (review round 2, Astra): callers that kept a literal dark ink ask
	 * gutil_card_ink. On a Beta-ink box they get their own literal back (so
	 * Beta, Earth & Ash and the neutral material draw byte-identical text);
	 * on Isabella II's dark box they get the material's white. And the
	 * lane-3 callers named by the review use it (source pins). */
	{
		uint8_t ink[3];
		menu_material_set(NULL);
		gutil_card_ink(53, ink);
		CHECK(ink[0] == 53 && ink[1] == 53 && ink[2] == 53,
			  "I: neutral box, literal 53 came back as %u", ink[0]);
		menu_material_set(&m_ea);
		gutil_card_ink(0x30, ink);
		CHECK(ink[0] == 0x30 && ink[1] == 0x30 && ink[2] == 0x30,
			  "I: Earth & Ash box, literal 0x30 came back as %u", ink[0]);
		menu_material_set(&m_isa);
		gutil_card_ink(53, ink);
		CHECK(ink[0] == 0xFF && ink[1] == 0xFF && ink[2] == 0xFF,
			  "I: Isabella II's dark box keeps the dark literal (%u)", ink[0]);
		menu_material_set(NULL);
		static const char* const users[][2] = {
			{"source/game/gui/screen_multiplayer_setup.c", "gutil_card_ink(53,rgb[3]);"},
			{"source/game/gui/screen_multiplayer_connect.c", "gutil_card_ink(53, ink);"},
			{"source/game/gui/screen_load_world.c", "gutil_card_ink(0x30,ink);"},
			{"source/graphics/gui_util.c", "GUTIL_INK_RGB);"},
		};
		for(unsigned k = 0; k < sizeof users / sizeof users[0]; k++) {
			FILE* f = fopen(users[k][0], "rb");
			CHECK(f != NULL, "I: cannot read %s (run from the repo root)", users[k][0]);
			if(!f) continue;
			fseek(f, 0, SEEK_END);
			long n = ftell(f);
			fseek(f, 0, SEEK_SET);
			char* text = malloc((size_t)n + 1);
			size_t got = fread(text, 1, (size_t)n, f);
			text[got] = 0;
			fclose(f);
			CHECK(strstr(text, users[k][1]) != NULL,
				  "I: %s draws card text without the pack's ink", users[k][0]);
			/* and no literal dark triple is left on a text call there */
			CHECK(!strstr(text, "false,53,53,53)") && !strstr(text, "{53,53,53}};")
				  && !strstr(text, "dark?0x30:0xFF"),
				  "I: %s still has a fixed dark ink", users[k][0]);
			free(text);
		}
	}

	/* J (wave 2, lead request): the player's own label on a kit box
	 * ("Player N" on the controller toast, gui_util.c) is Beta-blue on a
	 * light box and the pack's ink on Isabella II's dark box; no fixed blue
	 * is left on that text call. */
#ifndef GUTIL_PLAYER_LABEL_R /* RED against the parent */
	CHECK(false, "J: the kit has no gutil_player_label_rgb (the toast's "
				 "\"Player N\" is a fixed blue)");
#else
	{
		uint8_t who[3];
		menu_material_set(NULL);
		gutil_player_label_rgb(who);
		CHECK(who[0] == 30 && who[1] == 70 && who[2] == 140,
			  "J: neutral box, the label is %u,%u,%u (want blue 30,70,140)",
			  who[0], who[1], who[2]);
		menu_material_set(&m_ea);
		gutil_player_label_rgb(who);
		CHECK(who[0] == 30 && who[1] == 70 && who[2] == 140,
			  "J: Earth & Ash box, the label is %u,%u,%u (want blue)", who[0],
			  who[1], who[2]);
		menu_material_set(&m_isa);
		gutil_player_label_rgb(who);
		CHECK(!memcmp(who, m_isa.ink, 3) && who[0] == 0xFF,
			  "J: Isabella II's dark box, the label is %u,%u,%u (want the "
			  "pack's ink, white)", who[0], who[1], who[2]);
		menu_material_set(NULL);
		FILE* f = fopen("source/graphics/gui_util.c", "rb");
		CHECK(f != NULL, "J: cannot read gui_util.c (run from the repo root)");
		if(f) {
			fseek(f, 0, SEEK_END);
			long n = ftell(f);
			fseek(f, 0, SEEK_SET);
			char* text = malloc((size_t)n + 1);
			size_t got = fread(text, 1, (size_t)n, f);
			text[got] = 0;
			fclose(f);
			CHECK(strstr(text, "gutil_player_label_rgb(who)") != NULL,
				  "J: the toast's \"Player N\" does not ask the pack");
			CHECK(!strstr(text, "false,30,70,140)"),
				  "J: gui_util.c still draws a fixed blue player label");
			free(text);
		}
	}
#endif

	/* W (wave 2, AUDIT-A front-end common 1 and 3): the menu pages' wash
	 * over the backdrop is the pictures' 150 (it was 90) on every lane-3
	 * page; an unselected list row's name is white; the Add a server form's
	 * labels are the body size. Source pins (the pages need a GL frame). */
	{
		static const char* const pins[][2] = {
			{"source/game/gui/frontend_presentation.h",
			 "#define FEP_BACKDROP_WASH_MENU 150"},
			{"source/game/gui/screen_beta_import.c", "FEP_BACKDROP_WASH_MENU)"},
			{"source/game/gui/screen_confirm.c", "FEP_BACKDROP_WASH_MENU)"},
			{"source/game/gui/screen_convert_backup.c", "FEP_BACKDROP_WASH_MENU)"},
			{"source/game/gui/screen_multiplayer_connect.c",
			 "FEP_BACKDROP_WASH_MENU, menu_motion_time"},
			{"source/game/gui/screen_multiplayer_setup.c",
			 "FEP_BACKDROP_WASH_MENU,menu_motion_time"},
			{"source/game/gui/screen_select_world.c",
			 "FEP_BACKDROP_WASH_MENU, menu_motion_time"},
			{"source/game/gui/screen_texturepacks.c", "FEP_BACKDROP_WASH_MENU)"},
			/* wave 2b: the same wash on the other front-end pages (Create is
			 * one of the three tabs of the Load / Join box) */
			{"source/game/gui/screen_create_world.c",
			 "FEP_BACKDROP_WASH_MENU, menu_motion_time"},
			{"source/game/gui/screen_options.c", "FEP_BACKDROP_WASH_MENU)"},
			{"source/game/gui/screen_rename_world.c", "FEP_BACKDROP_WASH_MENU)"},
			{"source/game/gui/screen_skins.c", "FEP_BACKDROP_WASH_MENU)"},
			{"source/game/gui/screen_controller_settings.c",
			 "FEP_BACKDROP_WASH_MENU)"},
			{"source/game/gui/screen_video_settings.c", "FEP_BACKDROP_WASH_MENU)"},
			{"source/game/gui/screen_select_world.c",
			 "focused ? 0xA0 : 0xFF);"},
			{"source/game/gui/screen_multiplayer_setup.c",
			 "servers[i].name,0,hot?1:MPS_INK_ROW);"},
			{"source/game/gui/screen_multiplayer_setup.c",
			 "#define MPS_FORM_TEXT 16"},
		};
		for(unsigned k = 0; k < sizeof pins / sizeof pins[0]; k++) {
			FILE* f = fopen(pins[k][0], "rb");
			CHECK(f != NULL, "W: cannot read %s (run from the repo root)",
				  pins[k][0]);
			if(!f)
				continue;
			fseek(f, 0, SEEK_END);
			long n = ftell(f);
			fseek(f, 0, SEEK_SET);
			char* text = malloc((size_t)n + 1);
			size_t got = fread(text, 1, (size_t)n, f);
			text[got] = 0;
			fclose(f);
			CHECK(strstr(text, pins[k][1]) != NULL, "W: %s lacks \"%s\"",
				  pins[k][0], pins[k][1]);
			if(k >= 1 && k <= 7)
				CHECK(!strstr(text, "height, 90") && !strstr(text, "height,90"),
					  "W: %s still washes its backdrop with 90", pins[k][0]);
			free(text);
		}
	}

	free(ea.rgba);
	free(isa.rgba);
	if(failed) {
		printf("pack material: %d FAIL\n", failed);
		return 1;
	}
	puts("PASS pack material: canonical form == the GX encoder; RGBA == "
		 "RGB5A3 for Beta, Earth & Ash, Isabella II; Beta == today's "
		 "constants; three different boxes; near-Beta does not snap; missing "
		 "/ transparent = neutral; ink readable");
	return 0;
}
