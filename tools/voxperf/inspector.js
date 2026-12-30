// One interval per actual source frame. GPU markers have a different clock origin.
const frameIndex=new Map(all.map((f,i)=>[f.id,i]));
const registry=s=>s?.replaceAll('minecraft:','').replaceAll(';','  ').replaceAll('=',' × ')||'—';
function tagFrame(f){
  const n=D.nearby[f.ctx], c=D.configs[f.cfg]||{};
  const stop=D.route?.findLast(e=>f.id>=e[0]);
  if(stop)f.place=['西窗彩玻','彩灯区','户外材质'][stop[1]];
  f.cell=f.xyz?.map(x=>Math.floor(x/16)).join('/');
  f.glass=!n?'未知':n.front?'前方候选':n.glass?'周围有':n.missing?'不完整':'无';
  f.pointBand=f.lamps?String(f.lamps[0]):'未知';
  f.lightBand=!n?'未知':n.missing?'不完整':!n.lights?'0':n.lights<=8?'1–8':n.lights<=32?'9–32':'33+';
  f.material=n?.blocks.split('=')[0].replace('minecraft:','')||'未知';
  f.combo='分辨率 '+(c['r.ScreenPercentage']??'?')+'% · 玻璃光 '+({'0':'关','1':'开'}[c['mcue.Glass.Lighting']]||'?');
  return f;
}
function explainStep(k){
  if(/wait|present/i.test(k))return '先查等待前后的提交队列与前帧尾部，等待本身无法定位执行者';
  if(/upload|clipmap|near|atlas|receive/i.test(k))return '对照积压批次、区域切换和停止移动后的恢复时间';
  if(/light|glass|shadow|lumen/i.test(k))return '固定机位与分辨率，分别对照彩玻投光、局部灯及阴影';
  if(/cloud|fog/i.test(k))return '固定天气和仰角，对照云采样与雾分辨率';
  if(/gpu|base|post/i.test(k))return '固定同一机位与光照，比较降低渲染比例后的变化';
  if(/rdg|draw|rtSpan/i.test(k))return '核对 RT 细分、提交延迟及绘制量，排除排队';
  return '展开同帧子阶段，并检查切档、加载与 GC';
}
function timelineOf(f){
  const bars=f.bars, cpu=bars.filter(x=>x[3]<2), gpu=bars.filter(x=>x[3]===2);
  const prev=all[frameIndex.get(f.id)-1];
  const prior=prev?.id===f.id-1?prev.bars.filter(x=>x[0]==='rtSpan')
    .map(([k,a,b])=>[k,Math.max(0,a-1000*(f.t-prev.t)),Math.min(f.ms,b-1000*(f.t-prev.t))])
    .filter(x=>x[2]>x[1]):[];
  const min=Math.min(0,...cpu.map(x=>x[1])), max=Math.max(f.ms,...cpu.map(x=>x[2]));
  function track(label,list,left,right,color){
    if(!list.length)return '<p>'+label+' · 无时间戳</p>';
    const pc=x=>100*(x-left)/(right-left||1);
    return '<div style="margin:8px 0">'+label+'　'+fmt(left)+' → '+fmt(right)+' ms<div style="position:relative;background:#77889920;height:29px">'+list.map(([k,a,b],i)=>{
      const title=name(k)+' '+fmt(a)+' → '+fmt(b)+' ms';
      return '<button data-k="'+esc(k)+'" title="'+esc(title)+'" style="position:absolute;overflow:hidden;white-space:nowrap;top:0;height:29px;min-width:0;border:0;border-radius:1px;padding:0;color:white;font-size:11px;left:'+pc(a)+'%;width:'+Math.max(.08,pc(b)-pc(a))+'%;background:'+color[i%2]+'">'+(pc(b)-pc(a)>7?esc(name(k)):'')+'</button>';
    }).join('')+'</div></div>';
  }
  const rt=cpu.filter(x=>x[3]===1),sub=rt.filter(x=>x[0]!=='rtSpan');
  return track('GT',cpu.filter(x=>!x[3]),min,max,['#146866','#248481'])+
    (prior.length?track('上帧 RT 落入本帧的部分（约）',prior,min,max,['#805986','#805986']):'')+
    track('RT',sub.length?sub:rt,min,max,['#43569a','#6576b6'])+
    '<p>同帧 GT 已记录区间与 RT 标记跨度交叠 <b>'+fmt(f.overlap)+' ms</b> · RT 跨帧尾部 '+fmt(f.rtTail)+' ms · GT 未覆盖 '+fmt(f.gap)+' ms。跨度可含等待，交叠不等于两个核心同时忙。</p>'+
    track('GPU 图形队列 · 独立起点',gpu,0,Math.max(0,...gpu.map(x=>x[2])),['#945223','#ba703b'])+
    '<p class="dim">同轨按时间读，跨轨只看 GT / RT 同钟重叠。GPU 和 CPU 未校时，缺少时间戳的 Pass 只能比较耗时，无法确定执行先后或异步重叠。</p>';
}
function inspectFrame(f){
  const n=D.nearby[f.ctx], scope=pool.filter(x=>x.effective===f.effective&&x.scene===f.scene&&x.cell===f.cell&&x.motion===f.motion&&x.weather===f.weather&&x.glass===f.glass&&x.lightBand===f.lightBand&&x.id!==f.id);
  const typical=med(scope.map(x=>x.ms));
  const rows=Object.keys(f.v).filter(k=>f.bars.some(b=>b[0]===k)||k.startsWith('gpuPass.')||k.startsWith('gpuWait.')).map(k=>{
    const v=sort(vals(scope,k)),base=q(v,50), b=f.bars.find(b=>b[0]===k);
    return {k,v,b,delta:v.length>=12?f.v[k]-base:null};
  }).sort((a,b)=>(b.delta??-Infinity)-(a.delta??-Infinity)||f.v[b.k]-f.v[a.k]);
  const lead=rows.find(r=>r.delta>.25&&!/Queue Total|rtSpan|gpuWait/.test(r.k));
  const gpu=f.bars.filter(b=>b[3]===2).sort((a,b)=>(b[2]-b[1])-(a[2]-a[1]))[0];
  const gpuNote=gpu&&gpu[2]-gpu[1]>f.ms*.7?' 同帧 '+esc(name(gpu[0]))+' 为 '+fmt(gpu[2]-gpu[1])+' ms。区间可含排队或系统停顿，不代表单个着色器耗时。':'';
  const hint=f.gap>f.ms*.5?'超过一半 GT 时间没有打点，先补主循环与帧末等待区间，避免误判单个 Pass':lead?'<b>'+esc(name(lead.k))+' 比同组中位多 '+fmt(lead.delta)+' ms</b>。'+explainStep(lead.k):'没有足够的同组异常证据，先看区间和未覆盖时间';
  const block=n?'<p>8 m 内 '+(n.missing?'缺 '+n.missing+' 格，以下为下限':'已加载')+' · 彩玻 '+n.glass+' 格，前方候选 '+n.front+(n.glass?'，最近 '+fmt(n.nearest)+' m':'')+'　'+esc(registry(n.colors))+
    '<br>发光方块 '+n.lights+' 格　'+esc(registry(n.types))+'<br>方块材质　'+esc(registry(n.blocks))+'</p><small>快照相对相机 '+fmt(f.age)+' ms，扫描 '+fmt(n.scan)+' ms。朝向锥不测遮挡。按方块 ID 统计，发光格不等于 UE 灯数，方块类型不代表着色器实例。</small>':'<p>无可匹配环境快照，彩玻和光源未知。</p>';
  const lamps=f.lamps?'<p>UE 活动组件 · '+['近景点光','其中合并熔岩','LOD 灯簇','API 点光','手持可见','闪电可见','玻璃投影面'].map((label,i)=>label+' '+f.lamps[i]).join('　')+'</p>':'';
  return '<h3>#'+f.id+'　'+fmt(f.t)+' s　'+fmt(f.ms)+' ms · '+esc(f.state)+' · 积压 '+esc(f.pending)+'</h3><p>'+esc(f.xyz?.map(fmt).join(' / '))+'　'+esc(f.place||'')+' '+esc(f.motion)+' '+fmt(f.speed)+' m/s · '+esc(f.combo)+' · 配置 '+esc(f.cfg)+' · 输出 '+esc(D.configs[f.cfg]?.RenderOutput)+' · 投影可用 '+esc(D.configs[f.cfg]?.GlassProjectionAvailable)+'</p><p>'+hint+gpuNote+'</p>'+lamps+block+
    timelineOf(f)+'<p>同配置、场景、16 m 立方区、运动、天气、彩玻和发光量分组 · 另有 '+scope.length+' 帧，中位 '+fmt(typical)+' ms。以下按增量排序，父子阶段和等待不能相加。少于 12 个观测不归因。</p>'+
    '<div style="overflow:auto;max-height:330px">'+table(['阶段','时钟 / 起止 ms','本帧','较中位','P10 – P90','最小 – 最大','样本'],rows.map(({k,v,b,delta})=>keyed([esc(name(k)),b?['GT','RT','GPU'][b[3]]+' '+fmt(b[1])+' → '+fmt(b[2]):'GPU 计数',fmt(f.v[k]),fmt(delta),fmt(q(v,10))+' – '+fmt(q(v,90)),fmt(v[0])+' – '+fmt(v.at(-1)),v.length],k)))+'</div>';
}
function focusIncident(id){
  const f=pool.find(x=>x.id===+id);
  if(f&&$('focusFrame')){$('focusFrame').innerHTML=inspectFrame(f);$('focusFrame').scrollIntoView({block:'center'});}
}
document.addEventListener('click',e=>{const b=e.target.closest('[data-focus]');if(b)focusIncident(b.dataset.focus)});
function incidents(tail){
  const clusters=[];
  for(const f of tail){
    const g=clusters.at(-1);
    if(!g||f.id!==g.end.id+1||f.effective!==g.end.effective)clusters.push({peak:f,end:f,start:f});
    else{g.end=f;if(f.ms>g.peak.ms)g.peak=f;}
  }
  if(!clusters.length)return '';
  const worst=clusters.reduce((a,b)=>a.peak.ms>b.peak.ms?a:b);
  const groups=new Map();
  for(const f of pool){
    const key=[f.effective,f.combo,f.motion,f.glass,f.lightBand,f.cell,f.state].join(' · ');
    if(!groups.has(key))groups.set(key,[]);
    groups.get(key).push(f.ms);
  }
  const flags=[D.study?.concurrentBuild?'采集期间有后台 UE 编译，帧时受系统争用影响':'', D.study?.complete===false?'自动路线未完成':'',
    D.route?.length&&pool.every(f=>D.configs[f.cfg]?.GlassProjectionAvailable==='0')?'彩玻投影不可用，仅记录开关状态，无法据此计算投影收益':''].filter(Boolean);
  const warning=flags.length?'<p class="amber">'+flags.join('。')+'。</p>':'';
  const pick=clusters.at(-1).peak;
  return '<section>'+warning+'<h2>刚才哪里卡了 · 最近的 P95 及以上连续片段</h2><p>点击片段查看峰值帧，或在帧图上选任意一帧。</p>'+
    unique([...clusters.slice(-6).reverse(),worst]).map(({start,end,peak:f})=>'<button data-focus="'+f.id+'">'+(f===worst.peak?'最慢 · ':'')+fmt(start.t)+'–'+fmt(end.t+end.ms/1000)+' s · #'+f.id+' · '+fmt(f.ms)+' ms · '+esc(f.motion)+'</button>').join(' ')+
    '<div id="focusFrame">'+inspectFrame(pick)+'</div><details><summary>按运动、玻璃、发光格与位置比较 · '+groups.size+' 组</summary><div style="overflow:auto;max-height:400px">'+table(['配置 · 运动 · 彩玻 · 发光格 · 区格 XYZ · 状态','帧数','最小','中位','P95','最大'],[...groups].sort((a,b)=>b[1].length-a[1].length).map(([k,v])=>{v=sort(v);return [esc(k),v.length,fmt(v[0]),fmt(q(v,50)),v.length>=20?fmt(q(v,95)):'不足 20',fmt(v.at(-1))]}))+'</div></details></section>';
}

function routeTable(){
  if(!D.route?.length)return '';
  const rows=[];
  for(const [index,[start,pose,cycle,scale,glass]] of D.route.entries()){
    const frames=pool.filter(f=>f.id>=start&&f.id<(D.route[index+1]?.[0]??Infinity));
    if(!frames.length)continue;
    const begin=all.find(f=>f.id===start)?.t??frames[0].t;
    const kept=frames.filter(f=>{
      const c=D.configs[f.cfg];
      return f.t-begin>=2&&f.phase==='游戏'&&f.state==='稳定候选'&&f.motion!=='跳变'&&
        +c?.['r.ScreenPercentage']===scale&&+c?.['mcue.Glass.Lighting']===glass;
    });
    const dist=a=>{const v=sort(a.map(f=>f.ms));return v.length+' / '+fmt(q(v,50))+' / '+(v.length>=20?fmt(q(v,95)):'—')};
    const peak=kept.reduce((best,f)=>!best||best.ms<f.ms?f:best,null);
    rows.push([cycle+1,esc(frames[0].place),scale+'% · '+(glass?'开':'关'),kept.length+' / '+frames.length,
      dist(kept.filter(f=>f.motion==='静止')),dist(kept.filter(f=>f.motion==='移动'||f.motion==='高速移动')),
      fmt(med(kept.map(f=>D.nearby[f.ctx]?.glass))),fmt(med(kept.map(f=>f.lamps?.[0]))),
      peak?'<button data-focus="'+peak.id+'">#'+peak.id+' · '+fmt(peak.ms)+'</button>':'—']);
  }
  const combos=new Map();
  for(const f of pool){
    const c=D.configs[f.cfg];
    if(f.phase!=='游戏'||!c||!c.RenderOutput||c.RenderOutput==='0x0')continue;
    const k=f.combo+' · '+c.RenderOutput;
    if(!combos.has(k))combos.set(k,[]);
    combos.get(k).push(f);
  }
  const raw=table(['生效配置与输出','前台帧','静止','移动含高速','跳变','有积压','P50','P95','最长 ms'],[...combos].map(([k,fs])=>{
    const v=sort(fs.map(f=>f.ms)),count=m=>fs.filter(x=>x.motion===m).length;
    return [esc(k),v.length,count('静止'),count('移动')+count('高速移动'),count('跳变'),fs.filter(x=>x.pending>0).length,fmt(q(v,50)),v.length>=20?fmt(q(v,95)):'—',fmt(v.at(-1))];
  }));
  return '<section><h2>PrismFoundry · 同路画质对照</h2><p>以下按实际生效值统计，包含切换、流送和停顿，排除输出尺寸未知的帧。不同负载不可直接排名。</p>'+raw+'<h3>稳定样本</h3><p>各机位前 2 秒、积压、跳变和未匹配生效配置的帧不计。静止和移动为实测位移分类，移动由旁观者逐刻平移产生。每组不足 20 帧隐藏 P95。首尾同配置用来检查漂移。</p><div style="overflow:auto">'+
    table(['轮','机位','请求比例 · 彩玻光','符合 / 总计','静止 n / P50 / P95','移动 n / P50 / P95','彩玻中位','近光中位','峰值 ms'],rows)+'</div></section>';
}

function peakCard(frames){
  if(!frames.length)return '';
  const f=frames.reduce((a,b)=>a.ms>b.ms?a:b);
  const n=D.nearby[f.ctx], stable=frames.filter(x=>x.state==='稳定候选'&&x.motion!=='跳变');
  const metric=lane=>f.bars.filter(b=>b[3]===lane&&b[0]!=='rtSpan').sort((a,b)=>b[2]-b[1]-(a[2]-a[1]))[0];
  const lanes=['GT','RT','GPU'].map((label,i)=>{
    const b=metric(i);
    if(!b)return label+' '+(i===1&&f.v.rtSpan!=null?'标记跨度 '+fmt(f.v.rtSpan)+' ms':'缺少区间');
    return label+' '+esc(name(b[0]))+' '+fmt(b[2]-b[1])+' ms';
  });
  const where=[f.place,f.xyz?.map(fmt).join(' / '),f.motion,f.state].filter(Boolean).map(esc).join(' · ');
  const cause=f.gap>f.ms*.5?'GT 未覆盖 '+fmt(f.gap)+' ms。先查帧末同步、系统停顿与队列等待，不能按最长 GPU 区间归因。':
    f.pending?'先看积压归零后同地点的帧时，再检查地形接收与上传。':'用下方同组增量表找出异常阶段。';
  return '<section><h2>最大停顿　'+fmt(f.ms)+' ms　<button data-focus="'+f.id+'">查看 #'+f.id+' · '+fmt(f.t)+' s</button></h2>'+
    '<p>'+where+'　积压 '+esc(f.pending)+'　彩玻 '+(n&&!n.missing?n.glass:'未知')+'　发光格 '+(n&&!n.missing?n.lights:'未知')+'　UE 近景点光 '+esc(f.lamps?.[0])+'</p>'+
    '<p>各轨最长记录区间　'+lanes.join('　·　')+'</p><p class="amber">'+cause+'</p>'+
    '<small>非跳变稳定候选 '+stable.length+' / '+frames.length+' 帧 · 稳定组 P95 '+(stable.length>=20?fmt(q(sort(stable.map(x=>x.ms)),95))+' ms':'样本不足')+'</small></section>';
}
