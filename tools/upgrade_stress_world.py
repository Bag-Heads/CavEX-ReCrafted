#!/usr/bin/env python3
"""UPGSTRESS: write the synthetic "UPG Stress" kitchen-sink save used to prove
that everything a 0.1.0 / 0.1.1 player owns survives the upgrade to 0.1.2.

    python tools/upgrade_stress_world.py OUT_DIR [--profile 0.1.1] [--variant all]

OUT_DIR receives the layout of an install's data root (sd:/apps/CavEX for the
old builds, sd:/apps/cavex-recrafted for 0.1.2):

    OUT_DIR/saves/UPG Stress/           guest saved in the Nether (Dimension -1)
    OUT_DIR/saves/UPG Stress OW/        same world, guest saved in the Overworld
    OUT_DIR/saves/<32-character name>/  same world under the longest ASCII name
                                        the create-world form accepts
    OUT_DIR/stats/player1.cwstats       P1 statistics + achievements
    OUT_DIR/stats/player2.cwstats       P2 statistics + achievements
(the game calls achievements_init(".") and reads <data root>/stats, a sibling
of saves/: source/game/achievements/achievements.c, same in 0.1.0 / 0.1.1.)

Tool only: no game code is imported or changed. Everything is hand-authored
with the NBT helpers of tools/tutorial_world/worldgen_lib.py and the frozen
historical level.dat templates of tools/oldsaves.py; no native writer and no
personal save is involved. tools/upgrade_stress_compare.py is the judge.

Which item ids are valid (the decompile is ../mcb173-retromcp, cite file:line):
  Block.java:24-119    blocks 1..96 are all registered (35 cloth :58, 36
                       pistonMoving :59); Block.java:563-573 gives every
                       registered block an ItemBlock (ItemCloth/ItemLog/ItemSlab/
                       ItemSapling/ItemLeaves/ItemPiston for the subtype ones).
  Item.java:8-111      new Item(0..103) -> shiftedIndex 256 + n (Item.java:124),
                       i.e. 256..359; Item.java:112-113 records 2256, 2257.
  CaveWii's table      source/item/items.c items_init: blocks[k]->block_item for
                       every registered block, items[256..359] and the two
                       records (same in 0.1.0 9192d90 and 0.1.1 94b8ec6);
                       tests/test_upgrade_stress.py checks the id list against
                       it.
Stack sizes: Item.java:115 (64), ItemTool/ItemSword/ItemHoe/ItemArmor/ItemBow/
ItemBucket/ItemDoor/ItemFood/ItemMinecart/ItemSaddle/ItemBoat/ItemSign/
ItemRecord/ItemMap/ItemShears/ItemFishingRod/ItemFlintAndSteel (1), Item.java:
106-107 cake/bed (1), ItemEgg/ItemSnowball (16), Item.java:109 cookie (8).
Durability: EnumToolMaterial.java:4-8 (59/131/250/1561/32), ItemArmor.java:17
(maxDamageArray {11,16,15,13} * 3 << armorLevel), ItemFlintAndSteel:7 and
ItemFishingRod:6 (64), ItemShears:7 (238).

Why the world is shaped the way it is: an idle session is MEANT to change
nothing the player owns, so that the comparison can be exact. This is a design
intent, not a guarantee: the comparison decides. On the PC test driver a
5-chunk resident square leaves every region file byte-identical; whether the
Wii keeps exactly that square (cold population can touch chunk 6, a split
session caps the radius at 4) is unproven, and any entity that does tick
there is reported as a FAIL with its path.
  * 13 x 13 authored, TerrainPopulated chunks per dimension (-6..6). The Wii
    server keeps a square of MAX_VIEW_DISTANCE = 5 chunks around a player
    resident (source/network/server_local_state.h:102), so no chunk is ever
    generated or populated in a session and no new chunk can appear.
  * Nothing near a player is meant to tick. The spawn building (chunks 0..1) holds only
    containers, signs, bed, doors and blocks whose random tick does nothing
    (no crops, saplings, grass, leaves, fluids, fire, ice, snow, cactus,
    reeds, mushrooms). Its furnaces are idle by Beta's own rule
    (TileEntityFurnace.updateEntity:106-139 starts a burn only when
    canSmelt()): one has fuel and output but an input with no recipe
    (FurnaceRecipes.java:15-24), the others have no fuel.
  * Every entity (dropped items, minecarts, boat, paintings, mobs, wolves) and
    every spawner lives in the "vault", chunks (4,0) and (4,1), four chunks
    from both players. Beta ticks an entity only while every chunk within 32
    blocks of it exists (World.updateEntityWithOptionalForce:1283-1287); our
    server has the same test (source/network/server_local.c
    server_world_area_loaded_radius(w, bx, 0, bz, 32) before tick_server).
    With a 5-chunk square, chunks at distance 4 and 5 are resident, so they
    are loaded and written back at Save and quit (a chunk that holds entities
    or tile entities is always rewritten: server_world.c write_required), but
    their neighbours at distance 6 are not, so nothing in them should tick
    (no item ageing, no mob AI or despawn, no cart or boat physics). A spawner
    acts only within 16 blocks of a player (TileEntityMobSpawner.
    anyPlayerInRange:21-23; server_local.c SPAWNER_RANGE 16).
    This holds for the Wii build only: the PC build's square is 10 chunks.
  * No natural spawn: flat stone without grass (EntityAnimal.getCanSpawnHere:
    24), Time 1000 = day and every standable cell lit to block light >= 8
    (EntityMob.getCanSpawnHere:84). The Nether is solid netherrack from
    bedrock to bedrock except the guest's room (every cell within 16 blocks of
    the guest; server_local.c MOB_SPAWN_MIN_DIST 16) and a 1-block-high cell
    for its dropped item, which has a solid block above it (SpawnerAnimals.
    canCreatureTypeSpawnAtLocation needs a free block above).
  * rainTime / thunderTime are 1,000,000 ticks away: no weather.
"""
import argparse
import copy
import importlib.util
import json
import re
import shutil
import struct
import sys
import zlib
import gzip
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "tools/tutorial_world"))
import worldgen_lib as n  # noqa: E402


def _load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


oldsaves = _load("oldsaves", REPO / "tools/oldsaves.py")

# ------------------------------------------------------------------ ids ----
BLOCK_ITEM_IDS = tuple(range(1, 97))            # Block.java:24-119
ITEM_IDS = tuple(range(256, 360)) + (2256, 2257)  # Item.java:8-113
ALL_ITEM_IDS = BLOCK_ITEM_IDS + ITEM_IDS        # 202 ids

_TOOL_USES = {"wood": 59, "stone": 131, "iron": 250, "diamond": 1561, "gold": 32}
_TOOLS = {  # shovel, pickaxe, axe, sword, hoe (Item.java:8-46)
    "iron": (256, 257, 258, 267, 292), "wood": (269, 270, 271, 268, 290),
    "stone": (273, 274, 275, 272, 291), "diamond": (277, 278, 279, 276, 293),
    "gold": (284, 285, 286, 283, 294)}
MAX_DAMAGE = {259: 64, 346: 64, 359: 238}
for _mat, _ids in _TOOLS.items():
    for _id in _ids:
        MAX_DAMAGE[_id] = _TOOL_USES[_mat]
# Item.java:50-69: ItemArmor(n, armorLevel, renderIndex, armorType); helmet,
# plate, legs, boots = armorType 0..3.
for _first, _level in ((298, 0), (302, 1), (306, 2), (310, 3), (314, 1)):
    for _type, _base in enumerate((11, 16, 15, 13)):
        MAX_DAMAGE[_first + _type] = _base * 3 << _level
_STACK_ONE = set(MAX_DAMAGE) | {
    261,                                  # ItemBow
    260, 282, 297, 319, 320, 322, 349, 350,  # ItemFood / ItemSoup
    325, 326, 327, 335,                   # ItemBucket (empty, water, lava, milk)
    324, 330,                             # ItemDoor
    328, 342, 343,                        # ItemMinecart
    329, 333, 323,                        # saddle, boat, sign
    354, 355, 358,                        # cake, bed, map
    2256, 2257}                           # ItemRecord
MAX_STACK = {i: 64 for i in ALL_ITEM_IDS}
MAX_STACK.update({i: 1 for i in _STACK_ONE})
MAX_STACK.update({332: 16, 344: 16, 357: 8})
# Damage-as-subtype variants (Block.java:563-567, ItemDye, ItemCoal).
SUBTYPES = {6: range(3), 17: range(3), 18: range(3), 35: range(16),
            44: range(4), 351: range(16), 263: range(2)}

# --------------------------------------------------------------- layout ----
AUTHORED_RADIUS = 6           # authored chunks per dimension: -6..6
AUTHORED = range(-AUTHORED_RADIUS, AUTHORED_RADIUS + 1)
VIEW_RADIUS_WII = 5           # server_local_state.h:102 MAX_VIEW_DISTANCE
FLOOR = 63                    # top solid layer; things stand at y = 64
Y = FLOOR + 1
VAULT_X = 64                  # the vault is chunks (4,0) and (4,1)
HOST_POS = (8.5, float(Y), 8.5)
GUEST_POS = {-1: (8.5, float(Y), 8.5), 0: (12.5, float(Y), 8.5)}
LONG_NAME = "UPG Stress Long Name 0123456789A"   # 32 = CWORLD_NAME_MAX
VARIANTS = {"nether": ("UPG Stress", -1), "overworld": ("UPG Stress OW", 0),
            "longname": (LONG_NAME, -1)}
WOLF_HOST, WOLF_GUEST = "Local Player", "Local Guest"  # monsters_object.h:80


def f32(v):
    """The double that is exactly a float: the game keeps non-mob positions
    as floats, so only such a value can come back unchanged."""
    return struct.unpack(">f", struct.pack(">f", v))[0]


# ---------------------------------------------------------------- stacks ----
def required_stacks():
    """Every valid Beta id at least once: full stacks, every subtype, and four
    wear values for each tool / armour piece. Deterministic order."""
    out = []
    for i in ALL_ITEM_IDS:
        if i == 358:
            continue                    # maps are placed by hand (map_N.dat)
        if i in MAX_DAMAGE:
            top = MAX_DAMAGE[i]
            for damage in (0, 1, top // 2, top - 1):
                out.append((i, 1, damage))
        elif i in SUBTYPES:
            for damage in SUBTYPES[i]:
                out.append((i, MAX_STACK[i], damage))
        else:
            out.append((i, MAX_STACK[i], 0))
    return out


def partial_stacks():
    """Endless supply of partial stacks of ordinary stackable items."""
    ids = [i for i in ALL_ITEM_IDS if MAX_STACK[i] == 64 and i not in SUBTYPES]
    k = 0
    while True:
        yield (ids[k % len(ids)], 1 + (k * 7) % 63, 0)
        k += 1


# Hotbars hold only everyday items: the HUD draws them every frame.
HOST_HOTBAR = [(278, 1, 777), (276, 1, 1000), (261, 1, 0), (262, 64, 0),
               (50, 64, 0), (326, 1, 0), (297, 1, 0), (345, 1, 0), (4, 37, 0)]
HOST_ARMOR = {100: (313, 1, 10), 101: (312, 1, 100), 102: (311, 1, 200),
              103: (310, 1, 50)}   # boots, legs, plate, helmet (diamond)
GUEST_HOTBAR = [(257, 1, 120), (267, 1, 33), (270, 1, 58), (3, 64, 0),
                (5, 48, 0), (327, 1, 0), (320, 1, 0), (347, 1, 0), (50, 9, 0)]
GUEST_ARMOR = {100: (317, 1, 77), 101: (308, 1, 5), 102: (303, 1, 95),
               103: (298, 1, 32)}  # gold boots, iron legs, chain plate, cap


class Holders:
    """Hands out stacks so every container ends up completely full."""

    def __init__(self):
        self.required = required_stacks()
        self.filler = partial_stacks()
        self.used = []

    def take(self, slots, fixed=None):
        fixed = dict(fixed or {})
        items = []
        for slot in slots:
            if slot in fixed:
                stack = fixed[slot]
            elif self.required:
                stack = self.required.pop(0)
            else:
                stack = next(self.filler)
            self.used.append(stack)
            items.append((slot,) + tuple(stack))
        return items


# -------------------------------------------------------------- entities ----
def beta_entity(kind, x, y, z, yaw=0.0, fire=-1, on_ground=1, extra=()):
    """Entity.addEntityID:739-742 + Entity.writeToNBT:750-758, then the
    class's writeEntityToNBT tags in `extra`. Exactly the tag set and types
    the strict import check (entity_archive.c entity_beta_import_owned) owns."""
    return n.Compound([
        ("id", n.String(kind)),
        ("Pos", n.List(n.TAG_DOUBLE, [n.Double(f32(v)) for v in (x, y, z)])),
        ("Motion", n.List(n.TAG_DOUBLE, [n.Double(0)] * 3)),
        ("Rotation", n.List(n.TAG_FLOAT, [n.Float(yaw), n.Float(0)])),
        ("FallDistance", n.Float(0)),
        ("Fire", n.Short(fire)),
        ("Air", n.Short(300)),
        ("OnGround", n.Byte(on_ground)),
    ] + list(extra))


def living(health):
    # EntityLiving.writeEntityToNBT:557-562
    return [("Health", n.Short(health)), ("HurtTime", n.Short(0)),
            ("DeathTime", n.Short(0)), ("AttackTime", n.Short(0))]


def add_entity(world, tag):
    x, _, z = (t.value for t in n.child(tag, "Pos").value)
    world.chunk(int(x // 1) >> 4, int(z // 1) >> 4).entities.append(tag)


def dropped_item(world, x, z, item, age=0):
    # EntityItem.writeEntityToNBT:97-101 (Health short, Age short, Item);
    # yOffset = height / 2 = 0.125 above the floor.
    iid, count, damage = item
    add_entity(world, beta_entity("Item", x, Y + 0.125, z, extra=[
        ("Health", n.Short(5)), ("Age", n.Short(age)),
        ("Item", n.item_tag(None, iid, count, damage))]))


def minecart(world, x, z, cart_type, items=(), fuel=0):
    # EntityMinecart.writeEntityToNBT:598-619; a cart resting on a rail sits
    # at rail y + yOffset 0.35 (EntityMinecart.onUpdate).
    world.rail(x, Y, z, "ns")
    extra = [("Type", n.Int(cart_type))]
    if cart_type == 2:
        extra += [("PushX", n.Double(0)), ("PushZ", n.Double(0)),
                  ("Fuel", n.Short(fuel))]
    elif cart_type == 1:
        extra.append(("Items", n.List(n.TAG_COMPOUND, [
            n.item_tag(s, i, c, d) for s, i, c, d in items])))
    add_entity(world, beta_entity("Minecart", x + 0.5, Y + 0.35, z + 0.5,
                                  fire=0, on_ground=0, extra=extra))


def painting(world, tile_x, tile_y, tile_z, motive, wide=False):
    """Direction 2: hangs on the +z face of the wall block (tile_x, tile_y,
    tile_z). EntityPainting.func_412_b:69-124 places it 9/16 in front of the
    block centre and, for a 32-wide motive, half a block along x;
    func_410_i:141-194 needs solid wall behind every cell and free air."""
    for dx in range(2 if wide else 1):
        assert world.get(tile_x + dx, tile_y, tile_z)[0] == 4
        assert world.get(tile_x + dx, tile_y, tile_z + 1)[0] == 0
    x = tile_x + 0.5 + (0.5 if wide else 0.0)
    add_entity(world, beta_entity(
        "Painting", x, tile_y + 0.5, tile_z + 0.5 + 9.0 / 16.0, yaw=180.0,
        fire=0, on_ground=0, extra=[
            ("Dir", n.Byte(2)), ("Motive", n.String(motive)),
            ("TileX", n.Int(tile_x)), ("TileY", n.Int(tile_y)),
            ("TileZ", n.Int(tile_z))]))


# ------------------------------------------------------------ tile entities --
def record_player_te(x, y, z, record):
    # TileEntityRecordPlayer: {Record: int}; TileEntity.<clinit> "RecordPlayer"
    return n.Compound(n._te_head("RecordPlayer", x, y, z)
                      + [("Record", n.Int(record))])


def spawner_te(x, y, z, mob, delay):
    # TileEntityMobSpawner.writeToNBT:99-103 {EntityId: string, Delay: short}
    return n.Compound(n._te_head("MobSpawner", x, y, z)
                      + [("EntityId", n.String(mob)), ("Delay", n.Short(delay))])


SIGN_TEXTS = [
    ["123456789012345", "ABCDEFGHIJKLMNO", "abcdefghijklmno", "!?#$%&()*+,-./:"],
    ["UPG Stress", "host bed spawn", "is 4 64 5", "do not move me"],
    ["", "second line", "", "fourth line"],
    ["x", "", "", ""],
]


def shell(world, x1, z1, x2, z2, top, wall, roof):
    world.fill(x1, Y, z1, x2, top, z1, wall)
    world.fill(x1, Y, z2, x2, top, z2, wall)
    world.fill(x1, Y, z1, x1, top, z2, wall)
    world.fill(x2, Y, z1, x2, top, z2, wall)
    world.fill(x1, top + 1, z1, x2, top + 1, z2, roof)


def lit_floor(world, x1, z1, x2, z2):
    for x in range(x1, x2 + 1, 4):
        for z in range(z1, z2 + 1, 4):
            world.set(x, FLOOR, z, "glowstone")


def flat(world, column):
    """Every authored chunk = 256 copies of one 128-block column."""
    for cx in AUTHORED:
        for cz in AUTHORED:
            world.chunk(cx, cz).blocks[:] = bytes(column) * 256


def build_overworld(name, holders):
    w = n.World(name, seed=20261118, spawn=(8, Y, 8), time=1000,
                player_pos=HOST_POS, rain_time=1000000)
    flat(w, [7] + [1] * FLOOR + [0] * (127 - FLOOR))
    # ---- spawn building, chunks 0..1: nothing in here is meant to tick -----
    shell(w, 1, 1, 28, 28, 68, "cobblestone", "glass")
    lit_floor(w, 2, 2, 27, 27)
    # North wall row (z = 2): four double chests, three single chests.
    for x in (3, 4, 6, 7, 9, 10, 12, 13, 15, 17, 19):
        # The third map (map_2.dat) lives in the first chest.
        w.chest(x, Y, 2, holders.take(range(27), {0: (358, 1, 2)} if x == 3 else None))
    # Idle furnaces. 1: fuel + output, but dirt has no smelting recipe.
    w.furnace(21, Y, 2, lit=False,
              items=[(0, 3, 40, 0), (1, 263, 20, 0), (2, 265, 11, 0)])
    # 2: smeltable input + output, no fuel.
    w.furnace(22, Y, 2, lit=False, items=[(0, 15, 64, 0), (2, 265, 10, 0)])
    # 3: smeltable input + a different output, no fuel.
    w.furnace(23, Y, 2, lit=False, items=[(0, 319, 1, 0), (2, 320, 1, 0)])
    w.dispenser(25, Y, 2, items=holders.take(range(9)))
    w.dispenser(26, Y, 2, items=holders.take(range(9)))
    # West wall column (x = 2): jukebox with a record (BlockJukeBox: meta 1
    # while it holds one) and note blocks.
    w.set(2, Y, 12, "jukebox", 1)
    w.set_tile_entity(2, Y, 12, record_player_te(2, Y, 12, 2256))
    for k, note in enumerate((0, 7, 12, 24)):
        w.noteblock(2, Y, 14 + k, note)
    # Signs: four posts and two wall signs, 15 characters on every line.
    for k, lines in enumerate(SIGN_TEXTS):
        w.sign(2, Y, 4 + 2 * k, lines, facing=(k * 5) % 16)
    w.sign(2, Y + 2, 5, SIGN_TEXTS[0], facing="east", wall=True)
    w.sign(27, Y + 2, 20, SIGN_TEXTS[1], facing="west", wall=True)
    # Bed (host bed spawn), doors, block states that never tick.
    w.bed(4, Y, 5, "south")
    w.door(6, Y, 12, "east")
    w.door(7, Y, 12, "south", hinge="right", open_=True)
    w.door(8, Y, 12, "west", material="iron")
    w.set(10, Y, 12, "cake", 3)
    for colour in range(16):
        w.set(4 + colour, Y, 25, "wool", colour)
    for kind in range(4):
        w.set(21 + kind, Y, 21, "slab", kind)
    w.trapdoor(12, Y, 12, "south", open_=True)
    w.pumpkin(13, Y, 12, "west", lit=True)

    # ---- the vault, chunks (4,0) and (4,1): resident, meant not to tick ----
    vx = VAULT_X
    shell(w, vx + 1, 1, vx + 14, 30, 68, "cobblestone", "stone")
    lit_floor(w, vx + 2, 2, vx + 13, 29)
    # Paintings on the north wall: the seven 16x16 motives and one 32x16
    # (EnumArt.java:4-11).
    for k, motive in enumerate(("Kebab", "Aztec", "Alban", "Aztec2", "Bomb",
                                "Plant")):
        painting(w, vx + 2 + 2 * k, Y + 3, 1, motive)
    painting(w, vx + 2, Y + 1, 1, "Wasteland")
    painting(w, vx + 6, Y + 1, 1, "Pool", wide=True)
    # Mobs: 16 sheep colours, one sheared sheep, saddled and plain pig, cows,
    # chickens.
    spots = [(vx + 2.5 + 2 * i, 5.5 + 2 * j) for j in range(5) for i in range(6)]
    for colour in range(16):
        x, z = spots.pop(0)
        w.mob(x, float(Y), z, "Sheep", color=colour, yaw=90.0 * (colour % 4))
    x, z = spots.pop(0)
    w.mob(x, float(Y), z, "Sheep", color=0, sheared=True)
    for kind, opts in (("Pig", {"saddle": True}), ("Pig", {}), ("Cow", {}),
                       ("Cow", {}), ("Chicken", {}), ("Chicken", {})):
        x, z = spots.pop(0)
        w.mob(x, float(Y), z, kind, **opts)
    # Tamed, sitting wolves (EntityWolf.writeEntityToNBT:39-47; a tamed wolf
    # has 20 health). One per owner, the guest's one hurt.
    for owner, health in ((WOLF_HOST, 20), (WOLF_GUEST, 14)):
        x, z = spots.pop(0)
        add_entity(w, beta_entity("Wolf", x, float(Y), z, extra=living(health) + [
            ("Angry", n.Byte(0)), ("Sitting", n.Byte(1)),
            ("Owner", n.String(owner))]))
    # Hostile mobs. Beta mobs carry no equipment; EntityCreeper writes
    # "powered" only when charged.
    for kind, extra in (("Creeper", []), ("Skeleton", []),
                        ("Creeper", [("powered", n.Byte(1))])):
        x, z = spots.pop(0)
        add_entity(w, beta_entity(kind, x, float(Y), z, extra=living(20) + extra))
    # Dropped items.
    drops = [(264, 64, 0), (35, 17, 14), (257, 1, 100), (2257, 1, 0),
             (351, 33, 4), (325, 1, 0)]
    for k, item in enumerate(drops):
        dropped_item(w, vx + 2.5 + 2 * k, 18.5, item, age=40 * k)
    # Vehicles: plain cart, chest cart (27 stacks), furnace cart with fuel,
    # boat on the floor (EntityBoat writes no tags of its own).
    minecart(w, vx + 3, 21, 0)
    minecart(w, vx + 6, 21, 1, items=holders.take(range(27)))
    minecart(w, vx + 9, 21, 2, fuel=2400)
    add_entity(w, beta_entity("Boat", vx + 12.5, Y + 0.3, 21.5))
    # Spawners, 55+ blocks from both players.
    for k, (mob, delay) in enumerate((("Pig", 20), ("Zombie", 200),
                                      ("Skeleton", 400), ("Spider", 799))):
        x, z = vx + 3 + 3 * k, 27
        w.set(x, Y, z, "spawner")
        w.set_tile_entity(x, Y, z, spawner_te(x, Y, z, mob, delay))
    return w


def build_nether(holders):
    w = n.World("nether", seed=0)
    flat(w, [7] + [87] * 126 + [7])
    # The guest's room, carved out of solid netherrack.
    w.fill(2, Y, 2, 13, 67, 13, "air")
    lit_floor(w, 2, 2, 13, 13)
    for x in (3, 4, 6):
        w.chest(x, Y, 2, holders.take(range(27)))
    w.furnace(8, Y, 2, lit=False, items=[(0, 87, 64, 0), (1, 263, 5, 0)])
    w.sign(2, Y, 6, ["Nether chest", "room", "", "guest was here"], facing=4)
    # One dropped item in its own 1-block cell in chunk (4,0).
    w.set(VAULT_X + 8, Y, 8, "air")
    dropped_item(w, VAULT_X + 8.5, 8.5, (266, 9, 0))
    return w


# ------------------------------------------------------------- level.dat ----
def player_inventory(hotbar, armor, main):
    slots = {k: stack for k, stack in enumerate(hotbar)}
    slots.update(armor)
    slots.update(main)
    return n.List(n.TAG_COMPOUND, [n.item_tag(s, *slots[s]) for s in sorted(slots)])


def guest_private_bytes():
    """server_local_guest.c guest_private_write: 15 stacks of id:u16,
    damage:u16, count:u8 -- 4 crafting inputs, the cursor, the window cursor
    and 9 workbench inputs (zero: the open window is a chest and its cursor
    is empty)."""
    stacks = [(5, 0, 4), (5, 0, 3), (280, 0, 2), (0, 0, 0), (264, 0, 3)]
    stacks += [(0, 0, 0)] * 10
    return b"".join(struct.pack(">HHB", *s) for s in stacks)


# The single chest the guest was looking into when the world was saved.
# Only the Overworld-guest variant carries it: with a Nether chest window the
# current server code refuses to create the guest on the PC test driver
# (server_local_guest_create fails while the Nether chunk is not resident),
# which would block the whole guest leg. Reported to the lead as an open
# finding; the Nether variants keep the all-zero "no window" record.
GUEST_OPEN_CHEST = {0: (15, Y, 2)}


def guest_window_bytes(guest_dim):
    """server_local_guest.c guest_private_write: 8 big-endian int32 --
    windowc, wire type, x, y, z, x2, y2, z2 of the open block window. A
    single chest is WINDOWC_CHEST 3 / WINDOW_TYPE_CHEST 0
    (source/item/window_container.h:70,87; same values in 0.1.0 and 0.1.1);
    the second position is unused (0, 0, 0)."""
    if guest_dim not in GUEST_OPEN_CHEST:
        return bytes(32)
    x, y, z = GUEST_OPEN_CHEST[guest_dim]
    return struct.pack(">8i", 3, 0, x, y, z, 0, 0, 0)


def write_level(world_dir, w, profile_name, guest_dim, holders):
    profile = json.loads(oldsaves.FORMATS.read_text())[profile_name]
    root = n.decode_root(gzip.decompress(bytes.fromhex(
        profile["level_template_gzip_hex"])))[1]
    data = n.child(root, "Data")
    put = oldsaves.put
    for key, value in (
            ("LevelName", n.String(w.level_name)),
            ("RandomSeed", n.Long(w.seed)), ("Time", n.Long(w.time)),
            ("LastPlayed", n.Long(1763424000000)), ("SizeOnDisk", n.Long(0)),
            ("SpawnX", n.Int(w.spawn[0])), ("SpawnY", n.Int(w.spawn[1])),
            ("SpawnZ", n.Int(w.spawn[2])),
            ("raining", n.Byte(0)), ("thundering", n.Byte(0)),
            ("rainTime", n.Int(1000000)), ("thunderTime", n.Int(1000000)),
            ("CaveWiiSaveVersion", n.Int(profile["save_version"]))):
        put(data, key, value)
    player = n.child(data, "Player")
    main = {9: (358, 1, 0), 10: (358, 1, 1)}     # maps: never the held slot
    for slot, *stack in holders.take(range(11, 36)):
        main[slot] = tuple(stack)
    px, py, pz = HOST_POS
    for key, value in (
            ("Pos", n.List(n.TAG_DOUBLE, [n.Double(px), n.Double(
                py + n.PLAYER_EYE_HEIGHT), n.Double(pz)])),
            ("Rotation", n.List(n.TAG_FLOAT, [n.Float(135.0), n.Float(-12.5)])),
            ("Motion", n.List(n.TAG_DOUBLE, [n.Double(0)] * 3)),
            ("Dimension", n.Int(0)),
            # 7.5 hearts: Beta half-hearts in Health (EntityLiving.java:558),
            # exact CaveWii units in CaveWiiHealth (level_archive.c).
            ("Health", n.Short(15 if profile["health_marker"] else 120)),
            # Bed spawn: EntityPlayer.writeEntityToNBT:332-336.
            ("SpawnX", n.Int(4)), ("SpawnY", n.Int(Y)), ("SpawnZ", n.Int(5)),
            ("Inventory", player_inventory(HOST_HOTBAR, HOST_ARMOR, main))):
        put(player, key, value)
    if profile["health_marker"]:
        put(player, "CaveWiiHealth", n.Short(120))
    if profile_name != "0.1.0":
        # oldsaves.make_fixture: 0.1.1 writes these unconditionally
        # (EntityPlayer.writeEntityToNBT:330-331).
        put(player, "Sleeping", n.Byte(0))
        put(player, "SleepTimer", n.Short(0))
    if profile["guest"]:
        guest = copy.deepcopy(player)
        gx, gy, gz = GUEST_POS[guest_dim]
        gmain = {}
        pool = required_stacks()
        for k, slot in enumerate(range(9, 36)):
            gmain[slot] = pool[(k * 11 + 5) % len(pool)]
        for key, value in (
                ("Pos", n.List(n.TAG_DOUBLE, [n.Double(gx), n.Double(
                    gy + n.PLAYER_EYE_HEIGHT), n.Double(gz)])),
                ("Rotation", n.List(n.TAG_FLOAT, [n.Float(-45.0), n.Float(30.0)])),
                ("Dimension", n.Int(guest_dim)),
                ("Health", n.Short(11)),
                ("CaveWiiHealth", n.Short(88)),
                ("CaveWiiHotbar", n.Int(6)),
                ("Inventory", player_inventory(GUEST_HOTBAR, GUEST_ARMOR, gmain))):
            put(guest, key, value)
        # The guest record is built from the level template by
        # server_local_guest.c guest_checkpoint_record_at (same in 0.1.0 /
        # 0.1.1 / 0.1.2): it never carries the host's bed spawn or Beta's
        # Sleeping / SleepTimer.
        guest.value[:] = [(k, v) for k, v in guest.value if k not in (
            "SpawnX", "SpawnY", "SpawnZ", "Sleeping", "SleepTimer")]
        if profile["guest_private"]:
            put(guest, "CaveWiiGuestSchema", n.Int(1))
            put(guest, "CaveWiiPrivate", n.ByteArray(guest_private_bytes()))
            put(guest, "CaveWiiWindow", n.ByteArray(guest_window_bytes(guest_dim)))
        put(data, "CaveWiiGuest", guest)
    oldsaves.write_level(world_dir, root)


# ------------------------------------------------------------ maps, stats ---
def map_colors(k):
    # MapData colours: index = base colour (0..13) * 4 + shade (0..3).
    return bytes(((x // 8 + z // 8 + k) % 13 + 1) * 4 + (x + z) % 4
                 for z in range(128) for x in range(128))


def write_maps(world_dir):
    """<world>/data/map_N.dat: gzip NBT {data: MapData.writeToNBT:61-69};
    idcounts.dat: uncompressed NBT {map: short = last id used}
    (MapStorage.getUniqueDataId / saveIdCounts)."""
    data_dir = world_dir / "data"
    data_dir.mkdir()
    for k, (dim, cx, cz, scale) in enumerate(((0, 0, 0, 3), (-1, 64, -64, 3),
                                              (0, 1024, 2048, 0))):
        root = n.Compound([("data", n.Compound([
            ("dimension", n.Byte(dim)), ("xCenter", n.Int(cx)),
            ("zCenter", n.Int(cz)), ("scale", n.Byte(scale)),
            ("width", n.Short(128)), ("height", n.Short(128)),
            ("colors", n.ByteArray(map_colors(k)))]))])
        (data_dir / f"map_{k}.dat").write_bytes(
            gzip.compress(n.encode_root(root), mtime=0))
    (data_dir / "idcounts.dat").write_bytes(
        n.encode_root(n.Compound([("map", n.Short(2))])))


GENERAL_STATS = (1000, 1001, 1002, 1003, 1004, 1100, 2000, 2001, 2002, 2003,
                 2004, 2005, 2006, 2007, 2008, 2010, 2011, 2020, 2021, 2022,
                 2023, 2024, 2025)   # stats_table.h CW_STAT_ROWS = StatList
ACH_BASE, ACH_COUNT = 0x500000, 16   # Achievement.<init>; AchievementList
MINE_BASE, CRAFT_BASE, USE_BASE, BREAK_BASE = (
    0x1000000, 0x1010000, 0x1020000, 0x1030000)  # StatList


def stats_text(profile_id, player):
    """achievements_persist.h format v1: ascending ids, `end <records> <crc>`."""
    lines = ["cwstats 1", "profile " + profile_id, "saved 1234567890"]
    records = []
    for k, sid in enumerate(GENERAL_STATS):
        records.append("s %d %d %d" % (sid, 1000 * player + 37 * k + 1, k))
    for a in range(ACH_COUNT if player == 1 else 6):
        records.append("a %d 1 0 L" % (ACH_BASE + a))
    for base, ids in ((MINE_BASE, (1, 3, 4, 12, 17)), (CRAFT_BASE, (5, 58, 270, 280)),
                      (USE_BASE, (50, 270)), (BREAK_BASE, (270,))):
        for i in ids:
            records.append("s %d %d 0" % (base + i, 10 * player + i % 7 + 1))
    body = "".join(line + "\n" for line in lines + records).encode("ascii")
    return body + ("end %d %08x\n" % (len(records), zlib.crc32(body))).encode()


def write_stats(out_dir):
    stats = out_dir / "stats"
    stats.mkdir(exist_ok=True)
    for player, profile_id in ((1, "player1"), (2, "player2")):
        (stats / (profile_id + ".cwstats")).write_bytes(
            stats_text(profile_id, player))
    return stats


# ------------------------------------------------------------------ main ----
def check_world(w, box, label):
    # worldgen_lib's standing-mob rules do not describe items, vehicles and
    # paintings (they float 0.125..0.35 above the floor or hang on a wall).
    problems = [p for p in w.problems() if not re.search(
        r"^mob (not standing on a full block|inside a block): "
        r"(Item|Minecart|Boat|Painting)@", p)]
    # ... and its tile-entity table predates jukebox / spawner rows.
    kept = []
    for p in problems:
        m = re.match(r"tile entity without its block at \((-?\d+),(-?\d+),(-?\d+)\)", p)
        if m:
            pos = tuple(map(int, m.groups()))
            want = {"RecordPlayer": 84, "MobSpawner": 52}.get(
                n.child(w.tile_entity(*pos), "id").value)
            if want is not None and w.get(*pos)[0] == want:
                continue
        kept.append(p)
    problems = kept
    if problems:
        raise ValueError(label + ": " + "; ".join(problems[:5]))
    x1, _, z1, x2, _, z2 = box
    dark = [s for s in w.dark_spawn_spots(x1, z1, x2, z2) if Y <= s[1] <= 68]
    if dark:
        raise ValueError("%s: %d dark standable cells, first %r"
                         % (label, len(dark), dark[0]))


def check_dormant(w, dim):
    """Every entity and spawner is 4..5 chunks (Chebyshev) from the chunk of
    every player who can stand in this dimension: resident in the Wii's
    5-chunk square, but with an unloaded chunk inside its 32-block tick
    test."""
    players = [HOST_POS] if dim == 0 else []
    players += [GUEST_POS[d] for d in GUEST_POS if d == dim]
    spots = [tuple(t.value for t in n.child(e, "Pos").value) for e in w.entities()]
    for c in w.chunks.values():
        spots += [(x, y, z) for (x, y, z), te in c.tile_entities.items()
                  if n.child(te, "id").value == "MobSpawner"]
    for x, _, z in spots:
        for px, _, pz in players:
            d = max(abs((int(x // 1) >> 4) - (int(px // 1) >> 4)),
                    abs((int(z // 1) >> 4) - (int(pz // 1) >> 4)))
            if not VIEW_RADIUS_WII - 1 <= d <= VIEW_RADIUS_WII:
                raise ValueError("dim %d: (%s, %s) is %d chunks from a player"
                                 % (dim, x, z, d))


def make_world(world_dir, variant="nether", profile="0.1.1"):
    """Write one variant. Returns a manifest dict (counts for the report)."""
    name, guest_dim = VARIANTS[variant]
    world_dir = Path(world_dir)
    if world_dir.exists():
        raise FileExistsError(str(world_dir))
    holders = Holders()
    over = build_overworld(name, holders)
    nether = build_nether(holders)
    over.compute_light()
    nether.compute_light()
    check_world(over, (2, 0, 2, 27, 0, 27), "overworld")
    check_world(over, (VAULT_X + 2, 0, 2, VAULT_X + 13, 0, 29), "vault")
    check_world(nether, (2, 0, 2, 13, 0, 13), "nether")
    check_dormant(over, 0)
    check_dormant(nether, -1)
    world_dir.mkdir(parents=True)
    over.save(str(world_dir), light=False)
    nether_dir = world_dir / "DIM-1"
    nether.save(str(nether_dir), light=False)
    (nether_dir / "level.dat").unlink()   # only the region files belong here
    write_level(world_dir, over, profile, guest_dim, holders)
    write_maps(world_dir)
    if holders.required:
        raise ValueError("%d required stacks did not fit" % len(holders.required))
    # Strict shape check of what was written: every region header / record,
    # and for the 0.1.1 shape the whole Beta 1.7.3 schema (the 0.1.0 template
    # predates the Sleeping / SleepTimer tags that schema requires).
    if profile == "0.1.0":
        oldsaves.regions(world_dir)
    else:
        oldsaves.beta_schema(world_dir)
    return {"world": name, "profile": profile, "guest_dimension": guest_dim,
            "stacks_handed_out": len(holders.used)}


def make_set(out_dir, variants=("nether", "overworld", "longname"),
             profile="0.1.1"):
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    manifests = [make_world(out_dir / "saves" / VARIANTS[v][0], v, profile)
                 for v in variants]
    write_stats(out_dir)
    return manifests


# ------------------------------------------- expectations for the #43 reader ---
# tools/upgrade_stress_compare.py --inspect compares what the real #43
# decoders read back (tests/test_upgstress_native.c "inspect") with the
# AUTHORED fixture. These are the same canonical rows, derived here
# independently from the authored NBT (never from a game reader):
#   holders  {(dim, "chest@x,y,z"): [value, ...]}   value = ("items", stacks)
#            | ("lines", 4 texts) | ("record", id) | ("note", n) | ("mob", id)
#            item holders: chest, furnace, dispenser (Beta "Trap"), dropped
#            item ("item@x,y,z"), chest cart ("cart@x,y,z"); stacks =
#            ((slot, id, count, damage), ...) sorted, the empty holder = ().
#   entities {dim: sorted [(kind, "x,y,z")]}  kind = source/network/
#            entity_archive.h enum archived_entity_kind (mobs = 2).
#   host / guest: Beta disk slots (0..35, 100..103), guest private stacks,
#            window ints, hotbar, Dimension.
ENTITY_KIND = {"Item": 1, "Minecart": 3, "Arrow": 4, "PrimedTnt": 5, "Egg": 6,
               "Snowball": 7, "Fireball": 8, "Boat": 9, "Painting": 10,
               "FallingSand": 11}
TE_HOLDER = {"Chest": "chest", "Furnace": "furnace", "Trap": "dispenser"}


def _stack(tag, slot=None):
    get = lambda k: n.child(tag, k).value if n.child(tag, k) is not None else 0
    return ((get("Slot") & 255) if slot is None else slot,
            get("id") & 0xFFFF, get("Count") & 255, get("Damage") & 0xFFFF)


def _stacks(items, slot=None):
    rows = [_stack(t, slot) for t in (items.value if items is not None else ())]
    return tuple(sorted(r for r in rows if r[1] or r[2] or r[3]))


def _pos(values):
    return "%.3f,%.3f,%.3f" % tuple(values)


def expected_reader_state(world_dir):
    """Canonical reader rows of one AUTHORED world folder (see above)."""
    world_dir = Path(world_dir)
    holders, entities, terrain = {}, {0: [], -1: []}, {}

    def put(dim, holder, value):
        holders.setdefault((dim, holder), []).append(value)
    for record in oldsaves.regions(world_dir):
        dim = record["key"][0]
        lv = n.child(record["root"], "Level")
        # CRC-32 of the authored Blocks / Data / HeightMap (n.child: the
        # first tag of a name, as #43's reader takes it).
        terrain[record["key"]] = tuple(
            "%08x" % zlib.crc32(n.child(lv, k).value) for k in ("Blocks", "Data", "HeightMap"))
        tes = n.child(lv, "TileEntities")
        for te in (tes.value if tes is not None else ()):
            kind = n.child(te, "id").value
            at = "%d,%d,%d" % tuple(n.child(te, k).value for k in "xyz")
            get = lambda k, d=0: n.child(te, k).value if n.child(te, k) is not None else d
            if kind in TE_HOLDER:
                put(dim, "%s@%s" % (TE_HOLDER[kind], at), ("items", _stacks(n.child(te, "Items"))))
            elif kind == "Sign":
                put(dim, "sign@" + at, ("lines", tuple(get("Text%d" % k, "") for k in range(1, 5))))
            elif kind == "RecordPlayer":
                put(dim, "jukebox@" + at, ("record", get("Record")))
            elif kind == "Music":
                put(dim, "note@" + at, ("note", get("note")))
            elif kind == "MobSpawner":
                put(dim, "spawner@" + at, ("mob", get("EntityId", "")))
        ents = n.child(lv, "Entities")
        for e in (ents.value if ents is not None else ()):
            kind = n.child(e, "id").value
            at = _pos(t.value for t in n.child(e, "Pos").value)
            entities[dim].append((ENTITY_KIND.get(kind, 2), at))
            if kind == "Item":
                put(dim, "item@" + at, ("items", _stacks(
                    n.List(n.TAG_COMPOUND, [n.child(e, "Item")]), slot=0)))
            elif kind == "Minecart" and n.child(e, "Type").value == 1:
                put(dim, "cart@" + at, ("items", _stacks(n.child(e, "Items"))))
    for v in holders.values():
        v.sort()
    for v in entities.values():
        v.sort()
    level = oldsaves.read_level(world_dir)
    data = n.child(level, "Data")
    player = n.path(level, "Data.Player")
    spawn = [n.child(data, k).value for k in ("SpawnX", "SpawnY", "SpawnZ")]

    def pose(actor):
        """Pos (Beta saved eye-height Y), Rotation, world spawn and bed spawn
        (EntityPlayer.writeEntityToNBT:332-336: all three or none)."""
        bed = [n.child(actor, k) for k in ("SpawnX", "SpawnY", "SpawnZ")]
        return {"pos": [t.value for t in n.child(actor, "Pos").value],
                "rot": [t.value for t in n.child(actor, "Rotation").value],
                "spawn": spawn,
                "bed": [t.value for t in bed] if all(t is not None for t in bed) else None}
    state = {"holders": holders, "entities": entities, "terrain": terrain,
             "host": {"items": _stacks(n.child(player, "Inventory")),
                      "dim": n.child(player, "Dimension").value, "pose": pose(player)},
             "guest": None,
             "maps": {}, "idcounts": None}
    for file in sorted((world_dir / "data").glob("*.dat")) if (world_dir / "data").is_dir() else ():
        if file.name == "idcounts.dat":
            state["idcounts"] = {k: v.value for k, v in n.decode_root(file.read_bytes())[1].value}
            continue
        m = n.child(n.decode_root(gzip.decompress(file.read_bytes()))[1], "data")
        get = lambda k: n.child(m, k).value
        state["maps"][int(file.stem.split("_")[1])] = {
            "dim": get("dimension"), "xCenter": get("xCenter"), "zCenter": get("zCenter"),
            "scale": min(max(get("scale"), 0), 4),   # MapData.readFromNBT clamp
            "colors_crc32": "%08x" % zlib.crc32(get("colors"))}
    guest = n.child(n.child(level, "Data"), "CaveWiiGuest")
    if guest is not None:
        private = n.child(guest, "CaveWiiPrivate")
        blob = private.value if private is not None else bytes(75)
        stacks = []
        for k in range(15):
            iid, damage, count = struct.unpack_from(">HHB", blob, k * 5)
            if iid or damage or count:
                stacks.append((k, iid, count, damage))
        window = n.child(guest, "CaveWiiWindow")
        hotbar = n.child(guest, "CaveWiiHotbar")
        state["guest"] = {
            "items": _stacks(n.child(guest, "Inventory")),
            "private": tuple(stacks),
            "window": list(struct.unpack(">8i", window.value)) if window is not None else [0] * 8,
            "hotbar": hotbar.value if hotbar is not None else 0,
            "dim": n.child(guest, "Dimension").value,
            # guest_create copies the host's world spawn (server_local_guest.c:385)
            "pose": pose(guest)}
    return state


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("out_dir", type=Path)
    parser.add_argument("--profile", choices=("0.1.0", "0.1.1"), default="0.1.1",
                        help="level.dat template of the old build (oldsaves formats.json)")
    parser.add_argument("--variant", choices=tuple(VARIANTS) + ("all",),
                        default="all")
    parser.add_argument("--force", action="store_true",
                        help="replace existing output folders")
    args = parser.parse_args()
    variants = tuple(VARIANTS) if args.variant == "all" else (args.variant,)
    if args.force:
        for v in variants:
            shutil.rmtree(args.out_dir / "saves" / VARIANTS[v][0], ignore_errors=True)
    for manifest in make_set(args.out_dir, variants, args.profile):
        print(json.dumps(manifest))
    return 0


if __name__ == "__main__":
    sys.exit(main())
