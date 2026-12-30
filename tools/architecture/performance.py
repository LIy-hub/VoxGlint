"""P0 numerical performance gate: freeze an A/A calibration, then compare AB/BA.
No UE process is launched by this tool and passing this gate is not P0 acceptance.
"""
from __future__ import annotations

import argparse
import csv
from datetime import datetime, timezone
import hashlib
import json
import math
from pathlib import Path
import random
import re
import statistics
import sys

BASELINE = "ef956056f5e521341ee90e022f8057ef6e52989f"
SCHEMA = "voxglint.arch.performance.v1"
MIN_PAIRS = 10
MIN_RUN_NS = 60_000_000_000
MIN_FRAMES = 240
MAX_TELEMETRY_GAP_NS = 1_000_000_000
N_BOOT = 20_000
SHAP = re.compile(r"^[0-9a-f]{64}$")
COMMIT = re.compile(r"^[0-9a-f]{40}$")
IDENT = re.compile(r"^[A-Za-z0-9_.-]+$")
COHORT_KEYS = {
    "scene", "game_version", "route_sha256", "world_sha256",
    "config_sha256", "engine_sha256", "resources_sha256", "machine_sha256",
    "driver", "render_path", "output_resolution", "internal_resolution",
    "cache", "build", "frame_generation", "fps_cap", "vsync",
    "warmup_seconds", "start_event", "end_event", "power_profile",
}
CORE = {
    "frame_median_ms": ("relative_percent", 2.0),
    "frame_p95_ms": ("relative_percent", 2.0),
    "frame_p99_ms": ("relative_percent", 3.0),
    "ram_resident_bytes": ("relative_percent", 3.0),
    "ram_measured_peak_bytes": ("relative_percent", 3.0),
    "vram_resident_bytes": ("relative_percent", 3.0),
    "vram_measured_peak_bytes": ("relative_percent", 3.0),
    "stutters_per_minute": ("absolute", None),
}
FRAME_COLS = ["frame_id", "start_ns", "end_ns", "foreground", "render_path", "frame_kind"]
TEL_COLS = ["time_ns", "ram_bytes", "vram_bytes", "cpu_freq_mhz", "gpu_freq_mhz",
            "cpu_temp_c", "gpu_temp_c", "throttled"]
EVENT_COLS = ["event_id", "event_name", "start_ns", "end_ns"]
FLAGS = {"route_complete", "workload_complete", "timing_only", "clock_valid", "capture_complete"}
STAGES = ("gt_ms", "rt_ms", "rhi_ms", "gpu_ms", "bridge_ms", "near_ms", "environment_ms")


class EvidenceError(ValueError):
    """Malformed, missing, or insufficient submitted evidence."""


def require(condition, msg):
    if not condition:
        raise EvidenceError(msg)


def object_keys(value, keys, label):
    require(type(value) is dict and set(value) == set(keys), f"{label}: exact keys required: {sorted(keys)}")


def nat(value, label, minimum=0, maximum=None):
    require(type(value) is int and value >= minimum and (maximum is None or value <= maximum), f"{label}: invalid integer")
    return value


def real(value, label, minimum=None):
    require(type(value) in (int, float), f"{label}: finite number required")
    try:
        x = float(value)
    except (ValueError, OverflowError) as e:
        raise EvidenceError(f"{label}: invalid number") from e
    require(math.isfinite(x) and (minimum is None or x >= minimum), f"{label}: out of range")
    return x


def ident(value, label):
    require(type(value) is str and bool(IDENT.fullmatch(value)), f"{label}: invalid identifier")
    return value


def string(value, label):
    require(type(value) is str and bool(value.strip()), f"{label}: empty string")
    return value


def digest(value, label, pattern=SHAP):
    require(type(value) is str and bool(pattern.fullmatch(value)), f"{label}: invalid hash")
    return value


def timestamp(value, label):
    require(type(value) is str and bool(re.fullmatch(r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,6})?Z", value)), f"{label}: full UTC timestamp ending Z required")
    try:
        dt = datetime.fromisoformat(value[:-1] + "+00:00")
    except ValueError as exc:
        raise EvidenceError(f"{label}: invalid UTC timestamp") from exc
    return dt


def parse_int(value, label, minimum=0):
    require(type(value) is str and bool(re.fullmatch(r"[0-9]+", value)), f"{label}: unsigned decimal required")
    return nat(int(value), label, minimum)


def parse_real(value, label, minimum=None):
    try:
        x = float(value)
    except (ValueError, TypeError) as exc:
        raise EvidenceError(f"{label}: invalid number") from exc
    return real(x, label, minimum)


def sha_file(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for data in iter(lambda: f.read(1024 * 1024), b""):
            h.update(data)
    return h.hexdigest()


def canonical_sha(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode("utf-8")).hexdigest()


def strict_pairs(pairs):
    d = {}
    for k, v in pairs:
        require(k not in d, f"duplicate JSON key: {k}")
        d[k] = v
    return d


def read_json(path):
    def invalid(x):
        raise EvidenceError(f"nonfinite JSON number: {x}")
    with path.open("r", encoding="utf-8") as f:
        return json.load(f, object_pairs_hook=strict_pairs, parse_constant=invalid)


def nearest(samples, p):
    require(bool(samples), "no observations")
    sorted_values = sorted(samples)
    return sorted_values[max(0, math.ceil(p * len(sorted_values)) - 1)]


def policy(path):
    p = read_json(path)
    object_keys(p, {"schema", "created_utc", "baseline_commit", "cohort", "pair_count", "order_seed", "bootstrap_seed",
                    "stutter_margin_per_minute", "relative_floor", "thermal_limits", "stage_metrics", "event_metrics"}, "policy")
    require(p["schema"] == SCHEMA and p["baseline_commit"] == BASELINE, "policy: wrong schema or fixed A")
    timestamp(p["created_utc"], "policy.created_utc")
    n = nat(p["pair_count"], "pair_count", MIN_PAIRS, 100)
    require(n % 2 == 0, "pair_count must be even for balanced AB/BA")
    for k in ("order_seed", "bootstrap_seed"):
        nat(p[k], k, 0, 2**64 - 1)
    real(p["stutter_margin_per_minute"], "stutter_margin_per_minute", 0)
    require(p["stutter_margin_per_minute"] > 0, "stutter requires a predeclared positive detection bound; any attributable new stutter remains a hard failure")
    floor = p["relative_floor"]
    object_keys(floor, {k for k, (kind, _) in CORE.items() if kind == "relative_percent"}, "relative_floor")
    for k, v in floor.items():
        require(real(v, f"relative_floor.{k}", 0) > 0, f"relative_floor.{k}: positive floor required")
    c = p["cohort"]
    object_keys(c, COHORT_KEYS, "cohort")
    for k in ("route_sha256", "world_sha256", "config_sha256", "engine_sha256", "resources_sha256", "machine_sha256"):
        digest(c[k], f"cohort.{k}")
    for k in ("scene", "game_version", "driver", "render_path", "start_event", "end_event", "power_profile"):
        string(c[k], f"cohort.{k}")
    require(c["start_event"] != c["end_event"], "cohort: start/end events must differ")
    require(c["build"] == "Shipping" and c["output_resolution"] == [2560, 1440], "cohort: Shipping and 2560x1440 required for primary gate")
    require(c["cache"] in ("cold", "warm"), "cohort: explicit cache mode")
    v = c["internal_resolution"]
    require(type(v) is list and len(v) == 2 and all(type(i) is int and i > 0 for i in v), "cohort: invalid internal size")
    require(type(c["frame_generation"]) is bool and c["fps_cap"] is None and c["vsync"] is False,
            "cohort: lock frame generation group, no fps cap or vsync")
    nat(c["warmup_seconds"], "warmup_seconds", 1)
    t = p["thermal_limits"]
    object_keys(t, {"cpu_temp_max_c", "gpu_temp_max_c", "cpu_freq_min_mhz", "gpu_freq_min_mhz"}, "thermal_limits")
    for k, v in t.items():
        require(real(v, k, 0) > 0, f"{k}: positive thermal/frequency limits")
    for k, v in t.items():
        if "_temp_" in k:
            require(v <= 120, f"{k}: implausible sensor limit")
    stages = p["stage_metrics"]
    require(type(stages) is dict and set(stages) <= set(STAGES), "unknown frame stage metric")
    for name, spec in stages.items():
        object_keys(spec, {"statistic", "absolute_margin_ms"}, f"stage_metrics.{name}")
        require(spec["statistic"] in ("median", "p95", "p99"), f"{name}: invalid statistic")
        require(real(spec["absolute_margin_ms"], name, 0) > 0, f"{name}: positive absolute bound required")
    events = p["event_metrics"]
    require(type(events) is dict, "event_metrics object required")
    for name, spec in events.items():
        ident(name, "event metric name")
        object_keys(spec, {"min_count", "mode", "margin", "relative_floor_ms"}, name)
        nat(spec["min_count"], f"{name}.min_count", 1)
        require(spec["mode"] in ("relative_percent", "absolute"), f"{name}: invalid mode")
        margin = real(spec["margin"], f"{name}.margin", 0)
        require(margin > 0, f"{name}: positive bound required")
        if spec["mode"] == "relative_percent":
            require(margin <= 3 and real(spec["relative_floor_ms"], name, 0) > 0, f"{name}: relative event bound <=3% and positive floor")
            require(spec["min_count"] >= 20, f"{name}: sparse events require absolute bounds")
        else:
            require(spec["relative_floor_ms"] is None, f"{name}: absolute metric has no relative floor")
    return p


def scheduled_pairs(p, kind):
    orders = ["AA"] * p["pair_count"] if kind == "aa" else ["AB"] * (p["pair_count"] // 2) + ["BA"] * (p["pair_count"] // 2)
    if kind == "ab":
        random.Random(p["order_seed"]).shuffle(orders)
    return [{"pair_id": f"p{i+1:03}", "order": order} for i, order in enumerate(orders)]


def checked_path(root, spec, label):
    object_keys(spec, {"path", "sha256"}, label)
    rel = string(spec["path"], f"{label}.path")
    path = root / rel
    require(not Path(rel).is_absolute() and ".." not in Path(rel).parts and "\\" not in rel,
            f"{label}: only manifest-relative forward-slash paths allowed")
    resolved = path.resolve(strict=True)
    require(resolved.is_relative_to(root.resolve()) and resolved.is_file(), f"{label}: path outside evidence directory")
    actual = sha_file(resolved)
    require(actual == digest(spec["sha256"], label), f"{label}: hash mismatch")
    return resolved, actual


def rows(path, columns):
    with path.open("r", newline="", encoding="utf-8") as f:
        reader = csv.DictReader(f)
        require(reader.fieldnames == columns, f"{path.name}: invalid CSV header")
        for row in reader:
            require(None not in row and all(v is not None for v in row.values()), f"{path.name}: ragged CSV row")
            yield row


def statistic(samples, name):
    return statistics.median(samples) if name == "median" else nearest(samples, {"p95": .95, "p99": .99}[name])


def parse_frames(path, p):
    elapsed = []
    stages = {name: [] for name in p["stage_metrics"]}
    last, first, last_id = None, None, None
    for row in rows(path, FRAME_COLS + sorted(stages)):
        i = parse_int(row["frame_id"], "frame_id")
        a = parse_int(row["start_ns"], "frame.start_ns")
        b = parse_int(row["end_ns"], "frame.end_ns")
        require(b > a and (last is None or a == last and i == last_id + 1), "frames: missing/overlapping/nonmonotonic interval or frame ID")
        require(row["foreground"] == "1" and row["render_path"] == p["cohort"]["render_path"] and row["frame_kind"] == "base",
                "frames: background, wrong render path, or generated frame")
        if first is None:
            first = a
        last, last_id = b, i
        elapsed.append((b - a) / 1e6)
        for k in stages:
            stages[k].append(parse_real(row[k], k, 0))
    require(len(elapsed) >= MIN_FRAMES and last - first >= MIN_RUN_NS, "frames: insufficient continuous observations (<240 frames or <60 seconds)")
    duration = last - first
    count = sum(v >= 100. for v in elapsed)
    values = {"frame_median_ms": statistics.median(elapsed), "frame_p95_ms": nearest(elapsed, .95),
              "frame_p99_ms": nearest(elapsed, .99), "stutters_per_minute": count * MIN_RUN_NS / duration}
    for name, samples in stages.items():
        values["stage." + name] = statistic(samples, p["stage_metrics"][name]["statistic"])
    return values, {"duration_ns": duration, "frames": len(elapsed), "worst_frame_ms": max(elapsed), "stutters_ge_100ms": count}, first, last


def weighted_median(samples):
    # Hold each sample until the next timestamp; last sample has zero resident duration.
    ordered = sorted((value, duration) for value, duration in samples if duration > 0)
    total = sum(duration for _, duration in ordered)
    require(total > 0, "telemetry: no resident-duration coverage")
    cumulative = 0
    for value, duration in ordered:
        cumulative += duration
        if cumulative * 2 >= total:
            return value
    raise EvidenceError("telemetry: incomplete resident-duration coverage")


def parse_telemetry(path, p, first, last):
    samples = []
    prev = None
    for row in rows(path, TEL_COLS):
        t = parse_int(row["time_ns"], "telemetry.time_ns")
        require(first <= t <= last and (prev is None and t == first or prev is not None and 0 < t-prev <= MAX_TELEMETRY_GAP_NS),
                "telemetry: missing sample, gap >1s, or clock mismatch")
        prev = t
        ram = parse_int(row["ram_bytes"], "ram_bytes", 1)
        vram = parse_int(row["vram_bytes"], "vram_bytes", 1)
        cpu_freq, gpu_freq = [parse_real(row[k], k, 0) for k in ("cpu_freq_mhz", "gpu_freq_mhz")]
        cpu_temp, gpu_temp = [parse_real(row[k], k, 0) for k in ("cpu_temp_c", "gpu_temp_c")]
        limits = p["thermal_limits"]
        require(row["throttled"] == "0" and cpu_freq >= limits["cpu_freq_min_mhz"] and gpu_freq >= limits["gpu_freq_min_mhz"] and
                cpu_temp <= limits["cpu_temp_max_c"] and gpu_temp <= limits["gpu_temp_max_c"], "telemetry: throttling, abnormal temperature or frequency")
        samples.append((t, ram, vram, cpu_freq, gpu_freq, cpu_temp, gpu_temp))
    require(bool(samples) and prev == last, "telemetry: cannot cover entire run")
    values = {"ram_resident_bytes": weighted_median([(a[1], b[0]-a[0]) for a,b in zip(samples, samples[1:])]),
              "ram_measured_peak_bytes": max(s[1] for s in samples),
              "vram_resident_bytes": weighted_median([(a[2], b[0]-a[0]) for a,b in zip(samples, samples[1:])]),
              "vram_measured_peak_bytes": max(s[2] for s in samples)}
    summary = {"sample_count": len(samples), "cpu_min_freq_mhz": min(s[3] for s in samples),
               "gpu_min_freq_mhz": min(s[4] for s in samples), "cpu_max_temp_c": max(s[5] for s in samples),
               "gpu_max_temp_c": max(s[6] for s in samples)}
    return values, summary


def parse_events(path, p, first, last):
    seen = set()
    values = {k: [] for k in p["event_metrics"]}
    for row in rows(path, EVENT_COLS):
        event = ident(row["event_id"], "event_id")
        name = row["event_name"]
        a, b = [parse_int(row[k], k) for k in ("start_ns", "end_ns")]
        require(event not in seen and name in values and first <= a <= b <= last, "event: duplicate, undeclared or invalid interval")
        values[name].append((b - a) / 1e6)
        seen.add(event)
    for name, samples in values.items():
        require(len(samples) >= p["event_metrics"][name]["min_count"], f"events.{name}: insufficient samples")
    return {"event." + name: nearest(samples, .95) for name, samples in values.items()}, {
        name: {"count": len(samples), "worst_ms": max(samples)} for name, samples in values.items()}


def dataset(path, p, kind, freeze_time=None):
    obj = read_json(path)
    object_keys(obj, {"schema", "kind", "policy_sha256", "runs", "hard_failures", "capture_origin"}, "dataset")
    require(obj["schema"] == SCHEMA and obj["kind"] == kind and obj["policy_sha256"] == canonical_sha(p), "wrong dataset kind/schema/policy")
    origin = obj["capture_origin"]
    require(origin in ("synthetic", "native_reported"), "dataset: explicit capture_origin required")
    failures = obj["hard_failures"]
    require(type(failures) is list and all(type(v) is str and v.strip() for v in failures), "hard_failures must be strings")
    runs = obj["runs"]
    schedule = scheduled_pairs(p, kind)
    require(type(runs) is list and len(runs) == 2 * len(schedule), "dataset: missing or surplus run(s)")
    seen_runs, seen_launches = set(), set()
    seen_hashes = {role: set() for role in ("frames", "telemetry", "events")}
    sides = {}
    pairs = []
    prev = timestamp(p["created_utc"], "policy.created_utc")
    if freeze_time is not None:
        prev = max(prev, freeze_time)
    run_reports = []
    for i, s in enumerate(schedule):
        pair = {}
        for pos, side in enumerate(s["order"], 1):
            r = runs[i*2 + pos-1]
            object_keys(r, {"pair_id", "position", "variant", "run_id", "launch_id", "commit", "renderer_sha256", "bridge_sha256",
                            "started_utc", "ended_utc", "cohort", "flags", "frames", "telemetry", "events"}, "run")
            run_id = ident(r["run_id"], "run_id")
            launch_id = ident(r["launch_id"], "launch_id")
            require(run_id not in seen_runs and launch_id not in seen_launches, "run/launch reused within dataset")
            seen_runs.add(run_id)
            seen_launches.add(launch_id)
            require(r["pair_id"] == s["pair_id"] and type(r["position"]) is int and r["position"] == pos and r["variant"] == side,
                    "dataset: pair order differs from frozen schedule")
            require(canonical_sha(r["cohort"]) == canonical_sha(p["cohort"]), "run: cohort changed")
            object_keys(r["flags"], FLAGS, "flags")
            require(all(v is True for v in r["flags"].values()), "run: invalid/incomplete capture flags")
            start = timestamp(r["started_utc"], "run.started_utc")
            end = timestamp(r["ended_utc"], "run.ended_utc")
            require(start >= prev and end > start, "dataset: overlapping/out-of-order launches or capture before policy/freeze")
            prev = end
            commit = digest(r["commit"], "run.commit", COMMIT)
            require((side == "A" and commit == BASELINE) or (side == "B" and commit != BASELINE), "dataset: commit not fixed A or independent B")
            artifact = (commit, digest(r["renderer_sha256"], "run.renderer_sha256"), digest(r["bridge_sha256"], "run.bridge_sha256"))
            require(side not in sides or sides[side] == artifact, "dataset: mixed artifacts for one variant")
            sides[side] = artifact
            frame_path, frame_hash = checked_path(path.parent, r["frames"], "frames")
            tel_path, tel_hash = checked_path(path.parent, r["telemetry"], "telemetry")
            vals, frame_meta, first, last = parse_frames(frame_path, p)
            require((end-start).total_seconds() >= p["cohort"]["warmup_seconds"] + frame_meta["duration_ns"]/1e9, "run: launch interval too short for warmup and trace")
            mem, telemetry_meta = parse_telemetry(tel_path, p, first, last)
            vals.update(mem)
            hashes = {"frames": frame_hash, "telemetry": tel_hash}
            event_meta = {}
            if p["event_metrics"]:
                event_path, event_hash = checked_path(path.parent, r["events"], "events")
                ev, event_meta = parse_events(event_path, p, first, last)
                vals.update(ev)
                hashes["events"] = event_hash
            else:
                require(r["events"] is None, "run: undeclared events")
            for role, h in hashes.items():
                require(h not in seen_hashes[role], f"dataset: reused {role} capture hash")
                seen_hashes[role].add(h)
            pair["first" if pos == 1 else "second"] = (side, vals, event_meta)
            run_reports.append({"run_id": run_id, "launch_id": launch_id, "position": pos, "pair_id": s["pair_id"], "side": side,
                                "metrics": vals, "frame_summary": frame_meta, "telemetry_summary": telemetry_meta,
                                "event_summary": event_meta, "trace_sha256": hashes})
        a, b = pair["first"], pair["second"]
        if kind == "ab" and a[0] == "B":
            a, b = b, a
        # Event count is part of the fixed workload, not a free variable for optimization.
        require({k: v["count"] for k, v in a[2].items()} == {k: v["count"] for k, v in b[2].items()}, "paired run: different declared event work")
        pairs.append((s["pair_id"], a[1], b[1]))
    return {"pairs": pairs, "artifacts": sides, "runs": run_reports, "failures": failures,
            "run_ids": seen_runs, "launch_ids": seen_launches, "trace_hashes": seen_hashes, "last_end": prev, "origin": origin}


def metric_defs(p):
    out = {}
    for name, (mode, margin) in CORE.items():
        out[name] = {"mode": mode, "margin": margin if margin is not None else p["stutter_margin_per_minute"],
                     "floor": p["relative_floor"].get(name)}
    for name, spec in p["stage_metrics"].items():
        out["stage." + name] = {"mode": "absolute", "margin": spec["absolute_margin_ms"], "floor": None}
    for name, spec in p["event_metrics"].items():
        out["event." + name] = {"mode": spec["mode"], "margin": spec["margin"], "floor": spec["relative_floor_ms"]}
    return out


def deltas(pairs, metric, spec):
    values = []
    for pid, a, b in pairs:
        av, bv = a[metric], b[metric]
        if spec["mode"] == "relative_percent":
            require(av >= spec["floor"] and bv >= spec["floor"], f"{metric}: below predeclared relative floor; absolute policy or better evidence required")
            delta = 100 * (bv - av) / av
        else:
            delta = bv - av
        values.append({"pair_id": pid, "a": av, "b": bv, "delta": delta})
    return values


def bootstrap(values, seed):
    rng = random.Random(seed)
    n = len(values)
    medians = [statistics.median(rng.choices(values, k=n)) for _ in range(N_BOOT)]
    return nearest(medians, .05), nearest(medians, .95)


def aa_report(p, data):
    metrics = {}
    for metric, spec in metric_defs(p).items():
        ds = deltas(data["pairs"], metric, spec)
        v = [x["delta"] for x in ds]
        # Conservative observed envelope: no outlier deletion or frame-level pseudoreplication.
        noise = max(map(abs, v))
        lo, hi = bootstrap(v, p["bootstrap_seed"])
        # A/A instability OR systematic order drift prevents claiming this precision.
        passed = noise <= spec["margin"] and lo <= 0 <= hi
        metrics[metric] = {**spec, "a_median": statistics.median([x["a"] for x in ds]),
                           "b_median": statistics.median([x["b"] for x in ds]), "pairs": ds,
                           "observed_noise_envelope": noise, "lower_95": lo, "upper_95": hi,
                           "status": "PASS" if passed else "UNCERTAIN"}
    status = "FAIL" if data["failures"] else "PASS" if all(x["status"] == "PASS" for x in metrics.values()) else "UNCERTAIN"
    return {"status": status, "metrics": metrics, "runs": data["runs"], "hard_failures": data["failures"]}


def freeze(policy_path, aa_path, now=None):
    p = policy(policy_path)
    d = dataset(aa_path, p, "aa")
    created = datetime.now(timezone.utc) if now is None else now
    require(created >= d["last_end"], "cannot freeze before A/A completes")
    return {"schema": SCHEMA, "kind": "freeze", "frozen_utc": created.isoformat().replace("+00:00", "Z"),
            "policy_sha256": canonical_sha(p), "aa_manifest_sha256": sha_file(aa_path),
            "comparator_sha256": sha_file(Path(__file__)), "capture_origin": d["origin"],
            "aa_artifact": list(d["artifacts"]["A"]), "candidate_schedule": scheduled_pairs(p, "ab"),
            "aa_report": aa_report(p, d), "scope": "numerical performance calibration only; no native or quality acceptance"}


def compare(policy_path, aa_path, freeze_path, ab_path):
    p = policy(policy_path)
    receipt = read_json(freeze_path)
    require(type(receipt) is dict and "frozen_utc" in receipt, "missing freeze receipt")
    at = timestamp(receipt["frozen_utc"], "frozen_utc")
    require(at <= datetime.now(timezone.utc), "freeze receipt timestamp is in the future")
    expected = freeze(policy_path, aa_path, now=at)
    require(canonical_sha(expected) == canonical_sha(receipt), "freeze receipt does not reproduce from policy and A/A evidence")
    require(receipt["aa_report"]["status"] == "PASS", "A/A not calibrated; no candidate acceptance")
    aa = dataset(aa_path, p, "aa")
    ab = dataset(ab_path, p, "ab", freeze_time=at)
    require(ab["artifacts"]["A"] == aa["artifacts"]["A"], "candidate comparison substituted baseline artifact")
    require(aa["origin"] == ab["origin"], "cannot mix native-reported and synthetic origins")
    require(not (aa["run_ids"] & ab["run_ids"] or aa["launch_ids"] & ab["launch_ids"] or
                 any(aa["trace_hashes"][role] & ab["trace_hashes"][role] for role in aa["trace_hashes"])),
            "candidate comparison reused A/A runs/captures")
    metrics = {}
    for metric, spec in metric_defs(p).items():
        ds = deltas(ab["pairs"], metric, spec)
        v = [x["delta"] for x in ds]
        lo, hi = bootstrap(v, p["bootstrap_seed"])
        noise = receipt["aa_report"]["metrics"][metric]["observed_noise_envelope"]
        median = statistics.median(v)
        # Lower positive confidence bound confirms deterioration even inside the cap.
        # A reproducible new stutter beyond the pair-to-pair baseline envelope is also failure.
        confirmed = lo > 0
        new_stutter = metric == "stutters_per_minute" and any(x > noise for x in v)
        status = "FAIL" if confirmed or median > spec["margin"] or new_stutter else "PASS" if hi <= spec["margin"] else "UNCERTAIN"
        metrics[metric] = {**spec, "a_median": statistics.median([x["a"] for x in ds]),
                           "b_median": statistics.median([x["b"] for x in ds]),
                           "median_delta": median, "lower_95": lo, "upper_95": hi,
                           "aa_noise_envelope": noise, "confirmed_regression": confirmed,
                           "new_stutter_outside_aa": new_stutter, "pairs": ds, "status": status}
    statuses = {v["status"] for v in metrics.values()}
    status = "FAIL" if ab["failures"] or "FAIL" in statuses else "UNCERTAIN" if "UNCERTAIN" in statuses else "PASS"
    return {"schema": SCHEMA, "kind": "compare", "status": status,
            "scope": "numerical performance gate only; not P0/P1, renderer, visual, leak or compatibility acceptance",
            "capture_origin": ab["origin"], "native_provenance_verified": False,
            "baseline_commit": BASELINE, "candidate_commit": ab["artifacts"]["B"][0],
            "policy_sha256": canonical_sha(p), "freeze_sha256": sha_file(freeze_path), "ab_manifest_sha256": sha_file(ab_path),
            "metrics": metrics, "runs": ab["runs"], "hard_failures": ab["failures"]}


def emit(report, output):
    rendered = json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True, allow_nan=False) + "\n"
    if output is None:
        print(rendered, end="")
    else:
        with output.open("x", encoding="utf-8") as f:
            f.write(rendered)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    schedule = sub.add_parser("schedule", help="validate policy and emit predeclared orders")
    schedule.add_argument("--policy", type=Path, required=True)
    for name in ("freeze", "compare"):
        s = sub.add_parser(name)
        s.add_argument("--policy", type=Path, required=True)
        s.add_argument("--aa", type=Path, required=True)
        s.add_argument("--output", type=Path)
        if name == "compare":
            s.add_argument("--freeze", type=Path, required=True)
            s.add_argument("--ab", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        if args.command == "schedule":
            p = policy(args.policy)
            emit({"policy_sha256": canonical_sha(p), "aa": scheduled_pairs(p, "aa"), "ab": scheduled_pairs(p, "ab")}, None)
            return 0
        report = freeze(args.policy, args.aa) if args.command == "freeze" else compare(args.policy, args.aa, args.freeze, args.ab)
        emit(report, args.output)
        status = report["aa_report"]["status"] if args.command == "freeze" else report["status"]
        return {"PASS": 0, "FAIL": 1, "UNCERTAIN": 2}[status]
    except (EvidenceError, OSError, ValueError, OverflowError, csv.Error) as exc:
        print(f"UNVERIFIED: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
