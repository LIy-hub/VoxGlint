"""Offline acceptance tests for the Metal benchmark reader. Run with unittest."""
import contextlib
import csv
import io
import json
import tempfile
import unittest
from pathlib import Path

from voxel_gi_profile import (check_noise_samples, cloud_changes, phases, prepare, recovery, report,
                              preset_backend, read_rows, report_edits, section_batches, verify_tests, check_bridge_streams)
from voxel_gi_report import (check_noise, check_noise_budgets, check_optics, check_pose_budgets, check_tunnel,
                             check_shore, check_study_routes, check_views, collect, pose_coverage,
                             water_redraws, compare_redraws, cinematic_lighting, capture_versions, check_versions)


class ProfileTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def fixture(self, modes=("native", "lumen")):
        prepare(self.root, "filter", list(modes), 20)
        header = ["GPUTime", "FrameTime", "McShot/Index", "McShot/Pass", "McShot/Travel",
                  "McShot/Readback", "McShot/Sections", "McShot/Pending", "McShot/VoxelGI",
                  "McShot/LumenGI", "McVoxel/Resident", "GPU/McVoxelTrace"]
        # UE grows columns while capturing. Only the trailing header is complete.
        rows = [header[:6], [0, 0, 0, 0, 0, 0]]
        for i, mode in enumerate(modes, 1):
            lumen = int(mode == "lumen")
            for j in range(288):
                png = int(j % 72 >= 68)
                rows.append([500 if png else i * 10, 30, j + 1, i, 0, png,
                             1732, 0, 1 - lumen, lumen, 125 * (1-lumen), 2.5 * (1-lumen)])
        rows.extend([header, ["[HasHeaderRowAtEnd]", "1"]])
        (self.root / "DONE.txt").write_text("OK")
        return rows

    def write(self, rows):
        with (self.root / "frames.csv").open("w", newline="") as output:
            csv.writer(output).writerows(rows)

    def test_repeated_passes_discard_readbacks_and_pool_frames(self):
        self.write(self.fixture(("native", "lumen", "native")))
        with contextlib.redirect_stdout(io.StringIO()):
            results = report(self.root)
        self.assertEqual(len(results), 3)
        summary = json.loads((self.root / "summary.json").read_text())
        self.assertEqual(summary["native"]["total"]["n"], 320)
        self.assertEqual(summary["native"]["total"]["gpu_ms"], 20)
        self.assertEqual(summary["native"]["total"]["gpu95_ms"], 30)
        self.assertEqual(summary["native"]["total"]["counters"]["GPU/McVoxelTrace"], 2.5)
        self.assertEqual(summary["lumen"]["skylight"]["n"], 40)

    def test_corrupt_samples_are_rejected(self):
        rows = self.fixture()
        for column, value in [(0, 0), (0, "nan"), (1, "inf"), (2, 1), (3, 0), (5, 1),
                              (6, 1700), (7, 1), (8, 0), (9, 1), (10, 0)]:
            with self.subTest(column=column, value=value):
                old = rows[30][column]
                rows[30][column] = value
                self.write(rows)
                with self.assertRaises(ValueError), contextlib.redirect_stdout(io.StringIO()):
                    report(self.root)
                rows[30][column] = old

    def test_readback_frames_must_match_the_shot_and_have_a_ready_scene(self):
        rows = self.fixture()
        frame = rows[2 + 70]
        self.assertEqual(frame[5], 1)
        for column, value, message in [(5, 0, "screenshot schedule"), (6, 1690, "section count"),
                                       (7, 2, "still loading"), (10, 0, "resident voxel data")]:
            with self.subTest(column=column):
                old, frame[column] = frame[column], value
                self.write(rows)
                with self.assertRaisesRegex(ValueError, message), contextlib.redirect_stdout(io.StringIO()):
                    report(self.root)
                frame[column] = old

    def test_water_redraws_compare_the_same_geometry_and_skip_no_stalls(self):
        rows = [{"McShot/Pass": 1, "McShot/Index": i+1, "NearBridge/WaterP2AirQuads": int(i == 0),
                 "NearBridge/WaterP2RefractedQuads": int(i % 4 == 0), "McShot/Sections": 12,
                 "GPU/McWaterP2Shadows": 9 if i % 4 == 1 else 0, "GPUTime": 43 if i % 4 == 1 else 20,
                 "FrameTime": 80 if i == 2 else 18, "McShot/Readback": 0} for i in range(8)]
        events = water_redraws(rows)
        result = compare_redraws(events, events)[0]
        self.assertEqual((result["n"], result["gpu"], result["wall"], result["slow"]), (2,43,49,1))
        rows[0]["NearBridge/WaterP2AirQuads"] = 4
        with self.assertRaisesRegex(ValueError, "geometry"):
            compare_redraws(events, water_redraws(rows))
        rows[3]["McShot/Readback"] = 1
        with self.assertRaisesRegex(ValueError, "overlapping|incomplete"):
            water_redraws(rows)

    def test_section_batch_preserves_local_percentiles(self):
        line = "[thread/INFO] VXG1 capture kind=blocks count=256 bytes=9999 totalNs=240000 p50Ns=800 p95Ns=1600"
        self.assertEqual(section_batches(["unrelated", line, line.replace("blocks", "air")])[1],
                         dict(kind="air", count=256, bytes=9999, total_ns=240000, p50_ns=800, p95_ns=1600))
        for bad in [line.replace("256", "0"), line.replace("1600", "79"), line.replace("9999", "10000000")]:
            with self.assertRaises(ValueError):
                section_batches([bad])

    def test_new_runs_require_both_live_bridge_inputs(self):
        rows = [{"McShot/WorldTimed": 1, "McShot/VisualEffects": 1, "McShot/VisualSequence": n}
                for n in ((1 << 24) - 1, 0, 0, 1)]
        check_bridge_streams(rows, True)
        check_bridge_streams([{}], False)
        archived = [{k: v for k, v in row.items() if k != "McShot/WorldTimed"} for row in rows]
        check_bridge_streams(archived, False)
        with self.assertRaisesRegex(ValueError, "timed world"):
            check_bridge_streams(archived, True)
        archived[1]["McShot/VisualEffects"] = 0
        with self.assertRaisesRegex(ValueError, "effects"):
            check_bridge_streams(archived, False)
        for missing in ({}, {"McShot/WorldTimed": 0}, {"McShot/VisualEffects": 0},
                        {"McShot/VisualSequence": -1}):
            with self.assertRaises(ValueError):
                check_bridge_streams([rows[0], (rows[1] | missing) if missing else {}, rows[2]], True)
        with self.assertRaisesRegex(ValueError, "stalled"):
            check_bridge_streams([rows[1]] * 20, True)

    def test_missing_footer(self):
        self.write(self.fixture()[:-1])
        with self.assertRaisesRegex(ValueError, "footer"):
            list(read_rows(self.root / "frames.csv"))

    def test_edit_requires_both_visible_changes_and_uploads(self):
        rows = [{"McVoxel/Resident": 15, "McVoxel/History": 1,
                 "McVoxel/Uploads": int(i > 0 and i % 80 == 0)} for i in range(400)]
        with (self.root / "image-metrics.csv").open("w", newline="") as out:
            writer = csv.writer(out)
            writer.writerow(["row", "wall_y"])
            for i in range(0, len(rows), 8):
                writer.writerow([i, 120 if i // 80 % 2 else 5])
        with contextlib.redirect_stdout(io.StringIO()):
            result = report_edits(self.root, rows)
        self.assertEqual(len(result["changes"]), 4)
        rows[160]["McVoxel/Uploads"] = 0
        with self.assertRaisesRegex(ValueError, "no nearby GPU"):
            report_edits(self.root, rows)

    def test_raster_preset_requires_renderer_confirmation(self):
        (self.root / "launch.txt").write_text("tier=RasterHigh\n")
        settings = ("RequestedQuality=RasterHigh QualityPreset=RasterHigh HWRT=0 SoftwareLumen=0 "
                    "LumenGi=0 VoxelGi=0 LumenReflections=0 VoxelReflections=0 MegaLights=0\n")
        effective = self.root / "effective.txt"
        effective.write_text(settings)
        self.assertEqual(preset_backend(self.root, ["preset"]), "raster")
        self.assertIsNone(preset_backend(self.root, ["native"]))
        for invalid in ("VoxelGi=1", "LumenGi=1", "QualityPreset=High", "HWRT=1", "MegaLights=1"):
            effective.write_text(settings + invalid)
            with self.assertRaises(ValueError):
                preset_backend(self.root, ["preset"])

    def test_capture_versions_check_only_paired_views(self):
        self.assertEqual(capture_versions(self.root), {})
        (self.root / "mc.log").write_text("Loading Minecraft 26.2 with Fabric Loader 0.19.5\n"
                                         "\t- minecraft_ue_bridge 0.31.2\n")
        (self.root / "ue.log").write_text("Received Minecraft atlas sprite bounds 2048x2048, mips=5 sprites=1279 scene=1.")
        run = capture_versions(self.root)
        self.assertEqual(run, dict(game="26.2", bridge="0.31.2", loader="0.19.5",
                                   atlas="2048x2048", mips=5, sprites=1279))
        check_versions(dict(noise=run, poses=run, sky=dict(bridge="0.31.0")))
        for key, mismatch in (("bridge", "0.31.1"), ("game", "26.3"), ("sprites", 1300)):
            with self.assertRaisesRegex(ValueError, key):
                check_versions(dict(noise=run, poses={**run, key: mismatch}))

    def test_archived_cinematic_dda_fallback_and_custom_paths(self):
        launch = self.root / "launch.txt"
        launch.write_text("tier=Cinematic\nextraCommands=r.Test.OverrideTimeMaterialExpressions 12\n")
        effective = self.root / "effective.txt"
        effective.write_text("RequestedQuality=Cinematic QualityPreset=Cinematic HWRT=0 SoftwareLumen=0 "
                             "LumenGi=0 VoxelGi=1 LumenReflections=0 VoxelReflections=1 MegaLights=0\n")
        requested = self.root / "requested.txt"
        requested.write_text("sharpen=25\nglassLighting=1\n")
        self.assertEqual(cinematic_lighting(self.root), dict(backend="native", automatic=True, legacy_default=True))
        for setting in ("hardwareLighting=2", " voxelGi =1"):
            requested.write_text(setting)
            self.assertFalse(cinematic_lighting(self.root)["automatic"])
        requested.write_text("")
        launch.write_text("tier=Cinematic\nextraCommands=mcue.VoxelGI 1\n")
        self.assertFalse(cinematic_lighting(self.root)["automatic"])
        effective.write_text(effective.read_text() + "VoxelGi=0")
        with self.assertRaisesRegex(ValueError, "VoxelGi"):
            cinematic_lighting(self.root)

    def test_cinematic_lumen_default_and_explicit_dda(self):
        launch = self.root / "launch.txt"
        launch.write_text("tier=Cinematic\ndefaultSoftwareGi=lumen\n")
        requested = self.root / "requested.txt"
        requested.write_text("")
        effective = self.root / "effective.txt"
        prefix = "RequestedQuality=Cinematic QualityPreset=Cinematic HWRT=0 MegaLights=0 "
        effective.write_text(prefix + "SoftwareLumen=1 LumenGi=1 VoxelGi=0 LumenReflections=1 VoxelReflections=0")
        self.assertEqual(cinematic_lighting(self.root), dict(backend="lumen", automatic=True, legacy_default=False))
        requested.write_text("voxelGi=1\n")
        with self.assertRaisesRegex(ValueError, "VoxelGi"):
            cinematic_lighting(self.root)
        effective.write_text(prefix + "SoftwareLumen=0 LumenGi=0 VoxelGi=1 LumenReflections=0 VoxelReflections=1")
        self.assertEqual(cinematic_lighting(self.root), dict(backend="native", automatic=False, legacy_default=False))
        requested.write_text("")
        with self.assertRaisesRegex(ValueError, "VoxelGi"):
            cinematic_lighting(self.root)
        launch.write_text(launch.read_text() + "extraCommands=mcue.VoxelGI 1\n")
        requested.write_text("voxelGi=0\n")
        self.assertFalse(cinematic_lighting(self.root)["automatic"])

    def test_lumen_preset_requires_matching_renderer_on_every_frame(self):
        rows = self.fixture(("preset",))
        (self.root / "launch.txt").write_text("tier=Cinematic\ndefaultSoftwareGi=lumen\n")
        (self.root / "requested.txt").write_text("")
        (self.root / "effective.txt").write_text(
            "RequestedQuality=Cinematic QualityPreset=Cinematic HWRT=0 MegaLights=0 "
            "SoftwareLumen=1 LumenGi=1 VoxelGi=0 LumenReflections=1 VoxelReflections=0")
        for row in rows[2:-2]:
            row[8:] = [0, 1, 0, 0]
        self.write(rows)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(report(self.root)[0]["mode"], "preset")
        rows[14][8:10] = [1, 0]
        self.write(rows)
        with self.assertRaisesRegex(ValueError, "Unexpected renderer"):
            report(self.root)

    def test_shore_metrics_require_independent_areas_and_finite_values(self):
        rows = [dict(mode="clean-01-native", view=v, area=a, mean_y=120, mae_vs_lumen=12,
                     frame_delta=1.4, pct_gt16=0.3) for v, a in [
                     ("water", "building"), ("water", "sky"), ("water", "shore"), ("water", "frame"),
                     ("right", "frame"), ("near", "frame"), ("open", "frame")]]
        meta = {"modes": ["native"]}
        check_shore(rows, meta)
        with self.assertRaises(ValueError):
            check_shore(rows[:-1] + rows[:1], meta)
        rows[1]["frame_delta"] = float("nan")
        with self.assertRaises(ValueError):
            check_shore(rows, meta)

    def test_shore_coverage(self):
        for suite, modes in (("shore", ["native", "lumen"]), ("visual", ["unmasked"])):
            with self.assertRaises(ValueError):
                prepare(self.root, suite, modes, 10)
        self.assertEqual([(name, len(route), shots) for name, route, _, shots in phases("shore")],
                         [(name, 136, 8) for name in ("water", "right", "near", "open")])

    def test_unmodified_preset_and_no_overwrite(self):
        with self.assertRaises(ValueError):
            prepare(self.root, "visual", ["preset", "native"], 10)
        prepare(self.root, "visual", ["preset"], 10)
        self.assertNotIn("VoxelModes=", (self.root / "shot.ini").read_text())
        with (self.root / "views.csv").open() as cameras:
            self.assertEqual(next(csv.reader(cameras))[11:14], ["0.5", "1.0", "1.0"])
        with self.assertRaises(ValueError):
            prepare(self.root, "visual", ["native"], 10)

    def test_cloud_controls_are_isolated(self):
        for suite, modes in (("timing", ["cloud192"]), ("sky", ["cloud144"]), ("sky", ["native", "raw"])):
            with self.assertRaises(ValueError):
                prepare(self.root, suite, modes, 10)
        prepare(self.root, "sky", ["native", "cloud192", "native"], 10)
        with (self.root / "views.csv").open() as cameras:
            self.assertEqual(next(csv.reader(cameras))[11:14], ["0.62", "1.0", "1.0"])

    def test_viewer_rejects_mislabelled_camera_and_weather(self):
        prepare(self.root, "visual", ["native", "lumen"], 10)
        meta = json.loads((self.root / "benchmark.json").read_text())
        check_views(self.root, meta)
        path = self.root / "views.csv"
        text = path.read_text()
        for token in ("-50.5", "0.5,1.0,1.0", ",64,0,0", "-88,46.62,-74.5", "9000", "2000", str(1 / 24)):
            with self.subTest(token=token):
                path.write_text(text.replace(token, "0", 1))
                with self.assertRaisesRegex(ValueError, "Camera or weather mismatch"):
                    check_views(self.root, meta)
        path.write_text(text.replace(",1,1,1,1\n", ",1,1,1,0\n", 1))
        with self.assertRaisesRegex(ValueError, "Camera or weather mismatch"):
            check_views(self.root, meta)
        path.write_text(text + text)
        with self.assertRaisesRegex(ValueError, "length mismatch"):
            check_views(self.root, meta)

    def test_concurrent_editor_invalidates_timing_comparison(self):
        prepare(self.root, "timing", ["native", "lumen"], 20)
        (self.root / "DONE.txt").write_text("OK")
        (self.root / "other-editor.txt").write_text("2026-12-26T04:00:00Z\n")
        with self.assertRaisesRegex(ValueError, "Another UnrealEditor"):
            collect(self.root, self.root, "timing")

    def test_motion_keeps_the_probe_horizon(self):
        prepare(self.root, "motion", ["native"], 20)
        (self.root / "DONE.txt").write_text("OK")
        header = ["GPUTime", "FrameTime", "McShot/Index", "McShot/Pass", "McShot/Travel",
                  "McShot/Readback", "McShot/Sections", "McShot/Pending", "McShot/VoxelGI",
                  "McShot/LumenGI", "McVoxel/Resident", "McVoxel/Reach", "McVoxel/ProbeReach"]
        rows = [header]
        for index in range(540):
            travel = 135 <= index < 380
            png = int(index in (119, 239, 359, 419, 539))
            rows.append([34, 38, index + 1, 1, int(travel), png, 1732, 0, 1, 0, 160, 16 if travel else 24, 24])
        rows.extend([header, ["[HasHeaderRowAtEnd]", "1"]])
        self.write(rows)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(report(self.root)[0]["recovery_frames"], 20)
        rows[150][-1] = 16
        self.write(rows)
        with self.assertRaisesRegex(ValueError, "cached light range"):
            report(self.root)

    def test_mirror_sees_only_offscreen_lamps(self):
        with self.assertRaisesRegex(ValueError, "mirror captures"):
            prepare(self.root, "optics", ["native"], 20)
        prepare(self.root, "optics", ["native", "diffuseview", "glossy16"], 20)
        with (self.root / "views.csv").open() as stream:
            rows = list(csv.reader(stream))
        self.assertEqual({tuple(map(float, r[2:7])) for r in rows}, {(.5, 151.5, 3.5, 0, 0)})
        self.assertEqual([r[-1] for r in rows], ["0"] * 124 + ["1"] * 4)

    def test_mirror_checks_visible_gaps_and_tinted_light(self):
        images = [dict(mode=p, spot=s, red=20 + (30 if s == "red" and i != 2 else 0), green=20,
                       blue=20 + (30 if s == "pane" and i != 2 else 0),
                       luma=20 + (30 if s in ("gap", "open") and i != 2 else 0))
                  for i, p in enumerate(("clean-01-native", "clean-02-diffuseview", "clean-03-glossy16"), 1)
                  for s in ("opaque", "red", "gap", "slab", "pane", "open")]
        check_optics(images)
        for index, key in ((0, "luma"), (1, "blue"), (3, "luma"), (16, "red")):
            with self.subTest(index=index), self.assertRaisesRegex(ValueError, "visibility or tint"):
                check_optics([*images[:index], dict(images[index], **{key: 55}), *images[index+1:]])
        with self.assertRaisesRegex(ValueError, "mirror samples"):
            check_optics(images[:-1])

    def test_tunnels_use_matched_depths_and_light_conditions(self):
        prepare(self.root, "tunnel", ["native", "lumen"], 20)
        with (self.root / "views.csv").open() as stream:
            rows = list(csv.reader(stream))
        self.assertEqual(len(rows), 1152)
        for tunnel, x in enumerate((-9.5, 10.5, 28.5)):
            for pose, distance in enumerate((24.5, 44.5, 54.5, 66.5)):
                start = 96 * (4 * tunnel + pose)
                group = rows[start:start + 96]
                self.assertEqual({tuple(map(float, r[2:7])) for r in group}, {(x, 156.62, 38 - distance, 0, 0)})
                self.assertEqual([r[-1] for r in group], ["0"] * 92 + ["1"] * 4)

    def test_tunnel_requires_both_dark_and_lit_controls(self):
        images = [dict(mode="clean-01-native", view=f"{kind}_{distance}", wall_y=light, bright_pixels=0)
                  for kind, light in (("closed", 0), ("open", 194), ("dim", 4)) for distance in (24, 44, 54, 66)]
        check_tunnel(images)
        for index, broken in [(0, 128), (5, 0), (9, 246.5), (10, 252.5), (11, float("nan"))]:
            with self.subTest(index=index), self.assertRaisesRegex(ValueError, "leakage"):
                check_tunnel([*images[:index], dict(images[index], wall_y=broken), *images[index+1:]])
        with self.assertRaisesRegex(ValueError, "needs native"):
            check_tunnel([])
        with self.assertRaisesRegex(ValueError, "bright pixels"):
            check_tunnel([*images[:-1], dict(images[-1], bright_pixels=686)])

    def test_mild_cloud_budget_counts_towards_recovery(self):
        rows = [{"McShot/CloudView": 256, "McShot/CloudShadow": 16, "McShot/Travel": 0,
                 "FrameTime": 40.0} for i in range(540)]
        self.assertEqual(recovery(rows)["recovery_frames"], 0)
        for row in rows[134:381]:
            row.update({"McShot/CloudView": 176, "McShot/CloudShadow": 12})
        self.assertEqual([s["row"] for s in cloud_changes(rows)], [0, 134, 381])
        self.assertEqual(recovery(rows), {"recovery_frames": 21, "recovery_ms": 840.0})
        rows[381]["McShot/CloudStep"] = 2
        self.assertEqual(recovery(rows)["recovery_frames"], 22)
        self.assertEqual(cloud_changes(rows)[-1], {"row": 382, "view": 256, "shadow": 16, "step": 1})
        rows[-1]["McShot/Travel"] = 1
        with self.assertRaisesRegex(ValueError, "did not settle"):
            recovery(rows)

    def test_in_place_turn_does_not_reuse_translation_cameras(self):
        with self.assertRaisesRegex(ValueError, "Turning requires"):
            prepare(self.root, "noise", ["native"], 10, turn=True)
        prepare(self.root, "noise", ["native", "glossy16"], 10, turn=True)
        config = json.loads((self.root / "benchmark.json").read_text())
        check_views(self.root, config)
        with self.assertRaises(ValueError):
            check_views(self.root, dict(config, turn=False))
        with (self.root / "views.csv").open() as stream:
            rows = list(csv.reader(stream))
        for i in range(0, 864, 216):
            group = rows[i:i+216]
            self.assertEqual(len({tuple(r[2:5]) for r in group}), 1)
            self.assertEqual(group[0][2:8], group[144][2:8])
            self.assertAlmostEqual(float(group[120][5]) - float(group[0][5]), 36)
            for j in range(128, 144):
                self.assertAlmostEqual(float(group[j][5]) - float(group[j+1][5]), 1.5)

    def test_noise_comparison_has_consecutive_frames_and_stops_at_start(self):
        with self.assertRaises(ValueError):
            prepare(self.root, "timing", ["diffuseview"], 10)
        prepare(self.root, "noise", ["native", "nobounceview", "reference"], 130)
        meta = json.loads((self.root / "benchmark.json").read_text())
        check_views(self.root, meta)
        with (self.root / "views.csv").open() as src:
            poses = list(csv.reader(src))
        self.assertEqual(len(poses), 4 * 216)
        pos = 0
        for name, path, margin, shots in phases("noise"):
            end = pos + len(path)
            measured = poses[pos + margin:end - max(margin, shots + 4)]
            self.assertTrue(measured, name)
            self.assertTrue(all(row[-1] == "0" for row in measured), name)
            pos = end
        for start in range(0, len(poses), 216):
            group = poses[start:start + 216]
            self.assertEqual(group[80][2:8], group[144][2:8])
            self.assertEqual(group[144][2:8], group[215][2:8])
            self.assertEqual(len(set(tuple(row[2:5]) for row in group[128:144])), 16)
            picked = [i for i, row in enumerate(group) if row[-1] == "1"]
            self.assertEqual(picked, [*range(80, 96), *range(128, 144), 144, 145, 146, 148, 152, 160, 168,
                                      *range(212, 216)])

    @staticmethod
    def noise_images():
        meta = {"modes": ["native", "glossy16"]}
        images = [dict(mode=f"clean-{p:02}-{mode}", view=view, phase=phase, p99="2", p999="7",
                       pct_gt4="3", pct_gt16="1", mae_vs_reference=".3", edge_mae=".5",
                       lag_n="800", lag_projection=".2", lag_mae="3.4",
                       reflection_n="100", reflection_contrast=".8", reflection_edge_mae="2.1")
                  for p, mode in enumerate(meta["modes"], 1)
                  for view in ("gallery", "aisle", "skylight", "metal")
                  for phase in ("static", "move", "stop0", "stop1", "stop2", "stop4",
                                "stop8", "stop16", "stop24", "settled")]
        return images, meta

    def test_pose_clocks_and_eyes_match_all_64_moving_frames(self):
        baseline, poses = self.root / "live", self.root / "frozen"
        prepare(baseline, "noise", ["native"], 32)
        prepare(poses, "poses", ["glossy16"], 32)
        check_views(poses, json.loads((poses / "benchmark.json").read_text()))
        with (baseline / "views.csv").open() as f, (poses / "views.csv").open() as g:
            live, held = list(csv.reader(f)), list(csv.reader(g))
        self.assertEqual(len(held), 4 * 16 * 40)
        for i, row in enumerate(held):
            view, target = divmod(i // 40, 16)
            sample = live[216 * view + 128 + target]
            self.assertEqual(row[1:20], sample[1:20])
            self.assertEqual(sample[20], "1")
            self.assertEqual(int(row[20]), int(i % 40 >= 36))
        with self.assertRaises(ValueError):
            prepare(self.root / "bad", "poses", ["native"], 32)

    def test_matching_pose_pages_are_checked_on_readback(self):
        def sample(index, resident, shot=1):
            return {"McShot/Index": index + 1, "McShot/Readback": shot, "McShot/Pass": 1,
                    "McVoxel/Resident": resident, "McShot/Sections": 1732, "McShot/Pending": 0}
        live, frozen = [], []
        for i in range(64):
            live.append(sample(i // 16 * 216 + 128 + i % 16, 250 + i))
            frozen.extend(sample(i * 40 + j, 250 + i) for j in range(36, 40))
        live.append(sample(216 + 127, 380, 0))
        coverage = pose_coverage(live, False, 1)
        self.assertEqual(coverage, pose_coverage(frozen, True, 1))
        frozen[-1]["McVoxel/Resident"] -= 1
        for bad in (frozen, frozen[:-1], frozen + frozen[:1]):
            with self.assertRaises(ValueError):
                pose_coverage(bad, True, 1)
        live[0]["McVoxel/Resident"] += 1
        self.assertNotEqual(coverage, pose_coverage(live, False, 1))

    def test_motion_only_and_frozen_reference_validation(self):
        rows, meta = self.noise_images()
        moves = [r for r in rows if r["phase"] == "move"]
        check_noise(moves, meta, motion_only=True)
        with self.assertRaises(ValueError):
            check_noise(moves[:-1], meta, motion_only=True)
        sample = dict(Width=1280, Height=720, Resident=255, GlossyLimit=.75, GlossyRays=16, Reach=32,
                      ProbeReach=32, ProbePeriod=4, Spatial=3, Rays=8, Step=1, CloudView=512, CloudShadow=32,
                      CloudStep=1, sections_min=1732, sections_max=1732)
        moving = {r["view"] + "_move": sample for r in moves}
        poses = {f"{name}_{i:02}": sample.copy() for name in moving for i in range(16)}
        check_pose_budgets(moving, poses)
        poses["metal_move_15"]["GlossyRays"] = 1
        with self.assertRaisesRegex(ValueError, "GlossyRays"):
            check_pose_budgets(moving, poses)

    def test_noise_needs_both_motion_and_settling_for_each_view(self):
        images, meta = self.noise_images()
        check_noise(images, meta)
        tiled = [dict(r, tile_deltas="0.5 " * (32 * 18), delta=".5", worst40=".5") for r in images]
        check_noise(tiled, meta)
        for malformed in (dict(tile_deltas="0.5"), dict(delta="5"), dict(worst40=".4"),
                          dict(tile_deltas="nan " * (32 * 18))):
            with self.assertRaisesRegex(ValueError, "tile map"):
                check_noise([dict(tiled[0], **malformed)] + tiled[1:], meta)
        for bad in (images[1:], images + images[:1], [dict(images[0], p999="1")] + images[1:],
                    [dict(r, lag_n="799") if r["mode"].endswith("-native") else r for r in images],
                    [dict(r, lag_projection="nan") for r in images],
                    [dict(r, reflection_n="0") for r in images],
                    [dict(images[0], pct_gt16="4")] + images[1:]):
            with self.assertRaises(ValueError):
                check_noise(bad, meta)

    def test_mirror_lag_and_grain_must_use_a_consistent_reference(self):
        images, meta = self.noise_images()
        rows = [dict(r, floor_grain="5", floor_fixed="3", mirror_lag=".2", mirror_lag_n="700") for r in images]
        check_noise(rows, meta)
        for changes in (dict(floor_fixed="6"), dict(floor_grain="nan"), dict(mirror_lag="inf"),
                        dict(mirror_lag_n="0"), dict(mirror_lag_n="701")):
            with self.assertRaises(ValueError):
                check_noise([dict(r, **changes) if r["mode"].endswith("-native") else r for r in rows], meta)

    def test_noise_does_not_hide_a_quality_change_in_a_median(self):
        row = {"McVoxel/" + key: 1 for key in ("Width", "Height", "Rays", "Step", "Spatial",
                                              "Reach", "ProbeReach", "ProbePeriod", "GlossyLimit")}
        row.update({"McShot/CloudView": 512, "McShot/CloudShadow": 32, "McShot/CloudStep": 1})
        check_noise_samples([row] * 32)
        for key in row:
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "sample budget"):
                check_noise_samples([row] * 31 + [{**row, key: row[key] + 1}])

    def test_paired_noise_rejects_wrong_shader_or_camera_order(self):
        modes = ["native", "legacygi", "legacygi", "native", "glossy16"]
        rows = [{"McShot/Pass": number, "McShot/Index": frame,
                 "McVoxel/LegacyStudy": int(mode == "legacygi")}
                for number, mode in enumerate(modes, 1) for frame in (1, 2)]
        check_study_routes(iter(rows), modes, 2)
        for bad in (rows[:-1], rows + rows[:1], list(reversed(rows)),
                    rows[:2] + [dict(rows[2], **{"McVoxel/LegacyStudy": 0})] + rows[3:],
                    [dict(rows[0], **{"McShot/Index": 2})] + rows[1:]):
            with self.assertRaises(ValueError):
                check_study_routes(iter(bad), modes, 2)

    def test_noise_requires_the_same_real_workload(self):
        base = dict(Width=1280, Height=720, Resident=257, GlossyLimit=.75, Reach=32, ProbeReach=32,
                    ProbePeriod=4, Spatial=3, CloudView=512, CloudShadow=32, CloudStep=1,
                    sections_min=1732, sections_max=1732, Step=2, Rays=3)
        before = {"static": base}
        after = {"static": dict(base, GlossyRays=1)}
        ref = {"static": dict(base, Step=1, Rays=8, GlossyRays=16)}
        check_noise_budgets(before, after, ref)
        for change in [dict(Width=858), dict(Rays=2), dict(GlossyLimit=0), dict(GlossyRays=2), dict(Resident=0)]:
            with self.assertRaises(ValueError):
                check_noise_budgets(before, {"static": dict(after["static"], **change)}, ref)
        with self.assertRaises(ValueError):
            check_noise_budgets(before, after, {"static": dict(ref["static"], GlossyRays=1)})

    def test_ue_automation_needs_real_readbacks_and_every_success(self):
        cases = ("RollingWindow", "SectionValidation", "GPU.AirLight", "GPU.BlockIntervals", "GPU.Directions",
                 "GPU.IrradianceReuse", "GPU.JointFilter", "GPU.PageReuse", "GPU.RayReference")
        lines = ["Test Completed. Result={Success} Name={case} Path={MinecraftUEViewer.VoxelGI." + c + "}"
                 for c in cases]
        log = self.root / "tests.log"
        lines.append("Test Completed. Result={Success} Name={water} Path={MinecraftUEViewer.Water.P2CasterRaster}")
        good = "\n".join([*lines, "1536 reference rays, 600 hits, 308 with glass transmission.",
                          "3840 rolling-window rays checked against CPU sections.",
                          "57344 hemisphere directions checked.",
                          "Automation Test Queue Empty 10 tests performed."])
        log.write_text(good)
        with contextlib.redirect_stdout(io.StringIO()):
            verify_tests(self.root)
        for bad in (good.replace("Success", "Fail", 1), good.replace("10 tests", "9 tests"),
                    good.replace("P2CasterRaster", "P2CasterMask"),
                    good + "\nWater shadow readback requires SM5 or above.",
                    good.replace("57344 hemisphere", "0 hemisphere"),
                    good.replace("3840 rolling-window", "0 rolling-window"),
                    good.replace("JointFilter", "Other"), good.replace("1536 reference", "0 reference"),
                    good + "\nFilter readback requires deferred SM5 or above."):
            log.write_text(bad)
            with self.assertRaises(ValueError):
                verify_tests(self.root)

    def test_settling_compares_identical_poses(self):
        with self.assertRaises(ValueError):
            prepare(self.root, "settle", ["native"], 10)
        prepare(self.root, "settle", ["native", "reference"], 10)
        with (self.root / "views.csv").open() as stream:
            rows = list(csv.reader(stream))
        self.assertEqual(len(rows), 504)
        for start in range(0, 504, 168):
            group = rows[start:start+168]
            self.assertAlmostEqual(float(group[72][2]) - float(group[48][2]), 3)
            self.assertAlmostEqual(float(group[72][2]) - float(group[71][2]), .125)
            self.assertEqual(len({tuple(row[2:8]) for row in group[72:]}), 1)
            self.assertEqual([i - 72 for i, row in enumerate(group) if row[-1] == "1"],
                             [0, 1, 2, 4, 8, 16, 24, 92, 93, 94, 95])

    def test_static_filter_compares_the_same_geometry_budget_and_history(self):
        rows = self.fixture(("native", "temporal"))
        rows[-2].extend(["McVoxel/ProbePeriod", "McVoxel/Step", "McVoxel/Rays",
                         "McVoxel/Spatial", "McVoxel/History", "McVoxel/Width"])
        for r in rows[2:-2]:
            r.extend([16, 2, 1, 3 if r[3] == 1 else 0, 1, 858])
        self.write(rows)
        with contextlib.redirect_stdout(io.StringIO()):
            report(self.root)
            final = rows[-3]
            self.assertEqual(final[5], 1)
            for key, value in (("McVoxel/Resident", 124), ("McVoxel/Width", 857), ("McVoxel/Step", 3),
                               ("McVoxel/Rays", 2), ("McVoxel/History", 0), ("McShot/Travel", 1)):
                i = rows[-2].index(key)
                old, final[i] = final[i], value
                self.write(rows)
                with self.assertRaises(ValueError, msg=key):
                    report(self.root)
                final[i] = old

    def test_secondary_reference_is_not_cache_off(self):
        with self.assertRaisesRegex(ValueError, "requires native"):
            prepare(self.root, "bounce", ["native", "uncached"], 20)
        with self.assertRaisesRegex(ValueError, "require the bounce"):
            prepare(self.root, "filter", ["perhit8"], 20)
        modes = ["native", "perhit", "uncached", "perhit8"]
        prepare(self.root, "bounce", modes, 20)
        (self.root / "DONE.txt").write_text("OK")
        head = ["GPUTime", "FrameTime", "McShot/Index", "McShot/Pass", "McShot/Travel",
                "McShot/Readback", "McShot/Sections", "McShot/Pending", "McShot/VoxelGI",
                "McShot/LumenGI", "McVoxel/Resident", "McVoxel/ProbePeriod", "McVoxel/PerHit",
                "McVoxel/Rays", "McVoxel/Step", "McVoxel/History"]
        rows = [head]
        for i, mode in enumerate(modes, 1):
            reference = mode == "perhit8"
            for j in range(512):
                rows.append([26, 31, j+1, i, 0, int(j%128 >= 124), 1732, 0, 1, 0, 150,
                             16 if mode == "native" else 0, int(mode.startswith("perhit")),
                             8 if reference else 1, 1 if reference else 2, 1])
        rows.extend([head, ["[HasHeaderRowAtEnd]", "1"]])
        self.write(rows)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(report(self.root)[1]["total"]["n"], 256)
            for index, field, value in [(550, 12, 0), (550, 11, 16), (550, 14, 1), (1580, 13, 1), (1580, 15, 0)]:
                old = rows[index][field]
                rows[index][field] = value
                self.write(rows)
                with self.assertRaises(ValueError):
                    report(self.root)
                rows[index][field] = old


if __name__ == "__main__":
    unittest.main()
