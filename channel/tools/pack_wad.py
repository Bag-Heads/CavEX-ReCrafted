#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Pack the CavEX: ReCrafted Wii Menu forwarder channel into a fakesigned WAD.

We write the TMD and ticket bytes ourselves (no Nintendo template). libWiiPy
(MIT, installed in channel/.venv, never vendored) does title-key encryption,
content encryption, fakesigning and WAD assembly. The Wii common key stays inside
libWiiPy; this script never reads, prints or writes it.

Contents (TMD records, type 0x0001):
    index/cid 0  opening.bnr (IMET banner, built by channel/banner/mkbanner.py)
    index/cid 1  nandloader.dol (boot content, boot index 1)
    index/cid 2  forwarder.dol

The certificate chain (Nintendo's public CA/CP/XS certs) is fetched once from NUS
into channel/.certcache/ (git-ignored, never committed) and checked against its
well-known SHA-1. Maintainer ruling 2026-11-09 08:00: the WAD may carry this public chain
(never committed to the repo). The Dolphin Wii Menu check is still required before release.

After packing, the WAD is run through validate_wad.py checks V1-V6. On any failure
the output is renamed *-REFUSED.wad and the script exits 9.

Usage:
    python pack_wad.py --banner ../build/opening.bnr \
        --nandloader ../build/nandloader.dol --forwarder ../build/forwarder.dol \
        -o ../build/CavEX-ReCrafted-channel.wad
"""
from __future__ import annotations

import argparse
import hashlib
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
CHANNEL = os.path.normpath(os.path.join(HERE, ".."))

TITLE_ID = 0x0001000143565852          # 00010001 "CVXR"
TEST_TITLE_ID = 0x0001000143565854     # 00010001 "CVXT" (explicit experiment only)
IOS_TID = 0x000000010000003A           # IOS58
TITLE_KEY_SEED = b"CVXR-titlekey-v1"
CERT_CHAIN_SHA1 = "ace0f15d2a851c383fe4657afc3840d6ffe30ad0"   # retail CA00000001/CP00000004/XS00000003
CERT_CACHE_NAME = "cert_chain_retail.bin"

FORBIDDEN_TID_HIGH = (0x00000001, 0x00010002, 0x00010008)


def title_key(title_id: int = TITLE_ID) -> bytes:
    seed = b"CVXT-titlekey-v1" if title_id == TEST_TITLE_ID else TITLE_KEY_SEED
    return hashlib.sha1(seed).digest()[:16]


def tmd_bytes(contents: list[bytes], *, title_id: int = TITLE_ID, ios: int = IOS_TID, title_type: int = 1,
              region: int = 3, access: int = 1, boot_index: int = 1, vwii: int = 0,
              content_types: tuple | None = None) -> bytes:
    """Unsigned TMD (signature zero). Field table: channel/README.md / CHANNEL-DESIGN.md."""
    t = bytearray(0x1E4)
    struct.pack_into(">I", t, 0x000, 0x00010001)                       # RSA-2048 / SHA-1
    issuer = b"Root-CA00000001-CP00000004"
    t[0x140:0x140 + len(issuer)] = issuer
    t[0x180] = 0      # TMD version
    t[0x181] = 0      # CA CRL version
    t[0x182] = 0      # signer CRL version
    t[0x183] = vwii   # vWii flag
    struct.pack_into(">Q", t, 0x184, ios)
    struct.pack_into(">Q", t, 0x18C, title_id)
    struct.pack_into(">I", t, 0x194, title_type)
    struct.pack_into(">H", t, 0x198, 0)                                 # group id
    struct.pack_into(">H", t, 0x19C, region)
    struct.pack_into(">I", t, 0x1D8, access)
    struct.pack_into(">H", t, 0x1DC, 0)                                 # title version
    struct.pack_into(">H", t, 0x1DE, len(contents))
    struct.pack_into(">H", t, 0x1E0, boot_index)
    struct.pack_into(">H", t, 0x1E2, 0)                                 # minor version (fakesign nonce)
    for i, data in enumerate(contents):
        ctype = content_types[i] if content_types else 0x0001     # override only in negative tests
        t += struct.pack(">IHHQ", i, i, ctype, len(data)) + hashlib.sha1(data).digest()
    return bytes(t)


def ticket_bytes(title_key_enc: bytes, *, title_id: int = TITLE_ID, common_key_index: int = 0,
                 console_id: int = 0) -> bytes:
    """Unsigned v0 ticket, 0x2A4 bytes. No time limits, all contents accessible."""
    k = bytearray(0x2A4)
    struct.pack_into(">I", k, 0x000, 0x00010001)
    issuer = b"Root-CA00000001-XS00000003"
    k[0x140:0x140 + len(issuer)] = issuer
    k[0x1BC] = 0                                         # ticket format version 0
    k[0x1BF:0x1CF] = title_key_enc
    struct.pack_into(">Q", k, 0x1D0, 0)                  # ticket id
    struct.pack_into(">I", k, 0x1D8, console_id)
    struct.pack_into(">Q", k, 0x1DC, title_id)
    struct.pack_into(">H", k, 0x1E4, 0xFFFF)             # as in retail tickets
    struct.pack_into(">H", k, 0x1E6, 0)                  # title version
    k[0x1F0] = 0                                         # title export not allowed
    k[0x1F1] = common_key_index
    k[0x222:0x262] = b"\xFF" * 0x40                      # content access permissions
    # 0x264: 8 limit entries (type 0 = none), already zero
    return bytes(k)


def load_cert_chain(cache_dir: str, offline: bool = False) -> bytes:
    path = os.path.join(cache_dir, CERT_CACHE_NAME)
    if not os.path.isfile(path):
        if offline:
            raise SystemExit(f"cert chain not cached at {path} and --offline given")
        from libWiiPy.title import download_cert_chain   # NUS fetch (user-approved, build time only)
        chain = download_cert_chain()
        if hashlib.sha1(chain).hexdigest() != CERT_CHAIN_SHA1:
            raise SystemExit("downloaded cert chain has an unexpected SHA-1; refusing to cache it")
        os.makedirs(cache_dir, exist_ok=True)
        with open(path + ".tmp", "wb") as fh:
            fh.write(chain)
        os.replace(path + ".tmp", path)
    with open(path, "rb") as fh:
        chain = fh.read()
    if hashlib.sha1(chain).hexdigest() != CERT_CHAIN_SHA1:
        raise SystemExit(f"cached cert chain {path} has an unexpected SHA-1; delete it and refetch")
    return chain


def build_wad(contents: list[bytes], cert_chain: bytes, *, tmd_fields: dict | None = None,
              ticket_fields: dict | None = None, title_id: int = TITLE_ID) -> bytes:
    """contents = [opening.bnr, nandloader.dol, forwarder.dol]. *_fields override header
    values (used by the negative tests); defaults are the release values."""
    from libWiiPy.title import TMD, Ticket, WAD, ContentRegion, encrypt_title_key, encrypt_content

    tmd_fields = dict(tmd_fields or {})
    tmd_fields.setdefault("title_id", title_id)
    ticket_fields = dict(ticket_fields or {})
    tid = tmd_fields.get("title_id", TITLE_ID)
    ckey_index = ticket_fields.get("common_key_index", 0)
    key = title_key(title_id)

    raw_tmd = tmd_bytes(contents, **tmd_fields)
    tmd = TMD()
    tmd.load(raw_tmd)
    tmd.fakesign()
    signed_tmd = tmd.dump()
    # libWiiPy must not have changed anything except the signature and the fakesign nonce (0x1E2).
    if signed_tmd[0x140:0x1E2] != raw_tmd[0x140:0x1E2] or signed_tmd[0x1E4:] != raw_tmd[0x1E4:]:
        raise RuntimeError("libWiiPy TMD round trip changed header fields")

    enc_key = encrypt_title_key(key, ckey_index, struct.pack(">Q", tid))
    raw_tik = ticket_bytes(enc_key, title_id=ticket_fields.get("title_id", tid), common_key_index=ckey_index,
                           console_id=ticket_fields.get("console_id", 0))
    tik = Ticket()
    tik.load(raw_tik)
    tik.fakesign()
    signed_tik = tik.dump()
    if (signed_tik[0x140:0x1F2] != raw_tik[0x140:0x1F2] or signed_tik[0x1F4:] != raw_tik[0x1F4:]
            or len(signed_tik) != 0x2A4):
        raise RuntimeError("libWiiPy ticket round trip changed fields")

    region = ContentRegion()
    region.content_records = tmd.content_records
    region.content_list = [encrypt_content(c, key, i) for i, c in enumerate(contents)]
    content_data, content_size = region.dump()

    wad = WAD()
    wad.set_cert_data(cert_chain)
    wad.set_ticket_data(signed_tik)
    wad.set_tmd_data(signed_tmd)
    wad.set_content_data(content_data, content_size)
    return wad.dump()


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Pack the CavEX: ReCrafted forwarder channel WAD.")
    ap.add_argument("--banner", default=os.path.join(CHANNEL, "build", "opening.bnr"))
    ap.add_argument("--nandloader", default=os.path.join(CHANNEL, "build", "nandloader.dol"))
    ap.add_argument("--forwarder", default=os.path.join(CHANNEL, "build", "forwarder.dol"))
    ap.add_argument("-o", "--out", default=os.path.join(CHANNEL, "build", "CavEX-ReCrafted-channel.wad"))
    ap.add_argument("--certcache", default=os.path.join(CHANNEL, ".certcache"))
    ap.add_argument("--offline", action="store_true", help="never fetch; fail if the cert cache is empty")
    ap.add_argument("--spec", help="designer spec.json the banner was built from (stricter V5 check)")
    ap.add_argument("--title", choices=("CVXR", "CVXT"), default="CVXR", help="CVXT is an opt-in test title")
    ap.add_argument("--sound-cap", type=int, default=160_000, help="opt-in test sound.bin cap; whole banner cap stays fixed")
    args = ap.parse_args(argv)

    if (TITLE_ID >> 32) in FORBIDDEN_TID_HIGH:
        raise SystemExit("title type is a system/hidden type")
    contents = []
    for path in (args.banner, args.nandloader, args.forwarder):
        with open(path, "rb") as fh:
            contents.append(fh.read())
    chain = load_cert_chain(args.certcache, args.offline)
    tid = TEST_TITLE_ID if args.title == "CVXT" else TITLE_ID
    wad = build_wad(contents, chain, title_id=tid)

    sys.path.insert(0, HERE)
    import validate_wad
    spec = validate_wad.spec_expectations(args.spec) if args.spec else None
    failures = validate_wad.validate_wad_bytes(wad, wad_name=os.path.basename(args.out), spec=spec,
                                               expected_title=tid, sound_cap=args.sound_cap)
    out = args.out
    if failures:
        out = out[:-4] + "-REFUSED.wad" if out.lower().endswith(".wad") else out + "-REFUSED"
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, "wb") as fh:
        fh.write(wad)
    if failures:
        print(f"REFUSED: {out} failed {len(failures)} check(s):")
        for code, msg in failures:
            print(f"  FAIL {code}: {msg}")
        return 9
    print(f"wrote {out} ({len(wad)} bytes, sha256 {hashlib.sha256(wad).hexdigest()})")
    print("V1-V6 passed. Run validate_wad.py with --scan/--forwarder-elf for V7 before any release.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
