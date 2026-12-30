"""Regression checks for grid-aligned relief, independent of the client jar."""
import unittest

import numpy as np

from bake_vanilla_pbr import facets, relief


class ReliefTest(unittest.TestCase):
    def test_seam(self):
        # A one-texel recess at the texture seam must have square shoulders
        # and leave the rest of the face flat, even when tiling.
        height = np.ones((64, 64))
        height[:4] = 0
        dx, dy, cavity = relief(height, np.zeros_like(height), .3)
        np.testing.assert_array_equal(dx, 0)
        np.testing.assert_array_equal(dy[8:60], 0)
        np.testing.assert_array_equal(cavity[4:], 0)
        np.testing.assert_array_equal(cavity[:4], .5)
        self.assertGreater(dy[-1, 0], dy[-2, 0])
        self.assertGreater(dy[-2, 0], 0)
        np.testing.assert_allclose(dy[-4:], -dy[4:8][::-1])
        np.testing.assert_array_equal(dy[1:3], 0)

    def test_bevel_preserves_average_slope(self):
        rng = np.random.default_rng(12)
        h = rng.random((64, 64))
        flat = relief(h, np.zeros_like(h), 0)
        cut = relief(h, np.zeros_like(h), .4)
        for a, b in zip(flat, cut):
            np.testing.assert_allclose(a, facets(b), atol=1e-12)


if __name__ == '__main__':
    unittest.main()
