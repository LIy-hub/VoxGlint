"""Synthetic mutation tests for visual P0 (no capture or native-render claim)."""
from __future__ import annotations

import copy
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import numpy as np
from PIL import Image

from architecture import visual as v

CANDIDATE = "a" * 40
SCRIPT = Path(v.__file__).resolve()


class VisualContractTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.samples = [
            dict(ordinal=i, event=event, camera_sha256=hashlib.sha256(str(i).encode()).hexdigest(),
                 sample_time_ns=100_000_000 * i)
            for i, event in enumerate(("cave_enter", "fixed", "cave_exit"))
        ]
        self.policy = dict(schema=v.SCHEMA, baseline_commit=v.BASELINE, evidence_kind="synthetic",
                           scene="cave", route_sha256="1"*64, render_contract_sha256="2"*64,
                           width=24, height=19, mode="exact", min_aa_pairs=10, min_ab_pairs=3,
                           max_sample_gap_ns=100_000_000,
                           samples=self.samples,
                           regions=[
                               dict(name="full", rect=[0,0,24,19], motion="full",
                                    caps=dict.fromkeys(v.METRICS,0.0)),
                               dict(name="cave_wall", rect=[1,1,8,8], motion="static",
                                    caps=dict.fromkeys(v.METRICS,0.0)),
                               dict(name="door", rect=[15,10,9,9], motion="dynamic",
                                    caps=dict.fromkeys(v.METRICS,0.0)),
                           ])
        self.policy_file = self.root / "policy.json"
        self.policy_sha = self.save(self.policy_file, self.policy)
        self.aa = self.root / "aa.json"
        self.ab = self.root / "ab.json"
        self.cal = self.root / "cal.json"
        self.report = self.root / "result.json"

    def save(self, target, obj):
        data = json.dumps(obj, sort_keys=True, allow_nan=False).encode()
        target.write_bytes(data)
        return v.sha256(data)

    def make_run(self, run_id, commit, mutate=None):
        directory = self.root / run_id
        directory.mkdir()
        frames = []
        for i, sample in enumerate(self.samples):
            rgb = np.full((19,24,3), 25, np.uint8)
            rgb[13:17,15+i:18+i] = (130,180,230)
            rgb[2:7,2:7] = (15,15,15)
            if mutate:
                mutate(rgb, i)
            f = directory / f"{i}.png"
            Image.fromarray(rgb).save(f)
            frames.append(dict(sample=sample, file=f.name, sha256=v.sha256(f.read_bytes())))
        result = {k:self.policy[k] for k in ("schema","evidence_kind","scene",
                  "render_contract_sha256","route_sha256","width","height")}
        result.update(commit=commit, run_id=run_id, frames=frames)
        self.save(directory / "run.json", result)
        return f"{run_id}/run.json"

    def make_pairs(self, out, prefix, n, commit, mutate=None):
        pairs=[]
        for i in range(n):
            left = self.make_run(f"{prefix}{i}a", v.BASELINE)
            right = self.make_run(f"{prefix}{i}b", commit, mutate)
            pairs.append(dict(pair_id=f"{prefix}{i}", left=left,right=right))
        data = dict(schema=v.SCHEMA, pairs=pairs)
        self.save(out, data)
        return data

    def run_cli(self, mode, *args, expect=0):
        cp = subprocess.run([sys.executable, "-B", str(SCRIPT), mode,
                             "--policy",str(self.policy_file),"--policy-sha256",self.policy_sha,
                             *map(str,args)], capture_output=True, text=True)
        self.assertEqual(cp.returncode, expect, cp.stdout + cp.stderr)
        return cp

    def make_cal(self, mutate=None, expect=0):
        self.make_pairs(self.aa,"aa",10,v.BASELINE,mutate)
        self.run_cli("calibrate","--pairs",self.aa,"--out",self.cal,expect=expect)
        self.cal_sha=v.sha256(self.cal.read_bytes())

    def compare(self, expect=0, extra=()):
        return self.run_cli("compare","--pairs",self.ab, "--calibration",self.cal,
                             "--calibration-sha256",self.cal_sha,"--aa-pairs",self.aa,"--candidate",CANDIDATE,
                             "--out",self.report,*extra,expect=expect)

    def load(self, path):
        return json.loads(path.read_text())

    def alter_manifest(self, entry, mut):
        path = self.root / entry
        data=self.load(path)
        mut(data)
        self.save(path,data)

    def noisy(self, cap=0.2):
        self.policy["mode"]="noisy"
        for r in self.policy["regions"]:
            r["caps"] = dict.fromkeys(v.METRICS,cap)
        self.policy_sha=self.save(self.policy_file,self.policy)

    def test_exact_pass_cli_artifacts_and_no_overwrite(self):
        self.make_cal()
        self.make_pairs(self.ab,"ab",3,CANDIDATE)
        review = self.root / "review"
        self.compare(extra=("--artifacts",review))
        result=self.load(self.report)
        self.assertEqual(result["status"],"synthetic_metric_pass")
        self.assertEqual(result["p0_gate"],"not_evaluated")
        self.assertEqual(result["human_review"],"not_performed")
        self.assertEqual(len(list(review.glob("*.png"))),6)
        self.compare(expect=2)

    def test_cave_light_leak_one_pixel(self):
        self.make_cal()
        self.make_pairs(self.ab,"ab",3,CANDIDATE,
                        lambda a,i: a.__setitem__((3,3), (95,95,95)) if i==1 else None)
        self.compare(expect=1)
        result=self.load(self.report)
        self.assertEqual(result["status"],"metric_fail")
        peak=result["pairs"][0]["peaks"]["cave_wall"]["light_leak_max"]
        self.assertEqual(peak["ordinal"],1)
        self.assertGreater(peak["value"],0.05)
        self.assertEqual(result["pairs"][0]["first_violation"]["ordinal"],1)

    def test_rgb_color_shift_with_similar_luminance(self):
        a=np.zeros((4,4,3))
        b=a.copy()
        a[...,0]=0.7152
        b[...,1]=0.2126
        m=v.spatial(a,b)
        self.assertAlmostEqual(m["luma_max"],0.,places=12)
        self.assertGreater(m["rgb_max"],0.7)
        self.assertGreater(m["rgb_bias_max"],0.7)

    def test_object_edge_displacement(self):
        a=np.zeros((11,13,3))
        a[4:8,4:8]=1
        b=np.roll(a,1,axis=1)
        m=v.spatial(a,b)
        self.assertGreater(m["edge_max"],0.9)
        self.assertGreater(m["ssim_tile_loss_max"],0.1)
        self.assertAlmostEqual(m["rgb_bias_max"],0)

    def test_flicker_and_lag_are_temporal(self):
        a=np.zeros((5,5,3))
        bright=np.full_like(a,0.5)
        t=v.temporal(bright,a,a,bright)
        self.assertEqual(t["temporal_rgb_max"],1.0)
        self.assertAlmostEqual(t["temporal_luma_max"],1.)
        self.assertGreater(t["temporal_rgb_mae"],0.0)

    def test_exact_aa_mutation_cannot_calibrate(self):
        self.make_cal(lambda a,i: a.__setitem__((3,3), (26,26,26)),expect=1)
        self.assertEqual(self.load(self.cal)["status"],"uncertain_unstable_aa")
        self.make_pairs(self.ab,"ab",3,CANDIDATE)
        self.compare(expect=2)

    def test_noisy_aa_frozen_bound_accepts_same_variation(self):
        self.noisy()
        mutation=lambda a,i: a.__setitem__((3,3), (16,16,16))
        self.make_cal(mutation)
        self.make_pairs(self.ab,"ab",3,CANDIDATE,mutation)
        self.compare()
        cal=self.load(self.cal)
        self.assertGreater(cal["bounds"]["cave_wall"]["rgb_max"],0.)
        self.assertEqual(cal["bound_method"],
                         "observed_max_of_independent_pair_maxima_not_confidence_bound")

    def test_noisy_aa_unstable_over_prefrozen_cap(self):
        self.noisy(cap=0.0001)
        self.make_cal(lambda a,i: a.__setitem__((3,3), (50,50,50)),expect=1)
        self.assertEqual(self.load(self.cal)["status"],"uncertain_unstable_aa")

    def test_noisy_ab_over_frozen_bound_rejected_even_under_cap(self):
        self.noisy()
        self.make_cal(lambda a,i: a.__setitem__((3,3),(16,16,16)))
        self.make_pairs(self.ab,"ab",3,CANDIDATE,
                        lambda a,i: a.__setitem__((3,3),(19,19,19)))
        self.compare(expect=1)
        self.assertEqual(self.load(self.report)["status"],"metric_fail")

    def test_missing_frame_rejected(self):
        self.make_cal()
        pairs=self.make_pairs(self.ab,"ab",3,CANDIDATE)
        self.alter_manifest(pairs["pairs"][0]["right"],lambda p:p["frames"].pop(1))
        self.compare(expect=2)
        self.assertFalse(self.report.exists())

    def test_temporal_mismatch_and_wrong_camera_rejected(self):
        self.make_cal()
        pairs=self.make_pairs(self.ab,"ab",3,CANDIDATE)
        entry=pairs["pairs"][0]["right"]
        before=self.load(self.root/entry)
        for field,value in (("event","wrong"),("ordinal",2),("sample_time_ns",1),
                            ("camera_sha256","9"*64),("ordinal",True)):
            with self.subTest(field=field,value=value):
                self.save(self.root/entry,before)
                self.alter_manifest(entry,lambda p:p["frames"][1]["sample"].__setitem__(field,value))
                self.compare(expect=2)

    def test_png_hash_mismatch(self):
        self.make_cal()
        pairs=self.make_pairs(self.ab,"ab",3,CANDIDATE)
        frame=(self.root/pairs["pairs"][0]["right"]).parent/"0.png"
        frame.write_bytes(frame.read_bytes()+b"stale")
        self.compare(expect=2)

    def test_wrong_color_mode_dimensions_and_layout(self):
        self.make_cal()
        pairs=self.make_pairs(self.ab,"ab",3,CANDIDATE)
        entry=pairs["pairs"][0]["right"]
        path=(self.root/entry).parent/"0.png"
        for mode,size in (("RGBA",(24,19)),("RGB",(23,19)),("L",(24,19))):
            with self.subTest(mode=mode,size=size):
                Image.new(mode,size).save(path)
                self.alter_manifest(entry,lambda p:p["frames"][0].__setitem__("sha256",v.sha256(path.read_bytes())))
                self.compare(expect=2)

    def test_wrong_commit_or_render_contract_rejected(self):
        self.make_cal()
        pairs=self.make_pairs(self.ab,"ab",3,CANDIDATE)
        entry=pairs["pairs"][0]["right"]
        before=self.load(self.root/entry)
        for field,value in (("commit","b"*40),("render_contract_sha256","3"*64),
                            ("route_sha256","4"*64),("evidence_kind","runtime")):
            self.save(self.root/entry,before)
            self.alter_manifest(entry,lambda p:p.__setitem__(field,value))
            self.compare(expect=2)

    def test_repeated_runs_and_insufficient_aa(self):
        pairs=self.make_pairs(self.aa,"aa",10,v.BASELINE)
        before=copy.deepcopy(pairs)
        pairs["pairs"].pop()
        self.save(self.aa,pairs)
        self.run_cli("calibrate","--pairs",self.aa,"--out",self.cal,expect=2)
        before["pairs"][1]["left"]=before["pairs"][0]["left"]
        self.save(self.aa,before)
        self.run_cli("calibrate","--pairs",self.aa,"--out",self.cal,expect=2)

    def test_reused_calibration_run_in_ab_rejected(self):
        self.make_cal()
        pairs=self.make_pairs(self.ab,"ab",3,CANDIDATE)
        pairs["pairs"][0]["left"]=self.load(self.aa)["pairs"][0]["left"]
        self.save(self.ab,pairs)
        self.compare(expect=2)

    def test_policy_and_calibration_hash_freeze(self):
        self.make_cal()
        self.make_pairs(self.ab,"ab",3,CANDIDATE)
        original=self.policy_file.read_bytes()
        self.policy_file.write_bytes(original+b"\n")
        self.compare(expect=2)
        self.policy_file.write_bytes(original)
        self.cal.write_bytes(self.cal.read_bytes()+b"\n")
        self.compare(expect=2)

    def test_calibration_invalid_bounds_even_if_rehashed(self):
        self.noisy()
        self.make_cal()
        self.make_pairs(self.ab,"ab",3,CANDIDATE)
        obj=self.load(self.cal)
        obj["bounds"]["full"]["rgb_max"]=0.01
        self.cal_sha=self.save(self.cal,obj)
        self.compare(expect=2)

    def test_no_missing_or_clipped_regions(self):
        self.policy["regions"][0]["rect"]=[1,1,22,17]
        self.policy_sha=self.save(self.policy_file,self.policy)
        self.make_pairs(self.aa,"aa",10,v.BASELINE)
        self.run_cli("calibrate","--pairs",self.aa,"--out",self.cal,expect=2)

    def test_file_path_escape(self):
        self.make_cal()
        pairs=self.make_pairs(self.ab,"ab",3,CANDIDATE)
        self.alter_manifest(pairs["pairs"][0]["right"],
                            lambda p:p["frames"][0].__setitem__("file","../ab0a/0.png"))
        self.compare(expect=2)

    def test_duplicate_json_keys_rejected(self):
        self.make_cal()
        pairs=self.make_pairs(self.ab,"ab",3,CANDIDATE)
        text=self.ab.read_text()
        self.ab.write_text(text[:-1]+', "schema": "bad"}')
        self.compare(expect=2)

    def test_original_aa_bytes_rechecked_against_frozen_calibration(self):
        self.make_cal()
        self.make_pairs(self.ab,"ab",3,CANDIDATE)
        aa_pairs = self.load(self.aa)
        entry = aa_pairs["pairs"][0]["right"]
        image = (self.root/entry).parent/"0.png"
        with Image.open(image) as source:
            data = np.array(source)
        data[3,3] = 99
        Image.fromarray(data).save(image)
        self.alter_manifest(entry,lambda p:p["frames"][0].__setitem__("sha256",v.sha256(image.read_bytes())))
        self.compare(expect=2)

    def test_hardlinked_capture_with_distinct_run_ids_rejected(self):
        import os
        self.make_cal()
        pairs=self.make_pairs(self.ab,"ab",3,CANDIDATE)
        left=(self.root/pairs["pairs"][0]["left"]).parent/"0.png"
        right=(self.root/pairs["pairs"][0]["right"]).parent/"0.png"
        right.unlink()
        os.link(left,right)
        self.compare(expect=2)

    def test_frozen_sample_gap_rejected(self):
        self.policy["max_sample_gap_ns"]=99_999_999
        self.policy_sha=self.save(self.policy_file,self.policy)
        self.make_pairs(self.aa,"aa",10,v.BASELINE)
        self.run_cli("calibrate","--pairs",self.aa,"--out",self.cal,expect=2)

    def test_ssim_partial_tiles_and_tiny_regions(self):
        for shape in ((2,2),(19,24),(11,13),(8,8),(9,7),(7,9)):
            a=np.zeros(shape)
            b=a.copy()
            self.assertEqual(v.tile_ssim_loss(a,b),0.)
            b[-1,-1]=1
            self.assertGreater(v.tile_ssim_loss(a,b),0.)


if __name__=="__main__":
    unittest.main()
