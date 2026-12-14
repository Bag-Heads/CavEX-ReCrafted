#!/usr/bin/env python3
"""Offline Ed25519 keygen, CWUPD1 manifest signer, and verifier for CaveWii_v2.

Zero third-party dependencies (pure Python 3 stdlib + RFC 8032 Ed25519).

Security invariants:
  - Private seed is NEVER printed to stdout or stderr.
  - `keygen` refuses to write inside a git worktree unless `--allow-in-repo` is
    explicitly passed, enforces restrictive permissions (chmod 0600 on POSIX;
    fail-closed user-only icacls on Windows) BEFORE writing private seed bytes,
    and atomically replaces the target file.
  - Signs `b"cavex-upd-v1\\x00" + raw_json_bytes` (exact domain separation
    matching `source/game/update_check.c`).
  - Validates Wii DOL header (single-pass read), file size bounds, plain-HTTP
    URLs, 3-or-4-part SemVer, ASCII-only changelog, RFC 8259 JSON, optional
    `min_asset_schema`/`manual_update_required`, and <= 16 KiB envelope limit.
  - Rejects all-zero, zero-seed, and small-order (torsion) Ed25519 public keys.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import secrets
import stat
import struct
import subprocess
import sys
from pathlib import Path
from typing import Any, List, Optional, Tuple

# ---- Protocol constants (must match source/game/update_check.h) -------------

UPDATE_MANIFEST_MAX_BYTES = 16384
UPDATE_MANIFEST_MAX_JSON_DEPTH = 16
UPDATE_MANIFEST_DOMAIN_PREFIX = b"cavex-upd-v1\x00"
UPDATE_MANIFEST_HEADER_PREFIX = b"CWUPD1 "
UPDATE_MANIFEST_HEADER_LEN = 136  # len("CWUPD1 ") + 128 hex + len("\n")
UPDATE_MAX_SUMMARY_LINES = 6
UPDATE_MAX_SUMMARY_LEN = 80
UPDATE_MAX_URL_LEN = 384
UPDATE_DOL_MIN_BYTES = 256
UPDATE_DOL_MAX_BYTES = 16 * 1024 * 1024
UPDATE_META_XML_MAX_BYTES = 64 * 1024
RELEASE_SEQ_MAX = 9007199254740991  # 2^53 - 1 (exact IEEE-754 JSON integer limit)
DEFAULT_RELEASE_SEQ_PATH = Path(__file__).resolve().parent.parent / "RELEASE_SEQ"

ZERO_SEED_PUBKEY = bytes.fromhex(
    "3b6a27bcceb6a42d62a3a8d02a6f0d73653215771de243a63ac048a18b59da29"
)

# ---- Pure-Python RFC 8032 Ed25519 -------------------------------------------

_P = (1 << 255) - 19
_L = (1 << 252) + 27742317777372353535851937790883648493
_D = (-121665 * pow(121666, _P - 2, _P)) % _P
_I = pow(2, (_P - 1) // 4, _P)  # sqrt(-1) mod p

_BY = (4 * pow(5, _P - 2, _P)) % _P


def _xrecover(y: int) -> int:
    xx = (y * y - 1) * pow((_D * y * y + 1) % _P, _P - 2, _P) % _P
    x = pow(xx, (_P + 3) // 8, _P)
    if (x * x - xx) % _P != 0:
        x = (x * _I) % _P
    if x % 2 != 0:
        x = _P - x
    return x


_BX = _xrecover(_BY)
_B = (_BX, _BY, 1, (_BX * _BY) % _P)
_NEUTRAL = (0, 1, 1, 0)


def _point_add(
    p: Tuple[int, int, int, int], q: Tuple[int, int, int, int]
) -> Tuple[int, int, int, int]:
    x1, y1, z1, t1 = p
    x2, y2, z2, t2 = q
    a = ((y1 - x1) * (y2 - x2)) % _P
    b = ((y1 + x1) * (y2 + x2)) % _P
    c = (2 * t1 * t2 * _D) % _P
    d = (2 * z1 * z2) % _P
    e = (b - a) % _P
    f = (d - c) % _P
    g = (d + c) % _P
    h = (b + a) % _P
    return ((e * f) % _P, (g * h) % _P, (f * g) % _P, (e * h) % _P)


def _point_mul(
    s: int, p: Tuple[int, int, int, int]
) -> Tuple[int, int, int, int]:
    q = _NEUTRAL
    r = p
    while s > 0:
        if s & 1:
            q = _point_add(q, r)
        r = _point_add(r, r)
        s >>= 1
    return q


def _point_equal(
    p: Tuple[int, int, int, int], q: Tuple[int, int, int, int]
) -> bool:
    x1, y1, z1, _ = p
    x2, y2, z2, _ = q
    return ((x1 * z2 - x2 * z1) % _P == 0) and ((y1 * z2 - y2 * z1) % _P == 0)


def _point_encode(p: Tuple[int, int, int, int]) -> bytes:
    x, y, z, _ = p
    zi = pow(z, _P - 2, _P)
    x = (x * zi) % _P
    y = (y * zi) % _P
    enc = bytearray(y.to_bytes(32, "little"))
    if x & 1:
        enc[31] |= 0x80
    return bytes(enc)


def _point_decode(b: bytes) -> Optional[Tuple[int, int, int, int]]:
    if len(b) != 32:
        return None
    y = int.from_bytes(b, "little") & ((1 << 255) - 1)
    sign = (b[31] >> 7) & 1
    if y >= _P:
        return None
    y2 = (y * y) % _P
    u = (y2 - 1) % _P
    v = (_D * y2 + 1) % _P
    # Candidate x = u * v^3 * (u * v^7)^((p-5)/8) mod p (RFC 8032 §5.1.3)
    v3 = (v * v * v) % _P
    v7 = (v3 * v3 * v) % _P
    x = (u * v3 * pow((u * v7) % _P, (_P - 5) // 8, _P)) % _P
    check = (v * x * x) % _P
    if check != u:
        if check == (-u) % _P:
            x = (x * _I) % _P
        else:
            return None
    if x == 0 and sign == 1:
        return None
    if (x & 1) != sign:
        x = (_P - x) % _P
    return (x, y, 1, (x * y) % _P)


def ed25519_public_from_seed(seed: bytes) -> bytes:
    if len(seed) != 32:
        raise ValueError("Ed25519 seed must be exactly 32 bytes")
    h = bytearray(hashlib.sha512(seed).digest())
    h[0] &= 248
    h[31] &= 63
    h[31] |= 64
    a = int.from_bytes(h[:32], "little")
    return _point_encode(_point_mul(a, _B))


def ed25519_pubkey_is_safe(pubkey: bytes) -> bool:
    if len(pubkey) != 32:
        return False
    if pubkey == b"\x00" * 32 or pubkey == ZERO_SEED_PUBKEY:
        return False
    pt = _point_decode(pubkey)
    if pt is None:
        return False
    # Reject all 8 small-order torsion points: [8]A == O
    p2 = _point_add(pt, pt)
    p4 = _point_add(p2, p2)
    p8 = _point_add(p4, p4)
    if _point_equal(p8, _NEUTRAL):
        return False
    return True


def ed25519_sign(seed: bytes, msg: bytes) -> bytes:
    if len(seed) != 32:
        raise ValueError("Ed25519 seed must be exactly 32 bytes")
    h = bytearray(hashlib.sha512(seed).digest())
    h[0] &= 248
    h[31] &= 63
    h[31] |= 64
    a = int.from_bytes(h[:32], "little")
    prefix = bytes(h[32:])
    pub = _point_encode(_point_mul(a, _B))
    r = int.from_bytes(hashlib.sha512(prefix + msg).digest(), "little") % _L
    r_enc = _point_encode(_point_mul(r, _B))
    k = (
        int.from_bytes(hashlib.sha512(r_enc + pub + msg).digest(), "little")
        % _L
    )
    s = (r + k * a) % _L
    return r_enc + s.to_bytes(32, "little")


def ed25519_verify(sig: bytes, msg: bytes, pubkey: bytes) -> bool:
    if len(sig) != 64 or not ed25519_pubkey_is_safe(pubkey):
        return False
    a_pt = _point_decode(pubkey)
    r_pt = _point_decode(sig[:32])
    if a_pt is None or r_pt is None:
        return False
    s = int.from_bytes(sig[32:], "little")
    if s >= _L:
        return False
    k = (
        int.from_bytes(
            hashlib.sha512(sig[:32] + pubkey + msg).digest(), "little"
        )
        % _L
    )
    lhs = _point_mul(s, _B)
    rhs = _point_add(r_pt, _point_mul(k, a_pt))
    return _point_equal(lhs, rhs)


# ---- Wii DOL, SemVer, URL, JSON depth, and manifest helpers -----------------


def _addr_in_wii_ram(addr: int, size: int) -> bool:
    if size <= 0:
        return False
    if 0x80003100 <= addr < 0x81800000:
        return size <= (0x81800000 - addr)
    if 0x90000000 <= addr < 0x94000000:
        return size <= (0x94000000 - addr)
    return False


def validate_dol_header(hdr: bytes, file_size: int) -> Tuple[bool, str]:
    if len(hdr) < 256:
        return False, "DOL header shorter than 256 bytes"
    if file_size < UPDATE_DOL_MIN_BYTES or file_size > UPDATE_DOL_MAX_BYTES:
        return (
            False,
            f"DOL size {file_size} outside [{UPDATE_DOL_MIN_BYTES}, {UPDATE_DOL_MAX_BYTES}]",
        )
    entry = struct.unpack_from(">I", hdr, 0xE0)[0]
    if (entry & 3) != 0 or not _addr_in_wii_ram(entry, 4):
        return False, f"DOL entry 0x{entry:08x} invalid or outside Wii RAM"

    text_sections = 0
    entry_in_text = False
    ranges: List[Tuple[str, int, int]] = []
    for i in range(18):
        off = struct.unpack_from(">I", hdr, i * 4)[0]
        addr = struct.unpack_from(">I", hdr, 0x48 + i * 4)[0]
        sz = struct.unpack_from(">I", hdr, 0x90 + i * 4)[0]
        if sz == 0:
            continue
        if off < 0x100 or off > file_size or sz > file_size - off:
            return False, f"DOL section {i} file range out of bounds"
        if not _addr_in_wii_ram(addr, sz):
            return False, f"DOL section {i} RAM range 0x{addr:08x}+{sz} invalid"
        end = addr + sz
        label = f"section {i}"
        for other_label, o_start, o_end in ranges:
            if addr < o_end and o_start < end:
                return (
                    False,
                    f"DOL {label} (0x{addr:08x}..0x{end:08x}) overlaps {other_label} (0x{o_start:08x}..0x{o_end:08x})",
                )
        ranges.append((label, addr, end))
        if i < 7:
            text_sections += 1
            if sz >= 4 and entry >= addr and (entry - addr) <= sz - 4:
                entry_in_text = True
    if text_sections == 0 or not entry_in_text:
        return False, "DOL has no text section covering entry point"

    bss_addr = struct.unpack_from(">I", hdr, 0xD8)[0]
    bss_size = struct.unpack_from(">I", hdr, 0xDC)[0]
    if bss_size > 0:
        if not _addr_in_wii_ram(bss_addr, bss_size):
            return False, f"DOL BSS 0x{bss_addr:08x}+{bss_size} outside Wii RAM"
        bss_end = bss_addr + bss_size
        for other_label, o_start, o_end in ranges:
            if bss_addr < o_end and o_start < bss_end:
                return (
                    False,
                    f"DOL BSS (0x{bss_addr:08x}..0x{bss_end:08x}) overlaps {other_label} (0x{o_start:08x}..0x{o_end:08x})",
                )
    return True, "ok"


# Matches C parse_semver_span() in source/game/update_check.c:222-297:
# - ASCII whitespace trimming ONLY (' ', '\t', '\r', '\n')
# - optional 'v' or 'V' prefix
# - 3 or 4 dot-separated decimal components without leading zeros (<= 999999)
# - optional -prerelease (alnum/dot/dash) and/or +buildmeta (alnum/dot/dash)
_SEMVER_RE = re.compile(
    r"^[vV]?(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)"
    r"(?:\.(0|[1-9][0-9]*))?(?:-([0-9A-Za-z.\-]+))?(?:\+([0-9A-Za-z.\-]+))?$"
)


def parse_semver(
    text: str, *, allow_prerelease: bool = False
) -> Tuple[int, int, int, int, bool, str]:
    trimmed = text.strip(" \t\r\n")
    m = _SEMVER_RE.match(trimmed)
    if not m:
        raise ValueError(
            f"invalid SemVer {text!r} (expected M.m.p or M.m.p.h)"
        )
    parts = [int(m.group(i)) for i in (1, 2, 3)]
    hotfix = int(m.group(4)) if m.group(4) is not None else 0
    prerelease = m.group(5) is not None
    if prerelease and not allow_prerelease:
        raise ValueError(f"prerelease version {text!r} not allowed for release manifest")
    for p in parts + [hotfix]:
        if p > 999999:
            raise ValueError(f"SemVer component {p} exceeds 999999")
    norm = (
        f"{parts[0]}.{parts[1]}.{parts[2]}.{hotfix}"
        if m.group(4) is not None
        else f"{parts[0]}.{parts[1]}.{parts[2]}"
    )
    if prerelease:
        norm += "-" + m.group(5)
    return parts[0], parts[1], parts[2], hotfix, prerelease, norm


def _semver_sort_key(parsed: Tuple[int, int, int, int, bool, str]) -> Tuple[int, int, int, int, int]:
    # Release (prerelease=False -> 1) sorts greater than prerelease (True -> 0),
    # matching C update_semver_compare().
    return (parsed[0], parsed[1], parsed[2], parsed[3], 0 if parsed[4] else 1)


def validate_plain_http_url(url: str, label: str) -> None:
    if not url:
        raise ValueError(f"{label} must not be empty")
    if len(url) >= UPDATE_MAX_URL_LEN:
        raise ValueError(f"{label} exceeds {UPDATE_MAX_URL_LEN - 1} bytes")
    for ch in url:
        o = ord(ch)
        if o <= 0x20 or o >= 0x7F:
            raise ValueError(
                f"{label} contains whitespace, control, or non-ASCII characters"
            )
    low = url.lower()
    if low.startswith("https://"):
        raise ValueError(
            f"{label} uses https://; Wii updater requires a plain http:// URL"
        )
    if not low.startswith("http://"):
        raise ValueError(f"{label} must start with http://")
    rest = url[7:]
    slash_idx = len(rest)
    for sep in ("/", "?", "#"):
        idx = rest.find(sep)
        if idx != -1 and idx < slash_idx:
            slash_idx = idx
    auth = rest[:slash_idx]
    if not auth or "@" in auth:
        raise ValueError(f"{label} has empty host or disallowed userinfo")
    if ":" in auth:
        host, port_s = auth.split(":", 1)
        if not port_s.isdigit() or not (1 <= int(port_s) <= 65535):
            raise ValueError(f"{label} has invalid port {port_s!r}")
    else:
        host = auth
    if not host or len(host) >= 128 or any(c in host for c in "\\[]"):
        raise ValueError(f"{label} has invalid host {host!r}")

    # Mirror C update_url_parse() (source/game/update_check.c:452-476):
    # strip #fragment, prepend '/' when path starts with '?', enforce len < 256.
    raw_tail = rest[slash_idx:]
    hash_idx = raw_tail.find("#")
    if hash_idx != -1:
        raw_tail = raw_tail[:hash_idx]
    if not raw_tail:
        eff_path = "/"
    elif raw_tail.startswith("?"):
        eff_path = "/" + raw_tail
    else:
        eff_path = raw_tail
    if len(eff_path) >= 256:
        raise ValueError(f"{label} normalized path exceeds 255 bytes ({len(eff_path)})")


def validate_changelog(lines: List[str]) -> List[str]:
    if not lines:
        raise ValueError("at least one --changelog line is required")
    if len(lines) > UPDATE_MAX_SUMMARY_LINES:
        raise ValueError(
            f"at most {UPDATE_MAX_SUMMARY_LINES} changelog lines supported (got {len(lines)})"
        )
    cleaned: List[str] = []
    for idx, line in enumerate(lines, 1):
        # Validate printable ASCII BEFORE trimming so CR/LF/NBSP/VT never slip through.
        for ch in line:
            o = ord(ch)
            if o < 0x20 or o >= 0x7F:
                raise ValueError(
                    f"changelog line {idx} contains non-ASCII or control char U+{o:04X}"
                )
        s = line.strip(" ")
        if not s:
            raise ValueError(f"changelog line {idx} is empty")
        if len(s) >= UPDATE_MAX_SUMMARY_LEN:
            raise ValueError(
                f"changelog line {idx} exceeds {UPDATE_MAX_SUMMARY_LEN - 1} chars ({len(s)})"
            )
        cleaned.append(s)
    return cleaned


def scan_json_depth(raw: bytes, max_depth: int) -> None:
    if b"\x00" in raw:
        raise ValueError("JSON contains embedded NUL byte")
    if raw.startswith(b"\xef\xbb\xbf"):
        raise ValueError("JSON contains UTF-8 BOM")
    stack: List[int] = []
    in_str = False
    esc = False
    seen_root = False
    root_closed = False
    for b in raw:
        if in_str:
            if esc:
                esc = False
            elif b == ord("\\"):
                esc = True
            elif b == ord('"'):
                in_str = False
            continue
        if b in (0x20, 0x09, 0x0A, 0x0D):
            continue
        if root_closed:
            raise ValueError("trailing data after root JSON object")
        if b == ord('"'):
            if not seen_root:
                raise ValueError("JSON root must be an object")
            in_str = True
        elif b in (ord("{"), ord("[")):
            if not seen_root:
                if b != ord("{"):
                    raise ValueError("JSON root must be an object")
                seen_root = True
            if len(stack) >= max_depth:
                raise ValueError(f"JSON nesting exceeds max depth {max_depth}")
            stack.append(ord("}") if b == ord("{") else ord("]"))
        elif b in (ord("}"), ord("]")):
            if not stack or stack[-1] != b:
                raise ValueError("mismatched JSON bracket")
            stack.pop()
            if not stack:
                root_closed = True
        elif not seen_root:
            raise ValueError("JSON root must be an object")
    if in_str or stack or not root_closed:
        raise ValueError("truncated or malformed JSON structure")


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"non-RFC-8259 JSON constant rejected: {token!r}")


def sha256_file_with_head(path: Path, head_len: int = 0) -> Tuple[str, int, bytes]:
    """Single-pass SHA-256 + total size + optional leading bytes (avoids read-twice TOCTOU)."""
    h = hashlib.sha256()
    total = 0
    head = bytearray()
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            if head_len > 0 and len(head) < head_len:
                need = head_len - len(head)
                head.extend(chunk[:need])
            h.update(chunk)
            total += len(chunk)
    return h.hexdigest(), total, bytes(head)


def read_seed_file(path: Path) -> bytes:
    raw = path.read_bytes()
    if len(raw) == 32:
        seed = raw
    else:
        txt = raw.decode("ascii").strip(" \t\r\n")
        if len(txt) != 64:
            raise ValueError(
                f"seed file {path} must be 32 raw bytes or 64 hex characters"
            )
        seed = bytes.fromhex(txt)
    if seed == b"\x00" * 32:
        raise ValueError("refusing all-zero Ed25519 seed")
    return seed


def format_c_pubkey_array(pub: bytes) -> str:
    rows = []
    for i in range(0, 32, 8):
        rows.append("\t" + ", ".join(f"0x{b:02x}" for b in pub[i : i + 8]) + ",")
    return "{\n" + "\n".join(rows) + "\n}"


def extract_pubkey_from_c_source(path: Path) -> bytes:
    text = path.read_text(encoding="utf-8")
    # Strip C comments BEFORE searching so commented-out decoys cannot match.
    stripped = re.sub(r"/\*.*?\*/", "", text, flags=re.DOTALL)
    stripped = re.sub(r"//[^\n]*", "", stripped)
    m = re.search(
        r"s_release_ed25519_pubkey\s*\[[^\]]*\]\s*=\s*\{([^}]*)\}",
        stripped,
        re.DOTALL,
    )
    if not m:
        raise ValueError(f"could not find s_release_ed25519_pubkey in {path}")
    tokens = [t.strip() for t in m.group(1).split(",") if t.strip()]
    if len(tokens) == 1 and int(tokens[0], 0) == 0:
        return b"\x00" * 32
    if len(tokens) != 32:
        raise ValueError(
            f"expected 32 byte initializers in s_release_ed25519_pubkey, got {len(tokens)}"
        )
    vals = []
    for t in tokens:
        v = int(t, 0)
        if not (0 <= v <= 255):
            raise ValueError(f"byte value out of range: {t}")
        vals.append(v)
    return bytes(vals)


def _path_is_inside_git_repo(target: Path) -> bool:
    cur = target.resolve().parent
    while True:
        if (cur / ".git").exists():
            return True
        if cur.parent == cur:
            return False
        cur = cur.parent


def _windows_current_principal() -> str:
    user = os.environ.get("USERNAME", "").strip()
    if not user:
        raise RuntimeError(
            "cannot restrict Windows ACL: USERNAME environment variable is empty"
        )
    domain = os.environ.get("USERDOMAIN", "").strip()
    return f"{domain}\\{user}" if domain else user


def _restrict_windows_acl_fail_closed(path: Path) -> None:
    principal = _windows_current_principal()
    proc = subprocess.run(
        [
            "icacls",
            str(path),
            "/inheritance:r",
            "/grant:r",
            f"{principal}:(R,W)",
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"failed to restrict Windows ACL on {path} (icacls exit {proc.returncode}): "
            f"{proc.stderr.strip() or proc.stdout.strip()}"
        )


def _write_seed_restricted_atomic(out_seed: Path, seed_hex_line: bytes) -> None:
    """Write private seed via a same-directory temp file whose permissions are
    restricted and verified BEFORE any secret bytes are written, then atomically
    replace out_seed."""
    tmp_path = out_seed.parent / f".{out_seed.name}.{secrets.token_hex(8)}.tmp"
    try:
        if os.name == "nt":
            # 1. Create empty file exclusively first (no secret bytes yet).
            fd = os.open(str(tmp_path), os.O_WRONLY | os.O_CREAT | os.O_EXCL)
            os.close(fd)
            # 2. Restrict ACL to current user only; FAIL CLOSED on any error.
            _restrict_windows_acl_fail_closed(tmp_path)
            # 3. Write secret bytes only after ACL succeeded.
            with tmp_path.open("wb") as f:
                f.write(seed_hex_line)
                f.flush()
                os.fsync(f.fileno())
        else:
            fd = os.open(
                str(tmp_path),
                os.O_WRONLY | os.O_CREAT | os.O_EXCL,
                stat.S_IRUSR | stat.S_IWUSR,
            )
            try:
                os.fchmod(fd, stat.S_IRUSR | stat.S_IWUSR)
                mode = stat.S_IMODE(os.fstat(fd).st_mode)
                if mode != (stat.S_IRUSR | stat.S_IWUSR):
                    raise RuntimeError(
                        f"failed to enforce 0600 permissions on {tmp_path} (got {oct(mode)})"
                    )
                with os.fdopen(fd, "wb") as f:
                    fd = -1
                    f.write(seed_hex_line)
                    f.flush()
                    os.fsync(f.fileno())
            finally:
                if fd >= 0:
                    os.close(fd)
        os.replace(str(tmp_path), str(out_seed))
    except BaseException:
        try:
            if tmp_path.exists():
                tmp_path.unlink()
        except OSError:
            pass
        raise


# ---- CLI subcommands --------------------------------------------------------


def cmd_keygen(args: argparse.Namespace) -> int:
    out_seed = Path(args.out_seed)
    if not args.allow_in_repo and _path_is_inside_git_repo(out_seed):
        raise SystemExit(
            f"ERROR: refusing to write private seed inside a git worktree: {out_seed}\n"
            "Write outside the repo (e.g. _persist/updater-keys/) or pass --allow-in-repo."
        )
    if out_seed.exists() and not args.force:
        raise SystemExit(
            f"ERROR: seed file already exists: {out_seed} (pass --force to overwrite)"
        )
    out_seed.parent.mkdir(parents=True, exist_ok=True)

    # Generate non-zero seed whose derived pubkey passes all safety checks.
    while True:
        seed = secrets.token_bytes(32)
        if seed == b"\x00" * 32:
            continue
        pub = ed25519_public_from_seed(seed)
        if ed25519_pubkey_is_safe(pub):
            break

    # Enforce permissions BEFORE writing secret bytes; NEVER print seed!
    _write_seed_restricted_atomic(out_seed, (seed.hex() + "\n").encode("ascii"))

    if args.out_pubkey:
        out_pub = Path(args.out_pubkey)
        out_pub.parent.mkdir(parents=True, exist_ok=True)
        out_pub.write_text(pub.hex() + "\n", encoding="ascii")

    print(f"Wrote private Ed25519 seed (kept secret): {out_seed}")
    print(f"Public key (hex): {pub.hex()}")
    print("Public key (C array):")
    print(format_c_pubkey_array(pub))
    return 0


def cmd_pubkey(args: argparse.Namespace) -> int:
    seed = read_seed_file(Path(args.seed))
    pub = ed25519_public_from_seed(seed)
    if not ed25519_pubkey_is_safe(pub):
        raise SystemExit("ERROR: derived public key failed safety checks")
    if args.c_array:
        print(format_c_pubkey_array(pub))
    else:
        print(pub.hex())
    return 0


def build_signed_envelope(
    *,
    seed: bytes,
    version: str,
    release_seq: int,
    changelog: List[str],
    dol_path: Path,
    dol_url: str,
    meta_xml_path: Optional[Path] = None,
    meta_xml_url: Optional[str] = None,
    min_asset_schema: int = 0,
    manual_update_required: bool = False,
) -> Tuple[bytes, bytes, dict]:
    if (
        not isinstance(release_seq, int)
        or isinstance(release_seq, bool)
        or release_seq < 1
        or release_seq > RELEASE_SEQ_MAX
    ):
        raise ValueError("release_seq must be an integer in [1, 2^53 - 1]")
    if (
        not isinstance(min_asset_schema, int)
        or isinstance(min_asset_schema, bool)
        or min_asset_schema < 0
        or min_asset_schema > 0xFFFFFFFF
    ):
        raise ValueError("min_asset_schema must be an integer in [0, 2^32 - 1]")
    if not isinstance(manual_update_required, bool):
        raise ValueError("manual_update_required must be a boolean")

    _, _, _, _, _, norm_ver = parse_semver(version, allow_prerelease=False)
    clean_cl = validate_changelog(changelog)
    validate_plain_http_url(dol_url, "dol_url")

    dol_sha, dol_size, hdr = sha256_file_with_head(dol_path, 256)
    ok_dol, dol_reason = validate_dol_header(hdr, dol_size)
    if not ok_dol:
        raise ValueError(f"DOL validation failed for {dol_path}: {dol_reason}")

    if (meta_xml_path is None) != (meta_xml_url is None):
        raise ValueError("--meta-xml and --meta-xml-url must be provided together")

    payload: dict[str, Any] = {
        "schema_version": 1,
        "release_seq": release_seq,
        "version": norm_ver,
        "changelog": clean_cl,
        "dol_url": dol_url,
        "dol_size": dol_size,
        "dol_sha256": dol_sha,
    }
    if meta_xml_path is not None and meta_xml_url is not None:
        validate_plain_http_url(meta_xml_url, "meta_xml_url")
        meta_sha, meta_size, _ = sha256_file_with_head(meta_xml_path, 0)
        if meta_size == 0 or meta_size > UPDATE_META_XML_MAX_BYTES:
            raise ValueError(
                f"meta.xml size {meta_size} outside [1, {UPDATE_META_XML_MAX_BYTES}]"
            )
        payload["meta_xml_url"] = meta_xml_url
        payload["meta_xml_sha256"] = meta_sha

    if min_asset_schema > 0:
        payload["min_asset_schema"] = min_asset_schema
    if manual_update_required:
        payload["manual_update_required"] = True

    json_bytes = json.dumps(
        payload, ensure_ascii=True, separators=(",", ":")
    ).encode("ascii")
    if UPDATE_MANIFEST_HEADER_LEN + len(json_bytes) > UPDATE_MANIFEST_MAX_BYTES:
        raise ValueError(
            f"signed manifest exceeds {UPDATE_MANIFEST_MAX_BYTES} bytes"
        )

    pub = ed25519_public_from_seed(seed)
    if not ed25519_pubkey_is_safe(pub):
        raise ValueError("signing key failed safety checks")
    sig = ed25519_sign(seed, UPDATE_MANIFEST_DOMAIN_PREFIX + json_bytes)
    envelope = (
        UPDATE_MANIFEST_HEADER_PREFIX
        + sig.hex().encode("ascii")
        + b"\n"
        + json_bytes
    )

    # Self-verify before returning.
    verify_signed_envelope(envelope, pub)
    return envelope, pub, payload


def verify_signed_envelope(
    envelope: bytes,
    pubkey: bytes,
    *,
    current_version: Optional[str] = None,
    current_release_seq: Optional[int] = None,
    dol_path: Optional[Path] = None,
    meta_xml_path: Optional[Path] = None,
) -> dict:
    if len(envelope) > UPDATE_MANIFEST_MAX_BYTES:
        raise ValueError(
            f"manifest size {len(envelope)} exceeds {UPDATE_MANIFEST_MAX_BYTES} bytes"
        )
    if not ed25519_pubkey_is_safe(pubkey):
        raise ValueError("public key is unprovisioned, zero-seed, or small-order")
    if len(envelope) < UPDATE_MANIFEST_HEADER_LEN + 2:
        raise ValueError("manifest too short for CWUPD1 header")
    if not envelope.startswith(UPDATE_MANIFEST_HEADER_PREFIX):
        raise ValueError("manifest missing 'CWUPD1 ' prefix")
    if envelope[UPDATE_MANIFEST_HEADER_LEN - 1 : UPDATE_MANIFEST_HEADER_LEN] != b"\n":
        raise ValueError("manifest header missing LF terminator at byte 135")

    sig_hex = envelope[7:135].decode("ascii")
    try:
        sig = bytes.fromhex(sig_hex)
    except ValueError as exc:
        raise ValueError("manifest signature is not valid hex") from exc
    if len(sig) != 64:
        raise ValueError("manifest signature must be 64 bytes")

    json_bytes = envelope[UPDATE_MANIFEST_HEADER_LEN:]
    # Verify signature BEFORE parsing JSON!
    if not ed25519_verify(sig, UPDATE_MANIFEST_DOMAIN_PREFIX + json_bytes, pubkey):
        raise ValueError("Ed25519 signature verification failed")

    scan_json_depth(json_bytes, UPDATE_MANIFEST_MAX_JSON_DEPTH)
    obj = json.loads(
        json_bytes.decode("utf-8"), parse_constant=_reject_json_constant
    )
    if not isinstance(obj, dict):
        raise ValueError("JSON root must be an object")

    if obj.get("schema_version") != 1 or isinstance(obj.get("schema_version"), bool):
        raise ValueError("schema_version must be integer 1")
    seq = obj.get("release_seq")
    if (
        not isinstance(seq, int)
        or isinstance(seq, bool)
        or seq < 1
        or seq > RELEASE_SEQ_MAX
    ):
        raise ValueError("invalid release_seq")
    ver = obj.get("version")
    if not isinstance(ver, str):
        raise ValueError("missing version string")
    cand_v = parse_semver(ver, allow_prerelease=False)

    cl = obj.get("changelog")
    if not isinstance(cl, list) or not all(isinstance(x, str) for x in cl):
        raise ValueError("changelog must be an array of strings")
    validate_changelog(cl)

    dol_url = obj.get("dol_url")
    if not isinstance(dol_url, str):
        raise ValueError("missing dol_url")
    validate_plain_http_url(dol_url, "dol_url")

    dol_size = obj.get("dol_size")
    if (
        not isinstance(dol_size, int)
        or isinstance(dol_size, bool)
        or dol_size < UPDATE_DOL_MIN_BYTES
        or dol_size > UPDATE_DOL_MAX_BYTES
    ):
        raise ValueError("invalid dol_size")

    dol_sha = obj.get("dol_sha256")
    if not isinstance(dol_sha, str) or not re.fullmatch(r"[0-9a-f]{64}", dol_sha):
        raise ValueError("dol_sha256 must be 64 lowercase hex chars")

    has_meta_url = obj.get("meta_xml_url") is not None
    has_meta_sha = obj.get("meta_xml_sha256") is not None
    if has_meta_url != has_meta_sha:
        raise ValueError("meta_xml_url and meta_xml_sha256 must appear together")
    if has_meta_url:
        if not isinstance(obj["meta_xml_url"], str):
            raise ValueError("meta_xml_url must be string")
        validate_plain_http_url(obj["meta_xml_url"], "meta_xml_url")
        if not isinstance(obj["meta_xml_sha256"], str) or not re.fullmatch(
            r"[0-9a-f]{64}", obj["meta_xml_sha256"]
        ):
            raise ValueError("meta_xml_sha256 must be 64 lowercase hex chars")

    # Optional min_asset_schema: absent/null or exact uint32 (matching update_check.c:1204-1210).
    if "min_asset_schema" in obj and obj["min_asset_schema"] is not None:
        mas = obj["min_asset_schema"]
        if (
            not isinstance(mas, int)
            or isinstance(mas, bool)
            or mas < 0
            or mas > 0xFFFFFFFF
        ):
            raise ValueError("min_asset_schema must be an integer in [0, 2^32 - 1]")

    # Optional manual_update_required: absent/null or JSON boolean (update_check.c:1213-1218).
    if "manual_update_required" in obj and obj["manual_update_required"] is not None:
        mur = obj["manual_update_required"]
        if not isinstance(mur, bool):
            raise ValueError("manual_update_required must be a boolean")

    if current_release_seq is not None and seq <= current_release_seq:
        raise ValueError(
            f"anti-replay rejection: release_seq {seq} <= current {current_release_seq}"
        )
    if current_version is not None:
        cur_v = parse_semver(current_version, allow_prerelease=True)
        if _semver_sort_key(cand_v) <= _semver_sort_key(cur_v):
            raise ValueError(
                f"version {cand_v[5]} is not newer than current {cur_v[5]}"
            )

    if dol_path is not None:
        actual_sha, actual_size, hdr = sha256_file_with_head(dol_path, 256)
        ok_dol, dol_reason = validate_dol_header(hdr, actual_size)
        if not ok_dol:
            raise ValueError(f"DOL validation failed for {dol_path}: {dol_reason}")
        if actual_size != dol_size or actual_sha != dol_sha:
            raise ValueError(
                f"DOL mismatch: manifest=({dol_size}, {dol_sha}) actual=({actual_size}, {actual_sha})"
            )
    if meta_xml_path is not None:
        if not has_meta_sha:
            raise ValueError("--meta-xml provided but manifest has no meta_xml_sha256")
        actual_msha, actual_msize, _ = sha256_file_with_head(meta_xml_path, 0)
        if actual_msize == 0 or actual_msize > UPDATE_META_XML_MAX_BYTES:
            raise ValueError(
                f"meta.xml size {actual_msize} outside [1, {UPDATE_META_XML_MAX_BYTES}]"
            )
        if actual_msha != obj["meta_xml_sha256"]:
            raise ValueError(
                f"meta.xml SHA-256 mismatch: manifest={obj['meta_xml_sha256']} actual={actual_msha}"
            )
    return obj


def read_release_seq_file(path: Path) -> int:
    """Read and fail-closed validate a monotonic integer from RELEASE_SEQ."""
    try:
        with path.open("rb") as f:
            st = os.fstat(f.fileno())
            if not stat.S_ISREG(st.st_mode):
                raise ValueError(f"RELEASE_SEQ path {path} is not a regular file")
            raw_bytes = f.read(65)
    except OSError as exc:
        raise ValueError(f"cannot read RELEASE_SEQ file {path}: {exc}") from exc
    if len(raw_bytes) > 64:
        raise ValueError(
            f"RELEASE_SEQ file {path} exceeds 64-byte cap"
        )
    try:
        text = raw_bytes.decode("ascii").strip(" \t\r\n")
    except UnicodeDecodeError as exc:
        raise ValueError(f"RELEASE_SEQ file {path} is not valid ASCII") from exc
    if not re.fullmatch(r"[1-9][0-9]*", text):
        raise ValueError(
            f"RELEASE_SEQ file {path} ({text!r}) must contain a positive decimal integer without leading zeros"
        )
    seq = int(text, 10)
    if seq > RELEASE_SEQ_MAX:
        raise ValueError(
            f"RELEASE_SEQ file {path} ({seq}) exceeds max safe JSON integer {RELEASE_SEQ_MAX}"
        )
    return seq


def cmd_sign(args: argparse.Namespace) -> int:
    if args.release_seq is not None:
        release_seq = args.release_seq
    elif args.release_seq_file is not None:
        if not args.release_seq_file.strip():
            raise ValueError("--release-seq-file must not be empty")
        release_seq = read_release_seq_file(Path(args.release_seq_file))
    else:
        release_seq = read_release_seq_file(DEFAULT_RELEASE_SEQ_PATH)
    seed = read_seed_file(Path(args.seed))
    envelope, pub, payload = build_signed_envelope(
        seed=seed,
        version=args.version,
        release_seq=release_seq,
        changelog=args.changelog,
        dol_path=Path(args.dol),
        dol_url=args.dol_url,
        meta_xml_path=Path(args.meta_xml) if args.meta_xml else None,
        meta_xml_url=args.meta_xml_url,
        min_asset_schema=args.min_asset_schema,
        manual_update_required=args.manual_update_required,
    )
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(envelope)
    print(f"Signed CWUPD1 manifest -> {out} ({len(envelope)} bytes)")
    print(f"  version:     {payload['version']} (release_seq={payload['release_seq']})")
    print(f"  dol_size:    {payload['dol_size']} bytes")
    print(f"  dol_sha256:  {payload['dol_sha256']}")
    print(f"  pubkey_hex:  {pub.hex()}")
    return 0


def cmd_verify(args: argparse.Namespace) -> int:
    if args.pubkey_hex:
        pub = bytes.fromhex(args.pubkey_hex.strip())
    elif args.pubkey_file:
        pub = bytes.fromhex(Path(args.pubkey_file).read_text(encoding="ascii").strip())
    elif args.from_source:
        pub = extract_pubkey_from_c_source(Path(args.from_source))
    else:
        raise SystemExit("ERROR: pass one of --pubkey-hex, --pubkey-file, or --from-source")

    envelope = Path(args.manifest).read_bytes()
    obj = verify_signed_envelope(
        envelope,
        pub,
        current_version=args.current_version,
        current_release_seq=args.current_release_seq,
        dol_path=Path(args.dol) if args.dol else None,
        meta_xml_path=Path(args.meta_xml) if args.meta_xml else None,
    )
    print(
        f"VERIFIED OK: version={obj['version']} release_seq={obj['release_seq']} "
        f"dol_size={obj['dol_size']} dol_sha256={obj['dol_sha256']}"
    )
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        description="Offline Ed25519 keygen, CWUPD1 manifest signer, and verifier for CaveWii_v2."
    )
    sub = p.add_subparsers(dest="cmd", required=True)

    kg = sub.add_parser("keygen", help="Generate a new offline Ed25519 signing seed.")
    kg.add_argument("--out-seed", required=True, help="Output path for 32-byte hex seed (outside repo)")
    kg.add_argument("--out-pubkey", help="Optional output path for 64-hex public key")
    kg.add_argument("--force", action="store_true", help="Overwrite existing seed file")
    kg.add_argument(
        "--allow-in-repo",
        action="store_true",
        help="Allow writing inside a git worktree (for temporary tests only)",
    )
    kg.set_defaults(func=cmd_keygen)

    pk = sub.add_parser("pubkey", help="Print public key from an existing seed file.")
    pk.add_argument("--seed", required=True, help="Path to seed file")
    pk.add_argument("--c-array", action="store_true", help="Format as C byte-array initializer")
    pk.set_defaults(func=cmd_pubkey)

    sg = sub.add_parser("sign", help="Sign a CWUPD1 release manifest.")
    sg.add_argument("--seed", required=True, help="Path to Ed25519 seed file")
    sg.add_argument("--dol", required=True, help="Path to Wii release .dol file")
    sg.add_argument("--dol-url", required=True, help="Plain http:// URL for the .dol")
    sg.add_argument("--version", required=True, help="3-or-4-part release SemVer (e.g. 0.1.3)")
    seq_grp = sg.add_mutually_exclusive_group(required=False)
    seq_grp.add_argument(
        "--release-seq",
        type=int,
        default=None,
        help="Optional explicit monotonic integer release_seq >= 1 (default: read from RELEASE_SEQ)",
    )
    seq_grp.add_argument(
        "--release-seq-file",
        default=None,
        help="Path to RELEASE_SEQ file (default: repo-root RELEASE_SEQ)",
    )
    sg.add_argument(
        "--changelog",
        action="append",
        required=True,
        help="ASCII changelog bullet (repeat up to 6 times)",
    )
    sg.add_argument("--meta-xml", help="Optional path to HBC meta.xml")
    sg.add_argument("--meta-xml-url", help="Optional plain http:// URL for meta.xml")
    sg.add_argument("--min-asset-schema", type=int, default=0, help="Optional min_asset_schema uint32")
    sg.add_argument(
        "--manual-update-required",
        action="store_true",
        help="Flag release as manual-update-only",
    )
    sg.add_argument("--out", required=True, help="Output path for signed manifest.cwupd")
    sg.set_defaults(func=cmd_sign)

    vf = sub.add_parser("verify", help="Verify a signed CWUPD1 manifest.")
    vf.add_argument("--manifest", required=True, help="Path to signed manifest.cwupd")
    key_grp = vf.add_mutually_exclusive_group(required=True)
    key_grp.add_argument("--pubkey-hex", help="64-hex Ed25519 public key")
    key_grp.add_argument("--pubkey-file", help="Path to file containing 64-hex Ed25519 public key")
    key_grp.add_argument(
        "--from-source",
        help="Extract s_release_ed25519_pubkey directly from source/network/update_check_net.c",
    )
    vf.add_argument("--dol", help="Optional .dol file to cross-check header, size & SHA-256")
    vf.add_argument("--meta-xml", help="Optional meta.xml file to cross-check size & SHA-256")
    vf.add_argument("--current-version", help="Optional current version for newer-than check")
    vf.add_argument("--current-release-seq", type=int, help="Optional current seq for anti-replay check")
    vf.set_defaults(func=cmd_verify)

    return p


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except (ValueError, RuntimeError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
