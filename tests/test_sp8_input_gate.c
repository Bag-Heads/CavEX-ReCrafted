#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "game/game_state.h"
#include "entity/entity.h"
#include "block/blocks.h"
#include "game/autopilot.h"
#include "game/gui/screen.h"
#include "fixtures/sp8_input_notch.h"

static void drive_notch(struct entity* body, const char* phase) {
 printf("SP8 physics phase: %s\n",phase);
 bool escaped=false;
 float start_feet=body->pos[1]-1.62F;
 float max_drop=0.0F;
 for(unsigned tick=0;tick<180&&!escaped;tick++) {
  autopilot_tick();
  struct input_player_frame frame={.connected=true};
  const enum input_button buttons[]={IB_FORWARD,IB_BACKWARD,IB_LEFT,IB_RIGHT,IB_JUMP,IB_SNEAK};
  for(unsigned i=0;i<sizeof buttons/sizeof buttons[0];i++) {
   bool down=false;autopilot_force_button(buttons[i],&down);frame.down[buttons[i]]=down;
  }
  assert(!frame.down[IB_JUMP]);
  assert(!entity_local_player_walk_owned(body,&gstate.players[0],&frame));
  max_drop=fmaxf(max_drop,start_feet-(body->pos[1]-1.62F));
  escaped=body->on_ground&&body->pos[1]<71.0F
   &&(body->pos[0]>12.3F||body->pos[2]>167.3F||body->pos[2]<165.0F);
 }
 printf("SP8 ordinary physics: escaped=%d pos=(%.4f,%.4f,%.4f) brake=%d grounded=%d\n",
  escaped,(double)body->pos[0],(double)body->pos[1],(double)body->pos[2],
  gstate.autopilot.brake,body->on_ground);
 /* Beta 1.7.3-LTS server EntityLiving.fall421-425: ceil(distance-3),
  * attack only if positive. Entity.updateFallState508-515 counts downward
  * travel. This grounded, no-jump descent is at most three blocks. */
 printf("SP8 descent: maximum feet drop=%.6f; Beta damage ceil(drop-3)=%d (no jump)\n",
  (double)max_drop,(int)fmaxf(0.0F,ceilf(max_drop-3.0F)));
 assert(max_drop<=3.0F);
 assert(escaped&&"robot must leave the kept notch through ordinary physics");
}

static void kept_save_route(void) {
 blocks_init();
 memset(&gstate,0,sizeof gstate);
 world_create(&gstate.world);
 dict_entity_init(gstate.entities);
 static uint8_t ids[32768],meta[16384],light[16384],heights[256];
 for(unsigned i=0;i<sizeof sp8_notch/sizeof sp8_notch[0];i++) {
  const unsigned char* r=sp8_notch[i];
  for(unsigned y=r[2];y<=r[3];y++) {
   unsigned at=r[0]*2048+(r[1]%16)*128+y;
   ids[at]=r[4];meta[at/2]|=r[5]<<(4*(at%2));
  }
 }
 assert(world_build_full_section(&gstate.world,0,160,ids,meta,light,light,heights,heights,heights));
 struct entity body={0};
 entity_local_player(1,&body,&gstate.world);
 body.pos[0]=11.46953296661377F;body.pos[1]=72.62000274658203F;body.pos[2]=166.3128662109375F;
 glm_vec3_copy(body.pos,body.pos_old);
 body.on_ground=true;body.data.local_player.capture_input=true;
 gstate.players[0].local_player=&body;
 gstate.players[0].current_screen=&screen_ingame;
 gstate.autopilot.active=true;gstate.autopilot.mode=2;gstate.autopilot.tick=21;
 gstate.autopilot.terrain_safe=true;
 autopilot_keepup_reset(&gstate.autopilot.keepup,true);
 autopilot_tick();
 bool forward=false;
 assert(autopilot_force_button(IB_FORWARD,&forward));
 printf("SP8 kept notch: capture=%d tick=%d brake=%d target=%d forward=%d target=(%.1f,%.1f,%.1f)\n",
  body.data.local_player.capture_input,gstate.autopilot.tick,gstate.autopilot.brake,
  gstate.autopilot.route.has_target,forward,(double)gstate.autopilot.route.x,
  (double)gstate.autopilot.route.y,(double)gstate.autopilot.route.z);
 fflush(stdout);
 if(!forward) {
  fputs("FAIL real kept-save notch must offer the robot a checked exit\n",stderr);
  exit(1);
 }
 /* The fallback is grounded only and cannot admit a fractional >3 drop. */
 body.on_ground=false;
 memset(&gstate.autopilot.route,0,sizeof gstate.autopilot.route);
 autopilot_tick();
 assert(gstate.autopilot.brake&&!gstate.autopilot.route.has_target);
 body.on_ground=true;body.pos[1]+=0.125F;
 memset(&gstate.autopilot.route,0,sizeof gstate.autopilot.route);
 autopilot_tick();
 assert(gstate.autopilot.brake&&!gstate.autopilot.route.has_target);
 body.pos[1]-=0.125F;
 /* The script still requires a reversible one-block descent. */
 autopilot_script_walk(true,90);
 memset(&gstate.autopilot.route,0,sizeof gstate.autopilot.route);
 autopilot_tick();
 assert(gstate.autopilot.brake&&!gstate.autopilot.route.has_target);
 autopilot_script_walk(false,90);
 autopilot_tick();
 memset(&gstate.autopilot.route,0,sizeof gstate.autopilot.route);
 autopilot_tick();
 /* The extra checked descent must not authorize an exit through lava. */
 assert(world_get_block(&gstate.world,12,68,166).type==BLOCK_AIR);
 world_set_block(&gstate.world,12,68,166,(struct block_data){.type=BLOCK_LAVA_STILL},false);
 memset(&gstate.autopilot.route,0,sizeof gstate.autopilot.route);
 autopilot_tick();
 assert(gstate.autopilot.brake&&!gstate.autopilot.route.has_target);
 world_set_block(&gstate.world,12,68,166,(struct block_data){.type=BLOCK_AIR},false);
 /* The settled body overshoots the escape target into the next column. */
 world_set_block(&gstate.world,13,68,166,(struct block_data){.type=BLOCK_LAVA_STILL},false);
 memset(&gstate.autopilot.route,0,sizeof gstate.autopilot.route);
 autopilot_tick();
 printf("SP8 overshoot lava (13,68,166): brake=%d has_target=%d\n",
  gstate.autopilot.brake,gstate.autopilot.route.has_target);
 assert(gstate.autopilot.brake&&!gstate.autopilot.route.has_target);
 assert(gstate.autopilot.route.stuck_ticks==1);
 for(unsigned ticks=2;ticks<=5;ticks++) {
  autopilot_tick();
  assert(gstate.autopilot.brake&&!gstate.autopilot.route.has_target);
  assert(gstate.autopilot.route.stuck_ticks==ticks);
 }
 printf("SP8 no-exit lava: stuck_ticks=%u after five robot ticks\n",
  gstate.autopilot.route.stuck_ticks);
 world_set_block(&gstate.world,13,68,166,(struct block_data){.type=BLOCK_AIR},false);
 memset(&gstate.autopilot.route,0,sizeof gstate.autopilot.route);
 autopilot_tick();
 drive_notch(&body,"original exact kept pose");
 body.pos[0]=11.46953296661377F;body.pos[1]=72.62000274658203F;body.pos[2]=166.3128662109375F;
 glm_vec3_zero(body.vel);body.on_ground=true;
 memset(&gstate.autopilot.route,0,sizeof gstate.autopilot.route);
 autopilot_tick();
 /* Actual first post-drive autosave from candidate1 full-app replay.
  * Its rear edge is still supported by the high cell. Preserve the checked
  * destination selected above; this is a separate initial physics phase. */
 body.pos[0]=12.28115177154541F;body.pos[1]=72.62000274658203F;body.pos[2]=166.50003051757812F;
 glm_vec3_copy(body.pos,body.pos_old);
 autopilot_tick();
 printf("SP8 saved ledge phase: grounded=%d brake=%d target=(%.1f,%.1f,%.1f)\n",
  body.on_ground,gstate.autopilot.brake,(double)gstate.autopilot.route.x,
  (double)gstate.autopilot.route.y,(double)gstate.autopilot.route.z);
 assert(!gstate.autopilot.brake&&"real autosave ledge phase must cross the checked descent");
 drive_notch(&body,"autosaved rear ledge");
 world_unload_all(&gstate.world);
 memset(&gstate.autopilot.route,0,sizeof gstate.autopilot.route);
 autopilot_tick();
 assert(gstate.autopilot.brake&&!gstate.autopilot.route.has_target);
 assert(gstate.autopilot.route.stuck_ticks==0);
 for(unsigned tick=0;tick<5;tick++) {
  autopilot_tick();
  assert(gstate.autopilot.brake&&!gstate.autopilot.route.has_target);
  assert(gstate.autopilot.route.stuck_ticks==0);
 }
 puts("PASS missing terrain: stuck_ticks stays 0");
 puts("PASS checked exit preserves lava and missing-terrain refusal");
 dict_entity_clear(gstate.entities);
 world_destroy(&gstate.world);
}

static void ordinary_candidate_wins(void) {
 memset(&gstate,0,sizeof gstate);
 world_create(&gstate.world);dict_entity_init(gstate.entities);
 static uint8_t ids[32768],nibble[16384],heights[256];
 for(unsigned x=0;x<16;x++)for(unsigned z=0;z<16;z++) {
  unsigned top=(x==11&&z==7)?67:70;
  for(unsigned y=0;y<=top;y++)ids[x*2048+z*128+y]=BLOCK_STONE;
 }
 assert(world_build_full_section(&gstate.world,0,160,ids,nibble,nibble,nibble,heights,heights,heights));
 struct entity body={0};entity_local_player(1,&body,&gstate.world);
 body.pos[0]=11.5F;body.pos[1]=72.62F;body.pos[2]=166.5F;
 glm_vec3_copy(body.pos,body.pos_old);
 body.on_ground=true;body.data.local_player.capture_input=true;
 gstate.players[0].local_player=&body;gstate.players[0].current_screen=&screen_ingame;
 gstate.autopilot.active=true;gstate.autopilot.mode=2;gstate.autopilot.tick=21;
 gstate.autopilot.terrain_safe=true;
 autopilot_tick();
 assert(gstate.autopilot.route.has_target);
 assert(gstate.autopilot.route.y==71.0F);
 assert(gstate.autopilot.route.x==10.5F&&gstate.autopilot.route.z==167.5F);
 puts("PASS original candidate order: ordinary southwest beats new three-block south drop");
 /* A legacy two-block target from fractional feet must retain its original
  * grounded brake. The escape must be identified by its acquisition pass,
  * not by rounding the body's current distance above the landing. */
 world_set_block(&gstate.world,11,68,167,(struct block_data){.type=BLOCK_STONE},false);
 body.pos[1]=72.745F;
 memset(&gstate.autopilot.route,0,sizeof gstate.autopilot.route);
 autopilot_tick();
 assert(gstate.autopilot.route.has_target&&gstate.autopilot.route.y==69.0F);
 body.pos[2]=167.2F;
 autopilot_tick();
 assert(gstate.autopilot.brake);
 puts("PASS original fractional two-block grounded braking preserved");
 dict_entity_clear(gstate.entities);world_destroy(&gstate.world);
}

int main(void) {
 setvbuf(stdout,NULL,_IONBF,0);
 kept_save_route();
 ordinary_candidate_wins();
 return 0;
}
