"""Offline, independently parsed VGP1 acceptance tests for vanilla 26.3 PBR.

Run: python3 tools/test_pbr_expansion.py [--client PATH] [--library PATH]
Missing local client is a test skip, not validation against actual textures.
No Minecraft texture data is checked in.
"""
import argparse
import hashlib
import importlib
import json
import os
from pathlib import Path
from io import BytesIO
import re
import subprocess
import sys
import tempfile
import unittest
from zipfile import ZipFile

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools" / "bake_vanilla_pbr.py"
LIBRARY = ROOT / "fabric-bridge/src/main/resources/assets/minecraft_ue_bridge/vanilla.pbr"
CLIENT = ROOT / "input/client-26.3.jar"
OFFICIAL_SHA1 = "e877b6a07acd633fb3bb475002175cec036e7b87"
TILE_BYTES = 64 * 64 * 6
MIN_COUNT = 150
REQUIRE_CLIENT = os.environ.get("VOXGLINT_REQUIRE_CLIENT") == "1"

# Hash each complete legacy entry (length, ASCII name, RGBA fingerprint,
# and 64x64 map), pinned independently of the expanded baker.
LEGACY = {
    "stone": "883ea0099a9e11862e7139c492f42b8526e59cd535253fe42b9c3d2e5fdef676",
    "cobblestone": "0416cda0e46f1c9c2a1d6db0fc19eb1611c8797393fd4aba307ef5e904ac751a",
    "deepslate": "15498fc435fb9f716ee3f2db08ea27de01dea163100a5ec778faabd45ede1ccf",
    "deepslate_top": "cadd0b67d17a82920bff3bcf197806bdc5e5a37e1956821d22a1a460d72aea4c",
    "stone_bricks": "28482de856773a7684b67a86b3aa7b028ed7eaeff9a7ee43cff1292cf274616c",
    "dirt": "a5b30409a9c9ca48466560cba320bd21ace00a36153b86010efd144a004b5851",
    "grass_block_top": "ed61468a027fbabc4ab266e00f4d158c13d99422da5b3f499584961db2f659d6",
    "grass_block_side": "908124d23b93f3d1043aae333ee8ac31f51be077b4ada865d5c78613b440b9e0",
    "grass_block_side_overlay": "06197c360077470643d2bb88a09c34554d4fa4c68e8c60745809351e0ae33a55",
    "sand": "eeffae324f97d4f79f24be15288cd8c75d88d3f0dac0e45ecfb9666fa686a6fc",
    "oak_log": "832344b024ac02227fd23fe888334a934f549cbee2a0c42e98c629589ee33541",
    "oak_log_top": "284d74de403fb553bcdc4ac0ce827e7e4ee8df2bfee91e8bb59cb50469923e7a",
    "oak_planks": "c2626a237d02ea9c77293351c87948fbc7059474bbc030f873d5cad73108f207",
    "oak_leaves": "f56185fb668026f8c1b57b4348c6d7cad8517322af946c371de90f8138bcccdc",
    "bricks": "5dd04a78011b01dcc629acf81e22eb84641d23a06b91ff142fa845d6d5d10b6a",
    "white_concrete": "6527cbe25b08e85bb07697fc5986b0bd2ab7cd8bf6d605198ce79c277652f57e",
    "iron_block": "2d69fbd47db83672847bb86c8c40e18bcdb73aabc9662de356bb7b7be9aeda29",
    "gold_block": "084eb201a0b3d4b9dbac2303771acf422408ebdf1d0e053a09463cbfb0e47cbd",
    "oxidized_copper": "7ab4c8976e475fa6815eeafe0f574d760f1a086ce477a12ac3051b7fcef5e625",
    "diamond_ore": "a04b66adcfbb593e0f1830862dc8e77f5e07f763363a9ebf9a62a041a35d63ee",
    "obsidian": "6bc9c608f64bdb298eb3cb4ec2556f83f036d591602a5c4a3cf57797a269ca1e",
    "ice": "d9acfd93f3f8d98419e8232a654d56f97de859895d87457070d64ff118aadf57",
    "glowstone": "49808df043c9450ab8f93dc67a2d8d39c55676331ff9a36dd5f9c73c4acf7b87",
    "magma": "1676570ec7432e385b6d5eb5b43ba53d62205a38f5cc36500d086af785f123d2",
}


def parse_library(data):
    """Strict independent reader, with exact byte accounting and duplicate checks."""
    if len(data) >= 5 and data[:4] == b"VGP1":
        count, offset = data[4], 5
    elif len(data) >= 6 and data[:4] == b"VGP2":
        count, offset = int.from_bytes(data[4:6], "big"), 6
        if not 256 <= count <= 2048:
            raise ValueError("noncanonical or excessive VGP2 count")
    else:
        raise ValueError("invalid or truncated library header")
    if count < 1:
        raise ValueError("empty library")
    records = {}
    for _ in range(count):
        start = offset
        if offset >= len(data):
            raise ValueError("truncated material name length")
        n = data[offset]
        offset += 1
        end = offset + n + 32 + TILE_BYTES
        if n == 0 or end > len(data):
            raise ValueError("empty name or truncated entry")
        name = data[offset:offset+n].decode("ascii")
        if not re.fullmatch(r"[a-z0-9_]+", name) or name in records:
            raise ValueError(f"bad or duplicate material name: {name}")
        fingerprint = data[offset+n:offset+n+32]
        rgba_maps = data[offset+n+32:end]
        records[name] = (fingerprint, rgba_maps, data[start:end])
        offset = end
    if offset != len(data):
        raise ValueError(f"unexpected trailing data: {len(data)-offset} bytes")
    return records


def expected_names():
    # Names are declared in each family module; compare that independent union
    # with the baked candidate so a dispatch omission cannot silently pass.
    baker = importlib.import_module("bake_vanilla_pbr")
    declared = list(baker.NAMES)
    if len(set(declared)) != len(declared):
        raise ValueError("duplicate names in baker.NAMES")
    expected = set(LEGACY)
    # Runtime manifest has explicit family modules. Special candidates are
    # separate and must not silently enter the production asset.
    special = {"pbr_cutout", "pbr_emissive", "pbr_foliage", "pbr_stateful",
               "pbr_optical", "pbr_animation", "pbr_special_optical_more",
               "pbr_dynamic_more", "pbr_special_machine", "pbr_dynamic_wood",
               "pbr_animation_more", "pbr_animation_final", "pbr_special_final", "pbr_native_final", "pbr_potent_sulfur"}
    for path in sorted(TOOL.parent.glob("pbr_*.py")):
        if path.stem in special:
            module = importlib.import_module(path.stem)
            if set(getattr(module,"NAMES", ())) & set(declared):
                raise ValueError(f"offline special family leaked into runtime: {path.name}")
            continue
        module = importlib.import_module(path.stem)
        names = getattr(module, "NAMES", ())
        names = list(names)
        if len(set(names)) != len(names):
            raise ValueError(f"duplicate within {path.name}")
        overlap = expected.intersection(names)
        if overlap:
            raise ValueError(f"duplicate family names in {path.name}: {sorted(overlap)}")
        expected.update(names)
    return expected, set(declared)


def file_digest(path, algorithm):
    digest = hashlib.new(algorithm)
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def baseline_226():
    return json.loads((TOOL.parent / "pbr226_record_hashes.json").read_text())


def baseline_402():
    return json.loads((TOOL.parent / "pbr402_record_hashes.json").read_text())


class ExpandedLibrary(unittest.TestCase):
    def load_candidate(self):
        if not LIBRARY.is_file():
            if REQUIRE_CLIENT:
                self.fail(f"Required generated PBR candidate absent: {LIBRARY}")
            self.skipTest(f"BLOCKED: no generated PBR candidate at {LIBRARY}")
        return parse_library(LIBRARY.read_bytes())

    def require_client(self):
        if not CLIENT.is_file():
            if REQUIRE_CLIENT:
                self.fail(f"Required official 26.3 client jar absent: {CLIENT}")
            self.skipTest(f"BLOCKED: official Minecraft 26.3 client jar absent: {CLIENT}")
        self.assertEqual(file_digest(CLIENT, "sha1"), OFFICIAL_SHA1, "client jar is not official pinned 26.3")
        return CLIENT

    def test_parser_rejects_corruption(self):
        name = b"stone"
        record = bytes([len(name)]) + name + bytes(32 + TILE_BYTES)
        self.assertEqual(set(parse_library(b"VGP1\x01" + record)), {"stone"})
        for bad in (
            b"VGP1",
            b"VGP2\x01" + record,
            b"VGP2\x00\xff" + record,
            b"VGP2\x08\x01" + record,
            b"VGP1\x02" + record * 2,
            b"VGP1\x01" + record[:-1],
            b"VGP1\x01" + record + b"x",
        ):
            with self.subTest(prefix=bad[:5], size=len(bad)), self.assertRaises(ValueError):
                parse_library(bad)

    def test_library_inventory_and_legacy_identity(self):
        records = self.load_candidate()
        expected, declared = expected_names()
        self.assertGreaterEqual(len(records), MIN_COUNT)
        self.assertLessEqual(len(records), 2048)
        self.assertEqual(declared, expected, "Baker manifest omits or adds family entries")
        self.assertEqual(set(records), expected, "Candidate inventory differs from family declarations")
        gallery = ROOT / "fabric-bridge/src/atlasContract/java/dev/minecraftue/bridge/MaterialGallery.java"
        manifest = gallery.read_text().split("static final String[] NAMES = ", 1)[1].split(".trim()", 1)[0]
        names = "".join(re.findall(r'"([^"]*)"', manifest)).split()
        self.assertEqual(names, list(records), "Java gallery inventory/order differs")
        self.assertGreaterEqual(len(records) - len(LEGACY), MIN_COUNT - len(LEGACY))
        for name, expected_hash in LEGACY.items():
            self.assertEqual(hashlib.sha256(records[name][2]).hexdigest(), expected_hash, name)
        previous = json.loads((TOOL.parent / "pbr226_record_hashes.json").read_text())
        self.assertEqual(len(previous), 226)
        for name, expected_hash in previous.items():
            self.assertEqual(hashlib.sha256(records[name][2]).hexdigest(), expected_hash,
                             f"226 baseline changed: {name}")
        previous402 = baseline_402()
        self.assertEqual(len(previous402), 402)
        for name, expected_hash in previous402.items():
            self.assertEqual(hashlib.sha256(records[name][2]).hexdigest(), expected_hash,
                             f"402 baseline changed: {name}")
        print(f"PBR inventory: {len(records)} distinct texture entries, {len(LEGACY)} legacy byte-identical")

    def test_material_channel_limits(self):
        records = self.load_candidate()
        for name, (_, maps, _) in records.items():
            with self.subTest(name=name):
                a = np.frombuffer(maps, dtype=np.uint8).reshape(64, 64, 6)
                xy = a[..., :2].astype(np.float64) / 127.5 - 1
                # Maximum outward radial rounding is sqrt(2)/255.
                self.assertLessEqual(float(np.max(np.linalg.norm(xy, axis=2))), 1 + np.sqrt(2)/255 + 1e-12)
                span = np.ptp(a[..., :2].reshape(-1, 2), axis=0)
                # Uniform fired clay is intentionally almost flat, but even
                # that profile retains a slight normal texture (1+ code steps).
                min_span = 1 if name == "terracotta" or name.endswith("_terracotta") else 5
                self.assertGreaterEqual(int(np.max(span)), min_span, "collapsed or constant normal field")
                self.assertGreaterEqual(int(a[..., 3].min()), 2, "linear roughness below .08 squared floor")
                self.assertGreaterEqual(int(a[..., 5].min()), 132, "AO below .52 floor")
                if re.search(r"(?:_planks|_log(?:_top)?|_stem(?:_top)?|_wood|_leaves)$", name) or (
                    name.endswith("_ore") and not re.search(r"(?:iron|gold|copper)", name)
                ):
                    self.assertTrue(np.all(a[..., 4] == 0), "dielectric material encoded as metal")
                if name in {"iron_block", "gold_block"}:
                    self.assertTrue(np.all(a[..., 4] == 255), "pure legacy metal not preserved")

    def test_actual_client_dimensions_and_fingerprints(self):
        client = self.require_client()
        records = self.load_candidate()
        with ZipFile(client) as jar:
            paths = set(jar.namelist())
            for name, (fingerprint, _, _) in records.items():
                with self.subTest(name=name):
                    path = f"assets/minecraft/textures/block/{name}.png"
                    with Image.open(BytesIO(jar.read(path))) as image:
                        self.assertEqual(image.size, (16, 48 if name == "magma" else 16))
                        if name not in LEGACY:
                            if path + ".mcmeta" in paths:
                                self.assertNotIn("animation", json.loads(jar.read(path + ".mcmeta")),
                                                 "expanded static entry has animation metadata")
                        rgba = np.array(image.convert("RGBA"), dtype=np.uint8)
                    if name not in baseline_226():
                        self.assertTrue(np.all(rgba[..., 3] == 255), "new entry must be fully opaque")
                    rgba[rgba[..., 3] == 0] = 0
                    self.assertEqual(hashlib.sha256(rgba.tobytes()).digest(), fingerprint)

    def test_rebake_deterministic_and_candidate_exact(self):
        client = self.require_client()
        self.load_candidate()
        with tempfile.TemporaryDirectory() as directory:
            paths = [Path(directory) / (str(i) + ".pbr") for i in range(2)]
            for i, path in enumerate(paths):
                subprocess.run(
                    [sys.executable, str(TOOL), str(client), "--output", str(path)],
                    check=True, cwd=ROOT,
                    env={**os.environ, "PYTHONHASHSEED": str(i+1)},
                    timeout=300,
                )
            self.assertEqual(paths[0].read_bytes(), paths[1].read_bytes(), "rebakes differ")
            self.assertEqual(paths[0].read_bytes(), LIBRARY.read_bytes(), "candidate differs from reproducible bake")
            print("PBR candidate SHA256:", file_digest(paths[0], "sha256"))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(add_help=False)
    cli.add_argument("--client", type=Path, default=Path(os.environ.get("VOXGLINT_CLIENT", CLIENT)))
    cli.add_argument("--require-client", action="store_true", default=REQUIRE_CLIENT)
    cli.add_argument("--library", type=Path, default=Path(os.environ.get("VOXGLINT_PBR_LIBRARY", LIBRARY)))
    args, unittest_args = cli.parse_known_args()
    CLIENT, LIBRARY = args.client.resolve(), args.library.resolve()
    REQUIRE_CLIENT = args.require_client
    unittest.main(argv=[sys.argv[0], *unittest_args], verbosity=2)
