"""F4.6E visual correctness replay. Requires the isolated Fabric 1.20.1 fixture.

Uses run_fluid_ripple_live.py's --output, --port, --jar and path options.
Screenshots, forced log flushes and passive P3 readbacks invalidate frame timings.
"""
import json
import math
import re
import sys

from run_fluid_ripple_live import (
    LEAK_MAX, SIGNAL_MIN, Trial, arguments, publish, request_capture, wait_image,
)

ROW = re.compile(r"ImpactAudit stage=([A-Za-z0-9]+) (.*)")
KEY = re.compile(r"([a-z]+)=([^\s]+)")
POINT = "3.5 151.875 0.5"


def parse_row(line):
    match = ROW.search(line)
    if not match:
        return None
    values = {k: float(v) for k, v in KEY.findall(match[2])}
    if not values or not all(math.isfinite(v) for v in values.values()):
        raise ValueError(f"Bad impact trace: {line}")
    return match[1], values


def metrics(rows):
    if len(rows) < 4 or rows[-1]["t"] <= rows[0]["t"]:
        raise ValueError("No advancing impact audit window")
    sums = ("entries", "wakes", "wrong", "accepted", "body", "player", "item", "wake",
            "hits", "merged", "returns")
    peaks = ("speed", "sheets", "crown", "drops", "pixels", "bubbles", "deepest", "wet",
             "active", "components", "vertices", "queries", "shot")
    return dict(frames=len(rows), start=rows[0]["t"], end=rows[-1]["t"],
                muted=all(r["muted"] == 1 for r in rows),
                **{k: sum(r[k] for r in rows) for k in sums},
                **{k: max(r[k] for r in rows) for k in peaks})


def check_case(name, rows, sample):
    m = metrics(rows)
    if m["wrong"] or m["returns"] > m["hits"] or any(r["returns"] > 8 for r in rows):
        raise ValueError("Wrong water domain or invalid return count")
    if any(bool(r["muted"]) != (name == "disabled") for r in rows):
        raise ValueError("Unexpected visual-consumer mode")
    if sample is None and name != "wade":
        raise ValueError("Missing GPU control")
    if sample is not None:
        peak = sample["peak"]
        if (sample["group"], sample["layer"]) != (1, 0) or not math.isfinite(peak) or peak < 0:
            raise ValueError("Passive P3 probe did not observe the intended surface")
        if name == "ceiling":
            if peak > LEAK_MAX or m["entries"] or m["accepted"] or m["vertices"] or m["returns"]:
                raise ValueError("Blocked item reached the water response")
            return
        if not sample["active"] or peak <= SIGNAL_MIN:
            raise ValueError("Missing primary P3 response")
    if name == "disabled":
        if m["entries"] != 1 or m["speed"] <= 3 or not m["shot"]:
            raise ValueError("Missing positive entry control while visual consumers were off")
        if any(m[k] for k in ("accepted", "active", "components", "vertices", "returns", "queries")):
            raise ValueError("Disabled consumers still did work")
        return
    if name == "wade":
        if not (m["wakes"] and m["wake"] and m["vertices"] and m["shot"]):
            raise ValueError("Missing player wading feedback")
        return
    if name == "item":
        if not (m["item"] and m["pixels"] and m["shot"]):
            raise ValueError("No visible item spray")
        return
    source = "player" if name == "player" else "body"
    if not (m[source] == 1 and m["speed"] > 3 and m["vertices"] and m["bubbles"]):
        raise ValueError(f"No single {source} entry followed by entrained bubbles")
    if name == "player":
        if not (m["wet"] and m["shot"]):
            raise ValueError("No first-person submerged frame after the jump")
        return
    if not (m["entries"] == 1 and m["crown"] > .08 and m["drops"] > 0 and
            m["returns"] > 0 and m["shot"]):
        raise ValueError("Incomplete five-block entry, crown, ballistic drops or returns")
    if next(i for i, r in enumerate(rows) if r["returns"]) <= next(i for i, r in enumerate(rows) if r["drops"]):
        raise ValueError("Return preceded the visible ballistic flight")
    if name == "under" and not any(r["wet"] and r["deepest"] > .15 for r in rows):
        raise ValueError("Underwater lens never saw submerged bubble geometry")


class Impacts(Trial):
    def arm(self, label, mode):
        self.label = label
        self.rows = []
        self.log = self.out / "ue.log"
        self.cursor = self.log.stat().st_size
        path = self.out / "impact-request.txt"
        publish(path, f"{label} {mode}\n")
        self.wait("impact audit, linked topology and generated material",
                  lambda: not path.exists() and self.poll(), 45)

    def poll(self):
        # Leave a trailing partial line for the next poll.
        with self.log.open("rb") as stream:
            stream.seek(self.cursor)
            data = stream.read()
        end = data.rfind(b"\n") + 1
        self.cursor += end
        for line in data[:end].decode("utf-8", errors="replace").splitlines():
            record = parse_row(line)
            if record and record[0] == self.label:
                self.rows.append(record[1])
        return bool(self.rows)

    def begin_probe(self, label, count):
        # Zero strength means passive GPU readback, never a synthetic impulse.
        request = self.out / "wave-request.txt"
        publish(request, f"{label} {POINT} 0 {count}\ncenter {POINT}\n")
        self.wait("passive P3 reader armed", lambda: not request.exists())

    def finish_probe(self, label, count):
        path = self.out / f"{label}.json"
        self.wait("P3 readback", path.exists, 90)
        result = json.loads(path.read_text(encoding="utf-8-sig"))
        if result["frames"] != count or result["fft"] or not result["samples"].get("center"):
            raise ValueError(f"Invalid passive readback {path}")
        return dict(result["samples"]["center"], active=result["active"])

    def quiet(self, label):
        self.settle(6.7)
        for i in range(16):
            name = f"quiet{label}{i}"
            self.begin_probe(name, 3)
            p = self.finish_probe(name, 3)
            if (p["group"], p["layer"]) == (1, 0) and 0 <= p["peak"] <= LEAK_MAX:
                return
            self.settle(.55)
        raise ValueError(f"No valid quiet water before {label}")

    def snapshot(self, name):
        request_capture(self.out, name)
        self.shots[name] = wait_image(self.out / f"{name}.png")

    def play(self, name, stage, mode, *, passive=True):
        self.quiet(name)
        self.arm(name, mode)
        if passive:
            self.begin_probe(f"p3{name}", 96)
        if name == "wade":
            for i in range(1, 9):
                self.scene(f"impactStride{i}")
        else:
            self.scene(stage)
        sample = self.finish_probe(f"p3{name}", 96) if passive else None
        self.wait("complete motion window", lambda: self.poll() and self.rows[-1]["t"] - self.rows[0]["t"] >= 3.6, 60)
        self.poll()
        self.results[name] = dict(metrics=metrics(self.rows), passive=sample)
        with (self.out / "impact-frames.jsonl").open("a", encoding="utf-8") as log:
            for row in self.rows:
                log.write(json.dumps(dict(stage=name, **row)) + "\n")
        try:
            check_case(name, self.rows, sample)
            if any(r["shot"] for r in self.rows):
                self.shots[name] = wait_image(self.out / f"{name}.png")
            if name == "ceiling":
                self.snapshot(name)
            print(f"{name} verified {self.results[name]}", flush=True)
        except (ValueError, TimeoutError) as exc:
            self.failures[name] = str(exc)
            print(f"{name} failed: {exc}; {self.results[name]}", flush=True)
        self.save()
        if name not in ("wade", "player"):
            # Use unique labels because the Java probe leaves .done evidence.
            self.scene(f"impactClean{name}")

    def save(self):
        report = dict(cases=self.results, failures=self.failures, screenshots=self.shots,
                      primary_min_m=SIGNAL_MIN, blocked_max_m=LEAK_MAX)
        if "disabled" in self.results:
            on = self.results["side"]["passive"]["peak"]
            off = self.results["disabled"]["passive"]["peak"]
            # Separate physical entries can differ in sampling time and impact speed.
            # Expose the observed difference without asserting numerical equality.
            report["side_minus_muted_peak_m"] = on - off
        (self.out / "impact-summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")


    def exercise(self):
        self.shots, self.results, self.failures = {}, {}, {}
        self.wait("client shared bridge", lambda: "both shared mappings ready" in
                  (self.out / "mc.log").read_text(encoding="utf-8", errors="replace"))
        self.scene("impactSet")
        self.settle(4.)
        self.arm("base", "full")
        self.snapshot("base")
        self.play("side", "impactBody", "crest")
        self.play("disabled", "impactBodyOff", "mute")
        self.scene("impactOverhead")
        self.play("top", "impactBodyTop", "crest")
        self.scene("impactUnder")
        self.play("under", "impactBodyWet", "bubble")
        self.scene("impactSide")
        self.play("item", "impactItem", "spray")
        self.scene("impactCap")
        self.play("ceiling", "impactBlockedItem", "full")
        self.scene("impactOpen")
        self.play("player", "impactPlayer", "player")
        self.scene("impactWade")
        self.play("wade", None, "wake", passive=False)
        self.scene("impactEnd")
        self.quiet("recovered")
        self.arm("recovered", "full")
        self.settle(.5)
        self.poll()
        if len(self.rows) < 2 or any(r["active"] or r["vertices"] or r["components"] for r in self.rows):
            self.failures["recovered"] = "Components or particle history survived the quiet interval"
        self.snapshot("recovered")
        log = self.log.read_text(encoding="utf-8", errors="replace")
        if any(s in log for s in ("Rejected invalid Minecraft", "Fatal error:", "Failed to compile Material",
                                  "mc.Fluid.Impacts unavailable", "Ensure condition failed:")):
            self.failures["renderer"] = "Renderer diagnostics indicate errors; inspect ue.log"
        self.save()
        if self.failures:
            raise ValueError(f"Water interaction gates failed: {self.failures}")
        (self.out / "verified.json").write_bytes((self.out / "impact-summary.json").read_bytes())


if __name__ == "__main__":
    args = arguments()
    if args.mc_only or args.with_fft:
        sys.exit("Impact checks require UE, P3 and the FFT-off baseline.")
    args.extra_probe = "FluidImpactScenes"
    args.impacts_audit = args.natural = True
    Impacts(args).run()
