"""Record the real fishing-bobber draw path against Beta RenderFish: the
particles-atlas sprite (cell (1,2), 0.5 scale, camera-facing, entity-lit) and
the rod line (16 sagging segments from the bobber + 0.25 to the angler's rod
tip, black, untextured, unlit). The line is drawn only with a known local
angler: never online, both local players keep their own line.
[740c583 RenderFish.func_4011_a, Vec3D.rotateAroundX/Y]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile
parser = argparse.ArgumentParser()
parser.add_argument("--cc", default="cc")
parser.add_argument("--source-root", type=Path)
parser.add_argument("--include-root", type=Path)
parser.add_argument("--out", type=Path)
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
source_root = args.source_root or root
include_root = args.include_root or root
source = (source_root / "source/entity/entity_arrow.c").read_text(encoding="utf-8")
start = source.index("static const struct client_session* fish_bobber_angler(")
end = source.index("\nstatic size_t getBoundingBox_arrow(", start)

code = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "entity/entity.h"
#include "game/camera.h"
#include "game/game_state.h"
#include "graphics/texture_atlas.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#include "platform/time.h"
#include "platform/watchdog.h"
#include "worldgen/beta_math.h"
struct game_state gstate;
struct tex_gfx texture_particles, texture_terrain;
volatile uint32_t g_wd_draw_site, g_wd_draw_id, g_wd_draw_aux;
static unsigned quads, lines, binds, lighting_off, lighting_on, texture_off, texture_on;
static float seen_xyz[12], seen_uv[8];
static int16_t seen_line[32 * 3];
static size_t seen_line_count;
static struct tex_gfx* current_texture;
static float now_s;
bool entity_get_block(struct entity* e, w_coord_t x, w_coord_t y, w_coord_t z,
                      struct block_data* blk) {
    assert(x >= 9 && x <= 11 && y == 64 && z == 20); /* lerped 9..11 by td */
    blk->torch_light = 11; blk->sky_light = 2; return true;
}
float gfx_lookup_light(uint8_t light) { assert(light == 178); return .75f; }
uint8_t tex_atlas_lookup_particle(enum tex_atlas_entry name) {
    assert(name == TEXAT_PARTICLE_BOBBER); return 33;
}
bool tex_atlas_tile_uv(size_t w, size_t h, uint8_t tile, float uv[4]) {
    assert(w == 128 && h == 128 && tile == 33);
    uv[0] = 8.0f / 128; uv[1] = 16.0f / 128; uv[2] = 16.0f / 128; uv[3] = 24.0f / 128;
    return true;
}
void gfx_matrix_modelview(mat4 mv) { assert(memcmp(mv, GLM_MAT4_IDENTITY, sizeof(mat4)) == 0); }
void gfx_bind_texture(struct tex_gfx* t) {
    assert(t == (binds++ == 0 ? &texture_particles : &texture_terrain)); current_texture = t;
}
void gfx_lighting(bool enable) { if(enable) lighting_on++; else lighting_off++; }
void gfx_texture(bool enable) { if(enable) texture_on++; else texture_off++; }
void gfx_draw_quads_flt(size_t count, const float* xyz, const uint8_t* rgba, const float* uv) {
    assert(count == 4 && quads++ == 0 && current_texture == &texture_particles);
    memcpy(seen_xyz, xyz, sizeof seen_xyz); memcpy(seen_uv, uv, sizeof seen_uv);
    for(unsigned k = 0; k < 4; k++) {
        assert(rgba[k*4] == 191 && rgba[k*4+1] == 191 && rgba[k*4+2] == 191 && rgba[k*4+3] == 255);
    }
}
void gfx_draw_lines(size_t count, const int16_t* v, const uint8_t* c) {
    assert(count == 32 && lines++ == 0 && texture_off == 1 && texture_on == 0);
    seen_line_count = count; memcpy(seen_line, v, count * 3 * sizeof(int16_t));
    for(unsigned k = 0; k < count; k++)
        assert(c[k*4] == 0 && c[k*4+1] == 0 && c[k*4+2] == 0 && c[k*4+3] == 255);
}
ptime_t time_get(void) { return (ptime_t){0}; }
float time_diff_s(ptime_t f, ptime_t s) { (void)f; (void)s; return now_s; }
FUNCTION
static bool near(float a, float b) { return fabsf(a - b) < 0.0001f; }
static void reset(void) {
    quads = lines = binds = lighting_off = lighting_on = texture_off = texture_on = 0;
    seen_line_count = 0;
}
/* Independent Beta tip: Vec3D(-0.5,0.03,0.8) rotX(-pitch) rotY(-yaw) rotY(s*.5) rotX(-s*.7).
 * The Beta angles are NOT taken from the code's yaw=-rx / pitch=ry-pi/2 shortcut:
 * they are recovered from the engine LOOK VECTOR (camera_get_ray: (sin rx sin ry,
 * cos ry, cos rx sin ry)) via Beta's own look formula (-sin yaw cos pitch, -sin
 * pitch, cos yaw cos pitch) [740c583 Entity.getLookVec:993]: pitch = asin(-fy),
 * yaw = atan2(-fx, fz). */
static void beta_tip(const struct entity* a, float swing_progress, float td, double out[3]) {
    float rx = a->orient_old[0] + (a->orient[0] - a->orient_old[0]) * td;
    float ry = a->orient_old[1] + (a->orient[1] - a->orient_old[1]) * td;
    double fx = sin(rx) * sin(ry), fy = cos(ry), fz = cos(rx) * sin(ry);
    float pitch = (float)asin(-fy);
    float yaw = (float)atan2(-fx, fz);
    float s = mh_sin(sqrtf(swing_progress) * (float)M_PI);
    double x = -0.5, y = 0.03, z = 0.8;
    float angs[4] = {-pitch, -yaw, s * 0.5f, -s * 0.7f};
    for(int i = 0; i < 4; i++) {
        float cs = mh_cos(angs[i]), sn = mh_sin(angs[i]);
        if(i == 0 || i == 3) { double ny = y * cs + z * sn, nz = z * cs - y * sn; y = ny; z = nz; }
        else { double nx = x * cs + z * sn, nz = z * cs - x * sn; x = nx; z = nz; }
    }
    for(int k = 0; k < 3; k++) out[k] = (k == 0 ? x : k == 1 ? y : z)
        + (a->pos_old[k] + (a->pos[k] - a->pos_old[k]) * td);
}
static void check_line(struct entity* e, struct entity* a, struct camera* c, float td, float swing) {
    assert(lines == 1 && seen_line_count == 32);
    vec3 pos; glm_vec3_lerp(e->pos_old, e->pos, td, pos);
    double tip[3]; beta_tip(a, swing, td, tip);
    float dx = (float)(tip[0] - pos[0]), dy = (float)(tip[1] - (pos[1] + 0.25)), dz = (float)(tip[2] - pos[2]);
    for(int i = 0; i <= 16; i++) {
        float t = i / 16.0f;
        vec3 w = {pos[0] + dx * t, pos[1] + dy * (t * t + t) * 0.5f + 0.25f, pos[2] + dz * t}, v;
        glm_mat4_mulv3(c->view, w, 1, v);
        /* vertex i is the END of segment i-1 and the START of segment i */
        int idx[2] = {i > 0 ? (i - 1) * 2 + 1 : 0, i < 16 ? i * 2 : 31};
        for(int j = 0; j < 2; j++)
            for(int axis = 0; axis < 3; axis++)
                assert(fabsf(seen_line[idx[j] * 3 + axis] - (int16_t)(v[axis] * 256.0f)) <= 1.0f);
    }
}
int main(void) {
    struct entity e = {.id = 7, .type = ENTITY_ARROW};
    e.data.arrow.item_id = ITEM_FISHING_ROD;
    e.pos_old[0] = 9; e.pos[0] = 11; e.pos_old[1] = e.pos[1] = 64.5f; e.pos_old[2] = e.pos[2] = 20.25f;
    struct entity angler = {.id = 1, .type = ENTITY_LOCAL_PLAYER};
    angler.pos_old[0] = angler.pos[0] = 12.5f; angler.pos_old[1] = angler.pos[1] = 66.62f;
    angler.pos_old[2] = angler.pos[2] = 23.0f;
    angler.orient_old[0] = 0.3f; angler.orient[0] = 0.5f; angler.orient_old[1] = 1.4f; angler.orient[1] = 1.6f;
    texture_particles.width = texture_particles.height = 128;
    struct camera c = {0}; glm_mat4_identity(c.view);
    /* 1. Online: sprite only, no line, state restored. */
    gstate.remote_session = true; gstate.players[0].local_player = &angler;
    reset(); entity_fish_bobber_render(&e, &c, 0.5f);
    assert(quads == 1 && lines == 0 && binds == 2 && lighting_off == 1 && lighting_on == 1);
    assert(texture_off == 0 && texture_on == 0 && current_texture == &texture_terrain);
    vec3 pos, center; glm_vec3_lerp(e.pos_old, e.pos, 0.5f, pos); glm_mat4_mulv3(c.view, pos, 1, center);
    static const float corner[4][2] = {{.25f, -.25f}, {-.25f, -.25f}, {-.25f, .25f}, {.25f, .25f}};
    static const float uv[4][2] = {{16.f/128, 24.f/128}, {8.f/128, 24.f/128}, {8.f/128, 16.f/128}, {16.f/128, 16.f/128}};
    for(int k = 0; k < 4; k++) {
        assert(near(seen_xyz[k*3], center[0] + corner[k][0]) && near(seen_xyz[k*3+1], center[1] + corner[k][1]));
        assert(near(seen_xyz[k*3+2], center[2]));
        assert(near(seen_uv[k*2], uv[k][0]) && near(seen_uv[k*2+1], uv[k][1]));
    }
    /* 2. Each split hook resolves its OWN body, with different positions and
     * swing states. Unknown owners and detached bodies never borrow P1. */
    struct entity guest=angler; guest.id=2;
    guest.pos_old[0]=guest.pos[0]=15.0f;
    gstate.remote_session=false; gstate.players[1].local_player=&guest;
    gstate.players[1].held_item_animation.punch.equip_only=true;
    e.data.arrow.owner_id=guest.id;
    reset(); entity_fish_bobber_render(&e,&c,0.5f);
    check_line(&e,&guest,&c,0.5f,0.0f);
    e.data.arrow.owner_id=angler.id;
    gstate.players[0].held_item_animation.punch.equip_only=true;
    reset(); entity_fish_bobber_render(&e,&c,0.5f);
    check_line(&e,&angler,&c,0.5f,0.0f);
    e.data.arrow.owner_id=77;
    reset(); entity_fish_bobber_render(&e,&c,0.5f);
    assert(quads==1 && lines==0);
    e.data.arrow.owner_id=guest.id; gstate.players[1].local_player=NULL;
    reset(); entity_fish_bobber_render(&e,&c,0.5f);
    assert(quads==1 && lines==0);
    /* 3. Host alone: the line, no swing (equip-only dip). */
    e.data.arrow.owner_id=angler.id;
    gstate.players[0].held_item_animation.punch.equip_only = true; now_s = 0.1f;
    reset(); entity_fish_bobber_render(&e, &c, 0.5f);
    assert(quads == 1 && lines == 1 && texture_off == 1 && texture_on == 1);
    check_line(&e, &angler, &c, 0.5f, 0.0f);
    /* 4. Mid-swing (0.2 s of the 0.4 s punch = progress 0.5), rotated camera. */
    gstate.players[0].held_item_animation.punch.equip_only = false; now_s = 0.2f;
    glm_rotate_y(c.view, glm_rad(37), c.view); glm_rotate_x(c.view, glm_rad(-20), c.view);
    reset(); entity_fish_bobber_render(&e, &c, 0.25f);
    assert(lines == 1); check_line(&e, &angler, &c, 0.25f, 0.5f);
    /* 5. A finished punch (>= 0.4 s) is no swing. */
    now_s = 0.45f; reset(); entity_fish_bobber_render(&e, &c, 1.0f);
    check_line(&e, &angler, &c, 1.0f, 0.0f);
    puts("PASS: Beta RenderFish bobber sprite, rod line, angler gating");
    return 0;
}
'''.replace("FUNCTION", source[start:end])

def run(directory):
    directory.mkdir(parents=True, exist_ok=True)
    c = directory / "fish_bobber_render.c"
    exe = directory / "fish_bobber_render.exe"
    c.write_text(code, encoding="utf-8")
    subprocess.run([args.cc, "-DPLATFORM_PC", "-DCGLM_ALL_UNALIGNED", "-UNDEBUG",
                    "-I"+str(include_root/"source"), "-I"+str(include_root/"third_party"),
                    str(c), str(include_root/"source/worldgen/beta_math.c"), "-lm", "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

if args.out:
    run(args.out)
else:
    with tempfile.TemporaryDirectory() as temp:
        run(Path(temp))
