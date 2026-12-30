"""Replay the actual packed flow texture inputs and trace paths without UE."""
import json
import math
import re
import sys
from pathlib import Path

STAGES = ("channel", "rightOnly", "both", "blocked")
DIR = ((-1,0),(1,0),(0,-1),(0,1))


def samples(path):
    rows, latest, found = {}, {}, {}
    with path.open(encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if "FlowCell " in line:
                x,z,page,h,group,dx,dz,flags,strength,links,vx,vz,slope = map(int,line.split("FlowCell ")[1].split())
                if h <= 151*64 or h > 152*64:
                    continue
                unpack = lambda bits: [(((bits >> (6*d))&63)-31)/31 for d in range(4)]
                rows[x,z]=dict(page=page,height=h,group=group,raw=(dx/127,dz/127),
                    flags=flags,strength=strength,links=links,edges=list(zip(unpack(vx),unpack(vz))),
                    slope=unpack(slope))
            elif "FlowBuild " in line:
                latest,rows=rows,{}
            elif "FlowSample " in line:
                key=line.split("FlowSample ")[1].strip()
                if key in STAGES:
                    found[key]=latest
    return found


def velocity(cell, x, z):
    u,v=4*x*(1-x),4*z*(1-z)
    w=((1-x)*v,x*v,(1-z)*u,z*u)
    return tuple(sum(weight*edge[k] for weight,edge in zip(w,cell["edges"]))/max(.14,u+v) for k in range(2))


def interpolate(cell, x, z, n):
    if not n:
        return velocity(cell,x,z)
    a,b=x*n,z*n
    u,v=math.floor(a),math.floor(b)
    dx=dz=0.
    for j in range(2):
        for k in range(2):
            weight=(1-abs(a-u-j))*(1-abs(b-v-k))
            if not weight:
                continue
            vx,vz=velocity(cell,(u+j)/n,(v+k)/n)
            dx+=weight*vx
            dz+=weight*vz
    return dx,dz


def trace(data, x, z, n, goal):
    path=[]
    for i in range(1500):
        p=(math.floor(x), math.floor(z))
        if p not in data:
            raise ValueError(f"dry sample {p}")
        if i%5==0:
            path.append((round(x,5),round(z,5)))
        if p==goal:
            path.append((round(x,5),round(z,5)))
            return path
        dx,dz=interpolate(data[p],x-p[0],z-p[1],n)
        # Arc-length tracing with bounded physical time step. No normalization
        # at a stagnation point, and no jumping across subcells.
        dt=min(.25,.015/max(1e-9,math.hypot(dx,dz)))
        nx,nz=x+dt*dx,z+dt*dz
        move=(math.floor(nx)-p[0],math.floor(nz)-p[1])
        if move!=(0,0) and (move not in DIR or (data[p]["links"]>>(2*DIR.index(move)))&3==0):
            raise ValueError(f"forbidden crossing {p} -> {move}")
        x,z=nx,nz
    raise ValueError(f"stalled before {goal} at {x:.4f},{z:.4f}")


def check(out):
    log=(out/"ue.log").read_text(encoding="utf8",errors="replace")
    if any(marker in log for marker in ("Fatal error:", "Failed to compile Material","Assertion failed:","Rejected invalid Minecraft")):
        raise ValueError("renderer failure")
    if not (out/"recorded.json").exists():
        raise ValueError("incomplete capture")
    recorded=samples(out/"ue.log")
    results,errors={},[]
    for stage in STAGES:
        data=recorded[stage]
        blocks=(out/"game"/(stage+".blocks")).read_text()
        wet={(int(x),int(z)) for x,z in re.findall(r"^(-?\d+) 151 (-?\d+) Block\{minecraft:water\}",blocks,re.M)}
        missing=wet-set(data)
        if missing:
            errors.append(f"{stage}: missing {sorted(missing)}")
        clean={p:s for p,s in data.items() if p in wet}
        if set(data)-wet:
            errors.append(f"{stage}: extra surfaces {sorted(set(data)-wet)}")
        mismatch=0
        rest=0
        for (x,z),cell in clean.items():
            for d,(dx,dz) in enumerate(DIR):
                other=clean.get((x+dx,z+dz))
                edge=cell["edges"][d]
                slot=(cell["links"]>>(2*d))&3
                if slot and other:
                    back=(other["links"]>>(2*(d^1)))&3
                    mismatch+=int(slot!=other["page"]+1 or back!=cell["page"]+1 or
                                  cell["group"]!=other["group"] or edge!=other["edges"][d^1] or
                                  cell["slope"][d]!=other["slope"][d^1])
                else:
                    mismatch+=edge[d//2]!=0
                if z==-3 and x<=-4:
                    rest=max(rest,math.hypot(*edge))
        if mismatch or rest:
            errors.append(f"{stage}: mismatched {mismatch}, drift {rest}")
        runs={}
        rmse={}
        for n in (0,2,4,8,16):
            squared=[]
            for cell in clean.values():
                # Off-grid locations. The 8x8 centre lattice coincides with
                # the 16-subdivision vertices and would yield a false zero.
                for a in range(19):
                    for b in range(19):
                        x,z=(a+.5)/19,(b+.5)/19
                        squared.append(math.dist(interpolate(cell,x,z,n),velocity(cell,x,z))**2)
            rmse[n]=math.sqrt(sum(squared)/max(1,len(squared)))
            for label,x,z,goal in (("left",-2.55,.2,(1,0)),("right",-2.55,.8,(1,0)),
                                   ("bend",-4.65,-5.5,(0,-4)),
                                   ("shoalNW",-6.53,5.08,(-9,3)),("shoalSW",-6.53,5.92,(-9,7)),
                                   ("shoalNE",-6.12,5.08,(-4,3)),("shoalSE",-6.12,5.92,(-4,7))):
                if (label=="right" and stage in ("channel","blocked")) or (label=="left" and stage=="rightOnly"):
                    continue
                try:
                    path=trace(clean,x,z,n,goal)
                    if label in ("left","right"):
                        side=-1 if label=="left" else 1
                        if not any(math.floor(a)==-1 and math.floor(b)==side for a,b in path):
                            raise ValueError("wrong branch")
                    runs[label+str(n)]=path
                except ValueError as exc:
                    errors.append(f"{stage} {label}{n}: {exc}")
        results[stage]=dict(rmse=rmse,cells={f"{x},{z}":v for (x,z),v in clean.items()},paths=runs,
                            wet=len(wet),matched=len(clean),mismatch=mismatch,rest=rest)
        print(stage,"wet",len(wet),"matched",len(clean),"paths",len(runs),"mismatch",mismatch,"rest",rest)
    (out/"channels.json").write_text(json.dumps(dict(results=results,errors=errors),indent=1))
    for error in errors:
        print(error)
    return not errors


if __name__=="__main__":
    sys.exit(0 if check(Path(sys.argv[1])) else 1)
