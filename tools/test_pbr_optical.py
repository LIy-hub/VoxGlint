"""Offline tests. No material shader compilation or gameplay claim."""
from io import BytesIO
import json
from pathlib import Path
import unittest
from zipfile import ZipFile

import numpy as np
from PIL import Image

from pbr_optical import EXCLUDED, FROSTED, GLASS, HONEY, NAMES, STAINED, bake

ROOT = Path(__file__).resolve().parents[1]
CLIENT = ROOT / "input/client-26.3.jar"
INVENTORY = ROOT / "docs/pbr-inventory-26.3.json"


class OpticalSynthetic(unittest.TestCase):
    def test_glass_no_pigment_or_coverage_bump(self):
        src = np.zeros((16, 16, 4), dtype=np.uint8)
        src[:2, :, :] = (255, 255, 255, 255)
        src[2:, 3:, :] = (22, 180, 120, 127)
        old = src.copy()
        a = bake("glass", src)
        self.assertTrue(np.all(a == [128,128,0,2,0,255]))
        changed = src.copy()
        changed[..., :3] = 255
        changed[..., 3] = 194
        np.testing.assert_array_equal(a, bake("glass", changed))
        np.testing.assert_array_equal(old, src)

    def test_ice_cracks_roughness_not_shape(self):
        src = np.zeros((16, 16, 4), dtype=np.uint8)
        src[..., 3] = 190
        src[1:5, 1:5, 3] = 238
        out = bake("frosted_ice_2", src)
        self.assertGreater(out[6, 6, 3], out[55, 55, 3])
        self.assertTrue(np.all(out[..., :3] == [128,128,0]))
        self.assertTrue(np.all(out[..., 4:] == [0,255]))

    def test_invalid_input(self):
        for name, src in (
            ("water_still", np.zeros((16,16,4), dtype=np.uint8)),
            ("glass", np.zeros((16,16,4), dtype=np.uint8)),
            ("glass", np.full((16,16,4), 255, dtype=np.uint8)),
            ("glass", np.ones((32,32,4), dtype=np.uint8)),
        ):
            with self.subTest(name=name):
                with self.assertRaises(ValueError):
                    bake(name, src)


@unittest.skipUnless(CLIENT.exists(), "local official client JAR unavailable")
class OpticalNative(unittest.TestCase):
    def test_exact_native_candidates(self):
        self.assertEqual(len(GLASS), 35)
        self.assertEqual(len(STAINED), 32)
        self.assertEqual(len(NAMES), 43)
        self.assertEqual(len(set(NAMES)), len(NAMES))
        with ZipFile(CLIENT) as jar:
            for name in NAMES:
                with self.subTest(name=name):
                    path = "assets/minecraft/textures/block/" + name + ".png"
                    src = np.array(Image.open(BytesIO(jar.read(path))).convert("RGBA"))
                    if path + ".mcmeta" in jar.namelist():
                        self.assertNotIn("animation", json.loads(jar.read(path+".mcmeta")))
                    saved = src.copy()
                    out = bake(name, src)
                    self.assertEqual(out.shape,(64,64,6))
                    self.assertEqual(out.dtype,np.uint8)
                    np.testing.assert_array_equal(out,bake(name,src))
                    np.testing.assert_array_equal(saved,src)
                    self.assertTrue(np.all(out[..., :3] == [128,128,0]))
                    self.assertTrue(np.all(out[..., 4:] == [0,255]))
                    if name in GLASS:
                        self.assertEqual(len(np.unique(out[...,3])),1)
                    if name in FROSTED[1:]:
                        self.assertGreater(len(np.unique(out[...,3])),1)

    @unittest.skipUnless(INVENTORY.exists(), "inventory unavailable")
    def test_exact_inventory_partition(self):
        inventory=json.loads(INVENTORY.read_text())
        rows=inventory["records"]
        optical={r["sprite"][6:] for r in rows if r["sprite"].startswith("block/")
                 and r["intrinsic_category"]=="translucent"}
        self.assertEqual(set(NAMES)&set(EXCLUDED),set())
        # Base ice is already provided by the original built-in library.
        self.assertEqual(optical,set(NAMES)|set(EXCLUDED)|{"ice"})


if __name__=="__main__":
    unittest.main()
