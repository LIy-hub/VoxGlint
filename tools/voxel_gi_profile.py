#!/usr/bin/env python3
"""Prepare a PrismFoundry camera pass or measure the paired UE CSV. No third-party packages."""
import argparse
import csv
import json
import math
import re
import statistics
from pathlib import Path


# View positions are at eye height in Minecraft axes. The player stays at (0.5, 76, 0.5).
VIEWS = {
    "skylight": (-50.5, 68.62, -58.5, 0, 2),
    "lantern": (-69.5, 68.62, -58.5, 0, 3),
    "orange": (-88.5, 68.62, -58.5, 0, 2),
    "mirror": (-52, 66.62, -64.5, 180, 2),
    "shaft": (-88, 46.62, -74.5, 180, 12),
    "forge": (53.5, 48.62, 48.5, 0, 12),
    "grate": (-16.5, 66.62, -48.5, -78, 2),
    "colors": (-23.5, 66.62, -66.5, 180, 4),
    "metal": (46.5, 66.62, -16.5, 165, 4),
    "plaza": (.5, 66.62, 12.5, 180, -8),
    "water": (-31.5, 66.62, -10.5, 90, 14),
    "cathedral": (.5, 67.62, 50.5, 0, -6),
}
# Two saved PrismFoundry player views, plus controlled diffuse and reflective
# scenes. Positions include standing eye height. Yaw and pitch are MC degrees.
NOISE_VIEWS = {
    "gallery": (.434, 70.489, 92.769, 115.202, 11.4),
    "aisle": (-12.336, 68.612, 73.007, 73.053, -16.8),
    "skylight": VIEWS["skylight"], "metal": VIEWS["metal"],
}
DEFAULTS = {
    "timing": "native,lumen,lumen,native,native,lumen",
    "motion": "fixed,fullclouds,native,native,fullclouds,fixed",
    "edit": "native",
    "sky": "native,cloud192,cloud144,native",
    "visual": "native,lumen",
    "filter": "native,uncached,raw,temporal,double,reference",
    "bounce": "native,perhit,uncached,perhit,native,perhit8",
    "settle": "spatial,temporal,native,reference",
    "noise": "native,diffuseview,nobounceview,native,glossy16",
    "poses": "glossy16",
    "optics": "native,diffuseview,glossy16",
    "shore": "native,unmasked,lumen,lumen,unmasked,native",
    "tunnel": "native",
}
SETTLE_OFFSETS = (0, 1, 2, 4, 8, 16, 24)
POSE_DWELL = 40
POSE_SAMPLES = 4
SKY_MODES = {"native": (256, 16, 1), "cloud192": (192, 14, 1), "cloud144": (144, 12, 1),
             "cloudstep2": (256, 16, 2), "cloudstep3": (256, 16, 3), "cloud192step2": (192, 14, 2)}
MODES = (frozenset(",".join(DEFAULTS.values()).split(",")) | set(SKY_MODES)
         | {"fixed", "fullclouds", "preset", "single", "wide"})
CLOUDS = {"default": (.5, 1., 1.), "sparse": (.2, .2, .2), "overcast": (.62, 1., 1.)}


def phases(suite, turn=False):
    """(name, poses, frames to discard at each end, screenshot count at end)."""
    if suite in ("timing", "motion"):
        capture = int(suite == "motion")
        flight = [(-60.5 + i, 78.62, 12.5, -90, 22) for i in range(120)]
        back = [(59.5 - i, 78.62, 12.5, 90, 22) for i in range(120)]
        yield "idle", flight[:1] * 120, 24, capture
        yield "fly_out", flight, 18, capture
        yield "fly_back", back, 18, capture
        yield "recovery", back[-1:] * 60, 4, capture
        yield "stopped", back[-1:] * 120, 24, capture
        if suite == "motion":
            return
        for name in ("water", "skylight", "forge", "metal"):
            yield name, [VIEWS[name]] * 120, 24, 0
    elif suite == "shore":
        yield "water", [VIEWS["water"]] * 136, 32, 8
        yield "right", [(-31.5, 66.62, -10.5, 113, 11)] * 136, 32, 8
        yield "near", [(-36.5, 65.25, -12.15, 83, 11)] * 136, 32, 8
        yield "open", [(-39.5, 66.62, -16.5, 23, 9)] * 136, 32, 8
    elif suite == "sky":
        for name, camera in (("clouds", (.5, 78.62, 12.5, 135, -24)),
                             ("plaza", VIEWS["plaza"]), ("water", VIEWS["water"])):
            yield name, [camera] * 144, 32, 4
    elif suite == "edit":
        yield "edit", [VIEWS["lantern"]] * 960, 0, 0
    elif suite == "optics":
        # The +Z wall is iron. Emitters and all five masks are behind the camera.
        yield "mirror_room", [(.5, 151.5, 3.5, 0, 0)] * 128, 32, 4
    elif suite == "tunnel":
        for mode, x in (("closed", -9.5), ("open", 10.5), ("dim", 28.5)):
            for depth in (24, 44, 54, 66):
                yield f"{mode}_{depth}", [(x, 156.62, 37.5 - depth, 0, 0)] * 96, 24, 4
    elif suite in ("filter", "bounce"):
        count, margin = (128, 32) if suite == "bounce" else (72, 16)
        for name in ("skylight", "lantern", "forge", "metal"):
            yield name, [VIEWS[name]] * count, margin, 4
    elif suite == "noise":
        for name, pose in NOISE_VIEWS.items():
            x, y, z, yaw, pitch = pose
            a = math.radians(yaw)
            yield name + "_static", [pose] * 96, 20, 16
            # Move 1.5 blocks to the side and back, recording the last 16
            # consecutive moving poses. Stop at the original eye, with no cut.
            offsets = [i / 16 for i in range(25)] + [i / 16 for i in range(23, 0, -1)]
            if turn:
                # Pure yaw at 1.5 degrees/frame. No change of eye position.
                travel = [(x, y, z, yaw + 24 * d, pitch) for d in offsets]
            else:
                travel = [(x - d * math.cos(a), y, z - d * math.sin(a), yaw, pitch) for d in offsets]
            yield name + "_move", travel, 8, 16
            # The last transient readback is at +24. Keep a six-frame gap.
            yield name + "_stop", [pose] * 72, 30, 4
    elif suite == "poses":
        # A moving high-sample reference still contains the motion filter
        # and TSR. Settle each recorded pose separately to expose that bias.
        for name, travel, _, shots in phases("noise"):
            if name.endswith("_move"):
                for i, camera in enumerate(travel[-shots:]):
                    yield f"{name}_{i:02}", [camera] * POSE_DWELL, 12, POSE_SAMPLES
    elif suite == "settle":
        for name in ("skylight", "forge", "metal"):
            x, *rest = VIEWS[name]
            # Cross a silhouette in 24 steps, then compare the first frame at
            # rest with a converged image at exactly the same eye pose.
            approach = [(x - 3, *rest)] * 48 + [(x - (24 - i) / 8, *rest) for i in range(24)]
            yield name + "_approach", approach, 16, 0
            yield name, [VIEWS[name]] * 96, 32, 4
    else:
        for name, camera in VIEWS.items():
            yield name, [camera] * 96, 24, 1


def frame_clock(suite, index):
    if suite == "poses":
        view, offset = divmod(index // POSE_DWELL, 16)
        index = view * 216 + 128 + offset
    return index / 24


def readback(suite, phase_name, offset, length, shots):
    if suite == "edit":
        return offset % 8 == 0
    arrival = (suite == "settle" and shots) or (suite == "noise" and phase_name.endswith("_stop"))
    return offset >= length - shots or bool(arrival and offset in SETTLE_OFFSETS)


def prepare(folder, suite, modes, warmup, clouds=None, turn=False, require_streams=False):
    # Coverage other than 0.5 selects the stacked weather material, even at noon.
    # Keep the default fair-weather material for the primary comparison.
    clouds = clouds or ("overcast" if suite == "sky" else "default")
    cover = CLOUDS[clouds]
    if not modes or any(mode not in MODES for mode in modes):
        raise ValueError(f"Unknown modes, choose from {sorted(MODES)}")
    if "preset" in modes and modes != ["preset"]:
        raise ValueError("Run the unmodified preset in its own process")
    if suite == "edit" and modes != ["native"]:
        raise ValueError("The edit fixture validates the production voxel path")
    if turn and (suite != "noise" or not {"native", "glossy16"} <= set(modes)):
        raise ValueError("Turning requires a noise pass with native and glossy16 in one run")
    if suite == "settle" and not {"native", "reference"} <= set(modes):
        raise ValueError("Settling comparison needs both native and reference")
    if suite == "poses" and modes != ["glossy16"]:
        raise ValueError("Stationary pose reference requires only glossy16")
    if suite == "optics" and modes != DEFAULTS["optics"].split(","):
        raise ValueError("Use the regular, reflection-disabled and high-sample mirror captures")
    if suite == "shore" and set(modes) != {"native", "unmasked", "lumen"}:
        raise ValueError("Compare both sky visibility settings with software Lumen")
    if suite != "shore" and "unmasked" in modes:
        raise ValueError("The sky visibility control requires the shore views")
    if suite not in ("noise", "poses", "optics") and {"nobounceview", "diffuseview", "glossy16"} & set(modes):
        raise ValueError("Partial composites and high-sample reflection controls require the noise diagnostic")
    if suite == "bounce":
        if set(modes) != {"native", "perhit", "perhit8", "uncached"}:
            raise ValueError("Bounce comparison requires native, perhit, perhit8 and uncached")
    elif {"perhit", "perhit8"} & set(modes):
        raise ValueError("Per-hit diagnostic modes require the bounce suite")
    if any(m.startswith("cloud") for m in modes) and suite != "sky":
        raise ValueError("Fixed cloud sample overrides are only valid in the High sky suite")
    if suite == "sky" and ("native" not in modes or set(modes) - set(SKY_MODES)):
        raise ValueError("Sky comparisons require a native baseline and only cloud sampling overrides")
    if warmup < 1:
        raise ValueError("Warmup must be at least one frame")
    folder.mkdir(parents=True, exist_ok=True)
    if any((folder / file).exists() for file in ("shot.ini", "frames.csv", "DONE.txt", "views.csv")):
        raise ValueError("Choose a fresh output directory")
    passes = [f"clean-{i:02}-{mode}" for i, mode in enumerate(modes, 1)]
    index = 0
    with (folder / "views.csv").open("w", newline="") as output:
        writer = csv.writer(output)
        for phase_name, poses, _, shots in phases(suite, turn):
            for i, camera in enumerate(poses):
                capture = readback(suite, phase_name, i, len(poses), shots)
                writer.writerow((index, frame_clock(suite, index), *camera, 70 if suite in ("noise", "poses") else 64, 0, 0, 0, *cover,
                                 2000, 9000, 100, 1, 1, 1, int(capture)))
                index += 1
    overrides = "" if modes == ["preset"] else f"VoxelModes={','.join(modes)}\n"
    (folder / "shot.ini").write_text(
        f"Trajectory={folder / 'views.csv'}\nOutputDir={folder}\nWarmupFrames={warmup}\n"
        f"BaseClock=0\nFixedFps=24\nPasses={','.join(passes)}\n{overrides}"
        f"RequireClipmap=0\nReadySeconds=2\nProfileGpu=1\nWriteRaw=0\nWritePng={int(suite != 'timing')}\n")
    (folder / "benchmark.json").write_text(json.dumps(dict(suite=suite, modes=modes, rows=index,
                                                          clouds=clouds, warmup=warmup, turn=turn,
                                                          require_streams=require_streams)))


def read_rows(path):
    # UE appends new stat columns lazily. Only the second header describes the entire file.
    with path.open(newline="") as source:
        raw = list(csv.reader(source))
    if len(raw) < 3 or not raw[-1] or raw[-1][0] != "[HasHeaderRowAtEnd]":
        raise ValueError("Missing complete UE CSV footer")
    keys = ("GPUTime", "FrameTime", "GameThreadTime", "RenderThreadTime", "RHIThreadTime")
    columns = [(i, key) for i, key in enumerate(raw[-2])
               if key.startswith(("McShot/", "McVoxel/", "GPU/", "NearBridge/WaterP2")) or key in keys]
    for values in raw[1:-2]:
        row = {key: float(values[i] or 0) if i < len(values) else 0 for i, key in columns}
        if row["McShot/Pass"] > 0:
            yield row


def percentile(values, p):
    return sorted(values)[math.ceil(p * len(values)) - 1]


def travel_changes(rows):
    changes = []
    elapsed = 0.0
    for i, row in enumerate(rows):
        if i and rows[i - 1]["McShot/Travel"] != row["McShot/Travel"]:
            changes.append(dict(row=i, limited=bool(row["McShot/Travel"]), elapsed_ms=round(elapsed, 2)))
        elapsed += row["FrameTime"]
    return changes


def cloud_changes(rows):
    """Read the actual cloud cvars. A sample reduction can precede the light budget switch."""
    changes = []
    for i, r in enumerate(rows):
        state = (int(r.get("McShot/CloudView", 0)), int(r.get("McShot/CloudShadow", 0)),
                 int(r.get("McShot/CloudStep", 1)))
        if not changes or state != (changes[-1]["view"], changes[-1]["shadow"], changes[-1]["step"]):
            changes.append(dict(row=i, view=state[0], shadow=state[1], step=state[2]))
    return changes


def recovery(rows, stop=360):
    # Return only after both subsystems match the idle configuration again.
    # A timer already under budget has no recovery cost.
    def state(r):
        return (r["McShot/Travel"], r.get("McShot/CloudView"), r.get("McShot/CloudShadow"),
                r.get("McShot/CloudStep", 1))
    idle = state(rows[stop // 6])
    stopped = rows[stop:stop + 180]
    last_limited = next((j for j in reversed(range(len(stopped))) if state(stopped[j]) != idle), -1)
    if last_limited == len(stopped) - 1:
        raise ValueError("Travel settings did not settle during the stop")
    n = last_limited + 1
    return dict(recovery_frames=n, recovery_ms=round(sum(r["FrameTime"] for r in stopped[:n]), 2))


def report_edits(folder, rows):
    with (folder / "image-metrics.csv").open(newline="") as source:
        frames = [(int(r["row"]), float(r["wall_y"])) for r in csv.DictReader(source)]
    if [i for i, _ in frames] != list(range(0, len(rows), 8)):
        raise ValueError("Missing PNGs in the edit sequence")
    if any(r.get("McVoxel/Resident", 0) <= 0 for r in rows):
        raise ValueError("Voxel volume lost during edits")
    wall = [v for _, v in frames]
    low, high = percentile(wall, .1), percentile(wall, .9)
    if high - low < 10:
        raise ValueError("Ceiling edits did not produce distinct bright and dark phases")
    changes, uploads = [], []
    for i, r in enumerate(rows):
        if r.get("McVoxel/Uploads", 0) > 0:
            uploads.append(i)
    state = wall[0] > (low + high) * .5
    for i, value in frames:
        if (state and value < low + .35 * (high - low)) or (not state and value > low + .65 * (high - low)):
            state = not state
            nearest = min(uploads, key=lambda j: abs(i - j)) if uploads else None
            if nearest is None or abs(i - nearest) > 24:
                raise ValueError(f"Wall change at {i} has no nearby GPU page upload")
            changes.append(dict(row=i, bright=state, upload=nearest, pages=int(rows[nearest]["McVoxel/Uploads"])))
    if len(changes) < 4:
        raise ValueError("Need at least two complete light changes in each direction")
    result = dict(n=len(rows), screenshots=len(frames), wall_p10=low, wall_p90=high, changes=changes,
                  frames_with_upload=len(uploads), uploads=sum(int(r["McVoxel/Uploads"]) for r in rows),
                  history_frames=sum(int(r["McVoxel/History"]) for r in rows))
    (folder / "edits.json").write_text(json.dumps(result, indent=2) + "\n")
    print(f"{len(changes)} transitions, {len(uploads)} upload frames, wall luma {low:.2f}..{high:.2f}")
    return result


def metrics(rows):
    gpu = [r["GPUTime"] for r in rows]
    frame = [r["FrameTime"] for r in rows]
    # GPU scopes sharing a Metal command encoder can be attributed to just one scope.
    # Keep the raw named counters. Do not add them up or subtract them from GPUTime.
    counters = {k: round(statistics.median(r[k] for r in rows), 4) for k in rows[0]
                if k.startswith(("GPU/", "McVoxel/")) or k.endswith("ThreadTime")
                or k in ("McShot/Indoor", "McShot/MinEV", "McShot/MaxEV", "McShot/CloudView",
                         "McShot/CloudShadow", "McShot/CloudStep")}
    return dict(n=len(rows), gpu_ms=round(statistics.median(gpu), 3),
                gpu95_ms=round(percentile(gpu, .95), 3), gpu99_ms=round(percentile(gpu, .99), 3),
                over_budget=sum(v > 1000 / 30 for v in gpu),
                wall_ms=round(statistics.median(frame), 3), wall95_ms=round(percentile(frame, .95), 3),
                travel_frames=int(sum(r["McShot/Travel"] for r in rows)),
                sections_min=int(min(r["McShot/Sections"] for r in rows)),
                sections_max=int(max(r["McShot/Sections"] for r in rows)),
                pending_max=int(max(r["McShot/Pending"] for r in rows)), counters=counters)


def section_batches(log):
    """Keep complete Fabric batches. The per-batch percentiles cannot be pooled."""
    pattern = re.compile(r"VXG1 capture kind=(blocks|air) count=(\d+) bytes=(\d+) totalNs=(\d+) "
                         r"p50Ns=(\d+) p95Ns=(\d+)")
    rows = []
    for line in log:
        m = pattern.search(line)
        if not m:
            continue
        count, size, total, median, p95 = map(int, m.groups()[1:])
        if not (count == 256 and 0 <= size <= count * (8 + 4096 * 6 + 2048 * 4)
                and 0 < median <= p95 <= total):
            raise ValueError("Invalid Fabric section capture statistics")
        rows.append(dict(kind=m[1], count=count, bytes=size, total_ns=total, p50_ns=median, p95_ns=p95))
    return rows


def check_bridge_streams(rows, required):
    # Older recordings predate the per-frame bridge stats. Partial or stalled
    # streams in a new recording must not pass as an equivalent scene.
    keys = ("McShot/WorldTimed", "McShot/VisualEffects", "McShot/VisualSequence")
    if not required and not any(k in rows[0] for k in keys):
        return
    # Visual snapshots were recorded before the timed-world counter existed.
    # Only an archived file without that whole column may omit it.
    timed = required or keys[0] in rows[0]
    if any((timed and r.get(keys[0]) != 1) or r.get(keys[1]) != 1 for r in rows):
        raise ValueError("Missing timed world or visual effects input")
    sequences = [r.get(keys[2], -1) for r in rows]
    # The producer can publish the same snapshot twice or wrap its 24-bit counter.
    if any(not 0 <= s < (1 << 24) for s in sequences) or min(sequences) == max(sequences):
        raise ValueError("Missing or stalled visual effects sequence")


def check_noise_samples(rows):
    """A median across the timing window could hide a drop on the captured frames."""
    for key in ("McVoxel/Width", "McVoxel/Height", "McVoxel/Rays", "McVoxel/Step", "McVoxel/Spatial",
                "McVoxel/Reach", "McVoxel/ProbeReach", "McVoxel/ProbePeriod", "McVoxel/GlossyLimit",
                "McShot/CloudView", "McShot/CloudShadow", "McShot/CloudStep"):
        value = rows[0][key]
        if not 0 < value < math.inf or any(r[key] != value for r in rows):
            raise ValueError(f"Noise sample budget changed or disabled: {key}")


def preset_backend(folder, modes):
    """Resolve unforced captures from the renderer, never from today's GI default."""
    if modes != ["preset"]:
        return None
    launch = (folder / "launch.txt").read_text().splitlines()
    tier = next((line[5:] for line in launch if line.startswith("tier=")), "")
    effective = dict(token.split("=", 1) for token in (folder / "effective.txt").read_text().split()
                     if "=" in token)
    if not tier or effective.get("RequestedQuality") != tier or effective.get("QualityPreset") != tier:
        raise ValueError(f"Requested preset {tier} was not applied")
    raster = tier in ("RasterHigh", "Performance")
    lumen = not raster and effective.get("SoftwareLumen") == "1"
    voxel = not raster and not lumen
    expected = dict(HWRT=0, SoftwareLumen=lumen, LumenGi=lumen, VoxelGi=voxel, MegaLights=0)
    if not lumen:
        expected["LumenReflections"] = 0
    if not voxel:
        expected["VoxelReflections"] = 0
    for name, value in expected.items():
        if effective.get(name) != str(int(value)):
            raise ValueError(f"Unexpected {name} in {tier} preset")
    if raster:
        return "raster"

    # New launchers record the expected default. Existing captures have no such
    # marker, so retain their measured backend. A console pass wins over the file.
    default = next((line.partition("=")[2] for line in launch if line.startswith("defaultSoftwareGi=")), None)
    if default is not None:
        if default not in ("native", "lumen"):
            raise ValueError(f"Unknown software GI default: {default}")
        settings = (folder / "requested.txt").read_text()
        selections = re.findall(r"(?im)^[ \t]*voxelGi[ \t]*=[ \t]*([01])[ \t]*$", settings)
        selections += re.findall(r"(?i)\bmcue\.VoxelGI(?:\s*=\s*|\s+)([01])\b", "\n".join(launch))
        requested = selections[-1] == "1" if selections else default == "native"
        if requested != voxel:
            raise ValueError(f"Unexpected VoxelGi for {tier} software GI selection")
    return "lumen" if lumen else "native"


def report(folder):
    config = json.loads((folder / "benchmark.json").read_text())
    if not (folder / "DONE.txt").is_file() or (folder / "INVALID.txt").exists():
        raise ValueError("Incomplete or invalid shot")
    if (folder / "mc.log").exists():
        with (folder / "mc.log").open(errors="replace") as log:
            batches = section_batches(log)
        if batches:
            (folder / "section-batches.json").write_text(json.dumps(batches, indent=2) + "\n")
    rows = list(read_rows(folder / "frames.csv"))
    results, pooled = [], {}
    geometry = set()
    static_views, primary_budgets = {}, {}
    expected = list(range(1, config["rows"] + 1))
    captures = [readback(config["suite"], phase, i, len(poses), shots)
                for phase, poses, _, shots in phases(config["suite"], config.get("turn")) for i in range(len(poses))]
    if len(rows) != len(expected) * len(config["modes"]):
        raise ValueError("CSV does not cover every pass")
    preset = preset_backend(folder, config["modes"])
    for number, mode in enumerate(config["modes"], 1):
        current = [r for r in rows if r["McShot/Pass"] == number]
        if [r["McShot/Index"] for r in current] != expected:
            raise ValueError(f"Missing or duplicate camera rows in pass {number}")
        if [r["McShot/Readback"] for r in current] != captures:
            raise ValueError(f"Unexpected screenshot schedule in pass {number}")
        check_bridge_streams(current, config.get("require_streams", False))
        backend = preset or mode
        voxel = backend not in ("lumen", "raster")
        if any((r["McShot/VoxelGI"], r["McShot/LumenGI"], r.get("McShot/PureRaster", 0))
               != (voxel, backend == "lumen", backend == "raster") for r in current):
            raise ValueError(f"Unexpected renderer in pass {number}")
        if config["suite"] == "edit":
            return report_edits(folder, current)
        if voxel and config["suite"] in ("motion", "timing") and "McVoxel/ProbeReach" in current[0]:
            probe_ranges = {r["McVoxel/ProbeReach"] for r in current}
            if len(probe_ranges) != 1 or min(probe_ranges) < max(r["McVoxel/Reach"] for r in current):
                raise ValueError(f"Travel changed the cached light range in pass {number}")
        start, samples, phase = 0, [], {}
        for name, poses, margin, shots in phases(config["suite"], config.get("turn")):
            end = start + len(poses)
            selected = current[start + margin:end - max(margin, shots + 4)]
            # Validate the pixels we compare as well as the frames we time.
            # Only the latter should contribute to performance statistics.
            measured = selected + [r for r in current[start:end] if r["McShot/Readback"]]
            if config["suite"] == "shore" and any(
                    r.get("McShot/WaterSky") != int(mode != "unmasked") for r in measured):
                raise ValueError(f"Water sky setting changed in {number}/{name}")
            start = end
            if not selected or any(not (0 < r["GPUTime"] < math.inf and 0 < r["FrameTime"] < math.inf)
                                   or r["McShot/Readback"] for r in selected):
                raise ValueError(f"Invalid timing sample in {number}/{name}")
            if config["suite"] == "sky":
                if any((r["McShot/CloudView"], r["McShot/CloudShadow"], r.get("McShot/CloudStep", 1))
                       != SKY_MODES[mode] for r in measured):
                    raise ValueError(f"Wrong cloud sampling in {number}/{name}")
            if voxel:
                if any(r.get("McVoxel/Resident", 0) <= 0 for r in measured):
                    raise ValueError(f"Missing resident voxel data in {number}/{name}")
                if "McVoxel/ProbePeriod" in selected[0]:
                    per_hit = mode in ("perhit", "perhit8")
                    if any((r["McVoxel/ProbePeriod"] > 0) != (mode != "uncached" and not per_hit) for r in measured):
                        raise ValueError(f"Unexpected cache state in {number}/{name}")
                    if any(bool(r.get("McVoxel/PerHit")) != per_hit for r in measured):
                        raise ValueError(f"Unexpected secondary tracing mode in {number}/{name}")
                    count = {"raw": 0, "temporal": 0, "single": 1, "double": 2, "wide": 3}.get(mode)
                    if count is not None and any(r["McVoxel/Spatial"] != count for r in measured):
                        raise ValueError(f"Unexpected spatial filter in {number}/{name}")
                    if mode in ("reference", "perhit8", "glossy16") and any(r["McVoxel/Rays"] != 8 or r["McVoxel/Step"] != 1 for r in measured):
                        raise ValueError(f"Reference rays or resolution not applied in {number}/{name}")
                    if config["suite"] == "bounce" and mode != "perhit8" and any(
                            r["McVoxel/Rays"] != 1 or r["McVoxel/Step"] != 2 or r["McShot/Travel"] for r in measured):
                        raise ValueError(f"Different primary sample budgets in {number}/{name}")
                    if mode in ("raw", "spatial") and any(r["McVoxel/History"] for r in measured):
                        raise ValueError(f"Temporal filtering still enabled in {number}/{name}")
                    if config["suite"] in ("filter", "bounce"):
                        # Include the images in these checks. A new camera or streaming edit
                        # between the timing window and the readbacks invalidates an A/B.
                        for r in measured:
                            scene = tuple(r.get("McVoxel/" + k) for k in
                                          ("Resident", "Width", "Height", "Reach", "GlossyLimit", "GlossyRays"))
                            if scene != static_views.setdefault(name, scene) or r["McShot/Travel"] or r.get("McVoxel/Debug"):
                                raise ValueError(f"Different static view or tracing settings in {number}/{name}")
                            if mode not in ("perhit8", "reference"):
                                work = (r["McVoxel/Step"], r["McVoxel/Rays"])
                                if work != primary_budgets.setdefault(name, work):
                                    raise ValueError(f"Different primary sample budgets in {number}/{name}")
                            if mode not in ("raw", "spatial") and r.get("McVoxel/History") != 1:
                                raise ValueError(f"Lost history in {number}/{name}")
                    if config["suite"] in ("noise", "poses", "optics"):
                        check_noise_samples(measured)
                        expected_debug = {"nobounceview": 6, "diffuseview": 5}.get(mode, 0)
                        if any(r.get("McVoxel/GlossyRays", 1) != (16 if mode == "glossy16" else 1) for r in measured):
                            raise ValueError(f"Wrong reflection sample count in {number}/{name}")
                        frames = current[end - len(poses):end]
                        if any(r.get("McVoxel/Debug") != expected_debug or r["McShot/Travel"] for r in measured):
                            raise ValueError(f"Different composite or travel quality in {number}/{name}")
                        if mode not in ("spatial", "raw") and any(
                                not r["McVoxel/History"] and r["McShot/Readback"] for r in frames):
                            raise ValueError(f"Lost history during noise capture in {number}/{name}")
                    if config["suite"] == "settle" and shots:
                        frames = current[end - len(poses):end]
                        if any(r["McShot/Travel"] for r in frames):
                            raise ValueError("Unexpected travel settings while settling")
                        if mode in ("temporal", "native", "reference") and any(
                                not frames[i]["McVoxel/History"] for i in SETTLE_OFFSETS):
                            raise ValueError(f"No valid history on arrival in {number}/{name}")
                    if mode == "fixed" and any(r["McShot/Travel"] for r in measured):
                        raise ValueError(f"Baseline changed quality in {number}/{name}")
            if any(r["McShot/Pending"] or r["McShot/Sections"] <= 0 for r in measured):
                raise ValueError(f"World still loading in {number}/{name}")
            geometry.update(r["McShot/Sections"] for r in measured)
            group = pooled.setdefault(mode, {})
            group.setdefault(name, []).extend(selected)
            group.setdefault("total", []).extend(selected)
            phase[name] = metrics(selected)
            samples.extend(selected)
        if start != len(current):
            raise ValueError("Camera suite changed since capture")
        total = metrics(samples)
        print(f"{number:2} {mode:10} {len(samples):4} frames   GPU p50/p95 {total['gpu_ms']:.2f}/"
              f"{total['gpu95_ms']:.2f} ms   wall p50 {total['wall_ms']:.2f} ms   "
              f"sections {total['sections_min']}..{total['sections_max']}   pending max {total['pending_max']}")
        result = dict(pass_number=number, mode=mode, total=total, phases=phase,
                      travel_changes=travel_changes(current), cloud_changes=cloud_changes(current))
        if config["suite"] in ("motion", "timing"):
            result.update(recovery(current))
        results.append(result)
    if len(geometry) != 1:
        raise ValueError("Visible section count changed between samples")
    summary = {mode: {name: metrics(items) for name, items in group.items()} for mode, group in pooled.items()}
    (folder / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    (folder / "metrics.json").write_text(json.dumps(results, indent=2) + "\n")
    return results


def verify_tests(folder):
    """UE can exit with status zero even when a readback assertion failed."""
    log = (folder / "tests.log").read_text(errors="replace")
    results = re.findall(r"Test Completed\. Result=\{([^}]+)\} Name=\{[^}]+\} Path=\{([^}]+)\}", log)
    failed = [path for status, path in results if status != "Success"]
    if failed:
        raise ValueError("UE tests failed: " + ", ".join(failed))
    end = re.search(r"Automation Test Queue Empty (\d+) tests performed", log)
    if not end or int(end[1]) != len(results):
        raise ValueError("Incomplete UE automation log")
    required = {"MinecraftUEViewer.VoxelGI." + test for test in
                ("RollingWindow", "SectionValidation", "GPU.AirLight", "GPU.BlockIntervals", "GPU.Directions",
                 "GPU.IrradianceReuse", "GPU.JointFilter", "GPU.PageReuse", "GPU.RayReference")}
    required.add("MinecraftUEViewer.Water.P2CasterRaster")
    missing = required - {path for _, path in results}
    if missing:
        raise ValueError("Missing voxel tests: " + ", ".join(sorted(missing)))
    rays = re.search(r"(\d+) reference rays, (\d+) hits, (\d+) with glass transmission", log)
    if (not rays or int(rays[1]) < 1536 or not 0 < int(rays[3]) <= int(rays[2]) <= int(rays[1])
            or "3840 rolling-window rays checked against CPU sections." not in log
            or "57344 hemisphere directions checked." not in log
            or "Water shadow readback requires" in log or "deferred SM5 or above" in log):
        raise ValueError("Missing or skipped voxel GPU readback")
    print(f"{len(results)} tests passed. {rays[0]}.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("prepare", "report", "verify-tests"))
    parser.add_argument("directory", type=Path)
    parser.add_argument("--suite", choices=tuple(DEFAULTS), default="timing")
    parser.add_argument("--modes", help="Comma-separated methods in playback order")
    parser.add_argument("--warmup", type=int, default=130)
    parser.add_argument("--turn", action="store_true", help="Noise suite with a fixed eye and 36 degree yaw")
    parser.add_argument("--clouds", choices=tuple(CLOUDS), help="Override the suite's cloud coverage and layers")
    args = parser.parse_args()
    folder = args.directory.resolve()
    if args.action == "prepare":
        prepare(folder, args.suite, (args.modes or DEFAULTS[args.suite]).split(","), args.warmup,
                args.clouds, args.turn, require_streams=True)
    elif args.action == "verify-tests":
        verify_tests(folder)
    else:
        report(folder)


if __name__ == "__main__":
    main()
