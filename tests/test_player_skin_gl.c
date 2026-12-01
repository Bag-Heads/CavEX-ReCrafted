/*
	Copyright (c) 2026 CaveWii_v2 contributors

	SKINS (0.1.2) texture slots on the PC backend (tex->data is the RGBA
	mirror of the GL texture), through the real tex_init:
	  (1) the saved choices load once, at the end of the first tex_init: a
	      good file fills its profile's slot; a bad file (64x64) and a
	      missing one give Default = texture_mob_char, no crash;
	  (2) a texture-pack change reloads mob/char.png (Default follows the new
	      pack) and leaves the chosen skin exactly as it was (same buffer);
	  (3) the network-body slot and an empty preview resolve to the pack
	      skin; a name that tries to leave skins/ is refused;
	  (4) the picker preview moves into a profile slot without another read;
	      Default empties the slot again.
*/

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#define CHDIR(p) _chdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0777)
#define CHDIR(p) chdir(p)
#endif

#include <GL/glew.h>
#include <GLFW/glfw3.h>

#include "config.h"
#include "game/game_state.h"
#include "lodepng/lodepng.h"
#include "platform/player_skin.h"
#include "platform/texture.h"
#include "support/test_fixture_dir.h"

static void put_png(const char* path, unsigned w, unsigned h, uint8_t v) {
	uint8_t* px = malloc((size_t)w * h * 4);
	assert(px);
	memset(px, v, (size_t)w * h * 4);
	for(size_t i = 3; i < (size_t)w * h * 4; i += 4)
		px[i] = 255;
	assert(lodepng_encode32_file(path, px, w, h) == 0);
	free(px);
}

static void set(const char* key, const char* value) {
	assert(config_set_string(&gstate.config_user, key, value));
}

int main(void) {
	assert(glfwInit());
	glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
	GLFWwindow* gl = glfwCreateWindow(32, 32, "player skin", NULL, NULL);
	assert(gl);
	glfwMakeContextCurrent(gl);
	assert(glewInit() == GLEW_OK);

	char root[128];
	test_fixture_dir("test_player_skin_gl_tmp", root, sizeof(root));
	assert(MKDIR(root) == 0 && CHDIR(root) == 0);
	assert(MKDIR("assets") == 0 && MKDIR("assets/mob") == 0);
	assert(MKDIR("pack2") == 0 && MKDIR("pack2/mob") == 0);
	assert(MKDIR(PLAYER_SKIN_DIR) == 0);
	put_png("assets/mob/char.png", 64, 32, 10);
	put_png("pack2/mob/char.png", 64, 32, 20);
	put_png(PLAYER_SKIN_DIR "/Explorer.png", 64, 32, 30);
	put_png(PLAYER_SKIN_DIR "/Square.png", 64, 64, 40);

	gstate.config_user.root = json_value_init_object();
	set("paths.texturepack", "assets");
	set(player_skin_config_key(0), "Explorer.png");
	set(player_skin_config_key(1), "Square.png");

	/* (1) Optional/core pack files are absent here; the result of tex_init
	 * is not what this test pins, only what it does to the skin slots. */
	(void)tex_init();
	assert(texture_mob_char.data && texture_mob_char.data[0] == 10);
	struct tex_gfx* p1 = tex_player_skin(PLAYER_SKIN_SLOT_P1);
	assert(p1 != &texture_mob_char && p1->data && p1->data[0] == 30);
	assert(p1->width == PLAYER_SKIN_W && p1->height == PLAYER_SKIN_H);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P2) == &texture_mob_char);
	uint8_t* kept = p1->data;
	puts("PASS skins gl: saved choices load at boot; bad file -> Default");

	/* (2) Pack change: Default follows, the chosen skin is untouched. */
	set("paths.texturepack", "pack2");
	(void)tex_init();
	assert(texture_mob_char.data && texture_mob_char.data[0] == 20);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P1) == p1 && p1->data == kept);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P2) == &texture_mob_char);
	puts("PASS skins gl: pack change keeps the skin, Default follows");

	/* (3) */
	assert(tex_player_skin(PLAYER_SKIN_SLOT_PACK) == &texture_mob_char);
	assert(tex_player_skin(player_skin_body_slot(false, 0))
		   == &texture_mob_char);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_PREVIEW) == &texture_mob_char);
	assert(tex_player_skin(PLAYER_SKIN_SLOTS) == &texture_mob_char);
	assert(!tex_player_skin_load(PLAYER_SKIN_SLOT_P2, "../pack2/mob/char.png"));
	assert(!tex_player_skin_load(PLAYER_SKIN_SLOT_P2, "Missing.png"));
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P2) == &texture_mob_char);
	puts("PASS skins gl: network bodies and refused names keep the pack skin");

	/* (4) */
	assert(tex_player_skin_load(PLAYER_SKIN_SLOT_PREVIEW, "Explorer.png"));
	struct tex_gfx* pv = tex_player_skin(PLAYER_SKIN_SLOT_PREVIEW);
	assert(pv != &texture_mob_char && pv->data[0] == 30);
	tex_player_skin_take_preview(PLAYER_SKIN_SLOT_P2);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_PREVIEW) == &texture_mob_char);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P2)->data[0] == 30);
	assert(tex_player_skin_load(PLAYER_SKIN_SLOT_P1, NULL));
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P1) == &texture_mob_char);
	puts("PASS skins gl: preview moves into a slot; Default empties it");

	assert(CHDIR("..") == 0);
	test_fixture_dir_cleanup(root);
	glfwDestroyWindow(gl);
	glfwTerminate();
	return 0;
}
