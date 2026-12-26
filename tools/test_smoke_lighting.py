"""Windows Shipping lighting expectations without starting a renderer."""

from pathlib import Path
import sys
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent / "release"))
from smoke_shipping import preset_lighting, software_auto_preset, verify_startup_lighting


class ShippingLightingTests(unittest.TestCase):
    def setUp(self):
        self.args = SimpleNamespace(software=True, expect_vendor_rendering=False)
        self.startup = dict(QualityPreset="Balanced", RayTracingAvailable="0", DedicatedVramMiB="8192",
                            VramBudgetMiB="6400", HWRT="0", MegaLights="0", SoftwareLumen="1", LumenGi="1",
                            LumenReflections="1", HardGi="0", HardReflections="0", VoxelGi="0", VoxelReflections="0")

    def test_auto_uses_memory_thresholds_and_low_memory_vetoes(self):
        for dedicated, budget, expected in [
            (8192, 3072, "Performance"), (4096, 7168, "Performance"),
            (0, 0, "Performance"), (0, 5119, "Performance"), (5120, 0, "Balanced"),
            (0, 5120, "Balanced"), (4097, 5120, "Balanced"), (8192, 3073, "Balanced"),
        ]:
            with self.subTest(dedicated=dedicated, budget=budget):
                status = dict(DedicatedVramMiB=str(dedicated), VramBudgetMiB=str(budget))
                self.assertEqual(software_auto_preset(status), expected)
        for invalid in ({"DedicatedVramMiB": "8192"}, {"DedicatedVramMiB": "-1", "VramBudgetMiB": "5120"}):
            with self.assertRaisesRegex(RuntimeError, "Invalid startup"):
                software_auto_preset(invalid)

    def test_forced_software_and_native_no_hwrt_use_lumen_without_vxg1(self):
        for forced in (True, False):
            self.args.software = forced
            self.assertFalse(verify_startup_lighting(self.startup, self.args))
            for preset in ("Balanced", "High", "Ultra", "Cinematic"):
                self.assertEqual(preset_lighting(preset, False), dict(
                    HWRT=0, MegaLights=0, SoftwareLumen=1, LumenGi=1, LumenReflections=1,
                    HardGi=0, HardReflections=0, VoxelGi=0, VoxelReflections=0))

    def test_startup_rejects_wrong_preset_wrong_path_and_unexpected_voxel_work(self):
        for key, value in (("QualityPreset", "Performance"), ("RayTracingAvailable", "1"),
                           ("SoftwareLumen", "0"), ("LumenGi", "0"), ("LumenReflections", "0"),
                           ("MegaLights", "1"), ("VoxelGi", "1"), ("VoxelReflections", "1")):
            with self.subTest(key=key), self.assertRaisesRegex(RuntimeError, key):
                verify_startup_lighting({**self.startup, key: value}, self.args)

    def test_low_memory_auto_and_explicit_raster_stay_raster(self):
        self.startup.update(DedicatedVramMiB="4096", QualityPreset="Performance", SoftwareLumen="0",
                            LumenGi="0", LumenReflections="0")
        self.assertFalse(verify_startup_lighting(self.startup, self.args))
        for preset in ("Performance", "RasterHigh"):
            for hardware in (False, True):
                self.assertEqual(preset_lighting(preset, hardware), dict(
                    HWRT=0, MegaLights=0, SoftwareLumen=0, LumenGi=0, LumenReflections=0,
                    HardGi=0, HardReflections=0, VoxelGi=0, VoxelReflections=0))

    def test_hardware_validation_keeps_balanced_reflections_on_software(self):
        self.args.software = False
        self.args.expect_vendor_rendering = True
        with self.assertRaisesRegex(RuntimeError, "requires ray tracing"):
            verify_startup_lighting(self.startup, self.args)
        self.startup.update(RayTracingAvailable="1", HWRT="1", HardGi="1", SoftwareLumen="0")
        self.assertTrue(verify_startup_lighting(self.startup, self.args))
        self.startup["HardReflections"] = "1"
        with self.assertRaisesRegex(RuntimeError, "HardReflections"):
            verify_startup_lighting(self.startup, self.args)
        self.startup["QualityPreset"] = "High"
        self.assertTrue(verify_startup_lighting(self.startup, self.args))


if __name__ == "__main__":
    unittest.main()
