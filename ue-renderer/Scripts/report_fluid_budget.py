"""Paired whole-frame budgets on two different real MC fixtures."""
import csv, json, statistics, sys
from pathlib import Path
from report_flow_models import distribution
from run_fluid_budget import verify_settings

TIMES=('game_ms','render_ms','gpu_ms','frame_ms','texture_mib')
STAGES=('both','mixedBudget')
MODES=('baseline','f3','f43','compat','flow','foam','falls','impacts','mixed','age')

def pairs(folder):
    stats={}
    for trial in sorted(folder.glob('*/accepted.json')):
        run=trial.parent
        test=json.loads(trial.read_text())
        mode=test["mode"]
        if mode not in MODES:raise ValueError(mode)
        number=int(run.name.split('-')[0])
        if number in stats.setdefault(mode,{}):raise ValueError("duplicate "+run.name)
        batches=json.loads((run/'measured.json').read_text())
        temperatures=[line.split(',') for line in (run/'gpu.csv').read_text().splitlines()]
        data={}
        for stage in STAGES:
            key=batches[stage]
            if (run/(key+"-competition.log")).exists():raise ValueError("contended "+key)
            with (run/(key+".settings.csv")).open(encoding="utf-8-sig",newline="") as stream:
                verify_settings({v["key"]:int(v["value"]) for v in csv.DictReader(stream)},mode)
            with (run/(key+'.csv')).open(encoding='utf-8-sig',newline='') as f:
                seq=list(csv.DictReader(f))
            if len(seq)!=240:raise ValueError("incomplete")
            values={k:distribution([float(v[k]) for v in seq[40:]]) for k in TIMES if k!="gpu_ms"}
            with (run/(key+'.completed.csv')).open(encoding='utf-8-sig',newline='') as f:
                samples=[v for v in csv.DictReader(f) if 40<=int(v['observed_frame'])<240]
            if len(samples)<190 or any(int(v["disjoint"]) for v in samples):
                raise ValueError("GPU frames missing")
            values["gpu_ms"]=distribution([float(v["gpu_ms"]) for v in samples])
            if values["gpu_ms"]["low"]<=0:raise ValueError("invalid GPU time")
            start,end=batches[key]
            values["device_mib"]=distribution([float(row[-1]) for row in temperatures[start:end] if len(row)==5])
            values["temp"]=distribution([float(row[1]) for row in temperatures[start:end] if len(row)==5])
            values["key"]=key
            if values["temp"]["high"]>=80:raise ValueError("thermal guard")
            data[stage]=values
        stats[mode][number]=dict(info=test,results=data)
    for attr in ("jar","fixture","instrument"):
        if len({v["info"][attr] for runs in stats.values() for v in runs.values()})!=1:
            raise ValueError("paired inputs inconsistent: "+attr)
    groups={}
    for mode,runs in stats.items():
        bucket=mode if mode in ("baseline","f3","f43") else "candidate"
        groups.setdefault(bucket,set()).update(v["info"]["binary"] for v in runs.values())
    if any(len(g)!=1 for g in groups.values()) or len(set().union(*groups.values()))!=len(groups):
        raise ValueError("mismatched builds")
    return stats

def evaluate(folder):
    measured=pairs(folder)
    reference=set(measured["baseline"])
    if len(reference)<3:raise ValueError("need 3 independent repetitions")
    for key,block in measured.items():
        if set(block)!=reference or len(set(r["info"]["binary"] for r in block.values()))!=1:
            raise ValueError(key+" inconsistent build or missing replay")
    def record(mode,n,s,key,stat):
        return measured[mode][n]['results'][s][key][stat]
    result={}
    for scene in STAGES:
        rows={}
        for mode in measured:
            row={}
            for metric in TIMES+('device_mib','temp'):
                for stat in ('p50','p95','high'):
                    group=[record(mode,n,scene,metric,stat) for n in sorted(reference)]
                    delta=[record(mode,n,scene,metric,stat)-record('baseline',n,scene,metric,stat)
                           for n in sorted(reference)]
                    step=[record(mode,n,scene,metric,stat)-record('f43',n,scene,metric,stat)
                          for n in sorted(reference)]
                    row[metric+'_'+stat]=dict(value=statistics.median(group),minimum=min(group),maximum=max(group),
                        delta=statistics.median(delta),paired=delta,since_f43=statistics.median(step))
            rows[mode]=row
        result[scene]=rows
    (folder/'report.json').write_text(json.dumps(dict(summary=result,raw=measured),indent=1))
    body=['''<!doctype html><html lang="zh-CN"><meta charset="utf-8"><title>流体框架 · 整帧对照</title>
    <style>body{max-width:1230px;margin:52px auto;padding:0 20px;background:#f1f6f6;color:#122933;font:15px/1.75 "Microsoft YaHei"}
    img{width:100%;display:block}p{max-width:860px}section{overflow:auto}td,th{text-align:right;padding:10px;border-bottom:1px solid #b4ced0;white-space:nowrap}
    table{border-collapse:collapse;width:100%;font-variant-numeric:tabular-nums}th:first-child,td:first-child{text-align:left}
    h1{font-size:36px}a,small{color:#08766b}article{display:grid;grid-template-columns:1fr 1fr;gap:18px}</style>
    <small>VOXGLINT　/　RTX 3060　/　UE 5.8 D3D12　/　High　/　1920×1080 → 2560×1440</small>
    <h1>开启增强后还剩多少时间</h1>
    <p>同一组渲染器改动中依次撤去流体阶段，保持其他视觉功能一致。每轮对照运行独立客户端。每个机位丢弃预热及前 40 帧，统计 200 个连续游戏帧及该窗口内读到的所有已完成 GPU 帧（异步延迟，条数见原始记录），时间均为 ms。表内为各轮中位数与 P95 的跨轮中位数，差值先在同轮配对，再取中位数。</p>''']
    for stage,title in [('both','双支与 S 弯'),('mixedBudget','水幕、气泡柱、隔层、蜂蜜和原有岩浆')]:
        body.append('<h2>'+title+'</h2>')
        rows=result[stage]
        f=rows['f43']
        body.append(f"<p>按 0.80 / 1.20 ms 总增量扣除 F4.3 后，GPU 估算余量 {0.8-f['gpu_ms_p50']['delta']:.3f} / {1.2-f['gpu_ms_p95']['delta']:.3f} ms。负增量可能是测量波动，不当作可保证的额度。</p>")
        body.append('<section><table><tr><th>构建</th><th>GT</th><th>RT</th><th>GPU</th><th>整帧</th><th>GPU 相对原始</th><th>纹理中位 / 峰 MiB</th><th>整卡峰 MiB</th></tr>')
        def pair(row,key,fld='value'):
            return ' / '.join(f"{row[key+'_'+name][fld]:.3f}" for name in ('p50','p95'))
        for mode in MODES:
            if mode not in rows:continue
            row=rows[mode]
            values=''.join('<td>'+pair(row,k)+'</td>' for k in TIMES[:4])
            body.append(f"<tr><td>{mode}</td>{values}<td>{pair(row,'gpu_ms','delta')}</td><td>{row['texture_mib_p50']['value']:.0f} / {row['texture_mib_high']['maximum']:.0f}</td><td>{row['device_mib_high']['maximum']:.0f}</td></tr>")
        body.append('</table></section><article>')
        for mode in ('baseline','mixed'):
            if mode not in rows:continue
            path=next(folder.glob(f'{min(reference)}-{mode}-*/{stage}.png'),folder/f'{min(reference)}-{mode}'/(stage+'.png'))
            rel=path.relative_to(folder).as_posix()
            body.append(f'<div><a href="{rel}"><img src="{rel}"></a>{mode}</div>')
        body.append('</article>')
    body.append('<p>纹理读数为 UE 纹理内存，整卡含桌面和其他进程。GT 和 RT 耗时不可与 GPU 直接相加。<a href="report.json">所有读数、配对差值与温度</a></p></html>')
    (folder/'index.html').write_text(''.join(body),encoding='utf8')
    for stage,rows in result.items():
        for name,r in rows.items():
            print(stage,name,*(round(r[k]['value'],3) for k in ('gpu_ms_p50','gpu_ms_p95','frame_ms_p50','frame_ms_p95')),
                  'paired',*(round(r[k]['delta'],3) for k in ('gpu_ms_p50','gpu_ms_p95')))

if __name__=='__main__':
    evaluate(Path(sys.argv[1]))
