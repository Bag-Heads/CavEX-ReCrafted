"""Write spec.json for d2 "THE LOGO BUILDS ITSELF".

Coordinates follow BRLYT: pane translate is relative to the layout centre, +x right,
+y UP, pane origin = pane centre. Animated values are ABSOLUTE pane values (as RLPA/RLVC
tracks are). Motion tracks use "step" with one key per moving frame so every frame lands
on a whole pixel (crisp); alpha tracks are "linear". Scale stays 1.0 (the integer
magnification is baked into pane size vs. texcoords: 3x wordmark, 2x tablet, 1x icon).
"""
import json

OUT = str(__import__("pathlib").Path(__file__).resolve().parent / "spec.json")
LOOP = 360  # 6.0 s at 60 fps


def step_track(rest_ty, offsets):
    """offsets: {frame: down_px}; returns step keys of absolute ty (y-up)."""
    keys = [{"frame": f, "value": rest_ty - d} for f, d in sorted(offsets.items())]
    keys.append({"frame": LOOP, "value": keys[0]["value"]})
    return keys


def uv(off, size, tex):
    (ox, oy), (w, h), (tw, th) = off, size, tex
    return [ox / tw, oy / th, (ox + w) / tw, (oy + h) / th]


# ---------------- banner ----------------
W_REST, T_REST = 33, -72  # wordmark 480x138 at y 126..264, tablet 296x60 at y 270..330

# wordmark: hidden by fade 300..312, appears off-screen top at 326, falls with
# gravity (ease-in) for 11 frames, thuds at 337 (+4 px squash-by-translate), rests by 343
word = {0: 0, 326: -270}
for k in range(1, 12):
    word[326 + k] = round(-270 + 270 * (k / 11) ** 2)
word.update({338: 2, 339: 4, 340: 2, 341: 0, 342: -1, 343: 0})

# tablet: pops up from 18 px below at 318 (fade-in 318..322), overshoots 4 px, settles
# at 325, then takes the same thud when the wordmark lands on it
tab = {0: 0, 318: 18, 319: 12, 320: 6, 321: 1, 322: -3, 323: -4, 324: -2, 325: 0,
       338: 2, 339: 4, 340: 2, 341: 0, 342: -1, 343: 0}

banner = {
    "layout_size": [608, 456],
    "safe_area": {"margin_px": 60, "rect_xywh": [60, 60, 488, 336]},
    "loop_frames": LOOP,
    "fps": 60,
    "textures": {
        "tex_banner_bg.png": {"size": [8, 8], "format": "RGB5A3", "filter": "nearest", "wrap": "clamp"},
        "tex_banner_word.png": {"size": [256, 64], "format": "RGB5A3", "filter": "nearest", "wrap": "clamp"},
        "tex_banner_tablet.png": {"size": [256, 32], "format": "RGB5A3", "filter": "nearest", "wrap": "clamp"},
    },
    "panes": [
        {"name": "P_bg", "texture": "tex_banner_bg.png", "draw_order": 0,
         "translate": [0, 0], "size": [608, 456], "scale": [1, 1], "alpha": 255,
         "texcoords": [0.0, 0.0, 1.0, 1.0]},
        {"name": "P_tablet", "texture": "tex_banner_tablet.png", "draw_order": 1,
         "translate": [0, T_REST], "size": [296, 60], "scale": [1, 1], "alpha": 255,
         "texcoords": uv((54, 1), (148, 30), (256, 32)), "texel_scale": 2},
        {"name": "P_word", "texture": "tex_banner_word.png", "draw_order": 2,
         "translate": [0, W_REST], "size": [480, 138], "scale": [1, 1], "alpha": 255,
         "texcoords": uv((48, 9), (160, 46), (256, 64)), "texel_scale": 3},
    ],
    "tracks": {
        "P_word": {
            "ty": {"interp": "step", "keys": step_track(W_REST, word)},
            "alpha": {"interp": "linear", "keys": [
                {"frame": 0, "value": 255}, {"frame": 300, "value": 255},
                {"frame": 312, "value": 0}, {"frame": 325, "value": 0},
                {"frame": 326, "value": 255}, {"frame": LOOP, "value": 255}]},
        },
        "P_tablet": {
            "ty": {"interp": "step", "keys": step_track(T_REST, tab)},
            "alpha": {"interp": "linear", "keys": [
                {"frame": 0, "value": 255}, {"frame": 300, "value": 255},
                {"frame": 312, "value": 0}, {"frame": 318, "value": 0},
                {"frame": 322, "value": 255}, {"frame": LOOP, "value": 255}]},
        },
    },
    "readable_frames": "0-299 and 343-359 at rest (317/360 = 88%)",
}

# ---------------- icon ----------------
# one subtle 3 px hop + 1 px landing per 6 s loop; nothing else moves
hop = {0: 0, 330: 1, 331: 2, 332: 3, 333: 3, 334: 2, 335: 0, 336: -1, 337: 0}
icon_word = {f: -v for f, v in hop.items()}  # up = negative down-offset
icon = {
    "layout_size": [128, 96],
    "loop_frames": LOOP,
    "fps": 60,
    "textures": {
        "tex_icon_bg.png": {"size": [8, 8], "format": "RGB5A3", "filter": "nearest", "wrap": "clamp"},
        "tex_icon_word.png": {"size": [128, 64], "format": "RGB5A3", "filter": "nearest", "wrap": "clamp"},
    },
    "panes": [
        {"name": "P_bg", "texture": "tex_icon_bg.png", "draw_order": 0,
         "translate": [0, 0], "size": [128, 96], "scale": [1, 1], "alpha": 255,
         "texcoords": [0.0, 0.0, 1.0, 1.0]},
        {"name": "P_word", "texture": "tex_icon_word.png", "draw_order": 1,
         "translate": [0, 0], "size": [128, 64], "scale": [1, 1], "alpha": 255,
         "texcoords": [0.0, 0.0, 1.0, 1.0], "texel_scale": 1},
    ],
    "tracks": {
        "P_word": {"ty": {"interp": "step", "keys": step_track(0, icon_word)}},
    },
    "readable_frames": "all 360 (hop is 3 px)",
}

spec = {
    "concept": "d2 THE LOGO BUILDS ITSELF",
    "conventions": {
        "coords": "BRLYT: translate relative to layout centre, +x right, +y up; pane origin centre",
        "track_values": "absolute pane values; frame N == frame 0 (seamless)",
        "interp": "step = hold value until next key; linear = straight line between keys",
        "properties_used": ["ty", "alpha"],
        "properties_unused_constant": {"tx": 0, "sx": 1, "sy": 1, "uv_tx": 0, "uv_ty": 0},
        "material": "1 texmap, GX_NEAR min/mag, clamp; alpha via pane alpha; white vertex colours",
    },
    "banner": banner,
    "icon": icon,
}

with open(OUT, "w") as f:
    json.dump(spec, f, indent=1)
print("wrote", OUT)
