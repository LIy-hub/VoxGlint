"""Prepare the linear EXR from NASA SVS Deep Star Maps 2020 (https://svs.gsfc.nasa.gov/4851/).

Requires NumPy and OpenEXR >= 3.3. Set MCUE_NIGHT_GALAXY_EXR to the output
when rebuilding the Unreal sky material with create_mc_materials.py.
"""

import argparse
from pathlib import Path

import numpy as np
import OpenEXR


REC709 = (0.640, 0.330, 0.300, 0.600, 0.150, 0.060, 0.3127, 0.3290)
LUMINANCE = np.array((0.2126, 0.7152, 0.0722), dtype=np.float32)
BRADFORD = np.array(((0.8951, 0.2664, -0.1614),
                     (-0.7502, 1.7135, 0.0367),
                     (0.0389, -0.0685, 1.0296)))


def rgb_to_xyz(chromaticities):
    xy = np.asarray(chromaticities, dtype=np.float64).reshape(4, 2)
    xyz = np.column_stack((xy, 1.0 - xy.sum(axis=1)))
    primaries = xyz[:3].T
    white = xyz[3] / xyz[3, 1]
    return primaries * np.linalg.solve(primaries, white), white


def linear_rec709(rgb, source_chromaticities):
    if not np.allclose(source_chromaticities, REC709, rtol=0.0, atol=1e-6):
        source, source_white = rgb_to_xyz(source_chromaticities)
        target, target_white = rgb_to_xyz(REC709)
        adaptation = np.linalg.solve(BRADFORD, BRADFORD * (
            (BRADFORD @ target_white) / (BRADFORD @ source_white))[:, None])
        transform = np.linalg.solve(target, adaptation @ source).astype(np.float32)
        rgb = rgb @ transform.T
    return np.maximum(rgb, 0.0, out=rgb)


def limit_isolated_peaks(rgb):
    """Apply a luminance shoulder to unsupported peaks, preserving RGB ratios."""
    luminance = rgb @ LUMINANCE
    height = len(luminance)
    adjusted = 0
    for start in range(0, height, 128):
        stop = min(start + 128, height)
        rows = np.arange(start, stop)
        center = luminance[start:stop]
        above = luminance[np.maximum(rows - 1, 0)]
        below = luminance[np.minimum(rows + 1, height - 1)]
        # Treat longitude as periodic and clamp latitude, excluding the centre pixel.
        neighbors = np.maximum(above, below)
        if start == 0:
            neighbors[0] = below[0]
        if stop == height:
            neighbors[-1] = above[-1]
        support = np.maximum(neighbors, np.roll(np.maximum(neighbors, center), 1, axis=1))
        np.maximum(support, np.roll(np.maximum(neighbors, center), -1, axis=1), out=support)
        knee = np.maximum(0.11, 4.0 * support)
        excess = np.maximum(center - knee, 0.0)
        adjusted += np.count_nonzero(excess)
        shoulder = np.minimum(center, knee) + excess / (1.0 + excess / knee)
        rgb[start:stop] *= (shoulder / np.maximum(center, 1e-20))[..., None]
    return adjusted


def editor_source_half(rgb):
    """Keep the 8K HDR panorama within the editor asset size budget."""
    source = rgb.astype(np.float16)
    if source.shape[1] != 8192:
        return source

    # Favor green for luminance, retain extra precision in bright star cores,
    # and leave subnormal values intact to preserve the darkest source detail.
    background_discarded_bits = np.array((8, 7, 9), dtype=np.uint32)
    for start in range(0, len(source), 128):
        block = source[start:start + 128]
        bright = (block.astype(np.float32) @ LUMINANCE) >= 0.05
        discarded = np.where(bright[..., None], np.uint32(5), background_discarded_bits)
        step = np.uint32(1) << discarded
        bits = block.view(np.uint16)
        code = bits.astype(np.uint32)
        # Round to nearest, with ties to even, without overflowing to infinity.
        rounded = ((code + (step - 1) // 2 + ((code >> discarded) & 1)) >> discarded) << discarded
        last_finite = (np.uint32(0x7BFF) >> discarded) << discarded
        np.copyto(bits, np.minimum(rounded, last_finite).astype(np.uint16), where=code >= 0x0400)
    return source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="NASA SVS starmap_2020_8k.exr or starmap_2020_4k.exr")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    if args.source.resolve() == args.output.resolve():
        parser.error("source and output must be different files")

    with OpenEXR.File(str(args.source)) as source:
        header = source.header()
        pixels = source.channels().get("RGB") or source.channels().get("RGBA")
        if len(source.parts) != 1 or pixels is None:
            raise ValueError("Expected a single-part RGB sky panorama")
        height, width, _ = pixels.pixels.shape
        if width not in (4096, 8192) or width != height * 2:
            raise ValueError(f"Expected a 4K or 8K 2:1 panorama, got {width}x{height}")
        if not np.array_equal(header["displayWindow"], header["dataWindow"]):
            raise ValueError("Expected a full panorama without an EXR crop window")
        rgb = pixels.pixels[..., :3].astype(np.float32)
    del pixels

    np.nan_to_num(rgb, copy=False, nan=0.0, posinf=0.0, neginf=0.0)
    half_max = np.finfo(np.float16).max
    np.clip(rgb, -half_max, half_max, out=rgb)
    # Interpret the untagged NASA EXRs with the standard linear Rec.709 primaries.
    rgb = linear_rec709(rgb, header.get("chromaticities", REC709))
    adjusted = limit_isolated_peaks(rgb)
    np.minimum(rgb, half_max, out=rgb)
    output_header = {"compression": OpenEXR.ZIP_COMPRESSION, "chromaticities": REC709}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with OpenEXR.File(output_header, {"RGB": editor_source_half(rgb)}) as output:
        output.write(str(args.output))
    print(f"Wrote {args.output} ({width}x{height}, linear Rec.709 half RGB, {adjusted:,} isolated peaks softened)")


if __name__ == "__main__":
    main()
