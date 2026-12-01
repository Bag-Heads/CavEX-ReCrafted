#!/usr/bin/env python3
"""Permanent synthetic save matrix and opt-in PRIVATE, read-only source census.

CW_REAL_WORLDS_DIR and CW_WII_SNAPSHOTS_DIR contain os.pathsep-separated roots.
CW_OLDSAVES_RESULT must point outside the checkout when real inputs are used.
No live source is ever handed to the native reader (which opens regions rb+).
"""
import argparse
import copy
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "tools/tutorial_world"))
import worldgen_lib as n

FORMATS = REPO / "tests/support/oldsaves/formats.json"
ARRAYS = (("Blocks", 32768), ("Data", 16384), ("SkyLight", 16384),
          ("BlockLight", 16384), ("HeightMap", 256))


def require(ok, why):
    if not ok:
        raise ValueError(why)


def put(comp, key, value):
    for i, (name, _) in enumerate(comp.value):
        if name == key:
            comp.value[i] = key, value
            return
    comp.value.append((key, value))


def read_level(world):
    return n.decode_root(gzip.decompress((world / "level.dat").read_bytes()))[1]


def write_level(world, root):
    (world / "level.dat").write_bytes(gzip.compress(n.encode_root(root), mtime=0))


def typed(comp, name, tid):
    tag = n.child(comp, name)
    require(tag is not None and tag.type == tid, "schema: " + name)
    return tag


def beta_schema(world):
    # beta-decompile: mcb173-retromcp src_original, WorldInfo.<init>/updateTagCompound,
    # SaveConverterMcRegion (19132), NBTBase.createTagOfType (0..10),
    # ChunkLoader.storeChunkInCompound/loadChunkIntoWorldFromCompound, RegionFile.
    def visit(tag):
        require(1 <= tag.type <= 10, "post-Beta NBT type")
        if tag.type == n.TAG_COMPOUND:
            keys = [k for k, _ in tag.value]
            require(len(set(keys)) == len(keys), "duplicate NBT name")
            for _, value in tag.value:
                visit(value)
        elif tag.type == n.TAG_LIST:
            require(0 <= tag.elem <= 10, "post-Beta list type")
            for value in tag.value:
                visit(value)
    root = read_level(world)
    visit(root)
    data = typed(root, "Data", n.TAG_COMPOUND)
    for key in ("RandomSeed", "Time", "LastPlayed", "SizeOnDisk"):
        typed(data, key, n.TAG_LONG)
    for key in ("SpawnX", "SpawnY", "SpawnZ", "version", "rainTime", "thunderTime"):
        typed(data, key, n.TAG_INT)
    require(n.child(data, "version").value == 19132, "not McRegion version 19132")
    typed(data, "LevelName", n.TAG_STRING)
    for key in ("raining", "thundering"):
        typed(data, key, n.TAG_BYTE)
    player = n.child(data, "Player")
    if player:
        for key, elem, count in (("Pos", n.TAG_DOUBLE, 3),
                                 ("Motion", n.TAG_DOUBLE, 3),
                                 ("Rotation", n.TAG_FLOAT, 2)):
            tag = typed(player, key, n.TAG_LIST)
            require(tag.elem == elem and len(tag.value) == count, "player " + key)
        typed(player, "Dimension", n.TAG_INT)
        for key in ("Health", "Air", "Fire", "AttackTime", "HurtTime", "DeathTime", "SleepTimer"):
            typed(player, key, n.TAG_SHORT)
        typed(player, "FallDistance", n.TAG_FLOAT)
        for key in ("OnGround", "Sleeping"):
            typed(player, key, n.TAG_BYTE)
        inventory = typed(player, "Inventory", n.TAG_LIST)
        for item in inventory.value:
            typed(item, "Slot", n.TAG_BYTE)
            typed(item, "id", n.TAG_SHORT)
            typed(item, "Count", n.TAG_BYTE)
            typed(item, "Damage", n.TAG_SHORT)
    records = regions(world)
    require(records, "export contains no chunks")
    for record in records:
        visit(record["root"])
        lv = typed(record["root"], "Level", n.TAG_COMPOUND)
        for key in ("xPos", "zPos"):
            typed(lv, key, n.TAG_INT)
        typed(lv, "LastUpdate", n.TAG_LONG)
        typed(lv, "TerrainPopulated", n.TAG_BYTE)
        for key in ("Entities", "TileEntities"):
            typed(lv, key, n.TAG_LIST)
        for key, size in ARRAYS:
            require(len(typed(lv, key, n.TAG_BYTE_ARRAY).value) == size,
                    "chunk array " + key)
    return records


def regions(world):
    """Independent strict RegionFile header/codec validator, including overlap.
    Keep compressed record bytes as the untouched-payload comparison key.
    """
    result = []
    for dim, directory in ((0, world / "region"), (-1, world / "DIM-1/region")):
        for file in sorted(directory.glob("r.*.*.mcr")):
            match = re.fullmatch(r"r\.(-?\d+)\.(-?\d+)\.mcr", file.name)
            require(match, "region filename")
            rx, rz = map(int, match.groups())
            blob = file.read_bytes()
            require(len(blob) >= 8192 and len(blob) % 4096 == 0, "region size")
            used = {0, 1}
            for slot in range(1024):
                entry, = struct.unpack_from(">I", blob, slot * 4)
                if not entry:
                    continue
                offset, sectors = entry >> 8, entry & 255
                require(offset >= 2 and sectors > 0 and
                        (offset + sectors) * 4096 <= len(blob), "region sector range")
                extent = set(range(offset, offset + sectors))
                require(not (used & extent), "region overlapping sectors")
                used.update(extent)
                start = offset * 4096
                length, codec = struct.unpack_from(">IB", blob, start)
                require(1 < length <= sectors * 4096 - 4, "region record length")
                packed = blob[start + 5:start + 4 + length]
                require(codec in (1, 2), "region compression")
                raw = gzip.decompress(packed) if codec == 1 else zlib.decompress(packed)
                root = n.decode_root(raw)[1]
                lv = typed(root, "Level", n.TAG_COMPOUND)
                cx, cz = rx * 32 + slot % 32, rz * 32 + slot // 32
                require(typed(lv, "xPos", n.TAG_INT).value == cx and
                        typed(lv, "zPos", n.TAG_INT).value == cz, "chunk coordinates")
                result.append(dict(key=(dim, cx, cz), region=(rx, rz),
                                   root=root, raw=raw,
                                   payload=bytes([codec]) + packed))
    return result


def shape_item(slot, item_id=None, count=None, damage=None):
    """Item compound in canonical order with any scalar left out (None)."""
    pairs = [("Slot", n.Byte(slot))]
    for key, tag, value in (("id", n.Short, item_id), ("Count", n.Byte, count),
                            ("Damage", n.Short, damage)):
        if value is not None:
            pairs.append((key, tag(value)))
    return n.Compound(pairs)


# PR-SAVE-B item_shapes: stacks Beta 1.7.3 loads as ORDINARY stacks although
# CaveWii used to pin them (nbt_record 255: immovable, and refusing the save
# once moved). Beta reads only id/Count/Damage (ItemStack.java:103-108) and an
# absent key reads 0 (NBTTagCompound.java:113-128); a later record for the same
# Slot overwrites the earlier one (InventoryPlayer.java:281-288,
# TileEntityChest.java:79-82). Same shapes on the player (Slot 1..5) and on the
# live chest (slot 1..5).
def item_shapes(slot0):
    return [shape_item(slot0, 280, 0, 0),          # Count 0
            shape_item(slot0 + 1, 262, 5, 0),      # duplicate Slot: shadowed
            shape_item(slot0 + 1, 263, 7, 0),      # duplicate Slot: wins
            shape_item(slot0 + 2, 264, 4),         # Damage absent -> 0
            shape_item(slot0 + 3, 265, None, 0),   # Count absent -> 0
            shape_item(slot0 + 4, None, 3, 0)]     # id absent -> id 0


def make_fixture(world, version):
    """Frozen historical templates + hand-authored, synthetic archive records.
    No native writer is used to produce the input or expected values.
    """
    profile = json.loads(FORMATS.read_text())[version]
    world.mkdir(parents=True)
    root = n.decode_root(gzip.decompress(bytes.fromhex(
        profile["level_template_gzip_hex"])))[1]
    data = n.child(root, "Data")
    for key, value in (("LevelName", n.String("Synthetic archive matrix")),
                       ("RandomSeed", n.Long(4242)), ("Time", n.Long(42)),
                       ("CaveWiiSaveVersion", n.Int(profile["save_version"])),
                       ("SpawnX", n.Int(8)), ("SpawnY", n.Int(65)),
                       ("SpawnZ", n.Int(8))):
        put(data, key, value)
    player = n.child(data, "Player")
    # PRSAVE item_extra_tag: a Release-1.0+ display-name tag on an otherwise
    # canonical stack. Beta reads only id/Count/Damage (ItemStack.java:103-107)
    # and ignores the extra key; the fixture proves a real world carrying one
    # still saves (no "tile entities" refusal) and that CaveWii keeps the tag
    # losslessly in the region TileEntities and level.dat.
    inventory = [n.item_tag(0, 257, 1, 23), n.item_tag(8, 50, 37),
                 n.item_tag(9, 264, 11), n.item_tag(35, 4, 64),
                 n.item_tag(103, 306, 1, 7)]
    if profile.get("item_extra_tag"):
        inventory[0].value.append(("tag", n.Compound(
            [("display", n.Compound([("Name", n.String("Renamed"))]))])))
    if profile.get("item_shapes"):
        inventory[1:1] = item_shapes(1)
    for key, value in (("Pos", n.List(n.TAG_DOUBLE, map(n.Double, (8.25, 67.0, 8.75)))),
                       ("Rotation", n.List(n.TAG_FLOAT, map(n.Float, (45, -12.5)))),
                       ("Motion", n.List(n.TAG_DOUBLE, map(n.Double, (0, 0, 0)))),
                       ("Health", n.Short(15 if profile["health_marker"] else 120)),
                       ("Inventory", n.List(n.TAG_COMPOUND, inventory))):
        put(player, key, value)
    if profile["health_marker"]:
        put(player, "CaveWiiHealth", n.Short(120))
    if version in ("0.1.1", "current", "current-item-tag", "current-item-shapes"):
        # 598164299 added these unconditional EntityPlayer checkpoint tags;
        # the older template itself intentionally still lacks them.
        put(player, "Sleeping", n.Byte(0))
        put(player, "SleepTimer", n.Short(0))
    if profile["guest"]:
        guest = copy.deepcopy(player)
        put(guest, "Pos", n.List(n.TAG_DOUBLE, map(n.Double, (7.5, 67.0, 7.25))))
        put(guest, "Dimension", n.Int(-1))
        put(guest, "CaveWiiHotbar", n.Int(8))
        put(guest, "Inventory", n.List(n.TAG_COMPOUND, [n.item_tag(0, 265, 17),
                                                          n.item_tag(35, 3, 21)]))
        if profile["guest_private"]:
            put(guest, "CaveWiiGuestSchema", n.Int(1))
            put(guest, "CaveWiiPrivate", n.ByteArray(bytes(75)))
            put(guest, "CaveWiiWindow", n.ByteArray(bytes(32)))
        put(data, "CaveWiiGuest", guest)
    write_level(world, root)
    for dim in (0, -1):
        # Populated, already-lit flat chunks; no world ticks, entities or
        # neighbouring population work can explain losing these authored bytes.
        records = {}
        for cx, cz in ((x, z) for x in range(-1, 2) for z in range(-1, 2)):
            ids = bytearray(32768)
            for x in range(16):
                for z in range(16):
                    start = n.idx(x, 0, z)
                    ids[start:start + 65] = bytes([1 if dim == 0 else 87]) * 65
            tes = []
            if (cx, cz) == (0, 0):
                ids[n.idx(4, 65, 4)] = 54
                ids[n.idx(6, 65, 4)] = 63
                chest = n.chest_te(4, 65, 4, [(0, 264, 13, 0), (26, 257, 1, 42)])
                if profile.get("item_extra_tag"):
                    # Same extra-tag shape on the live chest's slot 0; the
                    # scalars stay identical so the golden tile check holds.
                    items = n.child(chest, "Items")
                    items.value[0].value.append(("tag", n.Compound(
                        [("display", n.Compound([("Name", n.String("Renamed"))]))])))
                if profile.get("item_shapes"):
                    n.child(chest, "Items").value[1:1] = item_shapes(1)
                tes = [chest,
                       n.sign_te(6, 65, 4, ["Old save", "Exact inventory", "Line three", "Forever"])]
            sky = bytearray(16384)
            for x in range(16):
                for z in range(16):
                    for y in range(65, 128):
                        i = n.idx(x, y, z)
                        sky[i >> 1] |= 15 << ((i & 1) * 4)
            hm = bytearray([65] * 256)
            if (cx, cz) == (0, 0):
                hm[4 * 16 + 4] = 66
            lv = n.Compound([
                ("Blocks", n.ByteArray(ids)), ("Data", n.ByteArray(bytes(16384))),
                ("SkyLight", n.ByteArray(sky)), ("BlockLight", n.ByteArray(bytes(16384))),
                ("HeightMap", n.ByteArray(hm)),
                ("Entities", n.List(profile["empty_list_type"], [])),
                ("TileEntities", n.List(n.TAG_COMPOUND if tes else profile["empty_list_type"], tes)),
                ("CaveWiiTileEntitiesComplete", n.Byte(1)),
                ("LastUpdate", n.Long(0 if version == "0.1.0-initial" else 42)),
                ("xPos", n.Int(cx)), ("zPos", n.Int(cz)),
                ("TerrainPopulated", n.Byte(1)),
                ("CaveWiiWallSignMetadataVersion", n.Byte(2))])
            region = cx >> 5, cz >> 5
            records.setdefault(region, {})[(cx & 31, cz & 31)] = zlib.compress(
                n.encode_root(n.Compound([("Level", lv)])))
        directory = world / ("region" if dim == 0 else "DIM-1/region")
        directory.mkdir(parents=True)
        for (rx, rz), chunks in records.items():
            (directory / f"r.{rx}.{rz}.mcr").write_bytes(n.pack_region(chunks))
    stats_dir = world.parent / "stats"
    if profile["stats"]:
        stats_dir.mkdir()
        head = b"cwstats 1\nprofile synthetic\nsaved 1234567890\ns 2010 123 456\ns 16777217 789 12\n"
        (stats_dir / "synthetic.cwstats").write_bytes(head +
            f"end 2 {zlib.crc32(head):08x}\n".encode())
    return stats_dir if profile["stats"] else None


def tree_hash(root):
    h = hashlib.sha256()
    for p in sorted(root.rglob("*")):
        require(not p.is_symlink(), "source contains a symlink")
        if p.is_file():
            h.update(p.relative_to(root).as_posix().encode())
            with p.open("rb") as f:
                for data in iter(lambda: f.read(1024 * 1024), b""):
                    h.update(data)
    return h.hexdigest()


def fixture_digest(world):
    # Freeze the authored NBT, not the host's zlib implementation or gzip OS
    # header. Compressed untouched payloads are compared before/after on the
    # SAME host separately, without this normalization.
    h = hashlib.sha256(gzip.decompress((world / "level.dat").read_bytes()))
    for record in regions(world):
        h.update(struct.pack(">iii", *record["key"]))
        h.update(record["raw"])
    return h.hexdigest()


def native_run(native, world, work, edit=False, stats=None, golden=False,
               mode=None):
    before = regions(world)
    plan, output = work / "plan.txt", work / "native-state.txt"
    plan.write_text("".join(f"{r['key'][0]} {r['region'][0]} {r['region'][1]} "
                            f"{r['key'][1]} {r['key'][2]}\n" for r in before))
    mode = mode or ("edit" if edit else "golden" if golden else "roundtrip")
    cmd = [str(native), str(world), str(plan), str(output), mode]
    if stats:
        cmd.append(str(stats))
    proc = subprocess.run(cmd, cwd=work, capture_output=True, timeout=600)
    (work / "native-private.log").write_bytes(proc.stdout + proc.stderr)
    diagnostics = os.environ.get("CW_OLDSAVES_DIAGNOSTICS")
    if diagnostics:
        dest = outside_repo(Path(diagnostics))
        dest.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(work / "native-private.log", dest / "native-private.log")
        if output.exists():
            shutil.copyfile(output, dest / "native-state.txt")
    require(proc.returncode == 0, "native reader/server failed: " +
            proc.stderr.decode(errors="replace")[-1500:])
    decoded = {}
    for line in output.read_text().splitlines():
        fields = line.split()
        if fields[0] == "C":
            decoded[tuple(map(int, fields[1:4]))] = int(fields[4], 16)
    require(len(decoded) == len(before), "native census missed chunks")
    for r in before:
        lv, crc = n.child(r["root"], "Level"), 0
        for name, size in ARRAYS:
            array = typed(lv, name, n.TAG_BYTE_ARRAY).value
            require(len(array) == size, "input chunk array length")
            crc = zlib.crc32(array, crc)
        require(decoded[r["key"]] == crc, "native decoded bytes changed")
    return before, output.read_text()


def canonical(tag):
    if tag.type == n.TAG_COMPOUND:
        return tag.type, {k: canonical(v) for k, v in tag.value}
    if tag.type == n.TAG_LIST:
        return tag.type, tag.elem, [canonical(t) for t in tag.value]
    return tag.type, tag.value


def inventory_slots(tag):
    require(tag.type == n.TAG_LIST, "inventory list type")
    slots = {}
    for item in tag.value:
        slot = typed(item, "Slot", n.TAG_BYTE).value
        require(slot not in slots, "duplicate inventory slot")
        slots[slot] = canonical(item)
    return slots


def compare_chunks(before, after, edit=False, allow_new=False, shapes=False):
    after = {r["key"]: r for r in after}
    old_keys = {r["key"] for r in before}
    require(old_keys <= set(after) if allow_new else set(after) == old_keys,
            "chunk set changed")
    untouched = 0
    for r in before:
        new = after[r["key"]]
        if edit and r["key"] == (0, 0, 0):
            old_lv, new_lv = n.child(r["root"], "Level"), n.child(new["root"], "Level")
            expected = bytearray(n.child(old_lv, "Blocks").value)
            expected[n.idx(12, 65, 12)] = 45
            require(n.child(new_lv, "Blocks").value == bytes(expected), "edited block lost")
            for name in ("Data", "TileEntities", "Entities"):
                require(canonical(n.child(old_lv, name)) == canonical(n.child(new_lv, name)),
                        "edited chunk lost " + name)
        elif shapes and r["key"] == (0, 0, 0):
            # PR-SAVE-B: the live chest's stacks were moved; check_item_shapes
            # checks TileEntities, everything else is unchanged.
            old_lv, new_lv = n.child(r["root"], "Level"), n.child(new["root"], "Level")
            for name in ("Blocks", "Data", "Entities"):
                require(canonical(n.child(old_lv, name)) == canonical(n.child(new_lv, name)),
                        "shapes chunk lost " + name)
        else:
            require(r["payload"] == new["payload"],
                    f"untouched compressed chunk changed at {r['key']}")
            untouched += 1
    return untouched


# chests.dat v1 on-disk layout (complex_block_archive.c): one format-version
# byte, then MAX_CHESTS big-endian (x,y,z) int32 positions, then
# MAX_CHESTS*MAX_CHEST_SLOTS six-byte rows (BE id uint16, BE durability uint16,
# count byte, nbt_record byte). Kept as an independent decoder, like the region
# reader, so it never leans on the C writer.
MAX_CHESTS = 256
MAX_CHEST_SLOTS = 54


def chest_row(world, position, slot=0):
    """Decode (id, durability, count, nbt_record) for the chests.dat row of the
    chest at `position` (x,y,z), slot `slot`; None if the chest is absent."""
    blob = (world / "chests.dat").read_bytes()
    heads = 1 + MAX_CHESTS * 12
    require(len(blob) == heads + MAX_CHESTS * MAX_CHEST_SLOTS * 6,
            "chests.dat length")
    for i in range(MAX_CHESTS):
        px, py, pz = struct.unpack_from(">iii", blob, 1 + i * 12)
        if (px, py, pz) != position:
            continue
        at = heads + (i * MAX_CHEST_SLOTS + slot) * 6
        iid, dur = struct.unpack_from(">HH", blob, at)
        return iid, dur, blob[at + 4], blob[at + 5]
    return None


def item_display_name(item):
    tag = n.child(item, "tag")
    display = n.child(tag, "display") if tag else None
    name = n.child(display, "Name") if display else None
    return name.value if name else None


def check_item_extra_tag(world, after, level_after):
    """PRSAVE: an item tag on a live chest/player stack survives losslessly and
    the flat chests.dat row is Beta's three-scalar form (handle byte 0)."""
    record = next(r for r in after if r["key"] == (0, 0, 0))
    tiles = typed(n.child(record["root"], "Level"), "TileEntities", n.TAG_LIST)
    chest = next(t for t in tiles.value
                 if n.child(t, "id").value == "Chest"
                 and n.child(t, "x").value == 4)
    slot0 = next(i for i in n.child(chest, "Items").value
                 if n.child(i, "Slot").value == 0)
    require(item_display_name(slot0) == "Renamed",
            "region TileEntities lost the extra item tag")
    require(n.child(slot0, "id").value == 264
            and n.child(slot0, "Count").value == 13,
            "region chest item scalars changed")
    inv = typed(n.path(level_after, "Data.Player"), "Inventory", n.TAG_LIST)
    inv0 = next(i for i in inv.value if n.child(i, "Slot").value == 0)
    require(item_display_name(inv0) == "Renamed",
            "level.dat Inventory lost the extra item tag")
    require(chest_row(world, (4, 65, 4), 0) == (264, 0, 13, 0),
            "chests.dat row 0 must be Beta's three scalars with handle byte 0")
    print("PASS item_extra_tag: chest+player tag kept (region + level.dat); "
          "chests.dat row (264,0,13,0)")


def beta_stack(item):
    """(id, Count, Damage) as Beta's ItemStack.readFromNBT reads it: an
    absent key is 0 (NBTTagCompound.java:113-128)."""
    return tuple((n.child(item, key).value if n.child(item, key) else 0)
                 for key in ("id", "Count", "Damage"))


def beta_slots(items):
    """Slot -> (id, Count, Damage); the last record for a Slot wins, as in
    Beta's readers (InventoryPlayer.java:281-288, TileEntityChest.java:79-82)."""
    slots = {}
    for item in items.value:
        slots[n.child(item, "Slot").value] = beta_stack(item)
    return slots


def check_item_shapes(world, after, level_before, level_after, state):
    """PR-SAVE-B: odd-shaped stacks load as ordinary stacks, move, and save as
    Beta's writer writes them (no refusal, nothing Beta keeps is lost)."""
    rows = [r.split() for r in state.splitlines() if r.startswith("N ")]
    player = {int(r[2]): tuple(map(int, r[3:7])) for r in rows if r[1] == "P"}
    require(player == {37: (280, 0, 0, 0), 38: (263, 7, 0, 0),
                       39: (264, 4, 0, 0), 40: (265, 0, 0, 0),
                       41: (0, 0, 0, 0)},
            "player odd shapes did not load as ordinary Beta stacks "
            "(id,count,damage,pinned): %r" % player)
    chests = [r for r in rows if r[1] == "C"]
    require(chests, "native reported no shapes chest")
    for r in chests:
        slot, got = int(r[3]), tuple(map(int, r[4:8]))
        # Slot 5 (id 0): Beta keeps a null-Item stack its own GUI cannot draw;
        # CaveWii keeps the pinned, verbatim placeholder, which holds no
        # items (N1STONE: Count 0, was a STONE x1 that could drop as stone).
        want = {1: (280, 0, 0, 0), 2: (263, 7, 0, 0), 3: (264, 4, 0, 0),
                4: (265, 0, 0, 0), 5: (1, 0, 0, 1)}[slot]
        require(got == want, "chest shape slot %d loaded as %r (id,count,damage,pinned)"
                % (slot, got))
    inv = typed(n.path(level_after, "Data.Player"), "Inventory", n.TAG_LIST)
    want = {k: v for k, v in beta_slots(n.path(level_before, "Data.Player.Inventory")).items()
            if k not in range(1, 6)}
    want.update({20: (280, 0, 0), 21: (263, 7, 0), 22: (264, 4, 0), 23: (265, 0, 0)})
    inventory_slots(inv)  # no duplicate Slot after the rewrite
    require(beta_slots(inv) == want,
            "level.dat Inventory after move: %r" % beta_slots(inv))
    by_slot = {n.child(i, "Slot").value: i for i in inv.value}
    require(n.child(by_slot[22], "Damage") is None and n.child(by_slot[23], "Count") is None,
            "moved records lost their own (absent-scalar) encoding")
    record = next(r for r in after if r["key"] == (0, 0, 0))
    tiles = typed(n.child(record["root"], "Level"), "TileEntities", n.TAG_LIST)
    chest = next(t for t in tiles.value
                 if n.child(t, "id").value == "Chest" and n.child(t, "x").value == 4)
    items = n.child(chest, "Items")
    slots = [n.child(i, "Slot").value for i in items.value]
    require(len(slots) == len(set(slots)), "chest Items has a duplicate Slot")
    require(beta_slots(items) == {0: (264, 13, 0), 26: (257, 1, 42),
                                  10: (280, 0, 0), 11: (263, 7, 0),
                                  12: (264, 4, 0), 13: (265, 0, 0),
                                  5: (0, 3, 0)},
            "region chest Items after move: %r" % beta_slots(items))
    id0 = next(i for i in items.value if n.child(i, "Slot").value == 5)
    require(canonical(id0) == canonical(shape_item(5, None, 3, 0)),
            "id-0 chest record not kept verbatim")
    print("PASS item_shapes: Count 0 / duplicate Slot / absent Damage / absent Count "
          "load as ordinary stacks, move and save (level.dat + region chest); "
          "player id-0 record dropped as Beta does; chest id-0 record kept")


def check_player_state(root, state, health_units=None, check_pose=True):
    rows = [row.split() for row in state.splitlines()]
    data = n.child(root, "Data")
    for name, label in (("Player", "P"), ("CaveWiiGuest", "G")):
        player = n.child(data, name)
        if player is None:
            if name == "CaveWiiGuest":
                require(not any(row[0] == label for row in rows), "unexpected guest")
            continue
        actual = next(row for row in rows if row[0] == label)
        expected_pos = [t.value for t in n.child(player, "Pos").value]
        expected_rot = [t.value for t in n.child(player, "Rotation").value]
        if check_pose:
            require(list(map(float, actual[1:6])) == expected_pos + expected_rot,
                    name + " runtime position/rotation changed")
        require(int(actual[6]) == n.child(player, "Dimension").value,
                name + " dimension changed")
        if health_units is not None:
            require(int(actual[7]) == health_units, name + " health changed")
        expected = {}
        for item in n.child(player, "Inventory").value:
            slot = n.child(item, "Slot").value
            runtime_slot = slot + 36 if slot < 9 else slot if slot < 36 else 108 - slot
            # Beta reader: absent key 0, last record per Slot wins, id 0 has
            # no Item and is skipped (InventoryPlayer.java:276-288).
            expected[runtime_slot] = beta_stack(item)
            if not expected[runtime_slot][0]:
                del expected[runtime_slot]
        got = {int(row[2]): tuple(map(int, row[3:6])) for row in rows
               if row[0] == "I" and row[1] == label and int(row[3])}
        require(got == expected, name + " runtime inventory changed")


def run_matrix(native, version, schema=False, oracle=None):
    with tempfile.TemporaryDirectory(prefix="cw-oldsaves-") as directory:
        work = Path(directory)
        world = work / "world"
        stats = make_fixture(world, version)
        fixture_hash = fixture_digest(world)
        profile = json.loads(FORMATS.read_text())[version]
        require(fixture_hash == profile["fixture_sha256"], "synthetic fixture drift")
        level_before = read_level(world)
        stats_before = (stats / "synthetic.cwstats").read_bytes() if stats else None
        shapes = bool(profile.get("item_shapes"))
        before, state = native_run(native, world, work, schema, stats, golden=True,
                                   mode="shapes" if shapes else None)
        check_player_state(level_before, state, health_units=120)
        after = beta_schema(world) if schema else regions(world)
        untouched = compare_chunks(before, after, schema, shapes=shapes)
        level_after = read_level(world)
        # Player and guest inventory/pose are asserted both in live state and
        # after save. Guest private bytes and hotbar must survive too.
        for who in ("Player", "CaveWiiGuest"):
            a, b = n.path(level_before, "Data." + who), n.path(level_after, "Data." + who)
            if a is None:
                require(b is None, "absent historical guest appeared")
                continue
            keys = ["Pos", "Rotation", "Dimension", "Inventory"]
            if who == "CaveWiiGuest":
                keys += ["CaveWiiHotbar", "CaveWiiPrivate", "CaveWiiWindow", "CaveWiiGuestSchema"]
            for key in keys:
                x, y = n.child(a, key), n.child(b, key)
                if key == "Inventory":
                    if shapes and who == "Player":
                        continue  # moved on purpose; check_item_shapes
                    require(inventory_slots(x) == inventory_slots(y),
                            who + " persisted inventory slots changed")
                    continue
                require((x is None and y is None) or
                        (x is not None and y is not None and canonical(x) == canonical(y)),
                        who + " persisted " + key + " changed")
        if stats:
            require((stats / "synthetic.cwstats").read_bytes() == stats_before,
                    "stats changed across native read/save")
        if profile.get("item_extra_tag"):
            check_item_extra_tag(world, after, level_after)
        if shapes:
            check_item_shapes(world, after, level_before, level_after, state)
        oracle_count = 0
        if oracle:
            for file in sorted(world.rglob("*.mcr")):
                proc = subprocess.run([str(oracle), str(file)], capture_output=True, timeout=60)
                require(proc.returncode == 0, "oracle load rejected: " + proc.stderr.decode(errors="replace"))
                match = re.fullmatch(rb"mc173 loaded (\d+) chunks\s*", proc.stdout)
                require(match, "oracle did not report its chunk count")
                oracle_count += int(match[1])
            require(oracle_count == len(after), "oracle did not load every exported chunk")
        print(f"PASS {version}: {len(before)} decoded chunks; {untouched} untouched payloads; "
              f"player, inventory, chest/sign, guest, stats; "
              f"schema={'yes' if schema else 'not requested'} "
              f"oracle={oracle_count if oracle else 'not requested'}")


def outside_repo(path):
    resolved = path.resolve()
    # Neither Path.is_relative_to (Python 3.9+) nor relative_to (which calls
    # is_relative_to internally on Python 3.12): plain parents membership,
    # the same test on every Python 3.
    if resolved != REPO and REPO not in resolved.parents:
        return resolved
    raise ValueError("private output must be outside checkout")


def real_worlds(native):
    roots = []
    for variable in ("CW_REAL_WORLDS_DIR", "CW_WII_SNAPSHOTS_DIR"):
        roots += [(variable, Path(p)) for p in os.environ.get(variable, "").split(os.pathsep) if p]
    if not roots:
        print("SKIP: set CW_REAL_WORLDS_DIR / CW_WII_SNAPSHOTS_DIR for PRIVATE local inputs")
        return 77
    report_value = os.environ.get("CW_OLDSAVES_RESULT")
    require(report_value, "CW_OLDSAVES_RESULT outside checkout is required")
    require(Path(report_value).is_absolute(), "CW_OLDSAVES_RESULT must be absolute")
    report = outside_repo(Path(report_value))
    report.parent.mkdir(parents=True, exist_ok=True)
    found = set()
    for variable, root in roots:
        require(root.is_dir(), "configured source root absent")
        if (root / "level.dat").is_file():
            found.add(root.resolve())
        elif variable == "CW_REAL_WORLDS_DIR":
            for pattern in ("*/level.dat", "*/*/level.dat"):
                found.update(p.parent.resolve() for p in root.glob(pattern) if p.is_file())
        else:
            # level.dat identifies a world regardless of snapshot folder names.
            found.update(p.parent.resolve() for p in root.rglob("level.dat")
                         if p.is_file())
    rows, failures, skipped, checked = [], 0, 0, 0
    original_diagnostics = os.environ.get("CW_OLDSAVES_DIAGNOSTICS")
    for index, source in enumerate(sorted(found)):
        os.environ["CW_OLDSAVES_DIAGNOSTICS"] = str(report.parent / "private-diagnostics" / f"world-{index:03}")
        if any(source.rglob("*.mca")):
            rows.append(dict(world=str(source), status="SKIP", cause="Anvil .mca"))
            skipped += 1
            continue
        source_before = tree_hash(source)
        try:
            root = read_level(source)
            require(n.path(root, "Data.version").value == 19132, "not McRegion version 19132")
            with tempfile.TemporaryDirectory(prefix="cw-oldsaves-private-") as directory:
                work = outside_repo(Path(directory))
                world = work / "world"
                shutil.copytree(source, world, copy_function=shutil.copyfile)
                level_before = read_level(world)
                before, state = native_run(native, world, work)
                require(before, "world contains no McRegion chunks")
                checked += 1
                errors = []
                payloads_ok = False
                try:
                    compare_chunks(before, regions(world), allow_new=True)
                    payloads_ok = True
                except ValueError as exc:
                    errors.append(str(exc))
                # A real save may legitimately need Beta's collision push-up
                # during login. Persisted pose is still compared exactly below;
                # runtime pose is retained in the private native-state log.
                for check in (lambda: check_player_state(level_before, state, check_pose=False),
                              lambda: compare_level_roundtrip(level_before, read_level(world))):
                    try:
                        check()
                    except ValueError as exc:
                        errors.append(str(exc))
                # Apart from clock/size and explicit save-version migrations,
                # the existing tree must not lose a value. Current extension
                # additions are allowed; existing unrelated values are exact.
                failures += bool(errors)
                rows.append(dict(world=str(source), status="FAIL" if errors else "PASS",
                                 cause="; ".join(errors), native_load="PASS", chunks=len(before),
                                 untouched_payloads="PASS" if payloads_ok else "FAIL",
                                 source_release="unknown (schema tags are not release IDs)"))
        except Exception as exc:
            failures += 1
            # Preserve private diagnostics outside the repository, including
            # source names only in this explicitly local report.
            rows.append(dict(world=str(source), status="FAIL", cause=str(exc)))
        finally:
            if tree_hash(source) != source_before:
                failures += 1
                rows.append(dict(world=str(source), status="FAIL", cause="source hash changed"))
        report.write_text(json.dumps(rows, indent=2) + "\n")
    report.write_text(json.dumps(rows, indent=2) + "\n")
    if original_diagnostics is None:
        os.environ.pop("CW_OLDSAVES_DIAGNOSTICS", None)
    else:
        os.environ["CW_OLDSAVES_DIAGNOSTICS"] = original_diagnostics
    print(f"PRIVATE corpus: {len(found)} worlds; {checked} McRegion worlds checked; "
          f"{failures} failures; {skipped} Anvil skips. "
          "Per-world names/results are only in CW_OLDSAVES_RESULT.")
    if failures:
        return 1
    if not checked:
        if found and skipped == len(found):
            print("SKIP: all discovered worlds are Anvil (.mca); no McRegion worlds checked")
            return 77
        print("FAIL: no McRegion worlds checked in configured inputs; no worlds discovered")
        return 1
    return 0


def compare_level(a, b, path=""):
    if path.endswith(".Inventory"):
        require(inventory_slots(a) == inventory_slots(b), "level inventory changed: " + path)
        return
    if a.type == n.TAG_COMPOUND and b.type == n.TAG_COMPOUND:
        errors = []
        for key, value in a.value:
            here = path + "." + key
            if here in (".Data.LastPlayed", ".Data.SizeOnDisk", ".Data.CaveWiiSaveVersion",
                        ".Data.CaveWiiDeathTxCounter"):
                continue
            other = n.child(b, key)
            if other is None:
                errors.append("level value lost: " + here)
                continue
            try:
                compare_level(value, other, here)
            except ValueError as exc:
                errors.append(str(exc))
        require(not errors, "; ".join(errors))
    else:
        require(canonical(a) == canonical(b), "level value changed: " + path)


def compare_level_roundtrip(before, after):
    expected = copy.deepcopy(before)
    data = n.child(expected, "Data")
    for who in ("Player", "CaveWiiGuest"):
        old, new = n.child(data, who), n.path(after, "Data." + who)
        if old is None or new is None or n.child(old, "CaveWiiHealth"):
            continue
        raw, marker, half = n.child(old, "Health"), n.child(new, "CaveWiiHealth"), n.child(new, "Health")
        if not (raw and marker and half and
                raw.type == marker.type == half.type == n.TAG_SHORT):
            continue
        # level_archive.c's documented legacy encoding: template-born players
        # lack Beta's three birth tags; >20 is old CaveWii units even on an
        # imported Beta-born player checkpointed by a pre-fix build. Require
        # exact units in the new marker; never permit a heal or loss here.
        legacy = (who == "CaveWiiGuest" or raw.value > 20 or
                  not any(n.child(old, key) for key in ("Score", "Sleeping", "SleepTimer")))
        if not legacy:
            continue
        # Documented pre-health-marker migration: the exact units must agree.
        # Old raw 20 means full health under the existing legacy classifier.
        units_match = marker.value == raw.value or (raw.value == 20 and marker.value == 160)
        if units_match and half.value == (marker.value + 7) // 8:
            put(old, "Health", copy.deepcopy(half))
    compare_level(expected, after)


def position_repro(native):
    """Minimal synthetic reproducer for the protected production findings."""
    with tempfile.TemporaryDirectory(prefix="cw-oldsaves-repro-") as directory:
        work = Path(directory)
        world = work / "world"
        make_fixture(world, "current")
        before = read_level(world)
        player = n.path(before, "Data.Player")
        put(player, "Pos", n.List(n.TAG_DOUBLE, map(n.Double, (8.1, 67.0, 8.75))))
        put(player, "Motion", n.List(n.TAG_DOUBLE, map(n.Double, (0.125, -0.25, 0.5))))
        put(player, "OnGround", n.Byte(1))
        write_level(world, before)
        records, state = native_run(native, world, work)
        after = read_level(world)
        compare_chunks(records, regions(world))
        print(next(line for line in state.splitlines() if line.startswith("P ")))
        failures = 0
        for key in ("Pos", "Motion", "OnGround"):
            a, b = n.path(before, "Data.Player." + key), n.path(after, "Data.Player." + key)
            def value(tag):
                return [x.value for x in tag.value] if tag.type == n.TAG_LIST else tag.value
            changed = canonical(a) != canonical(b)
            failures += changed
            print(f"{'FAIL' if changed else 'PASS'} {key}: {value(a)} -> {value(b)} (zero ticks)")
        return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("matrix", "schema", "real", "repro"))
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--case", default="current")
    parser.add_argument("--oracle", type=Path)
    args = parser.parse_args()
    if args.mode == "real":
        return real_worlds(args.native.resolve())
    if args.mode == "repro":
        return position_repro(args.native.resolve())
    run_matrix(args.native.resolve(), args.case, args.mode == "schema", args.oracle)
    return 0


if __name__ == "__main__":
    sys.exit(main())
