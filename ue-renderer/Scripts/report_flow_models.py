"""Check synchronous captures separately from timing runs. No inferred GPU results."""
import csv
import json
import math
import random
import statistics
import sys
from pathlib import Path
from check_flow_channel import STAGES

LABELS={-1:'原始流纹',0:'M0 经验',1:'M1 守恒',2:'M2 浅水'}
def read(path):
    with path.open(encoding='utf-8-sig',newline='') as stream:
        return list(csv.DictReader(stream))

def distribution(values):
    if not values or not all(map(math.isfinite, values)): raise ValueError('empty/nonfinite sample')
    ordered=sorted(values)
    return dict(n=len(ordered),p50=statistics.median(ordered),p95=ordered[math.ceil(.95*len(ordered))-1],
                low=ordered[0],high=ordered[-1])

def phase_probe(folder):
    """Compare display values in two visible streams and on dry quartz.
    Input PNGs are never modified. Returns sRGB code values, not radiance.
    """
    import numpy as np
    from PIL import Image
    regions=dict(left=(.333,.523,.373,.583),right=(.615,.526,.659,.588),
                 quartz=(.042,.324,.135,.358))
    stats={}
    for m in LABELS:
        reference=f'along-m{m}'
        blocks={k:[] for k in regions}
        for k in range(9):
            label=reference+(f'-phase{k}' if k else '')
            if m>=0 and k:
                if (folder/(reference+'.field.csv')).read_bytes()!=(folder/(label+'.field.csv')).read_bytes():
                    raise ValueError('field changed during material phase comparison '+label)
            with Image.open(folder/(label+'.png')) as frame:
                if frame.size!=(2560,1440): raise ValueError('unexpected shot size')
                a=np.asarray(frame,dtype=np.uint8)
                for key,(x0,y0,x1,y1) in regions.items():
                    s=a[round(1440*y0):round(1440*y1),round(2560*x0):round(2560*x1),:3]
                    blocks[key].append(s.astype(np.float32)@np.array([.2126,.7152,.0722],dtype=np.float32))
        stats[m]={}
        for key,frames in blocks.items():
            x=np.array(frames)
            avg=np.mean(x,axis=(1,2))
            mad=np.mean(abs(np.diff(x,axis=0)),axis=(1,2))
            stats[m][key]=dict(means=avg.tolist(),range=float(np.ptp(avg)),step_mad=mad.tolist(),
                               average_mad=float(np.mean(mad)),loop_mad=float(np.mean(abs(x[-1]-x[0]))))
    (folder/'phases.json').write_text(json.dumps(dict(regions=regions,metrics=stats),indent=2))
    return stats

def phase_gallery(body,stats):
    body.append('<h2>沿流镜头的一个材质周期</h2><p>横向拖动可同步比较九个时刻。保持各模型的水深和速度不变，以 0.64 Hz 的周期推进水材质。界面显示相对起点的秒数。末帧回到同一流纹相位。</p>')
    body.append('<input id="slider" type="range" min="0" max="8" value="0" step="1" style="width:75%" aria-label="材质相位">　<output id="seconds">0.000 s</output><div class="grid">')
    order=[2,0,-1,1]
    for k,m in zip('ABCD',order):
        body.append(f'<figure><img class="phase" src="along-m{m}.png" data-img="along-m{m}" alt="沿流 {k}"><figcaption>{k}</figcaption></figure>')
    body.append("""</div><script>
const slider=document.getElementById("slider")
slider.oninput=()=>{
  let k=Number(slider.value)
  document.getElementById("seconds").value=(k/5.12).toFixed(3)+" s"
  document.querySelectorAll("img.phase").forEach(p=>p.src=p.dataset.img+(k?"-phase"+k:"")+".png")
}
</script><details><summary>查看标签和差分</summary><section><table>
<tr><th>模型</th><th>左支均值振幅</th><th>右支均值振幅</th><th>右支帧间差</th><th>右支首尾差</th><th>石面帧间差</th></tr>""")
    for letter,m in zip("ABCD",order):
        l,r,q=stats[m]['left'],stats[m]['right'],stats[m]['quartz']
        body.append(f"<tr><td>{letter}　{LABELS[m]}</td><td>{l['range']:.2f}</td><td>{r['range']:.2f}</td><td>{r['average_mad']:.2f}</td><td>{r['loop_mad']:.2f}</td><td>{q['average_mad']:.2f}</td></tr>")
    body.append('</table></section><p>对固定屏幕窗口的 8 位 RGB 做加权。振幅为区域均值极差，差分为逐像素绝对差的均值。含时域抗锯齿、反射和环境变化，不能视为真实速度或主观质量分。<a href="phases.json">测量窗口和每帧读数</a></p></details>')

def validate(folder,numeric):
    intervals=json.loads((folder/'complete.json').read_text())
    conflicts=(folder/'competition.log').read_text().splitlines() if (folder/'competition.log').exists() else []
    log=(folder/'ue.log').read_text(encoding='utf-8',errors='replace')
    if 'fpsLimit=0 (0=unlimited), vsync=off' not in log:
        conflicts.append('Minecraft FPS cap')
    if any('UE effective frame limit:' in line and 'limit: 0 ' not in line for line in log.splitlines()):
        conflicts.append('UE FPS cap')
    gpu=[v.split(',') for v in (folder/'gpu.csv').read_text().splitlines() if v.strip()]
    perf=read(folder/'perf.csv')
    dims=sorted(set(tuple(r[k] for k in ('preset','input_width','input_height','output_width','output_height')) for r in perf))
    if dims!=[('High','1920','1080','2560','1440')]:
        conflicts.append('actual render resolution or preset')
    runs={}
    discarded=[x.name for x in sorted(folder.glob('discarded-run*-attempt*')) if x.is_dir()]
    completed=(folder/'run0-m0.completed.csv').exists()
    for m in LABELS:
        for i in range(3):
            key=f'run{i}-m{m}'
            rows=read(folder/(key+'.csv'))
            if [int(r['frame']) for r in rows]!=list(range(160)): raise ValueError(key+' missing samples')
            a,b=intervals[key]
            device=[float(row[-1]) for row in gpu[a:b] if len(row)==5]
            observations=read(folder/(key+'.completed.csv')) if completed else []
            timings={}
            for title,subset in [('steady',rows[30:100]),('dirty',rows[100:])]:
                stats={x:distribution([float(r[x]) for r in subset]) for x in
                    ('frame_ms','game_ms','render_ms','gpu_ms','solve_upload_ms','texture_mib')}
                if completed:
                    lo,hi=int(subset[0]['frame']),int(subset[-1]['frame'])
                    samples=[float(r['gpu_ms']) for r in observations if lo<=int(r['observed_frame'])<=hi]
                    if len(samples)<len(subset)*.8 or min(samples)<=0:
                        conflicts.append(key+' too few completed GPU frames')
                    stats['recent_gpu_ms']=stats['gpu_ms']
                    stats['gpu_ms']=distribution(samples)
                builds=[float(r['build_ms']) for r in subset if float(r['build_ms'])>0]
                stats['build']=distribution(builds) if builds else None
                stats['upload_bytes']=sum(int(r['bytes']) for r in subset)
                stats['steps']=int(subset[-1]['steps'])-int(rows[int(subset[0]['frame'])-1]['steps'])
                timings[title]=stats
            if 'converged' in rows[0]:
                if any(float(r['refused_sink'])>1.e-7 for r in rows): conflicts.append(key+' refused sink')
                if any(int(r['converged'])!=1 for r in rows): conflicts.append(key+' unconverged')
                if any(abs(float(r['reset_m3']))>1.e-7 for r in rows): conflicts.append(key+' reinitialization')
            for stage,n in (('steady',70),('dirty',60)):
                copies=0 if m<0 else n if m==2 else 12 if stage=='dirty' else 0
                if timings[stage]['upload_bytes']!=copies*96*192*16:
                    conflicts.append(key+' unexpected upload count')
            if float(rows[-1]['lost'])>0: conflicts.append(key+' substep cap')
            if timings['steady']['gpu_ms']['low']<=0: conflicts.append(key+' unavailable gpu')
            if m>=0 and (not timings['dirty']['build'] or timings['dirty']['build']['n']!=12):
                conflicts.append(key+' dirty pattern')
            runs[key]=dict(timings=timings,gpu_mib=distribution(device) if device else None,
                           same_gpu_samples=sum(a['gpu_ms']==b['gpu_ms'] for a,b in zip(rows[30:-1],rows[31:])),
                           initial_ms=float(rows[0]['build_ms'])+float(rows[0]['solve_upload_ms']),
                           drift=float(rows[-1]['drift']),lost=float(rows[-1]['lost']))
    fields={}
    for stage in (*STAGES,'side','along'):
        ref='both' if stage in ('side','along') else stage
        for m in range(3):
            expected=json.loads((numeric/f'{ref}-m{m}-i64-40.packed.json').read_text())
            rows=read(folder/f'{stage}-m{m}.field.csv')
            if 'links' in rows[0]:
                if not all(int(v['revision'])>0 for v in rows):
                    conflicts.append(stage+' missing revision')
                if m:
                    primary=read(folder/f'{stage}-m0.field.csv')
                    keyset=lambda values:{(v['x'],v['z'],v['revision'],v['links'],v['slope']) for v in values}
                    # Slopes are absent when a cell is not uploaded. Geometry and links
                    # must agree even when a solver generates a zero velocity there.
                    geometry=lambda values:{k[:4] for k in keyset(values)}
                    if geometry(rows)!=geometry(primary): conflicts.append(stage+' unmatched geometry')
            failures=[]; missing=[]; heights=[]
            for r in rows:
                key=f"{r['x']},{r['z']},0"
                if key not in expected: raise ValueError('extra cell '+key)
                vx,vz,h=expected.pop(key)
                if int(r['height'])==0:
                    missing.append(key)
                    # Unmapped still cells have no velocity texture or advection.
                    if (vx,vz)!=(0x7df7df,0x7df7df): failures.append(key)
                elif (vx,vz)!=(int(r['vx']),int(r['vz'])): failures.append(key)
                heights.append(abs(float(r['h'])-h))
            fields[f'{stage}-m{m}']=dict(cells=len(rows),not_uploaded=missing,
                        mismatch=failures+list(expected),max_h_error=max(heights))
    return dict(dimensions=dims,runs=runs,conflicts=conflicts,fields=fields,
                completed_frames=completed,discarded_blocks=discarded)

def summary(runs,m,stage,k,stat):
    return statistics.median(runs[f'run{i}-m{m}']['timings'][stage][k][stat] for i in range(3))

def render(folder,numeric):
    report=validate(folder,numeric)
    runs=report['runs']
    numbers=json.loads((numeric/'numerical.json').read_text())
    (folder/'analysis.json').write_text(json.dumps(report,indent=1))
    body=['''<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>VoxGlint  ·  流场模型实测</title>
<style>
body{margin:auto;max-width:1200px;padding:4vw 3vw;background:#f6f8f7;color:#153a45;font:16px/1.7 "Microsoft YaHei",sans-serif}
a,b,summary{color:#116d65}h1{font-size:clamp(27px,4vw,43px);margin:8px 0}h2{margin-top:36px}
table{border-collapse:collapse;width:100%;font-variant-numeric:tabular-nums}td,th{text-align:right;padding:9px 7px;border-bottom:1px solid #c8d9d8}
td:first-child,th:first-child{text-align:left}section{overflow-x:auto}summary{cursor:pointer}
.grid{display:grid;grid-template-columns:repeat(2,1fr);gap:12px}img{display:block;width:100%;border-radius:8px}
figure{margin:0}small{color:#46717a}code{font:14px Consolas}
@media(max-width:660px){body{font-size:14px}.grid{grid-template-columns:1fr}}
</style><small>VOXGLINT　/　F4.4b　 ·　RTX 3060　 ·　UE 5.8 D3D12</small>
<h1>收窄、分流和回水</h1>
<p>三组模型保留同一套 MC 水面。M0 从面方向估算共享边速度，M1 在固定水深上做流量投影，M2 按时间推进水深与动量。水深演化只影响 M2 的速度求解。旧流纹为同一构建中关闭流向图的对照。</p>''']
    if 'converged' not in read(folder/'run0-m0.csv')[0]:
        body.append('<b>旧计时路径。本轮重建包含 M0 的基础求解，只用于复查录制和编码，不能作为独立模型选型。</b>')
    if report['conflicts']: body.append('<b>存在计时干扰或异常，详见原始记录。下表只供排查。</b>')
    body.append('<h2>合成直渠 · 等宽四格收至两格</h2><p>每格一米，入口总流量 0.4 m³/s。初始水深 0.5 m，M2 取 40 Hz 推进 6 s 后的截面。单位采用测试标度。</p>')
    body.append('<section><table><tr><th>模型</th><th>宽处 m/s</th><th>窄处 m/s</th><th>窄处 m³/s</th><th>原值残差 P95</th><th>量化残差 P95</th></tr>')
    for m in range(3):
        r=numbers[f'neck-m{m}-i64-40']
        body.append(f"<tr><td>{LABELS[m]}</td><td>{r['wide']['u']:.4f}</td><td>{r['narrow']['u']:.4f}</td><td>{r['narrow']['q']:.4f}</td><td>{r['p95']:.6g}</td><td>{r['display_p95']:.5f}</td></tr>")
    body.append('</table></section><h2>MC 实录 · 水渠和浅滩</h2><p>四次水路状态用同一批起点。S 弯与桥墩有给定的源汇，封闭浅滩没有指定出口。下表分列两类到达数。水位偏差为双支场景的全过程峰值，残差单位为 m³/s。</p>')
    body.append('<section><table><tr><th>模型</th><th>水渠</th><th>浅滩</th><th>最大水位偏差 m</th><th>原值残差 P95</th><th>最大残差</th><th>静池漂移</th></tr>')
    for m in range(3):
        r=numbers[f'both-m{m}-i64-40']
        group=[numbers[f'{s}-m{m}-i64-40'] for s in STAGES]
        failures=[f for g in group for f in g['failures']]
        shoal=sum(f.startswith('shoal') for f in failures)
        body.append(f"<tr><td>{LABELS[m]}</td><td>{9-len(failures)+shoal}/9</td><td>{16-shoal}/16</td><td>{r['max_level_change']:.4f}</td><td>{r['p95']:.6g}</td><td>{r['maximum']:.6g}</td><td>{r['drift']:.4g}</td></tr>")
    body.append('</table></section>')
    if 'converged' in numbers['stress-m1-i64-40']:
        body.append('<h3>放大水渠后的迭代上限</h3><p>64 格宽收至 32 格。阈值为全域残差二范数 10⁻⁹。试验保留所有未收敛结果。</p><section><table><tr><th>迭代上限</th><th>实际迭代</th><th>原值最大残差</th><th>收敛</th></tr>')
        for n in (4,16,64,128,256):
            p=numbers.get(f'stress-m1-i{n}-40')
            if p:
                result='是' if p['converged'] else '否'
                body.append(f"<tr><td>{n}</td><td>{int(p['iterations'])}</td><td>{p['maximum']:.6g}</td><td>{result}</td></tr>")
        body.append('</table></section>')
    dims=' / '.join(' '.join([d[0],d[1]+'×'+d[2],'→',d[3]+'×'+d[4]]) for d in report['dimensions'])
    body.append(f'<h2>实机帧时间 · {dims}</h2><p>按交错顺序跑三轮。每段丢弃前 30 帧，保留 70 帧稳态和 60 帧定期重建。表格为各轮中位数和 P95 的跨轮中位数，单位 ms。括号内为 GPU 中位数的轮间范围。</p>')
    for stage,title in [('steady','稳态'),('dirty','每五帧强制重建一次')]:
        body.append(f'<h3>{title}</h3><section><table><tr><th>模式</th><th>游戏线程</th><th>渲染线程</th><th>GPU</th><th>整帧</th><th>重建</th><th>求解与上传</th></tr>')
        for m in LABELS:
            line='<tr><td>'+LABELS[m]+'</td>'
            for k in ('game_ms','render_ms','gpu_ms','frame_ms','build','solve_upload_ms'):
                if not runs[f'run0-m{m}']['timings'][stage][k]:
                    line+='<td>—</td>'; continue
                pair=' / '.join(f'{summary(runs,m,stage,k,s):.3f}' for s in ('p50','p95'))
                if k=='gpu_ms':
                    arr=[runs[f'run{i}-m{m}']['timings'][stage][k]['p50'] for i in range(3)]
                    pair+=f'<br><small>({min(arr):.2f}–{max(arr):.2f})</small>'
                line+='<td>'+pair+'</td>'
            body.append(line+'</tr>')
        body.append('</table></section>')
    repeated=sum(v['same_gpu_samples'] for v in runs.values())
    if report['completed_frames']:
        counts=[v['timings'][s]['gpu_ms']['n'] for v in runs.values() for s in ('steady','dirty')]
        body.append(f'<p>GPU 列取异步队列中所有已完成帧，每段 {min(counts)} 至 {max(counts)} 条。按读取时刻归入稳态或重建窗口，边界有 GPU 流水线延迟。原逐帧最新值有 {repeated} 次连续相同，留作核查。全程 perf.csv 中含批次间等待时间。</p>')
        if report['discarded_blocks']:
            body.append(f"<p>因其他渲染或编译进程废弃了 {len(report['discarded_blocks'])} 组完整交错对照。每组的原始记录和冲突证据在 discarded-run 目录内。</p>")
    else:
        body.append(f'<p>12 段计时中有 {repeated} 次相邻读数完全相同。GPU 列按游戏帧读取最近可用的 RHI 值，可能复用异步结果。包含空闲间隔的全程 perf.csv 仅用来交叉检查分辨率和采样方式。</p>')
    body.append('''<p>重建列为从已提交的区段面重新匹配 55 格试验区、构图和初始化的 CPU 时间。M0 在脏帧生成经验场，M1 在脏帧投影，M2 每帧按经过的实际时间推进，重建时检查状态迁移。求解与上传列包括 CPU 排队和拷贝，未单独分离 GPU 传输。脏帧按固定节奏重跑同一个域，未计 MC 改块、区段排队与光照重建。</p>
<h3>驻留与上传</h3><section><table><tr><th>模式</th><th>纹理中位 MiB</th><th>纹理峰值 MiB</th><th>整卡中位 / 峰值 MiB</th><th>稳态 / 脏段上传 MiB</th></tr>''')
    for m in LABELS:
        values=[runs[f'run{i}-m{m}'] for i in range(3)]
        device=[v['gpu_mib'] for v in values if v['gpu_mib']]
        tex=[v['timings'][s]['texture_mib'] for v in values for s in ('steady','dirty')]
        mem=f"{statistics.median(v['p50'] for v in device):.0f} / {max(v['high'] for v in device):.0f}" if device else '无样本'
        upload=' / '.join(f"{values[0]['timings'][s]['upload_bytes']/1048576:.2f}" for s in ('steady','dirty'))
        body.append(f"<tr><td>{LABELS[m]}</td><td>{statistics.median(v['p50'] for v in tex):.1f}</td><td>{max(v['high'] for v in tex):.1f}</td><td>{mem}</td><td>{upload}</td></tr>")
    body.append('</table></section><p>纹理统计取自 UE 的流送和非流送纹理合计。整卡每秒采样一次，包含桌面和其他进程。二者都不能当作流体独占显存。缺少同场原始版本与 F3 的配对结果，不能据此承诺总预算。</p>')
    body.append('<h2>隐藏标签的固定机位对照</h2><p>每个机位单独打乱，先看高光、转角、汇合和薄水边缘，再展开标签。点击图片查看全尺寸。静帧无法验证时间稳定性。</p>')
    rng=random.Random(4407)
    for scene,title in [('both','斜俯视'),('side','贴水侧视'),('along','沿流')]:
        order=list(LABELS)
        rng.shuffle(order)
        body.append('<h3>'+title+'</h3><div class="grid">')
        for letter,m in zip('ABCD',order):
            src=f'{scene}-m{m}.png'
            body.append(f'<figure><a href="{src}"><img loading="lazy" src="{src}" alt="{title} {letter}"></a><figcaption>{letter}</figcaption></figure>')
        body.append('</div><details><summary>查看标签</summary>'+'　'.join(k+' '+LABELS[m] for k,m in zip('ABCD',order))+'</details>')
    if (folder/'along-m0-phase1.png').exists():
        phase_gallery(body,phase_probe(folder))
    body.append(f'<p><a href="analysis.json">各轮统计与实机打包校验</a>　<a href="../{numeric.name}/numerical.json">求解器数值结果</a>　<a href="perf.csv">分辨率与全程帧记录</a>　<a href="gpu.csv">显卡采样</a>　<a href="ue.log">UE 日志</a></p></html>')
    (folder/'index.html').write_text(''.join(body),encoding='utf8')
    print('resolution',report['dimensions'],'conflicts',report['conflicts'][:3])
    print('field differences',[(k,len(v['mismatch']),v['max_h_error']) for k,v in report['fields'].items() if v['mismatch'] or v['max_h_error']>1.e-6])
    for m in LABELS:
        print(m,[round(summary(runs,m,s,k,stat),4) for s in ('steady','dirty') for k in ('frame_ms','gpu_ms') for stat in ('p50','p95')])
    if report['conflicts'] or any(v['mismatch'] or v['max_h_error']>1.e-6 for v in report['fields'].values()):
        raise ValueError("inspect run and field differences")

if __name__=='__main__':
    render(*map(Path,sys.argv[1:]))
