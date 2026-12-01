/* PARITY-HANDSON (maintainer hands-on on 48fde32, 2026-11-23):
 *  (1) the worn-pumpkin first-person blur, GuiIngame.java:39-42 + 264-282;
 *  (2) the menu player figure looking at the cursor, GuiInventory.java:40-55.
 * Pure checks of the shared helpers, the production draw (pumpkin_blur.c)
 * with recording doubles, and caller-wiring source guards (read from the
 * repo root, WORKING_DIRECTORY). */
#include "graphics/pumpkin_blur.h"
#include "game/gui/portrait_look.h"
#include "item/inventory.h"
#include "platform/gfx.h"
#include "platform/texture.h"

#include <assert.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- recording doubles for pumpkin_blur_draw ---------------------------- */
struct tex_gfx texture_pumpkin_blur;
static struct item_data s_helmet;
static bool s_has_helmet;
static size_t s_asked_slot = 999;
static int s_binds, s_quads, s_alpha_off_at_quad = -1, s_blend_at_quad = -1;
static bool s_alpha_on = true;
static enum gfx_blend s_blend = MODE_OFF;
static int s_q[8];

bool inventory_get_slot(struct inventory* inv, size_t slot, struct item_data* item) {
	(void)inv;
	s_asked_slot = slot;
	if(s_has_helmet && item)
		*item = s_helmet;
	return s_has_helmet;
}
void gfx_bind_texture(struct tex_gfx* tex) {
	assert(tex == &texture_pumpkin_blur);
	s_binds++;
}
void gfx_alpha_test(bool enable) { s_alpha_on = enable; }
void gfx_blending(enum gfx_blend mode) { s_blend = mode; }
void gutil_texquad(int x, int y, int tx, int ty, int sx, int sy, int width, int height) {
	s_quads++;
	s_alpha_off_at_quad = !s_alpha_on;
	s_blend_at_quad = s_blend == MODE_BLEND;
	int q[8] = {x, y, tx, ty, sx, sy, width, height};
	memcpy(s_q, q, sizeof q);
}

static void reset(bool has, uint16_t id, bool tex) {
	s_has_helmet = has;
	s_helmet = (struct item_data) {.id = id};
	s_binds = s_quads = 0;
	s_alpha_on = true;
	s_blend = MODE_OFF;
	s_asked_slot = 999;
	static uint8_t texel[4];
	texture_pumpkin_blur.data = tex ? texel : NULL;
}

static void test_pumpkin_rule(void) {
	/* GuiIngame.java:40: helmet is Block.pumpkin (86) and not third person */
	assert(pumpkin_blur_visible(true, 86, false, false, false));
	assert(!pumpkin_blur_visible(false, 86, false, false, false));
	assert(!pumpkin_blur_visible(true, 91, false, false, false)); /* jack-o-lantern */
	assert(!pumpkin_blur_visible(true, 0, false, false, false));
	assert(!pumpkin_blur_visible(true, 298, false, false, false)); /* leather cap */
	assert(!pumpkin_blur_visible(true, 86, true, false, false));   /* third person */
	/* EntityRenderer.java:393: F1 hides it only with no screen open */
	assert(!pumpkin_blur_visible(true, 86, false, true, false));
	assert(pumpkin_blur_visible(true, 86, false, true, true));
	/* GuiIngame.java:273-276: one quad over the whole viewport, UV 0..1 */
	struct pumpkin_blur_quad q = pumpkin_blur_quad(640, 240);
	assert(q.x == 0 && q.y == 0 && q.width == 640 && q.height == 240);
	assert(q.tx == 0 && q.ty == 0 && q.tw == 256 && q.th == 256);
}

static void test_pumpkin_draw(void) {
	struct inventory* inv = (struct inventory*)&s_helmet; /* opaque, never read */
	reset(true, 86, true);
	assert(pumpkin_blur_draw(inv, 640, 480));
	assert(s_asked_slot == INVENTORY_SLOT_ARMOR); /* armorItemInSlot(3) = helmet */
	assert(s_binds == 1 && s_quads == 1);
	assert(s_alpha_off_at_quad == 1 && s_blend_at_quad == 1); /* :267,:269 */
	assert(s_alpha_on);                                       /* :280 restored */
	int want[8] = {0, 0, 0, 0, 256, 256, 640, 480};
	assert(!memcmp(s_q, want, sizeof want));
	/* a split pane: its own viewport only */
	reset(true, 86, true);
	assert(pumpkin_blur_draw(inv, 640, 240));
	assert(s_q[6] == 640 && s_q[7] == 240);
	/* nothing is drawn for: no helmet, another helmet, no inventory, and a
	 * pack without misc/pumpkinblur.png (never a stale slot's texels) */
	reset(false, 0, true);
	assert(!pumpkin_blur_draw(inv, 640, 480) && s_quads == 0 && s_binds == 0);
	reset(true, 91, true);
	assert(!pumpkin_blur_draw(inv, 640, 480) && s_quads == 0);
	reset(true, 306, true); /* iron helmet */
	assert(!pumpkin_blur_draw(inv, 640, 480) && s_quads == 0);
	reset(true, 86, true);
	assert(!pumpkin_blur_draw(NULL, 640, 480) && s_quads == 0);
	reset(true, 86, false);
	assert(!pumpkin_blur_draw(inv, 640, 480) && s_quads == 0 && s_binds == 0);
}

/* ---- the figure's look --------------------------------------------------- */
static bool near(float a, float b) { return fabsf(a - b) < 1e-4F; }

/* GuiInventory.java:47-55 written out once more, independently, in double. */
static void beta_ref(double dx, double dy, double out[4]) {
	out[0] = -atan(dy / 40.0) * 20.0; /* :52 */
	out[1] = atan(dx / 40.0) * 20.0;   /* :53 */
	out[2] = atan(dx / 40.0) * 40.0;   /* :54 */
	out[3] = -atan(dy / 40.0) * 20.0; /* :55 */
}

static void test_look_formula(void) {
	static const float d[] = {-400, -91, -40, -13.5F, -1, 0, 1, 7, 40, 63.25F, 120, 1000};
	for(size_t i = 0; i < sizeof d / sizeof d[0]; i++)
		for(size_t j = 0; j < sizeof d / sizeof d[0]; j++) {
			double r[4];
			beta_ref(d[i], d[j], r);
			struct portrait_look_beta b = portrait_look_beta_angles(d[i], d[j]);
			assert(near(b.figure_pitch, (float)r[0]));
			assert(near(b.render_yaw_offset, (float)r[1]));
			assert(near(b.rotation_yaw, (float)r[2]));
			assert(near(b.rotation_pitch, (float)r[3]));
			/* RenderLiving.java:54: head yaw = rotationYaw - renderYawOffset */
			struct portrait_look l = portrait_look_from_beta(b);
			assert(near(l.figure_pitch, (float)r[0]));
			assert(near(l.body_yaw, (float)-r[1]));
			assert(near(l.head_yaw, (float)-(r[2] - r[1])));
			assert(near(l.head_pitch, (float)r[3]));
		}
	/* hand values: 40 units right of the figure = atan(-1) */
	struct portrait_look_beta b = portrait_look_beta_angles(-40.0F, 0.0F);
	assert(near(b.render_yaw_offset, -15.707963F) && near(b.rotation_yaw, -31.415926F));
	assert(b.figure_pitch == 0.0F && b.rotation_pitch == 0.0F);
	/* the limits: never more than 31.4 deg body / 62.8 deg head */
	b = portrait_look_beta_angles(-1e9F, 1e9F);
	assert(near(b.render_yaw_offset, -31.415926F) && near(b.rotation_yaw, -62.831852F));
	assert(near(b.figure_pitch, -31.415926F));
}

static void test_look_frame(void) {
	/* full inventory box 80x112: scale 3.25, a Beta unit = 3.25*16/30 px */
	struct portrait_frame f = portrait_frame_of(228, 63, 80, 112);
	assert(near(f.scale, 3.25F) && near(f.unit, 3.25F * 16.0F / 30.0F));
	assert(near(f.feet_x, 268.0F));
	assert(near(f.feet_y, 63.0F + 50.0F + 18.0F * 3.25F));
	assert(near(f.anchor_y, f.feet_y - 50.0F * f.unit));
	/* the cursor on the reference point, or no target: all zero */
	struct portrait_look l = portrait_look_at(f, true, f.feet_x, f.anchor_y);
	assert(l.figure_pitch == 0 && l.body_yaw == 0 && l.head_yaw == 0 && l.head_pitch == 0);
	l = portrait_look_at(f, false, 9999, -9999);
	assert(l.figure_pitch == 0 && l.body_yaw == 0 && l.head_yaw == 0 && l.head_pitch == 0);
	/* 40 Beta units right and level: Beta dx = -40 */
	l = portrait_look_at(f, true, f.feet_x + 40.0F * f.unit, f.anchor_y);
	assert(near(l.body_yaw, 15.707963F) && near(l.head_yaw, 15.707963F));
	assert(near(l.figure_pitch, 0) && near(l.head_pitch, 0));
	/* 40 units BELOW: Beta dy = -40 -> figure tilt +15.7 and pitch +15.7 */
	l = portrait_look_at(f, true, f.feet_x, f.anchor_y + 40.0F * f.unit);
	assert(near(l.figure_pitch, 15.707963F) && near(l.head_pitch, 15.707963F));
	/* the same Beta-unit offset gives the same angles in a smaller box */
	struct portrait_frame s = portrait_frame_of(74, 46, 58, 104);
	struct portrait_look a = portrait_look_at(f, true, f.feet_x - 23 * f.unit, f.anchor_y - 9 * f.unit);
	struct portrait_look c = portrait_look_at(s, true, s.feet_x - 23 * s.unit, s.anchor_y - 9 * s.unit);
	assert(near(a.body_yaw, c.body_yaw) && near(a.figure_pitch, c.figure_pitch));
}

/* ---- caller wiring guards ------------------------------------------------ */
static char* slurp_norm(const char* path) {
	FILE* f = fopen(path, "rb");
	if(!f) {
		fprintf(stderr, "cannot open %s (WORKING_DIRECTORY = repo root?)\n", path);
		assert(0);
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* raw = malloc((size_t)n + 1);
	char* out = malloc((size_t)n + 1);
	assert(raw && out && fread(raw, 1, (size_t)n, f) == (size_t)n);
	fclose(f);
	size_t k = 0;
	for(long i = 0; i < n; i++) {
		if(isspace((unsigned char)raw[i])) {
			if(k && out[k - 1] != ' ')
				out[k++] = ' ';
		} else {
			out[k++] = raw[i];
		}
	}
	out[k] = 0;
	free(raw);
	return out;
}

static void test_wiring(void) {
	/* main.c: per viewport, with THIS owner's inventory and THIS viewport's
	 * size, after the underwater overlay (ItemRenderer.renderOverlays runs
	 * before GuiIngame) and before any HUD / menu of that viewport. */
	char* m = slurp_norm("source/main.c");
	const char* water = strstr(m, "gfx_bind_texture(&texture_water);");
	const char* call = strstr(m, "pumpkin_blur_draw(windowc_get_latest(owner->windows[WINDOWC_INVENTORY]), gfx_width(), view_height)");
	const char* menus = strstr(m, "Never squeeze menu text into an arriving/departing strip.");
	assert(water && call && menus && water < call && call < menus);
	/* only over a drawn world, for a local player with an inventory */
	const char* gate = strstr(water, "if(render_view&&owner->local_player&&owner->windows[WINDOWC_INVENTORY]) pumpkin_blur_draw(");
	assert(gate && gate < call && call - gate < 120);
	free(m);
	/* every portrait takes the Beta look; none passes fixed angles */
	char* cc = slurp_norm("source/game/gui/container_compact.c");
	assert(strstr(cc, "portrait_look_at(") && !strstr(cc, "*0.66F*0.5F"));
	free(cc);
	char* rb = slurp_norm("source/game/gui/recipe_browser.c");
	assert(strstr(rb, "recipe_station_portrait_look(") && !strstr(rb, "*0.66F*0.5F"));
	free(rb);
	char* cp = slurp_norm("source/game/gui/screen_creative_picker.c");
	assert(strstr(cp, "creative_picker_portrait_look(") && !strstr(cp, "L.well.height, 0.0F, 0.0F"));
	free(cp);
}

int main(void) {
	test_pumpkin_rule();
	test_pumpkin_draw();
	test_look_formula();
	test_look_frame();
	test_wiring();
	printf("test_parity_handson: OK\n");
	return 0;
}
