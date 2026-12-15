#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Strict validator for the CavEX: ReCrafted forwarder channel WAD (checks V1-V7).

Every structure is parsed here, by hand, with bounds checks on every read. libWiiPy
is used ONLY to decrypt (title key, contents) and, for V7, to obtain the common keys
to search for at run time. Its parsers are not trusted for validation. This file
does not import channel/banner/mkbanner.py or pack_wad.py, so a bug in the
generator is not repeated in the checker.

    V1 container   WAD header, section sizes and alignment, exact length, cert chain
    V2 TMD         title ID/type, IOS58, AHB, vWii flag, boot index, records, fakesign
    V3 ticket      v0, title ID, common key index 0, console ID 0, no limits,
                   title key, every content decrypts to its TMD SHA-1
    V4 IMET        content 0 header, MD5, sizes, names, outer U8 = meta/{banner,icon,sound}.bin
    V5 inner files IMD5, U8, lower-case names, BRLYT (all panes, materials, wrap modes),
                   every txl1 TPL present (RGB5A3, <= 512 wide x 256 high, POT when REPEAT), one
                   texture filter per layout (all linear or all nearest, nothing else), BRLAN
                   (tags, targets, keys inside 0..loop, seamless), BNS, size caps, optional --spec match
    V6 DOLs        content 1 and 2 DOL headers, content 2 below 0x81330000, argv0 strings
    V7 hygiene     no "Minecraft" in names; no common-key bytes (raw/hex/base64) in the
                   scanned folders; forwarder ELF passes tools/check_sd0_dma_buffer.sh

Exit status: 0 all checks passed, 1 at least one failure, 2 usage error.
The common key is never printed: hits are reported as file path + encoding only.

Usage:
    python validate_wad.py ../build/CavEX-ReCrafted-channel.wad \
        --scan .. --scan "$JOB_DIR" \
        --exclude "$LIBWIIPY_SRC" \
        --forwarder-elf ../build/forwarder.elf
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import math
import os
import shutil
import struct
import subprocess
import sys

TITLE_ID = 0x0001000143565852
TEST_TITLE_ID = 0x0001000143565854
IOS_TID = 0x000000010000003A
EXPECTED_TITLE_KEY = hashlib.sha1(b"CVXR-titlekey-v1").digest()[:16]
CERT_CHAIN_SHA1 = "ace0f15d2a851c383fe4657afc3840d6ffe30ad0"
CHANNEL_NAME = "CavEX: ReCrafted"
NUM_CONTENTS = 3
TICKET_SIZE = 0x2A4
TMD_SIZE = 0x1E4 + 0x24 * NUM_CONTENTS
WAD_MAX = 1 << 20
IMET_MAGIC_OFF = 0x80
IMET_HASH_START = 0x40
IMET_HASH_END = 0x640
IMET_MD5_OFF = 0x630
IMET_U8_OFF = 0x640
FWD_MAX_ADDR = 0x81330000
MEM1_LO, MEM1_HI = 0x80000000, 0x81800000
ARGV0_SD = b"sd:/apps/cavex-recrafted/boot.dol"
ARGV0_USB = b"usb:/apps/cavex-recrafted/boot.dol"
# Size limits (our own conservative caps): icon.bin < 64 KiB, banner.bin < 256 KiB, sound.bin
# < 160,000 bytes, whole content 0 <= 450,000 bytes, textures <= 512 wide (a width over 256 must be
# a power of two) and <= 256 high.
LAYOUTS = {  # kind: (layout w, h, size cap of the .bin)
    "icon": (128.0, 96.0, 64 * 1024),
    "banner": (608.0, 456.0, 256 * 1024),
}
SOUND_CAP = 160_000         # BANNERLOOP: room for a 16 s 16 kHz mono loop (about 146 KB)
OPENING_BNR_CAP = 450_000
MAX_LOOP_FRAMES = 3840      # 360-degree panorama: one turn per 64 s at 60 fps
MAX_TEX_W = 512
MAX_TEX_H = 256
# Textures and picture panes per layout: our own conservative caps (counted lists in the
# layout; more than 3 of either is unverified on a Wii Menu until the real check).
MAX_TEXTURES = 10
MAX_PICTURES = 12


class Fail(Exception):
    """A fatal parse error inside one check group (code, message)."""

    def __init__(self, code: str, msg: str):
        super().__init__(f"{code}: {msg}")
        self.code = code
        self.msg = msg


# ---------------------------------------------------------------------------
# bounds-checked readers
# ---------------------------------------------------------------------------

def need(b: bytes, off: int, n: int, code: str, what: str) -> None:
    if off < 0 or n < 0 or off + n > len(b):
        raise Fail(code, f"{what}: read of {n} bytes at 0x{off:X} is outside the {len(b)}-byte buffer")


def rd(fmt: str, b: bytes, off: int, code: str, what: str):
    n = struct.calcsize(">" + fmt)
    need(b, off, n, code, what)
    v = struct.unpack_from(">" + fmt, b, off)
    return v[0] if len(v) == 1 else v


def cstr(b: bytes, start: int, limit: int, code: str, what: str) -> str:
    """NUL-terminated ASCII string inside [start, limit)."""
    if start < 0 or start >= limit or limit > len(b):
        raise Fail(code, f"{what}: string offset 0x{start:X} outside its table")
    end = b.find(b"\0", start, limit)
    if end < 0:
        raise Fail(code, f"{what}: string at 0x{start:X} is not NUL-terminated")
    raw = b[start:end]
    if any(c < 0x20 or c > 0x7E for c in raw):
        raise Fail(code, f"{what}: non-printable byte in name")
    return raw.decode("ascii")


def fixed_cstr(b: bytes, off: int, size: int, code: str, what: str, allow_empty: bool = False) -> str:
    need(b, off, size, code, what)
    field = b[off:off + size]
    end = field.find(b"\0")
    if end < 0:
        raise Fail(code, f"{what}: name field is not NUL-terminated")
    if any(field[end:]):
        raise Fail(code, f"{what}: bytes after the NUL are not zero")
    if end == 0 and not allow_empty:
        raise Fail(code, f"{what}: empty name")
    raw = field[:end]
    if any(c < 0x20 or c > 0x7E for c in raw):
        raise Fail(code, f"{what}: non-printable byte in name")
    return raw.decode("ascii")


def finite(x: float, code: str, what: str) -> float:
    if not math.isfinite(x):
        raise Fail(code, f"{what}: non-finite float")
    return x


def align(v: int, a: int) -> int:
    return (v + a - 1) // a * a


# ---------------------------------------------------------------------------
# U8
# ---------------------------------------------------------------------------

def parse_u8(buf: bytes, code: str, what: str) -> tuple[dict[str, bytes], set[str], int]:
    """Returns ({file path: data}, {dir paths}, end of the last file's data)."""
    need(buf, 0, 0x20, code, f"{what} header")
    magic, root_off, header_size, data_off = struct.unpack_from(">IIII", buf, 0)
    if magic != 0x55AA382D:
        raise Fail(code, f"{what}: bad U8 magic 0x{magic:08X}")
    if root_off != 0x20:
        raise Fail(code, f"{what}: root node offset 0x{root_off:X} != 0x20")
    if any(buf[0x10:0x20]):
        raise Fail(code, f"{what}: reserved header bytes are not zero")
    need(buf, 0x20, 12, code, f"{what} root node")
    rtype_name, rdata, count = struct.unpack_from(">III", buf, 0x20)
    if rtype_name >> 24 != 1 or rtype_name & 0xFFFFFF != 0:
        raise Fail(code, f"{what}: root node is not a directory with name offset 0")
    if count < 1 or 12 * count > header_size:
        raise Fail(code, f"{what}: node count {count} does not fit header size {header_size}")
    str_start = 0x20 + 12 * count
    str_end = 0x20 + header_size
    if str_end > len(buf):
        raise Fail(code, f"{what}: header (0x{str_end:X}) runs past the end of the archive ({len(buf)})")
    if data_off < str_end or data_off % 0x20 or data_off > len(buf):
        raise Fail(code, f"{what}: bad data offset 0x{data_off:X} (header ends 0x{str_end:X})")
    nodes = []
    for i in range(count):
        tn, d, s = struct.unpack_from(">III", buf, 0x20 + 12 * i)
        ntype, name_off = tn >> 24, tn & 0xFFFFFF
        if ntype not in (0, 1):
            raise Fail(code, f"{what}: node {i} has type {ntype}")
        name = cstr(buf, str_start + name_off, str_end, code, f"{what} node {i} name")
        if i == 0:
            if name != "":
                raise Fail(code, f"{what}: root node name is {name!r}, expected empty")
        elif name in ("", ".", "..") or "/" in name or "\\" in name:
            raise Fail(code, f"{what}: node {i} has invalid name {name!r}")
        nodes.append((ntype, name, d, s))
    if nodes[0][2] != 0:
        raise Fail(code, f"{what}: root node parent field is {nodes[0][2]}, expected 0")
    files: dict[str, bytes] = {}
    dirs: set[str] = set()
    stack = [(0, count, "")]   # (dir index, end index, path)
    spans = []
    for i in range(1, count):
        while stack and stack[-1][1] <= i:
            stack.pop()
        if not stack:
            raise Fail(code, f"{what}: node {i} is outside every directory")
        parent, parent_end, parent_path = stack[-1]
        ntype, name, d, s = nodes[i]
        path = f"{parent_path}/{name}" if parent_path else name
        if path in files or path in dirs:
            raise Fail(code, f"{what}: duplicate path {path}")
        if ntype == 1:
            if d != parent:
                raise Fail(code, f"{what}: dir {path} parent field {d} != {parent}")
            if s <= i or s > parent_end:
                raise Fail(code, f"{what}: dir {path} end index {s} outside ({i}, {parent_end}]")
            dirs.add(path)
            stack.append((i, s, path))
        else:
            if d < data_off or d % 0x20 or d + s > len(buf):
                raise Fail(code, f"{what}: file {path} data [0x{d:X}, +0x{s:X}) out of bounds or unaligned")
            files[path] = buf[d:d + s]
            spans.append((d, d + s, path))
    spans.sort()
    for (a0, a1, pa), (b0, b1, pb) in zip(spans, spans[1:]):
        if b0 < a1:
            raise Fail(code, f"{what}: file data of {pa} and {pb} overlap")
    end = max((e for _, e, _ in spans), default=data_off)
    return files, dirs, end


# ---------------------------------------------------------------------------
# BRLYT / BRLAN / TPL / BNS
# ---------------------------------------------------------------------------

LYT_SECTIONS = {b"lyt1", b"txl1", b"mat1", b"pan1", b"pas1", b"pae1", b"pic1", b"grp1", b"grs1", b"gre1"}


def check_brlyt(b: bytes, kind: str, code: str) -> dict:
    lw, lh = LAYOUTS[kind][:2]
    magic, bom, ver, fsize, hsize, nsec = rd("4sHHIHH", b, 0, code, "RLYT header")
    if magic != b"RLYT":
        raise Fail(code, f"bad magic {magic!r}")
    if bom != 0xFEFF:
        raise Fail(code, f"BOM 0x{bom:04X} != 0xFEFF")
    if ver != 8:
        raise Fail(code, f"version {ver} != 8")
    if fsize != len(b):
        raise Fail(code, f"file size field {fsize} != actual {len(b)}")
    if hsize != 0x10:
        raise Fail(code, f"header size 0x{hsize:X} != 0x10")
    off, walked = 0x10, 0
    textures: list[str] = []
    materials: list[tuple[str, int]] = []   # (name, tex map count)
    panes: list[str] = []
    seen_lyt = False
    depth = 0
    top_level_panes = 0
    last_was_pane = False
    group_depth = 0
    groups: list[tuple[str, list[str]]] = []
    while off < len(b):
        sig, size = rd("4sI", b, off, code, f"section header at 0x{off:X}")
        if sig not in LYT_SECTIONS:
            raise Fail(code, f"unknown section {sig!r} at 0x{off:X}")
        if size < 8 or size % 4 or off + size > len(b):
            raise Fail(code, f"section {sig.decode()} at 0x{off:X} has bad size 0x{size:X}")
        s = b[off:off + size]
        sc = f"{code}.{sig.decode()}"
        walked += 1
        if walked == 1 and sig != b"lyt1":
            raise Fail(code, "first section is not lyt1")
        if sig == b"lyt1":
            if seen_lyt:
                raise Fail(sc, "lyt1 appears twice")
            seen_lyt = True
            if size != 0x14:
                raise Fail(sc, f"size 0x{size:X} != 0x14")
            centered, w, h = rd("B3x2f", s, 8, sc, "lyt1")
            if centered not in (0, 1):
                raise Fail(sc, f"origin flag {centered}")
            if (w, h) != (lw, lh):
                raise Fail(sc, f"layout {w}x{h} != {lw:g}x{lh:g}")
            last_was_pane = False
        elif sig == b"txl1":
            if panes or textures:
                raise Fail(sc, "txl1 after panes or repeated")
            n, pad = rd("HH", s, 8, sc, "txl1 count")
            if n < 1 or pad:
                raise Fail(sc, f"count {n} / pad {pad}")
            base = 0x0C
            need(s, base, 8 * n, sc, "txl1 entries")
            for i in range(n):
                name_off, ttype = rd("IB", s, base + 8 * i, sc, "txl1 entry")
                if any(s[base + 8 * i + 5:base + 8 * i + 8]) or ttype != 0:
                    raise Fail(sc, f"entry {i} type/padding not zero")
                if name_off < 8 * n:
                    raise Fail(sc, f"entry {i} name offset points into the entry table")
                textures.append(cstr(s, base + name_off, len(s), sc, f"texture {i}"))
            last_was_pane = False
        elif sig == b"mat1":
            if panes or materials:
                raise Fail(sc, "mat1 after panes or repeated")
            n, pad = rd("HH", s, 8, sc, "mat1 count")
            if n < 1 or pad:
                raise Fail(sc, f"count {n} / pad {pad}")
            offs = [rd("I", s, 0x0C + 4 * i, sc, "mat1 offset") for i in range(n)]
            ends = offs[1:] + [size]
            prev_end = 0x0C + 4 * n
            for i, (mo, me) in enumerate(zip(offs, ends)):
                if mo < prev_end or mo % 4 or me > size or mo + 0x40 > me:
                    raise Fail(sc, f"material {i} offset 0x{mo:X} out of order/bounds")
                mname = fixed_cstr(s, mo, 20, sc, f"material {i} name")
                flags = rd("I", s, mo + 0x3C, sc, "material flags")
                if flags & 0xF4000000:
                    raise Fail(sc, f"material {mname}: unused flag bits set (0x{flags:08X})")
                tm, srt, tcg = flags & 0xF, (flags >> 4) & 0xF, (flags >> 8) & 0xF
                swap, indsrt, indst = (flags >> 12) & 1, (flags >> 13) & 3, (flags >> 15) & 7
                tev, ac, bm = (flags >> 18) & 0x1F, (flags >> 23) & 1, (flags >> 24) & 1
                chan, mcol = (flags >> 25) & 1, (flags >> 27) & 1
                if tm > 8 or srt > 8 or tcg > 8 or tev > 16 or indst > 4 or indsrt > 3:
                    raise Fail(sc, f"material {mname}: count out of range (flags 0x{flags:08X})")
                body = (tm * 4 + srt * 0x14 + tcg * 4 + chan * 4 + mcol * 4 + swap * 4 + indsrt * 0x14
                        + indst * 4 + tev * 0x10 + ac * 4 + bm * 4)
                if mo + 0x40 + body > me:
                    raise Fail(sc, f"material {mname}: {body} bytes of data do not fit before 0x{me:X}")
                p = mo + 0x40
                maps = []
                for t in range(tm):
                    tex_idx, sflt, tflt = rd("HBB", s, p + 4 * t, sc, "tex map")
                    if tex_idx >= len(textures):
                        raise Fail(sc, f"material {mname}: texture index {tex_idx} >= {len(textures)}")
                    # byte 2: wrapS in bits 0-1; byte 3: wrapT in bits 0-1. Above the wrap bits only
                    # the two encodings this channel generates are accepted: nothing set (linear),
                    # or bit 2 of the wrapT byte (mag filter nearest). The bits above wrapS (min
                    # filter) must be 0: their encoding is unconfirmed, so every other value is
                    # refused instead of being interpreted.
                    if (sflt & 3) > 2 or (tflt & 3) > 2 or (sflt >> 2) != 0 or (tflt >> 2) > 1:
                        raise Fail(sc, f"material {mname}: wrap/filter bytes 0x{sflt:02X}/0x{tflt:02X} are not one "
                                       "of the two accepted encodings")
                    maps.append((tex_idx, sflt & 3, tflt & 3, tflt >> 2))
                p += tm * 4
                for t in range(srt):
                    for v in rd("5f", s, p + 0x14 * t, sc, "tex srt"):
                        finite(v, sc, f"material {mname} tex SRT")
                p += srt * 0x14
                for t in range(tcg):
                    gtype, gsrc, gmtx, gpad = rd("4B", s, p + 4 * t, sc, "coord gen")
                    if gtype > 10 or gsrc > 20 or gpad:
                        raise Fail(sc, f"material {mname}: implausible tex coord gen {gtype}/{gsrc}/{gmtx}")
                if mname in [m[0] for m in materials]:
                    raise Fail(sc, f"duplicate material name {mname}")
                materials.append((mname, tm, maps))
                prev_end = mo + 0x40 + body
            last_was_pane = False
        elif sig in (b"pan1", b"pic1"):
            if not seen_lyt:
                raise Fail(sc, "pane before lyt1")
            flag, origin, alpha, pad = rd("4B", s, 8, sc, "pane")
            if flag & 0xF8 or origin > 8:
                raise Fail(sc, f"pane flag 0x{flag:02X} / origin {origin}")
            pname = fixed_cstr(s, 0x0C, 16, sc, "pane name")
            fixed_cstr(s, 0x1C, 8, sc, "pane user data", allow_empty=True)
            vals = rd("10f", s, 0x24, sc, "pane transform")
            for v in vals:
                finite(v, sc, f"pane {pname}")
            if vals[8] <= 0 or vals[9] <= 0:
                raise Fail(sc, f"pane {pname} has size {vals[8]}x{vals[9]}")
            if pname in panes:
                raise Fail(sc, f"duplicate pane name {pname}")
            panes.append(pname)
            if depth == 0:
                top_level_panes += 1
                if pname != "RootPane" or sig != b"pan1":
                    raise Fail(sc, f"top-level pane is {sig.decode()} {pname!r}, expected pan1 'RootPane'")
            if sig == b"pan1":
                if size != 0x4C:
                    raise Fail(sc, f"size 0x{size:X} != 0x4C")
            else:
                mat_idx, ntc, pad2 = rd("HBB", s, 0x5C, sc, "pic1 material")
                if size != 0x60 + 0x20 * ntc:
                    raise Fail(sc, f"size 0x{size:X} != 0x60 + 0x20 * {ntc}")
                if mat_idx >= len(materials):
                    raise Fail(sc, f"pane {pname} material {mat_idx} >= {len(materials)}")
                if ntc > 8 or ntc < materials[mat_idx][1] or pad2:
                    raise Fail(sc, f"pane {pname} has {ntc} tex coord sets for material with {materials[mat_idx][1]} maps")
                for v in rd(f"{8 * ntc}f", s, 0x60, sc, "tex coords") if ntc else ():
                    finite(v, sc, f"pane {pname} tex coords")
            last_was_pane = True
        elif sig == b"pas1":
            if size != 8 or not last_was_pane:
                raise Fail(sc, "pas1 not directly after a pane, or size != 8")
            depth += 1
            last_was_pane = False
        elif sig == b"pae1":
            if size != 8 or depth == 0:
                raise Fail(sc, "unbalanced pae1 or size != 8")
            depth -= 1
            last_was_pane = False
        elif sig == b"grp1":
            if depth:
                raise Fail(sc, "group inside an open pane list")
            gname = fixed_cstr(s, 8, 16, sc, "group name")
            n, pad = rd("HH", s, 0x18, sc, "group count")
            if size != 0x1C + 16 * n or pad:
                raise Fail(sc, f"size 0x{size:X} != 0x1C + 16 * {n}")
            members = [fixed_cstr(s, 0x1C + 16 * i, 16, sc, "group member") for i in range(n)]
            groups.append((gname, members))
            last_was_pane = False
        elif sig in (b"grs1", b"gre1"):
            if size != 8:
                raise Fail(sc, "size != 8")
            group_depth += 1 if sig == b"grs1" else -1
            if group_depth < 0:
                raise Fail(sc, "unbalanced gre1")
            last_was_pane = False
        off += size
    if off != len(b):
        raise Fail(code, "sections do not end exactly at the file end")
    if walked != nsec:
        raise Fail(code, f"section count field {nsec} != {walked} sections present")
    if depth or group_depth:
        raise Fail(code, "unbalanced pas1/pae1 or grs1/gre1")
    if top_level_panes != 1:
        raise Fail(code, f"{top_level_panes} top-level panes, expected exactly 1 (RootPane)")
    if not textures or not materials:
        raise Fail(code, "missing txl1 or mat1")
    if not groups or groups[0][0] != "RootGroup":
        raise Fail(code, "first group is not RootGroup")
    for gname, members in groups:
        for m in members:
            if m not in panes:
                raise Fail(code, f"group {gname} names unknown pane {m}")
    if len(textures) > MAX_TEXTURES or len(materials) > MAX_PICTURES or len(panes) > MAX_PICTURES + 1:
        raise Fail(code, f"{len(textures)} textures / {len(materials)} materials / {len(panes) - 1} pictures "
                         f"(max {MAX_TEXTURES} / {MAX_PICTURES} / {MAX_PICTURES})")
    return {"textures": textures, "materials": [m[0] for m in materials],
            "maps": {m[0]: m[2] for m in materials}, "panes": panes}


# Tags this channel generates: tag -> (content type 0 pane / 1 material, max target id, value range)
#   RLPA 0-9 pane SRT/size, RLVC 0x10 pane alpha, RLTS 0-4 texture SRT (mkwiiki BRLAN Targets).
ANIM_TAGS = {b"RLPA": (0, 9, None), b"RLVC": (0, 0x10, (0.0, 255.0)), b"RLTS": (1, 4, None)}


def hermite_at(keys: list, f: float) -> float:
    if f <= keys[0][0]:
        return keys[0][1]
    if f >= keys[-1][0]:
        return keys[-1][1]
    for (f0, v0, s0), (f1, v1, s1) in zip(keys, keys[1:]):
        if f0 <= f < f1:
            d = f1 - f0
            t = (f - f0) / d
            return ((2 * t ** 3 - 3 * t ** 2 + 1) * v0 + (t ** 3 - 2 * t ** 2 + t) * d * s0
                    + (-2 * t ** 3 + 3 * t ** 2) * v1 + (t ** 3 - t ** 2) * d * s1)
    return keys[-1][1]


def check_brlan(b: bytes, layout: dict, timg: set[str], code: str, want_frames: int | None = None) -> int:
    """Returns the loop length."""
    magic, bom, ver, fsize, hsize, nsec = rd("4sHHIHH", b, 0, code, "RLAN header")
    if magic != b"RLAN" or bom != 0xFEFF or ver != 8:
        raise Fail(code, f"bad header {magic!r} BOM 0x{bom:04X} version {ver}")
    if fsize != len(b) or hsize != 0x10 or nsec != 1:
        raise Fail(code, f"size {fsize}/{len(b)}, header 0x{hsize:X}, sections {nsec} (expected 1 pai1)")
    sig, size = rd("4sI", b, 0x10, code, "pai1 header")
    if sig != b"pai1" or 0x10 + size != len(b) or size % 4:
        raise Fail(code, f"section {sig!r} size 0x{size:X} does not fill the file")
    s = b[0x10:0x10 + size]
    frames, loop, pad, ntex, ncont, table = rd("HBBHHI", s, 8, code, "pai1")
    if frames == 0 or pad:
        raise Fail(code, f"frames {frames} pad {pad}")
    if frames > MAX_LOOP_FRAMES:
        raise Fail(f"{code}.frames", f"loop length {frames} > {MAX_LOOP_FRAMES} frames")
    if loop != 1:
        raise Fail(f"{code}.loop", f"loop flag {loop} != 1 (banner and icon must loop)")
    if want_frames is not None and frames != want_frames:
        raise Fail(f"{code}.frames", f"loop length {frames} != spec {want_frames}")
    for i in range(ntex):
        name_off = rd("I", s, 0x14 + 4 * i, code, "timg table")
        tname = cstr(s, 0x14 + name_off, len(s), code, f"timg {i}")
        if tname not in timg:
            raise Fail(code, f"animation names missing texture {tname}")
    if ncont < 1:
        raise Fail(code, "no animation contents")
    if table < 0x14 + 4 * ntex:
        raise Fail(code, f"content table offset 0x{table:X} overlaps the header")
    need(s, table, 4 * ncont, code, "content table")
    seen_contents = set()
    for c in range(ncont):
        co = rd("I", s, table + 4 * c, code, "content offset")
        if co < table + 4 * ncont or co % 4:
            raise Fail(code, f"content {c} offset 0x{co:X} inside the table or unaligned")
        cname = fixed_cstr(s, co, 20, code, f"content {c} name")
        ninfo, ctype, cpad = rd("BBH", s, co + 0x14, code, "content header")
        if ctype not in (0, 1) or cpad or ninfo == 0:
            raise Fail(code, f"content {cname}: type {ctype} / {ninfo} tags")
        if (cname, ctype) in seen_contents:
            raise Fail(code, f"content {cname} appears twice")
        seen_contents.add((cname, ctype))
        kind_word = "pane" if ctype == 0 else "material"
        targets = layout["panes"] if ctype == 0 else layout["materials"]
        if cname not in targets:
            raise Fail(code, f"content {cname} names no {kind_word} in the layout")
        seen_tags = set()
        for t in range(ninfo):
            io = co + rd("I", s, co + 0x18 + 4 * t, code, "tag offset")
            tag, ntg = rd("4sB", s, io, code, "tag header")
            if tag not in ANIM_TAGS or any(s[io + 5:io + 8]) or ntg == 0 or tag in seen_tags:
                raise Fail(code, f"content {cname}: unsupported/duplicate tag {tag!r} or {ntg} targets")
            seen_tags.add(tag)
            want_type, max_tgt, vrange = ANIM_TAGS[tag]
            if ctype != want_type:
                raise Fail(code, f"content {cname}: tag {tag.decode()} on a {kind_word}")
            seen_tgt = set()
            for g in range(ntg):
                go = io + rd("I", s, io + 8 + 4 * g, code, "target offset")
                tid, tgt, curve, tpad, nkeys, kpad, koff = rd("BBBBHHI", s, go, code, "target")
                where = f"content {cname} {tag.decode()} target {tgt}"
                if tid or tgt > max_tgt or curve != 2 or tpad or kpad or nkeys < 2 or tgt in seen_tgt:
                    raise Fail(code, f"{where}: id {tid} curve {curve} keys {nkeys} (need hermite, >= 2 keys)")
                seen_tgt.add(tgt)
                if koff < 0x0C:
                    raise Fail(code, f"{where}: key offset 0x{koff:X} overlaps the target header")
                need(s, go + koff, 12 * nkeys, f"{code}.keys", f"{where} keyframes")
                keys = [tuple(finite(v, code, where) for v in rd("3f", s, go + koff + 12 * k, code, "key"))
                        for k in range(nkeys)]
                kf = [k[0] for k in keys]
                if kf != sorted(kf):
                    raise Fail(f"{code}.keys", f"{where}: key frames are not in order")
                if kf[0] != 0.0 or kf[-1] != float(frames) or any(not 0.0 <= x <= frames for x in kf):
                    raise Fail(f"{code}.keys", f"{where}: key frames {kf[0]:g}..{kf[-1]:g} must span exactly 0..{frames}")
                if vrange:   # sampled 4x per frame: the curve must not overshoot between frames either
                    lo, hi = vrange[0] - 1e-3, vrange[1] + 1e-3
                    if any(not lo <= hermite_at(keys, q / 4) <= hi for q in range(4 * frames + 1)):
                        raise Fail(f"{code}.keys", f"{where}: values leave {vrange}")
                delta = keys[-1][1] - keys[0][1]
                if tag == b"RLTS" and tgt in (0, 1):
                    if delta:
                        maps = layout["maps"][cname]
                        wrap = maps[0][1] if tgt == 0 else maps[0][2]
                        if not float(delta).is_integer() or wrap != 1:
                            raise Fail(f"{code}.seamless",
                                       f"{where}: scroll of {delta} per loop needs a whole number and REPEAT wrap")
                elif delta:
                    raise Fail(f"{code}.seamless", f"{where}: frame {frames} value != frame 0 value (loop not seamless)")
    return frames


def check_tpl(b: bytes, code: str, want: tuple | None = None) -> tuple[int, int, int, int, int]:
    """Returns (w, h, wrapS, wrapT, filter) with filter 1 = linear (min = mag = 1) or 0 = nearest
    (min = mag = 0). want = (w, h) from the spec, if one was given."""
    magic, count, table = rd("III", b, 0, code, "TPL header")
    if magic != 0x0020AF30 or count != 1 or table != 0x0C:
        raise Fail(code, f"header 0x{magic:08X} count {count} table 0x{table:X}")
    img_off, pal_off = rd("II", b, 0x0C, code, "image table")
    if pal_off != 0:
        raise Fail(code, "palette offset is not 0 (RGB5A3 has no palette)")
    h, w, fmt, data_off, ws, wt, minf, magf, bias, edge, minl, maxl, unpk = rd(
        "HHIIIIIIfBBBB", b, img_off, code, "image header")
    if w % 4 or h % 4 or not 4 <= w <= MAX_TEX_W or not 4 <= h <= MAX_TEX_H:
        raise Fail(f"{code}.size", f"texture {w}x{h}: sides must be multiples of 4, width 4..{MAX_TEX_W}, "
                                   f"height 4..{MAX_TEX_H}")
    if w > 256 and w & (w - 1):
        raise Fail(f"{code}.size", f"texture {w}x{h}: a width over 256 must be a power of two")
    if want is not None and (w, h) != tuple(want):
        raise Fail(f"{code}.size", f"texture {w}x{h} != spec {want[0]}x{want[1]}")
    if fmt != 5:
        raise Fail(code, f"format {fmt} != 5 (RGB5A3)")
    if ws > 2 or wt > 2:
        raise Fail(code, f"wrap {ws}/{wt} out of range")
    if (minf, magf) not in ((1, 1), (0, 0)):
        raise Fail(f"{code}.filter", f"min/mag filter {minf}/{magf}: only 1/1 (linear) and 0/0 (nearest) are accepted")
    finite(bias, code, "LOD bias")
    if data_off % 0x20 or data_off < img_off + 0x24 or data_off + w * h * 2 != len(b):
        raise Fail(code, f"image data at 0x{data_off:X} (+{w * h * 2}) does not end at the file end ({len(b)})")
    return w, h, ws, wt, minf


def check_bns(b: bytes, code: str) -> dict:
    """Returns {"channels", "rate", "samples", "silent", "loop_start" (None = no loop),
    "chans": [(frame bytes, 16 coefs, yn1, yn2)]}.
    Our own strict rules: DATA holds exactly the frames of `samples` per channel, back to back;
    either no loop (flag, start, loop ps/hist all 0), or loop flag 1 with loop start and sample
    count whole 14-sample frames and, per channel, loop ps = header of the frame at loop start and
    loop hist1/hist2 = this file's own decode of samples loop start - 1 / - 2 (0 before sample 0),
    pad 0 (the Mii Channel banner writes the loop-at-0 state the same way: loop ps = frame 0
    header, hist 0); gain 0; initial history 0; every coefficient pair is a
    stable predictor (|c2| < 2048, |c1| < 2048 - c2) and a non-silent channel has non-zero
    coefficients (these two are our stricter checks, not format rules); the initial ps equals the
    first frame header; frame predictor index < 8."""
    magic, ver, fsize, hsize, nchunk, io, isz, do, dsz = rd("4sIIHHIIII", b, 0, code, "BNS header")
    if magic != b"BNS " or ver != 0xFEFF0100:
        raise Fail(code, f"magic {magic!r} version 0x{ver:08X}")
    if fsize != len(b) or hsize != 0x20 or nchunk != 2:
        raise Fail(code, f"file size {fsize}/{len(b)} header 0x{hsize:X} chunks {nchunk}")
    if io != 0x20 or do != io + isz or do + dsz != len(b):
        raise Fail(code, "INFO/DATA chunks are not contiguous to the file end")
    tag, csz = rd("4sI", b, io, code, "INFO")
    if tag != b"INFO" or csz != isz:
        raise Fail(code, f"INFO chunk {tag!r} size {csz} != {isz}")
    info = b[io + 8:io + isz]
    codec, loop, ch, z, rate, pad, loop_start, samples, table, z2 = rd("BBBBHHIIII", info, 0, code, "INFO body")
    if codec != 0 or loop not in (0, 1) or ch not in (1, 2) or z or pad or z2:
        raise Fail(code, f"codec {codec} loop {loop} channels {ch}")
    if not 8000 <= rate <= 48000 or samples == 0 or loop_start >= samples:
        raise Fail(code, f"rate {rate} samples {samples} loop start {loop_start}")
    tag, csz = rd("4sI", b, do, code, "DATA")
    if tag != b"DATA" or csz != dsz:
        raise Fail(code, f"DATA chunk {tag!r} size {csz} != {dsz}")
    ch_bytes = math.ceil(samples / 14) * 8
    data_body = dsz - 8
    for c in range(ch):
        ci = rd("I", info, table + 4 * c, code, "channel table")
        dstart, coef, cz = rd("III", info, ci, code, "channel info")
        need(info, coef, 0x30, code, "DSP coefficients")
        if cz or dstart + ch_bytes > data_body:
            raise Fail(code, f"channel {c}: data [{dstart}, +{ch_bytes}) outside DATA ({data_body})")
    if not loop and loop_start:
        raise Fail(code, f"loop flag 0 with loop start {loop_start} != 0")
    if loop and (loop_start % 14 or samples % 14):
        raise Fail(code, f"loop start {loop_start} / {samples} samples: both must be whole 14-sample frames")
    if data_body != ch * ch_bytes:
        raise Fail(code, f"sample count {samples} needs {ch} x {ch_bytes} data bytes, DATA holds {data_body}")
    data = b[do + 8:do + dsz]
    silent = not any(data)
    chans = []
    for c in range(ch):
        ci = rd("I", info, table + 4 * c, code, "channel table")
        dstart, coef, _ = rd("III", info, ci, code, "channel info")
        if dstart != c * ch_bytes:
            raise Fail(code, f"channel {c}: data starts at {dstart}, expected {c * ch_bytes}")
        coefs = rd("16h", info, coef, code, "DSP coefficients")
        gain, ps, yn1, yn2, lps, lyn1, lyn2, cpad = rd("HHhhHhhH", info, coef + 0x20, code, "DSP state")
        if gain:
            raise Fail(code, f"channel {c}: gain {gain} != 0 (ADPCM gain must be 0)")
        if yn1 or yn2:
            raise Fail(code, f"channel {c}: initial history {yn1}/{yn2} != 0")
        if not loop and (lps or lyn1 or lyn2 or cpad):
            raise Fail(code, f"channel {c}: loop ps/hist1/hist2/pad {lps}/{lyn1}/{lyn2}/{cpad} != 0 without a loop")
        for k in range(8):
            c1, c2 = coefs[2 * k], coefs[2 * k + 1]
            if not (-2048 < c2 < 2048 and abs(c1) < 2048 - c2):
                raise Fail(code, f"channel {c}: coefficient pair {k} ({c1}, {c2}) is not a stable predictor")
        frames = data[dstart:dstart + ch_bytes]
        if not silent and not any(coefs):
            raise Fail(code, f"channel {c}: all DSP coefficients are zero in a non-silent stream")
        if ps != frames[0]:
            raise Fail(code, f"channel {c}: initial ps 0x{ps:02X} != first frame header 0x{frames[0]:02X}")
        bad = next((i for i in range(0, ch_bytes, 8) if frames[i] & 0x80), None)
        if bad is not None:
            raise Fail(code, f"channel {c}: frame {bad // 8} header 0x{frames[bad]:02X} has predictor index > 7")
        if loop:
            want_ps = frames[loop_start // 14 * 8]
            dec = decode_dsp_adpcm(frames, coefs, loop_start, yn1, yn2) if loop_start else []
            want = (want_ps, dec[loop_start - 1] if loop_start >= 1 else 0,
                    dec[loop_start - 2] if loop_start >= 2 else 0, 0)
            if (lps, lyn1, lyn2, cpad) != want:
                raise Fail(code, f"channel {c}: loop ps/hist1/hist2/pad {lps:#x}/{lyn1}/{lyn2}/{cpad} != "
                                 f"{want[0]:#x}/{want[1]}/{want[2]}/0 recomputed at loop start {loop_start}")
        chans.append((frames, coefs, yn1, yn2))
    return {"channels": ch, "rate": rate, "samples": samples, "silent": silent,
            "loop_start": loop_start if loop else None, "chans": chans}


def decode_dsp_adpcm(frames: bytes, coefs: tuple, samples: int, yn1: int = 0, yn2: int = 0) -> list[int]:
    """Nintendo DSP-ADPCM -> s16 samples (independent of the generator's encoder)."""
    out: list[int] = []
    h1, h2 = yn1, yn2
    for f in range(0, len(frames), 8):
        hdr = frames[f]
        c1, c2 = coefs[2 * ((hdr >> 4) & 7)], coefs[2 * ((hdr >> 4) & 7) + 1]
        scale = 1 << (hdr & 0xF)
        for i in range(14):
            if len(out) == samples:
                return out
            byte = frames[f + 1 + i // 2]
            nib = byte >> 4 if i % 2 == 0 else byte & 0xF
            if nib >= 8:
                nib -= 16
            s = (((nib * scale) << 11) + 1024 + c1 * h1 + c2 * h2) >> 11
            s = -32768 if s < -32768 else (32767 if s > 32767 else s)
            out.append(s)
            h1, h2 = s, h1
    return out


def decode_bns(b: bytes, code: str = "BNS") -> tuple[int, list[list[int]]]:
    """BNS -> (sample rate, [s16 samples per channel]); the file is checked first."""
    s = check_bns(b, code)
    return s["rate"], [decode_dsp_adpcm(fr, co, s["samples"], y1, y2) for fr, co, y1, y2 in s["chans"]]


# ---------------------------------------------------------------------------
# DOL
# ---------------------------------------------------------------------------

def check_dol(b: bytes, code: str, max_addr: int = MEM1_HI) -> None:
    need(b, 0, 0x100, code, "DOL header")
    offs = struct.unpack_from(">18I", b, 0x00)
    addrs = struct.unpack_from(">18I", b, 0x48)
    sizes = struct.unpack_from(">18I", b, 0x90)
    bss_addr, bss_size, entry = struct.unpack_from(">III", b, 0xD8)
    if any(b[0xE4:0x100]):
        raise Fail(code, "DOL header padding is not zero")
    file_spans, mem_spans, entry_ok, ntext = [], [], False, 0
    for i in range(18):
        if sizes[i] == 0:
            continue
        o, a, s = offs[i], addrs[i], sizes[i]
        if o < 0x100 or o + s > len(b):
            raise Fail(code, f"section {i} file range [0x{o:X}, +0x{s:X}) out of bounds ({len(b)})")
        if a < MEM1_LO or a + s > max_addr:
            raise Fail(code, f"section {i} memory [0x{a:08X}, 0x{a + s:08X}) outside [0x{MEM1_LO:08X}, 0x{max_addr:08X})")
        file_spans.append((o, o + s))
        mem_spans.append((a, a + s))
        if i < 7:
            ntext += 1
            if a <= entry < a + s:
                entry_ok = True
    if bss_size:
        if bss_addr < MEM1_LO or bss_addr + bss_size > max_addr:
            raise Fail(code, f"BSS [0x{bss_addr:08X}, +0x{bss_size:X}) outside [0x{MEM1_LO:08X}, 0x{max_addr:08X})")
    if ntext == 0 or not entry_ok:
        raise Fail(code, f"entry point 0x{entry:08X} is not inside a text section")
    for spans, what in ((file_spans, "file"), (mem_spans, "memory")):
        spans.sort()
        for (a0, a1), (b0, _) in zip(spans, spans[1:]):
            if b0 < a1:
                raise Fail(code, f"DOL sections overlap in {what}")


def exact_string_count(b: bytes, s: bytes) -> int:
    """Occurrences of s as a whole C string (preceded by a non-path byte, followed by NUL)."""
    path_chars = set(b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./:-")
    n, i = 0, b.find(s)
    while i >= 0:
        if (i == 0 or b[i - 1] not in path_chars) and b[i + len(s):i + len(s) + 1] == b"\0":
            n += 1
        i = b.find(s, i + 1)
    return n


# ---------------------------------------------------------------------------
# V1-V6 (+ V7 name hygiene) on the WAD bytes
# ---------------------------------------------------------------------------

def validate_wad_bytes(wad: bytes, wad_name: str | None = None, spec: dict | None = None,
                       info: list | None = None, info_sound: bool = False, *,
                       expected_title: int = TITLE_ID, sound_cap: int = SOUND_CAP) -> list[tuple[str, str]]:
    """Run V1-V6 and the V7 name check. Returns [(code, message)] failures (empty = pass).
    spec: spec_expectations() of the design the banner was built from (optional, stricter V5).
    info_sound: also append the "V5 sound: ..." line to info (main() does; off by default so
    callers that compare the info list keep their exact lines)."""
    if expected_title not in (TITLE_ID, TEST_TITLE_ID):
        raise ValueError("expected title must be CVXR or the explicit CVXT test title")
    if not 0 < sound_cap <= OPENING_BNR_CAP:
        raise ValueError(f"sound cap must be within 1..{OPENING_BNR_CAP}")
    fails: list[tuple[str, str]] = []

    def err(code: str, msg: str) -> None:
        fails.append((code, msg))

    def guarded(fn, *a):
        try:
            return fn(*a)
        except Fail as e:
            err(e.code, e.msg)
        except (struct.error, ValueError, IndexError, UnicodeDecodeError) as e:  # defensive
            err("PARSE", f"{fn.__name__}: {type(e).__name__}: {e}")
        return None

    # ---------------- V1 container ----------------
    if len(wad) < 0x40:
        return [("V1.size", f"file is only {len(wad)} bytes")]
    if wad[:8] != bytes.fromhex("0000002049730000"):
        err("V1.magic", "header does not start 00 00 00 20 49 73 00 00")
    cert_sz, crl_sz, tik_sz, tmd_sz, content_sz, meta_sz = struct.unpack_from(">6I", wad, 8)
    if any(wad[0x20:0x40]):
        err("V1.header", "header padding 0x20-0x40 is not zero")
    if tik_sz != TICKET_SIZE:
        err("V1.ticket_size", f"ticket size 0x{tik_sz:X} != 0x{TICKET_SIZE:X}")
    if tmd_sz != TMD_SIZE:
        err("V1.tmd_size", f"TMD size 0x{tmd_sz:X} != 0x{TMD_SIZE:X} (0x1E4 + 0x24 x 3)")
    if crl_sz or meta_sz:
        err("V1.sections", f"CRL size {crl_sz} / meta size {meta_sz} must be 0")
    cert_off = 0x40
    crl_off = align(cert_off + cert_sz, 0x40)
    tik_off = align(crl_off + crl_sz, 0x40)
    tmd_off = align(tik_off + tik_sz, 0x40)
    content_off = align(tmd_off + tmd_sz, 0x40)
    expected_len = align(align(content_off + align(content_sz, 16), 0x40) + meta_sz, 0x40)
    if len(wad) != expected_len:
        err("V1.length", f"file length {len(wad)} != {expected_len} computed from the header")
    if len(wad) >= WAD_MAX:
        err("V1.max", f"WAD is {len(wad)} bytes, cap is {WAD_MAX}")
    if content_off + content_sz > len(wad) or tmd_off + tmd_sz > len(wad):
        err("V1.bounds", "sections run past the end of the file")
        return fails
    chain = wad[cert_off:cert_off + cert_sz]
    if hashlib.sha1(chain).hexdigest() != CERT_CHAIN_SHA1:
        err("V1.certs", "certificate chain is not the expected retail CA/CP/XS chain")
    else:
        guarded(check_certs, chain)
    if tik_sz != TICKET_SIZE or tmd_sz != TMD_SIZE:
        return fails

    tik = wad[tik_off:tik_off + tik_sz]
    tmd = wad[tmd_off:tmd_off + tmd_sz]

    # ---------------- V2 TMD ----------------
    if len(tmd) < 0x1E4:
        err("V2.size", "TMD too short")
        return fails
    sig_type, = struct.unpack_from(">I", tmd, 0)
    if sig_type != 0x00010001:
        err("V2.sig_type", f"signature type 0x{sig_type:08X} != 0x00010001")
    if tmd[0x140:0x180].rstrip(b"\0") != b"Root-CA00000001-CP00000004" or any(tmd[0x104:0x140]):
        err("V2.issuer", "issuer is not Root-CA00000001-CP00000004 (or sig padding not zero)")
    if any(tmd[0x004:0x104]):
        err("V2.fakesign", "signature is not zeroed")
    if hashlib.sha1(tmd[0x140:]).digest()[0] != 0:
        err("V2.fakesign", "SHA-1 of the TMD body does not start with 00")
    if tmd[0x183] != 0:
        err("V2.vwii", f"vWii flag at 0x183 is {tmd[0x183]}")
    ios, tid, ttype = struct.unpack_from(">QQI", tmd, 0x184)
    if tid != expected_title:
        err("V2.title_id", f"title ID {tid:016X} != {expected_title:016X}")
    if (tid >> 32) in (0x00000001, 0x00010002, 0x00010008):
        err("V2.title_type", f"title ID type {tid >> 32:08X} is a system/hidden type")
    if ttype != 1:
        err("V2.type", f"title type field 0x194 = {ttype} != 1")
    if ios != IOS_TID:
        err("V2.ios", f"IOS {ios:016X} != {IOS_TID:016X} (IOS58)")
    region, = struct.unpack_from(">H", tmd, 0x19C)
    if region != 3:
        err("V2.region", f"region {region} != 3")
    access, = struct.unpack_from(">I", tmd, 0x1D8)
    if access != 1:
        err("V2.ahb", f"access rights 0x{access:08X} != 0x00000001 (exactly AHB, nothing else)")
    ncont, boot = struct.unpack_from(">HH", tmd, 0x1DE)
    if ncont != NUM_CONTENTS:
        err("V2.contents", f"{ncont} contents != {NUM_CONTENTS}")
        return fails
    if boot != 1:
        err("V2.boot_index", f"boot index {boot} != 1")
    records = []
    for i in range(ncont):
        cid, idx, ctype, csize, chash = struct.unpack_from(">IHHQ20s", tmd, 0x1E4 + 0x24 * i)
        if idx != i or cid != i:
            err("V2.records", f"record {i}: content id {cid} / index {idx}, expected {i}/{i}")
        if ctype != 0x0001:
            err("V2.records", f"record {i}: type 0x{ctype:04X} != 0x0001")
        records.append((csize, chash))

    # ---------------- V3 ticket ----------------
    if any(tik[0x004:0x140]):
        err("V3.fakesign", "ticket signature/padding is not zeroed")
    if struct.unpack_from(">I", tik, 0)[0] != 0x00010001:
        err("V3.sig_type", "ticket signature type != 0x00010001")
    if tik[0x140:0x180].rstrip(b"\0") != b"Root-CA00000001-XS00000003":
        err("V3.issuer", "ticket issuer is not Root-CA00000001-XS00000003")
    if hashlib.sha1(tik[0x140:]).digest()[0] != 0:
        err("V3.fakesign", "SHA-1 of the ticket body does not start with 00")
    if tik[0x1BC] != 0:
        err("V3.version", f"ticket version {tik[0x1BC]} != 0")
    tik_tid, = struct.unpack_from(">Q", tik, 0x1DC)
    if tik_tid != tid or tik_tid != expected_title:
        err("V3.title_id", f"ticket title ID {tik_tid:016X} != TMD/expected")
    ckey_index = tik[0x1F1]
    if ckey_index != 0:
        err("V3.common_key_index", f"common key index {ckey_index} != 0")
    console, = struct.unpack_from(">I", tik, 0x1D8)
    if console != 0:
        err("V3.console_id", f"console ID 0x{console:08X} != 0")
    for i in range(8):
        ltype, lmax = struct.unpack_from(">II", tik, 0x264 + 8 * i)
        if ltype or lmax:
            err("V3.limits", f"limit entry {i} is type {ltype} max {lmax} (limits must be disabled)")
    for i in range(ncont):
        if not tik[0x222 + i // 8] & (0x80 >> (i % 8)):
            err("V3.access", f"content {i} not allowed by the ticket access mask")

    from libWiiPy.title import decrypt_title_key, decrypt_content   # decryption only
    title_key = decrypt_title_key(tik[0x1BF:0x1CF], ckey_index, struct.pack(">Q", tik_tid))
    seed = b"CVXT-titlekey-v1" if expected_title == TEST_TITLE_ID else b"CVXR-titlekey-v1"
    expected_key = hashlib.sha1(seed).digest()[:16] if expected_title == TEST_TITLE_ID else EXPECTED_TITLE_KEY
    if title_key != expected_key:
        err("V3.title_key", f"decrypted title key is not SHA1('{seed.decode()}')[:16]")
    contents = []
    cur = content_off
    region_end = content_off + content_sz
    for i, (csize, chash) in enumerate(records):
        enc_len = align(csize, 16)
        if cur + enc_len > len(wad) or (i < ncont - 1 and cur + align(csize, 0x40) > region_end):
            err("V2.content_bounds", f"content {i} (size {csize}) runs past the content region")
            return fails
        dec = decrypt_content(wad[cur:cur + enc_len], title_key, i, csize)
        if len(dec) != csize:
            err("V2.content_size", f"content {i} decrypted to {len(dec)} bytes != {csize}")
        if hashlib.sha1(dec).digest() != chash:
            err("V2.content_sha1", f"content {i} SHA-1 does not match its TMD record")
        contents.append(dec)
        cur += align(csize, 0x40)
    expected_content_sz = sum(align(r[0], 0x40) for r in records[:-1]) + records[-1][0]
    if content_sz != expected_content_sz:
        err("V1.content_size", f"header content size {content_sz} != {expected_content_sz}")

    # ---------------- V4 IMET ----------------
    banner = contents[0]
    if len(banner) > OPENING_BNR_CAP:
        err("V4.cap", f"opening.bnr (content 0) is {len(banner)} bytes, cap {OPENING_BNR_CAP} "
                      "(our conservative banner size limit)")
    outer = guarded(check_imet, banner)
    # ---------------- V5 inner files ----------------
    if outer is not None:
        for kind in ("icon", "banner"):
            filt = guarded(check_layout_bin, outer[f"meta/{kind}.bin"], kind, spec[kind] if spec else None)
            if info is not None and filt:
                info.append(f"V5 {kind} filter: {filt}")
        sound = guarded(check_sound_bin, outer["meta/sound.bin"], bool(spec and spec.get("sound")), sound_cap,
                        spec.get("sound_loop") if spec else ANY_LOOP)
        if info is not None and info_sound and sound:
            info.append(sound)
        for path in outer:
            if "minecraft" in path.lower():
                err("V7.names", f"archive path {path} contains 'Minecraft'")
    if banner[IMET_MAGIC_OFF:IMET_MAGIC_OFF + 4] == b"IMET":
        for li in range(10):
            raw = banner[0x9C + 0x54 * li:0x9C + 0x54 * (li + 1)]
            if "minecraft" in raw.decode("utf-16-be", "replace").lower():
                err("V7.names", f"IMET name {li} contains 'Minecraft'")
    if wad_name and "minecraft" in wad_name.lower():
        err("V7.names", f"WAD file name {wad_name} contains 'Minecraft'")

    # ---------------- V6 DOLs ----------------
    guarded(check_dol, contents[1], "V6.nandloader")
    guarded(check_dol, contents[2], "V6.forwarder", FWD_MAX_ADDR)
    fwd = contents[2]
    if fwd.count(b"CVXFWD_") != 1:
        err("V6.build_id", f"'CVXFWD_' occurs {fwd.count(b'CVXFWD_')} times in the forwarder, expected 1")
    for s in (ARGV0_SD, ARGV0_USB):
        if exact_string_count(fwd, s) < 1:
            err("V6.argv0", f"exact argv0 string {s.decode()} not found in the forwarder")
    if b"usb1" in fwd:
        err("V6.usb1", "forwarder contains 'usb1'")
    return fails


def check_certs(chain: bytes) -> None:
    """Walk the CA/CP/XS certificates: signature, padding to 0x40, issuer, key type, name, key."""
    code = "V1.certs"
    found, p = [], 0
    while p < len(chain):
        sig_type = rd("I", chain, p, code, "cert signature type")
        sig_len = {0x00010000: 0x200, 0x00010001: 0x100, 0x00010002: 0x3C}.get(sig_type)
        if sig_len is None:
            raise Fail(code, f"unknown cert signature type 0x{sig_type:08X}")
        body = align(p + 4 + sig_len, 0x40)
        key_type = rd("I", chain, body + 0x40, code, "cert key type")
        key_len = {0: 0x238, 1: 0x138, 2: 0x78}.get(key_type)
        if key_len is None:
            raise Fail(code, f"unknown cert key type {key_type}")
        need(chain, body, 0x88 + key_len, code, "cert body")
        issuer = chain[body:body + 0x40].split(b"\0")[0].decode("ascii", "replace")
        name = chain[body + 0x44:body + 0x84].split(b"\0")[0].decode("ascii", "replace")
        found.append((issuer, name))
        p = body + 0x88 + key_len
    want = [("Root", "CA00000001"), ("Root-CA00000001", "CP00000004"), ("Root-CA00000001", "XS00000003")]
    if found != want or p != len(chain):
        raise Fail(code, f"cert chain {found} != {want}")


def check_imet(c0: bytes) -> dict[str, bytes]:
    code = "V4"
    need(c0, 0, IMET_U8_OFF, code, "IMET block")
    if any(c0[:IMET_MAGIC_OFF]):
        raise Fail("V4.lead", "bytes before the IMET magic (0x00-0x80) are not zero")
    magic, hashsize, ver = rd("4sII", c0, IMET_MAGIC_OFF, code, "IMET")
    if magic != b"IMET":
        raise Fail("V4.magic", f"no IMET magic at 0x{IMET_MAGIC_OFF:X}")
    if hashsize != 0x600 or ver != 3:
        raise Fail("V4.header", f"hashsize 0x{hashsize:X} version {ver} (expected 0x600, 3)")
    sizes = rd("3I", c0, 0x8C, code, "IMET sizes")
    flags = rd("I", c0, 0x98, code, "IMET flags")
    if flags:
        raise Fail("V4.flags", f"IMET flags 0x{flags:08X} != 0")
    for li in range(10):
        raw = c0[0x9C + 0x54 * li:0x9C + 0x54 * (li + 1)]
        units = [raw[j:j + 2] for j in range(0, 0x54, 2)]
        end = units.index(b"\0\0") if b"\0\0" in units else -1
        if end < 0 or any(raw[2 * end:]):
            raise Fail("V4.names", f"name {li} is not NUL-terminated/zero-padded UTF-16BE")
        name = raw[:2 * end].decode("utf-16-be")
        if li == 1 and name != CHANNEL_NAME:
            raise Fail("V4.names", f"English name {name!r} != {CHANNEL_NAME!r}")
    if any(c0[0x9C + 0x54 * 10:IMET_MD5_OFF]):
        raise Fail("V4.padding", "IMET padding before the MD5 is not zero")
    block = bytearray(c0[IMET_HASH_START:IMET_HASH_END])
    stored = bytes(block[-16:])
    block[-16:] = b"\0" * 16
    if hashlib.md5(block).digest() != stored:
        raise Fail("V4.md5", "IMET MD5 over [0x40, 0x640) does not recompute")
    u8 = c0[IMET_U8_OFF:]
    files, dirs, end = parse_u8(u8, "V4.u8", "opening.bnr U8")
    if set(files) != {"meta/banner.bin", "meta/icon.bin", "meta/sound.bin"} or dirs != {"meta"}:
        raise Fail("V4.u8", f"outer U8 holds {sorted(dirs | set(files))}, expected exactly meta/{{banner,icon,sound}}.bin")
    if align(end, 0x20) != len(u8) or any(u8[end:]):
        raise Fail("V4.u8", f"{len(u8) - end} trailing bytes after the U8 data")
    # IMET sizes = IMD5 payload sizes (U8 file minus the 0x20-byte IMD5 header), as Nintendo's
    # banners do; counting the wrapper silences the banner sound in the System Menu.
    want = tuple(len(files[f"meta/{n}.bin"]) - 0x20 for n in ("icon", "banner", "sound"))
    if tuple(sizes) != want:
        raise Fail("V4.sizes", f"IMET sizes {sizes} != IMD5 payload sizes {want}")
    return files


def unwrap_imd5(b: bytes, code: str) -> bytes:
    magic, size = rd("4sI", b, 0, code, "IMD5")
    if magic != b"IMD5":
        raise Fail(code, f"bad IMD5 magic {magic!r}")
    if size != len(b) - 0x20 or any(b[8:0x10]):
        raise Fail(code, f"IMD5 size {size} != {len(b) - 0x20} or padding not zero")
    payload = b[0x20:]
    if hashlib.md5(payload).digest() != b[0x10:0x20]:
        raise Fail(code, "IMD5 MD5 does not recompute")
    return payload


def check_layout_bin(b: bytes, kind: str, exp: dict | None = None) -> str:
    """exp (optional, from --spec): {"frames", "textures": {tpl name: (w, h)}, "panes": set}.
    Returns the layout's texture filter, "linear" or "nearest"."""
    code = f"V5.{kind}"
    cap = LAYOUTS[kind][2]
    if len(b) >= cap:
        raise Fail(f"{code}.cap", f"{kind}.bin is {len(b)} bytes, cap {cap}")
    payload = unwrap_imd5(b, f"{code}.imd5")
    if payload[:4] != bytes.fromhex("55AA382D"):
        raise Fail(f"{code}.u8", "payload is not an uncompressed U8 (LZ77 is not allowed)")
    files, dirs, end = parse_u8(payload, f"{code}.u8", f"{kind}.bin U8")
    bad_case = [p for p in sorted(dirs | set(files)) if p != p.lower()]
    if bad_case:
        raise Fail(f"{code}.names", f"names must be lower case: {bad_case}")
    lyt_path, anim_path = f"arc/blyt/{kind}.brlyt", f"arc/anim/{kind}.brlan"
    for p in (lyt_path, anim_path):
        if p not in files:
            raise Fail(f"{code}.names", f"missing {p} (have {sorted(files)})")
    layout = check_brlyt(files[lyt_path], kind, f"{code}.brlyt")
    for t in layout["textures"]:
        if f"arc/timg/{t}" not in files:
            raise Fail(f"{code}.tpl_missing", f"layout texture {t} has no arc/timg/{t}")
    timg = {f"arc/timg/{t}" for t in layout["textures"]}
    expected = {lyt_path, anim_path} | timg
    if set(files) != expected or dirs != {"arc", "arc/anim", "arc/blyt", "arc/timg"}:
        raise Fail(f"{code}.names", f"files {sorted(files)} != expected {sorted(expected)}")
    if exp is not None:
        if set(layout["textures"]) != set(exp["textures"]):
            raise Fail(f"{code}.spec", f"textures {sorted(layout['textures'])} != spec {sorted(exp['textures'])}")
        if set(layout["panes"]) != exp["panes"] | {"RootPane"}:
            raise Fail(f"{code}.spec", f"panes {sorted(layout['panes'])} != spec {sorted(exp['panes'])} + RootPane")
    check_brlan(files[anim_path], layout, set(layout["textures"]), f"{code}.brlan",
                exp["frames"] if exp is not None else None)
    dims = {}
    for t in layout["textures"]:
        dims[t] = check_tpl(files[f"arc/timg/{t}"], f"{code}.tpl", exp["textures"][t] if exp is not None else None)
    for mname, maps in layout["maps"].items():
        for tex_idx, ws, wt, mag in maps:
            t = layout["textures"][tex_idx]
            w, h, tws, twt, tflt = dims[t]
            for wrap, side, axis in ((ws, w, "S"), (wt, h, "T")):
                if wrap and side & (side - 1):
                    raise Fail(f"{code}.wrap", f"material {mname}: wrap {axis} {wrap} on {t} needs a power-of-two side, got {side}")
            if (ws, wt) != (tws, twt):
                raise Fail(f"{code}.wrap", f"material {mname} wrap {ws}/{wt} != {t} header wrap {tws}/{twt}")
    # One filter per layout: linear = every material mag bit 0 and every TPL header 1/1;
    # nearest = every material mag bit 1 and every TPL header 0/0. A mix fails.
    mags = {m[3] for maps in layout["maps"].values() for m in maps}
    tpls = {d[4] for d in dims.values()}
    if (mags, tpls) == ({0}, {1}):
        return "linear"
    if (mags, tpls) == ({1}, {0}):
        return "nearest"
    raise Fail(f"{code}.filter", f"mixed texture filters: material mag bits {sorted(mags)}, TPL header filters "
                                 f"{sorted(tpls)} (need all linear = 0 / 1, or all nearest = 1 / 0)")


def spec_expectations(path: str) -> dict:
    """Independent reader for a designer spec.json (d1 list style or d2 dict style)."""
    import json
    with open(path, encoding="utf-8") as fh:
        spec = json.load(fh)
    out = {}
    for kind in ("icon", "banner"):
        L = spec[kind]
        tex = L["textures"]
        items = tex.items() if isinstance(tex, dict) else ((t["name"], t) for t in tex)
        textures = {}
        for name, t in items:
            stem = os.path.basename(name)
            stem = stem[:-4] if stem.lower().endswith(".png") else stem
            textures[stem + ".tpl"] = tuple(t["size"])
        out[kind] = {"frames": int(L["loop_frames"]), "textures": textures,
                     "panes": {p["name"] for p in L["panes"]}}
    out["sound"] = "sound" in spec        # a named sound must not come out as silence
    # the BNS must loop exactly when the spec's sound names a loop_start, and from that sample
    # (same rule as the generator: a present loop_start must be an int >= 0; false, 0.0, null,
    # strings are refused, reported by check_sound_bin as V5.sound.loop)
    snd = spec.get("sound")
    out["sound_loop"] = None
    if isinstance(snd, dict) and "loop_start" in snd:
        v = snd["loop_start"]
        out["sound_loop"] = v if type(v) is int and v >= 0 else BadSpecLoop(v)
    return out


ANY_LOOP = object()   # no spec: a loop is allowed (check_bns still checks its fields)


class BadSpecLoop:
    """A spec loop_start that is not a whole number >= 0 (never matches any BNS)."""
    def __init__(self, value):
        self.value = value


def check_sound_bin(b: bytes, want_sound: bool = False, sound_cap: int = SOUND_CAP, want_loop=ANY_LOOP) -> str:
    """Returns the info line. want_sound (spec names a "sound"): the stream must decode to non-silence.
    want_loop (from --spec): None = the BNS must not loop; a number = it must loop from that sample."""
    if len(b) >= sound_cap:
        raise Fail("V5.sound.cap", f"sound.bin is {len(b)} bytes, cap {sound_cap}")
    payload = unwrap_imd5(b, "V5.sound.imd5")
    s = check_bns(payload, "V5.sound.bns")
    if want_sound and (s["silent"] or not any(any(c) for c in decode_bns(payload, "V5.sound.bns")[1])):
        raise Fail("V5.sound.silent", "the spec names a sound, but sound.bin decodes to silence")
    if isinstance(want_loop, BadSpecLoop):
        raise Fail("V5.sound.loop", f"spec loop_start {want_loop.value!r} must be a whole number of samples >= 0")
    if want_loop is not ANY_LOOP and s["loop_start"] != want_loop:
        raise Fail("V5.sound.loop", f"BNS loop start {s['loop_start']} != spec loop_start {want_loop} "
                                    "(None = no loop)")
    if s["silent"]:
        return "V5 sound: silence"
    loop = "" if s["loop_start"] is None else f", loop from sample {s['loop_start']}"
    return (f"V5 sound: adpcm {'mono' if s['channels'] == 1 else 'stereo'} {s['samples']} samples "
            f"@ {s['rate']} Hz{loop}")


# ---------------------------------------------------------------------------
# V7: common-key scan and sd0 gate
# ---------------------------------------------------------------------------

def key_patterns(key: bytes) -> list[tuple[str, bytes, bool]]:
    """(label, needle, search lower-cased data). Labels never contain key material."""
    pats = [("raw", key, False), ("hex", key.hex().encode(), True)]
    for k in range(3):
        bits_total = (k + len(key)) * 8
        first = math.ceil(8 * k / 6)
        last = (bits_total - 6) // 6
        for label, enc in (("base64", base64.b64encode), ("base64url", base64.urlsafe_b64encode)):
            core = enc(b"\0" * k + key)[first:last + 1]
            pats.append((f"{label}@{k}", core, False))
    return pats


def scan_for_keys(roots: list[str], keys: dict[str, bytes], excludes: list[str]) -> tuple[list[tuple[str, str]], int]:
    """Returns ([(file, 'key-name/encoding')], files scanned). Never returns key bytes."""
    patterns = [(f"{kn}/{label}", needle, low) for kn, key in keys.items() for label, needle, low in key_patterns(key)]
    overlap = max(len(p[1]) for p in patterns)
    ex = [os.path.normcase(os.path.realpath(e)) for e in excludes]

    def excluded(path: str) -> bool:
        rp = os.path.normcase(os.path.realpath(path))
        return any(rp == e or rp.startswith(e + os.sep) for e in ex)

    hits, scanned = [], 0
    for root in roots:
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames[:] = sorted(d for d in dirnames if not excluded(os.path.join(dirpath, d)))
            for fn in sorted(filenames):
                path = os.path.join(dirpath, fn)
                if excluded(path) or not os.path.isfile(path):
                    continue
                scanned += 1
                found = set()
                with open(path, "rb") as fh:
                    tail = b""
                    while True:
                        chunk = fh.read(1 << 20)
                        if not chunk:
                            break
                        window = tail + chunk
                        lowered = window.lower()
                        for label, needle, low in patterns:
                            if label not in found and needle in (lowered if low else window):
                                found.add(label)
                        tail = window[-overlap:]
                hits.extend((path, label) for label in sorted(found))
    return hits, scanned


def run_sd0_gate(elf: str, nm: str | None) -> tuple[bool, str]:
    repo = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
    script = os.path.join(repo, "tools", "check_sd0_dma_buffer.sh")
    sh = shutil.which("sh")
    if not sh or not os.path.isfile(script):
        return False, f"cannot run the gate (sh={sh}, script exists={os.path.isfile(script)})"
    cmd = [sh, script, elf] + ([nm] if nm else [])
    p = subprocess.run(cmd, capture_output=True, text=True)
    out = (p.stdout + p.stderr).strip().replace("\n", " | ")
    return p.returncode == 0, f"exit {p.returncode}: {out}"


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Strict CavEX: ReCrafted channel WAD validator (V1-V7).")
    ap.add_argument("wad")
    ap.add_argument("--scan", action="append", default=[], help="folder to scan for common-key bytes (repeatable)")
    ap.add_argument("--exclude", action="append", default=[], help="path excluded from the key scan (repeatable)")
    ap.add_argument("--spec", help="designer spec.json the banner was built from (checks textures/panes/loop)")
    ap.add_argument("--title", choices=("CVXR", "CVXT"), default="CVXR", help="CVXT is an opt-in test expectation")
    ap.add_argument("--sound-cap", type=int, default=SOUND_CAP, help="opt-in test sound.bin cap; whole banner cap stays fixed")
    ap.add_argument("--forwarder-elf", help="linked forwarder .elf for tools/check_sd0_dma_buffer.sh")
    ap.add_argument("--nm", help="powerpc-eabi-nm for the sd0 gate")
    ap.add_argument("--skip-sd0-gate", action="store_true",
                    help="do not run the sd0 gate (reported as NOT RUN; only for dummy-DOL tests)")
    ap.add_argument("--skip-key-scan", action="store_true", help="do not scan folders (reported as NOT RUN)")
    args = ap.parse_args(argv)

    with open(args.wad, "rb") as fh:
        wad = fh.read()
    spec = spec_expectations(args.spec) if args.spec else None
    info: list[str] = []
    failures = validate_wad_bytes(wad, wad_name=os.path.basename(args.wad), spec=spec, info=info, info_sound=True,
                                  expected_title=TEST_TITLE_ID if args.title == "CVXT" else TITLE_ID,
                                  sound_cap=args.sound_cap)
    for line in info:
        print(line)
    groups = ["V1", "V2", "V3", "V4", "V5", "V6"]
    for g in groups:
        bad = [f for f in failures if f[0].startswith(g + ".") or f[0] == g]
        print(f"{'FAIL' if bad else 'PASS'} {g}")
    if any(f[0] == "PARSE" for f in failures):
        print("FAIL PARSE")

    not_run = []
    if args.skip_key_scan:
        not_run.append("V7.key_scan (--skip-key-scan)")
    else:
        if not args.scan:
            failures.append(("V7.key_scan", "no --scan folders given"))
        else:
            from libWiiPy.title.commonkeys import get_common_key   # key bytes stay in memory only
            keys = {"common": get_common_key(0), "korean": get_common_key(1), "vwii": get_common_key(2)}
            import libWiiPy
            excludes = list(args.exclude) + [os.path.dirname(os.path.abspath(libWiiPy.__file__))]
            hits, scanned = scan_for_keys(args.scan, keys, excludes)
            del keys
            print(f"V7 key scan: {scanned} files under {args.scan}; excluded {excludes}")
            for path, label in hits:
                failures.append(("V7.key_scan", f"{path}: matches {label}"))
    if args.skip_sd0_gate:
        not_run.append("V7.sd0_gate (--skip-sd0-gate)")
    elif not args.forwarder_elf:
        failures.append(("V7.sd0_gate", "no --forwarder-elf given (fail closed)"))
    else:
        ok, detail = run_sd0_gate(args.forwarder_elf, args.nm)
        print(f"V7 sd0 gate: {detail}")
        if not ok:
            failures.append(("V7.sd0_gate", detail))
    v7_bad = [f for f in failures if f[0].startswith("V7")]
    print(f"{'FAIL' if v7_bad else 'PASS'} V7" + (f" (NOT RUN: {', '.join(not_run)})" if not_run else ""))

    if failures:
        print(f"\nRESULT: FAIL ({len(failures)} failure(s))")
        for code, msg in failures:
            print(f"  FAIL {code}: {msg}")
        return 1
    print("\nRESULT: PASS" + (" (with NOT RUN items above)" if not_run else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
