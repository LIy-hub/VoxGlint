"""Offline regression checks on the native Minecraft 26.3 texture input."""
import unittest
from pathlib import Path
from zipfile import ZipFile

import numpy as np
from PIL import Image

from pbr_masonry import NAMES, bake

CLIENT = Path(__file__).resolve().parents[1] / "input/client-26.3.jar"


@unittest.skipUnless(CLIENT.exists(), "provide a local official 26.3 client JAR")
class NativeMasonry(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.jar = ZipFile(CLIENT)

    @classmethod
    def tearDownClass(cls):
        cls.jar.close()

    def source(self, name):
        with self.jar.open(f"assets/minecraft/textures/block/{name}.png") as file:
            return np.array(Image.open(file).convert("RGBA"))

    def test_channels_and_determinism(self):
        self.assertEqual(len(set(NAMES)), len(NAMES))
        for name in NAMES:
            with self.subTest(name=name):
                src = self.source(name)
                original = src.copy()
                out = bake(name, src)
                self.assertEqual(out.shape, (64, 64, 6))
                self.assertEqual(out.dtype, np.uint8)
                np.testing.assert_array_equal(out, bake(name, src))
                np.testing.assert_array_equal(src, original)
                self.assertFalse(out[:, :, 4].any())
                self.assertTrue((out[:, :, 5] >= 168).all())
                # Normal XY lie inside the encoded tangent unit disc, allowing
                # one quantization step for components.
                slopes = out[:, :, :2].astype(float)/127.5 - 1
                self.assertLessEqual(np.max(np.sum(slopes**2, axis=-1)), 1.02)

    def test_planar_bricks_concentrate_relief_at_native_grid(self):
        out = bake("tuff_bricks", self.source("tuff_bricks"))
        # Original-texel centres have undisturbed normal even where
        # mortars and bricks have different heights.
        centres = out[1::4, 1::4, :2].astype(int)
        self.assertLessEqual(np.abs(centres - 128).max(), 2)
        self.assertGreater(np.abs(out[:, :, :2].astype(int) - 128).max(), 30)
        # Recessed mortar carries higher roughness than flat brick centres.
        self.assertGreater(out[7*4+1, 2*4+1, 3], out[3*4+1, 2*4+1, 3])


if __name__ == "__main__":
    unittest.main()
