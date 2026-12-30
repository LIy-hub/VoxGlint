"""Replay physical candidates using the native C++ kernel."""
import sys,json,math,subprocess
from pathlib import Path
from check_flow_channel import trace,STAGES,DIR

def graph(cells):
    index={k:i for i,k in enumerate(cells)}
    rows=[]
    for (x,z,l),(bed,h,s,v,w,f,links) in cells.items():
        to=[index.get((x+a,z+b,((links>>(2*d))&3)-1),-1) for d,(a,b) in enumerate(DIR)]
        rows.append([x,z,l,bed,h,s,int(f),v,w,*to])
    for i,row in enumerate(rows):
        for d,j in enumerate(row[9:]):
            if j>=0 and rows[j][9+(d^1)]!=i: raise ValueError("nonreciprocal edge")
    return rows

def inputs(data):
    tests={}
    for k in ('neck','stress'):
        n=16 if k=='neck' else 64
        tests[k]=graph({(x,z,0):(0,.5,.1 if x==0 else -.1 if x==n-1 else 0,.2,0,x in (0,n-1),85)
              for x in range(n) for z in range(4 if n==16 else 64) if (not 20<=x<44 or 16<=z<48) and (n==64 or not 5<=x<11 or z in (1,2))})
    tests['lake']=graph({(x,z,0):(x/16,1-x/16,0,0,0,False,85) for x in range(12) for z in range(8)})
    tests['sealed']=graph({(x,0,0):(0,.5,.1 if x==0 else 0,0,0,False,85) for x in range(3)})
    tests['layers']=graph({(x,z,l):(3*(1-l),.5,(.1 if x==0 else -.1 if x==7 else 0) if not l+z else 0,
        0 if l+z else .2,0,False,85*(1+l)) for x in range(8) for z in (0,2) for l in range(2)})
    for k in STAGES:
        cells={}
        for key,c in data[k]['cells'].items():
            x,z=map(int,key.split(','))
            s={(-3,0):.16,(1,0):-.16,(-5,-6):.08,(0,-4):-.08}.get((x,z),0)
            v,w=[a*(.12+.73*c['strength']/255) for a in c['raw']]
            cells[x,z,c['page']]=(0,c['height']/64-151,s,v,w,bool(c['flags']&16) or (x,z)==(1,0),c['links'])
        tests[k]=graph(cells)
    return tests

def replay(data,rows,raw):
    decoded={}
    def unpack(v): return [(((int(v)>>(6*d))&63)-31)/31 for d in range(4)]
    changes=0
    for row,r in zip(rows,raw):
        x,z=row[:2]
        c=data['cells'][f'{x},{z}']
        edges=list(zip(unpack(r[1]),unpack(r[2])))
        changes+=edges!=list(map(tuple,c['edges']))
        decoded[x,z]=dict(links=c['links'],edges=edges)
    failures=[]
    total=0
    for name,path in data['paths'].items():
        if not name.endswith('0'): continue
        total+=1
        try:
            route=trace(decoded,*path[0],0,tuple(map(math.floor,path[-1])))
            if name in ('left0','right0'):
                side=-1 if name=='left0' else 1
                if not any(math.floor(x)==-1 and math.floor(z)==side for x,z in route):
                    raise ValueError('wrong branch')
        except ValueError as exc:
            failures.append(name+' '+str(exc))
    return dict(total=total,failures=failures,changed_cells=changes)

def run(exe,folder,out):
    out.mkdir(parents=True,exist_ok=True)
    base=json.loads((folder/'channels.json').read_text())
    if base['errors']: raise ValueError(base['errors'])
    data=base['results']
    cases=inputs(data)
    tests=[(k,m,n,hz) for k in cases for m in range(3)
           for n in ([4,16,64,128,256] if m==1 and k=='stress' else
                     [4,16,64,128] if m==1 and k in ('neck','both') else [64])
           for hz in ([20,40,60,120] if m==2 and k in ('neck','both') else [40])]
    tests.append(('both',2,64,40))
    lines=[]
    for i,(k,m,n,hz) in enumerate(tests):
        lines.append(f'{i} {len(cases[k])} {m} {n} {6*hz} {1/hz}')
        lines.extend(' '.join(map(str,row)) for row in cases[k])
    wire='\n'.join(lines)+'\n'
    (out/'models.in').write_text(wire)
    res=subprocess.run([exe],input=wire,text=True,capture_output=True,check=True)
    (out/'models.out').write_text(res.stdout)
    lines=iter(res.stdout.splitlines())
    results={}
    for t,(k,m,n,hz) in enumerate(tests):
        head=next(lines).split()
        if int(head[0])!=t: raise ValueError('order')
        rows=cases[k]
        raw=[list(map(float,next(lines).split())) for _ in rows]
        if not all(math.isfinite(v) for r in raw for v in r): raise ValueError('nonfinite')
        r=dict(zip('feasible iterations caps steps lost rejected_sink max_level_change volume_error max_step_residual ms converged'.split(),map(float,head[1:])))
        if not r['feasible']: r['converged']=0
        residual=[]; quantized=[]; wall=reverse=0; drift=0.
        display={}
        for i,row in enumerate(rows):
            display[','.join(map(str,row[:3]))]=[int(raw[i][1]),int(raw[i][2]),raw[i][0]]
        for i,row in enumerate(rows):
            q=raw[i][4:8]
            residual.append(sum(q)+raw[i][3]-row[5])
            if row[2] or (k=='layers' and row[1]==2) or k=='lake' or row[1]==-3:
                drift=max(drift,*map(abs,raw[i][8:]))
            display_q=0.
            for d,j in enumerate(row[9:]):
                if j>=0:
                    code=((int(raw[i][1+d//2])>>(6*d))&63)-31
                    bed=max(row[3],rows[j][3])
                    h=.5*(max(0.,raw[i][0]+row[3]-bed)+max(0.,raw[j][0]+rows[j][3]-bed)) if m==2 else .5*(raw[i][0]+raw[j][0])
                    display_q+=h*(1 if d%2 else -1)*code/31.
                wall+=j<0 and abs(q[d])>1e-10
                reverse+=j>=0 and abs(q[d]+raw[j][4+(d^1)])>1e-10
            quantized.append(abs(display_q+raw[i][3]-row[5]))
        r['display_abs_sum']=sum(quantized)
        r['display_max']=max(quantized)
        r['display_p95']=sorted(quantized)[math.ceil(.95*len(quantized))-1]
        a=sorted(map(abs,residual))
        r.update(p95=a[math.ceil(.95*len(a))-1],maximum=a[-1],abs_sum=sum(a),net=sum(residual),
                 wall=wall,reverse=reverse,drift=drift,min_depth=min(v[0] for v in raw))
        if m!=2: r['volume_error']=sum(residual)*6
        if k=='neck':
            for label,x in [('wide',2),('narrow',7),('exit',12)]:
                ids=[i for i,row in enumerate(rows) if row[0]==x]
                q=sum(raw[i][5] for i in ids)
                area=sum((raw[i][0]+raw[rows[i][10]][0])*.5 for i in ids)
                r[label]=dict(q=q,area=area,u=q/area)
        if k in STAGES: r.update(replay(data[k],rows,raw))
        key=f'{k}-m{m}-i{n}-{hz}'
        if key in results:
            r['reload_identical']=all(v==results[key][a] for a,v in r.items() if a!='ms')
            key+='-reload'
        if k in STAGES and hz==40 and n==64:
            (out/(key+'.packed.json')).write_text(json.dumps(display))
        results[key]=r
        print(key,round(a[-1],6),round(r['max_level_change'],5),len(r.get('failures',[])),round(r['ms'],4))
    (out/'numerical.json').write_text(json.dumps(results,indent=2))
    for key,r in results.items():
        if r['wall'] or r['reverse'] or r['drift']>1e-8 or r['min_depth']<0 or r['lost']>1e-8:
            raise ValueError(f'physical isolation or stability failure {key}')
        if bool(r['feasible'])==(key=='sealed-m1-i64-40'):
            raise ValueError('unexpected feasibility '+key)
        if key in [k+'-m0-i64-40' for k in STAGES] and r['changed_cells']:
            raise ValueError('M0 native field mismatch '+key)
    if not results['both-m2-i64-40-reload']['reload_identical']:
        raise ValueError('reload was not deterministic')
    pressure=results['neck-m1-i64-40']
    if results['stress-m1-i4-40']['converged'] or not pressure['converged']:
        raise ValueError('iteration cap or residual threshold misreported')
    if pressure['maximum']>1e-7 or abs(pressure['narrow']['u']/pressure['wide']['u']-2)>1e-6:
        raise ValueError('constriction reference failed')

if __name__=='__main__':
    run(*map(Path,sys.argv[1:]))
