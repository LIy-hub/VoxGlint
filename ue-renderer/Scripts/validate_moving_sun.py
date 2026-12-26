"""Check CSM edge stability in a fixed-exposure High D3D12 replay (Windows, Pillow, NumPy)."""

import argparse
from collections import defaultdict
import json
import math
from pathlib import Path

import numpy as np

from bench_sky_lake import box_quads, build_atlases, encode_lights, encode_section
from validate_terrain_shimmer import capture_scene
from validate_v30_gameplay import first_person_geometry, pose, read_image


# Away from the world origin the rotating light-space texel grid sweeps across
# stationary silhouettes. Probe both sides of a window and two camera heights.
X, Z = -96, -262
STILL, COUNT, FPS = 18, 115, 30
SHOTS = [
    ((0, 5.6, 0), {"wall_high": (390, 40, 490, 195)}),
    # The player shadow intersects the middle of the right edge of the sun patch.
    ((-0.25, 2.2, -6.5), {"window_left": (310, 207, 456, 334), "window_right": (452, 176, 590, 195)}),
    ((0, 2.4, 1.5), {"wall_near": (296, 54, 501, 199), "player": (556, 252, 781, 288)}),
]


def scene():
    sections = defaultdict(lambda: [bytearray() for _ in range(6)])

    def block(x, y, z, tile=3, height=1, faces="UDNSWE"):
        x, y, z = X + x, 65 + y, Z + z
        i, j, k = x % 16, y % 16, z % 16
        sections[x // 16, y // 16, z // 16][0].extend(
            box_quads(i, j, k, i + 1, j + height, k + 1, tile, tile, faces=faces))

    for x in range(-15, 16):
        for z in range(-15, 16):
            block(x, -1, z, tile=0, faces="U")
    for z in range(9):
        for y in range(4):
            block(6, y, z)
    for z in range(-9, -3):
        for y in range(4):
            if (z, y) != (-7, 2):
                block(2, y, z)
    for x in (-1, 0):
        block(x, 0, -7, tile=10, height=0.56)
    for key, buckets in sections.items():
        yield encode_section(*key, buckets, 30) + encode_lights(1, *key, ())
    # A hidden local-player mesh casts into the same scene as the terrain.
    yield first_person_geometry(2, ((0, 0, -0.27), (0, 0, 0.27), (0, 1.8, 0.27), (0, 1.8, -0.27)),
                                (-127, 0, 0))


def trajectory():
    frame = 0
    for (x, y, z), _ in SHOTS:
        for i in range(-55, COUNT):
            angle = math.radians(-54 + max(0, i - STILL) * 0.24 / FPS)
            yield (f"{frame},{frame/FPS:.9f},{X+x},{65+y},{Z+z},0,89.99,70,0,"
                   f"{math.sin(angle)},{math.cos(angle)},0,0,0,2200,8000,9500,1,1,1,{int(i>=0)}\n")
            frame += int(i >= 0)


def edge(image, region):
    x0, y0, x1, y1 = region
    line = image[y0:y1, x0:x1, 1].mean(axis=0)
    if line[0] > line[-1]:
        line = -line
    # Use plateaus at either end to avoid mistaking grass texture for the edge.
    dark, lit = line[:6].mean(), line[-6:].mean()
    half = (lit + dark) / 2
    if lit - dark < 55 or not line[0] < half < line[-1]:
        raise ValueError(f"Missing or weak shadow edge at {region}")
    i = np.flatnonzero(line > half)[0]
    return float(x0 + i - 1 + (half - line[i-1]) / (line[i] - line[i-1]))


def measure(output):
    if (output / "DONE.txt").read_text(encoding="utf-8-sig").strip() != "OK" or (output / "INVALID.txt").exists():
        raise ValueError("Incomplete shot sequence")
    results = {}
    for shot, (_, regions) in enumerate(SHOTS):
        positions = defaultdict(list)
        for i in range(COUNT):
            image = read_image(output / "clean" / f"frame_{shot*COUNT+i:05d}.png")
            for name, region in regions.items():
                positions[name].append(edge(image, region))
        for name, track in positions.items():
            sweep = np.array(track[STILL:])
            t = np.arange(len(sweep))
            trend = np.polyval(np.polyfit(t, sweep, 1), t)
            results[name] = dict(still_range=float(np.ptp(track[:STILL])), max_step=float(abs(np.diff(sweep)).max()),
                                 rms_error=float(np.std(sweep - trend)), travel=float(trend[-1] - trend[0]))
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--project", type=Path, default=Path(__file__).resolve().parents[1])
    parser.set_defaults(preset="High")
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True)
    camera = pose((X, 70.6, Z), (0., -1., 0.01), local=True)
    capture_scene(args, output, build_atlases(), scene(), camera, "".join(trajectory()), 90, FPS)
    settings = (output / "minecraftue-quality.txt.effective").read_text(encoding="utf-8-sig").split()
    if not {"r.Shadow.Virtual.Enable=0", "DirectionalRayShadows=0", "SunShadowSmooth=1"} <= set(settings):
        raise RuntimeError("Expected continuous CSM shadows")
    results = measure(output)
    print(json.dumps(results, indent=2))
    (output / "results.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    for name, stats in results.items():
        if stats["still_range"] > 0.5 or stats["max_step"] > 2 or stats["rms_error"] > 0.8:
            raise RuntimeError(f"Unstable shadow on {name}")
    if results["wall_near"]["travel"] > -15 or results["window_left"]["travel"] > -6:
        raise RuntimeError("Shadow stopped following the sun")


if __name__ == "__main__":
    main()
