"""Author optional VGH1 recess maps. No runtime or VGP1 modification.

Height is the structural lattice used by the existing normal/AO recipes, not
micro-noise. A depth byte of 0 is the chosen nominal surface, 255 is a recess
of one vanilla texel at unit POM amplitude. Fixed reference per recipe; no
normalization to image extrema.
"""
import argparse
import hashlib
import io
import os
import re
import tempfile
from dataclasses import dataclass
from pathlib import Path
from zipfile import ZipFile

import numpy as np
from PIL import Image

from bake_vanilla_pbr import bake, facets
from pbr_masonry import BRICKS
from pbr_masonry_extra import BRICKS as EXTRA_BRICKS, POM_NAMES as EXTRA_POM
from pbr_wood import NAMES as WOOD_NAMES

MAGIC = b"VGH1"
EDGE = 64
DEPTH_BYTES = EDGE * EDGE
OPAQUE_STATIC = 1
NAME_RE = re.compile(r"[a-z0-9_]{1,96}", re.ASCII)

# Nominal planes are fixed prior to reading an image. Include only structural
# opaque masonry and planks in this first candidate, not logs/end-grain,
# mineral surfaces, emissive/animated/cutout sprites or any metal/ice.
REFERENCE = {
    "stone_bricks": .67,
    "cobblestone": .57,
    "bricks": .53,
    "oak_planks": .575,
    **{name: .50 for name in WOOD_NAMES if name.endswith("_planks")},
    **{name: (.405 if name == "mossy_stone_bricks" else .368) for name in BRICKS},
    **{name: (.34 if name in EXTRA_BRICKS else 0.) for name in EXTRA_POM},
    "bamboo_planks": 0.,
    "bamboo_mosaic": 0.,
}
NAMES = tuple(REFERENCE)
OUTPUT = Path(__file__).resolve().parents[1] / "candidate" / "vanilla.height"

@dataclass(frozen=True)
class Record:
    name: str
    fingerprint: bytes
    flags: int
    depth: bytes


def validate_source(name, src):
    if name not in REFERENCE:
        raise ValueError(f"{name}: not an eligible opaque static height recipe")
    if (src.shape != (16, 16, 4) or src.dtype != np.uint8
            or np.any(src[..., 3] != 255)):
        raise ValueError(f"{name}: opaque 16x16 RGBA8 required")


def fingerprint(src):
    # Identical to VGP1 for eligible opaque original textures.
    return hashlib.sha256(src.tobytes(order="C")).digest()


def encode_depth(name, structural):
    h = np.asarray(structural, dtype=np.float64)
    if h.shape != (EDGE, EDGE) or not np.all(np.isfinite(h)):
        raise ValueError(f"{name}: invalid structural field")
    recession = REFERENCE[name] - h
    # Refuse recipes outside the declared amplitude, instead of silently
    # changing their reference/normalization.
    if np.any(recession < -1e-9) or np.any(recession > 1 + 1e-9):
        raise ValueError(f"{name}: exceeds its fixed depth interval")
    return np.rint(np.clip(recession, 0, 1) * 255).astype(np.uint8)


def create_record(name, src):
    validate_source(name, src)
    structural = bake(name, src, return_height=True)
    depth = encode_depth(name, structural)
    return Record(name, fingerprint(src), OPAQUE_STATIC, depth.tobytes(order="C"))


def validate_record(rec):
    if not isinstance(rec.name, str) or NAME_RE.fullmatch(rec.name) is None:
        raise ValueError("invalid material name")
    if rec.name not in REFERENCE:
        raise ValueError("unknown height material")
    if len(rec.fingerprint) != 32:
        raise ValueError("invalid source fingerprint")
    if rec.flags != OPAQUE_STATIC:
        raise ValueError("unsupported height flags")
    if len(rec.depth) != DEPTH_BYTES:
        raise ValueError("invalid depth length")


def encode(records):
    records = list(records)
    if not 0 < len(records) <= len(REFERENCE):
        raise ValueError("invalid height count")
    out = bytearray(MAGIC + bytes([len(records)]))
    seen = set()
    for rec in records:
        validate_record(rec)
        if rec.name in seen:
            raise ValueError("duplicate height material")
        seen.add(rec.name)
        name = rec.name.encode("ascii")
        out.extend(bytes([len(name)]) + name + rec.fingerprint + bytes([rec.flags]) + rec.depth)
    return bytes(out)


def decode(data):
    """Strict format parser; call match() to verify against actual albedo.

    Record payload changes are not detectable without a trusted sidecar digest;
    this format intentionally mirrors VGP1 framing, not a cryptographic envelope.
    """
    src = io.BytesIO(data)
    def take(size):
        value = src.read(size)
        if len(value) != size:
            raise ValueError("truncated height input")
        return value
    if take(4) != MAGIC:
        raise ValueError("invalid VGH1 magic")
    count = take(1)[0]
    if not 0 < count <= len(REFERENCE):
        raise ValueError("invalid height count")
    records = {}
    for _ in range(count):
        try:
            name = take(take(1)[0]).decode("ascii")
        except UnicodeError as exc:
            raise ValueError("invalid material name") from exc
        rec = Record(name, take(32), take(1)[0], take(DEPTH_BYTES))
        validate_record(rec)
        if name in records:
            raise ValueError("duplicate height material")
        records[name] = rec
    if src.read(1):
        raise ValueError("trailing height data")
    return records


def match(records, name, src):
    if name not in records:
        return None
    try:
        validate_source(name, src)
    except ValueError:
        return None
    rec = records[name]
    return rec if rec.fingerprint == fingerprint(src) else None


def bake_client(client, output=OUTPUT):
    output = Path(output)
    with ZipFile(client) as jar:
        records = []
        for name in NAMES:
            raw = jar.read(f"assets/minecraft/textures/block/{name}.png")
            with Image.open(io.BytesIO(raw)) as image:
                pixels = np.asarray(image.convert("RGBA"))
            records.append(create_record(name, pixels))
    data = encode(records)
    assert len(decode(data)) == len(records)
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="wb", prefix=output.name + ".",
                                         suffix=".tmp", dir=output.parent, delete=False) as file:
            temporary = Path(file.name)
            file.write(data)
            file.flush()
            os.fsync(file.fileno())
        os.replace(temporary, output)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("client", type=Path)
    parser.add_argument("--output", type=Path, default=OUTPUT)
    args = parser.parse_args()
    data = bake_client(args.client, args.output)
    print(f"{len(NAMES)} VGH1 maps, {len(data)} bytes, SHA-256 {hashlib.sha256(data).hexdigest()}")


if __name__ == "__main__":
    main()
