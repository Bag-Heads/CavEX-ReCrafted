"""Stopped-game, disposable-card fixtures used by new_player_card.py.

All writes are confined to manifest roots, snapshotted before the first write.
Local card mode and explicit remote Stage mode; no device discovery or launch.
"""
import gzip
import hashlib
import json
import os
import re
import shutil
import socket
import struct
import sys
import time
from contextlib import contextmanager
from pathlib import Path
from tempfile import TemporaryDirectory
import zlib
from new_player_card import atomic_json, inventory, is_link


def sha(data):
    return hashlib.sha256(data).hexdigest()


def fixture_inputs(card, backup, *sources):
    card, backup = safe(card), safe(backup)
    for source in sources:
        source = safe(source)
        if (not source.exists() or source == card or card in source.parents
                or source in card.parents or source == backup or backup in source.parents or source in backup.parents):
            raise ValueError("fixtures must exist outside card and disjoint from backup")


def safe(path):
    path = Path(path).absolute()
    if any(is_link(p) for p in (path, *path.parents)):
        raise ValueError("links/junctions are refused: " + str(path))
    return path.resolve()


def folded(root, relative):
    """Resolve FAT spelling and reject ambiguous host directories."""
    current = safe(root)
    for part in Path(relative).parts:
        if part in ("", ".", "..") or ":" in part or "\\" in part:
            raise ValueError("unsafe fixture path")
        matches = [p for p in current.iterdir() if p.name.casefold() == part.casefold()] if current.is_dir() else []
        if len(matches) > 1:
            raise ValueError("casefold collision: " + str(current / part))
        current = safe(matches[0] if matches else current / part)
    return current


def tree(path):
    if not path.exists():
        return {"absent": True}
    if path.is_dir():
        result = inventory(path)
        names = [p.casefold() for p in result]
        if len(set(names)) != len(names):
            raise ValueError("casefold collision in fixture tree")
        return {"directory": result}
    return {"file": sha(path.read_bytes())}


def begin(card, backup, run_id, roots, mode, dry_run):
    card, backup = safe(card), safe(backup)
    if not card.is_dir() or backup.exists() or card == backup or card in backup.parents or backup in card.parents:
        raise ValueError("existing card and fresh disjoint backup required")
    paths = [folded(card, r) for r in roots]
    before = [tree(p) for p in paths]
    # Parent directories created by us are also owned, but removed only empty.
    parents = set()
    for p in paths:
        for parent in p.parents:
            if parent == card:
                break
            if not parent.exists():
                parents.add(parent.relative_to(card).as_posix())
    record = dict(card=str(card), run_id=run_id, mode=mode,
                  roots=[p.relative_to(card).as_posix() for p in paths],
                  before=before, parents=sorted(parents))
    if not dry_run:
        backup.mkdir(parents=True)
        for i, (p, state) in enumerate(zip(paths, before)):
            if "directory" in state:
                shutil.copytree(p, backup / str(i))
            elif "file" in state:
                shutil.copyfile(p, backup / str(i))
            if "absent" not in state and tree(backup / str(i)) != state:
                raise ValueError("snapshot hash mismatch")
            if tree(p) != state:
                raise ValueError("card changed during snapshot")
        (backup / "fixture.json").write_text(json.dumps(record, indent=2), encoding="utf-8")
    return card, backup, paths, record


def load(backup, run_id):
    backup = safe(backup)
    r = json.loads((backup / "fixture.json").read_text(encoding="utf-8"))
    if r["run_id"] != run_id or (backup / "fixture-restored.json").exists():
        raise ValueError("wrong run or fixture already restored")
    card = safe(r["card"])
    for i, state in enumerate(r["before"]):
        if "absent" not in state and tree(backup / str(i)) != state:
            raise ValueError("corrupted fixture snapshot")
    for relative in r["roots"]:
        tree(folded(card, relative))  # preflight all links before any write
    return card, backup, r


def restore_fixture(backup, run_id, dry_run=False):
    card, backup, r = load(backup, run_id)
    paths = [folded(card, name) for name in r["roots"]]
    if dry_run:
        return dict(status="DRY_RUN", restore=r["roots"])
    for i, (p, state) in enumerate(zip(paths, r["before"])):
        if p.is_dir():
            shutil.rmtree(p)
        elif p.exists():
            p.unlink()
        if "directory" in state:
            shutil.copytree(backup / str(i), p)
        elif "file" in state:
            p.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(backup / str(i), p)
        if tree(p) != state:
            raise ValueError("restore SHA256 mismatch: " + str(p))
    for name in sorted(r["parents"], key=lambda n: len(Path(n).parts), reverse=True):
        p = folded(card, name)
        if p.is_dir() and not any(p.iterdir()):
            p.rmdir()
    result = dict(status="PASS", run_id=run_id, hashes=r["before"])
    (backup / "fixture-restored.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    return result


def nbt_level(world):
    """Small strict reader for fixture spawn/tag fields (gzip Beta level.dat)."""
    data = gzip.decompress((safe(world) / "level.dat").read_bytes())
    return nbt_root(data)["Data"]


def nbt_root(data):
    offset = 0

    def take(n):
        nonlocal offset
        if n < 0 or offset + n > len(data):
            raise ValueError("truncated fixture NBT")
        result = data[offset:offset+n]
        offset += n
        return result

    def number(fmt):
        return struct.unpack(fmt, take(struct.calcsize(fmt)))[0]

    def string():
        return take(number(">H")).decode("utf-8")

    def payload(tag, depth=0):
        if depth > 64:
            raise ValueError("fixture NBT nesting")
        if tag in (1, 2, 3, 4, 5, 6):
            return number({1:">b", 2:">h", 3:">i", 4:">q", 5:">f", 6:">d"}[tag])
        if tag == 7:
            return take(number(">i"))
        if tag == 8:
            return string()
        if tag == 9:
            subtype, count = number(">B"), number(">i")
            if not 0 <= count <= len(data):
                raise ValueError("bad fixture list length")
            return [payload(subtype, depth+1) for _ in range(count)]
        if tag == 10:
            result = {}
            while True:
                subtype = number(">B")
                if not subtype:
                    return result
                name = string()
                result[name] = payload(subtype, depth+1)
        if tag in (11, 12):
            return take(number(">i") * (4 if tag == 11 else 8))
        raise ValueError("unsupported fixture NBT tag")

    if number(">B") != 10:
        raise ValueError("fixture NBT must be compound")
    string()
    return payload(10)


def corrupt_world(card, backup, run_id, fixture, slot="CavEX Tutorial", dry_run=False):
    if not slot or slot in (".", "..") or any(c in slot for c in "/\\:"):
        raise ValueError("unsafe test save slot")
    fixture = safe(fixture)
    fixture_inputs(card, backup, fixture)
    inventory(fixture)
    level = nbt_level(fixture)
    sx, sz = level["SpawnX"] // 16, level["SpawnZ"] // 16
    pos = level.get("Player", {}).get("Pos")
    if pos and max(abs(int(pos[0] // 16)-sx), abs(int(pos[2] // 16)-sz)) > 1:
        raise ValueError("fixture player must be saved next to spawn")
    # Pick ONE valid existing record closest to spawn, at most one chunk away.
    choices = []
    for path in sorted((fixture / "region").glob("r.*.*.mcr")):
        m = re.fullmatch(r"r\.(-?\d+)\.(-?\d+)\.mcr", path.name)
        if not m:
            continue
        rx, rz = map(int, m.groups())
        raw = path.read_bytes()
        if len(raw) < 8192:
            continue
        for k in range(1024):
            cx, cz = rx*32 + k % 32, rz*32 + k // 32
            if max(abs(cx-sx), abs(cz-sz)) > 1:
                continue
            claim = int.from_bytes(raw[k*4:k*4+4], "big")
            start, count = (claim >> 8)*4096, claim & 255
            overlap = any(j != k and (other := int.from_bytes(raw[j*4:j*4+4], "big")) & 255
                          and (other >> 8)*4096 < start+count*4096
                          and start < ((other >> 8)+(other & 255))*4096 for j in range(1024))
            if start >= 8192 and count and start+count*4096 <= len(raw) and not overlap:
                choices.append((abs(cx-sx)+abs(cz-sz), cx, cz, path, raw, start, count))
    if not choices or (fixture / "quarantine").exists() or (fixture / "npj-damaged.bin").exists():
        raise ValueError("clean fixture needs a valid chunk within one chunk of spawn")
    _, cx, cz, source, raw, start, count = min(choices, key=lambda v: v[:3])
    # Oversize length leaves the location table, neighbours and allocation intact.
    damaged = bytearray(raw)
    damaged[start:start+4] = (count*4096+1).to_bytes(4, "big")
    expected = bytes(damaged[start:start+count*4096])
    relative = "apps/cavex-recrafted/saves/" + slot
    card, backup, paths, record = begin(card, backup, run_id, [relative], "corrupt-world", dry_run)
    witness = dict(chunk=[cx, cz], spawn_chunk=[sx, sz], region=source.name,
                   sector=start//4096, sectors=count, length=count*4096+1,
                   damaged_sha256=sha(expected), fixture_hashes=inventory(fixture))
    if not dry_run:
        dest = paths[0]
        if dest.exists():
            shutil.rmtree(dest)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(fixture, dest)
        if inventory(dest) != witness["fixture_hashes"]:
            raise ValueError("staged copy hash mismatch")
        (dest / "region" / source.name).write_bytes(damaged)
        (dest / "npj-damaged.bin").write_bytes(expected)
        witness["world"] = dest.relative_to(card).as_posix()
        record["witness"] = witness
        (backup / "fixture.json").write_text(json.dumps(record, indent=2), encoding="utf-8")
    return dict(status="DRY_RUN" if dry_run else "PASS", **witness)


def verify_recovery(backup, run_id):
    card, _, r = load(backup, run_id)
    if r["mode"] != "corrupt-world":
        raise ValueError("not a recovery fixture")
    w = r["witness"]
    world = folded(card, w["world"])
    bins = list((world / "quarantine").rglob("*.bin"))
    if len(bins) != 1 or sha(bins[0].read_bytes()) != w["damaged_sha256"]:
        raise ValueError("expected exactly one byte-identical quarantine .bin")
    return dict(status="PASS", chunk=w["chunk"], quarantine_sha256=w["damaged_sha256"])


def stage_migration(card, backup, run_id, fixture, dol, config, dry_run=False):
    fixture, dol, config = safe(fixture), safe(dol), safe(config)
    fixture_inputs(card, backup, fixture, dol, config)
    if not dol.is_file() or not config.is_file():
        raise ValueError("DOL and config fixtures must be regular files")
    dol_hash = sha(dol.read_bytes())
    hashes = inventory(fixture)
    level = nbt_level(fixture)
    if (type(level.get("CaveWiiSaveVersion")) is not int
            or not 1 <= level["CaveWiiSaveVersion"] <= 5
            or type(level.get("CaveWiiGenerator")) is not int
            or level["CaveWiiGenerator"] != 1):
        raise ValueError("migration world fixture must be ReCrafted tagged")
    default = config.read_bytes()
    edited = json.loads(default)
    edited.setdefault("render", {})["mipmaps"] = not edited.get("render", {}).get("mipmaps", False)
    edited = (json.dumps(edited, indent=1) + "\n").encode()
    # CavEX and cavex are ONE FAT directory. Sentinels coexist there; never
    # pretend differently cased directories can represent separate installs.
    roots = ["apps/CavEX", "config.json", "saves", "apps/cavex-recrafted"]
    card, backup, paths, r = begin(card, backup, run_id, roots, "stage-migration", dry_run)
    if dry_run:
        return dict(status="DRY_RUN", roots=r["roots"], edited_sha256=sha(edited))
    legacy, root_config, root_saves, home = paths
    # Every replaced root was snapshotted and verified by begin().
    for p in paths[:3]:
        if p.is_dir():
            shutil.rmtree(p)
        elif p.exists():
            p.unlink()
    legacy.mkdir(parents=True)
    root_saves.mkdir()
    home.mkdir(parents=True, exist_ok=True)
    # Retain the installed release's boot/assets/templates; clear only the
    # snapshotted migration destinations so this boot actually performs a copy.
    for name in ("config.json", "saves", ".migration-v1"):
        p = folded(home, name)
        if p.is_dir():
            shutil.rmtree(p)
        elif p.exists():
            p.unlink()
    shutil.copyfile(dol, legacy / "boot.dol")
    if sha((legacy / "boot.dol").read_bytes()) != dol_hash:
        raise ValueError("DOL fixture copy hash mismatch")
    (legacy / "config.json").write_bytes(edited)
    root_config.write_bytes(default)
    shutil.copytree(fixture, legacy / "saves" / "NPJ migration world")
    if inventory(legacy / "saves" / "NPJ migration world") != hashes:
        raise ValueError("migration fixture copy hash mismatch")
    (legacy / "upstream-test.txt").write_bytes(b"upstream CavEX sentinel; leave intact\n")
    (legacy / "upstream-assets").mkdir()
    (legacy / "upstream-assets" / "terrain.png").write_bytes(b"upstream-like fixture\x00\xff")
    (root_saves / "upstream-test.txt").write_bytes(b"unowned upstream save sentinel\n")
    r["originals"] = [tree(p) for p in paths[:3]]
    r["edited_sha256"] = sha(edited)
    r["world_hashes"] = hashes
    (backup / "fixture.json").write_text(json.dumps(r, indent=2), encoding="utf-8")
    return dict(status="PASS", originals=r["originals"], edited_sha256=sha(edited))


def verify_migration(backup, run_id):
    card, _, r = load(backup, run_id)
    if r["mode"] != "stage-migration":
        raise ValueError("not a migration fixture")
    if [tree(folded(card, n)) for n in r["roots"][:3]] != r["originals"]:
        raise ValueError("legacy/root/upstream originals changed")
    home = folded(card, r["roots"][3])
    receipt = (home / ".migration-v1" / "complete.txt").read_text(encoding="utf-8")
    if (not receipt.startswith("ReCrafted migration 1\n")
            or not re.search(r"summary copied=\d+ conflicts=0 excluded=\d+\n$", receipt)
            or "copied " not in receipt or "config.json -> " not in receipt
            or "NPJ migration world -> " not in receipt):
        raise ValueError("missing/invalid completed migration receipt")
    if sha((home / "config.json").read_bytes()) != r["edited_sha256"]:
        raise ValueError("edited app-local config did not win")
    if inventory(home / "saves" / "NPJ migration world") != r["world_hashes"]:
        raise ValueError("migrated world hash mismatch")
    return dict(status="PASS", receipt_sha256=sha(receipt.encode()),
                config_sha256=r["edited_sha256"], world_hashes=r["world_hashes"],
                originals=r["originals"])


# Remote fixtures/journey saves. No legacy/root writes or remote migration.
REMOTE_SAVES = "sd:/apps/cavex-recrafted/saves"
# Read-only Stage tree selector for the game's imported texture packs (B68 Part D).
APP_TEXTUREPACKS_SELECTOR = "recrafted_texturepacks"
APP_TEXTUREPACKS_ROOT = "sd:/apps/cavex-recrafted/texturepacks"
STAGE_REPLY_MAX = 2 * 1024 * 1024
# Largest CWSAVES1 tree reply the server can send (stage_saves.h tree walk):
# 4096 entries; root + "/" + rel <= 240 bytes, so rel <= 230 bytes for the
# shortest root (sd:/saves, 9) -> 460 hex chars; a file is < 8 MiB (7 digits).
# Entry = len(',{"rel_path_hex":"') 18 + 460 + len('","bytes":') 10 + 7
#       + len(',"sha256":"') 11 + 64 + len('"}') 2 = 572 bytes.
# Head (43 + root_abs <= 575 + 13) plus trailer (< 64) fit in 1024.
STAGE_TREE_ENTRY_MAX = 572
STAGE_TREE_REPLY_MAX = 4096 * STAGE_TREE_ENTRY_MAX + 1024  # 2,343,936 bytes


def remote_saves(device="sd"):
    if device not in ("sd", "usb"):
        raise ValueError("remote device must be sd or usb")
    return device + ":/apps/cavex-recrafted/saves"


def remote_transport(host, device="sd", transport=None, port=39019):
    root = remote_saves(device)
    if type(port) is not int or not 1 <= port <= 65535:
        raise ValueError("remote port must be 1..65535")
    if transport is None:
        return StageTransport(host, device=device, port=port)
    if (getattr(transport, "device", "sd") != device
            or getattr(transport, "saves_root", REMOTE_SAVES) != root
            or getattr(transport, "port", 39019) != port):
        raise ValueError("remote transport device/port mismatch")
    return transport


def remote_name(name):
    if (not isinstance(name, str) or not name or name.startswith(".") or ".." in name
            or name.endswith((".", " ")) or not name.isascii()
            or any(ord(c) < 32 or ord(c) == 127 or c in '/\\:*?"<>|' for c in name)):
        raise ValueError("unsafe remote fixture name")
    return name


def remote_path(world, relative, device="sd"):
    remote_name(world)
    for part in relative.split("/"):
        remote_name(part)
    path = remote_saves(device) + "/" + world + "/" + relative
    if len(path) > 240:
        raise ValueError("remote fixture path too long")
    return path


class StageReadTruncated(ValueError):
    """Retryable EOF on a whole idempotent FETCH, never on mutations."""


class StageTransport:
    """CWSTAGE4 seam, same protocol as the individual Stage PowerShell tools.

    One connection per operation; byte-at-a-time JSON lines never consume a
    binary FETCH byte. Only an explicit FETCH open_failed means absent.
    """
    # B8: zero-gap connections alternate PASS/reset; the 2.5s runner gap works.
    # Share close times across transports for this endpoint in this process.
    RECONNECT_GAP_SECONDS = 2.5
    CONNECT_ATTEMPTS = 5
    _closed_at = {}

    def __init__(self, host, device="sd", port=39019):
        self.host = host
        self.saves_root = remote_saves(device)
        self.device = device
        if type(port) is not int or not 1 <= port <= 65535:
            raise ValueError("remote port must be 1..65535")
        self.port = port
        self.root_selector = "recrafted" if device == "sd" else self.saves_root

    @staticmethod
    def validate_path(path):
        # Preserve historic shorthand; explicit device paths must be canonical.
        if ":" not in path:
            return
        device, separator, relative = path.partition(":/")
        if (not separator or device not in ("sd", "usb") or len(path) > 240
                or not path.isascii() or ".." in relative
                or any(not p or p.endswith((".", " "))
                       or any(ord(c) < 32 or ord(c) == 127 or c in '\\:*?"<>|' for c in p)
                       for p in relative.split("/"))):
            raise ValueError("unsafe Stage device path")

    @staticmethod
    def line(sock, limit=STAGE_REPLY_MAX):
        data = bytearray()
        while len(data) < limit:
            byte = sock.recv(1)
            if not byte:
                raise StageReadTruncated("Stage closed/truncated reply")
            if byte == b"\n":
                return json.loads(data)
            data.extend(byte)
        raise ValueError("Stage reply too large")

    def send(self, sock, command):
        if "\n" in command or "\r" in command:
            raise ValueError("unsafe Stage command")
        # Never log credentials. A shortened B4 traceback could not identify
        # whether the reset happened in HELLO, AUTH, FETCH, or the first PUT.
        self.last_command = 'CWAUTH1 <redacted>' if command.startswith('CWAUTH1') else command
        sock.sendall((command + "\n").encode("ascii"))

    @staticmethod
    def passed(reply):
        if reply.get("status") != "PASS":
            raise ValueError("Stage refused: " + str(reply))
        return reply

    @contextmanager
    def connection(self):
        endpoint = (self.host, self.port)
        backoff = 0.0
        try:
            for attempt in range(self.CONNECT_ATTEMPTS):
                closed = self._closed_at.get(endpoint)
                gap = 0 if closed is None else self.RECONNECT_GAP_SECONDS - (time.monotonic() - closed)
                delay = max(0, gap, backoff)
                if delay:
                    time.sleep(delay)
                self.last_command = 'connect'
                authenticated = False
                try:
                    with socket.create_connection(endpoint, timeout=30) as sock:
                        self.send(sock, "CWHELLO1")
                        hello = self.passed(self.line(sock))
                        required = {"put", "fetch", "delete", "saves-list", "saves-hash", "spaced-paths"}
                        if not required.issubset(hello.get("capabilities", [])):
                            raise ValueError("Stage server missing required fixture capabilities")
                        token = os.environ.get("CW_STAGE_TOKEN", "").strip()
                        self.send(sock, "CWAUTH1" + (" " + token if token else ""))
                        self.passed(self.line(sock))
                        authenticated = True
                        yield sock
                        return
                except (ConnectionResetError, ConnectionRefusedError) as error:
                    # Once yielded, a mutation may have happened. Its verified
                    # operation helper, never this handshake loop, owns recovery.
                    if authenticated:
                        raise
                    if attempt == self.CONNECT_ATTEMPTS - 1:
                        # Outer verified-operation loops must not multiply a
                        # fully exhausted handshake budget (5 x 5 connects).
                        error.stage_connect_exhausted = True
                        raise
                    backoff = 0.5 * (2 ** attempt)
                    print(f'[stage-connect] command={self.last_command}: {type(error).__name__}: {error}; '
                          f'retry {attempt+1}/{self.CONNECT_ATTEMPTS-1}, '
                          f'wait >= {max(self.RECONNECT_GAP_SECONDS, backoff):g}s',
                          file=sys.stderr, flush=True)
                finally:
                    self._closed_at[endpoint] = time.monotonic()
        except (OSError, StageReadTruncated) as error:
            print(f'[stage-transport] command={self.last_command}: {type(error).__name__}: {error}',
                  file=sys.stderr, flush=True)
            if hasattr(error, 'add_note'):
                # B4's command kept only tail -4; notes survive that truncation.
                error.add_note('Stage command=' + self.last_command)
            raise

    def worlds(self):
        offset, names, view = 0, set(), None
        while True:
            with self.connection() as sock:
                self.send(sock, f"CWSAVES1 {self.root_selector} {offset} 256 plain")
                r = self.passed(self.line(sock))
            if (r.get("root_abs") != self.saves_root or r.get("offset") != offset
                    or r.get("trailer_status") != "PASS" or r.get("stat_failed") != 0):
                raise ValueError("Stage incomplete/failed saves listing")
            signature = (r["total"], r["all_fnv1a"])
            if view is not None and view != signature:
                raise ValueError("Stage saves changed during listing")
            view = signature
            entries = r["entries"]
            if r["count"] != len(entries):
                raise ValueError("Stage listing count mismatch")
            for entry in entries:
                if entry.get("stat_ok") is not True:
                    raise ValueError("Stage world stat failed")
                # Other worlds' names are opaque FAT bytes; compare ASCII only.
                names.add(bytes.fromhex(entry["name_hex"]).lower().decode("ascii", "surrogateescape"))
            if r["next"] == -1:
                if offset + len(entries) != r["total"]:
                    raise ValueError("Stage listing total mismatch")
                return names
            if r["next"] != offset + len(entries) or not entries:
                raise ValueError("Stage listing did not advance")
            offset = r["next"]

    def fetch(self, path):
        self.validate_path(path)
        for attempt in range(1, 6):
            try:
                return self._fetch_once(path)
            except (OSError, StageReadTruncated) as exc:
                if attempt == 5 or getattr(exc, "stage_connect_exhausted", False):
                    raise
                print(f"[stage-fetch] attempt {attempt}/5: {type(exc).__name__}: {exc}; "
                      "retrying whole fetch", file=sys.stderr, flush=True)
                time.sleep(0.25 * attempt)

    def _fetch_once(self, path):
        with self.connection() as sock:
            self.send(sock, "CWFETCH1 " + path)
            r = self.line(sock)
            if r.get("status") == "FAIL" and r.get("reason") == "open_failed":
                return None
            self.passed(r)
            remaining = r["bytes"]
            if type(remaining) is not int or not 0 <= remaining < 8*1024*1024:
                raise ValueError("Stage FETCH size invalid")
            data = bytearray()
            while remaining:
                chunk = sock.recv(min(8192, remaining))
                if not chunk:
                    raise StageReadTruncated("Stage truncated FETCH")
                data.extend(chunk)
                remaining -= len(chunk)
            if sha(data) != r["sha256"]:
                raise ValueError("Stage FETCH SHA256 mismatch")
            return bytes(data)

    def hashes(self, slot):
        with self.connection() as sock:
            self.send(sock, f"CWSAVES1 {self.root_selector} 0 1 hash " + slot.encode("ascii").hex())
            r = self.passed(self.line(sock))
        if r.get("root_abs") != self.saves_root or r.get("name_hex") != slot.encode().hex():
            raise ValueError("Stage wrong world hash reply")
        files = r["files"]
        result = {bytes.fromhex(e["rel_path_hex"]).decode("ascii"): e["sha256"] for e in files}
        if len(result) != len(files) or r["count"] != len(files):
            raise ValueError("Stage incomplete world hash reply")
        return result

    def saves_tree(self, allow_missing=False):
        """Complete recrafted saves inventory; old known-subdir hashes are insufficient."""
        return self._tree(self.root_selector, self.saves_root, allow_missing)

    def app_texturepacks_tree(self, allow_missing=False):
        """Complete read-only inventory of sd:/apps/cavex-recrafted/texturepacks,
        hidden dot entries included: {rel_path: {sha256, bytes}}; a directory has
        sha256 None and bytes 0. Every rel path must stay inside the root."""
        if self.device != "sd":
            raise ValueError("app texturepacks tree is SD only")
        return self._tree(APP_TEXTUREPACKS_SELECTOR, APP_TEXTUREPACKS_ROOT, allow_missing)

    def _tree(self, selector, root, allow_missing):
        with self.connection() as sock:
            self.send(sock, f"CWSAVES1 {selector} 0 1 tree")
            r = self.line(sock, STAGE_TREE_REPLY_MAX)
            if allow_missing and r.get("status") == "FAIL" and r.get("reason") == "root_missing":
                return None
            self.passed(r)
        if (r.get("root_abs") != root or r.get("mode") != "tree"
                or r.get("trailer_status") != "PASS" or r.get("count") != len(r["entries"])):
            raise ValueError("Stage incomplete saves tree")
        result = {}
        for entry in r["entries"]:
            name = bytes.fromhex(entry["rel_path_hex"]).decode("ascii")
            # Every tree call is bound to ITS requested root: a reply path must
            # be canonical and inside it (no "..", empty or trailing-dot
            # segment, <= 240 bytes in total), the same limit the server walks.
            self.validate_path(root + "/" + name)
            if name in result:
                raise ValueError("Stage duplicate saves tree path")
            result[name] = dict(sha256=entry["sha256"], bytes=entry["bytes"])
        return result

    def put(self, path, data):
        self.validate_path(path)
        with self.connection() as sock:
            self.send(sock, f"CWSTAGE4 {len(data)} {sha(data)} {path}")
            sent = 0
            while sent < len(data):
                chunk = data[sent:sent+8192]
                sock.sendall(chunk)
                sent += len(chunk)
                while True:
                    r = self.line(sock)
                    if r.get("status") == "CHUNK":
                        if type(r.get("bytes")) is not int or not 0 < r["bytes"] <= sent:
                            raise ValueError("Stage bad PUT acknowledgement")
                        if r["bytes"] == sent:
                            break
                    else:
                        self.passed(r)
                        raise ValueError("Stage premature PUT completion")
            r = self.passed(self.line(sock))
            if r.get("bytes") != len(data) or r.get("sha256") != sha(data):
                raise ValueError("Stage PUT SHA256/size mismatch")

    def delete(self, path, mode):
        self.validate_path(path)
        if mode not in ("file", "dir"):
            raise ValueError("only file/empty-dir deletes allowed")
        with self.connection() as sock:
            self.send(sock, f"CWDELETE1 {mode} {path}")
            self.passed(self.line(sock))


def quarantine_paths(w):
    # region_archive.c:2615-2620,2783-2786: clean DIM0 starts at suffix 0.
    cx, cz = w["chunk"]
    base = f"quarantine/DIM0/c.{cx}.{cz}.0.bin"
    return [base, base + ".header", base + ".meta"]


def remote_checkpoint_files(source):
    """Preown ordinary checkpoint outputs, with valid initial empty tables.

    complex_block_archive.c writes version byte + 256 int32 XYZ rows +
    256*54 six-byte items / 256*64 space-padded sign text bytes. Constants:
    server_local_state.h:225-227,291; item_types.h; inventory.h:93.
    Existing source archives always win over the empty initial image.
    """
    empty_positions = b"\xff" * (256*12)
    defaults = {"chests.dat": b"\x01" + empty_positions + b"\0"*(256*54*6),
                "signs.dat": b"\0" + empty_positions + b" "*(256*64)}
    defaults["level.dat"] = (source / "level.dat").read_bytes()
    result = {}
    for name, empty in defaults.items():
        primary = source / name
        old = source / (name+"_old")
        data = primary.read_bytes() if primary.exists() else old.read_bytes() if old.exists() else empty
        for target in (name, name+"_old"):
            if not (source / target).exists():
                result[target] = data
    return result


def save_remote_record(backup, record):
    atomic_json(backup / "fixture.json", record)


def remote_once(stage, method, *args):
    # Helpers own retries; standalone StageTransport.fetch retains its public loop.
    if method == "fetch" and isinstance(stage, StageTransport):
        stage.validate_path(args[0])
        return stage._fetch_once(*args)
    return getattr(stage, method)(*args)


def remote_read(stage, method, *args):
    for attempt in range(5):
        try:
            return remote_once(stage, method, *args)
        except (OSError, StageReadTruncated) as exc:
            if attempt == 4 or getattr(exc, "stage_connect_exhausted", False):
                raise
            print(f"[stage-{method}] {type(exc).__name__}: {exc}; retry {attempt+1}/4", file=sys.stderr)
            time.sleep(0.25 * (attempt + 1))


def remote_put_verified(stage, path, data, allowed_hashes=None):
    """Retry an ambiguous Stage write only after checking its exact bytes."""
    for attempt in range(5):
        try:
            current = remote_once(stage, "fetch", path)
            if current is None:
                relative = path[len(stage.saves_root) + 1:]
                if relative in remote_once(stage, "saves_tree"):
                    raise ValueError("remote PUT cannot verify existing path: " + path)
            if current == data:
                return
            if current is not None and allowed_hashes is not None and sha(current) not in allowed_hashes:
                raise ValueError("remote PUT unowned live bytes: " + path)
            stage.put(path, data)
            if remote_once(stage, "fetch", path) == data:
                return
            raise ValueError("remote PUT readback mismatch: " + path)
        except (OSError, StageReadTruncated) as exc:
            if attempt == 4 or getattr(exc, "stage_connect_exhausted", False):
                raise
            print(f"[stage-put] {type(exc).__name__}: {exc}; retry {attempt+1}/4", file=sys.stderr)
            time.sleep(0.25 * (attempt + 1))


def remote_delete_verified(stage, path, mode):
    """Absence is the completion condition, including after a lost reply."""
    for attempt in range(5):
        try:
            root = stage.saves_root + "/"
            name = path[len(root):]
            absent = name not in remote_once(stage, "saves_tree")
            if absent:
                return
            stage.delete(path, mode)
            absent = name not in remote_once(stage, "saves_tree")
            if absent:
                return
            raise ValueError("remote DELETE path still exists: " + path)
        except (OSError, StageReadTruncated) as exc:
            if attempt == 4 or getattr(exc, "stage_connect_exhausted", False):
                raise
            print(f"[stage-delete] {type(exc).__name__}: {exc}; retry {attempt+1}/4", file=sys.stderr)
            time.sleep(0.25 * (attempt + 1))


def remote_region_sidecars(record, device):
    """Exact runtime journal names for regions this completed staging owns.

    region_archive.c:region_journal_open_impl creates .idx_new, then renames
    it to .idx after boot. Derive from the journalled uploads, never the live
    listing; old fixture manifests also retain enough ownership information.
    """
    if not record["complete"]:
        return []
    root = remote_saves(device) + "/" + record["slot"] + "/"
    return [path + suffix for path in record["created_files"]
            if path.startswith(root)
            and re.fullmatch(r"(?:DIM-1/)?region/r\.-?\d+\.-?\d+\.mcr", path[len(root):])
            for suffix in (".idx", ".idx_new")]


def remote_admit_fixture(stage, backup, record, device, recovery=False):
    """Admit the whole slot before any resume or rollback mutation."""
    from new_player_card import validate_remote_tree
    tree = validate_remote_tree(remote_read(stage, "saves_tree"), device)
    slot = record["slot"]
    owned_files = set(record["created_files"]) | set(record["put_temps"])
    owned_dirs = set(record["created_dirs"])
    if recovery and record["complete"]:
        owned_files.update(record["quarantine_files"])
        owned_files.update(remote_region_sidecars(record, device))
        world = remote_saves(device) + "/" + slot
        owned_dirs.update((world + "/quarantine", world + "/quarantine/DIM0"))
    uploads = remote_uploads(backup, record)
    for name, entry in tree.items():
        if name.split("/", 1)[0].casefold() != slot.casefold():
            continue
        path = remote_saves(device) + "/" + name
        if name.split("/", 1)[0] != slot:
            raise ValueError("remote fixture unowned slot alias: " + name)
        if entry["sha256"] is None:
            if path not in owned_dirs:
                raise ValueError("remote fixture unowned directory: " + name)
        elif path not in owned_files:
            raise ValueError("remote fixture unowned live path: " + name)
        elif not (recovery and record["complete"]):
            candidates = [data for n, data in uploads if remote_path(slot, n, device) == path]
            if path in record["put_temps"]:
                candidates = [data for n, data in uploads if remote_path(slot, n, device) + ".tmp" == path]
                live = remote_read(stage, "fetch", path)
                if live is None or not any(data.startswith(live) for data in candidates):
                    raise ValueError("remote fixture unowned temporary bytes: " + name)
            elif entry["sha256"] not in {sha(data) for data in candidates}:
                raise ValueError("remote fixture unowned live bytes: " + name)


def remote_stage_uploads(stage, backup, record, device):
    remote_admit_fixture(stage, backup, record, device)
    # Journal each path before its network write.
    uploads = remote_uploads(backup, record)
    for name, data in dict(uploads).items():
        path = remote_path(record["slot"], name, device)
        allowed = {sha(b) for n, b in uploads if n == name}
        # An interrupted PUT may have published its bytes before losing the reply.
        # A different live hash is a collision, never permission to overwrite it.
        tree = remote_read(stage, "saves_tree")
        relative = record["slot"] + "/" + name
        if relative in tree and (path not in record["created_files"]
                                 or tree[relative]["sha256"] not in allowed):
            raise ValueError("remote fixture unowned live path: " + path)
        if relative + ".tmp" in tree:
            temporary = remote_read(stage, "fetch", path + ".tmp")
            if (path not in record["created_files"] or temporary is None
                    or not any(b.startswith(temporary) for n, b in uploads if n == name)):
                raise ValueError("remote fixture unowned temporary path: " + path + ".tmp")
        if path not in record["created_files"]:
            record["created_files"].append(path)
            record["put_temps"].append(path + ".tmp")
        parent = path.rsplit("/", 1)[0]
        while parent.startswith(remote_saves(device) + "/"):
            if parent not in record["created_dirs"]:
                record["created_dirs"].append(parent)
            parent = parent.rsplit("/", 1)[0]
        save_remote_record(backup, record)
        remote_put_verified(stage, path, data, allowed)
    record["complete"] = True
    save_remote_record(backup, record)


def remote_uploads(backup, record):
    source = backup / "source"
    w = record["witness"]
    files = w["fixture_hashes"]
    uploads = [(n, (source / n).read_bytes()) for n, d in files.items() if d is not None]
    uploads += list(remote_checkpoint_files(source).items())
    uploads += [("npj-damaged.bin", (backup / "npj-damaged.bin").read_bytes()),
                ("region/" + w["region"], (backup / "damaged-region.bin").read_bytes())]
    return uploads


def remote_corrupt_world(host, backup, run_id, fixture, slot="CavEX Tutorial",
                         dry_run=False, transport=None, device="sd", port=39019):
    slot, fixture, backup = remote_name(slot), safe(fixture), safe(backup)
    if backup == fixture or backup in fixture.parents or fixture in backup.parents:
        raise ValueError("backup disjoint from fixture required")
    stage = remote_transport(host, device, transport, port)
    # Reuse local validation and byte-exact corruption without changing local mode.
    with TemporaryDirectory(prefix="npj-remote-") as tmp:
        scratch = Path(tmp)
        card = scratch / "card"
        card.mkdir()
        witness = corrupt_world(card, scratch / "backup", run_id, fixture, slot)
        witness.pop("status")
        files = witness["fixture_hashes"]
        for name, digest in files.items():
            remote_path(slot, name, device)
            if digest is None and not any(n.startswith(name + "/") and d is not None for n, d in files.items()):
                raise ValueError("remote fixture cannot stage empty directories")
        damaged_world = card / witness["world"]
        damaged_region = (damaged_world / "region" / witness["region"]).read_bytes()
        expected = (damaged_world / "npj-damaged.bin").read_bytes()
        if backup.exists():
            pending = backup / "fixture.json"
            if not pending.is_file():
                raise ValueError("existing backup lacks remote ownership journal")
            prior = json.loads(pending.read_text(encoding="utf-8"))
            if (prior.get("host") != host or prior.get("run_id") != run_id
                    or prior.get("device") != device or prior.get("port") != port
                    or prior.get("slot") != slot or prior.get("witness") != witness
                    or prior.get("damaged_region_sha256") != sha(damaged_region)):
                raise ValueError("remote fixture rerun differs from journal")
            if not prior["created_files"] and not dry_run:
                shutil.copytree(fixture, backup / "source", dirs_exist_ok=True)
                (backup / "damaged-region.bin").write_bytes(damaged_region)
                (backup / "npj-damaged.bin").write_bytes(expected)
            saved, record = load_remote(host, backup, run_id, device, port)
            remote_admit_fixture(stage, saved, record, device)
            if record["complete"]:
                for name, data in dict(remote_uploads(saved, record)).items():
                    if remote_read(stage, "fetch", remote_path(slot, name, device)) != data:
                        raise ValueError("completed remote fixture changed: " + name)
            elif not dry_run:
                remote_stage_uploads(stage, saved, record, device)
            return dict(status="DRY_RUN" if dry_run else "PASS", **witness)
        before_worlds = sorted(remote_read(stage, "worlds"))
        if any(n.casefold() == slot.casefold() for n in before_worlds):
            raise ValueError("remote fixture world already exists")
        if dry_run:
            return dict(status="DRY_RUN", **witness)
        record = dict(mode="remote-corrupt-world", host=host, run_id=run_id, device=device, port=port,
                      slot=slot, witness=witness, created_files=[], created_dirs=[], complete=False,
                      put_temps=[], quarantine_files=[remote_path(slot, n, device) for n in quarantine_paths(witness)],
                      before=dict(target_absent=True, worlds=before_worlds),
                      damaged_region_sha256=sha(damaged_region))
        backup.mkdir(parents=True)
        save_remote_record(backup, record)
        shutil.copytree(fixture, backup / "source")
        (backup / "damaged-region.bin").write_bytes(damaged_region)
        (backup / "npj-damaged.bin").write_bytes(expected)
        if inventory(backup / "source") != files or inventory(fixture) != files:
            raise ValueError("remote fixture snapshot SHA256 mismatch")
        remote_stage_uploads(stage, backup, record, device)
    return dict(status="PASS", **witness)


def load_remote(host, backup, run_id, device="sd", port=39019, allow_restored=False):
    root = remote_saves(device)
    backup = safe(backup)
    r = json.loads((backup / "fixture.json").read_text(encoding="utf-8"))
    if (r.get("mode") != "remote-corrupt-world" or r.get("host") != host
            or r.get("device", "sd") != device
            or r.get("port", 39019) != port
            or r.get("run_id") != run_id
            or ((backup / "fixture-restored.json").exists() and not allow_restored)):
        raise ValueError("wrong remote host/run/mode or fixture already restored")
    slot, w = remote_name(r["slot"]), r["witness"]
    files = inventory(backup / "source")
    if (files != w["fixture_hashes"] or sha((backup / "npj-damaged.bin").read_bytes()) != w["damaged_sha256"]
            or sha((backup / "damaged-region.bin").read_bytes()) != r["damaged_region_sha256"]):
        raise ValueError("corrupted remote fixture snapshot")
    allowed = {remote_path(slot, n, device) for n, d in files.items() if d is not None}
    allowed.add(remote_path(slot, "npj-damaged.bin", device))
    allowed.add(remote_path(slot, "level.dat_old", device))
    allowed.update(remote_path(slot, n, device) for n in remote_checkpoint_files(backup / "source"))
    dirs = set()
    for path in allowed:
        parent = path.rsplit("/", 1)[0]
        while parent.startswith(root + "/"):
            dirs.add(parent)
            parent = parent.rsplit("/", 1)[0]
    if not set(r["created_files"]) <= allowed or not set(r["created_dirs"]) <= dirs:
        raise ValueError("remote manifest contains unowned paths")
    if (r["put_temps"] != [p+".tmp" for p in r["created_files"]]
            or r["quarantine_files"] != [remote_path(slot, n, device) for n in quarantine_paths(w)]):
        raise ValueError("remote manifest contains unowned temporary/quarantine paths")
    return backup, r


def remote_verify_recovery(host, backup, run_id, transport=None, device="sd", port=39019):
    backup, r = load_remote(host, backup, run_id, device, port)
    if not r["complete"]:
        raise ValueError("remote fixture staging incomplete")
    stage = remote_transport(host, device, transport, port)
    w, slot = r["witness"], r["slot"]
    names = quarantine_paths(w)
    fetched = [remote_read(stage, "fetch", remote_path(slot, n, device)) for n in names]
    if (fetched[0] is None or sha(fetched[0]) != w["damaged_sha256"]
            or fetched[1] is None or len(fetched[1]) != 8192
            or fetched[2] is None or not fetched[2].startswith(b"CWQUARANTINE1\n")):
        raise ValueError("missing/changed quarantine payload/header/metadata")
    cx, cz = w["chunk"]
    k = (cx % 32) + (cz % 32)*32
    try:
        lines = fetched[2].decode("ascii").splitlines()[1:]
        meta = dict(line.split("=", 1) for line in lines)
        expected = dict(dimension=0, x=cx, z=cz, source_offset=w["sector"],
                        source_count=w["sectors"], byte_count=w["sectors"]*4096, missing_bytes=0)
        if (len(meta) != len(lines) or any(int(meta[key]) != value for key, value in expected.items())
                or int(meta["crc32"], 16) != zlib.crc32(fetched[0])
                or int(meta["header_crc32"], 16) != zlib.crc32(fetched[1])
                or int(meta["physical_bytes"]) < (w["sector"]+w["sectors"])*4096
                or int.from_bytes(fetched[1][k*4:k*4+4], "big") != w["sector"]*256+w["sectors"]
                or not meta["reason"]):
            raise ValueError("quarantine metadata/claim mismatch")
    except (ValueError, KeyError, UnicodeError) as exc:
        raise ValueError("invalid quarantine metadata/claim/checksum") from exc
    hashes = remote_read(stage, "hashes", slot)
    bins = {n for n in hashes if n.startswith("quarantine/") and n.endswith(".bin")}
    if bins != {names[0]} or any(hashes.get(n) != sha(b) for n, b in zip(names, fetched)):
        raise ValueError("expected exactly one byte-identical quarantine .bin; Stage must list quarantine")
    raw = remote_read(stage, "fetch", remote_path(slot, "region/" + w["region"], device))
    if raw is None or len(raw) < 8192:
        raise ValueError("missing recovered region")
    claim = int.from_bytes(raw[k*4:k*4+4], "big")
    start, count = (claim >> 8)*4096, claim & 255
    length = int.from_bytes(raw[start:start+4], "big")
    if (start < 8192 or not count or start+count*4096 > len(raw)
            or not 1 < length <= count*4096-4 or raw[start+4] not in (1, 2)):
        raise ValueError("region record has not recovered")
    try:
        decoder = zlib.decompressobj(31 if raw[start+4] == 1 else 15)
        decoded = decoder.decompress(raw[start+5:start+4+length], 2*1024*1024)
        if not decoder.eof or decoder.unused_data or decoder.unconsumed_tail:
            raise ValueError("recovered chunk exceeds limit or compression invalid")
        level = nbt_root(decoded)["Level"]
        if level["xPos"] != cx or level["zPos"] != cz:
            raise ValueError("recovered chunk coordinates differ")
        for field, size in (("Blocks", 32768), ("Data", 16384), ("SkyLight", 16384),
                            ("BlockLight", 16384), ("HeightMap", 256)):
            if not isinstance(level[field], bytes) or len(level[field]) != size:
                raise ValueError("recovered chunk array invalid: " + field)
    except (OSError, EOFError, zlib.error, KeyError, TypeError, struct.error) as exc:
        raise ValueError("recovered region compression/NBT invalid") from exc
    return dict(status="PASS", chunk=w["chunk"], quarantine_sha256=w["damaged_sha256"],
                recovered_region_sha256=sha(raw))


def remote_restore_fixture(host, backup, run_id, dry_run=False, transport=None, device="sd", port=39019):
    backup, r = load_remote(host, backup, run_id, device, port, allow_restored=True)
    stage = remote_transport(host, device, transport, port)
    receipt = backup / "fixture-restored.json"
    if receipt.exists():
        result = json.loads(receipt.read_text(encoding="utf-8"))
        world = remote_saves(device) + "/" + r["slot"]
        if (result.get("status") != "PASS" or result.get("run_id") != run_id
                or result.get("absent_world") != world
                or any(n.casefold() == r["slot"].casefold()
                       for n in remote_read(stage, "worlds"))):
            raise ValueError("remote restore receipt/world mismatch")
        return dict(result, status="DRY_RUN" if dry_run else "PASS")
    files = list(r["created_files"])
    # CWSTAGE4 uses this exact scratch name (main.c); never recursive cleanup.
    files += r["put_temps"]
    if r["complete"]:
        files += r["quarantine_files"]
        files += remote_region_sidecars(r, device)
    remote_admit_fixture(stage, backup, r, device, recovery=True)
    if dry_run:
        return dict(status="DRY_RUN", delete=files)
    if not r["complete"]:
        uploads = remote_uploads(backup, r)
        for path in r["created_files"]:
            allowed = [b for n, b in uploads if remote_path(r["slot"], n, device) == path]
            live = remote_read(stage, "fetch", path)
            temporary = remote_read(stage, "fetch", path + ".tmp")
            if ((live is not None and live not in allowed)
                    or (temporary is not None and not any(b.startswith(temporary) for b in allowed))):
                raise ValueError("partial fixture contains unowned live bytes: " + path)
    for path in files:
        remote_delete_verified(stage, path, "file")
    world = remote_saves(device) + "/" + r["slot"]
    dirs = set(r["created_dirs"])
    if r["complete"]:
        dirs.update((world + "/quarantine", world + "/quarantine/DIM0"))
    for path in sorted(dirs, key=lambda n: (n.count("/"), n), reverse=True):
        remote_delete_verified(stage, path, "dir")
    if any(n.casefold() == r["slot"].casefold() for n in remote_read(stage, "worlds")):
        raise ValueError("remote restored world still exists")
    result = dict(status="PASS", run_id=run_id, removed=files, absent_world=world)
    atomic_json(backup / "fixture-restored.json", result)
    return result
