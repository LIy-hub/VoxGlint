"""Render flow input and streamline diagnostics from the live checker output."""
import html
import json
import math
import sys
from pathlib import Path

from check_flow_channel import DIR, velocity

HEAD = """<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>VoxGlint · 连续流场</title>
<style>
*{box-sizing:border-box}body{max-width:1140px;padding:4vw 24px;margin:auto;font:16px/1.65 'Microsoft YaHei',sans-serif;background:#f6f8f7;color:#153a45}
h1{font-size:clamp(26px,4vw,46px);line-height:1.25;margin:12px 0}
h2{margin:32px 0 10px}small,a,b{color:#126d68}p{margin:10px 0}figure{margin:0}
nav{display:flex;gap:6px;flex-wrap:wrap;margin:18px 0}button{font:inherit;padding:7px 17px;border:1px solid #bdcfcd;border-radius:6px;background:white;color:#125e56;cursor:pointer}
button[aria-selected=true]{background:#115b57;color:#fff;border-color:#115b57}
svg{display:block;width:100%;background:#142b36;border-radius:10px}
svg text{font-size:14px;fill:#e7f1f4}svg line{vector-effect:non-scaling-stroke}
img{display:block;width:100%;border-radius:8px}
.grid{display:grid;grid-template-columns:repeat(3,1fr);gap:12px;margin-bottom:20px}
figcaption{padding:6px 0}code{font:14px Consolas;color:#126d68}table{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums}td,th{text-align:right;padding:6px;border-bottom:1px solid #d2dfdc}td:first-child,th:first-child{text-align:left}
@media(max-width:650px){.grid{grid-template-columns:1fr}body{padding:20px 12px;font-size:14px}}
</style><small>VOXGLINT　/　F4.4　·　MC 1.20.1 + CREATE　·　D3D12</small>
<h1>水流能否绕过石柱再汇合？</h1>
<p>浅蓝箭头来自 Minecraft 顶面输入，青绿色箭头为共享边重建后的局部速度。橙色轨迹从 UE 上传前记录的数值积分得到。白色虚线是 X=0 区块边界，深色区域没有同层自由水面。亮色实线标出关闭的边，鼠标悬停查看四个方向的目标层。</p>
"""
STAGES={"channel":"左支","rightOnly":"右支","both":"双支汇合","blocked":"再堵右支"}
def svg(data, shoal=False):
    def coord(x,z):
        return (45+(x+10)*115,35+(z-3)*115) if shoal else (45+(x+4)*115,35+(z+1)*115)
    def arrow(x,z,vx,vz,color,width,scale):
        if math.hypot(vx,vz)<.001:return ''
        theta=math.degrees(math.atan2(vz,vx))
        length=min(scale,scale*math.hypot(vx,vz))
        return f'<path transform="translate({x:.2f},{z:.2f}) rotate({theta:.1f})" d="M{-length/2:.2f} 0h{length:.2f}m-4 -3l4 3-4 3" stroke="{color}" fill="none" stroke-width="{width}" stroke-linecap="round"/>'
    s=['<svg viewBox="0 0 900 420" role="img" aria-label="跨区段共享边与标记轨迹">']
    if shoal:
        s=['<svg viewBox="0 0 900 650" role="img" aria-label="浅滩四个分流起点与轨迹">']
    for key,cell in data['cells'].items():
        x,z=map(int,key.split(','))
        a,b=coord(x,z)
        if not (45<=a<850 and 35<=b<(610 if shoal else 380)):continue
        slot=[(cell['links']>>(d*2))&3 for d in range(4)]
        targets='  '.join(side+('关闭','上层','下层')[value] for side,value in zip('西东北南',slot))
        s.append(f'<rect x="{a}" y="{b}" width="115" height="115" stroke="#3a7383" fill="#174857"><title>({x},{z})  高度 {cell["height"]/64:.3f}  {targets}</title></rect>')
        for d,(dx,dz) in enumerate(DIR):
            if not slot[d]:
                cx,cz=a+57.5*(1+dx),b+57.5*(1+dz)
                s.append(f'<path d="M{cx-57*dz} {cz-57*dx}l{114*dz} {114*dx}" stroke="#a8b9bf" stroke-width="3"/>')
        for i in range(4):
            for j in range(4):
                u,v=(i+.5)/4,(j+.5)/4
                dx,dz=velocity(cell,u,v)
                s.append(arrow(a+u*115,b+v*115,dx,dz,'#5fcdc1',1.4,55))
        s.append(arrow(a+57.5,b+57.5,*cell['raw'],'#b7d9ff',3,36))
    if shoal:
        s.append('<text x="537" y="330">障碍</text>')
    else:
        s.append('<path stroke="#fff" stroke-dasharray="5 5" d="M505 13v381"/><text x="515" y="24">X = 0</text><text x="428" y="212">石柱</text><text x="765" y="212">下游 ↓</text>')
    for name in (('shoalNW0','shoalSW0','shoalNE0','shoalSE0') if shoal else ('left0','right0')):
        if name not in data['paths']: continue
        pts=' '.join('%.1f,%.1f'%coord(x,z) for x,z in data['paths'][name])
        s.append(f'<polyline fill="none" stroke="#ffb05f" stroke-width="4" stroke-linecap="round" points="{pts}"/>')
    return ''.join(s)+'</svg>'

def render(folder):
    model=json.loads((folder/'channels.json').read_text())
    output=[HEAD,'<nav>']
    for k,t in STAGES.items():
        output.append(f'<button onclick="choose(this)" data-id="{k}">{t}</button>')
    output.append('</nav>')
    for k,t in STAGES.items():
        data=model['results'][k]
        output.append(f'<article id="{k}">'+svg(data)+f'<p>{t}　·　命中 {data["matched"]} / {data["wet"]} 格　·　不匹配边 {data["mismatch"]}　·　静池最大速度 {data["rest"]:.4f}　·　轨迹到达 {len(data["paths"])} / {35 if k=="both" else 30}</p>'
                      +'<details><summary>浅滩分流 · 展开查看四条轨迹</summary><p>水源东侧紧邻障碍。同一格内的两组起点分别流向西侧和东侧，示意图展示连续插值档。</p>'+svg(data,True)+'</details></article>')
    output.append('<script>function choose(b){document.querySelectorAll("button").forEach(x=>x.setAttribute("aria-selected",x===b));document.querySelectorAll("article").forEach(a=>a.hidden=a.id!==b.dataset.id)}choose(document.querySelectorAll("button")[2]);</script>')
    output.append('<h2>按格细分的插值误差</h2><p>以着色器中的连续插值公式作参考，比较各档每格等距分段后再双线性采样的速度均方根误差。每格另取 19×19 个中心点测量，表头表示分段数。单位为视觉速度，表格不表示真实流速或 GPU 性能。</p><table><tr><th>条件</th><th>2×2</th><th>4×4</th><th>8×8</th><th>16×16</th></tr>')
    for k,t in STAGES.items():
        output.append('<tr><td>'+t+'</td>'+''.join(f'<td>{v:.5f}</td>' for n,v in model["results"][k]["rmse"].items() if n!="0")+'</tr>')
    output.append('</table>')
    if model['errors']:
        output.append('<h2>未通过的检查</h2><pre>'+html.escape('\n'.join(model['errors']))+'</pre>')
    output.append('<h2>三个固定机位</h2><p>左至右依次为原始流纹、连续流向、连续流向加法线修正。相机位置固定，不同截图的双相纹理时刻不同。点击图片查看全尺寸。</p>')
    for key,title in [('both','斜俯视'),('side','近水侧视'),('along','顺流视角')]:
        output.append('<div class="grid">')
        for mode,name in [('original','原始'),('velocity','速度'),('gradient','速度与法线')]:
            path=f'{key}-{mode}.png'
            output.append(f'<figure><a href="{path}"><img loading="lazy" src="{path}" alt="{title} {name}"></a><figcaption>{title} · {name}</figcaption></figure>')
        output.append('</div>')
    output.append('<p><a href="channels.json">原始向量与轨迹</a>　<a href="ue.log">UE 日志</a>　<a href="game/both.blocks">MC 双支状态</a>　<a href="inputs.json">输入与哈希</a></p></html>')
    (folder/'index.html').write_text(''.join(output),encoding='utf-8')
if __name__=='__main__':
    render(Path(sys.argv[1]))
