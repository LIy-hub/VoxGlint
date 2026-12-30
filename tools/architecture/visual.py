"""Offline, fail-closed SDR visual comparison for architecture P0.

This measures declared capture sequences. It does not prove those images were
captured by UE, perform subjective review, or release a candidate.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import math
import re
import sys
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image

BASELINE = "ef956056f5e521341ee90e022f8057ef6e52989f"
SCHEMA = "voxglint.architecture.visual.v1"
SHA = re.compile(r"[0-9a-f]{64}\Z")
COMMIT = re.compile(r"[0-9a-f]{40}\Z")
ID = re.compile(r"[A-Za-z0-9_.-]{1,128}\Z")
# All metrics are nonnegative losses, expressed relative to linear SDR [0,1].
METRICS = (
    "rgb_mae", "rgb_max", "rgb_bias_max", "luma_mae", "luma_max",
    "light_leak_max", "edge_mae", "edge_max", "ssim_tile_loss_max",
    "temporal_rgb_mae", "temporal_rgb_max", "temporal_luma_max",
)
NON_TEMPORAL = METRICS[:9]
TEMPORAL = METRICS[9:]
LUMA = np.array([0.2126, 0.7152, 0.0722], dtype=np.float64)
METRIC_MAXIMUM = dict.fromkeys(METRICS, 1.0)
METRIC_MAXIMUM.update(edge_mae=2.0, edge_max=2.0, ssim_tile_loss_max=2.0,
                      temporal_rgb_mae=2.0, temporal_rgb_max=2.0,
                      temporal_luma_max=2.0)


class VisualError(ValueError):
    pass


def require(condition: Any, message: str) -> None:
    if not condition:
        raise VisualError(message)


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def unique_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result = {}
    for key, value in pairs:
        require(key not in result, f"duplicate JSON key: {key}")
        result[key] = value
    return result


def reject_constant(value: str) -> None:
    raise VisualError(f"non-finite JSON constant: {value}")


def read_json(path: Path) -> tuple[Any, str]:
    data = path.read_bytes()
    return json.loads(data.decode("utf-8"), object_pairs_hook=unique_keys,
                      parse_constant=reject_constant), sha256(data)


def keys(obj: Any, expected: set[str], where: str) -> None:
    require(isinstance(obj, dict) and set(obj) == expected,
            f"{where}: expected exactly {sorted(expected)}")


def ident(value: Any, where: str) -> str:
    require(isinstance(value, str) and ID.fullmatch(value), f"{where}: invalid identifier")
    require(value not in {".", ".."}, f"{where}: invalid identifier")
    return value


def digest(value: Any, where: str) -> str:
    require(isinstance(value, str) and SHA.fullmatch(value), f"{where}: invalid SHA-256")
    return value


def integer(value: Any, lo: int, hi: int, where: str) -> int:
    require(type(value) is int and lo <= value <= hi, f"{where}: invalid integer")
    return value


def number(value: Any, lo: float, hi: float, where: str) -> float:
    require(type(value) in {int, float} and lo <= value <= hi and math.isfinite(value),
            f"{where}: invalid number")
    return float(value)


def inside(root: Path, relative: Any, where: str) -> Path:
    require(isinstance(relative, str) and bool(relative), f"{where}: missing relative path")
    # All manifests use portable paths. No path traversal or symlink escape.
    require("\\" not in relative and ":" not in relative and not relative.startswith("/"),
            f"{where}: nonportable/absolute path")
    path = root.joinpath(relative).resolve()
    require(path.is_relative_to(root.resolve()), f"{where}: path outside manifest directory")
    return path


def samples(obj: Any, where: str) -> list[dict[str, Any]]:
    require(isinstance(obj, list) and len(obj) >= 2, f"{where}: need >=2 aligned frames")
    prior_time = -1
    for i, sample in enumerate(obj):
        keys(sample, {"ordinal", "event", "camera_sha256", "sample_time_ns"}, where)
        require(integer(sample["ordinal"], 0, 10**8, where) == i,
                f"{where}: missing/duplicate/out-of-order ordinal {i}")
        ident(sample["event"], where)
        digest(sample["camera_sha256"], where)
        t = integer(sample["sample_time_ns"], 0, 2**63 - 1, where)
        require(t > prior_time, f"{where}: sample times must strictly increase")
        prior_time = t
    return obj


def policy(path: Path, expected: str) -> tuple[dict[str, Any], str]:
    obj, actual = read_json(path)
    require(digest(expected, "expected policy hash") == actual, "policy hash mismatch")
    keys(obj, {"schema", "baseline_commit", "evidence_kind", "scene", "render_contract_sha256",
               "route_sha256", "width", "height", "mode", "min_aa_pairs", "min_ab_pairs",
               "samples", "regions", "max_sample_gap_ns"}, "policy")
    require(obj["schema"] == SCHEMA and obj["baseline_commit"] == BASELINE,
            "policy: unexpected schema or fixed baseline")
    require(obj["evidence_kind"] in {"synthetic", "runtime"}, "policy: invalid evidence kind")
    ident(obj["scene"], "scene")
    for key in ("render_contract_sha256", "route_sha256"):
        digest(obj[key], key)
    w = integer(obj["width"], 2, 8192, "width")
    h = integer(obj["height"], 2, 8192, "height")
    require(w * h <= 16_777_216, "policy: image too large")
    require(obj["mode"] in {"exact", "noisy"}, "policy: expected exact or noisy mode")
    # Each independent repeated pair supplies one maximum, never individual pixels/frames
    # treated as independent observations. 10 observed pairs are not a 95% tolerance bound.
    integer(obj["min_aa_pairs"], 10, 1000, "min_aa_pairs")
    integer(obj["min_ab_pairs"], 3, 1000, "min_ab_pairs")
    samples(obj["samples"], "policy samples")
    gap = integer(obj["max_sample_gap_ns"], 1, 2**63-1, "max_sample_gap_ns")
    require(all(b["sample_time_ns"] - a["sample_time_ns"] <= gap
                for a, b in zip(obj["samples"], obj["samples"][1:])),
            "policy: discontinuous sample sequence")
    require(isinstance(obj["regions"], list) and len(obj["regions"]) >= 2,
            "policy: full frame plus at least one predeclared ROI required")
    seen = set()
    for r in obj["regions"]:
        keys(r, {"name", "rect", "motion", "caps"}, "region")
        name = ident(r["name"], "region name")
        require(name not in seen, f"duplicate region: {name}")
        seen.add(name)
        require(isinstance(r["rect"], list) and len(r["rect"]) == 4,
                f"{name}: rect is [x,y,width,height]")
        x, y, rw, rh = r["rect"]
        integer(x, 0, w - 2, name)
        integer(y, 0, h - 2, name)
        integer(rw, 2, w - x, name)
        integer(rh, 2, h - y, name)
        require(r["motion"] in {"full", "static", "dynamic"}, f"{name}: motion tag")
        if name == "full":
            require(r["rect"] == [0, 0, w, h] and r["motion"] == "full",
                    "full region must cover every pixel")
        else:
            require(r["motion"] != "full", f"{name}: classify ROI as static or dynamic")
        keys(r["caps"], set(METRICS), f"{name} caps")
        for m, cap in r["caps"].items():
            number(cap, 0.0, METRIC_MAXIMUM[m], f"{name}.{m}")
            if obj["mode"] == "exact":
                require(cap == 0, f"{name}.{m}: exact mode caps must be zero")
    require("full" in seen, "missing full region")
    require(any(r["rect"] != [0, 0, w, h] for r in obj["regions"]),
            "at least one ROI must be smaller than full frame")
    return obj, actual


def manifest(path: Path, p: dict[str, Any], expected_commit: str) -> tuple[dict[str, Any], str]:
    run, content_sha = read_json(path)
    keys(run, {"schema", "commit", "run_id", "evidence_kind", "scene", "render_contract_sha256",
               "route_sha256", "width", "height", "frames"}, "run manifest")
    require(run["schema"] == SCHEMA and run["commit"] == expected_commit,
            f"{path}: unexpected source commit")
    ident(run["run_id"], "run id")
    for k in ("evidence_kind", "scene", "render_contract_sha256", "route_sha256", "width", "height"):
        require(type(run[k]) is type(p[k]) and run[k] == p[k], f"{path}: mismatched {k}")
    require(isinstance(run["frames"], list) and len(run["frames"]) == len(p["samples"]),
            f"{path}: missing or extra frames")
    frame_paths = set()
    for i, frame in enumerate(run["frames"]):
        keys(frame, {"sample", "file", "sha256"}, f"frame {i}")
        raw_sample = frame["sample"]
        # Validate types separately (JSON true == int(1) in Python).
        keys(raw_sample, {"ordinal", "event", "camera_sha256", "sample_time_ns"}, f"frame {i} sample")
        require(type(raw_sample["ordinal"]) is int and type(raw_sample["sample_time_ns"]) is int
                and raw_sample == p["samples"][i],
                f"{path}: frame {i} differs from frozen event/camera/time/ordinal")
        file = inside(path.parent, frame["file"], "frame file")
        require(file not in frame_paths, f"{path}: reused frame file {file}")
        frame_paths.add(file)
        frame["_resolved"] = file
        digest(frame["sha256"], "frame SHA-256")
    return run, content_sha


def png(frame: dict[str, Any], p: dict[str, Any]) -> np.ndarray:
    file = frame["_resolved"]
    data = file.read_bytes()
    require(sha256(data) == frame["sha256"], f"{file}: image hash mismatch")
    with Image.open(io.BytesIO(data)) as image:
        # Do not compare different transfer functions, resized images, alpha,
        # palettes, HDR/EXR or animated PNGs as if they were opaque SDR captures.
        require(image.format == "PNG" and image.mode == "RGB" and
                getattr(image, "n_frames", 1) == 1 and not image.info.get("transparency"),
                f"{file}: expected single opaque RGB8 PNG")
        # RGB mode alone can conceal 16-bit RGB PNG conversion. Inspect IHDR.
        require(len(data) >= 33 and data[12:16] == b"IHDR" and data[24] == 8 and data[25] == 2,
                f"{file}: only 8-bit truecolor PNG supported")
        require(image.size == (p["width"], p["height"]), f"{file}: image dimensions differ")
        require("icc_profile" not in image.info and "cicp" not in image.info and
                "exif" not in image.info, f"{file}: unsupported color profile/metadata")
        if "gamma" in image.info:
            require(abs(image.info["gamma"] - 0.45455) < 0.0001,
                    f"{file}: non-sRGB PNG gamma")
        # The render contract must identify sRGB SDR output; untagged PNGs
        # are accepted only under that externally verified capture contract.
        if "chromaticity" in image.info:
            expected = (0.3127, 0.3290, 0.6400, 0.3300, 0.3000, 0.6000, 0.1500, 0.0600)
            require(len(image.info["chromaticity"]) == 8 and
                    max(abs(a - b) for a, b in zip(image.info["chromaticity"], expected)) < 0.0001,
                    f"{file}: non-sRGB primaries")
        return np.array(image, dtype=np.uint8)


SRGB = np.arange(256, dtype=np.float64) / 255
LINEAR = np.where(SRGB <= 0.04045, SRGB / 12.92, ((SRGB + 0.055) / 1.055) ** 2.4)


def tile_ssim_loss(a: np.ndarray, b: np.ndarray) -> float:
    """Worst local (non-overlapping 8x8, including partial boundary) luminance SSIM loss."""
    h, w = a.shape
    h8, w8 = h // 8 * 8, w // 8 * 8
    worst = 0.0
    for y1, y2 in ((0, h8), (h8, h)):
        for x1, x2 in ((0, w8), (w8, w)):
            if x1 == x2 or y1 == y2:
                continue
            th, tw = min(8, y2 - y1), min(8, x2 - x1)
            aa = a[y1:y2, x1:x2].reshape(-1, th, (x2 - x1) // tw, tw).transpose(0, 2, 1, 3)
            bb = b[y1:y2, x1:x2].reshape(-1, th, (x2 - x1) // tw, tw).transpose(0, 2, 1, 3)
            ma = aa.mean(axis=(-2, -1))
            mb = bb.mean(axis=(-2, -1))
            da = aa - ma[..., None, None]
            db = bb - mb[..., None, None]
            va = (da * da).mean(axis=(-2, -1))
            vb = (db * db).mean(axis=(-2, -1))
            cov = (da * db).mean(axis=(-2, -1))
            c1, c2 = 0.01**2, 0.03**2
            ssim = ((2 * ma * mb + c1) * (2 * cov + c2)) / (
                (ma * ma + mb * mb + c1) * (va + vb + c2))
            worst = max(worst, float(np.clip(1 - ssim, 0, 2).max()))
    return worst


def spatial(a: np.ndarray, b: np.ndarray) -> dict[str, float]:
    diff = b - a
    absdiff = np.abs(diff)
    la, lb = a @ LUMA, b @ LUMA
    delta = lb - la
    # Signed gradient change, rather than only gradient magnitude; detects phase shifts.
    ex, ey = np.abs(np.diff(delta, axis=1)), np.abs(np.diff(delta, axis=0))
    return dict(rgb_mae=float(absdiff.mean()), rgb_max=float(absdiff.max()),
                rgb_bias_max=float(np.abs(diff.mean(axis=(0, 1))).max()),
                luma_mae=float(np.abs(delta).mean()), luma_max=float(np.abs(delta).max()),
                light_leak_max=max(0.0, float(delta.max())),
                edge_mae=float((ex.sum() + ey.sum()) / (ex.size + ey.size)),
                edge_max=max(float(ex.max()), float(ey.max())),
                ssim_tile_loss_max=tile_ssim_loss(la, lb))


def temporal(a: np.ndarray, b: np.ndarray, prior_a: np.ndarray, prior_b: np.ndarray) -> dict[str, float]:
    difference = (b - prior_b) - (a - prior_a)
    return dict(temporal_rgb_mae=float(np.abs(difference).mean()),
                temporal_rgb_max=float(np.abs(difference).max()),
                temporal_luma_max=float(np.abs(difference @ LUMA).max()))


def region_slice(image: np.ndarray, region: dict[str, Any]) -> np.ndarray:
    x, y, w, h = region["rect"]
    return image[y:y+h, x:x+w]


def pair_metrics(left: dict[str, Any], right: dict[str, Any], p: dict[str, Any],
                 limits: dict[str, Any] | None = None) -> dict[str, Any]:
    peaks = {r["name"]: {m: {"value": 0.0, "ordinal": (1 if m in TEMPORAL else 0)}
                          for m in METRICS} for r in p["regions"]}
    first_violation = None
    violation_count = 0
    exact_changed_frames = 0
    prior_a = prior_b = None
    previous_frame_rows = []
    for i, (lf, rf) in enumerate(zip(left["frames"], right["frames"])):
        raw_a, raw_b = png(lf, p), png(rf, p)
        exact_changed_frames += int(not np.array_equal(raw_a, raw_b))
        a, b = LINEAR[raw_a], LINEAR[raw_b]
        frame_row = {"ordinal": i, "regions": {}}
        for r in p["regions"]:
            name = r["name"]
            ra, rb = region_slice(a, r), region_slice(b, r)
            values = spatial(ra, rb)
            if i > 0:
                values.update(temporal(ra, rb, region_slice(prior_a, r), region_slice(prior_b, r)))
            frame_row["regions"][name] = values
            for metric, value in values.items():
                require(math.isfinite(value), f"non-finite metric {name}.{metric}")
                if value > peaks[name][metric]["value"]:
                    peaks[name][metric] = {"value": value, "ordinal": i}
                if limits is not None and value > limits[name][metric]:
                    violation_count += 1
                    if first_violation is None:
                        first_violation = {"ordinal": i, "region": name, "metric": metric,
                                           "value": value, "limit": limits[name][metric]}
        previous_frame_rows.append(frame_row)
        prior_a, prior_b = a, b
    if p["mode"] == "exact" and exact_changed_frames and first_violation is None:
        # Independent raw pixel invariant; should also be caught by rgb_max.
        first_violation = {"metric": "raw_pixel_equality", "ordinal": next(
            row["ordinal"] for row in previous_frame_rows if row["regions"]["full"]["rgb_max"] > 0)}
        violation_count += exact_changed_frames
    return {"left_run_id": left["run_id"], "right_run_id": right["run_id"],
            "observed_frames": len(previous_frame_rows), "exact_changed_frames": exact_changed_frames,
            "peaks": peaks, "frame_metrics": previous_frame_rows,
            "first_violation": first_violation, "violation_count": violation_count}


def pair_inputs(path: Path, p: dict[str, Any], right_commit: str,
                min_pairs: int, used: set[str], used_files: set[tuple]) -> list[tuple[str, dict, dict, str, str]]:
    obj, _ = read_json(path)
    keys(obj, {"schema", "pairs"}, "pairs")
    require(obj["schema"] == SCHEMA, "pairs: unexpected schema")
    require(isinstance(obj["pairs"], list) and min_pairs <= len(obj["pairs"]) <= 1000,
            f"need at least {min_pairs} independent run pairs")
    seen_pairs = set()
    results = []
    for pair in obj["pairs"]:
        keys(pair, {"pair_id", "left", "right"}, "pair")
        pair_id = ident(pair["pair_id"], "pair id")
        require(pair_id not in seen_pairs, f"duplicate pair id {pair_id}")
        seen_pairs.add(pair_id)
        left = inside(path.parent, pair["left"], "left run")
        right = inside(path.parent, pair["right"], "right run")
        require(left != right, "same manifest cannot form an independent pair")
        a, a_sha = manifest(left, p, BASELINE)
        b, b_sha = manifest(right, p, right_commit)
        for run in (a, b):
            require(run["run_id"] not in used, f"run reused: {run['run_id']}")
            used.add(run["run_id"])
            for frame in run["frames"]:
                file = frame["_resolved"]
                info = file.stat()
                identity = (info.st_dev, info.st_ino)
                # Distinct image content is not required: exact repeatable A/A
                # legitimately has equal hashes across independently recorded files.
                # Reusing actual capture files (including hard links) is forbidden.
                require(identity not in used_files, f"capture file reused: {file}")
                used_files.add(identity)
        results.append((pair_id, a, b, a_sha, b_sha))
    return results


def calibrate(p: dict, p_sha: str, pair_file: Path,
              used_files: set[tuple] | None = None) -> dict:
    used = set()
    if used_files is None:
        used_files = set()
    inputs = pair_inputs(pair_file, p, BASELINE, p["min_aa_pairs"], used, used_files)
    caps = {r["name"]: r["caps"] for r in p["regions"]}
    bounds = {name: dict.fromkeys(METRICS, 0.0) for name in caps}
    records = []
    for pair_id, a, b, a_sha, b_sha in inputs:
        result = pair_metrics(a, b, p, caps)
        for name, mm in result["peaks"].items():
            for m, peak in mm.items():
                bounds[name][m] = max(bounds[name][m], peak["value"])
        records.append({"pair_id": pair_id, "left_manifest_sha256": a_sha,
                        "right_manifest_sha256": b_sha, **result})
    stable = all(not r["first_violation"] for r in records)
    return {"schema": SCHEMA, "kind": "aa_calibration", "baseline_commit": BASELINE,
            "policy_sha256": p_sha, "evidence_kind": p["evidence_kind"],
            "status": "frozen" if stable else "uncertain_unstable_aa",
            "bound_method": "observed_max_of_independent_pair_maxima_not_confidence_bound",
            "used_run_ids": sorted(used), "bounds": bounds, "pairs": records,
            "p0_gate": "not_evaluated"}


def calibration(path: Path, expected: str, p: dict, p_sha: str) -> tuple[dict, str]:
    obj, actual = read_json(path)
    require(digest(expected, "expected calibration hash") == actual, "calibration hash mismatch")
    keys(obj, {"schema", "kind", "baseline_commit", "policy_sha256", "evidence_kind", "status",
               "bound_method", "used_run_ids", "bounds", "pairs", "p0_gate"}, "calibration")
    require(obj["schema"] == SCHEMA and obj["kind"] == "aa_calibration" and
            obj["baseline_commit"] == BASELINE and obj["policy_sha256"] == p_sha and
            obj["evidence_kind"] == p["evidence_kind"] and obj["status"] == "frozen" and
            obj["bound_method"] == "observed_max_of_independent_pair_maxima_not_confidence_bound" and
            obj["p0_gate"] == "not_evaluated", "calibration is not a stable frozen A/A for this policy")
    require(isinstance(obj["pairs"], list) and len(obj["pairs"]) >= p["min_aa_pairs"],
            "calibration lacks pairs")
    names = {r["name"] for r in p["regions"]}
    keys(obj["bounds"], names, "calibration bounds")
    counts = set()
    pair_ids = set()
    recomputed = {name: dict.fromkeys(METRICS, 0.0) for name in names}
    for pair in obj["pairs"]:
        require(isinstance(pair, dict), "invalid calibration pair")
        pid = ident(pair.get("pair_id"), "A/A pair id")
        require(pid not in pair_ids, "duplicate A/A pair")
        pair_ids.add(pid)
        require(pair.get("first_violation") is None and pair.get("violation_count") == 0,
                "unstable A/A pair in calibration")
        require(pair.get("observed_frames") == len(p["samples"]), "calibration pair missing frames")
        for key in ("left_run_id", "right_run_id"):
            rid = ident(pair.get(key), key)
            require(rid not in counts, "duplicate A/A run")
            counts.add(rid)
        for k in ("left_manifest_sha256", "right_manifest_sha256"):
            digest(pair.get(k), k)
        keys(pair.get("peaks"), names, "A/A peaks")
        for name, metrics in pair["peaks"].items():
            keys(metrics, set(METRICS), "A/A metrics")
            for m, peak in metrics.items():
                keys(peak, {"value", "ordinal"}, "A/A peak")
                value = number(peak["value"], 0.0, METRIC_MAXIMUM[m], "A/A peak value")
                integer(peak["ordinal"], 1 if m in TEMPORAL else 0,
                        len(p["samples"]) - 1, "A/A peak ordinal")
                recomputed[name][m] = max(recomputed[name][m], value)
    require(isinstance(obj["used_run_ids"], list) and obj["used_run_ids"] == sorted(counts),
            "calibration run list mismatch")
    for r in p["regions"]:
        name = r["name"]
        keys(obj["bounds"][name], set(METRICS), "calibration metrics")
        for m, bound in obj["bounds"][name].items():
            number(bound, 0.0, r["caps"][m], f"calibration cap {name}.{m}")
            require(bound == recomputed[name][m], f"calibration bound mismatch: {name}.{m}")
    return obj, actual


def compare(p: dict, p_sha: str, cal: dict, cal_sha: str, pair_file: Path,
            candidate: str, artifact_dir: Path | None = None,
            used_files: set[tuple] | None = None) -> dict:
    require(isinstance(candidate, str) and COMMIT.fullmatch(candidate) and candidate != BASELINE,
            "candidate must be a different exact commit SHA")
    used = set(cal["used_run_ids"])
    require(used_files is not None, "original calibration file identities are required")
    inputs = pair_inputs(pair_file, p, candidate, p["min_ab_pairs"], used, used_files)
    records = []
    if artifact_dir is not None:
        artifact_dir.mkdir(parents=True, exist_ok=False)
    for pair_id, a, b, a_sha, b_sha in inputs:
        result = pair_metrics(a, b, p, cal["bounds"])
        record = {"pair_id": pair_id, "left_manifest_sha256": a_sha,
                  "right_manifest_sha256": b_sha, **result}
        if artifact_dir is not None:
            # First divergence plus worst RGB frame. Artifacts do not influence the decision.
            ordinals = {result["peaks"]["full"]["rgb_max"]["ordinal"]}
            if result["first_violation"]:
                ordinals.add(result["first_violation"]["ordinal"])
            artifacts = []
            for i in sorted(ordinals):
                aa, bb = png(a["frames"][i], p), png(b["frames"][i], p)
                raw_diff = (np.abs(bb.astype(np.int16) - aa.astype(np.int16)) * 8).clip(0, 255).astype(np.uint8)
                # Randomization not a substitute for blind human review; deterministic
                # pseudo-random side order is omitted from image labels, retained in report.
                swap = int(sha256(f"{a_sha}:{b_sha}:{i}".encode()), 16) % 2
                sides = np.concatenate((bb, aa) if swap else (aa, bb), axis=1)
                side_name = f"{pair_id}-{i:06d}-sides.png"
                diff_name = f"{pair_id}-{i:06d}-diff8x.png"
                Image.fromarray(sides).save(artifact_dir / side_name)
                Image.fromarray(raw_diff).save(artifact_dir / diff_name)
                artifacts.append({"ordinal": i, "sides": side_name, "diff": diff_name,
                                  "left_side_is": "B" if swap else "A"})
            record["artifacts"] = artifacts
        records.append(record)
    passed = all(not r["first_violation"] for r in records)
    status = ("synthetic_metric_pass" if p["evidence_kind"] == "synthetic"
              else "runtime_metric_pass_review_required") if passed else "metric_fail"
    return {"schema": SCHEMA, "kind": "ab_comparison", "baseline_commit": BASELINE,
            "candidate_commit": candidate, "evidence_kind": p["evidence_kind"],
            "policy_sha256": p_sha, "calibration_sha256": cal_sha, "status": status,
            "p0_gate": "not_evaluated", "human_review": "not_performed",
            "bound_method": cal["bound_method"], "pairs": records}


def write_report(path: Path, result: dict) -> None:
    # No silent overwrite of frozen thresholds or original evidence.
    with path.open("x", encoding="utf-8", newline="\n") as output:
        json.dump(result, output, indent=2, sort_keys=True, allow_nan=False)
        output.write("\n")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    subs = parser.add_subparsers(dest="mode", required=True)
    for mode in ("calibrate", "compare"):
        cmd = subs.add_parser(mode)
        cmd.add_argument("--policy", type=Path, required=True)
        cmd.add_argument("--policy-sha256", required=True)
        cmd.add_argument("--pairs", type=Path, required=True)
        cmd.add_argument("--out", type=Path, required=True)
        if mode == "compare":
            cmd.add_argument("--calibration", type=Path, required=True)
            cmd.add_argument("--aa-pairs", type=Path, required=True)
            cmd.add_argument("--calibration-sha256", required=True)
            cmd.add_argument("--candidate", required=True)
            cmd.add_argument("--artifacts", type=Path)
    args = parser.parse_args(argv)
    try:
        require(not args.out.exists(), "report already exists; use a fresh output")
        p, p_sha = policy(args.policy, args.policy_sha256)
        if args.mode == "calibrate":
            result = calibrate(p, p_sha, args.pairs)
        else:
            cal, cal_sha = calibration(args.calibration, args.calibration_sha256, p, p_sha)
            used_files = set()
            recal = calibrate(p, p_sha, args.aa_pairs, used_files)
            require(recal == cal, "original A/A evidence does not reproduce frozen calibration")
            result = compare(p, p_sha, cal, cal_sha, args.pairs, args.candidate,
                             args.artifacts, used_files)
        write_report(args.out, result)
        print(json.dumps({"status": result["status"], "report": str(args.out),
                          "sha256": sha256(args.out.read_bytes())}))
        return 0 if result["status"] in {"frozen", "synthetic_metric_pass",
                                        "runtime_metric_pass_review_required"} else 1
    except (OSError, ValueError, TypeError, KeyError, OverflowError) as exc:
        print(f"visual comparison: invalid evidence: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
