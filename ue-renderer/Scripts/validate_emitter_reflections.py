"""Compare current and legacy proxy lighting in a fixed-exposure hardware reflection scene.

Run with OUTPUT --renderer UnrealEditor.exe --project MinecraftUEViewer.uproject.
Use --check to validate the replay packets or OUTPUT --analyze to remeasure saved captures.
"""

import argparse
from contextlib import contextmanager, ExitStack
import hashlib
import json
import math
import os
from pathlib import Path
import socket
import struct
import subprocess
import time
from types import SimpleNamespace

import numpy as np
from PIL import Image

from bridge_v27_replay import BridgeReplay, frame, frames
from validate_glass_lighting import SCENE, SCENE_READY, SceneMesh, lights, renderer_flags
from validate_v30_gameplay import environment as gameplay_environment
from validate_water_p2 import pose, request_capture


EYE = (8.5, 4.5, 10.75)
VERTICAL_FOV = 55.0
MIRROR_Z = 8.25
SIZE = (960, 540)
AUTO_ID = 0x80000001
EXPLICIT_ID = 1001
API = struct.Struct(">I6B3d3f3bBH")


def environment(held=0):
    # At noon the matte sides round to black in the exposed-sky scene.
    # Keep the same nighttime exposure, sun and fog for all trials.
    data = bytearray(gameplay_environment(held=held))
    struct.pack_into(">f", data, 5 + 8, 3.14159265)
    struct.pack_into(">I3f", data, 5 + 32, 0x070B18, 0.04, 0.06, 0.12)
    return bytes(data)


def camera():
    packet = pose(EYE, (0.0, 0.0, -1.0), VERTICAL_FOV)
    return packet[:-25] + struct.pack(">B3d", 1, EYE[0], EYE[1] - 1.62, EYE[2])


def atlas():
    # BGRA tiles in order of use: mirror, matte plaster, glowing head, dark wooden stem.
    colors = [(190, 190, 190, 255), (136, 136, 136, 255), (18, 170, 255, 255), (22, 50, 90, 255)]
    packed = [(0, 255, 0, 255), (0, 0, 255, 255), (255, 0, 170, 255), (0, 0, 190, 255)]
    header = struct.pack(">6H", 0, 1, 4, 4, 0, 4)
    textures = [(6, colors), (27, [(255, 128, 128, 255)] * 4), (28, packed)]
    return b"".join(frame(kind, header + b"".join(map(bytes, row)) * 4) for kind, row in textures)


def walls(torch=False):
    mesh = SceneMesh()
    # The center panel has no diffuse component. The matte strips provide
    # a diffuse control in the same frame. Leave the space behind the eye open.
    for x0, x1, tile in [(0.5, 7.2, 1), (7.2, 9.8, 0), (9.8, 15.5, 1)]:
        mesh.cuboid((x0, 0.25, MIRROR_Z - 0.25), (x1, 12, MIRROR_Z), sides=(3,), tile=tile)
    if torch:
        mesh.cuboid((8.39, 3.77, 11.34), (8.61, 4.45, 11.56), tile=3, layer=1)
        cutout = mesh.buckets[1]
        head = len(cutout)
        mesh.cuboid((8.35, 4.45, 11.30), (8.65, 4.81, 11.60), tile=2, light=15, layer=1)
        # Set the fixture bit on all faces and the emission level bit on the head only.
        for offset in range(0, len(cutout), 101):
            cutout[offset] |= 0x80 | (0x40 if offset >= head else 0)
    return mesh.packet() + lights([(8, 4, 11, 255, 164, 45, 15, 0)] if torch else [])


def api(light_id=None):
    # Only the ID changes across these trials. The same slot can serve both
    # automatic and explicit point lights, with identical position and power.
    record = b"" if light_id is None else API.pack(
        light_id, 0, 4, 255, 232, 196, 0, 8.5, 4.5, 10.35, 1350.0, 9.0, 8.0, 0, 0, -127, 40, 0)
    return frame(53, struct.pack(">IH", SCENE, int(bool(record))) + record)


def alpha_texture():
    # A hollow square distinguishes alpha-aware hits from solid billboard geometry.
    pixels = np.full((32, 32, 4), 255, dtype=np.uint8)
    pixels[:2, :, 3] = pixels[-2:, :, 3] = pixels[:, :2, 3] = pixels[:, -2:, 3] = 0
    pixels[9:23, 9:23, 3] = 0
    return frame(29, struct.pack(">II4H", SCENE, 2, 32, 32, 0, 32) + pixels.tobytes())


def dynamic(space, mesh_id, blend, quads):
    if not quads:
        return frame(31, struct.pack(">IBfH", SCENE, space, 0.0, 0))
    vertices = bytearray()
    for x, y, z, width, height, rgb in quads:
        # Right-handed MC coordinates, normal facing the mirror (-Z).
        for u, v in ((1, 0), (0, 0), (0, 1), (1, 1)):
            vertices.extend(struct.pack(
                ">5f4B3b3B", x + (u - 0.5) * width, y + (v - 0.5) * height, z,
                u, 1 - v, *rgb, 255, 0, 0, -127, 0xff, 0xa0, 255 if space == 3 else 0))
    mesh = frame(30, struct.pack(">IBIIBBI", SCENE, space, mesh_id, 2, blend, 4, len(quads) * 4) + vertices)
    origin = EYE if space in (0, 3) else (0.0, 0.0, 0.0)
    batch = frame(31, struct.pack(">IBfHII3d5f", SCENE, space, 0.0, 1, mesh_id, 0, *origin, 0., 0., 0., 1., 1.))
    return mesh + batch


def cases(basic):
    yield "off", b""
    yield "held", environment(held=15)
    yield "auto", environment() + api(AUTO_ID)
    yield "explicit", api(EXPLICIT_ID)
    yield "auto-again", api(AUTO_ID)
    yield "clear", api()
    if basic:
        return
    yield "local", alpha_texture() + dynamic(2, 1, 8, [(.49, 1.48, .35, .40, .72, (255, 96, 32))])
    yield "local-clear", dynamic(2, 0, 0, [])
    yield "entity", dynamic(0, 1, 26, [(0., 0., .25, .81, .81, (55, 245, 128))])
    yield "eyes", dynamic(0, 2, 27, [
        (-.3, .1, .2, .25, .13, (255, 32, 180)), (.3, .1, .2, .25, .13, (255, 32, 180))])
    yield "entity-clear", dynamic(0, 0, 0, [])
    yield "particles", dynamic(3, 1, 2, [
        (-.68, .12, .56, .43, .43, (255, 80, 40)), (.68, .12, .56, .43, .43, (35, 230, 255))])
    yield "particles-front", dynamic(3, 2, 2, [
        (-.63, .12, -1.32, .36, .36, (255, 80, 40)), (.63, .12, -1.32, .36, .36, (35, 230, 255))])
    yield "particles-clear", dynamic(3, 0, 0, [])
    yield "torch", walls(True)
    yield "torch-clear", walls()


def initial():
    world = frame(11, struct.pack(">Iii", SCENE, -64, 384))
    video = frame(16, struct.pack(">BHBBB", 16, 0, 0, 0, 1))
    return world + video + atlas() + environment() + camera() + walls() + SCENE_READY


def validate_packets(basic):
    if API.size != 52 or len(camera()) != 94 or len(environment()) != 77:
        raise ValueError("Unexpected protocol layout for API lights, camera or environment")
    data = initial() + b"".join(payload + camera() for _, payload in cases(basic))
    for kind, body in frames(data):
        if kind == 30:
            expected = 19 + 30 * struct.unpack_from(">I", body, 15)[0]
        elif kind == 31:
            expected = 11 + 52 * struct.unpack_from(">H", body, 9)[0]
        elif kind == 53:
            expected = 6 + 52 * struct.unpack_from(">H", body, 4)[0]
        elif kind == 2:
            expected = 44 + 101 * sum(struct.unpack_from(">6I", body, 12)) // 4
        else:
            continue
        if len(body) != expected:
            raise ValueError(f"Frame {kind} has {len(body)} bytes, expected {expected}")
    return hashlib.sha256(data).hexdigest()


def command_line(output, port, legacy, args):
    opts = SimpleNamespace(quality="Ultra", path="hardware", size=SIZE, render_percent=100, lights=48, renderer_arg=[])
    flags = renderer_flags(opts, output, port, enabled=True, gi=args.gi)
    details = output / "minecraftue-graphics.txt"
    lines = dict(line.split("=", 1) for line in details.read_text(encoding="ascii").splitlines() if "=" in line)
    lines.update(megaLights="0", hardwareGi=str(args.gi), highVisualGi="2", hardwareReflections="1",
                 reflectionHardwareTracing="1", reflectionScreenTraces="0", reflectionBounces="1",
                 highVisualReflectionHitFallback="1", bloomIntensity="0", exposureBias=str(args.bias))
    details.write_text("".join(f"{key}={value}\n" for key, value in lines.items()), encoding="ascii")
    index, = [i for i, flag in enumerate(flags) if flag.startswith('-ExecCmds="') and flag.endswith('"')]
    flags[index] = (flags[index][:-1] + f",mcue.Lighting.ProxySpecularLegacy {legacy},"
                    'mcue.Lighting.ProxySpecularLegacy,r.BloomQuality 0"')
    flags.extend(["-BridgeTraceAdoption", '-LogCmds="LogMinecraftBridgeEnvironment VeryVerbose,LogMinecraftDynamic Verbose"'])
    prefix = [str(args.renderer)] + ([str(args.project)] if args.project else [])
    return subprocess.list2cmdline(prefix) + " " + " ".join(flags)


@contextmanager
def launch(output, legacy, args):
    output.mkdir()
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as available:
        available.bind(("127.0.0.1", 0))
        port = available.getsockname()[1]
    command = command_line(output, port, legacy, args)
    (output / "launch.txt").write_text(command + "\n", encoding="utf-8")
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = subprocess.SW_HIDE
    process = subprocess.Popen(command, startupinfo=startup, creationflags=subprocess.CREATE_NO_WINDOW)
    try:
        deadline = time.monotonic() + args.timeout
        with ExitStack() as stack:
            while time.monotonic() < deadline and process.poll() is None:
                try:
                    stream = stack.enter_context(BridgeReplay(port, timeout=90))
                    break
                except ConnectionRefusedError:
                    time.sleep(.20)
            else:
                raise RuntimeError(f"No bridge connection. Check {output / 'renderer.log'}")
            yield stream
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=30)


def capture(stream, output, label, settle):
    stream.publish_camera(camera())
    stream.wait_until(lambda: not stream.terrain_leases, timeout=60)
    until = time.monotonic() + settle
    while time.monotonic() < until:
        stream.receive(.05)
    request_capture(output, label)
    png, linear = output / f"{label}.png", output / f"{label}.linear.json"
    until = time.monotonic() + 60
    while time.monotonic() < until:
        try:
            if png.read_bytes().endswith(b"IEND\xaeB\x60\x82"):
                probe = json.loads(linear.read_text(encoding="utf-8-sig"))
                print(output.name, label, probe["rgb"], "pre", probe["pre_exposure"],
                      "fixed", probe["fixed_exposure"], flush=True)
                return
        except (FileNotFoundError, PermissionError, json.JSONDecodeError):
            pass
        stream.receive(.05)
    raise TimeoutError(f"No capture for {png} and {linear}")


def replay(output, legacy, args):
    print("starting", output, flush=True)
    with launch(output, legacy, args) as stream:
        caps, = struct.unpack_from("<Q", stream.control, 16)
        if not caps & (1 << 25):
            raise RuntimeError(f"Missing API lights capability {caps:#x}")
        stream.sendall(initial())
        stream.wait_until(lambda: stream.ready_scene == SCENE and not stream.terrain_leases, timeout=90)
        for label, payload in cases(args.basic):
            if payload:
                stream.sendall(payload)
            capture(stream, output, label, args.settle if label != "off" else max(4., args.settle))


def silhouette(image, background, quad):
    """Measure the hollow texture at its virtual image behind the mirror."""
    x, y, z, w, h = quad
    width, height = SIZE
    focal = .5 * height / math.tan(math.radians(VERTICAL_FOV * .5))
    scale = focal / (2 * (EYE[2] - MIRROR_Z) + z)
    cx, cy = width * .5 + x * scale, height * .5 - y * scale
    yy, xx = np.ogrid[.5:height, .5:width]
    radius = np.maximum(np.abs(xx - cx) / (scale * w), np.abs(yy - cy) / (scale * h))
    # Opaque band of the 32-pixel texture is between radii 7/32 and 14/32.
    # Leave the transition pixels out of both samples.
    rim = (radius > .28) & (radius < .38)
    hole = radius < .12
    delta = np.abs(image - background).max(axis=2)
    return dict(rim=float(delta[rim].mean()), hole=float(delta[hole].mean()),
                color=image[rim].mean(axis=0).tolist())


def measure(output):
    def read(label):
        path = output / f"{label}.png"
        with Image.open(path) as image:
            if image.size != SIZE:
                raise ValueError(f"Expected {SIZE} capture, got {image.size} in {path}")
            return np.asarray(image.convert("RGB"), dtype=np.float32)

    # Coordinates are relative to the eye. The local player mesh instead uses
    # the player's feet, 1.62 blocks below the camera.
    targets = {
        "local": [(.49, 1.48 - 1.62, .35, .40, .72)],
        "entity": [(0., 0., .25, .81, .81)],
        "eyes": [(x, .1, .2, .25, .13) for x in (-.3, .3)],
        "particles": [(x, .12, .56, .43, .43) for x in (-.68, .68)],
        "particles-front": [(x, .12, -1.32, .36, .36) for x in (-.63, .63)],
    }
    base = read("off")
    rows = {}
    for file in sorted(output.glob("*.linear.json")):
        label = file.name.split(".")[0]
        probe = json.loads(file.read_text(encoding="utf-8-sig"))
        image = read(label)
        y = (image - base) @ np.array([.2126, .7152, .0722])
        mirror = y[155:385, 375:585]
        matte = np.hstack([y[166:374, 70:155], y[166:374, 805:890]])
        rows[label] = dict(peak99_9=float(np.percentile(mirror, 99.9)), pixel_count=int((mirror > 20).sum()),
                           matte_delta=float(np.mean(matte)), matte_abs=float(np.mean(np.abs(matte))),
                           linear=probe["rgb"], fixed=probe["fixed_exposure"], local=probe["local_exposure_strength"],
                           pre=probe["pre_exposure"], ev_span=probe["exposure_span_ev100"], hardware=probe["hardware_lighting"])
        if label in targets:
            rows[label]["shapes"] = [silhouette(image, base, quad) for quad in targets[label]]
        if label == "torch":
            # Head center, stem center and two samples just outside the head.
            # All four are behind the eye and only visible through reflection.
            red = image[..., 0] - base[..., 0]
            rows[label]["fixture"] = [float(red[y-4:y+4, x-4:x+4].mean())
                                      for x, y in [(480, 258), (480, 305), (455, 258), (505, 258)]]
    return rows


def analyze(output):
    current, legacy = [measure(output / name) for name in ("current", "legacy")]
    basic = json.loads((output / "inputs.json").read_text(encoding="utf-8"))["args"]["basic"]
    expected = {key for key, _ in cases(basic)}
    if current.keys() != expected or legacy.keys() != expected:
        raise ValueError("Missing paired captures or unexpected files in the output directory.")
    tests = {}
    for key in ("held", "auto", "auto-again"):
        new, old = current[key], legacy[key]
        tests[key + "-highlight"] = old["peak99_9"] > 12 and new["peak99_9"] < max(6., old["peak99_9"] * .3)
        tests[key + "-diffuse"] = (min(new["matte_delta"], old["matte_delta"]) > 3 and
                                   abs(new["matte_delta"] - old["matte_delta"]) < max(5., old["matte_delta"] * .15))
    peaks = [run["explicit"]["peak99_9"] for run in (current, legacy)]
    tests["explicit-preserved"] = min(peaks) > 12 and abs(peaks[0] - peaks[1]) < 8
    main = [run[key] for run in (current, legacy) for key in expected]
    tests["fixed-exposure"] = all(row["fixed"] and not row["local"] and abs(row["ev_span"]) < .001 for row in main)
    levels = [row["pre"] for row in main]
    tests["exposure-stable"] = min(levels) > 0 and max(levels) < min(levels) * 1.04
    tests["hardware"] = all(row["hardware"] for row in main)
    tests["clear"] = all(abs(run["clear"]["peak99_9"]) < 6 for run in (current, legacy))
    if not basic:
        for label in ("local", "entity", "eyes", "particles", "particles-front"):
            shapes = current[label]["shapes"]
            tests[label + "-cutout"] = all(s["rim"] > 30 and s["hole"] < .3 * s["rim"] for s in shapes)
            if label.startswith("particles"):
                left, right = (s["color"] for s in shapes)
                tests[label + "-colors"] = left[0] > left[2] + 25 and right[2] > right[0] + 25
        head, stem, left, right = current["torch"]["fixture"]
        tests["fixture"] = head > 40 and 1 < stem < .5 * head and max(abs(left), abs(right)) < .1 * head
        for label in ("local-clear", "entity-clear", "particles-clear", "torch-clear"):
            tests[label] = abs(current[label]["peak99_9"]) < 6
    result = dict(current=current, legacy=legacy, tests=tests,
                  note="Peak and matte are display luminance deltas vs off. Rim and hole are mean absolute "
                       "peak-channel changes at the projected silhouette. Linear is the UE central probe.")
    (output / "summary.json").write_text(json.dumps(result, indent=2, allow_nan=False), encoding="utf-8")
    print(json.dumps(tests), flush=True)
    for key in current:
        print(key, [(round(run[key]["peak99_9"], 1), round(run[key]["matte_delta"], 1))
                    for run in (current, legacy)], flush=True)
    return all(tests.values())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", nargs="?", type=Path, help="Fresh output directory, or an existing one for --analyze")
    parser.add_argument("--renderer", type=Path, help="Windows renderer executable or UnrealEditor")
    parser.add_argument("--project", type=Path, help="Pass the .uproject when using UnrealEditor")
    parser.add_argument("--basic", action="store_true", help="Only replay the six lighting controls")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="Validate packets and print their SHA-256 without starting UE")
    mode.add_argument("--analyze", action="store_true", help="Remeasure an existing pair of captures")
    parser.add_argument("--timeout", "--startup-timeout", type=float, default=480.)
    parser.add_argument("--settle", type=float, default=1.6)
    parser.add_argument("--gi", type=int, choices=(0, 1), default=1)
    parser.add_argument("--bias", type=int, choices=range(41), default=20)
    args = parser.parse_args()
    if args.output is None and not args.check:
        parser.error("Specify an output directory for capture or analysis.")
    if not args.analyze:
        stamp = validate_packets(args.basic)
        print("input sha256", stamp, flush=True)
        if args.check:
            return
        if os.name != "nt":
            parser.error("The hardware reflection replay requires Windows and D3D12.")
        if args.renderer is None:
            parser.error("--renderer is required for capture.")
        if args.timeout <= 0 or args.settle < 0:
            parser.error("Use a positive startup timeout and a non-negative settling time.")
        args.renderer = args.renderer.resolve(strict=True)
        args.project = args.project.resolve(strict=True) if args.project else None
        if args.project is None and args.renderer.name.lower() == "minecraftueviewer.exe":
            shipping = args.renderer.parent / "MinecraftUEViewer/Binaries/Win64/MinecraftUEViewer-Win64-Shipping.exe"
            if shipping.is_file():
                args.renderer = shipping
        args.output = args.output.resolve()
        args.output.mkdir(parents=True, exist_ok=False)
        inputs = dict(args=vars(args), input_sha256=stamp, eye=EYE, fov=VERTICAL_FOV, size=SIZE)
        (args.output / "inputs.json").write_text(json.dumps(inputs, default=str, indent=2), encoding="utf-8")
        replay(args.output / "current", 0, args)
        replay(args.output / "legacy", 1, args)
    if not analyze(args.output):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
