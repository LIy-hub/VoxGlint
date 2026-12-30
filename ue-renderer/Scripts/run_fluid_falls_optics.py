"""R05 controlled stills and short bursts. Structural checks never certify the images."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import sys

import run_fluid_falls as falls
import run_fluid_ripple_live as live


BASE = "fallsW8H20"
STAGES = ("Wide", "Front", "Back", "Noon", "Sky", "Seal", "Torch", "Reopen", "Glass", "Rock", "Night",
          "Rear", "Before", "Sheet", "After", "Skim", "Dip", "Deep", "Rise", "Return")
WET = {"Sheet", "Dip", "Deep"}
STATIC = set(STAGES[1:11]) | {"Return"}
CLOCK = {"Front":600, "Back":11400, "Night":18000}
FIXED = [6.5,154.,5.5,132.7,-2.]
PAIRS = (("Front","Back"),("Noon","Sky"),("Sky","Seal"),("Seal","Torch"),("Sky","Reopen"),
         ("Reopen","Glass"),("Glass","Rock"),("Sky","Night"),("Before","Sheet"),("Sheet","After"),
         ("Skim","Dip"),("Deep","Rise"),("Sky","Return"))


def fields(line):
    return dict(word.split("=",1) for word in line.split() if "=" in word)


def geometry(tag, raw):
    lines = raw.decode("utf8").splitlines()
    camera = list(map(float,lines[0].split()[1:]))
    opt = fields(lines[1])
    if len(camera) != 5 or not all(map(math.isfinite,camera)) or (tag in STATIC and camera != FIXED):
        raise ValueError(f"camera mismatch {tag}: {camera}")
    sky = 0 if tag in {"Seal","Torch"} else 15
    if (int(opt["sky"]),int(opt["time"])) != (sky,CLOCK.get(tag,6000)):
        raise ValueError(f"wrong time or sky access {tag}")
    eye = float(opt["eyeY"])
    if not math.isfinite(eye) or abs(eye-camera[1]-1.62) > .03:
        raise ValueError(f"unexpected eye height {eye}")
    # Independent witnesses from the client's replicated blocks. Java verifies
    # every aperture, wall and screen cell before posting the acknowledgement.
    cells = {}
    for row in lines[2:]:
        x,y,z,state = row.split(maxsplit=3)
        cells[int(x),int(y),int(z)] = state
    cave = tag not in {"Wide","Front","Back","Noon"}
    screen = {"Rock":"stone", "Glass":"glass"}.get(tag,"air")
    expected = {(0,175,1):"stone" if not sky else "air", (7,175,0):"stone" if cave else "air",
                (5,154,4):screen, (4,152,1):"torch" if tag=="Torch" else "air",
                (0,151,1):"water",(0,153,-1):"water",(0,171,-1):"water"}
    if cave:
        expected[0,154,-7] = "stone"
    for p,block in expected.items():
        if "minecraft:"+block+"}" not in cells.get(p,""):
            raise ValueError(f"missing {block} at {p}")
    return camera, eye


def direction(camera):
    yaw,pitch = map(math.radians,camera[-2:])
    # MC (x,y,z) becomes UE (z,-x,y).
    return (math.cos(yaw)*math.cos(pitch),math.sin(yaw)*math.cos(pitch),-math.sin(pitch))


def verify(tag, camera, eye, snapshot, row, ev):
    if row["snap"] != snapshot["snap"] or int(row["view"]) < 1 or not 0 <= int(row["age"]) <= 2:
        raise ValueError(f"stale view {row}")
    if not math.isclose(float(row["ev"]),ev,abs_tol=.0001) or int(row["wet"]) != int(tag in WET):
        raise ValueError(f"wrong exposure or water medium {tag}: {row}")
    x,y,z = falls.vector(snapshot["eye"])
    if max(abs(x-camera[0]), abs(y-eye), abs(z-camera[2])) > .06:
        raise ValueError(f"wrong UE eye position {snapshot['eye']}")
    forward, sun = falls.vector(row["forward"]), falls.vector(row["sun"])
    if math.dist(forward,direction(camera)) > .015 or abs(math.hypot(*sun)-1) > .002:
        raise ValueError("wrong view direction or missing directional sun")
    dot = sum(v*l for v,l in zip(forward,sun))
    if tag in ("Back","Front"):
        if sun[2] <= .02 or (dot if tag=="Back" else -dot) < .6:
            raise ValueError(f"wrong sun side {tag}: {sun} dot={dot}")
    elif (sun[2] if tag != "Night" else -sun[2]) < .95:
        raise ValueError(f"wrong noon/midnight direction {tag}: {sun}")
    return dot


def impact_counts(text, tag, mist, scene):
    records = [fields(line) for line in text.splitlines() if "FluidImpacts t=" in line]
    if mist < 0:
        if records:
            raise ValueError("unexpected impact trace in baseline")
        return {}
    if len(records)<3 or any(r["scene"]!=scene or int(r["input"])<8 for r in records):
        raise ValueError(f"incomplete impact trace at {tag}")
    peaks = {k:max(int(r[k]) for r in records) for k in ("sheets","drops","spray","mist","fog","bubbles")}
    if peaks["fog"]>4 or ((tag in WET or mist<2) and peaks["fog"]) or (mist==0 and peaks["mist"]):
        raise ValueError(f"wrong fog owner or disabled mist at {tag}: {peaks}")
    return peaks


def gallery(out, report):
    def picture(name):
        return f'<a href="{name}"><img loading="lazy" src="{name}" alt="{name}"></a>'
    images = {tag:record["images"] for tag,record in report.items()}
    pairs = "".join(f'<h3>{a} / {b}</h3><div>{picture(next(iter(images[a])))}{picture(next(iter(images[b])))}</div>'
                    for a,b in PAIRS if a in images and b in images)
    strips = "".join(f'<h3>{tag}</h3><div>{"".join(picture(p) for p in paths)}</div>' for tag,paths in images.items())
    (out/"r05.html").write_text(
        '<!doctype html><meta charset="utf-8"><title>R05 水帘审片</title><style>'
        'body{background:#171819;color:#eee;font:16px system-ui;margin:3vw}div{display:flex;gap:6px}'
        'a{flex:1;min-width:0}img{width:100%}h3{margin:24px 0 5px}</style>'
        '<h1>R05 水帘审片 · 待人工核对</h1><p>点击图片查看原图。检查水芯与薄边透射、岩顶漏光、玻璃后重叠雾、'
        '实墙遮挡、穿帘白闪、水下气泡和出水残留。离散帧之间的瞬态仍需另录连续视频。</p>'
        +pairs+'<h2>各机位采样帧</h2>'+strips,encoding="utf8")


class Optics(falls.Falls):
    def launch_viewer(self, mc):
        (self.out / "minecraftue-graphics.txt").write_text(
            "exposureMode=0\nexposureBias=20\nlocalExposure=0\nmotionBlur=0\n"
            "frameGenMultiplier=0\ndynamicRes=0\nrenderScale=75\n", encoding="ascii")
        (self.out / "r05-profile.txt").write_text(f"{self.args.ev} {self.args.mist}\n", encoding="ascii")
        super().launch_viewer(mc)

    def trace(self, start):
        with (self.out/"ue.log").open("rb") as file:
            file.seek(start)
            data = file.read()
        return data[:data.rfind(b"\n")+1].decode("utf8", errors="replace")

    def capture(self, label):
        live.request_capture(self.out,label)
        path = self.out/(label+".png")
        def complete():
            try:
                with path.open("rb") as file:
                    file.seek(-8,2)
                    return file.read()==b"IEND\xaeB\x60\x82"
            except OSError:
                return False
        self.wait(f"{label} frame",complete,25)
        return path.name, hashlib.sha256(path.read_bytes()).hexdigest()

    def exercise(self):
        self.wait("shared mappings",lambda: "both shared mappings ready" in
                  (self.out/"mc.log").read_text(encoding="utf8",errors="replace"))
        self.scene(BASE)
        profile = f"FallsOpticsProfile ev={self.args.ev} mist={self.args.mist} ready=1"
        self.wait("R05 view extension and switches",lambda: profile in self.trace(0),45)
        records = {}
        for tag in STAGES:
            stage = "fallsR05"+tag
            self.scene(stage)
            raw = (self.game/(stage+".falls-blocks")).read_bytes()
            (self.out/(stage+".falls-blocks")).write_bytes(raw)
            camera, eye = geometry(tag,raw)
            self.settle(3 if tag in STATIC else .6)
            offset = (self.out/"ue.log").stat().st_size
            try:
                before, ids = self.stable(BASE,camera)
                images = dict(self.capture(f"{stage}_{i:02d}") for i in range(self.args.burst))
                after, latest = self.stable(BASE,camera)
                if ids!=latest or before["scene"]!=after["scene"]:
                    raise ValueError("source or scene changed during capture")
                trace = self.trace(offset)
                views = [fields(line) for line in trace.splitlines() if "FallsOptics snap=" in line]
                def pose(snapshot):
                    matched, = (v for v in views if v["snap"] == snapshot["snap"])
                    return verify(tag,camera,eye,snapshot,matched,self.args.ev)
                angles = []
                for result in falls.Stream().feed(trace.encode("utf8")):
                    if int(before["snap"]) <= int(result["snap"]) <= int(after["snap"]):
                        if result["scene"] != before["scene"] or falls.validate(BASE,result,camera) != ids:
                            raise ValueError("fall changed in an intermediate snapshot")
                        angles.append(pose(result))
                if len(angles) < 2:
                    raise ValueError("missing audit bracket around screenshots")
                counts = impact_counts(trace,tag,self.args.mist,before["scene"])
                records[tag] = dict(camera=camera, eye_y=eye, sun_dot=angles, views=views, impacts=counts,
                                    first=before, last=after, images=images, blocks=hashlib.sha256(raw).hexdigest())
            except (ValueError,TimeoutError) as error:
                (self.out/"r05-failure.json").write_text(json.dumps(dict(stage=stage,error=str(error))))
                raise
            (self.out/"r05-progress.json").write_text(json.dumps(records,indent=2))
            gallery(self.out,records)
        trace = self.trace(0)
        if any(term in trace for term in ("Rejected invalid Minecraft","Fatal error:","Failed to compile Material",
                                           "Assertion failed:", "Ensure condition failed:", "mc.Fluid.Impacts unavailable")):
            raise RuntimeError("viewer errors")
        if self.args.mist == 2 and not any(r["impacts"]["fog"] for r in records.values()):
            raise ValueError("no positive air-volume control for the underwater fog test")
        if self.args.mist >= 0 and not any(records[k]["impacts"]["bubbles"] for k in ("Dip","Deep")):
            raise ValueError("no underwater bubble evidence")
        (self.out/"r05-structure.json").write_text(json.dumps(dict(stages=list(records),ev=self.args.ev,
            mist=self.args.mist, structural_checks=True,visual_acceptance="pending",continuous_video=False),indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--impacts",action="store_true")
    mode.add_argument("--no-surface",action="store_true")
    parser.add_argument("--mist",type=int,choices=(0,1,2))
    parser.add_argument("--fixed-ev",type=int,default=8,choices=range(1,13))
    parser.add_argument("--burst",type=int,default=3,choices=range(1,13))
    settings,sys.argv[1:] = parser.parse_known_args()
    if "--help" in sys.argv or "-h" in sys.argv:
        parser.print_help()
    args = live.arguments()
    if args.with_fft or args.mc_only or args.natural or (settings.mist is not None and not settings.impacts):
        raise ValueError("Use an isolated viewer without FFT. --mist requires --impacts.")
    args.ev, args.burst = settings.fixed_ev, settings.burst
    args.mist = (2 if settings.mist is None else settings.mist) if settings.impacts else -1
    if settings.no_surface:
        args.mist = -2
    args.extra_probe = "FluidFallsScenes"
    args.falls_audit = True
    Optics(args).run()
