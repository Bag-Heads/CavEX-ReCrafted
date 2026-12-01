/* Beta 1.7.3 boat model: ModelBoat, ModelRenderer and TexturedQuad. */
#include "render_boat_model.h"

#include <stdbool.h>
#include "../worldgen/beta_math.h"

struct boat_box { int x, y, z, w, h, d, px, py, pz, ry; bool floor; };
static const struct boat_box boat_boxes[5] = {
	{-12,-8,-3,24,16,4,0,4,0,0,true},
	{-10,-7,-1,20,6,2,-11,4,0,3,false},
	{-10,-7,-1,20,6,2,11,4,0,1,false},
	{-10,-7,-1,20,6,2,0,4,-9,2,false},
	{-10,-7,-1,20,6,2,0,4,9,0,false},
};
static const unsigned char face_corners[6][4] = {
	{5,1,2,6}, {0,4,7,3}, {5,4,0,1},
	{2,3,7,6}, {1,0,3,2}, {4,5,6,7},
};

int render_boat_build_box(int box, struct boat_model_vertex out[24]) {
	if(box < 0 || box >= 5 || !out)
		return 0;
	const struct boat_box* b = &boat_boxes[box];
	int x0=b->x, y0=b->y, z0=b->z;
	int x1=x0+b->w, y1=y0+b->h, z1=z0+b->d;
	int x[8]={x0,x1,x1,x0,x0,x1,x1,x0};
	int y[8]={y0,y0,y1,y1,y0,y0,y1,y1};
	int z[8]={z0,z0,z0,z0,z1,z1,z1,z1};
	int u=b->floor?0:0, v=b->floor?8:0;
	int uv[6][4]={
		{u+b->d+b->w,v+b->d,u+b->d+b->w+b->d,v+b->d+b->h},
		{u,v+b->d,u+b->d,v+b->d+b->h},
		{u+b->d,v,u+b->d+b->w,v+b->d},
		{u+b->d+b->w,v,u+b->d+2*b->w,v+b->d},
		{u+b->d,v+b->d,u+b->d+b->w,v+b->d+b->h},
		{u+2*b->d+b->w,v+b->d,u+2*b->d+2*b->w,v+b->d+b->h},
	};
	for(int f=0;f<6;f++) for(int k=0;k<4;k++) {
		/* CaveWii GL_CW/GX_BACK requires the opposite vertex winding from
		 * Beta's GL_CCW. Reverse each whole position/UV pair. */
		int src=3-k;
		int c=face_corners[f][src];
		float px=(float)x[c], py=(float)y[c], pz=(float)z[c];
		if(b->floor) { float t=py; py=-pz; pz=t; }
		else if(b->ry==1) { float t=px; px=pz; pz=-t; }
		else if(b->ry==2) { px=-px; pz=-pz; }
		else if(b->ry==3) { float t=px; px=-pz; pz=t; }
		struct boat_model_vertex* dst=&out[f*4+k];
		/* RenderBoat's (-1,-1,1) and ModelRenderer's 1/16 scale. */
		dst->x=-(px+b->px)/16.0f;
		dst->y=-(py+b->py)/16.0f;
		dst->z=(pz+b->pz)/16.0f;
		dst->u=(src==0||src==3 ? uv[f][2]/64.0f-0.0015625f
		                       : uv[f][0]/64.0f+0.0015625f);
		dst->v=(src<2 ? uv[f][1]/32.0f+0.003125f
		             : uv[f][3]/32.0f-0.003125f);
	}
	return 24;
}

void render_boat_pose(mat4 view, vec3 old_pos, vec3 pos,
	float old_yaw, float yaw, int shake_ticks, int damage, int rock_dir,
	float partial, mat4 out) {
	vec3 p;
	mat4 model;
	glm_vec3_lerp(old_pos, pos, partial, p);
	glm_translate_make(model, p);
	glm_rotate_y(model, GLM_PIf-(old_yaw+(yaw-old_yaw)*partial), model);
	float shake=(float)shake_ticks-partial;
	float dmg=(float)damage-partial;
	if(dmg<0.0f) dmg=0.0f;
	if(shake>0.0f)
		glm_rotate_x(model, glm_rad(mh_sin(shake)*shake*dmg/10.0f*rock_dir), model);
	glm_mat4_mul(view, model, out);
}

#include "../platform/gfx.h"
#include "../platform/texture.h"
#include <math.h>

void render_boat_model(mat4 view, uint8_t light) {
	bool textured=texture_boat.data!=NULL;
	/* One 24-vertex box on the fixed stack (1056 bytes); five bounded draws. */
	struct boat_model_vertex box[24];
	float xyz[72], uv[48];
	uint8_t rgba[96];
	float brightness=gfx_lookup_light(light);
	uint8_t c=(uint8_t)lroundf(glm_clamp(brightness,0.0f,1.0f)*255.0f);
	gfx_matrix_modelview(view);
	if(textured) gfx_bind_texture(&texture_boat);
	else gfx_texture(false); /* Neutral geometry when the pack lacks Beta art. */
	gfx_lighting(false); /* float quads use direct CLR0 on GX. */
	for(int b=0;b<5;b++) {
		render_boat_build_box(b, box);
		for(int i=0;i<24;i++) {
			xyz[i*3]=box[i].x; xyz[i*3+1]=box[i].y; xyz[i*3+2]=box[i].z;
			uv[i*2]=box[i].u; uv[i*2+1]=box[i].v;
			rgba[i*4]=textured?c:(uint8_t)(c*0.65f);
			rgba[i*4+1]=textured?c:(uint8_t)(c*0.48f);
			rgba[i*4+2]=textured?c:(uint8_t)(c*0.30f);
			rgba[i*4+3]=255;
		}
		gfx_draw_quads_flt(24, xyz, rgba, uv);
	}
	gfx_lighting(true);
	if(!textured) gfx_texture(true);
	gfx_matrix_modelview(view);
	gfx_bind_texture(&texture_terrain);
}
