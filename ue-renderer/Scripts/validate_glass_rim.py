"""Check stained-glass sun borders in a fixed-exposure UE replay (NumPy and Pillow).

Use OUTPUT --renderer UnrealEditor.exe --project MinecraftUEViewer.uproject for
new captures, or OUTPUT --analyze to remeasure saved off/lite/enhanced/physical
captures without starting UE. All image thresholds refer to 8-bit PNG values.
"""

import argparse
import json
import math
from pathlib import Path

import numpy as np
from PIL import Image

from validate_glass_lighting import (
    BOX, DEFAULT_CONTRACTS, HEADER, MATERIAL, SCENE, SUN, SceneMesh, decode, frame,
    launch, lights, publish_pose, verify, write_json,
)
from validate_glass_lite import ENHANCED, GREEN, LITE, OFF, PHYSICAL, RED, select


MODES = {OFF: "off", LITE: "lite", ENHANCED: "enhanced", PHYSICAL: "physical"}
SIZE = (1920, 1080)
# The small Z offset fixes yaw at the pole. The floor spans eight blocks vertically.
VIEW = ((8., 9., 8.0001), (8., 2.75, 8.), math.degrees(2 * math.atan(4 / 6.25)))


def roof_scene():
    mesh = SceneMesh()
    mesh.cuboid((.5, 2.25, .5), (15.5, 2.75, 15.5), sides=(1,), light=0xF0)
    # Solid frame. Across the aperture: green, red, open sky, pillar, narrow red.
    for x0, z0, x1, z1 in ((0, 0, 16, 5), (0, 11, 16, 16), (0, 5, 2, 11),
                            (14, 5, 16, 11), (12, 5, 13, 11)):
        mesh.cuboid((x0, 11, z0), (x1, 13, z1))
    boxes = [BOX.pack(x | (11 << 4) | (z << 8), int(x >= 9), 0, 0, 0, 1, 1, 1)
             for z in range(5, 11) for x in (*range(2, 11), 13)]
    packet = frame(40, HEADER.pack(SCENE, 0, 0, 0, 0, 1, 2, len(boxes)) +
                   MATERIAL.pack(*GREEN, 1.) + MATERIAL.pack(*RED, 1.) + b"".join(boxes))
    for box in decode(packet).boxes:
        mesh.cuboid(box.minimum, box.maximum, tile=1 if box.minimum[0] < 9 else 2, layer=5)
    return packet + mesh.packet() + lights(())


def capture(args):
    verify(args.contracts)
    args.quality, args.path, args.size = "Performance", "software", SIZE
    args.port, args.lights, args.render_percent = 0, 48, 100
    with launch(args, args.output, enabled=LITE, gi=False) as trial:
        trial.begin("clear", view=VIEW, floor=True)
        trial.stream.sendall(SUN + roof_scene())
        publish_pose(trial.stream, VIEW)
        trial.capture("warmup", VIEW, 3.)
        for index, order in enumerate((MODES, reversed(MODES))):
            for mode in order:
                select(trial, mode)
                trial.capture(f"{MODES[mode]}-{index}", VIEW, args.settle)


def load(directory, mode, index):
    name = f"{MODES[mode]}-{index}"
    info = json.loads((directory / f"{name}.linear.json").read_text("utf-8-sig"))
    if (info["fixed_exposure"] is not True or info["local_exposure_strength"] != 0 or
            (info["view_width"], info["view_height"]) != SIZE):
        raise ValueError(f"{name}: expected fixed exposure at {SIZE}")
    with Image.open(directory / f"{name}.png") as image:
        if image.size != SIZE:
            raise ValueError(f"{name}: expected {SIZE}, got {image.size}")
        return np.asarray(image.convert("RGB"), dtype=np.float32)


def measure(image, off, failures):
    pitch = SIZE[1] / 8

    def x(block):
        return round(SIZE[0] / 2 + (block - 8) * pitch)

    def y(block):
        return round(SIZE[1] / 2 + (block - 8) * pitch)

    def check(ok, reason):
        if not ok:
            failures.append(reason)

    # Measure the suppressed channel (R in green, G in red) along each edge
    # separately. A normal fade stays below the brighter of the two plateaus.
    peaks = {}

    def edge(label, profile, at, channel):
        a, b, c = (round(pitch * amount) for amount in (.12, .15, .25))
        line = profile[:, channel]
        limit = max(np.median(line[at-c:at-b]), np.median(line[at+b:at+c]))
        excess = max(0., float(line[at-a:at+a].max() - limit))
        peaks[label] = round(excess, 3)
        check(excess <= 8, f"{label}: excess {excess:.2f} > 8")

    for name, left, right, channel in (("green", 2.3, 8.7, 0), ("red", 9.3, 10.7, 1), ("strip", 13.2, 13.8, 1)):
        profile = image[:, x(left):x(right)].mean(axis=1, dtype=np.float64)
        edge(name + "_top", profile, y(5), channel)
        edge(name + "_bottom", profile, y(11), channel)
    middle = slice(y(5.3), y(10.7))
    across = image[middle].mean(axis=0, dtype=np.float64)
    edge("green_left", across, x(2), 0)
    edge("strip_left", across, x(13), 1)
    edge("strip_right", across, x(14), 1)

    controls = {}
    for name, left, right, channel in (("green", 2.2, 8.8, 1), ("red", 9.2, 10.8, 0),
                                       ("strip", 13.2, 13.8, 0), ("opening", 11.015, 11.12, None),
                                       ("sky", 11.14, 11.85, None), ("wall", 12.15, 12.85, None)):
        region = (middle, slice(x(left), x(right)))
        rgb = image[region].mean(axis=(0, 1), dtype=np.float64)
        delta = np.abs(image[region] - off[region]).mean(axis=(0, 1), dtype=np.float64)
        controls[name] = dict(rgb=rgb.round(2).tolist(), abs_vs_off=delta.round(3).tolist())
        if channel is not None:
            check(rgb[channel] - np.delete(rgb, channel).max() >= 40, f"{name}: weak or wrong colour {rgb}")
        else:
            check(rgb.max() < 110 if name == "wall" else rgb.min() > 130, f"{name}: unexpected brightness {rgb}")
            check(delta.max() <= 3, f"{name}: leak vs off {delta}")

    # A narrow leak where the red pane meets a beam can vanish in the mean of
    # the whole opening. Exclude two pixels for AA and check every 3x3 patch.
    corner_bias = []
    for z in (5, 11):
        region = (slice(y(z - .12), y(z + .12)), slice(x(11.015), x(11.2)))
        delta = image[region] - off[region]
        red_bias = delta[..., 0] - delta[..., 1]
        patches = np.lib.stride_tricks.sliding_window_view(red_bias, (3, 3))
        corner_bias.append(round(float(patches.mean(axis=(-1, -2)).max()), 3))
    # The first, cross-shaped filter passed all straight-edge checks but
    # produced a 5–7 level red fringe at these corners. Reject that case.
    check(max(corner_bias) <= 4, f"red bias in opening corners {corner_bias}")

    # Half-height crossings locate both a glass/glass and a glass/air edge.
    offsets = {}
    for name, boundary, channel in (("green_red", 9, 0), ("red_white", 11, 1)):
        p = across[:, channel]
        left = np.median(p[x(boundary-.2):x(boundary-.13)])
        right = np.median(p[x(boundary+.13):x(boundary+.2)])
        start = x(boundary-.12)
        v = p[start:x(boundary+.12)]
        hits = np.flatnonzero(v >= (left + right) * .5)
        if right - left < 25 or not hits.size or hits[0] == 0:
            failures.append(f"{name}: missing transition")
            continue
        i = hits[0]
        frac = ((left + right) * .5 - v[i-1]) / (v[i] - v[i-1])
        shift = float(start + i - .5 + frac - x(boundary))
        offsets[name] = round(shift, 3)
        check(abs(shift) <= 1.5, f"{name}: shifted {shift:.2f} pixels")
    return dict(excess=peaks, controls=controls, corner_red_bias=corner_bias, offset_px=offsets)


def analyze(directory):
    for mode in MODES:
        effective = (directory / f"mode-{mode}.effective").read_text("utf-8-sig").split()
        expected = {f"mcue.Glass.Lighting={mode}", "QualityPreset=Performance", "GlassProjectionAvailable=1"}
        if not expected.issubset(effective):
            raise ValueError(f"Could not verify mode {mode}: missing {sorted(expected.difference(effective))}")
    report = dict(checks={}, failures=[])
    for index in range(2):
        off = load(directory, OFF, index)
        for mode, label in MODES.items():
            if mode == OFF:
                continue
            name = f"{label}-{index}"
            failures = []
            result = measure(load(directory, mode, index), off, failures)
            report["checks"][name] = result
            report["failures"].extend(f"{name}: {message}" for message in failures)
            print(name, "peak", max(result["excess"].values()), "offsets", result["offset_px"])
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--analyze", action="store_true")
    parser.add_argument("--renderer", type=Path)
    parser.add_argument("--project", type=Path)
    parser.add_argument("--contracts", type=Path, default=DEFAULT_CONTRACTS)
    parser.add_argument("--renderer-arg", action="append", default=[])
    parser.add_argument("--startup-timeout", type=float, default=600.)
    parser.add_argument("--settle", type=float, default=1.2)
    args = parser.parse_args()
    args.output = args.output.resolve()
    if not args.analyze:
        if not args.renderer or not args.project or args.settle < 0:
            parser.error("Capture requires --renderer, --project and a nonnegative settle time")
        args.renderer = args.renderer.resolve(strict=True)
        args.project = args.project.resolve(strict=True)
        capture(args)
    report = analyze(args.output)
    write_json(args.output / "rim.json", report)
    for message in report["failures"]:
        print(message)
    return int(bool(report["failures"]))


if __name__ == "__main__":
    raise SystemExit(main())
