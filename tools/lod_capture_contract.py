"""Validate VoxGlint LOD quality before a take and over its recorded frame interval."""

import argparse
import json
import sys
import time
from functools import lru_cache
from math import isqrt
from pathlib import Path


FALLBACKS = (
    "ClientViewMismatch", "MemoryBudgetExceeded", "TileCapExceeded", "SourceDataMissing",
    "WorldEpochMismatch", "PlatformUnsupported",
)
QUALITY_KEYS = ("NearRd", "Radius", "Density", "MaxVoxel")
IDENTITY_KEYS = ("RunId", "BuildHash", "WorldEpoch", "LayoutEpoch", "ContractRevision", "SettingsRevision")
NATIVE_SOURCES = ("Voxy", "DistantHorizons")
MAX_WORLD_HEIGHT = 1024  # BridgeWire::MaxHeight


@lru_cache(maxsize=31)
def required_near_columns(radius):
    return sum(max(abs(x) - 1, 0)**2 + max(abs(z) - 1, 0)**2 < radius**2
               for z in range(-radius, radius + 1) for x in range(-radius, radius + 1))


@lru_cache(maxsize=31)
def required_circle_columns(radius):
    blocks = radius * 16
    return sum(2 * isqrt(blocks**2 - z**2) + 1 for z in range(-blocks, blocks + 1))


def native_coverage_reason(record, expected, native, coverage):
    source = record.get("RequestedFarSource")
    if native.get("StreamError") is not False or native.get("bVoxyAtlasError") is True:
        return "Native LOD stream reported an error"
    if (source not in NATIVE_SOURCES or source != native.get("Source") or source != native.get("CommittedSource")
            or native.get("WorldSerial") != record.get("WorldEpoch")
            or coverage.get("WorldSerial") != record.get("WorldEpoch")
            or type(native.get("CommittedEpoch")) is not int or native["CommittedEpoch"] <= 0
            or native.get("Epoch") != native["CommittedEpoch"] or coverage.get("Epoch") != native["CommittedEpoch"]):
        return "Native LOD source or world publication differs from the capture request"
    if (coverage.get("State") != "Measured" or any(type(coverage.get(key)) is not int or coverage[key] <= 0
            for key in ("AppliedPublication", "PageRevision", "NearMaskRevision", "RenderFrame"))
            or coverage.get("AppliedPublication") != coverage.get("Publication")
            or coverage.get("PageRevision") != native.get("AppliedRevision")):
        return "Native LOD coverage has no current render-thread receipt"
    if coverage.get("RadiusChunks") != expected["Radius"] or coverage.get("MaxVoxel") != expected["MaxVoxel"]:
        return "Native LOD coverage radius or voxel size differs from the capture request"

    radius = expected["Radius"]
    inner_columns = required_circle_columns(min(256, radius))
    bands = [("CircleTo256", inner_columns)]
    if radius > 256:
        bands.append(("CircleBeyond256", required_circle_columns(radius) - inner_columns))
    height = None
    for name, columns in bands:
        band = coverage.get(name)
        if not isinstance(band, dict) or band.get("RequiredColumns") != columns:
            return f"Native LOD {name} has an incorrect column domain"
        volume = band.get("RequiredVolume")
        if type(volume) is not int or volume <= 0 or volume % columns:
            return f"Native LOD {name} has an invalid vertical domain"
        band_height = volume // columns
        if not 16 <= band_height <= MAX_WORLD_HEIGHT or band_height % 16 or (height is not None and band_height != height):
            return f"Native LOD {name} has an inconsistent world height"
        height = band_height
        if band.get("FullHeightColumns") != columns or band.get("KnownVolume") != volume:
            return f"Native LOD {name} lacks full-height coverage"
        if band.get("FullHeightColumnsAtDetail") != columns or band.get("KnownVolumeAtDetail") != volume:
            return f"Native LOD {name} exceeds the requested voxel size"
    return None


def native_publication(record):
    if record.get("RequestedFarSource") not in NATIVE_SOURCES:
        return None
    native = record.get("ExternalLod")
    coverage = native.get("NativeCoverage") if isinstance(native, dict) else None
    if not isinstance(coverage, dict):
        return None
    return (record["RequestedFarSource"], coverage.get("Epoch"), coverage.get("AppliedPublication"),
            coverage.get("PageRevision"), coverage.get("NearMaskRevision"))


def request_of(record):
    return {key: record.get("Requested" + key) for key in QUALITY_KEYS}


def fallback_reason(record):
    mask = record.get("FallbackFlags")
    if type(mask) is not int or mask < 0:
        return "Missing or invalid FallbackFlags"
    names = [name for bit, name in enumerate(FALLBACKS) if mask & (1 << bit)]
    if mask:
        return f"FallbackFlags=0x{mask:x} ({', '.join(names) or 'unknown flags'})"
    if record.get("FallbackNames") != []:
        return "FallbackNames does not agree with the zero mask"
    return None


def ready_reason(record, expected, *, locked=False):
    if record.get("SchemaVersion") != 1:
        return "Unsupported or missing LOD telemetry schema"
    failure = fallback_reason(record)
    if failure:
        return failure
    if record.get("CaptureFailure"):
        return record["CaptureFailure"]
    if record.get("Policy") != "StrictCaptureMode":
        return f"Expected StrictCaptureMode, observed {record.get('Policy')}"
    if request_of(record) != expected:
        return f"Requested quality {request_of(record)} differs from expected {expected}"
    if record.get("bContractSatisfied") is not True or record.get("BlockReason") != "":
        return record.get("BlockReason") or "bContractSatisfied is false or absent"
    for key in ("WorldEpoch", "LayoutEpoch", "VisibleTileCount"):
        if type(record.get(key)) is not int or record[key] <= 0:
            return f"Missing or invalid {key}"
    for key in ("RunId", "BuildHash"):
        if not isinstance(record.get(key), str) or not record[key]:
            return f"Missing {key}"
    for key in ("FrameIndex", "Sequence", "ContractRevision", "SettingsRevision"):
        if type(record.get(key)) is not int or record[key] < 0:
            return f"Missing or invalid {key}"
    if type(record.get("EffectiveNearRd")) is not int or record["EffectiveNearRd"] < expected["NearRd"]:
        return "EffectiveNearRd fell below RequestedNearRd"
    required = required_near_columns(expected["NearRd"])
    if (record.get("RequiredNearColumns") != required or type(record.get("RenderedNearColumns")) is not int
            or record["RenderedNearColumns"] < required):
        return f"Near coverage {record.get('RenderedNearColumns')}/{required}"
    for key in QUALITY_KEYS[1:]:
        if record.get("Effective" + key) != expected[key]:
            return f"Effective{key}={record.get('Effective' + key)}, expected {expected[key]}"
    if record.get("CommittedRadius") != expected["Radius"]:
        return f"CommittedRadius={record.get('CommittedRadius')}, expected {expected['Radius']}"
    if record.get("RequestedFarSource") in NATIVE_SOURCES:
        native = record.get("ExternalLod")
        coverage = native.get("NativeCoverage") if isinstance(native, dict) else None
        if not isinstance(coverage, dict):
            return "Missing native LOD coverage telemetry"
        reason = native_coverage_reason(record, expected, native, coverage)
        if reason:
            return reason
    else:
        for key in ("Density", "MaxVoxel"):
            if record.get("Committed" + key) != expected[key]:
                return f"Committed{key}={record.get('Committed' + key)}, expected {expected[key]}"
    if locked and record.get("bLayoutLocked") is not True:
        return "Layout lock is not active"
    return None


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def read_json(path):
    result = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(result, dict):
        raise ValueError(f"Expected one JSON object in {path}")
    return result


def preflight(args):
    expected = dict(zip(QUALITY_KEYS, (args.near_rd, args.radius, args.density, args.max_voxel)))
    deadline = time.monotonic() + args.timeout
    reason = "Waiting for lod_status.json"
    state = None
    while True:
        try:
            state = read_json(args.status)
            age_ms = int(time.time() * 1000) - state.get("TimestampUnixMs", 0)
            if not -1000 <= age_ms <= 5000:
                reason = f"Status heartbeat is stale ({age_ms} ms)"
            elif args.run_id and state.get("RunId") != args.run_id:
                reason = f"Waiting for run {args.run_id}"
            else:
                reason = ready_reason(state, expected, locked=args.wait_for_lock)
                if not reason:
                    if args.ticket:
                        write_json(args.ticket, state)
                    return {"result": "READY", "status": state}
                flags = state.get("FallbackFlags", 0)
                if type(flags) is int and state.get("bNearViewStable") is False:
                    flags &= ~1
                if state.get("WorldEpoch", 0) > 0 and (flags
                        or state.get("BlockReason") in ("InvalidCaptureOptions", "ClipmapDisabled",
                                                        "ExplicitNearRequestRequired", "TelemetryWriteFailed")):
                    break
        except (OSError, ValueError, TypeError) as error:
            reason = f"Waiting for a readable LOD status ({error})"
        if time.monotonic() >= deadline:
            reason = f"Pre-flight timeout: {reason}"
            break
        time.sleep(min(0.2, max(0.0, deadline - time.monotonic())))
    return {"result": "INVALID", "reason": reason, "status": state}


def read_rows(path, run_id):
    rows = []
    with path.open(encoding="utf-8") as stream:
        for line_number, line in enumerate(stream, 1):
            try:
                row = json.loads(line)
                if not isinstance(row, dict):
                    raise ValueError("expected a JSON object")
            except ValueError as error:
                raise ValueError(f"Malformed telemetry at line {line_number}: {error}") from error
            if run_id is None or row.get("RunId") == run_id:
                rows.append(row)
    if len({row.get("RunId") for row in rows}) > 1:
        raise ValueError("Telemetry contains several runs. Pass --run-id or a pre-flight ticket")
    if any(type(row.get("Sequence")) is not int or type(row.get("FrameIndex")) is not int for row in rows):
        raise ValueError("Telemetry contains a missing or invalid frame/sequence index")
    return rows


def postflight(args):
    ticket = read_json(args.ticket) if args.ticket else None
    run_id = args.run_id or (ticket.get("RunId") if ticket else None)
    rows = read_rows(args.telemetry, run_id)
    if not rows:
        return {"result": "INVALID", "reason": "No telemetry for selected run"}

    if args.end_sequence is not None:
        if not ticket:
            raise ValueError("External capture intervals require a pre-flight --ticket")
        baseline = ticket
        start, end = ticket["Sequence"], args.end_sequence
    else:
        key, value = ("CaptureId", args.capture_id) if args.capture_id else ("CaptureName", args.capture_name)
        begins = [row for row in rows if row.get("Event") == "CaptureBegin" and row.get(key) == value]
        if len(begins) != 1:
            failure = next((row for row in reversed(rows) if row.get("FallbackFlags") or row.get("CaptureFailure")), rows[-1])
            reason = f"Expected one CaptureBegin for {value!r}, found {len(begins)}"
            detail = fallback_reason(failure) or failure.get("CaptureFailure") or failure.get("BlockReason")
            return {"result": "INVALID", "reason": f"{reason}. {detail}" if detail else reason, "status": failure}
        baseline = begins[0]
        ends = [row for row in rows if row.get("Event") == "CaptureEnd" and row.get("CaptureId") == baseline.get("CaptureId")]
        if len(ends) != 1 or ends[0].get("CaptureResult") != "VALID":
            failure = (ends or rows)[-1]
            detail = failure.get("CaptureFailure") or fallback_reason(failure)
            reason = "CaptureEnd is missing or invalid"
            return {"result": "INVALID", "reason": f"{reason}. {detail}" if detail else reason, "status": failure}
        start = min((ticket or baseline)["Sequence"], baseline["Sequence"])
        end = ends[0]["Sequence"]

    interval = [row for row in rows if start <= row["Sequence"] <= end]
    if (not interval or start >= end or len(interval) != end - start + 1
            or any(row["Sequence"] != start + i for i, row in enumerate(interval))):
        return {"result": "INVALID", "reason": "Capture interval has missing, duplicated or unordered telemetry"}
    expected = request_of(ticket or baseline)
    if type(expected["NearRd"]) is not int or not 2 <= expected["NearRd"] <= 32:
        return {"result": "INVALID", "reason": "Invalid requested near distance in baseline"}
    if (type(expected["Radius"]) is not int or expected["Radius"] not in range(32, 513, 16)
            or type(expected["Density"]) is not int or not 50 <= expected["Density"] <= 200
            or type(expected["MaxVoxel"]) is not int or expected["MaxVoxel"] not in (4, 8, 16)):
        return {"result": "INVALID", "reason": "Invalid requested far quality in baseline"}

    observations = []
    prior_frame = -1
    publication = native_publication(ticket or baseline)
    for row in interval:
        changes = [key for key in IDENTITY_KEYS if row.get(key) != (ticket or baseline).get(key)]
        reason = ready_reason(row, expected)
        if changes:
            reason = f"Unexpected change in {', '.join(changes)}" + (f". {reason}" if reason else "")
        if not reason and native_publication(row) != publication:
            reason = "Native LOD publication or near mask changed during capture"
        if row["FrameIndex"] < prior_frame:
            reason = "Renderer frame index moved backwards"
        if reason:
            return {"result": "INVALID", "reason": reason, "status": row}
        prior_frame = row["FrameIndex"]
        if args.end_sequence is not None and row["Event"] == "FrameObservation":
            if not row.get("bLayoutLocked"):
                return {"result": "INVALID", "reason": "External frame lacked the layout lock", "status": row}
            observations.append(row["FrameIndex"])
        if row["Event"] == "CaptureFrame" and row.get("CaptureId") == baseline.get("CaptureId"):
            if not row.get("bLayoutLocked") or type(row.get("ShotFrame")) is not int:
                return {"result": "INVALID", "reason": "CaptureFrame lacks the lock or a shot frame index", "status": row}
            observations.append(row["ShotFrame"])
    if not observations or any(following <= prior for prior, following in zip(observations, observations[1:])):
        return {"result": "INVALID", "reason": "Captured frames are missing, duplicated or unordered"}
    if args.end_sequence is not None and (observations[0] > interval[0]["FrameIndex"] + 1
            or observations[-1] < interval[-1]["FrameIndex"] - 1
            or len(observations) != observations[-1] - observations[0] + 1):
        return {"result": "INVALID", "reason": "External capture interval lacks continuous frame observations"}
    if args.expected_frames is not None and len(observations) != args.expected_frames:
        return {"result": "INVALID", "reason": f"Captured {len(observations)} frames, expected {args.expected_frames}"}
    return {"result": "VALID", "run_id": baseline["RunId"], "world_epoch": baseline["WorldEpoch"],
            "layout_epoch": baseline["LayoutEpoch"], "start_sequence": start, "end_sequence": end,
            "frames": len(observations)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    phases = parser.add_subparsers(dest="phase", required=True)
    pre = phases.add_parser("preflight")
    pre.add_argument("--status", type=Path, required=True)
    pre.add_argument("--near-rd", type=int, choices=range(2, 33), required=True)
    pre.add_argument("--radius", type=int, choices=range(32, 513, 16), required=True)
    pre.add_argument("--density", type=int, required=True)
    pre.add_argument("--max-voxel", type=int, choices=(4, 8, 16), required=True)
    pre.add_argument("--timeout", type=float, default=180.0)
    pre.add_argument("--wait-for-lock", action="store_true")
    post = phases.add_parser("postflight")
    post.add_argument("--telemetry", type=Path, required=True)
    select = post.add_mutually_exclusive_group(required=True)
    select.add_argument("--capture-id")
    select.add_argument("--capture-name")
    select.add_argument("--end-sequence", type=int)
    post.add_argument("--expected-frames", type=int)
    for phase in (pre, post):
        phase.add_argument("--ticket", type=Path)
        phase.add_argument("--report", type=Path)
        phase.add_argument("--run-id")
    args = parser.parse_args()
    if args.phase == "preflight" and (not 50 <= args.density <= 200 or not 0 <= args.timeout <= 3600):
        parser.error("Expected density in [50, 200] and timeout in [0, 3600]")
    try:
        report = preflight(args) if args.phase == "preflight" else postflight(args)
    except (OSError, ValueError, KeyError, TypeError) as error:
        report = {"result": "INVALID", "reason": str(error)}
    if args.report:
        write_json(args.report, report)
    print(json.dumps(report, ensure_ascii=True), file=sys.stdout)
    return 2 if report["result"] == "INVALID" else 0


if __name__ == "__main__":
    sys.exit(main())
