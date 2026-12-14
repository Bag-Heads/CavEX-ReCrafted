#!/usr/bin/env python3
"""EA-R2-INTEGRATE: the bundled Earth & Ash terrain and item sheets are the
"woodcut storybook" art (maintainer-approved 2026-11-22), reproducibly.

Checks, on the real files:
  1. Reproducible: assets/terrain.png and assets/gui/items.png decode to exactly
     the pixels artwork/cc0-pack/full_terrain.py / full_items.py draw today, and
     equal the pack's own copies byte for byte; both manifests pin those bytes
     as CC0-1.0.
  2. No growth on the Wii: both sheets stay 256x256 RGBA (the loader converts
     them to a fixed-size GX texture, so the texel count is the memory).
  3. Beta indexes: the set of drawn terrain cells is the set the generator's
     cell table names (155), the drawn item cells are the item table's cells
     (106) plus the four armour-slot outlines and the 15 dye colour cells
     (EA-DYE-ART: colour d at column 14 + d / 8, row 4 + d % 8, ItemDye.java:25-29;
     each opaque cutout art of at least 24 texels that is not the ink sac's
     picture, and no two alike), nothing else.
  4. Tint contract: the cells the game colours at run time stay exactly grey
     (grass top 0, grass side overlay 38, tall grass 39, leaves 52, fern 56,
     spruce leaves 132, redstone wire 164 / 165).
  5. Armour-slot outlines: items.png column 15 rows 0..3 (helmet, chestplate,
     leggings, boots) hold opaque dark-grey line art (grey 32..72): both
     readers multiply it by a tint chosen for dark source art (66,66,66 in
     recipe_browser.c; 122,157,167 "darkened to 25,32,34" in
     screen_creative_picker.c, i.e. a source grey near 52), and texture.c's
     fallback treats alpha >= 96 there as "this pack has its own outlines".
  6. Animated-item contracts: the clock cell (6,4) carries TextureWatchFX's key
     texels (R == B, G == 0, B > 0) and the compass cell (6,3) has no red needle
     baked in (the live needle is drawn over a copy of the cell).
  7. Cutout only: every terrain cell is alpha 0/255 except still water (205)
     and the ten breaking overlays (240..249).
  8. Cutout masks (Astra review round 1): every terrain cell's alpha-0 mask is
     pinned in artwork/cc0-pack/woodcut-alpha-masks.json. A cell either keeps
     the mask it had before the redraw (parent 8c14f1301) or is on the explicit
     list with a reason and its new mask; a cell not in the ledger is fully
     opaque. Door halves 81 / 82 / 97 / 98 keep their empty columns 0 and 15,
     the trapdoor 84 its empty outer ring.
  9. Animated sheet (EA-ANIM): assets/anim.png stays 256x256 RGBA (it loads as
     RGBA32, 4 bytes a texel), equals the pack's own copy and is pinned CC0 by
     both manifests. Its colours are the still cells' colours: every Earth & Ash
     ramp (artwork/fx-ramps/earth-and-ash) is at most five flat colours; the
     water and flowing-water ramps use only still water 205's colours, the lava
     ramp only still lava 237's, fire only lava's, the portal ramp holds the two
     pack purples; over all 28 frames the most common colour of moving water,
     flowing water and lava is the most common colour of its still cell. Ice
     (28 equal cells) is at most three colours at still water's alpha.
     Beta's motion and alpha in those frames is tests/test_anim_pack_colours.py.
 10. Small model sheets (EA-ANIM): each sheet build_full_pack.WOODCUT_MODELS names
     (worn armour, ...) is in the bundle exactly as woodcut_models.py draws it,
     equals the pack's own copy, is pinned CC0 by both manifests, keeps the size
     and the exact empty texels of the earlier sheet
     (artwork/cc0-pack/earth-and-ash/<name>), is cutout only and has at most
     nine colours.
 11. Flying arrows (EA-ANIM): item/arrows.png is what full_items.arrows_sheet()
     draws, 32x32 RGBA, cutout only, the same 51 drawn texels, and only colours
     of the woodcut palette.
 12. Boat (EA-BOAT): assets/item/boat.png is what woodcut_models.boat() draws,
     64x32 RGBA (Beta ModelBoat's sheet; RenderBoat reads /item/boat.png), equals
     the pack's own copy and is pinned CC0 by both manifests. Its drawn texels
     are exactly the twelve face rectangles of the two boxes the engine draws
     (render_boat_model.c boat_boxes: the floor 24x16x4 at texture offset 0,8 and
     the four walls 20x6x2 at 0,0, laid out as Beta's ModelRenderer.addBox does),
     so no face samples an empty texel and nothing is drawn where no face reads.
     Cutout only, woodcut palette colours only, at most nine colours, every face
     has at least two colours (a drawn boat, not flat boxes), the outer wall is
     lighter than the hull underside and the wall's rim lighter than its
     underside. The pack helper's map says a pack without a boat sheet now gets
     the bundled one.

 13. Armour-outline sheet (ARMOUR-PEAK): gui/armour-outlines.png is 16x64 RGBA and
     its texels are exactly gui/items.png column 15 rows 0..3 -- in the bundle and
     in the pack -- so the outlines a pack without its own outline art draws (the
     game loads this small sheet, never the whole item atlas) cannot drift from
     the atlas. It is what full_items.armour_outline_strip() cuts, equals the
     pack's own copy byte for byte and is pinned CC0 by both manifests.

 14. Worn-pumpkin view (EA-PUMPKINBLUR): assets/misc/pumpkinblur.png is what
     woodcut_models.pumpkin_blur() draws, 256x256 RGBA (the sheet Beta's
     GuiIngame.renderPumpkinBlur stretches over the view; texture.c loads it
     RGBA16 with linear filtering, pack first, so a Beta pack keeps its own),
     equals the pack's own copy and is pinned CC0 by both manifests. It is a
     picture of 64x64 letters, each one 4x4 block of one colour; cutout only;
     six colours, the three cut-wall tones being the pumpkin block's own.
     As a view it must work: the rim (outer two letters) is closed, the middle
     four letters (the crosshair) are open, there are exactly four openings
     (two eyes, a nose, a mouth), mirrored left to right, between a quarter
     and under half of the sheet is open, and every opening is edged by the
     cut wall (a lit or shaded flesh tone), never by the dark inside. A pack
     without the sheet (an older Beta import) gets this one through the
     loader's bundled fallback; the pack helper's map says "bundled".
     Isabella II carries its own (maintainer pick B1, 2026-11-23):
     packs/isabella-ii/misc/pumpkinblur.png is what
     artwork/isabella-ii-extras/make_pumpkin_blur.py draws, 256x256 RGBA, a
     cutout of 4x4 one-colour blocks, not the Earth & Ash sheet, pinned CC0 as
     an isabella-extras file and named in the pack README and NOTICE as not
     Bonemouse's. Every colour of it occurs in Isabella II's terrain sheet
     and it has no ink (no Earth & Ash palette colour); two equal eyes above
     a mouth, a closed rim, 20% to under 50% open.

Run: python tests/test_ea_woodcut_pack.py
"""
import hashlib
import json
import sys
from pathlib import Path

from PIL import Image

REPO = Path(__file__).resolve().parents[1]
GEN = REPO / "artwork/cc0-pack"
PACK = GEN / "earth-and-ash-complete"
SHEETS = ("terrain.png", "gui/items.png")
TINTED = (0, 38, 39, 52, 56, 132, 164, 165)
OUTLINES = ((15, 0), (15, 1), (15, 2), (15, 3))

failures = []


def check(ok, text):
    if not ok:
        failures.append(text)


def cell(im, x, y):
    return im.crop((x * 16, y * 16, x * 16 + 16, y * 16 + 16))


def texels(im):
    return list(im.get_flattened_data()) if hasattr(im, "get_flattened_data") else list(im.getdata())


def main():
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(GEN))
    import full_items
    import full_terrain

    # EA-REDO art, maintainer 2026-11-25 (INTEG-1122 batch 9 re-pin): the bundled terrain.png is the woodcut
    # atlas (full_terrain.build()) with the r2-grain redo applied on top by ea_redo_terrain.py (all parts);
    # the redo generator reads no shipped output, so this stays a reproducibility check.
    import ea_redo_terrain
    woodcut = full_terrain.build().convert("RGBA")
    _, redone, _ = ea_redo_terrain.build(str(REPO), woodcut, max(ea_redo_terrain.PARTS), [])
    drawn = {"terrain.png": redone, "gui/items.png": full_items.build()}
    bundled = {e["path"]: e for e in json.loads((REPO / "assets/earth-and-ash-manifest.json").read_text(encoding="utf-8"))}
    pack = {e["path"]: e for e in json.loads((PACK / "manifest.json").read_text(encoding="utf-8"))}
    sheets = {}
    for name in SHEETS:
        raw = (REPO / "assets" / name).read_bytes()
        im = Image.open(REPO / "assets" / name)
        # 2. format and size
        check(im.mode == "RGBA" and im.size == (256, 256), f"{name}: must stay 256x256 RGBA, is {im.size} {im.mode}")
        im = im.convert("RGBA"); sheets[name] = im
        # 1. reproducible + pinned
        check(im.tobytes() == drawn[name].tobytes(), f"{name}: bundled pixels are not what the generator draws")
        check(raw == (PACK / name).read_bytes(), f"{name}: bundled file differs from the pack's own copy")
        sha = hashlib.sha256(raw).hexdigest()
        for label, entry in (("assets manifest", bundled.get(name)), ("pack manifest", pack.get(name))):
            check(bool(entry) and entry["sha256"] == sha and entry["license"] == "CC0-1.0" and entry["size"] == [256, 256],
                  f"{name}: {label} does not pin this CC0 file")
        check("woodcut" in bundled[name]["method"], f"{name}: assets manifest method does not name the woodcut generator")

    terrain, items = sheets["terrain.png"], sheets["gui/items.png"]
    # 3. Beta indexes
    t_cells = {(x, y) for y in range(16) for x in range(16) if cell(terrain, x, y).getbbox()}
    check(t_cells == set(full_terrain._specs()), f"terrain cells drawn != cell table: {sorted(t_cells ^ set(full_terrain._specs()))}")
    check(len(t_cells) == 155, f"terrain: {len(t_cells)} cells drawn, expected 155")
    i_cells = {(x, y) for y in range(16) for x in range(16) if cell(items, x, y).getbbox()}
    # EA-DYE-ART (maintainer 2026-12-02, "yes e&a new dye icons"): the 15 dye colour cells are drawn too
    dye_want = {(14 + d // 8, 4 + d % 8) for d in range(1, 16)}
    check(set(full_items.DYE_CELLS) == dye_want, "full_items.DYE_CELLS is not Beta's 15 dye colour cells")
    want = set(full_items.SLOTS) | set(OUTLINES) | dye_want
    check(i_cells == want, f"item cells drawn != item table + outlines + dye colours: {sorted(i_cells ^ want)}")
    ink_sac = cell(items, 14, 4).tobytes(); seen = {ink_sac}
    for x, y in sorted(dye_want):
        px = texels(cell(items, x, y)); art = cell(items, x, y).tobytes()
        check(sum(1 for p in px if p[3]) >= 24 and all(p[3] in (0, 255) for p in px), f"items ({x},{y}): dye colour icon missing or not a cutout")
        check(art not in seen, f"items ({x},{y}): dye colour icon repeats the ink sac or another colour")
        seen.add(art)
    check(len(full_items.SLOTS) == 106, "item table is no longer 106 cells")
    # 4. tint greys
    for i in TINTED:
        bad = [p for p in texels(cell(terrain, i % 16, i // 16)) if p[3] and not p[0] == p[1] == p[2]]
        check(not bad, f"terrain cell {i} is tinted by the game and must be grey, has {bad[:2]}")
    # 5. armour outlines
    for x, y in OUTLINES:
        px = texels(cell(items, x, y)); ink = [p for p in px if p[3]]
        check(len(ink) >= 16, f"items ({x},{y}): no armour-slot outline art ({len(ink)} texels)")
        check(all(p[3] == 255 and p[0] == p[1] == p[2] and 32 <= p[0] <= 72 for p in ink),
              f"items ({x},{y}): outline must be opaque dark grey (32..72), the tints assume dark source art")
        check(len(ink) <= 110, f"items ({x},{y}): an outline is line art, not a filled shape ({len(ink)} texels)")
    # 6. animated-item contracts
    clock = texels(cell(items, 6, 4)); compass = texels(cell(items, 6, 3))
    check(sum(1 for r, g, b, a in clock if a and r == b and g == 0 and b > 0) >= 9, "clock (6,4): no dial key texels")
    check(not any(a and r >= 120 and r > g + 60 and r > b + 60 for r, g, b, a in compass), "compass (6,3): a red needle is baked in")
    # 7. cutout only
    for x, y in sorted(t_cells):
        i = y * 16 + x
        soft = {p[3] for p in texels(cell(terrain, x, y))} - {0, 255}
        if i == 205 or 240 <= i <= 249:
            continue
        check(not soft, f"terrain cell {i}: soft alpha {sorted(soft)[:3]}")

    # 8. cutout masks against the ledger
    ledger = json.loads((GEN / "woodcut-alpha-masks.json").read_text(encoding="utf-8"))["cells"]
    for x, y in sorted(t_cells):
        i = y * 16 + x
        px = texels(cell(terrain, x, y))
        mask = ["".join("." if px[r * 16 + c][3] == 0 else "#" for c in range(16)) for r in range(16)]
        entry = ledger.get(str(i))
        if entry is None:
            check(all(p[3] == 255 for p in px), f"terrain cell {i}: not in the mask ledger, so it must be fully opaque")
            continue
        if entry["after"] == "same":
            check(mask == entry["before"], f"terrain cell {i} ({entry['name']}): cutout mask differs from the sheet before the redraw")
        else:
            check(bool(entry.get("reason")), f"terrain cell {i}: changed mask without a reason")
            check(mask == entry["after"], f"terrain cell {i} ({entry['name']}): cutout mask differs from the listed one")
        keep = entry.get("keep_empty")
        edge = [(r, c) for r in range(16) for c in range(16)
                if (keep == "columns" and c in (0, 15)) or (keep == "ring" and (c in (0, 15) or r in (0, 15)))]
        check(all(entry["before"][r][c] == "." for r, c in edge), f"terrain cell {i}: ledger keep_empty is not empty in the old mask")
        check(all(mask[r][c] == "." for r, c in edge), f"terrain cell {i} ({entry['name']}): the empty {keep} of the old sheet is filled")
    check(set(ledger) <= {str(y * 16 + x) for x, y in t_cells}, "mask ledger names a cell that is not drawn")
    for i in (81, 82, 84, 97, 98):
        check(bool(ledger.get(str(i), {}).get("keep_empty")), f"terrain cell {i}: ledger lost its keep_empty rule")

    # 9. animated sheet
    from collections import Counter
    from woodcut_palette import PAL
    raw = (REPO / "assets/anim.png").read_bytes()
    anim = Image.open(REPO / "assets/anim.png")
    check(anim.mode == "RGBA" and anim.size == (256, 256), f"anim.png: must stay 256x256 RGBA, is {anim.size} {anim.mode}")
    anim = anim.convert("RGBA")
    check(raw == (PACK / "anim.png").read_bytes(), "anim.png: bundled file differs from the pack's own copy")
    sha = hashlib.sha256(raw).hexdigest()
    for label, entry in (("assets manifest", bundled.get("anim.png")), ("pack manifest", pack.get("anim.png"))):
        check(bool(entry) and entry["sha256"] == sha and entry["license"] == "CC0-1.0" and entry["size"] == [256, 256],
              f"anim.png: {label} does not pin this CC0 file")
    still = {i: Counter(p[:3] for p in texels(cell(terrain, i % 16, i // 16))) for i in (205, 237)}
    ramps = {}
    for effect in ("water", "water_flow", "lava", "flame", "portal"):
        data = (REPO / "artwork/fx-ramps/earth-and-ash" / (effect + ".ramp")).read_bytes()
        ramps[effect] = {tuple(data[k * 4:k * 4 + 3]) for k in range(256)}
        check(len(ramps[effect]) <= 5, f"anim {effect}: ramp has {len(ramps[effect])} colours, flat bands allow at most 5")
    for effect, i in (("water", 205), ("water_flow", 205), ("lava", 237)):
        check(ramps[effect] <= set(still[i]), f"anim {effect}: ramp colours {sorted(ramps[effect] - set(still[i]))[:3]} are not in still cell {i}")
    check(ramps["flame"] <= ramps["lava"], "anim flame: fire uses a colour that lava does not")
    check({PAL["Z"], PAL["z"]} <= ramps["portal"], "anim portal: ramp lacks the pack purples 84,52,112 / 128,84,160")

    def frames(column):
        for f in range(28):
            c = column + (7 if f >= 14 else 0)
            yield anim.crop((c * 18 + 3, (f % 14) * 18 + 3, c * 18 + 19, (f % 14) * 18 + 19))

    for label, column, i in (("water", 1, 205), ("flowing water", 5, 205), ("lava", 2, 237)):
        seen = Counter(p[:3] for tile in frames(column) for p in texels(tile))
        check(seen.most_common(1)[0][0] == still[i].most_common(1)[0][0],
              f"anim {label}: most common colour {seen.most_common(1)[0][0]} is not still cell {i}'s {still[i].most_common(1)[0][0]}")
    ice = [tile.tobytes() for tile in frames(4)]
    ice_px = Counter(texels(next(frames(4))))
    water_alpha = {p[3] for p in texels(cell(terrain, 13, 12))}
    check(len(set(ice)) == 1, "anim ice: the 28 ice cells differ")
    check(len(ice_px) <= 3, f"anim ice: {len(ice_px)} colours, the woodcut ice has at most 3")
    check({p[3] for p in ice_px} == water_alpha, f"anim ice: alpha {sorted({p[3] for p in ice_px})} is not still water's {sorted(water_alpha)}")

    # 10. small model sheets
    import build_full_pack
    import woodcut_models
    redrawn = dict(woodcut_models.sheets())
    for name in build_full_pack.WOODCUT_MODELS:
        raw = (REPO / "assets" / name).read_bytes()
        im = Image.open(REPO / "assets" / name)
        was = Image.open(GEN / "earth-and-ash" / name).convert("RGBA")
        check(im.mode == "RGBA" and im.size == was.size, f"{name}: must stay {was.size} RGBA, is {im.size} {im.mode}")
        im = im.convert("RGBA")
        check(im.tobytes() == redrawn[name].convert("RGBA").tobytes(), f"{name}: bundled pixels are not what woodcut_models.py draws")
        check(raw == (PACK / name).read_bytes(), f"{name}: bundled file differs from the pack's own copy")
        sha = hashlib.sha256(raw).hexdigest()
        for label, entry in (("assets manifest", bundled.get(name)), ("pack manifest", pack.get(name))):
            check(bool(entry) and entry["sha256"] == sha and entry["license"] == "CC0-1.0" and "woodcut" in entry["method"],
                  f"{name}: {label} does not pin this CC0 woodcut file")
        px = texels(im)
        check([p[3] == 0 for p in px] == [p[3] == 0 for p in texels(was)], f"{name}: empty texels differ from the earlier sheet")
        check({p[3] for p in px} <= {0, 255}, f"{name}: soft alpha")
        check(len({p for p in px if p[3]}) <= 9, f"{name}: {len({p for p in px if p[3]})} colours, at most 9")
        if name == "mob/sheep_fur.png":       # multiplied by the fleece colour: white must stay white
            check(all(p[0] == p[1] == p[2] for p in px if p[3]), f"{name}: the game tints it, so it must be exactly grey")

    # 11. flying arrows: the sheet full_items.arrows_sheet() draws, in woodcut palette colours only
    name = "item/arrows.png"
    raw = (REPO / "assets" / name).read_bytes()
    im = Image.open(REPO / "assets" / name)
    check(im.mode == "RGBA" and im.size == (32, 32), f"{name}: must stay 32x32 RGBA, is {im.size} {im.mode}")
    im = im.convert("RGBA")
    check(im.tobytes() == full_items.arrows_sheet().tobytes(), f"{name}: bundled pixels are not what full_items.py draws")
    check(raw == (PACK / name).read_bytes(), f"{name}: bundled file differs from the pack's own copy")
    sha = hashlib.sha256(raw).hexdigest()
    for label, entry in (("assets manifest", bundled.get(name)), ("pack manifest", pack.get(name))):
        check(bool(entry) and entry["sha256"] == sha and entry["license"] == "CC0-1.0", f"{name}: {label} does not pin this CC0 file")
    px = texels(im)
    check({p[3] for p in px} <= {0, 255}, f"{name}: soft alpha")
    stray = sorted({p[:3] for p in px if p[3]} - set(PAL.values()))
    check(not stray, f"{name}: colours outside the woodcut palette: {stray[:3]}")
    check(sum(1 for p in px if p[3]) == 51, f"{name}: {sum(1 for p in px if p[3])} drawn texels, the side strip and endcap have 51")

    # 12. boat: the model sheet the engine reads, drawn on exactly the faces it samples
    import re
    name = "item/boat.png"
    src = (REPO / "source/graphics/render_boat_model.c").read_text(encoding="utf-8")
    table = src.split("boat_boxes[5] = {", 1)[1].split("};", 1)[0]
    boxes = {(int(w), int(h), int(d), flag == "true")
             for w, h, d, flag in re.findall(r"\{-?\d+,-?\d+,-?\d+,(\d+),(\d+),(\d+),-?\d+,-?\d+,-?\d+,\d+,(true|false)\}", table)}
    check(boxes == {(24, 16, 4, True), (20, 6, 2, False)}, f"boat: render_boat_model.c boxes are no longer Beta ModelBoat's: {sorted(boxes)}")
    check("int u=b->floor?0:0, v=b->floor?8:0;" in src, "boat: render_boat_model.c texture offsets are no longer 0,8 (floor) and 0,0 (walls)")

    def box_faces(u, v, w, h, d):     # Beta ModelRenderer.addBox / TexturedQuad rectangles: x, y, width, height
        return {"x1": (u + d + w, v + d, d, h), "x0": (u, v + d, d, h), "y0": (u + d, v, w, d),
                "y1": (u + d + w, v, w, d), "z0": (u + d, v + d, w, h), "z1": (u + 2 * d + w, v + d, w, h)}

    faces = {"floor." + k: r for k, r in box_faces(0, 8, 24, 16, 4).items()}
    faces.update({"wall." + k: r for k, r in box_faces(0, 0, 20, 6, 2).items()})
    want_drawn = {(x0 + i, y0 + j) for x0, y0, w, h in faces.values() for j in range(h) for i in range(w)}
    check(len(want_drawn) == 1432, f"boat: the twelve face rectangles overlap or changed ({len(want_drawn)} texels, expected 1432)")
    path = REPO / "assets" / name
    check(path.is_file(), f"{name}: no bundled boat sheet, the Earth & Ash boat is plain brown boxes")
    check((PACK / name).is_file(), f"{name}: the pack does not ship a boat sheet")
    check(name in json.loads((GEN / "full-required-paths.json").read_text(encoding="utf-8")), f"{name}: not in full-required-paths.json")
    check(hasattr(woodcut_models, "boat"), "woodcut_models.py has no boat() generator")
    if path.is_file() and (PACK / name).is_file() and hasattr(woodcut_models, "boat"):
        raw = path.read_bytes()
        im = Image.open(path)
        check(im.mode == "RGBA" and im.size == (64, 32), f"{name}: must be 64x32 RGBA, is {im.size} {im.mode}")
        im = im.convert("RGBA")
        check(im.tobytes() == woodcut_models.boat().convert("RGBA").tobytes(), f"{name}: bundled pixels are not what woodcut_models.boat() draws")
        check(raw == (PACK / name).read_bytes(), f"{name}: bundled file differs from the pack's own copy")
        sha = hashlib.sha256(raw).hexdigest()
        for label, entry in (("assets manifest", bundled.get(name)), ("pack manifest", pack.get(name))):
            check(bool(entry) and entry["sha256"] == sha and entry["license"] == "CC0-1.0" and entry["size"] == [64, 32]
                  and "woodcut" in entry["method"], f"{name}: {label} does not pin this CC0 woodcut file")
        if im.size == (64, 32):
            px = im.load()
            got_drawn = {(x, y) for y in range(32) for x in range(64) if px[x, y][3]}
            check(got_drawn == want_drawn, f"{name}: drawn texels are not exactly the model's face rectangles "
                  f"({len(want_drawn - got_drawn)} sampled texels empty, {len(got_drawn - want_drawn)} drawn where no face reads)")
            check({p[3] for p in texels(im)} <= {0, 255}, f"{name}: soft alpha")
            colours = {p[:3] for p in texels(im) if p[3]}
            check(not colours - set(PAL.values()), f"{name}: colours outside the woodcut palette: {sorted(colours - set(PAL.values()))[:3]}")
            check(len(colours) <= 9, f"{name}: {len(colours)} colours, at most 9")

            def mean(rect):
                x0, y0, w, h = rect
                return sum(sum(px[x0 + i, y0 + j][:3]) for j in range(h) for i in range(w)) / (3.0 * w * h)

            for key, (x0, y0, w, h) in sorted(faces.items()):
                check(len({px[x0 + i, y0 + j] for j in range(h) for i in range(w)}) >= 2, f"{name}: face {key} is one flat colour")
            check(mean(faces["wall.z1"]) > mean(faces["floor.z0"]) + 30, f"{name}: the outer wall must be clearly lighter than the hull underside")
            check(mean(faces["wall.y0"]) > mean(faces["wall.y1"]) + 30, f"{name}: the wall's top rim must be clearly lighter than its underside")
    helper = json.loads((REPO / "tools/pack_helper/conversion_map.json").read_text(encoding="utf-8"))["assets"][name]
    check(helper["fallback"] == "bundled" and helper["canonical_size"] == [64, 32] and helper["required"] is False,
          f"{name}: the pack helper map must say a missing boat sheet falls back to the bundled 64x32 one, says {helper['fallback']}")

    # 13. armour-outline sheet == the four outline cells of the item atlas
    name = full_items.OUTLINE_STRIP
    check(name == "gui/armour-outlines.png", f"outline sheet path changed to {name}: texture.c reads gui/armour-outlines.png")
    check(name in json.loads((GEN / "full-required-paths.json").read_text(encoding="utf-8")), f"{name}: not in full-required-paths.json")
    for label, root in (("bundled", REPO / "assets"), ("pack", PACK)):
        path = root / name
        check(path.is_file(), f"{name}: no {label} outline sheet")
        if not path.is_file():
            continue
        im = Image.open(path)
        check(im.mode == "RGBA" and im.size == (16, 64), f"{name} ({label}): must be 16x64 RGBA, is {im.size} {im.mode}")
        atlas = Image.open(root / "gui/items.png").convert("RGBA")
        check(im.convert("RGBA").tobytes() == atlas.crop((240, 0, 256, 64)).tobytes(),
              f"{name} ({label}): texels differ from gui/items.png column 15 rows 0..3 -- rebuild with build_full_pack.py")
        check(im.convert("RGBA").tobytes() == full_items.armour_outline_strip().tobytes(), f"{name} ({label}): not what full_items.armour_outline_strip() cuts")
    if (REPO / "assets" / name).is_file() and (PACK / name).is_file():
        raw = (REPO / "assets" / name).read_bytes()
        check(raw == (PACK / name).read_bytes(), f"{name}: bundled file differs from the pack's own copy")
        sha = hashlib.sha256(raw).hexdigest()
        for label, entry in (("assets manifest", bundled.get(name)), ("pack manifest", pack.get(name))):
            check(bool(entry) and entry["sha256"] == sha and entry["license"] == "CC0-1.0" and entry["size"] == [16, 64]
                  and "full_items.py" in entry["method"], f"{name}: {label} does not pin this CC0 file")
    source = (REPO / "source/platform/texture.c").read_text(encoding="utf-8")
    check('"%s/' + name + '"' in source, f"texture.c no longer reads {name}")

    # 14. worn-pumpkin view: the generator's sheet, and a view one can play through
    name = "misc/pumpkinblur.png"
    path = REPO / "assets" / name
    loader = (REPO / "source/platform/texture.c").read_text(encoding="utf-8")
    check('TEX_LOAD_FILE(&texture_pumpkin_blur, "misc/pumpkinblur.png", TEX_FMT_RGBA16, true);' in loader,
          f"{name}: texture.c no longer loads it RGBA16 + linear (Beta %blur%)")
    check('"misc/pumpkinblur.png"' not in loader.split("tex_bundled_only_files[] = {", 1)[1].split("};", 1)[0],
          f"{name}: must stay pack-first (a Beta pack draws its own sheet)")
    check("struct pumpkin_blur_quad q = {0, 0, width, height, 0, 0, 256, 256};" in
          (REPO / "source/graphics/pumpkin_blur.h").read_text(encoding="utf-8"), f"{name}: the draw no longer samples the whole 256x256 sheet")
    check(path.is_file(), f"{name}: no bundled worn-pumpkin view, an Earth & Ash player wearing a pumpkin sees no overlay")
    check((PACK / name).is_file(), f"{name}: the pack does not ship a worn-pumpkin view")
    check(name in json.loads((GEN / "full-required-paths.json").read_text(encoding="utf-8")), f"{name}: not in full-required-paths.json")
    check(hasattr(woodcut_models, "pumpkin_blur"), "woodcut_models.py has no pumpkin_blur() generator")
    # Isabella II: its own CC0 sheet in the pack's style (never the Earth & Ash one)
    isa_path = REPO / "packs/isabella-ii" / name
    isa_gen_path = REPO / "artwork/isabella-ii-extras/make_pumpkin_blur.py"
    check(isa_path.is_file(), f"{name}: Isabella II has no worn-pumpkin view of its own")
    check(isa_gen_path.is_file(), "artwork/isabella-ii-extras/make_pumpkin_blur.py is missing")
    if isa_path.is_file() and isa_gen_path.is_file():
        import importlib.util
        spec = importlib.util.spec_from_file_location("isa_pumpkin_blur", isa_gen_path)
        isa_gen = importlib.util.module_from_spec(spec); spec.loader.exec_module(isa_gen)
        isa = Image.open(isa_path)
        check(isa.mode == "RGBA" and isa.size == (256, 256), f"Isabella {name}: must be 256x256 RGBA, is {isa.size} {isa.mode}")
        isa = isa.convert("RGBA")
        check(isa.tobytes() == isa_gen.build().convert("RGBA").tobytes(), f"Isabella {name}: pack pixels are not what make_pumpkin_blur.py draws")
        check(not path.is_file() or isa_path.read_bytes() != path.read_bytes(), f"Isabella {name}: is the Earth & Ash sheet")
        isa_sha = hashlib.sha256(isa_path.read_bytes()).hexdigest()
        pins = [e for e in json.loads((REPO / "tools/release-assets.json").read_text(encoding="utf-8"))["assets"]
                if "packs/isabella-ii/" + name in (e.get("paths") or [])]
        check(len(pins) == 1 and pins[0]["sha256"] == isa_sha and pins[0]["licence"] == "CC0-1.0" and pins[0]["group"] == "isabella-extras"
              and pins[0]["source"].endswith("make_pumpkin_blur.py"), f"Isabella {name}: release-assets.json does not pin this CC0 isabella-extras file")
        for doc in ("packs/isabella-ii/README.txt", "NOTICE"):
            check("misc/pumpkinblur.png" in (REPO / doc).read_text(encoding="utf-8"), f"Isabella {name}: {doc} does not say the sheet is ours")
        if isa.size == (256, 256):
            ipx = isa.load()
            check({p[3] for p in texels(isa)} <= {0, 255}, f"Isabella {name}: soft alpha")
            check(all(ipx[x, y] == ipx[x - x % 4, y - y % 4] for y in range(256) for x in range(256)), f"Isabella {name}: a 4x4 block holds more than one colour")
            ig = [[ipx[u * 4, v * 4] for u in range(64)] for v in range(64)]
            icolours = {c[:3] for r in ig for c in r if c[3]}
            terrain_colours = {p[:3] for p in texels(Image.open(REPO / "packs/isabella-ii/terrain.png").convert("RGBA")) if p[3] == 255}
            check(icolours <= terrain_colours, f"Isabella {name}: colours that are not in Isabella II's terrain sheet: {sorted(icolours - terrain_colours)[:3]}")
            check(icolours == set(isa_gen.PALETTE.values()) and len(icolours) <= 9, f"Isabella {name}: {len(icolours)} colours, the generator's palette has {len(isa_gen.PALETTE)}")
            check(not icolours & set(PAL.values()), f"Isabella {name}: uses an Earth & Ash woodcut palette colour")
            iopen = [[c[3] == 0 for c in r] for r in ig]
            check(not any(iopen[v][u] for v in range(64) for u in range(64) if min(u, v, 63 - u, 63 - v) < 2), f"Isabella {name}: the rim is open at the screen edge")
            check(all(iopen[v][u] == iopen[v][63 - u] for v in range(64) for u in range(32)), f"Isabella {name}: the openings are not mirrored left to right")
            i_n = sum(map(sum, iopen))
            check(64 * 64 // 5 <= i_n < 64 * 64 // 2, f"Isabella {name}: {i_n} of 4096 letters open; a fifth to under half")
            iseen = set(); iparts = []
            for v in range(64):
                for u in range(64):
                    if iopen[v][u] and (u, v) not in iseen:
                        todo = [(u, v)]; iseen.add((u, v)); box = [u, v, u, v]; count = 0
                        while todo:
                            a, b = todo.pop(); count += 1
                            box = [min(box[0], a), min(box[1], b), max(box[2], a), max(box[3], b)]
                            for da, db in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                                q = (a + da, b + db)
                                if 0 <= q[0] < 64 and 0 <= q[1] < 64 and iopen[q[1]][q[0]] and q not in iseen:
                                    iseen.add(q); todo.append(q)
                        iparts.append((count, box))
            iparts.sort(key=lambda o: (o[1][1], o[1][0]))
            check(len(iparts) == 3 and iparts[0][0] == iparts[1][0] and iparts[0][1][2] < 32 <= iparts[1][1][0]
                  and iparts[2][1][1] > iparts[0][1][3] and iparts[2][1][2] - iparts[2][1][0] >= 40,
                  f"Isabella {name}: expected two equal eyes above one wide mouth, got {iparts}")
    if path.is_file() and (PACK / name).is_file() and hasattr(woodcut_models, "pumpkin_blur"):
        raw = path.read_bytes()
        im = Image.open(path)
        check(im.mode == "RGBA" and im.size == (256, 256), f"{name}: must be 256x256 RGBA, is {im.size} {im.mode}")
        im = im.convert("RGBA")
        check(im.tobytes() == woodcut_models.pumpkin_blur().convert("RGBA").tobytes(), f"{name}: bundled pixels are not what woodcut_models.pumpkin_blur() draws")
        check(raw == (PACK / name).read_bytes(), f"{name}: bundled file differs from the pack's own copy")
        sha = hashlib.sha256(raw).hexdigest()
        for label, entry in (("assets manifest", bundled.get(name)), ("pack manifest", pack.get(name))):
            check(bool(entry) and entry["sha256"] == sha and entry["license"] == "CC0-1.0" and entry["size"] == [256, 256]
                  and "woodcut" in entry["method"], f"{name}: {label} does not pin this CC0 woodcut file")
        if im.size == (256, 256):
            px = im.load()
            check({p[3] for p in texels(im)} <= {0, 255}, f"{name}: soft alpha (the sheet is a cutout; the linear filter softens it)")
            check(all(px[x, y] == px[x - x % 4, y - y % 4] for y in range(256) for x in range(256)), f"{name}: a 4x4 block holds more than one colour")
            g = [[px[u * 4, v * 4] for u in range(64)] for v in range(64)]     # the 64x64 letters
            colours = {c[:3] for r in g for c in r if c[3]}
            ink = PAL["K"]
            pumpkin_tones = {p[:3] for p in texels(cell(sheets["terrain.png"], 6, 7))}     # pumpkin side, cell 118
            wall = {(226, 130, 34), (246, 168, 70), (170, 88, 24)}
            check(wall <= pumpkin_tones, f"{name}: the cut-wall tones are no longer the pumpkin block's three tones")
            check(len(colours) == 6 and wall | {ink} <= colours, f"{name}: expected ink, the three pumpkin tones and two shaded tones (no pale specks), got {sorted(colours)}")
            is_open = [[c[3] == 0 for c in r] for r in g]
            check(not any(is_open[v][u] for v in range(64) for u in range(64) if min(u, v, 63 - u, 63 - v) < 2), f"{name}: the rim is open at the screen edge")
            check(all(g[v][u][:3] == ink for v in range(64) for u in range(64) if min(u, v, 63 - u, 63 - v) < 2), f"{name}: the rim is not ink")
            check(all(is_open[v][u] for v in (31, 32) for u in (31, 32)), f"{name}: the crosshair in the middle of the view is covered")
            check(all(is_open[v][u] == is_open[v][63 - u] for v in range(64) for u in range(32)), f"{name}: the openings are not mirrored left to right")
            n_open = sum(map(sum, is_open))
            check(64 * 64 // 4 <= n_open < 64 * 64 // 2, f"{name}: {n_open} of 4096 letters open; a quarter to under half keeps the view playable and the pumpkin readable")
            seen = set(); openings = []
            for v in range(64):
                for u in range(64):
                    if is_open[v][u] and (u, v) not in seen:
                        todo = [(u, v)]; seen.add((u, v)); box = [u, v, u, v]; count = 0
                        while todo:
                            a, b = todo.pop(); count += 1
                            box = [min(box[0], a), min(box[1], b), max(box[2], a), max(box[3], b)]
                            for da, db in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                                q = (a + da, b + db)
                                if 0 <= q[0] < 64 and 0 <= q[1] < 64 and is_open[q[1]][q[0]] and q not in seen:
                                    seen.add(q); todo.append(q)
                        openings.append((count, box))
            check(len(openings) == 4, f"{name}: {len(openings)} openings, a face has two eyes, a nose and a mouth")
            if len(openings) == 4:
                by_top = sorted(openings, key=lambda o: (o[1][1], o[1][0]))
                eye_l, eye_r, nose, mouth = by_top[0], by_top[1], by_top[2], by_top[3]
                check(eye_l[1][2] < 32 <= eye_r[1][0] and eye_l[0] == eye_r[0] >= 200, f"{name}: the first two openings are not a left and a right eye: {by_top[:2]}")
                check(nose[1][0] < 32 <= nose[1][2] and nose[1][1] <= 31 and nose[1][3] >= 32, f"{name}: the nose does not span the middle of the view: {nose}")
                check(mouth[1][1] > nose[1][3] and mouth[1][2] - mouth[1][0] >= 40, f"{name}: no wide mouth under the nose: {mouth}")
            edge = set()
            for v in range(64):
                for u in range(64):
                    if not is_open[v][u] and any(is_open[v + b][u + a] for a in (-1, 0, 1) for b in (-1, 0, 1) if 0 <= u + a < 64 and 0 <= v + b < 64):
                        edge.add(g[v][u][:3])
            check(edge <= wall, f"{name}: an opening is edged by something other than the cut wall: {sorted(edge - wall)}")
    helper = json.loads((REPO / "tools/pack_helper/conversion_map.json").read_text(encoding="utf-8"))["assets"][name]
    check(helper["fallback"] == "bundled" and helper["canonical_size"] == [256, 256] and helper["required"] is False,
          f"{name}: the pack helper map must say a missing worn-pumpkin sheet falls back to the bundled 256x256 one, says {helper['fallback']}")

    if failures:
        for text in failures:
            print("FAIL:", text)
        print(f"test_ea_woodcut_pack: {len(failures)} FAILED")
        return 1
    print("test_ea_woodcut_pack: PASS (terrain 155 cells, items 106 + 4 outlines + 15 dye colours, 256x256 RGBA, reproducible; outline sheet == the 4 cells; anim.png in the still cells' colours)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
