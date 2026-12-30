"""Test PBR framing at the legacy boundary, real fixture and malformed input."""
import hashlib
from pathlib import Path
import unittest

from pbr_container import MAX_ENTRIES, TILE_BYTES, header, parse

ROOT = Path(__file__).resolve().parents[1]
LEGACY = ROOT / "baseline.pbr"

def fixture(n):
    prefix = header(n)
    records = []
    for i in range(n):
        name = ("material_%04d" % i).encode()
        records.append(bytes([len(name)]) + name + hashlib.sha256(name).digest() + bytes([i % 256]) * TILE_BYTES)
    return prefix + b"".join(records)

class ContainerTest(unittest.TestCase):
    def test_count_boundary(self):
        self.assertEqual(header(255), b"VGP1\xff")
        self.assertEqual(header(256), b"VGP2\x01\x00")
        for n in (1, 24, 226, 255, 256, 320):
            data = fixture(n)
            entries = parse(data)
            self.assertEqual(len(entries), n)
            self.assertEqual(data, header(n) + b"".join(v[2] for v in entries.values()))
            self.assertEqual(list(entries.values())[-1][1], bytes([(n-1)%256]) * TILE_BYTES)
        for invalid in (0, -1, MAX_ENTRIES + 1):
            with self.assertRaises(ValueError):
                header(invalid)

    def test_reject_bad_headers_and_records(self):
        good = fixture(2)
        first = next(iter(parse(good).values()))[2]
        for bad in (b"VGP1", b"VGP1\x00", b"VGP2\x00\xff",
                    b"VGP2\x08\x01", b"VGP2\x01",
                    b"VGP1\x02" + first * 2,
                    good[:-1], good + b"x",
                    b"VGP1\x01\x00" + b" " * (32+TILE_BYTES),
                    b"VGP1\x01\x01@" + bytes(32+TILE_BYTES)):
            with self.assertRaises(ValueError):
                parse(bad)

    def test_legacy_known_bytes(self):
        if not LEGACY.is_file():
            self.skipTest("Pinned original local baseline is absent; integration suite pins entry hashes separately")
        data = LEGACY.read_bytes()
        self.assertEqual(hashlib.sha256(data).hexdigest(), "0fb75dc0848aa2991cabaee48dcc036045ce931e503f0b964a637c0d6d4abdb6")
        self.assertEqual(header(len(parse(data))) + b"".join(v[2] for v in parse(data).values()), data)

if __name__ == "__main__":
    unittest.main()
