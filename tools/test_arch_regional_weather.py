"""Portable smoke checks for the UE and launcher contracts. GPU tests live in ue-renderer/Tests."""
import ast
import csv
from io import StringIO
from pathlib import Path
import re
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
UE = ROOT / "ue-renderer"
PRIVATE = UE / "Source/MinecraftUEViewer/Private"


class WeatherProfileTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with patch.object(sys, "path", [str(UE / "Scripts"), *sys.path]):
            import preview_regional_weather
            import profile_prism_weather
            cls.preview = preview_regional_weather
            cls.prism = profile_prism_weather

    def setUp(self):
        with patch.object(sys, "argv", ["preview", "--flight", "192", "250", "--pitch", "0",
                                      "--width", "1708", "--height", "960", "--profile-gpu", "--lod", "2"]):
            self.args = self.preview.arguments()
        raw, self.files = self.preview.trajectory(self.args)
        self.views = list(csv.reader(StringIO(raw)))

    def test_controlled_flight(self):
        self.assertEqual(len(self.files), 2)
        self.assertEqual(len(self.views), 142)
        self.assertEqual({float(v[1]) for v in self.views}, {0.})
        self.assertEqual([float(v[3]) for v in self.views if int(v[-1])], [192., 250.])
        self.assertEqual((self.args.width, self.args.height, self.args.lod), (1708, 960, 2))

    def test_frozen_temporal_and_moving_bursts(self):
        with patch.object(sys, "argv", ["preview", "--frames", "16", "--freeze-time", "--move", ".25", "0", "-.5",
                                        "--eye", "-80", "209", "-98", "--yaw", "-46", "--pitch", "8", "4"]):
            args = self.preview.arguments()
        raw, shots = self.preview.trajectory(args)
        self.assertEqual(len(shots), 32)
        poses = [row for row in csv.reader(StringIO(raw)) if int(row[-1])]
        self.assertEqual({float(row[1]) for row in poses}, {0.})
        self.assertEqual(poses[0][2:5], poses[16][2:5])
        self.assertEqual(list(map(float, poses[15][2:5])), [-76.25, 209., -105.5])

    def test_sustained_timing_has_one_readback_at_end_of_each_view(self):
        with patch.object(sys, "argv", ["preview", "--profile-gpu", "--profile-frames", "460",
                                        "--flight", "68.9", "280", "68.9", "--pitch", "8"]):
            args = self.preview.arguments()
        raw, files = self.preview.trajectory(args)
        rows = list(csv.reader(StringIO(raw)))
        self.assertEqual((len(rows), len(files)), (1473, 3))
        self.assertEqual([i for i, r in enumerate(rows) if int(r[-1])], [490, 981, 1472])
        for invalid in [["--profile-frames", "240"], ["--profile-gpu", "--profile-frames", "0"]]:
            with patch.object(sys, "argv", ["preview", *invalid]), patch.object(sys, "stderr", StringIO()):
                with self.assertRaises(SystemExit):
                    self.preview.arguments()

    def test_turn_and_stop_preserve_the_endpoint_and_reset_on_each_view(self):
        motion = ["--frames", "16", "--turn", "2", "-1", "--move", "1", "0", "0",
                  "--yaw", "-76", "--pitch", "23", "12", "--eye", "-655", "1799", "-784"]
        with patch.object(sys, "argv", ["preview", *motion, "--freeze-time", "--hold-frames", "32"]):
            args = self.preview.arguments()
        raw, files = self.preview.trajectory(args)
        shots = [list(map(float, r)) for r in csv.reader(StringIO(raw)) if int(r[-1])]
        self.assertEqual((len(shots), len(files)), (96, 96))
        self.assertEqual(shots[15][2:7], [-640., 1799., -784., -46., 8.])
        self.assertTrue(all(r[1:8] == shots[15][1:8] for r in shots[16:48]))
        self.assertEqual(shots[48][2:7], [-655., 1799., -784., -76., 12.])
        for bad in [["--hold-frames", "16"], ["--hold-frames", "15", "--freeze-time"],
                    ["--turn", "0", "9"], ["--turn", "nan", "0"], ["--turn", "181", "0"]]:
            with patch.object(sys, "argv", ["preview", *motion, *bad]), patch.object(sys, "stderr", StringIO()):
                with self.assertRaises(SystemExit):
                    self.preview.arguments()

    def test_prism_uses_private_controls_and_reverses_pass_order(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            graphics = out / "player.txt"
            original = "cloudScale=100\ncloudRenderMode=2\nsharpen=25\nhighVisualOneFrameThreadLag=1\n"
            graphics.write_text(original)
            for variant, mode in self.prism.CONTROLS.items():
                with patch.object(sys, "argv", ["profile", "prepare", tmp, variant, "--graphics", str(graphics)]):
                    self.prism.main()
                shot = (out / "shot.ini").read_text()
                baseline = "preview" if variant == "pair-saved" else "auto"
                self.assertIn(f"CloudModes={baseline},{mode},{mode},{baseline}", shot)
                expected = self.prism.VALLEY if variant == "pair-local" else self.prism.GROUND
                self.assertEqual(len((out / "views.csv").read_text().splitlines()), 71 * len(expected))
                private = (out / "weather-graphics.txt").read_text()
                self.assertIn("sharpen=25", private)
                self.assertEqual(private.count("highVisualOneFrameThreadLag="), 1)
                self.assertIn(f"highVisualOneFrameThreadLag={2 if variant == 'pair-real-rhi' else 1}", private)
                if variant == "pair-saved":
                    self.assertIn(original, private)
                    self.assertIn("mcue.Clouds.Adaptive 2", (out / "weather-cvars.txt").read_text())
                else:
                    self.assertNotIn("cloudScale=", private)
                    self.assertNotIn("cloudRenderMode=", private)
                self.assertEqual(graphics.read_text(), original)

    def test_prism_flight_separates_readbacks_and_checks_each_cloud_volume(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            with patch.object(sys, "argv", ["profile", "prepare", tmp, "flight-local"]):
                self.prism.main()
            self.assertIn("CloudModes=auto,local", (out / "shot.ini").read_text())
            self.assertIn("mcue.Clouds.Valley 1", (out / "weather-cvars.txt").read_text())
            data = (out / "views.csv").read_text()
            poses = list(csv.reader(StringIO(data)))
            self.assertEqual([int(r[0]) for r in poses], list(range(312)))
            self.assertEqual({float(r[1]) for r in poses}, {0.})
            self.assertEqual(poses[-33][2:8], poses[-1][2:8])
            self.assertNotEqual(poses[-34][2:8], poses[-1][2:8])
            fields = ("Pass", "Index", "Sections", "Pending", "Readback", "CloudMode",
                      "CloudBudgetLevel", "CloudHeightKm", "CloudLocalVolumes", "CloudCyclone")
            header = ["McShot/" + k for k in fields]
            rows = [[n, i+1, 1732, 0, r[20], 3, 1, 2.35, n-1, 0]
                    for n in (1, 2) for i, r in enumerate(poses)]
            def write():
                with (out / "frames.csv").open("w", newline="") as stream:
                    csv.writer(stream).writerows([header, *rows, header, ["[HasHeaderRowAtEnd]"]])
            write()
            with patch.object(self.preview, "check_png") as png:
                self.prism.check_flight(out, data)
                self.assertEqual(png.call_count, 240)
                rows[-1][-2] = 0
                write()
                with self.assertRaisesRegex(ValueError, "low-cloud count"):
                    self.prism.check_flight(out, data)

    def test_real_deck_flight_crosses_the_sampling_bands_without_low_clouds(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            with patch.object(sys, "argv", ["profile", "prepare", tmp, "flight-main"]):
                self.prism.main()
            script = (out / "weather-cvars.txt").read_text()
            for setting in ("ScaleMode 1", "Local 0", "Adaptive 1"):
                self.assertIn("mcue.Clouds." + setting, script)
            self.assertNotIn("Valley", script)
            self.assertIn("cloudLayers=3", (out / "weather-graphics.txt").read_text())
            self.assertNotIn("CloudModes", (out / "shot.ini").read_text())
            data = (out / "views.csv").read_text()
            poses = list(csv.reader(StringIO(data)))
            self.assertEqual(len(poses), 332)
            self.assertEqual(sum(int(r[20]) for r in poses), 188)
            keys = ("Pass", "Index", "Sections", "Pending", "Readback", "CloudMode", "CloudBudgetLevel",
                    "CloudHeightKm", "CloudLocalVolumes", "CloudCyclone", "CloudNearBand")
            header = ["McShot/" + k for k in keys]
            rows = []
            for i, r in enumerate(poses):
                y = float(r[3])
                distance = max(0, 1663-y, y-4013)
                band = sum(distance < edge for edge in (96, 192, 288, 384))
                rows.append([1, i+1, 1732, 0, r[20], 3, 1, 2.35, 0, 0, band])
            for expected in (True, False):
                with (out / "frames.csv").open("w", newline="") as stream:
                    csv.writer(stream).writerows([header, *rows, header, ["[HasHeaderRowAtEnd]"]])
                with patch.object(self.preview, "check_png") as png:
                    if expected:
                        self.prism.check_flight(out, data, True)
                        self.assertEqual(png.call_count, 188)
                        self.assertEqual(png.call_args.args[0].parent.name, "clean")
                    else:
                        with self.assertRaisesRegex(ValueError, "proximity bands"):
                            self.prism.check_flight(out, data, True)
                for row in rows:
                    row[-1] = 0

    def test_timing_stability_uses_matching_views_and_variants(self):
        def row(view, mode, p50, p95):
            return dict(view=view, variant=mode, GPUTime=p50, GpuP95Ms=p95)
        stable = [row(1, "auto", 44, 46), row(1, "off", 31, 33), row(1, "off", 32, 34),
                  row(1, "auto", 45, 48), row(2, "auto", 30, 33)]
        self.assertEqual(list(self.preview.timing_warnings(stable)), [])
        slow = stable + [row(2, "auto", 38, 39), row(3, "off", 42, 86)]
        alerts = list(self.preview.timing_warnings(slow))
        self.assertEqual([a["view"] for a in alerts], [2, 3])
        self.assertEqual([a["windows"] for a in alerts], [2, 1])
        self.assertEqual(slow[-1]["GpuP95Ms"], 86)

    def test_real_scale_and_local_clouds_are_startup_defaults(self):
        java = ROOT / "fabric-bridge/src/main/java/dev/minecraftue/bridge"
        menu = (java / "VoxGlintOptionCatalog.java").read_text(encoding="utf-8")
        self.assertNotIn("cloud_scale_mode", menu)
        self.assertNotIn("cloudScaleMode", (java / "BridgeGraphicsSettings.java").read_text(encoding="utf-8"))
        self.assertIn('cycle("local_clouds"', menu)
        self.assertIn('action("restore_cloud_sampling"', menu)
        self.assertIn("h.graphics().restoreCloudSampling()", menu)
        self.assertIn('CVarCloudScaleMode(TEXT("mcue.Clouds.ScaleMode"), 1,',
                      (PRIVATE / "BridgeEnvironment.cpp").read_text())
        self.assertIn('CVarLocalClouds(TEXT("mcue.Clouds.Local"), 1,',
                      (PRIVATE / "BridgeLocalClouds.cpp").read_text())
        with tempfile.TemporaryDirectory() as tmp:
            for variant in ("default", "default-valley"):
                with patch.object(sys, "argv", ["profile", "prepare", tmp, variant]):
                    self.prism.main()
                commands = (Path(tmp) / "weather-cvars.txt").read_text()
                self.assertNotIn("mcue.Clouds.ScaleMode", commands)
                self.assertNotIn("mcue.Clouds.Adaptive", commands)
                self.assertNotIn("mcue.Clouds.Local", commands)
                self.assertEqual("mcue.Clouds.Valley 1" in commands, variant == "default-valley")

    def test_multipass_profiler_ignores_warmup_and_rejects_mismatched_controls(self):
        stream = StringIO()
        writer = csv.writer(stream)
        writer.writerow(["GPUTime"])
        fields = (*self.preview.PROFILE_STATE, "CloudHeightKm", "CloudTraceKm",
                  "CloudCachedLight", "CloudLocalVolumes", "CloudCyclone", "CloudBudgetLevel")
        for number, on in enumerate([True, False, False, True], 1):
            writer.writerow([1000])  # Profiler may not have registered the stats yet.
            for index, row in enumerate(self.views):
                state = dict(Sections=100, CloudMode=3, CloudView=96, CloudShadow=6, CloudDistance=4.8,
                             CloudHeightKm=2.35 if on else 0, CloudCachedLight=int(on),
                             CloudBudgetLevel=-1 if number == 4 else 0)
                writer.writerow([number, number, index + 1, row[-1], *(state.get(key, 0) for key in fields)])
        writer.writerow(["GPUTime", "McShot/Pass", "McShot/Index", "McShot/Readback",
                         *("McShot/" + key for key in fields)])
        writer.writerow(["[HasHeaderRowAtEnd]"])
        for index, mode in enumerate(["auto", "off", "off", "auto"], 1):
            stream.seek(0)
            stats = self.preview.gpu_medians(self.args, stream, True, pass_index=index, variant=mode)
            self.assertEqual([r["GPUTime"] for r in stats], [index, index])
        for wrong in ("local", "off", "trace"):
            stream.seek(0)
            with self.assertRaisesRegex(ValueError, "Unexpected effective cloud"):
                self.preview.gpu_medians(self.args, stream, True, pass_index=1, variant=wrong)
        for index, mode in ((1, "preview"), (4, "saved")):
            stream.seek(0)
            valid = self.preview.gpu_medians(self.args, stream, True, pass_index=index, variant=mode)
            self.assertEqual(valid[0]["CloudCachedLight"], 1)
            stream.seek(0)
            with self.assertRaisesRegex(ValueError, "Wrong cloud budget"):
                self.preview.gpu_medians(self.args, stream, True, pass_index=5-index, variant=mode)
        self.args.valley = True
        self.args.local = 1
        stream.seek(0)
        with self.assertRaisesRegex(ValueError, "Local fixture missing"):
            self.preview.gpu_medians(self.args, stream, True, pass_index=1, variant="auto")
        self.args.cyclone = "mature"
        stream.seek(0)
        with self.assertRaisesRegex(ValueError, "McStorm/PressurePa"):
            self.preview.gpu_medians(self.args, stream, True, pass_index=1, variant="auto")

    def test_rhi_probe_rejects_queued_frames_and_accepts_full_sync_fallback(self):
        self.args.frame_sync = 2
        fields = (*self.preview.PROFILE_STATE, *self.preview.VOLUME_FIELDS, *self.preview.SYNC_FIELDS)
        for configured, sync, mode, valid in ((1, 0, "auto", True), (1, 2, "rhi", True), (0, 0, "rhi", True),
                                             (0, 1, "rhi", False), (1, 0, "rhi", False), (1, 2, "auto", False)):
            stream = StringIO()
            writer = csv.writer(stream)
            writer.writerow(["GPUTime"])
            state = dict(Sections=100, CloudMode=3, CloudView=96, CloudHeightKm=2.35,
                         RhiOverlapConfigured=configured, FrameSyncMode=sync)
            for index, row in enumerate(self.views):
                writer.writerow([20, 24, 6, 9, 5, 1, index + 1, row[-1], *(state.get(key, 0) for key in fields)])
            writer.writerow(["GPUTime", *self.preview.FRAME_METRICS, "McShot/Pass", "McShot/Index", "McShot/Readback",
                             *("McShot/" + key for key in fields)])
            writer.writerow(["[HasHeaderRowAtEnd]"])
            stream.seek(0)
            if valid:
                data = self.preview.gpu_medians(self.args, stream, variant=mode)
                self.assertEqual(data[0]["FrameTime"], 24)
                self.assertEqual(data[0]["RHIThreadTimeP95Ms"], 5)
            else:
                with self.assertRaisesRegex(ValueError, "Wrong frame sync"):
                    self.preview.gpu_medians(self.args, stream, variant=mode)

    def test_study_controls_are_local_to_the_viewer(self):
        self.assertEqual((self.args.scale_mode, self.args.scale_override, self.args.local, self.args.cyclone),
                         (1, None, None, "auto"))
        with tempfile.TemporaryDirectory() as folder:
            prefs = Path(folder) / "minecraftue-graphics.txt"
            prefs.write_text("localClouds=0\ncloudScale=100\ncloudRenderMode=2\n")
            with patch.object(sys, "argv", ["preview", "--graphics", str(prefs), "--adaptive", "2"]):
                args = self.preview.arguments()
                self.assertEqual((args.scale_mode, args.scale_override), (1, None))
                self.assertIn(prefs.read_text(), self.preview.graphics_settings(args))
            with patch.object(sys, "argv", ["preview", "--graphics", str(prefs), "--scale-mode", "0"]):
                args = self.preview.arguments()
                self.assertEqual((args.scale_mode, args.scale_override), (0, 0))
                self.assertIn("localClouds=0", prefs.read_text())
        for stage in self.preview.CYCLONES:
            with patch.object(sys, "argv", ["preview", "--scale-mode", "1", "--local", "0",
                                            "--cyclone", stage, "--cyclone-latitude", "-18", "--cloud-light", "trace"]):
                args = self.preview.arguments()
            self.assertEqual((args.cyclone, args.cyclone_latitude, args.scale_mode), (stage, -18, 1))
        with patch.object(sys, "argv", ["preview", "--scale-mode", "1", "--valley-at", "-635", "211", "5"]):
            args = self.preview.arguments()
        self.assertTrue(self.preview.expects_fixture(args, (-635, 211, 5)))
        self.assertFalse(self.preview.expects_fixture(args, (-58, 231, -72)))
        for invalid in [["--cyclone", "mature", "--cloud", "ci"], ["--cyclone-chance", "1.5"],
                        ["--scale-mode", "1", "--valley-at", "3", "2500", "-4"],
                        ["--near-range-km", "5"], ["--scale-mode", "0", "--valley"]]:
            with patch.object(sys, "argv", ["preview", *invalid]), patch.object(sys, "stderr", StringIO()):
                with self.assertRaises(SystemExit):
                    self.preview.arguments()

    def test_isolated_controls_and_pooled_percentiles(self):
        def capture(stream, wrong=None):
            writer = csv.writer(stream)
            writer.writerow(["GPUTime"])
            fields = (*self.preview.PROFILE_STATE, *self.preview.VOLUME_FIELDS,
                      "CloudIce", "CloudMapMax", "CloudAsyncAllowed", "CloudAsyncPreferred")
            for number, mode in enumerate(("auto", "noice", "noice", "auto"), 1):
                for index, row in enumerate(self.views):
                    # Keep slow and fast passes separate so a mean of two
                    # percentiles cannot pass for a percentile of 80 frames.
                    ms = (20, 5, 9, 30)[number - 1]
                    state = dict(Sections=100, CloudMode=3, CloudView=96, CloudShadow=6, CloudDistance=4.8,
                                 CloudHeightKm=2.35, CloudTraceKm=50, CloudCachedLight=1,
                                 CloudIce=int(mode == "auto"), CloudMapMax=384, CloudAsyncAllowed=1)
                    if wrong and number == 2:
                        state[wrong] = 1
                    writer.writerow([ms, number, index + 1, row[-1], *(state.get(key, 0) for key in fields)])
            writer.writerow(["GPUTime", "McShot/Pass", "McShot/Index", "McShot/Readback",
                             *("McShot/" + key for key in fields)])
            writer.writerow(["[HasHeaderRowAtEnd]"])

        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            with (folder / "frames.csv").open("w", newline="") as stream:
                capture(stream)
            with patch.object(sys, "stdout", StringIO()):
                self.preview.report_gpu(self.args, folder, True, variants=["auto", "noice", "noice", "auto"])
            with (folder / "gpu-paired.csv").open() as paired:
                rows = list(csv.DictReader(paired))
            self.assertEqual(len(rows), 4)
            for row in rows:
                self.assertEqual(row["samples"], "80")
                self.assertEqual(float(row["GpuP95Ms"]), 30 if row["variant"] == "auto" else 9)
            for variant in ("serial", "fullmap", "noice"):
                stream = StringIO()
                capture(stream, "CloudIce")
                stream.seek(0)
                with self.assertRaisesRegex(ValueError, "Unexpected effective cloud"):
                    self.preview.gpu_medians(self.args, stream, True, pass_index=2, variant=variant)

    def test_match_graphics_without_touching_the_original_file(self):
        with tempfile.TemporaryDirectory() as folder:
            self.args.graphics = Path(folder) / "minecraftue-graphics.txt"
            original = "lightingLod=0\ncloudScale=65\ncloudRenderMode=1\ndynamicRes=1\ncloudBackend=1\n"
            self.args.graphics.write_text(original, encoding="utf-8-sig")
            self.args.cloud_mode = 3
            settings = self.preview.graphics_settings(self.args).splitlines()
            self.assertEqual(settings, ["lightingLod=0", "cloudScale=65", "cloudRenderMode=1", "cloudBackend=0", "weatherBackend=0",
                                        "dynamicRes=0"])
            self.args.adaptive = 1
            self.assertEqual(self.preview.graphics_settings(self.args).splitlines(),
                             ["lightingLod=0", "cloudBackend=0", "weatherBackend=0", "dynamicRes=0"])
            self.args.cloud_mode = None
            self.assertEqual(self.preview.graphics_settings(self.args).splitlines(),
                             ["lightingLod=0", "cloudBackend=0", "weatherBackend=0", "dynamicRes=0"])
            self.assertEqual(self.args.graphics.read_text(encoding="utf-8-sig"), original)

    def test_profile_excludes_readbacks_and_validates_sampling(self):
        def capture(unstable):
            stream = StringIO()
            writer = csv.writer(stream)
            writer.writerow(["GPUTime"])
            for i, view in enumerate(self.views):
                # Deliberately spike the warmup and capture frames.
                ms = 10 + i // 71 if 30 <= i % 71 < 70 else 500
                state = dict(Sections=278, CloudMode=3, CloudView=(144 if unstable and i == 109 else 256), CloudShadow=16,
                             CloudStep=1, CloudDistance=1.1)
                writer.writerow([ms, 1, i + 1, view[-1], *(state.get(key, 0) for key in self.preview.PROFILE_STATE)])
            writer.writerow(["GPUTime", "McShot/Pass", "McShot/Index", "McShot/Readback",
                             *("McShot/" + key for key in self.preview.PROFILE_STATE)])
            writer.writerow(["[HasHeaderRowAtEnd]"])
            stream.seek(0)
            return stream
        results = self.preview.gpu_medians(self.args, capture(False))
        self.assertEqual([r["GPUTime"] for r in results], [10., 11.])
        self.assertEqual([r["GpuP95Ms"] for r in results], [10., 11.])
        self.assertEqual(results[0]["GPU/VolumetricCloud"], "N/A")
        with self.assertRaisesRegex(ValueError, "CloudView"):
            self.preview.gpu_medians(self.args, capture(True))
        adaptive = self.preview.gpu_medians(self.args, capture(True), adaptive=True)
        self.assertEqual(adaptive[1]["CloudViewMin"], 144)
        self.assertEqual(adaptive[1]["CloudViewMax"], 256)
        self.assertEqual(adaptive[1]["CloudViewChanges"], 2)
        self.assertEqual(adaptive[1]["GpuP95Ms"], 11.)


class RegionalWeatherContracts(unittest.TestCase):
    def test_cirrus_fibre_budget(self):
        # A high cross/along frequency ratio turns local wisps into long
        # parallel bands. Preserve directional fibres and the existing taps.
        source = (UE / "Shaders/Private/McCirrusSky.ush").read_text(encoding="utf-8")
        density = source.split("float McCirrusDensity(", 1)[1].split("float4 McCirrusShellSample(", 1)[0]
        shared, fine = density.split("if (!capture)", 1)
        self.assertEqual(shared.count("McCirrusFilteredPerlin("), 4)
        self.assertEqual(fine.count("McCirrusFilteredPerlin("), 3)
        self.assertEqual(re.findall(r"iceControl\.y >= (\d+\.\d+)", fine), ["2.0", "3.0"])
        self.assertNotIn("seconds", fine)  # fine detail travels with the ice shell
        frequencies = re.findall(r"\* float2\(([\d.]+),\s*([\d.]+)\)", fine)
        self.assertEqual(len(frequencies), 3)
        for along, across in frequencies:
            self.assertTrue(2.0 <= float(across) / float(along) <= 6.0)

    def test_launcher_names_match_renderer(self):
        source = (PRIVATE / "BridgeRegionalWeather.h").read_text(encoding="utf-8")
        mac = (ROOT / "Start-Bridge-Mac.sh").read_text(encoding="utf-8")
        windows = (ROOT / "Start-Bridge.ps1").read_text(encoding="utf-8-sig")
        raw = (UE / "Scripts/preview_regional_weather.py").read_text(encoding="utf-8")
        preview = ast.literal_eval(re.search(r"^CLOUDS = (.*)$", raw, re.M)[1])
        for key in ("Cloud", "Weather"):
            names = re.findall(r'"([a-z]+)"', re.search(key + r"Names\[\] = \{([^}]+)", source)[1])
            self.assertEqual(set(names), set(re.findall("-Vox" + key + r"=([a-z]+)", mac)))
            line = next(line for line in windows.splitlines() if "][string]$Vox" + key + "," in line)
            self.assertEqual(set(names), set(re.findall("'([a-z]+)'", line)))
            if key == "Cloud":
                self.assertEqual(names, ["legacy", *preview[:-1]])
                self.assertEqual(preview[-1], "legacy")
            else:
                self.assertEqual(names, ["live", "clear", "rain", "storm"])

    def test_asset_payload_matches_material_writer(self):
        # Source .uasset files contain the authored expression bodies. A local
        # script-only edit would silently ship a legacy material without this check.
        cloud = (UE / "Content/CloudStudy/M_CloudStudy.uasset").read_bytes()
        sky = (UE / "Content/CloudStudy/M_CirrusSky.uasset").read_bytes()
        source = (PRIVATE / "BridgeEnvironmentMaterials.cpp").read_text(encoding="utf-8")
        for name in ("RegionalWeather", "RegionalShape", "RegionalFlow", "RegionalDetail", "RegionalSampling", "RegionalGeometry"):
            self.assertIn(name.encode("ascii"), cloud)
            self.assertIn(f'SetVectorParameterValue(TEXT("{name}")', source)
        self.assertIn(b"/MinecraftUEViewer/Private/McRegionalCloud.ush", cloud)
        self.assertLess(cloud.index(b"return Parameters.VolumeSampleConservativeDensity.yz"),
                        cloud.index(b"return McRegionalCloud("))
        self.assertIn(b"return float4(Cumulus.x", cloud)
        self.assertGreaterEqual(sky.count(b"float3(CirrusSeed, QualityTier, CirrusHeightKm)"), 9)
        cached = (UE / "Content/CloudStudy/M_CloudShadowMap.uasset").read_bytes()
        self.assertIn(b"return McRegionalCloud(", cached)
        self.assertIn(b"McStormColumn(StormAtlas", cloud)
        self.assertNotIn(b"McStormColumn(StormAtlas", cached)
        # The density pin runs before UE fills ShadowSampleDistance.
        self.assertIn(b"SvPositionToResolvedTranslatedWorld(Parameters.SvPosition)", cloud)
        self.assertNotIn(b"float3 angularDelta", cached)
        for asset in (cloud, cached):
            self.assertNotIn(b"MaterialExpressionVolumeSampleShadowSampleDistance(Parameters)", asset)
        local = (UE / "Content/CloudStudy/M_LocalCloud.uasset").read_bytes()
        self.assertIn(b"return McLocalMedium(", local)
        self.assertIn(b"/MinecraftUEViewer/Private/McLocalCloud.ush", local)

    def test_single_clock_and_deck_before_weather_consumers(self):
        env = (PRIVATE / "BridgeEnvironment.cpp").read_text(encoding="utf-8")
        tick = env[env.index("void ABridgeViewer::TickEnvironmentEffects("):]
        self.assertLess(tick.index("BridgeRegionalWeather::Resolve("), tick.index("Bus.Advance("))
        self.assertLess(tick.index("Bus.Advance("), tick.index("WriteRegionalCloud("))
        self.assertIn("!bRegional && CloudMaterial", tick)
        self.assertIn("bRegional ? Geometry.HeightKm", tick)
        self.assertLess(tick.index("Cyclone.Update("), tick.index("BridgeRegionalWeather::Resolve("))
        self.assertLess(tick.index("Bus.Advance("), tick.index("LocalClouds.Update("))
        bus = (PRIVATE / "BridgeAtmosphereBus.cpp").read_text(encoding="utf-8")
        self.assertLess(bus.index("RegionalDeckTopKm - LayerBottomKm"), bus.index("BelowCloud ="))
        self.assertLess(bus.index("BelowCloud ="), bus.index("const float Exposure"))
        writer = (PRIVATE / "BridgeEnvironmentMaterials.cpp").read_text(encoding="utf-8")
        self.assertIn("Phase(Bus.Clock)", writer)

    def test_flight_lod_and_switching_back_to_legacy(self):
        env = (PRIVATE / "BridgeEnvironment.cpp").read_text(encoding="utf-8")
        self.assertIn("bRegionalVolume ? Geometry.BottomKm() : 1.60f", env)
        self.assertIn("TerrainClouds->SetLayerBottomAltitude(LayerBottomKm)", env)
        self.assertIn("TerrainClouds->SetShadowTracingDistance(6.0f * TraceScale)", env)
        self.assertIn('SetScalarParameterValue(TEXT("CloudTraceDistanceKm"), TraceKm)', env)
        writer = (PRIVATE / "BridgeEnvironmentMaterials.cpp").read_text(encoding="utf-8")
        self.assertIn('TEXT("mcue.Clouds.RegionalLOD")', env)
        self.assertIn("1.f / Geometry.Scale()", writer)
        preview = (UE / "Scripts/preview_regional_weather.py").read_text(encoding="utf-8")
        self.assertIn("mcue.Clouds.RegionalLOD {args.lod}", preview)

    def test_fast_sampling_is_owned_by_quality_and_only_for_the_regional_volume(self):
        env = (PRIVATE / "BridgeEnvironment.cpp").read_text(encoding="utf-8")
        quality = (PRIVATE / "BridgeQuality.cpp").read_text(encoding="utf-8")
        self.assertIn("BridgeQuality::SetRegionalCloudVolume(bRegionalVolume,", env)
        self.assertNotIn("r.VolumetricCloud.DistanceToSampleMaxCount", env)
        self.assertIn("State.bRegionalCloudVolume ? 11 : 70", quality)
        self.assertEqual(re.findall(r"Chosen\.Values\[CloudTargetModeCvar\] = ([^;]+);", quality), ["3"])
        self.assertIn("State.CloudBudget.Sample(Ms, State.CloudTargetMs)", quality)
        self.assertIn("Active && !State.AdaptiveCloudTier", quality)
        self.assertIn("!GSupportsEfficientAsyncCompute", quality)
        self.assertIn("!GRHISupportsSeparateDepthStencilCopyAccess", quality)
        self.assertIn("GetDefaultMSAACount(GMaxRHIFeatureLevel)", quality)
        self.assertIn("RHIHasTiledGPU(GMaxRHIShaderPlatform)", quality)
        self.assertIn("BridgeCloudBudget::SupportsLateFog(Mode->GetInt())", quality)
        self.assertIn("BridgeCloudBudget::SupportsLateFog(Chosen.Values[CloudTargetModeCvar])", quality)
        self.assertIn("BridgeCloudBudget::Maps(CloudTier ? CloudTier : VisualTier, CloudTier && State.bCloudMapBudget)", quality)
        self.assertNotIn("r.VolumetricCloud.ShadowMap.MaxResolution", (PRIVATE / "BridgeEnvironment.cpp").read_text())
        self.assertIn('TEXT("r.VolumetricRenderTarget.PreferAsyncCompute")', quality)
        self.assertNotIn("FlushRenderingCommands", quality[quality.index("void BridgeQuality::UpdateTravelLighting("):
                                                         quality.index("void BridgeQuality::SetCaveHitLighting(")])


if __name__ == "__main__":
    unittest.main()
