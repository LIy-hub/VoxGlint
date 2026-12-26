#!/usr/bin/env python3
"""Build a local performance and screenshot comparison from verified VoxGlint captures."""
import argparse
import csv
import json
import math
import os
import re
import statistics
from pathlib import Path
from urllib.parse import quote

from voxel_gi_profile import (CLOUDS, NOISE_VIEWS, POSE_DWELL, POSE_SAMPLES, SETTLE_OFFSETS, VIEWS,
                              frame_clock, phases, preset_backend, read_rows, readback)


def read(folder, name):
    return json.loads((folder / name).read_text())


def records(folder, name="image-metrics.csv"):
    with (folder / name).open(newline="") as stream:
        return list(csv.DictReader(stream))


def cinematic_lighting(folder):
    backend = preset_backend(folder, ["preset"])
    # Do not label a user-selected software path as automatic hardware fallback.
    settings = (folder / "requested.txt").read_text()
    commands = (folder / "launch.txt").read_text()
    if "tier=Cinematic" not in commands.splitlines():
        raise ValueError("Expected Cinematic preset")
    automatic = (not re.search(r"(?im)^\s*(?:hardwareLighting|voxelGi)\s*=", settings)
                 and not re.search(r"(?i)(mcue\.VoxelGI|r\.RayTracing)\b", commands))
    return dict(backend=backend, automatic=automatic,
                legacy_default=automatic and backend == "native" and "defaultSoftwareGi=" not in commands)


def check_shore(images, meta):
    areas = {("water", "building"), ("water", "sky"), ("water", "shore")}
    areas.update((key, "frame") for key in ("water", "right", "near", "open"))
    expected = {(f"clean-{i:02}-{mode}", *area) for i, mode in enumerate(meta["modes"], 1) for area in areas}
    if len(images) != len(expected) or {(r["mode"], r["view"], r["area"]) for r in images} != expected:
        raise ValueError("Missing or duplicated shore sample")
    for r in images:
        for key in ("mean_y", "mae_vs_lumen", "frame_delta", "pct_gt16"):
            if not 0 <= float(r[key]) <= (100 if key == "pct_gt16" else 255):
                raise ValueError(f"Invalid shore sample for {key}")


def check_optics(images):
    """Check only relative visibility and tint, not a particular exposure."""
    spots = ("opaque", "red", "gap", "slab", "pane", "open")
    passes = ("clean-01-native", "clean-02-diffuseview", "clean-03-glossy16")
    values = {(r["mode"], r["spot"]): r for r in images}
    if (len(images) != len(values) or set(values) != {(p, s) for p in passes for s in spots}
            or any(not 0 <= float(r[k]) <= 255 for r in images for k in ("luma", "red", "green", "blue"))):
        raise ValueError("Missing, duplicate or invalid mirror samples")
    for m in (passes[0], passes[2]):
        def gain(spot, key="luma"):
            return float(values[m, spot][key]) - float(values[passes[1], spot][key])
        if (gain("open") <= max(0, gain("opaque")) or gain("gap") <= max(0, gain("slab"))
                or gain("red", "red") <= gain("red", "blue") or gain("pane", "blue") <= gain("pane", "red")):
            raise ValueError(f"Wrong reflected visibility or tint in {m}")


def check_tunnel(images):
    # These are coarse regression limits for this particular noon fixture.
    # An all-black image must fail too: the daylit end wall is the positive control.
    for pass_name in {row["mode"] for row in images if row["mode"].endswith("-native")}:
        values = {r["view"]: float(r["wall_y"]) for r in images if r["mode"] == pass_name}
        for distance in (24, 44, 54, 66):
            closed, dim, sun = (values.get(f"{key}_{distance}", -1) for key in ("closed", "dim", "open"))
            if not (32 < sun <= 255 and 0 <= closed < .08 * sun and 0 <= dim < .25 * sun):
                raise ValueError(f"Check light leakage or missing daylight at {distance}.5 blocks: "
                                 f"closed={closed}, dim={dim}, sun={sun}")
        for row in images:
            if row["mode"] == pass_name and row["view"].startswith(("closed_", "dim_")):
                if int(row.get("bright_pixels", -1)) != 0:
                    raise ValueError(f"Check bright pixels outside the center of {row['view']}")
    if not any(r["mode"].endswith("-native") for r in images):
        raise ValueError("Tunnel check needs native frames")


def check_views(folder, meta):
    # The template labels images by camera name. Reject older routes with a
    # different pose or phase order, even when the row numbers still match.
    poses = ((p, readback(meta["suite"], phase, j, len(group), shots))
             for phase, group, _, shots in phases(meta["suite"], meta.get("turn")) for j, p in enumerate(group))
    weather = CLOUDS[meta["clouds"]]
    with (folder / "views.csv").open(newline="") as stream:
        rows = csv.reader(stream)
        count = 0
        for i, (pose, capture) in enumerate(poses):
            row = next(rows, [])
            if (len(row) != 21 or int(row[0]) != i or float(row[1]) != frame_clock(meta["suite"], i)
                    or tuple(map(float, row[2:11])) != (*pose, 70 if meta["suite"] in ("noise", "poses") else 64, 0, 0, 0)
                    or tuple(map(float, row[11:20])) != (*weather, 2000, 9000, 100, 1, 1, 1)
                    or row[20] != str(int(capture))):
                raise ValueError(f"Camera or weather mismatch at {folder.name}/{i}")
            count += 1
        if count != meta["rows"] or next(rows, None) is not None:
            raise ValueError(f"Camera length mismatch in {folder.name}")


def check_noise(images, meta, motion_only=False):
    masks = {}
    expected = {"move"} if motion_only else {"static", "move", "settled", *(f"stop{k}" for k in SETTLE_OFFSETS)}
    if len(images) != len(NOISE_VIEWS) * len(meta["modes"]) * len(expected):
        raise ValueError("Missing or duplicate noise measurements")
    for i, method in enumerate(meta["modes"], 1):
        name = f"clean-{i:02}-{method}"
        for view in NOISE_VIEWS:
            rows = [r for r in images if r["mode"] == name and r["view"] == view]
            if len(rows) != len(expected) or {r["phase"] for r in rows} != expected:
                raise ValueError(f"Missing or duplicate noise measurements in {view}/{name}")
            for r in rows:
                if not 0 <= float(r["mae_vs_reference"]) <= 255 or not 0 <= float(r["edge_mae"]) <= 255:
                    raise ValueError("Invalid reference error")
                if "floor_grain" in r and view == "gallery" and r["phase"] == "static":
                    # Mean absolute high-pass residual of the mean cannot be
                    # greater than the mean absolute residual of each frame.
                    if not 0 <= float(r["floor_fixed"]) <= float(r["floor_grain"]) + .0002 <= 510.001:
                        raise ValueError("Invalid stable grain estimate")
                if "mirror_lag" in r and view == "metal" and r["phase"] == "move":
                    count = int(r["mirror_lag_n"] or 0)
                    if (count <= 0 or count != masks.setdefault("mirror_motion", count)
                            or not math.isfinite(float(r["mirror_lag"]))):
                        raise ValueError("Invalid mirror motion projection")
                if r["phase"] == "move" or r["phase"].startswith("stop"):
                    count = int(r.get("lag_n") or 0)
                    if (count <= 0 or count != masks.setdefault((view, r["phase"]), count)
                            or not math.isfinite(float(r["lag_projection"])) or not 0 <= float(r["lag_mae"]) <= 255):
                        raise ValueError("Invalid motion mask or residual")
                if view == "metal" and (r["phase"] != "move" or "tile_deltas" in r):
                    count = int(r.get("reflection_n") or 0)
                    if (count <= 0 or count != masks.setdefault(("mirror", r["phase"]), count)
                            or not math.isfinite(float(r["reflection_contrast"]))
                            or not 0 <= float(r["reflection_edge_mae"]) <= 255):
                        raise ValueError("Invalid reflection mask or error")
                if r["phase"] in ("static", "move", "settled"):
                    if "tile_deltas" in r and r["phase"] != "settled":
                        values = [float(x) for x in r["tile_deltas"].split()]
                        if (len(values) != 32 * 18 or any(not 0 <= v <= 510 for v in values)
                                or abs(max(values) - float(r["worst40"])) > .0002
                                or abs(sum(values) / len(values) - float(r["delta"])) > .002):
                            raise ValueError("Noise tile map disagrees with the measured frames")
                    if not 0 <= float(r["pct_gt16"]) <= float(r["pct_gt4"]) <= 100:
                        raise ValueError("Invalid fraction of unstable pixels")
                    if not 0 <= float(r["p99"]) <= float(r["p999"]) <= 510:
                        raise ValueError("Invalid noise percentiles")


def check_study_routes(rows, modes, length):
    """Only trust archived A/B captures when the render thread confirmed each permutation."""
    if not {"native", "legacygi", "glossy16"} <= set(modes) or length <= 0:
        raise ValueError("Expected a paired run with a high-sample reference")
    count = 0
    for row in rows:
        index, offset = divmod(count, length)
        if (index >= len(modes) or row["McShot/Pass"] != index + 1 or row["McShot/Index"] != offset + 1
                or row.get("McVoxel/LegacyStudy") != (modes[index] == "legacygi")):
            raise ValueError("Mismatched shader permutation in paired capture")
        count += 1
    if count != length * len(modes):
        raise ValueError("Incomplete paired capture")


def check_noise_budgets(before, after, reference):
    """Equal launch commands alone cannot rule out a resolution or lighting fallback."""
    common = ("Width", "Height", "Resident", "GlossyLimit", "Reach", "ProbeReach", "ProbePeriod",
              "Spatial", "CloudView", "CloudShadow", "CloudStep", "sections_min", "sections_max")
    for phase, old in before.items():
        new, ref = after[phase], reference[phase]
        for key in common:
            if old[key] != new[key] or old[key] != ref[key]:
                raise ValueError(f"Noise runs differ in {phase}/{key}")
        if old["GlossyLimit"] <= 0 or old.get("GlossyRays", 1) != 1 or new["GlossyRays"] != 1:
            raise ValueError("Expected one reflection ray on both revisions")
        if (old["Step"], old["Rays"]) != (new["Step"], new["Rays"]):
            raise ValueError("Noise comparison changed the primary ray budget")
        if (ref["Step"], ref["Rays"], ref["GlossyRays"]) != (1, 8, 16):
            raise ValueError("Expected a full internal resolution 8 + 16 sample reference")


def check_pose_budgets(moving, poses):
    fields = ("Width", "Height", "GlossyLimit", "GlossyRays", "Reach", "ProbeReach", "ProbePeriod",
              "Spatial", "Rays", "Step", "CloudView", "CloudShadow", "CloudStep", "sections_min", "sections_max")
    for view in NOISE_VIEWS:
        key = view + "_move"
        metadata = moving[key]
        for i in range(16):
            for field in fields:
                if poses[f"{key}_{i:02}"][field] != metadata[field]:
                    raise ValueError(f"Stationary pose differs in {view}/{i}/{field}")


def pose_coverage(rows, frozen, passes):
    # The aisle crosses a 16-block page boundary during the timing interval
    # and crosses back on the first captured frame. Match actual readbacks.
    samples = {}
    for row in rows:
        if not row["McShot/Readback"]:
            continue
        index = int(row["McShot/Index"]) - 1
        if frozen:
            key, offset = divmod(index, POSE_DWELL)
            if offset < POSE_DWELL - POSE_SAMPLES:
                raise ValueError("Unexpected stationary readback")
        else:
            view, offset = divmod(index, 216)
            if not 128 <= offset < 144:
                continue
            key = view * 16 + offset - 128
        slot = (int(row["McShot/Pass"]), offset)
        group = samples.setdefault(key, {})
        if not 1 <= slot[0] <= passes or slot in group:
            raise ValueError("Repeated or unknown camera pass")
        group[slot] = (row["McVoxel/Resident"], row["McShot/Sections"], row["McShot/Pending"])
    if set(samples) != set(range(len(NOISE_VIEWS) * 16)):
        raise ValueError("Missing stationary or moving readback")
    result = {}
    for key, group in samples.items():
        values = set(group.values())
        if len(group) != passes * (POSE_SAMPLES if frozen else 1) or len(values) != 1:
            raise ValueError("Inconsistent geometry across repeated readbacks")
        result[key] = values.pop()
        pages, sections, pending = result[key]
        if not (pages > 0 and sections > 0 and pending == 0):
            raise ValueError("No settled world at the selected camera")
    return result


def water_redraws(rows):
    """Match the work actually submitted, including grid-only shadow updates."""
    events = []
    for i, row in enumerate(rows):
        air = row.get("NearBridge/WaterP2AirQuads", 0)
        wet = row.get("NearBridge/WaterP2RefractedQuads", 0)
        if not (air or wet):
            continue
        # On Metal the render thread, GPU and engine frame timer report on
        # different ticks. Use a short, disjoint window without any readbacks.
        window = rows[i:i+4]
        if len(window) != 4 or any(
                r["McShot/Pass"] != row["McShot/Pass"] or r["McShot/Index"] != row["McShot/Index"] + offset
                or r["McShot/Readback"] or r.get("McShot/Pending", 0)
                or (offset and (r["NearBridge/WaterP2AirQuads"] or r["NearBridge/WaterP2RefractedQuads"]))
                for offset, r in enumerate(window)):
            raise ValueError("Overlapping or incomplete water shadow redraw")
        times = [max(r[k] for r in window) for k in ("GPU/McWaterP2Shadows", "GPUTime", "FrameTime")]
        if not all(0 < t < math.inf for t in times):
            raise ValueError("Missing water shadow timing")
        events.append(((row["McShot/Pass"], row["McShot/Index"], air, wet, row["McShot/Sections"]), times))
    if not events:
        raise ValueError("No water shadow redraws to compare")
    return events


def compare_redraws(before, after):
    if [k for k, _ in before] != [k for k, _ in after]:
        raise ValueError("Water shadow redraws differ in location or geometry")
    def summary(events):
        shadow, gpu, wall = zip(*(t for _, t in events))
        return dict(n=len(events), shadow=statistics.median(shadow), peak=max(shadow),
                    gpu=statistics.median(gpu), wall=statistics.median(wall), slow=sum(t > 66.67 for t in wall))
    return [summary(before), summary(after)]


def capture_versions(folder):
    # Read the actual Fabric client rather than today's Gradle defaults. The same
    # save and camera file can render differently after atlas or weather changes.
    result = {}
    mc = folder / "mc.log"
    if mc.is_file():
        log = mc.read_text(errors="replace")
        game = re.search(r"Loading Minecraft ([\w.+-]+) with Fabric Loader ([\w.+-]+)", log)
        bridge = re.search(r"(?m)^\s*-\s+minecraft_ue_bridge\s+([\w.+-]+)", log)
        if game:
            result.update(game=game[1], loader=game[2])
        if bridge:
            result["bridge"] = bridge[1]
    ue = folder / "ue.log"
    if ue.is_file():
        bounds = re.search(r"Received Minecraft atlas sprite bounds (\d+x\d+), mips=(\d+) sprites=(\d+)",
                           ue.read_text(errors="replace"))
        if bounds:
            result.update(atlas=bounds[1], mips=int(bounds[2]), sprites=int(bounds[3]))
    return result


def check_versions(data):
    # Independent sections can include historical results. Each numerical
    # comparison with an external reference must stay within its own build.
    for roles in (("noise", "noise_before", "noise_ref", "noise_high", "poses"),
                  ("motion", "motion_before"), ("visual", "cine"), ("tunnel", "tunnel_before")):
        selected = [data[k] for k in roles if k in data]
        for key in ("game", "bridge", "loader", "atlas", "mips", "sprites"):
            if len({entry[key] for entry in selected if key in entry}) > 1:
                raise ValueError(f"Different {key} in {roles[0]} comparison")


def collect(root, folder, role):
    folder = folder.resolve()
    meta = read(folder, "benchmark.json")
    suite = {"cine": "visual", "raster": "visual", "split": "timing", "weather": "sky", "tunnel_before": "tunnel",
             "noise_before": "noise", "noise_ref": "noise", "turn": "noise", "noise_high": "noise",
             "motion_before": "motion"}.get(role, role)
    if bool(meta.get("turn")) != (role == "turn"):
        raise ValueError("Cannot exchange a yaw sequence with a lateral sequence")
    if meta["suite"] != suite or not (folder / "DONE.txt").is_file() or (folder / "INVALID.txt").exists():
        raise ValueError(f"Not a completed {suite} run: {folder}")
    check_views(folder, meta)
    if (folder / "other-editor.txt").exists():
        raise ValueError(f"Another UnrealEditor overlapped this run, repeat it in isolation: {folder}")
    if role in ("sky", "weather") and meta["clouds"] != ("default" if role == "sky" else "overcast"):
        raise ValueError(f"Wrong cloud material for {role}")
    launch = (folder / "launch.txt").read_text()
    cinematic = role == "cine" or (suite in ("noise", "poses", "optics") and role != "noise_high")
    tier = "Cinematic" if cinematic else "High"
    if role == "raster":
        tier = "RasterHigh"
    if f"tier={tier}\n" not in launch:
        raise ValueError(f"Expected {tier} for {role}")
    if role == "split" and "mcue.VoxelGI.SplitTiming 1" not in launch:
        raise ValueError("Split timings require separate Metal encoders")
    if role == "timing" and "SplitTiming 1" in launch:
        raise ValueError("Use a regular timing capture without encoder markers")
    if role in ("cine", "raster") and (meta["modes"] != ["preset"] or "VoxelModes=" in (folder / "shot.ini").read_text()):
        raise ValueError(f"Use the {tier} preset without mode overrides")

    def url(name):
        file = folder / name
        if not file.is_file():
            raise FileNotFoundError(file)
        return quote(os.path.relpath(file, root))

    result = dict(raw=url("frames.csv"), config=url("benchmark.json"), log=url("ue.log"),
                  split_timing="mcue.VoxelGI.SplitTiming 1" in launch,
                  summary=url("edits.json" if role == "edit" else "summary.json"), views={})
    result.update(capture_versions(folder))
    if (folder / "power.txt").is_file() or suite in ("motion", "noise", "poses", "timing"):
        supplies = set(re.findall(r"Now drawing from '([^']+)'", (folder / "power.txt").read_text()))
        result["power"] = url("power.txt")
        result["supply"] = ("接电" if supplies == {"AC Power"} else "电池" if supplies == {"Battery Power"}
                            else "电源切换" if len(supplies) > 1 else "供电未知")
    if role == "cine":
        result.update(cinematic_lighting(folder))
    if (folder / "image-metrics.csv").is_file():
        result["imageMetrics"] = url("image-metrics.csv")
    if role == "edit":
        edits = read(folder, "edits.json")
        series = records(folder)
        result["edits"] = edits
        result["series"] = [(int(r["row"]), float(r["wall_y"])) for r in series]
        # Pick actual frames away from a switch, based on the two measured brightness levels.
        for mode, level in (("dim", edits["wall_p10"]), ("lit", edits["wall_p90"])):
            stable = [r for r in series if all(abs(int(r["row"]) - c["row"]) >= 24 for c in edits["changes"])]
            pick = min(stable or series, key=lambda r: abs(float(r["wall_y"]) - level))
            result["views"][mode] = {"lantern": url(f'{pick["pass"]}/frame_{int(pick["row"]):05}.png')}
        return result

    if suite in ("filter", "bounce", "sky", "settle", "tunnel", "noise", "optics", "shore"):
        result["images"] = records(folder)
        if suite == "optics":
            check_optics(result["images"])
        elif suite == "shore":
            check_shore(result["images"], meta)
        elif role == "tunnel":
            check_tunnel(result["images"])
        elif suite == "noise":
            check_noise(result["images"], meta)
            if "legacygi" in meta["modes"]:
                check_study_routes(read_rows(folder / "frames.csv"), meta["modes"], meta["rows"])
                result["paired"] = True
            for i, mode in enumerate(meta["modes"], 1):
                if mode in result["views"]:
                    continue
                shots = result["views"][mode] = {}
                for j, view in enumerate(NOISE_VIEWS):
                    for phase, offsets in (("static", range(80, 96)), ("move", range(128, 144)),
                                           ("stop", [*(144+k for k in SETTLE_OFFSETS), 212, 213, 214, 215])):
                        shots.setdefault(phase, {})[view] = [
                            url(f"clean-{i:02}-{mode}/frame_{j*216+k:05}.png") for k in offsets]
    if suite == "poses":
        if meta["modes"] != ["glossy16"]:
            raise ValueError("Stationary poses require a high-sample reference")
        result["views"]["move"] = {
            name: [url(f"clean-01-glossy16/frame_{(i*16+j+1)*POSE_DWELL-1:05}.png") for j in range(16)]
            for i, name in enumerate(NOISE_VIEWS)}
    raw = read(folder, "summary.json")
    selected = ("McVoxel/Width", "McVoxel/Height", "McVoxel/Step", "McVoxel/Rays", "McVoxel/Spatial",
                "McVoxel/Resident", "McVoxel/GlossyLimit", "McVoxel/GlossyRays", "McVoxel/Reach",
                "McVoxel/ProbeReach", "McVoxel/ProbePeriod", "McShot/CloudView", "McShot/CloudShadow",
                "McShot/CloudStep", "GPU/VolumetricCloud",
                "GPU/TemporalSuperResolution", "GPU/SingleLayerWater", "GPU/McVoxelIrradiance",
                "GPU/McVoxelTrace", "GPU/McVoxelTemporal", "GPU/McVoxelSpatial", "GPU/McVoxelComposite",
                "GPU/LumenSceneLighting", "GPU/LumenScreenProbeGather", "GPU/LumenReflections",
                "GPU/ScreenSpaceReflections", "GPU/ShadowDepths")
    for mode, group in raw.items():
        for row in group.values():
            counters = row.pop("counters")
            row.update({k.split("/")[-1]: counters[k] for k in selected if k in counters})
    result["data"] = raw
    result["runs"] = []
    for m in read(folder, "metrics.json"):
        record = {k: m[k] for k in ("mode", "recovery_frames", "recovery_ms", "cloud_changes",
                                    "travel_changes") if k in m}
        if role == "timing":
            record.update({k: m["total"][k] for k in ("gpu_ms", "gpu95_ms", "wall_ms", "wall95_ms",
                                                       "over_budget", "n")})
        result["runs"].append(record)
    if suite in ("visual", "filter", "bounce", "motion", "sky", "settle", "tunnel", "optics", "shore"):
        for i, mode in enumerate(meta["modes"], 1):
            if mode in result["views"]:
                continue
            row, shots = -1, {}
            for scene, poses, _, count in phases(suite):
                row += len(poses)
                if count:
                    shots[scene] = url(f"clean-{i:02}-{mode}/frame_{row:05}.png")
                    if suite == "settle" and mode == "native":
                        result["views"].setdefault("arrival", {})[scene] = url(
                            f"clean-{i:02}-{mode}/frame_{row+1-len(poses):05}.png")
            result["views"][mode] = shots
    if role == "timing" or suite in ("noise", "poses", "motion"):
        if role == "timing" and (folder / "section-batches.json").is_file():
            result["batches"] = read(folder, "section-batches.json")
            result["batchData"] = url("section-batches.json")
        log = (folder / "ue.log").read_text(errors="replace")
        device = re.search(r"LogRHI:\s+Name: ([^\n]+)", log)
        result["device"] = device.group(1).strip() if device else "Metal"
        result["clouds"] = meta.get("clouds", "sparse")
        if role == "timing" and not {"native", "lumen"} <= raw.keys():
            raise ValueError("Timing must include native and lumen")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="Local HTML file, e.g. ue-renderer/Saved/Profiling/VoxelGI/index.html")
    for key in ("timing", "visual", "filter", "edit", "motion", "motion_before", "split", "cine", "sky", "weather", "noise_high",
                "settle", "tunnel", "tunnel_before", "bounce", "noise", "noise_before", "noise_ref", "poses", "turn", "optics", "raster", "shore"):
        parser.add_argument("--" + key.replace("_", "-"), type=Path, required=key in ("timing", "visual"),
                            help=f"Directory with validated {key} results")
    args = vars(parser.parse_args())
    path = args.pop("output").resolve()
    if path.suffix.lower() != ".html":
        raise ValueError("Expected an HTML output file")
    data = {key: collect(path.parent, value, key) for key, value in args.items() if value}
    check_versions(data)
    if args["motion_before"]:
        old, new = args["motion_before"], args["motion"]
        if (not new or data["motion"]["supply"] not in ("接电", "电池")
                or read(old, "benchmark.json")["warmup"] != read(new, "benchmark.json")["warmup"]
                or any((old / name).read_bytes() != (new / name).read_bytes()
                           for name in ("views.csv", "launch.txt"))
                or any(data["motion_before"][k] != data["motion"][k] for k in ("device", "supply"))
                or [m["mode"] for m in data["motion_before"]["runs"]] != [m["mode"] for m in data["motion"]["runs"]]
                or any(data["motion_before"]["data"][mode]["idle"][key] != data["motion"]["data"][mode]["idle"][key]
                       for mode in data["motion"]["data"] for key in ("Width", "Height", "Rays", "Step"))):
            raise ValueError("Water shadow comparison needs identical settings and cameras")
        data["motion"]["redraws"] = compare_redraws(*(water_redraws(list(read_rows(f / "frames.csv"))) for f in (old, new)))
    if args["optics"]:
        signals = data["optics"]["data"]
        check_noise_budgets(signals["diffuseview"], signals["native"], signals["glossy16"])
    for key in ("turn", "noise_high"):
        if not args[key]:
            continue
        t = data[key]
        if (not {"native", "glossy16"} <= t["views"].keys()
                or {r["reference_run"] for r in t["images"]} != {args[key].resolve().name}):
            raise ValueError(f"{key} comparison needs its own high-sample reference")
        check_noise_budgets(t["data"].get("legacygi", t["data"]["native"]),
                            t["data"]["native"], t["data"]["glossy16"])
    if args["noise_high"] and args["noise"] and (
            (args["noise_high"] / "views.csv").read_bytes() != (args["noise"] / "views.csv").read_bytes()):
        raise ValueError("High and Cinematic noise captures need matching camera routes")
    if args["noise"] or args["noise_before"] or args["noise_ref"] or args["poses"]:
        reference = args["noise_ref"] or args["noise"]
        paired = data.get("noise", {}).get("paired")
        if paired and (args["noise_before"] or args["noise_ref"]):
            raise ValueError("Paired runs already include both revisions and the reference")
        if (not args["noise"]
                or "glossy16" not in data.get("noise_ref", data["noise"])["views"]
                or not all("native" in data[key]["views"] for key in ("noise", "noise_before") if args[key])):
            raise ValueError("Noise comparison needs the native pass and the 16-ray reference")
        before = (data["noise"]["data"]["legacygi"] if paired
                  else data.get("noise_before", data["noise"])["data"]["native"])
        check_noise_budgets(before, data["noise"]["data"]["native"],
                            data.get("noise_ref", data["noise"])["data"]["glossy16"])
        masks = {}
        for key in ("noise_before", "noise", "noise_ref"):
            if not args[key]:
                continue
            if {r["reference_run"] for r in data[key]["images"]} != {reference.resolve().name}:
                raise ValueError("Noise comparison requires one matched reference")
            for row in data[key]["images"]:
                n = (row["lag_n"], row["reflection_n"], row.get("mirror_lag_n"))
                if n != masks.setdefault((row["view"], row["phase"]), n):
                    raise ValueError("Noise comparison requires matching motion and reflection masks")
            for filename in ("views.csv", "launch.txt", "requested.txt"):
                if (reference / filename).read_bytes() != (args[key] / filename).read_bytes():
                    raise ValueError(f"Noise comparison requires matching {filename}")
    if args["poses"]:
        frozen = args["poses"].resolve()
        coverage = pose_coverage(read_rows(frozen / "frames.csv"), True, 1)
        check_pose_budgets(data.get("noise_ref", data["noise"])["data"]["glossy16"], data["poses"]["data"]["glossy16"])
        for filename in ("launch.txt", "requested.txt"):
            if (frozen / filename).read_bytes() != (reference / filename).read_bytes():
                raise ValueError(f"Stationary pose comparison requires matching {filename}")
        masks = {}
        for key in ("noise_before", "noise", "noise_ref"):
            if not args[key]:
                continue
            folder = args[key].resolve()
            rows = records(folder, "pose-metrics.csv")
            meta = read(folder, "benchmark.json")
            if pose_coverage(read_rows(folder / "frames.csv"), False, len(meta["modes"])) != coverage:
                raise ValueError("Different resident pages or scene sections at matching poses")
            check_noise(rows, meta, motion_only=True)
            for r in rows:
                totals = (r["lag_n"], r["reflection_n"], r["mirror_lag_n"])
                if r["reference_run"] != frozen.name or totals != masks.setdefault(r["view"], totals):
                    raise ValueError("Different reference or motion masks for stationary poses")
            data[key]["poses"] = rows
            data[key]["poseMetrics"] = quote(os.path.relpath(folder / "pose-metrics.csv", path.parent))
    if args["cine"] and (args["visual"] / "views.csv").read_bytes() != (args["cine"] / "views.csv").read_bytes():
        raise ValueError("High and Cinematic camera routes must match")
    if args["tunnel_before"]:
        for filename in ("views.csv", "launch.txt", "requested.txt"):
            if not args["tunnel"] or (args["tunnel_before"] / filename).read_bytes() != (args["tunnel"] / filename).read_bytes():
                raise ValueError(f"Tunnel comparison requires matching {filename}")
    for mode in ("native", "lumen"):
        if set(data["visual"]["views"].get(mode, {})) != set(VIEWS):
            raise ValueError("Visual comparison needs both native and lumen")
    template = Path(__file__).with_suffix(".html").read_text()
    payload = json.dumps(data, ensure_ascii=False, allow_nan=False, separators=(",", ":")).replace("<", "\\u003c")
    path.write_text(template.replace("/* CAPTURES */", payload))
    print(path)


if __name__ == "__main__":
    main()
