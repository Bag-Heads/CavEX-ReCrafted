#!/usr/bin/env python3
# Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
"""DESIGN-BUILD 11-22 (plan R2.1): run the PC capture matrix of the menu
screens and build the side-by-sides against the target pictures.

Drives test_ui_screens_capture (tests/capture_ui_screens.c; build it first:
`cmake --build build-focus --target test_ui_screens_capture`). Run from the
repo root:

  python -I tools/ui_capture_matrix.py --out <dir>
      [--exe build-focus/test_ui_screens_capture.exe]
      [--screens id,id] [--states id,id] [--widths 640,802]
      [--pads wii,classic,gc] [--packs name=dir,name=dir]
      [--pictures <root of tmp/jobs/ui-overhaul-1117>]
      [--before <dir>] [--allow-dirty]

One PNG per screen x state x pane x width x pad x pack:
  <screen>__<state>__<pane>__w<width>__<pad>__<pack>.png
(each stamped by the harness with the commit it was built from; a harness
built from a dirty tree refuses unless --allow-dirty, which is for
work-in-progress shots only).

With --pictures, every capture whose screen names a target picture also gets
  sbs/<same name>.png = [ target picture | this build ]
The picture (640x480) is pasted at x 81 on an 802 wide canvas for the 802
captures, exactly where the design frame sits on the rig Wii.

With --before <dir> (the same matrix captured from another commit), every
capture also gets
  pair/<same name>.png = [ before | after | changed pixels ]
and the run prints, per file, how many pixels differ and their bounding box.

Split screens are captured in p1 AND p2. The Beta 1.7.3 pack is only ever
read from a local import folder passed in --packs; no Beta art is in the
repo."""
import argparse
import os
import subprocess
import sys

try:
    from PIL import Image, ImageChops, ImageDraw
except ImportError:  # pragma: no cover
    sys.exit("ui_capture_matrix.py needs Pillow (pip install pillow)")

FOOTER = 12
LABEL_H = 18


def run_list(exe):
    out = subprocess.run([exe, "--list"], capture_output=True, text=True, check=True).stdout
    rows = []
    for line in out.splitlines():
        parts = line.strip().split("|")
        if len(parts) == 4:
            rows.append({"screen": parts[0], "panes": parts[1],
                         "states": [s for s in parts[2].split(",") if s], "picture": parts[3]})
    return rows


def panes_of(kind):
    return {"full": ["full"], "split": ["p1", "p2"], "any": ["full", "p1", "p2"]}[kind]


def label_row(width, text):
    im = Image.new("RGB", (width, LABEL_H), (20, 20, 24))
    ImageDraw.Draw(im).text((4, 3), text, fill=(255, 255, 255))
    return im


def side_by_side(panels, path):
    """panels: [(label, image)] -> one row, 8 px gaps, a label above each."""
    w = sum(im.width for _, im in panels) + 8 * (len(panels) + 1)
    h = max(im.height for _, im in panels) + LABEL_H + 8
    out = Image.new("RGB", (w, h), (20, 20, 24))
    x = 8
    for label, im in panels:
        out.paste(label_row(im.width, label), (x, 0))
        out.paste(im, (x, LABEL_H))
        x += im.width + 8
    out.save(path)


def normalise_picture(pic, name="picture"):
    """The target picture as the 640x480 design frame. The r20 / r21 pictures
    are 640x480; the DESIGN-LOCK batches (bA .. bK) were saved at 2x
    (1280x960). A whole multiple of 640x480 is scaled down NEAREST (each
    design pixel is one block of the saved picture, so nothing is blended);
    anything else is refused, never cropped: a cropped target shows an
    enlarged, cut-off picture beside a complete render (review r1, Astra)."""
    w, h = pic.size
    if (w, h) == (640, 480):
        return pic
    if w % 640 == 0 and h % 480 == 0 and w // 640 == h // 480:
        return pic.resize((640, 480), Image.NEAREST)
    sys.exit("%s is %dx%d: not a whole multiple of the 640x480 design frame" % (name, w, h))


def picture_on(width, picture_path):
    """The 640x480 target picture on a `width` wide canvas at the design
    frame's place (x 81 at 802), with the footer band left empty."""
    pic = normalise_picture(Image.open(picture_path).convert("RGB"), picture_path)
    canvas = Image.new("RGB", (width, 480 + FOOTER), (0, 0, 0))
    canvas.paste(pic, ((width - 640) // 2, 0))
    return canvas


def diff_panel(before, after):
    """White where the two differ (the 480 picture rows only), grey where a
    pixel is the same; returns (image, count, bbox)."""
    a = before.crop((0, 0, before.width, 480))
    b = after.crop((0, 0, after.width, 480))
    if a.size != b.size:
        return Image.new("RGB", after.size, (255, 0, 0)), -1, None
    d = ImageChops.difference(a, b).convert("L").point(lambda v: 255 if v else 0)
    count = sum(1 for v in d.getdata() if v)
    out = Image.new("RGB", after.size, (16, 16, 16))
    base = b.convert("L").point(lambda v: v // 4 + 24).convert("RGB")
    out.paste(base, (0, 0))
    out.paste(Image.new("RGB", a.size, (255, 255, 255)), (0, 0), d)
    return out, count, d.getbbox()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", default="build-focus/test_ui_screens_capture.exe")
    ap.add_argument("--out", required=True)
    ap.add_argument("--screens", default="")
    ap.add_argument("--states", default="")
    ap.add_argument("--panes", default="")
    ap.add_argument("--widths", default="640,802")
    ap.add_argument("--pads", default="wii,classic,gc")
    ap.add_argument("--packs", default="assets=assets")
    ap.add_argument("--pictures", default="")
    ap.add_argument("--before", default="")
    ap.add_argument("--allow-dirty", action="store_true")
    a = ap.parse_args()

    os.makedirs(a.out, exist_ok=True)
    a.exe = os.path.abspath(a.exe)
    env = dict(os.environ, CAVEWII_HEADLESS="1")
    want_screens = [s for s in a.screens.split(",") if s]
    want_states = [s for s in a.states.split(",") if s]
    want_panes = [s for s in a.panes.split(",") if s]
    packs = [p.split("=", 1) for p in a.packs.split(",") if p]
    failed, made, changed = [], 0, 0
    for row in run_list(a.exe):
        if want_screens and row["screen"] not in want_screens:
            continue
        for state in row["states"]:
            if want_states and state not in want_states:
                continue
            for pane in panes_of(row["panes"]):
                if want_panes and pane not in want_panes:
                    continue
                for width in [int(w) for w in a.widths.split(",")]:
                    for pad in a.pads.split(","):
                        for pack_name, pack_dir in packs:
                            name = "%s__%s__%s__w%d__%s__%s.png" % (
                                row["screen"], state, pane, width, pad, pack_name)
                            path = os.path.join(a.out, name)
                            cmd = [a.exe, "--screen", row["screen"], "--state", state,
                                   "--width", str(width), "--pad", pad, "--pane", pane,
                                   "--pack", pack_dir, "--out", path]
                            if a.allow_dirty:
                                cmd.append("--allow-dirty")
                            r = subprocess.run(cmd, capture_output=True, text=True, env=env)
                            if r.returncode != 0 or not os.path.exists(path):
                                failed.append((name, r.returncode, (r.stderr or r.stdout).strip()[-300:]))
                                continue
                            made += 1
                            shot = Image.open(path).convert("RGB")
                            if a.pictures and row["picture"]:
                                pic = os.path.join(a.pictures, row["picture"])
                                if os.path.exists(pic):
                                    os.makedirs(os.path.join(a.out, "sbs"), exist_ok=True)
                                    side_by_side(
                                        [("TARGET " + os.path.basename(pic), picture_on(width, pic)),
                                         ("THIS BUILD " + name, shot)],
                                        os.path.join(a.out, "sbs", name))
                                else:
                                    failed.append((name, 0, "picture missing: " + pic))
                            if a.before:
                                old = os.path.join(a.before, name)
                                if os.path.exists(old):
                                    before = Image.open(old).convert("RGB")
                                    panel, count, box = diff_panel(before, shot)
                                    os.makedirs(os.path.join(a.out, "pair"), exist_ok=True)
                                    side_by_side([("BEFORE", before), ("AFTER", shot),
                                                  ("CHANGED PIXELS: %d" % count, panel)],
                                                 os.path.join(a.out, "pair", name))
                                    changed += 1 if count else 0
                                    print("pair %s: %d px differ, box %s" % (name, count, box))
    print("captures: %d written to %s" % (made, a.out))
    if a.before:
        print("pairs with a difference: %d" % changed)
    for name, code, why in failed:
        print("FAILED %s (exit %d): %s" % (name, code, why))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
