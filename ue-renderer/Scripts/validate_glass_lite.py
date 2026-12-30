"""Exercise live glass modes in a single fixed-exposure Windows UE replay.

Run this script with a fresh output directory, --renderer <UnrealEditor.exe>
and --project <MinecraftUEViewer.uproject>. Supply --contracts when the Java
fixtures are outside the current tree. Use a separate --timing run for GPU
windows without capture requests in flight. Serialize GPU work externally.
"""

import argparse
import csv
import math
from pathlib import Path
import re
import statistics
import struct
import time

from validate_glass_lighting import (
    BOX, DEFAULT_CONTRACTS, HEADER, MATERIAL, NIGHT, SCENE, SUN, SUN_PROBE, SUN_VIEW,
    WALL_PROBE, WALL_VIEW, components_ratio, decode, delta, frame, launch, lights,
    mesh, publish_pose, ray_transmittance, verify, write_json,
)

OFF, PHYSICAL, LITE, ENHANCED = range(4)
GREEN = (.055, .65, .11)
RED = (.75, .035, .045)  # The mesh fixture selects its red tile when blue > green.
API_POSITION = (8.5, 4.5, 13.5)
EYE_VIEW = ((8.5, 4.5, 12.5), WALL_PROBE, 52)
WIDE_VIEW = ((8.5, 8.5, 9.5), SUN_PROBE, 76)


def window(*layers, floor=False):
    """8x8 tiled glass, with a 3x3 constant-color center for the linear probe."""
    boxes = []
    for depth, color in layers:
        for row in range(4, 12):
            for x in range(4, 12):
                y, z = (depth, row) if floor else (row - 4, depth)
                interior = max(abs(x - 8), abs(row - 8)) <= 1
                material = color if interior else (row + x) % 2
                boxes.append(BOX.pack(x | (y << 4) | (z << 8), material, 0, 0, 0, 1, 1, 1))
    header = HEADER.pack(SCENE, 0, 0, 0, 0, 1, 2, len(boxes))
    return frame(40, header + MATERIAL.pack(*GREEN, 1.) + MATERIAL.pack(*RED, 1.) + b"".join(boxes))


def point(shadow=True, *, position=API_POSITION, lumens=12000.):
    # Light 901 is an API lamp, independent of the automatic emitter budget.
    return frame(53, struct.pack(">IH", SCENE, 1) +
                 struct.pack(">I6B3d3f3bBH", 901, 0, 4 | int(shadow), 255, 255, 255, 25,
                             *position, lumens, 12., 0., 0, 0, -127, 40, 0))


def wait_for(trial, read, description, timeout=30):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            value = read()
            if value is not None:
                return value
        except (FileNotFoundError, PermissionError):
            pass
        trial.stream.receive(.05)
    raise TimeoutError(f"Missing {description} in {trial.output}")


def select(trial, mode):
    path = trial.output / "minecraftue-graphics.txt"
    data, count = re.subn(r"(?m)^glassLighting=\d+$", f"glassLighting={mode}", path.read_text("ascii"))
    if count != 1:
        raise ValueError(f"Expected one glassLighting entry in {path}")
    temporary = path.with_suffix(".next")
    temporary.write_text(data, encoding="ascii")
    # Win32 can briefly deny replacement while the main thread reads the file.
    deadline = time.monotonic() + 5
    while True:
        try:
            temporary.replace(path)
            break
        except PermissionError as error:
            if getattr(error, "winerror", None) not in (5, 32, 33) or time.monotonic() >= deadline:
                raise
            time.sleep(.025)

    def read():
        text = (trial.output / "quality.txt.effective").read_text("utf-8-sig")
        if f"mcue.Glass.Lighting={mode}" in text.split():
            return text
        return None

    effective = wait_for(trial, read, f"effective mcue.Glass.Lighting={mode}")
    (trial.output / f"mode-{mode}.effective").write_text(effective, encoding="utf-8")


def show(trial, glass, *, floor=False, opaque=False, lamp=None, surfaces=True):
    # Geometry and transmission can be decoupled for the eye-ray control.
    boxes = decode(glass).boxes if surfaces else ()
    trial.stream.sendall(glass + mesh(boxes, floor=floor, opaque=opaque) + lights(()) + (lamp or b""))


def visual(trial, args, report):
    clear = trial.data["clear"]
    green = window((5, 0), floor=True)
    red = window((5, 1), floor=True)
    pair = window((5, 1), (6, 0), floor=True)
    panel = window((10, 0))
    active = None

    def capture(label, mode, view, *, settle=None):
        nonlocal active
        if mode != active:
            select(trial, mode)
            active = mode
        trial.capture(label, view, args.settle if settle is None else max(settle, args.settle))
        trial.probes[label]["glass_mode"] = mode

    trial.begin("clear", view=SUN_VIEW, floor=True)
    trial.stream.sendall(SUN)
    capture("sun-clear", LITE, SUN_VIEW, settle=3)
    for name, packet, opaque in (
        ("opaque", clear, True), ("green-opaque", green, True), ("green", green, False),
        ("below", window((1, 0), floor=True), False), ("red", red, False), ("stack", pair, False),
    ):
        show(trial, packet, floor=True, opaque=opaque)
        capture("sun-" + name, LITE, SUN_VIEW)
    # No new SectionGlass or mesh packet across switches. The upper green
    # sheet must be distinguished from the lower red sheet and their product.
    for name, mode in (("physical", PHYSICAL), ("off", OFF), ("enhanced", ENHANCED), ("lite", LITE)):
        capture("stack-" + name, mode, SUN_VIEW)
    show(trial, clear, floor=True)
    capture("sun-restored", LITE, SUN_VIEW)

    # Show the entire projected pattern with the glass itself above the eye.
    show(trial, window((9, 0), floor=True), floor=True)
    for name, mode in (("wide-off", OFF), ("wide-lite", LITE), ("wide-physical", PHYSICAL)):
        capture(name, mode, WIDE_VIEW)

    trial.stream.sendall(NIGHT)
    show(trial, clear)
    capture("point-dark", ENHANCED, WALL_VIEW, settle=3)
    for name, packet, opaque, shadow in (
        ("clear", clear, False, True), ("green", panel, False, True),
        ("opaque", panel, True, True), ("behind", window((14, 0)), False, True),
        ("unshadowed", panel, False, False), ("restored", clear, False, True),
    ):
        show(trial, packet, opaque=opaque, lamp=point(shadow))
        capture("point-" + name, ENHANCED, WALL_VIEW)
    show(trial, panel, lamp=point())
    capture("point-lite", LITE, WALL_VIEW)
    capture("point-reenabled", ENHANCED, WALL_VIEW)

    # Keep the source between wall and glass. With no translucent mesh the
    # only attenuation possible here is the physical mode's camera integral.
    near = point(position=(8.5, 4.5, 9.5), lumens=800.)
    # Update the existing API light without republishing the window. Moving to
    # the receiver side must clear the selected plane; returning must reselect it.
    trial.stream.sendall(near)
    capture("move-near", ENHANCED, WALL_VIEW)
    trial.stream.sendall(point())
    capture("point-return", ENHANCED, WALL_VIEW)
    show(trial, clear, lamp=near)
    capture("move-clear", ENHANCED, WALL_VIEW)
    capture("eye-clear", PHYSICAL, EYE_VIEW)
    show(trial, panel, lamp=near, surfaces=False)
    for name, mode in (("physical", PHYSICAL), ("lite", LITE), ("enhanced", ENHANCED), ("back", PHYSICAL)):
        capture("eye-" + name, mode, EYE_VIEW)

    values = {key: probe["rgb"] for key, probe in trial.probes.items()}
    results, failures = report["checks"], report["failures"]

    def check(label, expected, tolerance=.11):
        group = "sun" if label.startswith(("stack-", "wide-")) else label.partition("-")[0]
        background = {"sun": values["sun-opaque"], "point": values["point-dark"], "move": values["point-dark"], "eye": (0., 0., 0.)}[group]
        denominator = delta(values[group + "-clear"], background)
        observed = components_ratio(delta(values[label], background), denominator)
        results[label] = dict(measured=observed, expected=expected, tolerance=tolerance)
        if min(denominator) <= .01 or any(x is None or abs(x - y) > tolerance for x, y in zip(observed, expected)):
            failures.append(f"{label}: {observed}, expected {expected} ±{tolerance}, reference={denominator}")

    # The shadowed sample supplies the ambient reference. Reject it if the
    # opaque control did not actually block most of the incident white sun.
    shade = components_ratio(values["sun-opaque"], values["sun-clear"])
    results["sun-opaque"] = dict(measured=shade, maximum=.45)
    if any(x is None or x > .45 for x in shade):
        failures.append(f"sun-opaque: opaque/clear ratio {shade}, expected <= 0.45")
    for name in ("sun-below", "sun-restored", "stack-off", "wide-off", "point-behind", "point-unshadowed",
                 "point-restored", "point-lite", "move-near", "eye-lite", "eye-enhanced"):
        check(name, (1, 1, 1))
    for name in ("sun-green-opaque", "point-opaque"):
        check(name, (0, 0, 0), .16)
    for name in ("sun-green", "sun-stack", "stack-enhanced", "stack-lite", "wide-lite", "wide-physical",
                 "point-green", "point-reenabled", "point-return"):
        check(name, GREEN, .16)
    check("sun-red", RED, .16)
    check("stack-physical", ray_transmittance(decode(pair).boxes, SUN_PROBE, (8.5, 32.75, 8.5)))
    for name in ("eye-physical", "eye-back"):
        check(name, ray_transmittance(decode(panel).boxes, EYE_VIEW[0], EYE_VIEW[1]))


def timing(trial, args, report):
    """Measure steady main-view time. The post-window captures are excluded."""
    timeline = trial.output / "frames.csv"
    warm = 48
    report.update(warmup_frames=warm, windows=[], deltas_ms={})

    def read():
        text = timeline.read_text("utf-8-sig")
        rows = list(csv.DictReader(text[:text.rfind("\n") + 1].splitlines()))
        return rows or None

    local = args.timing_local
    view = WALL_VIEW if local else SUN_VIEW
    lamp = None
    if local:
        # Two active shadowed API positions. frames.csv counts terrain
        # lights only, so verify the actual coloured output after each window.
        lamp = frame(53, struct.pack(">IH", SCENE, 2) + b"".join(
            struct.pack(">I6B3d3f3bBH", 901+i, 0, 5, 255, 255, 255, 25,
                        x, 4.5, 13.5, 6000., 12., 0., 0, 0, -127, 40, 0)
            for i, x in enumerate((7.6, 9.4))))
    report["light_source"] = "two_api_points" if local else "sun"
    trial.begin("clear", view=view, floor=not local)
    trial.stream.sendall(lamp if local else SUN)
    publish_pose(trial.stream, view)
    trial.capture("timing-warmup", view, 3.)
    pane = window((10, 0)) if local else window((5, 0), floor=True)
    for label, packet in (("empty", trial.data["clear"]), ("window", pane)):
        show(trial, packet, floor=not local, lamp=lamp)
        trial.stream.wait_until(lambda: not trial.stream.terrain_leases)
        for order, modes in enumerate(((OFF, LITE, ENHANCED, PHYSICAL), (PHYSICAL, ENHANCED, LITE, OFF))):
            samples = {}
            for mode in modes:
                select(trial, mode)
                marker = int(wait_for(trial, read, "GPU timing records")[-1]["frame"])
                start = marker + warm + 1

                def window_rows():
                    rows = read()
                    if not rows or int(rows[-1]["frame"]) < start + args.frames - 1:
                        return None
                    return [row for row in rows if start <= int(row["frame"]) < start + args.frames]

                rows = wait_for(trial, window_rows, "complete timing window", timeout=90)
                if len(rows) != args.frames:
                    raise RuntimeError(f"Noncontiguous GPU timing records from frame {start}")
                for index, row in enumerate(rows):
                    dims = tuple(int(row[k]) for k in ("input_w", "input_h", "output_w", "output_h"))
                    if (int(row["frame"]) != start + index or int(row["scene"]) != SCENE or row["ready"] != "1"
                            or int(row["lights"]) or dims != tuple(args.size) * 2
                            or not all(math.isfinite(float(row[k])) and float(row[k]) > 0 for k in ("gpu_ms", "interval_ms"))):
                        raise RuntimeError(f"Unexpected timing record {row}")
                gpu = [float(row["gpu_ms"]) for row in rows]
                stats = dict(scene=label, order=order, mode=mode, first=start, frames=len(rows),
                             gpu_median_ms=statistics.median(gpu), gpu_p95_ms=sorted(gpu)[math.ceil(.95 * len(gpu)) - 1],
                             mean_interval_ms=statistics.mean(float(r["interval_ms"]) for r in rows))
                samples[mode] = stats["gpu_median_ms"]
                report["windows"].append(stats)
                print(stats, flush=True)
                trial.capture(f"{label}-{order}-{mode}", view, 0.)
            report["deltas_ms"][f"{label}-{order}"] = {m: v - samples[OFF] for m, v in samples.items() if m != OFF}
            # The timed variant must produce the same class of image as the
            # untimed test. Otherwise a missing path would look like a speedup.
            baseline = trial.probes[f"{label}-{order}-{OFF}"]["rgb"]
            for mode in (LITE, ENHANCED, PHYSICAL):
                name = f"{label}-{order}-{mode}"
                ratios = components_ratio(trial.probes[name]["rgb"], baseline)
                report["checks"][name] = ratios
                valid = min(baseline) > .01 and None not in ratios
                if valid and (label == "empty" or (local and mode == LITE)):
                    valid = all(abs(v - 1.) < .12 for v in ratios)
                elif valid:
                    valid = ratios[1] - max(ratios[0], ratios[2]) > .20
                if not valid:
                    report["failures"].append(f"Invalid post-timing RGB ratio {name}: {ratios}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--renderer", type=Path, required=True)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--contracts", type=Path, default=DEFAULT_CONTRACTS)
    parser.add_argument("--quality", default="High", choices=("High", "Performance", "Balanced", "RasterHigh"))
    parser.add_argument("--size", type=int, nargs=2, default=(854, 480), metavar=("WIDTH", "HEIGHT"))
    parser.add_argument("--startup-timeout", type=float, default=600.)
    parser.add_argument("--settle", type=float, default=1.2)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--timing", action="store_true", help="Profile a sunlit floor")
    group.add_argument("--timing-local", action="store_true", help="Profile two shadowed API lights and a window")
    parser.add_argument("--frames", type=int, default=96)
    parser.add_argument("--renderer-arg", action="append", default=[])
    args = parser.parse_args()
    args.timing = args.timing or args.timing_local
    if min(args.size) < 1 or args.frames < 1 or args.settle < 0:
        parser.error("Positive sizes and frame count, nonnegative settle time required")
    args.output = args.output.resolve()
    args.renderer = args.renderer.resolve(strict=True)
    args.project = args.project.resolve(strict=True)
    verify(args.contracts)
    args.path, args.port, args.lights, args.render_percent = "software", 0, 48, 100
    if args.timing:
        args.renderer_arg.append(f'-BridgeGlassTimingCsv="{args.output / "frames.csv"}"')
    report = dict(quality=args.quality, size=args.size, timing=args.timing, checks={}, failures=[])
    with launch(args, args.output, enabled=LITE, gi=False) as trial:
        if not trial.capabilities & (1 << 25):
            raise RuntimeError("API light support required")
        report["probes"] = trial.probes
        (timing if args.timing else visual)(trial, args, report)
        for label, probe in trial.probes.items():
            settings = probe["effective_settings"]
            if (settings["fixed_exposure"] is not True or settings["local_exposure_strength"] != 0
                    or settings["mega_lights"] is not False or settings["hardware_lighting"] is not False
                    or settings["lumen_diffuse_indirect_allow"] != 0 or settings["view_uses_lumen_method"] is not False
                    or tuple(probe["view_size"]) != tuple(args.size) or tuple(probe["output_size"]) != tuple(args.size)):
                report["failures"].append(f"{label}: unexpected capture settings {probe}")
    write_json(args.output / "result.json", report)
    for failure in report["failures"]:
        print(failure)
    return int(bool(report["failures"]))


if __name__ == "__main__":
    raise SystemExit(main())
