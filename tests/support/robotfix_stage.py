"""Loopback CWSTAGE4 peer. No IOS/FAT/listener-recreation emulation.

Implements only fixture verbs, cumulative ACKs after recv (main.c's policy),
hashes and exact binary FETCH bodies. A requested RST is a fault-injection
control, not a reconstruction of the unknown B4 server-side cause.
"""
import hashlib
import json
import socket
import struct
import threading


class StagePeer:
    root = 'sd:/apps/cavex-recrafted/saves'

    def __init__(self, snapshot, reset_put=False):
        self.baseline = {name: dict(sha256=digest, bytes=snapshot['sizes'].get(name, 0))
                         for name, digest in snapshot['before'].items()}
        self.files = {}
        self.reset_put = reset_put
        self.resets = 0
        self.commands = []
        self.errors = []
        self.stopped = threading.Event()

    def __enter__(self):
        self.sock = socket.socket()
        self.sock.bind(('127.0.0.1', 0))
        self.port = self.sock.getsockname()[1]
        self.sock.listen()
        self.sock.settimeout(.1)
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()
        return self

    def __exit__(self, *args):
        self.stopped.set()
        self.thread.join(3)
        self.sock.close()
        assert not self.thread.is_alive(), 'own loopback helper did not stop'
        assert not self.errors, self.errors

    @staticmethod
    def reply(conn, **r):
        conn.sendall(json.dumps(dict(status='PASS', **r), separators=(',', ':')).encode()+b'\n')

    def tree(self):
        result = dict(self.baseline)
        for path, data in self.files.items():
            relative = path[len(self.root)+1:]
            result[relative] = dict(sha256=hashlib.sha256(data).hexdigest(), bytes=len(data))
            while '/' in relative:
                relative = relative.rsplit('/', 1)[0]
                result[relative] = dict(sha256=None, bytes=0)
        return result

    def run(self):
        while not self.stopped.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            try:
                with conn:
                    conn.settimeout(3)
                    self.handle(conn)
            except Exception as e:
                self.errors.append(repr(e))

    def handle(self, conn):
        stream = conn.makefile('rb', buffering=0)
        while True:
            raw = stream.readline()
            if not raw:
                return
            command = raw.decode('ascii').strip()
            parts = command.split(' ', 3)
            self.commands.append('CWAUTH1 <redacted>' if parts[0] == 'CWAUTH1' else command)
            if parts[0] == 'CWHELLO1':
                self.reply(conn, capabilities=['put', 'fetch', 'delete', 'saves-list', 'saves-hash', 'spaced-paths'])
            elif parts[0] == 'CWAUTH1':
                self.reply(conn, reason='auth_ok')
            elif parts[0] == 'CWSAVES1':
                mode = command.split()[4]
                tree = self.tree()
                if mode == 'tree':
                    entries = [dict(rel_path_hex=n.encode().hex(), **v) for n, v in tree.items()]
                    self.reply(conn, root_abs=self.root, mode='tree', trailer_status='PASS',
                               count=len(entries), entries=entries)
                elif mode == 'plain':
                    names = sorted({n.split('/')[0] for n in tree})
                    entries = [dict(name_hex=n.encode().hex(), stat_ok=True) for n in names]
                    self.reply(conn, root_abs=self.root, offset=0, trailer_status='PASS', stat_failed=0,
                               total=len(names), all_fnv1a='loopback-stable', count=len(entries), entries=entries, next=-1)
                else:
                    raise AssertionError(command)
                return
            elif parts[0] == 'CWFETCH1':
                path = command[len('CWFETCH1 '):]
                data = self.files.get(path)
                if data is None:
                    # Baseline bytes are unavailable; pretending they are
                    # absent would hide accidental access outside the new slot.
                    assert path[len(self.root)+1:] not in self.baseline, path
                    conn.sendall(b'{"status":"FAIL","reason":"open_failed"}\n')
                else:
                    self.reply(conn, bytes=len(data), sha256=hashlib.sha256(data).hexdigest())
                    conn.sendall(data)
                return
            elif parts[0] == 'CWSTAGE4':
                size, digest, path = int(parts[1]), parts[2], parts[3]
                data = bytearray()
                while len(data) < size:
                    chunk = conn.recv(min(32768, size-len(data)))
                    assert chunk
                    data.extend(chunk)
                    if self.reset_put:
                        self.reset_put = False
                        self.resets += 1
                        # Abort before any ACK of the actual 347-byte B4
                        # first write. No claim this was B4's reset trigger.
                        conn.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER,
                                        struct.pack('hh' if hasattr(socket, 'SO_EXCLUSIVEADDRUSE') else 'ii', 1, 0))
                        return
                    conn.sendall(json.dumps(dict(status='CHUNK', bytes=len(data))).encode()+b'\n')
                assert hashlib.sha256(data).hexdigest() == digest
                self.files[path] = bytes(data)
                self.reply(conn, bytes=size, sha256=digest)
                return
            else:
                raise AssertionError(command)
