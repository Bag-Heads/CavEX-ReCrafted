/* Beta 1.7.3 ModelBoat, ModelRenderer and TexturedQuad golden.
 * Expected values below are derived from their constructor and face order,
 * independently of render_boat_model.c. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "graphics/render_boat_model.h"
#include "platform/texture.h"
#include "entity/entity_boat.h"
#include "game/game_state.h"
#include "block/blocks.h"

static int draws, light_off, light_on, terrain_restored, matrix_calls;
static int texture_off, texture_on;
static float captured_xyz[5][72], captured_uv[5][48];
static uint8_t captured_rgba[5][96];
static mat4 last_matrix, draw_matrix;
float __wrap_gfx_lookup_light(uint8_t light) { return light==0x73 ? 0.5f : 0.0f; }
void __wrap_gfx_matrix_modelview(mat4 m) { glm_mat4_copy(m,last_matrix); matrix_calls++; }
void __wrap_gfx_bind_texture(struct tex_gfx* t) { if(t==&texture_terrain) terrain_restored++; }
void __wrap_gfx_lighting(bool on) { if(on) light_on++; else light_off++; }
void __wrap_gfx_texture(bool on) { if(on) texture_on++; else texture_off++; }
void __wrap_gfx_draw_quads_flt(size_t n,const float* xyz,const uint8_t* rgba,const float* uv) {
	assert(n==24 && draws<5);
	glm_mat4_copy(last_matrix,draw_matrix);
	for(int i=0;i<72;i++) captured_xyz[draws][i]=xyz[i];
	for(int i=0;i<48;i++) captured_uv[draws][i]=uv[i];
	for(int i=0;i<96;i++) captured_rgba[draws][i]=rgba[i];
	draws++;
}

/* Literal final-space corners, hand-expanded from RetroMCP b1.7.3
 * ModelBoat.<init> + ModelRenderer.addBox/render + RenderBoat.func_157_a.
 * No box dimensions, rotations or corner-generation algorithm shared with
 * the implementation. Indices correspond to Java corners[0..7]. */
static const float corner_xyz[5][8][3] = {
 {{.75,-.4375,-.5},{-.75,-.4375,-.5},{-.75,-.4375,.5},{.75,-.4375,.5},
  {.75,-.1875,-.5},{-.75,-.1875,-.5},{-.75,-.1875,.5},{.75,-.1875,.5}},
 {{.625,.1875,-.625},{.625,.1875,.625},{.625,-.1875,.625},{.625,-.1875,-.625},
  {.75,.1875,-.625},{.75,.1875,.625},{.75,-.1875,.625},{.75,-.1875,-.625}},
 {{-.625,.1875,.625},{-.625,.1875,-.625},{-.625,-.1875,-.625},{-.625,-.1875,.625},
  {-.75,.1875,.625},{-.75,.1875,-.625},{-.75,-.1875,-.625},{-.75,-.1875,.625}},
 {{-.625,.1875,-.5},{.625,.1875,-.5},{.625,-.1875,-.5},{-.625,-.1875,-.5},
  {-.625,.1875,-.625},{.625,.1875,-.625},{.625,-.1875,-.625},{-.625,-.1875,-.625}},
 {{.625,.1875,.5},{-.625,.1875,.5},{-.625,-.1875,.5},{.625,-.1875,.5},
  {.625,.1875,.625},{-.625,.1875,.625},{-.625,-.1875,.625},{.625,-.1875,.625}},
};
/* Java faces expressed directly in the required clockwise draw order. */
static const int face_vertex[6][4] = {
 {6,2,1,5}, {3,7,4,0}, {1,0,4,5}, {6,7,3,2}, {2,3,0,1}, {7,6,5,4}
};
/* Literal TexturedQuad UVs (64x32, insets .0015625/.003125), in the
 * same clockwise order: floor first, walls second. */
static const float golden_uv[2][6][4][2] = {
 {
  {{0.4984375f,0.8718750f},{0.4390625f,0.8718750f},{0.4390625f,0.3781250f},{0.4984375f,0.3781250f}},
  {{0.0609375f,0.8718750f},{0.0015625f,0.8718750f},{0.0015625f,0.3781250f},{0.0609375f,0.3781250f}},
  {{0.4359375f,0.3718750f},{0.0640625f,0.3718750f},{0.0640625f,0.2531250f},{0.4359375f,0.2531250f}},
  {{0.8109375f,0.3718750f},{0.4390625f,0.3718750f},{0.4390625f,0.2531250f},{0.8109375f,0.2531250f}},
  {{0.4359375f,0.8718750f},{0.0640625f,0.8718750f},{0.0640625f,0.3781250f},{0.4359375f,0.3781250f}},
  {{0.8734375f,0.8718750f},{0.5015625f,0.8718750f},{0.5015625f,0.3781250f},{0.8734375f,0.3781250f}},
 },
 {
  {{0.3734375f,0.2468750f},{0.3453125f,0.2468750f},{0.3453125f,0.0656250f},{0.3734375f,0.0656250f}},
  {{0.0296875f,0.2468750f},{0.0015625f,0.2468750f},{0.0015625f,0.0656250f},{0.0296875f,0.0656250f}},
  {{0.3421875f,0.0593750f},{0.0328125f,0.0593750f},{0.0328125f,0.0031250f},{0.3421875f,0.0031250f}},
  {{0.6546875f,0.0593750f},{0.3453125f,0.0593750f},{0.3453125f,0.0031250f},{0.6546875f,0.0031250f}},
  {{0.3421875f,0.2468750f},{0.0328125f,0.2468750f},{0.0328125f,0.0656250f},{0.3421875f,0.0656250f}},
  {{0.6859375f,0.2468750f},{0.3765625f,0.2468750f},{0.3765625f,0.0656250f},{0.6859375f,0.0656250f}},
 },
};
static void near(float got, float want) { assert(fabsf(got-want) < 0.00001f); }

static void local_turning_tick_render(void) {
	/* EntityBoat.onUpdate calls Entity.onEntityUpdate before movement; that
	 * snapshots prevRotationYaw/Pitch. RenderManager interpolates that pair.
	 * Execute the actual local dispatch, boat physics and renderer, with only
	 * GPU calls wrapped. Two local boats have separate histories (the path
	 * shared by SP/split); no spawn/correction RPC refreshes them mid-loop. */
	struct world worlds[2] = {0};
	struct entity boats[2] = {0};
	dict_entity_t entities;
	dict_entity_init(entities);
	blocks_init();
	gstate.remote_session=false;
	texture_shadow.data=NULL; /* Real shadow path returns without a GL context. */
	for(int i=0;i<2;i++) {
		world_create(&worlds[i]);
		entity_boat(700+i,&boats[i],false,&worlds[i]);
		boats[i].pos[0]=3+i*20;
		/* Above the build ceiling: real world queries return AIR, so this
		 * isolates turning without loading terrain or mocking collisions. */
		boats[i].pos[1]=200;
		boats[i].orient[0]=boats[i].orient_old[0]=i ? -2.5f : -1.0f;
		boats[i].orient[1]=boats[i].orient_old[1]=0.2f;
		boats[i].vel[0]=i ? -0.2f : 0.2f;
		dict_entity_set_at(entities,boats[i].id,&boats[i]);
	}
	mat4 view=GLM_MAT4_IDENTITY_INIT;
	view[3][0]=11; view[3][1]=-3; view[3][2]=7;
	for(int tick=0;tick<6;tick++) {
		float previous[2]={boats[0].orient[0],boats[1].orient[0]};
		entities_client_tick(entities);
		for(int i=0;i<2;i++) {
			struct entity* e=&boats[i];
			assert(!e->data.boat.awaiting_destroy);
			assert(fabsf(e->pos[0]-e->pos_old[0]) > 0.1f);
			assert(fabsf(e->orient[0]-previous[i]) > 0.01f);
			for(int frame=0;frame<=4;frame++) {
				float partial=frame/4.0f;
				draws=matrix_calls=0;
				e->render(e,view,partial);
				assert(draws==5);
				/* Expected yaw uses the actual previous TICK, never orient_old. */
				float angle=GLM_PIf-(previous[i]
					+(e->orient[0]-previous[i])*partial);
				if(fabsf(draw_matrix[0][0]-cosf(angle)) >= 0.00001f) {
					fprintf(stderr,"local boat %d tick %d partial %.2f: stale yaw history %.6f, previous tick %.6f\n",
						i,tick,partial,e->orient_old[0],previous[i]);
					assert(0 && "rendered yaw must start at previous tick yaw");
				}
				near(draw_matrix[0][2],-sinf(angle));
				/* Nonidentity caller view differs from the boat model matrix.
				 * Removing entity_boat_render's final restore MUST fail here. */
				for(int col=0;col<4;col++) for(int row=0;row<4;row++)
					assert(fabsf(last_matrix[col][row]-view[col][row]) < 0.00001f
						&& "entity renderer must restore caller view");
			}
			near(e->orient_old[0],previous[i]);
			near(e->orient_old[1],0.2f);
		}
	}
	dict_entity_clear(entities);
	for(int i=0;i<2;i++) world_destroy(&worlds[i]);
	puts("local boat tick/render: two histories x six ticks x five partials PASS; caller view restored");
}

int main(void) {
	mat4 view=GLM_MAT4_IDENTITY_INIT;
	render_boat_model(view,0x73);
	assert(draws==5 && light_off==1 && light_on==1
		&& terrain_restored==1 && texture_off==1 && texture_on==1);
	assert(captured_rgba[0][0] > captured_rgba[0][1]
		&& captured_rgba[0][1] > captured_rgba[0][2]);
	draws=light_off=light_on=terrain_restored=matrix_calls=0;
	texture_boat.data=(void*)1;
	render_boat_model(view,0x73);
	assert(draws==5 && light_off==1 && light_on==1
		&& terrain_restored==1);
	for(int b=0;b<5;b++) {
		struct boat_model_vertex got[24];
		assert(render_boat_build_box(b, got) == 24);
		/* PC declares clockwise front faces. The shipping stream must have
		 * the opposite geometric normal from the outward box direction. This
		 * checks winding without trusting either face-order table. */
		float centre[3]={0,0,0};
		for(int i=0;i<24;i++) for(int axis=0;axis<3;axis++)
			centre[axis]+=captured_xyz[b][i*3+axis]/24.0f;
		for(int f=0;f<6;f++) {
			const float* v0=&captured_xyz[b][f*12];
			const float* v1=v0+3, *v2=v0+6;
			float a[3], c[3], n[3], q[3]={0,0,0};
			for(int axis=0;axis<3;axis++) {
				a[axis]=v1[axis]-v0[axis];
				c[axis]=v2[axis]-v0[axis];
				for(int k=0;k<4;k++) q[axis]+=v0[k*3+axis]*0.25f;
			}
			n[0]=a[1]*c[2]-a[2]*c[1];
			n[1]=a[2]*c[0]-a[0]*c[2];
			n[2]=a[0]*c[1]-a[1]*c[0];
			float dot=0;
			for(int axis=0;axis<3;axis++) dot+=n[axis]*(q[axis]-centre[axis]);
			assert(dot < -0.001f);
		}
		for(int f=0;f<6;f++) for(int k=0;k<4;k++) {
			const float* xyz=corner_xyz[b][face_vertex[f][k]];
			float ex=xyz[0], ey=xyz[1], ez=xyz[2];
			near(got[f*4+k].x,ex);
			near(got[f*4+k].y,ey);
			near(got[f*4+k].z,ez);
			near(captured_xyz[b][(f*4+k)*3],ex);
			near(captured_xyz[b][(f*4+k)*3+1],ey);
			near(captured_xyz[b][(f*4+k)*3+2],ez);
			float u=golden_uv[b==0?0:1][f][k][0];
			float v=golden_uv[b==0?0:1][f][k][1];
			near(got[f*4+k].u,u);
			near(got[f*4+k].v,v);
			near(captured_uv[b][(f*4+k)*2],u);
			near(captured_uv[b][(f*4+k)*2+1],v);
			for(int ch=0;ch<4;ch++)
				assert(captured_rgba[b][(f*4+k)*4+ch]==(ch==3?255:128));
		}
	}
	/* Independent RenderManager linear interpolation and RenderBoat yaw. */
	vec3 old={1,2,3}, now={3,4,5};
	mat4 pose;
	render_boat_pose(view,old,now,0,GLM_PI_2,0,0,1,0.5f,pose);
	near(pose[3][0],2); near(pose[3][1],3); near(pose[3][2],4);
	near(pose[0][0],cosf(3*GLM_PIf/4));
	near(pose[0][2],-sinf(3*GLM_PIf/4));
	/* Nonidentity parent view, Beta table sine, both rock directions and
	 * damage clamp. A stationary yaw of zero makes the expected basis simple. */
	view[3][0]=10; view[3][1]=-4; view[3][2]=7;
	float phase=3.5f;
	int table=(int)(phase*10430.378f)&65535;
	float radians=(float)sin((double)table*6.283185307179586/65536.0)
		*phase*19.5f/10.0f*(GLM_PIf/180.0f);
	render_boat_pose(view,old,now,0,0,4,20,1,0.5f,pose);
	near(pose[3][0],12); near(pose[3][1],-1); near(pose[3][2],11);
	near(pose[1][1],cosf(radians)); near(pose[1][2],-sinf(radians));
	render_boat_pose(view,old,now,0,0,4,20,-1,0.5f,pose);
	near(pose[1][1],cosf(radians)); near(pose[1][2],sinf(radians));
	render_boat_pose(view,old,now,0,0,4,0,1,0.5f,pose);
	near(pose[1][1],1); near(pose[1][2],0);
	local_turning_tick_render();
	puts("boat geometry: 120 vertices and UVs PASS");
	return 0;
}
