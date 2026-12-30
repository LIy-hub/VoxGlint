"""Check raw MC observations, committed UE faces, topology and GPU wave readbacks."""
import csv
import json
import math
import re
import statistics
import sys
from pathlib import Path

def verify(out):
    def require(condition, detail):
        if not condition:
            raise ValueError(detail)

    log = (out/"ue.log").read_text(encoding="utf-8", errors="replace")
    require((out/"recorded.json").exists(), "incomplete capture")
    require(not any(s in log for s in ("Fatal error:", "Rejected invalid Minecraft", "Failed to compile Material", "Assertion failed:")), "renderer error")
    def blocks(key):
        return (out/"game"/(key+".blocks")).read_text()
    def read(key):
        return json.loads((out/(key+".json")).read_text())
    def check(key, positive, blocked):
        result = read(key)
        values = {k: v["peak"]*1000 for k,v in result["samples"].items()}
        require(result["active"] and not result["fft"] and all(math.isfinite(x) and x>=0 for x in values.values()),key)
        for k in positive:
            require(values[k]>.01, f"{key} missing {k} {values[k]}mm")
        for k in blocked:
            require(values[k]<=.001, f"{key} leak {k} {values[k]}mm")
        return {k:round(values[k],6) for k in positive+blocked}

    def before(label, point, x, z):
        prefix,found,data=log.partition(f"FlowColumn {label} {point} ")
        require(found, f"no decoded {label}/{point}")
        h,g,opening,layer=map(int,data.splitlines()[0].split())
        faces=re.findall(r"FlowFace (\d+) \d+ "+str(x)+" "+str(z)+r" ([\d.]+) (\d+) ([A-Fa-f0-9]{32})",prefix)
        require(faces, f"no committed face {label}/{point}")
        scene,y,family,raw=faces[-1]
        require(abs(float(y)*64-h)<=1, f"{label}/{point}: face {y}, grid {h}")
        return dict(scene=int(scene),height=h,group=g,opening=opening,layer=layer,family=int(family),face=raw)

    rows = {}
    for name in ("cap","raise","lowerHoney"):
        anchor=before(name,"west",-8,0)
        require(anchor["height"]==9720 and anchor["group"]==1 and anchor["opening"]&1==0, str(anchor))
        require(("-9 152 0 Block{create:honey}" in blocks(name))==(name=="raise"), name)
        rows[name]=dict(anchor=anchor,wave=check(name,["west","inner"],["border","honey","rim","upper"]))
    require(len({r["anchor"]["face"] for r in rows.values()})==1,"flow, foam, normals or impact changed")
    require("FlowColumn raise rim 9784 2" in log,"missing adjacent surface")
    print("foreign interface",rows["raise"])

    for name in ("open","swap","restore","seal","reopen","reload"):
        connected=name not in ("swap","seal")
        block="water" if connected else ("smooth_quartz" if name=="seal" else "create:honey")
        require(f"0 151 0 Block{{{'minecraft:' if ':' not in block else ''}{block}}}" in blocks(name), name)
        pos=["main","near"]+(["gate","right"] if connected else [])
        rows[name]=check(name,pos,["upper"]+([] if connected else ["right","gate"]))
        if name!="seal":
            hit=before(name,"gate",0,0)
            require((hit["group"],hit["family"])==((1,0) if connected else (2,2)),str(hit))
            rows[name]["anchor"]=hit
    require(rows["reload"]["anchor"]["scene"]!=rows["open"]["anchor"]["scene"],"stale scene")
    grids=[tuple(map(int,r)) for r in re.findall(r"FlowGrid (\d+) (\d+) (\d+) (\d+)",log)]
    require(any(a!=b and a*b for _,a,b,_ in grids),"no observed out-of-order grid")
    rows["skew"]=sum(a!=b for _,a,b,_ in grids)
    print("gate",rows["skew"],"skewed snapshots")

    require("4 151 -5 Block{minecraft:water}[level=8]" in blocks("step"),"no fall")
    lip=before("down","lip",4,-5)
    toe=before("down","toe",5,-5)
    face=bytes.fromhex(lip["face"])
    require(lip["height"]//64==toe["height"]//64+1 and not lip["opening"]&2 and not toe["opening"]&1
            and 0<face[2]<128 and face[12]==1 and lip["group"]==toe["group"]==1,"missing drop or open reverse edge")
    for key in ("down","stepTop","up","stepBase"):
        upper,lower=["top","lip"],["base","toe"]
        if key in ("up","stepBase"):
            upper,lower=lower,upper
        if key.startswith("step"):
            require(all(s["peak"]<=1e-6 for s in read("quiet"+key)["samples"].values()),"prior impulse "+key)
        rows[key]=check(key,upper,lower)
    require(len(set(re.findall(r"WaterP3 body id=(\d+) kind=1 impact=",log)))>=2,"missing item contacts")
    print("sealed fall", rows["up"],rows["stepBase"])

    require(read("outside")["layers"]==1,"outside still layered")
    frames=re.findall(r"FlowFrame ([\d.-]+) (\d) (\d) ([\d.]+)",log)
    for i in range(2):
        wave=re.findall(fr"FlowWave move{i} (\d+) (\d+) ([\d.-]+) ([\deE+.-]+)",log)
        require(len(wave)==90 and all(int(x[0])==k for k,x in enumerate(wave)),"missing frames")
        cross=next((k for k,x in enumerate(wave) if x[2]!=wave[0][2]),None)
        require(cross and cross<80 and all(math.isfinite(float(x[3])) for x in wave),"no crossing")
        require(max(abs(float(x[3])) for x in wave[cross:cross+10])>1e-6,"wave erased")
        rows["move"+str(i)]=[cross,int(wave[0][1]),int(wave[-1][1]),float(wave[cross][3])]
    require(rows["move0"][1:3]==[1,2] and rows["move1"][1:3]==[2,2], "no actual growth or premature shrink")
    require(any(x=="26.5000" and demand=="1" and layers=="2" for x,demand,layers,_ in frames),"missing shrink demand")
    times=[float(dt) for x,_,_,dt in frames if x in ("26.5000","23.5000")]
    alloc=re.findall(r"FlowAllocate (\d+) (\d+)",log.split("FlowColumn outside focus")[-1].split("FlowColumn down ")[0])
    require(alloc==[("512","512"),("512","1024")], str(alloc))
    rows["resources"]=dict(allocations=alloc,median_ms=statistics.median(times),p95_ms=sorted(times)[int(.95*len(times))],
        gpu_total_peak_MiB=max(float(r[4]) for r in csv.reader((out/"gpu.csv").open()) if len(r)==5))
    print("history",rows["move0"],rows["move1"],rows["resources"])
    (out/"checks.json").write_text(json.dumps(rows,indent=2))

if __name__=="__main__":
    verify(Path(sys.argv[1]))
