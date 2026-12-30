"""Compare P3 control A/B captures. Fixed frame cap means frame_ms includes idle time."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
from statistics import median

import numpy as np
from PIL import Image

METRICS = ("gpu_ms", "game_ms", "render_ms", "frame_ms")


def read_gpu_events(path):
    event_file = path / "gpu-events-001.csv"
    fields = ("GPU/McWaterFFT", "GPU/McWaterCaustics", "GPU/McWaterRipples",
              "GPU/SingleLayerWaterDepthPrepass", "GPU/SingleLayerWater",
              "RHI/DrawCalls", "GPUMem/LocalUsedMB", "PSO/PSOMisses", "PSO/PSOComputeMisses")
    with event_file.open(encoding="utf-8-sig") as stream:
        rows = []
        for row in csv.DictReader(stream):
            if row["EVENTS"] in ("EVENTS", "[HasHeaderRowAtEnd]", "[hasheaderrowatend]"):
                break
            rows.append([float(row[k]) for k in fields])
    if not rows or not np.isfinite(rows).all():
        raise ValueError(f"{path} has missing or invalid GPU events")
    return {"frames": len(rows),
            "events": {k: dict(zip(("p50", "p95", "max"), np.percentile(column, (50, 95, 100)).tolist()))
                       for k, column in zip(fields, np.array(rows).T)}}


def hardware(path):
    # Whole-device telemetry includes other processes, unlike GPUMem/LocalUsedMB.
    monitor = path.with_name(path.name + "-hardware.csv")
    if not monitor.exists():
        return None
    with monitor.open(encoding="utf-8-sig") as stream:
        rows = list(csv.reader(stream))[1:]
    if len(rows) < 60:
        raise ValueError(f"{monitor}: missing 60s of telemetry")
    result = {}
    for i, key in enumerate(("temperature_c", "graphics_mhz", "device_mib", "busy_pct", "watts"), 1):
        values = [float(row[i]) for row in rows[-60:] if row[i].strip() != "[N/A]"]
        if values:
            result[key] = dict(zip(("min", "median", "max"), np.percentile(values, (0, 50, 100)).tolist()))
    return result


def read_trial(path, skip, count=None, timed=False):
    with (path / "performance.csv").open(encoding="utf-8-sig") as stream:
        rows = list(csv.DictReader(stream))
    if timed:
        # Measure by elapsed time even if the GPU misses the requested frame cap.
        elapsed = np.cumsum([float(row["frame_ms"]) for row in rows])
        if not len(elapsed) or elapsed[-1] < 100000:
            raise ValueError(f"{path} missed the 40s warmup or 60s observation")
        skip, stop = np.searchsorted(elapsed, [40000, 100000])
        count = stop - skip
    if len(rows) <= skip:
        raise ValueError(f"{path} has no frames after warmup")
    settings = {tuple(row[key] for key in ("preset", "input_width", "input_height",
                                          "output_width", "output_height")) for row in rows}
    if len(settings) != 1:
        raise ValueError(f"{path} changed quality mid-run")
    if count is not None and (count <= 0 or len(rows) < skip + count):
        raise ValueError(f"{path} has too few samples")
    samples = np.array([[float(row[k]) for k in METRICS] for row in rows[skip:][:count]])
    if not np.isfinite(samples).all() or (samples[:, 0] <= 0).any():
        raise ValueError(f"{path} has invalid or missing GPU time")
    return {
        "world_sha256": hashlib.sha256((path / "world.bin").read_bytes()).hexdigest(),
        "quality": settings.pop(),
        "samples": len(samples),
        "telemetry_last_60": hardware(path),
        "early_gpu_capture": read_gpu_events(path),
        "timings": {k: dict(zip(("p50", "p95", "p99"), np.percentile(column, (50, 95, 99)).tolist()))
                    for k, column in zip(METRICS, samples.T)},
    }


def mixed(root):
    trials = {name: read_trial(root / name, 0, timed=True)
              for name in ("before", "id1", "id10", "id100", "after")}
    if (len({v["quality"] for v in trials.values()}) != 1 or
            trials["before"]["world_sha256"] != trials["after"]["world_sha256"]):
        raise ValueError("different settings or control worlds")
    for name, trial in trials.items():
        now = trial["timings"]
        if name.startswith("id"):
            trial["gpu_delta_ms"] = {
                k: now["gpu_ms"][k] - median(trials[n]["timings"]["gpu_ms"][k] for n in ("before", "after"))
                for k in ("p50", "p95", "p99")}
        print(name, trial["samples"], now["gpu_ms"], now["frame_ms"], trial.get("gpu_delta_ms", {}))
    (root / "mixed.json").write_text(json.dumps(trials, indent=2), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--pairs", nargs="+", type=int)
    mode.add_argument("--mixed", action="store_true")
    parser.add_argument("--skip", type=int, default=480, help="discard this many leading CSV frames")
    parser.add_argument("--count", type=int, help="uniform measured frame count after warmup")
    args = parser.parse_args()
    if args.mixed:
        return mixed(args.root)
    if args.skip < 0 or len(set(args.pairs)) != len(args.pairs):
        parser.error("warmup must be non-negative, pair numbers must be unique")
    trials = {f"{v}{i}": read_trial(args.root / f"{v}{i}", args.skip, args.count)
              for i in args.pairs for v in "AB"}
    if len({(t["world_sha256"], t["quality"], t["samples"]) for t in trials.values()}) != 1:
        raise ValueError("different world bytes, settings, or sample counts")
    for label in ("surface", "melt"):
        reference = None
        for name, record in trials.items():
            with Image.open(args.root / name / (label + ".png")) as image:
                if image.size != tuple(map(int, record["quality"][-2:])):
                    raise ValueError(f"{name} unexpected screenshot size")
                current = np.asarray(image.convert("RGB"), dtype=np.float32)
            if reference is None:
                reference = current
            record[label + "_mae_to_first_A"] = float(np.abs(current - reference).mean())
    paired = {}
    for k in METRICS:
        for p in ("p50", "p95", "p99"):
            delta = [trials[f"B{i}"]["timings"][k][p] - trials[f"A{i}"]["timings"][k][p]
                     for i in args.pairs]
            paired[k + "_" + p] = {"median": median(delta), "B_minus_A": delta}
    summary = {"warmup_frames": args.skip, "trials": trials, "paired_ms": paired}
    (args.root / "fluid-pairs.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    for name, record in trials.items():
        print(name, record["samples"], *(f"{v:.3f}" for v in record["timings"]["gpu_ms"].values()))
    for key in paired:
        print(key, round(paired[key]["median"], 4), [round(d, 4) for d in paired[key]["B_minus_A"]])


if __name__ == "__main__":
    main()
