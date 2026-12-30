import io
import hashlib
import tempfile
import unittest
from pathlib import Path
from zipfile import ZipFile

import numpy as np
from PIL import Image

from bake_vanilla_pbr import bake, facets, ramp, blur
from bake_vanilla_height import (
    MAGIC, DEPTH_BYTES, NAMES, OPAQUE_STATIC, REFERENCE, Record,
    bake_client, create_record, decode, encode, fingerprint, match,
)

ROOT = Path(__file__).resolve().parents[1]
CLIENT = ROOT / "input/client-26.3.jar"


def synthetic():
    y, x = np.indices((16, 16))
    lum = (35 + (12*x + 5*y) % 180).astype(np.uint8)
    return np.stack((lum, lum, lum, np.full_like(lum, 255)), -1)


class HeightTest(unittest.TestCase):
    def setUp(self):
        self.pixels = synthetic()

    def test_fixed_channel_and_planar_seam(self):
        for name, period in (("stone_bricks", 8), ("oak_planks", 4)):
            rec = create_record(name, self.pixels)
            d = np.frombuffer(rec.depth, dtype=np.uint8).reshape(64, 64)
            np.testing.assert_array_equal(d, facets(d))
            seams = d[np.arange(period-1, 16, period)*4]
            self.assertTrue(np.all(seams == round(255*REFERENCE[name])))
            interior = d[4:8, 4:8]
            self.assertLess(interior.max(), seams.min())
            # Wrapped last source-row seam is not a newly painted border:
            # the interior row on its left remains geometrically distinct.
            self.assertTrue(np.all(d[-1, 4:8] > d[-5, 4:8]))
        # Family planks use exact same planar board height as authored normal.
        rec = create_record("spruce_planks", self.pixels)
        d = np.frombuffer(rec.depth, dtype=np.uint8).reshape(64, 64)
        np.testing.assert_array_equal(d, facets(d))
        self.assertEqual(d[0,0], 0)

    def test_exact_baseline_fields(self):
        src = self.pixels[:16].repeat(4, 0).repeat(4, 1).astype(float)
        r, g, b, _ = src.transpose(2, 0, 1)
        lum = .2126*r + .7152*g + .0722*b
        tone = ramp(lum, *np.percentile(lum, (2, 98)))
        y, x = (np.indices((64, 64)) + .5) / 4
        brick = (.05*tone + .62)*(~((y % 8 >= 7) | ((x+8*(y//8)) % 16 >= 15)))
        core = ramp(lum, 83, 145)
        cobble = .41*core + .16*blur(core, 10)
        plank = (y%4 < 3)*(.52+.055*tone-.20*((x+8*(y//4)) % 16 >= 15))
        for name, field in (("stone_bricks", brick), ("cobblestone", cobble), ("oak_planks", plank)):
            np.testing.assert_array_equal(bake(name, self.pixels, return_height=True), facets(field))
            expected = np.rint((REFERENCE[name]-facets(field))*255).astype(np.uint8)
            self.assertEqual(create_record(name, self.pixels).depth, expected.tobytes())

    def test_roundtrip_and_hash(self):
        names = ("stone_bricks", "cobblestone", "oak_planks")
        out = encode(create_record(name, self.pixels) for name in names)
        self.assertEqual(out, encode(create_record(name, self.pixels) for name in names))
        self.assertEqual(out[:5], MAGIC + b"\x03")
        records = decode(out)
        self.assertEqual(encode(records.values()), out)
        self.assertEqual(records["oak_planks"].fingerprint, hashlib.sha256(self.pixels.tobytes()).digest())
        self.assertIsNotNone(match(records, "oak_planks", self.pixels))
        edited = self.pixels.copy()
        edited[0,0,0] += 1
        self.assertIsNone(match(records, "oak_planks", edited))
        edited[0,0,3] = 0
        self.assertIsNone(match(records, "oak_planks", edited))
        with self.assertRaises(ValueError):
            create_record("magma", self.pixels)

    def test_invalid_format(self):
        rec = create_record("oak_planks", self.pixels)
        encoded = encode([rec])
        for data in (b"", b"VGP1" + encoded[4:], encoded[:-1], encoded+b"\x00",
                     MAGIC+b"\x00", MAGIC+b"\xff",
                     MAGIC+b"\x02"+encoded[5:]+encoded[5:]):
            with self.assertRaises(ValueError):
                decode(data)
        flags = 6 + len(rec.name) + 32
        bad = bytearray(encoded)
        bad[flags] = 0xff
        with self.assertRaises(ValueError):
            decode(bad)
        with self.assertRaises(ValueError):
            encode([Record(rec.name, rec.fingerprint, OPAQUE_STATIC, b"\x00"*(DEPTH_BYTES-1))])
        with self.assertRaises(ValueError):
            encode([rec,rec])

    @unittest.skipUnless(CLIENT.exists(), "client fixture absent")
    def test_real_client_and_VGP1_baseline(self):
        with tempfile.TemporaryDirectory() as temp:
            first = bake_client(CLIENT, Path(temp)/"a")
            second = bake_client(CLIENT, Path(temp)/"b")
        self.assertEqual(first, second)
        recs = decode(first)
        self.assertEqual(tuple(recs), NAMES)
        with ZipFile(CLIENT) as jar:
            for name, rec in recs.items():
                with Image.open(io.BytesIO(jar.read(f"assets/minecraft/textures/block/{name}.png"))) as image:
                    pixels = np.asarray(image.convert("RGBA"))
                self.assertEqual(rec.fingerprint, fingerprint(pixels))
        # Independent published VGP1 artifact retained by parent.
        baseline = ROOT / "baseline.pbr"
        if baseline.exists():
            stream = io.BytesIO(baseline.read_bytes())
            self.assertEqual(stream.read(4), b"VGP1")
            count = stream.read(1)[0]
            with ZipFile(CLIENT) as jar:
                for _ in range(count):
                    name = stream.read(stream.read(1)[0]).decode("ascii")
                    sha = stream.read(32)
                    payload = stream.read(64*64*6)
                    with Image.open(io.BytesIO(jar.read(f"assets/minecraft/textures/block/{name}.png"))) as image:
                        pixels = np.array(image.convert("RGBA"))
                    pixels[pixels[:,:,3]==0] = 0
                    # Only compare when client's original color matches baseline,
                    # as versions may have different source textures.
                    if hashlib.sha256(pixels.tobytes()).digest() == sha:
                        self.assertEqual(bake(name,pixels).tobytes(),payload, name)


if __name__ == "__main__":
    unittest.main()
