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

static void put_huge_png(const char* path) {
	unsigned char* png = NULL;
	size_t n = 0;
	uint8_t px[64 * 32 * 4] = {0};
	assert(lodepng_encode32(&png, &n, px, 64, 32) == 0);
	size_t big = PLAYER_SKIN_FILE_MAX + 1;
	unsigned char* buf = calloc(1, big);
	assert(buf);
	memcpy(buf, png, n);
	FILE* f = fopen(path, "wb");
	assert(f && fwrite(buf, 1, big, f) == big && fclose(f) == 0);
	free(buf);
	free(png);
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
	assert(MKDIR("CavEX") == 0 && MKDIR(PLAYER_SKIN_EXTRA_DIR) == 0);
	put_png("assets/mob/char.png", 64, 32, 10);
	put_png("pack2/mob/char.png", 64, 32, 20);
	put_png(PLAYER_SKIN_DIR "/Explorer.png", 64, 32, 30);
	put_png(PLAYER_SKIN_DIR "/Square.png", 64, 64, 40);
	put_png(PLAYER_SKIN_DIR "/DupSkin.png", 64, 32, 88);
	put_png(PLAYER_SKIN_EXTRA_DIR "/DupSkin.png", 64, 32, 99);
	put_png(PLAYER_SKIN_EXTRA_DIR "/ExtraOnly.png", 64, 32, 70);
	put_png(PLAYER_SKIN_EXTRA_DIR "/ExtraBadSize.png", 64, 64, 71);
	put_huge_png(PLAYER_SKIN_EXTRA_DIR "/ExtraHuge.png");

	gstate.config_user.root = json_value_init_object();
	set("paths.texturepack", "assets");
	/* P1 from primary skins/, P2 from extra CavEX/skins/. */
	set(player_skin_config_key(0), "Explorer.png");
	set(player_skin_config_key(1), "ExtraOnly.png");

	/* (1) Optional/core pack files are absent here; the result of tex_init
	 * is not what this test pins, only what it does to the skin slots. */
	(void)tex_init();
	assert(texture_mob_char.data && texture_mob_char.data[0] == 10);
	/* Beta 1.7.3 (RenderGlobal.java:1322 + ImageBufferDownload.java:24-26):
	 * pack mob/char.png is NEVER passed through ImageBufferDownload.parseUserSkin
	 * (its pixels stay verbatim), while custom player skins DO run
	 * parseUserSkin (zeroing opaque headwear [32..64,0..16) and forcing head
	 * [0..32,0..16) and torso/arms/legs [0..64,16..32) opaque). */
	assert(texture_mob_char.data[(8 * 64 + 8) * 4 + 3] == 255);
	assert(texture_mob_char.data[(8 * 64 + 40) * 4 + 3] == 255);
	assert(texture_mob_char.data[(20 * 64 + 32) * 4 + 3] == 255);
	assert(texture_mob_char.data[(20 * 64 + 44) * 4 + 3] == 255);
	struct tex_gfx* p1 = tex_player_skin(PLAYER_SKIN_SLOT_P1);
	struct tex_gfx* p2 = tex_player_skin(PLAYER_SKIN_SLOT_P2);
	assert(p1 != &texture_mob_char && p1->data && p1->data[0] == 30);
	assert(p1->data[(8 * 64 + 8) * 4 + 3] == 255);
	assert(p1->data[(8 * 64 + 40) * 4 + 3] == 0);
	assert(p1->data[(20 * 64 + 32) * 4 + 3] == 255);
	assert(p1->data[(20 * 64 + 44) * 4 + 3] == 255);
	assert(p1->width == PLAYER_SKIN_W && p1->height == PLAYER_SKIN_H);
	assert(p2 != &texture_mob_char && p2->data && p2->data[0] == 70);
	assert(p2->data[(8 * 64 + 40) * 4 + 3] == 0);
	assert(p2->data[(20 * 64 + 44) * 4 + 3] == 255);
	assert(p2->width == PLAYER_SKIN_W && p2->height == PLAYER_SKIN_H);
	uint8_t* kept1 = p1->data;
	uint8_t* kept2 = p2->data;
	puts("PASS skins gl: saved P1 (skins/) and P2 (CavEX/skins/) load at boot");

	/* (2) Pack change: Default follows, BOTH P1 and P2 chosen skins stay untouched. */
	set("paths.texturepack", "pack2");
	(void)tex_init();
	assert(texture_mob_char.data && texture_mob_char.data[0] == 20);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P1) == p1 && p1->data == kept1);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P2) == p2 && p2->data == kept2);
	puts("PASS skins gl: pack change keeps both P1 and P2 custom skins, Default follows");

	/* (3) Extra dir, resolver precedence (primary wins), and safe rejections. */
	char dirbuf[128], pathbuf[256];
	const char* extra_dir = tex_player_skin_extra_dir(dirbuf, sizeof(dirbuf));
	assert(extra_dir && !strcmp(extra_dir, PLAYER_SKIN_EXTRA_DIR));
	assert(!strstr(extra_dir, "sd:"));
	assert(tex_player_skin_resolve("Explorer.png", pathbuf, sizeof(pathbuf)));
	assert(!strcmp(pathbuf, PLAYER_SKIN_DIR "/Explorer.png"));
	assert(tex_player_skin_resolve("ExtraOnly.png", pathbuf, sizeof(pathbuf)));
	assert(!strcmp(pathbuf, PLAYER_SKIN_EXTRA_DIR "/ExtraOnly.png"));
	assert(tex_player_skin_resolve("DupSkin.png", pathbuf, sizeof(pathbuf)));
	assert(!strcmp(pathbuf, PLAYER_SKIN_DIR "/DupSkin.png"));
	assert(tex_player_skin_resolve("Missing.png", pathbuf, sizeof(pathbuf)));
	assert(!strcmp(pathbuf, PLAYER_SKIN_DIR "/Missing.png"));
	assert(!tex_player_skin_resolve("../pack2/mob/char.png", pathbuf, sizeof(pathbuf)));
	assert(!tex_player_skin_resolve(".hidden.png", pathbuf, sizeof(pathbuf)));
	assert(!tex_player_skin_resolve("", pathbuf, sizeof(pathbuf)));
	assert(!tex_player_skin_resolve(NULL, pathbuf, sizeof(pathbuf)));

	/* Primary overrides CavEX/skins/ on duplicate filename. */
	assert(tex_player_skin_load(PLAYER_SKIN_SLOT_P2, "DupSkin.png"));
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P2)->data[0] == 88);

	/* Network-body slot, empty preview, bad size, >64 KiB, traversal, missing. */
	assert(tex_player_skin(PLAYER_SKIN_SLOT_PACK) == &texture_mob_char);
	assert(tex_player_skin(player_skin_body_slot(false, 0))
		   == &texture_mob_char);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_PREVIEW) == &texture_mob_char);
	assert(tex_player_skin(PLAYER_SKIN_SLOTS) == &texture_mob_char);
	assert(!tex_player_skin_load(PLAYER_SKIN_SLOT_P2, "Square.png"));
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P2) == &texture_mob_char);
	assert(!tex_player_skin_load(PLAYER_SKIN_SLOT_P2, "ExtraBadSize.png"));
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P2) == &texture_mob_char);
	assert(!tex_player_skin_load(PLAYER_SKIN_SLOT_P2, "ExtraHuge.png"));
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P2) == &texture_mob_char);
	assert(!tex_player_skin_load(PLAYER_SKIN_SLOT_P2, "../pack2/mob/char.png"));
	assert(!tex_player_skin_load(PLAYER_SKIN_SLOT_P2, "Missing.png"));
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P2) == &texture_mob_char);
	puts("PASS skins gl: resolver, primary precedence, bad size/huge/traversal safely rejected");

	/* (4) Preview + face sheet + take from CavEX/skins/, and Default reset. */
	bool face_ok = false;
	assert(tex_player_skin_preview(0, 1, "ExtraOnly.png", &face_ok) == TEX_SKIN_OK);
	assert(face_ok);
	struct tex_gfx* pv = tex_player_skin(PLAYER_SKIN_SLOT_PREVIEW);
	assert(pv != &texture_mob_char && pv->data[0] == 70);
	struct tex_gfx* faces0 = tex_player_skin_faces(0);
	assert(faces0 && faces0->data);
	assert(faces0->data[(1 * PLAYER_SKIN_FACE) * 4] == 70);
	tex_player_skin_take_preview(PLAYER_SKIN_SLOT_P2);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_PREVIEW) == &texture_mob_char);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P2)->data[0] == 70);
	assert(tex_player_skin_face_load(1, 2, "ExtraOnly.png") == TEX_SKIN_OK);
	struct tex_gfx* faces1 = tex_player_skin_faces(1);
	assert(faces1 && faces1->data);
	assert(faces1->data[(2 * PLAYER_SKIN_FACE) * 4] == 70);
	tex_player_skin_picker_free(0);
	tex_player_skin_picker_free(1);
	assert(!tex_player_skin_faces(0) && !tex_player_skin_faces(1));
	assert(tex_player_skin_load(PLAYER_SKIN_SLOT_P1, NULL));
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P1) == &texture_mob_char);
	puts("PASS skins gl: preview/face from CavEX/skins moves into slot; Default empties it");

	json_value_free(gstate.config_user.root);
	gstate.config_user.root = NULL;
	assert(CHDIR("..") == 0);
	test_fixture_dir_cleanup(root);
	glfwDestroyWindow(gl);
	glfwTerminate();
	return 0;
}
