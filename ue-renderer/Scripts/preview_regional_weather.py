"""Capture the built-in regional sky over the synthetic lake on a Mac source build.

    python3 preview_regional_weather.py -VoxCloud=ci -VoxCloudSeed=42 --pitch -20 -48
    python3 preview_regional_weather.py --cloud cb --weather storm --tier High --dry-run
    python3 preview_regional_weather.py --eye 34 68.9 -6 --flight 68.9 192 225 255 --pitch 0 --profile-gpu
    python3 preview_regional_weather.py --tier RasterHigh --eye -80 209 -98 --yaw -46 --pitch 8 --freeze-time --frames 16

One launch uses one cloud, weather and quality selection. Negative MC pitch looks
up. Shots land in clean/frame_*.png under a new, isolated output directory.
"""

import argparse
import csv
from io import StringIO
import math
import os
from pathlib import Path
import re
import shlex
import signal
from statistics import median
import struct
import subprocess
import sys
import tempfile
import time

import bench_sky_lake as lake
from bridge_v27_replay import BridgeReplay, VERSION, frame, frames
import validate_weather_data as weather


PROJECT = Path(__file__).resolve().parents[1]
CLOUDS = ("auto", "humilis", "congestus", "sc", "ac", "ns", "cb", "ci", "clear", "legacy")
TIERS = ("Performance", "Balanced", "High", "Ultra", "Cinematic", "RasterHigh")
EYE = (34.0, 68.9, -6.0)
FPS = 24
SETTLE = 30
SAMPLES = 40
GPU_METRICS = ("GPUTime", "GPU/VolumetricCloud", "GPU/Basepass", "GPU/VolumetricCloudShadow",
               "GPU/VolCloudReconstruction", "GPU/VolCloudComposeOverScene", "GPU/SkyAtmosphere",
               "GPU/VolumetricFog", "GPU/Fog")
FRAME_METRICS = ("FrameTime", "GameThreadTime", "RenderThreadTime", "RHIThreadTime")
SYNC_FIELDS = ("FrameSyncMode", "RhiOverlapConfigured")
CYCLONES = ("auto", "off", "depression", "typhoon", "mature", "decay")
PROFILE_STATE = ("CloudView", "CloudShadow", "CloudStep", "CloudMode", "CloudDistance",
                 "Travel", "Sections", "Pending", "VoxelGI", "LumenGI", "PureRaster")
ADAPTIVE_FIELDS = ("CloudView", "CloudShadow", "CloudDistance")
VOLUME_FIELDS = ("CloudHeightKm", "CloudTraceKm", "CloudCachedLight", "CloudLocalVolumes", "CloudCyclone")
STORM_FIELDS = ("PressurePa", "EastMps", "NorthMps", "Up8250Mps", "Rain", "PrecipitationWeight")


def expects_fixture(args, eye):
    # In the unoccluded part of the fixture the material must be resident.
    # Visibility may fade naturally near the radius or behind a roof.
    return (getattr(args, "valley", False) and args.local != 0 and args.cloud == "auto"
            and math.dist(eye, getattr(args, "valley_at", None) or (-58., 231., -72.)) < 390.)


def arguments():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("-VoxCloud", "--cloud", choices=CLOUDS, default="auto")
    parser.add_argument("-VoxCloudSeed", "--seed", type=int, default=0)
    parser.add_argument("-VoxWeather", "--weather", choices=("live", "clear", "rain", "storm"), default="live",
                        help="Live feeds rain for ns, a storm for cb, and clear weather otherwise.")
    parser.add_argument("--tier", choices=TIERS, default="High")
    parser.add_argument("--graphics", type=Path, help="Copy graphics overrides from a minecraftue-graphics.txt for a matched replay.")
    parser.add_argument("--layers", type=int, choices=(1, 2, 3), help="Override this preview's layer count.")
    parser.add_argument("--coverage", type=float, default=0.5, help="Auto fair-weather coverage, 0..1.")
    parser.add_argument("--mid", type=float, default=1.0, help="Auto middle cloud density, 0..2.")
    parser.add_argument("--cirrus", type=float, default=1.0, help="Ice opacity multiplier, 0..4.")
    parser.add_argument("--lod", type=int, choices=(0, 1, 2), default=1,
                        help="Volume detail by distance: 0 reference, 1 automatic, 2 earlier falloff.")
    parser.add_argument("--cloud-scale", type=int, metavar="PERCENT",
                        help="Optional 0..100 volumetric sampling budget. Zero disables the volume.")
    parser.add_argument("--cloud-mode", type=int, choices=(3,),
                        help="Native VRT 3 is the only supported cloud mode.")
    parser.add_argument("--adaptive", type=int, choices=(0, 1, 2),
                        help="0 fixed, 1 clear saved mode/scale in the copy, 2 preview automatic over manual values without editing them. Zero scale stays off.")
    parser.add_argument("--cloud-target-ms", type=float, help="Target whole-frame GPU ms, 4 to 100. Default follows the game.")
    parser.add_argument("--near-filter", type=float, help="Near-field footprint multiplier (0 to 3).")
    parser.add_argument("--near-range-km", type=float, help="Trace limit inside an ordinary cloud in profile km, 8..50.")
    parser.add_argument("--cloud-light", choices=("auto", "trace", "map"), default="auto",
                        help="Prefer native cloud shadow maps or secondary light rays for an A/B test.")
    parser.add_argument("--cloud-async", type=int, choices=(0, 1), help="Allow native async cloud scheduling if supported.")
    parser.add_argument("--scale-mode", type=int, choices=(0, 1),
                        help="1 true metres ASL (default), 0 compressed Y192 deck for regression testing.")
    parser.add_argument("--ozone", type=int, choices=(0, 1), help="0 art direction, 1 UE ozone coefficients at 25 km ASL.")
    parser.add_argument("--wind-mps", type=float, help="Horizontal wind at the weather epoch in m/s, 0..60.")
    parser.add_argument("--local", type=int, choices=(0, 1), help="Enable bounded low clouds at real scale (default on).")
    parser.add_argument("--valley", action="store_true", help="Fly through a reproducible patch at MC (-58,231,-72).")
    parser.add_argument("--valley-at", type=int, nargs=3, metavar=("X", "Y", "Z"),
                        help="Enable the valley fixture and move its centre to MC block coordinates.")
    parser.add_argument("--cyclone", choices=CYCLONES, default="auto",
                        help="Force a visual storm stage centred at MC (0,0) at clock 120, or leave the rare event on auto.")
    parser.add_argument("--cyclone-latitude", type=float, default=18., help="Latitude for the forced storm, -60..60.")
    parser.add_argument("--cyclone-chance", type=float, help="Optional probability per eligible regional weather window, 0..1.")
    parser.add_argument("--output", "-o", type=Path, help="New directory, defaults to a private temporary folder.")
    parser.add_argument("--width", type=int, default=1600, help="16:9 viewport width in pixels.")
    parser.add_argument("--height", type=int, help="Set a specific window height instead of deriving it from 16:9.")
    parser.add_argument("--eye", type=float, nargs=3, metavar=("X", "Y", "Z"), default=EYE, help="MC eye position in blocks.")
    parser.add_argument("--flight", type=float, nargs="+", metavar="Y", help="Replace eye Y with each altitude, trying every pitch there.")
    parser.add_argument("--pitch", type=float, nargs="+", default=[-20.0], help="One or more MC pitch angles.")
    parser.add_argument("--yaw", type=float, default=84.0)
    parser.add_argument("--fov", type=float, default=68., help="Vertical field of view in degrees, 15..120.")
    parser.add_argument("--survey", action="store_true", help="Keep the ordinary sky above the orbit transition in this replay.")
    parser.add_argument("--sun", type=float, default=0.52, help="MC sun angle in radians from noon.")
    parser.add_argument("--clock", type=float, default=120.0, help="First frame's atmosphere time in seconds.")
    parser.add_argument("--warmup", type=int, default=96)
    parser.add_argument("--frames", type=int, default=1, help="Consecutive captures per angle.")
    parser.add_argument("--freeze-time", action="store_true", help="Freeze the weather after warmup for a temporal comparison.")
    parser.add_argument("--move", type=float, nargs=3, metavar=("DX", "DY", "DZ"),
                        help="Displacement per captured frame, in blocks. Resets at each view.")
    parser.add_argument("--turn", type=float, nargs=2, metavar=("YAW", "PITCH"),
                        help="Rotation per captured frame in degrees. Resets at each view.")
    parser.add_argument("--hold-frames", type=int, default=0,
                        help="After frozen-time movement, capture the final pose for 16+ extra frames to measure trails.")
    parser.add_argument("--profile-gpu", action="store_true",
                        help="Per view, settle 30 frames, time 40 without readback, then capture one PNG. Writes frames.csv and gpu-medians.csv.")
    parser.add_argument("--profile-frames", type=int, default=SAMPLES,
                        help="Number of no-readback samples per view (default 40). Increase for sustained load/recovery.")
    # On a cold Metal cache the two volume materials can take over ten
    # minutes to compile before the bridge starts accepting connections.
    parser.add_argument("--timeout", type=int, default=1800, help="Startup and capture deadline in seconds (default 1800).")
    parser.add_argument("--window", action="store_true", help="Show the game window instead of offscreen rendering.")
    parser.add_argument("--dry-run", action="store_true", help="Encode and inspect the replay without files or UE.")
    args = parser.parse_args()
    # Leave the actual default to the game. A no-override capture must
    # exercise startup and preference loading, including old settings files.
    args.scale_override = args.scale_mode
    if args.scale_mode is None:
        args.scale_mode = 1
    if not 0 <= args.seed <= 65535:
        parser.error("seed must be in 0..65535")
    if args.cloud_scale is not None and not 0 <= args.cloud_scale <= 100:
        parser.error("cloud-scale must be in 0..100")
    if args.cloud_target_ms is not None and not 4 <= args.cloud_target_ms <= 100:
        parser.error("cloud-target-ms must be in 4..100")
    if args.near_filter is not None and not 0 <= args.near_filter <= 3:
        parser.error("near-filter must be in 0..3")
    if args.near_range_km is not None and not 8 <= args.near_range_km <= 50:
        parser.error("near-range-km must be in 8..50")
    if args.wind_mps is not None and not 0 <= args.wind_mps <= 60:
        parser.error("wind-mps must be in 0..60")
    if args.valley_at:
        x, y, z = args.valley_at
        if abs(x) > 30_000_000 or abs(z) > 30_000_000 or not -64 <= y <= 1200:
            parser.error("valley-at requires |X|, |Z| <= 30000000 and Y in -64..1200")
        args.valley = True
    if (args.local or args.valley) and args.scale_mode != 1:
        parser.error("local clouds need --scale-mode 1")
    if not -60 <= args.cyclone_latitude <= 60:
        parser.error("cyclone-latitude must be in -60..60")
    if args.cyclone_chance is not None and not 0 <= args.cyclone_chance <= 1:
        parser.error("cyclone-chance must be in 0..1")
    if args.cyclone in CYCLONES[2:] and (args.cloud != "auto" or args.cloud_scale == 0):
        parser.error("a forced cyclone requires --cloud auto and a volume budget")
    if args.move and (args.frames < 2 or not all(math.isfinite(x) for x in args.move)):
        parser.error("move needs finite coordinates and at least two frames")
    if args.turn:
        dyaw, dpitch = args.turn
        if args.frames < 2 or not all(math.isfinite(x) for x in args.turn):
            parser.error("turn needs finite angles and at least two frames")
        if abs(dyaw) > 180 or any(abs(p + dpitch * (args.frames - 1)) > 89 for p in args.pitch):
            parser.error("turn needs at most 180 degrees of yaw per frame and pitch in -89..89")
    if args.hold_frames and (args.hold_frames < 16 or not args.freeze_time or
                             not (any(args.turn or ()) or any(args.move or ()))):
        parser.error("--hold-frames needs 16 or more frames, --freeze-time and a nonzero --turn or --move")
    if not 15 <= args.fov <= 120:
        parser.error("fov must be in 15..120 degrees")
    if not (0 <= args.coverage <= 1 and 0 <= args.mid <= 2 and 0 <= args.cirrus <= 4):
        parser.error("expected coverage in 0..1, mid in 0..2 and cirrus in 0..4")
    if not 320 <= args.width <= 7680 or (args.height is None and args.width % 16):
        parser.error("width must be in 320..7680 and a multiple of 16 unless --height is set")
    if args.height is None:
        args.height = args.width * 9 // 16
    if not 180 <= args.height <= 4320:
        parser.error("height must be in 180..4320")
    if not all(math.isfinite(v) for v in (*args.eye, *(args.flight or ()))):
        parser.error("eye and flight coordinates must be finite")
    if not 1 <= args.profile_frames <= 36000 or (not args.profile_gpu and args.profile_frames != SAMPLES):
        parser.error("profile-frames needs --profile-gpu and a value between 1 and 36000")
    if args.profile_gpu and args.frames != 1:
        parser.error("--profile-gpu captures exactly one PNG per view, use --frames 1")
    if not all(-89 <= pitch <= 89 for pitch in args.pitch) or not -360 <= args.yaw <= 360:
        parser.error("pitch must be in -89..89 and yaw in -360..360")
    if not -math.tau <= args.sun <= math.tau or not 0 <= args.clock <= 86400:
        parser.error("sun must be within one revolution and clock in 0..86400")
    if min(args.frames, args.warmup, args.timeout) < 1:
        parser.error("frames, warmup and timeout must be positive")
    return args


def cameras(args):
    x, y, z = args.eye
    return [((x, height, z), pitch) for height in (args.flight or [y]) for pitch in args.pitch]


def replay(args):
    # Match validate_fab_atmosphere's v30 lake and precipitation profile without
    # importing its Windows launcher or image-analysis dependencies.
    yield weather.world(1)
    yield frame(16, struct.pack(">BHBBB", 16, 0, 0, 2, 4))
    yield lake.build_atlases()
    sections, heights, lights = lake.build_scene()
    for key, buckets in sections.items():
        yield lake.encode_section(*key, buckets, VERSION) + lake.encode_lights(1, *key, lights.get(key, ()))
    for (cx, cz), cells in heights.items():
        water = []
        for i, cell in enumerate(cells):
            floor = lake.terrain_height(cx * 16 + i % 16, cz * 16 + i // 16)
            water.append(lake.water_column(63.88, min(31, 63 - floor), sky=(cell & 2047) == 128)
                         if floor < 63 else lake.water_column())
        yield lake.encode_water_grid(1, cx, cz, water)
        yield lake.encode_chunk_precip(1, cx, cz, [(cell & 2047) | 0x5000 for cell in cells])

    yield frame(15, struct.pack(">I", 1))
    eye, initial_pitch = cameras(args)[0]
    yaw, pitch = map(math.radians, (args.yaw, initial_pitch))
    direction = (-math.sin(yaw) * math.cos(pitch), -math.sin(pitch), math.cos(yaw) * math.cos(pitch))
    yield lake.camera_frame(1, VERSION, eye, direction)
    mode = {"ns": "rain", "cb": "storm"}.get(args.cloud, "clear") if args.weather == "live" else args.weather
    rain = {"clear": 0.0, "rain": 0.8, "storm": 1.0}[mode]
    flags = weather.WORLD_WEATHER | 16  # Known sky light, above ground.
    if rain:
        flags |= weather.RAINING
    if mode == "storm":
        flags |= weather.THUNDERING
    state = bytearray(weather.environment(1, args.clock, rain=rain, local_rain=rain,
                                          thunder=float(mode == "storm"), flags=flags))
    struct.pack_into(">f", state, 13, args.sun)
    yield bytes(state)  # BridgeReplay expands the legacy environment body to v30.


def trajectory(args, poses=None, *, start_index=0):
    data = StringIO()
    writer = csv.writer(data, lineterminator="\n")
    shots = []
    index = start_index
    for view, (eye, pitch) in enumerate(cameras(args) if poses is None else poses):
        # The first view has the shot engine's own warmup. Settle history on cuts.
        settle = 2 * FPS if view else 0
        if args.freeze_time or args.move or args.turn:
            settle = 2 * FPS
        if args.profile_gpu:
            settle = SETTLE + args.profile_frames
        for step in range(settle + args.frames + args.hold_frames):
            capture = step >= settle
            offset = min(max(0, step - settle), args.frames - 1)
            position = [v + offset * delta for v, delta in zip(eye, args.move)] if args.move else eye
            yaw = args.yaw + offset * args.turn[0] if args.turn else args.yaw
            tilt = pitch + offset * args.turn[1] if args.turn else pitch
            seconds = 0 if args.profile_gpu or args.freeze_time else index / FPS
            writer.writerow((index, seconds, *position, yaw, tilt, args.fov, 0, 0, 0,
                             args.coverage, args.mid, args.cirrus, 2000, 9000, 100, 1, 1, 1, int(capture)))
            if capture:
                shots.append(f"clean/frame_{index:05d}.png")
            index += 1
    return data.getvalue(), shots


def check_png(path, width, height):
    with path.open("rb") as png:
        header = png.read(24)
        png.seek(-12, os.SEEK_END)
        if (header[:8] != b"\x89PNG\r\n\x1a\n" or png.read(8)[4:] != b"IEND" or
                struct.unpack(">II", header[16:24]) != (width, height)):
            raise RuntimeError(f"Incomplete PNG or unexpected dimensions: {path}")


def timing_stats(sample, view):
    stats = {}
    for metric in (*GPU_METRICS, *FRAME_METRICS):
        if metric not in sample[0]:
            stats[metric] = "N/A"  # An isolated ice view may never run a volume pass.
            continue
        values = [row[metric] for row in sample]
        if any(not math.isfinite(v) or v < 0 or (metric == "GPUTime" and v == 0) for v in values):
            raise ValueError(f"Invalid {metric} sample at view {view}")
        stats[metric] = round(median(values), 6)
        key = "GpuP95Ms" if metric == "GPUTime" else metric + "P95Ms"
        if metric == "GPUTime":
            stats["GpuSeconds"] = round(sum(values) * .001, 6)
        stats[key] = sorted(values)[math.ceil(.95 * len(sample)) - 1]
    return stats


def gpu_medians(args, source, adaptive=False, poses=None, pass_index=1, variant=None, groups=None):
    # UE adds GPU scopes lazily. The final header covers all rows including
    # those from before the last column was added. McShot indices are 1-based.
    samples = args.profile_frames
    length = SETTLE + samples + 1
    raw = list(csv.reader(source))
    if len(raw) < 3 or not raw[-1] or raw[-1][0] != "[HasHeaderRowAtEnd]":
        raise ValueError("Missing UE CSV footer, frames.csv is incomplete")
    columns = {name: i for i, name in enumerate(raw[-2])}
    required = ["GPUTime"] + ["McShot/" + key for key in ("Pass", "Index", "Readback", *PROFILE_STATE)]
    if variant or getattr(args, "valley", False):
        required.extend("McShot/" + key for key in VOLUME_FIELDS)
    if variant in ("preview", "saved"):
        # Fixed and automatic sampling can both use VRT mode 0 and a cached
        # shadow map. Verify the active controller on every measured frame.
        required.append("McShot/CloudBudgetLevel")
    compare_rhi = variant == "rhi" or getattr(args, "frame_sync", None) == 2
    if compare_rhi:
        required.extend("McShot/" + key for key in SYNC_FIELDS)
        required.extend(FRAME_METRICS[:3])  # Single-thread fallback may omit RHIThreadTime.
    if getattr(args, "cyclone", None) in CYCLONES[2:]:
        required.extend("McStorm/" + key for key in STORM_FIELDS)
    missing = set(required) - columns.keys()
    if missing:
        raise ValueError(f"Missing GPU profile fields: {sorted(missing)}")
    optional = [key for key in (*VOLUME_FIELDS, "CloudBudgetLevel", "CloudNearBand", "MinEV", "MaxEV", "CloudIce", "CloudMapMax",
                                "CloudSkyAOMax", "CloudAsyncAllowed", "CloudAsyncPreferred", *SYNC_FIELDS)
                if "McShot/" + key in columns]
    storm = ["McStorm/" + key for key in STORM_FIELDS if "McStorm/" + key in columns]
    keys = set(required) | {"McShot/" + key for key in optional} | set(storm)
    keys.update(set((*GPU_METRICS, *FRAME_METRICS)) & columns.keys())
    rows = []
    for raw_row in raw[1:-2]:
        pos = columns["McShot/Pass"]
        if pos >= len(raw_row) or not float(raw_row[pos] or 0):
            continue  # UE's pass-level warmup and profiler flush.
        if variant and float(raw_row[pos]) != pass_index:
            continue
        row = {key: float(raw_row[columns[key]] or 0) if columns[key] < len(raw_row) else 0 for key in keys}
        i = len(rows)
        if row["McShot/Pass"] != pass_index or row["McShot/Index"] != i + 1:
            raise ValueError(f"Unexpected pass or non-contiguous McShot index at row {i + 1}")
        if row["McShot/Readback"] != ((i + 1) % length == 0):
            raise ValueError(f"Unexpected GPU readback at McShot index {i + 1}")
        rows.append(row)

    poses = cameras(args) if poses is None else poses
    if len(rows) != len(poses) * length:
        raise ValueError(f"Expected {len(poses) * length} shot rows, got {len(rows)}")
    result = []
    baseline = {key: rows[SETTLE]["McShot/" + key] for key in PROFILE_STATE}
    for view, ((x, y, z), pitch) in enumerate(poses):
        start = view * length + SETTLE
        sample = rows[start:start + samples]
        state = baseline.copy()
        for key, expected in baseline.items():
            if adaptive and key in ADAPTIVE_FIELDS:
                values = [row["McShot/" + key] for row in sample]
                if not all(math.isfinite(v) and v > 0 for v in values):
                    raise ValueError(f"Invalid adaptive {key} at view {view + 1}")
                state[key] = median(values)
                state[key + "Min"] = min(values)
                state[key + "Max"] = max(values)
                state[key + "Changes"] = sum(a != b for a, b in zip(values, values[1:]))
                continue
            if any(row["McShot/" + key] != expected for row in sample):
                raise ValueError(f"McShot/{key} changed in or between measured windows at view {view + 1}")
        if baseline["Sections"] <= 0 or baseline["Pending"]:
            raise ValueError(f"Terrain not settled at view {view + 1}")
        stats = dict(view=view + 1, x=x, y=y, z=z, yaw=args.yaw, pitch=pitch,
                     first_index=start + 1, last_index=start + samples, samples=samples, **state)
        for key in optional:
            values = [row["McShot/" + key] for row in sample]
            if key == "CloudBudgetLevel" and variant in ("preview", "saved"):
                expected = (0, 1, 2) if variant == "preview" else (-1,)
                if any(level not in expected for level in values):
                    raise ValueError(f"Wrong cloud budget controller in pass {pass_index} ({variant})")
            if variant and key in VOLUME_FIELDS and min(values) != max(values):
                raise ValueError(f"{key} changed during pass {pass_index}, view {view + 1}")
            if key == "CloudLocalVolumes" and expects_fixture(args, (x, y, z)) and min(values) != 1:
                raise ValueError("Local fixture missing during timed frames. Check fog and shader warmup.")
            stats[key] = median(values)
        if compare_rhi:
            configured = stats["RhiOverlapConfigured"]
            expect = 2 if variant == "rhi" and configured else 0
            if configured not in (0, 1) or any(row["McShot/RhiOverlapConfigured"] != configured or
                                               row["McShot/FrameSyncMode"] != expect for row in sample):
                raise ValueError(f"Wrong frame sync in pass {pass_index} ({variant})")
            if configured and "RHIThreadTime" not in columns:
                raise ValueError("Missing RHI timing on the threaded path")
        for key in storm:
            stats[key] = median(row[key] for row in sample)
        if getattr(args, "cyclone", None) in CYCLONES[2:]:
            stage = CYCLONES.index(args.cyclone) - 1
            if any(row.get("McShot/CloudCyclone") != stage or not 80000 < row["McStorm/PressurePa"] < 110000
                   for row in sample):
                raise ValueError(f"Missing or invalid forced storm during timed frames at view {view + 1}")
        if variant:
            stats.update(pass_index=pass_index, variant=variant)
            if (bool(stats["CloudHeightKm"]) != (variant != "off") or stats["CloudCyclone"] or
                    bool(stats["CloudLocalVolumes"]) != (variant == "local") or
                    (variant == "noice" and stats.get("CloudIce") != 0) or
                    (variant == "fullmap" and stats.get("CloudMapMax", 0) < 512) or
                    (variant == "serial" and (stats.get("CloudAsyncAllowed") != 0 or
                                               stats.get("CloudAsyncPreferred") != 0)) or
                    (variant == "auto" and stats.get("CloudIce", 1) <= 0) or
                    (variant != "off" and stats["CloudMode"] != 3) or
                    (variant in ("off", "trace", "fixed") and stats["CloudCachedLight"])):
                raise ValueError(f"Unexpected effective cloud settings in pass {pass_index} ({variant})")
        stats.update(timing_stats(sample, view + 1))
        if groups is not None:
            groups.setdefault((view + 1, variant), []).extend(sample)
        result.append(stats)
    return result


def timing_warnings(stats):
    """Flag unstable windows without discarding a slow frame or trimming the tail."""
    groups = {}
    for row in stats:
        groups.setdefault((row["view"], row.get("variant", "")), []).append(row)
    for (view, variant), rows in groups.items():
        low, high = min(r["GPUTime"] for r in rows), max(r["GPUTime"] for r in rows)
        tail = max(r["GpuP95Ms"] / r["GPUTime"] for r in rows)
        drift = high / low
        if tail > 1.4 or drift > 1.15:
            yield dict(view=view, variant=variant, windows=len(rows), max_p95_over_median=round(tail, 3),
                       slow_over_fast_median=round(drift, 3))


def report_gpu(args, out, adaptive, poses=None, variants=None):
    stats = []
    groups = {} if variants else None
    with (out / "frames.csv").open(encoding="utf-8-sig", newline="") as source:
        for i, variant in enumerate(variants or [None], 1):
            source.seek(0)
            stats.extend(gpu_medians(args, source, adaptive, poses, i, variant, groups))
    fixed = [key for key in PROFILE_STATE if not key.startswith("Cloud")]
    if any(any(row[key] != stats[0][key] for key in fixed) for row in stats):
        raise ValueError("Terrain, travel or lighting changed between comparison passes")
    if variants:
        if "rhi" in variants:
            if any(row["RhiOverlapConfigured"] != stats[0]["RhiOverlapConfigured"] for row in stats):
                raise ValueError("RHI overlap eligibility changed during capture")
            print("RHI overlap configured." if stats[0]["RhiOverlapConfigured"] else
                  "RHI overlap unavailable. Both conditions used full frame synchronization.")
        for row in stats:
            reference = stats[row["view"] - 1]
            for key in ("MinEV", "MaxEV"):
                if key in row and not math.isclose(row[key], reference[key], abs_tol=.01):
                    raise ValueError(f"{key} changed between passes at view {row['view']}")
        # Percentiles of the union, never averages of the pass percentiles.
        paired = []
        for (view, variant), samples in groups.items():
            pose = {key: stats[view - 1][key] for key in ("view", "x", "y", "z", "yaw", "pitch")}
            paired.append(dict(**pose, variant=variant, samples=len(samples), **timing_stats(samples, view)))
        with (out / "gpu-paired.csv").open("w", newline="") as dest:
            writer = csv.DictWriter(dest, fieldnames=paired[0].keys())
            writer.writeheader()
            writer.writerows(paired)
        print(out / "gpu-paired.csv")
    with (out / "gpu-medians.csv").open("w", newline="") as dest:
        writer = csv.DictWriter(dest, fieldnames=stats[0].keys())
        writer.writeheader()
        writer.writerows(stats)
    alerts = list(timing_warnings(stats))
    with (out / "gpu-warnings.csv").open("w", newline="") as dest:
        writer = csv.DictWriter(dest, fieldnames=["view", "variant", "windows", "max_p95_over_median",
                                                  "slow_over_fast_median"])
        writer.writeheader()
        writer.writerows(alerts)
    if alerts:
        print(f"Warning: {len(alerts)} unstable timing groups. All samples kept. See {out / 'gpu-warnings.csv'}.")
    print(f"Scene controls stable across {len(stats)} views: " + " ".join(f"{key}={stats[0][key]}" for key in fixed))
    for row in stats:
        print(f"Y={row['y']} pitch={row['pitch']} median ms ({args.profile_frames} frames): " +
              " ".join(f"{key}={row[key]}" for key in GPU_METRICS))
    print(out / "gpu-medians.csv")


def graphics_settings(args):
    # Match the player's non-cloud settings in a private replay. Explicit
    # test controls take precedence irrespective of the file's line order.
    overrides = {"cloudBackend": 0, "weatherBackend": 0, "dynamicRes": 0}
    for key, value in (("cloudLayers", args.layers), ("cloudScale", args.cloud_scale),
                       ("highVisualOneFrameThreadLag", getattr(args, "frame_sync", None))):
        if value is not None:
            overrides[key] = value
    lines = []
    if args.graphics:
        exclude = {key.lower() for key in overrides}
        if args.adaptive == 1:
            exclude.update(("cloudscale", "cloudrendermode"))
        for line in args.graphics.expanduser().read_text(encoding="utf-8-sig").splitlines():
            if line.partition("=")[0].strip().lower() not in exclude:
                lines.append(line)
    lines.extend(f"{key}={value}" for key, value in overrides.items())
    return "\n".join(lines) + "\n"


def run_editor(args, out, packets):
    engine = Path(os.environ.get("UE_ROOT", Path.home() / "Downloads/UnrealEngine-5.8.4-release")).expanduser().resolve() / "Engine"
    editor = engine / "Binaries/Mac/UnrealEditor.app/Contents/MacOS/UnrealEditor"
    ready = out / "ready.txt"
    quality = out / "minecraftue-quality.txt"
    quality.write_text(args.tier + "\n", encoding="ascii")
    (out / "minecraftue-graphics.txt").write_text(graphics_settings(args), encoding="utf-8")
    (out / "shot.ini").write_text(
        f"Trajectory={out / 'views.csv'}\nOutputDir={out}\nWarmupFrames={args.warmup}\nReadySeconds=2\n"
        f"BaseClock={args.clock}\nFixedFps={FPS}\nPasses=clean\nRequireClipmap=0\nWriteRaw=0\nWritePng=1\n"
        f"ProfileGpu={int(args.profile_gpu)}\nRequireLocalVolume={int(expects_fixture(args, cameras(args)[0][0]))}\n",
        encoding="utf-8")
    # Keep the selected preset's normal GI and cloud sampling. Use the same
    # probe overlay and frozen material timing as run_voxel_gi_metal.sh visual.
    env = os.environ.copy()
    env["MCUE_READY_FILE"] = str(ready)
    env["MCUE_METAL_PROBE_DIR"] = subprocess.check_output(
        ["bash", PROJECT / "EnginePatches/PrepareMetalProbes.sh", engine, out], text=True).strip()
    exec_cmds = "r.Test.OverrideTimeMaterialExpressions 12,t.MaxFPS 0,r.VSync 0,r.DynamicRes.OperationMode 0,r.OneFrameThreadLag 0"
    exec_cmds += f",mcue.Clouds.RegionalLOD {args.lod}"
    exec_cmds += f",mcue.Weather.Cyclone {CYCLONES.index(args.cyclone) - 1}"
    if args.cyclone in CYCLONES[2:]:
        exec_cmds += f",mcue.Weather.CycloneLatitude {args.cyclone_latitude}"
    if args.cyclone_chance is not None:
        exec_cmds += f",mcue.Weather.CycloneChance {args.cyclone_chance}"
    if args.ozone is not None:
        exec_cmds += f",mcue.Atmosphere.Ozone {args.ozone}"
    if args.survey:
        exec_cmds += ",mcue.Space.Enable 0"
    if args.valley_at:
        for axis, value in zip("XYZ", args.valley_at):
            exec_cmds += f",mcue.Clouds.Valley{axis} {value}"
    for name, value in (("ScaleMode", args.scale_override), ("WindMps", args.wind_mps),
                        ("Local", args.local), ("Valley", int(args.valley)),
                        ("NearRangeKm", args.near_range_km), ("LightMode", ("auto", "trace", "map").index(args.cloud_light) - 1),
                        ("Adaptive", None if args.adaptive == 2 else args.adaptive), ("TargetMs", args.cloud_target_ms),
                        ("NearFilter", args.near_filter), ("AsyncCompute", args.cloud_async)):
        if value is not None:
            exec_cmds += f",mcue.Clouds.{name} {value}"
    if args.profile_gpu:
        exec_cmds += ",r.GPUCsvStatsEnabled 1"
    cmd = [str(editor), str(PROJECT / "MinecraftUEViewer.uproject"), "-game", "-windowed", "-ForceRes",
           f"-ResX={args.width}", f"-ResY={args.height}", "-unattended", "-nosound", "-noraytracing",
           "-NoSplash", "-NoLiveCoding", "-NoCrashDialog", "-NoScreenMessages", "-BridgeHideDebugPanel",
           "-NoEnginePlugins", "-EnablePlugins=ProceduralMeshComponent,Niagara,EnhancedInput,MinecraftAnvil,MinecraftVoxelClipmap",
           f"-UserDir={out / 'profile'}", f"-ABSLOG={out / 'ue.log'}", f"-BridgeShotConfig={out / 'shot.ini'}",
           f"-BridgeQualityFile={quality}", f"-BridgeAtlasCacheRoot={out / 'atlas'}",
           f"-VoxCloud={args.cloud}", f"-VoxWeather={args.weather}", f"-VoxCloudSeed={args.seed}",
           f"-ExecCmds={exec_cmds}"]
    if args.adaptive == 2:
        cmd.append("-VoxCloudAdaptive=preview")
    if args.profile_gpu:
        cmd.extend(["-csvCategories=RHI", "-csvCompression=0"])
    if not args.window:
        cmd.append("-RenderOffscreen")
    (out / "command.txt").write_text(shlex.join(sys.argv) + "\n" + shlex.join(cmd) + "\n", encoding="utf-8")
    deadline = time.monotonic() + args.timeout
    with (out / "viewer.log").open("wb") as log:
        process = subprocess.Popen(cmd, cwd=PROJECT, env=env, stdout=log, stderr=subprocess.STDOUT)
        try:
            def check():
                if process.poll() is not None or (out / "INVALID.txt").exists():
                    raise RuntimeError(f"UE exited or rejected the shot. See {out / 'ue.log'}")
                if time.monotonic() >= deadline:
                    raise TimeoutError(f"Preview timed out. See {out / 'ue.log'}")

            while not ready.exists():
                check()
                time.sleep(0.2)
            pid, version, port = map(int, ready.read_text().split())
            if pid != process.pid or version != VERSION:
                raise RuntimeError(f"Unexpected bridge PID or protocol: {pid} v{version}")
            with BridgeReplay(port, timeout=min(120, args.timeout)) as bridge:
                for packet in packets:
                    check()
                    bridge.sendall(packet)
                print("Lake and weather sent, waiting for UE shots.", flush=True)
                done = out / "DONE.txt"
                while not done.exists():
                    try:
                        bridge.receive(0.1)
                    except ConnectionError:
                        # A fast clean exit closes the socket just after writing DONE.
                        if not done.exists():
                            raise
                    if not done.exists():
                        check()
            if process.wait(timeout=60) != 0:
                raise RuntimeError(f"UE did not exit cleanly. See {out / 'ue.log'}")
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


def main():
    args = arguments()
    if VERSION != 30:
        raise RuntimeError("Review lake encoding before changing the v30 protocol.")
    packets = list(replay(args))
    views, shots = trajectory(args)
    if args.dry_run:
        kinds = [kind for packet in packets for kind, _ in frames(packet)]
        if not {2, 5, 6, 11, 15, 16, 24, 25, 35}.issubset(kinds):
            raise RuntimeError("Incomplete lake replay")
        rows = list(csv.reader(StringIO(views)))
        if any(len(row) != 21 for row in rows) or sum(int(row[-1]) for row in rows) != len(shots):
            raise RuntimeError("Invalid shot trajectory")
        print(f"v{VERSION} {kinds.count(2)} sections, {kinds.count(35)} precipitation grids, "
              f"{args.tier} {args.cloud} {args.weather} seed={args.seed}, {len(shots)} PNGs")
        if args.profile_gpu:
            print(f"{len(rows)} trajectory rows. Each view: {SETTLE} settling + {args.profile_frames} GPU samples + one readback.")
        for eye, pitch in cameras(args):
            print(f"eye={eye} yaw={args.yaw} pitch={pitch}")
        print(*shots, sep="\n")
        return
    if sys.platform != "darwin":
        raise RuntimeError("This launcher requires macOS and a built MinecraftUEViewerEditor target.")
    # Unwind run_editor's finally block if a supervising process stops the preview.
    def stop(signum, _frame):
        raise SystemExit(128 + signum)

    signal.signal(signal.SIGTERM, stop)
    if args.output:
        out = args.output.expanduser().resolve()
        out.mkdir(parents=True, exist_ok=False)
    else:
        out = Path(tempfile.mkdtemp(prefix=f"vox-{args.cloud}-")).resolve()
    print(out, flush=True)
    (out / "views.csv").write_text(views, encoding="ascii")
    run_editor(args, out, packets)
    selection = f"RegionalWeather cloud={args.cloud} weather={args.weather} seed={args.seed}"
    log = (out / "ue.log").read_text(errors="replace")
    if selection not in log:
        raise RuntimeError("Regional selection unconfirmed. Verify the compiled editor module and UE log.")
    if re.search(r"Failed to compile Material.*(?:M_CloudStudy|M_CloudShadowMap|M_CirrusSky|M_LocalCloud)|LogShaderCompilers: Error:", log, re.I):
        raise RuntimeError("UE reported shader errors, see ue.log.")
    routes = re.findall(r"RegionalCloud active=(\d) mode=(-?\d+) layers=(\d) tier=(\d) volume=(\d) ice=(\d) plane=(\d)", log)
    if not routes:
        raise RuntimeError("No effective cloud route in UE log.")
    active, mode, layers, tier, volume, ice, plane = map(int, routes[-1])
    expected = CLOUDS.index(args.cloud) if args.cloud != "legacy" else -1
    if mode != expected or active != (expected >= 0) or (args.layers and layers != args.layers):
        raise RuntimeError(f"Unexpected effective cloud route {routes[-1]}.")
    if 1 <= mode <= 6 and (not volume or ice or plane):
        raise RuntimeError("Isolated volume disabled. Use a preset with volume sampling enabled.")
    if mode in (7, 8) and (volume or plane or ice != (mode == 7)):
        raise RuntimeError("Unexpected clouds in the isolated ice/clear view.")
    if mode == 0 and (ice != (layers == 3) or volume == plane):
        raise RuntimeError("Auto layer routing inconsistent.")
    lod_log = re.findall(r"RegionalCloud active=.*? lod=(\d+)", log)
    if active and volume and (not lod_log or int(lod_log[-1]) != args.lod):
        raise RuntimeError(f"Volume LOD {args.lod} not confirmed. Check the built module and UE log.")
    print(f"Bound mode={mode} layers={layers} tier={tier} volume={volume} ice={ice} plane={plane} lod={args.lod}")
    effective = (out / "minecraftue-quality.txt.effective").read_text(encoding="utf-8-sig").split()
    if args.cyclone in CYCLONES[2:] and f"CloudCyclone={CYCLONES.index(args.cyclone) - 1}" not in effective:
        raise RuntimeError("Forced cyclone did not reach the cloud material.")
    if args.cyclone == "off" and "CloudCyclone=0" not in effective:
        raise RuntimeError("Unexpected cyclone in the disabled control.")
    if args.local == 0 and "CloudLocalVolumes=0" not in effective:
        raise RuntimeError("Unexpected local cloud in the disabled control.")
    if expects_fixture(args, cameras(args)[-1][0]) and "CloudLocalVolumes=1" not in effective:
        raise RuntimeError("Local fixture missing. Check the volumetric fog preset and shader warmup.")
    if f"QualityPreset={args.tier}" not in effective:
        raise RuntimeError("Requested quality not active, check minecraftue-quality.txt.effective.")
    if args.cloud_scale is not None and f"CloudSamples={args.cloud_scale * .01:.2f}" not in effective:
        raise RuntimeError("Requested cloud budget not active, check minecraftue-quality.txt.effective.")
    adaptive = "CloudAdaptive=1" in effective
    if args.adaptive == 2 and "mcue.Clouds.Adaptive=2" not in effective:
        raise RuntimeError("Adaptive preview not requested in the effective settings. Rebuild the viewer.")
    preview = args.adaptive == 2 and adaptive
    if volume and "r.VolumetricRenderTarget.Mode=3" not in effective:
        raise RuntimeError("Cloud mode not active, check minecraftue-quality.txt.effective.")
    manual = args.cloud_scale is not None
    if adaptive and (not (active and volume) or (manual and not preview)
                     or args.adaptive == 0):
        raise RuntimeError("Unexpected adaptive cloud route or a manual selection was overridden.")
    if ((args.adaptive == 2 or (args.adaptive == 1 and not manual)) and active and volume
            and args.tier in ("Balanced", "High", "RasterHigh", "Ultra") and not adaptive):
        raise RuntimeError("Adaptive sampling inactive. Use a realtime preset with both cloud controls following the preset.")
    if "CloudAsyncRequested=1" in effective and ("CloudAsyncRHI=1" not in effective or args.cloud_async == 0):
        raise RuntimeError("Async scheduling requested despite unsupported RHI or explicit opt-out.")
    if active and volume:
        if f"CloudScaleMode={args.scale_mode}" not in effective:
            raise RuntimeError("Requested main cloud scale did not take effect.")
        print(" ".join(item for item in effective if item.startswith((
            "CloudScaleMode=", "CloudBaseKm=", "CloudHeightKm=", "CloudTraceKm=", "CloudLocalVolumes=", "CloudCyclone=", "CloudCachedLight=",
            "CloudAdaptive=", "CloudBudgetLevel=", "CloudNearBand=", "CloudTargetMs=", "CloudAsync",
            "r.VolumetricRenderTarget.Mode=", "r.VolumetricCloud.ViewRaySampleMaxCount=",
            "r.VolumetricCloud.Shadow.ViewRaySampleMaxCount=", "mcue.Clouds.NearFilter="))))
    for name in shots:
        path = out / name
        check_png(path, args.width, args.height)
        print(path)
    if args.profile_gpu:
        report_gpu(args, out, adaptive)


if __name__ == "__main__":
    main()
