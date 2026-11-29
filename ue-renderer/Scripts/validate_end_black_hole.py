"""Render the End sky views and measure the native-resolution GPU frame delta.

    python ue-renderer/Scripts/validate_end_black_hole.py --path-tracing
    python ue-renderer/Scripts/validate_end_black_hole.py --shots-only

Uses the development viewer's normal v30 connection, screenshot request and RHI frame
timings. The geometry is a synthetic island fixture. No installed Minecraft save is used.
"""

import argparse
import csv
from datetime import datetime
import json
import math
import os
from pathlib import Path
import re
import shutil
import statistics
import struct
import subprocess
import time

from PIL import Image, ImageChops, ImageStat

from bench_sky_lake import TILE_SAND, build_atlases, encode_section
from bridge_v27_replay import BridgeReplay, VERSION, frame
from validate_water_p2 import request_capture, wait_image
from validate_water_v26 import Fixture


PROJECT = Path(__file__).resolve().parents[1]
SCENE = 1
SHELL_RADIUS_BLOCKS = 3000.0
YAW = math.radians(35.0)
TILT = math.radians(80.0)
NORMAL_YAW = math.radians(-113.0)
DISK_UP = (-math.sin(TILT) * math.sin(NORMAL_YAW), math.cos(TILT), math.sin(TILT) * math.cos(NORMAL_YAW))


def anchor_view(name, eye, fov, elevation=None):
    if elevation is None:
        return name, eye, (0, 1, 0), DISK_UP, fov
    return name, eye, (-math.sin(YAW), math.tan(math.radians(elevation)), math.cos(YAW)), (0, 1, 0), fov


# Under the shared sphere center, each observer's upward ray passes through the black hole.
ANCHOR_VIEW = anchor_view("01_main_island_anchor", (0, 64, 0), 55.0)
VIEWS = (
    ("01_main_island_zenith", (0, 64, 0), (0, 1, 0), (-math.cos(YAW), 0, -math.sin(YAW)), 126.0),
    ANCHOR_VIEW,
    anchor_view("02_main_island_edge", (55, 64, 0), 55.0),
    anchor_view("03_outer_island_horizon", (1600, 64, 0), 74.0, elevation=21.0),
    anchor_view("04_high_altitude", (0, 800, 0), 55.0),
)
EXTREMES = (
    anchor_view("limit-high-altitude", (0, 1_000_000, 0), 100.0),
    anchor_view("limit-far-10k", (10_000, 64, 0), 55.0),
    anchor_view("limit-far-30k", (30_000, 64, 0), 55.0),
    ("lower-hemisphere", (30_000, 64, 0), (1, -0.45, 0), (0, 1, 0), 75.0),
)
SETTINGS = ("renderScale=100\nframeGenMultiplier=0\nmotionBlur=0\n"
            "exposureMode=0\nlocalExposure=0\ndebugOverlay=0\n"
            "photoLongEdge=1280\nphotoSamples=32\nphotoDenoiser=0\nphotoSaveExr=1\n")


def unit(vector):
    length = math.sqrt(sum(v * v for v in vector))
    return tuple(v / length for v in vector)


def camera_axes(view):
    _, eye, direction, up_hint, fov = view
    forward = unit(direction)
    projection = sum(a * b for a, b in zip(up_hint, forward))
    up = unit(tuple(a - projection * b for a, b in zip(up_hint, forward)))
    return forward, up


def send_camera(bridge, view, aspect):
    _, eye, _, _, fov = view
    forward, up = camera_axes(view)
    message = frame(5, struct.pack(">I3d8fIB3d", SCENE, *eye, *forward, *up,
                                   fov, aspect, 0, 0, eye[0], eye[1] - 1.62, eye[2]))
    bridge.publish_camera(message, viewport_generation=bridge.viewport_generation)


def environment(dimension):
    return frame(24, struct.pack(">IBBBB6fI3ff4fBBH", SCENE, dimension, 0, 0, 0,
                                 0, 0, 0, 0, 0, 0, 0x000000, 0.094, 0.075, 0.094, 120.0,
                                 0, 0, 0, 0, 0, 0, 0))


def end_fixture():
    # The section below the main view also enables the existing screenshot/trace gates.
    # A few deterministic floating shelves establish a horizon in the outer-island photo.
    world = Fixture()
    for ox, oz, rx, rz, y in ((0, 0, 5, 5, 62), (1597, 0, 10, 15, 62),
                              (1550, -21, 17, 9, 60), (1528, 40, 23, 12, 65)):
        for dx in range(-rx, rx + 1):
            for dz in range(-rz, rz + 1):
                rim = 1 - (dx / rx)**2 - (dz / rz)**2
                if rim < 0.07 * math.sin(dx * 0.53 + dz * 0.32):
                    continue
                top = y - int(2 * (1 - rim))
                x, z = ox + dx, oz + dz
                world.box(x, top, z, "UNSWE", TILE_SAND)
                if rim < 0.45:
                    world.box(x, top - 1, z, "DNSWE", TILE_SAND)
    payload = bytearray(frame(11, struct.pack(">Iii", SCENE, 0, 256)) + build_atlases() + environment(2))
    for key, (buckets, _, _) in sorted(world.sections.items()):
        payload.extend(encode_section(*key, buckets))
    payload.extend(frame(15, struct.pack(">I", SCENE)))
    return payload


def check_image(path, size):
    with Image.open(path) as image:
        image.load()
        if image.size != size:
            raise RuntimeError(f"Unexpected size {image.size} in {path}, expected {size}")
        gray = image.convert("L")
        lo, hi = gray.getextrema()
        histogram = gray.histogram()
        if hi - lo < 45 or sum(histogram[30:]) < 0.005 * math.prod(size):
            raise RuntimeError(f"Blank or insufficiently exposed capture {path} (range {lo}..{hi})")
        return {"luma_range": [lo, hi], "width": size[0], "height": size[1]}


def settle(bridge, seconds):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        bridge.receive(0.05)


def screenshot(bridge, view, args, work, *, publish=True):
    name = view[0]
    send_camera(bridge, view, args.width / args.height)
    settle(bridge, args.settle)
    # The development viewer accepts alphanumerics and hyphens in request filenames.
    label = name.replace("_", "-")
    request_capture(work, label)
    source = work / (label + ".png")
    digest = wait_image(source)
    # Distant landmarks and empty deep space occupy too few bright pixels to
    # apply the fixture's main portrait exposure test.
    if view in EXTREMES:
        with Image.open(source) as im:
            gray = im.convert("L")
            if im.size != (args.width, args.height) or gray.getextrema()[1] < 30:
                raise RuntimeError(f"Missing deep-space detail or invalid dimensions in {source}")
            # Probe coarse tiles for rectangular black dropouts. The captured
            # shadow is physically black, so test the unobstructed sky facing away.
            if name == "lower-hemisphere":
                for y in range(4):
                    for x in range(6):
                        tile = gray.crop((x * im.width // 6, y * im.height // 4,
                                          (x+1) * im.width // 6, (y+1) * im.height // 4))
                        if tile.getextrema()[1] < 5:
                            raise RuntimeError(f"Empty lower-hemisphere tile ({x},{y}) in {source}")
            record = {"luma_range": gray.getextrema(), "width": im.width, "height": im.height}
        target = source
    else:
        record = check_image(source, (args.width, args.height))
        target = args.output / (name + ".png") if publish else source
        if target != source:
            shutil.copyfile(source, target)
    print(f"PNG {target}", flush=True)
    forward, up = camera_axes(view)
    # Horizontal camera right in Minecraft axes is (-forward.z, 0, forward.x).
    h = math.hypot(forward[0], forward[2])
    roll = math.degrees(math.atan2(-forward[2] * up[0] + forward[0] * up[2], up[1])) if h > 1e-6 else None
    return {**record, "eye": view[1], "forward": forward, "up": up, "roll_degrees": roll,
            "vertical_fov": view[4], "sha256": digest}


def dimension_switches(bridge, args, work):
    def appearance(path):
        with Image.open(path) as image:
            return image.convert("RGB").resize((128, 72), Image.Resampling.BOX)

    reference = appearance(args.output / (ANCHOR_VIEW[0] + ".png"))
    send_camera(bridge, ANCHOR_VIEW, args.width / args.height)
    results = {}
    for name, dimension in (("nether", 1), ("overworld", 0), ("end", 2)):
        bridge.sendall(environment(dimension))
        settle(bridge, max(2.0, args.settle))
        label = "switch-" + name
        request_capture(work, label)
        path = work / (label + ".png")
        wait_image(path)
        contents = (work / "renderer.log").read_text(encoding="utf-8", errors="replace")
        materials = re.findall(r"BridgeSkyDome material=(\S+)", contents)
        last = materials[-1] if materials else ""
        if not last or ("M_McEndSkyDome" in last) != (dimension == 2):
            raise RuntimeError(f"{name}: unexpected bound dome material {last!r}")
        difference = ImageChops.difference(reference, appearance(path))
        results[name] = {"material": last, "mean_rgb_delta": statistics.mean(ImageStat.Stat(difference).mean)}
    # The evolving disk can move after returning to the End. Compare large-scale
    # appearance, in addition to independently checking the bound material above.
    restored = results["end"]["mean_rgb_delta"]
    if min(results[n]["mean_rgb_delta"] for n in ("nether", "overworld")) < max(5.0, 2.0 * restored):
        raise RuntimeError(f"Dimension transitions failed their image comparison: {results}")
    return results


def path_tracing(bridge, args, work, *, view=ANCHOR_VIEW, settings=SETTINGS, target=None):
    send_camera(bridge, view, args.width / args.height)
    settle(bridge, args.settle)
    config = work / "minecraftue-graphics.txt"
    temporary = work / "photo-settings.tmp"
    temporary.write_text(settings + "photoTrigger=1\n", encoding="ascii")
    temporary.replace(config)
    # The graphics-file trigger enters UBridgeViewportClient::RequestPhoto, just like Ctrl+Home.
    # Resolve the saved filename from this process' log to avoid accepting an older photo.
    log = work / "renderer.log"
    until = time.monotonic() + 240
    while time.monotonic() < until:
        settle(bridge, 0.3)
        contents = log.read_text(encoding="utf-8", errors="replace")
        match = re.search(r"LogBridgePhoto: Display: Saved photo: (.+?) \(PNG\+EXR\)", contents)
        if match:
            source = Path(match.group(1) + ".png")
            scale = 1280 / max(args.width, args.height)
            size = (round(args.width * scale), round(args.height * scale))
            record = check_image(source, size)
            target = target or args.output / "path_tracing_anchor.png"
            shutil.copyfile(source, target)
            exr = source.with_suffix(".exr")
            with exr.open("rb") as stream:
                if stream.read(4) != bytes.fromhex("762f3101"):
                    raise RuntimeError(f"Invalid OpenEXR header in {exr}")
            shutil.copyfile(exr, target.with_suffix(".exr"))
            record["scene_linear_exr"] = str(target.with_suffix(".exr"))
            print(f"PT {target}", flush=True)
            return record
        failure = re.search(r"Photo needs hardware path tracing|Photo needs a loaded Minecraft scene|"
                            r"Photo render did not produce|Could not write photo", contents)
        if failure:
            raise RuntimeError(f"{failure.group()} in {log}")
    raise TimeoutError(f"Path-traced photo did not finish. See {log}")


def gpu_frames(bridge, args, work):
    path = work / "gpu.csv"
    deadline = time.monotonic() + 180
    while time.monotonic() < deadline:
        settle(bridge, 0.25)
        try:
            with path.open(encoding="utf-8-sig", newline="") as stream:
                rows = list(csv.DictReader(stream))
        except (PermissionError, FileNotFoundError):
            continue
        # BridgeQuality discards its first five seconds. Also discard its first 240
        # completed GPU frames after warmup. No PNG readback runs during the sample.
        if len(rows) < (args.batches + 1) * 240:
            continue
        rows = rows[240:(args.batches + 1) * 240]
        gpu = [float(row["gpu_ms"]) for row in rows]
        dims = {(int(r["input_width"]), int(r["input_height"]),
                 int(r["output_width"]), int(r["output_height"])) for r in rows}
        if dims != {(args.width, args.height, args.width, args.height)}:
            raise RuntimeError(f"Expected native render and output dimensions, got {dims} in {path}")
        if not all(math.isfinite(ms) and ms > 0 for ms in gpu):
            raise RuntimeError(f"Invalid GPU timestamps in {path}")
        return {"median_ms": statistics.median(gpu), "p95_ms": sorted(gpu)[math.ceil(0.95 * len(gpu)) - 1],
                "mean_ms": statistics.mean(gpu), "frames": len(gpu), "csv": str(path)}
    raise TimeoutError(f"No complete GPU timing batch in {path}")


def run(args, fixture, work, enabled, *, shots=False, measure=False, extra_cvars=None, on_ready=None,
        start_view=ANCHOR_VIEW, settings=SETTINGS):
    work.mkdir(parents=True)
    ready, log = work / "ready.txt", work / "renderer.log"
    (work / "minecraftue-graphics.txt").write_text(settings + "photoTrigger=0\n", encoding="ascii")
    exe = args.engine / "Engine/Binaries/Win64/UnrealEditor.exe"
    cvars = {"mcue.End.BlackHole.Enabled": int(enabled), "mcue.End.Shell.Enabled": 0}
    if args.direct:
        cvars["mcue.End.BlackHole.OrbitCache"] = 0
    if args.freeze:
        cvars["mcue.End.BlackHole.RotationSpeed"] = 0
    if extra_cvars:
        cvars.update(extra_cvars)
    console = ",".join(f"{name} {value}" for name, value in cvars.items())
    command = [str(exe), str(PROJECT / "MinecraftUEViewer.uproject"), "-game", "-RenderOffscreen",
               "-windowed", f"-ResX={args.width}", f"-ResY={args.height}", "-ForceRes", "-d3d12", "-sm6",
               "-unattended", "-NoSplash", "-NoLiveCoding", "-NoSound", "-NoScreenMessages",
               "-NoPauseWhenUnfocused", "-NoCrashDialog", "-BridgeHideDebugPanel", "-BridgeQualityTrace",
               f"-BridgeWaterP2CaptureDir={work}", f"-BridgeQualityFile={work / 'quality.txt'}",
               f"-AbsLog={log}", f"-UserDir={work / 'user'}",
               f"-ExecCmds={console}"]
    if measure:
        command.append(f"-BridgeQualityTraceCsv={work / 'gpu.csv'}")
        if args.gpu_events:
            # The renderer captures named GPU passes during warmup, before the 480
            # steady-state whole-frame samples reported by gpu_frames().
            command.extend(("-csvGpuStats", "-csvCompression=0", "-BridgeGpuEventFrames=180"))
    env = {**os.environ, "MCUE_READY_FILE": str(ready)}
    print(f"Starting End sky {'enabled' if enabled else 'disabled'}; evidence {work}", flush=True)
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = subprocess.SW_HIDE
    # UE reads GetCommandLineW directly. Quote the value after '=' so FParse
    # sees the complete console command and any paths containing spaces.
    switches = []
    for arg in command[2:]:
        key, sep, value = arg.partition("=")
        switches.append(f'{key}="{value}"' if sep else arg)
    cmdline = subprocess.list2cmdline(command[:2]) + " " + " ".join(switches)
    process = subprocess.Popen(cmdline, executable=exe, env=env, startupinfo=startup)
    try:
        deadline = time.monotonic() + 600
        while not ready.is_file():
            if process.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError(f"Viewer failed to start. See {log}")
            time.sleep(0.25)
        pid, version, port = map(int, ready.read_text(encoding="ascii").split())
        if (pid, version) != (process.pid, VERSION):
            raise RuntimeError(f"Unexpected ready file from viewer {process.pid}: {ready.read_bytes()!r}")
        with BridgeReplay(port, timeout=45) as bridge:
            bridge.sendall(fixture)
            send_camera(bridge, start_view, args.width / args.height)
            bridge.wait_until(lambda: bridge.ready_scene == SCENE and not bridge.terrain_leases, timeout=90)
            for name, value in cvars.items():
                expected = rf'{re.escape(name)} = "{value}(?:\.0+)?"'
                bridge.wait_until(lambda: re.search(expected, log.read_text(encoding="utf-8", errors="replace")), timeout=15)
            result = {}
            if on_ready:
                result.update(on_ready(bridge, args, work))
            if measure:
                result["gpu"] = gpu_frames(bridge, args, work)
                print(f"GPU {result['gpu']}", flush=True)
            if shots:
                settle(bridge, 2.0)
                result["views"] = {v[0]: screenshot(bridge, v, args, work) for v in VIEWS}
                result["dimension_switches"] = dimension_switches(bridge, args, work)
                if args.extremes:
                    result["extremes"] = {v[0]: screenshot(bridge, v, args, work) for v in EXTREMES}
                if args.path_tracing:
                    result["path_tracing"] = path_tracing(bridge, args, work)
        return result
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=30)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    engine_root = os.environ.get("UE_ROOT")
    program_files = os.environ.get("ProgramFiles")
    if not engine_root and program_files:
        engine_root = Path(program_files) / "Epic Games" / "UE_5.8"
    parser.add_argument("--engine", type=Path, default=engine_root, required=not engine_root)
    parser.add_argument("--output", type=Path, default=PROJECT / "Saved/EndBlackHoleValidation")
    parser.add_argument("--width", type=int, default=2560)
    parser.add_argument("--height", type=int, default=1440)
    parser.add_argument("--batches", type=int, default=2)
    parser.add_argument("--settle", type=float, default=2.0)
    parser.add_argument("--path-tracing", action="store_true")
    parser.add_argument("--gpu-events", action="store_true", help="also record 180 frames of named GPU pass timings")
    parser.add_argument("--extremes", action="store_true", help="capture high altitude, 10k/30k landmarks and lower sky")
    parser.add_argument("--direct", action="store_true", help="disable the orbital cache for reference renders")
    parser.add_argument("--freeze", action="store_true", help="freeze disk rotation at the reference phase")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--shots-only", action="store_true")
    mode.add_argument("--performance-only", action="store_true")
    args = parser.parse_args()
    if min(args.width, args.height, args.batches) <= 0 or args.settle < 0:
        parser.error("Resolution and batch count must be positive, settle time nonnegative.")
    if (args.path_tracing or args.extremes) and args.performance_only:
        parser.error("--path-tracing and --extremes require screenshots.")
    if args.gpu_events and args.shots_only:
        parser.error("--gpu-events requires a performance capture.")
    args.output = args.output.resolve()
    attempt = args.output / "runs" / datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    fixture = end_fixture()
    eye_x, eye_y, eye_z = ANCHOR_VIEW[1]
    report = {"resolution": [args.width, args.height], "evidence": str(attempt),
              "anchor_mc": (eye_x, eye_y + SHELL_RADIUS_BLOCKS, eye_z),
              "benchmark_eye_mc": ANCHOR_VIEW[1], "benchmark_forward_mc": unit(ANCHOR_VIEW[2]),
              "direct": args.direct, "freeze": args.freeze}
    fixed_radius = {"r.VoxGlint.End.AutoShellRadius": 0}
    report["on"] = run(args, fixture, attempt / "on", True, shots=not args.performance_only,
                       measure=not args.shots_only, extra_cvars=fixed_radius)
    if not args.shots_only:
        report["off"] = run(args, fixture, attempt / "off", False, measure=True, extra_cvars=fixed_radius)
        delta = report["on"]["gpu"]["median_ms"] - report["off"]["gpu"]["median_ms"]
        report["gpu_median_delta_ms"] = round(delta, 6)
        print(f"GPU median delta (on - off): {delta:+.3f} ms", flush=True)
    path = attempt / "results.json"
    path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(path, flush=True)


if __name__ == "__main__":
    main()
