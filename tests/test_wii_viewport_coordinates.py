"""Compile the real Wii viewport/scissor functions against a recording GX sink."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "source/platform/wii/gfx.c").read_text()


def function(name):
    start = source.index("void " + name + "(")
    opening = source.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <math.h>
struct mode { unsigned fbWidth, efbHeight; } mode, *screenMode=&mode;
static int logical_width;
static int gfx_width(void) { return logical_width; }
static int gfx_height(void) { return 480; }
static float vp_x,vp_y,vp_w,vp_h, viewport[6];
static uint32_t scissor[4];
static void GX_SetViewport(float x,float y,float w,float h,float n,float f) {
 viewport[0]=x;viewport[1]=y;viewport[2]=w;viewport[3]=h;viewport[4]=n;viewport[5]=f;
}
static void GX_SetScissor(uint32_t x,uint32_t y,uint32_t w,uint32_t h) {
 scissor[0]=x;scissor[1]=y;scissor[2]=w;scissor[3]=h;
}
FUNCTIONS
int main(void) {
 for(int wide=0;wide<2;wide++) for(int pal=0;pal<2;pal++) {
  logical_width=wide?802:640;mode=(struct mode){640,pal?528:480};
  gfx_set_viewport(0,0,logical_width,480);
  assert(fabsf(viewport[2]-640)<.001F && fabsf(viewport[3]-mode.efbHeight)<.001F);
  for(unsigned boundary=1;boundary<480;boundary++) {
   gfx_set_viewport(0,boundary,logical_width,480-boundary);
   float y=viewport[1],h=viewport[3];gfx_depth_range(.1F,.8F);
   assert(viewport[1]==y && viewport[3]==h && viewport[2]>639.99F);
   assert(fabsf(y+h-mode.efbHeight)<.001F);
   gfx_scissor(true,0,0,logical_width,boundary);
   unsigned top_height=scissor[3]; assert(scissor[2]==640);
   gfx_scissor(true,0,boundary,logical_width,480-boundary);
   assert(scissor[0]==0 && scissor[1]==top_height && scissor[2]==640);
   assert(top_height+scissor[3]==mode.efbHeight);
  }
 }
}
'''.replace("FUNCTIONS", "\n".join(function(n) for n in
                                    ("gfx_set_viewport", "gfx_depth_range", "gfx_scissor")))
with tempfile.TemporaryDirectory() as temp:
    c = Path(temp) / "viewport.c"
    exe = c.with_suffix(".exe")
    c.write_text(code)
    subprocess.run(["C:/msys64/ucrt64/bin/gcc.exe", "-UNDEBUG", "-Wall", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("PASS: real Wii viewport/depth/scissor, 4:3/widescreen and 480/528 EFB; every split boundary has exact coverage")

# Held-hand depth clear (Beta EntityRenderer.java:568-569):
# 1. Real Wii gfx_clear_depth() must emit one Z-only GX_VTXFMT1 quad at
#    near=far=1.0F with CLR0=DIRECT, CLR1=NONE, ColorUpdate=FALSE,
#    AlphaUpdate=FALSE, ZMode=(TRUE, ALWAYS, TRUE), AlphaCompare=ALWAYS,
#    ZCompLoc=TRUE, Cull=NONE, PNMTX1 identity, ortho projection, and restore
#    every GX register back to its pre-call state (FIFO-safe).
# 2. main.c must keep screen_ingame_render3D_owned BEFORE particles/entities/
#    water/clouds and run screen_ingame_render_hand_owned AFTER clouds and
#    BEFORE gfx_mode_gui_viewport.
clear_code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef float Mtx[3][4];
typedef float Mtx44[4][4];
enum {
 GX_FALSE=0, GX_TRUE=1,
 GX_NEVER=0, GX_LESS=1, GX_EQUAL=2, GX_LEQUAL=3, GX_GREATER=4, GX_NEQUAL=5, GX_GEQUAL=6, GX_ALWAYS=7,
 GX_AOP_AND=0, GX_AOP_OR=1,
 GX_CULL_NONE=0, GX_CULL_FRONT=1, GX_CULL_BACK=2,
 GX_PERSPECTIVE=0, GX_ORTHOGRAPHIC=1,
 GX_PNMTX0=0, GX_PNMTX1=3,
 GX_QUADS=0x80, GX_VTXFMT1=1,
 GX_VA_CLR0=11, GX_VA_CLR1=12,
 GX_NONE=0, GX_DIRECT=1, GX_INDEX8=2,
 GX_COLOR1A1=5, GX_DISABLE=0, GX_SRC_REG=0, GX_SRC_VTX=1, GX_DF_NONE=0, GX_AF_NONE=2
};
enum depth_func { MODE_LEQUAL, MODE_EQUAL };
enum cull_func { MODE_NONE, MODE_BACK, MODE_FRONT };
static float vp_x=0, vp_y=240, vp_w=640, vp_h=240;
static bool gfx_tint_prev=false;
static uint32_t gfx_color_last=GX_TRUE, gfx_depth_last=GX_TRUE,
 gfx_depth_test_last=GX_TRUE, gfx_depth_func_last=GX_LEQUAL,
 gfx_cull_last=GX_CULL_BACK;
static bool gfx_lighting_last=true;
static bool gfx_alpha_enabled_last=true;
static uint8_t gfx_alpha_cmp_last=GX_GEQUAL, gfx_alpha_ref_last=16;
static Mtx44 gfx_proj_last;
static uint8_t gfx_proj_type_last=GX_PERSPECTIVE;
static bool gfx_proj_valid=false;

static u32 cur_color=GX_TRUE, cur_alpha_upd=GX_TRUE, cur_z_test=GX_TRUE,
 cur_z_func=GX_LEQUAL, cur_z_upd=GX_TRUE, cur_cull=GX_CULL_BACK;
static u8 cur_acmp=GX_GEQUAL, cur_aref=16, cur_zloc=GX_FALSE;
static u32 cur_clr0=GX_INDEX8, cur_clr1=GX_NONE, cur_mtx=GX_PNMTX0, cur_num_chans=1;
static u8 cur_proj_type=GX_PERSPECTIVE;
static Mtx44 cur_proj;
static float cur_vp[6];
static int draw_count=0, draw_pos=0, draw_clr=0, draw_tex=0, draw_phase=0;
static float draw_xy[4][3];
static u32 snap_color, snap_alpha_upd, snap_z_test, snap_z_func, snap_z_upd,
 snap_cull, snap_clr0, snap_clr1, snap_mtx, snap_num_chans;
static u8 snap_acmp, snap_zloc, snap_proj_type;
static float snap_vp[6];
static float snap_ortho[6];

static void gfx_apply_tev(void) {}
static void GX_SetColorUpdate(u32 v) { cur_color=v; }
static void GX_SetAlphaUpdate(u32 v) { cur_alpha_upd=v; }
static void GX_SetZMode(u32 t,u32 f,u32 u) { cur_z_test=t; cur_z_func=f; cur_z_upd=u; }
static void GX_SetAlphaCompare(u8 c0,u8 r0,u8 op,u8 c1,u8 r1) {
 (void)op;(void)c1;(void)r1; cur_acmp=c0; cur_aref=r0;
}
static void GX_SetZCompLoc(u8 v) { cur_zloc=v; }
static void GX_SetCullMode(u32 v) { cur_cull=v; }
static void GX_SetViewport(float x,float y,float w,float h,float n,float f) {
 cur_vp[0]=x; cur_vp[1]=y; cur_vp[2]=w; cur_vp[3]=h; cur_vp[4]=n; cur_vp[5]=f;
}
static void GX_SetVtxDesc(u32 a,u32 m) {
 if(a==GX_VA_CLR0) cur_clr0=m;
 if(a==GX_VA_CLR1) cur_clr1=m;
}
static void GX_SetNumChans(u32 n) { cur_num_chans=n; }
static void GX_SetChanCtrl(u32 c,u32 e,u32 a,u32 m,u32 l,u32 d,u32 af) {
 (void)c;(void)e;(void)a;(void)m;(void)l;(void)d;(void)af;
}
static void guOrtho(Mtx44 m,float t,float b,float l,float r,float n,float f) {
 snap_ortho[0]=t; snap_ortho[1]=b; snap_ortho[2]=l; snap_ortho[3]=r; snap_ortho[4]=n; snap_ortho[5]=f;
 memset(m,0,sizeof(Mtx44)); m[0][0]=2.0F/(r-l); m[1][1]=2.0F/(t-b);
 m[2][2]=-1.0F/(f-n); m[3][3]=1.0F;
}
static void guMtxIdentity(Mtx m) {
 memset(m,0,sizeof(Mtx)); m[0][0]=m[1][1]=m[2][2]=1.0F;
}
static void GX_LoadProjectionMtx(Mtx44 m,u8 t) {
 memcpy(cur_proj,m,sizeof(Mtx44)); cur_proj_type=t;
}
static void GX_LoadPosMtxImm(Mtx m,u32 id) {
 assert(id==GX_PNMTX1);
 for(int r=0;r<3;r++) for(int c=0;c<4;c++) assert(m[r][c]==(r==c?1.0F:0.0F));
}
static void GX_SetCurrentMtx(u32 id) { cur_mtx=id; }
static void GX_Begin(u8 prim,u8 fmt,uint16_t n) {
 assert(prim==GX_QUADS && fmt==GX_VTXFMT1 && n==4);
 draw_count++; draw_pos=draw_clr=draw_tex=draw_phase=0;
 snap_color=cur_color; snap_alpha_upd=cur_alpha_upd;
 snap_z_test=cur_z_test; snap_z_func=cur_z_func; snap_z_upd=cur_z_upd;
 snap_cull=cur_cull; snap_acmp=cur_acmp; snap_zloc=cur_zloc;
 snap_clr0=cur_clr0; snap_clr1=cur_clr1; snap_mtx=cur_mtx;
 snap_num_chans=cur_num_chans; snap_proj_type=cur_proj_type;
 memcpy(snap_vp,cur_vp,sizeof(snap_vp));
}
static void GX_Position3f32(float x,float y,float z) {
 assert(draw_phase==0 && draw_pos<4);
 draw_xy[draw_pos][0]=x; draw_xy[draw_pos][1]=y; draw_xy[draw_pos][2]=z;
 draw_pos++; draw_phase=1;
}
static void GX_Color4u8(u8 r,u8 g,u8 b,u8 a) {
 (void)r;(void)g;(void)b;(void)a;
 assert(draw_phase==1 && draw_clr<4);
 draw_clr++; draw_phase=2;
}
static void GX_TexCoord2f32(float s,float t) {
 (void)s;(void)t;
 assert(draw_phase==2 && draw_tex<4);
 draw_tex++; draw_phase=0;
}
static void GX_End(void) {
 assert(draw_phase==0 && draw_pos==4 && draw_clr==4 && draw_tex==4);
 assert(draw_xy[0][0]==0.0F && draw_xy[0][1]==0.0F && draw_xy[0][2]==0.0F);
 assert(draw_xy[1][0]==1.0F && draw_xy[1][1]==0.0F && draw_xy[1][2]==0.0F);
 assert(draw_xy[2][0]==1.0F && draw_xy[2][1]==1.0F && draw_xy[2][2]==0.0F);
 assert(draw_xy[3][0]==0.0F && draw_xy[3][1]==1.0F && draw_xy[3][2]==0.0F);
}
CLEAR_FUNCTIONS
int main(void) {
 /* Seed perspective projection + lit/tinted/alpha-ref/front-cull state. */
 Mtx44 persp; memset(persp,0,sizeof(persp)); persp[0][0]=1.5F; persp[1][1]=2.0F; persp[2][3]=-1.0F;
 memcpy(gfx_proj_last,persp,sizeof(persp)); gfx_proj_type_last=GX_PERSPECTIVE; gfx_proj_valid=true;
 GX_LoadProjectionMtx(persp,GX_PERSPECTIVE);
 gfx_tint(true);
 gfx_lighting(true);
 gfx_cull_func(MODE_FRONT);
 gfx_alpha_test_ref(true, 0.25F);
 gfx_write_buffers(true, false, true);
 gfx_depth_func(MODE_EQUAL);

 gfx_clear_depth();

 assert(draw_count==1);
 assert(snap_color==GX_FALSE && snap_alpha_upd==GX_FALSE);
 assert(snap_z_test==GX_TRUE && snap_z_func==GX_ALWAYS && snap_z_upd==GX_TRUE);
 assert(snap_acmp==GX_ALWAYS && snap_zloc==GX_TRUE);
 assert(snap_cull==GX_CULL_NONE);
 assert(snap_clr0==GX_DIRECT && snap_clr1==GX_NONE && snap_num_chans==1);
 assert(snap_mtx==GX_PNMTX1 && snap_proj_type==GX_ORTHOGRAPHIC);
 assert(snap_ortho[0]==0.0F && snap_ortho[1]==1.0F && snap_ortho[2]==0.0F
        && snap_ortho[3]==1.0F && snap_ortho[4]==-1.0F && snap_ortho[5]==1.0F);
 assert(snap_vp[0]==0 && snap_vp[1]==240 && snap_vp[2]==640 && snap_vp[3]==240);
 assert(snap_vp[4]==1.0F && snap_vp[5]==1.0F);

 /* Exact post-call restore of every GX register. */
 assert(cur_color==GX_TRUE && cur_alpha_upd==GX_TRUE);
 assert(cur_z_test==GX_TRUE && cur_z_func==GX_EQUAL && cur_z_upd==GX_FALSE);
 assert(cur_acmp==GX_GREATER && cur_aref==(u8)roundf(0.25F*255.0F) && cur_zloc==GX_FALSE);
 assert(cur_cull==GX_CULL_FRONT);
 assert(cur_clr0==GX_INDEX8 && cur_clr1==GX_DIRECT && cur_num_chans==2);
 assert(cur_mtx==GX_PNMTX0 && cur_proj_type==GX_PERSPECTIVE);
 assert(memcmp(cur_proj,persp,sizeof(persp))==0);
 assert(cur_vp[0]==0 && cur_vp[1]==240 && cur_vp[2]==640 && cur_vp[3]==240);
 assert(cur_vp[4]==0.0F && cur_vp[5]==1.0F);

 /* Second case: alpha test disabled + untinted + unlit. */
 gfx_tint(false);
 gfx_lighting(false);
 gfx_alpha_test(false);
 gfx_cull_func(MODE_BACK);
 gfx_write_buffers(false, true, false);
 gfx_clear_depth();
 assert(draw_count==2);
 assert(cur_color==GX_FALSE && cur_z_test==GX_FALSE && cur_z_upd==GX_TRUE);
 assert(cur_acmp==GX_ALWAYS && cur_zloc==GX_TRUE);
 assert(cur_cull==GX_CULL_BACK && cur_clr0==GX_DIRECT && cur_clr1==GX_NONE && cur_num_chans==1);
 return 0;
}
'''.replace("CLEAR_FUNCTIONS", "\n".join(function(n) for n in (
    "gfx_tint", "gfx_alpha_test", "gfx_alpha_test_ref", "gfx_write_buffers",
    "gfx_depth_func", "gfx_lighting", "gfx_cull_func", "gfx_clear_depth")))

with tempfile.TemporaryDirectory() as temp:
    c = Path(temp) / "clear_depth.c"
    exe = c.with_suffix(".exe")
    c.write_text(clear_code)
    subprocess.run(["C:/msys64/ucrt64/bin/gcc.exe", "-UNDEBUG", "-Wall", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

main_c = (root / "source/main.c").read_text(encoding="utf-8")
pos_render3d = main_c.index("screen_ingame_render3D_owned(owner,render_camera->view);")
pos_particles = main_c.index("particle_render(", pos_render3d)
pos_entities = main_c.index("entities_client_render(", pos_particles)
pos_clouds = main_c.index("gutil_clouds_owned(", pos_entities)
pos_hand = main_c.index("screen_ingame_render_hand_owned(owner);", pos_clouds)
pos_gui = main_c.index("gfx_mode_gui_viewport(gfx_width(), view_height);", pos_hand)
assert pos_render3d < pos_particles < pos_entities < pos_clouds < pos_hand < pos_gui

ingame_c = (root / "source/game/gui/screen_ingame.c").read_text(encoding="utf-8")
def fn_body(src, name):
    start = src.index("void " + name + "(")
    opening = src.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (src[end] == "{") - (src[end] == "}")
        end += 1
    return src[start:end]

r3d_body = fn_body(ingame_c, "screen_ingame_render3D_owned")
hand_body = fn_body(ingame_c, "screen_ingame_render_hand_owned")
assert "gfx_clear_depth(" not in r3d_body and "R_ITEM_ENV_FIRSTPERSON" not in r3d_body
assert "gfx_clear_depth(" in hand_body and "R_ITEM_ENV_FIRSTPERSON" in hand_body
assert hand_body.index("gfx_clear_depth(") < hand_body.index("gfx_depth_range(0.20F")
print("PASS: Wii GX gfx_clear_depth FIFO-safe restore + Beta held-hand post-cloud render order")
