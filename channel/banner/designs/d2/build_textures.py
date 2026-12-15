"""Build the d2 ("THE LOGO BUILDS ITSELF") banner/icon textures.

Sources (project-own art, read-only):
  title-logo.png : approved CAVEX logo (wordmark rows 0..91 are exact 2x of native art;
                   tablet rows 94..123 are native 1x art)
  icon.png       : approved CAVEX app icon (128x48)
No pixel is drawn by hand: the wordmark is the exact 1x de-doubling of the approved logo,
the "RECRAFTED" tablet is a column splice of the approved "RE-CRAFTED EDITION" tablet
(hyphen and " EDITION" removed), the icon wordmark is icon.png. All colours are then
snapped to RGB5A3 (opaque: 5 bits/channel; translucent: 4 bits/channel + 3-bit alpha).
"""
import sys
from PIL import Image

SRC = str(__import__("pathlib").Path(__file__).resolve().parents[4])  # repo root
OUT = str(__import__("pathlib").Path(__file__).resolve().parent)

BG = (16, 16, 24)  # 5-bit levels (2,2,3) -> exact RGB5A3 opaque colour


def x5(v):  # 8-bit -> 5-bit -> 8-bit (RGB5A3 opaque expansion)
    c = round(v * 31 / 255)
    return (c << 3) | (c >> 2)


def x4(v):
    c = round(v * 15 / 255)
    return (c << 4) | c


def x3a(a):
    c = round(a * 7 / 255)
    return (c << 5) | (c << 2) | (c >> 1)


def rgb5a3_snap(im):
    im = im.convert("RGBA")
    px = im.load()
    for y in range(im.height):
        for x in range(im.width):
            r, g, b, a = px[x, y]
            if a == 0:
                px[x, y] = (0, 0, 0, 0)
                continue
            qa = x3a(a)
            if qa >= 255:
                px[x, y] = (x5(r), x5(g), x5(b), 255)
            elif qa == 0:
                px[x, y] = (0, 0, 0, 0)
            else:
                px[x, y] = (x4(r), x4(g), x4(b), qa)
    return im


def pad_center(im, w, h):
    out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    ox, oy = (w - im.width) // 2, (h - im.height) // 2
    out.paste(im, (ox, oy))
    return out, (ox, oy)


def main():
    logo = Image.open(f"{SRC}/assets/gui/title-logo.png").convert("RGBA")
    # wordmark: rows 0..91 at 2x -> exact 1x (verified: 0 non-uniform 2x2 blocks)
    wm2 = logo.crop((0, 0, 320, 92))
    p = wm2.load()
    for y in range(0, 92, 2):
        for x in range(0, 320, 2):
            assert p[x, y] == p[x + 1, y] == p[x, y + 1] == p[x + 1, y + 1], (x, y)
    wm1 = wm2.resize((160, 46), Image.NEAREST)
    assert wm1.resize((320, 92), Image.NEAREST).tobytes() == wm2.tobytes()

    # tablet: splice columns of the approved tablet (rows 94..123, x 34..285)
    tab = logo.crop((0, 94, 320, 124))
    parts = [(34, 76),    # left cap + R + E + separator column 75
             (84, 180),   # C R A F T E D
             (272, 286)]  # separator + right cap (after N)
    w = sum(b - a for a, b in parts)
    rec = Image.new("RGBA", (w, 30), (0, 0, 0, 0))
    x = 0
    for a, b in parts:
        rec.paste(tab.crop((a, 0, b, 30)), (x, 0))
        x += b - a
    # trim fully transparent edge columns
    rec = rec.crop(rec.getchannel("A").getbbox())

    icon = Image.open(f"{SRC}/icon.png").convert("RGBA")

    tex = {}
    t, off = pad_center(rgb5a3_snap(wm1), 256, 64)
    tex["tex_banner_word.png"] = (t, off, wm1.size)
    t, off = pad_center(rgb5a3_snap(rec), 256, 32)
    tex["tex_banner_tablet.png"] = (t, off, rec.size)
    bg = Image.new("RGBA", (8, 8), BG + (255,))
    tex["tex_banner_bg.png"] = (bg, (0, 0), (8, 8))
    tex["tex_icon_bg.png"] = (bg.copy(), (0, 0), (8, 8))
    t, off = pad_center(rgb5a3_snap(icon), 128, 64)
    tex["tex_icon_word.png"] = (t, off, icon.size)

    for name, (im, off, size) in tex.items():
        im.save(f"{OUT}/{name}")
        print(name, im.size, "content", size, "at", off)


if __name__ == "__main__":
    sys.exit(main())
