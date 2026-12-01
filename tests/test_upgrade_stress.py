"""UPGSTRESS: the "UPG Stress" fixture and the exact upgrade comparison tool.

Controls for tools/upgrade_stress_world.py and tools/upgrade_stress_compare.py:
an identical copy passes; every loss (item damage, chest slot, entity, guest
slot, one coal, a moved then missing wolf, a dropped stack, a statistic going
down, a changed sidecar byte, an unexpected file, ...) fails with its exact
path; every allowed rule fails one step past its stated bound.

Native legs (skipped without the variable, never silently passed):
  CW_UPGSTRESS_NATIVE=<test_upgstress_native>   the real archive + server code
      opens the fixture with a Wii-sized load square, joins the guest, runs
      the production entity / item / furnace / spawner ticks and leaves
      through Save and quit, twice; then a control with a larger square.
  CW_UPGSTRESS_OLDSAVES_NATIVE=<test_oldsaves_native>   live inventories.
  The same CW_UPGSTRESS_NATIVE also runs the #43 reader leg
      (upgrade_stress_compare.inspect, "inspect" mode of the driver): RED
      cases the comparator alone passes -- a truncated sidecar (both kinds,
      both dimensions, with and without a valid backup), a stats row with
      trailing junk, a chest record moved to another chunk, a skipped entity
      row -- and the comparator's own level.dat_old SizeOnDisk bound; the
      known #43 guest refusal (Nether chest window, GUESTWIN) is reported as
      that expected failure with its exact reason.
"""
import gzip
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tools/tutorial_world"))
import worldgen_lib as n  # noqa: E402
import oldsaves  # noqa: E402
import upgrade_stress_compare as cmp  # noqa: E402
import upgrade_stress_world as gen  # noqa: E402

NAME = "UPG Stress"
VX = gen.VAULT_X


def world_of(root):
    return Path(root) / "saves" / NAME


def edit_level(root, fn, file="level.dat"):
    path = world_of(root) / file
    tree = n.decode_root(gzip.decompress(path.read_bytes()))[1]
    fn(n.child(tree, "Data"))
    path.write_bytes(gzip.compress(n.encode_root(tree), mtime=0))


def edit_region(root, dim, cx, cz, fn):
    """fn(records: {(lx, lz): root Tag}) may edit, add or delete chunks."""
    directory = world_of(root) / ("region" if dim == 0 else "DIM-1/region")
    file = directory / n.region_file_name(cx, cz)
    records = ({k: v[0] for k, v in n.read_region(file.read_bytes()).items()}
               if file.exists() else {})
    fn(records)
    file.write_bytes(n.pack_region(
        {k: zlib.compress(n.encode_root(v)) for k, v in records.items()}))


def edit_chunk(root, dim, cx, cz, fn):
    edit_region(root, dim, cx, cz, lambda records: fn(
        n.child(records[(cx & 31, cz & 31)], "Level")))


def edit_stats(root, name, fn):
    """fn(list of record/header lines without the end line) -> new list."""
    path = Path(root) / "stats" / name
    lines = [line for line in path.read_text().split("\n")
             if line and not line.startswith("end ")]
    body = "".join(line + "\n" for line in fn(lines)).encode()
    count = sum(1 for line in body.decode().split("\n") if line[:2] in ("s ", "a "))
    path.write_bytes(body + ("end %d %08x\n" % (count, zlib.crc32(body))).encode())


def bump(lines, record, delta):
    out = []
    for line in lines:
        if line.startswith(record + " "):
            parts = line.split()
            parts[2] = str(int(parts[2]) + delta)
            line = " ".join(parts)
        out.append(line)
    assert out != lines
    return out


def entities_of(level):
    return n.child(level, "Entities").value


def find(level, kind, test=lambda e: True):
    rows = [e for e in entities_of(level)
            if n.child(e, "id").value == kind and test(e)]
    assert len(rows) == 1, (kind, len(rows))
    return rows[0]


def tile(level, x, y, z):
    for te in n.child(level, "TileEntities").value:
        if tuple(n.child(te, k).value for k in "xyz") == (x, y, z):
            return te
    raise KeyError((x, y, z))


def slot_of(items, slot):
    for item in items.value:
        if n.child(item, "Slot").value == slot:
            return item
    raise KeyError(slot)


def set_value(tag, value):
    tag.value = value


class UpgradeStress(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="cw-upgstress-")
        cls.base = Path(cls.temp.name) / "base"
        cls.manifest = gen.make_set(cls.base, ("nether",))[0]
        cls.world = cmp.World(world_of(cls.base))

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def copy(self, source=None):
        work = Path(tempfile.mkdtemp(prefix="case-", dir=self.temp.name))
        shutil.copytree(source or self.base, work / "root")
        return work / "root"

    def run_compare(self, after, before=None, **kw):
        kw.setdefault("fixture", True)
        return cmp.compare(before or self.base, after, **kw)

    def assert_only_fails(self, report, *patterns):
        """Every FAIL line matches one pattern and every pattern is hit."""
        self.assertTrue(report.fails, "expected a FAIL")
        hit = set()
        for path, before, after, cause in report.fails:
            line = "%s: %s -> %s [%s]" % (path, before, after, cause)
            match = [p for p in patterns if re.search(p, line)]
            self.assertTrue(match, "unexpected FAIL " + line)
            hit.update(match)
        self.assertEqual(hit, set(patterns), report.text())

    def assert_pass(self, report, rules=None):
        self.assertEqual(report.fails, [], report.text())
        if rules is not None:
            self.assertEqual(set(report.allowed), set(rules), report.text())

    # ---- the fixture -----------------------------------------------------
    def all_fields(self):
        return [self.world.level] + list(self.world.tiles.values()) + [
            e.fields for e in self.world.entities]

    def test_every_beta_id_is_covered(self):
        ids = set()
        for fields in self.all_fields():
            ids.update(v[1] for p, v in fields.items()
                       if p.endswith(".id") and v[0] == "short" and v[1])
        self.assertEqual(len(gen.ALL_ITEM_IDS), 202)
        self.assertEqual(sorted(set(gen.ALL_ITEM_IDS) - ids), [])
        self.assertEqual(sorted(ids - set(gen.ALL_ITEM_IDS)), [])

    def test_ids_exist_in_the_game_item_table(self):
        blocks = (ROOT / "source/block/blocks.c").read_text(encoding="utf-8", errors="replace")
        items = (ROOT / "source/item/items.c").read_text(encoding="utf-8", errors="replace")
        header = (ROOT / "source/item/item_types.h").read_text(encoding="utf-8", errors="replace")
        have = {int(m) for m in re.findall(r"\bblocks\[(\d+)\]\s*=\s*&", blocks)}
        have |= {int(m) for m in re.findall(r"\bitems\[(\d+)\]\s*=\s*&", items)}
        for macro in re.findall(r"\bitems\[(ITEM_RECORD_\w+)\]\s*=\s*&", items):
            value = re.search(r"\b%s\s*=\s*(\d+)" % macro, header)
            self.assertTrue(value, macro)
            have.add(int(value.group(1)))
        self.assertEqual(sorted(set(gen.ALL_ITEM_IDS) - have), [])

    def test_stack_rules(self):
        for fields in self.all_fields():
            for path, value in fields.items():
                if not path.endswith(".id") or value[0] != "short" or not value[1]:
                    continue
                iid = value[1]
                count = fields[path[:-2] + "Count"][1]
                damage = fields[path[:-2] + "Damage"][1]
                self.assertTrue(1 <= count <= gen.MAX_STACK[iid], (path, iid, count))
                if iid in gen.MAX_DAMAGE:
                    self.assertLess(damage, gen.MAX_DAMAGE[iid], path)

    def test_every_holder_is_full(self):
        level = self.world.level
        for who in ("Player", "CaveWiiGuest"):
            slots = {p for p in level if re.fullmatch(
                r"Data\.%s\.Inventory\[slot=\d+\]\.id" % who, p)}
            self.assertEqual(len(slots), 40, who)
        self.assertEqual(level["Data.CaveWiiGuest.Dimension"], ("int", -1))
        self.assertEqual(level["Data.CaveWiiGuest.CaveWiiHotbar"], ("int", 6))
        self.assertEqual(level["Data.Player.SpawnX"], ("int", 4))
        self.assertEqual(level["Data.CaveWiiGuest.CaveWiiPrivate[stack=4].id"],
                         ("short", 264))
        want = {"Chest": 27, "Trap": 9}
        kinds = {}
        for (dim, x, y, z, kind), fields in self.world.tiles.items():
            kinds[(dim, kind)] = kinds.get((dim, kind), 0) + 1
            if kind in want:
                self.assertEqual(sum(1 for p in fields if p.endswith(".id")),
                                 want[kind], (dim, x, y, z))
        self.assertEqual(kinds, {
            (0, "Chest"): 11, (0, "Furnace"): 3, (0, "Trap"): 2,
            (0, "RecordPlayer"): 1, (0, "Music"): 4, (0, "MobSpawner"): 4,
            (0, "Sign"): 6, (-1, "Chest"): 3, (-1, "Furnace"): 1,
            (-1, "Sign"): 1})
        census = {}
        for e in self.world.entities:
            census[e.kind] = census.get(e.kind, 0) + 1
        self.assertEqual(census, {
            "Item": 7, "Minecart": 3, "Boat": 1, "Painting": 8, "Sheep": 17,
            "Pig": 2, "Cow": 2, "Chicken": 2, "Wolf": 2, "Creeper": 2,
            "Skeleton": 1})
        self.assertEqual(sorted(self.world.maps),
                         ["idcounts.dat", "map_0.dat", "map_1.dat", "map_2.dat"])
        self.assertEqual(self.world.stack_count(), 523)
        self.assertEqual(len(self.world.chunks), 2 * 13 * 13)
        for line in gen.SIGN_TEXTS[0]:
            self.assertEqual(len(line), 15)
        self.assertEqual(sorted(p.name for p in (self.base / "stats").iterdir()),
                         ["player1.cwstats", "player2.cwstats"])

    def test_nothing_near_a_player_can_tick(self):
        # Entities and spawners: 4 chunks from the players' chunk (0,0), i.e.
        # resident in a 5-chunk square but never inside a fully loaded
        # 32-block neighbourhood.
        for e in self.world.entities:
            self.assertEqual((int(e.pos[0] // 16), int(e.pos[2] // 16))[0], 4, e.label())
        for (dim, x, y, z, kind), fields in self.world.tiles.items():
            if kind == "MobSpawner":
                self.assertEqual(x >> 4, 4)
            if kind == "Furnace":
                # Idle by Beta's rule: not burning, and it cannot start.
                self.assertEqual(fields["BurnTime"], ("short", 0))
                self.assertEqual(fields["CookTime"], ("short", 0))
                chunk = self.world.chunks[(dim, x >> 4, z >> 4)]
                self.assertEqual(chunk["Blocks"][n.idx(x & 15, y, z & 15)], 61)
                fuel = "Items[slot=1].id" in fields
                smeltable = fields.get("Items[slot=0].id", ("short", 0))[1] in (
                    14, 15, 56, 12, 319, 349, 4, 337, 81, 17)   # FurnaceRecipes:15-24
                self.assertFalse(fuel and smeltable, (dim, x, y, z))
        for (dim, cx, cz) in self.world.chunks:
            self.assertLessEqual(max(abs(cx), abs(cz)), gen.AUTHORED_RADIUS)
        self.assertGreater(gen.AUTHORED_RADIUS, gen.VIEW_RADIUS_WII)

    def test_fixture_is_deterministic_and_variants_build(self):
        with tempfile.TemporaryDirectory(prefix="cw-upgstress-b-") as tmp:
            out = Path(tmp)
            gen.make_set(out, ("nether", "overworld", "longname"), "0.1.0")
            self.assertEqual(len(gen.LONG_NAME), 32)
            again = cmp.World(out / "saves" / gen.LONG_NAME)
            self.assertEqual(again.level["Data.LevelName"], ("string", gen.LONG_NAME))
            ow = oldsaves.read_level(out / "saves/UPG Stress OW")
            self.assertEqual(n.path(ow, "Data.CaveWiiGuest.Dimension").value, 0)
            # A non-zero window record: WINDOWC_CHEST, WINDOW_TYPE_CHEST and
            # the position of a real single chest of that world.
            window = n.path(ow, "Data.CaveWiiGuest.CaveWiiWindow").value
            self.assertEqual(struct.unpack(">8i", window), (3, 0, 15, 64, 2, 0, 0, 0))
            chest = cmp.World(out / "saves/UPG Stress OW").tiles[(0, 15, 64, 2, "Chest")]
            self.assertEqual(sum(1 for k in chest if k.endswith(".id")), 27)
            # 0.1.0 template vs 0.1.1: only the two unconditional sleep tags,
            # which is exactly rule SLEEP-TAGS.
            report = cmp.compare(out, self.base, worlds=[NAME], fixture=True)
            self.assert_pass(report, {"SLEEP-TAGS"})
            self.assertEqual(len(report.allowed["SLEEP-TAGS"]), 2)
        with tempfile.TemporaryDirectory(prefix="cw-upgstress-c-") as tmp:
            gen.make_set(Path(tmp), ("nether",))
            self.assert_pass(cmp.compare_bytes(self.base, tmp), set())

    # ---- identical ----------------------------------------------------------
    def test_identical_passes(self):
        after = self.copy()
        self.assert_pass(self.run_compare(after), set())
        self.assert_pass(cmp.compare(self.base, after, fixture=False), set())
        self.assertEqual(cmp.main([str(self.base), str(after), "--fixture"]), 0)
        # A world folder or a saves folder is accepted as well as a data root.
        self.assert_pass(cmp.compare(self.base / "saves", after / "saves"), set())
        self.assert_pass(cmp.compare(world_of(self.base), world_of(after)), set())

    # ---- losses: every one of these must fail ----------------------------------
    def test_changed_item_damage_fails(self):
        after = self.copy()
        edit_level(after, lambda data: set_value(n.child(slot_of(
            n.path(data, "Player.Inventory"), 0), "Damage"), 778))
        report = self.run_compare(after)
        self.assert_only_fails(
            report, r"^UPG Stress/level\.dat:Data\.Player\.Inventory\[slot=0\]\.Damage: "
                    r"short 777 -> short 778 \[value changed\]$")
        self.assertEqual(cmp.main([str(self.base), str(after), "--fixture"]), 1)

    def test_missing_chest_slot_fails(self):
        after = self.copy()

        def drop(level):
            items = n.child(tile(level, 6, 64, 2), "Items")
            items.value.remove(slot_of(items, 13))
        edit_chunk(after, 0, 0, 0, drop)
        self.assert_only_fails(
            self.run_compare(after),
            r"^UPG Stress/dim0/te\[Chest @6,64,2\]:Items\[slot=13\](\{\}|\.(id|Count|Damage|Slot)): "
            r".* -> \(absent\) \[missing after\]$")

    def test_dropped_entity_fails(self):
        after = self.copy()
        edit_chunk(after, 0, 4, 0, lambda level: entities_of(level).remove(
            find(level, "Sheep", lambda e: n.child(e, "Color").value == 5
                 and not n.child(e, "Sheared").value)))
        self.assert_only_fails(
            self.run_compare(after),
            r"^UPG Stress/dim0/entity\[Sheep colour 5 @76\.50,64\.00,5\.50\]: entity -> "
            r"\(absent\) \[entity missing after\]$")

    def test_changed_guest_slot_fails(self):
        after = self.copy()
        edit_level(after, lambda data: set_value(n.child(slot_of(
            n.path(data, "CaveWiiGuest.Inventory"), 103), "id"), 302))
        self.assert_only_fails(
            self.run_compare(after),
            r"^UPG Stress/level\.dat:Data\.CaveWiiGuest\.Inventory\[slot=103\]\.id: "
            r"short 298 -> short 302 \[value changed\]$")

    def test_one_coal_gone_fails(self):
        after = self.copy()
        edit_chunk(after, 0, 1, 0, lambda level: set_value(n.child(slot_of(n.child(
            tile(level, 21, 64, 2), "Items"), 1), "Count"), 19))
        self.assert_only_fails(
            self.run_compare(after),
            r"^UPG Stress/dim0/te\[Furnace @21,64,2\]:Items\[slot=1\]\.Count: "
            r"byte 20 -> byte 19 \[value changed\]$")

    def test_furnace_may_not_run(self):
        after = self.copy()

        def run(level):          # a "legal" smelt: 1 ore -> 1 ingot, timers move
            te = tile(level, 22, 64, 2)
            items = n.child(te, "Items")
            n.child(slot_of(items, 0), "Count").value = 63
            n.child(slot_of(items, 2), "Count").value = 11
            oldsaves.put(te, "BurnTime", n.Short(100))
            oldsaves.put(te, "CookTime", n.Short(5))
            blocks = bytearray(n.child(level, "Blocks").value)
            blocks[n.idx(22 - 16, 64, 2)] = 62
            oldsaves.put(level, "Blocks", n.ByteArray(blocks))
        edit_chunk(after, 0, 1, 0, run)
        self.assert_only_fails(
            self.run_compare(after),
            r"te\[Furnace @22,64,2\]:Items\[slot=0\]\.Count: byte 64 -> byte 63",
            r"te\[Furnace @22,64,2\]:Items\[slot=2\]\.Count: byte 10 -> byte 11",
            r"te\[Furnace @22,64,2\]:BurnTime: short 0 -> short 100",
            r"te\[Furnace @22,64,2\]:CookTime: short 0 -> short 5",
            r"dim0/block\(22,64,2\): id 61 meta \d+ -> id 62 meta \d+ \[block changed\]")

    def test_wolf_moved_then_gone_fails_on_every_leg(self):
        moved = self.copy()
        host_wolf = lambda e: n.child(e, "Owner").value == gen.WOLF_HOST
        edit_chunk(moved, 0, 4, 0, lambda level: oldsaves.put(
            find(level, "Wolf", host_wolf), "Pos", n.List(n.TAG_DOUBLE, [
                n.Double(VX + 12.5), n.Double(64.0), n.Double(12.5)])))
        # Leg 1: it moved one block.
        self.assert_only_fails(
            self.run_compare(moved),
            r"entity\[Wolf owner 'Local Player' @76\.50,64\.00,11\.50\]:Pos\[2\]: "
            r"double 11\.5 -> double 12\.5 \[value changed\]")
        # Leg 2, with the moved save as the baseline: it is gone.
        gone = self.copy(moved)
        edit_chunk(gone, 0, 4, 0, lambda level: entities_of(level).remove(
            find(level, "Wolf", host_wolf)))
        self.assert_only_fails(
            self.run_compare(gone, before=moved),
            r"entity\[Wolf owner 'Local Player' @76\.50,64\.00,12\.50\]: entity -> "
            r"\(absent\) \[entity missing after\]")
        # ... and against the first baseline too.
        self.assert_only_fails(
            self.run_compare(gone),
            r"entity\[Wolf owner 'Local Player' @76\.50,64\.00,11\.50\]: entity -> \(absent\)")

    def test_dropped_stack_gone_fails_whatever_the_clock_says(self):
        after = self.copy()
        edit_level(after, lambda data: oldsaves.put(data, "Time", n.Long(7000)))
        edit_chunk(after, 0, 4, 1, lambda level: entities_of(level).remove(
            find(level, "Item", lambda e: n.path(e, "Item.id").value == 264)))
        self.assert_only_fails(
            self.run_compare(after),
            r"entity\[Item item 264 x64 damage 0 @66\.50,64\.12,18\.50\]: entity -> "
            r"\(absent\) \[entity missing after\]")

    def test_entity_tick_state_and_writer_tags_fail(self):
        after = self.copy()

        def tick(level):
            item = find(level, "Item", lambda e: n.path(e, "Item.id").value == 35)
            oldsaves.put(item, "Age", n.Short(n.child(item, "Age").value + 1))
            cart = find(level, "Minecart", lambda e: n.child(e, "Type").value == 2)
            oldsaves.put(cart, "Fuel", n.Short(2399))
            plain = find(level, "Minecart", lambda e: n.child(e, "Type").value == 0)
            oldsaves.put(plain, "CaveWiiRuntimeId", n.Int(7))
            oldsaves.put(plain, "Health", n.Short(0))
            boat = find(level, "Boat")
            oldsaves.put(boat, "OnGround", n.Byte(0))
        edit_chunk(after, 0, 4, 1, tick)

        def mobs(level):
            hen = [e for e in entities_of(level) if n.child(e, "id").value == "Chicken"][0]
            oldsaves.put(hen, "Rotation", n.List(n.TAG_FLOAT, [n.Float(1), n.Float(0)]))
            x, y, z = (t.value for t in n.child(hen, "Pos").value)
            entities_of(level).append(gen.beta_entity("Item", x, y + 0.125, z, extra=[
                ("Health", n.Short(5)), ("Age", n.Short(3)),
                ("Item", n.item_tag(None, 344, 1, 0))]))
            oldsaves.put(find(level, "Painting", lambda e: n.child(
                e, "Motive").value == "Bomb"), "Motive", n.String("Kebab"))
            oldsaves.put(find(level, "Skeleton"), "Health", n.Short(19))
        edit_chunk(after, 0, 4, 0, mobs)
        edit_chunk(after, 0, 4, 1, lambda level: oldsaves.put(
            tile(level, VX + 6, 64, 27), "Delay", n.Short(199)))
        self.assert_only_fails(
            self.run_compare(after),
            r"entity\[Item item 35 x17 damage 14 @.*\]:Age: short 40 -> short 41",
            r"entity\[Minecart type 2 @.*\]:Fuel: short 2400 -> short 2399",
            r"entity\[Minecart type 0 @.*\]:CaveWiiRuntimeId: \(absent\) -> int 7 "
            r"\[not in the allowed list \(new\)\]",
            r"entity\[Minecart type 0 @.*\]:Health: \(absent\) -> short 0",
            r"entity\[Boat @.*\]:OnGround: byte 1 -> byte 0",
            r"entity\[Chicken @.*\]:Rotation\[0\]: float 0\.0 -> float 1\.0",
            r"entity\[Item item 344 x1 damage 0 @.*\]: \(absent\) -> entity "
            r"\[entity not in the allowed list \(new\)\]",
            r"entity\[Painting Bomb @.*\]: entity -> \(absent\)",
            r"entity\[Painting Kebab @.*\]: \(absent\) -> entity",
            r"entity\[Skeleton @.*\]:Health: short 20 -> short 19",
            r"te\[MobSpawner @70,64,27\]:Delay: short 200 -> short 199")

    def test_guest_private_stack_and_hotbar(self):
        after = self.copy()

        def edit(data):
            guest = n.child(data, "CaveWiiGuest")
            blob = bytearray(n.child(guest, "CaveWiiPrivate").value)
            blob[4 * 5 + 4] = 2            # cursor stack count 3 -> 2
            oldsaves.put(guest, "CaveWiiPrivate", n.ByteArray(blob))
            oldsaves.put(guest, "CaveWiiHotbar", n.Int(0))
            window = bytearray(n.child(guest, "CaveWiiWindow").value)
            window[3] = 1
            oldsaves.put(guest, "CaveWiiWindow", n.ByteArray(window))
            oldsaves.put(guest, "Rotation", n.List(n.TAG_FLOAT, [n.Float(0), n.Float(30)]))
        edit_level(after, edit)
        self.assert_only_fails(
            self.run_compare(after),
            r"CaveWiiGuest\.CaveWiiPrivate\[stack=4\]\.Count: short 3 -> short 2",
            r"CaveWiiGuest\.CaveWiiHotbar: int 6 -> int 0",
            r"CaveWiiGuest\.CaveWiiWindow: bytes\[32\]",
            r"CaveWiiGuest\.Rotation\[0\]: float -45\.0 -> float 0\.0")

    def test_tile_entity_field_changes(self):
        after = self.copy()

        def edit(level):
            oldsaves.put(tile(level, 2, 64, 4), "Text4", n.String("!?#$%&()*+,-./"))
            oldsaves.put(tile(level, 2, 64, 12), "Record", n.Int(0))
            oldsaves.put(tile(level, 2, 64, 15), "note", n.Byte(8))
        edit_chunk(after, 0, 0, 0, edit)
        edit_chunk(after, 0, 4, 1, lambda level: oldsaves.put(
            tile(level, VX + 6, 64, 27), "EntityId", n.String("Pig")))
        edit_chunk(after, -1, 0, 0, lambda level: set_value(n.child(slot_of(n.child(
            tile(level, 4, 64, 2), "Items"), 0), "Count"), 1))
        self.assert_only_fails(
            self.run_compare(after),
            r"dim0/te\[Sign @2,64,4\]:Text4: ",
            r"dim0/te\[RecordPlayer @2,64,12\]:Record: int 2256 -> int 0",
            r"dim0/te\[Music @2,64,15\]:note: byte 7 -> byte 8",
            r"dim0/te\[MobSpawner @70,64,27\]:EntityId: string 'Zombie' -> string 'Pig'",
            r"dim-1/te\[Chest @4,64,2\]:Items\[slot=0\]\.Count: ")

    def test_empty_compound_and_list_cannot_vanish(self):
        after = self.copy()

        def edit(data):
            oldsaves.put(data, "Extra", n.Compound([]))
            oldsaves.put(data, "ExtraList", n.List(n.TAG_BYTE, []))
        before = self.copy()
        edit_level(before, edit)
        self.assert_only_fails(
            self.run_compare(after, before=before),
            r"level\.dat:Data\.Extra\{\}: compound '' -> \(absent\) \[missing after\]",
            r"level\.dat:Data\.ExtraList\[\]: list 'empty' -> \(absent\) \[missing after\]")

    def test_level_map_and_file_loss(self):
        after = self.copy()

        def edit(data):
            oldsaves.put(data, "RandomSeed", n.Long(1))
            oldsaves.put(data, "raining", n.Byte(1))
            player = n.child(data, "Player")
            oldsaves.put(player, "CaveWiiHealth", n.Short(160))
            oldsaves.put(player, "SpawnX", n.Int(5))
            oldsaves.put(player, "FallDistance", n.Float(1))
            player.value[:] = [(k, v) for k, v in player.value if k != "Dimension"]
        edit_level(after, edit)
        map_file = world_of(after) / "data/map_1.dat"
        root = n.decode_root(gzip.decompress(map_file.read_bytes()))[1]
        colors = bytearray(n.path(root, "data.colors").value)
        colors[77] ^= 1
        oldsaves.put(n.child(root, "data"), "colors", n.ByteArray(colors))
        map_file.write_bytes(gzip.compress(n.encode_root(root), mtime=0))
        (world_of(after) / "data/map_2.dat").unlink()
        (world_of(after) / "data/idcounts.dat").write_bytes(
            n.encode_root(n.Compound([("map", n.Short(1))])))
        (after / "stats/player2.cwstats").unlink()
        self.assert_only_fails(
            self.run_compare(after),
            r"level\.dat:Data\.RandomSeed: ", r"level\.dat:Data\.raining: byte 0 -> byte 1",
            r"level\.dat:Data\.Player\.CaveWiiHealth: short 120 -> short 160",
            r"level\.dat:Data\.Player\.SpawnX: int 4 -> int 5",
            r"level\.dat:Data\.Player\.FallDistance: float 0\.0 -> float 1\.0",
            r"level\.dat:Data\.Player\.Dimension: int 0 -> \(absent\) \[missing after\]",
            r"data/map_1\.dat:data\.colors: bytes\[16384\]", r"data/map_2\.dat: file -> \(absent\)",
            r"data/idcounts\.dat:map: short 2 -> short 1",
            r"stats/player2\.cwstats: file -> \(absent\) \[stats file missing after\]")

    def test_stat_going_down_and_other_stat_changes_fail(self):
        after = self.copy()

        def edit(lines):
            lines = bump(lines, "s 2010", -1)        # a statistic went down
            lines = bump(lines, "s 2000", 1)         # walked 1 cm while standing still
            lines = bump(lines, "s 1002", 4)         # 4 loads > --max-sessions 3
            lines = bump(lines, "s 1100", 6001)      # > --max-ticks
            lines = [x for x in lines if not x.startswith("a 5242895 ")]
            lines = [x.replace("a 5242881 1 0 L", "a 5242881 1 0 R") for x in lines]
            lines = [x.replace("saved 1234567890", "saved 1234567889") for x in lines]
            return lines + ["s 16777300 1 0"]
        edit_stats(after, "player1.cwstats", edit)
        self.assert_only_fails(
            self.run_compare(after),
            r"stats/player1\.cwstats:s 2010 local: int 1556 -> int 1555 \[value changed\]",
            r"stats/player1\.cwstats:s 2000 local: int \d+ -> int \d+ \[value changed\]",
            r"stats/player1\.cwstats:s 1002 local: int 1075 -> int 1079",
            r"stats/player1\.cwstats:s 1100 local: int 1186 -> int 7187",
            r"stats/player1\.cwstats:a 5242895( local| remote| first)?: .* -> \(absent\)",
            r"stats/player1\.cwstats:a 5242881 first: string 'L' -> string 'R'",
            r"stats/player1\.cwstats:saved: string '1234567890' -> string '1234567889'",
            r"stats/player1\.cwstats:s 16777300( local| remote)?: \(absent\) -> ")
        torn = self.copy()
        stats = torn / "stats/player1.cwstats"
        stats.write_bytes(stats.read_bytes()[:-20])
        report = self.run_compare(torn)
        self.assertTrue(any("AFTER no end line" in f[3] for f in report.fails), report.text())
        extra = self.copy()
        shutil.copy(extra / "stats/player1.cwstats", extra / "stats/player3.cwstats")
        self.assert_only_fails(self.run_compare(extra),
                               r"stats/player3\.cwstats: \(absent\) -> file")

    def test_block_heightmap_and_chunk_loss(self):
        after = self.copy()

        def edit(level):
            blocks = bytearray(n.child(level, "Blocks").value)
            blocks[n.idx(4, 64, 5)] = 0                   # the bed foot
            oldsaves.put(level, "Blocks", n.ByteArray(blocks))
        edit_chunk(after, 0, 0, 0, edit)

        def far(level):
            blocks = bytearray(n.child(level, "Blocks").value)
            blocks[n.idx(3, 40, 3)] = 3                   # far from every player
            oldsaves.put(level, "Blocks", n.ByteArray(blocks))
            height = bytearray(n.child(level, "HeightMap").value)
            height[5] = 65
            oldsaves.put(level, "HeightMap", n.ByteArray(height))
        edit_chunk(after, 0, -6, -6, far)
        edit_region(after, -1, 3, 3, lambda records: records.pop((3, 3)))
        self.assert_only_fails(
            self.run_compare(after),
            r"^UPG Stress/dim0/block\(4,64,5\): id 26 meta \d+ -> id 0 meta \d+ "
            r"\[block changed\]$",
            r"^UPG Stress/dim0/block\(-93,40,-93\): id 1 meta 0 -> id 3 meta 0",
            r"^UPG Stress/dim0/chunk\(-6,-6\):HeightMap\[x=5,z=0\]: height 64 -> height 65",
            r"^UPG Stress/dim-1/chunk\(3,3\): chunk -> \(absent\) \[chunk missing after\]$")

    def test_sidecar_byte_changed_and_unexpected_files_fail(self):
        before = self.copy()
        (world_of(before) / "chests.dat").write_bytes(b"flat chest table v1")
        (world_of(before) / "signs.dat").write_bytes(b"flat sign table v1")
        after = self.copy(before)
        self.assert_pass(self.run_compare(after, before=before), set())
        # One byte of an existing sidecar changed.
        (world_of(after) / "chests.dat").write_bytes(b"flat chest table v2")
        # A rotation copy that is a copy of nothing.
        (world_of(after) / "signs.dat_old").write_bytes(b"something else")
        # Files nobody named: in the world folder and a whole new world.
        (world_of(after) / "notes.txt").write_text("hello")
        (world_of(after) / "region/r.9.9.mcr.bak").write_bytes(b"x")
        shutil.copytree(world_of(after), after / "saves/Surprise")
        # A sidecar that was there is gone.
        (world_of(after) / "signs.dat").unlink()
        self.assert_only_fails(
            self.run_compare(after, before=before),
            r"^UPG Stress/chests\.dat: sha256 \w+ -> sha256 \w+ \[bytes differ\]$",
            r"^UPG Stress/signs\.dat_old: .* \[not a copy of signs\.dat\]$",
            r"^UPG Stress/notes\.txt: \(absent\) -> file \[file not in the allowed list \(new\)\]$",
            r"^UPG Stress/region/r\.9\.9\.mcr\.bak: \(absent\) -> file \[file not in the allowed",
            r"^Surprise: \(absent\) -> world \[world not in the allowed list \(new\)\]$",
            r"^UPG Stress/signs\.dat: file -> \(absent\) \[file missing after\]$")

    def test_level_dat_old_is_compared(self):
        after = self.copy()
        shutil.copy(world_of(self.base) / "level.dat", world_of(after) / "level.dat_old")
        self.assert_pass(self.run_compare(after), {"SIDECAR"})
        edit_level(after, lambda data: set_value(n.child(slot_of(
            n.path(data, "Player.Inventory"), 9), "Damage"), 7), file="level.dat_old")
        self.assert_only_fails(
            self.run_compare(after),
            r"^UPG Stress/level\.dat_old:Data\.Player\.Inventory\[slot=9\]\.Damage: "
            r"level\.dat has short 0 -> short 7 \[level\.dat_old is neither BEFORE's file "
            r"nor an autosave of AFTER's\]$")
        # An autosave of the same session: AFTER's level.dat with an earlier clock.
        session = self.session(600)
        shutil.copy(world_of(session) / "level.dat", world_of(session) / "level.dat_old")
        edit_level(session, lambda data: [oldsaves.put(data, k, v) for k, v in (
            ("Time", n.Long(1300)), ("rainTime", n.Int(999700)),
            ("LastPlayed", n.Long(1763424500000)))], file="level.dat_old")
        self.assert_pass(self.run_compare(session), self.HONEST)
        # ... but not one whose clock is ahead of the final save, or that
        # differs anywhere else (here: the semantic rules would have let a
        # rest-value Motion through; level.dat_old gets no such allowance).
        edit_level(session, lambda data: oldsaves.put(data, "Time", n.Long(1601)),
                   file="level.dat_old")
        self.assert_only_fails(self.run_compare(session),
                               r"level\.dat_old:Data\.Time: level\.dat has long 1600 -> long 1601")
        edit_level(session, lambda data: [
            oldsaves.put(data, "Time", n.Long(1300)),
            oldsaves.put(n.child(data, "Player"), "Motion", n.List(
                n.TAG_DOUBLE, [n.Double(0)] * 3))], file="level.dat_old")
        self.assert_only_fails(
            self.run_compare(session),
            r"level\.dat_old:Data\.Player\.Motion\[1\]: level\.dat has double -0\.0784\d* "
            r"-> double 0\.0")

    def test_region_index_must_be_byte_identical(self):
        # The game replays region/*.mcr.idx on open (region_archive.c), so the
        # tool does not guess what one means: new or changed = FAIL.
        new = self.copy()
        (world_of(new) / "region/r.0.0.mcr.idx").write_bytes(b"CWIDX003" + bytes(64))
        self.assert_only_fails(
            self.run_compare(new),
            r"^UPG Stress/region/r\.0\.0\.mcr\.idx: \(absent\) -> file "
            r"\[file not in the allowed list \(new\)\]$")
        before = self.copy(new)
        self.assert_pass(self.run_compare(new, before=before), set())
        (world_of(new) / "region/r.0.0.mcr.idx").write_bytes(b"CWIDX003" + bytes(63) + b"x")
        self.assert_only_fails(
            self.run_compare(new, before=before),
            r"^UPG Stress/region/r\.0\.0\.mcr\.idx: sha256 \w+ -> sha256 \w+ \[bytes differ\]$")
        (world_of(new) / "region/r.0.0.mcr.idx").unlink()
        self.assert_only_fails(
            self.run_compare(new, before=before),
            r"^UPG Stress/region/r\.0\.0\.mcr\.idx: file -> \(absent\) \[file missing after\]$")

    def test_world_missing_and_unreadable(self):
        after = self.copy()
        (world_of(after) / "level.dat").write_bytes(b"not gzip")
        report = self.run_compare(after)
        self.assertTrue(any("AFTER cannot be decoded" in f[3] for f in report.fails))
        shutil.rmtree(world_of(after))
        report = self.run_compare(after)
        self.assertTrue(any(f[3] == "world missing after" for f in report.fails))

    # ---- the rules that remain, and one step past each bound ---------------------
    def session(self, ticks=600, level=None, chunk=None, stats=None, sidecars=True):
        """What an honest idle session leaves behind."""
        after = self.copy()
        if sidecars:
            shutil.copy(world_of(after) / "level.dat", world_of(after) / "level.dat_old")
            (world_of(after) / "chests.dat").write_bytes(b"flat chest table")
            (world_of(after) / "signs.dat").write_bytes(b"flat sign table")

        def clock(data):
            oldsaves.put(data, "Time", n.Long(1000 + ticks))
            oldsaves.put(data, "LastPlayed", n.Long(1763424999000))
            oldsaves.put(data, "SizeOnDisk", n.Long(1400000))
            oldsaves.put(data, "rainTime", n.Int(1000000 - ticks))
            oldsaves.put(data, "thunderTime", n.Int(1000000 - ticks - 40))
            oldsaves.put(data, "CaveWiiDeathTxCounter", n.Long(65536))
            for who in ("Player", "CaveWiiGuest"):
                oldsaves.put(n.child(data, who), "Motion", n.List(n.TAG_DOUBLE, [
                    n.Double(0), n.Double(-0.0784000015258789), n.Double(0)]))
            if level:
                level(data)
        edit_level(after, clock)

        def stamp(lv):
            oldsaves.put(lv, "LastUpdate", n.Long(1000 + ticks + 40))
            oldsaves.put(lv, "CaveWiiBedMetadataVersion", n.Byte(5))
            sky = bytearray(n.child(lv, "SkyLight").value)
            lit = next(i for i, b in enumerate(sky) if b == 0xFF)
            dark = next(i for i, b in enumerate(sky) if b == 0)
            sky[lit], sky[dark] = 0xE9, 0x30      # dimmer but lit; newly lit
            oldsaves.put(lv, "SkyLight", n.ByteArray(sky))
            if chunk:
                chunk(lv)
        edit_chunk(after, 0, 0, 0, stamp)
        edit_chunk(after, 0, 4, 0, lambda lv: oldsaves.put(
            lv, "CaveWiiTileEntitiesComplete", n.Byte(1)))

        def play(lines):
            for record, delta in (("s 1000", 1), ("s 1002", 3), ("s 1004", 1),
                                  ("s 1100", ticks)):
                lines = bump(lines, record, delta)
            lines = [x.replace("saved 1234567890", "saved 1763424999") for x in lines]
            return stats(lines) if stats else lines
        edit_stats(after, "player1.cwstats", play)
        return after

    HONEST = {"CLOCK", "WEATHER", "DEATH-TX", "PLAYER-REST", "CHUNK-STAMP",
              "CHUNK-MARKER", "LIGHT", "SIDECAR", "STATS-SESSION"}

    def test_an_honest_session_passes(self):
        after = self.session()
        report = self.run_compare(after, require_unload=True)
        self.assert_pass(report, self.HONEST)
        self.assertIn("Save and quit sidecars (chests.dat, signs.dat) written",
                      report.text())
        self.assert_pass(self.run_compare(self.session(6000), max_ticks=6000), self.HONEST)
        # No sidecars = no proof of a Save and quit.
        bare = self.session(sidecars=False)
        self.assert_pass(self.run_compare(bare))
        self.assert_only_fails(self.run_compare(bare, require_unload=True),
                               r"no proof of a real Save and quit")
        # A second session on top of the first: the sidecars rotate.
        second = self.copy(after)
        for name in ("chests.dat", "signs.dat"):
            shutil.copy(world_of(second) / name, world_of(second) / (name + "_old"))
        shutil.copy(world_of(after) / "level.dat", world_of(second) / "level.dat_old")
        report = self.run_compare(second, before=after, require_unload=False)
        self.assert_pass(report, {"SIDECAR"})

    def one_past(self, pattern, **kw):
        self.assert_only_fails(self.run_compare(self.session(**kw)), pattern)

    def test_clock_and_weather_bounds(self):
        self.one_past(r"level\.dat(_old)?:Data\.Time: long 1000 -> long 7001", ticks=6001,
                      stats=lambda lines: bump(lines, "s 1100", -1))
        put = lambda key, tag: (lambda data: oldsaves.put(data, key, tag))
        self.one_past(r"level\.dat:Data\.Time: long 1000 -> long 999",
                      level=lambda data: [oldsaves.put(data, k, v) for k, v in (
                          ("Time", n.Long(999)), ("rainTime", n.Int(1000000)),
                          ("thunderTime", n.Int(1000000)))],
                      chunk=lambda lv: oldsaves.put(lv, "LastUpdate", n.Long(0)))
        self.one_past(r"level\.dat:Data\.LastPlayed: ",
                      level=put("LastPlayed", n.Long(1763423999999)))
        self.one_past(r"level\.dat:Data\.SizeOnDisk: ",
                      level=put("SizeOnDisk", n.Long(10 ** 9)))
        self.one_past(r"level\.dat:Data\.SizeOnDisk: long 0 -> int 5 \[type changed\]",
                      level=put("SizeOnDisk", n.Int(5)))
        self.one_past(r"level\.dat:Data\.rainTime: int 1000000 -> int 999359",
                      level=put("rainTime", n.Int(1000000 - 641)))
        self.one_past(r"level\.dat:Data\.thunderTime: int 1000000 -> int 1000001",
                      level=put("thunderTime", n.Int(1000001)))
        self.one_past(r"level\.dat:Data\.thundering: byte 0 -> byte 1",
                      level=put("thundering", n.Byte(1)))

    def test_save_version_and_death_counter_bounds(self):
        self.one_past(r"level\.dat:Data\.CaveWiiSaveVersion: int 5 -> int 6",
                      level=lambda data: oldsaves.put(data, "CaveWiiSaveVersion", n.Int(6)))
        self.one_past(r"level\.dat:Data\.CaveWiiSaveVersion: int 5 -> int 4",
                      level=lambda data: oldsaves.put(data, "CaveWiiSaveVersion", n.Int(4)))
        old = self.copy()
        edit_level(old, lambda data: oldsaves.put(data, "CaveWiiSaveVersion", n.Int(4)))
        self.assert_pass(self.run_compare(self.base, before=old), {"SAVE-VERSION"})
        six = self.copy()
        edit_level(six, lambda data: oldsaves.put(data, "CaveWiiSaveVersion", n.Int(6)))
        self.assert_only_fails(self.run_compare(six, before=old),
                               r"CaveWiiSaveVersion: int 4 -> int 6")
        # The death counter may be created, never changed.
        first = self.session()
        second = self.copy(first)
        shutil.copy(world_of(first) / "level.dat", world_of(second) / "level.dat_old")
        edit_level(second, lambda data: oldsaves.put(
            data, "CaveWiiDeathTxCounter", n.Long(65537)))
        self.assert_only_fails(
            self.run_compare(second, before=first),
            r"level\.dat:Data\.CaveWiiDeathTxCounter: long 65536 -> long 65537")
        # Only a value the game itself accepts may be created
        # (level_archive_read_death_tx_counter: 65536 <= v < UINT32_MAX).
        for bad in (-1, 0, 65535, 4294967295):
            self.one_past(r"CaveWiiDeathTxCounter: \(absent\) -> long %d " % bad,
                          level=lambda data, bad=bad: oldsaves.put(
                              data, "CaveWiiDeathTxCounter", n.Long(bad)))
        self.one_past(r"CaveWiiDeathTxCounter: \(absent\) -> int 65536 ",
                      level=lambda data: oldsaves.put(
                          data, "CaveWiiDeathTxCounter", n.Int(65536)))

    def test_player_rest_bounds(self):
        def motion(who, x, y, z):
            return lambda data: oldsaves.put(n.child(data, who), "Motion", n.List(
                n.TAG_DOUBLE, [n.Double(x), n.Double(y), n.Double(z)]))
        self.one_past(r"Data\.Player\.Motion\[1\]: double 0\.0 -> double -0\.05",
                      level=motion("Player", 0, -0.05, 0))
        self.one_past(r"Data\.CaveWiiGuest\.Motion\[0\]: double 0\.0 -> double 0\.1",
                      level=motion("CaveWiiGuest", 0.1, 0, 0))
        # A whole vector must be at rest: X moved while Y is a rest value.
        self.assert_only_fails(
            self.run_compare(self.session(level=motion("Player", 0.1, -0.0784000015258789, 0))),
            r"Data\.Player\.Motion\[0\]: double 0\.0 -> double 0\.1",
            r"Data\.Player\.Motion\[1\]: double 0\.0 -> double -0\.0784")
        # OnGround has no rule, for host and guest.
        for who in ("Player", "CaveWiiGuest"):
            self.one_past(r"Data\.%s\.OnGround: byte 1 -> byte 0" % who,
                          level=lambda data, who=who: oldsaves.put(
                              n.child(data, who), "OnGround", n.Byte(0)))
        # "Clearing" a Motion that was not at rest is a change, not a rest.
        for who in ("Player", "CaveWiiGuest"):
            moving = self.copy()
            edit_level(moving, motion(who, 0, 0.42, 0))
            self.assert_only_fails(
                self.run_compare(self.base, before=moving),
                r"Data\.%s\.Motion\[1\]: double 0\.42 -> double 0\.0 \[value changed\]" % who)
        self.one_past(r"Data\.Player\.Pos\[1\]: ",
                      level=lambda data: oldsaves.put(n.child(data, "Player"), "Pos", n.List(
                          n.TAG_DOUBLE, [n.Double(8.5), n.Double(65.63), n.Double(8.5)])))
        self.one_past(r"Data\.CaveWiiGuest\.Sleeping: \(absent\) -> byte 0",
                      level=lambda data: oldsaves.put(
                          n.child(data, "CaveWiiGuest"), "Sleeping", n.Byte(0)))
        self.one_past(r"Data\.Player\.Sleeping: byte 0 -> byte 1",
                      level=lambda data: oldsaves.put(
                          n.child(data, "Player"), "Sleeping", n.Byte(1)))

    def test_chunk_rule_bounds(self):
        put = lambda key, tag: (lambda lv: oldsaves.put(lv, key, tag))
        self.one_past(r"dim0/chunk\(0,0\):LastUpdate: long 0 -> long 1641",
                      chunk=put("LastUpdate", n.Long(1641)))
        self.one_past(r"dim0/chunk\(0,0\):LastUpdate: long 0 -> long -1",
                      chunk=put("LastUpdate", n.Long(-1)))
        self.one_past(r"dim0/chunk\(0,0\):CaveWiiBedMetadataVersion: \(absent\) -> byte 4",
                      chunk=put("CaveWiiBedMetadataVersion", n.Byte(4)))
        self.one_past(r"dim0/chunk\(0,0\):CaveWiiWallSignMetadataVersion: byte 2 -> byte 3",
                      chunk=put("CaveWiiWallSignMetadataVersion", n.Byte(3)))
        self.one_past(r"dim0/chunk\(0,0\):TerrainPopulated: byte 1 -> byte 0",
                      chunk=put("TerrainPopulated", n.Byte(0)))
        self.one_past(r"dim0/chunk\(0,0\):BlockLight: 16384 bytes -> 16383 bytes",
                      chunk=put("BlockLight", n.ByteArray(bytes(16383))))
        self.one_past(r"dim0/chunk\(0,0\):CaveWiiNew: \(absent\) -> byte 1",
                      chunk=put("CaveWiiNew", n.Byte(1)))
        # LIGHT: a zeroed plane, or one lit cell gone dark, is not a relight.
        self.one_past(r"dim0/chunk\(0,0\):SkyLight\[x=\d+,y=\d+,z=\d+\]: light 15 -> light 0 "
                      r"\[a lit cell went dark",
                      chunk=put("SkyLight", n.ByteArray(bytes(16384))))
        self.one_past(r"dim0/chunk\(0,0\):BlockLight\[x=\d+,y=\d+,z=\d+\]: light \d+ -> light 0 ",
                      chunk=put("BlockLight", n.ByteArray(bytes(16384))))

        def one_cell(lv):
            plane = bytearray(n.child(lv, "BlockLight").value)
            i = next(k for k, b in enumerate(plane) if b & 15)
            plane[i] &= 0xF0
            oldsaves.put(lv, "BlockLight", n.ByteArray(plane))
        self.one_past(r"dim0/chunk\(0,0\):BlockLight\[x=\d+,y=\d+,z=\d+\]: light \d+ -> light 0 ",
                      chunk=one_cell)

    def test_new_chunk_only_outside_the_authored_square(self):
        def add(cx, cz):
            def fn(records):
                source = n.read_region((world_of(self.base) / "region" / n.region_file_name(
                    0, 0)).read_bytes())[(5, 5)][0]
                level = n.child(source, "Level")
                oldsaves.put(level, "xPos", n.Int(cx))
                oldsaves.put(level, "zPos", n.Int(cz))
                records[(cx & 31, cz & 31)] = source
            return fn
        after = self.copy()
        edit_region(after, 0, 7, -7, add(7, -7))
        report = self.run_compare(after)
        self.assert_pass(report, {"NEW-CHUNK"})
        self.assert_only_fails(
            cmp.compare(self.base, after, fixture=False),
            r"dim0/chunk\(7,-7\): \(absent\) -> chunk \[chunk not in the allowed list \(new\)\]")
        # A new chunk may not bring records: an entity or a chest in it fails.
        def populated(records):
            level = n.child(records[(7, (-7) & 31)], "Level")
            oldsaves.put(level, "Entities", n.List(n.TAG_COMPOUND, [gen.beta_entity(
                "Item", 7 * 16 + 4.5, 64.125, -7 * 16 + 4.5, extra=[
                    ("Health", n.Short(5)), ("Age", n.Short(0)),
                    ("Item", n.item_tag(None, 264, 64, 0))])]))
            oldsaves.put(level, "TileEntities", n.List(n.TAG_COMPOUND, [
                n.chest_te(7 * 16 + 2, 64, -7 * 16 + 2, [(0, 264, 64, 0)])]))
        edit_region(after, 0, 7, -7, populated)
        self.assert_only_fails(
            self.run_compare(after),
            r"dim0/entity\[Item item 264 x64 damage 0 @116\.50,64\.12,-107\.50\]: \(absent\) "
            r"-> entity \[entity not in the allowed list \(new\)\]",
            r"dim0/te\[Chest @114,64,-110\]: \(absent\) -> tile entity "
            r"\[tile entity not in the allowed list \(new\)\]")
        # Inside the square a chunk can only be "new" if BEFORE lacked it.
        before = self.copy()
        edit_region(before, 0, 5, 5, lambda records: records.pop((5, 5)))
        self.assert_only_fails(
            self.run_compare(self.base, before=before),
            r"dim0/chunk\(5,5\): \(absent\) -> chunk \[chunk not in the allowed list \(new\)\]")

    # ---- byte mode (the migration copy step) ----------------------------------
    def test_bytes_mode_needs_the_same_file_set(self):
        after = self.copy()
        self.assertEqual(cmp.main([str(self.base), str(after), "--bytes"]), 0)
        # Outside saves/ and stats/ the two installs differ by design.
        (after / "boot.dol").write_bytes(b"new build")
        (after / ".migration-v1").mkdir()
        (after / ".migration-v1/complete.txt").write_text("receipt")
        # The one named extra: the bundled tutorial world.
        (after / "saves/CavEX Tutorial/region").mkdir(parents=True)
        (after / "saves/CavEX Tutorial/level.dat").write_bytes(b"tutorial")
        (after / "saves/CavEX Tutorial/region/r.0.0.mcr").write_bytes(b"tutorial")
        report = cmp.compare_bytes(self.base, after)
        self.assert_pass(report, {"EXTRA-FILE"})
        self.assertEqual([row[0] for row in report.allowed["EXTRA-FILE"]],
                         ["saves/CavEX Tutorial/level.dat",
                          "saves/CavEX Tutorial/region/r.0.0.mcr"])
        # No wildcard: any other name under the tutorial folder fails.
        (after / "saves/CavEX Tutorial/region/r.0.1.mcr").write_bytes(b"x")
        (after / "saves/CavEX Tutorial/chests.dat").write_bytes(b"x")
        self.assert_only_fails(
            cmp.compare_bytes(self.base, after),
            r"^saves/CavEX Tutorial/region/r\.0\.1\.mcr: \(absent\) -> file \[file not in",
            r"^saves/CavEX Tutorial/chests\.dat: \(absent\) -> file \[file not in")
        (after / "saves/CavEX Tutorial/region/r.0.1.mcr").unlink()
        (after / "saves/CavEX Tutorial/chests.dat").unlink()
        # Unequal file sets and changed bytes fail.
        (after / "saves/receipt.txt").write_text("stray")
        (after / "stats/player9.cwstats").write_text("stray")
        (world_of(after) / "chests.dat").write_bytes(b"stray sidecar")
        level = world_of(after) / "level.dat"
        level.write_bytes(level.read_bytes() + b"\0")
        (world_of(after) / "region/r.0.0.mcr").unlink()
        (after / "stats/player2.cwstats").unlink()
        self.assert_only_fails(
            cmp.compare_bytes(self.base, after),
            r"^saves/receipt\.txt: \(absent\) -> file \[file not in the allowed list \(new\)\]$",
            r"^stats/player9\.cwstats: \(absent\) -> file \[file not in the allowed list",
            r"^saves/UPG Stress/chests\.dat: \(absent\) -> file \[file not in the allowed list",
            r"^saves/UPG Stress/level\.dat: sha256 .* \[bytes differ\]$",
            r"^saves/UPG Stress/region/r\.0\.0\.mcr: file -> \(absent\) \[file missing after\]$",
            r"^stats/player2\.cwstats: file -> \(absent\) \[file missing after\]$")

    # ---- the real current archive + server code -------------------------------
    def native(self, root, ticks, radius):
        exe = Path(os.environ["CW_UPGSTRESS_NATIVE"]).resolve()
        self.assertTrue(exe.is_file(), exe)
        work = Path(tempfile.mkdtemp(prefix="native-", dir=self.temp.name))
        out = work / "state.txt"
        proc = subprocess.run([str(exe), str(world_of(root)), str(out), str(ticks),
                               str(radius)], cwd=work, capture_output=True, timeout=600)
        log = (proc.stdout + proc.stderr).decode(errors="replace")
        self.assertEqual(proc.returncode, 0, log[-2000:])
        return out.read_text(), log

    def test_current_build_saves_the_fixture_unchanged_twice(self):
        if not os.environ.get("CW_UPGSTRESS_NATIVE"):
            self.skipTest("CW_UPGSTRESS_NATIVE not set (needs test_upgstress_native)")
        first = self.copy()
        state, log = self.native(first, 600, gen.VIEW_RADIUS_WII)
        # 11 x 11 resident chunks around each player, both dimensions, the
        # guest joined; 600 production tick passes; a real unload save.
        self.assertIn("HOST dim=0 chunks=121", state)
        self.assertIn("GUEST dim=-1 chunks=121", state)
        self.assertIn("ENTITIES before=47", state)
        self.assertIn("ENTITIES after=47 ticks=600", state)
        for stage in ("level_state", "chunk_checkpoint", "level_save",
                      "chest_snapshot", "sign_snapshot"):
            self.assertRegex(log, r"\[world_switch\] unload stage=%s result=ok" % stage)
        self.assertRegex(log, r"stage=chunk_checkpoint result=ok ms=\d+ chunks=121")
        report = self.run_compare(first)
        self.assert_pass(report, {"CLOCK", "DEATH-TX", "SIDECAR"})
        self.assertIn("sidecars (chests.dat, signs.dat) written", report.text())
        # Stronger than the comparison: no region file changed by one byte.
        for file in sorted(world_of(self.base).rglob("*.mcr")):
            rel = file.relative_to(world_of(self.base))
            self.assertEqual(file.read_bytes(), (world_of(first) / rel).read_bytes(), rel)
        second = self.copy(first)
        state, log = self.native(second, 600, gen.VIEW_RADIUS_WII)
        self.assertIn("ENTITIES after=47 ticks=600", state)
        self.assert_pass(self.run_compare(second, before=first), {"CLOCK", "SIDECAR"})
        self.assert_pass(self.run_compare(second), {"CLOCK", "DEATH-TX", "SIDECAR"})

    def test_current_build_keeps_the_guest_chest_window(self):
        if not os.environ.get("CW_UPGSTRESS_NATIVE"):
            self.skipTest("CW_UPGSTRESS_NATIVE not set (needs test_upgstress_native)")
        # The Overworld-guest variant: the guest was saved with a chest open
        # (a non-zero CaveWiiWindow). Join restores the window, the guest
        # checkpoint writes it back; twice.
        root = Path(tempfile.mkdtemp(prefix="ow-", dir=self.temp.name)) / "root"
        gen.make_set(root, ("overworld",))
        name = "UPG Stress OW"
        saved = self.copy(root)
        exe = Path(os.environ["CW_UPGSTRESS_NATIVE"]).resolve()
        for _ in range(2):
            before = self.copy(saved)
            work = Path(tempfile.mkdtemp(prefix="native-", dir=self.temp.name))
            proc = subprocess.run([str(exe), str(saved / "saves" / name),
                                   str(work / "state.txt"), "600", "5"], cwd=work,
                                  capture_output=True, timeout=600)
            self.assertEqual(proc.returncode, 0, proc.stderr.decode(errors="replace")[-2000:])
            self.assertIn("GUEST dim=0 chunks=121", (work / "state.txt").read_text())
            report = cmp.compare(before, saved, fixture=True)
            self.assert_pass(report)
            self.assertLessEqual(set(report.allowed), {"CLOCK", "DEATH-TX", "SIDECAR"})
        window = n.path(oldsaves.read_level(saved / "saves" / name),
                        "Data.CaveWiiGuest.CaveWiiWindow").value
        self.assertEqual(struct.unpack(">8i", window), (3, 0, 15, 64, 2, 0, 0, 0))

    def test_control_a_larger_load_square_ticks_the_vault(self):
        if not os.environ.get("CW_UPGSTRESS_NATIVE"):
            self.skipTest("CW_UPGSTRESS_NATIVE not set (needs test_upgstress_native)")
        # With 7 chunks resident the vault's 32-block neighbourhood is loaded:
        # the same 600 passes now really tick it, the writer rewrites its
        # records, and the exact comparison says so. This is what the 5-chunk
        # square of the Wii build prevents.
        after = self.copy()
        self.native(after, 600, 7)
        report = self.run_compare(after)
        lines = ["%s: %s -> %s" % f[:3] for f in report.fails]
        self.assertTrue(any(re.search(
            r"entity\[Item item 264 x64 damage 0 @.*\]:Age: short 0 -> short 600", x)
            for x in lines), lines[:20])
        self.assertTrue(any(":CaveWiiRuntimeId: (absent) -> " in x for x in lines))

    def test_current_build_loads_every_stack_live(self):
        native = os.environ.get("CW_UPGSTRESS_OLDSAVES_NATIVE")
        if not native:
            self.skipTest("CW_UPGSTRESS_OLDSAVES_NATIVE not set (needs test_oldsaves_native)")
        after = self.copy()
        work = Path(tempfile.mkdtemp(prefix="oldsaves-", dir=self.temp.name))
        _, state = oldsaves.native_run(Path(native).resolve(), world_of(after), work)
        rows = [line.split() for line in state.splitlines() if line.startswith("C ")]
        self.assertEqual(len(rows), len(self.world.chunks))
        self.assertEqual(sum(int(r[7]) for r in rows), len(self.world.entities))
        self.assertEqual(sum(int(r[5]) for r in rows), 14)
        self.assertEqual(sum(int(r[6]) for r in rows), 7)
        # The live inventories hold every saved stack (item_nbt.c runtime
        # slots: hotbar 36..44, main 9..35, armour 8 - (slot - 100)); the
        # guest's crafting grid (runtime 1..3) is its CaveWiiPrivate bytes.
        level = oldsaves.read_level(world_of(self.base))
        for who, label in (("Player", "P"), ("CaveWiiGuest", "G")):
            expected = {}
            for item in n.path(level, "Data.%s.Inventory" % who).value:
                slot = n.child(item, "Slot").value
                runtime = slot + 36 if slot < 9 else slot if slot < 36 else 108 - slot
                expected[runtime] = tuple(n.child(item, k).value
                                          for k in ("id", "Count", "Damage"))
            got = {int(r[2]): tuple(map(int, r[3:6]))
                   for r in (line.split() for line in state.splitlines())
                   if r[0] == "I" and r[1] == label and int(r[3])}
            self.assertEqual(len(expected), 40)
            self.assertEqual({k: got.get(k) for k in expected}, expected, who)
            extra = {k: v for k, v in got.items() if k not in expected}
            self.assertEqual(extra, {} if label == "P" else
                             {1: (5, 4, 0), 2: (5, 3, 0), 3: (280, 2, 0)}, who)
        health = {r[0]: int(r[7]) for r in (line.split() for line in state.splitlines())
                  if r[0] in ("P", "G")}
        self.assertEqual(health, {"P": 120, "G": 88})
        self.assert_pass(self.run_compare(after), {"CLOCK", "DEATH-TX", "SIDECAR"})

    # ---- UPGREADER: the #43 reader leg (merge/ASTRA-UPGSTRESS-READER-PLAN.md)
    # The comparator alone PASSES saves the game itself rejects. The reader
    # opens disposable copies of AFTER with the real #43 decoders and FAILS.
    def need_native(self):
        if not os.environ.get("CW_UPGSTRESS_NATIVE"):
            self.skipTest("CW_UPGSTRESS_NATIVE not set (needs test_upgstress_native)")

    def saved43(self):
        """A copy of the fixture after one real #43 Save and quit (the native
        driver, no ticks), so the game's own sidecars exist. Built once."""
        if getattr(type(self), "_saved43", None) is None:
            root = self.copy()
            self.native(root, 0, gen.VIEW_RADIUS_WII)
            type(self)._saved43 = root
        return self.copy(type(self)._saved43)

    def saved43_nether(self):
        """(before, after): the fixture with the HOST moved into the Nether
        room (Dimension -1, same position, beside the guest), then one real
        #43 Save and quit. Slot 0 is then the Nether, so #43 itself writes
        chests_dim-1.dat / signs_dim-1.dat (with the host in the Overworld
        it writes only chests.dat / signs.dat). Built once."""
        if getattr(type(self), "_saved43n", None) is None:
            before = self.copy()
            edit_level(before, lambda d: set_value(
                n.child(n.child(d, "Player"), "Dimension"), -1))
            after = self.copy(before)
            self.native(after, 0, gen.VIEW_RADIUS_WII)
            type(self)._saved43n = (before, after)
        before, after = type(self)._saved43n
        return before, self.copy(after)

    def reader(self, after, before=None):
        return cmp.inspect(before or self.base, after,
                           os.environ["CW_UPGSTRESS_NATIVE"])

    def assert_reader_fails(self, report, *patterns):
        """At least one FAIL line matches each pattern."""
        lines = ["%s: %s -> %s [%s]" % f for f in report.fails]
        self.assertTrue(lines, "the reader passed: " + report.text())
        for pattern in patterns:
            self.assertTrue(any(re.search(pattern, x) for x in lines),
                            "no FAIL matches %r in:\n%s" % (pattern, "\n".join(lines[:20])))

    def test_reader_red_truncated_sidecar_fails_in_isolation(self):
        self.need_native()
        saved = {0: (self.base, self.saved43()), -1: self.saved43_nether()}
        for name in ("chests.dat", "signs.dat", "chests_dim-1.dat", "signs_dim-1.dat"):
            before, saved_root = saved[-1 if "dim-1" in name else 0]
            for backup in (False, True):
                with self.subTest(file=name, valid_backup=backup):
                    after = self.copy(saved_root)
                    file = world_of(after) / name
                    self.assertTrue(file.is_file(), "#43 did not write " + name)
                    blob = file.read_bytes()
                    if backup:   # the complete directory could recover from it
                        (world_of(after) / (name + "_old")).write_bytes(blob)
                    file.write_bytes(blob[:-1])
                    self.assert_reader_fails(
                        self.reader(after, before=before),
                        r"^UPG Stress/%s: .*(chest|sign)_archive_read refused" % re.escape(name))

    def test_reader_red_stats_trailing_junk_fails(self):
        self.need_native()
        after = self.saved43()
        done = []

        def junk(lines):
            out = []
            for line in lines:
                if line.startswith("s ") and not done:
                    line += " junk"
                    done.append(line)
                out.append(line)
            return out
        edit_stats(after, "player1.cwstats", junk)
        # The comparator's own stats reader takes the row (CRC recomputed).
        self.assertEqual([f for f in self.run_compare(after).fails
                          if f[0].startswith("stats/")], [])
        self.assert_reader_fails(
            self.reader(after),
            r"^stats/player1\.cwstats: .*STATS_LOAD_(CORRUPT|RECOVERED_BAK)")

    def test_reader_red_chest_moved_to_another_chunk_fails(self):
        self.need_native()
        after = self.saved43()
        moved = {}

        def move(records):
            src = next(k for k, v in sorted(records.items()) if any(
                n.child(t, "id").value == "Chest"
                for t in n.path(v, "Level.TileEntities").value))
            dst = (src[0] + 1, src[1])
            self.assertIn(dst, records)
            tes = n.path(records[src], "Level.TileEntities")
            chest = next(t for t in tes.value if n.child(t, "id").value == "Chest")
            tes.value.remove(chest)
            n.path(records[dst], "Level.TileEntities").value.append(chest)
            moved["dst"] = dst
        edit_region(after, 0, 0, 0, move)
        # Coordinates and items unchanged: the comparator keys tile entities
        # by position and passes.
        self.assertEqual([f for f in self.run_compare(after).fails
                          if "Chest" in f[0]], [])
        self.assert_reader_fails(
            self.reader(after),
            r"^UPG Stress/census: .*dim 0 chunk %d,%d: region_archive_get_chunk refused"
            % moved["dst"])

    def test_reader_red_level_dat_old_size_on_disk_bound(self):
        self.need_native()
        after = self.saved43()
        old = world_of(after) / "level.dat_old"
        shutil.copyfile(world_of(after) / "level.dat", old)
        edit_level(after, lambda d: set_value(n.child(d, "SizeOnDisk"), 2 ** 63 - 1),
                   file="level.dat_old")
        tree = n.decode_root(gzip.decompress(old.read_bytes()))[1]
        self.assertEqual(n.path(tree, "Data.SizeOnDisk").type, n.TAG_LONG)
        self.assert_only_fails(self.run_compare(after),
                               r"^UPG Stress/level\.dat_old:Data\.SizeOnDisk: ")

    def test_reader_passes_a_43_saved_world(self):
        self.need_native()
        report = self.reader(self.saved43())
        self.assert_pass(report)
        text = report.text()
        for part in ("census", "live", "sidecar", "level", "stats", "guest"):
            self.assertIn(part, text)

    # ---- GUESTWIN-CLOSE (#44 lead ruling; GUESTWIN r2 in the build) --------
    # The guest saved in the Nether with the Nether chest at (3, 64, 2) open
    # and 2 diamonds on that window's cursor. #44 joins the guest: the chunk
    # is not resident at the Join, so the window cannot be bound and is
    # closed, its cursor going to the inventory or the personal cursor
    # (server_local_guest.c guest_window_close_unbound). With a #43 native
    # the join is refused instead (EXPECTED-43-FAIL GUESTWIN).
    WINDOW_CURSOR = (264, 0, 2)

    def guestwin_case(self, variant="nether", window=None, cursor=True):
        """(before, after): the fixture with the saved window (+ window
        cursor), and a copy after one real Save and quit by this native."""
        before = Path(tempfile.mkdtemp(prefix="gw-", dir=self.temp.name)) / "root"
        gen.make_set(before, (variant,))
        name = gen.VARIANTS[variant][0]

        def edit(data):
            g = n.child(data, "CaveWiiGuest")
            if window is not None:
                n.child(g, "CaveWiiWindow").value = struct.pack(">8i", *window)
            if cursor:
                blob = bytearray(n.child(g, "CaveWiiPrivate").value)
                blob[25:30] = struct.pack(">HHB", self.WINDOW_CURSOR[0],
                                          self.WINDOW_CURSOR[1], self.WINDOW_CURSOR[2])
                n.child(g, "CaveWiiPrivate").value = bytes(blob)
        path = before / "saves" / name / "level.dat"
        tree = n.decode_root(gzip.decompress(path.read_bytes()))[1]
        edit(n.child(tree, "Data"))
        path.write_bytes(gzip.compress(n.encode_root(tree), mtime=0))
        after = self.copy(before)
        exe = Path(os.environ["CW_UPGSTRESS_NATIVE"]).resolve()
        work = Path(tempfile.mkdtemp(prefix="native-", dir=self.temp.name))
        proc = subprocess.run([str(exe), str(after / "saves" / name), str(work / "s.txt"),
                               "0", "5"], cwd=work, capture_output=True, timeout=600)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode(errors="replace")[-1500:])
        return before, after, name

    def edit_guest(self, root, name, fn):
        path = Path(root) / "saves" / name / "level.dat"
        tree = n.decode_root(gzip.decompress(path.read_bytes()))[1]
        fn(n.path(tree, "Data.CaveWiiGuest"))
        path.write_bytes(gzip.compress(n.encode_root(tree), mtime=0))

    NETHER_WINDOW = (3, 0, 3, gen.Y, 2, 0, 0, 0)

    def test_reader_nether_chest_window_passes_under_guestwin_close(self):
        self.need_native()
        before, after, _ = self.guestwin_case(window=self.NETHER_WINDOW)
        report = self.reader(after, before=before)
        self.assert_pass(report)
        self.assertIn("GUESTWIN-CLOSE", report.allowed)
        self.assertEqual(n.path(oldsaves.read_level(world_of(after)),
                                "Data.CaveWiiGuest.CaveWiiWindow").value, bytes(32))

    def test_reader_red_guestwin_close_item_missing_fails(self):
        self.need_native()
        before, after, name = self.guestwin_case(window=self.NETHER_WINDOW)
        self.edit_guest(after, name, lambda g: n.child(g, "Inventory").value.pop())
        self.assert_reader_fails(self.reader(after, before=before),
                                 r"^UPG Stress/open guest window: .*GUESTWIN-CLOSE does not "
                                 r"hold: item multiset differs: missing \{\(")

    def test_reader_red_guestwin_close_duplicated_item_fails(self):
        self.need_native()
        before, after, name = self.guestwin_case(window=self.NETHER_WINDOW)

        def dup(g):   # one more diamond in the empty 4th 2x2 slot
            blob = bytearray(n.child(g, "CaveWiiPrivate").value)
            self.assertEqual(blob[15:20], bytes(5))
            blob[15:20] = struct.pack(">HHB", 264, 0, 1)
            n.child(g, "CaveWiiPrivate").value = bytes(blob)
        self.edit_guest(after, name, dup)
        self.assert_reader_fails(self.reader(after, before=before),
                                 r"^UPG Stress/open guest window: .*item multiset differs: "
                                 r"missing \{\}, extra \{\(264, 0\): 1\}")

    def test_reader_red_bindable_window_closed_fails(self):
        self.need_native()
        # Overworld guest, chest next to the host: the window IS bindable at
        # the Join (#44 restores it). An AFTER whose record has it closed
        # (all zero, cursor moved to the personal cursor) must FAIL.
        window = (3, 0, 15, gen.Y, 2, 0, 0, 0)
        before, after, name = self.guestwin_case("overworld", window=window)

        def close(g):
            n.child(g, "CaveWiiWindow").value = bytes(32)
            blob = bytearray(n.child(g, "CaveWiiPrivate").value)
            iid, damage, count = struct.unpack_from(">HHB", blob, 20)
            self.assertEqual((iid, damage), (264, 0))
            blob[20:25] = struct.pack(">HHB", iid, damage, count + self.WINDOW_CURSOR[2])
            blob[25:30] = bytes(5)
            n.child(g, "CaveWiiPrivate").value = bytes(blob)
        self.edit_guest(after, name, close)
        self.assert_reader_fails(self.reader(after, before=before),
                                 r"^UPG Stress OW/open guest window: .*the saved window is "
                                 r"BINDABLE")

    def test_reader_skipped_entity_row_fails(self):
        self.need_native()
        # An entity row the #43 parser skips (unknown id) in BOTH snapshots:
        # the comparator sees two identical saves, the reader counts raw rows.
        before = self.copy()
        edit_chunk(before, 0, VX // 16, 0, lambda lv: set_value(n.child(next(
            e for e in entities_of(lv) if n.child(e, "id").value == "Cow"), "id"), "CowX"))
        after = self.copy(before)
        self.assert_pass(self.run_compare(after, before=before))
        self.assert_reader_fails(self.reader(after, before=before),
                                 r"census dim 0 chunk 4,0: .*entit")

    def test_reader_lost_stack_fails_in_census_and_live(self):
        self.need_native()
        # The holder comparison is not vacuous: one stack gone from a chest
        # fails in the raw census AND in the live world, at that chest.
        after = self.saved43()
        at = {}

        def drop(level):
            te = next(t for t in n.child(level, "TileEntities").value
                      if n.child(t, "id").value == "Chest")
            items = n.child(te, "Items")
            items.value.pop()
            at["chest"] = "chest@%d,%d,%d" % tuple(n.child(te, k).value for k in "xyz")
        edit_chunk(after, 0, 0, 0, drop)
        report = self.reader(after)
        for leg in ("census", "live"):
            self.assert_reader_fails(report, r"^UPG Stress/%s dim 0 %s: .* \[differs\]$"
                                     % (leg, re.escape(at["chest"])))

    def test_reader_command_line(self):
        self.need_native()
        after = self.saved43()
        code = cmp.main([str(self.base), str(after), "--inspect",
                         os.environ["CW_UPGSTRESS_NATIVE"], "--world", NAME])
        self.assertEqual(code, 0)
        edit_stats(after, "player2.cwstats", lambda lines: lines[:-1] + [lines[-1] + " junk"]
                   if lines[-1].startswith(("s ", "a ")) else lines + ["s 2000 1 0 junk"])
        self.assertEqual(cmp.main([str(self.base), str(after), "--inspect",
                                   os.environ["CW_UPGSTRESS_NATIVE"]]), 1)

    # ---- UPGREADER r2 (Sol R-review of 83bc80ec2) ---------------------------
    def test_reader_red_map_split_across_two_gzip_members_fails(self):
        self.need_native()
        after = self.saved43()
        file = world_of(after) / "data" / "map_0.dat"
        raw = gzip.decompress(file.read_bytes())
        half = len(raw) // 2
        # Python's gzip reads every member (the comparator sees the whole
        # map); #43's inflate stops at the first member (cNBT/nbt_loading.c
        # Z_STREAM_END), so the map is truncated and the held-map path would
        # replace it with a blank map (item_map.c:864).
        file.write_bytes(gzip.compress(raw[:half], mtime=0) + gzip.compress(raw[half:], mtime=0))
        self.assertEqual(gzip.decompress(file.read_bytes()), raw)
        self.assertEqual([f for f in self.run_compare(after).fails if "map_0" in f[0]], [])
        self.assert_reader_fails(
            self.reader(after),
            r"^UPG Stress/data/map_0\.dat: .*map_data_archive_load refused")

    def test_reader_red_host_load_fallback_fails(self):
        self.need_native()
        # Pos Y beyond LEVEL_PLAYER_Y_LIMIT (level_archive.c:101) in BOTH
        # snapshots: the files are identical, the comparator passes, and
        # #43's host load falls back to the world spawn (server_local.c:
        # 21562-21577) without changing any file.
        high = lambda d: n.path(d, "Player.Pos").value[1].__setattr__("value", 5000.0)
        before = self.copy()
        edit_level(before, high)
        after = self.saved43()
        for file in ("level.dat", "level.dat_old"):
            edit_level(after, high, file=file)
        self.assertEqual([f for f in self.run_compare(after, before=before).fails
                          if "Pos" in f[0]], [])
        self.assert_reader_fails(self.reader(after, before=before),
                                 r"^UPG Stress/open host Pos: \[8\.5, 5000\.0, 8\.5\] -> ")

    def test_reader_red_missing_flat_chest_row_fails(self):
        self.need_native()
        # One chest row blanked in chests.dat (position -1 = empty row), the
        # file otherwise valid; the chunk NBT still holds that chest.
        after = self.saved43()
        file = world_of(after) / "chests.dat"
        blob = bytearray(file.read_bytes())
        row = next(i for i in range(256)
                   if struct.unpack_from(">i", blob, 1 + i * 12 + 4)[0] >= 0)
        x, y, z = struct.unpack_from(">iii", blob, 1 + row * 12)
        blob[1 + row * 12:1 + row * 12 + 12] = b"\xff" * 12
        file.write_bytes(bytes(blob))
        self.assertEqual([f for f in self.run_compare(after).fails if "chests" in f[0]], [])
        self.assert_reader_fails(
            self.reader(after),
            r"^UPG Stress/chests\.dat dim 0 chest@%d,%d,%d: .*missing in the game's read" % (x, y, z))

    def test_reader_red_stats_backup_counters_compared(self):
        self.need_native()
        # A VALID player1.bak (loads STATS_LOAD_OK) whose stat 2000 went down.
        after = self.saved43()
        stats = Path(after) / "stats"
        shutil.copyfile(stats / "player1.cwstats", stats / "player1.bak")
        main = (stats / "player1.cwstats").read_bytes()
        edit_stats(after, "player1.cwstats", lambda lines: bump(lines, "s 2000", -1))
        (stats / "player1.bak").write_bytes((stats / "player1.cwstats").read_bytes())
        (stats / "player1.cwstats").write_bytes(main)
        self.assert_reader_fails(self.reader(after),
                                 r"^stats/player1\.bak \(decoded\):s 2000 local: ")

    # ---- UPGREADER r3 (Sol R194) --------------------------------------------
    def test_red_duplicate_blocks_tag_hiding_an_all_air_chunk_fails_both_legs(self):
        self.need_native()
        # Chunk (3,3) holds only authored terrain. An all-air Blocks tag is put
        # FIRST, the authored one stays second: this tool's decoder used to
        # keep the last copy (identical terrain), #43's nbt_find_by_path takes
        # the first (region_archive.c region_archive_chunk_from_nbt): an empty
        # chunk.
        after = self.saved43()

        def dup(lv):
            k = next(i for i, (key, _) in enumerate(lv.value) if key == "Blocks")
            lv.value.insert(k, ("Blocks", n.ByteArray(bytes(32768))))
        edit_chunk(after, 0, 3, 3, dup)
        self.assert_reader_fails(
            self.run_compare(after),
            r"^UPG Stress/dim0/chunk\[3,3\]:Level\.Blocks: .*duplicate NBT tag")
        self.assert_reader_fails(
            self.reader(after),
            r"^UPG Stress/census: .*census dim 0 chunk 3,3: the terrain #43 decoded differs")

    def test_red_stats_backup_deleted_fails(self):
        before = self.copy()
        stats = Path(before) / "stats"
        shutil.copyfile(stats / "player1.cwstats", stats / "player1.bak")
        after = self.copy(before)
        edit_stats(after, "player1.cwstats", lambda lines: bump(lines, "s 1000", 1))
        (Path(after) / "stats" / "player1.bak").unlink()
        self.assert_reader_fails(self.run_compare(after, before=before),
                                 r"^stats/player1\.bak: file -> \(absent\) \[stats backup deleted")
        # The one documented exception: a failed save's restore (main unchanged).
        restored = self.copy(before)
        (Path(restored) / "stats" / "player1.bak").unlink()
        self.assert_pass(self.run_compare(restored, before=before), {"STATS-BAK-RESTORE"})


if __name__ == "__main__":
    unittest.main()
