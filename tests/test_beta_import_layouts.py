"""IMPORTUX synthetic-only whole-folder / assets-store regression.

Invoked by test_beta_import.py with the production probe; all audio is our
generated test tones. No launcher/user data or network access.
"""
import hashlib
import json
import shutil


def test_layouts(api, probe, tmp):
    check, run, make_root = api.check, api.run, api.make_root
    payloads = None
    for name, layout, assets in (("old", "beta", False),
                                  ("nested", "beta/.minecraft", False),
                                  ("home", ".minecraft", False),
                                  ("objects", "beta/.minecraft", True)):
        root = make_root(tmp, "layout-" + name)
        mc = root / layout
        jar = mc / ("b1.7.3.jar" if name == "old" else "versions/b1.7.3/b1.7.3.jar")
        api.write_jar(jar, api.jar_entries(5), descriptors=False)
        api.write_resources(mc / "resources")
        if assets:
            entries = {}
            for f in sorted((mc / "resources").rglob("*")):
                if not f.is_file():
                    continue
                data = f.read_bytes()
                digest = hashlib.sha1(data).hexdigest()
                obj = mc / "assets/objects" / digest[:2] / digest
                obj.parent.mkdir(parents=True, exist_ok=True)
                obj.write_bytes(data)
                entries[f.relative_to(mc / "resources").as_posix()] = {"size": len(data), "hash": digest}
            index = mc / "assets/indexes/pre-1.6.json"
            index.parent.mkdir(parents=True)
            index.write_text(json.dumps({"objects": entries, "virtual": True}))
            shutil.rmtree(mc / "resources")
        code, out = run(probe, "async", root)
        check(code == 0 and "SOUNDS 1 7" in out, f"{name}: whole folder import + seven sounds ({out})")
        pack = root / "texturepacks" / api.PACK
        tree = {f.relative_to(pack).as_posix(): f.read_bytes() for f in pack.rglob("*") if f.is_file()}
        if payloads is None:
            payloads = tree
        else:
            check(tree == payloads, f"{name}: byte-identical complete pack including manifest")
        if assets:
            # Verified objects only; corruption and malformed indexes must never
            # replace the already installed good pack.
            sentinel = dict(tree)
            digest = entries["sound/step/grass1.ogg"]["hash"]
            obj = mc / "assets/objects" / digest[:2] / digest
            original = obj.read_bytes()
            obj.write_bytes(b"corrupt")
            # Hold the actual worker before deleting materialized objects.
            for mode in ("cleanup", "cleanup-cancel"):
                held_code, held_out = run(probe, mode, root)
                check(held_code == 0 and "PASS held asset cleanup" in held_out,
                      f"{mode}: nonblocking main-thread poll ({held_out})")
            code, out = run(probe, "sync", root)
            check(code != 0 and "SHA-1" in out, "corrupt object refused with cause")
            obj.write_bytes(original)
            for bad in ('{"objects":{"../escape.ogg":{"hash":"' + digest + '","size":1}}}',
                        '{"objects":', '{"objects":{},"objects":{}}',
                        '{"objects":{},"meta":1\x00}',
                        '{"objects":{"music/nul.ogg":{"hash":"' + digest + '","size":' + str(len(original)) + '\x00}}}',
                        '{"objects":{},"metadata":' + '[' * 18 + '0' + ']' * 18 + '}',
                        json.dumps({"objects": {f"ignored/{i}.txt": {} for i in range(8193)}}),
                        '{"objects":{}}' + ' ' * (4 * 1024 * 1024),
                        json.dumps({"objects": {"music/large.ogg": {"hash": digest, "size": 64*1024*1024+1}}}),
                        json.dumps({"objects": {"sound/step/grass1.ogg": {"hash": "x"*40, "size": len(original)}}}),
                        json.dumps({"objects": {"sound/step/grass1.ogg": {"hash": "0"*40, "size": len(original)}}})):
                index.write_text(bad)
                code, out = run(probe, "sync", root)
                check(code != 0, "unsafe/malformed/duplicate index refused")
            after = {f.relative_to(pack).as_posix(): f.read_bytes() for f in pack.rglob("*") if f.is_file()}
            check(after == sentinel, "asset failures leave installed pack untouched")
            check(not (root / "texturepacks/.beta-import-tmp").exists(), "failed assets leave no staging/scratch")
            # Independent SHA-1 vectors hit padding/block boundaries and the
            # streamed multi-chunk path. Music copies bytes without a decoder.
            vectors = {}
            for n in (0, 1, 55, 56, 63, 64, 65, 1000000):
                data = b'a' * n
                h = hashlib.sha1(data).hexdigest()
                p = mc / "assets/objects" / h[:2] / h
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(data)
                vectors[f"music/vector{n}.ogg"] = {"hash": h, "size": n}
            index.write_text(json.dumps({"objects": vectors, "meta": [True, False, None, {"n": -1.25e12}]}))
            code, out = run(probe, "async", root)
            check(code == 0 and "SOUNDS 1 8" in out, f"streamed SHA-1 known vectors ({out})")
            for n in (0, 1, 55, 56, 63, 64, 65, 1000000):
                p = pack / f"music/vector{n}.ogg"
                check(p.is_file() and p.read_bytes() == b'a' * n, f"SHA-1 vector {n}: output bytes")

    root = make_root(tmp, "layout-choice")
    exact = root / "beta/.minecraft/versions/b1.7.3/b1.7.3.jar"
    api.write_jar(exact, api.jar_entries(5), descriptors=False)
    api.write_jar(root / "beta/a.jar", api.jar_entries(9), descriptors=False)
    api.write_jar(root / "beta/b1.7.3.jar", api.jar_entries(9), descriptors=False)
    api.write_jar(root / ".minecraft/versions/b1.7.3/b1.7.3.jar", api.jar_entries(11), descriptors=False)
    code, out = run(probe, "sync", root)
    check(code == 0, "exact nested b1.7.3 beats renamed legacy jar")
    import zipfile
    with zipfile.ZipFile(exact) as z:
        check((root / "texturepacks" / api.PACK / "terrain.png").read_bytes() == z.read("terrain.png"),
              "deterministic exact choice")
    root = make_root(tmp, "layout-wrong")
    api.write_jar(root / "beta/.minecraft/versions/b1.7.3/b1.7.3.jar",
                  api.jar_entries(5, modern=True), descriptors=False)
    code, out = run(probe, "sync", root)
    check(code != 0 and ("not Beta 1.7.3" in out or "isn't Beta 1.7.3" in out),
          f"wrong-version exact pathname clearly refused ({out})")
    for i in range(257):
        (root / f"beta/unrelated{i}.txt").write_text("synthetic")
    code, out = run(probe, "async", root)
    check(code != 0 and ("not Beta 1.7.3" in out or "isn't Beta 1.7.3" in out),
          f"wrong-version exact path diagnosis survives overfull fallback ({out})")
    root = make_root(tmp, "layout-entry-cap")
    api.write_jar(root / "beta/renamed.jar", api.jar_entries(5), descriptors=False)
    for i in range(257):
        (root / f"beta/unrelated{i}.txt").write_text("synthetic")
    code, out = run(probe, "sync", root)
    check(code != 0, "overfull legacy scan refuses rather than choosing a directory-order subset")
    api.write_jar(root / "beta/b1.7.3.jar", api.jar_entries(5), descriptors=False)
    code, out = run(probe, "sync", root)
    check(code == 0, "exact jar path remains usable beyond the fallback entry cap")
    root = make_root(tmp, "layout-sound-entry-cap")
    api.write_jar(root / "beta/b1.7.3.jar", api.jar_entries(5), descriptors=False)
    sounds = root / "beta/resources/sound/step"
    sounds.mkdir(parents=True)
    for i in range(2049):
        (sounds / f"unrelated{i}.txt").write_text("synthetic")
    code, out = run(probe, "sync", root)
    check(code != 0 and "2048 entries" in out, f"sound directory search is also bounded ({out})")
