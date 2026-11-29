"""Replay fixed-exposure Lighting LOD fixtures through the Windows renderer."""

import argparse
import json
import math
import re
import statistics
import struct
import time
from pathlib import Path

import numpy as np
from PIL import Image, ImageStat

from bench_sky_lake import encode_chunk_precip, encode_lights, encode_section, encode_water_grid, water_column
from bridge_v27_replay import frame
from validate_glass_lighting import DEFAULT_CONTRACTS, FACE_CORNERS, NIGHT, SCENE_READY, launch, publish_pose, read_performance


WHITE = (255, 255, 255)
WARM = (255, 183, 92)
COOL = (94, 224, 255)
RENDER_MODES = {"hardware": 1, "software": 2, "raster": 0}
LIGHT_LOG = re.compile(
    r"LightingLod enabled=(\d+) mode=(\d+) near=([\d.]+) start=([\d.]+) end=([\d.]+) "
    r"individual=(\d+) clusters=(\d+) visible=(\d+) radius=([\d.]+) tintCells=(\d+) tintPending=(\d+)"
)
LIGHT_FIELDS = ("enabled", "mode", "near", "start", "end", "individual", "clusters", "visible", "radius", "cells", "pending")


def light_state(output):
    log = (output / "renderer.log").read_text(encoding="utf-8", errors="replace")
    entries = LIGHT_LOG.findall(log)
    if not entries:
        raise AssertionError("Lighting LOD trace is missing")
    return {key: float(value) for key, value in zip(LIGHT_FIELDS, entries[-1])}


def atlas():
    n = 64
    tiles = ((158, 158, 158, 255), (255, 224, 174, 255), (100, 150, 180, 255), (245, 245, 245, 255))
    albedo, packed = bytearray(), bytearray()
    for _ in range(n):
        for index, (r, g, b, a) in enumerate(tiles):
            albedo.extend(bytes((b, g, r, a)) * (n // 4))
            packed.extend(bytes((255 if index == 1 else 0, 0, 160, 255)) * (n // 4))
    normal = bytes((255, 128, 128, 255)) * (n * n)
    header = struct.pack(">6H", 0, 1, n, n, 0, n)
    return b"".join(frame(kind, header + data) for kind, data in ((6, albedo), (27, normal), (28, packed)))


class Fixture:
    def __init__(self):
        self.meshes = {}
        self.sources = {}
        self.roofs = {}
        self.water = {}

    @staticmethod
    def key(position):
        return tuple(math.floor(value / 16) for value in position)

    def faces(self, minimum, maximum, sides=(1,), *, bucket=0, tile=0, light=0xF0, flags=0):
        key = self.key(minimum)
        data = self.meshes.setdefault(key, [bytearray() for _ in range(6)])[bucket]
        for side in sides:
            data.append(side | flags)
            for high in FACE_CORNERS[side]:
                coord = tuple((maximum[i] if high[i] else minimum[i]) - 16 * key[i] for i in range(3))
                data.extend(struct.pack(">5f5B", *coord, (tile + 0.5) / 4, 0.5, 255, 255, 255, 255, light))

    def light(self, x, y, z, color=WHITE, level=15, flags=0):
        self.sources.setdefault(self.key((x, y, z)), []).append((x & 15, y & 15, z & 15, *color, level, flags))

    def floor(self, x, z, block_light=0, *, sky=15, y=4):
        self.roofs[(x, z)] = y
        self.faces((x, y - 1, z), (x + 1, y, z + 1), light=(sky << 4) | block_light)

    def send(self, stream):
        columns = {(x >> 4, z >> 4) for x, z in self.roofs.keys() | self.water.keys()}
        for sx, sz in sorted(columns):
            points = [(sx * 16 + i % 16, sz * 16 + i // 16) for i in range(256)]
            roofs = [(1 << 14) | (1 << 12) | (64 + self.roofs.get(p, 4)) for p in points]
            stream.sendall(encode_chunk_precip(1, sx, sz, roofs))
            waters = [water_column(self.water[p], 2) if p in self.water else water_column() for p in points]
            if any(p in self.water for p in points):
                stream.sendall(encode_water_grid(1, sx, sz, waters))
        for sx, sy, sz in sorted(self.meshes.keys() | self.sources.keys()):
            buckets = self.meshes.get((sx, sy, sz), [b""] * 6)
            sources = self.sources.get((sx, sy, sz), ())
            stream.sendall(encode_section(sx, sy, sz, buckets) + encode_lights(1, sx, sy, sz, sources))


def ground_scene():
    scene = Fixture()
    emitters = ((8, 8, WHITE), (24, 8, WARM), (40, 8, COOL))
    for x in range(48):
        for z in range(16):
            level = max(0, max(15 - abs(x - lx) - abs(z - lz) for lx, lz, _ in emitters))
            scene.floor(x, z, level)
    for x, z, color in emitters:
        scene.light(x, 4, z, color)
    # One metre wall and a roof isolate a fourth emitter. The wall side facing the probe has zero block light.
    for x in range(50, 63):
        for z in range(2, 13):
            scene.floor(x, z, 0, sky=0)
            scene.roofs[(x, z)] = 9
            scene.faces((x, 8, z), (x + 1, 9, z + 1), (0, 1), light=0)
    for x in range(52, 62):
        scene.faces((x, 4, 12), (x + 1, 8, 13), (2, 3), light=0)
    scene.light(56, 5, 11, COOL)
    return scene


def reflective_scene():
    scene = Fixture()
    for x in range(16):
        for z in range(32):
            scene.floor(x, z, y=2)
            scene.faces((x, 3.2, z), (x + 1, 3.875, z + 1), bucket=4, tile=2)
            scene.roofs[(x, z)] = 4
            scene.water[(x, z)] = 3.875
    for x in range(2, 15):
        scene.faces((x, 4, 3), (x + 1, 13, 4), (3,), tile=3, light=0xFF)
    for z in range(5, 11):
        scene.faces((0, 4, z), (1, 10, z + 1), (5,), light=0)
    return scene


def sealed_scene():
    scene = Fixture()
    for x in range(16):
        for z in range(16):
            scene.floor(x, z, 0, sky=0)
            scene.roofs[(x, z)] = 9
            scene.faces((x, 8, z), (x + 1, 9, z + 1), (0, 1), light=0)
    for z in range(2, 14):
        scene.faces((7, 4, z), (8, 8, z + 1), (4, 5), light=0)
    for x in range(16):
        scene.faces((x, 4, 2), (x + 1, 8, 3), (3,), light=0)
    scene.light(5, 5, 8, WARM)
    return scene


def emitter_scene():
    scene = Fixture()
    scene.faces((6.95, 5.8, 4), (7.05, 6.2, 4.1), (3,), bucket=1, tile=1, light=15, flags=0xC0)
    scene.faces((10, 5.5, 4), (11, 6.5, 4.1), (3,), tile=1, light=15, flags=0x40)
    return scene


def density_scene():
    scene = Fixture()
    for x in range(-16, 32):
        for z in range(16, 64):
            scene.floor(x, z, 13)
            scene.light(x, 4, z, WARM, flags=0)
    return scene


def settle(trial, seconds):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        trial.stream.receive(0.07)


def ground_view(x, z, distance, fov=None):
    eye = (x, 4 + 0.24 * distance, z + 0.97 * distance)
    return eye, (x, 4, z), fov or math.degrees(2 * math.atan(3 / distance))


def write_quality(trial, mode, fog, *, screen_traces=True, shadow_mode=0):
    path = trial.output / "minecraftue-graphics.txt"
    edits = {"hardwareLighting": RENDER_MODES[mode], "megaLights": int(mode == "hardware"),
             "hardwareGi": int(mode != "raster"), "hardwareReflections": int(mode != "raster"),
             "fogDensity": fog, "caveBrightness": 0, "waterWaves": 0, "localExposure": 0,
             "frameGeneration": 0, "reflectionScreenTraces": int(screen_traces), "highVisualShadows": shadow_mode}
    values = dict(row.split("=", 1) for row in path.read_text(encoding="ascii").splitlines() if "=" in row)
    values.update(edits)
    staging = path.with_suffix(".tmp")
    staging.write_text("".join(f"{key}={value}\n" for key, value in values.items()), encoding="ascii")
    staging.replace(path)


def begin(trial, scene, view, args):
    write_quality(trial, args.mode, 0, screen_traces=not args.disable_screen_traces)
    stream = trial.stream
    world = frame(11, struct.pack(">Iii", 1, -64, 384))
    video = frame(16, struct.pack(">BHBBB", 32, 0, 0, 0, 1))
    stream.sendall(world + video + atlas() + NIGHT)
    publish_pose(stream, view)
    scene.send(stream)
    stream.sendall(SCENE_READY)
    stream.wait_until(lambda: stream.ready_scene == 1 and not stream.terrain_leases)
    settle(trial, 2.0)


def ground(trial, args):
    begin(trial, ground_scene(), ground_view(8.5, 11.5, 10), args)
    states = {}
    for d in (12, 16, 20, 24, 28, 32, 40, 48, 56, 64, 80, 96, 108):
        label = f"handoff-{d}"
        trial.capture(label, ground_view(8.5, 10.5, d), 0.8)
        states[label] = light_state(trial.output)
    for offset in (1, 3, 4):
        for distance in (8, 34, 108):
            label = f"energy-{offset}-{distance}"
            view = ground_view(8.5, 8.5 + offset, distance)
            trial.capture(label, view, 0.85)
    trial.capture("warm", ground_view(24.5, 10.5, 100), 0.85)
    trial.capture("cool", ground_view(40.5, 10.5, 100), 0.85)
    trial.capture("wall-zero", ((56.5, 6, 49), (56.5, 6, 13), 12), 1.0)
    states["wall-zero"] = light_state(trial.output)
    if args.switch:
        for mode in ("software", "raster", "hardware"):
            write_quality(trial, mode, 0)
            label = f"switch-{mode}"
            trial.capture(label, ground_view(8.5, 10.5, 34), 1.8)
            states[label] = light_state(trial.output)
            expected = 0 if mode == "hardware" and args.no_rt else RENDER_MODES[mode]
            assert states[label]["mode"] == expected, states[label]

    if not args.disable_lod:
        assert all(row["radius"] <= 5 for row in states.values()), states
        assert states["handoff-108"]["clusters"] == 0, states
        if args.mode != "raster":
            assert any(row["visible"] > 0 for label, row in states.items() if label.startswith("handoff-")), states
        else:
            assert all(row["clusters"] == 0 for label, row in states.items() if label.startswith("handoff-")), states
    return states


def reflection(trial, args):
    water_view = ((8.5, 9.0, 40.0), (8.5, 3.875, 25.0), 55.0)
    wall_view = ((8.5, 9.0, 104.0), (8.5, 9.0, 4.0), 14.0)
    witness_view = ((8.5, 6.3, 11.0), (1.0, 7.0, 7.0), 65.0)
    begin(trial, reflective_scene(), water_view, args)
    trial.capture("water-reflection", water_view, 3.0)
    trial.capture("adjacent-zero", witness_view, 2.0)
    trial.capture("clear-wall", wall_view, 2.0)
    write_quality(trial, args.mode, 200, screen_traces=not args.disable_screen_traces)
    trial.capture("fog-wall", wall_view, 2.0)
    for label in ("water-reflection", "clear-wall", "fog-wall"):
        with Image.open(trial.output / f"{label}.png") as image:
            w, h = image.size
            trial.probes[label]["rgb_water_roi"] = ImageStat.Stat(image.crop((w * .43, h * .49, w * .57, h * .59))).mean[:3]
    return light_state(trial.output)


def safety(trial, args):
    view = ((12.5, 5.8, 42), (12.5, 5.8, 3), 12)
    begin(trial, sealed_scene(), view, args)
    rgb = trial.capture("sealed-behind-wall", view, 2.0)
    state = light_state(trial.output)
    assert state["clusters"] == 0 and state["individual"] == 0, state
    assert max(rgb) < 0.002, rgb
    return state


def emitters(trial, args):
    def view(x, d, offset=0, fov=2.5):
        return (x + offset, 6, 4.1 + d), (x, 6, 4.1), fov

    begin(trial, emitter_scene(), view(7, 20), args)
    for x, kind, distances in ((7, "small", (24, 48, 64, 82)), (10.5, "full", (56, 80, 96, 112))):
        for d in distances:
            trial.capture(f"{kind}-{d}", view(x, d, fov=math.degrees(2 * math.atan((0.6 if kind == "small" else 2) / d))), 0.75)
    # Pan at a fixed normal FOV so the small emitter is about one pixel wide. Measure the displayed bloom signal.
    def pan_view(offset):
        return (7 + offset, 6, 68.1), (7 + offset, 6, 4.1), 58

    trial.capture("pan-warmup", pan_view(0), 1.4)
    phases = range(12)
    displayed_luma = []
    for i in phases:
        label = f"pan-{i}"
        trial.capture(label, pan_view(i * 0.042), 0.18)
        with Image.open(trial.output / f"{label}.png") as image:
            w, h = image.size
            patch = image.convert("RGB").crop((w // 2 - 6, h // 2 - 6, w // 2 + 7, h // 2 + 7))
            trial.probes[label]["peak"] = patch.getchannel("R").getextrema()[1]
            displayed_luma.append((np.asarray(patch, dtype=float) / 255.0) @ np.array([0.2126, 0.7152, 0.0722]))
    temporal_variance = np.var(displayed_luma, axis=0)
    halo_variance = np.concatenate((temporal_variance[:5], temporal_variance[8:]))
    return {"pan_peak_sigma": statistics.pstdev(trial.probes[f"pan-{i}"]["peak"] for i in phases),
            "pan_peak_mean": statistics.mean(trial.probes[f"pan-{i}"]["peak"] for i in phases),
            "pan_hdr_sigma": statistics.pstdev(trial.probes[f"pan-{i}"]["rgb"][0] for i in phases),
            "pan_luma_temporal_rms": float(np.sqrt(temporal_variance.mean())),
            "pan_halo_temporal_rms": float(np.sqrt(halo_variance.mean()))}


def performance(trial, args):
    view = ((8.5, 7, 1), (8.5, 4, 42), 66)
    begin(trial, density_scene(), view, args)
    deadline = time.monotonic() + 95
    while time.monotonic() < deadline:
        timing = read_performance(trial.output / "performance.csv", 2)
        if timing:
            return {"timing": timing, "lights": light_state(trial.output)}
        trial.stream.receive(0.12)
    raise TimeoutError("Dense light fixture did not record two full timing batches")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--renderer", type=Path, required=True)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--mode", choices=RENDER_MODES, default="hardware")
    parser.add_argument("--suite", choices=("ground", "reflection", "emitters", "safety", "performance"), default="ground")
    parser.add_argument("--switch", action="store_true")
    parser.add_argument("--no-rt", action="store_true")
    parser.add_argument("--disable-lod", action="store_true")
    parser.add_argument("--disable-fill", action="store_true")
    parser.add_argument("--disable-clamp", action="store_true")
    parser.add_argument("--disable-screen-traces", action="store_true")
    parser.add_argument("--energy", type=float)
    args = parser.parse_args()
    args.output = args.output.resolve()
    args.path = "software" if args.no_rt else "hardware"
    args.quality, args.render_percent, args.lights, args.port = "High", 100, 48, 0
    args.size, args.startup_timeout, args.contracts = (854, 480), 360, DEFAULT_CONTRACTS
    settings = []
    for name, disabled in (("Enabled", args.disable_lod), ("Fill", args.disable_fill), ("Clamp", args.disable_clamp)):
        if disabled:
            settings.append(f"-ini:Engine:[SystemSettings]:mcue.LightingLod.{name}=0")
    if args.energy is not None:
        settings.append(f"-ini:Engine:[SystemSettings]:mcue.LightingLod.Energy={args.energy}")
    if args.disable_screen_traces:
        settings.extend(f"-ini:Engine:[SystemSettings]:r.Lumen.{name}.ScreenTraces=0" for name in ("ScreenProbeGather", "Reflections"))
    args.renderer_arg = ["-BridgeLightingLodTrace", "-BridgeCaptureLateHdr", *settings]
    action = {"ground": ground, "reflection": reflection, "emitters": emitters, "safety": safety,
              "performance": performance}[args.suite]
    with launch(args, args.output, enabled=False, gi=not (args.no_rt and args.mode == "raster")) as trial:
        result = action(trial, args)
        report = {"suite": args.suite, "requested_mode": args.mode, "options": settings,
                  "result": result, "captures": trial.probes}
        (trial.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
