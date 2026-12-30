"""R04/R06/R09 correctness run on the isolated live 1.20.1 client and UE. No FPS claims."""
import hashlib
import json
import math
from pathlib import Path
import re
import sys
import time

import run_fluid_ripple_live as live

MATRIX = [f"fallsW{w}H{h}" for w in (1, 3, 8) for h in (1, 3, 8, 20, 48)]
GATES = ["fallsSide", "fallsWall", "fallsOpen", "fallsReroute", "fallsOff"]
BUBBLES = ["fallsBubbles", "fallsCap", "fallsSwap", "fallsStop"]
ROW = re.compile(r"\b(FluidFallsEnd|FluidFalls|FluidFall) snap=(\d+)(.*)$")


def stages(smoke):
    for name in MATRIX:
        if not smoke or name in {"fallsW1H1", "fallsW3H8", "fallsW8H48"}:
            yield name
        if name == "fallsW3H8":
            yield from GATES
    yield "fallsFoot"
    yield "fallsCascade"
    yield "fallsTrayGone"
    yield from BUBBLES


def shape(name):
    """Return the source X cells, number of falling cells, and expected direction."""
    if name == "fallsCascade":
        return {0: -1, 2: -1}, 8
    if name == "fallsTrayGone":
        return {0: -1}, 14
    if name in BUBBLES:
        columns = {"fallsBubbles": {-2: 1, 2: -1}, "fallsCap": {2: -1},
                   "fallsSwap": {-2: -1, 2: 1}, "fallsStop": {}}[name]
        return columns, 0
    if name in {"fallsWall", "fallsOff"}:
        return {}, 8
    if name == "fallsReroute":
        return {4: -1, 5: -1, 6: -1}, 8
    if name in {"fallsOpen", "fallsSide"}:
        name = "fallsW3H8"
    if name == "fallsFoot":
        name = "fallsW8H48"
    width, height = map(int, re.fullmatch(r"fallsW(1|3|8)H(1|3|8|20|48)", name).groups())
    start = -(width // 2)
    return {x: -1 for x in range(start, start + width)}, height


def lane(stage, x, height):
    """Expected base block, lip Z, and number of falling cells."""
    if stage == "fallsCascade":
        return (157, -0.5, 8) if x == 0 else (151, 0.5, 6)
    return 151, -0.5, height


def vector(value):
    point = tuple(map(float, value.split(",")))
    if len(point) != 3 or not all(map(math.isfinite, point)):
        raise ValueError("invalid falls coordinate")
    return point


class Stream:
    """Consume only complete, numbered snapshots after the Java stage acknowledgement."""
    def __init__(self):
        self.current = None
        self.events = []
        self.tail = b""

    def feed(self, data):
        rows = (self.tail + data).split(b"\n")
        self.tail = rows.pop()
        for raw in rows:
            match = ROW.search(raw.decode("utf-8", "replace").strip())
            if not match:
                continue
            tag, number, suffix = match.groups()
            fields = dict(x.split("=", 1) for x in suffix.split() if "=" in x)
            if tag == "FluidFalls":
                self.current = dict(fields, snap=number)
                self.events = []
            elif self.current is not None and number == self.current["snap"]:
                if tag == "FluidFall":
                    self.events.append(fields)
                else:
                    if len(self.events) != int(self.current["active"]):
                        raise ValueError(f"incomplete audit snapshot {number}")
                    done = dict(self.current, events=self.events)
                    self.current = None
                    yield done


def validate(stage, snapshot, camera):
    expected, height = shape(stage)
    eye = vector(snapshot["eye"])
    if any(abs(eye[i]-camera[i]) > (2.0 if i == 1 else 0.2) for i in range(3)):
        raise ValueError(f"camera has not arrived: {eye} vs {camera}")
    seen = {}
    for event in snapshot["events"]:
        source, target = vector(event["lip"]), vector(event["target"])
        x = math.floor(source[0])
        if not (-13 <= x <= 9 and -8 <= source[2] < 10 and 147 <= source[1] < 212):
            continue  # unrelated terrain outside this fixture remains in the archived trace
        if x not in expected or x in seen or abs(source[0] - x - 0.5) > 0.001:
            raise ValueError(f"unexpected or duplicate source column {x}")
        if (int(event["group"]), int(event["fromGroup"]), int(event["layer"]),
                int(event["fromLayer"])) != (1, 1, 0, 0):
            raise ValueError(f"wrong endpoints {event}")
        if not event["rev"] == event["fromRev"] == snapshot["rev"]:
            raise ValueError("stale contact")
        force, speed = float(event["force"]), float(event["speed"])
        if not (0 < force <= 1.65001 and 0 < float(event["radius"]) <= 0.921
                and 0 < float(event["depth"]) <= 4.01 and 0 < speed * expected[x] <= 15.001):
            raise ValueError(f"bad response {event}")
        base, z, drop = lane(stage, x, height)
        if not (abs(target[0] - source[0]) < 0.001 and base+0.5 < target[1] <= base+1.0):
            raise ValueError(f"floating receiver {target}")
        sections = ((base+drop-1) >> 4) - (base >> 4) + 1 if drop else 0
        if (int(event["blocks"]), int(event["sections"])) != (drop, sections):
            raise ValueError(f"wrong stitched interval {event}")
        if height:
            distance = source[1]-target[1]
            predicted = min(15.0, math.sqrt(2.56 + 16.0*max(0, distance)))
            if not (event["kind"] == "fall" and base+drop < source[1] <= base+drop+1
                    and abs(source[2]-z) < 0.001 and abs(target[2]-z-0.75) < 0.001
                    and abs(speed+predicted) < 0.003):
                raise ValueError(f"wrong waterfall endpoint or speed {event}")
        elif not (event["kind"] == "bubble" and source[1:] == (148.5, 1.5) and target[2] == 1.5):
            raise ValueError(f"wrong bubble column {event}")
        seen[x] = int(event["id"])
    if seen.keys() != expected.keys() or len(set(seen.values())) != len(seen) or 0 in seen.values():
        raise ValueError(f"expected {expected}, found {seen}")
    width = 1 if stage == "fallsCascade" else len(expected)
    if height and expected and (int(snapshot["width"]) < width
                                or int(snapshot["stitched"]) < len(expected)):
        raise ValueError(f"missing sheet or interval {snapshot}")
    if int(snapshot["culled"]):
        raise ValueError("source budget exceeded; cannot prove that missing hits are absent")
    return seen


class Falls(live.Trial):
    def stable(self, stage, camera):
        log = self.out / "ue.log"
        offset = log.stat().st_size
        stream = Stream()
        previous = None
        first_time = 0.0
        error = "no complete -BridgeFallsAudit snapshot"
        latest = None

        def poll():
            nonlocal offset, previous, first_time, error, latest
            with log.open("rb") as file:
                file.seek(offset)
                data = file.read()
                offset = file.tell()
            success = False
            for latest in stream.feed(data):
                try:
                    ids = validate(stage, latest, camera)
                except ValueError as problem:
                    previous, error, success = None, str(problem), False
                    continue
                # Require a second snapshot at least 0.4 game seconds later.
                # Empty states are valid only after a live positive control.
                key = (latest["scene"], ids)
                now = float(latest["time"])
                if previous != key or now < first_time:
                    previous, first_time, success = key, now, False
                elif now - first_time >= 0.4:
                    success = True
            return success

        try:
            self.wait(f"{stage} confirmed fall events", poll, 40)
        except TimeoutError as problem:
            (self.out / f"{stage}-failed.json").write_text(json.dumps(
                {"error": error, "last": latest}, indent=2))
            raise ValueError(f"{stage}: {error}") from problem
        return latest, previous[1]

    def passive(self, stage):
        columns, height = shape(stage)
        # Do not force a pulse. P3 must see the admitted continuous source.
        points = {}
        if columns:
            for x in columns:
                index = len(points)
                base, z, drop = lane(stage,x,height)
                points[f"pool{index}"] = (x + 0.5, base+0.875, z+0.75 if height else 1.5)
                if height:
                    points[f"lip{index}"] = (x + 0.5, base + 0.75 + drop, z)
        else:
            points["pool0"] = (0.5,151.875,1.5)
        old = live.POINTS.copy()
        try:
            live.POINTS.clear()
            live.POINTS.update(points)
            result = self.probe(stage+"Wave",source="pool0",frames=24)
        finally:
            live.POINTS.clear()
            live.POINTS.update(old)
        samples = result["samples"]
        if any((s["group"],s["layer"]) != (1,0) for s in samples.values()):
            raise ValueError(f"{stage}: wrong UE water-column sample {samples}")
        # Full-height views can put the foot beyond the local simulation.
        # The same 48-block sheet has a separate close-up in fallsFoot.
        if columns and (height <= 8 or stage == "fallsFoot"):
            if not result["active"] or not any(s["peak"] > live.SIGNAL_MIN for k,s in samples.items()
                                                 if k.startswith("pool")):
                raise ValueError(f"{stage}: no measured P3 response at the foot")
        return {"points": points, "result": result}

    def exercise(self):
        records = {}
        sources = {}
        self.wait("MC bridge",lambda: "both shared mappings ready" in
                  (self.out / "mc.log").read_text(encoding="utf-8", errors="replace"))
        for stage in stages(self.args.falls_smoke):
            self.scene(stage)
            blocks = self.game / f"{stage}.falls-blocks"
            raw = blocks.read_bytes()
            (self.out / blocks.name).write_bytes(raw)
            camera = list(map(float,raw.splitlines()[0].split()[1:]))
            try:
                snapshot, ids = self.stable(stage,camera)
                if stage == "fallsSide" and ids != sources["fallsW3H8"]:
                    raise ValueError("nearby camera change recreated a continuous source")
                if stage == "fallsOpen" and set(ids.values()).intersection(sources["fallsW3H8"].values()):
                    raise ValueError("blocked waterfall identity was revived")
                if stage == "fallsSwap" and set(ids.values()).intersection(sources["fallsBubbles"].values()):
                    raise ValueError("reversed bubble direction reused a stale identity")
                sources[stage] = ids
                wave = self.passive(stage)
            except (ValueError,TimeoutError) as exc:
                # Retain the first bad frame and preserve the original reason.
                failed = {"stage":stage,"camera":camera,"reason":str(exc)}
                try:
                    live.request_capture(self.out,stage+"Failed")
                    failed["sha256"] = live.wait_image(self.out / f"{stage}Failed.png")
                except (OSError, TimeoutError) as screenshot:
                    failed["capture_error"] = str(screenshot)
                (self.out / "falls-failure.json").write_text(json.dumps(failed,indent=2))
                raise
            live.request_capture(self.out,stage)
            digest = live.wait_image(self.out / f"{stage}.png")
            records[stage] = {"camera":camera,"sha256":digest,
                              "blocks_sha256":hashlib.sha256(raw).hexdigest(),
                              "snapshot":snapshot,"waves":wave}
            (self.out / "falls-progress.json").write_text(json.dumps(records,indent=2))
            print(f"{stage}: {len(ids)} local events, camera {camera}, image {digest[:12]}",flush=True)
        log = (self.out / "ue.log").read_text(encoding="utf-8",errors="replace")
        if any(term in log for term in ("Rejected invalid Minecraft","Fatal error:",
                                        "Failed to compile Material","Assertion failed:")):
            raise RuntimeError("render errors in UE log")
        (self.out / "falls-verified.json").write_text(json.dumps({
            "smoke":self.args.falls_smoke,"complete_matrix":all(name in records for name in MATRIX),
            "stages":list(records),"runner_sha256":hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
            "elapsed_s":time.monotonic()-self.start},indent=2))


if __name__ == "__main__":
    smoke = "--falls-smoke" in sys.argv
    if smoke:
        sys.argv.remove("--falls-smoke")
    args = live.arguments()
    if args.mc_only or args.with_fft or args.natural:
        raise ValueError("Use the D3D12 viewer, FFT off, no separate item probe")
    args.extra_probe = "FluidFallsScenes"
    args.falls_audit = True
    args.falls_smoke = smoke
    Falls(args).run()
