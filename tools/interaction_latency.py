"""Join one /voxglint perf ZIP to its matching UE directory. No external packages."""
import argparse
import csv
import json
import math
import sys
from collections import Counter, defaultdict
from dataclasses import dataclass
from pathlib import Path
from zipfile import ZipFile, BadZipFile


@dataclass(frozen=True)
class Event:
    scene: int
    stage: str
    key: int
    detail: int
    at: int
    value: float = 0


def check(condition, message):
    if not condition:
        raise ValueError(message)


def read_pair(archive, directory, *, include_samples=False):
    with ZipFile(archive) as source:
        def read(name):
            check(source.namelist().count(name) == 1, f"missing or duplicate {name}")
            return json.loads(source.read(name))
        fabric = read("bridge-latency.json")
        result = read("ue-summary.json")
        check(result["state"] == "complete" and result["requestId"] == fabric["requestId"],
              "no matching completed request in the archive")

    def load(name):
        return json.loads((directory / name).read_text(encoding="utf-8-sig"))

    with (directory / "bridge-timing.csv").open(encoding="utf-8-sig", newline="") as source:
        rows = [Event(int(row["Scene"]), row["Stage"], int(row["Sequence"]), int(row["Detail"]),
                      int(row["Counter"]), float(row["Milliseconds"])) for row in csv.DictReader(source)]
    return analyze(fabric, load("bridge-clock.json"), load("summary.json"), rows, include_samples=include_samples)


def distribution(values):
    if not values:
        return {"samples": 0}
    series = sorted(values)
    def percentile(p):
        return round(series[(len(series) * p - 1) // 100], 4)
    return {"samples": len(series), "p50": percentile(50), "p95": percentile(95),
            "p99": percentile(99), "max": percentile(100)}


def analyze(fabric, ue, summary, rows, *, include_samples=False):
    for field in ("requestId", "session", "frequency"):
        check(fabric[field] == ue[field] and int(ue[field]) > 0, f"invalid or mismatched {field}")
    check(summary["requestId"] == ue["requestId"] and summary["status"] == 0,
          "UE did not complete this request")
    for side in (fabric, summary):
        check(side["timingDropped"] == 0 and side["invalidClocks"] == 0,
              "dropped samples or invalid clocks")
    lo = max(fabric["start"], ue["start"])
    hi = min(fabric["end"], ue["end"])
    check(0 < lo < hi, "captures do not overlap")
    scale = 1000.0 / ue["frequency"]
    events = [Event(int(r["scene"]), r["stage"], int(r["key"]), int(r["detail"]), int(r["counter"]),
                    r["value"]) for r in fabric["events"]]
    outcomes, metrics = Counter(), defaultdict(list)
    index = defaultdict(list)
    for side, clock, stream in (("mc", fabric, events), ("ue", ue, rows)):
        for e in stream:
            check(clock["start"] <= e.at <= clock["end"] and math.isfinite(e.value),
                  f"{side} {e.stage} outside capture or nonfinite")
            if lo <= e.at <= hi:
                index[side, e.stage, e.scene, e.key].append(e)
            else:
                outcomes[f"{side}.outsideOverlap"] += 1

    def one(side, stage, scene, key, detail=None):
        group = index.get((side, stage, scene, key), ())
        if detail is not None:
            group = [e for e in group if e.detail == detail]
        check(len(group) <= 1, f"ambiguous {side} {stage} scene={scene} key={key}")
        return group[0] if group else None

    def span(name, first, last):
        if not first or not last:
            return
        check(first.at <= last.at, f"negative {name} interval")
        metrics[name].append((last.at - first.at) * scale)

    def window(stream, *names):
        return (e for e in stream if e.stage in names and lo <= e.at <= hi)

    versions = {}
    tokens = set()
    for dirty in window(events, "editDirty", "lightDirty"):
        scene, version = dirty.scene, dirty.key
        check((scene, version) not in versions, "duplicate local edit version")
        versions[scene, version] = None
        scope = "edit" if dirty.stage == "editDirty" else "light"
        def local(stage, detail=None):
            return one("mc", stage, scene, version, detail)

        link = local("editDescriptorQueued")
        if not link:
            reason = next((s for s in ("editSuperseded", "editSceneReset", "editUnload") if local(s)), "incomplete")
            outcomes[f"{scope}.{reason}"] += 1
            continue
        token = link.detail
        check(token and (scene, token) not in tokens, "duplicate or zero descriptor token")
        tokens.add((scene, token))
        def remote(stage):
            return one("ue", stage, scene, token)

        submit = remote("editSubmit")
        if not submit:
            reason = next((s for s in ("editDropped", "editSuperseded") if remote(s)), "notSubmitted")
            outcomes[f"{scope}.{reason}"] += 1
            continue
        versions[scene, version] = submit
        outcomes[f"{scope}.submitted"] += 1
        span(scope + ".dirtyToSubmit", dirty, submit)
        render = remote("editRenderApplied")
        if not render:
            outcomes[f"{scope}.missingRenderMarker"] += 1
        span(scope + ".submitToRenderThread", submit, render)
        span(scope + ".dirtyToRenderThread", dirty, render)
        if scope == "light":
            continue

        # Compilation can be invalidated and restarted with the same dirty id.
        # Only a collected attempt can have produced the eventual descriptor.
        collected = local("editCompileCollected")
        if collected:
            attempt = collected.detail
            queued = local("editCompileEarly", attempt) or local("editCompileQueue", attempt)
            started, done = local("editCompileStart", attempt), local("editCompileEnd", attempt)
            span("edit.prepare", dirty, queued)
            span("edit.workerWait", queued, started)
            span("edit.compile", started, done)
            span("edit.collectWait", done, collected)
            if queued:
                outcomes["edit." + queued.stage] += 1
        shm = one("mc", "editShmPublished", scene, token)
        sent = one("mc", "editDescriptorSent", scene, token)
        descriptor = remote("editDescriptor")
        span("edit.collectToPublish", collected, shm)
        span("edit.publishToDescriptor", shm, descriptor)
        span("edit.publishToSendReturn", shm, sent)
        # The receiving thread may run before the sender returns from write().
        if sent and descriptor and sent.at > descriptor.at:
            outcomes["edit.readBeforeWriteReturn"] += 1
        else:
            span("edit.sendReturnToDescriptor", sent, descriptor)
        if not all((collected, shm, sent, descriptor)):
            outcomes["edit.incompleteBreakdown"] += 1
        dispatch = remote("editDecodeDispatched")
        if dispatch:
            outcomes["edit.earlyDecode" if dispatch.detail == 1 else "edit.regularDecode"] += 1
        decode, decoded = remote("editDecodeStart"), remote("editDecodeEnd")
        harvest = remote("editHarvest")
        for stage, start, end in (("ueDispatch", descriptor, dispatch), ("ueWorkerWait", dispatch, decode),
                                  ("ueDecode", decode, decoded), ("ueHarvestWait", decoded, harvest),
                                  ("ueCommit", harvest, submit), ("ueTotal", descriptor, submit)):
            span("edit." + stage, start, end)

    for commit in window(rows, "editBatchCommit"):
        check(commit.detail > 0 and 0 <= commit.value <= commit.detail, "invalid edit group size")
        outcomes["group.complete" if commit.value == commit.detail else "group.partial"] += 1

    for mutation in window(events, "editMutation"):
        one("mc", mutation.stage, mutation.scene, mutation.key)
        members = index.get(("mc", "editMember", mutation.scene, mutation.key), ())
        check(len(members) == len({e.detail for e in members}), "duplicate edit member")
        resolved = [versions.get((e.scene, e.detail)) for e in members]
        if not members:
            outcomes["mutation.noTrackedSection"] += 1
        elif all(resolved):
            size = "single" if len(resolved) == 1 else "multiple"
            span("mutation." + size + "ToLastSubmit", mutation, max(resolved, key=lambda e: e.at))
            outcomes["mutation.complete"] += 1
        else:
            outcomes["mutation.partialOrSuperseded"] += 1

    for first in window(rows, "lookInputLocal", "lookInputRemote"):
        one("ue", first.stage, first.scene, first.key, first.detail)
        label = "look.local" if first.stage == "lookInputLocal" else "look.remote"
        def look(side, stage):
            return one(side, stage, first.scene, first.key, first.detail)
        span(label + "ToMC", first, look("mc", "lookConsumed"))
        ack = look("ue", "lookAck")
        if not ack:
            outcomes[label + "NoAckOrCoalesced"] += 1
        span(label + "ToAck", first, ack)
        if label == "look.local":
            adopted = look("ue", "lookLocalAdopt")
            cancelled = look("ue", "lookLocalCancelled")
            check(not (adopted and cancelled), "both adopted and cancelled")
            if not adopted:
                outcomes[label + ("Cancelled" if cancelled else "Unresolved")] += 1
            span("look.localToCamera", first, adopted)

    for first in window(events, "hudHandlerBegin"):
        one("mc", first.stage, first.scene, first.key, first.detail)
        end = one("mc", "hudHandlerEnd", first.scene, first.key, first.detail)
        if not end:
            outcomes["hud.missingHandlerEnd"] += 1
        span("hud.mcDispatch", first, end)

    for first in window(events, "hudGpuContent", "hudCpuContent"):
        prefix = first.stage.removesuffix("Content")
        one("mc", first.stage, first.scene, first.key, first.detail)
        composite = one("ue", prefix + "Composite", first.scene, first.key, first.detail)
        if not composite:
            outcomes[prefix + ".notComposited"] += 1
        span(prefix + ".contentToComposite", first, composite)

    for batch in window(events, "worldBatchQueued"):
        one("mc", batch.stage, batch.scene, batch.key)
        applied = one("ue", "worldApplied", batch.scene, batch.key)
        if not applied:
            outcomes["world.unapplied"] += 1
        elif lo <= batch.key <= hi:
            check(batch.key <= applied.at, "negative dynamic sampling interval")
            metrics["world.sampleToApply"].append((applied.at - batch.key) * scale)

    for first in window(events, "worldObjectInstance"):
        matched = one("ue", "worldInstanceAdopted", first.scene, first.key, first.detail)
        if matched and lo <= first.key <= hi:
            check(first.key <= matched.at, "negative instance sampling interval")
            metrics["world.trackedInstanceToApply"].append((matched.at - first.key) * scale)
        elif one("mc", "worldBatchUnchanged", first.scene, first.key):
            outcomes["world.instanceUnchanged"] += 1
        elif first.detail < 8:
            outcomes["world.trackedInstanceNotMatched"] += 1
        else:
            outcomes["world.instanceOutsideProbe"] += 1

    # A completed trace is not proof that the managed window received player input.
    eligible = fabric["foregroundFrames"] > 0 and fabric["otherFrames"] == 0
    return {"request": ue["requestId"], "overlapMs": round((hi - lo) * scale, 3),
            "managedForegroundOnly": eligible, "earlyEdit": fabric["earlyEdit"],
            **({"samplesMs": dict(metrics)} if include_samples else {}),
            "outcomes": dict(sorted(outcomes.items())),
            "correctionDegrees": distribution([e.value for e in window(rows, "lookCameraCorrection")]),
            "metricsMs": {name: distribution(metrics[name]) for name in sorted(metrics)},
            "eventsInOverlap": {source: dict(sorted(Counter(e.stage for e in stream if lo <= e.at <= hi).items()))
                                for source, stream in (("mc", events), ("ue", rows))}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path, help="Fabric performance ZIP")
    parser.add_argument("directory", type=Path, help="UE capture directory with bridge-clock.json")
    parser.add_argument("--require-foreground", action="store_true", help="fail on background or unmanaged captures")
    parser.add_argument("--samples", action="store_true", help="export individual timings for pooled percentiles")
    args = parser.parse_args()
    try:
        result = read_pair(args.archive, args.directory, include_samples=args.samples)
        print(json.dumps(result, ensure_ascii=False, indent=2, allow_nan=False))
        if args.require_foreground and not result["managedForegroundOnly"]:
            parser.error("not a complete foreground capture")
    except (KeyError, ValueError, OSError, TypeError, BadZipFile, csv.Error) as err:
        parser.error(str(err))


if __name__ == "__main__":
    main()
