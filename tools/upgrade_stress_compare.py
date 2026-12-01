#!/usr/bin/env python3
"""UPGSTRESS: exact, field-by-field comparison of two snapshots of an install's
data root (saves/ + stats/).

    python tools/upgrade_stress_compare.py BEFORE AFTER [--fixture] [--world NAME]
    python tools/upgrade_stress_compare.py BEFORE AFTER --bytes
    python tools/upgrade_stress_compare.py FIXTURE AFTER --inspect NATIVE

BEFORE / AFTER are a data root (holds saves/<world>/ and stats/*.cwstats), a
saves folder, or one world folder (holds level.dat).

Semantic mode decodes and compares
  * level.dat: every Data field, host Player and CaveWiiGuest (every Inventory
    stack by Slot incl. armour 100..103, the 15 guest-private stacks, the
    guest window bytes),
  * every chunk of both dimensions: Blocks + Data cell by cell, HeightMap,
    every tile entity field (every container stack by Slot), every entity
    field (Pos, Motion, Age, Health, ... all of them),
  * data/map_N.dat and data/idcounts.dat,
  * the game's own sidecar files in the world folder, byte for byte,
  * stats/*.cwstats record by record,
and prints one line per difference with its exact path. EVERYTHING must be
exactly equal. The only exceptions are the rules of ALLOWED below; each one
names the field, the exact condition and where Beta or CaveWii says so.
Anything else is a FAIL and the exit code is 1. Read-only: neither folder is
written.

tools/upgrade_stress_world.py puts everything that ticks where an idle Wii
session is expected not to tick it. Whether that holds on the console is NOT
assumed here: there is no rule for a moved mob, an aged or despawned item, a
smelting furnace, a spawner delay, an entity or tile-entity record that is
new, or an entity tag added by a writer. Each of those is a FAIL with its
path, never an allowance.

--fixture      the world is tools/upgrade_stress_world.py's: a chunk may
               appear only outside its authored 13 x 13 square (rule NEW-CHUNK),
               and only if it holds no entity and no tile entity.
--max-ticks N  bound for the world clock and the play-time statistic
               (default 6000 = five minutes at 20 ticks per second).
--max-sessions N  bound for the three per-session statistics (default 3).
--require-unload  also FAIL unless AFTER shows a real Save and quit of the
               Overworld (see "save evidence" in the output).
--inspect NATIVE  the #43 reader leg (see inspect() below): the real #43
               decoders (tests/test_upgstress_native.c, build target
               test_upgstress_native) read disposable copies of AFTER and must
               find exactly what the authored fixture BEFORE holds.
--bytes        file mode for the migration copy step: saves/ and stats/ of
               BEFORE must be in AFTER with the same bytes, and AFTER may hold
               extra files there only if their exact name is in EXTRA_FILES.

Decompile citations are ../mcb173-retromcp/minecraft/src/net/minecraft/src
(file:line); CaveWii citations are source files of this repository.
"""
import argparse
import gzip
import hashlib
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "tools"))
sys.path.insert(0, str(REPO / "tools/tutorial_world"))
import worldgen_lib as n  # noqa: E402
import oldsaves  # noqa: E402  (regions(): strict RegionFile reader)
import upgrade_stress_world as gen  # noqa: E402  (expected_reader_state)

REST_MOTION_Y = struct.unpack(">d", struct.pack(">d", -0.0784000015258789))[0]
SKEW = 40   # ticks between the level.dat clock and a chunk / weather write

# The explicit allowed-difference list: field, exact condition, source.
ALLOWED = {
    "CLOCK": "level.dat Data.Time: a long with before <= after <= before + "
             "--max-ticks. Data.LastPlayed: a long, after >= before. "
             "Data.SizeOnDisk: a long, 0 <= after <= bytes of the AFTER world "
             "folder. (WorldInfo.updateTagCompound:93-96 rewrites all three on "
             "every save; World.tick adds 1 to worldTime per tick.)",
    "WEATHER": "Data.rainTime / Data.thunderTime: an int that fell by at most "
               "the elapsed world time + 40 ticks and did not rise "
               "(World.updateWeather decrements each timer once per tick). "
               "raining / thundering have no rule.",
    "SAVE-VERSION": "Data.CaveWiiSaveVersion: exactly int 4 -> int 5 (source/"
                    "network/level_archive.h CAVEWII_SAVE_VERSION_BED_META). "
                    "5 -> 5 is no difference; anything else fails.",
    "DEATH-TX": "Data.CaveWiiDeathTxCounter: absent -> a long the game itself "
                "accepts, 65536 <= v < 4294967295 (source/network/"
                "level_archive.c level_archive_read_death_tx_counter rejects "
                "anything below CAVEWII_DEATH_TX_LEGACY_FLOOR or >= UINT32_MAX). "
                "Once present it must not change.",
    "PLAYER-REST": "Player / CaveWiiGuest Motion: BEFORE and AFTER are both a "
                   "body at rest, i.e. Motion[0] == Motion[2] == 0.0 and "
                   "Motion[1] is exactly 0.0 or -0.0784000015258789. The "
                   "saved Motion is the server's own (vel_x, motion_y, vel_z) "
                   "(source/network/server_local.c write_level_state; "
                   "server_local_guest.c guest_checkpoint_record_at); at rest "
                   "motion_y is 0.0 after a settle or (0 - 0.08) * (double)"
                   "0.98F after one grounded step (EntityLiving."
                   "moveEntityWithHeading:532-533). OnGround, Pos, Rotation, "
                   "FallDistance, Fire, Air, Health have no rule.",
    "SLEEP-TAGS": "Player.Sleeping byte 0 and Player.SleepTimer short 0 added "
                  "(EntityPlayer.writeEntityToNBT:330-331; 0.1.1 and later "
                  "write them on every host checkpoint, 0.1.0 never did).",
    "CHUNK-STAMP": "chunk LastUpdate: a long with before <= after <= "
                   "level.dat Time of AFTER + 40 (ChunkLoader."
                   "storeChunkInCompound:112 writes the world time).",
    "CHUNK-MARKER": "chunk CaveWiiTileEntitiesComplete absent -> byte 1, "
                    "CaveWiiWallSignMetadataVersion absent -> byte 2, "
                    "CaveWiiBedMetadataVersion absent -> byte 5 (source/"
                    "network/region_archive.c WALL_SIGN_METADATA_VERSION 2, "
                    "BED_METADATA_VERSION 5).",
    "LIGHT": "chunk SkyLight / BlockLight: same length, and every cell that "
             "had light BEFORE (nibble > 0) still has light AFTER, i.e. a "
             "relit plane, never a zeroed or darkened-to-zero one (the light "
             "engine recomputes these from Blocks; exact light is a tracked "
             "score, CLAUDE.md Bucket B; mob spawning reads them, "
             "source/network/server_local.c). HeightMap has no rule.",
    "NEW-CHUNK": "(--fixture only) a chunk that exists only AFTER, with "
                 "max(|x|, |z|) > 6, i.e. outside the fixture's authored "
                 "square (ChunkProviderGenerate.provideChunk). An entity or "
                 "tile entity inside it still fails as a new record. Without "
                 "--fixture no chunk may appear.",
    "SIDECAR": "a file whose exact name is in SIDECAR_FILES appeared in the "
               "world folder. Every sidecar is compared: one present BEFORE "
               "must be present AFTER with the same bytes; `<name>_old` must "
               "have the bytes of BEFORE's or AFTER's `<name>`. level.dat_old "
               "must be byte-identical to BEFORE's level.dat or level.dat_old, "
               "or decode to exactly AFTER's level.dat except the five clock "
               "fields Time, LastPlayed, SizeOnDisk, rainTime, thunderTime "
               "(an autosave of the same session). A region index "
               "(*.mcr.idx) is NOT in the list: the game replays it on open "
               "(source/network/region_archive.c), so a new or changed one "
               "fails (source/network/complex_block_archive.c, "
               "level_archive.c, death_drop_journal.c rotation).",
    "STATS-SESSION": "stats: `saved` is an integer >= before; counters 1000 "
                     "startGame, 1002 loadWorld, 1004 leaveGame grew by at "
                     "most --max-sessions; 1100 playOneMinute grew by at most "
                     "--max-ticks (StatList; source/game/achievements/"
                     "stats_table.h). Every other counter, every achievement "
                     "and the set of records are exact.",
    "GUESTWIN-CLOSE": "(--inspect, #44 lead ruling) the joined guest's saved block "
                      "window was closed: ALL of (1) the game's own restore step "
                      "(server_local_guest.c guest_restore_window) cannot bind it "
                      "right after the Join, (2) the restored window is all zero, "
                      "(3) the guest's item multiset (inventory + 2x2 grid + both "
                      "cursors) equals the saved one exactly, (4) the container's "
                      "tile entity is unchanged (GUESTWIN r2, guest_window_close_"
                      "unbound). Anything else fails.",
    "STATS-BAK-RESTORE": "stats: a `<profile>.bak` present BEFORE is absent "
                         "AFTER only while `<profile>.cwstats` is byte-identical "
                         "to BEFORE's (a save whose promote failed renamed the "
                         "rotated backup back onto the main name, source/game/"
                         "achievements/achievements_persist.c publish_save:"
                         "234-245). Any other missing .bak fails.",
    "EXTRA-FILE":"(--bytes only) a file whose exact name is in EXTRA_FILES "
                  "exists only in AFTER.",
}
# Files the game itself writes next to level.dat (all three versions), as
# exact names relative to the world folder.
SIDECAR_FILES = (
    "level.dat_old", "chests.dat", "chests.dat_old", "signs.dat",
    "signs.dat_old", "chests_dim-1.dat", "chests_dim-1.dat_old",
    "signs_dim-1.dat", "signs_dim-1.dat_old", "death_drops.dat",
    "death_drops.dat_old")
# The exact files the 0.1.2 migration may add under saves/ or stats/ of the
# destination: the bundled tutorial world it copies from templates/
# (source/platform/storage_migrate.c; file list as in tests/fixtures/
# robotfix_b4/r7/saves-manifest.json). No wildcard.
EXTRA_FILES = ("saves/CavEX Tutorial/level.dat",
               "saves/CavEX Tutorial/region/r.0.0.mcr")
LEVEL_OLD_CLOCK = ("Data.Time", "Data.LastPlayed", "Data.SizeOnDisk",
                   "Data.rainTime", "Data.thunderTime")
DEATH_TX_MIN, DEATH_TX_END = 65536, 4294967295
BYTE_SCOPE = ("saves", "stats")
CHUNK_MARKERS = {"CaveWiiTileEntitiesComplete": ("byte", 1),
                 "CaveWiiWallSignMetadataVersion": ("byte", 2),
                 "CaveWiiBedMetadataVersion": ("byte", 5)}
SESSION_STATS = ("s 1000", "s 1002", "s 1004")
AUTHORED_RADIUS = 6     # tools/upgrade_stress_world.py AUTHORED_RADIUS

TNAME = {1: "byte", 2: "short", 3: "int", 4: "long", 5: "float", 6: "double",
         7: "bytes", 8: "string", 9: "list", 10: "compound"}


# ----------------------------------------------------------------- model ----
def val(tag):
    """Comparable, printable value of a scalar tag: (type name, value)."""
    if tag.type == n.TAG_BYTE_ARRAY:
        return ("bytes", len(tag.value), hashlib.sha1(tag.value).hexdigest()[:12])
    return (TNAME[tag.type], tag.value)


def show(v):
    if v is None:
        return "(absent)"
    if v[0] == "bytes":
        return "bytes[%d] sha1 %s" % (v[1], v[2])
    return "%s %r" % (v[0], v[1])


def flatten(tag, prefix, out, raw=None):
    """Every leaf of an NBT tree as path -> value. Item lists are keyed by
    their Slot byte, other lists by index. A compound and a list also record
    that they exist (path + "{}" / "[]"), so an empty one cannot vanish
    unseen; a non-empty list records its element type (an empty NBT list's
    type byte carries no data: Beta writes 1, CaveWii writes 10)."""
    if tag.type == n.TAG_COMPOUND:
        if prefix:
            out[prefix + "{}"] = ("compound", "")
        seen = set()
        for key, child in tag.value:
            name = key
            while name in seen:
                name += "#dup"
            seen.add(name)
            flatten(child, prefix + "." + name if prefix else name, out, raw)
    elif tag.type == n.TAG_LIST:
        out[prefix + "[]"] = ("list", TNAME.get(tag.elem, "?") if tag.value else "empty")
        by_slot = tag.elem == n.TAG_COMPOUND and tag.value and all(
            (n.child(t, "Slot") is not None and n.child(t, "Slot").type == n.TAG_BYTE)
            for t in tag.value)
        used = set()
        for i, child in enumerate(tag.value):
            key = "slot=%d" % (n.child(child, "Slot").value & 255) if by_slot else str(i)
            while key in used:
                key += "#dup"
            used.add(key)
            flatten(child, "%s[%s]" % (prefix, key), out, raw)
    else:
        out[prefix] = val(tag)
        if raw is not None and tag.type == n.TAG_BYTE_ARRAY:
            raw[prefix] = tag.value


def guest_private(fields, raw):
    """Replace CaveWiiPrivate's hash by its 15 stacks (id:u16, damage:u16,
    count:u8; source/network/server_local_guest.c guest_private_write)."""
    for path in [p for p in raw if p.endswith(".CaveWiiPrivate")]:
        blob = raw[path]
        if len(blob) != 75:
            continue
        del fields[path]
        for k in range(15):
            iid, damage, count = struct.unpack_from(">HHB", blob, k * 5)
            for name, value in (("id", iid), ("Damage", damage), ("Count", count)):
                fields["%s[stack=%d].%s" % (path, k, name)] = ("short", value)


def nbt_duplicates(tag, prefix=""):
    """Every compound path that holds the same tag name twice. Beta's
    NBTTagCompound is a map (one value per name); this tool keeps the last
    copy, #43's cNBT lookup (nbt_find_by_path) the first, so the two would
    read different data: a duplicate is never accepted."""
    out = []
    if tag.type == n.TAG_COMPOUND:
        seen = set()
        for key, child in tag.value:
            here = prefix + "." + key if prefix else key
            if key in seen:
                out.append(here)
            seen.add(key)
            out += nbt_duplicates(child, here)
    elif tag.type == n.TAG_LIST:
        for i, child in enumerate(tag.value):
            out += nbt_duplicates(child, "%s[%d]" % (prefix, i))
    return out


def decode_level(blob, dups=None):
    fields, raw = {}, {}
    root = n.decode_root(gzip.decompress(blob))[1]
    if dups is not None:
        dups += ["level.dat:" + d for d in nbt_duplicates(root)]
    flatten(root, "", fields, raw)
    guest_private(fields, raw)
    return fields


class Entity:
    def __init__(self, dim, tag):
        self.dim = dim
        self.fields = {}
        flatten(tag, "", self.fields)
        self.kind = self.fields.get("id", ("string", "?"))[1]
        self.pos = tuple(self.fields.get("Pos[%d]" % k, ("double", 0.0))[1]
                         for k in range(3))

    def get(self, *names, default=0):
        for name in names:
            if name in self.fields:
                return self.fields[name][1]
        return default

    def identity(self):
        """What the entity IS (never what it is doing): used only to pair a
        BEFORE entity with its AFTER record, so that a changed field is
        reported as that field. Every field is compared after pairing."""
        sig = [self.kind]
        if self.kind == "Item":
            sig += [self.get("Item.id"), self.get("Item.Damage")]
        elif self.kind == "Minecart":
            sig += [self.get("Type")]
        elif self.kind == "Painting":
            sig += [self.get("Motive", default=None)]
        elif self.kind == "Sheep":
            sig += [self.get("Color", "CaveWiiFleeceColor"),
                    self.get("Sheared", "CaveWiiSheared")]
        elif self.kind == "Pig":
            sig.append(self.get("Saddle"))
        elif self.kind == "Wolf":
            sig.append(self.get("Owner", default=""))
        elif self.kind == "Creeper":
            sig.append(self.get("powered"))
        return repr(sig)

    def label(self):
        extra = ""
        if self.kind == "Item":
            extra = " item %s x%s damage %s" % (
                self.get("Item.id"), self.get("Item.Count"), self.get("Item.Damage"))
        elif self.kind == "Sheep":
            extra = " colour %s%s" % (self.get("Color", "CaveWiiFleeceColor"),
                                      " sheared" if self.get("Sheared", "CaveWiiSheared") else "")
        elif self.kind == "Wolf":
            extra = " owner %r" % self.get("Owner", default="")
        elif self.kind == "Painting":
            extra = " %s" % self.get("Motive", default="?")
        elif self.kind == "Minecart":
            extra = " type %s" % self.get("Type")
        elif self.kind == "Pig" and self.get("Saddle"):
            extra = " saddled"
        elif self.kind == "Creeper" and self.get("powered"):
            extra = " powered"
        return "dim%d/entity[%s%s @%.2f,%.2f,%.2f]" % (
            (self.dim, self.kind, extra) + self.pos)


def is_sidecar(rel):
    return rel in SIDECAR_FILES


def nibbles(plane):
    for byte in plane:
        yield byte & 15
        yield byte >> 4


class World:
    """One decoded world folder."""

    def __init__(self, folder):
        self.folder = Path(folder)
        self.dups = []
        self.level = decode_level((self.folder / "level.dat").read_bytes(), self.dups)
        self.chunks = {}      # (dim, cx, cz) -> dict
        self.payload = {}     # (dim, cx, cz) -> stored record bytes
        self.tiles = {}       # (dim, x, y, z, id) -> fields
        self.entities = []
        for record in oldsaves.regions(self.folder):
            dim, cx, cz = record["key"]
            self.payload[record["key"]] = record["payload"]
            lv = n.child(record["root"], "Level")
            self.dups += ["dim%d/chunk[%d,%d]:%s" % (dim, cx, cz, d)
                          for d in nbt_duplicates(record["root"])]
            chunk = {"scalars": {}}
            for key, tag in lv.value:
                if key in ("Blocks", "Data", "SkyLight", "BlockLight", "HeightMap"):
                    chunk[key] = tag.value
                elif key == "TileEntities":
                    for te in tag.value:
                        fields = {}
                        flatten(te, "", fields)
                        pos = tuple(fields.get(k, ("int", None))[1] for k in "xyz")
                        tid = (dim,) + pos + (fields.get("id", ("string", "?"))[1],)
                        while tid in self.tiles:
                            tid = tid[:-1] + (tid[-1] + "#dup",)
                        self.tiles[tid] = fields
                elif key == "Entities":
                    self.entities += [Entity(dim, e) for e in tag.value
                                      if e.type == n.TAG_COMPOUND]
                    if any(e.type != n.TAG_COMPOUND for e in tag.value):
                        chunk["scalars"]["Entities#not-compound"] = ("list", "")
                else:
                    flatten(tag, key, chunk["scalars"])
            self.chunks[(dim, cx, cz)] = chunk
        self.maps = {}
        data = self.folder / "data"
        if data.is_dir():
            for file in sorted(data.glob("*.dat")):
                blob = file.read_bytes()
                if file.name != "idcounts.dat":
                    blob = gzip.decompress(blob)
                fields = {}
                tree = n.decode_root(blob)[1]
                self.dups += ["data/%s:%s" % (file.name, d) for d in nbt_duplicates(tree)]
                flatten(tree, "", fields)
                self.maps[file.name] = fields
        known = lambda p: (p.name == "level.dat" or p.suffix == ".mcr"
                           or (p.parent.name == "data" and p.suffix == ".dat"))
        self.other_files = {p.relative_to(self.folder).as_posix(): p
                            for p in self.folder.rglob("*")
                            if p.is_file() and not known(p)}
        self.total_bytes = sum(p.stat().st_size for p in self.folder.rglob("*")
                               if p.is_file())

    def time(self):
        return self.level.get("Data.Time", ("long", 0))[1]

    def stack_count(self):
        slots = sum(1 for p in self.level
                    if p.endswith("].id") and "Inventory[" in p)
        slots += sum(1 for p, v in self.level.items()
                     if "CaveWiiPrivate[stack=" in p and p.endswith(".id") and v[1])
        slots += sum(1 for f in self.tiles.values() for p in f
                     if p.startswith("Items[") and p.endswith(".id"))
        slots += sum(1 for e in self.entities for p in e.fields
                     if p.endswith(".id") and (p.startswith("Items[") or p == "Item.id"))
        return slots


def parse_stats(path):
    """achievements_persist.h format v1 -> ({key: value}, problems)."""
    out, problems = {}, []
    crc, body_done = 0, False
    for raw in path.read_bytes().split(b"\n"):
        if not raw:
            continue
        text = raw.decode("ascii", "replace").rstrip("\r")
        if text.startswith("end "):
            parts = text.split()
            records = sum(1 for v in out.values() if v[0] == "record")
            try:
                ok = (len(parts) == 3 and int(parts[1]) == records
                      and int(parts[2], 16) == crc)
            except ValueError:
                ok = False
            if not ok:
                problems.append("end line does not match the records (count / crc32)")
            body_done = True
            break
        crc = zlib.crc32(raw + b"\n", crc)
        parts = text.split()
        if parts[0] in ("s", "a") and len(parts) >= 4 and all(
                p.isdigit() for p in parts[1:4]):
            key = "%s %s" % (parts[0], parts[1])
            if key in out:
                problems.append("duplicate record " + key)
            out[key + " local"] = ("int", int(parts[2]))
            out[key + " remote"] = ("int", int(parts[3]))
            out[key] = ("record", "")
            if parts[0] == "a":
                out[key + " first"] = ("string", parts[4] if len(parts) > 4 else "")
        else:
            key = parts[0]
            while key in out:
                key += "#dup"
            out[key] = ("string", " ".join(parts[1:]))
    if not body_done:
        problems.append("no end line (torn file)")
    return out, problems


class Snapshot:
    """A data root (saves/ + stats/), a saves folder, or one world folder."""

    def __init__(self, root):
        root = Path(root)
        if not root.is_dir():
            raise ValueError("not a folder: %s" % root)
        if (root / "level.dat").is_file():
            self.worlds = {root.name: root}
            stats_dirs = [root.parent.parent / "stats", root.parent / "stats"]
        else:
            saves = root / "saves" if (root / "saves").is_dir() else root
            self.worlds = {p.parent.name: p.parent
                           for p in sorted(saves.glob("*/level.dat"))}
            stats_dirs = [root / "stats", root.parent / "stats"]
        self.stats, self.stats_bak = {}, {}
        for directory in stats_dirs:
            if directory.is_dir():
                for file in sorted(directory.glob("*.cwstats")):
                    self.stats[file.name] = file
                for file in sorted(directory.glob("*.bak")):
                    self.stats_bak[file.name] = file
                break


# ------------------------------------------------------------- comparison ---
class Report:
    def __init__(self):
        self.fails = []
        self.allowed = {}
        self.notes = []

    def fail(self, path, before, after, why):
        self.fails.append((path, before, after, why))

    def allow(self, rule, path, before=None, after=None):
        assert rule in ALLOWED, rule
        self.allowed.setdefault(rule, []).append((path, before, after))

    def text(self, verbose=False):
        lines = []
        for path, before, after, why in self.fails:
            lines.append("FAIL %s: %s -> %s  [%s]" % (path, before, after, why))
        for rule in sorted(self.allowed):
            rows = self.allowed[rule]
            lines.append("ALLOWED %s x%d: %s" % (rule, len(rows), ALLOWED[rule]))
            for path, before, after in rows if verbose else rows[:3]:
                lines.append("    %s: %s -> %s" % (path, before, after))
            if not verbose and len(rows) > 3:
                lines.append("    ... %d more (--verbose)" % (len(rows) - 3))
        lines += ["NOTE " + note for note in self.notes]
        lines.append("RESULT %s: %d failing difference(s), %d allowed" % (
            "FAIL" if self.fails else "PASS", len(self.fails),
            sum(len(v) for v in self.allowed.values())))
        return "\n".join(lines)


def diff_fields(before, after):
    """(path, before value or None, after value or None) for every leaf that
    differs, in path order."""
    for path in sorted(set(before) | set(after)):
        b, a = before.get(path), after.get(path)
        if b != a:
            yield path, b, a


def why(b, a):
    if a is None:
        return "missing after"
    if b is None:
        return "not in the allowed list (new)"
    if a[0] != b[0]:
        return "type changed"
    return "value changed"


def same_type(b, a, name):
    return b is not None and a is not None and a[0] == b[0] == name


class Compare:
    def __init__(self, before, after, name, report, fixture=False,
                 max_ticks=6000):
        self.b, self.a, self.name, self.r = before, after, name, report
        self.fixture, self.max_ticks = fixture, max_ticks
        self.elapsed = max(0, after.time() - before.time())

    def path(self, rest):
        return "%s/%s" % (self.name, rest)

    def run(self):
        for side, world in (("BEFORE", self.b), ("AFTER", self.a)):
            for where in world.dups:
                self.r.fail(self.path(where), "one tag of this name",
                            "duplicate tag name (%s)" % side,
                            "duplicate NBT tag: this tool reads the last copy, "
                            "#43 (cNBT nbt_find_by_path) the first")
        self.level(self.b.level, self.a.level, "level.dat")
        self.chunks()
        self.tile_entities()
        self.entities()
        self.maps()
        self.sidecars()

    # -- level.dat ---------------------------------------------------------
    def level(self, before, after, label):
        elapsed = max(0, after.get("Data.Time", ("long", 0))[1]
                      - before.get("Data.Time", ("long", 0))[1])
        for path, b, a in diff_fields(before, after):
            full = self.path("%s:%s" % (label, path))
            sb, sa = show(b), show(a)
            actor = next((w for w in ("Data.Player.", "Data.CaveWiiGuest.")
                          if path.startswith(w)), None)
            rest = path[len(actor):] if actor else ""
            if path == "Data.Time" and same_type(b, a, "long") \
                    and b[1] <= a[1] <= b[1] + self.max_ticks:
                self.r.allow("CLOCK", full, sb, sa)
            elif path == "Data.LastPlayed" and same_type(b, a, "long") and a[1] >= b[1]:
                self.r.allow("CLOCK", full, sb, sa)
            elif path == "Data.SizeOnDisk" and same_type(b, a, "long") \
                    and 0 <= a[1] <= self.a.total_bytes:
                self.r.allow("CLOCK", full, sb, sa)
            elif path in ("Data.rainTime", "Data.thunderTime") and same_type(b, a, "int") \
                    and b[1] - elapsed - SKEW <= a[1] <= b[1]:
                self.r.allow("WEATHER", full, sb, sa)
            elif path == "Data.CaveWiiSaveVersion" and (b, a) == (("int", 4), ("int", 5)):
                self.r.allow("SAVE-VERSION", full, sb, sa)
            elif path == "Data.CaveWiiDeathTxCounter" and b is None \
                    and a[0] == "long" and DEATH_TX_MIN <= a[1] < DEATH_TX_END:
                self.r.allow("DEATH-TX", full, sb, sa)
            elif actor and rest.startswith("Motion[") and same_type(b, a, "double") \
                    and self.at_rest(before, actor) and self.at_rest(after, actor):
                self.r.allow("PLAYER-REST", full, sb, sa)
            elif b is None and (path, a) in (
                    ("Data.Player.Sleeping", ("byte", 0)),
                    ("Data.Player.SleepTimer", ("short", 0))):
                self.r.allow("SLEEP-TAGS", full, sb, sa)
            else:
                self.r.fail(full, sb, sa, why(b, a))

    @staticmethod
    def at_rest(level, actor):
        """The actor's whole Motion vector is one of the two rest values."""
        m = [level.get("%sMotion[%d]" % (actor, k)) for k in range(3)]
        return (all(v is not None and v[0] == "double" for v in m)
                and m[0][1] == 0.0 and m[2][1] == 0.0
                and m[1][1] in (0.0, REST_MOTION_Y)
                and "%sMotion[3]" % actor not in level)

    # -- chunks --------------------------------------------------------------
    def chunks(self):
        for key in sorted(self.b.chunks):
            dim, cx, cz = key
            label = "dim%d/chunk(%d,%d)" % key
            if key not in self.a.chunks:
                self.r.fail(self.path(label), "chunk", "(absent)", "chunk missing after")
                continue
            cb, ca = self.b.chunks[key], self.a.chunks[key]
            for path, b, a in diff_fields(cb["scalars"], ca["scalars"]):
                full = self.path("%s:%s" % (label, path))
                if path == "LastUpdate" and same_type(b, a, "long") \
                        and b[1] <= a[1] <= self.a.time() + SKEW:
                    self.r.allow("CHUNK-STAMP", full, show(b), show(a))
                elif b is None and CHUNK_MARKERS.get(path) == a:
                    self.r.allow("CHUNK-MARKER", full, show(b), show(a))
                else:
                    self.r.fail(full, show(b), show(a), why(b, a))
            for name in ("SkyLight", "BlockLight", "HeightMap"):
                ab, aa = cb.get(name), ca.get(name)
                if ab == aa:
                    continue
                full = self.path("%s:%s" % (label, name))
                if ab is None or aa is None or len(ab) != len(aa):
                    self.r.fail(full, "(absent)" if ab is None else "%d bytes" % len(ab),
                                "(absent)" if aa is None else "%d bytes" % len(aa),
                                "chunk array missing or resized")
                elif name == "HeightMap":
                    first = next(i for i in range(len(ab)) if ab[i] != aa[i])
                    self.r.fail("%s[x=%d,z=%d]" % (full, first & 15, first >> 4),
                                "height %d" % ab[first], "height %d" % aa[first],
                                "value changed")
                else:
                    dark = next((i for i, (x, y) in enumerate(zip(nibbles(ab), nibbles(aa)))
                                 if x and not y), None)
                    if dark is None:
                        self.r.allow("LIGHT", full, "%d bytes" % len(ab), "relit")
                    else:
                        self.r.fail("%s[x=%d,y=%d,z=%d]" % (
                            full, cx * 16 + (dark >> 11), dark & 127,
                            cz * 16 + ((dark >> 7) & 15)),
                            "light %d" % (ab[dark >> 1] >> ((dark & 1) * 4) & 15),
                            "light 0", "a lit cell went dark (zeroed plane?)")
            if cb.get("Blocks") == ca.get("Blocks") and cb.get("Data") == ca.get("Data"):
                continue
            bb, ba = cb.get("Blocks"), ca.get("Blocks")
            mb, ma = cb.get("Data"), ca.get("Data")
            if None in (bb, ba, mb, ma) or len(bb) != len(ba) or len(mb) != len(ma):
                self.r.fail(self.path(label + ":Blocks"), "array", "array",
                            "Blocks / Data missing or resized")
                continue
            for i in range(len(bb)):
                nb = (mb[i >> 1] >> ((i & 1) * 4)) & 15
                na = (ma[i >> 1] >> ((i & 1) * 4)) & 15
                if bb[i] == ba[i] and nb == na:
                    continue
                x, z, y = cx * 16 + (i >> 11), cz * 16 + ((i >> 7) & 15), i & 127
                self.r.fail(self.path("dim%d/block(%d,%d,%d)" % (dim, x, y, z)),
                            "id %d meta %d" % (bb[i], nb), "id %d meta %d" % (ba[i], na),
                            "block changed")
        for key in sorted(set(self.a.chunks) - set(self.b.chunks)):
            full = self.path("dim%d/chunk(%d,%d)" % key)
            if self.fixture and max(abs(key[1]), abs(key[2])) > AUTHORED_RADIUS:
                self.r.allow("NEW-CHUNK", full, "(absent)", "chunk")
            else:
                self.r.fail(full, "(absent)", "chunk",
                            "chunk not in the allowed list (new)")

    # -- tile entities ---------------------------------------------------------
    def tile_entities(self):
        for tid in sorted(set(self.b.tiles) | set(self.a.tiles), key=repr):
            dim, x, y, z, kind = tid
            label = self.path("dim%d/te[%s @%s,%s,%s]" % (dim, kind, x, y, z))
            fb, fa = self.b.tiles.get(tid), self.a.tiles.get(tid)
            if fb is None or fa is None:
                self.r.fail(label, "tile entity" if fb else "(absent)",
                            "tile entity" if fa else "(absent)",
                            "tile entity missing after" if fb else
                            "tile entity not in the allowed list (new)")
                continue
            for path, b, a in diff_fields(fb, fa):
                self.r.fail("%s:%s" % (label, path), show(b), show(a), why(b, a))

    # -- entities --------------------------------------------------------------
    def entities(self):
        groups = {}
        for e in self.a.entities:
            groups.setdefault((e.dim, e.identity()), []).append(e)
        for e in self.b.entities:
            bucket = groups.get((e.dim, e.identity()))
            if not bucket:
                self.r.fail(self.path(e.label()), "entity", "(absent)",
                            "entity missing after")
                continue
            best = min(bucket, key=lambda o: dist2(o.pos, e.pos))
            bucket.remove(best)
            label = self.path(e.label())
            for path, b, a in diff_fields(e.fields, best.fields):
                self.r.fail("%s:%s" % (label, path), show(b), show(a), why(b, a))
        for bucket in groups.values():
            for e in bucket:
                self.r.fail(self.path(e.label()), "(absent)", "entity",
                            "entity not in the allowed list (new)")

    # -- maps ------------------------------------------------------------------
    def maps(self):
        for name in sorted(set(self.b.maps) | set(self.a.maps)):
            fb, fa = self.b.maps.get(name), self.a.maps.get(name)
            label = self.path("data/" + name)
            if fb is None or fa is None:
                self.r.fail(label, "file" if fb else "(absent)", "file" if fa else "(absent)",
                            "map file missing after" if fb else
                            "map file not in the allowed list (new)")
                continue
            for path, b, a in diff_fields(fb, fa):
                self.r.fail("%s:%s" % (label, path), show(b), show(a), why(b, a))

    # -- the game's own sidecar files ---------------------------------------------
    def sidecars(self):
        fb, fa = self.b.other_files, self.a.other_files
        digest = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()[:16]
        for rel in sorted(set(fb) | set(fa)):
            full = self.path(rel)
            if rel not in fa:
                self.r.fail(full, "file", "(absent)", "file missing after")
                continue
            if not is_sidecar(rel):
                if rel not in fb:
                    self.r.fail(full, "(absent)", "file",
                                "file not in the allowed list (new)")
                elif digest(fb[rel]) != digest(fa[rel]):
                    self.r.fail(full, "sha256 " + digest(fb[rel]),
                                "sha256 " + digest(fa[rel]), "bytes differ")
                continue
            if rel == "level.dat_old":
                self.level_old(full, fa[rel])
            elif rel.endswith("_old"):
                base = rel[:-4]
                want = {digest(w[base]) for w in (fb, fa) if base in w}
                if digest(fa[rel]) not in want:
                    self.r.fail(full, "sha256 of %s: %s" % (base, " / ".join(sorted(want)) or "(absent)"),
                                "sha256 " + digest(fa[rel]),
                                "not a copy of " + base)
            elif rel in fb and digest(fb[rel]) != digest(fa[rel]):
                self.r.fail(full, "sha256 " + digest(fb[rel]), "sha256 " + digest(fa[rel]),
                            "bytes differ")
            if rel not in fb:
                self.r.allow("SIDECAR", full, "(absent)", "file sha256 " + digest(fa[rel]))

    def level_old(self, full, path):
        """Exact, or exactly AFTER's level.dat but for the named clock fields."""
        blob = path.read_bytes()
        try:
            old = decode_level(blob)
        except Exception as exc:
            self.r.fail(full, "", "unreadable", "cannot be decoded: %s" % exc)
            return
        # SizeOnDisk is shown by the world list (source/game/gui/
        # screen_select_world.c screen_sworld_resolve_step reads it), so the
        # primary's typed bound applies to the backup too, BEFORE the
        # byte-match shortcut: a copy of a bad value is still a bad value.
        size = old.get("Data.SizeOnDisk")
        if size is not None and not (size[0] == "long" and 0 <= size[1] <= self.a.total_bytes):
            self.r.fail("%s:Data.SizeOnDisk" % full, "long 0..%d (AFTER world bytes)"
                        % self.a.total_bytes, show(size), "outside the typed bound")
        exact = [self.b.folder / "level.dat", self.b.folder / "level.dat_old"]
        if any(p.is_file() and p.read_bytes() == blob for p in exact):
            return
        for field, new, was in diff_fields(self.a.level, old):
            ok = field in LEVEL_OLD_CLOCK and same_type(new, was, new[0] if new else "")
            if ok and field in ("Data.Time", "Data.LastPlayed"):
                ok = was[1] <= new[1] and was[1] >= self.b.level.get(field, was)[1]
            elif ok and field in ("Data.rainTime", "Data.thunderTime"):
                ok = new[1] <= was[1] <= self.b.level.get(field, was)[1]
            if not ok:
                self.r.fail("%s:%s" % (full, field), "level.dat has " + show(new),
                            show(was), "level.dat_old is neither BEFORE's file "
                            "nor an autosave of AFTER's")

    def save_evidence(self):
        """What the files themselves show about a real save (the runner still
        has to quote the log rows named in the recipe)."""
        fa, fb = self.a.other_files, self.b.other_files
        rewritten = {0: 0, -1: 0}
        for key, payload in self.b.payload.items():
            if key in self.a.payload and self.a.payload[key] != payload:
                rewritten[key[0]] += 1
        unload = all(name in fa and (name not in fb or name + "_old" in fa)
                     for name in ("chests.dat", "signs.dat"))
        return dict(ticks=self.a.time() - self.b.time(), unload=unload,
                    rewritten=rewritten)


def dist2(p, q):
    return sum((a - b) ** 2 for a, b in zip(p, q))


def compare_stats(before, after, report, max_ticks, max_sessions):
    # A stats backup never disappears: the writer replaces `.bak` only by
    # rotating the committed file onto it (achievements_persist.c
    # publish_save:216-224, remove + rename in one step) and keeps it when
    # the main file was corrupt (:206-215). The one documented way it goes:
    # a save whose final promote fails renames the just-rotated `.bak` back
    # onto the main name (:234-245), so AFTER has no `.bak` and its main file
    # is byte-identical to BEFORE's main (rule STATS-BAK-RESTORE). Any other
    # missing `.bak` FAILS. Its content may change (the rotation); the
    # reader leg decodes it.
    for name in sorted(set(before.stats_bak) - set(after.stats_bak)):
        main = name[:-len(".bak")] + ".cwstats"
        if main in before.stats and main in after.stats and \
                before.stats[main].read_bytes() == after.stats[main].read_bytes():
            report.allow("STATS-BAK-RESTORE", "stats/" + name, "file", "(absent)")
        else:
            report.fail("stats/" + name, "file", "(absent)",
                        "stats backup deleted (only a failed save's restore may "
                        "remove it, and then the main file is unchanged)")
    for name in sorted(set(before.stats) | set(after.stats)):
        label = "stats/" + name
        if name not in after.stats:
            report.fail(label, "file", "(absent)", "stats file missing after")
            continue
        if name not in before.stats:
            report.fail(label, "(absent)", "file",
                        "stats file not in the allowed list (new)")
            continue
        fb, pb = parse_stats(before.stats[name])
        fa, pa = parse_stats(after.stats[name])
        for problem in pb:
            report.fail(label, "file", "file", "BEFORE " + problem)
        for problem in pa:
            report.fail(label, "file", "file", "AFTER " + problem)
        stats_rules(report, label, fb, fa, max_ticks, max_sessions)


def stats_rules(report, label, fb, fa, max_ticks, max_sessions):
    """Every record of two parsed stats files: exact except STATS-SESSION."""
    for path, b, a in diff_fields(fb, fa):
        full = "%s:%s" % (label, path)
        key, _, column = path.rpartition(" ")
        grew = same_type(b, a, "int") and a[1] >= b[1]
        if path == "saved" and b and a and b[1].isdigit() and a[1].isdigit() \
                and int(a[1]) >= int(b[1]):
            report.allow("STATS-SESSION", full, show(b), show(a))
        elif column == "local" and key in SESSION_STATS and grew \
                and a[1] - b[1] <= max_sessions:
            report.allow("STATS-SESSION", full, show(b), show(a))
        elif path == "s 1100 local" and grew and a[1] - b[1] <= max_ticks:
            report.allow("STATS-SESSION", full, show(b), show(a))
        else:
            report.fail(full, show(b), show(a), why(b, a))


def compare(before_root, after_root, worlds=None, fixture=False, max_ticks=6000,
            max_sessions=3, require_unload=False):
    """Semantic comparison. Returns a Report."""
    report = Report()
    before, after = Snapshot(before_root), Snapshot(after_root)
    names = list(worlds) if worlds else sorted(before.worlds)
    if not names:
        report.fail(str(before_root), "(no world)", "", "BEFORE holds no level.dat")
    for name in names:
        if name not in before.worlds:
            report.fail(name, "(absent)", "", "world not in BEFORE")
            continue
        if name not in after.worlds:
            report.fail(name, "world", "(absent)", "world missing after")
            continue
        try:
            wb = World(before.worlds[name])
        except Exception as exc:  # a damaged input is a finding, not a crash
            report.fail(name, "unreadable", "", "BEFORE cannot be decoded: %s" % exc)
            continue
        try:
            wa = World(after.worlds[name])
        except Exception as exc:
            report.fail(name, "world", "unreadable", "AFTER cannot be decoded: %s" % exc)
            continue
        job = Compare(wb, wa, name, report, fixture, max_ticks)
        job.run()
        ev = job.save_evidence()
        report.notes.append(
            "%s: %d chunks, %d tile entities, %d entities, %d item stacks before; "
            "%d / %d / %d / %d after" % (
                name, len(wb.chunks), len(wb.tiles), len(wb.entities), wb.stack_count(),
                len(wa.chunks), len(wa.tiles), len(wa.entities), wa.stack_count()))
        report.notes.append(
            "%s save evidence: world time %+d ticks; Save and quit sidecars "
            "(chests.dat, signs.dat) %s; chunk records rewritten: %d Overworld, "
            "%d Nether" % (name, ev["ticks"],
                           "written" if ev["unload"] else "NOT written",
                           ev["rewritten"][0], ev["rewritten"][-1]))
        if require_unload and not (ev["ticks"] > 0 and ev["unload"]):
            report.fail(name, "", "", "no proof of a real Save and quit: the world "
                        "clock did not advance or chests.dat / signs.dat were not "
                        "(re)written by the unload")
    if not worlds:
        for name in sorted(set(after.worlds) - set(before.worlds)):
            report.fail(name, "(absent)", "world",
                        "world not in the allowed list (new)")
    compare_stats(before, after, report, max_ticks, max_sessions)
    return report


def compare_bytes(before_root, after_root):
    """saves/ and stats/ of BEFORE must be in AFTER with identical bytes, and
    AFTER may hold more files there only from EXTRA_FILES."""
    report = Report()
    before_root, after_root = Path(before_root), Path(after_root)
    scoped = any((before_root / d).is_dir() for d in BYTE_SCOPE)

    def files(root):
        tops = [root / d for d in BYTE_SCOPE if (root / d).is_dir()] if scoped else [root]
        return {p.relative_to(root).as_posix(): p
                for top in tops for p in top.rglob("*") if p.is_file()}
    digest = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()
    files_b, files_a = files(before_root), files(after_root)
    if not files_b:
        report.fail(str(before_root), "(no files)", "", "BEFORE is empty")
    for rel in sorted(files_b):
        if rel not in files_a:
            report.fail(rel, "file", "(absent)", "file missing after")
            continue
        hb, ha = digest(files_b[rel]), digest(files_a[rel])
        if hb != ha:
            report.fail(rel, "sha256 %s (%d B)" % (hb[:16], files_b[rel].stat().st_size),
                        "sha256 %s (%d B)" % (ha[:16], files_a[rel].stat().st_size),
                        "bytes differ")
    for rel in sorted(set(files_a) - set(files_b)):
        if rel in EXTRA_FILES:
            report.allow("EXTRA-FILE", rel, "(absent)", "file")
        else:
            report.fail(rel, "(absent)", "file", "file not in the allowed list (new)")
    report.notes.append("%d files in BEFORE, %d in AFTER (%s)" % (
        len(files_b), len(files_a),
        "saves/ and stats/ only" if scoped else "whole folder"))
    return report


# ------------------------------------------------------ the #43 reader leg ---
# merge/ASTRA-UPGSTRESS-READER-PLAN.md. The comparison above judges files with
# this tool's own decoder; it can PASS a save the game rejects (a torn
# sidecar, a stats row with trailing junk, a chest record in the wrong chunk).
# inspect() opens disposable copies of AFTER with the real #43 decoders
# (tests/test_upgstress_native.c "inspect", the test_upgstress_native target
# linked against the same game objects) and compares what they read with the
# AUTHORED fixture (upgrade_stress_world.expected_reader_state of BEFORE):
#   census   every allocated chunk of both dimensions, read raw BEFORE any
#            open can repair it (region_archive_get_chunk, both record
#            outputs); false / recovered / a skipped row / a changed file FAIL;
#   sidecars each flat archive alone (chests.dat, signs.dat, the _dim-1 pair),
#            then each present `_old` alone under the primary name; presence
#            is checked here because the decoders accept "both absent";
#   level    level.dat alone, then level.dat_old alone under that name
#            (level_archive_create + level_archive_read_inventory);
#   stats    player1 / player2 alone, then each `.bak` alone: STATS_LOAD_OK;
#   open     the normal open on an intact copy (server_local_load_world_impl,
#            server_local_guest_create where a guest is saved, both worlds
#            admitted, every chunk loaded), live holders as a chunk save
#            gathers them; the copy must not change.
# Every holder (host, guest + private stacks + window, chests, furnaces,
# dispensers, dropped items, chest carts), sign text, jukebox, note block,
# spawner and entity identity must equal the authored fixture. A known #43
# refusal is reported as such: "EXPECTED-43-FAIL GUESTWIN" (a guest saved
# with a block window in a dimension the host is not in; merge/GUESTWIN-
# DIAG.md) is a FAIL with its exact reason, never worked around.
INSPECT_SCHEMA = 1
FLAT_SIDECARS = {"chests.dat": ("chest", 0), "signs.dat": ("sign", 0),
                 "chests_dim-1.dat": ("chest", -1), "signs_dim-1.dat": ("sign", -1)}
# The pair of the host's saved Dimension is required (every build writes the
# slot-0 pair at unload; source/network/complex_block_archive.c
# cba_chest_file; server_local.c:19307-19318); every present one is exact.
# Loader messages of a fallback that changes no file (server_local.c).
HOST_FALLBACK_LOG = ("malformed world SpawnXYZ", "malformed Player.SpawnXYZ ignored")
STATS_PROFILES = ("player1", "player2")


def _tree_digest(folder):
    return {p.relative_to(folder).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in sorted(Path(folder).rglob("*")) if p.is_file()}


def _native(native, args, out, cwd):
    """(rows, failure text or None). Rows are the JSON Lines written so far."""
    proc = subprocess.run([str(native), "inspect"] + [str(a) for a in args] + [str(out)],
                          cwd=str(cwd), capture_output=True, timeout=1800)
    (Path(cwd) / ("native-%s.log" % args[0])).write_bytes(proc.stdout + proc.stderr)
    rows = []
    if Path(out).is_file():
        for line in Path(out).read_text().splitlines():
            row = json.loads(line)
            if row.get("v") != INSPECT_SCHEMA:
                return rows, "native row schema %r, this tool reads %d" % (
                    row.get("v"), INSPECT_SCHEMA)
            rows.append(row)
    if proc.returncode == 0:
        return rows, None
    text = (proc.stdout + proc.stderr).decode(errors="replace")
    named = [l[len("INSPECT-FAIL "):] for l in text.splitlines()
             if l.startswith("INSPECT-FAIL ")]
    if named:
        return rows, named[-1]
    return rows, "native reader exit %d: %s" % (
        proc.returncode, " | ".join(text.strip().splitlines()[-3:]))


def _plan(world, file):
    records = oldsaves.regions(world)
    file.write_text("".join("%d %d %d %d %d\n" % (
        r["key"][0], r["region"][0], r["region"][1], r["key"][1], r["key"][2])
        for r in records))
    return records


def _value(row):
    if row["k"] == "holder":
        return ("items", tuple(tuple(s) for s in row["items"]))
    if row["k"] == "sign":
        return ("lines", tuple(row["lines"]))
    if row["k"] == "jukebox":
        return ("record", row["record"])
    if row["k"] == "note":
        return ("note", row["note"])
    return ("mob", row["mob"])


def _state(rows, src):
    """holders {(dim, holder): [values]}, entities {dim: [(kind, pos)]},
    chunks {(dim, cx, cz): (te, entities)} of one native source."""
    holders, entities, chunks = {}, {0: [], -1: []}, {}
    for r in rows:
        if r["src"] != src:
            continue
        if r["k"] == "chunk":
            chunks[(r["dim"], r["cx"], r["cz"])] = (r["te"], r["entities"])
            if "blocks" in r:
                chunks[("terrain", r["dim"], r["cx"], r["cz"])] = (
                    r["blocks"], r["data"], r["height"])
        elif r["k"] == "entity":
            entities.setdefault(r["dim"], []).append((r["kind"], "%.3f,%.3f,%.3f" % tuple(r["pos"])))
        elif r["k"] in ("holder", "sign", "jukebox", "note", "spawner"):
            holders.setdefault((r["dim"], r["holder"]), []).append(_value(r))
    for v in list(holders.values()) + list(entities.values()):
        v.sort()
    return holders, entities, chunks


def _short(v, limit=160):
    text = repr(v)
    return text if len(text) <= limit else text[:limit] + "...(%d chars)" % len(text)


def _compare_holders(report, label, expected, got, subset=False):
    """Exact (or, for a flat legacy table, every row present must match)."""
    bad = 0
    for key in sorted(set(expected) | set(got), key=repr):
        dim, holder = key
        want, have = expected.get(key), got.get(key)
        if want == have or (subset and have is None):
            continue
        cause = ("missing in the game's read" if have is None else
                 "not in the authored fixture" if want is None else "differs")
        report.fail("%s dim %d %s" % (label, dim, holder),
                    _short(want) if want is not None else "(absent)",
                    _short(have) if have is not None else "(absent)", cause)
        bad += 1
    return bad


def _multiset(items, private):
    """(id, damage) -> total count over inventory slots and the 15 private
    stacks (2x2 grid, personal cursor, window cursor, workbench grid)."""
    total = {}
    for _slot, iid, count, damage in tuple(items) + tuple(private):
        total[(iid, damage)] = total.get((iid, damage), 0) + count
    return total


WINDOW_HOLDER = {3: "chest", 4: "chest", 2: "furnace", 6: "dispenser"}   # windowc -> holder


def guestwin_close(by, g, got, expected, rows):
    """Rule GUESTWIN-CLOSE (lead ruling for #44, GUESTWIN r2 fix:
    server_local_guest.c guest_private_read -> guest_window_close_unbound).
    None: the saved window was not closed (no rule involved). True: ALL of
    (1) the saved window names a container the game's own restore step
        cannot bind right after the Join (probe row, server_local_guest.c
        guest_restore_window via its test seam, before any reader load);
    (2) the restored window is fully closed (8 zero ints);
    (3) the guest's item multiset -- inventory + 2x2 grid + personal cursor
        + window cursor (+ workbench grid) -- equals the saved one exactly;
    (4) the container's own tile entity is unchanged (live and census).
    Else: the text of the first condition that fails."""
    if not g["window"][0] or got["window"] == g["window"]:
        return None
    if got["window"] != [0] * 8:
        return "the restored window is not fully closed"
    probe = by.get(("guestwin", None))
    if probe is None or probe["probe"] != list(g["window"]):
        return "no unbindability probe of the saved window"
    if probe["bindable"]:
        return "the saved window is BINDABLE (the game's restore binds it), yet it was closed"
    want, have = _multiset(g["items"], g["private"]), _multiset(got["items"], got["private"])
    if want != have:
        lost = {k: v - have.get(k, 0) for k, v in want.items() if v > have.get(k, 0)}
        extra = {k: v - want.get(k, 0) for k, v in have.items() if v > want.get(k, 0)}
        return "item multiset differs: missing %s, extra %s" % (lost, extra)
    dim, (x, y, z) = g["dim"], g["window"][2:5]
    key = (dim, "%s@%d,%d,%d" % (WINDOW_HOLDER.get(g["window"][0], "chest"), x, y, z))
    if key not in expected["holders"]:
        return "the saved window names no container of the fixture (%s)" % key[1]
    # (the census leg compares every raw tile entity, this container too)
    holders, _, _ = _state(rows, "live-1" if dim == -1 else "live0")
    if holders.get(key) != expected["holders"][key]:
        return "the container %s changed in the live world" % key[1]
    return True


def _inspect_world(report, native, name, before_world, after_world, work):
    expected = gen.expected_reader_state(before_world)
    label = lambda what: "%s/%s" % (name, what)
    notes = []
    # 1. census of the raw records, on a copy whose bytes must not move
    census = work / "census" / name
    shutil.copytree(after_world, census)
    digest = _tree_digest(census)
    try:
        records = _plan(census, work / "census-plan.txt")
    except Exception as exc:
        report.fail(label("census"), "", "", "region files invalid: %s" % exc)
        return
    rows, why = _native(native, ["census", census, work / "census-plan.txt"],
                        work / "census.jsonl", work)
    after_digest = _tree_digest(census)
    for rel in sorted(set(digest) | set(after_digest)):
        if digest.get(rel) != after_digest.get(rel):
            report.fail(label(rel), "unchanged", "changed", "inspection changed a "
                        "file (region or index rewritten on read)")
    if why:
        report.fail(label("census"), "", "", why)
    holders, entities, chunks = _state(rows, "census")
    for r in records:
        dim, cx, cz = r["key"]
        lv = n.child(r["root"], "Level")
        raw = tuple(len(n.child(lv, k).value) if n.child(lv, k) is not None else 0
                    for k in ("TileEntities", "Entities"))
        got = chunks.get((dim, cx, cz))
        if got is None:
            if not why:
                report.fail(label("census"), "", "", "census dim %d chunk %d,%d: not read"
                            % (dim, cx, cz))
            continue
        for what, want, have in (("tile entity", raw[0], got[0]), ("entities", raw[1], got[1])):
            if want != have:
                report.fail(label("census"), "%d rows in the record" % want,
                            "%d decoded" % have, "census dim %d chunk %d,%d: %s: a row was "
                            "skipped by the #43 parser" % (dim, cx, cz, what))
    if not why:
        _compare_holders(report, label("census"), expected["holders"], holders)
        for dim in (0, -1):
            if entities.get(dim, []) != expected["entities"][dim]:
                report.fail(label("census entities dim %d" % dim),
                            _short(expected["entities"][dim]), _short(entities.get(dim, [])),
                            "entity identities differ")
        for key, want in sorted(expected["terrain"].items()):
            have = chunks.get(("terrain",) + key)
            if have != want:
                report.fail(label("census"), "Blocks/Data/HeightMap crc32 %s" % (want,),
                            "%s" % (have,), "census dim %d chunk %d,%d: the terrain "
                            "#43 decoded differs from the fixture" % key)
        notes.append("census %d chunks, %d holders, %d entities" % (
            len([k for k in chunks if k[0] != "terrain"]), sum(len(v) for v in holders.values()),
            sum(len(v) for v in entities.values())))
    # 2. sidecars, each primary and each backup alone. EXACT, not a subset:
    # the flat archive is a legacy source of truth for any chunk without
    # CaveWiiTileEntitiesComplete (merge/NETHERSIDECAR-DIAG.md (3): marked
    # chunks drop the flat rows, server_world.c:4194-4196 / 4267-4269; the
    # authored fixture's chunks carry no marker until a game rewrites them),
    # so a missing, extra or different flat row FAILS even when the chunk NBT
    # holds the same data. Required: the pair of the dimension the host saved
    # in (slot 0 writes only its own pair, server_local.c:19307-19318).
    flat = []
    host_dim = n.path(oldsaves.read_level(after_world), "Data.Player.Dimension").value
    for file, (kind, dim) in FLAT_SIDECARS.items():
        primary, backup = after_world / file, after_world / (file + "_old")
        if not primary.is_file():
            if dim == (-1 if host_dim == -1 else 0) or backup.is_file():
                report.fail(label(file), "file", "(absent)",
                            "required primary missing" + (" (only the backup exists)"
                                                         if backup.is_file() else ""))
            if not backup.is_file():
                continue
        for source, tag in ((primary, file), (backup, file + "_old")):
            if not source.is_file():
                continue
            box = work / "sidecar" / name / tag
            box.mkdir(parents=True)
            shutil.copyfile(source, box / file)   # alone, under the primary name
            rows, why = _native(native, ["sidecar", box, kind, dim],
                                work / ("sidecar-%s.jsonl" % tag), work)
            if why:
                report.fail(label(tag), "", "", why)
                continue
            src = "flat-1" if dim == -1 else "flat0"
            got, _, _ = _state(rows, src)
            _compare_holders(report, label(tag), {k: v for k, v in expected["holders"].items()
                                                   if k[0] == dim and k[1].startswith(kind + "@")},
                             got)
            flat.append("%s %d rows" % (tag, sum(r.get("rows", 0) for r in rows if r["k"] == "flat")))
    notes.append("sidecars " + (", ".join(flat) or "none"))
    # 3. level.dat and level.dat_old, each alone as level.dat
    for tag in ("level.dat", "level.dat_old"):
        source = after_world / tag
        if not source.is_file():
            if tag == "level.dat":
                report.fail(label(tag), "file", "(absent)", "missing")
            continue
        box = work / "level" / name / tag
        box.mkdir(parents=True)
        shutil.copyfile(source, box / "level.dat")
        rows, why = _native(native, ["level", box], work / ("level-%s.jsonl" % tag), work)
        if why:
            report.fail(label(tag), "", "", why)
            continue
        got = [r for r in rows if r["k"] == "holder" and r["holder"] == "host"]
        have = tuple(tuple(s) for s in got[0]["items"]) if got else None
        if have != expected["host"]["items"]:
            report.fail(label(tag + " host inventory"), _short(expected["host"]["items"]),
                        _short(have), "level_archive_read_inventory read a different inventory")
    notes.append("level.dat%s read alone" % (" + level.dat_old" if (after_world / "level.dat_old").is_file() else ""))
    # 3b. every map and idcounts.dat alone, through the game's own loaders
    data = after_world / "data"
    for mid, want in sorted(expected["maps"].items()):
        tag = "data/map_%d.dat" % mid
        if not (data / ("map_%d.dat" % mid)).is_file():
            report.fail(label(tag), "file", "(absent)", "map missing")
            continue
        box = work / "map" / name / str(mid)
        (box / "data").mkdir(parents=True)
        shutil.copyfile(data / ("map_%d.dat" % mid), box / "data" / ("map_%d.dat" % mid))
        rows, why = _native(native, ["map", box, mid], work / ("map-%d.jsonl" % mid), work)
        if why:
            report.fail(label(tag), "", "", why)
            continue
        got = [r for r in rows if r["k"] == "map"][0]
        have = {"dim": got["dim"], "xCenter": got["xCenter"], "zCenter": got["zCenter"],
                "scale": got["scale"], "colors_crc32": got["colors_crc32"]}
        if have != want:
            report.fail(label(tag), _short(want), _short(have),
                        "map_data_archive_load read a different map (blank replacement?)")
    if expected["idcounts"] is not None:
        tag = "data/idcounts.dat"
        stored = expected["idcounts"].get("map", 0)
        want = (stored + 1 + 32768) % 65536 - 32768      # Java short + 1
        want = 1 if want == 0 else want                     # map_idcounts.c: 0 reserved
        if not (data / "idcounts.dat").is_file():
            report.fail(label(tag), "file", "(absent)", "idcounts missing")
        else:
            box = work / "idcounts" / name
            (box / "data").mkdir(parents=True)
            shutil.copyfile(data / "idcounts.dat", box / "data" / "idcounts.dat")
            rows, why = _native(native, ["idcounts", box], work / "idcounts.jsonl", work)
            if why:
                report.fail(label(tag), "", "", why)
            else:
                have = [r for r in rows if r["k"] == "idcounts"][0]["next_map"]
                if have != want:
                    report.fail(label(tag), "next map id %d (stored map %d)" % (want, stored),
                                "next map id %d" % have, "idcounts.dat not read as saved "
                                "(an unreadable table restarts at 1, map_idcounts.c:213-243)")
    notes.append("%d maps + idcounts read alone" % len(expected["maps"]))
    # 4. the normal open on an intact copy
    opened = work / "open" / name
    shutil.copytree(after_world, opened)
    digest = _tree_digest(opened)
    _plan(opened, work / "open-plan.txt")
    probe = (expected["guest"] or {}).get("window", [0] * 8)
    rows, why = _native(native, ["open", opened, work / "open-plan.txt"]
                        + (list(probe) if probe[0] else []), work / "open.jsonl", work)
    after_digest = _tree_digest(opened)
    for rel in sorted(set(digest) | set(after_digest)):
        if digest.get(rel) != after_digest.get(rel):
            report.fail(label(rel), "unchanged" if rel in digest else "(absent)",
                        "changed" if rel in after_digest else "(absent)",
                        "the normal open changed a file (recovery or migration)")
    if why:
        report.fail(label("open"), "", "", why)
        if "EXPECTED-43-FAIL" in why:
            report.notes.append("%s: EXPECTED #43 FAILURE, known and being fixed "
                                "(GUESTWIN): %s" % (name, why))
    by = {}
    for r in rows:
        if r["src"] == "open":
            by[(r["k"], r.get("holder", r.get("who")))] = r
    # Host (and guest) pose as the loader left it. Fallbacks that change no
    # file and are caught here (file:line in the clone's source/network):
    #  F1 server_local.c:21528-21547 malformed world SpawnXYZ -> 0,80,0
    #     (world spawn differs + log line);
    #  F2 server_local.c:21562-21577 Player Pos/Rotation/Dimension unreadable
    #     -> world spawn + 0.5, eye height, rotation 0, Overworld, then the
    #     server_local.c:21859-21880 anti-suffocation push-up (pos/rot differ);
    #  F3 server_local.c:21623-21638 + 21881-21890 LastPlayed == 0 first-join
    #     probes (Beta eye / push-up) may raise Y (pos differs);
    #  F4 server_local.c:21757-21762 malformed Player.SpawnXYZ -> no bed
    #     spawn (bed differs + log line);
    #  F5 server_local_guest.c:397-398 / 444-448 a guest with no record
    #     joins at the host's pose (guest pose differs); a saved guest with
    #     any unreadable field is refused, not defaulted (:401-419).
    log = work / "native-open.log"
    text = log.read_text(errors="replace") if log.is_file() else ""
    for marker in HOST_FALLBACK_LOG:
        if marker in text:
            report.fail(label("open host"), "", marker, "the loader took a fallback")
    for who, want in (("host", expected["host"]["pose"]),
                      ("guest", expected["guest"]["pose"] if expected["guest"] else None)):
        got = by.get(("pose", who))
        if want is None or got is None:
            if want is not None and not why:
                report.fail(label("open %s pose" % who), "pose", "(absent)", "not read")
            continue
        f32 = lambda v: struct.unpack(">f", struct.pack(">f", v))[0]
        checks = (("Pos", [float(v) for v in want["pos"]], got["pos"]),
                  ("Rotation", [f32(v) for v in want["rot"]], [f32(v) for v in got["rot"]]),
                  ("world spawn", want["spawn"], got["spawn"]),
                  ("bed spawn", want["bed"], got["bed"]))
        for what, w, h in checks:
            if w != h:
                report.fail(label("open %s %s" % (who, what)), _short(w), _short(h),
                            "the loaded %s differs from the saved one (a load fallback)" % who)
    host = by.get(("holder", "host"))
    if host is not None:
        have = tuple(tuple(s) for s in host["items"])
        if have != expected["host"]["items"]:
            report.fail(label("open host inventory"), _short(expected["host"]["items"]),
                        _short(have), "differs")
        if by[("host", None)]["dim"] != expected["host"]["dim"]:
            report.fail(label("open host Dimension"), expected["host"]["dim"],
                        by[("host", None)]["dim"], "differs")
    g = expected["guest"]
    if g is not None and not why:
        live = by.get(("guest", None))
        got = {"items": tuple(tuple(s) for s in by[("holder", "guest")]["items"]),
               "private": tuple(tuple(s) for s in by[("holder", "guest.private")]["items"]),
               "window": live["window"], "hotbar": live["hotbar"], "dim": live["dim"]}
        closed = guestwin_close(by, g, got, expected, rows)
        if closed is True:
            report.allow("GUESTWIN-CLOSE", label("open guest window"),
                         _short(g["window"]), _short(got["window"]))
        elif closed:
            report.fail(label("open guest window"), _short(g["window"]), _short(got["window"]),
                        "a saved window was closed but GUESTWIN-CLOSE does not hold: " + closed)
        for key in ("items", "private", "window", "hotbar", "dim"):
            if closed is True and key in ("items", "private", "window"):
                continue
            if got[key] != g[key]:
                report.fail(label("open guest " + key), _short(g[key]), _short(got[key]),
                            "the joined guest differs from the saved one")
        notes.append("guest joined in dim %d" % live["dim"])
    if not why:
        for dim, src in ((0, "live0"), (-1, "live-1")):
            holders, entities, chunks = _state(rows, src)
            _compare_holders(report, label("live"), {k: v for k, v in expected["holders"].items()
                                                     if k[0] == dim}, holders)
            if entities.get(dim, []) != expected["entities"][dim]:
                report.fail(label("live entities dim %d" % dim),
                            _short(expected["entities"][dim]), _short(entities.get(dim, [])),
                            "live entity identities differ")
        notes.append("live holders of both worlds read")
    report.notes.append("%s reader: %s" % (name, "; ".join(notes)))


def inspect(before_root, after_root, native, worlds=None, max_ticks=6000, max_sessions=3):
    """The #43 reader gate. BEFORE is the authored fixture data root, AFTER
    the snapshot (data root with saves/ and stats/). Returns a Report."""
    report = Report()
    native = Path(native).resolve()
    if not native.is_file():
        report.fail(str(native), "", "", "native reader not found")
        return report
    before, after = Snapshot(before_root), Snapshot(after_root)
    names = list(worlds) if worlds else sorted(before.worlds)
    with tempfile.TemporaryDirectory(prefix="cw-upgreader-") as tmp:
        work = Path(tmp)
        for name in names:
            if name not in after.worlds:
                report.fail(name, "world", "(absent)", "world missing after")
                continue
            box = work / ("w%d" % names.index(name))
            box.mkdir()
            _inspect_world(report, native, name, before.worlds[name],
                           after.worlds[name], box)
        stats_dir = next(iter(after.stats.values())).parent if after.stats else None
        for profile in STATS_PROFILES:
            file = profile + ".cwstats"
            if file not in before.stats:
                continue
            path = "stats/" + file
            if file not in after.stats:
                report.fail(path, "file", "(absent)", "stats profile missing after")
                continue
            for tag, source in ((file, after.stats[file]), (profile + ".bak", stats_dir / (profile + ".bak"))):
                if not source.is_file():
                    continue
                box = work / "stats" / tag.replace(".", "_")
                box.mkdir(parents=True)
                shutil.copyfile(source, box / file)   # alone, under the main name
                resave = box / "resaved"
                resave.mkdir()
                rows, why = _native(native, ["stats", box, profile, resave],
                                    work / ("stats-%s.jsonl" % tag), work)
                if why:
                    report.fail("stats/" + tag, "STATS_LOAD_OK", "", why)
                    continue
                # Every counter the game decoded (re-saved by its own writer)
                # against the fixture: exact but for STATS-SESSION. A valid
                # backup is held to the same rule.
                fb, _ = parse_stats(before.stats[file])
                fa, problems = parse_stats(resave / file)
                for problem in problems:
                    report.fail("stats/" + tag, "", "", "re-saved: " + problem)
                stats_rules(report, "stats/%s (decoded)" % tag, fb, fa, max_ticks, max_sessions)
                report.notes.append("stats %s: STATS_LOAD_OK, counters compared" % tag)
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("before", type=Path, nargs="?")
    parser.add_argument("after", type=Path, nargs="?")
    parser.add_argument("--world", action="append",
                        help="world folder name to compare (default: every world, "
                             "and no world may appear)")
    parser.add_argument("--fixture", action="store_true")
    parser.add_argument("--max-ticks", type=int, default=6000)
    parser.add_argument("--max-sessions", type=int, default=3)
    parser.add_argument("--require-unload", action="store_true")
    parser.add_argument("--bytes", action="store_true")
    parser.add_argument("--inspect", type=Path, metavar="NATIVE",
                        help="the #43 reader leg: BEFORE = the authored fixture data "
                             "root, AFTER = the snapshot; NATIVE = test_upgstress_native")
    parser.add_argument("--verbose", action="store_true", help="list every allowed difference")
    parser.add_argument("--json", type=Path, help="also write the result as JSON")
    parser.add_argument("--list-allowed", action="store_true")
    args = parser.parse_args(argv)
    if args.list_allowed:
        for rule in sorted(ALLOWED):
            print("%s: %s" % (rule, ALLOWED[rule]))
        print("SIDECAR_FILES: " + ", ".join(SIDECAR_FILES))
        print("EXTRA_FILES: " + ", ".join(EXTRA_FILES))
        return 0
    if args.before is None or args.after is None:
        parser.error("BEFORE and AFTER are required")
    if args.bytes:
        report = compare_bytes(args.before, args.after)
    elif args.inspect:
        report = inspect(args.before, args.after, args.inspect, args.world,
                         args.max_ticks, args.max_sessions)
    else:
        report = compare(args.before, args.after, args.world, args.fixture,
                         args.max_ticks, args.max_sessions, args.require_unload)
    print(report.text(args.verbose))
    if args.json:
        args.json.write_text(json.dumps({
            "result": "FAIL" if report.fails else "PASS",
            "fails": [dict(path=p, before=b, after=a, cause=w) for p, b, a, w in report.fails],
            "allowed": {rule: [dict(path=p, before=b, after=a) for p, b, a in rows]
                        for rule, rows in report.allowed.items()},
            "notes": report.notes}, indent=1) + "\n")
    return 1 if report.fails else 0


if __name__ == "__main__":
    sys.exit(main())
