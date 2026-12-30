"""Measure wave speed and damping on identical water and Create honey trays."""
import json
import math
from pathlib import Path
import sys
import run_fluid_ripple_live as live

SHOTS=(("off",0,"h"), ("water",1,"w"), ("ref",4,"h"), ("speed",2,"h"),
       ("damp",3,"h"), ("both",1,"h"), ("again",0,"h"))
FRAMES=134
DT=.025
POINTS={f"{f}{k}":(x,151.875,.5+k) for f,x in (("h",-10.5),("w",-5.5)) for k in range(4)}

class Trials(live.Trial):
    def exercise(self):
        (self.game/"flow.audit").touch()
        self.scene("profilePools")
        live.POINTS.clear()
        live.POINTS.update(POINTS)
        self.settle(2.)
        for i in range(30):
            p=self.probe(f"await{i}",source="w0")["samples"]
            if all(p[k]["group"]>1 if k[0]=="h" else p[k]["group"]==1 for k in POINTS): break
            self.settle(.6)
        else: raise ValueError("matching honey and water surfaces absent")
        for name,variant,liquid in SHOTS:
            switch=f"variant{variant}"
            self.probe(switch,source="w0")
            (self.out/(switch+".json")).rename(self.out/("before-"+name+".json"))
            self.settle(1.)
            label="hydro"+name
            x,y,z=POINTS[liquid+"0"]
            lines=[f"{label} {x} {y} {z} 3 {FRAMES}"]
            lines.extend(f"{p} {x} {y} {z}" for p,(x,y,z) in POINTS.items())
            live.publish(self.out/'wave-request.txt',"\n".join(lines)+"\n")
            path=self.out/(label+".json")
            self.wait(label,lambda:path.exists() and path.read_bytes().rstrip().endswith(b"}"),100)
            for n in (12,42):live.wait_image(self.out/f'{label}-{n}.png')
            print(label,flush=True)

def check(out):
    samples={}
    for line in (out/"ue.log").read_text(encoding="utf-8",errors="replace").splitlines():
        if "ProfileTrace " not in line:continue
        name,frame,key,group,height,coverage=line.split("ProfileTrace ")[1].split()
        trace=samples.setdefault(name,{}).setdefault(key,[])
        if int(frame)!=len(trace) or (key[0]=="h" and int(group)<=1) or (key[0]=="w" and int(group)!=1):
            raise ValueError("surface identities changed: "+line)
        x,y=float(height),float(coverage)
        if not (math.isfinite(x) and math.isfinite(y) and abs(x)<=.421 and 0<=y<=1):
            raise ValueError("out of bounds: "+line)
        trace.append((x,y))
    (out/"profiles.json").write_text(json.dumps(samples))
    errors=[]
    stats={}
    for name,variant,liquid in SHOTS:
        label="hydro"+name
        shot=samples[label]
        r=json.loads((out/(label+".json")).read_text(encoding="utf-8-sig"))
        if r['fft'] or not r['active'] or any(len(shot[k])!=FRAMES for k in POINTS):
            errors.append(name+" incomplete")
            continue
        if any(v['peak']>1e-6 for k,v in r["samples"].items() if k[0]!=liquid or not variant):
            errors.append(name+" cross-profile disturbance")
        if max(c for key in POINTS if key[0]=='h' for v,c in shot[key])>1e-6:
            errors.append(name+" water foam reached honey")
        h=[[abs(pair[0]) for pair in shot[f"{liquid}{k}"]] for k in range(4)]
        def first(a): return next((round((n+1)*DT,4) for n,x in enumerate(a) if x>.00015),None)
        def rms(values): return math.sqrt(sum(x*x for x in values)/len(values))
        late=rms([x for t in h for x in t[80:]])
        early=rms([x for t in h for x in t[:40]])
        decay=late/early if early else None
        first_t=first(h[2])
        stats[name]=dict(first_above_015mm_2m=first_t,peak0=max(h[0]),peak2=max(h[2]),late_rms=late,
                         early_rms=early,late_early=decay)
        if variant and (first_t is None or max(h[0])<.003):errors.append(name+" missing wave")
        if not variant and (max(h[0]) or max(h[2])):errors.append(name+" disabled wave")
        print(name,stats[name],flush=True)
    if not errors:
        t=lambda k:stats[k]["first_above_015mm_2m"]
        if t("speed")<=t("ref") or t("both")<=t("damp"):
            errors.append("slower propagation not observed")
        if abs(t("water")-t("ref"))>2*DT:errors.append("control propagation mismatch")
        if not all(stats[a]['late_rms']<stats[b]['late_rms'] for a,b in (("damp","ref"),("both","speed"))):
            errors.append("damping did not reduce late response")
    (out/"profile-checks.json").write_text(json.dumps(dict(errors=errors,stats=stats),indent=2))
    if errors:raise ValueError(errors)

if __name__=="__main__":
    if len(sys.argv)==3 and sys.argv[1]=="--check":
        check(Path(sys.argv[2]))
    else:
        args=live.arguments()
        if args.mc_only or args.with_fft:raise ValueError("requires UE without FFT")
        args.flow_audit=True
        trial=Trials(args)
        trial.run()
        check(trial.out)
