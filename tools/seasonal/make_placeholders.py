"""Write the SEASONAL PLACEHOLDER Christmas chest tiles (16x16 RGBA PNGs).

Original, generated here (CC0), deliberately plain: a red box with a gold
ribbon, a darker rim, and a 2x2 magenta corner mark so a placeholder is never
mistaken for final art. Replaced by the SEASONAL-ART vote.
Usage: python make_placeholders.py <out_dir>
"""
import struct
import sys
import zlib
from pathlib import Path

RED = (178, 34, 34, 255)
RIM = (110, 18, 18, 255)
GOLD = (230, 190, 60, 255)
LATCH = (200, 200, 210, 255)
MARK = (255, 0, 255, 255)


def png(path, px):
    raw = b"".join(b"\x00" + b"".join(bytes(p) for p in row) for row in px)

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 16, 16, 8, 6, 0, 0, 0))
    data += chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")
    path.write_bytes(data)


def tile(kind):
    px = [[RED for _ in range(16)] for _ in range(16)]
    for i in range(16):
        px[0][i] = px[15][i] = px[i][0] = px[i][15] = RIM
    if kind == "top":  # ribbon cross
        for i in range(16):
            for w in (7, 8):
                px[w][i] = px[i][w] = GOLD
    elif kind in ("side", "back_l", "back_r"):
        for i in range(16):
            px[5][i] = GOLD  # lid seam ribbon
        col = {"side": (7, 8), "back_l": (15,), "back_r": (0,)}[kind]
        for i in range(16):
            for c in col:
                px[i][c] = GOLD
    else:  # fronts: ribbon + latch
        for i in range(16):
            px[5][i] = GOLD
        col = {"front": (7, 8), "front_l": (15,), "front_r": (0,)}[kind]
        for i in range(16):
            for c in col:
                px[i][c] = GOLD
        lx = {"front": (7, 8), "front_l": (14, 15), "front_r": (0, 1)}[kind]
        for y in (4, 5, 6, 7):
            for x in lx:
                px[y][x] = LATCH
    for y in (1, 2):
        for x in (1, 2):
            px[y][x] = MARK
    return px


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    kinds = {25: "top", 26: "side", 27: "front", 41: "front_l", 42: "front_r",
             57: "back_l", 58: "back_r"}
    for idx, kind in kinds.items():
        png(out / f"christmas_{idx}.png", tile(kind))


if __name__ == "__main__":
    main()
