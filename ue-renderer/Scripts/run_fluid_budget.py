"""One measured game run, two fixed scenes, no synchronous reads in timed windows."""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import sys
import time
from run_flow_models import Lab
import run_fluid_ripple_live as live

FLOW=",mc.WaterFlowMap 2"
FOAM=FLOW+",mc.Water.FoamTransport 2"
FALLS=FOAM+",mc.Fluid.Falls 1"
IMPACTS=FALLS+",mc.Fluid.Impacts 1"
MIXED=IMPACTS+",mc.Water.Habitat 1,mc.Fluid.ProfileWaves 1,mc.Fluid.Leases 1"
MODES={"baseline":"","f3":"","f43":"","compat":"","flow":FLOW,"foam":FOAM,"falls":FALLS,
       "impacts":IMPACTS,"mixed":MIXED,"age":MIXED+",mc.Water.FoamTransport 3"}

def rows(path):
    with path.open(encoding="utf-8-sig",newline="") as f:
        return list(csv.DictReader(f))

def verify_settings(settings,mode):
    always={"t.MaxFPS":0,"r.VSync":0,"r.DynamicRes.OperationMode":0,"r.AntiAliasingMethod":4,
            "mc.Water.Foam":1,"mc.Water.P3.SurfaceParticles":1,"mc.Water.P3":1}
    if mode not in ("baseline","f3"):always["mc.WaterFFT"]=1
    if mode not in ("baseline","f3","f43"):
        always.update({name:0 for name in ("mc.WaterFlowMap","mc.Water.FoamTransport","mc.Fluid.Falls",
            "mc.Fluid.Impacts","mc.Water.Habitat","mc.Fluid.ProfileWaves","mc.Fluid.Leases")})
        for token in MODES[mode].split(","):
            if token:
                key,value=token.split()
                always[key]=int(value)
    wrong={k:[v,settings.get(k)] for k,v in always.items() if settings.get(k)!=v}
    if wrong: raise ValueError(("effective CVar mismatch",mode,wrong))

class Budget(Lab):
    def block(self,name,count=240):
        result=self.out/"result.csv"
        if result.exists():raise RuntimeError("stale result")
        self.cool()
        start=self.gpu_rows
        self.timing=name
        self.next_check=0.
        live.publish(self.out/"request.txt",str(count))
        self.wait(name,result.exists,120)
        self.next_check=0.
        self.guard()
        self.timing=None
        record=self.out/(name+".settings.csv")
        (self.out/"settings.csv").rename(record)
        verify_settings({v["key"]:int(v["value"]) for v in rows(record)},self.args.fluid_cost["mode"])
        dest=self.out/(name+".csv")
        result.rename(dest)
        gpu=self.out/(name+".completed.csv")
        (self.out/"completed.csv").rename(gpu)
        samples=[r for r in rows(gpu) if 40<=int(r["observed_frame"])<count]
        if len(samples)<.95*(count-40) or any(int(r["disjoint"]) or not 0<float(r["gpu_ms"])<1.e4 for r in samples):
            raise ValueError(name+" GPU history missing frames")
        data=rows(dest)
        if len(data)!=count or any(int(row["frame"])!=i for i,row in enumerate(data)):
            raise ValueError(name+" incomplete frame batch")
        dimensions={tuple(v[key] for key in ("input_width","input_height","output_width","output_height")) for v in data}
        if dimensions!={("1920","1080","2560","1440")}:raise ValueError(dimensions)
        if any(not math.isfinite(float(v[k])) or float(v[k])<=0 for v in data[40:]
               for k in ("frame_ms","game_ms","render_ms","texture_mib")):
            raise ValueError("timers unavailable")
        self.batches[name]=[start,self.gpu_rows]
        print(name,count,flush=True)

    def exercise(self):
        (self.game/"flow.audit").touch()
        self.batches={}
        self.settle(5)
        for stage in ("channel","rightOnly","both","mixedBudget"):
            self.scene(stage)
            self.settle(3.5)
            if stage not in ("both","mixedBudget"): continue
            self.block(stage+"-warm",120)
            conflict=self.out/"competition.log"
            if conflict.exists():conflict.rename(self.out/(stage+"-warm-competition.log"))
            live.request_capture(self.out,stage)
            live.wait_image(self.out/(stage+".png"))
            self.settle(1.)
            for attempt in range(5):
                key=f"{stage}-attempt{attempt}"
                self.block(key)
                conflict=self.out/"competition.log"
                if conflict.exists():
                    conflict.rename(self.out/(key+"-competition.log"))
                    continue
                self.batches[stage]=key
                break
            else: raise RuntimeError("unable to isolate timing")
            (self.out/"batches.json").write_text(json.dumps(self.batches))
        (self.out/"measured.json").write_text(json.dumps(self.batches))

if __name__=="__main__":
    parser=argparse.ArgumentParser(add_help=False)
    parser.add_argument("--mode",choices=MODES,required=True)
    cost,other=parser.parse_known_args()
    sys.argv[1:]=other
    args=live.arguments()
    if args.mc_only or args.natural:raise ValueError("requires a D3D12 session")
    args.flow_lab=args.with_fft=True
    binary=args.project.parent/'Binaries/Win64/UnrealEditor-MinecraftUEViewer.dll'
    def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest()
    args.fluid_cost=dict(mode=cost.mode,settings=MODES[cost.mode],binary=sha(binary),
                         jar=sha(args.jar),fixture=sha(Path(__file__).resolve().parents[1]/"Tests/FluidRippleProbe.java"),
                         instrument=sha(args.project.parent/"Source/MinecraftUEViewer/Private/FluidCost.inl"))
    trial=Budget(args)
    trial.run()
    log=(trial.out/"ue.log").read_text(encoding="utf-8",errors="replace")
    if "fpsLimit=0 (0=unlimited), vsync=off" not in log or any(error in log for error in (
            "Failed to compile Material","mc.Fluid.Impacts unavailable","Habitat material unavailable",
            "FluidCostCapture output failed","FluidCostCapture settings write failed")):
        raise ValueError("cap, vSync or shader failure")
    if any('UE effective frame limit:' in line and 'limit: 0 ' not in line for line in log.splitlines()):
        raise ValueError("effective fps cap")
    (trial.out/'accepted.json').write_text(json.dumps(args.fluid_cost))
