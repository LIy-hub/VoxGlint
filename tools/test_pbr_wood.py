"""Wood auxiliary-map invariants, plus optional local-client coverage.

These checks do not establish UE runtime visual acceptance.
"""
from io import BytesIO
from pathlib import Path
import unittest
from zipfile import ZipFile

import numpy as np
from PIL import Image

import pbr_wood
import bake_vanilla_pbr


class WoodTest(unittest.TestCase):
    def test_declared_scope(self):
        self.assertEqual(len(pbr_wood.NAMES), 55)
        self.assertEqual(len(set(pbr_wood.NAMES)), 55)
        self.assertTrue(set(pbr_wood.NAMES).isdisjoint({
            "oak_log", "oak_log_top", "oak_planks", "oak_leaves",
            "crimson_stem", "warped_stem"}))

    def test_planar_board_and_narrow_seams(self):
        src = np.full((16, 16, 4), 120, np.uint8)
        src[..., 3] = 255
        src[3::4, :, :3] = 45
        src[0::4, :, :3] = 150
        a = pbr_wood.bake("spruce_planks", src)
        self.assertEqual(a.shape, (64, 64, 6))
        self.assertTrue(np.array_equal(a, pbr_wood.bake("spruce_planks", src)))
        # Exclude the single subpixel shoulder at each seam; interiors
        # retain nearly neutral tangent normals, not rounded board faces.
        interior = np.concatenate([a[i*16+2:i*16+10, :, :2] for i in range(4)])
        self.assertLessEqual(np.abs(interior.astype(int)-128).max(), 3)
        self.assertLess(a[13, :, 5].mean(), a[5, :, 5].mean())
        self.assertGreater(a[13, :, 3].mean(), a[5, :, 3].mean())
        self.assertGreater(np.abs(a[12,:,1].astype(int)-128).mean(), 50)

    def test_local_client_static_materials(self):
        path = Path(__file__).resolve().parents[1] / "input/client-26.3.jar"
        if not path.is_file():
            self.skipTest("verified local 26.3 client not available")
        with ZipFile(path) as jar:
            files = set(jar.namelist())
            for name in pbr_wood.NAMES:
                with self.subTest(name=name):
                    resource = f"assets/minecraft/textures/block/{name}.png"
                    self.assertNotIn(resource + ".mcmeta", files)
                    src = np.array(Image.open(BytesIO(jar.read(resource))).convert("RGBA"))
                    a = pbr_wood.bake(name, src)
                    self.assertEqual(a.dtype, np.uint8)
                    self.assertEqual(a.shape, (64,64,6))
                    self.assertTrue(np.array_equal(a, pbr_wood.bake(name,src)))
                    self.assertEqual(a[...,4].max(), 0)
                    self.assertGreaterEqual(a[...,5].min(), 163)
                    self.assertGreaterEqual(a[...,3].min(), 50)
                    self.assertGreater(a[...,:2].max(), 132)
                    self.assertLess(a[...,:2].min(), 123)


if __name__ == "__main__":
    unittest.main()
