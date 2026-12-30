"""R07/R10 correctness replay. Never use the readbacks or forced log flushes for timing."""
from __future__ import annotations

import json
import re
import sys


RECORD = re.compile(r"FluidLease(GT|RT|Energy|Release) (.*)")
MAX_BYTES = 84 << 20


def events(text):
    for line in text.splitlines():
        match = RECORD.search(line)
        if match:
            row = {"kind": match[1]}
            for field in match[2].split():
                name, value = field.split("=", 1)
                row[name] = value if name == "state" else int(value)
            yield row


def check(rows):
    for row in rows:
        if row["kind"] == "GT":
            if row["state"] == "denied" or not 0 <= row["history"] <= row["working"] <= MAX_BYTES:
                raise ValueError(f"unexpected denial or budget violation: {row}")
            if row["state"] == "free" and row["history"]:
                raise ValueError(f"history retained: {row}")
        if row["kind"] == "Release" and row["owned"]:
            raise ValueError(f"render target retained: {row}")
        if row["kind"] == "Energy" and row["flags"] & 8:
            raise ValueError(f"readback failed or nonfinite state: {row}")


def drained(rows):
    check(rows)
    tail = next((r for r in rows if r.get("state") == "drain"), None)
    if not tail:
        return False
    samples = [r for r in rows if r["kind"] == "Energy" and r["epoch"] == tail["epoch"]]
    if (len(samples) < 3 or any(r["flags"] for r in samples[-3:]) or
            [r["consecutive"] for r in samples[-3:]] != [1, 2, 3]):
        return False
    sleep = next((i for i, r in enumerate(rows) if r.get("state") == "sleep" and r["epoch"] > tail["epoch"]), None)
    if sleep is None:
        return False
    # RT may finish an earlier ticket after the GT already reached sleep.
    if any(r["kind"] == "RT" and r["epoch"] >= rows[sleep]["epoch"] for r in rows[sleep:]):
        raise ValueError("ripple dispatch during quiet interval")
    return released(rows[sleep:])


def released(rows):
    check(rows)
    free = {r["epoch"] for r in rows if r.get("state") == "free"}
    return any(r["kind"] == "Release" and r["epoch"] in free for r in rows)


def require_wake(rows):
    check(rows)
    live = next((r for r in rows if r.get("state") == "live" and r["pulse"] and r["reset"]), None)
    if live is None or not any(r["kind"] == "RT" and r["epoch"] == live["epoch"] for r in rows):
        raise ValueError("missing first-pulse dispatch")


def require_growth(rows):
    check(rows)
    grows = [r for r in rows if r.get("grow")]
    if len(grows) != 1 or grows[0]["reset"] or grows[0]["layers"] != 2:
        raise ValueError(f"expected a single history-preserving expansion, got {grows}")
    stamp = grows[0]["epoch"]
    if any(r.get("reset") or r["kind"] == "Release" for r in rows if r["epoch"] >= stamp):
        raise ValueError("unexpected reset or eviction during the active crossing")
    if not any(r["kind"] == "RT" and r["epoch"] >= stamp and r["layers"] == 2 for r in rows):
        raise ValueError("no two-page render dispatch")


def run():
    import run_fluid_ripple_live as live

    class Replay(live.Trial):
        def mark(self):
            return (self.out / "ue.log").stat().st_size

        def rows(self, mark):
            with (self.out / "ue.log").open("rb") as f:
                f.seek(mark)
                raw = f.read()
            return list(events(raw[:raw.rfind(b"\n")+1].decode(errors="replace")))

        def record(self, stage, mark):
            rows = self.rows(mark)
            check(rows)
            (self.out / f"lease-{stage}.json").write_text(json.dumps(rows, indent=2))
            return rows

        def exercise(self):
            self.wait("shared mappings", lambda: "both shared mappings ready" in
                      (self.out / "mc.log").read_text(errors="replace"))
            self.settle(4)
            self.ready("Start", quiet=True)
            start = self.mark()
            pulse = self.probe("first", "main", strength=4, frames=1)
            live.check_wave(pulse, False, ["main"], ["right", "upper", "honey"])
            require_wake(self.record("first", start))
            self.wait("three quiet reductions, sleep and RT release", lambda: drained(self.rows(start)), 90)
            self.settle(1)
            if not drained(self.record("tail", start)):
                raise ValueError("missing release")
            # A real falling item arrives with no explicit probe reset.
            natural = self.mark()
            self.natural_entry()
            require_wake(self.record("item", natural))
            self.pulse("beforeCut", "main", "near")
            cut = self.mark()
            self.scene("away")
            self.wait("teleport releases P3", lambda: released(self.rows(cut)))
            self.record("cut", cut)
            self.scene("back")
            self.ready("Back", quiet=True)
            self.pulse("beforeReload", "main", "near")
            rebuild = self.mark()
            self.scene("reload")
            self.wait("world refresh invalidates history", lambda:
                      any(r["kind"] == "Release" for r in self.rows(rebuild)))
            self.ready("Reload", quiet=True)
            self.record("reload", rebuild)

            # The first active window only covers the right pond. Camera movement
            # brings the stacked pond inside the halo; don't repeatedly reallocate.
            self.scene("drain")
            self.scene("walk")
            self.scene("out1")
            self.settle(2)
            live.POINTS["focus"] = (6.5, 151.875, 0.5)
            # Only half a block of the stacked area lies inside the 48 m domain
            # at x=23.5. The ordinary upper sample at -1.5 is out of bounds.
            live.POINTS["upperEdge"] = (-.25, 161.875, .5)
            live.POINTS["lowerEdge"] = (-.25, 151.875, .5)
            sweep = self.mark()
            first = self.probe("single", "focus", strength=4, frames=2)
            if first["layers"] != 1 or first["samples"]["focus"]["peak"] <= live.SIGNAL_MIN:
                raise ValueError("single-page setup or first pulse failed")
            self.scene("in1")
            self.wait("active layer expansion", lambda: any(r.get("grow") for r in self.rows(sweep)))
            after = self.probe("migrated", "focus", frames=8)
            if (after["layers"] != 2 or after["samples"]["focus"]["peak"] <= live.SIGNAL_MIN or
                    any((after["samples"][name]["group"], after["samples"][name]["layer"]) != (1, layer)
                        or after["samples"][name]["peak"] > live.LEAK_MAX
                        for layer, name in enumerate(("upperEdge", "lowerEdge")))):
                raise ValueError("lost active wave or ghost transfer during expansion")
            for stage in ("out2", "in2", "out3", "in3"):
                self.scene(stage)
            require_growth(self.record("sweep", sweep))
            if self.args.transport:
                flow = self.mark()
                self.scene("channel")
                self.wait("continuous advection", lambda: any(r.get("continuous") and r["flow"] and
                          r["age"] for r in self.rows(flow)))
                self.settle(7)
                rows = self.record("transport", flow)
                if not any(r["kind"] == "RT" and r["layers"] >= 1 for r in rows):
                    raise ValueError("no active transport dispatch")
                if not self.probe("continuous", "focus", frames=2)["active"]:
                    raise ValueError("flow activity expired with the old timeout")
            check(self.record("full", 0))
            log = (self.out / "ue.log").read_text(errors="replace")
            if any(error in log for error in ("Fatal error:", "Failed to compile Material",
                                              "Rejected invalid Minecraft", "Ensure condition failed:")):
                raise RuntimeError("viewer errors")
            (self.out / "lease-verified.json").write_text(json.dumps({
                "first": pulse, "after": after, "transport": self.args.transport}, indent=2))

    mode = "--lease-transport" in sys.argv
    if mode:
        sys.argv.remove("--lease-transport")
    args = live.arguments()
    if args.mc_only or args.with_fft:
        raise ValueError("requires an isolated D3D12 viewer without FFT")
    args.lease_audit = args.natural = True
    args.transport = args.flow_map = mode
    Replay(args).run()


if __name__ == "__main__":
    run()
