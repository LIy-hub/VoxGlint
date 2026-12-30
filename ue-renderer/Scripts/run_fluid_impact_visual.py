"""Capture and index isolated V01/V07 fixed-camera replays. Never a timing harness."""
import argparse
import hashlib
import json
import math
import re
from pathlib import Path
import sys

from PIL import Image, ImageChops, ImageStat


# Keep the full simulation in all B variants. Only filter ordered draw items.
VARIANTS = {
    "A": (15, "A · 现有预设"),
    "ALegacy": (15, "A · 旧水花开启"),
    "B": (15, "B · 完整水花"),
    "BCrown": (1, "B · 仅主水冠"),
    "BDrops": (6, "B · 立体滴与像素滴"),
    "BBody": (2, "B · 仅立体滴"),
    "BOff": (0, "B · 不绘水花"),
}
DEFAULT = "A@67,ALegacy@67,B@67,BCrown@67,BDrops@67,BOff@67,B@100,B@50"
VIEWS = {"side": "impactBody", "top": "impactBodyTop"}
SIZE = (1600, 900)
META = "ImpactSequence "
CVAR = ("scale", "particles", "aa", "dynamic", "fft", "hdr", "flow", "foam", "transport", "active", "mask")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def selection(takes, views):
    require(takes and len(set(takes)) == len(takes), "empty/duplicate take")
    require(views and len(set(views)) == len(views) and set(views) <= VIEWS.keys(), "invalid view(s)")
    for item in takes:
        name, sep, scale = item.partition("@")
        require(name in VARIANTS and sep and scale in ("100", "67", "50"), f"invalid take {item!r}")


def configure(ue, out, variant, scale):
    index = next(i for i, s in enumerate(ue) if str(s).startswith("-ExecCmds="))
    # Match the existing isolated driver's fixed 24 fps, FFT-off and no-RT controls.
    graphics = ["aaMethod=4", "exposureMode=0", "localExposure=0", "motionBlur=0",
                "frameGenMultiplier=0", "dynamicRes=0", f"renderScale={scale}"]
    commands = [f"r.ScreenPercentage {scale}", "r.DynamicRes.OperationMode 0", "r.AntiAliasingMethod 4",
                "t.MaxFPS 24", "r.VSync 0", "mc.WaterFFT 0"]
    if variant != "A":
        graphics.append("waterSurfaceParticles=1")
        commands.append("mc.Water.P3.SurfaceParticles 1")
    if variant.startswith("B"):
        commands.extend(["mc.WaterFlowMap 2", "mc.Water.FoamTransport 3", "mc.Water.Foam 1",
                         "mc.Fluid.Impacts 1"])
        commands.extend(f"mc.Fluid.Impacts.{k} 1" for k in ("Crowns", "Drops", "Bubbles", "Mist", "Returns"))
    else:
        commands.append("mc.Fluid.Impacts 0")
    ue[index] = "-ExecCmds=" + ",".join(commands)
    ue.extend(["-BridgeImpactSequence", f"-BridgeImpactMask={VARIANTS[variant][0]}"])
    (out / "minecraftue-graphics.txt").write_text("\n".join(graphics) + "\n", encoding="ascii")
    dump(out / "capture-command.json", [str(x) for x in ue])


def dump(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2, allow_nan=False), encoding="utf-8")


def parse(log, view):
    rows, done = [], []
    for line in log.splitlines():
        # Startup logs echo -BridgeImpactSequence and the module filename.
        message = re.search(r"(?<![\w-])ImpactSequence (sample|done|failed|unsupported) (.*)", line)
        if not message:
            continue
        action, tail = message.groups()
        require(action in ("sample", "done"), line)
        fields = dict(part.split("=", 1) for part in tail.split())
        label = fields.pop("view")
        require(label in VIEWS, "invalid sequence label")
        if label != view:
            continue
        if action == "done":
            done.append(int(fields["count"]))
            continue
        require(not done, "late sample")
        row = {}
        for k, value in fields.items():
            if k in ("eye", "forward", "at", "speed", "draw"):
                values = list(map(int if k == "draw" else float, value.split(",")))
                require(len(values) == (4 if k == "draw" else 3) and all(map(math.isfinite, values)), k)
                row[k] = values
            elif k in ("sim", "wall", "dt"):
                row[k] = float(value)
                require(math.isfinite(row[k]), k)
            else:
                row[k] = int(value)
        rows.append(row)
    require(0 < len(rows) <= 96 and done == [len(rows)], "missing/duplicate terminal count")
    return rows


def validate(rows, variant, scale, view, output=SIZE):
    head = rows[0]
    eye, forward = ((3.5, 153.27, 5.5), (0, -.17365, -.98481)) if view == "side" else (
        (3.5, 158.62, .5), (0, -1, 0))
    require(math.dist(head["eye"], eye) < .15 and math.dist(head["forward"], forward) < .015, "wrong view")
    mask, is_b = VARIANTS[variant][0], variant.startswith("B")
    require(head["mask"] == mask and head["active"] == int(is_b), "wrong packet mask or fallback")
    require(head["particles"] in (0, 1) and (variant == "A" or head["particles"]), "particle switch")
    if is_b:
        require((head["transport"], head["flow"], head["foam"]) == (3, 2, 1), "inactive foam path")
    require((head["aa"], head["dynamic"], head["scale"], head["fft"], head["hdr"]) ==
            (4, 0, scale, 0, 0), "wrong TSR/dynamic/FFT/HDR configuration")
    iw, ih, ow, oh = ((head["dims"] >> shift) & 65535 for shift in (0, 16, 32, 48))
    require((ow, oh) == output and all(abs(a - b * scale / 100) <= 2
            for a, b in ((iw, ow), (ih, oh))), "wrong observed dimensions")
    for i, row in enumerate(rows):
        require(row["n"] == i and row["frame"] == head["frame"] + i and row["gap"] == row["skipped"] == 0,
                f"frame missing/duplicated at {i}")
        require(row["dt"] > 0 and (not i or row["wall"] > rows[i-1]["wall"] and row["sim"] > rows[i-1]["sim"]),
                f"clock discontinuity at {i}")
        # WeatherSim clamps its advancing step to 0.1 s. A larger jump is a clock reset.
        require(not i or row["sim"] - rows[i-1]["sim"] <= .12, f"simulation time jump at {i}")
        require(all(row[k] == head[k] for k in CVAR + ("dims",)), f"settings changed at {i}")
        require(all(math.dist(head[k], row[k]) < .002 for k in ("eye", "forward")), f"moving camera at {i}")
        require(all(count >= 0 and (not count or is_b and mask & (1 << k))
                    for k, count in enumerate(row["draw"])), f"unexpected packet contents at {i}")
        require(row["entries"] in (0, 1) and row["legacy"] in (0, 1), f"invalid counts at {i}")
    require(sum(r["entries"] for r in rows) == 1, "need exactly one physical entry")
    hit = next(r for r in rows if r["entries"])
    require(math.dist(hit["at"], (3.5, 151.875, .5)) < .2 and hit["speed"][1] < -3 and
            math.hypot(hit["speed"][0], hit["speed"][2]) < .5, "incorrect landing")
    require(sum(r["legacy"] for r in rows) == hit["legacy"] == int(not is_b and head["particles"]),
            "legacy Niagara spawn missing or unexpected")
    require(not any(any(r["draw"]) for r in rows[:hit["n"]]), "unsettled packet")
    for k in range(3):
        if is_b and mask & (1 << k):
            require(any(r["draw"][k] for r in rows), f"missing geometry category {k}")
    require(hit["sim"] - head["sim"] >= .15 and rows[-1]["sim"] - hit["sim"] >= 1.25, "short event window")
    return hit, [iw, ih]


def diff(a, b):
    return round(sum(ImageStat.Stat(ImageChops.difference(a, b)).mean) / 3, 4)


def index_clip(directory, view, variant, scale, output=SIZE):
    rows = parse((directory / "ue.log").read_text(encoding="utf-8", errors="replace"), view)
    hit, internal = validate(rows, variant, scale, view, output)
    # Fixed central-water and upper-left context regions. The latter is not assumed static.
    w, h = output
    mid = round(h * (.61 if view == "side" else .50))
    roi = [w // 3, mid - h // 4, w - w // 3, mid + h // 4]
    bg = [w // 32, h // 18, w // 5, h // 4]
    prev = None
    frames = []
    for r in rows:
        path = directory / f"{view}-{r['n']:04d}.png"
        with Image.open(path) as image:
            require(image.format == "PNG" and image.size == output, f"invalid PNG {path}")
            water = image.crop(roi).convert("RGB")
            context = image.crop(bg).convert("RGB")
        stats = dict(water=None, context=None, simStep=None, wallStep=None, duplicate=False)
        if prev is not None:
            stats.update(water=diff(water, prev[0]), context=diff(context, prev[1]),
                         simStep=round(r["sim"]-prev[2]["sim"], 6), wallStep=round(r["wall"]-prev[2]["wall"], 6),
                         duplicate=not ImageChops.difference(water, prev[0]).getbbox())
        prev = (water, context, r)
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        frames.append(dict(r, **stats, time=round(r["sim"]-hit["sim"], 6), sha256=digest,
                           file=f"{directory.name}/{path.name}"))
    require(any(f["water"] for f in frames), "water ROI frozen for the entire sequence")
    return dict(key=directory.name, name=VARIANTS[variant][1], view=view, variant=variant, scale=scale,
                internal=internal, output=output, roi=roi, context=bg, event=hit["n"], frames=frames)


def build(root, output=SIZE):
    plan = json.loads((root / "plan.json").read_text(encoding="utf-8"))
    takes, views = plan["takes"], plan["views"]
    selection(takes, views)
    clips, reference = [], {}
    for key in takes:
        variant, scale = key.split("@")
        for view in views:
            clip = index_clip(root / key, view, variant, int(scale), output)
            hit = clip["frames"][clip["event"]]
            anchor = reference.setdefault(view, hit)
            for kind in ("eye", "forward"):
                require(math.dist(anchor[kind], hit[kind]) < .002, f"{view}: take poses disagree")
            clip["speedDelta"] = round(math.dist(anchor["speed"], hit["speed"]), 4)
            clip["atDelta"] = round(math.dist(anchor["at"], hit["at"]), 4)
            clips.append(clip)
    report = dict(plan=plan, clips=clips)
    template = Path(__file__).with_name("fluid_impact_viewer.html").read_text(encoding="utf-8")
    payload = json.dumps(report, ensure_ascii=False, separators=(",", ":"), allow_nan=False).replace("<", "\\u003c")
    require(template.count("__IMPACT_INDEX__") == 1, "invalid viewer template")
    dump(root / "index.json", report)
    (root / "index.html").write_text(template.replace("__IMPACT_INDEX__", payload), encoding="utf-8")
    print(f"{len(clips)} indexed clips: {root / 'index.html'}")


def capture(options, remaining):
    import run_fluid_ripple_live as live
    from run_fluid_impacts import Impacts

    class Visual(Impacts):
        def configure_visual(self, ue):
            configure(ue, self.out, self.args.variant, self.args.scale)

        def exercise(self):
            self.log = self.out / "ue.log"
            self.wait("client shared bridge", lambda: "both shared mappings ready" in
                      (self.out / "mc.log").read_text(encoding="utf-8", errors="replace"))
            self.scene("impactSet")
            for view in self.args.views:
                if view == "top":
                    self.scene("impactOverhead")
                elif self.args.views[0] == "top":
                    self.scene("impactSide")
                self.quiet(view)
                request = self.out / "impact-sequence.txt"
                live.publish(request, view)
                self.wait("sequence hook did not arm", lambda: not request.exists(), 20)
                self.scene(VIEWS[view])

                def drained():
                    log = self.log.read_text(encoding="utf-8", errors="replace")
                    if any(m in log for m in ("ImpactSequence failed", "ImpactSequence unsupported",
                           "Fatal error:", "Ensure condition failed:", "Failed to compile Material",
                           "mc.Fluid.Impacts unavailable", "Rejected invalid Minecraft")):
                        raise RuntimeError(f"renderer diagnostics: {self.log}")
                    return META + "done view=" + view + " " in log

                self.wait("asynchronous readback drain", drained, 60)
                self.scene("impactClean" + view)
            self.scene("impactEnd")

    import inspect
    require("FluidImpactScenes" in getattr(live, "EXTRA_PROBES", {}) and
            "configure_visual" in inspect.getsource(live.Trial.launch_viewer),
            "apply f46qa-live and ImpactSequenceStageE.patch first")
    sys.argv[1:] = remaining
    args = live.arguments()
    require(not args.with_fft and not args.mc_only, "fixed FFT-off, UE viewer required")
    takes, views = options.takes.split(","), options.views.split(",")
    selection(takes, views)
    root = args.output
    root.mkdir(parents=True)
    dump(root / "plan.json", dict(takes=takes, views=views))
    args.extra_probe = "FluidImpactScenes"
    args.natural = args.impact_visual = True
    args.views = views
    for key in takes:
        variant, scale = key.split("@")
        args.variant, args.scale = variant, int(scale)
        args.output = root / key
        Visual(args).run()
        # Fail fast on missed samples or configuration drift. Decode PNGs only after the last take.
        for view in views:
            rows = parse((args.output / "ue.log").read_text(encoding="utf-8", errors="replace"), view)
            validate(rows, variant, int(scale), view)
    build(root)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    cli.add_argument("--index-only", type=Path, help="offline rebuild of a complete suite, no game")
    cli.add_argument("--takes", default=DEFAULT, help="comma-separated variant@scale list")
    cli.add_argument("--views", default="side,top")
    cli.add_argument("--output", type=Path, help="new directory for live runs; accepts other Trial options")
    opts, rest = cli.parse_known_args()
    if opts.index_only:
        if rest or opts.output:
            cli.error("--index-only does not take live driver flags")
        build(opts.index_only.resolve())
    else:
        if not opts.output:
            cli.error("provide --output <new directory> or --index-only <suite>")
        capture(opts, ["--output", str(opts.output), *rest])
