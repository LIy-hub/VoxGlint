"""Trace checks for run_fluid_lease_stress. Supports Python-only failure injection."""
import re

import run_fluid_lease as lease


def rows(text):
    if any(error in text for error in ("Fatal error:", "Failed to compile Material", "Assertion failed:",
                                        "Rejected invalid Minecraft", "Ensure condition failed:", "FluidLease denied")):
        raise ValueError("viewer or budget failure")
    records = []
    for line in text.splitlines():
        extra = re.search(r"FluidLease(Grid|Clear|Return|Readback) (.*)", line)
        if not extra:
            records.extend(lease.events(line))
            continue
        record = dict(kind=extra[1])
        for field in extra[2].split():
            name, value = field.split("=", 1)
            record[name] = int(value)
        records.append(record)
    lease.check(records)
    for r in records:
        if r.get("owned") or r.get("pending"):
            raise ValueError(f"resource not returned: {r}")
        if r.get("trim"):
            raise ValueError(f"unexpected budget degradation in a fixed profile: {r}")
    return records


def idle(data, away=False):
    """Require two samples of the empty camera and no active origin chunks or work."""
    grid = [r for r in data if r["kind"] == "Grid" and not r["reset"]]
    pos = (320, 320) if away else (0, 7)
    target_y = 199 if away else 155
    if len(grid) < 2 or grid[-1]["frame"] - grid[-2]["frame"] < 12:
        return False
    for r in grid[-2:]:
        if (r["x"], r["z"]) != pos or not target_y <= r["y"] <= target_y+2:
            return False
        if any(r[k] for k in ("chunks", "origin", "faces", "falls", "flow", "cells", "cpu")):
            return False
    return not any(r["kind"] in ("RT", "Clear", "Energy") or r.get("state") in ("live", "drain")
                   for r in data[data.index(grid[-2]):])


def first(data):
    lease.require_wake(data)
    plan = next(r for r in data if r.get("state") == "live")
    if not plan["reset"] or not plan["pulse"] or plan["layers"] != 2:
        raise ValueError(f"first wake did not submit a two-page pulse: {plan}")
    active = [r for r in data if r.get("epoch") == plan["epoch"]]
    rt = next(r for r in active if r["kind"] == "RT")
    if rt["layers"] != 2 or rt["steps"] < 1 or rt["us"] < plan["us"]:
        raise ValueError("invalid first dispatch")
    if not any(r["kind"] == "Clear" and r["reset"] and r["bytes"] >= 4*plan["size"]**2*2
               for r in active):
        raise ValueError("no cold allocation clear")
    return rt["us"] - plan["us"]


def paired(text):
    ids = set(re.findall(r"WaterP3 body id=(\d+) kind=1 impact=[\d.]+ submerged=[01]", text))
    if len(ids) != 2 or text.count("WaterP3 entity entry impulse=") != 2:
        raise ValueError("expected two independent real item entries")
    return first(rows(text))


def wide(text):
    data = rows(text)
    if any(r["kind"] in ("Release", "Clear", "Energy", "Return") or
           r.get("state") in ("drain", "sleep", "free") for r in data):
        raise ValueError("continuous waterfall retired or restarted")
    samples = [int(x) for x in re.findall(r"WaterP3 .*? fallImpulses=(\d+)", text)]
    renders = [r for r in data if r["kind"] == "RT"]
    if len(samples) < 3 or min(samples) < 8 or len(renders) < 2:
        raise ValueError("insufficient continuous eight-lane impact or RT coverage")
    if renders[-1]["dispatch"] <= renders[0]["dispatch"]:
        raise ValueError("render dispatches did not progress")


def returns(data):
    stamps = {}
    times = []
    monitor = False
    for r in data:
        if r["kind"] == "Return":
            if r["epoch"] in stamps:
                raise ValueError("duplicate GT return")
            stamps[r["epoch"]] = r["us"]
            monitor = False
        if r["kind"] == "Readback":
            monitor = True
        if r["kind"] == "Release":
            start = stamps.pop(r["epoch"], None)
            if start is None or not monitor or start > r["us"]:
                raise ValueError("unmatched release or missing readback acknowledgement")
            monitor = False
            times.append(r["us"]-start)
    if stamps or not times:
        raise ValueError("unreturned GT lease or missing proof of release")
    return times


def disconnected(text):
    marker = re.search(r"Minecraft bridge disconnected\.|VoxGlint presentation session retired\.", text)
    if not marker:
        return False
    data = rows(text[marker.end():])
    submitted = {r["epoch"] for r in data if r["kind"] == "Return"}
    if not submitted or not submitted.issubset({r["epoch"] for r in data if r["kind"] == "Release"}):
        return False
    # An older RT acknowledgement may arrive between the disconnect marker
    # and scene reset. Full-session returns() pairs those earlier tickets.
    resets = [r for r in data if r["kind"] == "Grid" and r["reset"] and not r["scene"]]
    if not resets:
        return False
    if any(resets[-1][k] for k in ("flow", "cells", "cpu", "chunks", "origin", "falls", "faces")):
        raise ValueError("scene revoked with resources still attached")
    if any(r["kind"] == "RT" for r in data[1+max(i for i,r in enumerate(data) if r["kind"]=="Release"):]):
        raise ValueError("post-release dispatch")
    return True


def summary(data):
    lags = returns(data)
    plans = [r for r in data if r["kind"] == "GT"]
    grids = [r for r in data if r["kind"] == "Grid"]
    if not any(r["origin"] and r["flow"] and r["cpu"] > 0 and r["falls"] for r in grids):
        raise ValueError("no live origin, flow allocation and falling section recorded")
    if not any(r["flow"] and r["age"] and r["state"] == "live" for r in plans):
        raise ValueError("flow and foam age never leased")
    if not any(r["state"] == "sleep" and r["history"] > 0 for r in plans):
        raise ValueError("no reusable sleeping state")
    if len(lags) < 3:
        raise ValueError("expected sleep, far and disconnect returns")
    counts = [r["dispatch"] for r in data if r["kind"] == "Readback"]
    if len(counts) < 2 or counts[-1] < counts[0]:
        raise ValueError("missing or regressing RT counters")
    return dict(size=max(r["size"] for r in plans), layers=max(r["layers"] for r in plans),
                logical_peak=max(r["working"] for r in plans), history_peak=max(r["history"] for r in plans),
                sleeping_peak=max(r["history"] for r in plans if r["state"]=="sleep"),
                clears_bytes=sum(r["bytes"] for r in data if r["kind"]=="Clear"),
                flow_cpu_peak=max(r["cpu"] for r in grids), flow_cells_peak=max(r["cells"] for r in grids),
                reserved_maps_after_disconnect=grids[-1]["reserved"], returns=len(lags),
                max_return_us=max(lags), end_dispatch_counter=counts[-1],
                wakeups=sum(r["state"]=="live" and r["reset"] for r in plans),
                evictions=sum(r["state"]=="free" for r in plans))
