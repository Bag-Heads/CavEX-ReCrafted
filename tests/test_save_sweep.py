#!/usr/bin/env python3
"""Frozen S8 save refusals are explicit known failures, never successful saves."""
import argparse
import math
import struct
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import save_sweep as sweep

# SAVE-C: every variant Beta 1.7.3 loads and saves must checkpoint OK. The only
# expected refusals are shapes Beta itself cannot handle (McBetaCpp/srcorigjava),
# each cited; a repaired refusal must update this list, never pass unnoticed.
# Forced moves bypass CaveWii's pin rules (click/shift/sort/merge/Q refuse pins),
# so they are not player-reachable; they prove the pinned record is never lost.
EXPECTED_REFUSE = {
    # Damage stored as TAG_INT: ItemStack.readFromNBT getShort("Damage") casts
    # to NBTTagShort (ItemStack.java:103-108, NBTTagCompound.java:124-133) ->
    # ClassCastException; the record stays pinned and verbatim.
    "player/damage_int/forced_move": "level_state",
    "chest/damage_int/forced_move": "chunk_checkpoint",
    # Container id 0 / absent id: TileEntityChest.readFromNBT keeps an id-0
    # ItemStack (TileEntityChest.java:70-85); its getItem() is null and the
    # GUI throws drawing it (ItemStack.java:65-73). Pinned, verbatim.
    "chest/id0/forced_move": "chunk_checkpoint",
    "chest/missing_id/forced_move": "chunk_checkpoint",
    # DUPCLASS: the SAVE-C r2/r3 pickup refusals (item/duplicate_count/pickup,
    # item_outer/duplicate_*/pickup; CEP_IMPORT_COHORT, entity_preserve sub 2)
    # are gone: an entity row CaveWii cannot write back is never admitted, so
    # no save can refuse for it (asserted for every row below).
}
# DUPCLASS (FABLE-DUPCLASS-1111): an imported entity row CaveWii cannot write
# back is not admitted: nothing to hit, pick up, push or open, the row stays
# verbatim and the chunk saves. Only the lone CaveWiiFoo key is left: a
# repeated key, a superseded cargo Slot (and an unknown Motive) now load as
# Beta reads them (last wins, NBTTagCompound.java:35-41; EntityMinecart.java:
# 691-700) and behave like the owned controls.
OPAQUE_TARGET = {"item/cavewii_foo/pickup+quit_reload"}
# C35 IMPPROJ: rows Beta never loads (Egg/Fireball: EntityList.java:130-153)
# or CaveWii's runtime cannot hold (Tile 0, a stuck snowball) stay opaque and
# verbatim; the others are live and tick like Beta.
PROJ_OPAQUE = {f"proj/{k}/{s}/tick+quit_reload" for k, s in (
    ("FallingSand", "tile50"), ("Egg", "normal"),
    ("Fireball", "normal"))}
PROJ_GONE = {  # name -> (tick it went on, block left where it went)
    "proj/PrimedTnt/fuse3/tick+quit_reload": 4,     # EntityTNTPrimed.java:67
    "proj/PrimedTnt/fuse0/tick+quit_reload": 1,
    "proj/PrimedTnt/fuse-5/tick+quit_reload": 1,
}
# Pickups Beta accepts (last key wins): the stack goes into the inventory.
PICKUP_ACCEPTED = {
    "item/duplicate_count/pickup", "item_outer/duplicate_Age/pickup",
    "item_outer/duplicate_Health/pickup", "item_outer/duplicate_Item/pickup",
}
# Chunk-load refusals for tile entities Beta cannot load either:
#  outside_x: Chunk.addTileEntity -> getBlockID(i,j,k) indexes blocks[i<<11|k<<7|j]
#   with i=32 -> ArrayIndexOutOfBoundsException (Chunk.java:236-239, 455-474).
#  outside_y/outside_z: the same index aliases another column's block, so Beta
#   attaches or drops the tile depending on unrelated terrain (Chunk.java:467-483);
#   not a clean load, kept refusing (maintainer to sign if this should change).
#  furnace_*_int: TileEntityFurnace.readFromNBT getShort on a TAG_INT throws
#   ClassCastException (TileEntityFurnace.java:71-90, NBTTagCompound.java:124-133).
EXPECTED_LOAD_REFUSE = {
    "outside_x", "outside_y", "outside_z", "furnace_burn_int", "furnace_cook_int",
}


def check_beta_projection():
    n = sweep.n
    items = n.List(n.TAG_COMPOUND, [n.item_tag(0, 264, 1), n.item_tag(0, 257, 7)])
    sweep.old.put(items.value[0], "Count", n.Byte(0))
    assert sweep.item_view(items, 27) == {0: (257, 7, 0)}  # last Slot wins
    sweep.remove(items.value[-1], "Damage")
    assert sweep.item_view(items, 27) == {0: (257, 7, 0)}  # absent short -> 0
    sweep.old.put(items.value[-1], "Damage", n.Int(0))
    assert sweep.item_view(items, 27) is None  # Java ClassCastException
    items = n.List(n.TAG_COMPOUND, [n.item_tag(103, 306, 1), n.item_tag(36, 264, 1),
                                  n.item_tag(0, 400, 1)])
    assert sweep.item_view(items, 36, True) == {103: (306, 1, 0)}


def check_proj(name, row):
    pr = row["proj"]
    assert row["result"] == "OK" and pr is not None, row
    if row["shape"] == "hit_mob":  # R33 P1: null thrower, EntityLiving.java:318-332
        h = pr["hit"]
        assert h and h["at"] <= 20 and h["hurt"] > 0, row
        assert h["dmx"] == 0 and h["dmz"] == 0 and h["aggro"] == 0, row
        print("PROJ-HIT", name, h)
        return
    if row["shape"] == "inGround_1200":  # EntitySnowball.java:141-144
        assert pr["gone"] == 1200 and pr["drops"] == 0, row
        assert " ig=1 " in pr["lines"]["PROJ0"] and pr["saved_ids"] == [], row
        print("PROJ-LIVE", name, pr["gone"])
        return
    if name in PROJ_OPAQUE:
        assert pr["notarget"] and pr["kept"] and len(pr["saved_ids"]) == 1, row
        print("PROJ-OPAQUE", name)
        return
    # A stuck snowball does not change (ticksInGround is not saved), so its
    # exact Beta bytes are kept; every other live row was rewritten.
    assert not pr["notarget"] and pr["kept"] is (row["shape"] == "inGround"), row
    kind, shape = row["kind"], row["shape"]
    if kind == "PrimedTnt":
        fuse = int(shape[4:])
        assert f"fuse={max(fuse, 0)} " in pr["lines"]["PROJ0"], row
        if fuse >= 80:  # 40 ticks later, saved and reloaded unchanged
            assert pr["gone"] == 0, row
            assert f"fuse={fuse - 40} " in pr["lines"]["PROJ1"], row
            assert f"fuse={fuse - 40} " in pr["lines"]["PROJ2"], row
            assert pr["saved_ids"] == ["PrimedTnt"], row
        else:
            assert pr["gone"] == PROJ_GONE[name] and pr["saved_ids"] == [], row
    elif kind == "FallingSand":  # EntityFallingSand.java:80-86
        tile = int(shape[4:])  # Tile 0: dead on its first update (:55-59)
        assert (pr["gone"] == 1) if tile == 0 else (pr["gone"] > 1), row
        assert pr["land"] == tile and pr["drops"] == 0, row
        assert pr["saved_ids"] == [] and pr["lines"]["PROJ2"] == "none", row
    elif shape == "inGround":  # :128-146 stays put under 1200 ticks, saved, reloaded
        assert pr["gone"] == 0 and pr["drops"] == 0, row
        for k in ("PROJ0", "PROJ1", "PROJ2"):
            assert " ig=1 " in pr["lines"][k] and pr["lines"][k].endswith("y=75.00"), row
        assert pr["saved_ids"] == ["Snowball"], row
        print("PROJ-LIVE", name, pr["gone"], pr["land"])
        return
    elif shape == "inGround_mismatch":  # :131-139 unsticks and flies on
        assert " ig=1 " in pr["lines"]["PROJ0"] and pr["drops"] == 0, row
        assert pr["gone"] > 0 or " ig=0 " in pr["lines"]["PROJ1"], row
        print("PROJ-LIVE", name, pr["gone"], pr["land"])
        return
    else:  # EntitySnowball.java:196-205: breaks on the block it hits
        if shape == "shake":
            assert " shake=5 " in pr["lines"]["PROJ0"], row
        assert pr["gone"] > 0 and pr["drops"] == 0, row
        assert pr["saved_ids"] == [] and pr["lines"]["PROJ2"] == "none", row
    print("PROJ-LIVE", name, pr["gone"], pr["land"])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--native", required=True, type=Path)
    args = parser.parse_args()
    check_beta_projection()
    names = [row["name"] for row in sweep.variants()]
    assert len(names) == len(set(names)) == 315
    with tempfile.TemporaryDirectory(prefix="cw-save-sweep-") as tmp:
        results = sweep.run_sweep(args.native, Path(tmp))
        assert len(results) == len(sweep.variants())
        for row in results:
            name = row["name"]
            # DUPCLASS: the import-cohort refusal is unreachable everywhere.
            assert not row["entity_preserve_sub2"], row
            if name in OPAQUE_TARGET:
                assert row["result"] == "OK" and row["broken"] == dict(notarget=True), row
            if name in PICKUP_ACCEPTED:
                assert row["result"] == "OK" and row["pickup_accepted"] is True, row
            if name.endswith("+quit_reload"):
                # Nothing taken survives a reload twice: the item count in
                # inventory + world is conserved and no save was refused.
                d = row["dup"]
                assert d["before"] and d["after"] == d["before"], row
                assert not d["quit_anyway"] and not d["unsaved"], row
                assert d["notarget"] is (name in OPAQUE_TARGET or name in PROJ_OPAQUE), row
                if not d["notarget"]:
                    if "/attack" in name and name.startswith("mob/"):
                        assert len(d["collected"]) == 1, row  # the Beta drop
                    if name.startswith("mob/Sheep"):
                        assert d["collected"] == [35], row
                    if "/push" in name:
                        assert d["cart_x"] == [5.5], row  # the push saved
            if name.startswith("proj/"):
                check_proj(name, row)
            if name.endswith("/land"):
                # C40 r2: Beta EntityLiving.fall, int damage, no narrowing.
                ld = row["land"]
                assert row["result"] == "OK" and ld is not None, row
                x = struct.unpack("f", struct.pack("f", ld["fall"] - 3.0))[0]  # Java float f - 3F
                dmg = 0 if not x > 0 else (2**31 - 1 if x >= 2**31 else math.ceil(x))
                if dmg >= 20:
                    assert ld["health"] <= 0, row
                else:
                    assert ld["health"] == 20 - dmg, row
                print("LAND", name, ld, "beta_damage", dmg)
            if name == "level/missing_Player/after_world":
                # C40: no Data.Player -> Beta's fresh player (EntityPlayer.java:
                # 24-46, World.java:236-241); the world played before on this
                # server (inventory, armor, health) never carries over.
                assert row["result"] == "OK" and not row["differences"], row
                print("FRESH-PLAYER", name, row["fresh_player"])
            if name in EXPECTED_REFUSE:
                assert (row["result"], row["reason"], row.get("returncode")) == (
                    "REFUSE", EXPECTED_REFUSE[name], 20), row
                assert "unresolved" not in row["code_line"], row
                if name.endswith("/pickup"):
                    assert row["pickup_accepted"] is False, row  # never both kept and picked up
                    assert "DETAIL region_stage entity_preserve sub 2" in row["diagnostic"], row
                    assert "pickup refused" in row["subreason"], row
                    print("EXPECTED-REFUSE", name, row["reason"], row["subreason"], row["code_line"])
                    continue
                if EXPECTED_REFUSE[name] == "chunk_checkpoint":
                    assert "DETAIL region_stage tile_entity_preserve sub 0" in row["diagnostic"], row
                    assert any("[region_save] result=fail chunk=(0,0) stage=tile_entity_preserve" == d
                               for d in row["diagnostic"]), row
                else:
                    wanted = 1 if name.endswith("forced_move") else 0
                    assert f"DETAIL inventory_write_refused {wanted}" in row["diagnostic"], row
                    assert "DETAIL region_stage none sub 0" in row["diagnostic"], row
                if name.endswith("forced_move"):
                    assert "pinned" in row["subreason"] and "forced mutation" in row["subreason"], row
                else:
                    assert row["subreason"] == "required .Data." + row["shape"] + " absent", row
                print("EXPECTED-REFUSE", name, row["reason"], row["subreason"], row["code_line"])
            elif name in EXPECTED_LOAD_REFUSE:
                assert (row["result"], row.get("returncode")) == ("LOAD-REFUSE", 1), row
                assert row["reason"] == "OLDSAVES native:74: region_archive_get_chunk(&ra, cx, cz, &sc, &te, &entities)", row
                assert "unresolved" not in row["code_line"], row
                print("EXPECTED-LOAD-REFUSE", name, row["subreason"], row["code_line"])
            else:
                assert row["result"] == "OK", row
                if name.startswith("inert/") and name not in OPAQUE_TARGET:
                    # The SAVE-C r4 inert state is gone (DUPCLASS): an owned
                    # imported cart/boat/painting breaks like Beta.
                    b = row["broken"]
                    assert b is not None and "alive" in b, row
                    if name.endswith("/attack"):
                        assert b["alive"] == 0 and b["drops"] > 0, row
                    # explode: one power-2 blast + one entity tick does not
                    # break even an owned cart in this harness (cause
                    # unknown, see C28 r4); only the save is asserted.
                if name.startswith("boom/"):
                    # C33: the destroyed imported container drops its readable
                    # stacks once (Beta onBlockRemoval), never the pinned
                    # Stone placeholder, and its record leaves the save.
                    g = row["te_gone"]
                    context, shape = row["context"], row["shape"]
                    host = {"chest": 54, "furnace": 61, "dispenser": 23}[context]
                    assert g is not None and g["before"] == host and g["after"] == 0, row
                    assert g["saved_tiles"] == [], row
                    got = {}
                    for item, count, damage, record in g["drops"]:
                        assert record == 0, row
                        if item in (264, 257, 1):
                            got[(item, damage)] = got.get((item, damage), 0) + count
                    want = {}
                    if shape == "stone_big_nbt":
                        # R28: a real pinned Stone x1 is an item, never the
                        # Count-0 placeholder: it drops once.
                        want[(1, 0)] = 1
                    elif shape not in ("damage_int", "id0"):
                        want[(264, 0)] = 7 if shape == "duplicate_slot" else 13
                    if context == "chest":
                        want[(257, 42)] = 1
                    assert got == want, (got, want, row)
                    if name.endswith("/dig"):
                        assert sum(1 for d in g["drops"] if d[0] == host) == 1, row
                if name.endswith("/cart_open"):
                    # An owned cargo record opens like Beta's chest cart; an
                    # unwritable one is not admitted (OPAQUE_TARGET).
                    assert row["cart_open"] is (name not in OPAQUE_TARGET), row


if __name__ == "__main__":
    main()
