"""HEAD-PITCH-INVERTED (2): the split copy, end to end on PC.

Stage A compiles the PRODUCTION entity_local_player_render_other (extracted
verbatim from source/entity/entity_remote_player.c) with recording doubles and
an owner camera looking 30 degrees UP. In CaveWii's camera, ry is the polar
angle from +Y (camera.c:237 look.y = cos(ry)), so 30 degrees up is
ry = 60 degrees. Beta's rotationPitch is positive DOWN (EntityLiving.java:
821-823), so the partner pane must draw this body with head pitch -30.

Stage B hands that exact pitch to the real renderer
(test_head_pitch_sign split DEG, production render_entity.c) and asserts the
head drawn in the other player's view tilts UP, on Beta's face-centre point.

usage: test_head_pitch_split.py SOURCE_ROOT CC TEST_HEAD_PITCH_SIGN_EXE
"""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(sys.argv[1])
cc = sys.argv[2]
sign_exe = sys.argv[3]

source = (root / "source/entity/entity_remote_player.c").read_text(encoding="utf-8")
start = source.index("void entity_local_player_render_other(")
end = source.index("\nvoid entity_remote_player(", start)

code = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "entity/entity.h"
#include "entity/combat.h"
#include "light_brightness.h"
#include "graphics/render_entity.h"
#include "graphics/render_entity_anchor.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "platform/gfx.h"
#include "platform/player_skin.h"
#include "platform/texture.h"
struct game_state gstate;
static struct inventory inv;
static struct tex_gfx skin;
static unsigned draws;
static float got_head, got_body, got_pitch;
struct inventory* windowc_get_latest(struct window_container* wc) { (void)wc; return &inv; }
bool inventory_get_hotbar_item(struct inventory* i, struct item_data* item) {
 (void)i; (void)item; return false;
}
bool inventory_get_slot(struct inventory* i, size_t slot, struct item_data* item) {
 (void)i; (void)slot; (void)item; return false;
}
bool entity_get_block(struct entity* e, w_coord_t x, w_coord_t y, w_coord_t z,
 struct block_data* b) {
 (void)e; (void)x; (void)y; (void)z; memset(b, 0, sizeof *b); b->sky_light = 15; return true;
}
int underwater_overlay_sample_y(float p, float h, float o) { (void)h; (void)o; return (int)p; }
float light_brightness_current(uint8_t l) { (void)l; return 1.0F; }
ptime_t time_get(void) { return (ptime_t){0}; }
float time_diff_s(ptime_t a, ptime_t b) { (void)a; (void)b; return 1.0F; }
struct dict_entity_s* world_view_entities(void) { return gstate.entities; }
void render_entity_update_light(uint8_t light) { (void)light; }
void render_entity_set_limb_swing(float v) { (void)v; }
void gfx_entity_tint(float r, float g, float b, float a) { (void)r; (void)g; (void)b; (void)a; }
struct tex_gfx* tex_player_skin(int slot) { (void)slot; return &skin; }
void render_entity_player(mat4 view, float headYawDeg, float bodyYawDeg,
 float headPitchDeg, int frame, int held_item, bool is_sneak,
 float swing_progress, bool is_riding, const uint16_t armor_ids[4],
 struct tex_gfx* s) {
 (void)view; (void)frame; (void)held_item; (void)is_sneak; (void)swing_progress;
 (void)is_riding; (void)armor_ids; (void)s;
 draws++; got_head = headYawDeg; got_body = bodyYawDeg; got_pitch = headPitchDeg;
}
FUNCTION
int main(void) {
 dict_entity_init(gstate.entities);
 struct entity e = {.id = 7, .health = MAX_PLAYER_HEALTH};
 struct client_session* owner = &gstate.players[1];
 struct window_container wc = {0};
 owner->local_player = &e;
 owner->windows[WINDOWC_INVENTORY] = &wc;
 owner->held_item_animation.punch.equip_only = true;
 e.pos[1] = e.pos_old[1] = 70.0F;
 owner->camera.rx = glm_rad(40.0F);
 owner->camera.ry = glm_rad(60.0F); /* look.y = cos(60) = +0.5: 30 deg UP */
 assert(cosf(owner->camera.ry) > 0.49F); /* really looking up */
 mat4 view = GLM_MAT4_IDENTITY_INIT;
 entity_local_player_render_other(owner, view, 0.5F);
 assert(draws == 1);
 if(fabsf(got_pitch - (-30.0F)) > 1e-4F) {
  fprintf(stderr, "FAIL: camera 30 deg up gave entity pitch %.6f, Beta says -30\n", got_pitch);
  return 1;
 }
 printf("%.9g\n", got_pitch);
 dict_entity_clear(gstate.entities);
 return 0;
}
'''.replace("FUNCTION", source[start:end])

with tempfile.TemporaryDirectory() as temp:
    c = Path(temp) / "split_pitch.c"
    exe = c.with_suffix(".exe")
    c.write_text(code, encoding="utf-8")
    subprocess.run([cc, "-DPLATFORM_PC", "-DCGLM_ALL_UNALIGNED", "-UNDEBUG",
                    "-I" + str(root / "source"), "-I" + str(root / "third_party"),
                    str(c), "-o", str(exe), "-lm"], check=True)
    a = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
    pitch = a.stdout.strip().splitlines()[-1]
    print(f"stage A: owner camera 30 deg up -> partner-pane entity pitch {pitch}")
    b = subprocess.run([sign_exe, "split", pitch], capture_output=True, text=True)
    sys.stdout.write(b.stdout)
    sys.stderr.write(b.stderr)
    if b.returncode != 0:
        print("FAIL: stage B (real renderer) drew the partner's head the wrong way")
        sys.exit(1)
print("PASS: split copy -- camera 30 deg up -> pitch -30 -> head drawn tilted UP in the partner's view")
