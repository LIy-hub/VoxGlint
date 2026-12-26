"""Measure stone-brick shimmer at fixed and moving camera poses in the UE D3D12 viewer.

Run once per shader revision with a fresh output directory. Pass --baseline to compare
against the previous run. Requires Windows, Pillow, NumPy and a vanilla client jar.
"""

import argparse
from collections import defaultdict
import hashlib
from io import BytesIO
import json
import math
import mmap
from pathlib import Path
import socket
import struct
import subprocess
import time
import uuid
from zipfile import ZipFile

import numpy as np
from PIL import Image

from bench_sky_lake import encode_lights, encode_section
from bridge_v27_replay import BridgeReplay, frame
from validate_v30_gameplay import environment, pose, read_image


WIDTH, HEIGHT, FOV = 960, 540, 68
STILL, MOVING, LAG = 16, 32, 4
FOCAL = HEIGHT / (2 * math.tan(math.radians(FOV / 2)))
STEP = 96 * 0.25 / FOCAL  # 0.25 px/frame on the 96-block wall, 3 px/frame on the 8-block wall.
# x0, y0, x1, y1, wall depth (None for the horizontal plane 8 blocks below the eye).
REGIONS = {"nearWall": (125, 55, 230, 230, 8), "farWall": (415, 65, 870, 260, 96),
           "farFloor": (415, 309, 870, 343, None), "nearFloor": (415, 435, 870, 522, None)}
TILES = ("dirt oak_planks deepslate moss_block stone stone_bricks spruce_planks oak_log "
         "andesite sandstone cobblestone terracotta mud sand iron_block dirt").split()


def atlases(client, padded):
    """The packed atlas tests bleeding. The padded atlas duplicates each mip edge as in TerrainAtlas.java."""
    size = 16 if padded else 64
    albedo = Image.new("RGBA", (size, size))
    with ZipFile(client) as jar:
        for i, name in enumerate(["stone_bricks"] if padded else TILES):
            sprite = Image.open(BytesIO(jar.read(f"assets/minecraft/textures/block/{name}.png")))
            if sprite.size != (16, 16):
                raise ValueError(f"Expected vanilla 16x16 texture for {name}")
            albedo.paste(sprite.convert("RGBA"), (i % 4 * 16, i // 4 * 16))

    for kind, image in ((6, albedo), (27, Image.new("RGBA", albedo.size, (128, 128, 255, 205))),
                        (28, Image.new("RGBA", albedo.size, (232, 0, 0, 255)))):
        data = np.asarray(image, dtype=np.float32) / 255
        if kind == 6:
            data[:, :, :3] **= 2.2
        for mip in range(5):
            pixels = data.copy()
            if kind == 6:
                pixels[:, :, :3] **= 1 / 2.2
            if padded:
                pad, margin = 64 >> mip, 48 >> mip
                pixels = np.pad(pixels, ((pad, pad), (pad, pad), (0, 0)), mode="edge")
                pixels = np.pad(pixels, ((margin, pad), (margin, pad), (0, 0)))
            edge = len(pixels)
            bgra = np.rint(255 * pixels[:, :, [2, 1, 0, 3]]).astype(np.uint8)
            yield frame(kind, struct.pack(">6H", mip, 5, edge, edge, 0, edge) + bgra.tobytes())
            if mip < 4:
                half = len(data) // 2
                data = data.reshape(half, 2, half, 2, 4).mean(axis=(1, 3))


def geometry(padded):
    """One quad per block. The existing lake fixture's fixed 32px UV layout cannot address both atlases."""
    sections = defaultdict(lambda: [bytearray() for _ in range(6)])
    tile, count = (7, 16) if padded else (1, 4)
    lo, hi = (tile + 0.001) / count, (tile + 0.999) / count

    def add(x, y, z, floor=False):
        i, j, k = x % 16, y % 16, z % 16
        if floor:
            vertices = [(i, j+1, k), (i, j+1, k+1), (i+1, j+1, k+1), (i+1, j+1, k)]
            uv = [(lo, lo), (lo, hi), (hi, hi), (hi, lo)]
        else:
            vertices = [(i+1, j, k), (i, j, k), (i, j+1, k), (i+1, j+1, k)]
            uv = [(lo, hi), (hi, hi), (hi, lo), (lo, lo)]
        solid = sections[x // 16, y // 16, z // 16][0]
        solid.append(1 if floor else 2)
        for xyz, st in zip(vertices, uv):
            solid.extend(struct.pack(">5f5B", *xyz, *st, 255, 255, 255, 255, 240))

    for x in range(-125, 126):
        for y in range(64, 140):
            add(x, y, 96)
    for x in range(4, 15):
        for y in range(64, 79):
            add(x, y, 8)
    for z in range(7, 96):
        radius = math.ceil(z * 1.23 + 5)
        for x in range(-radius, radius + 1):
            add(x, 63, z, True)
    for key, buckets in sections.items():
        yield encode_section(*key, buckets, 30) + encode_lights(1, *key, ())


def capture(args, output, texture_data, padded):
    trajectory = "".join(
        f"{i},{i/60:.9f},{max(0, i-STILL+1)*STEP:.12f},72,0,0,0,{FOV},0,0,0,0,0,0,2200,8000,9500,1,1,1,1\n"
        for i in range(STILL + MOVING))
    # The High preset also needs the indirect lighting history to converge.
    warmup = 480 if args.preset == "High" else 120
    trace = capture_scene(args, output, texture_data, geometry(padded), pose((0., 72., 0.), (0., 0., 1.)),
                          trajectory, warmup, 60)
    if "effective=anisotropic af=8 mips=5" not in trace:
        raise RuntimeError(f"Unexpected terrain filtering, see {output / 'ue.log'}")


def capture_scene(args, output, texture_data, packets, camera, trajectory, warmup, fps):
    """Capture a deterministic, fixed-exposure D3D12 sequence with the bridge shot driver."""
    quality, shot, path = output / "minecraftue-quality.txt", output / "shot.ini", output / "trajectory.csv"
    quality.write_text(args.preset + "\n", encoding="ascii")
    (output / "minecraftue-graphics.txt").write_text(
        "exposureMode=0\ncloudBackend=0\nweatherBackend=0\nframeGenMultiplier=0\nmotionBlur=0\ndynamicRes=0\n"
        "debugOverlay=0\nshowUeFps=0\ncloudLayers=0\ncloudCoverage=0\ncloudShadows=0\nfogDensity=0\n", encoding="ascii")
    path.write_text(trajectory, encoding="ascii")
    shot.write_text(f"Trajectory={path}\nOutputDir={output}\nWarmupFrames={warmup}\nFixedFps={fps}\nBaseClock=120\n"
                    "Passes=clean\nRequireClipmap=0\nWriteRaw=0\nWritePng=1\n", encoding="utf-8")
    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]
    log, done = output / "ue.log", output / "DONE.txt"
    command = [str(args.editor.resolve()), str(args.project.resolve() / "MinecraftUEViewer.uproject"),
               "-game", "-RenderOffscreen", "-unattended", "-NoLiveCoding", "-NoScreenMessages", "-BridgeHideDebugPanel",
               "-ForceRes", "-NoSplash", "-NoSound", "-NoCrashDialog", "-NoPauseWhenUnfocused", "-windowed",
               f"-ResX={WIDTH}", f"-ResY={HEIGHT}", "-d3d12", "-sm6", f"-BridgePort={port}",
               f"-BridgeQualityFile={quality}", f"-AbsLog={log}", f"-UserDir={output / 'profile'}",
               f"-BridgeShotConfig={shot}", "-BridgeQualityTrace", "-ForceLogFlush", "-ExecCmds=r.VSync 0,r.VolumetricCloud 0"]
    if args.preset == "RasterHigh":
        command.append("-noraytracing")
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    process = subprocess.Popen(command, cwd=args.editor.resolve().parent, startupinfo=startup,
                               creationflags=subprocess.CREATE_NO_WINDOW)
    deadline = time.monotonic() + 480
    try:
        while not log.exists() or "Waiting for Minecraft on 127.0.0.1:" not in log.read_text(errors="replace"):
            if process.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError(f"UE startup failed, see {log}")
            time.sleep(0.25)
        ui = uuid.uuid4()
        with mmap.mmap(-1, 3 * 64 * 1024 * 1024, tagname="{" + str(ui).upper() + "}") as hud, \
                BridgeReplay(port, timeout=60) as bridge:
            hud[:16] = bytes(16)
            bridge.sendall(frame(11, struct.pack(">Iii", 1, -64, 384)))
            bridge.sendall(frame(16, struct.pack(">BHBBB", 16, 0, 0, 2, 8)))
            bridge.sendall(texture_data)
            bridge.sendall(environment(outside=True))
            bridge.sendall(camera)
            bridge.sendall(frame(10, ui.bytes + struct.pack(">HHBBII", 2, 2, 0, 0, 0, 0)))
            for packet in packets:
                bridge.sendall(packet)
            bridge.sendall(frame(15, struct.pack(">I", 1)))
            while not done.exists():
                if process.poll() is not None or time.monotonic() > deadline or (output / "INVALID.txt").exists():
                    raise RuntimeError(f"UE capture failed, see {log}")
                try:
                    bridge.receive(0.03)
                except ConnectionError:
                    if not done.exists():
                        raise
            if process.wait(timeout=45):
                raise RuntimeError(f"UE exited with {process.returncode}, see {log}")
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=30)
    trace = log.read_text(errors="replace")
    if "Failed to compile Material" in trace:
        raise RuntimeError(f"Material compilation failed, see {log}")
    settings = quality.with_suffix(".txt.effective").read_text(encoding="utf-8-sig").split()
    scale = 85 if args.preset == "RasterHigh" else 67
    if not {args.preset, f"r.ScreenPercentage={scale}", "ExposureMode=0", "MotionBlur=0", "RenderedUpscaler=TSR"} <= set(settings):
        raise RuntimeError(f"Unexpected quality settings, see {quality}.effective")
    return trace


def measure(directory):
    if (directory / "DONE.txt").read_text(encoding="utf-8-sig").strip() != "OK" or (directory / "INVALID.txt").exists():
        raise ValueError(f"Incomplete capture in {directory}")
    luma = np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)
    frames = np.stack([read_image(directory / "clean" / f"frame_{i:05d}.png") @ luma for i in range(STILL + MOVING)])
    if frames.shape != (STILL + MOVING, HEIGHT, WIDTH):
        raise ValueError(f"Unexpected capture shape {frames.shape}")

    def rms(values):
        return float(np.sqrt(np.mean(values ** 2)))

    result = {}
    for region, (x0, y0, x1, y1, depth) in REGIONS.items():
        still = frames[:STILL, y0:y1, x0:x1]
        if region == "farWall" and np.ptp(still.mean(axis=(1, 2))) > 2.0:
            raise ValueError(f"Wall illumination did not settle in {directory}")
        # Skip acceleration. Reproject the same surface positions after four frames.
        moving = frames[STILL+4:]
        rows = np.arange(y0, y1)[:, None]
        shift = LAG * STEP * (FOCAL / depth if depth else (rows + 0.5 - HEIGHT / 2) / 8)
        offset = np.floor(shift).astype(np.int32)
        blend = np.float32(shift - offset)
        x = np.arange(x0, x1) + offset
        moved = moving[LAG:, rows, x] * (1 - blend) + moving[LAG:, rows, x + 1] * blend
        gradient = sum(float(np.abs(np.diff(still, axis=i)).mean()) for i in (1, 2)) / 2
        result[region] = dict(static_rms=rms(np.diff(still, axis=0)),
                              motion_rms=rms(moved - moving[:-LAG, y0:y1, x0:x1]), gradient=gradient)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="New capture directory")
    parser.add_argument("--minecraft-client", type=Path, required=True)
    parser.add_argument("--editor", type=Path, required=True, help="Path to UnrealEditor.exe")
    parser.add_argument("--project", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--layout", choices=("both", "padded", "packed"), default="both")
    parser.add_argument("--preset", choices=("RasterHigh", "High"), default="RasterHigh")
    parser.add_argument("--baseline", type=Path, help="Prior output directory for paired validation")
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True)
    failures = []
    for layout in (("padded", "packed") if args.layout == "both" else (args.layout,)):
        directory = output / layout
        directory.mkdir()
        padded = layout == "padded"
        textures = b"".join(atlases(args.minecraft_client, padded))
        capture(args, directory, textures, padded)
        metrics = measure(directory)
        result = dict(texture_sha256=hashlib.sha256(textures).hexdigest(), metrics=metrics)
        (directory / "results.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
        print(layout, json.dumps(metrics, indent=2), flush=True)
        if metrics["nearWall"]["gradient"] < 1:
            failures.append(f"{layout} lacks near-wall detail")
        if args.baseline:
            prior = args.baseline / layout
            reference = json.loads((prior / "results.json").read_text(encoding="utf-8"))
            if reference["texture_sha256"] != result["texture_sha256"] or any(
                    (prior / name).read_bytes() != (directory / name).read_bytes()
                    for name in ("trajectory.csv", "minecraftue-graphics.txt", "minecraftue-quality.txt")):
                raise ValueError(f"Unmatched baseline for {layout}")
            # A uniform blur would also reduce flicker. Keep the texture contrast
            # on both front-facing walls within 5% of the reference or better.
            for region in ("nearWall", "farWall"):
                if metrics[region]["gradient"] < 0.95 * reference["metrics"][region]["gradient"]:
                    failures.append(f"{layout} lost detail on {region}")
            for field in ("static_rms", "motion_rms"):
                before, after = reference["metrics"]["farFloor"][field], metrics["farFloor"][field]
                print(f"{layout} far floor {field} {before:.3f} -> {after:.3f}")
                if after >= before:
                    failures.append(f"{layout} far floor {field} did not improve")
    if failures:
        raise RuntimeError(", ".join(failures))


if __name__ == "__main__":
    main()
