"""Inventory rules and actual client invariants; no UE claims."""
from io import BytesIO
import json
from pathlib import Path
import tempfile
import unittest
from zipfile import ZipFile
from PIL import Image

from report_pbr_inventory import classify, report


def record(name, **overrides):
    return dict(sprite="block/" + name, in_pbr_manifest=False, size=[16, 16],
                alpha="opaque", animated=False, forced_translucent=False,
                face_blocks=["sample"], particle_blocks=[], **overrides)


class InventoryRules(unittest.TestCase):
    def test_solid_exceptions(self):
        for name in ("packed_ice", "blue_ice", "dead_fire_coral_block", "grass_block_top",
                     "moss_block", "pale_moss_block", "mushroom_stem", "warped_stem_top"):
            with self.subTest(name=name):
                self.assertEqual(classify(record(name))[0], "ordinary_candidate")

    def test_special_families(self):
        for name, category in {
            "glass": "translucent", "daylight_detector_top": "translucent",
            "powder_snow": "translucent", "redstone_lamp": "emissive_state",
            "tnt_top": "dynamic_entity", "potent_sulfur": "dynamic_entity",
            "end_portal_frame_top": "dynamic_entity", "heavy_core": "ordinary_candidate",
            "dead_fire_coral": "foliage_plant", "grass_block_side_overlay": "foliage_plant",
        }.items():
            with self.subTest(name=name):
                self.assertEqual(classify(record(name))[0], category)

    def test_synthetic_atlas_metadata_and_geometry(self):
        with tempfile.TemporaryDirectory() as directory:
            jarpath = Path(directory) / "fixture.jar"
            image = Image.new("RGBA", (16,16), "white")
            png = BytesIO()
            image.save(png, format="PNG")
            with ZipFile(jarpath, "w") as jar:
                def emit(path, value):
                    jar.writestr("assets/minecraft/" + path, json.dumps(value))
                emit("atlases/blocks.json", {"sources":[{"type":"minecraft:directory","prefix":"block/","source":"block"}]})
                for name in ("brick", "alternate", "particle", "screen"):
                    jar.writestr(f"assets/minecraft/textures/block/{name}.png", png.getvalue())
                emit("textures/block/brick.png.mcmeta", {"texture":{"mipmap_strategy":"mean"}})
                emit("textures/block/alternate.png.mcmeta", {"animation":{}})
                emit("models/block/template.json", {"textures":{"sample":"#all","particle":"block/particle"},
                     "elements":[{"faces":{"up":{"texture":"sample"}}}]})
                emit("models/block/child.json", {"parent":"block/template","textures":{"all":"block/brick"}})
                emit("models/block/animated.json", {"parent":"block/template","textures":{"all":"block/alternate"}})
                emit("models/block/forced.json", {"parent":"block/template",
                     "textures":{"all":{"sprite":"block/screen","force_translucent":True}}})
                emit("blockstates/example.json", {"variants":{"a":{"model":"block/child"},
                     "b":{"model":"block/animated"},"c":{"model":"block/forced"}}})
            result = report(jarpath, {"brick"})
            records = {r["sprite"]:r for r in result["records"]}
            self.assertEqual(result["total_atlas_sprites"], 4)
            self.assertEqual(records["block/brick"]["category"], "covered")
            self.assertEqual(records["block/brick"]["intrinsic_category"], "ordinary_candidate")
            self.assertFalse(records["block/brick"]["animated"])
            self.assertEqual(records["block/alternate"]["category"], "animated")
            self.assertEqual(records["block/screen"]["category"], "translucent")
            self.assertEqual(records["block/particle"]["category"], "particle_only")


CLIENT = Path(__file__).resolve().parents[1]/"input/client-26.3.jar"


@unittest.skipUnless(CLIENT.exists(), "local official client JAR unavailable")
class NativeInventory(unittest.TestCase):
    def test_native_inventory(self):
        from bake_vanilla_pbr import NAMES
        result = report(CLIENT, set(NAMES))
        self.assertEqual(result["total_atlas_sprites"], 1309)
        self.assertEqual(sum(result["counts"].values()), 1309)
        self.assertEqual(len({r["sprite"] for r in result["records"]}), 1309)
        self.assertEqual(result["pbr_names_absent_from_atlas"], [])
        self.assertEqual(result["model_refs_not_in_atlas"], [])
        self.assertFalse(result["unresolved_model_references"])
        self.assertEqual(result["ordinary_denominator"],
                         sum(r["intrinsic_category"]=="ordinary_candidate" for r in result["records"]))
        self.assertTrue(all(r["intrinsic_reason"] for r in result["records"]))
        self.assertEqual(result["counts"]["covered"],len(NAMES))


if __name__ == "__main__":
    unittest.main()
