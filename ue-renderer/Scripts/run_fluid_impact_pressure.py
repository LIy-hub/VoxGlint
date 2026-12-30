"""F4.6E / R10 live correctness checks. Requires the integrated 1.20.1 runner.
Screenshots, audit logging and passive readback make these runs unsuitable for timing.
"""
import json
import math
import sys

import run_fluid_ripple_live as live
from run_fluid_impacts import Impacts, LEAK_MAX, SIGNAL_MIN

CENTER = "3.5 151.875 0.5"
UPPER = "3.5 161.875 0.5"
FRAME = "t rain hx hz".split()
COUNTS = ("direct players playerlost player bodies body bodylost hulls hull items item rains rainmade rainlost "
          "falls fallmade limited evicted clipped topreturns lowreturns crossed hits returns vertices components "
          "active drops bubbles sheets pixels shot wet playermesh hullmesh itemmesh fallmesh rainmesh").split()


def require(condition, message):
    if not condition:
        raise ValueError(message)


def total(rows, key):
    return sum(r[key] for r in rows)


def check_waves(name, snapshot):
    require(snapshot["frames"] == 96 and snapshot["active"] and not snapshot["fft"] and snapshot["layers"] == 2,
            "incomplete dual-layer readback")
    for bed, layer in (("low", 1), ("high", 0)):
        sample = snapshot["samples"][bed]
        require((sample["group"], sample["layer"]) == (1, layer), f"wrong {bed} sample")
        peak = sample["peak"]
        require(math.isfinite(peak) and peak >= 0, "invalid wave height")
        require(peak > SIGNAL_MIN if name == bed else peak <= LEAK_MAX, f"missing signal or leak at {bed}")


def check(name, rows, snapshot=None):
    require(len(rows) >= 4, "missing frames")
    for row in rows:
        for k in FRAME + COUNTS + ["top", "lower"]:
            require(k in row and math.isfinite(row[k]), f"invalid {k}")
        require(all(row[k] >= 0 and int(row[k]) == row[k] for k in COUNTS), "invalid counter")
        require(row["crossed"] == 0 and row["topreturns"] + row["lowreturns"] == row["returns"] <= 8,
                "wrong secondary destination or recursion")
    require(all(a["t"] <= b["t"] for a, b in zip(rows, rows[1:])) and rows[-1]["t"] > rows[0]["t"],
            "clock did not advance")
    if name in ("east", "turn"):
        axis, other = ("hx", "hz") if name == "east" else ("hz", "hx")
        require(any(r[axis] > .65 and abs(r[other]) < r[axis] and r["hulls"] for r in rows),
                "boat failed to move in requested direction")
        require(total(rows, "hull") > 0 and total(rows, "hullmesh") > 0, "no rendered hull response")
    elif name == "item":
        require(total(rows, "items") == total(rows, "item") == 1 and total(rows, "pixels") > 0 and total(rows, "itemmesh") > 0,
                "missing small-object response")
        require(not total(rows, "players") and not total(rows, "bodies"), "item misclassified")
    elif name in ("low", "high"):
        require(all((r["top"], r["lower"]) == (1, 1) for r in rows), "stack was not stable")
        require(total(rows, "body") == 1 and total(rows, "returns") > 0 and total(rows, "drops") > 0,
                "missing primary or secondary")
        require(total(rows, "topreturns" if name == "low" else "lowreturns") == 0, "wrong return layer")
        require(total(rows, "returns") <= total(rows, "hits"), "more returns than impacts")
        check_waves(name, snapshot)
    elif name == "switch":
        start = next((i for i, r in enumerate(rows) if r["drops"]), None)
        require(start is not None and total(rows, "body") == 1, "no controlled airborne drops")
        changed = next((i for i in range(start + 1, len(rows)) if rows[i]["lower"] != 1), None)
        require(changed is not None and rows[changed - 1]["drops"] and
                rows[changed]["t"] - rows[changed - 1]["t"] <= .2, "switch missed visible flight")
        require(all((r["top"], r["lower"]) == (1, 1) for r in rows[:changed]), "unstable launch surface")
        tail = rows[changed:]
        require(any(r["top"] == 1 and r["lower"] > 1 for r in tail), "honey never committed")
        require(rows[-1]["t"] - tail[0]["t"] >= 2.5 and (rows[-1]["top"], rows[-1]["lower"]) == (1, 1),
                "no restored water or observation interval")
        require(not any(r["returns"] or r["active"] or r["vertices"] for r in tail), "stale response after swap")
    elif name == "storm":
        require(total(rows, "direct") == total(rows, "players") == total(rows, "player") == 1,
                "missing, duplicated or suppressed player")
        require(not total(rows, "playerlost"), "primary displaced by pressure")
        hit, = [r for r in rows if r["direct"]]
        require(hit["player"] == 1, "player not accepted on the entry tick")
        near = [r for r in rows if abs(r["t"] - hit["t"]) <= .35]
        require(total(near, "bodies") >= 16 and total(near, "body") > 0, "insufficient simultaneous bodies")
        require(sum(r["rain"] >= .9 and r["rains"] and r["falls"] > 0 for r in near) >= 2,
                "no dense rain and waterfall overlap")
        require(total(near, "limited") + total(near, "evicted") > 0 and
                total(near, "rainlost") + total(near, "bodylost") > 0, "budget never contested")
        require(all(total(rows, k) > 0 for k in ("rainmade", "fallmade", "rainmesh", "fallmesh")),
                "missing background response")
        require(any(r["shot"] and r["wet"] and r["playermesh"] for r in rows) and any(r["vertices"] for r in near),
                "missing player frame or geometry")
    elif name in ("stop", "clear"):
        tail = [r for r in rows if r["t"] >= rows[-1]["t"] - .6]
        require(len(tail) >= 3 and tail[-1]["t"] - tail[0]["t"] >= .35, "quiet interval too short")
        require(not any(r["hulls"] or r["components"] or r["active"] or r["vertices"] or r["returns"]
                        or r["falls"] or r["rains"] for r in tail), "response survived stop")
    else:
        raise ValueError(name)
    return dict(frames=len(rows), start=rows[0]["t"], end=rows[-1]["t"],
                sums={k: total(rows, k) for k in COUNTS if k not in ("active", "wet", "shot", "vertices", "components")},
                max_vertices=max(r["vertices"] for r in rows), max_components=max(r["components"] for r in rows))


class Pressure(Impacts):
    def until(self, label, predicate, timeout=45):
        self.wait(label, lambda: self.poll() and predicate(self.rows), timeout)

    def observe(self, seconds):
        first = self.rows[-1]["t"]
        self.until("advancing audit", lambda rows: rows[-1]["t"] >= first + seconds, 90)

    def read_stack(self, name):
        label = f"layers{name}"
        source = CENTER if name == "low" else UPPER
        req = self.out / "wave-request.txt"
        live.publish(req, f"{label} {source} 0 96\nlow {CENTER}\nhigh {UPPER}\n")
        self.wait("passive two-layer reader", lambda: not req.exists())
        self.scene("impactLoad" + name.title())
        self.until("visible entry", lambda rows: any(r["drops"] for r in rows))
        self.snapshot(name)
        path = self.out / (label + ".json")
        self.wait("passive P3 data", path.exists, 120)
        self.until("returned drops", lambda rows: total(rows, "returns") > 0)
        return json.loads(path.read_text(encoding="utf-8-sig"))

    def window(self, name):
        if name in ("east", "turn"):
            self.scene("impactLoad" + name.title())
            self.until("boat wake", lambda rows: total(rows, "hullmesh") > 0)
            self.snapshot(name)
        elif name == "stop":
            self.scene("impactLoadStop")
            self.observe(3.5)
            self.snapshot(name)
        elif name == "item":
            self.scene("impactLoadItem")
            self.until("item spray", lambda rows: total(rows, "pixels") > 0 and total(rows, "itemmesh") > 0)
            self.snapshot(name)
            self.observe(2.5)
        elif name in ("low", "high"):
            return self.read_stack(name)
        elif name == "switch":
            self.scene("impactLoadSwitch")
            self.until("airborne before swap", lambda rows: rows[-1]["drops"] > 0)
            self.scene("impactLoadAmber")
            self.until("committed honey", lambda rows: rows[-1]["top"] == 1 and rows[-1]["lower"] > 1)
            self.snapshot("amber")
            self.scene("impactLoadBack")
            self.until("restored water", lambda rows: rows[-1]["top"] == rows[-1]["lower"] == 1)
            self.observe(2.6)
        elif name == "storm":
            self.until("rain and stitched waterfall", lambda rows: any(
                r["rain"] >= .9 and r["rains"] and r["falls"] for r in rows[-5:]), 120)
            self.observe(1.8)
            self.snapshot("stormside")
            self.scene("impactLoadCrowd")
            self.until("player entry", lambda rows: total(rows, "direct") > 0)
            self.observe(2.)
            self.shots[name] = live.wait_image(self.out / (name + ".png"))
        elif name == "clear":
            self.scene("impactLoadClear")
            self.until("clear sky", lambda rows: rows[-1]["rain"] < .6, 120)
            self.observe(4.)
            self.snapshot("clear")
        else:
            raise ValueError(name)

    def case(self, name):
        try:
            self.arm(name, "storm" if name == "storm" else "stress")
            if "crossed" not in self.rows[0]:
                raise ValueError("Renderer lacks extended F4.6E non-shipping audit")
            result = self.window(name)
            self.poll()
            self.results[name] = check(name, self.rows, result)
            print(name, self.results[name], flush=True)
        finally:
            (self.out / f"{name}.audit.json").write_text(json.dumps(self.rows, indent=2))
            (self.out / "pressure-progress.json").write_text(json.dumps(
                dict(cases=self.results, images=self.shots), indent=2))

    def exercise(self):
        self.results, self.shots = {}, {}
        self.wait("MC bridge", lambda: "both shared mappings ready" in
                  (self.out / "mc.log").read_text(encoding="utf-8", errors="replace"))
        self.scene("impactSet")
        self.settle(4.)
        self.scene("impactLoadBoat")
        for name in ("east", "turn", "stop", "item"):
            self.case(name)
        self.scene("impactLoadStack")
        self.settle(7.)
        self.case("low")
        self.scene("impactLoadBack")
        self.settle(7.)
        self.case("switch")
        self.scene("impactLoadHighView")
        self.settle(7.)
        self.case("high")
        self.scene("impactLoadRain")
        self.case("storm")
        self.case("clear")
        log = self.log.read_text(encoding="utf-8", errors="replace")
        require(not any(e in log for e in ("Rejected invalid Minecraft", "Fatal error:",
                "Failed to compile Material", "mc.Fluid.Impacts unavailable", "Ensure condition failed:")),
                "renderer diagnostics in ue.log")
        (self.out / "verified.json").write_bytes((self.out / "pressure-progress.json").read_bytes())


if __name__ == "__main__":
    options = live.arguments()
    if options.mc_only or options.with_fft:
        sys.exit("Requires the real 1.20.1 client, Create, UE, P3 and FFT off.")
    if "FluidImpactScenes" not in getattr(live, "EXTRA_PROBES", {}):
        sys.exit("Integrate the shared F46QA driver patch before running this suite.")
    options.extra_probe = "FluidImpactScenes"
    options.impacts_audit = options.natural = True
    Pressure(options).run()
