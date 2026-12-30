"""Inspect GPU-resident tracer and foam histories separately from frame cost."""
import json
import math
from pathlib import Path
import sys

MODES = {
    'dye0': ('不输运', '#766968'), 'dye1': ('一阶回溯', '#c45126'),
    'dye2': ('局部限幅', '#087976'), 'dye3': ('限幅与年龄', '#23478d'),
    'dye3fine': ('时间步减半', '#852b8e'),
}
CASES = {
    'dye3lower':'下池', 'dye3upper':'上池', 'dye3wall':'贴墙',
    'dye3still':'静水', 'dye3turn':'S 弯', 'dye3blocked':'堵支', 'dye3camera':'转身',
    'dye3fork':'分叉', 'dye3straight':'直渠', 'dye3counter':'对冲'
}

def render(out):
    def read(name):
        return json.loads((out/(name+'.json')).read_text(encoding='utf8'))
    checks=read('transport-checks')
    trace=read('transport')
    gate=read('exchange')
    cases=checks['stats']
    if checks['errors']:
        raise ValueError(checks['errors'][:4])
    body=['''<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>F4.5 · 水上示踪</title>
<style>
body{max-width:1150px;margin:auto;padding:3vw;color:#133743;background:#f6f8f8;font:16px/1.75 'Microsoft YaHei',sans-serif}
small,a{color:#006958}p{max-width:840px}h1{font-size:clamp(26px,4.2vw,48px);margin:.4em 0}h2{margin:1.5em 0 .2em}
img,svg{width:100%;display:block}svg{background:white}section{overflow:auto}
div{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:14px}
table{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums;white-space:nowrap}
td,th{text-align:right;padding:9px 6px;border-bottom:1px solid #bdd2cf}td:first-child,th:first-child{text-align:left}
@media(max-width:680px){body{font-size:14px}div{display:block}}
</style><small>VOXGLINT　/　F4.5　/　UE 5.8 D3D12　/　Fabric 1.20.1 + Create</small>
<h1>一缕泡沫走多远</h1>
<p>同一桥墩旁注入一次无外观标记，每步读回 GPU 覆盖纹理。标记没有额外来源，按每秒 0.88 的指数速率衰减。所有结果均来自游戏联机回放。同步读回会影响时序，这些数据只用于核对历史与边界。</p>''']
    body.append('<p>'+'　'.join(f'<span style="color:{c}">● {name}</span>' for name,c in MODES.values())+'</p><div>')
    for title,measure,high in [('质心沿 X 位移（格）',lambda r,start:r['x']-start['x'],.4),
                               ('峰值 / 初始峰值',lambda r,start:r['peak']/start['peak'],1)]:
        ylimit=max(high,math.ceil(max(measure(v,trace[k][0]) for k in MODES for v in trace[k])*10)/10)
        body.append(f'<article><h3>{title}</h3><svg viewBox="0 0 510 250" role="img" aria-label="{title}">')
        for i in range(5):
            y=214-i*48
            body.append(f'<path stroke="#dbe2e4" d="M50 {y}H490"/><text x="8" y="{y+5}" font-size="13">{ylimit*i/4:.2f}</text>')
        for i in range(8):
            body.append(f'<text x="{45+440*i/7.1:.1f}" y="237" font-size="13">{i/2:g}s</text>')
        for k,(name,color) in MODES.items():
            data=trace[k]
            pts=' '.join(f'{50+440*i/(len(data)-1):.2f},{214-192*measure(v,data[0])/ylimit:.2f}' for i,v in enumerate(data))
            dash='6 4' if k=='dye3' else '2 5' if k.endswith('fine') else 'none'
            body.append(f'<polyline points="{pts}" stroke="{color}" fill="none" stroke-dasharray="{dash}" stroke-width="2.5"><title>{name}</title></polyline>')
        body.append('</svg></article>')
    body.append('''</div><p>限幅与年龄的质心曲线重叠时，以逐帧读数为准。速度存在汇聚和分流，半拉格朗日方法也有数值耗散。覆盖积分指覆盖率乘纹素面积之和，不能据此推算 MC 水量。半衰时间指读回积分首次降至一半的采样时刻。</p>
<section><table><tr><th>场景</th><th>步数</th><th>ΔX / ΔZ（格）</th><th>首尾积分（格²）</th><th>剩余</th><th>半衰 s</th><th>平均年龄 s</th><th>越界</th></tr>''')
    for k in (*MODES,*CASES):
        if k not in cases:continue
        r=cases[k]
        step=.025 if k.endswith('fine') else .05
        if "integral" not in r: raise ValueError('Readback zones required')
        a,b=r['integral']
        age=f"{r['age']:.3f}" if k[3]=='3' else '关'
        t='—' if r['half_life'] is None else f"{r['half_life']:.3f}"
        title=MODES[k][0] if k in MODES else CASES[k]
        body.append(f"<tr><td>{title}</td><td>{len(trace[k])-1} × {step:.3f}</td><td>{r['dx']:+.4f} / {r['dz']:+.4f}</td><td>{a:.5f} → {b:.5f}</td><td>{r['remaining']:.2%}</td><td>{t}</td><td>{age}</td><td>{r['leak']:.3g}</td></tr>")
    body.append('</table></section>')
    z=read('zones')
    body.append('<h2>分流、堵支与自然起泡</h2>')
    split=z['samples']['dye3fork']
    body.append('<p>分流点投放一团示踪，左右支各自读到的峰值积分分别为 '+
                '、'.join(f"{max(a[k]*a['dx']**2 for a in split):.5g}" for k in ('left','right'))+' 格²。封住右支后的右支读数为零。</p>')
    body.append('<p>关闭人为注入，连续运行 60 帧。下表只观察同一条试验水渠，排除邻近区块不连通的天然流水。每行在同一组位置测量，中心区位于两端相向水源的交汇处。</p>')
    body.append('<section><table><tr><th>条件</th><th>水渠末帧覆盖（格²）</th><th>中段峰值（格²）</th><th>中心末帧覆盖（格²）</th></tr>')
    for stage,title in [('straight','单向流水'),('counter','双侧来水'),('quiet','整渠静水')]:
        k='froth3passive'+stage
        rows=z['samples'][k]
        area=rows[0]['dx']**2
        body.append(f"<tr><td>{title}</td><td>{area*z['passive'][k][-1]:.5f}</td><td>{area*max(v['uniform'] for v in rows):.5f}</td><td>{area*rows[-1]['contact']:.5f}</td></tr>")
    body.append('</table></section><h2>同一闸口替换流体</h2><section><table><tr><th>帧</th><th>相容组</th><th>覆盖率总和</th><th>年龄矩总和</th></tr>')
    for i,(n,g,m,a) in enumerate(gate):
        if i not in (0,5,len(gate)-1) and gate[i-1][1]==g:continue
        group='水' if g==1 else '未提交或无效' if g==0 else f'Create 蜂蜜　{g}'
        body.append(f'<tr><td>{n}</td><td>{group}</td><td>{m:g}</td><td>{a:g}</td></tr>')
    body.append('</table></section><h2>近景 · 仅覆盖量与附加年龄</h2><p>左列只用覆盖量，右列附加年龄。时刻依次为第 4、22、44 帧的拍摄请求，实际曝光包含渲染流水线延迟。点击可看原图。</p><div>')
    for n in (4,22,44):
        for mode in (2,3):
            name=f'froth{mode}-{n:02}.png'
            body.append(f'<a href="{name}"><img src="{name}" loading="lazy" alt="模式 {mode} 第 {n} 帧"></a>')
    body.append('</div><p><a href="transport.json">每帧示踪</a>　<a href="zones.json">空间采样</a>　<a href="exchange.json">换液过程</a>　<a href="transport-checks.json">判定结果</a>　<a href="ue.log">原始日志</a></p></html>')
    (out/'index.html').write_text(''.join(body),encoding='utf-8')

if __name__=='__main__':
    render(Path(sys.argv[1]))
