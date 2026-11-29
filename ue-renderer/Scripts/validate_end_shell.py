"""Validate the rasterized End shell and live terrain seam through the bridge.

    python ue-renderer/Scripts/validate_end_shell.py --client-jar PATH

The fixture streams ordinary flat Minecraft sections. The production renderer supplies the
distant architecture, disk and stars. Each run saves its images, logs and measurements.
"""

import argparse
import os
from datetime import datetime
from io import BytesIO
import json
import math
from pathlib import Path
import re
import struct
from zipfile import ZipFile

import numpy as np
from PIL import Image

from bench_sky_lake import TILE_SAND, build_atlases, encode_section
from bridge_v27_replay import frame, frames
from validate_end_black_hole import (
    PROJECT, SCENE, SETTINGS, camera_axes, environment, path_tracing, screenshot, send_camera, settle,
)
from validate_end_black_hole import run as run_viewer
from validate_water_v26 import Fixture


def view(name, eye, yaw, pitch, fov, roll=0):
    yaw, pitch, roll = map(math.radians, (yaw, pitch, roll))
    direction = (-math.sin(yaw) * math.cos(pitch), math.sin(pitch), math.cos(yaw) * math.cos(pitch))
    right = (-math.cos(yaw), 0, -math.sin(yaw))
    up = (math.sin(yaw) * math.sin(pitch), math.cos(pitch), -math.cos(yaw) * math.sin(pitch))
    up = tuple(u * math.cos(roll) - r * math.sin(roll) for u, r in zip(up, right))
    return name, eye, direction, up, fov


WORLD_SEED = 20260415
EDGE = (0, 74, 0)
PANORAMA = view("01-panorama", EDGE, 55, 56, 90)
OVERHEAD = view("03-overhead", EDGE, 55, 20, 74)
ZENITH = view("zenith", EDGE, 55, 90, 44)
# Real seed-generated outer End island for seed 20260415 (r=1102 blocks) verifying 0-deg tangent bowl transition.
OUTER = (-1064.5, 72.0, 264.5)
BOUNDARY = view("02-live-boundary", OUTER, 76, 4, 65)
MASK_CONTROL = view("mask-control", EDGE, 76, 18, 42)
# The streamed outer island projects below the optical center in MASK_CONTROL.
MASK_ROI = (0.28, 0.52, 0.72, 0.82)
GRAPHICS = SETTINGS + "hardwareLighting=1\n"


def cached_client_jar():
    fabric = PROJECT.parent / "fabric-bridge"
    properties = (fabric / "gradle.properties").read_text(encoding="utf-8")
    version = re.search(r"(?m)^minecraft_version\s*=\s*(\S+)", properties)[1]
    cache = fabric / ".gradle/loom-cache/minecraftMaven/net/minecraft"
    return next(cache.glob(f"minecraft-merged-*/{version}/*-{version}.jar"), None)


def atlas_payload(client_jar):
    end_stone = None
    if client_jar:
        with ZipFile(client_jar) as jar:
            end_stone = Image.open(BytesIO(jar.read("assets/minecraft/textures/block/end_stone.png"))).convert("RGBA")
    for kind, body in frames(build_atlases()):
        if kind == 6 and end_stone:
            atlas = Image.frombytes("RGBA", (128, 128), body[12:], "raw", "BGRA")
            atlas.paste(end_stone.resize((32, 32), Image.Resampling.NEAREST), (32, 64))
            body = body[:12] + atlas.tobytes("raw", "BGRA")
        yield frame(kind, body)


def sections(world):
    return b"".join(encode_section(*key, buckets) for key, (buckets, _, _) in sorted(world.sections.items()))


def emit_terraces(world, heights):
    for (x, z), top in heights.items():
        world.box(x, top, z, "U", TILE_SAND)
        for dx, dz, face in ((-1, 0, "W"), (1, 0, "E"), (0, -1, "N"), (0, 1, "S")):
            neighbor = heights.get((x + dx, z + dz), top - 3)
            for y in range(neighbor + 1, top + 1):
                world.box(x, y, z, face, TILE_SAND)


def main_island(client_jar, *, empty_sky=False):
    world = Fixture()
    heights = {}
    if empty_sky:
        # Keep the bridge's scene-ready gate, with the one live section out of view.
        heights[-12000, 8000] = 60
    else:
        for x in range(-105, 106):
            for z in range(-86, 93):
                radius = (x / 103)**2 + ((z - 3) / 85)**2
                if radius < 1 + 0.04 * math.sin(x * 0.39 + z * 0.15):
                    heights[x, z] = 66 + int(3 * (1 - radius))
    emit_terraces(world, heights)
    video = frame(16, struct.pack(">BHBBB", 4, 0, 0, 2, 4))
    world_msg = frame(11, struct.pack(">IiiBq", SCENE, 0, 256, 1, WORLD_SEED))
    return (world_msg + video + b"".join(atlas_payload(client_jar))
            + environment(2) + sections(world) + frame(15, struct.pack(">I", SCENE)))


def outer_columns():
    world = Fixture()
    cx, _, cz = OUTER
    heights = {}
    for x in range(-70, 98):
        for z in range(-65, 80):
            radius = ((x - 12) / 83)**2 + ((z - 7) / 68)**2
            if radius < 1.0 + 0.065 * math.sin(z * 0.11 + x * 0.05):
                heights[int(cx) + x, int(cz) + z] = 64 + math.floor((1 - radius) * 4 + math.sin(z * 0.13) * 0.6)
    emit_terraces(world, heights)
    columns = sorted({(x, z) for x, _, z in world.sections})
    return sections(world), frame(3, b"".join(struct.pack(">ii", *column) for column in columns))


def pixels(path, size=None):
    with Image.open(path) as im:
        im = im.convert("RGB")
        if size:
            im = im.resize(size, Image.Resampling.BOX)
        return np.asarray(im, dtype=np.float32)


def delta(first, second, *, region=None):
    diff = abs(pixels(first) - pixels(second))
    if region:
        height, width = diff.shape[:2]
        left, top, right, bottom = region
        diff = diff[int(top * height):int(bottom * height), int(left * width):int(right * width)]
    return {"mean_rgb": round(float(diff.mean()), 3), "changed_fraction": round(float((diff.max(2) > 20).mean()), 5)}


def photo_agreement(realtime, photo):
    # Block averages discard differences in antialiasing, bloom and Monte Carlo noise.
    a, b = (pixels(p, (96, 54)) for p in (realtime, photo))
    y1, y2 = (p @ [0.2126, 0.7152, 0.0722] for p in (a, b))
    top, bottom = np.array_split(np.arange(a.shape[0]), 2)
    return {name: round(float(np.corrcoef(y1[roi, :].flatten(), y2[roi, :].flatten())[0, 1]), 4)
            for name, roi in (("shell_luma_correlation", bottom), ("disk_luma_correlation", top))}


def composition(panorama, sky, probe):
    main, control = pixels(panorama), pixels(sky)
    h, w, _ = main.shape
    diagnostic = pixels(probe)
    red, green, blue = diagnostic.transpose(2, 0, 1)
    shell = (green > red + 42) & (green > blue + 42)
    forward, up = map(np.asarray, camera_axes(PANORAMA))
    right = np.cross(forward, up)
    half_fov = math.tan(math.radians(PANORAMA[-1] * 0.5))
    x = (2.0 * (np.arange(w) + 0.5) / w - 1.0) * half_fov * w / h
    y = (1.0 - 2.0 * (np.arange(h) + 0.5) / h) * half_fov
    rays = forward + x[None, :, None] * right + y[:, None, None] * up
    # From the bottom pole the rim is seen at half of the cap's polar angle.
    # The extra degrees allow for camera height, island thickness and weak lensing.
    rim_elevation = 0.5 * math.acos(1.0 - 2.0 * 0.4) + math.radians(4.0)
    upper_sky = rays[:, :, 1] / np.linalg.norm(rays, axis=2) > math.sin(rim_elevation)
    lit_stone = shell & (main[:, :, 0] > 90) & (main[:, :, 0] > 1.20 * main[:, :, 2])
    if not lit_stone.any():
        raise RuntimeError("No illuminated seed End islands on the bowl")
    disk = upper_sky & (main[:, :, 0] > 180) & (main[:, :, 1] > 60)
    if not disk.any():
        raise RuntimeError("No hot accretion disk overhead in the bowl center")
    yy, xx = np.nonzero(disk)
    open_sky = upper_sky & ~shell
    sky_diff = float(abs(main[open_sky] - control[open_sky]).mean()) if open_sky.any() else 0.0
    return {
        "shell_coverage": round(float(shell.mean()), 4),
        "shell_above_rim_pixels": int((shell & upper_sky).sum()),
        "warm_terrain_median_rgb": np.median(main[lit_stone], axis=0).astype(int).tolist(),
        "bright_disk_centroid_uv": [round(float(xx.mean()) / w, 4), round(float(yy.mean()) / h, 4)],
        "overhead_sky_mean_rgb_difference": round(sky_diff, 3),
    }


def exercise_active(bridge, args, folder):
    initial = wait_for_shell(bridge, folder)
    result = {"static_tiles": int(initial[1]), "live_columns": int(initial[2]), "views": {}}
    for camera in (PANORAMA, OVERHEAD):
        result["views"][camera[0]] = screenshot(bridge, camera, args, folder)
    screenshot(bridge, MASK_CONTROL, args, folder, publish=False)
    load, drop = outer_columns()
    bridge.sendall(load)
    bridge.wait_until(lambda: not bridge.terrain_leases, timeout=90)
    screenshot(bridge, ("loaded", *MASK_CONTROL[1:]), args, folder, publish=False)
    bridge.sendall(drop)
    screenshot(bridge, ("unloaded", *MASK_CONTROL[1:]), args, folder, publish=False)
    result["load"] = delta(folder / "mask-control.png", folder / "loaded.png", region=MASK_ROI)
    result["unload"] = delta(folder / "mask-control.png", folder / "unloaded.png", region=MASK_ROI)

    bridge.sendall(load)
    bridge.wait_until(lambda: not bridge.terrain_leases, timeout=90)
    for fraction in (0.5, 0.75, 0.90):
        send_camera(bridge, view("approach", (OUTER[0] * fraction, 73, OUTER[2] * fraction), 76, 10, 65),
                    args.width / args.height)
        settle(bridge, 0.15)
    send_camera(bridge, BOUNDARY, args.width / args.height)
    bridge.wait_until(lambda: "End shell window published: center=(-1024,512)" in
                      (folder / "renderer.log").read_text(encoding="utf-8", errors="replace"), timeout=60)
    settle(bridge, args.settle)
    result["views"][BOUNDARY[0]] = screenshot(bridge, BOUNDARY, args, folder)
    screenshot(bridge, ("boundary-repeat", *BOUNDARY[1:]), args, folder, publish=False)
    result["stationary_boundary"] = delta(folder / "02-live-boundary.png", folder / "boundary-repeat.png")
    if args.path_tracing:
        target = args.output / "04-path-tracing.png"
        result["views"]["04-path-tracing"] = path_tracing(bridge, args, folder, view=PANORAMA,
                                                          settings=GRAPHICS, target=target)
        result["photo_agreement"] = photo_agreement(args.output / "01-panorama.png", target)
    return result


def wait_for_shell(bridge, folder):
    log = folder / "renderer.log"
    pattern = re.compile(r"End shell active: .+staticTiles=(\d+) liveColumns=(\d+)")
    def activation():
        return pattern.search(log.read_text(encoding="utf-8", errors="replace"))
    bridge.wait_until(activation, timeout=90)
    return activation()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    engine_root = os.environ.get("UE_ROOT")
    program_files = os.environ.get("ProgramFiles")
    if not engine_root and program_files:
        engine_root = Path(program_files) / "Epic Games" / "UE_5.8"
    parser.add_argument("--engine", type=Path, default=engine_root, required=not engine_root)
    parser.add_argument("--output", type=Path, default=PROJECT / "Saved/EndShellValidation")
    parser.add_argument("--client-jar", type=Path)
    parser.add_argument("--width", type=int, default=1600)
    parser.add_argument("--height", type=int, default=900)
    parser.add_argument("--settle", type=float, default=2.5)
    parser.add_argument("--path-tracing", action=argparse.BooleanOptionalAction, default=False,
                        help="Also capture the black hole in photo mode")
    args = parser.parse_args()
    if min(args.width, args.height) <= 0 or args.settle < 0:
        parser.error("Image dimensions must be positive and settle time nonnegative")
    args.client_jar = args.client_jar or cached_client_jar()
    args.direct, args.freeze = False, True
    args.output = args.output.resolve() / datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    fixture = main_island(args.client_jar)
    result = run_viewer(args, fixture, args.output / "on", True, extra_cvars={"mcue.End.Shell.Enabled": 1},
                        on_ready=exercise_active, start_view=PANORAMA, settings=GRAPHICS)

    def capture_baseline(bridge, args, folder):
        screenshot(bridge, PANORAMA, args, folder, publish=False)
        return {}

    run_viewer(args, main_island(args.client_jar, empty_sky=True), args.output / "off", True, on_ready=capture_baseline,
               start_view=PANORAMA, settings=GRAPHICS)
    def capture_coverage(bridge, args, folder):
        wait_for_shell(bridge, folder)
        screenshot(bridge, ("coverage", *PANORAMA[1:]), args, folder, publish=False)
        screenshot(bridge, ZENITH, args, folder, publish=False)
        return {}

    run_viewer(args, fixture, args.output / "diagnostics", True, on_ready=capture_coverage,
               extra_cvars={"mcue.End.Shell.Enabled": 1, "mcue.End.Shell.CoverageProbe": 1, "r.BloomQuality": 0},
               start_view=PANORAMA, settings=GRAPHICS)
    result["enabled_vs_disabled"] = delta(args.output / "01-panorama.png", args.output / "off/01-panorama.png")
    result["live_texture"] = str(args.client_jar.resolve()) if args.client_jar else "synthetic sand fixture"
    result["composition"] = composition(args.output / "01-panorama.png", args.output / "off/01-panorama.png",
                                        args.output / "diagnostics/coverage.png")
    zenith = pixels(args.output / "diagnostics/zenith.png")
    r, g, b = zenith.transpose(2, 0, 1)
    result["composition"]["shell_at_zenith_pixels"] = int(((g > r + 42) & (g > b + 42)).sum())
    summary = args.output / "results.json"
    summary.write_text(json.dumps(result, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(summary, flush=True)
    if (result["load"]["changed_fraction"] < max(0.0002, 2 * result["unload"]["changed_fraction"])
            or result["enabled_vs_disabled"]["changed_fraction"] < 0.04):
        raise RuntimeError(f"Missing initial shell or failed live-column replacement/restoration. See {summary}")
    if args.path_tracing and result["photo_agreement"]["disk_luma_correlation"] < 0.8:
        raise RuntimeError(f"Photo mode black hole framing or illumination diverged. See {summary}")
    stats = result["composition"]
    if not (0.045 <= stats["shell_coverage"] <= 0.60 and stats["shell_above_rim_pixels"] == 0
            and stats["shell_at_zenith_pixels"] == 0 and stats["overhead_sky_mean_rgb_difference"] < 2.0):
        raise RuntimeError(f"Unexpected shell coverage or occluded sky above the cap. See {summary}")
    if result["stationary_boundary"]["changed_fraction"] > 0.01:
        raise RuntimeError(f"Stationary live-terrain boundary is unstable. See {summary}")


if __name__ == "__main__":
    main()
