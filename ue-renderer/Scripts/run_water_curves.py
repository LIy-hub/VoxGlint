"""A/B the near water mesh with two fresh UE processes and isolated 1.20.1 saves."""
import argparse
from copy import copy
import hashlib
import json
import re
import sys

import run_fluid_falls as falls
import run_fluid_falls_optics as optics
import run_fluid_ripple_live as live


VIEWS = {"Column": "悬空单水源落流", "Seam": "跨 Y=160 的近景轮廓", "Slope": "五格宽坡流侧视",
         "Lip": "水舌与崖口", "Sheet": "斜视水幕", "Back": "逆光水幕", "Dip": "池底仰视"}
MESH = re.compile(r"\bWaterCurves section=(-?\d+),(-?\d+),(-?\d+) top=(\d+) side=(\d+) "
                  r"fall=(\d+) extra=(\d+) maxCm=([\d.]+) columns=(\d+)")
COMMIT = re.compile(r"\bWaterCurvesCommit section=-1,(9|10),0 token=(\d+) source=(\d+) drawn=(\d+)")


def resident(trace, tag):
    latest = {}
    for y, token, source, drawn in COMMIT.findall(trace):
        latest[y] = dict(token=int(token), source=int(source), drawn=int(drawn))
    need = ("9", "10") if tag in ("Column", "Seam") else ("9",)
    return {y: latest.get(y) for y in need}


def changes(trace):
    # Keep all revisions as evidence. Counts across rebuilds are not resident counts.
    rows = []
    for match in MESH.finditer(trace):
        x, y, z, top, side, fall, extra = map(int, match.groups()[:7])
        if x == -1 and z == 0 and y in (9, 10):
            rows.append(dict(section=[x,y,z], top=top, side=side, fall=fall, extra=extra,
                             max_cm=float(match[8]), columns=int(match[9])))
    return rows


def pose(trace, camera, ev, tag):
    views = {v["snap"]: v for line in trace.splitlines() if "FallsOptics snap=" in line
             for v in [optics.fields(line)]}
    pairs = [(s,views[s["snap"]]) for s in falls.Stream().feed(trace.encode("utf8")) if s["snap"] in views]
    if not pairs:
        raise ValueError("no complete fall camera snapshot")
    snapshot, view = pairs[-1]
    optics.verify(tag if tag in ("Back","Dip") else "Noon", camera, camera[1]+1.62, snapshot, view, ev)
    return dict(eye=snapshot["eye"], scene=snapshot["scene"], view=view)


class CurveTrial(optics.Optics):
    def wait_for_camera(self, offset, camera, tag):
        # Replicated client coordinates can lead the UE snapshot, especially
        # when world streaming keeps the viewer behind the incoming camera.
        for attempt in range(41):
            try:
                return pose(self.trace(offset),camera,self.args.ev,tag)
            except ValueError:
                if attempt == 40:
                    raise
                self.settle(.5)

    def configure_visual(self, ue):
        index = next(i for i,arg in enumerate(ue) if str(arg).startswith("-ExecCmds="))
        ue[index] += f",mc.Water.Curves {self.args.curves}"

    def exercise(self):
        self.wait("shared bridge", lambda: "both shared mappings ready" in
                  (self.out/"mc.log").read_text(encoding="utf8", errors="replace"))
        profile = f"FallsOpticsProfile ev={self.args.ev} mist=-2 ready=1"
        self.wait("fixed exposure", lambda: profile in self.trace(0), 45)
        if f'mc.Water.Curves = "{self.args.curves}"' not in self.trace(0):
            raise RuntimeError("UE did not confirm the requested mc.Water.Curves value")
        records = {}
        for tag in VIEWS:
            stage = "fallsCurve"+tag
            offset = (self.out/"ue.log").stat().st_size
            self.scene(stage)
            blocks = self.game/(stage+".falls-blocks")
            raw = blocks.read_bytes()
            (self.out/blocks.name).write_bytes(raw)
            camera = list(map(float, raw.splitlines()[0].split()[1:]))
            # The server confirms the water levels before the viewer has
            # necessarily drained the initial terrain and lighting queue.
            self.settle(15 if tag in ("Column","Slope") else 3 if tag in ("Back","Dip") else 1.5)
            for attempt in range(4):
                if attempt:
                    self.settle(4)
                before = self.wait_for_camera(offset,camera,tag)
                committed = resident(self.trace(0),tag) if self.args.curves else {}
                if not all(committed.values()):
                    continue
                name, digest = self.capture(tag if not attempt else tag+str(attempt))
                end = (self.out/"ue.log").stat().st_size
                self.settle(1.1)
                after = self.wait_for_camera(end,camera,tag)
                if before["scene"] != after["scene"]:
                    raise RuntimeError("scene changed during capture")
                if not self.args.curves or committed == resident(self.trace(0),tag):
                    break
                print(f"Discarding {name} due to a concurrent mesh commit",flush=True)
            else:
                raise RuntimeError(f"no stable mesh during {tag} capture")
            meshes = changes(self.trace(offset))
            records[tag] = dict(png=name,sha256=digest,camera=camera,before=before,after=after,
                                blocks=hashlib.sha256(raw).hexdigest(),meshes=meshes,committed=committed)
            (self.out/"views.json").write_text(json.dumps(records,indent=2), encoding="utf8")
            print(f"{tag} {name} updates={len(meshes)} last={meshes[-1:]}",flush=True)
        trace = self.trace(0)
        if any(error in trace for error in ("Fatal error:", "Failed to compile Material", "Assertion failed:",
                                            "Ensure condition failed:", "Rejected invalid Minecraft")):
            raise RuntimeError("renderer diagnostics in ue.log")
        if not self.args.curves and "WaterCurves section=" in trace:
            raise RuntimeError("curve mesh submitted in the reference run")
        self.views = records


def compare(root, a, b, ev):
    for tag, field in (("Column","fall"),("Slope","top")):
        if not any(r[field] > 0 and r["extra"] > 0 and r["max_cm"] > 0 for r in b[tag]["meshes"]):
            raise ValueError(f"no nonzero {field} geometry in {tag}; inspect g2/ue.log and g2/views.json")
    bodies = []
    for tag,title in VIEWS.items():
        if a[tag]["blocks"] != b[tag]["blocks"]:
            raise ValueError("client blocks or camera changed between runs at "+tag)
        counts = []
        for y,mesh in b[tag]["committed"].items():
            if not mesh or not 0 < mesh["drawn"]-mesh["source"] <= 4096:
                raise ValueError(f"{tag} lost its curved mesh in section -1,{y},0: {mesh}")
            counts.append(f'区段 Y={y}　{mesh["source"]} → {mesh["drawn"]} 面')
        bodies.append(f'<section id="{tag}"><h2>{title}</h2><p>{"　·　".join(counts)}</p>'
                      f'<div><img src="g1/{a[tag]["png"]}" alt="G1">'
                      f'<img class="g2" src="g2/{b[tag]["png"]}" alt="G2"></div>'
                      f'<input aria-label="{title}左右分隔" type="range" min="0" max="100" value="50" '
                      'oninput="this.parentNode.style.setProperty(\'--cut\',this.value+\'%\')">'
                      f'<a href="g1/{a[tag]["png"]}">G1 原图</a>　<a href="g2/{b[tag]["png"]}">G2 原图</a></section>')
    (root/"index.html").write_text(
        '<!doctype html><html lang="zh-CN"><meta charset=utf-8><meta name="viewport" content="width=device-width, initial-scale=1">'
        '<title>G2 局部流水曲面</title><style>'
        'body{background:#101923;color:#f3f7ff;font:16px system-ui;margin:3vw auto;max-width:min(94vw,1280px)}'
        'p{line-height:1.7;color:#bfcedc}input{margin:10px 0;accent-color:#7edfe7;cursor:ew-resize}'
        'div:after{content:"";position:absolute;inset:0 auto 0 var(--cut,50%);width:1px;background:#fff9}'
        'div{position:relative}img,input{display:block;width:100%}.g2{position:absolute;inset:0;'
        'clip-path:inset(0 0 0 var(--cut,50%))}a{color:#92ddff}section{margin:36px 0}</style>'
        '<h1>局部流水曲面</h1><nav>'+'　'.join(f'<a href="#{k}">{v}</a>' for k,v in VIEWS.items())+'</nav>'
        f'<p>左侧 G1 原网格，右侧 G2 曲面。拖动滑块比较轮廓。晴天，逆光机位用傍晚，其余为正午。EV100 {ev}，关闭风浪、泡沫与水面粒子。'
        '两次启动的流纹、反射和远处地形加载进度可能不同。面数仅统计所列区段的水面四边形，包含正反两面。</p>'
        '<a href="g1/views.json">G1 机位记录</a>　<a href="g2/views.json">G2 网格记录</a>'+''.join(bodies),encoding="utf8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--fixed-ev",type=int,default=10,choices=range(1,13))
    settings,sys.argv[1:] = parser.parse_known_args()
    if "-h" in sys.argv or "--help" in sys.argv:
        parser.print_help()
    args = live.arguments()
    if args.mc_only or args.with_fft or args.natural:
        raise ValueError("requires a UE viewer without FFT or extra probes")
    args.ev, args.mist = settings.fixed_ev, -2
    args.extra_probe = "FluidFallsScenes"
    args.falls_audit = args.flow_map = args.impact_visual = True
    root = args.output
    root.mkdir(parents=True)
    results = {}
    trials = []
    for mode in (1,0):
        take = copy(args)
        take.output = root/("g2" if mode else "g1")
        take.curves = mode
        trials.append((CurveTrial(take), live.prepare(take)))
    for trial, command in trials:
        trial.run(prepared_client=command)
        results[trial.args.curves] = trial.views
    compare(root,results[0],results[1],args.ev)
    (root/"paired.json").write_text(json.dumps(dict(views=list(VIEWS),ev=args.ev,
        visual_acceptance="pending",timing=False),indent=2),encoding="utf8")
