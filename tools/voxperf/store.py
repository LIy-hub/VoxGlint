"""Local, replayable journal index. Cursor changes commit with the rows."""
import csv
import hashlib
import io
import json
import math
import re
import sqlite3
import time
import zipfile
import zlib
from collections import Counter, defaultdict
from pathlib import Path

from .model import analyze, percentile, union


def classify_phase(scene, world, play, foreground):
    """Split startup, load, menu, background and gameplay. Unfocused play is background."""
    world, play, foreground = int(world), int(play), int(foreground)
    if world and play:
        return '游戏' if foreground else '后台'
    if world:
        return '菜单'
    if int(scene):
        return '加载'
    return '启动'


def pack(x):
    return zlib.compress(json.dumps(x, ensure_ascii=False, separators=(',', ':'), allow_nan=False).encode(), 2)


def unpack(x):
    return json.loads(zlib.decompress(x))


def settings(s):
    return dict(re.findall(r'([\w.\-]+)=([^\s]+)', s))


SCHEMA_VERSION = 2


def connect(path):
    db = sqlite3.connect(path, timeout=15)
    db.execute('pragma journal_mode=WAL')
    db.execute('pragma synchronous=NORMAL')
    ver = db.execute('pragma user_version').fetchone()[0]
    if ver > SCHEMA_VERSION:
        raise ValueError(f'A newer version of VoxPerf (v{ver}) is required')
    db.executescript("""
    CREATE TABLE IF NOT EXISTS sessions(id TEXT PRIMARY KEY, created REAL, meta BLOB);
    CREATE TABLE IF NOT EXISTS cursors(session TEXT,source TEXT,offset INTEGER,PRIMARY KEY(session,source));
    CREATE TABLE IF NOT EXISTS events(session TEXT,source TEXT,seq INTEGER,kind TEXT,frame INTEGER,data BLOB,
      PRIMARY KEY(session,source,seq)) WITHOUT ROWID;
    CREATE INDEX IF NOT EXISTS frame_events ON events(session,source,frame,kind);
    CREATE TABLE IF NOT EXISTS frames(session TEXT,id INTEGER,ms REAL,phase TEXT,config TEXT,data BLOB,
      PRIMARY KEY(session,id)) WITHOUT ROWID;
    CREATE TABLE IF NOT EXISTS configs(session TEXT,id TEXT,data BLOB,PRIMARY KEY(session,id));
    CREATE TABLE IF NOT EXISTS artifacts(session TEXT,path TEXT,kind TEXT,data BLOB,PRIMARY KEY(session,path));
    CREATE TABLE IF NOT EXISTS comparisons(session TEXT,contrast TEXT,data BLOB,PRIMARY KEY(session,contrast));
    CREATE TABLE IF NOT EXISTS catalog(id TEXT PRIMARY KEY,data BLOB);
    CREATE TABLE IF NOT EXISTS session_summaries(id TEXT PRIMARY KEY, updated REAL, data BLOB);
    CREATE VIEW IF NOT EXISTS dependencies AS SELECT session,id,json_extract(payload,'$.edges') edges FROM
        (SELECT session,id,vox_unpack(data) payload FROM frames);
    """)
    if ver < SCHEMA_VERSION:
        db.execute(f'PRAGMA user_version={SCHEMA_VERSION}')
    db.create_function('vox_unpack', 1, lambda b: zlib.decompress(b).decode())
    return db


def frame_row(db, sid, item):
    db.execute('insert or replace into frames values(?,?,?,?,?,?)',
               (sid, item['id'], item['ms'], item['phase'], item['cfg'], pack(item)))


def ingest(db, sid, root):
    n = 0
    with db:
        for source in ['ue', 'mc']:
            path = root / (source + '.tsv')
            if not path.exists():
                continue
            cursor = db.execute('select offset from cursors where session=? and source=?', (sid, source)).fetchone()
            offset = cursor[0] if cursor else 0
            with path.open('rb') as f:
                f.seek(offset)
                for _ in range(25000):
                    raw = f.readline()
                    if not raw.endswith(b'\n'):
                        break
                    line = raw.decode('utf8', 'replace').rstrip('\r\n').split('\t')
                    kind = line[0]
                    try:
                        fid = int(line[1]) if source == 'ue' and kind in ('F', 'G', 'S', 'R', 'L', 'E', 'P', 'M', 'K', 'T', 'I') else (
                            int(line[1]) if source == 'mc' and kind in ('F', 'S') else -1)
                        if kind == 'C' and source == 'ue':
                            db.execute('insert or replace into configs values(?,?,?)',
                                       (sid, line[1], pack(dict(settings(line[4]), RHI=line[3], reportedAt=line[2]))))
                        if kind == 'F' and source == 'ue':
                            ms = (float(line[3]) - float(line[2])) * 1000
                            if not math.isfinite(ms) or ms <= 0:
                                raise ValueError()
                            phase = classify_phase(line[5], line[6], line[7], line[16])
                            frame_row(db, sid, dict(
                                id=fid, t=float(line[2]), ms=round(ms, 4), phase=phase, cfg=line[4],
                                scene=line[5], xyz=list(map(float, line[8:11])), sections=int(line[11]),
                                pending=int(line[12]), camera=line[13], backend=line[14], preset=line[15],
                                budget=line[17],
                                weather='雷暴' if float(line[19]) > .1 else '多云' if float(line[18]) > .5 else '晴或少云',
                                loss=int(line[20]), collector=float(line[21]), buffer=int(line[22]),
                            ))
                            if len(line) > 32:
                                frames_extra = dict(
                                    gameMs=float(line[23]), renderMs=float(line[24]), rhiMs=float(line[25]),
                                    gpuMs=float(line[26]), presentMs=float(line[27]), cpuPct=float(line[28]),
                                    ram=int(float(line[29])), vram=int(float(line[30])),
                                    draws=int(line[31]), prims=int(line[32]))
                                # Re-write the same frame with engine counters attached.
                                payload = dict(
                                    id=fid, t=float(line[2]), ms=round(ms, 4), phase=phase, cfg=line[4],
                                    scene=line[5], xyz=list(map(float, line[8:11])), sections=int(line[11]),
                                    pending=int(line[12]), camera=line[13], backend=line[14], preset=line[15],
                                    budget=line[17],
                                    weather='雷暴' if float(line[19]) > .1 else '多云' if float(line[18]) > .5 else '晴或少云',
                                    loss=int(line[20]), collector=float(line[21]), buffer=int(line[22]),
                                    **frames_extra)
                                frame_row(db, sid, payload)
                    except (ValueError, IndexError):
                        kind = 'invalid'
                        fid = -1
                    db.execute('insert or ignore into events values(?,?,?,?,?,?)',
                               (sid, source, offset, kind, fid, pack(line)))
                    offset += len(raw)
                    n += 1
            db.execute('insert or replace into cursors values(?,?,?)', (sid, source, offset))
    return n


def execution(f, events):
    """Build a per-source-frame observed path before computing any group statistics."""
    origin = f['t']
    nodes = []
    edges = []
    values = {}
    rt = {}

    def tick(x):
        return round((float(x) - origin) * 1000, 4)

    def node(key, a, b, lane='GT', clock='UE', **extra):
        nodes.append(dict(id=key, start=a, end=b, lane=lane, clock=clock, **extra))
        values[key] = round(b - a, 4)

    last = None
    draw_node = None
    rt_stages = None
    # The editor can draw before the first BeginFrame and then reuse source
    # frame 0. GPU readbacks arrive later and have no per-draw identity. Keep
    # the raw batches in the journal, but never guess which belongs to the frame.
    gpu_batches = sum(row[0] == 'G' for row in events)
    prev_gt_end = None
    for r in events:
        kind = r[0]
        if kind == 'S':
            key = r[2]
            if key in values:
                key += '.' + str(len(nodes))
            s_a, s_b = tick(r[3]), tick(r[4])
            # Automatically expose UE Engine GT work between ABridgeViewer::Tick end and Draw start (SendAllEndOfFrameUpdates / GC / Actor ticks)
            if r[2] == 'draw' and prev_gt_end is not None and s_a - prev_gt_end >= 0.05 and 'gt_post_tick' not in values:
                node('gt_post_tick', prev_gt_end, s_a)
                if last:
                    edges.append(dict(a=last, b='gt_post_tick', proof='GT 引擎内部阶段 (Tick 后至 Draw 前)', kind='schedule'))
                last = 'gt_post_tick'
            node(key, s_a, s_b, wait=key == 'rt_wait')
            # Only instrumented synchronous GT call sites. No CPU->GPU completion inference.
            if last:
                edges.append(dict(a=last, b=key, proof='GT 同一线程顺序', kind='schedule'))
            last = key
            prev_gt_end = s_b
            if r[2] == 'draw':
                draw_node = key
        elif kind == 'R':
            rt[int(r[2])] = (tick(r[3]), tick(r[4]))
        elif kind == 'I' and len(r) == 9:
            try:
                f['lamps'] = list(map(int, r[2:]))
            except ValueError:
                pass
        elif kind == 'T' and len(r) >= 7:
            rt_stages = [tick(x) if float(x) > 0 else None for x in r[2:7]]
        elif kind == 'G' and gpu_batches == 1:
            stamps = list(map(int, r[3:8]))
            f['gpuOrigin'] = str(stamps[0])
            f['readback'] = tick(r[2])
            prev_gpu = None
            for k, a, b in zip(['gpuSetup', 'gpuBase', 'gpuLight', 'gpuPost'], stamps, stamps[1:]):
                node(k, (a - stamps[0]) / 1000, (b - stamps[0]) / 1000, 'Graphics', 'GPU', span=True)
                if prev_gpu:
                    edges.append(dict(a=prev_gpu, b=k, proof='GPU 图形队列时间戳顺序', kind='schedule'))
                prev_gpu = k
        elif kind == 'L':
            for k, v in zip(['shadow', 'lumen', 'mega', 'cloudFog', 'waterTrans', 'sky', 'other'], r[2:]):
                fv = float(v)
                if fv > 0:
                    values['fx.' + k] = round(fv, 4)
        elif kind == 'E' and len(r) >= 13:
            gt_ms, rt_ms, rhi_ms, gpu_ms, pres_ms = (float(x) for x in r[2:7])
            draws, prims = int(r[7]), int(r[8])
            cpu_pct = float(r[9])
            ram_mb, vram_mb, vram_budget = int(r[10]), int(r[11]), int(r[12])
            f['eng'] = dict(gt=gt_ms, rt=rt_ms, rhi=rhi_ms, gpu=gpu_ms, pres=pres_ms,
                            draws=draws, prims=prims, cpu=cpu_pct, ram=ram_mb,
                            vram=vram_mb, vramBudget=vram_budget)
            values['eng.game'] = round(gt_ms, 4)
            values['eng.gtWait'] = round(max(0.0, f['ms'] - gt_ms), 4)
            values['eng.render'] = round(rt_ms, 4)
            values['eng.rhi'] = round(rhi_ms, 4)
            values['eng.present'] = round(pres_ms, 4)
            values['eng.gpuFrame'] = round(gpu_ms, 4)
        elif kind == 'P' and len(r) >= 3:
            # Fine-grained per-pass GPU busy/wait stats from FEndOfPipeStats (source-frame tagged).
            for token in r[2].split(';'):
                if '=' not in token or ':' not in token:
                    continue
                prefix, rest = token.split(':', 1)
                name, raw_val = rest.rsplit('=', 1)
                try:
                    val = float(raw_val)
                except ValueError:
                    continue
                if not math.isfinite(val) or val <= 0:
                    continue
                if prefix == 'W':
                    values['gpuWait.' + name] = round(val, 4)
                else:
                    values['gpuPass.' + name] = round(val, 4)
    if 0 in rt and 1 in rt and rt[1][1] <= rt[0][1]:
        a, b = rt[1][1], rt[0][1]
        node('rtSpan', a, b, 'RT', span=True)
        f['submitDelay'] = round(a - rt[1][0], 4)
        f['rtOverlap'] = round(max(0, min(f['ms'], b) - max(0, a)), 4)
        f['rtTail'] = round(max(0, b - f['ms']), 4)
        if draw_node:
            # Inferred cross-thread edge: excluded from deterministic critical path by default.
            edges.append(dict(a=draw_node, b='rtSpan', proof='GT Draw 提交至 RT 标记（推断边，默认排除）',
                              kind='inferred', inferred=True))
        # Split RT span into 6 exact RenderThread CPU sub-stages when T record is present.
        if rt_stages:
            t_pv, t_pb, t_eb, t_pp, t_ev = rt_stages
            pts = [
                ('rt_scene_proxy', a, t_pv),
                ('rt_cull_setup', t_pv, t_pb),
                ('rt_basepass', t_pb, t_eb),
                ('rt_lighting', t_eb, t_pp),
                ('rt_post', t_pp, t_ev),
                ('rt_rdg_exec', t_ev, b),
            ]
            prev_rt = None
            for rk, ra, rb in pts:
                if ra is not None and rb is not None and rb >= ra:
                    node(rk, ra, rb, 'RT', 'UE', parent='rtSpan')
                    if prev_rt:
                        edges.append(dict(a=prev_rt, b=rk, proof='RT 同一线程渲染阶段顺序', kind='schedule'))
                    prev_rt = rk
    result = analyze(nodes, edges, last)
    if gpu_batches > 1:
        f['ambiguousGpuBatches'] = gpu_batches
        result['issues'].append(f'同一源帧有 {gpu_batches} 组 GPU 时间戳，无法唯一匹配，已排除分段计时')
    f.update(v=values, path=result.get('path', []), issues=result['issues'],
             events=nodes, edges=edges, slack=result.get('slack', {}),
             overlap=result.get('overlap', {}))
    f['gap'] = round(max(0, f['ms'] - union((x['start'], x['end']) for x in nodes if x['lane'] == 'GT')), 4)
    return f


def rows(db, sid):
    iterator = iter(db.execute(
        "select frame,data from events where session=? and source='ue' and frame>=0 and kind in ('G','S','R','L','E','P','T','I') order by frame,seq",
        (sid,),
    ))
    ev = next(iterator, None)
    prev = None
    for fid, payload in db.execute('select id,data from frames where session=? order by id', (sid,)):
        f = unpack(payload)
        if 't' in f:
            group = []
            while ev and ev[0] <= fid:
                if fid == ev[0]:
                    group.append(unpack(ev[1]))
                ev = next(iterator, None)
            execution(f, group)
            for src, dst in (
                ('gameMs', 'eng.game'), ('renderMs', 'eng.render'), ('rhiMs', 'eng.rhi'),
                ('gpuMs', 'eng.gpuFrame'), ('presentMs', 'eng.present'),
            ):
                if src in f and f[src] is not None:
                    f['v'][dst] = round(float(f[src]), 4)
            if prev and f['scene'] == prev['scene'] and fid == prev['id'] + 1:
                speed = math.dist(prev['xyz'], f['xyz']) * 1000 / prev['ms']
                f['speed'] = round(speed, 2)
                f['motion'] = '跳变' if speed >= 45 or math.dist(prev['xyz'], f['xyz']) >= 8 else '静止' if speed < .15 else '移动' if speed < 12 else '高速移动'
            prev = f
        yield f


def _parse_bridge_timing(raw_csv):
    """Parse UE BridgePerfCommand bridge-timing.csv into per-stage distributions."""
    stages = defaultdict(list)
    events = []
    for row in csv.DictReader(io.StringIO(raw_csv.decode('utf-8-sig', 'replace'))):
        stage = row.get('Stage')
        if not stage:
            continue
        try:
            ms = float(row.get('Milliseconds') or 0.0)
            frame = int(row.get('GameFrame') or 0)
            counter = int(row.get('Counter') or 0)
        except (ValueError, TypeError):
            continue
        if math.isfinite(ms) and ms > 0:
            stages['bridgeTiming.' + stage].append(ms)
        events.append((frame, stage, counter, ms))
    return stages, len(events)


def _parse_lod_frames(raw_csv):
    """Parse lod_frames.csv into marginal metrics and coverage summary."""
    metrics = defaultdict(list)
    count = 0
    for row in csv.DictReader(io.StringIO(raw_csv.decode('utf-8-sig', 'replace'))):
        count += 1
        for k, raw_v in row.items():
            if not k or raw_v is None or raw_v == '':
                continue
            try:
                v = float(raw_v)
            except ValueError:
                continue
            if math.isfinite(v):
                metrics['lod.' + k].append(v)
    return metrics, count


def legacy(db, path):
    """Import existing VoxGlint captures (ZIP, frames.csv, bridge-timing.csv, bridge-clock.json,
    lod_frames.csv, timing.utrace, settings snapshots). Timing summaries from CSV remain marginal
    unless source IDs are present."""
    path = Path(path)
    if path.is_file() and path.suffix == '.zip':
        with zipfile.ZipFile(path) as archive:
            names = {e.filename: e for e in archive.infolist() if not e.is_dir()}
            if sum(e.file_size for e in names.values()) > 512 * 1024 ** 2:
                raise ValueError('archive too large')
            files = {k: archive.read(k) for k in names if not k.endswith('.jfr') or names[k].file_size < 16 * 1024 ** 2}
            for k, e in names.items():
                if k not in files:
                    files[k] = f'jfr_size={e.file_size}'.encode()
    elif path.is_file():
        files = {path.name: path.read_bytes()}
    else:
        base = path
        files = {
            str(f.relative_to(base)): f.read_bytes()
            for f in base.rglob('*')
            if f.is_file()
            and (
                f.suffix in ('.json', '.csv', '.effective')
                or f.name in ('status.txt', 'settings.txt', 'DONE.txt', 'INVALID.txt',
                              'launch.txt', 'requested.txt', 'effective.txt', 'shot.ini',
                              'minecraftue-graphics.txt', 'minecraftue-quality.txt', 'minecraftue-clipmap.json')
            )
            and f.stat().st_size < 256 * 1024 ** 2
        }
        for t in base.rglob('*.utrace'):
            files[str(t.relative_to(base))] = str(t.stat().st_size).encode()
    digest = hashlib.sha256()
    for key, raw in sorted(files.items()):
        digest.update(key.encode() + b'\0' + hashlib.sha256(raw).digest())
    sid = 'import-' + digest.hexdigest()[:16]
    if db.execute('select 1 from sessions where id=?', (sid,)).fetchone():
        return sid
    with db:
        meta = {'source': '历史导入', 'evidence': str(path), 'completion': {}, 'missing': [],
                'present': [], 'bridgeTiming': {}, 'lodSummary': {}, 'zipPerf': {}}
        db.execute('insert into sessions values(?,?,?)', (sid, time.time(), pack(meta)))
        fid = 0
        extra_marginal = defaultdict(list)
        clock_json = None
        summary_json = None
        latency_json = None
        timing_csv_raw = None

        for name, raw in sorted(files.items()):
            leaf = Path(name).name
            meta['present'].append(leaf)
            if leaf in ('status.txt', 'DONE.txt', 'INVALID.txt', 'summary.json', 'ue-summary.json'):
                meta['completion'][name] = raw[:500].decode('utf8', 'replace')
            if leaf == 'bridge-clock.json':
                try:
                    clock_json = json.loads(raw.decode('utf-8-sig'))
                    meta['bridgeClock'] = clock_json
                except ValueError:
                    pass
            elif leaf == 'summary.json':
                try:
                    summary_json = json.loads(raw.decode('utf-8-sig'))
                except ValueError:
                    pass
            elif leaf == 'bridge-latency.json':
                try:
                    latency_json = json.loads(raw.decode('utf-8-sig'))
                    meta['zipPerf']['latencyEvents'] = len(latency_json.get('events', []))
                    meta['zipPerf']['foregroundFrames'] = latency_json.get('foregroundFrames')
                    meta['zipPerf']['timingDropped'] = latency_json.get('timingDropped')
                except ValueError:
                    pass
            elif leaf == 'bridge-timing.csv':
                timing_csv_raw = raw
                stages, ev_count = _parse_bridge_timing(raw)
                meta['bridgeTiming'] = {
                    'events': ev_count,
                    'stages': {k: [len(v), percentile(v, 50), percentile(v, 95), max(v)] for k, v in stages.items()},
                }
                for k, v in stages.items():
                    extra_marginal[k].extend(v)
            elif leaf == 'lod_frames.csv':
                lod_m, lod_n = _parse_lod_frames(raw)
                meta['lodSummary'] = {
                    'rows': lod_n,
                    'metrics': {k: [len(v), percentile(v, 50), percentile(v, 95), max(v)] for k, v in lod_m.items()},
                }
                for k, v in lod_m.items():
                    extra_marginal[k].extend(v)
            elif leaf == 'motion-smoothness.json':
                try:
                    meta['zipPerf']['motion'] = json.loads(raw.decode('utf-8-sig'))
                except ValueError:
                    pass

            if leaf != 'frames.csv':
                db.execute('insert or replace into artifacts values(?,?,?,?)', (sid, name, leaf, zlib.compress(raw, 1)))
                continue

            prefix = Path(name).parent

            def read(k):
                key_path = str(prefix / k) if str(prefix) != '.' else k
                return files.get(key_path, b'').decode('utf-8-sig', 'replace')

            cfg = settings(read('effective.txt') + ' ' + read('settings.txt') + ' ' + read('launch.txt')
                           + ' ' + read('minecraftue-graphics.txt'))
            ident = hashlib.sha256(pack(cfg)).hexdigest()[:10]
            db.execute('insert or replace into configs values(?,?,?)', (sid, ident, pack(cfg)))
            for row in csv.DictReader(io.StringIO(raw.decode('utf-8-sig', 'replace'))):
                try:
                    ms = float(row.get('FrameTime') or row.get('FrameMs'))
                except (ValueError, TypeError):
                    continue
                if not math.isfinite(ms) or ms <= 0:
                    continue

                def number(k):
                    try:
                        return float(row.get(k))
                    except (ValueError, TypeError):
                        return None

                values = {
                    k: v for k in row
                    if k and k not in ('FrameMs', 'FrameTime')
                    and (k.startswith(('GPU/', 'Exclusive/', 'McVoxel/', 'MinecraftVoxel'))
                         or k.endswith(('ThreadTime', 'Ms')) or k == 'GPUTime')
                    and (v := number(k)) is not None and math.isfinite(v)
                }
                fid += 1
                phase = '历史 · 阶段未知'
                if 'McShot/Pass' in row:
                    phase = '回放' if number('McShot/Pass') and not number('McShot/Readback') else '回放准备或读回'
                frame_row(db, sid, dict(
                    id=fid, ms=ms, phase=phase, cfg=ident,
                    backend=cfg.get('preset') or cfg.get('QualityPreset', '未知'),
                    scene=name + ' #' + str(row.get('McShot/Pass', '')),
                    v={}, marginal=values, path=[], events=[], edges=[],
                ))

        # If bridge-timing.csv + bridge-clock.json + summary.json + bridge-latency.json are all present,
        # also run interaction_latency.analyze() for cross-process paired latency.
        if latency_json and clock_json and summary_json and timing_csv_raw:
            try:
                import sys as _sys
                tools_dir = str(Path(__file__).resolve().parents[1])
                if tools_dir not in _sys.path:
                    _sys.path.insert(0, tools_dir)
                import interaction_latency as il
                ev_rows = [
                    il.Event(int(r['Scene']), r['Stage'], int(r['Sequence']), int(r['Detail']),
                             int(r['Counter']), float(r['Milliseconds']))
                    for r in csv.DictReader(io.StringIO(timing_csv_raw.decode('utf-8-sig', 'replace')))
                ]
                meta['interactionLatency'] = il.analyze(latency_json, clock_json, summary_json, ev_rows)
            except Exception as exc:
                meta['interactionLatencyError'] = str(exc)

        if extra_marginal:
            db.execute('insert or replace into artifacts values(?,?,?,?)',
                       (sid, '_extra_marginal.json', 'marginal', pack(dict(extra_marginal))))

        meta['files'] = sorted(files)
        expected = ['frames.csv', 'bridge-clock.json', 'bridge-timing.csv', 'lod_frames.csv', 'timing.utrace']
        meta['missing'] = [k for k in expected if not any(Path(n).name == k for n in files)]
        db.execute('update sessions set meta=? where id=?', (pack(meta), sid))
    return sid


def merge_db(dst_db, src_path):
    """Offline deduplicated merge of another VoxPerf SQLite database into dst_db."""
    src = connect(src_path)
    merged, skipped = [], []
    try:
        existing = {r[0] for r in dst_db.execute('select id from sessions')}
        src_sessions = src.execute('select id, created, meta from sessions').fetchall()
        with dst_db:
            for sid, created, meta in src_sessions:
                if sid in existing:
                    skipped.append(sid)
                    continue
                dst_db.execute('insert into sessions values(?,?,?)', (sid, created, meta))
                for table in ('frames', 'events', 'configs', 'artifacts', 'comparisons'):
                    rows_data = src.execute(f'select * from {table} where session=?', (sid,)).fetchall()
                    if rows_data:
                        qs = ','.join('?' * len(rows_data[0]))
                        dst_db.executemany(f'insert or ignore into {table} values({qs})', rows_data)
                for row_s in src.execute('select id, updated, data from session_summaries where id=?', (sid,)):
                    dst_db.execute('insert or replace into session_summaries values(?,?,?)', row_s)
                merged.append(sid)
            for cid, cdata in src.execute('select id, data from catalog'):
                dst_db.execute('insert or ignore into catalog values(?,?)', (cid, cdata))
    finally:
        src.close()
    return merged, skipped
