"""Offline material data bake (numpy + scipy). No runtime Python dependencies.

R plate thickness, G hairline openings, B rock relief, A smooth convection.
All domains are periodic before distortion so the GPU can use hardware wrap and mips.
"""
from pathlib import Path
import struct

import numpy as np
from scipy.ndimage import map_coordinates
from scipy.spatial import cKDTree


def bake(size=1024):
    rng = np.random.default_rng(531807)
    y, x = (np.indices((size, size)) + 0.5) / size

    def noise(cells):
        grid = rng.standard_normal((cells, cells))
        return map_coordinates(grid, (y*cells, x*cells), mode="grid-wrap", order=3)

    def warp():
        return sum(weight * noise(n) for n, weight in
                   [(5, .021), (12, .008), (24, .0035), (53, .0017), (113, .0008), (256, .0004)])

    # Jittered seeds keep the large plates intact. Unrestricted seeds yield broken shards.
    domain = np.stack(((x + warp()) % 1, (y + warp()) % 1), axis=-1)

    def edge(n, jitter):
        seeds = (np.indices((n, n)).reshape(2, -1).T + rng.random((n*n, 2))*jitter) / n
        d, _ = cKDTree(seeds % 1, boxsize=1).query(domain, k=2)
        return (d[:, :, 1] - d[:, :, 0]) * n

    rift = edge(10, .95)
    shards = edge(27, 2.5)
    pores = noise(138)*.54 + noise(295)*.31 + noise(490)*.18
    rough = noise(38)*.42 + noise(74)*.3 + pores*.56
    thickness = 1 - np.exp(-2.85*rift)
    thickness += noise(6)*.09 + rough*.057 - .055*np.exp(-24*shards)
    openings = np.exp(-18*shards) * np.clip(.57 + noise(11)*.45 + rough*.15, 0, 1)
    ridges = np.sin(47*rift + rough*2.1) * np.exp(-4*rift)
    relief = .5 + rough*.24 + ridges*.14 - .25*openings
    circulation = .5 + .19*noise(6) + .065*noise(13) + .022*noise(25)
    bgra = np.stack([relief, openings, thickness, circulation], axis=-1)
    return np.rint(255*np.clip(bgra, 0, 1)).astype('uint8')


if __name__ == "__main__":
    pixels = bake()
    path = Path(__file__).resolve().parents[1] / "Saved" / "T_McLavaField.tga"
    path.parent.mkdir(exist_ok=True)
    with path.open("wb") as output:
        output.write(struct.pack("<BBB9xHHBB", 0, 0, 2, *pixels.shape[:2], 32, 0x28))
        output.write(pixels.tobytes())
    print(path)
