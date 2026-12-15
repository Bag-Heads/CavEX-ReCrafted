"""Designer 1 (d1): "The logo in a living world" - build textures + spec.json.

Night sky (2 flat tones) with blocky pixel clouds drifting slowly left behind the
unchanged CAVEX stone logo. Pillow only. Writes into this script's folder.
Source art is read from the c13clone (read-only); nothing in the clone is edited.
"""
import json
import os

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
CLONE = str(__import__("pathlib").Path(__file__).resolve().parents[4])  # repo root
LOGO_SRC = CLONE + "/assets/gui/title-logo.png"   # 320x148, project original (provenance json)
ICON_SRC = CLONE + "/icon.png"                    # 128x48, project original, GPL-3.0-or-later

# RGB5A3 helpers -----------------------------------------------------------
L5 = [(v << 3) | (v >> 2) for v in range(32)]          # opaque: 5 bits / channel
L4 = [v * 17 for v in range(16)]                       # translucent: 4 bits / channel
A3 = [(a << 5) | (a << 2) | (a >> 1) for a in range(8)]  # translucent: 3-bit alpha


def near(levels, v):
    return min(levels, key=lambda x: abs(x - v))


def rgb5a3_px(p):
    r, g, b, a = p
    qa = near(A3, a)
    if qa == 0:
        return (0, 0, 0, 0)
    if qa == 255:
        return (near(L5, r), near(L5, g), near(L5, b), 255)
    return (near(L4, r), near(L4, g), near(L4, b), qa)


def rgb5a3_image(im):
    im = im.convert("RGBA")
    out = Image.new("RGBA", im.size)
    out.putdata([rgb5a3_px(p) for p in im.getdata()])
    return out


# Palette (already exact RGB5A3 opaque levels) -------------------------------
SKY = (0, 8, 33, 255)      # night sky, tone 1
CLOUD = (8, 16, 74, 255)   # moonlit cloud, tone 2
for c in (SKY, CLOUD):
    assert all(v in L5 for v in c[:3])

# Clouds: ASCII art, one char = 2x2 texels. Wrapped horizontally.
CLOUD_SHAPES = {
    "long": [
        "....######..........",
        "..############......",
        "####################",
        "...##############...",
    ],
    "mid": [
        "...#####.....",
        ".###########.",
        "#############",
    ],
    "small": [
        ".####...",
        "########",
    ],
    "puff": [
        "..####....",
        "##########",
        ".########.",
    ],
}


def stamp(img, shape, x0, y0):
    w, h = img.size
    for j, row in enumerate(CLOUD_SHAPES[shape]):
        for i, ch in enumerate(row):
            if ch != "#":
                continue
            for dy in range(2):
                for dx in range(2):
                    x = (x0 + i * 2 + dx) % w
                    y = y0 + j * 2 + dy
                    if 0 <= y < h:
                        img.putpixel((x, y), CLOUD)


def sky_texture(w, h, placements):
    img = Image.new("RGBA", (w, h), SKY)
    for shape, x, y in placements:
        stamp(img, shape, x, y)
    return img


def main():
    # ---- banner background: 128x128, shown at 4x, period 128 texels = 512 px
    bsky = sky_texture(128, 128, [
        ("long", 6, 8),      # high band, above logo
        ("small", 70, 22),
        ("mid", 92, 44),     # passes behind the logo
        ("puff", 30, 60),    # passes behind the logo
        ("long", 74, 90),    # low band, below logo
        ("small", 18, 100),
    ])
    bsky.save(os.path.join(HERE, "tex_banner_sky.png"))

    # ---- banner logo: 320x124 opaque content split 256 + 64 (power-of-two sides)
    logo = rgb5a3_image(Image.open(LOGO_SRC))
    assert logo.size == (320, 148) and logo.getbbox() == (0, 0, 320, 124)
    left = Image.new("RGBA", (256, 128), (0, 0, 0, 0))
    left.paste(logo.crop((0, 0, 256, 128)), (0, 0))
    right = Image.new("RGBA", (64, 128), (0, 0, 0, 0))
    right.paste(logo.crop((256, 0, 320, 128)), (0, 0))
    left.save(os.path.join(HERE, "tex_banner_logo_l.png"))
    right.save(os.path.join(HERE, "tex_banner_logo_r.png"))

    # ---- icon background: 64x64, shown at 2x, period 64 texels = 128 px
    isky = sky_texture(64, 64, [
        ("small", 4, 3),
        ("mid", 36, 14),     # behind the logo
        ("small", 14, 38),
    ])
    isky.save(os.path.join(HERE, "tex_icon_sky.png"))

    # ---- icon logo: icon.png 128x48 (content rows 6..41) centred in 128x64
    icon = rgb5a3_image(Image.open(ICON_SRC))
    assert icon.size == (128, 48)
    ilogo = Image.new("RGBA", (128, 64), (0, 0, 0, 0))
    ilogo.paste(icon, (0, 8))
    ilogo.save(os.path.join(HERE, "tex_icon_logo.png"))

    lin = lambda u0, u1, v0, v1: {"u0": u0, "u1": u1, "v0": v0, "v1": v1}
    spec = {
        "designer": "d1",
        "concept": "The logo in a living world: night sky, pixel clouds drift left behind the still CAVEX logo",
        "conventions": {
            "rect": "[x, y, w, h] in layout pixels, origin top-left, y down (for reading/preview)",
            "brlyt_translate": "[x, y] pane centre relative to layout centre, y UP (what pan1/pic1 store)",
            "uv": "material texcoords of the pane at frame 0 (u0,u1,v0,v1); uv_tx/uv_ty tracks are added (texture SRT translate)",
            "texture_format": "RGB5A3, filter NEAREST (min+mag), wrap per texture entry",
            "interp": "linear = straight line between keys (BRLAN hermite with slope = (v1-v0)/(f1-f0) on both keys); step = hold",
            "draw_order": "lower first",
            "loop": "frames 0..loop_frames-1 play; value at loop_frames equals value at 0 (seamless)",
        },
        "banner": {
            "layout_size": [608, 456],
            "loop_frames": 480,
            "textures": [
                {"name": "tex_banner_sky", "file": "tex_banner_sky.png", "size": [128, 128], "format": "RGB5A3", "wrap_s": "REPEAT", "wrap_t": "CLAMP", "bytes": 128 * 128 * 2},
                {"name": "tex_banner_logo_l", "file": "tex_banner_logo_l.png", "size": [256, 128], "format": "RGB5A3", "wrap_s": "CLAMP", "wrap_t": "CLAMP", "bytes": 256 * 128 * 2},
                {"name": "tex_banner_logo_r", "file": "tex_banner_logo_r.png", "size": [64, 128], "format": "RGB5A3", "wrap_s": "CLAMP", "wrap_t": "CLAMP", "bytes": 64 * 128 * 2},
            ],
            "panes": [
                {"name": "P_sky", "texture": "tex_banner_sky", "draw_order": 0,
                 "rect": [0, 0, 608, 456], "brlyt_translate": [0, 0], "size": [608, 456],
                 "uv": lin(0.0, 608 / 512, 0.0, 456 / 512), "texel_scale": 4},
                {"name": "P_logo_l", "texture": "tex_banner_logo_l", "draw_order": 1,
                 "rect": [144, 166, 256, 128], "brlyt_translate": [-32, -2], "size": [256, 128],
                 "uv": lin(0.0, 1.0, 0.0, 1.0), "texel_scale": 1},
                {"name": "P_logo_r", "texture": "tex_banner_logo_r", "draw_order": 2,
                 "rect": [400, 166, 64, 128], "brlyt_translate": [128, -2], "size": [64, 128],
                 "uv": lin(0.0, 1.0, 0.0, 1.0), "texel_scale": 1},
            ],
            "tracks": [
                {"pane": "P_sky", "property": "uv_tx", "interp": "linear",
                 "keys": [{"frame": 0, "value": 0.0}, {"frame": 480, "value": 1.0}],
                 "note": "+1.0 = one full texture width (128 texels = 512 px at 4x) per loop; REPEAT wrap makes frame 480 == frame 0; clouds drift left at 512/480 = 1.07 px per frame"},
            ],
        },
        "icon": {
            "layout_size": [128, 96],
            "loop_frames": 480,
            "textures": [
                {"name": "tex_icon_sky", "file": "tex_icon_sky.png", "size": [64, 64], "format": "RGB5A3", "wrap_s": "REPEAT", "wrap_t": "CLAMP", "bytes": 64 * 64 * 2},
                {"name": "tex_icon_logo", "file": "tex_icon_logo.png", "size": [128, 64], "format": "RGB5A3", "wrap_s": "CLAMP", "wrap_t": "CLAMP", "bytes": 128 * 64 * 2},
            ],
            "panes": [
                {"name": "P_sky", "texture": "tex_icon_sky", "draw_order": 0,
                 "rect": [0, 0, 128, 96], "brlyt_translate": [0, 0], "size": [128, 96],
                 "uv": lin(0.0, 1.0, 0.0, 0.75), "texel_scale": 2},
                {"name": "P_logo", "texture": "tex_icon_logo", "draw_order": 1,
                 "rect": [0, 16, 128, 64], "brlyt_translate": [0, 0], "size": [128, 64],
                 "uv": lin(0.0, 1.0, 0.0, 1.0), "texel_scale": 1},
            ],
            "tracks": [
                {"pane": "P_sky", "property": "uv_tx", "interp": "linear",
                 "keys": [{"frame": 0, "value": 0.0}, {"frame": 480, "value": 1.0}],
                 "note": "+1.0 = 64 texels = 128 px at 2x per 8 s loop; 0.27 px per frame (subtle for the grid)"},
            ],
        },
    }
    with open(os.path.join(HERE, "spec.json"), "w", encoding="utf-8") as f:
        json.dump(spec, f, indent=2)
        f.write("\n")


if __name__ == "__main__":
    main()
