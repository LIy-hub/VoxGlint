"""F4.6F dynamic replay. --self-test is CPU-only and imports no game or UE launcher."""
import hashlib
import json
import math
from pathlib import Path
import re
import sys

from run_fluid_habitat import records

ERRORS = ("Rejected invalid Minecraft", "Fatal error:", "Failed to compile Material",
          "Habitat: fragment material unavailable", "Habitat: invalid material binding")

STAGES = "Pool Wade Honey Restore Recover Boat Gone Across Back Rain Clear Stream".split()
AREA = 16 * 7
FIELDS = ("seq scene rev mode time eye origin west east water other active canopy rainy sample moving "
          "westvx eastvx rain wx wz silt peak kicks hull push hullmin hullmax tracks").split()
POINT = "seq seed kind pushes group history token x z age vx vz read flowx flowz".split()


def numbers(text, expected):
    pairs = dict(re.findall(r"(\w+)=([^ ]+)", text.strip()))
    if set(pairs) != set(expected):
        raise ValueError(f"Incomplete motion record {text}")
    row = {k: (float(v) if "." in v else int(v)) for k, v in pairs.items()}
    if not all(math.isfinite(v) for v in row.values()):
        raise ValueError(f"Nonfinite motion record {text}")
    return row


class Audit:
    def __init__(self):
        self.frames = []
        self.pending = []
        self.offset = 0

    def parse(self, text):
        for line in text.splitlines():
            for err in ERRORS:
                if err in line:
                    raise RuntimeError(err)
            if "HabitatState " in line:
                # Retain the static suite's guard against resources surviving disable.
                list(records(line))
            if "HabitatMotionPoint " in line:
                p = numbers(line.split("HabitatMotionPoint ", 1)[1], POINT)
                if p["group"] != 1 or not p["token"] or not (-8 <= p["x"] < 8 and -2 <= p["z"] < 5):
                    raise ValueError(f"Fragment escaped its verified domain {p}")
                self.pending.append(p)
            elif "HabitatMotion " in line:
                row = numbers(line.split("HabitatMotion ", 1)[1], FIELDS)
                if self.frames:
                    old = self.frames[-1]
                    if row["scene"] != old["scene"] or row["seq"] != old["seq"] + 1 or row["rev"] < old["rev"]:
                        raise ValueError("Scene, revision or audit sequence discontinuity")
                if any(p["seq"] != row["seq"] for p in self.pending):
                    raise ValueError("Cross-frame track data")
                pts = {p["seed"]: p for p in self.pending}
                if len(pts) != len(self.pending) or len(pts) != row["tracks"]:
                    raise ValueError("Missing or duplicate trajectory")
                if not (0 <= row["active"] <= row["water"] <= AREA and row["water"]+row["other"] <= AREA
                        and 0 <= row["peak"] <= 1 and 0 <= row["silt"] <= row["active"]):
                    raise ValueError("Impossible habitat occupancy or concentration")
                if (row["mode"] == 0 or row["other"] == AREA) and (row["tracks"] or row["active"] or row["silt"]):
                    raise ValueError("Water dynamics survived disable or complete medium swap")
                row["points"] = pts
                self.frames.append(row)
                self.pending = []

    def poll(self, log):
        # Do not parse the last incomplete log line, including a partial UTF-8 character.
        with log.open("rb") as f:
            f.seek(self.offset)
            data = f.read()
        end = data.rfind(b"\n") + 1
        if end:
            self.parse(data[:end].decode("utf8", errors="replace"))
            self.offset += end


def petals(frame):
    return {key: p for key, p in frame["points"].items() if p["kind"] == 2}


def continuous(first, second, cross=False):
    for seed, a in petals(first).items():
        b = petals(second).get(seed)
        if b is None:
            continue
        dt = b["age"] - a["age"]
        if not (0 < dt < 2.0 and math.hypot(b["x"]-a["x"], b["z"]-a["z"]) < 5.7*dt+.002):
            continue
        if cross:
            # The chunk changes at x=0. Each side must be on its own valid history.
            if not (a["x"] < 0 <= b["x"] and min(a["z"], b["z"]) >= 0 and
                    a["history"] == first["west"] and b["history"] == second["east"] and
                    a["read"] and b["read"] and a["flowx"] > .02 and b["flowx"] > .02 and
                    a["vx"] > .01 and b["vx"] > .01):
                continue
        elif a["token"] != b["token"] or a["history"] != b["history"]:
            continue
        yield a, b


def transition(frames, predicate, cross=False):
    for a, b in zip(frames, frames[1:]):
        if predicate(a, b):
            for p, q in continuous(a, b, cross):
                yield dict(first=a["seq"], last=b["seq"], start=p, end=q)


def windy(row):
    return math.hypot(row["wx"], row["wz"])


def valid_pool(f):
    return (f["mode"] == 2 and f["water"] == AREA and f["active"] == AREA and
            f["sample"] == AREA and f["moving"] == 0 and f["rainy"] > 0)


def evidence(stage, frames, baseline):
    """Only return success for observations from this command interval."""
    if len(frames) < 2:
        return None
    a, b = frames[-2:]
    pair = [a, b]
    ok = False
    trace = None
    if stage == "Pool":
        ok = all(valid_pool(f) and f["canopy"] and f["rain"] < .01 and f["silt"] == 0
                 and len(petals(f)) >= 5 for f in pair)
    elif stage == "Wade":
        ok = valid_pool(b) and b["kicks"] > baseline["kicks"] and b["peak"] > .01 and bool(petals(b))
    elif stage == "Honey":
        if not baseline["silt"] or not petals(baseline):
            raise ValueError("No live suspension and petal history immediately before the medium swap")
        ok = all(f["other"] == AREA and f["water"] == f["active"] == f["tracks"] == 0
                 and not f["silt"] and f["rev"] > baseline["rev"]
                 and all(f[k] != baseline[k] for k in ("west", "east")) for f in pair)
    elif stage == "Restore":
        for f in frames:
            if valid_pool(f) and not f["canopy"] and (f["silt"] > 0 or f["tracks"]):
                raise ValueError("The first verified water domain retained old suspension or fragments")
        ok = all(valid_pool(f) and f["canopy"] == f["tracks"] == f["silt"] == 0
                 and f["rev"] > baseline["rev"] and all(f[k] != baseline[k] for k in ("west", "east"))
                 for f in pair)
    elif stage in ("Recover", "Boat", "Gone"):
        ok = all(valid_pool(f) and f["silt"] == 0 and len(petals(f)) >= 9 for f in pair)
        if stage == "Gone":
            ok &= a["hull"] == b["hull"]
    elif stage == "Pass":
        for tr in transition([baseline] + frames, lambda x, y: y["push"] > x["push"] and y["hull"] > x["hull"]):
            p, q = tr["start"], tr["end"]
            if q["pushes"] > p["pushes"] and abs(p["z"]-1.5) < 1.3 and abs(q["z"]-p["z"]) > .0005 and abs(q["z"]-1.5) > abs(p["z"]-1.5):
                trace = tr
                break
        ok = (b["hull"]-baseline["hull"] >= 3 and b["push"] > baseline["push"] and trace is not None
              and b["hullmin"] < -2 and b["hullmax"] > 2 and all(f["silt"] == 0 for f in frames))
    elif stage in ("Across", "Back"):
        target = 5.5 if stage == "Across" else -.5
        trace = next(transition([baseline]+frames, lambda x, y: x["origin"] != y["origin"]), None)
        ok = trace is not None and all(valid_pool(f) and abs(f["eye"]-target) < .03 for f in pair)
    elif stage in ("Rain", "Clear"):
        rain = stage == "Rain"
        trace = next(transition([baseline]+frames, lambda x, y:
                                x["rain"] <= .5 < y["rain"] if rain else x["rain"] >= .5 > y["rain"]), None)
        ok = trace is not None and all(valid_pool(f) and f["silt"] == 0 and
            ((f["rain"] > .9 and windy(f) > .43) if rain else (f["rain"] < .01 and windy(f) < .35))
            for f in pair)
    elif stage == "Stream":
        def flowing(f):
            return (f["active"] == f["sample"] == f["water"] == AREA//2 and
                    f["westvx"] > .03 and f["eastvx"] > .03 and f["moving"] >= 4 and f["silt"] == 0)
        trace = next(transition(frames, lambda x, y: flowing(x) and flowing(y), True), None)
        ok = trace is not None and all(map(flowing, pair))
    elif stage == "Off":
        ok = all(f["mode"] == 0 and f["water"] == AREA//2 and f["active"] == 0 for f in pair)
    else:
        raise ValueError(stage)
    if ok:
        return dict(sample={k: v for k, v in b.items() if k != "points"}, trace=trace)
    return None


def run():
    from run_fluid_ripple_live import Trial, arguments, publish, request_capture, wait_image

    class MotionTrial(Trial):
        def exercise(self):
            audit = Audit()
            log = self.out / "ue.log"
            results = {}
            summary = self.out / "habitat-motion.json"
            mode = self.out / "habitat-mode.txt"
            publish(mode, "motion")

            def capture(name):
                label = "motion-" + name
                request_capture(self.out, label)
                return wait_image(self.out / (label + ".png"))

            def phase(name):
                audit.poll(log)
                start = len(audit.frames)
                baseline = audit.frames[-1] if start else None
                if name == "Off":
                    publish(mode, "motion-off")
                elif name == "Pass":
                    for step in ("Launch", "Mid", "Coast"):
                        self.scene("habitatMotion" + step)
                        audit.poll(log)
                        if step == "Mid":
                            results["boat_mid_sha256"] = capture("Mid")
                else:
                    self.scene("habitatMotion" + name)

                def verified():
                    audit.poll(log)
                    match = evidence(name, audit.frames[start:], baseline)
                    if match:
                        results[name] = match
                        return True
                    return False

                self.wait("motion-" + name, verified, 60 if name in ("Stream", "Rain", "Clear") else 28)
                results[name]["sha256"] = capture(name)
                # The entry disturbance is short-lived. Do not wait for another scene before recording it.
                summary.write_text(json.dumps(results, indent=2), encoding="utf8")
                print(name, results[name], flush=True)

            try:
                for name in STAGES:
                    phase(name)
                    if name == "Boat":
                        phase("Pass")
                phase("Off")
                audit.poll(log)
                old, fresh = (results[key]["sample"] for key in ("Wade", "Restore"))
                if any(old[k] == fresh[k] for k in ("west", "east")):
                    raise RuntimeError("Original water history reused after honey")
                results["contract"] = dict(driver_sha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                                           frames=len(audit.frames), complete=True)
                summary.write_text(json.dumps(results, indent=2), encoding="utf8")
            finally:
                (self.out / "habitat-motion-frames.json").write_text(
                    json.dumps(audit.frames, separators=(",", ":")), encoding="utf8")

    args = arguments()
    if args.mc_only or args.natural:
        raise ValueError("The motion suite requires the dedicated Unreal + Create replay")
    args.extra_probe = "FluidHabitatScenes"
    args.habitat_audit = True
    args.flow_map = True
    MotionTrial(args).run()


def self_test():
    root = Path(__file__).resolve().parents[1]
    probe = (root / "Source/MinecraftUEViewer/Private/BridgeFluidHabitatProbe.h").read_text(encoding="utf8")
    scenes = (root / "Tests/FluidHabitatScenes.java").read_text(encoding="utf8")
    for label, fields in (("HabitatMotion", FIELDS), ("HabitatMotionPoint", POINT)):
        match = re.search(label + r' ([^"]+)', probe)
        if not match or re.findall(r"(\w+)=%", match[1]) != fields:
            raise ValueError(f"Wrong C++ audit format for {label}")
    for name in STAGES + ["Launch", "Mid", "Coast"]:
        if f'"habitatMotion{name}"' not in scenes:
            raise ValueError(f"Missing scene {name}")

    def make(seq, **updates):
        f = dict.fromkeys(FIELDS, 0)
        f.update(seq=seq, mode=2, scene=8, rev=44, time=.4*seq, eye=-.5, origin=-24,
                 west=8, east=9, water=AREA, active=AREA, canopy=50, rainy=62, sample=AREA, wx=.15, tracks=10)
        f.update(updates)
        f["points"] = {}
        for seed in range(1, f["tracks"]+1):
            p = dict.fromkeys(POINT, 0)
            p.update(seq=seq, seed=seed, kind=2, group=1, token=10, history=f["west"],
                     x=-.08, z=1.6, age=seq*.4, read=1)
            f["points"][seed] = p
        return f

    def encoded(row):
        def line(label, data):
            return label + " " + " ".join(f"{k}={v}" for k, v in data.items() if k != "points")
        return "\n".join([line("HabitatMotionPoint", p) for p in row["points"].values()] +
                         [line("HabitatMotion", row)])

    base = make(1)
    a, b = make(2), make(3)
    raw = encoded(a) + "\n" + encoded(b)
    audit = Audit()
    audit.parse(raw)
    if audit.frames != [a, b]:
        raise ValueError("Audit roundtrip")
    rejects = (raw.replace("group=1", "group=2"), raw.replace("mode=2", "mode=0"),
               raw.replace("tracks=10", "tracks=9"), raw.replace("water=112", "water=0"),
               raw.replace("token=10", "token=0"), raw.replace("seq=3", "seq=4"),
               raw.replace("rev=44", "rev=42", 1).replace("rev=44", "rev=41"))
    for malformed in rejects:
        try:
            Audit().parse(malformed)
        except ValueError:
            continue
        raise ValueError("Accepted invalid motion record")
    passed = set()

    def test(name, first, second, bad, before=base):
        if evidence(name, [first, second], before) is None or evidence(name, [first, bad], before) is not None:
            raise ValueError(f"Motion positive/negative fixture failed at {name}")
        passed.add(name)

    for name in ("Pool", "Recover", "Boat", "Gone"):
        test(name, a, b, make(3, silt=.1))
    test("Wade", a, make(3, peak=.2, kicks=2), make(3, peak=.2))
    honey = dict(rev=45, west=10, east=11, active=0, water=0, sample=0, other=AREA, tracks=0)
    test("Honey", make(2, **honey), make(3, **honey), make(3, **dict(honey, west=8)), make(1, silt=.4))
    fresh = dict(rev=46, west=12, east=13, canopy=0, tracks=0)
    test("Restore", make(4, **fresh), make(5, **fresh), make(5, **dict(fresh, west=10)), make(3, **honey))
    dirty = [make(4, **fresh, silt=.01), make(5, **fresh), make(6, **fresh)]
    try:
        evidence("Restore", dirty, make(3, **honey))
    except ValueError:
        pass
    else:
        raise ValueError("Transient restore leak ignored")
    def push(good):
        f = make(3, hull=8, push=7, hullmin=-6, hullmax=4)
        f["points"][1].update(z=1.73, pushes=int(good))
        return f
    test("Pass", a, push(True), push(False))
    across = dict(eye=5.5, origin=-16)
    test("Across", make(2, **across), make(3, **across), b)
    test("Back", a, b, make(3, **across), make(1, **across))
    wet = dict(rain=.98, wx=.69)
    test("Rain", make(2, **wet), make(3, **wet), make(3, rain=.99, wx=.19))
    test("Clear", a, b, make(3, wx=.61), make(1, **wet))
    stream = dict(active=56, water=56, sample=56, moving=14, westvx=.3, eastvx=.28)
    def flowing(seq, valid=True):
        f = make(seq, **stream)
        p = f["points"][1]
        p.update(vx=.2, flowx=.26)
        if seq == 3:
            p.update(x=.02, history=9, token=11, read=int(valid))
        return f
    test("Stream", flowing(2), flowing(3), flowing(3, False))
    off = dict(mode=0, water=56, sample=0, active=0, tracks=0)
    test("Off", make(2, **off), make(3, **off), b)
    if passed != set(STAGES + ["Off", "Pass"]):
        raise ValueError("Some motion stages lack tests")
    print(f"motion self-test: {len(passed)} stage pairs; {len(rejects)} bad logs rejected; no game")


if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        self_test()
    else:
        run()
