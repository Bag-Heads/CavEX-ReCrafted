"""Render d2 previews from spec.json (Pillow only, nearest-neighbour, no smoothing).

Outputs: preview_banner.gif (1x), preview_banner_2x.gif, preview_icon.gif (1x),
preview_icon_4x.gif, frame0_banner.png, frame0_banner_2x.png, frame0_icon.png,
frame0_icon_4x.png, preview_phone.png. Also self-checks loop seamlessness and
the readable-frame share, and prints contrast ratios.
"""
import json
import os
from PIL import Image, ImageDraw

D = os.path.dirname(os.path.abspath(__file__))
PROPS = {"tx": 0, "ty": 1, "sx": 2, "sy": 3, "alpha": 4, "uv_tx": 5, "uv_ty": 6}


def ev(track, f):
    keys = track["keys"]
    if f <= keys[0]["frame"]:
        return keys[0]["value"]
    for a, b in zip(keys, keys[1:]):
        if a["frame"] <= f < b["frame"]:
            if track["interp"] == "step":
                return a["value"]
            t = (f - a["frame"]) / (b["frame"] - a["frame"])
            return a["value"] + (b["value"] - a["value"]) * t
    return keys[-1]["value"]


def pane_state(lay, pane, f):
    st = {"tx": pane["translate"][0], "ty": pane["translate"][1],
          "sx": pane["scale"][0], "sy": pane["scale"][1], "alpha": pane["alpha"],
          "uv_tx": 0.0, "uv_ty": 0.0}
    for prop, tr in lay.get("tracks", {}).get(pane["name"], {}).items():
        st[prop] = ev(tr, f)
    return st


def render(lay, f, tex_cache):
    W, H = lay["layout_size"]
    out = Image.new("RGBA", (W, H), (0, 0, 0, 255))
    for pane in sorted(lay["panes"], key=lambda p: p["draw_order"]):
        st = pane_state(lay, pane, f)
        if st["alpha"] <= 0:
            continue
        tex = tex_cache.setdefault(pane["texture"], Image.open(os.path.join(D, pane["texture"])).convert("RGBA"))
        tw, th = tex.size
        u0, v0, u1, v1 = pane["texcoords"]
        u0 += st["uv_tx"]; u1 += st["uv_tx"]; v0 += st["uv_ty"]; v1 += st["uv_ty"]
        src = tex.crop((round(u0 * tw), round(v0 * th), round(u1 * tw), round(v1 * th)))
        w = round(pane["size"][0] * st["sx"]); h = round(pane["size"][1] * st["sy"])
        if w <= 0 or h <= 0:
            continue
        img = src.resize((w, h), Image.NEAREST)
        if st["alpha"] < 255:
            a = img.getchannel("A").point(lambda v, k=st["alpha"]: round(v * k / 255))
            img.putalpha(a)
        cx = W / 2 + st["tx"]; cy = H / 2 - st["ty"]
        layer = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        layer.paste(img, (round(cx - w / 2), round(cy - h / 2)))
        out = Image.alpha_composite(out, layer)
    return out.convert("RGB")


def to_p(im):
    cols = im.getcolors(256)
    if cols is not None:  # exact palette, no quantisation error
        pal = [c for _, c in cols]
        p = Image.new("P", im.size)
        p.putpalette([v for c in pal for v in c] + [0] * (768 - 3 * len(pal)))
        lut = {c: i for i, c in enumerate(pal)}
        p.putdata([lut[c] for c in im.get_flattened_data()])
        return p
    return im.quantize(256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)


def save_gif(frames60, path, scale):
    # GIF delays are 10 ms units; sample the 60 fps loop at 50 fps (20 ms) for honest timing
    loop = len(frames60)
    n = loop * 50 // 60
    out = []
    for i in range(n):
        fr = frames60[min(loop - 1, round(i * 60 / 50))]
        if scale != 1:
            fr = fr.resize((fr.width * scale, fr.height * scale), Image.NEAREST)
        out.append(to_p(fr))
    out[0].save(path, save_all=True, append_images=out[1:], duration=20, loop=0, disposal=1, optimize=False)


def lum(c):
    def ch(v):
        v /= 255
        return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4
    r, g, b = (ch(x) for x in c[:3])
    return 0.2126 * r + 0.7152 * g + 0.0722 * b


def ratio(a, b):
    la, lb = sorted((lum(a), lum(b)), reverse=True)
    return (la + 0.05) / (lb + 0.05)


def main():
    spec = json.load(open(os.path.join(D, "spec.json")))
    cache = {}
    res = {}
    for key in ("banner", "icon"):
        lay = spec[key]
        N = lay["loop_frames"]
        frames = [render(lay, f, cache) for f in range(N + 1)]
        assert frames[0].tobytes() == frames[N].tobytes(), key + " loop not seamless"
        frames = frames[:N]
        same = sum(1 for fr in frames if fr.tobytes() == frames[0].tobytes())
        print(f"{key}: loop {N} frames seamless; frames identical to rest frame 0: {same}/{N} = {same / N:.1%}")
        res[key] = frames
    b, i = res["banner"], res["icon"]
    save_gif(b, os.path.join(D, "preview_banner.gif"), 1)
    save_gif(b, os.path.join(D, "preview_banner_2x.gif"), 2)
    save_gif(i, os.path.join(D, "preview_icon.gif"), 1)
    save_gif(i, os.path.join(D, "preview_icon_4x.gif"), 4)
    b[0].save(os.path.join(D, "frame0_banner.png"))
    b[0].resize((1216, 912), Image.NEAREST).save(os.path.join(D, "frame0_banner_2x.png"))
    i[0].save(os.path.join(D, "frame0_icon.png"))
    i[0].resize((512, 384), Image.NEAREST).save(os.path.join(D, "frame0_icon_4x.png"))
    # key-moment strip (banner, 1/2 nearest) for reviewers
    picks = [0, 306, 320, 330, 337, 339, 343]
    strip = Image.new("RGB", (304 * len(picks), 228 + 14), (40, 40, 40))
    dr = ImageDraw.Draw(strip)
    for k, f in enumerate(picks):
        strip.paste(b[f].resize((304, 228), Image.NEAREST), (304 * k, 14))
        dr.text((304 * k + 4, 1), f"f{f}", fill=(255, 255, 255))
    strip.save(os.path.join(D, "keyframes_strip.png"))

    # phone mock, 375 px wide
    ph = Image.new("RGB", (375, 580), (232, 232, 232))
    dr = ImageDraw.Draw(ph)
    dr.text((12, 10), "Wii Menu grid tile (icon 1x)", fill=(40, 40, 40))
    for col in range(2):  # neighbour tiles for scale
        x0 = 12 + col * 176
        dr.rounded_rectangle((x0, 28, x0 + 140, 136), radius=12, fill=(250, 250, 250), outline=(150, 190, 220), width=3)
        if col == 0:
            ph.paste(i[0], (x0 + 6, 34))
        else:
            dr.text((x0 + 40, 76), "(other channel)", fill=(170, 170, 170))
    dr.text((12, 150), "Channel banner frame 0 (1/2 size, nearest; real = 608x456)", fill=(40, 40, 40))
    ph.paste(b[0].resize((304, 228), Image.NEAREST), (35, 168))
    dr.text((12, 404), "Loop: hold 5 s -> fade -> tablet pops up ->", fill=(40, 40, 40))
    dr.text((12, 418), "CAVEX drops onto it with a thud -> hold", fill=(40, 40, 40))
    ph.paste(b[330].resize((152, 114), Image.NEAREST), (12, 436))
    ph.paste(b[339].resize((152, 114), Image.NEAREST), (211, 436))
    dr.text((12, 556), "f330 tablet in (1/4)", fill=(40, 40, 40)); dr.text((211, 556), "f339 impact (1/4)", fill=(40, 40, 40))
    ph.save(os.path.join(D, "preview_phone.png"))

    # contrast (WCAG relative luminance) on the snapped texture colours
    bg = Image.open(os.path.join(D, "tex_banner_bg.png")).convert("RGB").getpixel((0, 0))
    word = Image.open(os.path.join(D, "tex_banner_word.png")).convert("RGBA")
    tabl = Image.open(os.path.join(D, "tex_banner_tablet.png")).convert("RGBA")
    icon = Image.open(os.path.join(D, "tex_icon_word.png")).convert("RGBA")

    def top(im, n):
        cs = sorted((c for c in im.getcolors(100000) if c[1][3] == 255), reverse=True)
        return [(cnt, c[:3]) for cnt, c in cs[:n]]
    print("bg", bg)
    for name, im in (("wordmark", word), ("tablet", tabl), ("icon", icon)):
        for cnt, c in top(im, 6):
            print(f"  {name} colour {c} x{cnt}: vs bg {ratio(c, bg):.2f}:1, lum {lum(c):.4f}")


if __name__ == "__main__":
    main()
