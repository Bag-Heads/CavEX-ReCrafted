"""Regressions generated from Fable's PACKSTRESS sources (no Mojang assets)."""
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock
import zipfile

from PIL import Image
from tools.pack_helper import core


def png(size=(256, 256), color=(20, 40, 60, 255)):
    stream = io.BytesIO()
    Image.new("RGBA", size, color).save(stream, "PNG")
    return stream.getvalue()


def pack(path, entries=None):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in (entries or {"terrain.png": png()}).items():
            archive.writestr(name, data)
    return path


class PackStressTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.sd = self.root / "sd"
        self.app = self.sd / "apps/cavex-recrafted"
        self.app.mkdir(parents=True)
        (self.app / "boot.dol").write_bytes(b"synthetic CavEX: ReCrafted\0paths.audiopack\0")
        (self.app / "config.json").write_text(json.dumps({
            "paths": {"audiopack": "texturepacks/my-sounds"}}))
        self.packs = self.app / "texturepacks"

    def prepare(self, source):
        result = core.prepare(source, self.root / "work", discover_resources=False)
        self.assertTrue(result["ok"], result)
        return result

    def install(self, source):
        prepared = self.prepare(source)
        result = core.install(prepared, self.sd)
        self.assertTrue(result["ok"], result)
        return result

    def test_1_collisions_preserve_different_sources_and_reuse_same_source(self):
        for first, second in (("My Pack", "My-Pack"), ("Faithful", "FAITHFUL"),
                              ("VeryLongName" * 8 + "A", "VeryLongName" * 8 + "B"),
                              ("Пак", "日本語")):
            with self.subTest(first=first):
                (self.root / "dupA").mkdir(exist_ok=True)
                (self.root / "dupB").mkdir(exist_ok=True)
                a = pack(self.root / "dupA" / (first + ".zip"))
                b = pack(self.root / "dupB" / (second + ".zip"), {"terrain.png": png(color=(90, 80, 70, 255))})
                one = self.install(a)
                before = (Path(one["path"]) / "terrain.png").read_bytes()
                two = self.install(b)
                self.assertNotEqual(one["path"].casefold(), two["path"].casefold())
                self.assertEqual((Path(one["path"]) / "terrain.png").read_bytes(), before)
                again = self.install(b)
                self.assertEqual(again["path"], two["path"])
                self.assertTrue(again.get("replaced"))
                self.assertIn("replaced", " ".join(again["warnings"]).lower())

    def test_1_hand_edits_and_handmade_folder_survive_without_pileup(self):
        source = pack(self.root / "Faithful.zip")
        hand = self.packs / "Faithful"
        hand.mkdir(parents=True)
        (hand / "mine.txt").write_bytes(b"mine")
        one = self.install(source)
        self.assertEqual(one["pack_name"], "Faithful-2")
        self.assertIn("Faithful-2", " ".join(one["warnings"]))
        self.assertEqual(self.install(source)["path"], one["path"])
        (Path(one["path"]) / "extra.txt").write_bytes(b"keep")
        two = self.install(source)
        self.assertNotEqual(two["path"], one["path"])
        self.assertEqual((Path(one["path"]) / "extra.txt").read_bytes(), b"keep")
        (Path(two["path"]) / "terrain.png").write_bytes(b"edited")
        three = self.install(source)
        self.assertNotEqual(three["path"], two["path"])
        self.assertEqual((hand / "mine.txt").read_bytes(), b"mine")
        self.assertEqual(self.install(source)["path"], three["path"])

    def test_2_texture_zip_or_renamed_jar_never_searches_launcher_or_changes_audio(self):
        for suffix in (".zip", ".jar"):
            source = pack(self.root / ("textures" + suffix))
            with mock.patch.object(core, "_auto_resources", side_effect=AssertionError("audio search")):
                prepared = core.prepare(source, self.root / "work")
            self.assertTrue(prepared["ok"], prepared)
            result = core.install(prepared, self.sd, audio_select=True)
            self.assertTrue(result["ok"], result)
            config = json.loads((self.app / "config.json").read_text())
            self.assertEqual(config["paths"]["audiopack"], "texturepacks/my-sounds")

    def test_3_one_two_wrappers_and_mac_metadata(self):
        for prefix in ("MyPack/", "outer/MyPack/"):
            source = pack(self.root / "wrapped.zip", {
                prefix + "terrain.png": png(),
                "__MACOSX/" + prefix + "._terrain.png": b"junk",
                ".DS_Store": b"junk"})
            prepared = self.prepare(source)
            self.assertIn("terrain.png", prepared["hashes"])
            folder = self.root / ("folder" + str(len(prefix)))
            with zipfile.ZipFile(source) as archive:
                archive.extractall(folder)
            self.assertIn("terrain.png", self.prepare(folder)["hashes"])

    def test_3_nested_zip_explains_unzip_first(self):
        for icon in (False, True):
            entries = {"MyPack.zip": b"PK", "readme.txt": b"read"}
            if icon:
                entries["pack.png"] = png((128, 128))
            source = pack(self.root / "nested.zip", entries)
            result = core.prepare(source, self.root / "work", discover_resources=False)
            self.assertFalse(result["ok"])
            self.assertIn("unzip it first", result["errors"][0]["message"].lower())

    def test_4_backslash_normalization_and_dangerous_paths(self):
        source = pack(self.root / "windows.zip", {"gui/items.png": png()})
        source.write_bytes(source.read_bytes().replace(b"gui/items.png", b"gui\\items.png"))
        self.assertIn("gui/items.png", self.prepare(source)["hashes"])
        for raw in ("..\\escape.png", "\\absolute.png", "C:\\drive.png",
                    "outer\\..\\escape.png", "//host/share.png", "C:drive.png"):
            bad = pack(self.root / "bad.zip", {raw: png()})
            self.assertFalse(core.inspect(bad)["ok"], raw)
        nul = pack(self.root / "nul.zip", {"badX.png": png()})
        nul.write_bytes(nul.read_bytes().replace(b"badX.png", b"bad\0.png"))
        self.assertFalse(core.inspect(nul)["ok"])

    def test_5_unused_class_oversize_and_bad_optional_skin_are_skipped(self):
        entries = {"terrain.png": png(), "mob/char.png": png((64, 64)),
                   "mod/Extra.class": b"code", "a.class": b"code",
                   "META-INF/MANIFEST.MF": b"x", "big.bin": b"x" * (33 * 1024 * 1024),
                   "unused.png": b"broken PNG", "readme.txt": b"read"}
        prepared = self.prepare(pack(self.root / "modded.jar", entries))
        self.assertIn("terrain.png", prepared["hashes"])
        self.assertNotIn("mob/char.png", prepared["hashes"])
        notes = " ".join(prepared["warnings"])
        for name in ("mob/char.png", "a.class", "big.bin", "unused.png", "readme.txt"):
            self.assertIn(name, notes)
        self.assertIn("64x32", notes)
        self.assertNotIn("incomplete_jar", str(prepared["errors"]))

    def test_6_plain_actionable_notes_and_size_wording(self):
        prepared = self.prepare(pack(self.root / "simple.zip"))
        self.assertFalse(any("owned audio" in w or "legacy" in w for w in prepared["warnings"]))
        for extension, signature in ((".rar", b"Rar!\x1a\x07\0"), (".7z", b"7z\xbc\xaf\x27\x1c"),
                                     (".zip", b"Rar!\x1a\x07\0")):
            source = self.root / ("wrong" + extension)
            source.write_bytes(signature)
            result = core.prepare(source, self.root / "work", discover_resources=False)
            self.assertIn("re-zip it as .zip", result["errors"][0]["message"].lower())
        source = pack(self.root / "too-big.zip", {"terrain.png": png((4096, 4096))})
        result = core.prepare(source, self.root / "work", discover_resources=False)
        self.assertFalse(result["ok"])
        self.assertNotIn("a 16x size", result["errors"][0]["message"])

    def test_7_display_name_preserves_pack_name_and_unicode_names_are_distinct(self):
        name = "My Cool Pack (v2) [16x] & more!"
        prepared = self.prepare(pack(self.root / (name + ".zip")))
        self.assertEqual(prepared["manifest"]["name"], name)
        self.assertEqual(self.prepare(pack(self.root / "Crème.zip"))["manifest"]["name"], "Creme")
        names = [self.prepare(pack(self.root / (name + ".zip")))["name"]
                 for name in ("Пак", "日本語")]
        self.assertEqual(len(set(names)), 2)
        self.assertNotIn("imported-pack", names)

    def test_review_hand_edit_during_copy_and_manifest_rename_survive(self):
        source = pack(self.root / "Faithful.zip")
        first = self.install(source)
        target = Path(first["path"])
        prepared = self.prepare(source)
        def edit(event):
            if event["phase"] == "install":
                (target / "notes.txt").write_bytes(b"mine")
        result = core.install(prepared, self.sd, progress=edit)
        self.assertTrue(result["ok"], result)
        self.assertNotEqual(result["path"], first["path"])
        self.assertEqual((target / "notes.txt").read_bytes(), b"mine")
        target = Path(result["path"])
        manifest_path = target / core.MANIFEST_NAME
        manifest = json.loads(manifest_path.read_text())
        manifest["name"] = "My hand-edited display name"
        manifest_path.write_text(json.dumps(manifest))
        self.assertNotEqual(self.install(source)["path"], str(target))
        self.assertEqual(json.loads(manifest_path.read_text())["name"], manifest["name"])

    def test_review_source_mutation_never_publishes_a_false_identity(self):
        source = pack(self.root / "source.zip")
        replacement = pack(self.root / "other.zip", {"terrain.png": png(color=(90, 80, 70, 255))}).read_bytes()
        def mutate(event):
            if event["phase"] == "audio":
                source.write_bytes(replacement)
        result = core.prepare(source, self.root / "work", progress=mutate, discover_resources=False)
        self.assertFalse(result["ok"], result)
        self.assertEqual(result["errors"][0]["code"], "source_changed")
        self.assertEqual(list((self.root / "work").iterdir()), [])

    def test_review_unknown_audio_is_unused_even_when_oversized(self):
        source = pack(self.root / "unknown.zip", {
            "terrain.png": png(), "sound/not-a-key.ogg": b"x" * (33 * 1024 * 1024),
            "streaming/not-a-record.ogg": b"junk", "music/unused.wav": b"junk"})
        prepared = self.prepare(source)
        notes = " ".join(prepared["warnings"])
        for name in ("sound/not-a-key.ogg", "streaming/not-a-record.ogg", "music/unused.wav"):
            self.assertIn(name, notes)

    def test_review_stray_class_and_art_directories_are_not_a_beta_client(self):
        source = pack(self.root / "pretend.jar", {
            "terrain.png": png(), "a.class": b"code", "META-INF/MANIFEST.MF": b"x",
            "armor/junk.txt": b"junk", "environment/junk.txt": b"junk", "item/junk.txt": b"junk"})
        with mock.patch.object(core, "_auto_resources", side_effect=AssertionError("audio search")):
            result = core.prepare(source, self.root / "work")
        self.assertTrue(result["ok"], result)

    def test_review_unused_nested_asset_does_not_receive_loader_limits(self):
        source = pack(self.root / "extras.zip", {
            "terrain.png": png(), "extras/terrain.png": b"x" * 2000})
        scan = core.inspect(source, limits={"file_bytes": 1024})
        self.assertTrue(scan["ok"], scan)
        folder = self.root / "extras-folder"
        with zipfile.ZipFile(source) as archive:
            archive.extractall(folder)
        self.assertTrue(core.inspect(folder, limits={"file_bytes": 1024})["ok"])

    def test_r2_n1_replacement_has_only_one_outcome_note(self):
        source = pack(self.root / "Faithful.zip")
        (self.packs / "Faithful").mkdir(parents=True)
        first = self.install(source)
        self.assertIn("An existing pack was kept", " ".join(first["warnings"]))
        again = self.install(source)
        self.assertIn("Replaced the unchanged previous import", " ".join(again["warnings"]))
        self.assertNotIn("An existing pack was kept", " ".join(again["warnings"]))
        renamed = self.root / "Renamed.zip"
        renamed.write_bytes(source.read_bytes())
        self.assertNotIn("An existing pack was kept", " ".join(self.install(renamed)["warnings"]))

    def test_r2_n2_metadata_does_not_appear_in_skipped_note(self):
        prepared = self.prepare(pack(self.root / "metadata.zip", {
            "terrain.png": png(), "pack.txt": b"My description", "pack.png": png((128, 128))}))
        self.assertFalse(any("Skipped files" in note for note in prepared["warnings"]))

    def test_r2_n2_skipped_note_lists_ten_names_and_remaining_count(self):
        entries = {"terrain.png": png(), "pack.txt": b"Description", "pack.png": png()}
        entries.update({"unused/{0:03}.txt".format(i): b"junk" for i in range(600)})
        prepared = self.prepare(pack(self.root / "many.zip", entries))
        notes = [note for note in prepared["warnings"] if note.startswith("Skipped files")]
        self.assertEqual(len(notes), 1)
        self.assertIn("and 590 more", notes[0])
        self.assertNotIn("pack.txt", notes[0])
        self.assertNotIn("pack.png", notes[0])
        self.assertNotIn("unused/010.txt", notes[0])
        self.assertLess(len(notes[0]), 1000)

    def test_r2_wording_invalid_zip_gives_next_step(self):
        for data in (b"not a zip", b""):
            source = self.root / "invalid.zip"
            source.write_bytes(data)
            result = core.prepare(source, self.root / "work", discover_resources=False)
            self.assertFalse(result["ok"])
            self.assertIn("Re-zip the pack as a normal .zip and try again", result["errors"][0]["message"])

    def test_r2_wording_case_clash_names_both_files_and_action(self):
        source = pack(self.root / "clash.zip", {"Terrain.png": png(), "terrain.png": png()})
        result = core.inspect(source)
        self.assertFalse(result["ok"])
        message = result["errors"][0]["message"]
        for text in ("Terrain.png", "terrain.png", "Rename or remove"):
            self.assertIn(text, message)

    def test_r2_n3_numbered_display_names_are_unique_and_stable(self):
        for index in range(1, 4):
            folder = self.root / str(index)
            folder.mkdir()
            source = pack(folder / ("A" * 80 + ".zip"), {"terrain.png": png(color=(index, 2, 3, 255))})
            installed = self.install(source)
            manifest = json.loads((Path(installed["path"]) / core.MANIFEST_NAME).read_text())
            expected = "A" * 63 if index == 1 else "A" * 59 + " ({0})".format(index)
            self.assertEqual(manifest["name"], expected)
            self.assertLessEqual(len(manifest["name"]), 63)  # game's char shown[64]
            self.assertTrue(core._manifest_intact(Path(installed["path"]), manifest))
            self.assertEqual(self.install(source)["path"], installed["path"])
        names = [json.loads((path / core.MANIFEST_NAME).read_text())["name"] for path in self.packs.iterdir()]
        self.assertEqual(len(names), len(set(names)))

    def test_r2_n3_transliterated_display_name_collision(self):
        self.install(pack(self.root / "Creme.zip"))
        result = self.install(pack(self.root / "Cr\u00e8me.zip", {"terrain.png": png(color=(7, 8, 9, 255))}))
        manifest = json.loads((Path(result["path"]) / core.MANIFEST_NAME).read_text())
        self.assertEqual(manifest["name"], "Creme (2)")

    def test_r2_n4_client_classes_require_complete_art_even_without_roots(self):
        # PACKSTRESS 29 shape: textures accompanied by Minecraft client code.
        entries = {"terrain.png": png(), "net/minecraft/client/Minecraft.class": b"code"}
        archive = pack(self.root / "fake-client.zip", entries)
        folder = self.root / "fake-client-folder.jar"
        with zipfile.ZipFile(archive) as zipped:
            zipped.extractall(folder)
        jar = pack(self.root / "fake-client.JAR", entries)
        for source in (archive, folder, jar):
            with self.subTest(source=source.name), mock.patch.object(
                    core, "_auto_resources", side_effect=AssertionError("client code searched audio")):
                result = core.prepare(source, self.root / "work")
                self.assertFalse(result["ok"])
                message = result["errors"][0]["message"]
                if source == jar:
                    self.assertEqual(result["errors"][0]["code"], "incomplete_jar")
                    self.assertIn("This Minecraft jar is missing", message)
                else:
                    for text in ("contains Minecraft game code", "not a texture pack",
                                 "original b1.7.3.jar", "plain texture pack zip"):
                        self.assertIn(text, message)
                    self.assertNotIn("This Minecraft jar is missing", message)
                self.assertEqual(list((self.root / "work").iterdir()), [])
        conversion_map = json.loads(Path(core.__file__).with_name("conversion_map.json").read_text())
        for missing_root in ("armor", "environment", "item"):
            with self.subTest(root=missing_root):
                entries = {"net/minecraft/client/Minecraft.class": b"code"}
                for dest in core.client_jar_textures(conversion_map):
                    if not dest.startswith(missing_root + "/"):
                        spec = conversion_map["assets"][dest]
                        entries[spec["source_names"][0]] = png(tuple(spec["canonical_size"]))
                source = pack(self.root / "damaged.jar", entries)
                with mock.patch.object(core, "_auto_resources", side_effect=AssertionError("incomplete jar searched audio")):
                    result = core.prepare(source, self.root / "work")
                self.assertFalse(result["ok"])
                self.assertEqual(result["errors"][0]["code"], "incomplete_jar")
                self.assertIn(missing_root + "/", result["errors"][0]["message"])
                self.assertIn("unmodified b1.7.3.jar", result["errors"][0]["message"])


if __name__ == "__main__":
    unittest.main()
