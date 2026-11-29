"""Generate the tiled linear RGB field used by the sky and aurora SH shaders."""

import argparse
from pathlib import Path

import numpy as np
from PIL import Image


SIZE = 512
SEED = 920563
TAU = 2.0 * np.pi


def periodic_noise(rng, columns, rows, u, v):
    lattice = rng.random((rows, columns))
    iu = np.floor(u * columns).astype(np.int32)
    iv = np.floor(v * rows).astype(np.int32)
    fu = u * columns - iu
    fv = v * rows - iv
    # Quintic interpolation has zero first and second derivatives at cell boundaries.
    fu = fu**3 * (fu * (6.0 * fu - 15.0) + 10.0)
    fv = fv**3 * (fv * (6.0 * fv - 15.0) + 10.0)
    a = lattice[iv % rows, iu % columns]
    b = lattice[iv % rows, (iu + 1) % columns]
    c = lattice[(iv + 1) % rows, iu % columns]
    d = lattice[(iv + 1) % rows, (iu + 1) % columns]
    return (1.0 - fv) * (a + (b - a) * fu) + fv * (c + (d - c) * fu)


def make_field():
    rng = np.random.default_rng(SEED)
    axis = (np.arange(SIZE) + 0.5) / SIZE
    u, v = np.meshgrid(axis, axis)
    curl = periodic_noise(rng, 4, 5, u, v)
    fold = periodic_noise(rng, 7, 5, u, v)
    ripple = periodic_noise(rng, 13, 9, u, v)
    winding = 4.0 * v + u + 1.35 * curl + 0.62 * fold + 0.24 * ripple
    winding += 0.24 * np.sin(TAU * (2.0 * u - v))
    ridge = np.exp(-8.0 * np.sin(np.pi * winding) ** 2)
    swell = periodic_noise(rng, 5, 6, u, v)
    sheet = 0.145 + 0.14 * swell + ridge * (0.57 + 0.22 * ripple)

    flow = 0.70 * periodic_noise(rng, 10, 9, u, v) + 0.30 * periodic_noise(rng, 19, 15, u, v)
    fiber = 0.72 * periodic_noise(rng, 43, 19, u, v) + 0.28 * periodic_noise(rng, 83, 37, u, v)
    return np.rint(np.clip(np.stack((sheet, flow, fiber), axis=-1), 0.0, 1.0) * 255).astype(np.uint8)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    field = make_field()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray(field, mode="RGB").save(args.output)
    for index, label in enumerate(("sheet R", "warp G", "filament B")):
        values = np.percentile(field[:, :, index], (0, 40, 50, 80, 95, 98, 99, 100))
        print(f"{label} byte percentiles (0, 40, 50, 80, 95, 98, 99, 100): {values.tolist()}")


if __name__ == "__main__":
    main()
