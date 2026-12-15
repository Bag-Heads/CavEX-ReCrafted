# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for the channel banner generator, WAD packer and strict WAD validator.

Run with the channel venv (libWiiPy installed there):
    channel/.venv/Scripts/python -m unittest discover -s channel/tests -v     (Windows)
    channel/.venv/bin/python -m unittest discover -s channel/tests -v         (POSIX)

Builds a WAD from small generated dummy DOLs (valid DOL headers) and the real
banner, checks that it validates, then checks that every negative mutation FAILS
with the expected check code. The cert chain comes from channel/.certcache/. The tests
never fetch it: if the cache is missing they are SKIPPED with a message (run pack_wad.py
once, which fetches it from NUS, then rerun).

No real common key is written anywhere: the V7 scanner self-test plants a FAKE
random key in a temp folder.
"""
from __future__ import annotations

import base64
import contextlib
import io
import os
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
CHANNEL = os.path.normpath(os.path.join(HERE, ".."))
REPO = os.path.normpath(os.path.join(CHANNEL, ".."))
sys.path.insert(0, os.path.join(CHANNEL, "banner"))
sys.path.insert(0, os.path.join(CHANNEL, "tools"))

import mkbanner      # noqa: E402
import pack_wad      # noqa: E402
import validate_wad  # noqa: E402

ICON = os.path.join(REPO, "icon.png")
DESIGNS = os.environ.get("CVX_BANNER_DESIGNS", os.path.join(CHANNEL, "banner", "designs"))
CERTCACHE = os.path.join(CHANNEL, ".certcache")
SPECS = {d: os.path.join(DESIGNS, d, "spec.json") for d in ("d1", "d2")}


def make_dol(text: bytes, load_addr: int) -> bytes:
    """Minimal valid DOL: one text section at load_addr, entry at its start."""
    text = text + b"\0" * (-len(text) % 32)
    hdr = bytearray(0x100)
    struct.pack_into(">I", hdr, 0x00, 0x100)          # text0 file offset
    struct.pack_into(">I", hdr, 0x48, load_addr)      # text0 address
    struct.pack_into(">I", hdr, 0x90, len(text))      # text0 size
    struct.pack_into(">I", hdr, 0xE0, load_addr)      # entry point
    return bytes(hdr) + text


def dummy_forwarder() -> bytes:
    body = (b"\x48\x00\x00\x00"                        # b . (never run)
            + b"\0CVXFWD_dummy0000\0"
            + b"\0sd:/apps/cavex-recrafted/boot.dol\0"
            + b"\0usb:/apps/cavex-recrafted/boot.dol\0")
    return make_dol(body, 0x80004000)


def dummy_nandloader() -> bytes:
    return make_dol(b"\x48\x00\x00\x00" + b"nandloader-dummy\0", 0x80003400)


class ChannelWadTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.banner = mkbanner.build_opening_bnr(ICON)
        cls.nand = dummy_nandloader()
        cls.fwd = dummy_forwarder()
        if not os.path.isfile(os.path.join(CERTCACHE, pack_wad.CERT_CACHE_NAME)):
            raise unittest.SkipTest(f"cert chain not cached in {CERTCACHE}: run tools/pack_wad.py once "
                                    "(it fetches Nintendo's public chain from NUS), then rerun the tests")
        cls.chain = pack_wad.load_cert_chain(CERTCACHE, offline=True)
        cls.wad = pack_wad.build_wad([cls.banner, cls.nand, cls.fwd], cls.chain)

    def build(self, banner=None, **kw) -> bytes:
        return pack_wad.build_wad([banner if banner is not None else self.banner, self.nand, self.fwd],
                                  self.chain, **kw)

    def assertFailsWith(self, wad: bytes, code: str, spec: dict | None = None):
        fails = validate_wad.validate_wad_bytes(wad, spec=spec)
        self.assertTrue(fails, f"validator accepted a WAD that should fail with {code}")
        codes = [c for c, _ in fails]
        self.assertTrue(any(c == code or c.startswith(code + ".") for c in codes),
                        f"expected a {code} failure, got {fails}")

    # ---------------- positive ----------------
    def test_baseline_passes(self):
        self.assertEqual(validate_wad.validate_wad_bytes(self.wad, "CavEX-ReCrafted-channel.wad"), [])

    def test_deterministic(self):
        self.assertEqual(mkbanner.build_opening_bnr(ICON), self.banner)
        self.assertEqual(self.build(), self.wad)

    def test_cli_pack_then_validate(self):
        with tempfile.TemporaryDirectory() as tmp:
            paths = {}
            for name, data in (("opening.bnr", self.banner), ("nandloader.dol", self.nand),
                               ("forwarder.dol", self.fwd)):
                paths[name] = os.path.join(tmp, name)
                with open(paths[name], "wb") as fh:
                    fh.write(data)
            out = os.path.join(tmp, "CavEX-ReCrafted-channel.wad")
            with contextlib.redirect_stdout(io.StringIO()):
                rc = pack_wad.main(["--banner", paths["opening.bnr"], "--nandloader", paths["nandloader.dol"],
                                    "--forwarder", paths["forwarder.dol"], "-o", out,
                                    "--certcache", CERTCACHE, "--offline"])
            self.assertEqual(rc, 0)
            with open(out, "rb") as fh:
                self.assertEqual(fh.read(), self.wad)
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = validate_wad.main([out, "--scan", tmp, "--skip-sd0-gate"])
            self.assertEqual(rc, 0, buf.getvalue())
            self.assertIn("NOT RUN: V7.sd0_gate", buf.getvalue())
            # the sd0 gate is fail-closed when no ELF is given
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(validate_wad.main([out, "--scan", tmp]), 1)

    def test_pack_refuses_bad_input(self):
        with tempfile.TemporaryDirectory() as tmp:
            bad = bytearray(self.banner)
            bad[0x630] ^= 0xFF
            paths = []
            for name, data in (("opening.bnr", bytes(bad)), ("n.dol", self.nand), ("f.dol", self.fwd)):
                paths.append(os.path.join(tmp, name))
                with open(paths[-1], "wb") as fh:
                    fh.write(data)
            out = os.path.join(tmp, "x.wad")
            with contextlib.redirect_stdout(io.StringIO()):
                rc = pack_wad.main(["--banner", paths[0], "--nandloader", paths[1], "--forwarder", paths[2],
                                    "-o", out, "--certcache", CERTCACHE, "--offline"])
            self.assertEqual(rc, 9)
            self.assertFalse(os.path.exists(out))
            self.assertTrue(os.path.exists(os.path.join(tmp, "x-REFUSED.wad")))

    # ---------------- required negative mutations ----------------
    def test_capitalised_icon_brlyt_fails(self):
        banner = mkbanner.build_opening_bnr(ICON, overrides={"arc/blyt/icon.brlyt": "arc/blyt/Icon.brlyt"})
        self.assertFailsWith(self.build(banner), "V5.icon.names")

    def test_bad_imet_md5_fails(self):
        bad = bytearray(self.banner)
        bad[0x630] ^= 0x01
        self.assertFailsWith(self.build(bytes(bad)), "V4.md5")

    def test_ios_not_58_fails(self):
        self.assertFailsWith(self.build(tmd_fields={"ios": 0x0000000100000039}), "V2.ios")

    def test_ahb_off_fails(self):
        self.assertFailsWith(self.build(tmd_fields={"access": 0}), "V2.ahb")

    def test_access_rights_extra_bits_fail(self):
        self.assertFailsWith(self.build(tmd_fields={"access": 3}), "V2.ahb")      # AHB + DVD video

    def test_system_title_upper_00000001_fails(self):
        wad = self.build(tmd_fields={"title_id": 0x0000000143565852})
        self.assertFailsWith(wad, "V2.title_type")
        self.assertFailsWith(wad, "V2.title_id")

    def test_shared_content_type_fails(self):
        wad = self.build(tmd_fields={"content_types": (0x0001, 0x0001, 0x8001)})
        self.assertFailsWith(wad, "V2.records")

    def test_boot_index_not_1_fails(self):
        self.assertFailsWith(self.build(tmd_fields={"boot_index": 2}), "V2.boot_index")

    def test_system_title_type_fails(self):
        wad = self.build(tmd_fields={"title_id": 0x0001000243565852})
        self.assertFailsWith(wad, "V2.title_type")
        self.assertFailsWith(wad, "V2.title_id")

    def test_truncated_u8_fails(self):
        self.assertFailsWith(self.build(self.banner[:-0x200]), "V4.u8")

    def test_ticket_common_key_index_1_fails(self):
        self.assertFailsWith(self.build(ticket_fields={"common_key_index": 1}), "V3.common_key_index")

    def test_content_sha1_mismatch_fails(self):
        bad = bytearray(self.wad)
        bad[len(bad) - 0x80] ^= 0x01        # inside the last (forwarder) content's ciphertext
        self.assertFailsWith(bytes(bad), "V2.content_sha1")

    # ---------------- extra negatives ----------------
    def test_vwii_flag_fails(self):
        self.assertFailsWith(self.build(tmd_fields={"vwii": 1}), "V2.vwii")

    def test_console_id_fails(self):
        self.assertFailsWith(self.build(ticket_fields={"console_id": 0x12345678}), "V3.console_id")

    def test_forwarder_above_limit_fails(self):
        high = make_dol(dummy_forwarder()[0x100:], 0x81330000)
        wad = pack_wad.build_wad([self.banner, self.nand, high], self.chain)
        self.assertFailsWith(wad, "V6.forwarder")

    def test_forwarder_missing_argv_fails(self):
        fwd = make_dol(b"\x48\x00\x00\x00\0CVXFWD_x\0\0usb1:/apps/cavex-recrafted/boot.dol\0", 0x80004000)
        wad = pack_wad.build_wad([self.banner, self.nand, fwd], self.chain)
        self.assertFailsWith(wad, "V6.argv0")
        self.assertFailsWith(wad, "V6.usb1")

    def test_truncated_wad_fails(self):
        self.assertFailsWith(self.wad[:-0x40], "V1.length")

    def test_garbage_does_not_crash(self):
        for blob in (b"", b"\0" * 0x40, bytes(range(256)) * 64, self.wad[:0x900]):
            fails = validate_wad.validate_wad_bytes(blob)
            self.assertTrue(fails)

    def test_static_banner_unchanged(self):
        # the static mode must stay byte-identical to the first build (sha256 54fb34e1...6bee),
        # except the IMET payload-size fix (3 size bytes + the IMET MD5 at 0x630 changed).
        import hashlib
        self.assertEqual(hashlib.sha256(self.banner).hexdigest(),
                         "7d4e6d1cbd222bc39a3b5ea2da7e69c189cb41d1bd4433d89ae70d2479aca4ec")

    def test_corrupt_inner_layout_fails(self):
        # Corrupt the lyt1 width inside icon.brlyt; IMD5 + IMET are recomputed so only the layout
        # check can catch it.
        def hook(path, data):
            if path == "arc/blyt/icon.brlyt":
                return data.replace(struct.pack(">2f", 128.0, 96.0), struct.pack(">2f", 129.0, 96.0), 1)
            return data
        self.assertFailsWith(self.build(mkbanner.build_opening_bnr(ICON, file_hook=hook)), "V5.icon.brlyt")

    # ---------------- animated designs (--spec) ----------------
    def spec_wad(self, design: str, **kw) -> bytes:
        return self.build(mkbanner.build_opening_bnr(spec=SPECS[design], **kw))

    def test_designs_build_and_validate(self):
        for design in SPECS:
            with self.subTest(design=design):
                banner = mkbanner.build_opening_bnr(spec=SPECS[design])
                self.assertEqual(mkbanner.build_opening_bnr(spec=SPECS[design]), banner)   # deterministic
                wad = self.build(banner)
                exp = validate_wad.spec_expectations(SPECS[design])
                self.assertEqual(validate_wad.validate_wad_bytes(wad, "CavEX-ReCrafted-channel.wad", spec=exp), [])

    def test_design_spec_mismatch_fails(self):
        exp = validate_wad.spec_expectations(SPECS["d2"])
        fails = validate_wad.validate_wad_bytes(self.spec_wad("d1"), spec=exp)
        self.assertTrue(any(c.endswith(".spec") for c, _ in fails), fails)

    def test_missing_tpl_for_pane_fails(self):
        hook = lambda p, d: None if p == "arc/timg/tex_banner_logo_r.tpl" else d   # noqa: E731
        self.assertFailsWith(self.spec_wad("d1", file_hook=hook), "V5.banner.tpl_missing")

    def test_brlan_key_beyond_loop_fails(self):
        def hook(path, data):
            if path == "arc/anim/banner.brlan":
                i = data.rfind(struct.pack(">f", 480.0))
                self.assertGreater(i, 0)
                return data[:i] + struct.pack(">f", 490.0) + data[i + 4:]
            return data
        self.assertFailsWith(self.spec_wad("d1", file_hook=hook), "V5.banner.brlan.keys")

    # ---------------- pane and texture counts (our own caps: 12 panes, 10 textures) ----------------
    def d1_with_counts(self, tmp: str, panes: int, textures: int, kinds=("icon", "banner")) -> str:
        """Copy of design d1 padded to `panes` picture panes and `textures` textures per layout.
        The extra texture is 8x8 with transparent texels; every extra pane is larger than the
        layout, starts fully outside it at alpha 0, and has tx keys far below and above zero."""
        import json
        import shutil
        import zlib
        src = os.path.dirname(SPECS["d1"])
        for name in os.listdir(src):
            if name.endswith(".png"):
                shutil.copy(os.path.join(src, name), tmp)

        def chunk(tag: bytes, body: bytes) -> bytes:
            return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF)
        row = b"\0" + (b"\xF0\xF0\xF0\xFF" + b"\xF0\xF0\xF0\x00") * 4     # opaque / fully transparent texels
        png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 8, 8, 8, 6, 0, 0, 0))
               + chunk(b"IDAT", zlib.compress(row * 8)) + chunk(b"IEND", b""))
        with open(SPECS["d1"], encoding="utf-8") as fh:
            spec = json.load(fh)
        for kind in kinds:
            L = spec[kind]
            first_extra = len(L["textures"])
            for i in range(first_extra, textures):
                with open(os.path.join(tmp, f"tex_x{i}.png"), "wb") as fh:
                    fh.write(png)
                L["textures"].append({"name": f"tex_x{i}", "file": f"tex_x{i}.png", "size": [8, 8],
                                      "format": "RGB5A3", "wrap_s": "CLAMP", "wrap_t": "CLAMP"})
            for i in range(len(L["panes"]), panes):
                tex = L["textures"][first_extra + i % (textures - first_extra)] if textures > first_extra \
                    else L["textures"][0]
                L["panes"].append({"name": f"P_x{i}", "texture": tex["name"], "draw_order": 100 + i,
                                   "brlyt_translate": [-2000, 900], "size": [704, 464], "alpha": 0,
                                   "uv": {"u0": 0.0, "u1": 1.0, "v0": 0.0, "v1": 1.0}})
                L["tracks"].append({"pane": f"P_x{i}", "property": "tx", "interp": "linear", "keys": [
                    {"frame": 0, "value": -2000}, {"frame": 240, "value": -5000}, {"frame": 241, "value": 5000},
                    {"frame": 480, "value": -2000}]})
                L["tracks"].append({"pane": f"P_x{i}", "property": "alpha", "interp": "linear", "keys": [
                    {"frame": 0, "value": 0}, {"frame": 100, "value": 255}, {"frame": 200, "value": 0},
                    {"frame": 480, "value": 0}]})
        path = os.path.join(tmp, "spec.json")
        with open(path, "w", encoding="utf-8") as fh:
            json.dump(spec, fh)
        return path

    def test_12_panes_10_textures_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            spec = self.d1_with_counts(tmp, 12, 10)
            for kind, layout in mkbanner.load_spec(spec).items():
                self.assertEqual((len(layout["panes"]), len(layout["textures"])), (12, 10), kind)
            banner = mkbanner.build_opening_bnr(spec=spec)
            exp = validate_wad.spec_expectations(spec)
            self.assertEqual(len(exp["banner"]["panes"]), 12)
            self.assertEqual(len(exp["banner"]["textures"]), 10)
            self.assertEqual(validate_wad.validate_wad_bytes(self.build(banner), spec=exp), [])

    def over_cap_banner(self, tmp: str, panes: int, textures: int, cap_name: str) -> bytes:
        """The generator refuses the spec; with its own cap lifted it writes the file the
        validator must refuse."""
        spec = self.d1_with_counts(tmp, panes, textures, kinds=("banner",))
        with self.assertRaises(ValueError):
            mkbanner.build_opening_bnr(spec=spec)
        orig = getattr(mkbanner, cap_name)
        try:
            setattr(mkbanner, cap_name, orig + 1)
            return mkbanner.build_opening_bnr(spec=spec)
        finally:
            setattr(mkbanner, cap_name, orig)

    def test_13_panes_fail(self):
        with tempfile.TemporaryDirectory() as tmp:
            banner = self.over_cap_banner(tmp, 13, 10, "MAX_PANES")
            self.assertFailsWith(self.build(banner), "V5.banner.brlyt")

    def test_11_textures_fail(self):
        with tempfile.TemporaryDirectory() as tmp:
            banner = self.over_cap_banner(tmp, 12, 11, "MAX_TEXTURES")
            self.assertFailsWith(self.build(banner), "V5.banner.brlyt")

    # ---------------- texture filter option (default linear; "nearest" = mag filter only) ----------------
    def d1_with_filter(self, tmp: str, value) -> str:
        """Copy of design d1 with "filter": value in both layouts (value None = key left out)."""
        import json
        import shutil
        src = os.path.dirname(SPECS["d1"])
        for name in os.listdir(src):
            if name.endswith(".png"):
                shutil.copy(os.path.join(src, name), tmp)
        with open(SPECS["d1"], encoding="utf-8") as fh:
            spec = json.load(fh)
        if value is not None:
            for kind in ("icon", "banner"):
                spec[kind]["filter"] = value
        path = os.path.join(tmp, "spec.json")
        with open(path, "w", encoding="utf-8") as fh:
            json.dump(spec, fh)
        return path

    @staticmethod
    def first_tex_map(brlyt: bytes) -> int:
        """Offset of the first material's tex map entry (u16 texture, wrapS byte, wrapT byte)."""
        i = brlyt.index(b"mat1")
        return i + struct.unpack(">I", brlyt[i + 0x0C:i + 0x10])[0] + 0x40

    def test_default_filter_bytes_unchanged(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(mkbanner.build_opening_bnr(spec=self.d1_with_filter(tmp, "linear")),
                             mkbanner.build_opening_bnr(spec=SPECS["d1"]))
            self.assertEqual(mkbanner.build_opening_bnr(spec=self.d1_with_filter(tmp, None)),
                             mkbanner.build_opening_bnr(spec=SPECS["d1"]))
        info = []
        self.assertEqual(validate_wad.validate_wad_bytes(self.spec_wad("d1"), info=info), [])
        self.assertEqual(info, ["V5 icon filter: linear", "V5 banner filter: linear"])

    def test_nearest_filter_builds_and_validates(self):
        with tempfile.TemporaryDirectory() as tmp:
            spec = self.d1_with_filter(tmp, "nearest")
            banner = mkbanner.build_opening_bnr(spec=spec)
            self.assertEqual(mkbanner.build_opening_bnr(spec=spec), banner)                # deterministic
            linear = mkbanner.build_opening_bnr(spec=SPECS["d1"])
            self.assertEqual(len(banner), len(linear))
            self.assertNotEqual(banner, linear)
            info = []
            exp = validate_wad.spec_expectations(spec)
            self.assertEqual(validate_wad.validate_wad_bytes(self.build(banner), spec=exp, info=info), [])
            self.assertEqual(info, ["V5 icon filter: nearest", "V5 banner filter: nearest"])
            # the exact bytes: TPL header min = mag = 0; material wrapS byte keeps wrap only,
            # wrapT byte = wrap | 4 (mag bit); nothing else differs from the linear files
            for kind, layout in mkbanner.load_spec(spec).items():
                near = mkbanner.make_layout_files(layout)
                lin = mkbanner.make_layout_files(dict(layout, filter="linear"))
                for path in near:
                    diff = [i for i in range(len(near[path])) if near[path][i] != lin[path][i]]
                    if path.startswith("arc/timg/"):
                        self.assertEqual(diff, [0x2B, 0x2F], path)                         # u32 min, u32 mag: 1 -> 0
                        self.assertEqual(near[path][0x28:0x30], b"\0" * 8)
                    elif path.endswith(".brlyt"):
                        self.assertEqual(len(diff), len(layout["panes"]), path)            # one wrapT byte per material
                        self.assertTrue(all(near[path][i] == lin[path][i] | 4 and lin[path][i] < 3 for i in diff))
                        tm = self.first_tex_map(near[path])
                        self.assertEqual(diff[0], tm + 3)
                        self.assertLess(near[path][tm + 2], 3)                             # wrapS byte: no filter bits
                    else:
                        self.assertEqual(diff, [], path)

    def test_invalid_filter_refused(self):
        for bad in ("bilinear", "NEAREST", "", {"min": "linear", "mag": "nearest"}, ["linear", "nearest"], 1):
            with self.subTest(filter=bad), tempfile.TemporaryDirectory() as tmp:
                with self.assertRaises(ValueError):
                    mkbanner.build_opening_bnr(spec=self.d1_with_filter(tmp, bad))

    def test_corrupt_filter_bytes_fail(self):
        def brlyt_hook(byte: int, fn):
            def hook(path, data):
                if path == "arc/blyt/banner.brlyt":
                    i = self.first_tex_map(data) + byte
                    return data[:i] + bytes([fn(data[i])]) + data[i + 1:]
                return data
            return hook

        def tpl_hook(minf: int, magf: int):
            def hook(path, data):
                if path == "arc/timg/tex_banner_logo_r.tpl":
                    return data[:0x28] + struct.pack(">II", minf, magf) + data[0x30:]
                return data
            return hook

        with tempfile.TemporaryDirectory() as tmp:
            near = self.d1_with_filter(tmp, "nearest")
            cases = [   # (spec, hook, expected failure code)
                (near, brlyt_hook(3, lambda v: v & 3), "V5.banner.filter"),          # one material back to linear
                (SPECS["d1"], brlyt_hook(3, lambda v: v | 4), "V5.banner.filter"),   # one material nearest in a linear layout
                (SPECS["d1"], brlyt_hook(2, lambda v: v | 4), "V5.banner.brlyt"),    # min-filter bits: never accepted
                (near, brlyt_hook(2, lambda v: v | 0x1C), "V5.banner.brlyt"),
                (near, brlyt_hook(3, lambda v: v | 8), "V5.banner.brlyt"),           # bits above the mag bit
                (near, tpl_hook(1, 1), "V5.banner.filter"),                          # one TPL linear in a nearest layout
                (SPECS["d1"], tpl_hook(0, 0), "V5.banner.filter"),
                (SPECS["d1"], tpl_hook(1, 0), "V5.banner.tpl.filter"),               # min != mag
                (near, tpl_hook(0, 1), "V5.banner.tpl.filter"),
                (SPECS["d1"], tpl_hook(5, 1), "V5.banner.tpl.filter"),               # the old range let this through
            ]
            for k, (spec, hook, code) in enumerate(cases):
                with self.subTest(case=k, code=code):
                    self.assertFailsWith(self.build(mkbanner.build_opening_bnr(spec=spec, file_hook=hook)), code)

    # ---------------- loop length (360 panorama: one turn per 64 s = 3840 frames) ----------------
    def d1_with_loop(self, tmp: str, frames: int) -> str:
        """Copy of design d1 whose loop is `frames` long, sky uv_tx 0 -> 1 over the full loop."""
        import json
        import shutil
        src = os.path.dirname(SPECS["d1"])
        for name in os.listdir(src):
            if name.endswith(".png"):
                shutil.copy(os.path.join(src, name), tmp)
        with open(SPECS["d1"], encoding="utf-8") as fh:
            spec = json.load(fh)
        for kind in ("icon", "banner"):
            spec[kind]["loop_frames"] = frames
            for tr in spec[kind]["tracks"]:
                tr["keys"] = [{"frame": 0, "value": 0.0}, {"frame": frames, "value": 1.0}]
        path = os.path.join(tmp, "spec.json")
        with open(path, "w", encoding="utf-8") as fh:
            json.dump(spec, fh)
        return path

    def test_3840_frame_loop_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            spec = self.d1_with_loop(tmp, 3840)
            banner = mkbanner.build_opening_bnr(spec=spec)
            exp = validate_wad.spec_expectations(spec)
            self.assertEqual(exp["banner"]["frames"], 3840)
            self.assertEqual(validate_wad.validate_wad_bytes(self.build(banner), spec=exp), [])
            # the uv_tx curve covers the full loop and hits 1/3840 per frame
            layout = mkbanner.load_spec(spec)["banner"]
            vals = mkbanner.sample_track(layout["tracks"][0]["keys"], "linear", 3840)
            keys = mkbanner.hermite_keys(vals)
            self.assertEqual([k[0] for k in keys], [0.0, 3840.0])
            self.assertAlmostEqual(validate_wad.hermite_at(keys, 1920), 0.5, places=9)

    def test_3841_frame_loop_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(ValueError):
                mkbanner.build_opening_bnr(spec=self.d1_with_loop(tmp, 3841))
            # validator: patch a valid 3840-frame BRLAN to 3841 frames (frame count u16 at pai1+8,
            # last key frame moved too, so only the loop cap can fail)
            def hook(path, data):
                if path.startswith("arc/anim/"):
                    i = data.rfind(struct.pack(">f", 3840.0))
                    data = data[:i] + struct.pack(">f", 3841.0) + data[i + 4:]
                    return data[:0x18] + struct.pack(">H", 3841) + data[0x1A:]
                return data
            banner = mkbanner.build_opening_bnr(spec=self.d1_with_loop(tmp, 3840), file_hook=hook)
            self.assertFailsWith(self.build(banner), "V5.icon.brlan.frames")

    # ---------------- texture and archive size limits (our own caps) ----------------
    @staticmethod
    def raw_tpl(w: int, h: int, wrap_s: int = 0, wrap_t: int = 0) -> bytes:
        """Hand-built RGB5A3 TPL (bypasses make_tpl's limits) for negative tests."""
        return (struct.pack(">III", 0x0020AF30, 1, 0x0C) + struct.pack(">II", 0x14, 0)
                + struct.pack(">HHIIIIIIfBBBB", h, w, 5, 0x40, wrap_s, wrap_t, 1, 1, 0.0, 0, 0, 0, 0)
                + b"\0" * 8 + b"\x80\x00" * (w * h))

    @staticmethod
    def replace_hook(mapping: dict):
        return lambda p, d: mapping.get(p, d)

    def test_512_wide_repeat_texture_passes(self):
        # d1's banner sky (REPEAT on S) swapped for a 512x128 RGB5A3 REPEAT texture from make_tpl.
        sky = mkbanner.make_tpl(512, 128, [(8, 16, 74, 255)] * 512 * 128, wrap_s=1, wrap_t=0)
        wad = self.spec_wad("d1", file_hook=self.replace_hook({"arc/timg/tex_banner_sky.tpl": sky}))
        self.assertEqual(validate_wad.validate_wad_bytes(wad), [])

    def test_1024_wide_texture_fails(self):
        hook = self.replace_hook({"arc/timg/tex_banner_logo_r.tpl": self.raw_tpl(1024, 8)})
        self.assertFailsWith(self.spec_wad("d1", file_hook=hook), "V5.banner.tpl.size")
        with self.assertRaises(ValueError):
            mkbanner.make_tpl(1024, 8, [(0, 0, 0, 255)] * 1024 * 8)

    def test_non_pot_width_over_256_fails(self):
        hook = self.replace_hook({"arc/timg/tex_banner_logo_r.tpl": self.raw_tpl(384, 8)})
        self.assertFailsWith(self.spec_wad("d1", file_hook=hook), "V5.banner.tpl.size")
        with self.assertRaises(ValueError):
            mkbanner.make_tpl(384, 8, [(0, 0, 0, 255)] * 384 * 8)

    def test_512x512_texture_fails_on_height(self):
        tall = self.raw_tpl(512, 512)
        with self.assertRaises(validate_wad.Fail) as cm:
            validate_wad.check_tpl(tall, "V5.banner.tpl")
        self.assertEqual(cm.exception.code, "V5.banner.tpl.size")
        self.assertIn("height", cm.exception.msg)
        # in a whole WAD it is also far over the banner.bin cap, which is reported first
        hook = self.replace_hook({"arc/timg/tex_banner_logo_r.tpl": tall})
        self.assertFailsWith(self.spec_wad("d1", file_hook=hook), "V5.banner")
        with self.assertRaises(ValueError):
            mkbanner.make_tpl(512, 512, [(0, 0, 0, 255)] * 512 * 512)

    def test_banner_bin_over_256k_fails(self):
        hook = self.replace_hook({"arc/timg/tex_banner_logo_l.tpl": self.raw_tpl(512, 256)})
        self.assertFailsWith(self.spec_wad("d1", file_hook=hook), "V5.banner.cap")

    def test_opening_bnr_over_450k_fails(self):
        hook = self.replace_hook({"arc/timg/tex_banner_logo_l.tpl": self.raw_tpl(512, 256),
                                  "arc/timg/tex_banner_sky.tpl": self.raw_tpl(512, 256, wrap_s=1)})
        banner = mkbanner.build_opening_bnr(spec=SPECS["d1"], file_hook=hook)
        self.assertGreater(len(banner), validate_wad.OPENING_BNR_CAP)
        self.assertFailsWith(self.build(banner), "V4.cap")
        orig = mkbanner.MAX_OPENING_BNR
        try:   # the generator refuses on its own too
            mkbanner.MAX_OPENING_BNR = len(self.banner) - 1
            with self.assertRaises(ValueError):
                mkbanner.build_opening_bnr(ICON)
        finally:
            mkbanner.MAX_OPENING_BNR = orig

    def test_loop_flag_off_fails(self):
        def hook(path, data):
            if path == "arc/anim/icon.brlan":
                return data[:0x1A] + b"\0" + data[0x1B:]         # pai1 + 0x0A = loop flag
            return data
        self.assertFailsWith(self.spec_wad("d2", file_hook=hook), "V5.icon.brlan.loop")

    def test_not_seamless_fails(self):
        def hook(path, data):
            if path == "arc/anim/icon.brlan":                    # static: last key value is at -8
                return data[:-8] + struct.pack(">f", 5.0) + data[-4:]
            return data
        self.assertFailsWith(self.build(mkbanner.build_opening_bnr(ICON, file_hook=hook)), "V5.icon.brlan.seamless")

    def test_repeat_on_non_pot_texture_refused(self):
        with self.assertRaises(ValueError):
            mkbanner.make_tpl(96, 8, [(0, 0, 0, 255)] * 96 * 8, wrap_s=1)

    def test_generator_refuses_non_seamless_spec(self):
        layout = mkbanner.load_spec(SPECS["d2"])["banner"]
        tr = next(t for t in layout["tracks"] if t["prop"] == "ty")
        tr["keys"][-1] = (tr["keys"][-1][0], tr["keys"][-1][1] + 1)
        with self.assertRaises(ValueError):
            mkbanner.check_layout(layout)

    def test_hermite_keys_hit_every_frame(self):
        for design in SPECS:
            for kind, layout in mkbanner.load_spec(SPECS[design]).items():
                for tr in layout["tracks"]:
                    vals = mkbanner.sample_track(tr["keys"], tr["interp"], layout["frames"])
                    keys = mkbanner.hermite_keys(vals)
                    for f, v in enumerate(vals):
                        self.assertAlmostEqual(validate_wad.hermite_at(keys, f), v, places=6,
                                               msg=f"{design} {kind} {tr['pane']}.{tr['prop']} frame {f}")

    # ---------------- banner sound (spec "sound": {"wav": ...}; default stays 1 s of silence) ----------------
    def d1_with_sound(self, tmp: str, sound) -> str:
        """Copy of design d1 with top-level "sound": sound (None = key left out)."""
        import json
        import shutil
        src = os.path.dirname(SPECS["d1"])
        for name in os.listdir(src):
            if name.endswith(".png"):
                shutil.copy(os.path.join(src, name), tmp)
        with open(SPECS["d1"], encoding="utf-8") as fh:
            spec = json.load(fh)
        if sound is not None:
            spec["sound"] = sound
        path = os.path.join(tmp, "spec.json")
        with open(path, "w", encoding="utf-8") as fh:
            json.dump(spec, fh)
        return path

    @staticmethod
    def sound_payload(banner: bytes) -> bytes:
        files = validate_wad.check_imet(banner)
        return validate_wad.unwrap_imd5(files["meta/sound.bin"], "test")

    def bnr_with_sound(self, payload: bytes) -> bytes:
        """The static banner with meta/sound.bin replaced by IMD5(payload); IMET recomputed."""
        art = mkbanner.read_png_rgba(ICON)
        icon_bin = mkbanner.make_layout_bin(mkbanner.static_layout("icon", art))
        banner_bin = mkbanner.make_layout_bin(mkbanner.static_layout("banner", art))
        sound_bin = mkbanner.imd5(payload)
        u8 = mkbanner.make_u8({"meta/banner.bin": banner_bin, "meta/icon.bin": icon_bin, "meta/sound.bin": sound_bin})
        return mkbanner.make_imet(tuple(len(b) - mkbanner.IMD5_HEADER
                                        for b in (icon_bin, banner_bin, sound_bin))) + u8

    def test_imet_sizes_are_imd5_payload_sizes(self):
        # Counting the 32-byte IMD5 wrapper in the IMET sizes made the System Menu play no banner
        # sound (Dolphin 4.3U A/B, 2026-11-10); Nintendo's banners store payload sizes.
        banner = mkbanner.build_opening_bnr(spec=SPECS["d1"])
        files = validate_wad.check_imet(banner)
        sizes = struct.unpack_from(">3I", banner, 0x8C)
        self.assertEqual(sizes, tuple(len(validate_wad.unwrap_imd5(files[f"meta/{n}.bin"], "test"))
                                      for n in ("icon", "banner", "sound")))
        u = banner.index(b"\x55\xAA\x38\x2D")
        wrapped = mkbanner.make_imet(tuple(s + mkbanner.IMD5_HEADER for s in sizes)) + banner[u:]
        with self.assertRaises(validate_wad.Fail) as ctx:
            validate_wad.check_imet(wrapped)
        self.assertEqual(ctx.exception.code, "V4.sizes")

    def test_no_sound_key_d1_unchanged(self):
        # opening.bnr of design d1 as built before the sound option existed (sha256 5bb1a1bc...4b79),
        # except the IMET payload-size fix (3 size bytes + the IMET MD5 at 0x630 changed).
        import hashlib
        with tempfile.TemporaryDirectory() as tmp:
            banner = mkbanner.build_opening_bnr(spec=self.d1_with_sound(tmp, None))
        self.assertEqual(hashlib.sha256(banner).hexdigest(),
                         "c8e606973f15ae1ede797795b471c0008d74fc500c73407ec792c7f0ac1ae8fc")
        self.assertEqual(banner, mkbanner.build_opening_bnr(spec=SPECS["d1"]))
        self.assertEqual(self.sound_payload(banner), mkbanner.make_bns())
        info = []
        self.assertEqual(validate_wad.validate_wad_bytes(self.build(banner), info=info, info_sound=True), [])
        self.assertEqual(info, ["V5 icon filter: linear", "V5 banner filter: linear", "V5 sound: silence"])

    def test_cut_a_sound_builds_and_validates(self):
        if not os.path.isfile(CUT_A):
            self.skipTest(f"song cut not found at {CUT_A} (set CVX_SOUND_WAV); real-audio sound test not run")
        with tempfile.TemporaryDirectory() as tmp:
            spec = self.d1_with_sound(tmp, {"wav": os.path.abspath(CUT_A)})
            banner = mkbanner.build_opening_bnr(spec=spec)
            self.assertEqual(mkbanner.build_opening_bnr(spec=spec), banner)               # deterministic
            exp = validate_wad.spec_expectations(spec)
            info = []
            self.assertEqual(validate_wad.validate_wad_bytes(self.build(banner), spec=exp, info=info,
                                                             info_sound=True), [])
        files = validate_wad.check_imet(banner)
        self.assertLess(len(files["meta/sound.bin"]), 64 * 1024)
        rate, src = read_wav_mono16(CUT_A)
        dec_rate, chans = validate_wad.decode_bns(self.sound_payload(banner))
        self.assertEqual((dec_rate, len(chans), len(chans[0])), (rate, 1, len(src)))
        self.assertEqual(info[-1], f"V5 sound: adpcm mono {len(src)} samples @ {rate} Hz")
        snr = snr_db(src, chans[0])
        print(f"\n[sound] cut-a: {len(src)} samples, sound.bin {len(files['meta/sound.bin'])} B, SNR {snr:.2f} dB",
              file=sys.stderr)
        self.assertGreaterEqual(snr, 20.0)

    def test_bad_sound_inputs_refused(self):
        tone = sine(16000, 0.5, 440.0)
        cases = {   # name -> (wav kwargs, spec "sound" value)
            "stereo": (dict(samples=[s for s in tone for _ in (0, 1)], channels=2), None),
            "8bit": (dict(samples=tone, width=1), None),
            "22050": (dict(samples=sine(22050, 0.5, 440.0), rate=22050), None),
            "21s": (dict(samples=sine(16000, 21.0, 440.0)), None),
            "outside": (dict(samples=tone), {"wav": "../tone.wav"}),
            "not_dict": (dict(samples=tone), "tone.wav"),
            "extra_key": (dict(samples=tone), {"wav": "tone.wav", "loop": True}),
        }
        for name, (wav_kw, sound) in cases.items():
            with self.subTest(case=name), tempfile.TemporaryDirectory() as tmp:
                sub = os.path.join(tmp, "design")
                os.mkdir(sub)
                write_wav(os.path.join(tmp, "tone.wav"), **wav_kw)
                write_wav(os.path.join(sub, "tone.wav"), **wav_kw)
                with self.assertRaises(ValueError):
                    mkbanner.build_opening_bnr(spec=self.d1_with_sound(sub, sound or {"wav": "tone.wav"}))
        # the same tone as a valid 16 kHz mono 16-bit file is accepted (the refusals are about the format)
        with tempfile.TemporaryDirectory() as tmp:
            write_wav(os.path.join(tmp, "tone.wav"), tone)
            mkbanner.build_opening_bnr(spec=self.d1_with_sound(tmp, {"wav": "tone.wav"}))

    def test_corrupt_sound_fails(self):
        good = mkbanner.make_bns(rate=16000, channels=1, pcm=[sine(16000, 0.5, 440.0)])
        self.assertEqual(validate_wad.validate_wad_bytes(self.build(self.bnr_with_sound(good))), [])
        info_off = struct.unpack(">I", good[0x10:0x14])[0] + 8
        table = struct.unpack(">I", good[info_off + 0x10:info_off + 0x14])[0]
        chinfo = struct.unpack(">I", good[info_off + table:info_off + table + 4])[0]
        coef = info_off + struct.unpack(">I", good[info_off + chinfo + 4:info_off + chinfo + 8])[0]
        samples_at = info_off + 0x0C
        samples = struct.unpack(">I", good[samples_at:samples_at + 4])[0]

        def put(off: int, fmt: str, value) -> bytes:
            n = struct.calcsize(">" + fmt)
            return good[:off] + struct.pack(">" + fmt, value) + good[off + n:]
        cases = {
            "coef_overflow": put(coef, "h", 0x7FFF),               # unstable predictor pair
            "coef_all_zero": good[:coef] + b"\0" * 0x20 + good[coef + 0x20:],
            "samples_plus_frame": put(samples_at, "I", samples + 14),
            "samples_minus_frame": put(samples_at, "I", samples - 14),
            "initial_ps": put(coef + 0x22, "H", good[coef + 0x22 + 1] ^ 0x11),
        }
        for name, bad in cases.items():
            with self.subTest(case=name):
                self.assertFailsWith(self.build(self.bnr_with_sound(bad)), "V5.sound.bns")
        # header fields we never use must be zero: gain, loop fields, initial history (r2 review)
        groups = {
            "gain": {"gain_1": put(coef + 0x20, "H", 1)},
            "loop": {"loop_flag": put(info_off + 1, "B", 1), "loop_start": put(info_off + 8, "I", 1),
                     "loop_ps": put(coef + 0x28, "H", 0x12), "loop_hist1": put(coef + 0x2A, "h", 5),
                     "loop_hist2": put(coef + 0x2C, "h", -5)},
            "history": {"hist1": put(coef + 0x24, "h", 1000), "hist2": put(coef + 0x26, "h", -1000)},
        }
        for group, variants in groups.items():
            for name, bad in variants.items():
                with self.subTest(group=group, case=name):
                    self.assertFailsWith(self.build(self.bnr_with_sound(bad)), "V5.sound.bns")
        # a spec that names a sound must not get the silent default
        with tempfile.TemporaryDirectory() as tmp:
            write_wav(os.path.join(tmp, "tone.wav"), sine(16000, 0.5, 440.0))
            exp = validate_wad.spec_expectations(self.d1_with_sound(tmp, {"wav": "tone.wav"}))
        self.assertTrue(exp["sound"])
        fails = validate_wad.validate_wad_bytes(self.spec_wad("d1"), spec=exp)
        self.assertTrue(any(c.startswith("V5.sound") for c, _ in fails), fails)

    # ---------------- BANNERLOOP: optional loop_start (plan BANNER-AUDIO-PLAN s2) ----------------
    def loop_bns(self, loop_start: int = 0, seconds: float = 0.5) -> bytes:
        src = sine(16000, seconds, 500.0)
        src = src[:len(src) - len(src) % 14]
        return mkbanner.make_bns(rate=16000, channels=1, pcm=[src], loop_start=loop_start)

    def test_loop_spec_builds_validates_and_matches_spec(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_wav(os.path.join(tmp, "tone.wav"), sine(16000, 0.5, 500.0)[:7994])   # 571 frames
            plain_spec = self.d1_with_sound(tmp, {"wav": "tone.wav"})
            plain = mkbanner.build_opening_bnr(spec=plain_spec)
            plain_exp = validate_wad.spec_expectations(plain_spec)
            for ls in (0, 14 * 100):
                with self.subTest(loop_start=ls):
                    spec = self.d1_with_sound(tmp, {"wav": "tone.wav", "loop_start": ls})
                    banner = mkbanner.build_opening_bnr(spec=spec)
                    self.assertEqual(mkbanner.build_opening_bnr(spec=spec), banner)       # deterministic
                    exp = validate_wad.spec_expectations(spec)
                    self.assertEqual(exp["sound_loop"], ls)
                    info = []
                    self.assertEqual(validate_wad.validate_wad_bytes(self.build(banner), spec=exp, info=info,
                                                                     info_sound=True), [])
                    self.assertEqual(info[-1], f"V5 sound: adpcm mono 7994 samples @ 16000 Hz, loop from sample {ls}")
                    # the loop changes only the INFO loop fields: same frames as the plain build
                    looped = self.sound_payload(banner)
                    self.assertEqual(validate_wad.check_bns(looped, "t")["chans"][0][0],
                                     validate_wad.check_bns(self.sound_payload(plain), "t")["chans"][0][0])
                    # spec and BNS must agree: looped banner vs plain spec, plain banner vs loop spec
                    self.assertFailsWith(self.build(banner), "V5.sound.loop", spec=plain_exp)
                    self.assertFailsWith(self.build(plain), "V5.sound.loop", spec=exp)
            # --spec reader: same refusals as the generator (false, 0.0, explicit null, ...)
            looped0 = mkbanner.build_opening_bnr(spec=self.d1_with_sound(tmp, {"wav": "tone.wav", "loop_start": 0}))
            for bad in (False, True, 0.0, None, "0", -14, [0]):
                with self.subTest(spec_loop_start=bad):
                    exp = validate_wad.spec_expectations(self.d1_with_sound(tmp, {"wav": "tone.wav", "loop_start": bad}))
                    for banner in (plain, looped0):
                        self.assertFailsWith(self.build(banner), "V5.sound.loop", spec=exp)

    def test_loop_spec_inputs_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            write_wav(os.path.join(tmp, "tone.wav"), sine(16000, 0.5, 500.0)[:7994])
            write_wav(os.path.join(tmp, "odd.wav"), sine(16000, 0.5, 500.0)[:7995])      # not whole frames
            cases = {
                "not_frame_aligned": {"wav": "tone.wav", "loop_start": 13},
                "at_end": {"wav": "tone.wav", "loop_start": 7994},
                "past_end": {"wav": "tone.wav", "loop_start": 8008},
                "negative": {"wav": "tone.wav", "loop_start": -14},
                "bool": {"wav": "tone.wav", "loop_start": True},
                "float": {"wav": "tone.wav", "loop_start": 14.0},
                "string": {"wav": "tone.wav", "loop_start": "0"},
                "null": {"wav": "tone.wav", "loop_start": None},
                "samples_not_frames": {"wav": "odd.wav", "loop_start": 0},
                "unknown_key": {"wav": "tone.wav", "loop_start": 0, "loop_end": 14},
            }
            for name, sound in cases.items():
                with self.subTest(case=name), self.assertRaises(ValueError):
                    mkbanner.build_opening_bnr(spec=self.d1_with_sound(tmp, sound))
        with self.assertRaises(ValueError):
            mkbanner.make_bns(loop_start=0)                     # the silent default never loops

    def test_loop_fields_recomputed_by_validator(self):
        for ls in (0, 14 * 200):
            good = self.loop_bns(ls)
            self.assertEqual(validate_wad.validate_wad_bytes(self.build(self.bnr_with_sound(good))), [])
            info_off = struct.unpack(">I", good[0x10:0x14])[0] + 8
            table = struct.unpack(">I", good[info_off + 0x10:info_off + 0x14])[0]
            chinfo = struct.unpack(">I", good[info_off + table:info_off + table + 4])[0]
            coef = info_off + struct.unpack(">I", good[info_off + chinfo + 4:info_off + chinfo + 8])[0]
            lps, lyn1, lyn2 = struct.unpack(">Hhh", good[coef + 0x28:coef + 0x2E])

            def put(off: int, fmt: str, value) -> bytes:
                n = struct.calcsize(">" + fmt)
                return good[:off] + struct.pack(">" + fmt, value) + good[off + n:]
            cases = {
                "loop_flag_0": put(info_off + 1, "B", 0),
                "loop_flag_2": put(info_off + 1, "B", 2),
                "loop_start_plus_frame": put(info_off + 8, "I", ls + 14),
                "loop_start_unaligned": put(info_off + 8, "I", ls + 1),
                "loop_ps": put(coef + 0x28, "H", lps ^ 0x01),
                "loop_hist1": put(coef + 0x2A, "h", lyn1 + 1),
                "loop_hist2": put(coef + 0x2C, "h", lyn2 - 1),
                "pad": put(coef + 0x2E, "H", 1),
            }
            if ls:      # a later loop start with the frame-0 state is wrong too
                frame0 = validate_wad.check_bns(good, "t")["chans"][0][0][0]
                cases["loop_state_of_frame_0"] = (good[:coef + 0x28] + struct.pack(">Hhh", frame0, 0, 0)
                                                  + good[coef + 0x2E:])
            for name, bad in cases.items():
                with self.subTest(loop_start=ls, case=name):
                    self.assertFailsWith(self.build(self.bnr_with_sound(bad)), "V5.sound.bns")

    # ---------------- V7 scanner self-test (fake key only) ----------------
    def test_key_scanner_finds_planted_fake_key(self):
        fake = bytes.fromhex("00112233445566778899aabbccddeeff")
        with tempfile.TemporaryDirectory() as tmp:
            plants = {
                "raw.bin": b"xx" + fake + b"yy",
                "hex_lower.txt": b"key=" + fake.hex().encode(),
                "hex_upper.txt": b"KEY=" + fake.hex().upper().encode(),
                "b64_0.txt": base64.b64encode(fake),
                "b64_1.txt": base64.b64encode(b"Z" + fake + b"Q"),
                "b64_2.txt": base64.b64encode(b"ZZ" + fake),
                "clean.txt": b"nothing to see",
            }
            for name, data in plants.items():
                with open(os.path.join(tmp, name), "wb") as fh:
                    fh.write(data)
            excl = os.path.join(tmp, "excluded")
            os.mkdir(excl)
            with open(os.path.join(excl, "raw.bin"), "wb") as fh:
                fh.write(fake)
            hits, scanned = validate_wad.scan_for_keys([tmp], {"fake": fake}, [excl])
            hit_files = {os.path.basename(p) for p, _ in hits}
            self.assertEqual(scanned, len(plants))
            self.assertEqual(hit_files, set(plants) - {"clean.txt"})
            for _, label in hits:
                self.assertNotIn(fake.hex(), label.lower())

    def test_key_scanner_positive_control_on_libwiipy(self):
        # The installed libWiiPy package is the one place the real key may live; the scanner must
        # find it there (proves V7 works with the real key) and must be able to exclude it.
        import libWiiPy
        from libWiiPy.title.commonkeys import get_common_key
        pkg = os.path.dirname(os.path.abspath(libWiiPy.__file__))
        keys = {"common": get_common_key(0)}
        hits, _ = validate_wad.scan_for_keys([pkg], keys, [])
        self.assertTrue(any(os.path.basename(p) == "commonkeys.py" for p, _ in hits))
        hits, _ = validate_wad.scan_for_keys([pkg], keys, [pkg])
        self.assertEqual(hits, [])


class SoundCodecTests(unittest.TestCase):
    """DSP-ADPCM encode (mkbanner) / decode (validator) round trip; needs no cert chain."""

    def test_sine_round_trip(self):
        src = sine(16000, 0.5, 440.0)
        self.assertNotEqual(len(src) % 14, 0)                   # exercises the padded last frame
        bns = mkbanner.make_bns(rate=16000, channels=1, pcm=[src])
        self.assertEqual(mkbanner.make_bns(rate=16000, channels=1, pcm=[src]), bns)   # deterministic
        validate_wad.check_bns(bns, "test")
        rate, chans = validate_wad.decode_bns(bns)
        self.assertEqual((rate, len(chans), len(chans[0])), (16000, 1, len(src)))
        snr = snr_db(src, chans[0])
        print(f"\n[sound] sine 440 Hz 0.5 s: SNR {snr:.2f} dB", file=sys.stderr)
        self.assertGreaterEqual(snr, 25.0)

    def test_full_scale_frame_round_trip(self):
        # least squared error over every allowed scale, measured after the decoder's int16 clamp
        for v in (32767, -32768):
            with self.subTest(value=v):
                src = [v] * 14
                rate, chans = validate_wad.decode_bns(mkbanner.make_bns(rate=16000, channels=1, pcm=[src]))
                self.assertEqual(len(chans[0]), 14)
                if v < 0:
                    self.assertLessEqual(max(abs(a - b) for a, b in zip(src, chans[0])), 1024)
                else:
                    # zero history: sample 0 can reach at most nibble 7 at scale 12 = 28672; then exact
                    self.assertEqual(max(abs(a - b) for a, b in zip(src, chans[0])), 4095)
                    self.assertEqual(chans[0], [28672] + [32767] * 13)

    def test_loop_fields_round_trip_and_wrap(self):
        # The DSP resumes at loop_start with loop ps/hist from the header (not with the last
        # samples), so a wrap reproduces the first pass exactly. Periodic source: 16000 / 500 Hz =
        # 32 samples per cycle; 8064 samples = 36 x 224 (224 = lcm(14, 32)), so a loop start on a
        # multiple of 224 makes the wrap seamless.
        src = sine(16000, 1.0, 500.0)[:8064]
        for ls in (0, 224 * 4, 224 * 19):               # 0, 896, 4256: whole frames and whole cycles
            with self.subTest(loop_start=ls):
                bns = mkbanner.make_bns(rate=16000, channels=1, pcm=[src], loop_start=ls)
                st = validate_wad.check_bns(bns, "t")
                self.assertEqual(st["loop_start"], ls)
                frames, coefs, _, _ = st["chans"][0]
                first = validate_wad.decode_bns(bns)[1][0]
                info = struct.unpack(">I", bns[0x10:0x14])[0] + 8
                self.assertEqual(bns[info + 1], 1)
                self.assertEqual(struct.unpack(">I", bns[info + 8:info + 12])[0], ls)
                coef = info + 0x18 + 4 + 12          # mono: table, one channel info, then coefficients
                lps, lyn1, lyn2 = struct.unpack(">Hhh", bns[coef + 0x28:coef + 0x2E])
                self.assertEqual(lps, frames[ls // 14 * 8])
                self.assertEqual((lyn1, lyn2), (first[ls - 1] if ls else 0, first[ls - 2] if ls else 0))
                wrap = validate_wad.decode_dsp_adpcm(frames[ls // 14 * 8:], coefs, len(src) - ls, lyn1, lyn2)
                self.assertEqual(wrap, first[ls:])                                # exact second pass
                played = first + wrap[:200]
                steps = [abs(b - a) for a, b in zip(played, played[1:])]
                at = len(first) - 1                                               # last -> first after wrap
                near = steps[at - 64:at] + steps[at + 1:at + 65]
                self.assertLessEqual(steps[at], max(near))

    def test_no_loop_bytes_match_old_encoder_goldens(self):
        # Goldens written by the PRE-BANNERLOOP encoder (integ43 943c1c141, mkbanner.py sha256
        # e6723532fbc2251e...), not new-vs-new: without loop_start the output must not move.
        import hashlib
        goldens = (
            (mkbanner.make_bns(rate=16000, channels=1, pcm=[sine(16000, 0.5, 440.0)]),
             "ae787b674f387678c8f57a96cf35a0019c53bb1dbf71facf898696a29ca46079"),
            (mkbanner.make_bns(rate=32000, channels=2, pcm=[sine(32000, 0.25, 300.0)] * 2),
             "1b1f6f791e24957266860959fe9e774d6a67c64e77f11322429580abf376f0e3"),
        )
        for i, (bns, want) in enumerate(goldens):
            with self.subTest(golden=i):
                self.assertEqual(hashlib.sha256(bns).hexdigest(), want)
                self.assertIsNone(validate_wad.check_bns(bns, "t")["loop_start"])
        # the shipped chan41 sound: cut-a.wav as encoded by the old encoder (sound.bin payload of
        # wii/chan41/opening.bnr sha256 30fb6f26..., 55,000 B)
        if not os.path.isfile(CUT_A):
            self.skipTest(f"song cut not found at {CUT_A} (set CVX_SOUND_WAV); chan41 golden not run")
        rate, src = read_wav_mono16(CUT_A)
        self.assertEqual(hashlib.sha256(mkbanner.make_bns(rate=rate, channels=1, pcm=[src])).hexdigest(),
                         "ee7d05b8915e952d7bfca195f4e92b22aa3779dcf376989d4ef4ccf54b176b22")
        if os.path.isfile(CHAN41_SPEC):     # the whole chan41 banner, rebuilt
            self.assertEqual(hashlib.sha256(mkbanner.build_opening_bnr(spec=CHAN41_SPEC)).hexdigest(),
                             "30fb6f2671b984b5430881aeb7177cdddf84aebfcf3f48c641a714cac9b66d14")

    def test_sound_caps_refuse_one_byte_over(self):
        self.assertEqual((mkbanner.MAX_SOUND_BIN, validate_wad.SOUND_CAP), (160000, 160000))
        self.assertEqual(mkbanner.MAX_SOUND_SECONDS, 20)
        sound = mkbanner.imd5(mkbanner.make_bns(seconds=1, rate=16000, channels=1))
        validate_wad.check_sound_bin(sound, sound_cap=len(sound) + 1)
        with self.assertRaises(validate_wad.Fail):
            validate_wad.check_sound_bin(sound, sound_cap=len(sound))
        # 20 s at 16 kHz is the longest WAV the generator reads; one more sample is refused
        with tempfile.TemporaryDirectory() as tmp:
            for n, ok in ((20 * 16000, True), (20 * 16000 + 1, False)):
                path = os.path.join(tmp, f"{n}.wav")
                write_wav(path, [0] * n)
                if ok:
                    self.assertEqual(len(mkbanner.read_wav_pcm(path)[1]), n)
                else:
                    with self.assertRaises(ValueError):
                        mkbanner.read_wav_pcm(path)

    def test_silence_decodes_to_zero(self):
        rate, chans = validate_wad.decode_bns(mkbanner.make_bns())
        self.assertEqual((rate, len(chans), len(chans[0])), (32000, 2, 32000))
        self.assertFalse(any(chans[0]) or any(chans[1]))


CUT_A = os.environ.get("CVX_SOUND_WAV", "C:/tmp/cavex-jobs/fix012-1104/c13/music/another-august/cut-a.wav")
CHAN41_SPEC = os.environ.get("CVX_CHAN41_SPEC",
                             "C:/tmp/cavex-jobs/fix012-1104/c13/banner-design/final-r7/spec-linear.json")


def sine(rate: int, seconds: float, freq: float, amp: float = 0.5) -> list[int]:
    import math
    return [int(round(amp * 32767 * math.sin(2 * math.pi * freq * i / rate))) for i in range(int(rate * seconds))]


def write_wav(path: str, samples: list[int], rate: int = 16000, channels: int = 1, width: int = 2) -> None:
    """samples are interleaved s16 values; width 1 writes them as unsigned 8-bit."""
    import wave
    if width == 1:
        raw = bytes((s >> 8) + 128 for s in samples)
    else:
        raw = struct.pack(f"<{len(samples)}h", *samples)
    with wave.open(path, "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(width)
        w.setframerate(rate)
        w.writeframes(raw)


def read_wav_mono16(path: str) -> tuple[int, list[int]]:
    import wave
    with wave.open(path, "rb") as w:
        assert (w.getnchannels(), w.getsampwidth()) == (1, 2)
        raw = w.readframes(w.getnframes())
        return w.getframerate(), list(struct.unpack(f"<{len(raw) // 2}h", raw))


def snr_db(ref: list[int], got: list[int]) -> float:
    import math
    sig = sum(x * x for x in ref)
    err = sum((x - y) ** 2 for x, y in zip(ref, got))
    return float("inf") if err == 0 else 10 * math.log10(sig / err)


if __name__ == "__main__":
    unittest.main(verbosity=2)
