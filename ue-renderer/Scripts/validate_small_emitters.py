"""Replay the production lantern light record against stock masked models and a sealed floor."""

import argparse
from io import BytesIO
import json
import math
from pathlib import Path
import re
import struct
from zipfile import ZipFile

import numpy as np
from PIL import Image

from bench_sky_lake import encode_chunk_precip, encode_section
from bridge_contracts import contract_root
from bridge_v27_replay import frame
from validate_glass_lighting import NIGHT, SCENE_READY, WALL_VIEW, launch, mesh, publish_pose
from validate_glass_transport import ray_transmittance
from validate_material_lights import BOX_CORNERS, FACE_NAMES
from validate_wet_stone import environment as wet_environment


def lantern_record(path, local_block=0x858):
    # Keep Fabric's color, animated footprint, local wick coordinates and light level.
    data = path.read_bytes()
    pos = 23
    for _ in range(struct.unpack_from(">H", data, 21)[0]):
        start = pos
        local, _, level, _ = struct.unpack_from(">H3sBB", data, pos)
        pos += 7
        if level & 128:
            count = data[pos]
            pos += 1
            sampled = 0
            if level & 64:
                sampled, = struct.unpack_from(">I", data, pos)
                pos += 4
            pos += 23 * count + 24 * sampled.bit_count()
        if local == 0x818:
            return frame(25, struct.pack(">I3iHH", 1, 0, 0, 0, 1, local_block) + data[start + 2:pos])
    raise ValueError("Missing lantern in vanilla-lights.bin")


def atlas(jar, masks):
    albedo = Image.new("RGBA", (128, 16), (140, 140, 140, 255))
    packed = Image.new("RGBA", albedo.size, (200, 0, 0, 255))
    for index, name in ((2, "lantern"), (3, "oak_trapdoor"), (4, "iron_bars"), (5, "stone_bricks")):
        tex = Image.open(BytesIO(jar.read(f"assets/minecraft/textures/block/{name}.png")))
        albedo.paste(tex.convert("RGBA").crop((0, 0, 16, 16)), (16 * index, 0))
    mask = Image.open(masks / "lantern-mask.png").convert("L")
    tile = Image.new("RGBA", (16, 16), (200, 0, 0, 255))
    r, g, _, a = tile.split()
    packed.paste(Image.merge("RGBA", (r, g, mask, a)), (32, 0))
    normal = Image.new("RGBA", albedo.size, (128, 128, 255, 255))
    normal.paste((128, 128, 255, 166), (80, 0, 96, 16))
    return b"".join(frame(kind, struct.pack(">6H", 0, 1, 128, 16, 0, 16)
                          + tex.tobytes("raw", "BGRA")) for kind, tex in ((6, albedo), (27, normal), (28, packed)))


def quad(buf, face, coords, tile, *, flags=0, uv=(1, 1, 15, 15), light=0):
    buf.append(face | flags)
    u0, v0, u1, v1 = uv
    for xyz, (u, v) in zip(coords, ((u0,v1), (u1,v1), (u1,v0), (u0,v0))):
        buf.extend(struct.pack(">5f5B", *xyz, (16*tile + u)/128, v/16, 255,255,255,255,light))


def box(buf, low, high, tile=0):
    for face, corners in enumerate(BOX_CORNERS):
        quad(buf, face, [tuple((high if c[i] else low)[i] for i in range(3)) for c in corners], tile)


def model(buf, jar, name, origin, tile, *, fixture=False, turn=0):
    for elem in json.loads(jar.read(f"assets/minecraft/models/block/template_{name}.json"))["elements"]:
        for side, face in elem["faces"].items():
            direction = FACE_NAMES.index(side)
            coords = []
            for corner in BOX_CORNERS[direction]:
                x, y, z = [elem["to" if high else "from"][i] for i, high in enumerate(corner)]
                rot = elem.get("rotation")
                if rot:
                    assert rot["axis"] == "y"
                    ox, _, oz = rot["origin"]
                    angle = math.radians(rot["angle"])
                    x, z = ox+(x-ox)*math.cos(angle)+(z-oz)*math.sin(angle), oz+(z-oz)*math.cos(angle)-(x-ox)*math.sin(angle)
                for _ in range(turn):
                    x, z = 16-z, x
                coords.append((origin[0]+x/16, origin[1]+y/16, origin[2]+z/16))
            normal = 6 if turn or rot else direction
            quad(buf, normal, coords, tile, uv=face["uv"], flags=0xc0 if fixture else 0, light=15 if fixture else 0)


def scene(jar, *, hole=False, blockers=False, body=True, floor="stone"):
    buckets = [bytearray() for _ in range(6)]
    stone, masked = buckets[:2]
    box(stone, (3,0,3), (14,1,14))
    for lo, hi in [((3,1,3),(4,4,14)), ((13,1,3),(14,4,14)), ((4,1,3),(13,4,4)), ((4,1,13),(13,4,14))]:
        box(stone, lo, hi)
    # Complete 1 m slab. The removable 3x3 center provides a positive control below the lamp.
    for x in range(3, 14):
        for z in range(3, 14):
            if not (hole and 7 <= x <= 9 and 7 <= z <= 9):
                box(stone, (x,4,z), (x+1,5,z+1), 5 if floor == "bricks" else 0)
    box(stone, (3,5,11), (14,8,12))
    if floor == "water":
        for x in range(5, 12):
            for z in range(4, 8):
                quad(buckets[4], 1, [(x,5.03,z),(x,5.03,z+1),(x+1,5.03,z+1),(x+1,5.03,z)], 0)
    if body:
        model(masked, jar, "lantern", (8,5,8), 2, fixture=True)
    if blockers:
        model(masked, jar, "orientable_trapdoor_open", (8.6,5,9), 3)
        for turn in (1, 3):
            model(masked, jar, "bars_side", (7.6,5,9), 4, turn=turn)
    return encode_section(0, 0, 0, buckets)


def verify_captures(directory):
    probes = json.loads((directory / "probes.json").read_text())
    rgb = {name: np.array(probe["rgb"]) for name, probe in probes.items()}

    def pixels(name):
        with Image.open(directory / f"{name}.png") as im:
            return np.asarray(im.convert("RGB"), dtype=float)

    # The fixed close-up encloses only the glass window here. Exclude its filtered border.
    core = pixels("lamp-on")[215:420, 425:597]
    water = pixels("water")[268:308, 256:768]
    # Average over crests in depth before counting distinct horizontal highlights.
    columns = np.flatnonzero(water[:, :, 0].mean(axis=0) > 210)
    groups = np.split(columns, np.where(np.diff(columns) > 3)[0] + 1)
    log = (directory / "renderer.log").read_text(encoding="utf-8", errors="replace")
    # The optional legacy A/B intentionally admits two additional IES lights after all single-light captures.
    log = log.partition("face=6 kind=1 position=")[0]
    slots = re.findall(r"sources=1 active=(\d+) pool=(\d+) shadowBlends=(\d+)", log)
    assert slots and any(int(active) for active, _, _ in slots)
    metrics = {
        "sealed_linear_delta": float(max(abs(rgb["cave-on"] - rgb["cave-off"]))),
        "open_linear_delta": float(max(rgb["cave-open"] - rgb["cave-off"])),
        "wall_shadow_to_clear": float(rgb["wall-shadow"][0] / rgb["wall-clear"][0]),
        "floor_shell_to_no_shell": float(rgb["floor-with-shell"][0] / rgb["floor-without-shell"][0]),
        "window_light_on_off_linear_delta": float(max(abs(rgb["lamp-on"] - rgb["lamp-off"]))),
        "window_p05_p95_srgb": np.percentile(core, [5, 95], axis=(0, 1)).tolist(),
        "window_clipped_white_fraction": float((core >= 250).all(axis=2).mean()),
        "water_clipped_white_fraction": float((water >= 250).all(axis=2).mean()),
        "water_highlight_bands": [[int(g[0])+256, int(g[-1])+256] for g in groups if len(g) >= 4],
        "max_active_pool_shadow_blends": np.max(np.array(slots, dtype=int), axis=0).tolist(),
    }
    if "wet-bricks" in probes:
        # Immediately in front of the housing, include brick faces and mortar but exclude the lamp itself.
        floor = np.s_[248:300, 256:768]
        wet = pixels("wet-bricks")[floor]
        dry = pixels("dry-bricks")[floor]
        metrics.update(
            wet_bricks_clipped_white_fraction=float((wet >= 250).all(axis=2).mean()),
            wet_bricks_light_on_off_linear_delta=float(rgb["wet-bricks"][0] - rgb["wet-bricks-off"][0]),
            wet_bricks_dry_mean_abs_srgb_delta=float(abs(wet - dry).mean()),
        )
    (directory / "measurements.json").write_text(json.dumps(metrics, indent=2))
    assert metrics["open_linear_delta"] > .01 and metrics["sealed_linear_delta"] < .02 * metrics["open_linear_delta"]
    assert metrics["wall_shadow_to_clear"] < .35 and .85 < metrics["floor_shell_to_no_shell"] < 1.15
    assert metrics["window_light_on_off_linear_delta"] < .05 * rgb["lamp-off"][0]
    assert metrics["window_clipped_white_fraction"] < .01 and np.ptp(metrics["window_p05_p95_srgb"], axis=0)[1] > 35
    assert metrics["max_active_pool_shadow_blends"] == [1, 1, 0]
    assert metrics["water_clipped_white_fraction"] < .01 and len(metrics["water_highlight_bands"]) == 1
    if "wet-bricks" in probes:
        assert metrics["wet_bricks_clipped_white_fraction"] < .01
        assert metrics["wet_bricks_light_on_off_linear_delta"] > .1
        assert metrics["wet_bricks_dry_mean_abs_srgb_delta"] > 1


def check_filtered_lantern(args, output):
    lamp = lantern_record(args.lights_file, 0xd48)
    with launch(args, output, enabled=True, gi=False) as trial:
        # The stock animated wick samples the packed atlas when the light pool evaluates it.
        with ZipFile(args.jar) as jar:
            trial.stream.sendall(frame(11, struct.pack(">Iii", 1, -64, 384)) + atlas(jar, args.masks) + NIGHT)
        publish_pose(trial.stream, WALL_VIEW)
        trial.update("clear")
        trial.stream.sendall(SCENE_READY)
        trial.stream.wait_until(lambda: trial.stream.ready_scene == 1 and not trial.stream.terrain_leases)
        dark = np.array(trial.capture("dark", WALL_VIEW, 3))
        trial.stream.sendall(lamp)
        clear = np.array(trial.capture("clear", WALL_VIEW, 3))
        trial.stream.sendall(trial.data["blue"] + mesh(trial.glass["blue"]) + lamp)
        blue = np.array(trial.capture("blue", WALL_VIEW, 5))
        expected = np.array(ray_transmittance(trial.glass["blue"], WALL_VIEW[1], (8.5, 4.22, 13.5)))
        assert np.all(clear > dark + .01)
        measured = (blue - dark) / (clear - dark)
        report = {"expected": expected.tolist(), "measured": measured.tolist(), "probes": trial.probes}
        (output / "transmission.json").write_text(json.dumps(report, indent=2))
        settings = trial.probes["blue"]["effective_settings"]
        assert settings["hardware_lighting"] == (args.path == "hardware"), report
        assert max(abs(measured - expected)) < .0045, report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--renderer", type=Path, required=True)
    parser.add_argument("--project", type=Path)
    parser.add_argument("--path", choices=("hardware", "software"), default="hardware")
    parser.add_argument("--lights-file", type=Path)
    parser.add_argument("--masks", type=Path)
    parser.add_argument("--previous-lights", type=Path)
    parser.add_argument("--gi", action="store_true", help="Include Lumen indirect lighting in the captures")
    parser.add_argument("--wet-stone", action="store_true", help="Additionally compare dry and rain-soaked stone bricks")
    parser.add_argument("--colored-glass", action="store_true", help="Also check the exact RGB transmission path")
    args = parser.parse_args()
    base = contract_root(args.jar)
    args.lights_file = args.lights_file or base / "verifySectionLighting/vanilla-lights.bin"
    args.masks = args.masks or base / "verifyTerrainAtlas/material-lights"
    args.output = args.output.resolve()
    args.quality, args.render_percent, args.lights, args.port = "High", 100, 48, 0
    args.size, args.startup_timeout, args.contracts = (1024, 576), 420, base / "verifySectionGlass"
    args.renderer_arg = ['-LogCmds="LogMinecraftBridgeEnvironment VeryVerbose,LogTemp VeryVerbose"']
    lamp = lantern_record(args.lights_file)
    empty = frame(25, struct.pack(">I3iH", 1, 0,0,0, 0))
    cave = ((8.5,2.9,7.6), (8.5,1.0,8.5), 54)
    wall = ((8.5,5.85,9.99), (8.5,5.85,11), 83)
    close = ((8.5,5.40,7.10), (8.5,5.24,8.5), 36)
    mirror = ((8.5,5.83,5.4), (8.5,5,7.8), 43)
    with ZipFile(args.jar) as jar, launch(args, args.output, enabled=False, gi=args.gi) as trial:
        stream = trial.stream
        assert trial.capabilities & (1 << 9)
        stream.sendall(frame(11, struct.pack(">Iii", 1, -64, 384)) + atlas(jar, args.masks) + NIGHT)
        publish_pose(stream, cave)
        stream.sendall(scene(jar) + empty + SCENE_READY)
        stream.wait_until(lambda: stream.ready_scene == 1 and not stream.terrain_leases)

        def shot(label, view, lights, **options):
            stream.sendall(scene(jar, **options) + lights)
            trial.capture(label, view, 2.8)

        shot("cave-off", cave, empty)
        shot("cave-on", cave, lamp)
        shot("cave-open", cave, lamp, hole=True)
        shot("lamp-on", close, lamp)
        shot("lamp-off", close, empty)
        shot("wall-shadow", wall, lamp, blockers=True)
        shot("wall-clear", wall, lamp)
        shot("layout", ((8.2,6.8,5.1),(8.6,5.5,9.5),60), lamp, blockers=True)
        floor_view = ((8.2,6.8,5.1),(8.5,5,8.13),54)
        shot("floor-with-shell", floor_view, lamp)
        shot("floor-without-shell", floor_view, lamp, body=False)
        shot("water", mirror, lamp, floor="water")
        shot("water-off", mirror, empty, floor="water")
        if args.previous_lights:
            previous = lantern_record(args.previous_lights)
            shot("previous-water", mirror, previous, floor="water")
            shot("previous-shadow", wall, previous, blockers=True)

        if args.wet_stone:
            # Precipitation height is the first open voxel above each surface, relative to minY=-64.
            columns = [((1 << 14) | (1 << 12) | (64 + (8 if z == 11 else 5)))
                       if 3 <= x < 14 and 3 <= z < 14 else 0 for z in range(16) for x in range(16)]
            stream.sendall(encode_chunk_precip(1, 0, 0, columns) + wet_environment(0, 100, 4.35))
            shot("dry-bricks", mirror, lamp, floor="bricks")
            stream.sendall(wet_environment(.95, 101, 4.35))
            trial.capture("raining-bricks", mirror, 12)
            stream.sendall(wet_environment(0, 102, 4.35))
            trial.capture("wet-bricks", mirror, 1)
            stream.sendall(empty)
            trial.capture("wet-bricks-off", mirror, 1.5)

        (args.output / "probes.json").write_text(json.dumps(trial.probes, indent=2))
        settings = trial.probes["wall-shadow"]["effective_settings"]
        assert settings["hardware_lighting"] == (args.path == "hardware") and settings["virtual_shadow_maps"]
        assert settings["view_uses_lumen_method"] == args.gi and settings["fixed_exposure"]
    verify_captures(args.output)
    if args.colored_glass:
        check_filtered_lantern(args, args.output / "colored-glass")


if __name__ == "__main__":
    main()
