"""Matched weather passes for the private PrismFoundry clone.

    bash tools/run_voxel_gi_metal.sh weather physical RasterHigh
    bash tools/run_voxel_gi_metal.sh weather compressed RasterHigh
    bash tools/run_voxel_gi_metal.sh weather valley RasterHigh
    bash tools/run_voxel_gi_metal.sh weather valley-off RasterHigh
    bash tools/run_voxel_gi_metal.sh weather pair RasterHigh
    bash tools/run_voxel_gi_metal.sh weather default RasterHigh
    bash tools/run_voxel_gi_metal.sh weather pair-saved RasterHigh
    bash tools/run_voxel_gi_metal.sh weather flight-local RasterHigh

The launcher owns both processes. This module only prepares the trajectory,
copies settings into the benchmark folder and validates the completed CSV.
"""
import argparse
import csv
from io import StringIO
from pathlib import Path
from types import SimpleNamespace

import preview_regional_weather as preview

GROUND = [((.5, 66.62, 12.5), -8)] + [((.5, 78.62, 12.5), pitch) for pitch in (-24, -48, -84)]
FLIGHT = [((.5, y, 12.5), pitch) for y, pitch in ((280, 23), (350, 40), (1560, -11), (1740, -4), (4200, 32))]
VALLEY = [((42, 77, 61), -28), ((42, 149, 61), -19), ((27, 201, 44), -5), ((10, 228, 20), -5),
          ((-38, 238, -48), 15), ((-56, 267, -68), 39), ((-56, 308, -68), 60)]
CONTROLS = {"pair": "off", "pair-real": "off", "pair-light": "trace", "pair-ice": "noice",
            "pair-local": "local", "pair-async": "serial", "pair-fixed": "fixed", "pair-map": "fullmap",
            "pair-real-async": "serial", "pair-real-ice": "noice", "pair-real-fixed": "fixed", "pair-saved": "saved",
            "pair-real-rhi": "rhi"}
VARIANTS = ("default", "default-valley", "physical", "compressed", "valley", "valley-off", "flight-local", "flight-main",
            "manual", "off", "trace", "fixed", *CONTROLS)


def flight_path(args, main_deck=False):
    # Freeze the weather, then vary only the camera. Leave a 48-frame gap
    # before each burst so temporal metrics never span a teleport.
    clips = [
        ((27, 209, 44), -5, 16, None, None, 0),
        ((10, 228, 20), 43, 16, None, None, 0),
        ((27, 209, 44), 32, 40, (-1.55, .82, -1.55), None, 0),
        ((-14, 234, -7), 26, 16, (-1., .3, -1.), (1.6, 1.8), 32),
    ]
    if main_deck:
        # Cross all four sampling bands below the base and above the tops.
        clips = [
            ((.5, 1740, 12.5), -4, 16, None, None, 0),
            ((.5, 1233, 12.5), -12, 62, (0, 8, 0), None, 24),
            ((.5, 3993, 12.5), 44, 62, (0, 8, 0), None, 24),
        ]
    data = ""
    for eye, pitch, frames, move, turn, hold in clips:
        shot = SimpleNamespace(**vars(args))
        shot.profile_gpu, shot.frames, shot.hold_frames = False, frames, hold
        shot.move, shot.turn = move, turn
        data += preview.trajectory(shot, [(eye, pitch)], start_index=data.count("\n"))[0]
    return data


def check_flight(out, data, main_deck=False):
    """Use the CSV only to verify the scene. Readback frames are never a GPU benchmark."""
    poses = list(csv.reader(StringIO(data)))
    if list(csv.reader((out / "views.csv").read_text().splitlines())) != poses:
        raise ValueError("The flight path was modified after preparation")
    with (out / "frames.csv").open(encoding="utf-8-sig") as source:
        raw = list(csv.reader(source))
    if len(raw) < 3 or not raw[-1] or raw[-1][0] != "[HasHeaderRowAtEnd]":
        raise ValueError("Incomplete flight CSV")
    columns = {k.removeprefix("McShot/"): i for i, k in enumerate(raw[-2]) if k.startswith("McShot/")}
    seen = [0] if main_deck else [0, 0]
    bands = []
    sections = None
    for row in raw[1:-2]:
        def value(key):
            i = columns[key]
            return float(row[i] or 0) if i < len(row) else 0.
        n = int(value("Pass"))
        if not n:
            continue
        if not 1 <= n <= len(seen) or seen[n-1] >= len(poses) or value("Index") != seen[n-1] + 1:
            raise ValueError("Unexpected flight pass or camera index")
        i = seen[n-1]
        seen[n-1] += 1
        if value("Readback") != int(poses[i][20]):
            raise ValueError(f"Unexpected flight readback at {n}/{i}")
        if not value("Readback"):
            continue
        if sections is None:
            sections = value("Sections")
        if (sections <= 0 or value("Sections") != sections or value("Pending") or value("CloudCyclone")
                or value("CloudMode") != 3 or value("CloudBudgetLevel") < 0
                or value("CloudHeightKm") < 2.3 or value("CloudLocalVolumes") != n - 1):
            raise ValueError(f"Unexpected scene, budget or low-cloud count at {n}/{i}")
        if main_deck and (not bands or bands[-1] != value("CloudNearBand")):
            bands.append(value("CloudNearBand"))
        take = "clean" if main_deck else f"clean{n}"
        preview.check_png(out / take / f"frame_{i:05d}.png", 1280, 720)
    if any(n != len(poses) for n in seen):
        raise ValueError(f"Incomplete flight passes: {seen}")
    if main_deck and bands != [4, 0, 1, 2, 3, 4, 3, 2, 1, 0]:
        raise ValueError(f"Did not traverse the five main-cloud proximity bands: {bands}")
    print(f"Flight verified, {int(sections)} sections, {sum(int(r[20]) for r in poses)} PNGs per pass.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("step", choices=("prepare", "report"))
    parser.add_argument("output", type=Path)
    parser.add_argument("variant", choices=VARIANTS)
    parser.add_argument("--graphics", type=Path)
    options = parser.parse_args()
    out, variant = options.output, options.variant
    defaults = variant in ("default", "default-valley")
    main_deck = variant == "flight-main"
    flying = main_deck or variant == "flight-local"
    physical = defaults or flying or variant.startswith("pair-real") or variant in (
        "physical", "valley", "valley-off", "pair-light", "pair-local", "pair-map", "pair-saved")
    local = variant in ("valley", "default-valley")
    valley = variant.startswith("valley") or variant in ("flight-local", "pair-local", "default-valley")
    control = CONTROLS.get(variant)
    passes = ["auto", control, control, "auto"] if control else None
    if variant == "pair-saved":
        passes = ["preview", "saved", "saved", "preview"]
    poses = VALLEY if valley else GROUND + FLIGHT if variant in ("physical", "compressed") else GROUND
    args = SimpleNamespace(freeze_time=True, move=None, turn=None, hold_frames=0,
                           profile_gpu=True, profile_frames=preview.SAMPLES,
                           frames=1, yaw=135., fov=68., coverage=.5, mid=1., cirrus=1., layers=3 if main_deck else None,
                           graphics=options.graphics if options.graphics and options.graphics.is_file() else None,
                           cloud_scale=0 if variant == "off" else None, cloud_mode=None,
                           frame_sync=2 if variant == "pair-real-rhi" else None,
                           adaptive=None if variant in ("manual", "default", "pair-saved") else 1)
    if options.step == "prepare":
        data = flight_path(args, main_deck) if flying else preview.trajectory(args, poses)[0]
        (out / "views.csv").write_text(data, encoding="ascii")
        graphics = preview.graphics_settings(args)
        if variant == "pair-saved":
            overrides = dict(line.split("=", 1) for line in graphics.splitlines() if "=" in line)
            if "cloudScale" not in overrides or overrides.get("cloudScale") == "0":
                raise ValueError("pair-saved needs enabled manual clouds. Use pair-real-fixed for a preset comparison.")
        (out / "weather-graphics.txt").write_text(graphics, encoding="utf-8")
        route = "Passes=clean\n"
        if variant == "flight-local":
            route = "Passes=clean1,clean2\nCloudModes=auto,local\n"
        if passes:
            route = "Passes=clean1,clean2,clean3,clean4\nCloudModes=" + ",".join(passes) + "\n"
        (out / "shot.ini").write_text(
            f"Trajectory={out / 'views.csv'}\nOutputDir={out}\nWarmupFrames=96\nReadySeconds=6\n"
            f"BaseClock=120\nFixedFps={preview.FPS}\n{route}RequireClipmap=0\n"
            f"WriteRaw=0\nWritePng=1\nProfileGpu=1\nRequireLocalVolume={int(local)}\n", encoding="utf-8")
        commands = ["r.Test.OverrideTimeMaterialExpressions 12", "mcue.Weather.Select weather clear",
                    "mcue.Weather.Select cloud " + ("clear" if variant == "off" else "auto"),
                    "mcue.Weather.Select seed 0", "mcue.Weather.Select cyclone off"]
        if not defaults:
            # Start in the first measured mode during world streaming too.
            # Loading at a saved full resolution before switching on pass 1
            # wastes the most expensive frames on unfinished terrain.
            policy = 2 if variant == "pair-saved" else int(variant != "fixed")
            commands += [f"mcue.Clouds.ScaleMode {int(physical)}", f"mcue.Clouds.Local {int(local)}",
                         f"mcue.Clouds.Adaptive {policy}",
                         f"mcue.Clouds.LightMode {0 if variant == 'trace' else -1}"]
        if valley:
            commands.append("mcue.Clouds.Valley 1")
        (out / "weather-cvars.txt").write_text(",".join(commands) + "\n", encoding="ascii")
        return
    if not (out / "DONE.txt").is_file() or (out / "INVALID.txt").exists():
        raise RuntimeError("Missing successful shot completion marker")
    effective = dict(item.split("=", 1) for item in (out / "effective.txt").read_text().split() if "=" in item)
    if defaults or variant == "pair-real-rhi":
        saved = dict(line.split("=", 1) for line in (out / "weather-graphics.txt").read_text().splitlines() if "=" in line)
    if defaults:
        if effective.get("mcue.Clouds.ScaleMode") != "1":
            raise RuntimeError("The default main cloud scale must be 1:1")
        if effective.get("mcue.Clouds.Local") != saved.get("localClouds", "1"):
            raise RuntimeError("Unexpected startup value for local clouds")
        physical = float(effective["CloudSamples"]) > 0
    if effective.get("CloudScaleMode") != str(int(physical)) or effective.get("CloudCyclone") != "0":
        raise RuntimeError("Unexpected cloud scale or cyclone in the control scene")
    if variant != "default" and bool(int(effective["CloudLocalVolumes"])) != (local or variant == "flight-local"):
        raise RuntimeError("Local volume mismatch. The valley test requires native volumetric fog.")
    if variant == "trace" and effective["CloudCachedLight"] != "0":
        raise RuntimeError("The trace control used cached lighting")
    if variant == "off" and float(effective["CloudSamples"]) != 0:
        raise RuntimeError("Expected disabled volumetric clouds")
    if variant == "fixed" and effective["CloudAdaptive"] != "0":
        raise RuntimeError("Expected fixed quality")
    if variant == "pair-real-rhi" and saved.get("highVisualOneFrameThreadLag") != "2":
        raise RuntimeError("Expected an isolated RHI overlap request")
    if flying:
        check_flight(out, flight_path(args, main_deck), main_deck)
    else:
        preview.report_gpu(args, out, effective["CloudAdaptive"] == "1", poses, passes)


if __name__ == "__main__":
    main()
