#!/usr/bin/env python3
"""SEASONAL-EASTER-LOGOS: build the bundled seasonal title-logo frames.

Every output is a 320x148 RGBA PNG whose alpha channel is byte-identical to
assets/gui/title-logo.png (binary 0/255). An animation frame is PRECOMPOSITED:
the class's base logo with one approved overlay layer written over it (RGB
replaced on the layer's solid pixels, alpha kept), so the game only ever draws
complete frames and never composites at run time.

Inputs are the maintainer-approved raws in merge/seasonal-art/raw/shared
(Fable, CC0, 2026-11-24; README sections "Holy Week v2", "Palm Sunday v5",
"Halloween title logo", "Animation timing v2") plus the repo's own
assets/seasonal/christmas/title-logo.png (part A, approved row 2).

Usage: python tools/seasonal/make_logo_frames.py <raw/shared dir> [--check]
  --check: rebuild in memory and fail if any committed file differs.
"""
import hashlib
import io
import json
import os
import sys

import numpy as np
from PIL import Image

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
A = os.path.join(REPO, "assets")

# name -> (output dir under assets/seasonal, static file, base raw, [overlay raws for frames 1..])
# The static file is frame 0. Where the approved sequence never shows the bare
# base, frame 0 is base + the overlay the sequence holds longest / that equals
# the approved single glow (Halloween: option-1-glow.png == glow-d; Holy
# Saturday: anim-d == the base; Palm Sunday: anim-a == the base).
CLASSES = [
    ("christmas", "christmas", "title-logo.png", "@christmas", [],
     ["holyweek-logo/v3/christmas-anim-a.png", "holyweek-logo/v3/christmas-anim-b.png",
      "holyweek-logo/v3/christmas-anim-c.png"]),
    ("halloween", "halloween", "title-logo.png", "halloween-logo/option-1.png",
     ["halloween-logo/option-1-glow-d.png"],
     ["halloween-logo/option-1-glow-a.png", "halloween-logo/option-1-glow-b.png",
      "halloween-logo/option-1-glow-c.png"]),
    ("palm-sunday", "holyweek", "logo/palm-sunday.png", "holyweek-logo/v5/palm-sunday-a.png",
     ["holyweek-logo/v5/palm-sunday-a-anim-a.png"],
     ["holyweek-logo/v5/palm-sunday-a-anim-b.png", "holyweek-logo/v5/palm-sunday-a-anim-c.png"]),
    ("mon-wed", "holyweek", "logo/mon-wed.png", "holyweek-logo/v2/mon-wed.png", [], []),
    ("holy-thursday", "holyweek", "logo/holy-thursday.png", "holyweek-logo/v2/holy-thursday.png", [], []),
    ("good-friday", "holyweek", "logo/good-friday.png", "holyweek-logo/v2/good-friday-a.png", [], []),
    ("holy-saturday", "holyweek", "logo/holy-saturday.png", "holyweek-logo/v2/holy-saturday-a.png",
     ["holyweek-logo/v3/holy-saturday-anim-d.png"],
     ["holyweek-logo/v3/holy-saturday-anim-a.png", "holyweek-logo/v3/holy-saturday-anim-b.png",
      "holyweek-logo/v3/holy-saturday-anim-c.png"]),
    ("easter-sunday", "easter", "title-logo.png", "holyweek-logo/v2/easter-sunday.png", [],
     ["holyweek-logo/v3/easter-sunday-anim-d.png"]),
]


def load(p):
    im = Image.open(p)
    return np.array(im.convert("RGBA"))


def over(base, layer):
    out = base.copy()
    k = layer[..., 3] > 0
    assert (base[k, 3] == 255).all(), "layer outside the base outline"
    out[k, :3] = layer[k, :3]
    return out


def png_bytes(arr):
    buf = io.BytesIO()
    Image.fromarray(arr, "RGBA").save(buf, "PNG", optimize=True)
    return buf.getvalue()


def main():
    raw = sys.argv[1]
    check = "--check" in sys.argv
    ref_alpha = load(os.path.join(A, "gui", "title-logo.png"))[..., 3]
    assert set(np.unique(ref_alpha)) <= {0, 255}
    manifest = []
    bad = 0
    for name, d, static, base_p, static_layers, frame_layers in CLASSES:
        base = load(os.path.join(A, "seasonal", "christmas", "title-logo.png")) \
            if base_p == "@christmas" else load(os.path.join(raw, base_p))
        assert base.shape == (148, 320, 4) and (base[..., 3] == ref_alpha).all(), base_p
        f0 = base
        for lp in static_layers:
            f0 = over(f0, load(os.path.join(raw, lp)))
        frames = [(static, f0, [base_p] + static_layers)]
        for k, lp in enumerate(frame_layers, 1):
            frames.append(("logo/%s-%d.png" % (name, k), over(f0,
                                                               load(os.path.join(raw, lp))),
                           [base_p] + static_layers + [lp]))
        for rel, arr, src in frames:
            out = os.path.join(A, "seasonal", d, rel)
            data = png_bytes(arr)
            if name == "christmas" and rel == "title-logo.png":
                # part A's file stays byte-identical (not rewritten)
                with open(out, "rb") as f:
                    data = f.read()
            elif check:
                with open(out, "rb") as f:
                    cur = np.array(Image.open(f).convert("RGBA"))
                if not (cur == arr).all():
                    print("DIFFERS:", out)
                    bad += 1
                with open(out, "rb") as f:
                    data = f.read()
            else:
                os.makedirs(os.path.dirname(out), exist_ok=True)
                with open(out, "wb") as f:
                    f.write(data)
            manifest.append({
                "path": os.path.relpath(out, A).replace(os.sep, "/"),
                "size": [320, 148], "mode": "RGBA",
                "sha256": hashlib.sha256(data).hexdigest(),
                "sources": src,
            })
    print(json.dumps(manifest, indent=1))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
