"""GPU scalar transport through decoded MC geometry. Never time these readbacks."""
import json
import math
from pathlib import Path
import sys
import run_fluid_ripple_live as live

TESTS={
    "dye3lower":("lower",48),
    "dye3upper":("upper",48),
    "dye3wall":("wall",48),
    **{f"dye{m}":("seed",72) for m in range(4)},
    "dye3fine":("seed",143),
    "dye3still":("still",72),
    "dye3turn":("bend",105),
    "dye3blocked":("seed",72),
    "dye3camera":("seed",72),
    "dye3fork":("split",105),
    "dye3straight":("line",60),
    "dye3counter":("opposing",60),
}

def check(out):
    results={}
    errors=[]
    gate=[]
    zones={}
    passive={}
    for line in (out/'ue.log').read_text(encoding='utf8',errors='replace').splitlines():
        if "TransportZones " in line:
            label,frame,*row=line.split("TransportZones ")[1].split()
            left,right,uniform,contact,dx=map(float,row)
            if not all(math.isfinite(x) and x>=0 for x in (left,right,uniform,contact,dx)) or dx==0:
                raise ValueError(label+" invalid spatial readback")
            if len(zones.setdefault(label,[]))!=int(frame): raise ValueError(label+" zone order")
            zones[label].append(dict(left=left,right=right,uniform=uniform,contact=contact,dx=dx))
        if "TransportGate " in line:
            frame,group,mass,age=line.split("TransportGate ")[1].split()
            gate.append([int(frame),int(group),float(mass),float(age)])
        if "TransportTrace " not in line or "dye3exchange " in line: continue
        label,frame,*row=line.split("TransportTrace ")[1].split()
        mass,x,z,leak,lower,age,peak=map(float,row)
        if label.startswith("froth3passive"):
            if len(passive.setdefault(label,[]))!=int(frame): raise ValueError(label+" order")
            if not 0<=peak<=1 or not (math.isfinite(mass) and 0<=leak<=mass): errors.append(line)
            # Other water far outside the isolated trough may have natural
            # sources in the same 48 m page. Only count the connected channel.
            passive[label].append(mass-leak)
            continue
        if not all(map(math.isfinite,(mass,x,z,leak,lower,age,peak))) or mass<=0:
            errors.append(line)
            continue
        results.setdefault(label,[]).append(dict(frame=int(frame),mass=mass,x=x/mass,z=z/mass,
            leak=leak,lower=lower/mass,age=age/mass,peak=peak))
    (out/"zones.json").write_text(json.dumps(dict(samples=zones,passive=passive),indent=1))
    stats={}
    for stage in ("straight","counter","quiet"):
        name="froth3passive"+stage
        z=zones.get(name,[])
        if len(z)!=60 or len(passive.get(name,[]))!=60: errors.append(name+" missing passive frames")
        elif stage=="quiet" and max(passive[name])!=0: errors.append("source in quiet pool")
        elif stage=="straight" and (max(r["uniform"] for r in z)>0 or passive[name][-1]<=0):
            errors.append("source in mid-channel or missing downstream positive control")
        elif stage=="counter" and z[-1]["contact"]<=0: errors.append("no compression source")
    for k in ("left","right"):
        if max((r[k] for r in zones.get("dye3fork",[])),default=0)<.005: errors.append(k+" branch dry")
    if any(r["right"] for r in zones.get("dye3blocked",[])): errors.append("sealed branch")

    (out/'exchange.json').write_text(json.dumps(gate,indent=1))
    foreign=[n for n,g,m,a in gate if g>1]
    if (len(gate)!=240 or [r[0] for r in gate]!=list(range(240)) or not foreign
        or gate[5][1]!=1 or not gate[5][2]>0 or not gate[5][3]>0
        or any(not (math.isfinite(m) and math.isfinite(a) and m>=0 and a>=0) for n,g,m,a in gate)
        or any(g!=1 for n,g,m,a in gate[-5:])
        or any(m or a for n,g,m,a in gate[next((i for i,g,m,a in gate if g!=1),len(gate)):])):
        errors.append('exchange lost its positive control or leaked after replacement')
    for m in (2,3):
        key=f'froth{m}'
        foam=results.get(key,[])
        if len(foam)!=60 or any(r['peak']>1 or r['peak']<0 for r in foam):
            errors.append(key+' incomplete or unbounded')
        for t in (4,22,44):
            if not (out/f'{key}-{t:02}.png').is_file(): errors.append(key+' missing photo')
    if len(results.get('froth2',[]))==len(results.get('froth3',[]))==60:
        if max(abs(a['mass']-b['mass']) for a,b in zip(results['froth2'],results['froth3']))>.005:
            errors.append('age affected foam mass')
    for label,(seed,n) in TESTS.items():
        a=results.get(label,[])
        if [r['frame'] for r in a]!=list(range(n)):
            errors.append(f"{label} incomplete {len(a)}/{n}")
            continue
        dt=.025 if label.endswith('fine') else .05
        dx=a[-1]['x']-a[0]['x']
        dz=a[-1]['z']-a[0]['z']
        ratio=a[-1]['mass']/a[0]['mass']
        exact=math.exp(-.88*(n-1)*dt)
        age=a[-1]['age']
        stats[label]=dict(dx=dx,dz=dz,remaining=ratio,decay_only=exact,age=age,
            peak0=a[0]['peak'],peak=a[-1]['peak'],lower=a[-1]['lower'],leak=max(r['leak'] for r in a))
        print(label, *(round(x,5) for x in (dx,dz,ratio,age,a[-1]['lower'])),flush=True)
        if any(r['leak'] or r['peak']>1 or r['peak']<0 for r in a):
            errors.append(label+' escaped or exceeded bounds')
        if seed in ('still','upper','lower','wall') or label=='dye0':
            if math.hypot(dx,dz)>.015 or abs(ratio/exact-1)>.04: errors.append(label+' rest or decay')
        if seed=='seed' and label!='dye0' and dx<.1: errors.append(label+' no flow')
        if seed in ("line","opposing") and (dx<=.1 or abs(dz)>.03): errors.append(label+" straight drift")
        zone=zones.get(label,[])
        if len(zone)!=n: errors.append(label+" missing spatial readback")
        else:
            for r,b in zip(a,zone):
                r["integral"]=r["mass"]*b["dx"]**2
            stats[label]["integral"]=[a[0]["integral"],a[-1]["integral"]]
            stats[label]["half_life"]=next((r["frame"]*dt for r in a if r["mass"]<=a[0]["mass"]*.5),None)
        if seed=='bend' and (dz<.3 or dx<.15): errors.append(label+' failed turn')
        if seed=='lower' and min(r['lower'] for r in a)<.9999: errors.append(label+' wrong pond')
        if seed=='upper' and any(r['lower'] for r in a): errors.append(label+' lower leakage')
        if label[3]=='3' and abs(age-(n-1)*dt)>.16: errors.append(label+' age drift')
        if label[3]!='3' and age: errors.append(label+' unexpected age')
    for label,base,max_dist in (('dye2','dye3',.01),('dye3fine','dye3',.08),('dye3camera','dye3',.01)):
        if not {label,base}<=stats.keys(): continue
        if math.hypot(*(stats[label][k]-stats[base][k] for k in ('dx','dz')))>max_dist:
            errors.append(label+' centroid mismatch')
    camera=results.get("dye3camera",[])
    steady=results.get("dye3",[])
    if (len(camera)==len(steady)==72 and
            max(math.hypot(a["x"]-b["x"],a["z"]-b["z"]) for a,b in zip(camera,steady))>.01):
        errors.append("rotation changed path during replay")
    (out/"transport.json").write_text(json.dumps(results,indent=1))
    (out/'transport-checks.json').write_text(json.dumps(dict(stats=stats,errors=errors),indent=1))
    if errors: raise ValueError(errors[:15])

class Tracers(live.Trial):
    def pulse(self,label):
        source,n=TESTS[label]
        x,y,z=live.POINTS[source]
        request=self.out/'wave-request.txt'
        live.publish(request,f"{label} {x} {y} {z} 1 {n}\nfocus {x} {y} {z}\n")
        if label=="dye3camera":
            self.wait("camera turn",(self.out/"turn.flag").exists,15)
            self.scene("scalarAway")
            self.wait("camera return",(self.out/"return.flag").exists,15)
            self.scene("scalarReturn")
            if (self.out/(label+".json")).exists(): raise ValueError("camera not moved during pulse")
        path=self.out/(label+".json")
        self.wait(label,lambda:path.exists() and path.read_bytes().rstrip().endswith(b"}"),100)
        r=json.loads(path.read_text(encoding="utf-8-sig"))
        if r['fft'] or not r['active'] or r['samples']['focus']['group']!=1 or r['frames']!=n:
            raise ValueError((label,r))
        print('captured',label,flush=True)

    def exchange(self):
        self.scene("open")
        self.ready("Open",opened=True)
        live.publish(self.out/'wave-request.txt',"dye3exchange .5 151.875 .5 1 240\nfocus .5 151.875 .5\n")
        self.wait("water pulse seeded",(self.out/'seeded.flag').exists,20)
        self.scene("swap")
        self.wait("honey reached the resident geometry",(self.out/'foreign.flag').exists,35)
        self.scene('restore')
        self.wait('exchange readback',(self.out/'dye3exchange.json').exists,110)
        self.scene("seal")
        self.settle(3)
        self.ready("Closed")

    def foam(self,m):
        label=f'froth{m}'
        live.publish(self.out/'wave-request.txt',f"{label} -1.48 151.671875 -.5 1 60\nfocus -1.48 151.671875 -.5\n")
        self.wait(label,(self.out/(label+'.json')).exists,55)
        for t in (4,22,44): live.wait_image(self.out/f'{label}-{t:02}.png')

    def straight(self):
        for suffix in ("straight","counter","quiet"):
            self.scene("scalar"+suffix.title())
            self.settle(3)
            if suffix!="quiet":
                source="line" if suffix=="straight" else "opposing"
                live.POINTS[source]=(-4.45,151.75,.5)
                self.pulse("dye3"+suffix)
            label="froth3passive"+suffix
            live.publish(self.out/'wave-request.txt',f"{label} -4.45 151.75 .5 1 60\nfocus -4.45 151.75 .5\n")
            self.wait(label,(self.out/(label+".json")).exists,45)

    def exercise(self):
        (self.game/'flow.audit').touch()
        self.ready("initial",quiet=True)
        self.exchange()
        live.POINTS.clear()
        live.POINTS.update(lower=(-4.5,151.875,-.5),upper=(-4.5,161.875,-.5),wall=(-.18,151.875,.5))
        for label in ("dye3lower","dye3upper","dye3wall"): self.pulse(label)
        live.POINTS.clear()
        live.POINTS.update(seed=(-1.48,151.671875,-.5),split=(-1.5,151.765625,.5),still=(-4.5,151.875,-2.5),bend=(-2.55,151.64,-5.62))
        for stage in ('channel','rightOnly','both','blocked'):
            self.scene(stage)
            self.settle(4)
            if stage not in ('both','blocked'): continue
            for i in range(25):
                s=self.probe(f"ready{stage}{i}",source="seed")['samples']
                if all(v['group']==1 for v in s.values()): break
                self.settle(.5)
            else: raise ValueError("test area unavailable")
            for label,(seed,_) in TESTS.items():
                if seed in live.POINTS and label.endswith('blocked')==(stage=='blocked'): self.pulse(label)
            if stage=='both':
                self.scene("scalarDetail")
                self.settle(3)
                self.foam(2)
                self.foam(3)
                self.settle(.45)
        self.straight()

if __name__=='__main__':
    if len(sys.argv)==3 and sys.argv[1]=='--check':
        check(Path(sys.argv[2]))
    else:
        args=live.arguments()
        if args.mc_only or args.with_fft: raise ValueError("requires D3D12 without FFT")
        args.flow_map=args.flow_audit=args.transport=True
        trial=Tracers(args)
        trial.run()
        check(trial.out)
