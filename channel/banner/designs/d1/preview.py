"""Render d1 previews from spec.json (Pillow only, nearest-neighbour only).

Outputs (next to this script):
  preview_banner.gif, preview_banner_2x.gif, preview_icon.gif, preview_icon_4x.gif,
  preview_banner_f0.png, preview_icon_f0.png, preview_phone.png
Checks: frame loop_frames renders identical to frame 0 (seamless); the fast
box-resize sampler matches a brute-force per-pixel sampler on test frames.
"""
import json
import math
import os
import sys

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
GIF_MS = 40  # GIF frame delay; game frames per GIF frame = 60 * 0.040 = 2.4

DEFAULTS = {"tx": 0.0, "ty": 0.0, "sx": 1.0, "sy": 1.0, "alpha": 1.0, "uv_tx": 0.0, "uv_ty": 0.0}


def track_value(keys, interp, f):
    keys = sorted(keys, key=lambda k: k["frame"])
    if f <= keys[0]["frame"]:
        return keys[0]["value"]
    for a, b in zip(keys, keys[1:]):
        if a["frame"] <= f < b["frame"]:
            if interp == "step":
                return a["value"]
            t = (f - a["frame"]) / (b["frame"] - a["frame"])
            return a["value"] + (b["value"] - a["value"]) * t
    return keys[-1]["value"]


def pane_props(layout, pane, f):
    props = dict(DEFAULTS)
    for tr in layout.get("tracks", []):
        if tr["pane"] == pane["name"]:
            props[tr["property"]] = track_value(tr["keys"], tr["interp"], f)
    return props


def axis_box(start, end, size, wrap):
    """Return (tiles, start, end) so that [start,end) lies inside `tiles` copies."""
    if wrap == "REPEAT":
        shift = math.floor(start / size) * size
        start, end = start - shift, end - shift
        return max(1, math.ceil(end / size)), start, end
    return 1, start, end


def sample_pane(tex, texinfo, uv, props, out_w, out_h):
    W, H = tex.size
    u0, u1 = uv["u0"] + props["uv_tx"], uv["u1"] + props["uv_tx"]
    v0, v1 = uv["v0"] + props["uv_ty"], uv["v1"] + props["uv_ty"]
    nx, xs, xe = axis_box(u0 * W, u1 * W, W, texinfo["wrap_s"])
    ny, ys, ye = axis_box(v0 * H, v1 * H, H, texinfo["wrap_t"])
    big = Image.new("RGBA", (W * nx, H * ny))
    for i in range(nx):
        for j in range(ny):
            big.paste(tex, (i * W, j * H))
    return big.resize((out_w, out_h), Image.NEAREST, box=(xs, ys, xe, ye))


def sample_pane_bruteforce(tex, texinfo, uv, props, out_w, out_h):
    W, H = tex.size
    px = tex.load()
    out = Image.new("RGBA", (out_w, out_h))
    op = out.load()

    def idx(t, n, wrap):
        i = math.floor(t)
        return i % n if wrap == "REPEAT" else min(max(i, 0), n - 1)

    for y in range(out_h):
        v = uv["v0"] + props["uv_ty"] + (y + 0.5) / out_h * (uv["v1"] - uv["v0"])
        ty = idx(v * H, H, texinfo["wrap_t"])
        for x in range(out_w):
            u = uv["u0"] + props["uv_tx"] + (x + 0.5) / out_w * (uv["u1"] - uv["u0"])
            op[x, y] = px[idx(u * W, W, texinfo["wrap_s"]), ty]
    return out


class Layout:
    def __init__(self, spec, key):
        self.d = spec[key]
        self.w, self.h = self.d["layout_size"]
        self.tex = {}
        self.texinfo = {}
        for t in self.d["textures"]:
            im = Image.open(os.path.join(HERE, t["file"])).convert("RGBA")
            assert list(im.size) == t["size"], (t["file"], im.size)
            for s in im.size:
                assert s & (s - 1) == 0 and s <= 256, (t["file"], im.size)
            self.tex[t["name"]] = im
            self.texinfo[t["name"]] = t
        self.panes = sorted(self.d["panes"], key=lambda p: p["draw_order"])
        assert len(self.panes) <= 3 and len(self.tex) <= 3

    def render(self, f, brute=False):
        canvas = Image.new("RGBA", (self.w, self.h), (0, 0, 0, 255))
        for p in self.panes:
            pr = pane_props(self.d, p, f)
            x, y, w, h = p["rect"]
            sw, sh = round(w * pr["sx"]), round(h * pr["sy"])
            cx = x + w / 2 + pr["tx"]
            cy = y + h / 2 - pr["ty"]  # BRLYT y is up
            sampler = sample_pane_bruteforce if brute else sample_pane
            img = sampler(self.tex[p["texture"]], self.texinfo[p["texture"]], p["uv"], pr, sw, sh)
            if pr["alpha"] < 1.0:
                a = img.getchannel("A").point(lambda v: round(v * pr["alpha"]))
                img.putalpha(a)
            layer = Image.new("RGBA", canvas.size, (0, 0, 0, 0))
            layer.paste(img, (round(cx - sw / 2), round(cy - sh / 2)))
            canvas.alpha_composite(layer)
        return canvas.convert("RGB")


def to_p(frames):
    colours = sorted({c for fr in frames for _, c in fr.getcolors(1 << 16)})
    assert len(colours) <= 256, len(colours)
    lut = {c: i for i, c in enumerate(colours)}
    pal = [v for c in colours for v in c]
    out = []
    for fr in frames:
        p = Image.new("P", fr.size)
        p.putpalette(pal)
        p.putdata([lut[c] for c in fr.getdata()])
        out.append(p)
    return out


def save_gif(frames, path, scale):
    if scale != 1:
        frames = [fr.resize((fr.width * scale, fr.height * scale), Image.NEAREST) for fr in frames]
    pf = to_p(frames)
    pf[0].save(path, save_all=True, append_images=pf[1:], duration=GIF_MS, loop=0,
               optimize=False, disposal=1)


def loop_frames_for_gif(layout):
    n = layout.d["loop_frames"]
    step = 60 * GIF_MS / 1000.0
    count = round(n / step)
    return [layout.render(i * n / count) for i in range(count)]


def font():
    try:
        return ImageFont.load_default_imagefont()
    except AttributeError:
        return ImageFont.load_default()


def phone(banner0, icon0, path):
    W, G = 375, 16
    fnt = font()
    page_bg, ink = (232, 232, 232), (40, 40, 40)
    img = Image.new("RGB", (W, 760), page_bg)
    d = ImageDraw.Draw(img)
    y = G
    d.text((G, y), "d1  THE LOGO IN A LIVING WORLD", fill=ink, font=fnt)
    y += 14
    d.text((G, y), "icon 1x in a mock grid tile (generic frame)", fill=(90, 90, 90), font=fnt)
    y += 16
    tile_w, tile_h = 128 + 8, 96 + 8
    for i in range(2):
        tx = G + i * (tile_w + 12)
        d.rectangle([tx, y, tx + tile_w - 1, y + tile_h - 1], fill=(250, 250, 250), outline=(170, 170, 170))
        if i == 0:
            img.paste(icon0, (tx + 4, y + 4))
        else:
            d.rectangle([tx + 4, y + 4, tx + 4 + 127, y + 4 + 95], fill=(214, 214, 214))
    y += tile_h + 14
    d.text((G, y), "banner frame 0 at 1/2 (nearest, 2:1)", fill=(90, 90, 90), font=fnt)
    y += 14
    half = banner0.resize((304, 228), Image.NEAREST)
    img.paste(half, ((W - 304) // 2, y))
    y += 228 + 14
    d.text((G, y), "banner frame 0 at 1x, centre crop", fill=(90, 90, 90), font=fnt)
    y += 14
    cw = W - 2 * G
    crop = banner0.crop((304 - cw // 2, 150, 304 - cw // 2 + cw, 310))
    img.paste(crop, (G, y))
    y += crop.height + G
    img.crop((0, 0, W, y)).save(path)


def main():
    with open(os.path.join(HERE, "spec.json"), encoding="utf-8") as f:
        spec = json.load(f)
    results = {}
    for key, scale in (("banner", 2), ("icon", 4)):
        lay = Layout(spec, key)
        n = lay.d["loop_frames"]
        assert 120 <= n <= 480
        f0 = lay.render(0)
        fn = lay.render(n)
        seamless = list(f0.getdata()) == list(fn.getdata())
        assert seamless, key + ": frame N != frame 0"
        # sampler cross-check on a few fractional frames
        for t in (0, 37.3, n / 2, n - 1):
            assert list(lay.render(t).getdata()) == list(lay.render(t, brute=True).getdata()), (key, t)
        f0.save(os.path.join(HERE, "preview_%s_f0.png" % key))
        f0.resize((f0.width * scale, f0.height * scale), Image.NEAREST).save(
            os.path.join(HERE, "preview_%s_f0_%dx.png" % (key, scale)))
        frames = loop_frames_for_gif(lay)
        save_gif(frames, os.path.join(HERE, "preview_%s.gif" % key), 1)
        save_gif(frames, os.path.join(HERE, "preview_%s_%dx.gif" % (key, scale)), scale)
        results[key] = (f0, len(frames), seamless)
        print(key, "gif frames", len(frames), "seamless", seamless, "sampler check OK")
    phone(results["banner"][0], results["icon"][0], os.path.join(HERE, "preview_phone.png"))
    print("phone preview written")
    return 0


if __name__ == "__main__":
    sys.exit(main())
