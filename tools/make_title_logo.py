#!/usr/bin/env python3
"""Build the approved title asset from the original M1 art without resampling.

Maintainer 2026-10-10: the RE-CRAFTED EDITION slab is the thinner "S3" cut
(2 px top plane, 4 px underside instead of 6/18) moved up to a 2 px gap under
CAVEX. It is made by copying whole source rows of the slab (no new pixels);
the lettering rides on its face rows unchanged. The CAVEX rows are untouched.

TITLE-Q (2026-11-21): the plate is then cut down to "RECRAFTED" by whole
source columns (see recraft), centred under CAVEX.

Run with python -I. Pillow is required. --source permits a relocated copy of
the source, but its bytes must still match the approved SHA256.
"""
import argparse
import hashlib
import json
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "tmp/jobs/menu-art-1006/team-sol-tile3/M1-art.png"
SOURCE_SHA256 = "4d79f81dad50797533290bc98c7d791c0093d332fccfe78e1cbe21d222b084d9"
CROP = (160, 20, 480, 168)

# Source slab rows (M1, y 116-165): outline 116-117, top plane 118-123, face
# 124-145 (lettering 124-142), underside 146-163, outline 164-165.
SLAB_ROWS = ([116, 117, 118, 119] + list(range(124, 144))
             + [146, 147, 162, 163, 164, 165])
SLAB_TOP = 114   # CAVEX ends at y=111: a 2 px gap
SLAB_FIRST, SLAB_END = 112, 168  # rows owned by the slab in the source
ALPHA_BOTTOM = SLAB_TOP + len(SLAB_ROWS) - CROP[1]  # 124: last opaque row + 1

# TITLE-Q (maintainer pick, r24b option Q, 2026-11-21): the plate says only
# "RECRAFTED", like the channel banner. It is the d2 banner's column splice
# (channel/banner/designs/d2/build_textures.py) of the approved plate:
# hyphen and " EDITION" columns removed, letters untouched, then centred.
# Done here on the ORIGINAL colours (the d2 copy is snapped to RGB5A3).
PLATE_TOP = SLAB_TOP - CROP[1]          # 94: plate rows 94..123 of the art
PLATE_PARTS = [(34, 76),    # left cap + R + E + separator column 75
               (84, 180),   # C R A F T E D
               (272, 286)]  # separator + right cap (after N)

# TITLE-Q round 4 (maintainer pick r24d option 1, "smart 1.25x", 2026-11-21):
# the 148x30 RECRAFTED plate grows to 185x37 by repeating ONCE each of these
# plate-local columns / rows (a listed index twice = repeated twice). Every
# listed COLUMN has an identical twin beside it (checked), so each black line
# between letters keeps its width; rows 3/23/25 are twins, 8/12/16/18 are not
# (letter face rows, doubled). Only original pixels are copied (Fable,
# tmp/jobs/ui-overhaul-1117/r24-title/render_r24d.py, out/r24d-geometry.txt;
# ready art out/r24d-1-plate-185-art.png). Drawn at (228,122) on screen.
GROW_COLS = [3, 5, 7, 7, 9, 13, 17, 22, 28, 33, 35, 43, 49, 51, 55, 57, 64,
             70, 73, 79, 84, 89, 91, 99, 102, 105, 114, 117, 120, 125, 129,
             133, 139, 141, 143, 143, 145]
GROW_ROWS = [3, 8, 12, 16, 18, 23, 25]
PLATE_X = 68                     # 160 + 68 = 228 on screen
PLATE_BOTTOM = PLATE_TOP + 30 + len(GROW_ROWS)   # 131: last opaque row + 1


def slim(source):
    """The approved S3 slab, 2 px under CAVEX, as whole copied source rows."""
    out = source.copy()
    out.paste(Image.new("RGBA", (source.width, SLAB_END - SLAB_FIRST)), (0, SLAB_FIRST))
    for i, row in enumerate(SLAB_ROWS):
        out.paste(source.crop((0, row, source.width, row + 1)), (0, SLAB_TOP + i))
    return out


def recraft(logo):
    """Replace the plate rows with the centred RECRAFTED column splice."""
    rows = (0, PLATE_TOP, logo.width, ALPHA_BOTTOM)
    plate = logo.crop(rows)
    width = sum(b - a for a, b in PLATE_PARTS)
    spliced = Image.new("RGBA", (width, plate.height))
    x = 0
    for a, b in PLATE_PARTS:
        spliced.paste(plate.crop((a, 0, b, plate.height)), (x, 0))
        x += b - a
    spliced = spliced.crop(spliced.getchannel("A").getbbox())
    if spliced.height != plate.height:
        raise ValueError("plate splice lost whole rows")
    if spliced.size != (148, 30):
        raise ValueError("RECRAFTED splice is not 148x30")
    grown = grow(spliced)
    out = logo.copy()
    out.paste(Image.new("RGBA", (logo.width, plate.height)), (0, PLATE_TOP))
    out.paste(grown, (PLATE_X, PLATE_TOP))
    return out, grown.size


def grow_index(n, repeats):
    """Source index for each output index: every index once, listed ones
    once more per listing."""
    out = []
    for i in range(n):
        out += [i] * (1 + repeats.count(i))
    return out


def grow(plate):
    """r24d option 1: the 185x37 plate from the 148x30 one, whole columns
    and rows only, each repeated one equal to a neighbour (checked)."""
    w, h = plate.size
    px = plate.load()
    col = lambda x: [px[x, y] for y in range(h)]
    row = lambda y: [px[x, y] for x in range(w)]
    for c in set(GROW_COLS):
        if col(c) != col(c - 1) and col(c) != col(c + 1):
            raise ValueError(f"plate column {c} has no identical twin")
    # Rows are Fable's hand-picked list, applied as given: 3, 23, 25 have a
    # twin, but 8, 12, 16, 18 lie in the letter face (rows 6..19 have no
    # identical neighbour), so those four letter rows become 2 px tall. This
    # is what the maintainer saw and picked (out/r24d-1-*.png); the output
    # is checked byte-equal to Fable's art (tests/test_title_logo.py).
    del row
    xs, ys = grow_index(w, GROW_COLS), grow_index(h, GROW_ROWS)
    out = Image.new("RGBA", (len(xs), len(ys)))
    po = out.load()
    for y, sy in enumerate(ys):
        for x, sx in enumerate(xs):
            po[x, y] = px[sx, sy]
    return out


def source_image(path):
    if hashlib.sha256(path.read_bytes()).hexdigest() != SOURCE_SHA256:
        raise ValueError("source SHA256 differs from the approved M1 art")
    with Image.open(path) as image:
        if image.mode != "RGBA" or image.size != (640, 480):
            raise ValueError("source must be 640x480 RGBA")
        return image.copy()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=SOURCE)
    parser.add_argument("--out", type=Path,
                        default=ROOT / "assets/gui/title-logo.png")
    args = parser.parse_args()
    source = source_image(args.source)
    logo, plate_size = recraft(slim(source).crop(CROP))
    # Rows below the slab are transparent black, padding to the GX 4x4 height.
    # The art stays 320x148: GX RGBA8 needs whole 4x4 tiles and the loader
    # refuses other heights (tex_gfx_dimensions_valid), so 320x131 of ink is
    # padded with transparent rows 131..147 (drawn 28..176, row 0 at 176).
    if logo.crop((0, PLATE_BOTTOM, 320, 148)).tobytes() != bytes(320 * (148 - PLATE_BOTTOM) * 4):
        raise ValueError("approved bottom padding is not transparent black")
    args.out.parent.mkdir(parents=True, exist_ok=True)
    logo.save(args.out, compress_level=9)
    provenance = {
        "schema_version": 1,
        "path": "gui/title-logo.png",
        "source": "tmp/jobs/menu-art-1006/team-sol-tile3/M1-art.png",
        "source_sha256": SOURCE_SHA256,
        "sha256": hashlib.sha256(args.out.read_bytes()).hexdigest(),
        "source_dimensions": [640, 480],
        "dimensions": [320, 148],
        "crop": list(CROP),
        "alpha_bbox": [0, 0, 320, PLATE_BOTTOM],
        "transparent_bottom_rows": 148 - PLATE_BOTTOM,
        "face_centre_x": 160,
        "original_art": True,
        "mojang_logo_pixels": False,
        "creeper_face_choice": {
            "by": "maintainer", "date": "2026-10-06",
            "description": "The creeper face in the A was an explicit choice."
        },
        "approval_date": "2026-10-07",
        "slab_revision": {"name": "S3, 2 px gap", "date": "2026-10-10",
            "by": "maintainer", "top_plane_px": 2, "underside_px": 4,
            "gap_px": 2, "slab_rows": SLAB_ROWS, "slab_top": SLAB_TOP},
        "plate_revision": {"name": "TITLE-Q RECRAFTED plate", "date": "2026-11-21",
            "by": "maintainer (r24b option Q)", "text": "RECRAFTED",
            "column_parts": [list(p) for p in PLATE_PARTS],
            "plate_size": list(plate_size),
            "plate_origin": [PLATE_X, PLATE_TOP],
            "grow": {"name": "r24d option 1, smart 1.25x", "from": [148, 30],
                     "repeat_columns": GROW_COLS, "repeat_rows": GROW_ROWS},
            "colours": "original (not the RGB5A3-snapped d2 banner copy)"},
        "authors": ["Opus B2", "Sol M1", "Opus R2"],
        "method": "Whole-row slab cut of the approved 2x art, then crop; plate rows replaced by a whole-column splice of the same plate, centred; no resampling.",
        "palette_note": "Source has 9 RGBA colours total: 8 opaque plus transparent."
    }
    args.out.with_suffix(".provenance.json").write_text(
        json.dumps(provenance, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(f"Wrote {args.out}: 320x148 RGBA; source SHA256 verified")


if __name__ == "__main__":
    main()
