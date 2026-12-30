import json
import tempfile
import unittest
import zipfile
from pathlib import Path

from tools.voxperf.catalog import loom_instance
from tools.voxperf.model import Histogram, analyze, classify_cost, matched, percentile, simulate_what_if, window
from tools.voxperf.report import report
from tools.voxperf.store import classify_phase, connect, execution, ingest, legacy, merge_db, pack, rows


def node(id, a, b, lane='GT', **kw):
    return dict(id=id, start=a, end=b, lane=lane, clock='ue', **kw)


def edge(a, b, **extra):
    return dict(a=a, b=b, proof='dispatch', **extra)


class TestSession(unittest.TestCase):
    def test_launcher_follows_loom_instance(self):
        with tempfile.TemporaryDirectory() as d:
            bridge = Path(d)
            for version in ('26.2', '26.3', '26.4.1', '1.20.1'):
                target = bridge / 'targets' / version
                target.mkdir(parents=True)
                (target / 'gradle.properties').touch()
            props = bridge / 'gradle.properties'
            props.write_bytes(b'# minecraft_version=26.2\r\nminecraft_version=26.3\r\n')
            self.assertEqual(loom_instance('default', bridge), ('26.3', bridge / 'run-mc26.3'))
            self.assertEqual(loom_instance('26.2', bridge), ('26.2', bridge / 'run'))
            self.assertEqual(loom_instance('1.20.1', bridge), ('1.20.1', bridge / 'run-mc1.20.1'))
            props.write_text('minecraft_version = 26.4.1\n')
            self.assertEqual(loom_instance('default', bridge), ('26.4.1', bridge / 'run-mc26.4.1'))
            props.write_text('minecraft_version=26.9\n')
            with self.assertRaises(ValueError):
                loom_instance('default', bridge)

    def test_shared_report_excludes_local_session_history_and_replay_paths(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            db = connect(':memory:')
            self.addCleanup(db.close)
            capture = root / 'captures' / 'PRIVATE_REPLAY'
            capture.mkdir(parents=True)
            (capture / 'frames.csv').write_text('FrameTime,McShot/Pass\n12,1\n22,2\n')
            (capture / 'effective.txt').write_text('RendererPid=987654321 r.VolumetricFog=1\n')
            sid = legacy(db, capture.parent)
            db.execute('update sessions set meta=? where id=?', (pack(dict(
                device='DEVID001-extra', cpu='PRIVATE_CPU', gpu='PRIVATE_GPU', source='local',
                requested={'settings': 'PRIVATE_SETTINGS'})), sid))
            other = dict(id='OTHER_SESSION', device='DEVID002', gpu='OTHER_GPU')
            db.execute('insert into session_summaries values(?,?,?)', (other['id'], 1, pack(other)))
            local, share = root / 'report.html', root / 'share.html'
            original = report(db, sid, local)
            shared = report(db, sid, share, redact=True)
            self.assertEqual((shared['n'], shared['p95']), (2, original['p95']))
            private_html = local.read_text(encoding='utf8')
            exported_html = share.read_text(encoding='utf8')
            for marker in (sid, 'DEVID001', 'PRIVATE_CPU', 'PRIVATE_GPU', 'PRIVATE_SETTINGS',
                           'OTHER_SESSION', 'DEVID002', 'OTHER_GPU', 'PRIVATE_REPLAY', '987654321'):
                self.assertIn(marker, private_html)
                self.assertNotIn(marker, exported_html)
            payload, _ = json.JSONDecoder().raw_decode(exported_html.partition('const D=')[2])
            self.assertEqual(payload['sessions'], [])
            self.assertEqual(len(payload['compact']['dicts']['scene']), 2)
            self.assertEqual(next(iter(payload['configs'].values())), {'r.VolumetricFog': '1'})
            self.assertEqual(db.execute('select count(*) from session_summaries').fetchone()[0], 2)

    def test_live_lights_and_route(self):
        from tools.voxperf.context import read_route
        f = execution(dict(id=2, ms=20, t=0), [['I', '2','48','3','1','0','1','0','5']])
        self.assertEqual(f['lamps'], [48,3,1,0,1,0,5])
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / 'route.jsonl'
            path.write_text(json.dumps(dict(frame=42, pose=2, cycle=1, requested=[62,0]))+'\n{"frame":')
            self.assertEqual(read_route(path), [[42,2,1,62,0]])

    def test_nearby_and_intervals(self):
        from tools.voxperf.context import Nearby, intervals
        db = connect(':memory:')
        row = ['N','1000000000','1','1','65','2','0','0','1','2100','0','4','1','3','2.3',
               'stone=21;', 'lantern=3;', 'red_stained_glass=4;', '290000']
        db.execute("insert into events values('s','mc',1,'N',-1,?)", (pack(row),))
        nearby = Nearby(db, 's')
        f = dict(scene='1', xyz=[1,65,2])
        nearby.attach(f, (1, 1200000000))
        self.assertEqual(nearby.samples[f['ctx']]['lights'], 3)
        for scene,x,t in [('2',1,1200000000), ('1',9,1200000000), ('1',1,1900000000)]:
            stale = dict(scene=scene, xyz=[x,65,2])
            nearby.attach(stale,(1,t))
            self.assertNotIn('ctx',stale)
        f['events'] = [node('a',0,5),node('b',1,4),node('c',8,16),
                       node('rtSpan',3,10,'RT'),node('gpu',0,100,'Graphics')]
        self.assertEqual(len(intervals(f)),5)
        self.assertEqual(f['overlapMs'],4)
        db.close()

    def test_percentile_and_ties(self):
        self.assertEqual(percentile(range(1, 101), 95), 95)
        self.assertEqual(len(window([dict(ms=2)] * 50)), 50)
        self.assertIsNone(percentile([], 95))
        self.assertEqual(len(window([dict(ms=i) for i in range(100)])), 3)
        self.assertEqual(percentile([1] * 90 + [5] * 10, 95), 5)

    def test_join_and_slack_and_what_if(self):
        n = [node('u', 0, 1), node('a', 1, 8, 'A'), node('b', 1, 5, 'B'), node('v', 8, 9)]
        e = [edge('u', 'a'), edge('u', 'b'), edge('a', 'v'), edge('b', 'v')]
        r = analyze(n, e, 'v')
        self.assertEqual(r['path'], ['u', 'a', 'v'])
        self.assertEqual(r['slack']['b'], 3)
        self.assertEqual(r['overlap']['ue'], [9, 4])
        # Cycle detection
        self.assertFalse(analyze(n, e + [edge('v', 'u')], 'v')['path'])
        self.assertIn('依赖环', analyze(n, e + [edge('v', 'u')], 'v')['issues'])
        # Broken chain detection
        self.assertTrue(analyze(n, [edge('unknown', 'a')])['issues'])
        # What-if simulation recomputes parallel branch: halving 'a' (7 -> 3.5) makes 'b' (4) critical!
        sim = simulate_what_if(n, e, 'v', 'a', scale=0.5)
        self.assertTrue(sim['valid'])
        self.assertEqual(sim['before_ms'], 9.0)
        self.assertEqual(sim['after_ms'], 6.0)  # u(1) + b(4) + v(1) = 6, NOT 5.5!
        self.assertEqual(sim['after_path'], ['u', 'b', 'v'])
        self.assertTrue(sim['branch_switched'])
        self.assertIn('固定调度', sim['caveat'])

    def test_self_dedup(self):
        n = [node('p', 0, 10), node('a', 1, 5, parent='p'), node('b', 3, 8, parent='p'), node('c', 0, 10, 'IO', parent='p')]
        # Same-lane children a=[1,5] union b=[3,8] => [1,8] = 7; IO child c is separate lane so not subtracted.
        self.assertEqual(analyze(n, [])['weights']['p'], 3)

    def test_version_wait_and_clock_mismatch(self):
        n = [node('write@-1', 0, 7, 'worker', write=3), node('wait', 2, 9, wait=True, read=3)]
        e = [edge('write@-1', 'wait', resource='page')]
        # Exposed suffix of wait after producer finishes at t=7 is 9-7=2.
        self.assertEqual(analyze(n, e, 'wait')['weights']['wait'], 2)
        # Clock mismatch rejected
        n[0]['clock'] = 'gpu'
        self.assertFalse(analyze(n, e, 'wait')['path'])
        # Resource version mismatch rejected
        n[0].update(clock='ue', write=4)
        self.assertFalse(analyze(n, e, 'wait')['path'])

    def test_no_frankenframe(self):
        # Construct frames where 'a' is slow on odd frames and 'b' is slow on even frames.
        # Individual node P95s would be a=10 and b=10 (sum=20), but no real frame ever exceeds 11ms!
        frames = []
        for i in range(40):
            a, b = (10, 1) if i % 2 == 0 else (1, 10)
            f = execution(dict(id=i + 1, t=i, ms=11.0), [['S', i + 1, 'a', i, i + a / 1000], ['S', i + 1, 'b', i + a / 1000, i + 0.011]])
            frames.append(f)
        self.assertEqual(percentile([f['ms'] for f in frames], 95), 11.0)
        # Every single real frame has sum(a+b) == 11, never 20.
        self.assertTrue(all(abs(f['v']['a'] + f['v']['b'] - 11.0) < 1e-3 for f in frames))
        # Individual node P95s are both 10, proving stitching node P95s would be a fake 20ms frame.
        self.assertEqual(percentile([f['v']['a'] for f in frames], 95), 10.0)
        self.assertEqual(percentile([f['v']['b'] for f in frames], 95), 10.0)

    def test_inferred_edge_excluded_by_default(self):
        f = execution(
            dict(id=1, t=0.0, ms=16.0),
            [
                ['S', 1, 'draw', 0.001, 0.005],
                ['R', 1, 1, 0.001, 0.003],
                ['R', 1, 0, 0.005, 0.009],
            ],
        )
        # Inferred edge draw -> rtSpan exists in edges, but is marked inferred=True and excluded from default path.
        inferred_edges = [e for e in f['edges'] if e.get('inferred')]
        self.assertEqual(len(inferred_edges), 1)
        self.assertNotIn('rtSpan', f['path'])

    def test_natural_matching(self):
        a = [dict(match=['m', 1], cfg=str(i), ms=20 + i, stable=True) for i in range(2)]
        self.assertEqual(list(matched(a, 1))[0][-1], 1)
        a[0]['match'][0] = 'other'
        self.assertFalse(list(matched(a, 1)))

    def test_multiple_gpu_draws_share_one_source_frame(self):
        # Two startup draws (or two views) cannot be joined by source ID alone.
        for fid in (0, 47):
            f = {'id': fid, 't': 1., 'ms': 16.}
            events = [['G', fid, 1.02, 200, 400, 500, 600, 800],
                      ['S', fid, 'draw', 1.001, 1.004],
                      ['G', fid, 1.05, 1200, 1500, 1900, 2000, 2100]]
            result = execution(f, events)
            self.assertEqual(result['ambiguousGpuBatches'], 2)
            self.assertTrue(result['issues'])
            self.assertEqual(result['v'], {'draw': 3.0})
            self.assertNotIn('readback', result)
            self.assertNotIn('gpuOrigin', result)
            self.assertEqual(len(result['events']), 1)

    def test_late_result_engine_passes_and_resume(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            db = connect(root / 'x.db')
            p = root / 'ue.tsv'
            # Frame 1 & 2, plus partial line G for frame 1 (simulating mid-write crash/resume)
            p.write_text(
                ''.join('F\t%d\t%d\t%d\t1\t1\t1\t1\t0\t0\t0\t1\t0\t1\tx\t0\t1\t1\t0\t0\t0\t0\t0\n' % (i, i, i + 1) for i in (1, 2))
                + 'E\t1\t8.5\t6.2\t2.1\t14.0\t0.8\t1200\t450000\t35.0\t2048\t1536\t4096\n'
                + 'P\t1\tB:Graphics0_VolumetricCloud=4.2500;W:Graphics0_VolumetricCloud=0.3000;B:Compute0_MinecraftVoxelTrace=2.1000\n'
                + 'G\t1\t3'
            )
            self.assertEqual(ingest(db, 's', root), 4)
            self.assertEqual(ingest(db, 's', root), 0)
            # Complete the partial G line
            with p.open('a') as f:
                f.write('\t0\t1000\t1000\t2000\t3000\n')
            ingest(db, 's', root)
            a, b = rows(db, 's')
            # Delayed GPU readback attributed to source frame 1, NOT frame 2!
            self.assertEqual(a['v']['gpuBase'], 0)
            self.assertNotIn('gpuBase', b['v'])
            self.assertEqual(a['readback'], 2000)
            self.assertEqual(a['v']['gpuPass.Graphics0_VolumetricCloud'], 4.25)
            self.assertEqual(a['v']['gpuWait.Graphics0_VolumetricCloud'], 0.3)
            self.assertEqual(a['v']['gpuPass.Compute0_MinecraftVoxelTrace'], 2.1)
            self.assertEqual(a['v']['eng.present'], 0.8)
            self.assertEqual(a['v']['eng.game'], 8.5)
            self.assertEqual(a['v']['eng.render'], 6.2)
            self.assertEqual(a['v']['eng.rhi'], 2.1)
            self.assertEqual(a['v']['eng.gpuFrame'], 14.0)
            self.assertEqual(a['eng']['draws'], 1200)
            db.close()

    def test_legacy_multi_format_and_merge_and_redact(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            cap = root / 'cap'
            cap.mkdir()
            (cap / 'frames.csv').write_text('Frame,FrameTime,GPUTime,GPU/VolumetricCloud,McVoxel/Rays\n0,20,17,4.2,2\n1,30,22,7.1,2\n')
            (cap / 'bridge-timing.csv').write_text('GameFrame,Scene,Stage,Sequence,Milliseconds,Counter,Detail\n1,1,bridgeTick,1,2.5,100,0\n')
            (cap / 'bridge-clock.json').write_text(json.dumps(dict(requestId=1, session='1', frequency=1000, start=1, end=1000)))
            (cap / 'lod_frames.csv').write_text('Frame,VisibleTiles,Backlog\n1,128,4\n2,130,0\n')
            (cap / 'settings.txt').write_text('preset=High\nr.VolumetricCloud=1\n')
            (cap / 'status.txt').write_text('complete\n')

            db1 = connect(root / 'db1.sqlite')
            sid = legacy(db1, cap)
            # Deduplicated re-import returns same sid
            self.assertEqual(sid, legacy(db1, cap))
            self.assertEqual(len(list(rows(db1, sid))), 2)
            # Marginal CSV stats are NOT falsely bound as per-frame causal events
            self.assertEqual(next(rows(db1, sid))['v'], {})
            res = report(db1, sid, root / 'r.html')
            self.assertEqual(res['n'], 2)
            # Redacted export works
            report(db1, sid, root / 'share.html', redact=True)
            self.assertTrue((root / 'share.html').stat().st_size > 1000)

            # Test ZIP import
            zpath = root / 'perf.zip'
            with zipfile.ZipFile(zpath, 'w') as zf:
                zf.writestr('ue-summary.json', json.dumps(dict(requestId=1, state='complete')))
                zf.writestr('bridge-latency.json', json.dumps(dict(requestId=1, foregroundFrames=10, timingDropped=0, events=[])))
            zsid = legacy(db1, zpath)
            self.assertNotEqual(zsid, sid)

            # Offline multi-machine DB merge & dedup
            db2 = connect(root / 'db2.sqlite')
            merged, skipped = merge_db(db2, root / 'db1.sqlite')
            self.assertEqual(len(merged), 2)
            self.assertEqual(skipped, [])
            merged2, skipped2 = merge_db(db2, root / 'db1.sqlite')
            self.assertEqual(merged2, [])
            self.assertEqual(len(skipped2), 2)
            db1.close()
            db2.close()

    def test_histogram_merge_matches_raw_percentile(self):
        left, right, merged = Histogram(width=0.1, limit=250), Histogram(width=0.1, limit=250), Histogram(width=0.1, limit=250)
        values = list(range(1, 101))
        for x in values[:40]:
            left.add(x)
        for x in values[40:]:
            right.add(x)
        merged.merge(left).merge(right)
        self.assertEqual(merged.n, 100)
        self.assertEqual(percentile(values, 95), 95)
        self.assertAlmostEqual(merged.percentile(95), 95.1, places=5)
        other = Histogram(width=0.2)
        with self.assertRaises(ValueError):
            merged.merge(other)

    def test_phase_keeps_startup_when_unfocused(self):
        self.assertEqual(classify_phase(0, 0, 0, 0), '启动')
        self.assertEqual(classify_phase(1, 0, 0, 0), '加载')
        self.assertEqual(classify_phase(1, 1, 0, 1), '菜单')
        self.assertEqual(classify_phase(1, 1, 1, 1), '游戏')
        self.assertEqual(classify_phase(1, 1, 1, 0), '后台')

    def test_gpu_queue_edges_stay_on_gpu_clock(self):
        f = execution(
            dict(id=1, t=0.0, ms=16.0),
            [
                ['S', 1, 'draw', 0.001, 0.005],
                ['G', 1, 0.020, 1000, 2000, 5000, 8000, 9000],
            ],
        )
        gpu_edges = [e for e in f['edges'] if e['a'].startswith('gpu') or e['b'].startswith('gpu')]
        self.assertEqual([e['a'] + '→' + e['b'] for e in gpu_edges],
                         ['gpuSetup→gpuBase', 'gpuBase→gpuLight', 'gpuLight→gpuPost'])
        self.assertTrue(all(e['proof'] == 'GPU 图形队列时间戳顺序' for e in gpu_edges))
        self.assertNotIn('gpuLight', f['path'])
        self.assertAlmostEqual(f['v']['gpuLight'], 3.0)

    def test_classify_cost(self):
        self.assertEqual(classify_cost(5.0, 1.0, 0.9, 0.8), '高频阻塞增量')
        self.assertEqual(classify_cost(4.0, 0.0, 0.1, 0.1), '偶发尖峰')
        self.assertEqual(classify_cost(3.0, 2.9, 0.95, 0.1), '常驻成本')


if __name__ == '__main__':
    unittest.main()
