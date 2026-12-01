#!/usr/bin/env python3
"""Synthetic Beta save-shape hunt; no personal saves, product edits or rig IO.

Contract S8: only this file, tests/test_save_sweep.py and CMake registration.
Run the real resident-chunk save/quit checkpoint, assert frozen outcomes and
compare Beta-kept item scalars. Build-generated C reuses OLDSAVES census/setup;
its fixed-fixture golden assertions are inapplicable to mutated fixtures.
Beta citations refer to McBetaCpp/srcorigjava (see BETA below).
"""
import argparse
import copy
import json
from pathlib import Path
import re
import subprocess
import sys
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
import oldsaves as old

n = old.n
BETA = {
    "items": "ItemStack.java:95-107; NBTTagCompound.java:113-142",
    "slots": "TileEntityChest.java:70-100; InventoryPlayer.java:239-290",
    "tiles": "TileEntity.java:48-93; ChunkLoader.java:165-175",
    "level": "WorldInfo.java:15-34,87-105; NBTTagCompound.java:135-153",
}

# No replacement engine functions. Include the existing test driver to reuse
# its actual region census, RPC consumer, assertions and static server storage.
DRIVER = r'''
#define main oldsaves_fixed_fixture_main
#include "test_oldsaves_native.c"
#undef main
#include "item/item_nbt.h"
#include "entity/entity_monster.h"
/* DUPCLASS quit_reload: the Beta-kept stack count of `id` held by the
 * player and by the world (item entities, chest-cart cargo, and for wool each
 * live unsheared sheep, whose death drops exactly one). An item taken from a
 * record the save could not write shows up as inv+world growing across a
 * "Quit anyway" + reload. */
static void dup_count(FILE* out, const char* tag, int id) {
    int inv = 0, world = 0;
    for(size_t i = 0; i < server.player.inventory.capacity; ++i)
        if(server.player.inventory.items[i].id == id)
            inv += server.player.inventory.items[i].count;
    dict_entity_it_t it; dict_entity_it(it, server.entities);
    while(!dict_entity_end_p(it)) {
        struct entity* e = dict_entity_ref(it)->value;
        dict_entity_next(it);
        if(!e) continue;
        if(e->type == ENTITY_ITEM && e->data.item.item.id == id)
            world += e->data.item.item.count;
        if(e->type == ENTITY_MINECART)
            for(size_t k = 0; k < MINECART_CHEST_SLOTS; k++)
                if(e->data.minecart.inventory[k].id == id)
                    world += e->data.minecart.inventory[k].count;
        if(id == BLOCK_WOOL && e->type == ENTITY_MONSTER
           && e->data.monster.id == MONSTER_SHEEP && e->health > 0
           && !e->data.monster.sheared)
            world += 1;
    }
    fprintf(out, "%s id=%d inv=%d world=%d\n", tag, id, inv, world);
}
static struct entity* first_entity(int type) {
    dict_entity_it_t it; dict_entity_it(it, server.entities);
    while(!dict_entity_end_p(it)) {
        struct entity* e = dict_entity_ref(it)->value;
        if(e && (int)e->type == type) return e;
        dict_entity_next(it);
    }
    return NULL;
}
/* Collect every item entity (the player's real on_collect), then the
 * engine's reap of collected items and dead mobs. */
static void collect_all(FILE* out) {
    bool again = true;
    while(again) {
        again = false;
        dict_entity_it_t it; dict_entity_it(it, server.entities);
        while(!dict_entity_end_p(it)) {
            struct entity* e = dict_entity_ref(it)->value;
            if(e && ((e->type == ENTITY_ITEM && server.player.inventory.logic->on_collect(
                          &server.player.inventory, &server.player, &e->data.item.item))
                     || (e->type == ENTITY_MONSTER && e->health <= 0))) {
                if(e->type == ENTITY_ITEM) fprintf(out, "COLLECT %d\n", (int)e->data.item.item.id);
                uint32_t id = e->id; free(e);
                dict_entity_erase(server.entities, id);
                again = true; break;
            }
            dict_entity_next(it);
        }
    }
}
/* C35 IMPPROJ: the first imported PrimedTnt/FallingSand/throwable. */
static struct entity* first_proj(void) {
    dict_entity_it_t it; dict_entity_it(it, server.entities);
    while(!dict_entity_end_p(it)) {
        struct entity* e = dict_entity_ref(it)->value;
        if(e && (e->type == ENTITY_PRIMED_TNT || e->type == ENTITY_FALLING_SAND
                 || e->type == ENTITY_SNOWBALL || e->type == ENTITY_EGG
                 || e->type == ENTITY_FIREBALL)) return e;
        dict_entity_next(it);
    }
    return NULL;
}
static void proj_dump(FILE* out, const char* tag) {
    struct entity* e = first_proj();
    if(!e) { fprintf(out, "%s none\n", tag); return; }
    bool sb = e->type == ENTITY_SNOWBALL;
    fprintf(out, "%s type=%d fuse=%d tile=%d ig=%d shake=%d y=%.2f\n", tag, (int)e->type,
        e->type == ENTITY_PRIMED_TNT ? e->data.primed_tnt.fuse : 0,
        e->type == ENTITY_FALLING_SAND ? (int)e->data.falling_sand.block_id : 0,
        sb ? (int)e->data.egg.in_ground : 0, sb ? (int)e->data.egg.shake : 0,
        (double)e->pos[1]);
}
int main(int argc, char** argv) {
    REQUIRE(argc == 5 || argc == 6);
    /* DUPCLASS: "<action>+quit_reload" runs <action>, then Save and quit;
     * a refused save is answered "Quit anyway" through the real
     * SRPC_UNLOAD_WORLD payload, and the world is loaded again. */
    char act[64];
    snprintf(act, sizeof act, "%s", argv[4]);
    char* plus = strstr(act, "+quit_reload");
    bool quit_reload = plus != NULL;
    if(plus) *plus = '\0';
    FILE* out = fopen(argv[3], "w"); REQUIRE(out);
    blocks_init(); items_init();
    census(argv[1], argv[2], out); fflush(out);
    string_t root; string_init_set_str(root, argv[1]);
    REQUIRE(clin_init() && svin_init());
    static struct thread consumer;
    REQUIRE(thread_create(&consumer, drain, NULL, 64));
    server_local_test_create_without_thread(&server,
        false, false, false, false, false, false, false);
    server.paused = true;
    if(argc == 6) {
        /* SAVE-C r2: play another world first on this same server instance. */
        string_t prior; string_init_set_str(prior, argv[5]);
        REQUIRE(server_local_load_world_impl(&server, prior));
        server_local_test_finish_load_inventory(&server);
        server.world_switch_phase = SERVER_WORLD_SWITCH_IDLE;
        server.player.finished_loading = true;
        REQUIRE(server_local_unload_world_impl(&server, true));
        string_clear(prior);
        fprintf(out,"PRIOR world loaded and saved\n");
    }
    REQUIRE(server_local_load_world_impl(&server, root));
    server_local_test_finish_load_inventory(&server);
    server.world_switch_phase = SERVER_WORLD_SWITCH_IDLE;
    server.player.finished_loading = true;
    struct server_world* w = server_local_world_of(&server, &server.player);
    struct server_chunk* sc = NULL;
    REQUIRE(w);
    if(!server_world_is_chunk_loaded(w, 0, 0))
        REQUIRE(server_world_load_chunk(w, 0, 0, &sc));
    else sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(0, 0));
    REQUIRE(sc);
    /* DS3 edit mode: force an actual region rewrite, with zero gameplay ticks. */
    sc->ids[(12 << 11) | (12 << 7) | 65] = BLOCK_BRICKS;
    sc->modified = true;
    if(quit_reload) { dup_count(out, "DUP0", BLOCK_WOOL); dup_count(out, "DUP0", 264); }
    if(!strcmp(act, "mob_attack")) {
        /* DUPCLASS: kill the imported mob with one real attack RPC (health
         * set to 1 first: the hurt-resistance window would absorb a second
         * hit with no tick between), then collect its drops. */
        struct entity* m = first_entity(ENTITY_MONSTER);
        if(!m) { fprintf(out,"NOTARGET\n"); goto acted; }
        m->health = 1;
        server.player.x = m->pos[0] + 1.5;
        server.player.y = m->pos[1] + 1.62;
        server.player.z = m->pos[2];
        struct server_rpc hit = {.type = SRPC_ENTITY_ATTACK,
            .payload.entity_attack.entity_id = m->id};
        server_local_test_process_rpc(&server, &hit);
        fprintf(out,"MOBHIT health=%d\n", (int)m->health);
        /* EntityLiving.onDeath -> dropFewItems: the engine's own death edge
         * (the paused test server runs no entity tick), then collect. */
        if(m->health <= 0) {
            vec3 here = {m->pos[0], m->pos[1], m->pos[2]};
            entity_monster_begin_death(m, &server, here);
        }
        collect_all(out);
    }
    if(!strcmp(act, "mob_land")) {
        /* C40 r2: the imported mob's own server ticks until it lands; Beta
         * EntityLiving.fall(fallDistance) on the landing tick deals
         * (int)Math.ceil(f - 3) (EntityLiving.java:433-439). */
        struct entity* m = first_entity(ENTITY_MONSTER);
        if(!m) { fprintf(out,"NOTARGET\n"); goto acted; }
        for(int cx = -2; cx <= 2; cx++)
            for(int cz = -2; cz <= 2; cz++) {
                struct server_chunk* ac = NULL;
                if(!server_world_is_chunk_loaded(w, cx, cz))
                    REQUIRE(server_world_load_chunk(w, cx, cz, &ac));
            }
        uint32_t mid = m->id;
        int h0 = m->health;
        for(int t = 1; t <= 40; t++) {
            float before = m->data.monster.fall_distance;
            server_local_test_tick_entities(&server);
            struct entity** pp = dict_entity_get(server.entities, mid);
            if(!pp || !*pp) { fprintf(out,"LANDGONE t=%d\n", t); break; }
            m = *pp;
            if(m->on_ground || m->health != h0) {
                fprintf(out,"LAND t=%d fall=%.9g health=%d\n", t, (double)before, (int)m->health);
                break;
            }
        }
    }
    if(!strcmp(act, "proj_hit")) {
        /* C35 r3 (R33 P1): the imported snowball's own server updates until
         * it hits the idle zombie below it; Beta passes its null thrower to
         * attackEntityFrom (EntitySnowball.java:197): hurt, but no knockback
         * source (EntityLiving.java:318-332) and no new target
         * (EntityMob.java:55-67). */
        struct entity* p = first_proj();
        struct entity* m = first_entity(ENTITY_MONSTER);
        if(!p || !m) { fprintf(out,"NOTARGET\n"); goto acted; }
        double mx = m->data.monster.motion_d.motion[0];
        double mz = m->data.monster.motion_d.motion[2];
        uint32_t pid = p->id;
        int t = 1;
        for(; t <= 20; t++)
            if(p->tick_server(p, &server)) break;
        fprintf(out,"HIT at=%d hurt=%d dmx=%.4f dmz=%.4f aggro=%d\n", t,
            (int)m->data.monster.hurt_time,
            m->data.monster.motion_d.motion[0] - mx,
            m->data.monster.motion_d.motion[2] - mz,
            (int)m->data.monster.aggro_time);
        if(t <= 20) { free(p); dict_entity_erase(server.entities, pid); }
    }
    if(!strcmp(act, "proj_tick") || !strcmp(act, "proj_tick_long")) {
        int limit = !strcmp(act, "proj_tick_long") ? 1300 : 40;
        /* C35 IMPPROJ: up to 40 real server entity ticks of the imported
         * entity (EntityTNTPrimed/EntityFallingSand/EntitySnowball.onUpdate),
         * then the engine's reap; report when it went and what it left. */
        struct entity* p = first_proj();
        proj_dump(out, "PROJ0");
        if(!p) { fprintf(out,"NOTARGET\n"); goto acted; }
        /* Beta updates an entity only while every chunk within 32 blocks
         * exists (World.updateEntityWithOptionalForce); load them. */
        for(int cx = -2; cx <= 2; cx++)
            for(int cz = -2; cz <= 2; cz++) {
                struct server_chunk* ac = NULL;
                if(!server_world_is_chunk_loaded(w, cx, cz))
                    REQUIRE(server_world_load_chunk(w, cx, cz, &ac));
            }
        uint32_t pid = p->id;
        int gone = 0;
        float last[3] = {p->pos[0], p->pos[1], p->pos[2]};
        for(int t = 1; t <= limit && !gone; t++) {
            server_local_test_tick_entities(&server);
            struct entity** pp = dict_entity_get(server.entities, pid);
            if(!pp || !*pp || (*pp)->delay_destroy == 0) gone = t;
            else memcpy(last, (*pp)->pos, sizeof(last));
        }
        bool reaped = true;
        while(reaped) {
            reaped = false;
            dict_entity_it_t it; dict_entity_it(it, server.entities);
            while(!dict_entity_end_p(it)) {
                struct entity* e = dict_entity_ref(it)->value;
                if(e && e->delay_destroy == 0) {
                    uint32_t id = e->id; free(e);
                    dict_entity_erase(server.entities, id);
                    reaped = true; break;
                }
                dict_entity_next(it);
            }
        }
        int drops = 0;
        dict_entity_it_t it; dict_entity_it(it, server.entities);
        while(!dict_entity_end_p(it)) {
            struct entity* e = dict_entity_ref(it)->value;
            if(e && e->type == ENTITY_ITEM) drops++;
            dict_entity_next(it);
        }
        struct block_data land = {0};
        server_world_get_block(w, (w_coord_t)floorf(last[0]),
            (w_coord_t)floorf(last[1]), (w_coord_t)floorf(last[2]), &land);
        fprintf(out,"PROJGONE at=%d drops=%d land=%d\n", gone, drops, (int)land.type);
        proj_dump(out, "PROJ1");
    }
    if(!strcmp(act, "cart_push")) {
        /* DUPCLASS: the external displacement a piston applies to a cart
         * (redstone_piston_server.c pmove_push_entity_candidate: position
         * from the pushed box, then membership refresh), one block +X. */
        struct entity* c = first_entity(ENTITY_MINECART);
        if(!c) { fprintf(out,"NOTARGET\n"); goto acted; }
        c->pos[0] += 1.0f;
        server_local_refresh_entity_membership(&server, c);
        fprintf(out,"PUSHED %.2f\n", (double)c->pos[0]);
    }
    if(!strcmp(act, "player_click")) {
        set_inv_slot_t changes; set_inv_slot_init(changes);
        bool accepted = inventory_action(&server.player.inventory,
            &server.player, INVENTORY_SLOT_HOTBAR, false, changes);
        if(accepted) REQUIRE(inventory_action(&server.player.inventory,
            &server.player, INVENTORY_SLOT_HOTBAR + 1, false, changes));
        fprintf(out,"CLICK %d\n",accepted ? 1 : 0);
        set_inv_slot_clear(changes);
    }
    if(!strcmp(act, "player_move")) {
        size_t a = INVENTORY_SLOT_HOTBAR, b = a + 1;
        struct item_data t = server.player.inventory.items[a];
        server.player.inventory.items[a] = server.player.inventory.items[b];
        server.player.inventory.items[b] = t;
    }
    if(!strcmp(act, "player_rewrite"))
        server.player.inventory.items[INVENTORY_SLOT_HOTBAR + 1] =
            (struct item_data){.id=4,.count=1};
    if(!strcmp(act, "item_pickup")) {
        /* SAVE-C r2: the player's real EntityItem pickup (on_collect), then
         * the engine's reap (erase from the entity dict). */
        dict_entity_it_t it; dict_entity_it(it, server.entities);
        struct entity* item = NULL;
        while(!dict_entity_end_p(it)) {
            struct entity* e = dict_entity_ref(it)->value;
            if(e && e->type == ENTITY_ITEM) { item = e; break; }
            dict_entity_next(it);
        }
        if(!item) { fprintf(out,"NOTARGET\n"); goto acted; }
        struct inventory* inv = &server.player.inventory;
        bool got = inv->logic->on_collect(inv, &server.player, &item->data.item.item);
        fprintf(out,"PICKUP %d\n", got ? 1 : 0);
        if(got) {
            uint32_t id = item->id;
            free(item);
            dict_entity_erase(server.entities, id);
        }
    }
    if(!strcmp(act, "cart_open")) {
        /* SAVE-C r3: the real chest-cart window gate (find_cart). */
        dict_entity_it_t it; dict_entity_it(it, server.entities);
        struct entity* cart = NULL;
        while(!dict_entity_end_p(it)) {
            struct entity* e = dict_entity_ref(it)->value;
            if(e && e->type == ENTITY_MINECART) { cart = e; break; }
            dict_entity_next(it);
        }
        if(!cart) { fprintf(out,"NOTARGET\n"); goto acted; }
        bool opened = server_local_open_entity_inventory_for(&server, &server.player,
            &inventory_logic_minecart_chest, CHEST_SIZE, cart->id,
            WINDOWC_MINECART_CHEST, WINDOW_TYPE_CHEST);
        fprintf(out,"CARTOPEN %d\n", opened ? 1 : 0);
    }
    if(!strcmp(act, "entity_attack") || !strcmp(act, "entity_explode")) {
        /* SAVE-C r4: break a cart/boat/painting through the real attack RPC
         * (6 fist hits) or a real explosion + one entity tick; then the
         * engine's reap of dead entities (dict erase). */
        dict_entity_it_t it; dict_entity_it(it, server.entities);
        struct entity* t = NULL;
        while(!dict_entity_end_p(it)) {
            struct entity* e = dict_entity_ref(it)->value;
            if(e && (e->type == ENTITY_MINECART || e->type == ENTITY_BOAT
                     || e->type == ENTITY_PAINTING)) { t = e; break; }
            dict_entity_next(it);
        }
        if(!t) { fprintf(out,"NOTARGET\n"); goto acted; }
        uint32_t tid = t->id;
        if(!strcmp(act, "entity_attack")) {
            server.player.x = t->pos[0] + 1.5;
            server.player.y = t->pos[1] + 1.62;
            server.player.z = t->pos[2];
            for(int k = 0; k < 6; k++) {
                struct server_rpc hit = {.type = SRPC_ENTITY_ATTACK,
                    .payload.entity_attack.entity_id = tid};
                server_local_test_process_rpc(&server, &hit);
            }
        } else {
            struct server_world* tw = server_local_entity_world(&server, t);
            REQUIRE(tw);
            server_world_explode(tw, (vec3){t->pos[0], t->pos[1], t->pos[2]}, 2.0f);
            server_local_test_tick_entities(&server);
        }
        bool reaped = true;
        while(reaped) {
            reaped = false;
            dict_entity_it(it, server.entities);
            while(!dict_entity_end_p(it)) {
                struct entity* e = dict_entity_ref(it)->value;
                if(e && e->delay_destroy == 0) {
                    uint32_t id = e->id; free(e);
                    dict_entity_erase(server.entities, id);
                    reaped = true; break;
                }
                dict_entity_next(it);
            }
        }
        int drops = 0, alive = 0;
        dict_entity_it(it, server.entities);
        while(!dict_entity_end_p(it)) {
            struct entity* e = dict_entity_ref(it)->value;
            if(e && e->type == ENTITY_ITEM) drops++;
            if(e && e->id == tid) alive = 1;
            dict_entity_next(it);
        }
        fprintf(out,"BREAK alive=%d drops=%d\n", alive, drops);
        if(quit_reload) collect_all(out);
    }
    if(!strcmp(act, "te_explode") || !strcmp(act, "te_dig")) {
        /* C33 BOOMCHEST: destroy the imported container at (4,65,4) through a
         * real TNT-power blast (Explosion.doExplosionB -> onBlockRemoval) or
         * the real finished-dig RPC; then list every item entity it left. */
        struct block_data before = {0}, after = {0};
        REQUIRE(server_world_get_block(w, 4, 65, 4, &before));
        if(!strcmp(act, "te_explode")) {
            server_world_explode(w, (vec3){4.5f, 65.5f, 4.5f}, 4.0f);
        } else {
            struct server_rpc dig = {.type = SRPC_BLOCK_DIG,
                .payload.block_dig = {.finished = true, .x = 4, .y = 65,
                    .z = 4, .side = SIDE_TOP}};
            server_local_test_process_rpc(&server, &dig);
        }
        REQUIRE(server_world_get_block(w, 4, 65, 4, &after));
        fprintf(out,"TEGONE %d %d\n", (int)before.type, (int)after.type);
        dict_entity_it_t it; dict_entity_it(it, server.entities);
        while(!dict_entity_end_p(it)) {
            struct entity* e = dict_entity_ref(it)->value;
            if(e && e->type == ENTITY_ITEM)
                fprintf(out,"DROP %d %d %d %u\n", (int)e->data.item.item.id,
                    (int)e->data.item.item.count, (int)e->data.item.item.durability,
                    (unsigned)e->data.item.item.nbt_record);
            dict_entity_next(it);
        }
    }
    if(!strcmp(act, "chest_move")) {
        REQUIRE(server.te_rows[TE_KIND_CHEST] > 0);
        struct item_data t = server.chest_items[0][0];
        server.chest_items[0][0] = server.chest_items[0][1];
        server.chest_items[0][1] = t;
    }
acted:
    player_dump(out, "P", &server.player);
    for(size_t i=0; i<server.player.inventory.capacity; ++i)
        if(server.player.inventory.items[i].nbt_record)
            fprintf(out,"HANDLE player %zu %u\n",i,
                (unsigned)server.player.inventory.items[i].nbt_record);
    fflush(out);
    bool ok = server_local_unload_world_impl(&server, true);
    fprintf(out,"DETAIL inventory_write_refused %d\n",
        server.level.inventory_write_refused ? 1 : 0);
    fprintf(out,"DETAIL region_stage %s sub %u\n",
        region_save_failure_stage_name(region_save_failure_stage()),
        (unsigned)region_save_failure_sub());
    fprintf(out,"CHECKPOINT %s\n",ok ? "OK" : "REFUSE");
    if(quit_reload) {
        if(!ok) {
            struct server_world* uw = &server.world;
            fprintf(out,"UNSAVED count=%u x=%d z=%d\n", (unsigned)uw->ckpt_unsaved_count,
                (int)uw->ckpt_unsaved_x, (int)uw->ckpt_unsaved_z);
            struct server_rpc quit = {.type = SRPC_UNLOAD_WORLD,
                .payload.unload_world = {.accept_unsaved = true,
                    .chunk_x = uw->ckpt_unsaved_x, .chunk_z = uw->ckpt_unsaved_z,
                    .count = uw->ckpt_unsaved_count}};
            server_local_test_process_rpc(&server, &quit);
            fprintf(out,"QUIT_ANYWAY %s\n", server.player.has_pos ? "refused" : "released");
        }
        if(!server.player.has_pos) {
            REQUIRE(server_local_load_world_impl(&server, root));
            server_local_test_finish_load_inventory(&server);
            server.world_switch_phase = SERVER_WORLD_SWITCH_IDLE;
            server.player.finished_loading = true;
            struct server_world* rw = server_local_world_of(&server, &server.player);
            REQUIRE(rw);
            if(!server_world_is_chunk_loaded(rw, 0, 0))
                REQUIRE(server_world_load_chunk(rw, 0, 0, &sc));
            dup_count(out, "DUP", BLOCK_WOOL); dup_count(out, "DUP", 264);
            struct entity* c = first_entity(ENTITY_MINECART);
            if(c) fprintf(out,"CARTPOS %.2f\n", (double)c->pos[0]);
            proj_dump(out, "PROJ2");
        }
    }
    REQUIRE(fclose(out) == 0);
    string_clear(root);
    return ok ? 0 : 20;
}
'''


def remove(comp, key):
    comp.value[:] = [(k, v) for k, v in comp.value if k != key]


def tile(kind, block, **fields):
    return block, n.Compound([("id", n.String(kind)), ("x", n.Int(4)),
                              ("y", n.Int(65)), ("z", n.Int(4)),
                              *fields.items()])


def entity(kind="Item"):
    fields = [("id", n.String(kind)),
              ("Pos", n.List(n.TAG_DOUBLE, map(n.Double, (4.5, 66, 4.5)))),
              ("Motion", n.List(n.TAG_DOUBLE, map(n.Double, (0, 0, 0)))),
              ("Rotation", n.List(n.TAG_FLOAT, map(n.Float, (0, 0)))),
              ("FallDistance", n.Float(0)), ("Fire", n.Short(-1)),
              ("Air", n.Short(300)), ("OnGround", n.Byte(1))]
    if kind == "Item":
        fields += [("Health", n.Short(5)), ("Age", n.Short(0)),
                   ("Item", n.item_tag(0, 264, 13))]
        remove(fields[-1][1], "Slot")
    elif kind in ("Sheep", "PigZombie", "Slime", "Ghast"):
        # EntityLiving.writeEntityToNBT (Health/HurtTime/DeathTime/AttackTime)
        # + the class's own keys: EntitySheep.java:59-64 Sheared/Color,
        # EntityPigZombie.java:43-47 Anger, EntitySlime.java:48-52 Size.
        fields += [("Health", n.Short(8)), ("HurtTime", n.Short(0)),
                   ("DeathTime", n.Short(0)), ("AttackTime", n.Short(0))]
        fields += {"Sheep": [("Sheared", n.Byte(0)), ("Color", n.Byte(0))],
                   "PigZombie": [("Anger", n.Short(0))],
                   "Slime": [("Size", n.Int(0))], "Ghast": []}[kind]
    else:
        fields += [("Type", n.Int(1)), ("Items", n.List(
            n.TAG_COMPOUND, [n.item_tag(0, 264, 13)]))]
    return n.Compound(fields)


def proj_entity(kind, shape):
    """C35: an exact Beta record (Entity.writeToNBT, Entity.java:825-841, plus
    the class's own writeEntityToNBT keys)."""
    pos, motion = {"PrimedTnt": ((8.5, 120.0, 8.5), (0, 0, 0)),
                   "FallingSand": ((12.5, 70.5, 12.5), (0, 0, 0))}.get(
        kind, ((8.5, 75.0, 8.5), (0, -1.0, 0)))
    fields = [("id", n.String(kind)),
              ("Pos", n.List(n.TAG_DOUBLE, map(n.Double, pos))),
              ("Motion", n.List(n.TAG_DOUBLE, map(n.Double, motion))),
              ("Rotation", n.List(n.TAG_FLOAT, map(n.Float, (0, 0)))),
              ("FallDistance", n.Float(0)), ("Fire", n.Short(-1)),
              ("Air", n.Short(300)), ("OnGround", n.Byte(0))]
    if kind == "PrimedTnt":  # EntityTNTPrimed.java:89-92
        fields.append(("Fuse", n.Byte(int(shape[4:]))))
    elif kind == "FallingSand":  # EntityFallingSand.java:94-97
        fields.append(("Tile", n.Byte(int(shape[4:]))))
    else:  # EntitySnowball.java:236-244 (EntityEgg/EntityFireball the same)
        # Stuck in the fixture chest at (4,65,4) (id 54); the mismatch
        # variant names stone, so Beta unsticks it (EntitySnowball.java:128-139).
        stuck = shape.startswith("inGround")
        fields += [("xTile", n.Short(4 if stuck else -1)), ("yTile", n.Short(65 if stuck else -1)),
                   ("zTile", n.Short(4 if stuck else -1)),
                   ("inTile", n.Byte(1 if shape == "inGround_mismatch" else 54 if stuck else 0)),
                   ("shake", n.Byte(5 if shape == "shake" else 0)), ("inGround", n.Byte(1 if stuck else 0))]
    return n.Compound(fields)


def ordered(tag):
    """Exact shape (key order, duplicates, types) for a verbatim check."""
    if tag.type == n.TAG_COMPOUND:
        return tag.type, [(k, ordered(v)) for k, v in tag.value]
    if tag.type == n.TAG_LIST:
        return tag.type, tag.elem, [ordered(t) for t in tag.value]
    return tag.type, tag.value


def variants():
    """One mutation per independently copied known-good synthetic world."""
    rows = [dict(name="baseline", context="chest", shape="normal", action="save"),
            dict(name="native_baseline", context="chest", shape="normal", action="save", native_origin=True),
            dict(name="native_prsave_tag", context="chest", shape="display", action="save", native_origin=True)]
    shapes = ["ench", "display", "bukkit", "reordered", "count0", "count65", "count_negative",
              "damage_negative", "damage_int", "id0", "id125", "id400", "id2263",
              "duplicate_slot", "slot36", "slot_negative", "missing_id",
              "missing_Count", "missing_Damage", "empty_end"]
    for context in ("chest", "furnace", "dispenser", "player", "armor", "item", "minecart"):
        for shape in shapes:
            if context == "item" and shape in ("duplicate_slot", "slot36", "slot_negative", "empty_end"):
                continue
            rows.append(dict(name=f"{context}/{shape}", context=context,
                             shape=shape, action="save"))
        if context in ("player", "chest"):
            for shape in ("normal", "display", "count0", "duplicate_slot", "missing_id",
                          "missing_Count", "missing_Damage", "damage_int", "id0"):
                rows.append(dict(name=f"{context}/{shape}/forced_move", context=context,
                                 shape=shape, action=context + "_move"))
                if context == "player":
                    rows.append(dict(name=f"{context}/{shape}/click", context=context,
                                     shape=shape, action="player_click"))
    for slot in (100, 101, 102, 103, 104, -1):
        rows.append(dict(name=f"player/slot{slot}", context="player",
                         shape=f"slot{slot}", action="save"))
    for shape in ("all27", "outside_x", "outside_y", "outside_z", "duplicate_owner",
                  "sign_empty", "sign_long", "sign_unicode", "spawner_unknown",
                  "spawner_missing_delay", "furnace_burn_int", "furnace_cook_int",
                  "piston", "note", "record"):
        rows.append(dict(name=shape, context="special", shape=shape, action="save"))
    for context in ("tile", "entity", "level"):
        for key in ("Bukkit.test", "WorldUUIDMost", "WorldUUIDLeast", "UUIDMost", "UUIDLeast", "Dimension", "MCEdit"):
            rows.append(dict(name=f"{context}/extra_{key}", context=context,
                             shape=key, action="save"))
    for key in ("SizeOnDisk", "LastPlayed", "rainTime", "thunderTime", "raining",
                "thundering", "LevelName", "version", "RandomSeed", "Time"):
        rows.append(dict(name=f"level/missing_{key}", context="level_missing",
                         shape=key, action="save"))
    # SAVE-C r2 (R25): a missing field must read Beta's 0 even after another
    # world with non-zero values was played on the same server instance.
    for key in ("Time", "rainTime", "thunderTime"):
        rows.append(dict(name=f"level/missing_{key}/after_world", context="level_missing",
                         shape=key, action="save", prior_world=True))
    # C40 (BetaFat): an SMP server world has no Data.Player. Beta builds a fresh
    # EntityPlayer (empty InventoryPlayer, health 20, at the world spawn x+0.5,
    # z+0.5; EntityPlayer.java:24-46) and reads no tag (World.java:236-241), so
    # nothing of the world played before on this server may carry over.
    rows.append(dict(name="level/missing_Player/after_world", context="level_missing",
                     shape="Player", action="save", prior_world=True))
    # SAVE-C r2 (R25): an item entity with a duplicate scalar tag stays pinned;
    # the pickup is refused, so it can never be both picked up and kept.
    rows.append(dict(name="item/duplicate_count/pickup", context="item",
                     shape="duplicate_count", action="item_pickup"))
    # SAVE-C r3: a repeated OUTER key on an EntityItem; and the chest-cart
    # window gate for an owned and an unowned (duplicate Slot) cargo record.
    for key in ("Age", "Health", "Item"):
        rows.append(dict(name=f"item_outer/duplicate_{key}/pickup", context="item_outer",
                         shape=key, action="item_pickup"))
    for shape in ("normal", "duplicate_slot"):
        rows.append(dict(name=f"minecart/{shape}/cart_open", context="minecart",
                         shape=shape, action="cart_open"))
    # SAVE-C r4 rows, DUPCLASS meaning: an imported cart/boat/painting with a
    # repeated OnGround key is never inert any more. Commit 1: it is not
    # admitted (opaque, kept verbatim); commit 2: Beta's last-key-wins makes
    # it owned and it breaks like the owned control.
    for kind in ("Minecart", "Boat", "Painting"):
        for owned in (False, True):
            rows.append(dict(name=f"inert/{kind}/{'owned' if owned else 'unowned'}/attack",
                             context="inert", shape=kind, owned=owned, action="entity_attack"))
    for owned in (False, True):
        rows.append(dict(name=f"inert/Minecart/{'owned' if owned else 'unowned'}/explode",
                         context="inert", shape="Minecart", owned=owned, action="entity_explode"))
    # DUPCLASS 2/2: a painting whose Motive names no EnumArt title loads as
    # Kebab (EntityPainting.java:255-270) and breaks like any painting.
    rows.append(dict(name="inert/Painting/unknown_motive/attack", context="inert",
                     shape="Painting", owned=True, motive="NoSuchArt", action="entity_attack"))
    # C33 BOOMCHEST: an IMPORTED container destroyed by a TNT-power blast or a
    # finished dig must drop its readable contents once, lose its record and
    # let the chunk save (BlockChest/BlockFurnace/BlockDispenser.onBlockRemoval;
    # Explosion.doExplosionB). Plain, tagged (template) and pinned slots.
    for context in ("chest", "furnace", "dispenser"):
        for shape in ("normal", "display", "ench", "damage_int", "id0", "duplicate_slot"):
            for how in ("explode", "dig"):
                rows.append(dict(name=f"boom/{context}/{shape}/{how}", context=context,
                                 shape=shape, action="te_" + how))
    # R28: a REAL Stone x1 dmg 0 whose record is too long for the template
    # pool (valid extra NBT > 256 B) is pinned but is an item: Beta reads its
    # id/Count/Damage and onBlockRemoval drops it (BlockChest.java:192-227).
    for how in ("explode", "dig"):
        rows.append(dict(name=f"boom/chest/stone_big_nbt/{how}", context="chest",
                         shape="stone_big_nbt", action="te_" + how))
    # Native-origin controls (CaveWii-written chunk, incl. a kept template).
    for shape in ("normal", "display"):
        rows.append(dict(name=f"boom/native_chest/{shape}/dig", context="chest",
                         shape=shape, action="te_dig", native_origin=True))
    for y in (-1, 128, 4096):
        rows.append(dict(name=f"level/SpawnY{y}", context="spawn", shape=y, action="save"))
    # DUPCLASS (FABLE-DUPCLASS-1111): take the item, Save and quit, answer
    # "Quit anyway" to any refusal, reload, and count the stack in inventory
    # + world. A record the save cannot write must never both hand out its
    # item and come back. Unwritable shapes (repeated key, unpaired CaveWii*
    # key, duplicate cargo Slot) next to owned controls.
    for shape in ("normal", "duplicate_OnGround"):
        rows.append(dict(name=f"mob/Sheep/{shape}/attack+quit_reload", context="mob",
                         shape=shape, kind="Sheep", action="mob_attack+quit_reload"))
    # Beta's other living mobs now carry an ownership certificate (an
    # imported Nether PigZombie/Ghast or a Slime is live and saves).
    for kind in ("PigZombie", "Slime", "Ghast"):
        rows.append(dict(name=f"mob/{kind}/normal/attack+quit_reload", context="mob",
                         shape="normal", kind=kind, action="mob_attack+quit_reload"))
    # C40 r2 (Sol R35): an imported PigZombie with a large Beta FallDistance
    # lands on the ground: EntityLiving.fall deals int ceil(f - 3)
    # (EntityLiving.java:433-439) through attackEntityFrom(int) (:357), so a
    # healthy one dies; never a narrowed 16-bit damage. fall10 is the control.
    for fall in ("10", "65539", "2147483520"):
        rows.append(dict(name=f"mob/PigZombie/fall{fall}/land", context="mob",
                         shape=f"fall{fall}", kind="PigZombie", action="mob_land"))
    for shape in ("normal", "duplicate_count", "cavewii_foo"):
        rows.append(dict(name=f"item/{shape}/pickup+quit_reload", context="item",
                         shape=shape, action="item_pickup+quit_reload"))
    for shape in ("normal", "duplicate_slot", "duplicate_count"):
        for how, action in (("attack", "entity_attack"), ("push", "cart_push")):
            rows.append(dict(name=f"cart/{shape}/{how}+quit_reload", context="minecart",
                             shape=shape, action=action + "+quit_reload"))
    # C35 IMPPROJ: Beta-loaded PrimedTnt / FallingSand / Snowball rows are
    # live, tick like Beta and save Beta-shaped; odd values Beta accepts
    # included (Fuse 0/-5: EntityTNTPrimed.java:67,96). Egg and Fireball
    # are not in Beta's EntityList (EntityList.java:130-153), so Beta skips
    # them: they stay not loaded and kept verbatim, as do the shapes CaveWii's
    # runtime cannot hold yet (a carried block with its own placement rule, e.g.
    # a torch, BlockTorch.canPlaceBlockAt).
    for kind, shape in (("PrimedTnt", "fuse3"), ("PrimedTnt", "fuse0"), ("PrimedTnt", "fuse80"),
                        ("PrimedTnt", "fuse-5"), ("PrimedTnt", "fuse127"),
                        ("FallingSand", "tile12"), ("FallingSand", "tile13"),
                        ("FallingSand", "tile0"), ("FallingSand", "tile1"),
                        ("FallingSand", "tile50"), ("Snowball", "normal"),
                        ("Snowball", "inGround"), ("Snowball", "inGround_mismatch"),
                        ("Snowball", "shake"), ("Snowball", "inGround_1200"),
                        ("Snowball", "hit_mob"), ("Egg", "normal"),
                        ("Fireball", "normal")):
        # r3 (R33): inGround_1200 runs 1300 ticks (the ground-expiry boundary,
        # EntitySnowball.java:141-144); hit_mob throws it at an idle zombie.
        action = {"inGround_1200": "proj_tick_long", "hit_mob": "proj_hit"}.get(shape, "proj_tick")
        rows.append(dict(name=f"proj/{kind}/{shape}/tick+quit_reload", context="proj",
                         kind=kind, shape=shape, action=action + "+quit_reload"))
    return rows


def mutate_item(items, shape, armor=False, slotted=True):
    item = items.value[0]
    if armor:
        old.put(item, "Slot", n.Byte(100))
        old.put(item, "id", n.Short(313))
    if shape == "normal":
        return
    if shape == "reordered":
        item.value.reverse()
    elif shape in ("ench", "display", "bukkit"):
        extra = {"ench": ("ench", n.List(n.TAG_COMPOUND, [n.Compound([
                     ("id", n.Short(16)), ("lvl", n.Short(5))])])),
                 "display": ("tag", n.Compound([("display", n.Compound([
                     ("Name", n.String("Renamed")), ("Lore", n.List(n.TAG_STRING,
                         [n.String("A remembered tool")]))]))])),
                 "bukkit": ("Bukkit.test", n.String("plugin item"))}[shape]
        old.put(item, *extra)
    elif shape == "stone_big_nbt":
        old.put(item, "id", n.Short(1))
        old.put(item, "Count", n.Byte(1))
        old.put(item, "Damage", n.Short(0))
        old.put(item, "Bukkit.big", n.String("x" * 300))
    elif shape == "duplicate_count":
        item.value.append(("Count", copy.deepcopy(n.child(item, "Count"))))
    elif shape == "duplicate_slot":
        other = copy.deepcopy(item)
        old.put(other, "Count", n.Byte(7))
        items.value.append(other)
    elif shape == "empty_end":
        items.value.clear()
        items.elem = n.TAG_END
    elif shape.startswith("missing_"):
        remove(item, shape[8:])
    elif shape.startswith("slot"):
        old.put(item, "Slot", n.Byte(-1 if shape == "slot_negative" else int(shape[4:])))
    else:
        key, tag = {
            "count0": ("Count", n.Byte(0)), "count65": ("Count", n.Byte(65)),
            "count_negative": ("Count", n.Byte(-1)),
            "damage_negative": ("Damage", n.Short(-1)),
            "damage_int": ("Damage", n.Int(42)),
            **{f"id{i}": ("id", n.Short(i)) for i in (0, 125, 400, 2263)},
        }[shape]
        old.put(item, key, tag)
    if not slotted:
        remove(item, "Slot")


def make_variant(world, row):
    old.make_fixture(world, "current")
    root = old.read_level(world)
    data = n.child(root, "Data")
    remove(data, "CaveWiiGuest")
    records = old.regions(world)
    if not row.get("native_origin"):
        # A Beta import has no CaveWii provenance/complete-owner markers.
        # Keep two native-origin controls above to exercise the DS3 branch too.
        def beta_origin(tag):
            if tag.type == n.TAG_COMPOUND:
                tag.value[:] = [(k, v) for k, v in tag.value if not k.startswith("CaveWii")]
                for _, value in tag.value:
                    beta_origin(value)
            elif tag.type == n.TAG_LIST:
                for value in tag.value:
                    beta_origin(value)
        beta_origin(root)
        for r in records:
            beta_origin(r["root"])
    lv = n.child(next(r for r in records if r["key"] == (0, 0, 0))["root"], "Level")
    tes = n.child(lv, "TileEntities")
    chest, sign = tes.value
    context, shape = row["context"], row["shape"]
    if context in ("player", "armor"):
        inv = n.child(n.child(data, "Player"), "Inventory")
        mutate_item(inv, shape, context == "armor")
    elif context in ("chest", "furnace", "dispenser"):
        if context != "chest":
            old.put(chest, "id", n.String("Furnace" if context == "furnace" else "Trap"))
            n.child(chest, "Items").value[:] = [n.item_tag(0, 264, 13)]
            if context == "furnace":
                old.put(chest, "BurnTime", n.Short(123))
                old.put(chest, "CookTime", n.Short(99))
            ids = bytearray(n.child(lv, "Blocks").value)
            ids[n.idx(4, 65, 4)] = 61 if context == "furnace" else 23
            old.put(lv, "Blocks", n.ByteArray(ids))
        mutate_item(n.child(chest, "Items"), shape)
    elif context == "inert":
        if shape == "Minecart":
            e = entity("Minecart")
        else:
            e = entity("Minecart")
            remove(e, "Type"); remove(e, "Items"); old.put(e, "id", n.String(shape))
            if shape == "Painting":
                for key, tag in (("Dir", n.Byte(0)), ("Motive", n.String(row.get("motive", "Kebab"))),
                                 ("TileX", n.Int(4)), ("TileY", n.Int(66)), ("TileZ", n.Int(4))):
                    old.put(e, key, tag)
        if row["action"] == "entity_explode":
            # In open air above the fixture, away from the chest, so the blast
            # changes nothing but the entity under test.
            old.put(e, "Pos", n.List(n.TAG_DOUBLE, map(n.Double, (12.5, 100.0, 12.5))))
        old.put(lv, "Entities", n.List(n.TAG_COMPOUND, [e]))
        if not row["owned"]:
            e.value.append(("OnGround", n.Byte(1)))
    elif context == "mob":
        e = entity(row["kind"])
        old.put(lv, "Entities", n.List(n.TAG_COMPOUND, [e]))
        if shape == "duplicate_OnGround":
            e.value.append(("OnGround", n.Byte(1)))
        if shape.startswith("fall"):
            # C40 r2: standing exactly on the top block of column (8,8),
            # airborne (OnGround 0) with the Beta FallDistance under test.
            ids = n.child(lv, "Blocks").value
            top = next(y for y in range(127, -1, -1) if ids[n.idx(8, y, 8)] != 0)
            old.put(e, "Pos", n.List(n.TAG_DOUBLE, map(n.Double, (8.5, top + 1.0, 8.5))))
            old.put(e, "OnGround", n.Byte(0))
            old.put(e, "Health", n.Short(20))
            old.put(e, "FallDistance", n.Float(float(shape[4:])))
    elif context == "proj":
        e = proj_entity(row["kind"], shape)
        rows_ = [e]
        if shape == "hit_mob":  # an idle Beta zombie under the snowball
            rows_.append(n.Compound([
                ("id", n.String("Zombie")),
                ("Pos", n.List(n.TAG_DOUBLE, map(n.Double, (8.5, 70.0, 8.5)))),
                ("Motion", n.List(n.TAG_DOUBLE, map(n.Double, (0, 0, 0)))),
                ("Rotation", n.List(n.TAG_FLOAT, map(n.Float, (0, 0)))),
                ("FallDistance", n.Float(0)), ("Fire", n.Short(-1)),
                ("Air", n.Short(300)), ("OnGround", n.Byte(0)),
                ("Health", n.Short(20)), ("HurtTime", n.Short(0)),
                ("DeathTime", n.Short(0)), ("AttackTime", n.Short(0))]))
        old.put(lv, "Entities", n.List(n.TAG_COMPOUND, rows_))
    elif context == "item" and shape == "cavewii_foo":
        # R25b #2: a lone CaveWii-prefixed key without the paired
        # CaveWiiType/CaveWiiRuntimeId provenance markers.
        e = entity("Item")
        old.put(lv, "Entities", n.List(n.TAG_COMPOUND, [e]))
        e.value.append(("CaveWiiFoo", n.Byte(1)))
    elif context == "item_outer":
        e = entity("Item")
        old.put(lv, "Entities", n.List(n.TAG_COMPOUND, [e]))
        e.value.append((shape, copy.deepcopy(n.child(e, shape))))
    elif context in ("item", "minecart", "entity"):
        e = entity("Minecart" if context == "minecart" else "Item")
        old.put(lv, "Entities", n.List(n.TAG_COMPOUND, [e]))
        if context == "entity":
            old.put(e, shape, n.Long(123))
        else:
            items = n.child(e, "Items") if context == "minecart" else n.List(
                n.TAG_COMPOUND, [n.child(e, "Item")])
            mutate_item(items, shape, slotted=context != "item")
    elif context in ("tile", "level"):
        old.put(chest if context == "tile" else data, shape, n.Long(123))
    elif context == "level_missing":
        remove(data, shape)
    elif context == "spawn":
        old.put(data, "SpawnY", n.Int(shape))
    elif context == "special":
        if shape == "all27":
            items = [n.item_tag(i, 264, 13) for i in range(27)]
            for i in items:
                mutate_item(n.List(n.TAG_COMPOUND, [i]), "display")
            old.put(chest, "Items", n.List(n.TAG_COMPOUND, items))
        elif shape.startswith("outside_"):
            key = shape[-1]
            old.put(chest, key, n.Int(128 if key == "y" else 32))
        elif shape == "duplicate_owner":
            tes.value.append(copy.deepcopy(chest))
        elif shape.startswith("sign_"):
            old.put(sign, "Text1", n.String({"sign_empty": "", "sign_long": "x" * 80,
                                             "sign_unicode": "caf\u00e9 \u732b \u2603"}[shape]))
        else:
            if shape.startswith("spawner"):
                block, te = tile("MobSpawner", 52, EntityId=n.String("UnknownMob"), Delay=n.Short(20))
                if shape.endswith("missing_delay"):
                    old.put(te, "EntityId", n.String("Pig")); remove(te, "Delay")
            elif shape.startswith("furnace_"):
                block, te = tile("Furnace", 62, Items=n.List(n.TAG_COMPOUND, [n.item_tag(0, 15, 3)]),
                                 BurnTime=n.Short(123), CookTime=n.Short(99))
                old.put(te, "BurnTime" if "burn" in shape else "CookTime", n.Int(123))
            elif shape == "piston":
                block, te = tile("Piston", 36, blockId=n.Int(1), blockData=n.Int(0),
                                 facing=n.Int(5), progress=n.Float(0.5), extending=n.Byte(1))
            elif shape == "note":
                block, te = tile("Music", 25, note=n.Byte(12))
            else:
                block, te = tile("RecordPlayer", 84, Record=n.Int(2256))
            tes.value[0] = te
            ids = bytearray(n.child(lv, "Blocks").value)
            ids[n.idx(4, 65, 4)] = block
            old.put(lv, "Blocks", n.ByteArray(ids))
    old.write_level(world, root)
    # Repack only runner-owned fixtures, preserving all authored chunk inputs.
    grouped = {}
    for r in records:
        dim, cx, cz = r["key"]
        grouped.setdefault((dim, *r["region"]), {})[(cx & 31, cz & 31)] = zlib.compress(n.encode_root(r["root"]))
    for (dim, rx, rz), chunks in grouped.items():
        directory = world / ("region" if dim == 0 else "DIM-1/region")
        (directory / f"r.{rx}.{rz}.mcr").write_bytes(n.pack_region(chunks))
    return root, lv


def item_view(items, capacity, player=False, slotted=True):
    """Beta-kept scalars, last duplicate wins; extras deliberately ignored.

    Wrong-type scalar = Java ClassCastException, no meaningful Beta save oracle.
    Missing fields read zero. InventoryPlayer rejects null Item entries.
    """
    result = {}
    for item in items.value:
        vals = []
        for key, tid in (("id", n.TAG_SHORT), ("Count", n.TAG_BYTE), ("Damage", n.TAG_SHORT)):
            tag = n.child(item, key)
            if tag is not None and tag.type != tid:
                return None
            vals.append(tag.value if tag else 0)
        slot = n.child(item, "Slot")
        s = (slot.value & 255) if slot else 0
        if not slotted:
            s = 0
        if (s >= capacity and not (player and 100 <= s <= 103)):
            continue
        if player and (vals[0] == 0 or vals[0] in (125, 400, 2263)):
            continue
        result[s] = tuple(vals)
    return result


def scopes(root, lv):
    player = n.child(n.child(root, "Data"), "Player")
    # C40: no Data.Player -> Beta's fresh, empty InventoryPlayer (EntityPlayer.java:27).
    inventory = n.child(player, "Inventory") if player else n.List(n.TAG_COMPOUND, [])
    result = {"player": (inventory, 36, True, True)}
    for i, te in enumerate(n.child(lv, "TileEntities").value):
        items = n.child(te, "Items")
        if items:
            kind = n.child(te, "id").value
            result[f"tile{i}:{kind}"] = (items, {"Chest": 27, "Furnace": 3, "Trap": 9}.get(kind, 27), False, True)
    for i, e in enumerate(n.child(lv, "Entities").value):
        items = n.child(e, "Items")
        item = n.child(e, "Item")
        if items or item:
            result[f"entity{i}"] = (items if items else n.List(n.TAG_COMPOUND, [item]), 27, False, not bool(item))
    return {key: item_view(*args) for key, args in result.items()}


def beta_fields(root, lv):
    """Known Beta-kept non-item fields, ignoring plugin additions.

    No ticks run. Sign load truncates to 15 UTF-16 code units (the authored
    strings use only BMP code points). Missing numeric fields default to zero.
    Wrong-type fields have no successful Beta load/save expectation.
    """
    result = {}
    data = n.child(root, "Data")
    for key, tid, default in (("SpawnY", n.TAG_INT, 0), ("LevelName", n.TAG_STRING, ""),
                              ("RandomSeed", n.TAG_LONG, 0), ("Time", n.TAG_LONG, 0),
                              ("rainTime", n.TAG_INT, 0), ("thunderTime", n.TAG_INT, 0),
                              ("raining", n.TAG_BYTE, 0), ("thundering", n.TAG_BYTE, 0)):
        tag = n.child(data, key)
        if tag is None or tag.type == tid:
            result["level/" + key] = tag.value if tag else default
    known = {
        "Sign": [(f"Text{i}", n.TAG_STRING) for i in range(1, 5)],
        "Furnace": [("BurnTime", n.TAG_SHORT), ("CookTime", n.TAG_SHORT)],
        "MobSpawner": [("EntityId", n.TAG_STRING), ("Delay", n.TAG_SHORT)],
        "Music": [("note", n.TAG_BYTE)], "RecordPlayer": [("Record", n.TAG_INT)],
        "Piston": [("blockId", n.TAG_INT), ("blockData", n.TAG_INT), ("facing", n.TAG_INT),
                   ("progress", n.TAG_FLOAT), ("extending", n.TAG_BYTE)],
    }
    for te in n.child(lv, "TileEntities").value:
        kind = n.child(te, "id").value
        pos = tuple(n.child(te, k).value for k in ("x", "y", "z"))
        for key, tid in known.get(kind, []):
            tag = n.child(te, key)
            if tag is not None and tag.type != tid:
                continue
            value = tag.value if tag else ("" if tid == n.TAG_STRING else 0)
            if kind == "Sign":
                value = value[:15]
            result[f"{kind}{pos}/{key}"] = value
    for i, ent in enumerate(n.child(lv, "Entities").value):
        kind = n.child(ent, "id").value
        for key in ("Pos", "Motion", "Rotation", "FallDistance", "Fire", "Air", "OnGround",
                    *( ("Health", "Age") if kind == "Item" else ("Type",) )):
            tag = n.child(ent, key)
            if tag is not None:
                result[f"entity{i}/{key}"] = old.canonical(tag)
    return result


def run_one(native, work, row):
    world = work / "world"
    root, lv = make_variant(world, row)
    expected = scopes(root, lv)
    expected_fields = beta_fields(root, lv)
    def move_expectation():
        key = "player" if row["action"].startswith("player") else "tile0:Chest"
        if expected[key] is not None:
            slots = expected[key]
            a, b = slots.pop(0, None), slots.pop(1, None)
            if a is not None: slots[1] = a
            if b is not None: slots[0] = b
    if row["action"] in ("player_move", "chest_move"):
        move_expectation()
    plan = work / "plan.txt"
    plan.write_text("".join(f"{r['key'][0]} {r['region'][0]} {r['region'][1]} {r['key'][1]} {r['key'][2]}\n"
                            for r in old.regions(world)), encoding="utf-8", newline="\n")
    argv = [str(native), str(world), str(plan), str(work / "state.txt"), row["action"]]
    if row.get("prior_world"):
        prior = work / "prior_root" / "prior"  # make_fixture owns its parent
        prior.parent.mkdir()
        old.make_fixture(prior, "current")
        proot = old.read_level(prior)
        pdata = n.child(proot, "Data")
        old.put(pdata, "Time", n.Long(777777))
        old.put(pdata, "rainTime", n.Int(4242))
        old.put(pdata, "thunderTime", n.Int(5151))
        # C40 r2: transient body state of the world played before.
        pplayer = n.child(pdata, "Player")
        old.put(pplayer, "FallDistance", n.Float(50.0))
        old.put(pplayer, "Fire", n.Short(100))
        old.put(pplayer, "Air", n.Short(10))
        old.write_level(prior, proot)
        argv.append(str(prior))
    try:
        proc = subprocess.run(argv, cwd=work, capture_output=True, timeout=30)
    except subprocess.TimeoutExpired as exc:
        (work / "native.log").write_bytes((exc.stdout or b"") + (exc.stderr or b""))
        return dict(row, result="TIMEOUT", reason="native checkpoint exceeded 30s")
    log = proc.stdout + proc.stderr
    (work / "native.log").write_bytes(log)
    text = log.decode(errors="replace")
    state = (work / "state.txt").read_text()
    if row["action"] == "player_click" and "CLICK 1" in state:
        move_expectation()
    failed = re.findall(r"stage=(\w+) result=fail", text)
    base = row["action"].split("+")[0]
    dup = None
    if row["action"].endswith("+quit_reload"):
        before = {int(i): int(a) + int(b) for i, a, b in re.findall(r"^DUP0 id=(\d+) inv=(\d+) world=(\d+)$", state, re.M)}
        after = {int(i): int(a) + int(b) for i, a, b in re.findall(r"^DUP id=(\d+) inv=(\d+) world=(\d+)$", state, re.M)}
        dup = dict(before=before, after=after, notarget="NOTARGET" in state,
                   quit_anyway=("QUIT_ANYWAY released" in state),
                   unsaved=("[checkpoint] unsaved" in text) or ("UNSAVED " in state),
                   collected=[int(c) for c in re.findall(r"^COLLECT (\d+)$", state, re.M)],
                   pushed="PUSHED" in state,
                   cart_x=[float(x) for x in re.findall(r"^CARTPOS (-?[\d.]+)$", state, re.M)],
                   preserve_sub2="entity_preserve sub 2" in (text + state))
    pickup = ("PICKUP 1" in state) if base == "item_pickup" else None
    land = None
    if base == "mob_land":
        m = re.search(r"^LAND t=(\d+) fall=(\S+) health=(-?\d+)$", state, re.M)
        land = dict(t=int(m.group(1)), fall=float(m.group(2)), health=int(m.group(3))) if m else None
    proj = None
    if base in ("proj_tick", "proj_tick_long"):
        g2 = re.search(r"^PROJGONE at=(\d+) drops=(\d+) land=(\d+)$", state, re.M)
        proj = dict(notarget="NOTARGET" in state,
                    lines={k: v for k, v in re.findall(r"^(PROJ[012]) (.*)$", state, re.M)},
                    gone=int(g2.group(1)) if g2 else None,
                    drops=int(g2.group(2)) if g2 else None,
                    land=int(g2.group(3)) if g2 else None)
    if base == "proj_hit":
        h = re.search(r"^HIT at=(\d+) hurt=(\d+) dmx=(-?[\d.]+) dmz=(-?[\d.]+) aggro=(\d+)$", state, re.M)
        proj = dict(notarget="NOTARGET" in state, lines={},
                    hit=dict(at=int(h.group(1)), hurt=int(h.group(2)), dmx=float(h.group(3)),
                             dmz=float(h.group(4)), aggro=int(h.group(5))) if h else None)
    cart_open = ("CARTOPEN 1" in state) if base == "cart_open" else None
    g = re.search(r"TEGONE (\d+) (\d+)", state)
    gone = dict(before=int(g.group(1)), after=int(g.group(2)),
                drops=[tuple(map(int, d)) for d in re.findall(r"^DROP (\d+) (\d+) (-?\d+) (\d+)$", state, re.M)]
                ) if g else None
    m = re.search(r"BREAK alive=(\d) drops=(\d+)", state)
    broken = dict(alive=int(m.group(1)), drops=int(m.group(2))) if m else None
    if broken is None and "NOTARGET" in state:
        broken = dict(notarget=True)
    if proc.returncode == 20:
        return dict(row, result="REFUSE", reason=failed[-1] if failed else "checkpoint without stage", returncode=20,
                    pickup_accepted=pickup, dup=dup, broken=broken,
                    te_gone=gone, proj=proj,
                    diagnostic=[line for line in (text + state).splitlines()
                                if "[region_save]" in line or line.startswith("DETAIL")])
    if proc.returncode:
        return dict(row, result="LOAD-REFUSE" if "OLDSAVES native:" in text else "CRASH",
                    reason=text.splitlines()[-1] if text.splitlines() else "no diagnostic", returncode=proc.returncode)
    after = old.regions(world)
    saved_lv = n.child(next(r for r in after if r["key"] == (0, 0, 0))["root"], "Level")
    actual = scopes(old.read_level(world), saved_lv)
    differences = {k: dict(beta=v, saved=actual.get(k)) for k, v in expected.items()
                   if v is not None and v != actual.get(k)}
    if proj is not None:
        original = n.child(lv, "Entities").value[0]
        saved = n.child(saved_lv, "Entities").value
        proj["kept"] = any(ordered(t) == ordered(original) for t in saved)
        proj["saved_ids"] = [n.child(t, "id").value for t in saved]
    if base in ("entity_attack", "entity_explode", "te_explode", "te_dig",
                "mob_attack", "mob_land", "item_pickup", "cart_push", "proj_tick",
                "proj_tick_long", "proj_hit"):
        # The break/blast legitimately changes the world; this variant is
        # judged on the saved checkpoint plus the BREAK line (test asserts).
        expected, expected_fields, differences = {}, {}, {}
    fields_after = beta_fields(old.read_level(world), saved_lv)
    fresh_player = None
    if row["context"] == "level_missing" and row["shape"] == "Player":
        # C40: the saved player is Beta's fresh EntityPlayer (EntityPlayer.java:
        # 24-46: health 20, x/z at the world spawn + 0.5, overworld). The y is
        # CaveWii's first-join push-up (server_local.c spawn probe), not judged.
        data = n.child(root, "Data")
        sp = n.child(n.child(old.read_level(world), "Data"), "Player")
        pos = [t.value for t in n.child(sp, "Pos").value] if sp and n.child(sp, "Pos") else None
        health, dim, fall, fire, air = (n.child(sp, k) for k in (
            "Health", "Dimension", "FallDistance", "Fire", "Air")) if sp else (None,) * 5
        fresh_player = dict(health=health.value if health else None,
                            x=pos[0] if pos else None, z=pos[2] if pos else None,
                            dimension=dim.value if dim else 0,
                            fall=fall.value if fall else 0.0,
                            air=air.value if air else 300,
                            fire_carried=bool(fire) and fire.value == 100)
        # Fresh EntityPlayer: fallDistance 0, air 300; nothing of the prior
        # world's Fire 100 / Air 10 / FallDistance 50 carries over.
        want = dict(health=20, x=n.child(data, "SpawnX").value + 0.5,
                    z=n.child(data, "SpawnZ").value + 0.5, dimension=0,
                    fall=0.0, air=300, fire_carried=False)
        for k, v in want.items():
            if fresh_player[k] != v:
                differences["player/" + k] = dict(beta=v, saved=fresh_player[k])
    differences.update({k: dict(beta=v, saved=fields_after.get(k))
                        for k, v in expected_fields.items() if v != fields_after.get(k)})
    # Require the full barrier, rather than treating a successful process as proof.
    for stage in ("level_state", "level_save", "chunk_checkpoint", "chest_snapshot", "sign_snapshot", "region_sync"):
        old.require(f"stage={stage} result=ok" in text, "missing actual checkpoint stage " + stage)
    old.require(n.child(saved_lv, "Blocks").value[n.idx(12, 65, 12)] == 45, "resident chunk was not saved")
    flat_row = old.chest_row(world, (4, 65, 4), 0) if (world / "chests.dat").exists() else None
    if any(n.child(te, "id").value == "Chest" for te in n.child(saved_lv, "TileEntities").value):
        old.require((world / "chests.dat").exists(), "full checkpoint omitted legacy chest snapshot")
    if flat_row is not None:
        old.require(flat_row[3] == 0, "PRSAVE wrote a runtime NBT handle to chests.dat")
    if gone is not None:
        gone["saved_tiles"] = sorted(n.child(te, "id").value for te in n.child(saved_lv, "TileEntities").value
                                     if (n.child(te, "x").value, n.child(te, "y").value, n.child(te, "z").value) == (4, 65, 4))
    return dict(row, result="DATA-DIFF" if differences else "OK", reason="Beta-kept item scalars differ" if differences else "full checkpoint",
                differences=differences, chest_row=flat_row, cart_open=cart_open, broken=broken,
                te_gone=gone, dup=dup, pickup_accepted=pickup, proj=proj, fresh_player=fresh_player, land=land,
                click_accepted=("CLICK 1" in state) if row["action"] == "player_click" else None)


def run_sweep(native, output, selected=None):
    output = output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    results = []
    for i, row in enumerate(variants()):
        if selected and row["name"] not in selected:
            continue
        work = output / f"case-{i:03d}"
        work.mkdir()  # Never reuse/mutate an earlier run or user-supplied world.
        result = run_one(native.resolve(), work, row)
        result.update(explain(result))
        logs = "".join((work / f).read_text(errors="replace")
                       for f in ("native.log", "state.txt") if (work / f).exists())
        # DUPCLASS: the retired import-cohort refusal (CEP_IMPORT_COHORT).
        result["entity_preserve_sub2"] = "entity_preserve sub 2" in logs
        results.append(result)
        print(f"{result['name']}: {result['result']} {result['reason']}", flush=True)
    (output / "results.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8", newline="\n")
    return results


def source_line(path, needle, after=None):
    lines = (old.REPO / path).read_text().splitlines()
    start = next((i for i, line in enumerate(lines) if after in line), None) if after else 0
    found = None if start is None else next(
        (i for i, line in enumerate(lines, 1) if i > start and needle in line), None)
    # A guard that moved or was removed must not crash the whole sweep.
    return f"{path}:{found}" if found else "unresolved"


def explain(row):
    """Trace a controlled, single-shape refusal to the matching source guard.

    This is source attribution, not newly instrumented production telemetry.
    The real stage/sub-code and driver state are retained alongside it.
    """
    result = row["result"]
    beta = BETA["items"] + "; " + BETA["slots"]
    if result == "REFUSE" and row["reason"] == "level_state":
        if any("inventory_write_refused 1" in d for d in row["diagnostic"]):
            return dict(subreason="pinned original slot changed (forced mutation)",
                        code_line=source_line("source/item/item_nbt.c", "if(item_data_pinned(&items[slot])) { nbt_free(raw); goto fail; }"), beta=beta)
        if row["context"] == "level_missing":
            return dict(subreason="required .Data." + row["shape"] + " absent",
                        code_line=source_line("source/network/level_archive.c", "if(!node || node->type != tag.type)",
                                              "static bool level_archive_write_internal("), beta=BETA["level"])
    if result == "REFUSE" and row["reason"] == "chunk_checkpoint":
        if row["action"] == "chest_move":
            return dict(subreason="pinned container slot changed (forced mutation)",
                        code_line=source_line("source/item/item_nbt.c", "if(item_data_pinned(&items[slot])) { nbt_free(raw); goto fail; }") + " via " +
                                  source_line("source/network/tile_entities_nbt.c", "if(!item_nbt_replace(w->data,n->name,replacement))"), beta=beta)
    if result == "LOAD-REFUSE":
        shape = row["shape"]
        if isinstance(shape, str) and shape.startswith("outside_"):
            return dict(subreason="tile coordinates outside owner chunk/height",
                        code_line=source_line("source/network/tile_entities_nbt.c", "|| !te_position_is_owned(ch->x"),
                        beta="Chunk.java:455-485; getBlockID: array indexing may throw")
        if shape == "spawner_missing_delay":
            return dict(subreason="missing Delay rejected before checkpoint",
                        code_line=source_line("source/network/tile_entities_nbt.c", '|| !child_short(comp, "Delay"'),
                        beta="TileEntityMobSpawner.java:118-129; NBTTagCompound.java:124-132")
        if shape in ("furnace_burn_int", "furnace_cook_int"):
            field = "BurnTime" if shape == "furnace_burn_int" else "CookTime"
            return dict(subreason=field + " wrong type rejected before checkpoint (Beta throws too)",
                        code_line=source_line("source/network/tile_entities_nbt.c", f'|| !child_short(comp, "{field}"'),
                        beta="TileEntityFurnace.java:71-108; NBTTagCompound.java:124-132")
    if result in ("REFUSE", "LOAD-REFUSE", "CRASH", "TIMEOUT"):
        return dict(subreason="cause unknown: inspect retained native.log/state.txt; instrument first false guard next",
                    code_line="unresolved", beta=beta)
    return dict(beta=beta)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--emit-driver", type=Path)
    p.add_argument("--native", type=Path)
    p.add_argument("--output", type=Path)
    p.add_argument("--case", action="append")
    args = p.parse_args()
    if args.emit_driver:
        args.emit_driver.write_text(DRIVER, encoding="utf-8", newline="\n")
    else:
        if not (args.native and args.output):
            p.error("--native and --output required")
        run_sweep(args.native, args.output, args.case)


if __name__ == "__main__":
    main()
