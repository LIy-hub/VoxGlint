"""Rebuildable offline report. Summary distributions include every indexed base interval."""
import bisect
import hashlib
import json
import math
import statistics
import time
from collections import Counter, defaultdict
from pathlib import Path

from .catalog import inventory
from .context import Nearby, intervals, read_route
from .model import classify_cost, matched, percentile, window
from .store import pack, rows, unpack


def mc_data(db, sid):
    samples = defaultdict(list)
    camera = {}
    counts = Counter()
    anchors = []
    updates = []
    spans = defaultdict(dict)
    loss = 0
    gc_total_count = 0
    gc_total_ms = 0
    heap_max = 0
    for (payload,) in db.execute("select data from events where session=? and source='mc' order by seq", (sid,)):
        r = unpack(payload)
        counts[r[0]] += 1
        if r[0] == 'B':
            anchors.append((int(r[1]), int(r[2]) - (int(r[1]) + int(r[3])) / 2e6, 1 + (int(r[3]) - int(r[1])) / 2e6))
            loss = int(r[4])
        elif r[0] == 'G' and len(r) >= 6:
            gc_c, gc_ms, heap_u, heap_m = int(r[2]), int(r[3]), int(r[4]), int(r[5])
            gc_total_count += gc_c
            gc_total_ms += gc_ms
            heap_max = max(heap_max, heap_u)
            if gc_ms > 0:
                samples['JVM GC 暂停 ms/s'].append(float(gc_ms))
            samples['JVM 堆占用 MB'].append(float(heap_u))
        elif r[0] == 'K':
            counts[r[2]] += 1
            if r[2] == 'camera':
                # Reused sequence after reconnect is ambiguous. Do not join twice.
                camera[r[3]] = None if r[3] in camera else (counts['F'] + 1, int(r[1]))
            elif r[2] == 'block':
                updates.append(int(r[1]))
            elif r[2] == 'terrain':
                for k, v in zip(['传输字节', '队列字节', '积压批次'], r[3:]):
                    samples[k].append(int(v))
        elif r[0] == 'S':
            ms = (int(r[4]) - int(r[3])) / 1e6
            samples[r[2]].append(ms)
            group = spans[int(r[1])]
            group[r[2]] = round(ms + group.get(r[2], 0), 4)
        elif r[0] == 'F':
            a, b, c, d, e = map(int, r[2:])
            samples['MC帧间隔'].append((e - a) / 1e6)
            if 0 < a <= b <= c <= d <= e:
                for k, t in zip(['提取前', '提取', '动态', '渲染区间'], [b - a, c - b, d - c, e - d]):
                    samples[k].append(t / 1e6)
    mc = dict(
        counts=dict(counts),
        loss=loss,
        gc=dict(count=gc_total_count, ms=gc_total_ms, heapPeakMB=heap_max),
        stats={k: [len(v), round(statistics.median(v), 3), round(percentile(v, 95), 3), round(max(v), 3)]
               for k, v in samples.items()},
    )
    if anchors:
        mc['clock'] = [len(anchors), round(max(a[2] for a in anchors), 3),
                       round(max(a[1] for a in anchors) - min(a[1] for a in anchors), 3)]
    return mc, camera, updates, spans


def _encode_frames(frames):
    """Compact columnar/indexed encoding preserving 100% of base frames and measured values."""
    str_cols = ['phase', 'scene', 'motion', 'weather', 'backend', 'preset', 'cfg', 'budget', 'state']
    dicts = {c: [] for c in str_cols}
    idx_map = {c: {} for c in str_cols}
    v_keys = []
    v_map = {}

    def intern(col, val):
        key = '' if val is None else str(val)
        m = idx_map[col]
        if key not in m:
            m[key] = len(dicts[col])
            dicts[col].append(key)
        return m[key]

    def v_intern(k):
        if k not in v_map:
            v_map[k] = len(v_keys)
            v_keys.append(k)
        return v_map[k]

    packed = []
    for f in frames:
        eng = f.get('eng') or {}
        vp = []
        for k, val in f['v'].items():
            if val is not None and math.isfinite(val):
                vp.append(v_intern(k))
                vp.append(round(val, 2))
        packed.append([
            f['id'],
            round(f['t'], 3),
            round(f['ms'], 2),
            intern('phase', f.get('phase')),
            intern('scene', f.get('scene')),
            intern('motion', f.get('motion')),
            intern('weather', f.get('weather')),
            intern('backend', f.get('backend')),
            intern('preset', f.get('preset')),
            intern('cfg', f.get('cfg')),
            intern('budget', f.get('budget')),
            intern('state', f.get('state')),
            1 if f.get('edit') else 0,
            f['top'],
            f.get('pending', 0),
            f.get('sections', 0),
            round(f.get('gap', 0.0), 2),
            round(f['submitDelay'], 2) if 'submitDelay' in f else None,
            round(f['rtTail'], 2) if 'rtTail' in f else None,
            round(f['rtOverlap'], 2) if 'rtOverlap' in f else None,
            eng.get('draws'),
            eng.get('prims'),
            vp, f.get('xyz'), f.get('speed'), f.get('ctx'), f.get('bars', []),
            f.get('overlapMs'), f.get('age'), f.get('lamps'), f.get('effective'),
        ])
    return dict(dicts=dicts, vKeys=v_keys, rows=packed)


def report(db, sid, target, redact=False, route=None):
    meta = unpack(db.execute('select meta from sessions where id=?', (sid,)).fetchone()[0])
    configs = {k: unpack(v) for k, v in db.execute('select id,data from configs where session=?', (sid,))}
    # Snapshot IDs also change when clipmap residency counters change. Those are
    # observations, not user settings. Keep the raw ID for frame inspection.
    counters = {'ClipmapVisibleTiles','ClipmapParsedChunks','ClipmapCachedChunks',
                'ClipmapResidentBytes','reportedAt'}
    effective = {}
    identities = {}
    for cid in sorted(configs, key=lambda k: str(k).zfill(12)):
        signature = tuple(sorted((k, str(v)) for k, v in configs[cid].items() if k not in counters))
        effective[cid] = identities.setdefault(signature, cid)
    mc, camera, updates, spans = mc_data(db, sid)

    # Read startup milestones
    milestones = []
    for (payload,) in db.execute(
        "select data from events where session=? and source='ue' and kind='M' order by seq", (sid,)
    ):
        r = unpack(payload)
        if len(r) >= 4:
            milestones.append(dict(frame=int(r[1]), t=float(r[2]), name=r[3]))

    # Load any extra marginal stats from legacy imports (bridge-timing.csv, lod_frames.csv)
    legacy = defaultdict(list)
    extra_art = db.execute(
        "select data from artifacts where session=? and path='_extra_marginal.json'", (sid,)
    ).fetchone()
    if extra_art:
        for k, vals in unpack(extra_art[0]).items():
            legacy[k].extend(vals)

    frames = []
    observed = set()
    seen = set()
    initial = None
    cfg_last = None
    change = 0
    topo = {}
    topos = []
    evidence = {}
    base = []
    backlog = None
    recover = []
    collector_us = []
    peak_buf = 0
    ue_loss = 0
    eng_peak = dict(ram=0, vram=0, vramBudget=0, cpu=0.0)

    nearby = Nearby(db, sid) if not redact else None
    for f in rows(db, sid):
        if nearby:
            nearby.attach(f, camera.get(f.get('camera')))
        f['bars'] = intervals(f)
        if initial is None:
            initial = f.get('t', 0)
        if 'marginal' in f:
            for k, v in f.pop('marginal').items():
                legacy[k].append(v)
        f['t'] = round(f.get('t', initial) - initial, 4) if 't' in f else (
            round(frames[-1]['t'] + frames[-1]['ms'] / 1000, 4) if frames else 0
        )
        if 'collector' in f:
            collector_us.append(f['collector'])
        if 'buffer' in f:
            peak_buf = max(peak_buf, f['buffer'])
        if 'loss' in f:
            ue_loss = max(ue_loss, f['loss'])
        if 'eng' in f:
            e = f['eng']
            eng_peak['ram'] = max(eng_peak['ram'], e.get('ram', 0))
            eng_peak['vram'] = max(eng_peak['vram'], e.get('vram', 0))
            eng_peak['vramBudget'] = max(eng_peak['vramBudget'], e.get('vramBudget', 0))
            eng_peak['cpu'] = max(eng_peak['cpu'], e.get('cpu', 0.0))

        if f.get('camera') not in seen:
            link = camera.get(f.get('camera'))
            if link:
                seen.add(f['camera'])
                i, stamp = link
                f['mc'] = i
                f['edit'] = bisect.bisect_right(updates, stamp) - bisect.bisect_right(updates, stamp - 250000000) > 0
                f['linked'] = spans.get(i, {})
        f['effective'] = effective.get(f['cfg'], f['cfg'])
        if cfg_last != f['effective']:
            change = f['t']
            cfg_last = f['effective']
        f['state'] = '切换或初始化' if f['t'] - change < 2 else '流送' if f.get('pending') else '稳定候选'
        if f.get('pending') and f.get('motion') == '静止' and backlog is None:
            backlog = f['t']
        if backlog is not None:
            if f.get('motion') != '静止':
                backlog = None
            elif not f.get('pending'):
                recover.append(round(f['t'] - backlog, 3))
                backlog = None
        path = tuple(f.pop('path'))
        if path not in topo:
            topo[path] = len(topos)
            topos.append(path)
        f['top'] = topo[path]
        if f['phase'] == '游戏':
            base.append(f)
        observed.update(f['v'])
        ev = [f.pop('events'), f.pop('edges'), f.pop('slack', {})]
        evidence[f['id']] = pack(ev) if ev[0] else None
        frames.append(f)

    if initial is not None:
        for m in milestones:
            m['t'] = round(m['t'] - initial, 3)

    # Stratify only raw timeline/DAG evidence. Never downsample base intervals or conditional values.
    selected = {}
    for name, group in [('P95', window(base)), ('最慢', window(base, 95, 100)), ('中位', window(base, 49, 51)), ('其余', frames)]:
        group = [f for f in group if f['id'] not in selected and evidence[f['id']]]
        count = min(60, len(group))
        for f in sorted(group, key=lambda x: hashlib.blake2s(str(x['id']).encode()).digest())[:count]:
            selected[f['id']] = [name, round(len(group) / count, 2), *unpack(evidence[f['id']])]

    cat, opts, groups = inventory(observed | set(legacy))
    marginal = {
        k: [len(v), round(statistics.median(v), 3), round(percentile(v, 95), 3),
            round(percentile(v, 99), 3), round(max(v), 3)]
        for k, v in legacy.items() if v
    }
    for k in legacy:
        if k in cat:
            cat[k][-1] = '历史边际统计 · 未绑定源帧'

    # Read-only comparisons only within same build, device, session and stable state.
    candidates = []
    for f in base:
        c = configs.get(f['cfg'], {})
        if f['state'] != '稳定候选' or f.get('edit') or not c or f.get('motion') == '跳变':
            continue
        key = [
            meta.get('device'), meta.get('commit'), f['scene'], f['backend'], f.get('motion'), f['weather'],
            f['sections'], tuple(round(x, 0) for x in f['xyz']), c.get('RenderInput'), c.get('RenderOutput'),
            c.get('ClipmapVisibleTiles'), c.get('ClipmapCachedChunks'), f.get('budget'),
        ]
        candidates.append(dict(stable=True, match=key, cfg=f['cfg'], ms=f['ms']))
    pairs = list(matched(candidates))

    # Compute session summary and persist to session_summaries for cross-session/device comparison.
    game_ms = [x['ms'] for x in base]
    all_ms = [x['ms'] for x in frames]
    ref_ms = game_ms or all_ms
    p50_val = percentile(ref_ms, 50)
    p95_val = percentile(ref_ms, 95)
    p99_val = percentile(ref_ms, 99)

    # Identify top bottlenecks in P95 cohort for summary & candidate recommendations
    p95_cohort = window(base) if base else window(frames)
    typ_cohort = window(base, 49, 51) if base else window(frames, 49, 51)
    top_nodes = []
    for k in sorted(observed):
        s_vals = [f['v'][k] for f in p95_cohort if k in f['v']]
        if not s_vals:
            continue
        b_vals = [f['v'][k] for f in typ_cohort if k in f['v']]
        s_med = statistics.median(s_vals)
        b_med = statistics.median(b_vals) if b_vals else None
        delta = round(s_med - b_med, 2) if b_med is not None else None
        cp_hits = sum(1 for f in p95_cohort if k in topos[f['top']])
        cp_rate = cp_hits / len(p95_cohort) if p95_cohort else 0.0
        trig = len(s_vals) / len(p95_cohort) if p95_cohort else 0.0
        tag = classify_cost(s_med, b_med, trig, cp_rate)
        top_nodes.append(dict(k=k, name=cat[k][0] if k in cat else k, p95Med=round(s_med, 2),
                              typMed=round(b_med, 2) if b_med is not None else None,
                              delta=delta, cpRate=round(cp_rate, 3), tag=tag))
    top_nodes.sort(key=lambda x: ((x['delta'] or 0) * max(x['cpRate'], 0.25), x['p95Med']), reverse=True)

    cpu_src = base or frames

    def cpu_p95(key):
        value = percentile([x['v'][key] for x in cpu_src if key in x['v']], 95)
        return round(value, 2) if value is not None else None

    summary = dict(
        id=sid, meta=meta, n=len(frames), game=len(base),
        p50=round(p50_val, 2) if p50_val is not None else None,
        p95=round(p95_val, 2) if p95_val is not None else None,
        p99=round(p99_val, 2) if p99_val is not None else None,
        gpu=sum('gpuLight' in x['v'] for x in base),
        ambiguousGpuFrames=sum('ambiguousGpuBatches' in x for x in frames),
        gpuPassFrames=sum(any(k.startswith('gpuPass.') for k in x['v']) for x in base),
        gtP95=cpu_p95('eng.game'),
        rtP95=cpu_p95('eng.render'),
        rhiP95=cpu_p95('eng.rhi'),
        gpuFrameP95=cpu_p95('eng.gpuFrame'),
        cpuOverGpu=sum(
            max(x['v'].get('eng.game', 0), x['v'].get('eng.render', 0), x['v'].get('eng.rhi', 0))
            > x['v'].get('eng.gpuFrame', 0) + 0.5
            for x in cpu_src if 'eng.gpuFrame' in x['v']
        ),
        backend=base[-1]['backend'] if base else (frames[-1]['backend'] if frames else '未知'),
        preset=(configs.get(base[-1]['cfg'], {}).get('QualityPreset') if base else None) or '未知',
        topNodes=top_nodes[:6],
    )

    with db:
        db.executemany('insert or replace into catalog values(?,?)', ((k, pack(v)) for k, v in cat.items()))
        db.execute('insert or replace into comparisons values(?,?,?)', (sid, 'natural', pack(pairs)))
        db.execute('insert or replace into session_summaries values(?,?,?)', (
            sid, time.time(), pack(dict(
                id=sid,
                source=meta.get('source'),
                device=(meta.get('device') or '')[:8],
                cpu=meta.get('cpu'),
                gpu=meta.get('gpu'),
                platform=meta.get('platform'),
                commit=(meta.get('commit') or '')[:8],
                build=meta.get('build'),
                backend=summary['backend'],
                preset=summary['preset'],
                n=summary['n'],
                game=summary['game'],
                p50=summary['p50'],
                p95=summary['p95'],
                p99=summary['p99'],
                top=[f"{x['name']}({x['p95Med']}ms)" for x in top_nodes[:3]],
            ))
        ))

    # Device fingerprints and other sessions belong only in the local comparison view.
    all_sessions = [] if redact else [
        unpack(r[0]) for r in db.execute('select data from session_summaries order by updated desc limit 50')
    ]

    overhead = dict(
        ueHookP95Us=round(percentile(collector_us, 95), 2) if collector_us else None,
        ueBufferPeakBytes=peak_buf,
        ueLost=ue_loss,
        mcLost=mc.get('loss', 0),
        collectorCpuSec=meta.get('collectorCPU'),
        diskBytes=meta.get('bytes'),
        engPeak=eng_peak,
    )
    coverage = Counter(v[3] for v in cat.values())

    if redact:
        meta = {k: meta[k] for k in ['source', 'commit', 'platform', 'build', 'status'] if k in meta}
        summary['id'] = 'shared'
        summary['meta'] = meta
        scenes = {}
        for f in frames:
            for k in ['xyz', 'camera', 'gpuOrigin']:
                f.pop(k, None)
            # Both ordinary imports and shot replays can use a local path as their scene name.
            scene = f.get('scene')
            f['scene'] = scenes.setdefault(scene, len(scenes) + 1)
        configs = {k: {x: y for x, y in v.items() if x != 'RendererPid' and str(y).replace('.', '').isnumeric()}
                   for k, v in configs.items()}

    study = {}
    if route and not redact:
        try:
            study = json.loads(route.with_suffix('.json').read_text(encoding='utf8'))
        except (OSError, ValueError):
            pass
    compact = _encode_frames(frames)
    payload = dict(
        summary=summary,
        mc=mc,
        study=study, route=[] if redact else read_route(route),
        compact=compact, nearby=nearby.samples if nearby else [],
        configs=configs,
        cat=cat,
        opts=opts,
        groups=groups,
        paths=topos,
        samples=selected,
        marginal=marginal,
        pairs=pairs,
        recover=recover,
        milestones=milestones,
        sessions=all_sessions,
        overhead=overhead,
        coverage=dict(coverage),
        generated=time.time(),
    )
    text = json.dumps(payload, separators=(',', ':'), ensure_ascii=False, allow_nan=False).replace('<', '\\u003c')
    page = Path(__file__).with_name('view.html').read_text(encoding='utf8').replace('/*INSPECTOR*/', Path(__file__).with_name('inspector.js').read_text(encoding='utf8')).replace('/*PAYLOAD*/', text)
    temp = target.with_suffix('.partial')
    temp.write_text(page, encoding='utf8')
    temp.replace(target)
    return summary
