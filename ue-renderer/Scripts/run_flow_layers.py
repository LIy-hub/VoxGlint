"""Physical-layer isolation and timed solver activation in two real MC channels."""
import json
import math
from pathlib import Path
import statistics
import sys

import run_fluid_ripple_live as live
from run_flow_models import Lab
from report_flow_models import distribution, read

ORDER = ((-1,0,1,2),(1,2,-1,0),(2,1,0,-1))


class StackLab(Lab):
    def sample(self, scene, both=False, picture=False):
        for model in (0,1,2):
            key=f'{scene}-m{model}'
            self.run_case(key,model,1,55,stack=both)
            (self.out/'field.csv').rename(self.out/(key+'.field.csv'))
            if picture:
                self.settle(1)
                live.request_capture(self.out, key)
                live.wait_image(self.out/(key+'.png'))

    def exercise(self):
        (self.game/'flow.audit').touch()
        self.intervals={}
        self.settle(4)
        for scene in ('channel','rightOnly','both'):
            self.scene(scene)
            self.settle(4)
        self.sample('before')
        self.scene('stackBuild')
        self.settle(5)
        self.sample('bottom', True, True)
        self.scene('stackCamera')
        self.settle(3)
        self.sample('top', True, True)
        self.scene('stackReturn')
        self.settle(4)
        self.run_case('warm',0,120,55,stack=True)
        conflicts=self.out/'competition.log'
        if conflicts.exists():conflicts.rename(self.out/'warmup-competition.log')
        for i,order in enumerate(ORDER):
            for attempt in range(5):
                labels=[]
                for model in order:
                    key=f'run{i}-m{model}'
                    self.run_case(key,model,240,55,stack=True)
                    labels.append(key)
                if not conflicts.exists():break
                rejected=self.out/f'discarded-run{i}-attempt{attempt}'
                rejected.mkdir()
                conflicts.rename(rejected/conflicts.name)
                for key in labels:
                    for suffix in ('.csv','.completed.csv'):
                        (self.out/(key+suffix)).rename(rejected/(key+suffix))
                (rejected/'intervals.json').write_text(json.dumps({k:self.intervals.pop(k) for k in labels}))
            else:raise ValueError("could not isolate timer")
        self.scene('stackDrain')
        self.settle(5)
        self.sample('after')
        (self.out/'complete.json').write_text(json.dumps(self.intervals))


def report(out, reference):
    times=json.loads((out/'complete.json').read_text())
    gpu=[r.split(',') for r in (out/'gpu.csv').read_text().splitlines()]
    log=(out/'ue.log').read_text(encoding='utf8',errors='replace')
    if 'fpsLimit=0 (0=unlimited), vsync=off' not in log or any(
            'UE effective frame limit:' in l and 'limit: 0 ' not in l for l in log.splitlines()):
        raise ValueError("unexpected frame cap")
    resolution={(v["preset"],v["input_width"],v["input_height"],v["output_width"],v["output_height"])
                for v in read(out/'perf.csv')}
    if resolution!={('High','1920','1080','2560','1440')}:raise ValueError(resolution)
    if (out/'competition.log').exists():raise ValueError('timer contamination')
    errors=[]
    fields={}
    def mask(v):
        return sum(1<<i for i in range(4) if (int(v)>>(2*i))&3)
    for m in (0,1,2):
        for scene in ('before','bottom','top','after'):
            key=f'{scene}-m{m}'
            rows=read(out/f'{key}.field.csv')
            count=107 if scene in ('bottom','top') else 55
            if len(rows)!=count:errors.append(key+' wrong size')
            pages={(int(v['x']),int(v['z']),int(v['page'])):v for v in rows}
            if len(pages)!=len(rows):errors.append(key+' two layers share a page at the same XZ')
            if any(int(v['page']) not in (0,1) or not math.isfinite(float(v['h'])) for v in rows):
                raise ValueError(key+' invalid page or depth')
            lower=sum(int(v['page']) for v in rows)
            if lower!=(52 if count==107 else 0):errors.append(key+' unexpected lower page count '+str(lower))
            diffs=[]
            for deck,variant in ((151,'both'),(161,'blocked')):
                if deck==161 and count==55:continue
                source={(v["x"],v["z"]):v for v in read(reference/f'{variant}-m{m}.field.csv')}
                for (x,z,page),v in pages.items():
                    if int(v['deck'])!=deck:continue
                    r=source.pop((str(x),str(z)),None)
                    if not r or any(v[k]!=r[k] for k in ('vx','vz','slope')) or abs(float(r['h'])-float(v['h']))>1.e-6:
                        diffs.append([x,z,deck,'velocity/depth'])
                    if r and (mask(r['links'])!=mask(v['links']) or int(v['height'])!=int(r['height'])+
                              ((deck-151)*64 if int(r['height']) else 0)):
                        diffs.append([x,z,deck,'geometry'])
                    for d,(dx,dz) in enumerate(((-1,0),(1,0),(0,-1),(0,1))):
                        target=((int(v['links'])>>(2*d))&3)-1
                        if target<0:continue
                        other=pages.get((x+dx,z+dz,target))
                        if not other or other['deck']!=v['deck'] or ((int(other['links'])>>(2*(d^1)))&3)!=page+1:
                            diffs.append([x,z,deck,'wrong deck or reverse link'])
                if source:errors.append(key+' missing '+str(len(source)))
            fields[key]=dict(wet=len(rows),lower=lower,differences=diffs)
            if diffs:errors.append(key+' differences '+str(diffs[:3]))
    stats={}
    for m in (-1,0,1,2):
        for run in range(3):
            key=f'run{run}-m{m}'
            allrows=read(out/f'{key}.csv')
            if [int(r['frame']) for r in allrows]!=list(range(240)):raise ValueError(key+" truncation")
            rows=allrows[48:]
            complete=[r for r in read(out/f'{key}.completed.csv') if int(r['observed_frame'])>=48]
            lo,hi=times[key]
            if len(complete)<183 or any(int(r['observed_frame'])>=240 or not 0<float(r['gpu_ms'])<10000
                                        for r in complete):errors.append(key+' GPU samples')
            if any(not all(math.isfinite(float(v)) for v in r.values()) for r in rows):
                raise ValueError(key+' nonfinite frame')
            if max(float(row[1]) for row in gpu[lo:hi] if len(row)==5)>=80:
                raise ValueError(key+' thermal guard')
            stats[key]={k:distribution([float(r[k]) for r in rows])
                        for k in ('frame_ms','game_ms','render_ms','texture_mib')}
            stats[key]['gpu_ms']=distribution([float(r['gpu_ms']) for r in complete])
            stats[key]['device_mib']=distribution([float(v[-1]) for v in gpu[lo:hi] if len(v)==5])
            stats[key]['bytes']=sum(int(r['bytes']) for r in rows)
            for r in rows:
                i=int(r['frame'])
                dual=(i//12)%2
                if int(r['dual'])!=dual:errors.append(key+' schedule')
                if (int(r['caps']) or float(r['lost'])>0 or float(r['refused_sink'])>1.e-7 or int(r['converged'])!=1):
                    errors.append(key+' caps, lost time, source or residual')
                dirty=m>=0 and i%12==0
                if int(r['bytes'])!=(294912 if dirty or m==2 else 0) or dirty!=(float(r['build_ms'])>0):
                    errors.append(key+' upload or build')
                if m==2 and dirty and not (float(r['reset_m3'])*(1 if dual else -1)>0):
                    errors.append(key+' missing receiver domain volume')
            if m>=0:
                for dual in (0,1):
                    changed=[r for r in rows if int(r['frame'])%12==0 and int(r['dual'])==dual]
                    stats[key]['cpu_add' if dual else 'cpu_drop']=distribution([
                        float(r['build_ms'])+float(r['solve_upload_ms']) for r in changed])
    result={}
    for m in (-1,0,1,2):
        runs=[stats[f'run{run}-m{m}'] for run in range(3)]
        result[m]={k:dict(median=statistics.median(t[k]['p50'] for t in runs),
                          p95=statistics.median(t[k]['p95'] for t in runs),peak=max(t[k]['high'] for t in runs))
                   for k in runs[0] if k!='bytes'}
        print(m,{k:[round(n,4) for n in r.values()] for k,r in result[m].items() if k in ('gpu_ms','frame_ms','cpu_add','cpu_drop')})
    (out/'stack-analysis.json').write_text(json.dumps(dict(errors=errors,fields=fields,summary=result,runs=stats),indent=2))
    if errors:raise ValueError(errors[:6])


if __name__=='__main__':
    if len(sys.argv)==4 and sys.argv[1]=='--check':
        report(*map(Path,sys.argv[2:]))
    else:
        i=sys.argv.index('--reference')
        reference=Path(sys.argv[i+1])
        del sys.argv[i:i+2]
        if not (reference/'blocked-m2.field.csv').is_file():raise FileNotFoundError(reference)
        args=live.arguments()
        if args.mc_only or args.with_fft:raise ValueError('requires UE and FFT off')
        args.flow_lab=True
        trial=StackLab(args)
        trial.run()
        report(trial.out, reference)
