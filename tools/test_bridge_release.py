"""Regression coverage for the Fabric release smoke test without launching a game."""

import gzip
import hashlib
import json
from pathlib import Path
import re
import sys
import tempfile
from types import SimpleNamespace
import unittest
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parent / "release"))
from minecraft_fixture import PACK, prepare_feature_world, verify_legacy_item
from nbt_anvil import TAG_COMPOUND, dumps_nbt, nbt_byte, nbt_compound, nbt_int, nbt_list, nbt_long, nbt_string
from package_renderer import MANIFEST, SHIPPING_EXE
from smoke_minecraft import client_jvm_options, game_command, verify_shared_renderer, verify_shutdown, verify_target


class RendererCookTests(unittest.TestCase):
    def test_runtime_packages_are_in_the_shipping_inventory(self):
        project = Path(__file__).resolve().parents[1] / "ue-renderer"
        settings = (project / "Config/DefaultGame.ini").read_text(encoding="utf-8-sig")
        packages = re.findall(r'^\+MapsToCook=\(FilePath="([^"]+)"\)', settings, re.MULTILINE)
        self.assertEqual(len(packages), len(set(packages)))
        mounts = {"/Game/": project / "Content",
                  "/MinecraftVoxelClipmap/": project / "Plugins/MinecraftVoxelClipmap/Content"}
        # The public checkout regenerates engine-derived assets on the build host.
        prepare = (project.parent / "Prepare-RendererAssets.ps1").read_text(encoding="utf-8-sig")
        ignored = (project.parent / ".gitignore").read_text(encoding="utf-8").splitlines()
        generated = {"/Game/Bridge/" + name for group in ("cloudAssets", "niagaraAssets")
                     for line in prepare.splitlines() if line.startswith("$" + group + " = @(")
                     for name in re.findall(r"'(\w+)'", line)}
        self.assertEqual(len(generated), 9)
        self.assertEqual(generated, {"/Game/Bridge/" + Path(line).stem for line in ignored
                                     if line.startswith("/ue-renderer/Content/Bridge/") and line.endswith(".uasset")})
        # The two parent materials enter Cook through their material instances.
        self.assertEqual(generated.difference(packages),
                         {"/Game/Bridge/M_EpicCloudLayers", "/Game/Bridge/M_McStockCloudVolume"})
        for entry in ("Package-Renderer.ps1", "Start-Bridge.ps1"):
            self.assertIn("Prepare-RendererAssets.ps1", (project.parent / entry).read_text(encoding="utf-8-sig"))
        for package in packages:
            for prefix, root in mounts.items():
                if package.startswith(prefix):
                    asset = root / (package[len(prefix):] + ".uasset")
                    self.assertTrue(asset.is_file() or package in generated, package)

        # Text paths used by LoadObject are invisible to the asset dependency graph.
        required = {"/Game/Bridge/T_McLavaField"}
        for cpp in (project / "Source/MinecraftUEViewer/Private").glob("*.cpp"):
            if not cpp.stem.endswith("Tests"):
                required.update(re.findall(r'"(/Game/(?:Bridge|CloudStudy)/[\w/]+)\.',
                                           cpp.read_text(encoding="utf-8-sig")))
        # Optional local override. The viewer uses M_McDynamicTranslucent when absent.
        required.discard("/Game/Bridge/M_McDynamicHandTranslucent")
        self.assertIn("/Game/Bridge/M_McGlassLightFunction", required)
        self.assertIn("/Game/Bridge/M_McTerrainLumenProxy", required)
        self.assertSetEqual(required.difference(packages), set())


class BridgeReleaseTests(unittest.TestCase):
    def setUp(self):
        workspace = tempfile.TemporaryDirectory()
        self.addCleanup(workspace.cleanup)
        self.root = Path(workspace.name)
        self.source = self.root / "original"
        self.source.mkdir()
        self.original = gzip.compress(dumps_nbt(nbt_compound({"Data": nbt_compound({})})))
        (self.source / "level.dat").write_bytes(self.original)

    def profile(self, minecraft, java, formats, target=None, world_version=3465):
        name = minecraft + "-Fabric"
        folder = self.root / "versions" / name
        folder.mkdir(parents=True)
        profile = {"mainClass": "net.fabricmc.loader.impl.launch.knot.KnotClient", "libraries": [],
                   "javaVersion": {"majorVersion": java}, "assetIndex": {"id": "test"}}
        if minecraft == "26.2":
            profile["arguments"] = {"jvm": ["--sun-misc-unsafe-memory-access=allow"]}
        (folder / (name + ".json")).write_text(json.dumps(profile), encoding="utf-8")
        with ZipFile(folder / (name + ".jar"), "w") as archive:
            archive.writestr("version.json", json.dumps({"id": minecraft, "pack_version": formats,
                                                        "world_version": world_version}))
        index = self.root / "assets/indexes/test.json"
        index.parent.mkdir(parents=True)
        index.write_text("{}", encoding="utf-8")
        jar = self.root / "bridge.jar"
        with ZipFile(jar, "w") as archive:
            archive.writestr("fabric.mod.json", json.dumps({"depends": {"minecraft": target or minecraft}}))
        return SimpleNamespace(minecraft=self.root, profile=name, jar=jar, java="java")

    def fixture(self, args, registry="function"):
        data_format = verify_target(args)
        save = prepare_feature_world(self.source, self.root / "test-copy", data_format)
        self.assertEqual((self.source / "level.dat").read_bytes(), self.original)
        self.assertFalse((self.source / "datapacks").exists())
        pack = save / "datapacks" / PACK
        metadata = json.loads((pack / "pack.mcmeta").read_text("utf-8"))["pack"]
        functions = pack / "data/voxglint_qa" / registry
        tag = pack / "data/minecraft/tags" / registry / "load.json"
        self.assertEqual(json.loads(tag.read_text("utf-8"))["values"], ["voxglint_qa:load"])
        return metadata, functions, game_command(args, self.root)

    def test_1201_uses_plural_functions_and_pre_component_item(self):
        args = self.profile("1.20.1", 17, {"data": 15})
        metadata, functions, command = self.fixture(args, "functions")
        self.assertEqual(metadata["pack_format"], 15)
        self.assertNotIn("--sun-misc-unsafe-memory-access=allow", command)
        self.assertIn("--quickPlaySingleplayer", command)
        self.assertIn("diamond_sword{Damage:17} 1", (functions / "overworld.mcfunction").read_text("utf-8"))
        self.assertIn("summon minecraft:lightning_bolt", (functions / "flash.mcfunction").read_text("utf-8"))
        self.assertFalse((functions.parent / "function").exists())

    def test_1201_item_requires_byte_count_and_damage_in_tag(self):
        item = {"Slot": nbt_byte(0), "id": nbt_string("minecraft:diamond_sword"),
                "tag": nbt_compound({"Damage": nbt_int(17)})}
        player = nbt_compound({"Inventory": nbt_list(TAG_COMPOUND, [item])})
        root = nbt_compound({"Data": nbt_compound({"Player": player})})
        for key, value in [("count", nbt_int(1)), ("Count", nbt_int(1))]:
            item[key] = value
            (self.source / "level.dat").write_bytes(gzip.compress(dumps_nbt(root)))
            with self.assertRaisesRegex(RuntimeError, "Count"):
                verify_legacy_item(self.source)
            del item[key]
        item["Count"] = nbt_byte(1)
        (self.source / "level.dat").write_bytes(gzip.compress(dumps_nbt(root)))
        self.assertEqual(verify_legacy_item(self.source)["Damage"], 17)
        item["tag"] = nbt_compound({"Damage": nbt_byte(17)})
        (self.source / "level.dat").write_bytes(gzip.compress(dumps_nbt(root)))
        with self.assertRaisesRegex(RuntimeError, "Damage"):
            verify_legacy_item(self.source)

    def test_newer_world_is_rejected_before_launch(self):
        args = self.profile("1.20.1", 17, {"data": 15})
        args.save = self.source
        level = nbt_compound({"Data": nbt_compound({"DataVersion": nbt_int(3955)})})
        (self.source / "level.dat").write_bytes(gzip.compress(dumps_nbt(level)))
        with self.assertRaisesRegex(ValueError, "newer than Minecraft 1.20.1"):
            verify_target(args)

    def test_shared_renderer_requires_matching_bridge_manifest_and_binary(self):
        args = self.profile("1.20.1", 17, {"data": 15})
        args.version = "0.31.1"
        args.renderer = self.root / "Shared Renderer"
        binary = args.renderer / SHIPPING_EXE
        binary.parent.mkdir(parents=True)
        binary.write_bytes(b"test")
        digest = hashlib.sha256(b"test").hexdigest()
        manifest = (f"schema=1\nplatform=windows-x64\nversion={args.version}\nprotocol=30\n"
                    f"file.{SHIPPING_EXE}=4:{digest}\n").encode()
        pin = hashlib.sha256(manifest).hexdigest()
        with ZipFile(args.jar, "a") as bridge:
            bridge.writestr("assets/minecraft_ue_bridge/renderer-release.properties",
                            f"version={args.version}\nprotocol=30\nmanifestSha256={pin}\n")
        (args.renderer / MANIFEST).write_bytes(manifest)
        self.assertEqual(verify_shared_renderer(args)["sha256"], digest)
        self.assertIn("-Dminecraftue.renderer.directory=" + str(args.renderer.resolve()), game_command(args, self.root))
        binary.write_bytes(b"edit")
        with self.assertRaisesRegex(ValueError, "executable"):
            verify_shared_renderer(args)
        (args.renderer / MANIFEST).write_bytes(manifest + b"\n")
        with self.assertRaisesRegex(ValueError, "bridge release"):
            verify_shared_renderer(args)

    def test_1211_targets_java21_and_triggers_lightning(self):
        metadata, functions, command = self.fixture(self.profile("1.21.1", 21, {"data": 48}))
        self.assertEqual(metadata["pack_format"], 48)
        self.assertNotIn("min_format", metadata)
        self.assertNotIn("--sun-misc-unsafe-memory-access=allow", command)
        self.assertNotIn("diamond_sword", (functions / "overworld.mcfunction").read_text("utf-8"))
        self.assertIn("schedule function voxglint_qa:flash", (functions / "to_end.mcfunction").read_text("utf-8"))
        self.assertIn("summon minecraft:lightning_bolt", (functions / "flash.mcfunction").read_text("utf-8"))

    def test_modern_targets_preserve_natural_end_flash(self):
        metadata, functions, command = self.fixture(self.profile("26.2", 25, {"data_major": 107, "data_minor": 1}))
        self.assertEqual(metadata["min_format"], [107, 1])
        self.assertEqual(metadata["max_format"], [107, 1])
        self.assertIn("--sun-misc-unsafe-memory-access=allow", command)
        self.assertNotIn("voxglint_qa:flash", (functions / "to_end.mcfunction").read_text("utf-8"))
        self.assertFalse((functions / "flash.mcfunction").exists())

    def test_native_runtime_options_are_selected_per_profile(self):
        export = "java.base/jdk.internal.misc=ALL-UNNAMED"
        unsafe = "--sun-misc-unsafe-memory-access=allow"
        profile = {"javaVersion": {"majorVersion": 25}, "arguments": {"jvm": [
            "-XX:StackShadowPages=32", "--enable-native-access=ALL-UNNAMED", "--add-exports", export,
            "-Dorg.lwjgl.system.SharedLibraryExtractPath=${natives_directory}/lwjgl",
            "-Djna.tmpdir=${natives_directory}/../unexpected", "-javaagent:external.jar",
            {"rules": [{"action": "allow", "os": {"name": "osx"}}], "value": "-XstartOnFirstThread"}]}}
        options = client_jvm_options(profile, self.root)
        self.assertEqual(options, ["--enable-native-access=ALL-UNNAMED", "-XX:StackShadowPages=32",
                                   "--add-exports", export,
                                   "-Dorg.lwjgl.system.SharedLibraryExtractPath=" + str(self.root / "lwjgl")])
        self.assertTrue((self.root / "lwjgl").is_dir())
        profile["javaVersion"]["majorVersion"] = 21
        profile["arguments"]["jvm"] = [unsafe, "-Djna.tmpdir=${natives_directory}"]
        self.assertEqual(client_jvm_options(profile, self.root),
                         ["--enable-native-access=ALL-UNNAMED", "-Djna.tmpdir=" + str(self.root)])

    def test_legacy_completion_marker_must_follow_shutdown(self):
        client = self.root / "server.jar"
        marker = "All dimensions are saved"
        with ZipFile(client, "w") as archive:
            archive.writestr("net/minecraft/server/MinecraftServer.class", marker)
        with self.assertRaisesRegex(RuntimeError, "finished saving"):
            verify_shutdown(marker + "\nStopping!", client, self.source, 1)
        result = verify_shutdown("Stopping!\n" + marker, client, self.source, 1)
        self.assertTrue(result["allDimensionsSaved"])

    def test_shutdown_without_marker_requires_all_dimensions_and_fresh_metadata(self):
        client = self.root / "server.jar"
        with ZipFile(client, "w") as archive:
            archive.writestr("net/minecraft/server/MinecraftServer.class", "Saving worlds")
        level = nbt_compound({"Data": nbt_compound({"LastPlayed": nbt_long(1005)})})
        (self.source / "level.dat").write_bytes(gzip.compress(dumps_nbt(level)))
        lines = ["Stopping!", "Saving worlds"]
        lines += ["Saving chunks for level 'Test'/minecraft:" + v for v in ("overworld", "the_nether", "the_end")]
        with self.assertRaisesRegex(RuntimeError, "dimension save"):
            verify_shutdown("\n".join(lines[:-1]), client, self.source, 1000)
        with self.assertRaisesRegex(RuntimeError, "level.dat"):
            verify_shutdown("\n".join(lines), client, self.source, 1010)
        with self.assertRaisesRegex(RuntimeError, "not observed"):
            verify_shutdown("\n".join(lines[1:]), client, self.source, 1000)
        result = verify_shutdown("\n".join(lines), client, self.source, 1000)
        self.assertEqual(result["lastPlayedMs"], 1005)

    def test_wrong_target_is_rejected_before_copying_the_world(self):
        args = self.profile("26.3", 25, {"data_major": 121, "data_minor": 0}, target="1.21.1")
        with self.assertRaisesRegex(ValueError, "bridge requires 1.21.1"):
            self.fixture(args)
        self.assertFalse((self.root / "test-copy").exists())


if __name__ == "__main__":
    unittest.main()
