"""Check the six-pool 1.20.1 QA run. This does not assess the artistic quality of the images."""
import argparse
from itertools import groupby
import json
from pathlib import Path
import re

import numpy as np
from PIL import Image


def section_costs(client):
    rows = re.findall(r"Fluid timing ns=(\d+) bytes=(\d+) section=(-?\d+,-?\d+,-?\d+) voxels=\w+ allocated=(-?\d+)", client)
    if not rows:
        return None
    uploads = re.findall(r"Fluid upload bytes=(\d+) section=(-?\d+,-?\d+,-?\d+)", client)
    # Include retries in total traffic. Keep the last publication per coordinate separately
    # so two runs with different transient queue lengths can be compared.
    latest = {coord: int(size) for size, coord in uploads}
    allocated = [int(row[3]) for row in rows if int(row[3]) >= 0]
    times = np.array([float(row[0]) * 1e-6 for row in rows])
    return {"compiles": len(rows), "compile_ms_p50_p95_p99": np.percentile(times, [50, 95, 99]).tolist(),
            "allocated_bytes_p50_p95": np.percentile(allocated, [50, 95]).tolist() if allocated else None,
            "published": len(uploads), "published_bytes": sum(int(size) for size, _ in uploads),
            "last_bytes_by_section": latest}



def check_surface(path, industrial, shot="overview"):
    # Same 1600x900 camera, four-block-deep test pools. Use medians away from
    # quartz borders and grazing sky reflections, never exact animated pixels.
    with Image.open(path / (shot + ".png")) as image:
        if image.size != (1600, 900):
            raise ValueError("surface color test requires the fixed 1600x900 fixture")
        rgb = np.asarray(image.convert("RGB"))
    centers = (413, 534, 692, 850, 1008, 1160)
    colors = [np.median(rgb[498:521, x-25:x+25], axis=(0, 1)).astype(int).tolist() for x in centers]
    water, blood, null, liquid, metal, lava = colors
    if water[2] <= water[0] or lava[0] <= lava[1] or blood[0] <= blood[1]:
        raise ValueError(f"water, blood or lava misclassified: {colors}")
    if not (null[0] > 1.3 * null[1] and null[2] > 1.3 * null[1]):
        raise ValueError(f"missing native Liquid Null sprite: {colors}")
    if industrial:
        if max(liquid) > 85 or metal[0] <= 2 * max(metal[1:]) or metal[1] >= lava[1]:
            raise ValueError(f"expected dark oil and redstone distinct from lava: {colors}")
    elif not (liquid[0] > liquid[1] > liquid[2] and liquid[1] > 0.35 * liquid[0]
              and metal[1] > lava[1] + 8):
        raise ValueError(f"expected amber honey and bright alloy distinct from lava: {colors}")
    return colors


def check_reload_images(path):
    # Classify the other five pools as well, so an override applied to all IDs
    # in the family would not pass just because honey changed.
    measurements = []
    for index in range(1, 21):
        if not (path / f"game/reload-{index}.done").is_file():
            raise ValueError(f"missing resource reload acknowledgement {index}")
        colors = check_surface(path, False, f"reload-{index}")
        measurements.append(dict(index=index, enabled=index % 2 == 0, honey=colors[3], pools=colors))
    colors = np.array([m["honey"] for m in measurements])
    centers = np.array([np.median(colors[i::2], axis=0) for i in range(2)])
    distances = np.linalg.norm(colors[:, None, :] - centers, axis=2)
    if (np.linalg.norm(centers[0] - centers[1]) < 20 or
            not np.array_equal(distances.argmin(axis=1), np.arange(len(colors)) % 2)):
        raise ValueError("honey surface did not follow successive resource-pack overrides")
    return measurements


def check(path, industrial=False, surface=False):
    client = (path / "mc.log").read_text(encoding="utf-8", errors="replace")
    renderer = (path / "ue.log").read_text(encoding="utf-8", errors="replace")
    if "both shared mappings ready" not in client or "Rejected invalid Minecraft section" in renderer:
        raise ValueError("missing shared-memory connection or rejected section")
    if not all(f"OKpool{i}" in client for i in range(6)):
        raise ValueError("one or more test pools were not placed")
    expected = {"biomesoplenty:blood": 4, "biomesoplenty:liquid_null": 5,
                "create:honey": 4, "createbigcannons:molten_steel": 0}
    if industrial:
        del expected["create:honey"], expected["createbigcannons:molten_steel"]
        expected.update({"modern_industrialization:crude_oil": 4,
                         "modern_industrialization:molten_redstone": 0})
        for key in list(expected)[-2:]:
            if f"Fluid block proxy {key} active" not in client:
                raise ValueError(f"missing proxy {key}")
    # The dedicated reload probe starts after VGexit and alternates honey's
    # expected bucket. check_reloads verifies each of those generations separately.
    initial = client
    reloads = []
    if (path / "game/reload-1.done").exists():
        initial, marker, _ = client.partition("VGexit")
        if not marker or not (path / "reloads.json").exists():
            raise ValueError("incomplete resource reload run")
        reloads = check_reload_images(path)
    seen = {}
    for key, bucket in expected.items():
        hits = re.findall(r" " + re.escape(key) + r"@(\d+)=(\d+)", initial)
        if not hits or any(int(layer) != bucket or int(count) <= 0 for layer, count in hits):
            raise ValueError(f"unexpected or missing wire mapping for {key}: {hits}")
        seen[key] = {"bucket": bucket, "max_faces_per_record": max(int(pair[1]) for pair in hits)}
    if industrial:
        # The largest half of a 6x14 pool is 6x8 in one section. Every exposed
        # top must have a reverse winding so the submerged camera sees its underside.
        for key in ("modern_industrialization:crude_oil", "modern_industrialization:molten_redstone"):
            if seen[key]["max_faces_per_record"] != 96:
                raise ValueError(f"missing or duplicated faces of {key}")
    media = [int(k) for k, _ in groupby(re.findall(r"SceneLighting [^\n]*?medium=(\d+)", renderer))]
    inside_other = "VGliquid" in client
    expected_media = [0, 1, 0, 1, 0, 2, 0] if inside_other else [0, 1, 0, 2, 0]
    if media != expected_media:
        raise ValueError(f"incorrect camera media sequence {media}")
    shots = ["overview", "pools", "blood", "clear", "oil", "melt", "inside", "exit"]
    if inside_other:
        shots.append("liquid")
    submerged = {}
    for name in shots:
        with Image.open(path / f"{name}.png") as image:
            image.load()
            if not image.convert("RGB").getbbox():
                raise ValueError(f"black image {name}")
            if name in ("blood", "liquid", "inside"):
                pixels = np.array(image.convert("RGB"), dtype=float)
                # MI's invisible collision block used to send a dark missing-sprite
                # suffocation overlay. The camera ID was still reported correctly.
                missing = (pixels[:, :, 1] < 3) & (pixels[:, :, 0] > 10) & (pixels[:, :, 2] > 10)
                if missing.mean() > 0.3:
                    raise ValueError(f"full-screen missing particle overlay in {name}")
                if industrial and name == "liquid" and missing.mean() > 0.003:
                    raise ValueError("Liquid Null visible through the oil basin wall")
                if industrial and name == "inside":
                    # The central submerged wall should have no visible horizon.
                    wall = pixels[390:545, 640:960, 0]
                    if np.percentile(wall, 95) - np.percentile(wall, 5) > 40:
                        raise ValueError("missing or leaking redstone basin wall")
                submerged[name] = pixels.mean(axis=(0, 1)).round(2).tolist()
    if inside_other and (path / "liquid.png").read_bytes() == (path / "inside.png").read_bytes():
        raise ValueError("dielectric and molten camera frames are identical")
    return {"media": media, "faces": seen, "shots": shots, "submerged_rgb": submerged, "reloads": reloads,
            "surface_rgb": check_surface(path, industrial) if surface else None, "sections": section_costs(client)}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path", type=Path)
    parser.add_argument("--industrial", action="store_true")
    parser.add_argument("--surface", action="store_true", help="require bundled profile colors with the reference camera")
    args = parser.parse_args()
    print(json.dumps(check(args.path, args.industrial, args.surface), indent=2))
