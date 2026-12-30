import csv
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import unittest

from architecture import performance as perf


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2), encoding="utf-8")


def make_policy():
    h = "a" * 64
    return {
        "schema": perf.SCHEMA, "baseline_commit": perf.BASELINE, "created_utc": "2024-01-01T00:00:00Z",
        "cohort": {
            "scene": "static", "game_version": "26.3", "route_sha256": h, "world_sha256": h,
            "config_sha256": h, "engine_sha256": h, "resources_sha256": h, "machine_sha256": h,
            "driver": "fixture", "render_path": "dx12-software-lumen", "output_resolution": [2560,1440],
            "internal_resolution": [1920,1080], "cache":"warm", "build":"Shipping",
            "frame_generation": False, "fps_cap": None, "vsync": False, "warmup_seconds": 1,
            "start_event":"ready", "end_event":"route_end", "power_profile":"fixture"
        },
        "pair_count": 10, "order_seed": 42, "bootstrap_seed": 244,
        "stutter_margin_per_minute": 0.1,
        "relative_floor": {k: 1 for k, (mode, _) in perf.CORE.items() if mode == "relative_percent"},
        "thermal_limits": {"cpu_temp_max_c": 90, "gpu_temp_max_c": 90, "cpu_freq_min_mhz": 500, "gpu_freq_min_mhz": 500},
        "stage_metrics": {"gt_ms": {"statistic":"p95","absolute_margin_ms":0.1}},
        "event_metrics": {"input": {"min_count":20,"mode":"relative_percent","margin":3,"relative_floor_ms":1}}
    }


def write_csv(path, cols, data):
    with path.open("w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(cols)
        w.writerows(data)


def ref(path):
    return {"path": path.name, "sha256": perf.sha_file(path)}


def utc(dt):
    return dt.isoformat().replace("+00:00","Z")


def make_data(root, p, kind, increase=0., aa_delta=0., stutter=False, hard_failures=None):
    origin = datetime(2024,1,2 if kind=="aa" else 4,tzinfo=timezone.utc)
    runs = []
    for i, s in enumerate(perf.scheduled_pairs(p,kind)):
        for pos, side in enumerate(s["order"],1):
            k = 2*i+pos
            stem = f"{kind}-{k:02}"
            offset = (k + (100 if kind=="ab" else 0)) * 100_000_000_000
            fac = 1. + (increase if side == "B" else aa_delta if kind=="aa" and pos==2 else 0.)
            delta = round(20_000_000 * fac)
            fs = []
            for j in range(3100):
                duration = 120_000_000 if side=="B" and stutter and j==10 else delta
                if fs:
                    a = fs[-1][2]
                else:
                    a = offset
                fs.append((j,a,a+duration,1,p["cohort"]["render_path"],"base",10))
            frame_path = root / (stem+"-frames.csv")
            write_csv(frame_path,perf.FRAME_COLS+["gt_ms"],fs)
            a,b = fs[0][1],fs[-1][2]
            ts = list(range(a,b,1_000_000_000))+[b]
            tel_path = root / (stem+"-tel.csv")
            write_csv(tel_path, perf.TEL_COLS,[(t,1_000_000,2_000_000,1000,1000,50,50,0) for t in ts])
            ev_path = root / (stem+"-events.csv")
            write_csv(ev_path,perf.EVENT_COLS,[(f"e{j}", "input",a+j*1_000_000_000,a+j*1_000_000_000+10_000_000) for j in range(20)])
            start = origin + timedelta(seconds=100*k)
            end = start + timedelta(seconds=90)
            runs.append({
                "pair_id":s["pair_id"], "position":pos, "variant":side,"run_id":stem,"launch_id":"launch-"+stem,
                "commit":perf.BASELINE if side=="A" else "b"*40, "renderer_sha256":"a"*64 if side=="A" else "b"*64,
                "bridge_sha256":"c"*64 if side=="A" else "d"*64, "started_utc":utc(start),"ended_utc":utc(end),
                "cohort":p["cohort"], "flags":{f:True for f in perf.FLAGS},
                "frames":ref(frame_path),"telemetry":ref(tel_path),"events":ref(ev_path)
            })
    obj = {"schema":perf.SCHEMA,"kind":kind,"capture_origin":"synthetic","policy_sha256":perf.canonical_sha(p),"runs":runs,"hard_failures":hard_failures or []}
    path = root/(kind+".json")
    write_json(path,obj)
    return path, obj


class PerformanceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.root = Path(cls.tmp.name)
        cls.p = make_policy()
        cls.p_path = cls.root/"policy.json"
        write_json(cls.p_path, cls.p)
        cls.aa_path, _ = make_data(cls.root,cls.p,"aa")
        cls.ab_path, _ = make_data(cls.root,cls.p,"ab")
        cls.frozen_path = cls.root/"freeze.json"
        cls.receipt = perf.freeze(cls.p_path, cls.aa_path, now=datetime(2024,1,3,tzinfo=timezone.utc))
        write_json(cls.frozen_path,cls.receipt)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def edited(self, kind, edit):
        source = self.aa_path if kind=="aa" else self.ab_path
        obj = perf.read_json(source)
        edit(obj)
        path = self.root/"edited.json"
        write_json(path,obj)
        return path

    def test_full_gate_entrypoint(self):
        result = subprocess.run([sys.executable,"-B",str(Path(perf.__file__)),"compare","--policy",str(self.p_path),
                                 "--aa",str(self.aa_path),"--freeze",str(self.frozen_path),"--ab",str(self.ab_path)],
                                capture_output=True,text=True)
        self.assertEqual(result.returncode,0,result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["status"],"PASS")
        self.assertEqual(report["capture_origin"],"synthetic")
        self.assertFalse(report["native_provenance_verified"])
        self.assertEqual(len(report["runs"]),20)
        self.assertEqual(report["metrics"]["frame_p95_ms"]["median_delta"],0.)
        self.assertEqual(len(report["metrics"]["frame_p95_ms"]["pairs"]),10)
        self.assertEqual(report["scope"].split(";")[0],"numerical performance gate only")

    def test_balanced_randomized_order(self):
        rows = perf.scheduled_pairs(self.p,"ab")
        self.assertEqual(sum(x["order"]=="AB" for x in rows),5)
        self.assertEqual(sum(x["order"]=="BA" for x in rows),5)
        self.assertEqual(rows,perf.scheduled_pairs(self.p,"ab"))
        self.assertNotEqual(rows,perf.scheduled_pairs(dict(self.p,order_seed=43),"ab"))

    def test_reject_incomplete_pairs(self):
        path = self.edited("ab",lambda d:d["runs"].pop())
        with self.assertRaisesRegex(perf.EvidenceError,"missing or surplus"):
            perf.dataset(path,self.p,"ab")

    def test_reject_changed_order(self):
        path = self.edited("ab",lambda d:d["runs"].reverse())
        with self.assertRaisesRegex(perf.EvidenceError,"pair order"):
            perf.dataset(path,self.p,"ab")

    def test_reject_reused_independent_launch(self):
        path = self.edited("ab",lambda d:d["runs"][1].update(launch_id=d["runs"][0]["launch_id"]))
        with self.assertRaisesRegex(perf.EvidenceError,"reused"):
            perf.dataset(path,self.p,"ab")

    def test_reject_artifact_substitute(self):
        def change(d):
            next(r for r in d["runs"] if r["variant"]=="A")["commit"]="0"*40
        path=self.edited("ab",change)
        with self.assertRaisesRegex(perf.EvidenceError,"fixed A"):
            perf.dataset(path,self.p,"ab")

    def test_reject_route_mismatch(self):
        path=self.edited("ab",lambda d:d["runs"][0]["cohort"].update(route_sha256="c"*64))
        with self.assertRaisesRegex(perf.EvidenceError,"cohort changed"):
            perf.dataset(path,self.p,"ab")

    def test_reject_noncomplete_flag(self):
        path=self.edited("ab",lambda d:d["runs"][0]["flags"].update(timing_only=False))
        with self.assertRaisesRegex(perf.EvidenceError,"flags"):
            perf.dataset(path,self.p,"ab")

    def test_reject_bad_trace_hash(self):
        path=self.edited("ab",lambda d:d["runs"][0]["frames"].update(sha256="0"*64))
        with self.assertRaisesRegex(perf.EvidenceError,"hash mismatch"):
            perf.dataset(path,self.p,"ab")

    def test_reject_tampered_freeze(self):
        fake=self.root/"fake.json"
        v=perf.read_json(self.frozen_path)
        v["aa_report"]["metrics"]["frame_median_ms"]["margin"]=100
        write_json(fake,v)
        with self.assertRaisesRegex(perf.EvidenceError,"does not reproduce"):
            perf.compare(self.p_path,self.aa_path,fake,self.ab_path)

    def test_reject_nonfinite_and_duplicate_json_keys(self):
        p=self.root/"invalid.json"
        for s in ('{"a":1,"a":2}','{"a":NaN}'):
            p.write_text(s)
            with self.assertRaises(perf.EvidenceError):
                perf.read_json(p)

    def test_reject_missing_frame_with_valid_hash(self):
        source=self.root/"ab-01-frames.csv"
        bad=self.root/"missing.csv"
        lines=source.read_text().splitlines()
        bad.write_text("\n".join(lines[:40]+lines[41:])+"\n")
        path=self.edited("ab",lambda d:d["runs"][0].update(frames=ref(bad)))
        with self.assertRaisesRegex(perf.EvidenceError,"missing/overlapping"):
            perf.dataset(path,self.p,"ab")

    def test_reject_short_trace(self):
        source=self.root/"ab-01-frames.csv"
        bad=self.root/"short.csv"
        bad.write_text("\n".join(source.read_text().splitlines()[:241])+"\n")
        with self.assertRaisesRegex(perf.EvidenceError,"insufficient continuous"):
            perf.parse_frames(bad,self.p)

    def test_reject_generated_or_background_frame(self):
        source=self.root/"ab-01-frames.csv"
        for field in (3,5):
            path=self.root/"wrong-frame.csv"
            lines=source.read_text().splitlines()
            row=lines[2].split(",")
            row[field]="0" if field==3 else "generated"
            lines[2]=",".join(row)
            path.write_text("\n".join(lines)+"\n")
            with self.assertRaisesRegex(perf.EvidenceError,"background, wrong render path, or generated"):
                perf.parse_frames(path,self.p)

    def test_reject_telemetry_gap_and_throttle(self):
        t=self.root/"ab-01-tel.csv"
        lines=t.read_text().splitlines()
        _,_,a,b=perf.parse_frames(self.root/"ab-01-frames.csv",self.p)
        bad=self.root/"gap.csv"
        bad.write_text("\n".join(lines[:5]+lines[6:])+"\n")
        with self.assertRaisesRegex(perf.EvidenceError,"gap"):
            perf.parse_telemetry(bad,self.p,a,b)
        line=lines[2].split(",")
        line[-1]="1"
        lines[2]=",".join(line)
        bad.write_text("\n".join(lines)+"\n")
        with self.assertRaisesRegex(perf.EvidenceError,"throttling"):
            perf.parse_telemetry(bad,self.p,a,b)

    def test_reject_sparse_interaction(self):
        bad=self.root/"sparse.csv"
        bad.write_text("\n".join((self.root/"ab-01-events.csv").read_text().splitlines()[:20])+"\n")
        _,_,a,b=perf.parse_frames(self.root/"ab-01-frames.csv",self.p)
        with self.assertRaisesRegex(perf.EvidenceError,"insufficient samples"):
            perf.parse_events(bad,self.p,a,b)

    def test_reject_a_a_order_bias(self):
        mk = {k:100 for k in perf.metric_defs(self.p)}
        # Systematically second run +1%: under the 2% margin but repeatably different.
        pairs=[(f"p{i}",mk,dict(mk,frame_median_ms=101)) for i in range(10)]
        result=perf.aa_report(self.p,{"pairs":pairs,"runs":[],"failures":[]})
        self.assertEqual(result["metrics"]["frame_median_ms"]["status"],"UNCERTAIN")

    def test_reject_a_a_noise_envelope(self):
        mk={k:100 for k in perf.metric_defs(self.p)}
        pairs=[(f"p{i}",mk,dict(mk,frame_median_ms=(96 if i%2 else 104))) for i in range(10)]
        result=perf.aa_report(self.p,{"pairs":pairs,"runs":[],"failures":[]})
        self.assertEqual(result["metrics"]["frame_median_ms"]["observed_noise_envelope"],4)
        self.assertEqual(result["status"],"UNCERTAIN")

    def test_confirmed_submargin_regression(self):
        with tempfile.TemporaryDirectory() as d:
            ab,_=make_data(Path(d),self.p,"ab",increase=.01)
            out=perf.compare(self.p_path,self.aa_path,self.frozen_path,ab)
        self.assertEqual(out["status"],"FAIL")
        self.assertTrue(out["metrics"]["frame_p95_ms"]["confirmed_regression"])
        self.assertAlmostEqual(out["metrics"]["frame_median_ms"]["median_delta"],1.)

    def test_new_stutter_hard_failure(self):
        with tempfile.TemporaryDirectory() as d:
            ab,_=make_data(Path(d),self.p,"ab",stutter=True)
            out=perf.compare(self.p_path,self.aa_path,self.frozen_path,ab)
        self.assertEqual(out["status"],"FAIL")
        self.assertTrue(out["metrics"]["stutters_per_minute"]["new_stutter_outside_aa"])

    def test_hard_failure_overrides_equal_performance(self):
        path=self.edited("ab",lambda d:d.update(hard_failures=["resource leak seen by native verifier"]))
        out=perf.compare(self.p_path,self.aa_path,self.frozen_path,path)
        self.assertEqual(out["status"],"FAIL")
        self.assertIn("resource leak",out["hard_failures"][0])

    def test_relative_floor_blocks_division_by_tiny_baseline(self):
        with self.assertRaisesRegex(perf.EvidenceError,"below predeclared relative floor"):
            perf.deltas([("p",{"x":0.1},{"x":0.2})],"x",{"mode":"relative_percent","floor":1})

    def test_weighted_residency_not_sample_majority(self):
        self.assertEqual(perf.weighted_median([(100, 1)]*10 + [(200, 100)]), 200)

    def test_stamp_requires_full_utc(self):
        with self.assertRaises(perf.EvidenceError):
            perf.timestamp("2024-01-01Z", "capture")

    def test_pair_bootstrap(self):
        self.assertEqual(perf.bootstrap([1]*10,31),(1,1))
        lo,hi=perf.bootstrap([-1]*5+[1]*5,31)
        self.assertLessEqual(lo,0)
        self.assertGreaterEqual(hi,0)


if __name__=="__main__":
    unittest.main()
