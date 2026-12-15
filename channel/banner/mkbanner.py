#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the Wii Menu banner (content 0, "opening.bnr") for the CavEX: ReCrafted channel.

Brick-risk part of the channel: the Wii Menu parses this file on every boot, so the
layouts are small and every structure is written by hand, field by field, from the
format notes below. No LZ77, lower-case names only, no fonts, no text panes, no TEV
stages. The output is deterministic: the same inputs give the same bytes (no time
stamps, no dict-order or locale effects).

Two modes:
  static (default)  one picture pane per layout from icon.png, 60-frame constant animation
                    (byte-identical to the first build, sha256 54fb34e1...6bee)
  --spec spec.json  a designer spec (d1 list style or d2 dict style): up to 12 picture panes
                    and 10 RGB5A3 textures per layout (CLAMP/REPEAT/MIRROR wrap), draw order,
                    and a looping BRLAN built from the keyframe tracks:
                      tx/ty/sx/sy -> RLPA 0/1/6/7 (pane), alpha -> RLVC 0x10 (pane alpha),
                      uv_tx/uv_ty -> RLTS 0/1 (texture SRT 0 of the pane's material).
                    Step and linear tracks become Hermite keys that hit the spec value at
                    every integer frame; frame N must equal frame 0 (uv may shift by a whole
                    number on a REPEAT axis). Optional per layout: "filter": "linear" (default,
                    the bytes written before the option existed) or "nearest" (hard texel
                    edges when magnified; see FILTERS below).

Layout of the output (NAND content 0):

    0x000  0x40 zero bytes ("build tag" slot; Nintendo fills it, we leave it zero)
    0x040  0x40 zero bytes (start of the 0x600-byte hashed IMET block)
    0x080  "IMET", u32 0x600, u32 3, u32 sizes[3] (icon, banner, sound), u32 0
    0x09C  10 x 0x54 UTF-16BE names ("CavEX: ReCrafted")
    0x3E4  zero padding
    0x630  MD5 of [0x40, 0x640) computed with this field zeroed
    0x640  U8 archive: meta/banner.bin, meta/icon.bin, meta/sound.bin

  Sources: WiiBrew Opening.bnr ("IMET offset 0x80 for NAND titles, 0x40 for disc"),
  libWiiPy 71ad5b90c archive/u8.py (IMETHeader.dump hashes the 0x600-byte block that
  starts 0x40 before the IMET magic; U8Archive.load expects U8 at 0x640 when IMET is
  at 0x80). The design table (IMET at 0x40, U8 at 0x640) is self-inconsistent: a
  0x5C0-byte IMET at 0x40 ends at 0x600. See README "[UNVERIFIED]" list.

Each meta/*.bin is IMD5 ("IMD5", u32 payload size, 8 zero bytes, MD5(payload)) + payload.
icon.bin / banner.bin payload: U8 with arc/anim/<n>.brlan, arc/blyt/<n>.brlyt,
arc/timg/<tex>.tpl. sound.bin payload: BNS, 1 s of DSP-ADPCM silence (stereo, 32 kHz), or with
the optional top-level spec key "sound": {"wav": "<path>"} that 16-bit PCM mono 16/32/44.1 kHz WAV
(at most 20 s, sound.bin < 160,000 B unless --sound-cap is explicit) as mono DSP-ADPCM. Without the key the bytes are unchanged.
An optional "loop_start": <samples> in that object makes the BNS loop (flag 1) back to that sample after the
end; loop_start and the WAV's sample count must be multiples of 14 (whole DSP frames). Without "loop_start"
the bytes are those of the plain {"wav"} spec (no loop).

Usage:
    python mkbanner.py --icon ../../icon.png -o ../build/opening.bnr
    python mkbanner.py --spec <design>/spec.json -o ../build/opening.bnr
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import struct
import sys
import zlib

CHANNEL_NAME = "CavEX: ReCrafted"
BACKGROUND_RGB = (0x1E, 0x2A, 0x38)  # dark slate, opaque

ICON_LAYOUT = (128.0, 96.0)
ICON_TEXTURE = (128, 96)
BANNER_LAYOUT = (608.0, 456.0)
BANNER_TEXTURE = (256, 192)

ANIM_FRAMES = 60

IMET_LEAD = 0x40          # zero "build tag" slot before the hashed block
IMET_BLOCK = 0x600        # hashed block: 0x40 zero + 0x5C0 IMET header
IMET_MAGIC_OFF = 0x80
IMET_MD5_OFF = 0x630
IMET_U8_OFF = 0x640

TPL_FMT_RGB5A3 = 5


# ---------------------------------------------------------------------------
# small helpers
# ---------------------------------------------------------------------------

def align(value: int, to: int) -> int:
    return (value + to - 1) // to * to


def pad_to(data: bytes, to: int) -> bytes:
    return data + b"\0" * (align(len(data), to) - len(data))


def fixed_name(name: str, size: int) -> bytes:
    raw = name.encode("ascii")
    if len(raw) >= size:  # keep at least one NUL terminator
        raise ValueError(f"name {name!r} does not fit in {size} bytes with a NUL")
    return raw + b"\0" * (size - len(raw))


# ---------------------------------------------------------------------------
# PNG decode (8-bit RGB/RGBA, non-interlaced) - stdlib only, so no Pillow
# version can change the output bytes.
# ---------------------------------------------------------------------------

def read_png_rgba(path: str) -> tuple[int, int, list[tuple[int, int, int, int]]]:
    with open(path, "rb") as fh:
        data = fh.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG")
    pos = 8
    ihdr = None
    idat = bytearray()
    while pos + 12 <= len(data):
        (length,) = struct.unpack(">I", data[pos:pos + 4])
        ctype = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + length]
        if len(body) != length:
            raise ValueError(f"{path}: truncated chunk {ctype!r}")
        if zlib.crc32(ctype + body) & 0xFFFFFFFF != struct.unpack(">I", data[pos + 8 + length:pos + 12 + length])[0]:
            raise ValueError(f"{path}: CRC error in chunk {ctype!r}")
        if ctype == b"IHDR":
            ihdr = struct.unpack(">IIBBBBB", body)
        elif ctype == b"IDAT":
            idat += body
        elif ctype == b"IEND":
            break
        pos += 12 + length
    if ihdr is None:
        raise ValueError(f"{path}: no IHDR")
    width, height, depth, colour, comp, filt, interlace = ihdr
    if depth != 8 or colour not in (2, 6) or comp != 0 or filt != 0 or interlace != 0:
        raise ValueError(f"{path}: only 8-bit non-interlaced RGB/RGBA PNG is supported")
    bpp = 4 if colour == 6 else 3
    raw = zlib.decompress(bytes(idat))
    stride = width * bpp
    if len(raw) != height * (stride + 1):
        raise ValueError(f"{path}: unexpected image data length")
    out = bytearray()
    prev = bytearray(stride)
    for y in range(height):
        ftype = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if ftype == 0:
                pred = 0
            elif ftype == 1:
                pred = a
            elif ftype == 2:
                pred = b
            elif ftype == 3:
                pred = (a + b) // 2
            elif ftype == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
            else:
                raise ValueError(f"{path}: bad PNG filter {ftype}")
            line[i] = (line[i] + pred) & 0xFF
        out += line
        prev = line
    pixels = []
    for i in range(0, len(out), bpp):
        if bpp == 4:
            pixels.append((out[i], out[i + 1], out[i + 2], out[i + 3]))
        else:
            pixels.append((out[i], out[i + 1], out[i + 2], 255))
    return width, height, pixels


def compose_art(src: tuple[int, int, list], tex_w: int, tex_h: int) -> list[tuple[int, int, int, int]]:
    """Opaque texture: background colour + the logo, integer nearest-neighbour scaled
    as large as fits, centred. Integer maths only (deterministic)."""
    sw, sh, spx = src
    scale = max(1, min(tex_w // sw, tex_h // sh))
    dw, dh = sw * scale, sh * scale
    if dw > tex_w or dh > tex_h:
        raise ValueError("art does not fit the texture")
    ox, oy = (tex_w - dw) // 2, (tex_h - dh) // 2
    br, bg, bb = BACKGROUND_RGB
    out = []
    for y in range(tex_h):
        for x in range(tex_w):
            r, g, b = br, bg, bb
            if ox <= x < ox + dw and oy <= y < oy + dh:
                sr, sg, sb, sa = spx[((y - oy) // scale) * sw + (x - ox) // scale]
                r = (sr * sa + br * (255 - sa) + 127) // 255
                g = (sg * sa + bg * (255 - sa) + 127) // 255
                b = (sb * sa + bb * (255 - sa) + 127) // 255
            out.append((r, g, b, 255))
    return out


# ---------------------------------------------------------------------------
# TPL (one RGB5A3 image)
# ---------------------------------------------------------------------------

WRAP = {"CLAMP": 0, "REPEAT": 1, "MIRROR": 2}
# Texture limits (our own conservative caps): up to 512 wide (a width over 256 must be a
# power of two, i.e. 512), height <= 256.
MAX_TEX_W = 512
MAX_TEX_H = 256
# Whole content 0 (opening.bnr) cap: our own conservative limit, 450,000 bytes.
MAX_OPENING_BNR = 450_000
# Longest loop: the 360-degree panorama turns once per 64 s = 3840 frames at 60 fps
# (BRLAN frame count is a u16).
MAX_LOOP_FRAMES = 3840
# Picture panes and textures per layout: our own conservative caps. The layout's texture and
# material lists are counted lists, so the earlier 3/3 was our own number, not a format limit.
# More than 3 of either has NOT been shown by a Wii Menu by us yet (unverified until that check).
MAX_PANES = 12
MAX_TEXTURES = 10


# Texture filter per layout. "linear" is what every file before this option had. "nearest" sets
# the MAG filter only (our panes are only ever magnified): TPL header min = mag = 0 (GX_NEAR) and
# bit 2 of the material's wrapT byte = 1. The min-filter bits in the wrapS byte stay 0: their
# encoding is unconfirmed, so they are deliberately not written. See README [UNVERIFIED] 7.
#   name -> (TPL header min/mag filter, mag filter bit in the material tex map)
FILTERS = {"linear": (1, 0), "nearest": (0, 1)}


def is_pot(v: int) -> bool:
    return v > 0 and v & (v - 1) == 0


def rgb5a3(r: int, g: int, b: int, a: int) -> int:
    if a >= 0xE0:  # opaque form: 1 RRRRR GGGGG BBBBB
        return 0x8000 | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3)
    # translucent form: 0 AAA RRRR GGGG BBBB
    return ((a >> 5) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4)


def make_tpl(width: int, height: int, pixels: list, wrap_s: int = 0, wrap_t: int = 0,
             filt: str = "linear") -> bytes:
    if width % 4 or height % 4 or not 4 <= width <= MAX_TEX_W or not 4 <= height <= MAX_TEX_H:
        raise ValueError(f"texture {width}x{height}: RGB5A3 needs 4x4 blocks, width <= {MAX_TEX_W}, "
                         f"height <= {MAX_TEX_H}")
    if width > 256 and not is_pot(width):
        raise ValueError(f"texture {width}x{height}: a width over 256 must be a power of two")
    if (wrap_s and not is_pot(width)) or (wrap_t and not is_pot(height)):
        raise ValueError(f"texture {width}x{height}: REPEAT/MIRROR wrap needs a power-of-two side")
    if len(pixels) != width * height:
        raise ValueError("pixel count does not match the texture size")
    data = bytearray()
    for by in range(0, height, 4):          # 4x4 blocks, row-major block order
        for bx in range(0, width, 4):
            for y in range(by, by + 4):     # pixels row-major inside a block
                for x in range(bx, bx + 4):
                    data += struct.pack(">H", rgb5a3(*pixels[y * width + x]))
    header = struct.pack(">III", 0x0020AF30, 1, 0x0C)
    table = struct.pack(">II", 0x14, 0)                      # image header @0x14, no palette
    data_off = 0x40                                          # 0x14 + 0x24 = 0x38 -> 0x40 (32-aligned)
    image_hdr = struct.pack(
        ">HHIIIIIIfBBBB",
        height, width, TPL_FMT_RGB5A3, data_off,
        wrap_s, wrap_t,  # 0 GX_CLAMP, 1 GX_REPEAT, 2 GX_MIRROR
        FILTERS[filt][0], FILTERS[filt][0],   # min, mag filter: 1 GX_LINEAR (default), 0 GX_NEAR
        0.0,             # LOD bias
        0, 0, 0, 0,      # edge LOD, min LOD, max LOD, unpacked
    )
    head = header + table + image_hdr
    assert len(head) == 0x38
    return head + b"\0" * (data_off - len(head)) + bytes(data)


# ---------------------------------------------------------------------------
# Layout model shared by the static mode and the --spec mode
#
#   layout = {
#     "kind": "icon" | "banner", "size": (w, h), "frames": int,
#     "filter": "linear" | "nearest"   (optional, default "linear"),
#     "textures": [{"tpl": "x.tpl", "w", "h", "pixels", "wrap_s", "wrap_t"}],
#     "panes": [{"name", "material", "tex", "translate": (x, y), "size": (w, h),
#                "scale": (sx, sy), "alpha": 0-255, "uv": (u0, v0, u1, v1)}]   # draw order
#     "tracks": [{"pane", "prop", "interp": "linear" | "step", "keys": [(frame, value)]}],
#   }
# ---------------------------------------------------------------------------

# property -> (BRLAN tag, target id). Pane tags target the pane, RLTS targets the pane's material.
#   RLPA: 0 trans X, 1 trans Y, 6 scale X, 7 scale Y      (mkwiiki BRLAN Targets)
#   RLVC: 0x10 pane alpha                                 (mkwiiki BRLAN Targets; d2 notes)
#   RLTS: 0 translate S, 1 translate T of tex SRT 0       (mkwiiki; wii-banner-player Material.cpp)
PROPS = {"tx": (b"RLPA", 0), "ty": (b"RLPA", 1), "sx": (b"RLPA", 6), "sy": (b"RLPA", 7),
         "alpha": (b"RLVC", 0x10), "uv_tx": (b"RLTS", 0), "uv_ty": (b"RLTS", 1)}
PANE_TAG_ORDER = (b"RLPA", b"RLVC")


# ---------------------------------------------------------------------------
# BRLYT (nw4r lyt, version 8): lyt1 txl1 mat1 pan1 pas1 pic1.. pae1 grp1
# ---------------------------------------------------------------------------

def _section(magic: bytes, body: bytes) -> bytes:
    body = pad_to(body, 4)
    return magic + struct.pack(">I", 8 + len(body)) + body


def _pane_fields(name: str, translate: tuple, size: tuple, scale: tuple = (1.0, 1.0), alpha: int = 255) -> bytes:
    # flag (bit0 visible), origin 4 (centre), alpha, pad, name[16], user[8],
    # translate xyz, rotate xyz, scale xy, size wh
    if not 0 <= alpha <= 255:
        raise ValueError(f"pane {name}: alpha {alpha}")
    return (struct.pack(">BBBB", 0x01, 4, alpha, 0) + fixed_name(name, 16) + b"\0" * 8
            + struct.pack(">3f3f2f2f", float(translate[0]), float(translate[1]), 0.0, 0.0, 0.0, 0.0,
                          float(scale[0]), float(scale[1]), float(size[0]), float(size[1])))


def _material(name: str, tex_index: int, wrap_s: int, wrap_t: int, mag: int = 0) -> bytes:
    # One texture map, one texture SRT (animated by RLTS), one coord gen; no TEV stages.
    # Tex map bytes: wrapS | minFilter << 2, wrapT | magFilter << 2. By default the filter bits
    # stay 0 (linear). mag = 1 (filter "nearest") sets bit 2 of the wrapT byte only; the
    # min-filter bits are never written. See FILTERS and README [UNVERIFIED] 7.
    flags = (1 << 0) | (1 << 4) | (1 << 8)
    return (
        fixed_name(name, 20)
        + struct.pack(">4h", 0, 0, 0, 0)            # TEV colour reg 0 ("black" colour)
        + struct.pack(">4h", 255, 255, 255, 255)    # TEV colour reg 1 ("white" colour)
        + struct.pack(">4h", 255, 255, 255, 255)    # TEV colour reg 2
        + bytes([255] * 16)                         # 4 konst colours
        + struct.pack(">I", flags)
        + struct.pack(">HBB", tex_index, wrap_s, wrap_t | (mag << 2))
        + struct.pack(">5f", 0.0, 0.0, 0.0, 1.0, 1.0)   # tex SRT: translate, rotate, scale
        + bytes([1, 4, 30, 0])                      # coord gen: MTX2x4, TEX0, TEXMTX0
    )


def make_brlyt(layout: dict) -> bytes:
    lw, lh = layout["size"]
    textures, panes = layout["textures"], layout["panes"]
    sections = [_section(b"lyt1", struct.pack(">B3x2f", 1, float(lw), float(lh)))]
    # txl1: u16 count, u16 pad, entries {u32 name offset (from entry table start), u8 type, 3 pad}, names
    entries, names = b"", b""
    for t in textures:
        entries += struct.pack(">IB3x", 8 * len(textures) + len(names), 0)
        names += fixed_name(t["tpl"], len(t["tpl"]) + 1)
    sections.append(_section(b"txl1", struct.pack(">HH", len(textures), 0) + entries + names))
    # mat1: u16 count, u16 pad, u32 offsets[] (from mat1 section start), one material per pane
    mag = FILTERS[layout.get("filter", "linear")][1]
    mats = [_material(p["material"], p["tex"], textures[p["tex"]]["wrap_s"], textures[p["tex"]]["wrap_t"], mag)
            for p in panes]
    table_end = 0x0C + 4 * len(mats)
    offs, pos = b"", table_end
    for m in mats:
        offs += struct.pack(">I", pos)
        pos += len(m)
    sections.append(_section(b"mat1", struct.pack(">HH", len(mats), 0) + offs + b"".join(mats)))
    sections.append(_section(b"pan1", _pane_fields("RootPane", (0, 0), (lw, lh))))
    sections.append(_section(b"pas1", b""))
    for i, p in enumerate(panes):
        u0, v0, u1, v1 = p["uv"]
        pic = (_pane_fields(p["name"], p["translate"], p["size"], p["scale"], p["alpha"])
               + b"\xFF" * 16                              # vertex colours TL TR BL BR
               + struct.pack(">HBB", i, 1, 0)              # material i, 1 tex coord set
               + struct.pack(">8f", u0, v0, u1, v0, u0, v1, u1, v1))  # TL TR BL BR (s,t)
        sections.append(_section(b"pic1", pic))
    sections.append(_section(b"pae1", b""))
    sections.append(_section(b"grp1", fixed_name("RootGroup", 16) + struct.pack(">HH", 0, 0)))
    body = b"".join(sections)
    return b"RLYT" + struct.pack(">HHIHH", 0xFEFF, 0x0008, 0x10 + len(body), 0x10, len(sections)) + body


# ---------------------------------------------------------------------------
# Keyframes: spec tracks -> Hermite keys that hit the spec value at EVERY integer frame
# ---------------------------------------------------------------------------

def sample_track(keys: list, interp: str, frames: int) -> list[float]:
    """Value at frames 0..frames (inclusive) with the spec's step/linear semantics."""
    ks = sorted(keys, key=lambda k: k[0])
    if not ks or ks[0][0] != 0 or ks[-1][0] != frames:
        raise ValueError(f"track keys must start at frame 0 and end at frame {frames}")
    if any(not float(f).is_integer() for f, _ in ks):
        raise ValueError("track key frames must be whole frames")
    out = []
    for f in range(frames + 1):
        i = max(j for j, k in enumerate(ks) if k[0] <= f)
        f0, v0 = ks[i]
        if interp == "step" or f == f0 or i == len(ks) - 1:
            # for step and at a key: the LAST key at that frame wins (a jump)
            out.append(float(v0))
        elif interp == "linear":
            f1, v1 = ks[i + 1]
            out.append(float(v0) + (float(v1) - float(v0)) * (f - f0) / (f1 - f0))
        else:
            raise ValueError(f"unknown interp {interp!r}")
    return out


def hermite_keys(values: list[float]) -> list[tuple[float, float, float]]:
    """(frame, value, slope) keys whose Hermite curve equals `values` at every integer frame and
    is a straight line wherever the spec is. Keys are placed at slope changes and next to them;
    a long run between two keys always has both keys' slopes equal to the run's slope.
    The loop may shift by a whole number (uv scroll with REPEAT): the slope is taken modulo it."""
    n = len(values) - 1
    shift = values[n] - values[0]

    def v(f: int) -> float:
        if f < 0:
            return values[f + n] - shift
        if f > n:
            return values[f - n] + shift
        return values[f]

    eps = 1e-9
    d_in = [v(f) - v(f - 1) for f in range(n + 1)]
    d_out = [v(f + 1) - v(f) for f in range(n + 1)]
    corners = {f for f in range(n + 1) if abs(d_in[f] - d_out[f]) > eps}
    frames = {0, n}
    for c in corners:
        frames.update(x for x in (c - 1, c, c + 1) if 0 <= x <= n)
    keys = []
    for f in sorted(frames):
        if f not in corners:
            slope = d_out[f]
        elif d_in[f] * d_out[f] <= 0:
            slope = 0.0           # turning point or flat side: no overshoot
        else:                     # monotone (Fritsch-Carlson style): never steeper than either side
            slope = math.copysign(min(abs(d_in[f]), abs(d_out[f])), d_out[f])
        keys.append((float(f), values[f], 0.0 if abs(slope) < eps else slope))
    return keys


# ---------------------------------------------------------------------------
# BRLAN (version 8): one pai1, looping, contents for panes (RLPA/RLVC) and materials (RLTS)
# ---------------------------------------------------------------------------

def _anim_content(name: str, ctype: int, tags: list[tuple[bytes, list[tuple[int, list]]]]) -> bytes:
    """tags: [(tag, [(target id, [(frame, value, slope)])])]"""
    infos = []
    for tag, targets in tags:
        heads = 8 + 4 * len(targets)
        blobs, offs = [], []
        pos = heads
        for tgt, keys in targets:
            blob = struct.pack(">BBBBHHI", 0, tgt, 2, 0, len(keys), 0, 0x0C)  # hermite keys
            blob += b"".join(struct.pack(">3f", *k) for k in keys)
            offs.append(pos)
            blobs.append(blob)
            pos += len(blob)
        infos.append(tag + struct.pack(">B3x", len(targets)) + b"".join(struct.pack(">I", o) for o in offs)
                     + b"".join(blobs))
    head = fixed_name(name, 20) + struct.pack(">BBH", len(infos), ctype, 0)
    pos = len(head) + 4 * len(infos)
    offs = b""
    for info in infos:
        offs += struct.pack(">I", pos)
        pos += len(info)
    return head + offs + b"".join(infos)


def make_brlan(layout: dict) -> bytes:
    frames = layout["frames"]
    if not 1 <= frames <= MAX_LOOP_FRAMES:
        raise ValueError(f"loop length {frames} (1..{MAX_LOOP_FRAMES})")
    order = ["RootPane"] + [p["name"] for p in layout["panes"]]
    material_of = {p["name"]: p["material"] for p in layout["panes"]}
    by_pane: dict[str, dict[bytes, list]] = {}
    for tr in layout["tracks"]:
        tag, tgt = PROPS[tr["prop"]]
        keys = hermite_keys(sample_track(tr["keys"], tr["interp"], frames))
        by_pane.setdefault(tr["pane"], {}).setdefault(tag, []).append((tgt, keys))
    contents = []
    for pane in order:
        tags = by_pane.get(pane, {})
        pane_tags = [(t, sorted(tags[t])) for t in PANE_TAG_ORDER if t in tags]
        if pane_tags:
            contents.append(_anim_content(pane, 0, pane_tags))
        if b"RLTS" in tags:
            contents.append(_anim_content(material_of[pane], 1, [(b"RLTS", sorted(tags[b"RLTS"]))]))
    if not contents:
        raise ValueError("animation has no tracks")
    # pai1 header: u16 frames, u8 loop, u8 pad, u16 timg count, u16 content count, u32 table offset
    head = struct.pack(">HBBHHI", frames, 1, 0, 0, len(contents), 0x14)
    pos = 8 + len(head) + 4 * len(contents)          # offsets are from the pai1 section start
    table = b""
    for c in contents:
        table += struct.pack(">I", pos)
        pos += len(c)
    body = pad_to(head + table + b"".join(contents), 4)
    pai1 = b"pai1" + struct.pack(">I", 8 + len(body)) + body
    return b"RLAN" + struct.pack(">HHIHH", 0xFEFF, 0x0008, 0x10 + len(pai1), 0x10, 1) + pai1


# ---------------------------------------------------------------------------
# U8 archive
# ---------------------------------------------------------------------------

def make_u8(files: dict[str, bytes]) -> bytes:
    """files: {"a/b/c.ext": data}. Root name is empty; children sorted by name;
    file data 32-byte aligned; data area 64-byte aligned."""
    tree: dict = {}
    for path, data in files.items():
        parts = path.split("/")
        if any(p == "" for p in parts):
            raise ValueError(f"bad U8 path {path!r}")
        node = tree
        for p in parts[:-1]:
            node = node.setdefault(p, {})
            if not isinstance(node, dict):
                raise ValueError(f"path clash at {path!r}")
        if parts[-1] in node:
            raise ValueError(f"duplicate path {path!r}")
        node[parts[-1]] = data

    nodes = []  # [is_dir, name, parent_or_data, size_or_end]

    def walk(subtree: dict, parent: int) -> None:
        for name in sorted(subtree):
            item = subtree[name]
            if isinstance(item, dict):
                idx = len(nodes)
                nodes.append([True, name, parent, None])
                walk(item, idx)
                nodes[idx][3] = len(nodes)          # one past the last descendant
            else:
                nodes.append([False, name, item, len(item)])

    nodes.append([True, "", 0, None])
    walk(tree, 0)
    nodes[0][3] = len(nodes)

    strings = bytearray()
    name_offsets = []
    for n in nodes:
        name_offsets.append(len(strings))
        strings += n[1].encode("ascii") + b"\0"
    header_size = 12 * len(nodes) + len(strings)
    data_start = align(0x20 + header_size, 0x40)
    data = bytearray()
    entries = bytearray()
    for n, name_off in zip(nodes, name_offsets):
        if n[0]:
            entries += struct.pack(">II", 0x01000000 | name_off, n[2]) + struct.pack(">I", n[3])
        else:
            off = data_start + len(data)
            entries += struct.pack(">III", name_off, off, n[3])
            data += pad_to(n[2], 0x20)
    head = struct.pack(">IIII", 0x55AA382D, 0x20, header_size, data_start) + b"\0" * 16
    out = head + bytes(entries) + bytes(strings)
    out += b"\0" * (data_start - len(out))
    return out + bytes(data)


IMD5_HEADER = 0x20  # 'IMD5', payload size, 8 zero bytes, MD5


def imd5(payload: bytes) -> bytes:
    return b"IMD5" + struct.pack(">I", len(payload)) + b"\0" * 8 + hashlib.md5(payload).digest() + payload


# ---------------------------------------------------------------------------
# BNS: DSP-ADPCM, 1 s of silence by default, or a spec's WAV encoded (mono)
#
# Nintendo DSP-ADPCM: 8-byte frames of 14 samples. Frame byte 0 = predictor index << 4 |
# scale exponent; then 14 signed 4-bit nibbles, high nibble first. Decoding one nibble n:
#     s = clamp16(((n << scale_exp) << 11) + 1024 + c1 * hist1 + c2 * hist2) >> 11)
# with (c1, c2) the predictor's pair of the channel's 8 coefficient pairs (s16, 11 fraction bits).
# Coefficients: per-frame 2nd-order least-squares predictors, clustered to 8 pairs with LBG
# k-means (split 1 -> 2 -> 4 -> 8, fixed Lloyd passes), the usual DSPADPCM-encoder method in a
# simplified, deterministic form (integer sums, fixed order, no randomness).
# ---------------------------------------------------------------------------

DSP_FRAME = 14              # samples per 8-byte frame
SOUND_RATE = 16000          # original spec sound rate (kept byte-identical)
SOUND_RATES = (16000, 32000, 44100)
MAX_SOUND_SECONDS = 20     # BANNERLOOP: a 16 s loop (option A) needs more than the old 8 s
MAX_SOUND_BIN = 160_000     # sound.bin < 160,000 B (our own conservative cap, validator V5 too);
                            # the whole opening.bnr cap (450,000 B) is unchanged
MAX_SCALE_EXP = 12          # scale exponents searched per frame: 0..12 (lead ruling C3-r2)


def read_wav_pcm(path: str) -> tuple[int, list[int]]:
    """16-bit PCM mono WAV at a supported rate, at most MAX_SOUND_SECONDS -> (rate, s16 samples)."""
    import wave
    try:
        with wave.open(path, "rb") as w:
            params = (w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getcomptype())
            n = w.getnframes()
            rate = params[2]
            if (params[0], params[1], params[3]) != (1, 2, "NONE") or rate not in SOUND_RATES:
                raise ValueError(f"{path}: {params[0]} channel(s), {8 * params[1]}-bit, {params[2]} Hz, "
                                 f"{params[3]}; need 16-bit PCM mono at one of {SOUND_RATES} Hz")
            if not 0 < n <= MAX_SOUND_SECONDS * rate:
                raise ValueError(f"{path}: {n} samples ({n / rate:.2f} s); need 1 sample .. {MAX_SOUND_SECONDS} s")
            raw = w.readframes(n)
    except (wave.Error, EOFError, OSError) as e:
        raise ValueError(f"{path}: not a readable PCM WAV ({e})") from None
    if len(raw) != 2 * n:
        raise ValueError(f"{path}: truncated sample data ({len(raw)} of {2 * n} bytes)")
    return rate, list(struct.unpack(f"<{n}h", raw))


def load_spec_sound(path: str) -> tuple[int, list[int], int | None] | None:
    """The spec's optional top-level "sound": {"wav": <path>[, "loop_start": <samples>]} ->
    (rate, PCM, loop_start or None); absent -> None (silence).
    A relative path is relative to the spec file and must stay inside the spec's folder tree."""
    with open(path, "r", encoding="utf-8") as fh:
        spec = json.load(fh)
    if "sound" not in spec:
        return None
    snd = spec["sound"]
    if (not isinstance(snd, dict) or set(snd) not in ({"wav"}, {"wav", "loop_start"})
            or not isinstance(snd["wav"], str) or not snd["wav"]):
        raise ValueError(f"sound: {snd!r} must be exactly {{\"wav\": \"<path>\"}} "
                         f"or {{\"wav\": \"<path>\", \"loop_start\": <samples>}}")
    loop_start = snd.get("loop_start")
    if "loop_start" in snd and (type(loop_start) is not int or loop_start < 0):
        raise ValueError(f"sound: loop_start {loop_start!r} must be a whole number of samples >= 0")
    wav = snd["wav"]
    if not os.path.isabs(wav):
        base = os.path.normcase(os.path.realpath(os.path.dirname(os.path.abspath(path))))
        wav = os.path.join(base, wav)
        real = os.path.normcase(os.path.realpath(wav))
        if real != base and not real.startswith(base.rstrip(os.sep) + os.sep):
            raise ValueError(f"sound: {snd['wav']!r} is outside the spec's folder (use an absolute path)")
    rate, pcm = read_wav_pcm(wav)
    return rate, pcm, loop_start


def _clamp16(v: int) -> int:
    return -32768 if v < -32768 else (32767 if v > 32767 else v)


def _stable_pair(c1: int, c2: int) -> bool:
    """x[n] = (c1 x[n-1] + c2 x[n-2]) / 2048 is a stable predictor: |a2| < 1 and |a1| < 1 - a2."""
    return -2048 < c2 < 2048 and abs(c1) < 2048 - c2


def dsp_coefs(pcm: list[int]) -> list[tuple[int, int]]:
    """8 predictor pairs for one channel (deterministic)."""
    vecs = []
    for f in range(0, len(pcm), DSP_FRAME):
        r11 = r22 = r12 = r01 = r02 = 0                # exact integer sums
        for n in range(f, min(f + DSP_FRAME, len(pcm))):
            x0 = pcm[n]
            x1 = pcm[n - 1] if n >= 1 else 0
            x2 = pcm[n - 2] if n >= 2 else 0
            r11 += x1 * x1
            r22 += x2 * x2
            r12 += x1 * x2
            r01 += x0 * x1
            r02 += x0 * x2
        det = r11 * r22 - r12 * r12
        if det <= 0:
            continue
        a1 = (r01 * r22 - r02 * r12) / det
        a2 = (r02 * r11 - r01 * r12) / det
        if abs(a2) < 1.0 and abs(a1) < 1.0 - a2:
            vecs.append((a1, a2))
    if not vecs:
        vecs = [(0.875, 0.0)]                          # e.g. DC only: a plain first-order predictor
    # every float accumulation uses math.fsum (exactly rounded, independent of summation order/algorithm)
    cents = [(math.fsum(v[0] for v in vecs) / len(vecs), math.fsum(v[1] for v in vecs) / len(vecs))]
    while len(cents) < 8:
        cents = [(c[0] + d, c[1] + d) for c in cents for d in (0.01, -0.01)]
        for _ in range(12):                            # Lloyd passes
            members: list[list[tuple[float, float]]] = [[] for _ in cents]
            for v in vecs:
                best = min(range(len(cents)), key=lambda k: (v[0] - cents[k][0]) ** 2 + (v[1] - cents[k][1]) ** 2)
                members[best].append(v)
            cents = [(math.fsum(m[0] for m in ms) / len(ms), math.fsum(m[1] for m in ms) / len(ms)) if ms else c
                     for ms, c in zip(members, cents)]
    out = []
    for a1, a2 in cents:
        c1, c2 = _quantize_coef(a1), _quantize_coef(a2)
        while not _stable_pair(c1, c2):                # rounding may land on the edge: shrink towards 0
            a1, a2 = a1 * 0.999, a2 * 0.999
            c1, c2 = _quantize_coef(a1), _quantize_coef(a2)
        out.append((c1, c2))
    return out


def _quantize_coef(a: float) -> int:
    """The one rounding rule for coefficients: a * 2048 rounded half away from zero, clamped to s16."""
    q = math.floor(abs(a) * 2048 + 0.5)
    return _clamp16(q if a >= 0 else -q)


def dsp_encode(pcm: list[int], coefs: list[tuple[int, int]]) -> bytes:
    """DSP-ADPCM frames for one channel; the last frame is padded with zero samples. Per frame,
    the predictor (0-7) x scale exponent (0-MAX_SCALE_EXP) with the least squared error, measured on
    the decoder's output after its int16 clamp (first minimum wins on ties). Each sample's nibble is
    the nearest one to the target; a trial stops early once it can no longer beat the best."""
    padded = pcm + [0] * (-len(pcm) % DSP_FRAME)
    out = bytearray()
    h1 = h2 = 0
    for f in range(0, len(padded), DSP_FRAME):
        xs = padded[f:f + DSP_FRAME]
        best = None
        for p, (c1, c2) in enumerate(coefs):
            for sc in range(MAX_SCALE_EXP + 1):
                den = 2048 << sc
                t1, t2, err, nibs = h1, h2, 0, []
                for x in xs:
                    pred = c1 * t1 + c2 * t2
                    n = (2 * (x * 2048 - pred) + den) // (2 * den)
                    n = -8 if n < -8 else (7 if n > 7 else n)
                    d = _clamp16(((n << sc) * 2048 + 1024 + pred) >> 11)
                    err += (x - d) * (x - d)
                    if best is not None and err >= best[0]:
                        break
                    nibs.append(n & 0xF)
                    t1, t2 = d, t1
                else:
                    best = (err, (p << 4) | sc, nibs, t1, t2)
        _, ps, nibs, h1, h2 = best
        out.append(ps)
        out += bytes((nibs[i] << 4) | nibs[i + 1] for i in range(0, DSP_FRAME, 2))
    return bytes(out)


def dsp_decode(frames: bytes, coefs: list[tuple[int, int]], samples: int) -> list[int]:
    """The DSP-ADPCM decoder (formula above), starting from history 0."""
    out: list[int] = []
    h1 = h2 = 0
    for f in range(0, len(frames), 8):
        c1, c2 = coefs[(frames[f] >> 4) & 7]
        sc = frames[f] & 0xF
        for i in range(DSP_FRAME):
            if len(out) == samples:
                return out
            n = frames[f + 1 + i // 2]
            n = n >> 4 if i % 2 == 0 else n & 0xF
            n = n - 16 if n >= 8 else n
            d = _clamp16(((n << sc) * 2048 + 1024 + c1 * h1 + c2 * h2) >> 11)
            out.append(d)
            h1, h2 = d, h1
    return out


def make_bns(seconds: int = 1, rate: int = 32000, channels: int = 2, pcm: list[list[int]] | None = None,
             loop_start: int | None = None) -> bytes:
    """Default: `seconds` of silence (zero coefficients, zero frames). With pcm (one s16 list per
    channel): those samples DSP-ADPCM encoded, initial ps = first frame header, hist 0, and no loop
    (all loop fields 0) unless loop_start is given. With loop_start (pcm only; loop_start and the
    sample count whole 14-sample frames): INFO loop flag 1 and loop start = loop_start; per channel
    loop ps = header byte of the frame that starts at loop_start, loop hist1/hist2 = the decoded
    samples loop_start-1 / loop_start-2 (0 before the first sample), the decoder state the DSP
    needs to resume at loop_start (DSPADPCM header loop_pred_scale/loop_yn1/loop_yn2)."""
    if loop_start is not None:
        if pcm is None:
            raise ValueError("a loop needs a sound (pcm)")
        n = len(pcm[0]) if pcm else 0
        if loop_start % DSP_FRAME or n % DSP_FRAME or not 0 <= loop_start < n:
            raise ValueError(f"loop start {loop_start} / {n} samples: both must be whole {DSP_FRAME}-sample "
                             "frames and the loop start inside the sound")
    if pcm is not None:
        channels = len(pcm)
    if channels not in (1, 2):
        raise ValueError("1 or 2 channels")
    if pcm is None:
        samples = seconds * rate
    else:
        samples = len(pcm[0])
        if samples == 0 or any(len(c) != samples for c in pcm):
            raise ValueError("every channel needs the same, non-zero number of samples")
    frames = math.ceil(samples / 14)        # 8-byte frames of 14 samples
    ch_bytes = frames * 8
    if pcm is None:
        ch_data = [b"\0" * ch_bytes] * channels
        ch_coef = [b"\0" * 0x20 + struct.pack(">8H", 0, 0, 0, 0, 0, 0, 0, 0)] * channels
    else:
        ch_data, ch_coef = [], []
        for c in pcm:
            coefs = dsp_coefs(c)
            data = dsp_encode(c, coefs)
            assert len(data) == ch_bytes
            ch_data.append(data)
            # 16 s16 coefficients, gain 0, initial ps, hist1 0, hist2 0, loop ps/hist (0 without loop), pad
            lps = lyn1 = lyn2 = 0
            if loop_start is not None:
                lps = data[loop_start // DSP_FRAME * 8]
                dec = dsp_decode(data, coefs, loop_start)
                lyn1 = dec[loop_start - 1] if loop_start >= 1 else 0
                lyn2 = dec[loop_start - 2] if loop_start >= 2 else 0
            ch_coef.append(struct.pack(">16h", *(v for pair in coefs for v in pair))
                           + struct.pack(">4H", 0, data[0], 0, 0) + struct.pack(">Hhh", lps, lyn1, lyn2)
                           + struct.pack(">H", 0))
    # INFO body offsets are relative to the INFO body (after its 8-byte chunk header).
    table_off = 0x18
    chinfo_off = table_off + 4 * channels
    coef_off = chinfo_off + 12 * channels
    info = struct.pack(">BBBBHHIIII", 0, 0 if loop_start is None else 1, channels, 0, rate, 0,
                       loop_start or 0, samples, table_off, 0)
    info += b"".join(struct.pack(">I", chinfo_off + 12 * c) for c in range(channels))
    info += b"".join(struct.pack(">III", c * ch_bytes, coef_off + 0x30 * c, 0) for c in range(channels))
    # per channel: 16 s16 coefficients, gain, pred/scale, yn1, yn2, loop ps, loop yn1, loop yn2, pad
    info += b"".join(ch_coef)
    assert len(info) == coef_off + 0x30 * channels
    info_chunk = b"INFO" + struct.pack(">I", 8 + len(info)) + info
    data_chunk = b"DATA" + struct.pack(">I", 8 + ch_bytes * channels) + b"".join(ch_data)
    info_off = 0x20
    data_off = info_off + len(info_chunk)
    total = data_off + len(data_chunk)
    head = (b"BNS " + struct.pack(">II", 0xFEFF0100, total) + struct.pack(">HH", 0x20, 2)
            + struct.pack(">IIII", info_off, len(info_chunk), data_off, len(data_chunk)))
    return head + info_chunk + data_chunk


# ---------------------------------------------------------------------------
# Layouts: static (icon.png) and --spec (designer spec.json + tex_*.png)
# ---------------------------------------------------------------------------

LAYOUT_SIZES = {"icon": ICON_LAYOUT, "banner": BANNER_LAYOUT}
_NAME_OK = set("abcdefghijklmnopqrstuvwxyz0123456789_")


def static_layout(kind: str, art: tuple) -> dict:
    """The original single-picture layout (byte-identical to the first static build)."""
    (lw, lh), (tw, th) = (ICON_LAYOUT, ICON_TEXTURE) if kind == "icon" else (BANNER_LAYOUT, BANNER_TEXTURE)
    return {
        "kind": kind, "size": (lw, lh), "frames": ANIM_FRAMES,
        "textures": [{"tpl": f"{kind}.tpl", "w": tw, "h": th, "pixels": compose_art(art, tw, th),
                      "wrap_s": 0, "wrap_t": 0}],
        "panes": [{"name": f"{kind}_pic", "material": f"{kind}_mat", "tex": 0, "translate": (0, 0),
                   "size": (lw, lh), "scale": (1.0, 1.0), "alpha": 255, "uv": (0.0, 0.0, 1.0, 1.0)}],
        "tracks": [{"pane": "RootPane", "prop": "tx", "interp": "linear",
                    "keys": [(0, 0.0), (ANIM_FRAMES, 0.0)]}],
    }


def _stem(name: str) -> str:
    base = os.path.basename(name)
    return base[:-4] if base.lower().endswith(".png") else base


def load_spec(path: str) -> dict[str, dict]:
    """Read a designer spec.json (d1 list style or d2 dict style) into the layout model."""
    with open(path, "r", encoding="utf-8") as fh:
        spec = json.load(fh)
    base = os.path.dirname(os.path.abspath(path))
    layouts = {}
    for kind in ("icon", "banner"):
        L = spec[kind]
        size = tuple(float(v) for v in L["layout_size"])
        if size != LAYOUT_SIZES[kind]:
            raise ValueError(f"{kind}: layout size {size} != {LAYOUT_SIZES[kind]}")
        frames = int(L["loop_frames"])
        filt = L.get("filter", "linear")
        if not isinstance(filt, str) or filt not in FILTERS:
            raise ValueError(f"{kind}: filter {filt!r} must be one of {sorted(FILTERS)}")
        # textures
        raw_tex = L["textures"]
        if isinstance(raw_tex, dict):
            raw_tex = [dict(v, file=k, name=_stem(k)) for k, v in raw_tex.items()]
        if not 1 <= len(raw_tex) <= MAX_TEXTURES:
            raise ValueError(f"{kind}: {len(raw_tex)} textures (1..{MAX_TEXTURES})")
        textures, tex_index = [], {}
        for t in raw_tex:
            stem = _stem(t["name"])
            if not stem or set(stem) - _NAME_OK:
                raise ValueError(f"{kind}: texture name {stem!r} must be lower-case [a-z0-9_]")
            if t.get("format", "RGB5A3") != "RGB5A3":
                raise ValueError(f"{kind}: texture {stem} format {t.get('format')}")
            wrap = t.get("wrap", "CLAMP").upper()
            wrap_s = WRAP[t.get("wrap_s", wrap).upper()]
            wrap_t = WRAP[t.get("wrap_t", wrap).upper()]
            w, h, px = read_png_rgba(os.path.join(base, t["file"]))
            if [w, h] != list(t["size"]):
                raise ValueError(f"{kind}: {t['file']} is {w}x{h}, spec says {t['size']}")
            tex_index[stem] = len(textures)
            textures.append({"tpl": f"{stem}.tpl", "w": w, "h": h, "pixels": px, "wrap_s": wrap_s, "wrap_t": wrap_t})
        # panes, in draw order
        raw_panes = sorted(L["panes"], key=lambda p: p["draw_order"])
        if not 1 <= len(raw_panes) <= MAX_PANES:
            raise ValueError(f"{kind}: {len(raw_panes)} panes (1..{MAX_PANES})")
        if len({p["draw_order"] for p in raw_panes}) != len(raw_panes):
            raise ValueError(f"{kind}: draw_order values must be unique")
        panes = []
        for p in raw_panes:
            name = p["name"]
            if name == "RootPane" or len(name) > 15 or len("M_" + name) > 19:
                raise ValueError(f"{kind}: bad pane name {name!r}")
            uv = p.get("uv")
            if isinstance(uv, dict):
                uv = (uv["u0"], uv["v0"], uv["u1"], uv["v1"])
            elif uv is None:
                uv = tuple(p["texcoords"])           # [u0, v0, u1, v1]
            panes.append({
                "name": name, "material": "M_" + name, "tex": tex_index[_stem(p["texture"])],
                "translate": tuple(p.get("brlyt_translate", p.get("translate"))),
                "size": tuple(p["size"]), "scale": tuple(p.get("scale", (1, 1))),
                "alpha": int(p.get("alpha", 255)), "uv": tuple(float(x) for x in uv),
            })
        if len({p["name"] for p in panes}) != len(panes):
            raise ValueError(f"{kind}: duplicate pane names")
        # tracks
        raw_tracks = L.get("tracks", [])
        if isinstance(raw_tracks, dict):
            raw_tracks = [dict(t, pane=pn, property=prop) for pn, props in raw_tracks.items()
                          for prop, t in props.items()]
        tracks = [{"pane": t["pane"], "prop": t["property"], "interp": t["interp"],
                   "keys": [(k["frame"], float(k["value"])) for k in t["keys"]]} for t in raw_tracks]
        layout = {"kind": kind, "size": size, "frames": frames, "textures": textures,
                  "panes": panes, "tracks": tracks, "filter": filt}
        check_layout(layout)
        layouts[kind] = layout
    return layouts


def check_layout(layout: dict) -> None:
    """Generator-side sanity: refuse a layout the validator would refuse."""
    kind, frames = layout["kind"], layout["frames"]
    panes = {p["name"]: p for p in layout["panes"]}
    seen = set()
    for tr in layout["tracks"]:
        pane, prop = tr["pane"], tr["prop"]
        if prop not in PROPS:
            raise ValueError(f"{kind}: unsupported track property {prop!r}")
        if pane not in panes and not (pane == "RootPane" and PROPS[prop][0] != b"RLTS"):
            raise ValueError(f"{kind}: track for unknown pane {pane!r}")
        if (pane, prop) in seen:
            raise ValueError(f"{kind}: two tracks for {pane}.{prop}")
        seen.add((pane, prop))
        vals = sample_track(tr["keys"], tr["interp"], frames)
        delta = vals[-1] - vals[0]
        if prop in ("uv_tx", "uv_ty"):
            tex = layout["textures"][panes[pane]["tex"]]
            wrap = tex["wrap_s"] if prop == "uv_tx" else tex["wrap_t"]
            if vals[0] != 0.0:
                raise ValueError(f"{kind}: {pane}.{prop} must start at 0 (offset from the pane texcoords)")
            if not delta.is_integer() or (delta and wrap != WRAP["REPEAT"]):
                raise ValueError(f"{kind}: {pane}.{prop} does not loop seamlessly (delta {delta}, wrap {wrap})")
        elif delta != 0.0:
            raise ValueError(f"{kind}: {pane}.{prop} frame {frames} != frame 0 (not seamless)")
        if prop == "alpha" and not all(0.0 <= x <= 255.0 for x in vals):
            raise ValueError(f"{kind}: {pane}.alpha outside 0..255")
        if pane in panes and prop != "uv_tx" and prop != "uv_ty":
            p = panes[pane]
            start = {"tx": p["translate"][0], "ty": p["translate"][1], "sx": p["scale"][0],
                     "sy": p["scale"][1], "alpha": p["alpha"]}[prop]
            if float(start) != vals[0]:
                raise ValueError(f"{kind}: {pane}.{prop} frame 0 = {vals[0]} but the pane says {start}")


def make_layout_files(layout: dict) -> dict[str, bytes]:
    kind = layout["kind"]
    files = {
        f"arc/anim/{kind}.brlan": make_brlan(layout),
        f"arc/blyt/{kind}.brlyt": make_brlyt(layout),
    }
    for t in layout["textures"]:
        files[f"arc/timg/{t['tpl']}"] = make_tpl(t["w"], t["h"], t["pixels"], t["wrap_s"], t["wrap_t"],
                                                 layout.get("filter", "linear"))
    return files


def make_layout_bin(layout: dict, overrides: dict[str, str] | None = None, file_hook=None) -> bytes:
    """overrides renames archive paths and file_hook(path, data) -> data|None edits or drops a
    file; both exist for the negative tests only."""
    files = make_layout_files(layout)
    for old, new in (overrides or {}).items():
        if old in files:
            files[new] = files.pop(old)
    if file_hook:
        for path in sorted(files):
            data = file_hook(path, files[path])
            if data is None:
                del files[path]
            else:
                files[path] = data
    return imd5(make_u8(files))


def make_imet(sizes: tuple[int, int, int], name: str = CHANNEL_NAME) -> bytes:
    """The 0x640 bytes before the U8 (build-tag slot + hashed 0x600 block)."""
    enc = name.encode("utf-16-be")
    if len(enc) > 0x54 - 2:
        raise ValueError("channel name too long")
    names = (enc + b"\0" * (0x54 - len(enc))) * 10
    hdr = b"IMET" + struct.pack(">II", 0x600, 3) + struct.pack(">3I", *sizes) + struct.pack(">I", 0) + names
    block = b"\0" * 0x40 + hdr
    block += b"\0" * (IMET_BLOCK - 0x10 - len(block))   # padding up to the MD5 field
    block += b"\0" * 0x10                                # MD5 zeroed while hashing
    assert len(block) == IMET_BLOCK
    digest = hashlib.md5(block).digest()
    block = block[:-0x10] + digest
    return b"\0" * IMET_LEAD + block


def build_opening_bnr(icon_png: str | None = None, overrides: dict[str, str] | None = None, *,
                      spec: str | None = None, file_hook=None, sound_cap: int = MAX_SOUND_BIN,
                      sound_stereo: bool = False) -> bytes:
    if spec:
        layouts = load_spec(spec)
    else:
        art = read_png_rgba(icon_png)
        layouts = {k: static_layout(k, art) for k in ("icon", "banner")}
    icon_bin = make_layout_bin(layouts["icon"], overrides, file_hook)
    banner_bin = make_layout_bin(layouts["banner"], overrides, file_hook)
    pcm = load_spec_sound(spec) if spec else None
    # Opt-in experiment: the mono spec sound duplicated into two identical channels.
    tracks = None if pcm is None else ([pcm[1], pcm[1]] if sound_stereo else [pcm[1]])
    sound_bin = imd5(make_bns() if pcm is None else make_bns(rate=pcm[0], pcm=tracks, loop_start=pcm[2]))
    if not 0 < sound_cap <= MAX_OPENING_BNR:
        raise ValueError(f"sound cap must be within 1..{MAX_OPENING_BNR}")
    if len(sound_bin) >= sound_cap:
        raise ValueError(f"sound.bin is {len(sound_bin)} bytes, cap {sound_cap} (our conservative sound size limit)")
    u8 = make_u8({"meta/banner.bin": banner_bin, "meta/icon.bin": icon_bin, "meta/sound.bin": sound_bin})
    # IMET sizes are the IMD5 PAYLOAD sizes (wrapper not counted), as in Nintendo's banners.
    # Counting the 32-byte wrapper drew fine but made the System Menu play no banner sound
    # (Dolphin 4.3U A/B 2026-11-10, merge/RESULT-D1-DOLPHIN.md "Follow-up variants").
    head = make_imet(tuple(len(b) - IMD5_HEADER for b in (icon_bin, banner_bin, sound_bin)))
    assert len(head) == IMET_U8_OFF
    assert head[IMET_MAGIC_OFF:IMET_MAGIC_OFF + 4] == b"IMET"
    if file_hook is None and len(head) + len(u8) > MAX_OPENING_BNR:   # hooks build negative-test files
        raise ValueError(f"opening.bnr is {len(head) + len(u8)} bytes, cap {MAX_OPENING_BNR} "
                         "(our conservative banner size limit)")
    return head + u8


def main(argv: list[str] | None = None) -> int:
    here = os.path.dirname(os.path.abspath(__file__))
    repo = os.path.normpath(os.path.join(here, "..", ".."))
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--icon", default=os.path.join(repo, "icon.png"), help="static mode art (8-bit RGB/RGBA PNG)")
    ap.add_argument("--spec", help="animated mode: designer spec.json (textures are read next to it)")
    ap.add_argument("--sound-cap", type=int, default=MAX_SOUND_BIN, help="opt-in test sound.bin cap; whole banner cap stays fixed")
    ap.add_argument("--sound-stereo", action="store_true",
                    help="opt-in experiment: write the mono spec sound as two identical channels")
    ap.add_argument("-o", "--out", default=os.path.join(here, "..", "build", "opening.bnr"))
    args = ap.parse_args(argv)
    data = build_opening_bnr(args.icon, spec=args.spec, sound_cap=args.sound_cap,
                             sound_stereo=args.sound_stereo)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as fh:
        fh.write(data)
    mode = f"spec {args.spec}" if args.spec else f"static {args.icon}"
    print(f"wrote {args.out} ({len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()}) from {mode}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
