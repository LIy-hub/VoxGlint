package dev.minecraftue.bridge;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.Map;
import java.util.Properties;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

import static dev.minecraftue.bridge.BridgeGraphicsSettings.FOLLOW;
import static dev.minecraftue.bridge.BridgeGraphicsSettings.Setting;

/** Verifies VoxGlint settings serialization, domain separation, Sodium detection, and C++ CVar parity. */
public final class SettingsContract {
    private static final Path ROOT = Path.of(System.getProperty("voxglint.contract.root", "."));
    private static final Pattern CPP_SPEC = Pattern.compile(
            "\\{TEXT\\(\"([^\"]+)\"\\),\\s*[A-Za-z0-9_]+,\\s*(-?\\d+),\\s*(-?\\d+)\\}");

    public static void main(String[] args) throws Exception {
        FluidProfileContract.verify();
        Path tempDir = args.length > 0 ? Path.of(args[0]) : Files.createTempDirectory("voxglint-settings-test-");
        Files.createDirectories(tempDir);

        verifyDomainSeparationAndPersistence(tempDir);
        verifyHdrDisplay(tempDir);
        verifyFrameGenerationAndCloudPresetOverrides(tempDir);
        verifyCloudSamplingReset(tempDir);
        verifyFogGridStatus();
        verifyRenderingPathAndShadowOverrides(tempDir);
        verifySoftwareTracingMethod(tempDir);
        verifyRenderResolutionAndWindowResize(tempDir);
        verifyCinematicAndPresetMapping(tempDir);
        verifyLegacyConfigFiles(tempDir);
        verifyNewReleaseDefaults(tempDir);
        verifyInvalidProfiles(tempDir);
        verifyValidationGuards(tempDir);
        verifyClarityAndColorMath();
        verifyBridgeSettingsBackwardCompat(tempDir);
        verifyFarTerrainSettings(tempDir);
        verifyFailedFarReset(tempDir);
        verifySodiumClassMatching();
        verifyCppParity();
        verifyUiCatalogCoverage();

        System.out.println("SettingsContract OK (" + Setting.values().length + " graphics settings verified)");
    }

    private static void verifyFailedFarReset(Path tempDir) throws IOException {
        Path dir = tempDir.resolve("failed-far-reset");
        Files.createDirectories(dir);
        Path graphicsFile = dir.resolve("graphics.txt");
        Path bridgeFile = dir.resolve("bridge.txt");
        Path qualityFile = dir.resolve("quality.txt");
        var graphics = BridgeGraphicsSettings.read(graphicsFile);
        graphics.change(Setting.RENDER_SCALE, 70);
        var original = graphics.snapshot();
        var bridge = BridgeSettings.DEFAULT.withDisableRayTracing(true);
        bridge.save(bridgeFile);
        BridgeQuality.Ultra.save(qualityFile);

        SettingsRestoreTransaction.save(graphics::resetAllUserSettings, () -> true,
                () -> BridgeSettings.DEFAULT.save(bridgeFile), () -> bridge.save(bridgeFile), true,
                () -> BridgeQuality.Startup.save(qualityFile), () -> graphics.replaceOverrides(original));
        assertTrue(!Files.exists(qualityFile), "quality reset applied before far terrain failure");
        assertTrue(BridgeSettings.DEFAULT.equals(BridgeSettings.read(bridgeFile)), "bridge reset applied");
        assertEquals(FOLLOW, graphics.get(Setting.RENDER_SCALE), "graphics reset applied");
        try {
            // A regular file as the parent guarantees an I/O failure without host permissions tricks.
            FarTerrainSettings.DEFAULT.save(bridgeFile.resolve("far.json"));
            throw new AssertionError("expected far terrain write failure");
        } catch (IOException failure) {
            var reported = SettingsRestoreTransaction.compensate(failure, () -> BridgeQuality.Ultra.save(qualityFile),
                    () -> bridge.save(bridgeFile), () -> graphics.replaceOverrides(original));
            assertTrue(reported == failure && reported.getSuppressed().length == 0, "far failure preserved");
        }
        assertEquals(BridgeQuality.Ultra, BridgeQuality.read(qualityFile), "restore quality on disk");
        assertEquals(bridge, BridgeSettings.read(bridgeFile), "restore bridge on disk");
        assertEquals(original, graphics.snapshot(), "restore live graphics");
        assertEquals(original, BridgeGraphicsSettings.read(graphicsFile).snapshot(), "restore graphics on disk");
    }

    private static void verifyDomainSeparationAndPersistence(Path tempDir) throws Exception {
        Path file = tempDir.resolve("graphics-test.txt");
        Files.deleteIfExists(file);

        BridgeGraphicsSettings settings = BridgeGraphicsSettings.read(file);
        assertEquals(FOLLOW, settings.get(Setting.GLASS_LIGHTING), "glassLighting follows the renderer preset by default");
        assertEquals(0, settings.getOrDefault(Setting.PUDDLE_DEPRESSIONS, 0), "puddleDepressions defaults off for old settings");
        assertEquals(FOLLOW, settings.get(Setting.NATURAL_WATER), "legacy files follow startup preset");
        assertEquals(0, settings.getOrDefault(Setting.WATER_SMOOTHING, 0), "water smoothing defaults off");
        assertEquals(0, settings.getOrDefault(Setting.SHOW_UE_FPS, 0), "showUeFps defaults off for old settings");
        settings.changeAll(Map.of(
                Setting.RENDER_SCALE, 70,
                Setting.SHADOW_QUALITY, 2,
                Setting.GLASS_LIGHTING, 1,
                Setting.REGION_EDGE, 2,
                Setting.EXPOSURE_BIAS, 24,
                Setting.CAVE_BRIGHTNESS, 150,
                Setting.WATER_ABSORPTION, 50,
                Setting.BLOOM_INTENSITY, 60,
                Setting.SATURATION, 118,
                Setting.PHOTO_LONG_EDGE, 3840
        ));
        settings.change(Setting.PUDDLE_DEPRESSIONS, 1);
        settings.change(Setting.SHOW_UE_FPS, 1);
        settings.change(Setting.COLORED_LIGHT_STRENGTH, 175);
        var preferenceOverrides = Map.of(Setting.NATURAL_WATER, 0, Setting.WATER_SMOOTHING, 1, Setting.END_SHELL, 0, Setting.END_AUTO_SHELL_RADIUS, 0,
                Setting.END_RIM_DARKENING, 0, Setting.END_LENS, 1,
                Setting.LIGHTING_LOD, 0, Setting.END_SKY_FLASH, 0, Setting.CLOUD_BACKEND, 1, Setting.WEATHER_BACKEND, 1);
        settings.changeAll(preferenceOverrides);
        settings.triggerPhotoCapture();

        BridgeGraphicsSettings reloaded = BridgeGraphicsSettings.read(file);
        assertEquals(70, reloaded.get(Setting.RENDER_SCALE), "renderScale roundtrip");
        assertEquals(1, reloaded.get(Setting.GLASS_LIGHTING), "glassLighting roundtrip");
        assertEquals(2, reloaded.get(Setting.REGION_EDGE), "regionEdge roundtrip");
        assertEquals(24, reloaded.get(Setting.EXPOSURE_BIAS), "exposureBias roundtrip");
        assertEquals(150, reloaded.get(Setting.CAVE_BRIGHTNESS), "caveBrightness roundtrip");
        assertEquals(1, reloaded.get(Setting.PUDDLE_DEPRESSIONS), "puddleDepressions on roundtrip");
        assertEquals(175, reloaded.get(Setting.COLORED_LIGHT_STRENGTH), "coloredLightStrength roundtrip");
        preferenceOverrides.forEach((setting, value) -> assertEquals(value, reloaded.get(setting), setting + " roundtrip"));
        assertEquals(1, reloaded.get(Setting.PHOTO_TRIGGER), "photoTrigger roundtrip");
        assertTrue(reloaded.hasQualityOrExpertOverrides(), "hasQualityOrExpertOverrides before clear");

        // Switching total quality preset must clear QUALITY & EXPERT overrides while preserving PREFERENCE & SYSTEM!
        reloaded.clearQualityOverrides();
        BridgeGraphicsSettings afterPresetSwitch = BridgeGraphicsSettings.read(file);
        assertEquals(FOLLOW, afterPresetSwitch.get(Setting.RENDER_SCALE), "renderScale cleared");
        assertEquals(FOLLOW, afterPresetSwitch.get(Setting.SHADOW_QUALITY), "shadowQuality cleared");
        assertEquals(1, afterPresetSwitch.get(Setting.GLASS_LIGHTING), "glassLighting stays on across presets");
        assertEquals(FOLLOW, afterPresetSwitch.get(Setting.REGION_EDGE), "regionEdge cleared");
        assertEquals(24, afterPresetSwitch.get(Setting.EXPOSURE_BIAS), "exposureBias kept");
        assertEquals(150, afterPresetSwitch.get(Setting.CAVE_BRIGHTNESS), "caveBrightness kept");
        assertEquals(50, afterPresetSwitch.get(Setting.WATER_ABSORPTION), "waterAbsorption kept");
        assertEquals(1, afterPresetSwitch.get(Setting.PUDDLE_DEPRESSIONS), "puddleDepressions kept across presets");
        assertEquals(1, afterPresetSwitch.get(Setting.SHOW_UE_FPS), "showUeFps kept across presets");
        assertEquals(175, afterPresetSwitch.get(Setting.COLORED_LIGHT_STRENGTH), "coloredLightStrength kept across presets");
        preferenceOverrides.forEach((setting, value) -> assertEquals(value, afterPresetSwitch.get(setting), setting + " kept across presets"));
        assertEquals(60, afterPresetSwitch.get(Setting.BLOOM_INTENSITY), "bloomIntensity kept");
        assertEquals(118, afterPresetSwitch.get(Setting.SATURATION), "saturation kept");
        assertEquals(3840, afterPresetSwitch.get(Setting.PHOTO_LONG_EDGE), "photoLongEdge kept");
        assertEquals(1, afterPresetSwitch.get(Setting.PHOTO_TRIGGER), "photoTrigger kept");
        assertTrue(!afterPresetSwitch.hasQualityOrExpertOverrides(), "no quality overrides after clear");

        for (int mode : new int[]{0, 1, 2, 3}) {
            afterPresetSwitch.change(Setting.GLASS_LIGHTING, mode);
            afterPresetSwitch.clearQualityOverrides();
            assertEquals(mode, BridgeGraphicsSettings.read(file).get(Setting.GLASS_LIGHTING),
                    "explicit glassLighting mode " + mode + " stays set across presets");
        }
        assertTrue(!Setting.GLASS_LIGHTING.accepts(4), "invalid projection mode rejected");
        afterPresetSwitch.change(Setting.GLASS_LIGHTING, FOLLOW);
        afterPresetSwitch.clearQualityOverrides();
        assertEquals(FOLLOW, BridgeGraphicsSettings.read(file).get(Setting.GLASS_LIGHTING),
                "reset glassLighting stays unset across presets");

        afterPresetSwitch.change(Setting.PUDDLE_DEPRESSIONS, 0);
        assertEquals(0, BridgeGraphicsSettings.read(file).get(Setting.PUDDLE_DEPRESSIONS), "puddleDepressions off roundtrip");

        // Reset all user settings keeps SYSTEM photo trigger so UE won't refire old triggers.
        afterPresetSwitch.resetAllUserSettings();
        BridgeGraphicsSettings afterResetAll = BridgeGraphicsSettings.read(file);
        assertEquals(FOLLOW, afterResetAll.get(Setting.EXPOSURE_BIAS), "exposureBias reset");
        assertEquals(FOLLOW, afterResetAll.get(Setting.CAVE_BRIGHTNESS), "caveBrightness reset");
        assertEquals(FOLLOW, afterResetAll.get(Setting.PUDDLE_DEPRESSIONS), "puddleDepressions reset to default");
        assertEquals(FOLLOW, afterResetAll.get(Setting.SHOW_UE_FPS), "showUeFps reset to default");
        assertEquals(FOLLOW, afterResetAll.get(Setting.COLORED_LIGHT_STRENGTH), "coloredLightStrength reset to default");
        preferenceOverrides.keySet().forEach(setting -> assertEquals(FOLLOW, afterResetAll.get(setting), setting + " reset to default"));
        assertEquals(1, afterResetAll.get(Setting.PHOTO_TRIGGER), "photoTrigger preserved on resetAll");
    }

    private static void verifyHdrDisplay(Path tempDir) throws IOException {
        Path file = tempDir.resolve("hdr-display.txt");
        String legacy = "exposureBias=27\nsaturation=107\n";
        Files.writeString(file, legacy);
        var graphics = BridgeGraphicsSettings.read(file);
        assertEquals(0, graphics.getOrDefault(Setting.HDR_OUTPUT, 0), "legacy files keep SDR");
        assertEquals(legacy, Files.readString(file), "opening an old file never adds HDR overrides");
        Files.writeString(file, legacy + "hdrOutput=01\nhdrOutput=3\nhdrPeakNits=199\nhdrPaperWhiteNits=79\nhdrUiNits=501\n");
        assertEquals(graphics.snapshot(), BridgeGraphicsSettings.read(file).snapshot(), "invalid HDR fields ignored");
        assertTrue(Setting.HDR_PEAK_NITS.accepts(0) && Setting.HDR_PEAK_NITS.accepts(200)
                && Setting.HDR_PEAK_NITS.accepts(10000) && !Setting.HDR_PEAK_NITS.accepts(1)
                && !Setting.HDR_PEAK_NITS.accepts(10001), "automatic peak and valid manual range");
        var hdr = Map.of(Setting.HDR_OUTPUT, 1, Setting.HDR_PEAK_NITS, 407,
                Setting.HDR_PAPER_WHITE_NITS, 203, Setting.HDR_UI_NITS, 120);
        graphics.changeAll(hdr);
        graphics.change(Setting.RENDER_SCALE, 75);
        graphics.change(Setting.HDR_CALIBRATION_REQUEST, HdrDisplay.nextRequest(0, true));
        graphics.clearQualityOverrides();
        var reloaded = BridgeGraphicsSettings.read(file);
        hdr.forEach((key, value) -> assertEquals(value, reloaded.get(key), "preset keeps " + key));
        assertEquals(1, reloaded.get(Setting.HDR_CALIBRATION_REQUEST), "preset preserves calibration ID");
        reloaded.change(Setting.HDR_OUTPUT, 2);
        assertEquals(2, BridgeGraphicsSettings.read(file).get(Setting.HDR_OUTPUT), "explicit HDR request");
        reloaded.change(Setting.HDR_OUTPUT, 0);
        assertEquals(legacy, Files.readString(file).replaceAll("(?m)^hdr.*\\n", ""), "SDR controls unchanged after HDR cycle");
        reloaded.resetAllUserSettings();
        assertEquals(Map.of(Setting.HDR_CALIBRATION_REQUEST, 1), BridgeGraphicsSettings.read(file).snapshot(),
                "reset returns to SDR without replaying calibration");
        for (int previous : new int[]{0, 1, 2, 999999, 1000000}) {
            for (boolean show : new boolean[]{false, true}) {
                int command = HdrDisplay.nextRequest(previous, show);
                assertTrue(command != previous && Setting.HDR_CALIBRATION_REQUEST.accepts(command)
                                && (command % 2 == 1) == show, "idempotent chart command and counter wrap");
            }
        }
        int previous = 0;
        for (int i = 0; i <= 1000; ++i) {
            int nits = HdrDisplay.peakNits(i / 1000.0);
            assertTrue(nits >= previous && Setting.HDR_PEAK_NITS.accepts(nits), "monotonic peak slider");
            assertEquals(nits, HdrDisplay.peakNits(HdrDisplay.peakFraction(nits)), "peak slider round trip");
            previous = nits;
        }
        assertEquals(200, HdrDisplay.stepPeak(0, 1), "arrow from auto to manual");
        assertEquals(0, HdrDisplay.stepPeak(200, -1), "arrow from manual to auto");
        assertEquals(10000, HdrDisplay.stepPeak(9997, 1), "arrow saturates at upper bound");
        for (String format : new String[]{"HDR10", "scRGB"}) {
            var active = Map.of("HdrReason", "Active", "HdrFormat", format);
            assertTrue(HdrDisplay.active(active), "confirmed HDR format " + format);
            assertEquals(format, HdrDisplay.report(active, true), "status reports the active format");
        }
        assertTrue(!HdrDisplay.active(Map.of("HdrOutput", "2")), "request alone is not proof of HDR");
        assertTrue(!HdrDisplay.active(Map.of("HdrFormat", "SDR", "HdrReason", "Active")), "actual SDR blocks calibration");
        assertTrue(!HdrDisplay.active(Map.of("HdrFormat", "scRGB", "HdrReason", "Switching")), "switch is not final");
        var switching = Map.of("HdrFormat", "scRGB", "HdrReason", "Switching", "HdrCalibrationActive", "0");
        assertTrue(!HdrDisplay.calibrationEnded(switching, true), "slider renegotiation must not end the chart");
        var idle = Map.of("HdrFormat", "HDR10", "HdrReason", "Active", "HdrCalibrationActive", "0");
        assertTrue(!HdrDisplay.calibrationEnded(idle, false), "wait for asynchronous chart acknowledgement");
        assertTrue(HdrDisplay.calibrationEnded(idle, true), "return to the menu when UE ends the chart");
        var noPeak = Map.of("HdrFormat", "SDR", "HdrReason", "NoPeak", "HdrCalibrationActive", "0");
        assertTrue(HdrDisplay.calibrationEnded(noPeak, true), "leaving HDR ends calibration");
        assertTrue(HdrDisplay.report(noPeak, true).contains("峰值"), "missing peak is actionable");
        assertTrue(HdrDisplay.report(Map.of("HdrFormat", "SDR", "HdrReason", "Failed"), false).contains("SDR"),
                "failure reports actual output");
    }

    private static void verifyFrameGenerationAndCloudPresetOverrides(Path tempDir) throws Exception {
        Path file = tempDir.resolve("preset-overrides.txt");
        Files.deleteIfExists(file);
        for (var override : Map.of(Setting.FRAME_GEN_MULTIPLIER, 2, Setting.CLOUD_SCALE, 65).entrySet()) {
            BridgeGraphicsSettings settings = BridgeGraphicsSettings.read(file);
            settings.change(override.getKey(), override.getValue());
            BridgeGraphicsSettings reloaded = BridgeGraphicsSettings.read(file);
            assertTrue(reloaded.hasQualityOrExpertOverrides(), override.getKey() + " makes the preset custom");
            reloaded.clearQualityOverrides();
            assertTrue(!BridgeGraphicsSettings.read(file).hasQualityOrExpertOverrides(),
                    override.getKey() + " follows the newly selected preset");
        }
        for (int mode : new int[]{0, 1, 2}) {
            Files.writeString(file, "cloudRenderMode=" + mode + "\n");
            var legacy = BridgeGraphicsSettings.read(file);
            assertEquals(mode, legacy.get(Setting.CLOUD_RENDER_MODE), "preserve the legacy value on read");
            assertTrue(!legacy.hasQualityOrExpertOverrides() && !legacy.hasAnyUserOverrides(),
                    "legacy cloud mode alone leaves preset and sampling at defaults");
            legacy.change(Setting.CLOUD_SCALE, 0);
            assertTrue(legacy.hasQualityOrExpertOverrides(), "explicit clouds off is still custom");
            legacy.clearQualityOverrides();
            assertTrue(BridgeGraphicsSettings.read(file).snapshot().isEmpty(), "preset clears both cloud keys");
        }
    }

    private static void verifyFogGridStatus() {
        var water = new HashMap<>(Map.of("NaturalWater", "1", "NaturalWaterRestart", "0",
                "mc.Water.Habitat", "1", "VisualTier", "0"));
        assertTrue(!VoxGlintOptionCatalog.naturalWaterRestart(water, true), "Performance does not require habitat");
        water.put("VisualTier", "2");
        assertTrue(VoxGlintOptionCatalog.naturalWaterRestart(water, true), "High requires a new habitat handshake");
        assertTrue(!VoxGlintOptionCatalog.naturalWaterRestart(water, false), "negotiated habitat remains ready");
        water.put("mc.Water.Habitat", "0");
        assertTrue(!VoxGlintOptionCatalog.naturalWaterRestart(water, true), "explicitly disabled habitat");
        water.put("NaturalWaterRestart", "1");
        assertTrue(VoxGlintOptionCatalog.naturalWaterRestart(water, false), "profile change requires restart");

        var effective = new HashMap<>(Map.of("QualityPreset", "RasterHigh", "HWRT", "0",
                "LumenGi", "0", "VoxelGi", "0", "WaterP3", "0",
                "r.VolumetricFog", "1", "r.VolumetricFog.GridPixelSize", "8"));
        assertEquals("8 px · 局部按需", VoxGlintOptionCatalog.reportFogGrid(effective, true),
                "raster can use low clouds without P3 or ray tracing");
        effective.put("WaterP3", "1");
        assertEquals("8 px · Local, as needed", VoxGlintOptionCatalog.reportFogGrid(effective, false),
                "P3 does not imply a nearby waterfall");
        for (String path : new String[]{"HWRT", "LumenGi", "VoxelGi"}) {
            effective.put(path, "1");
            assertEquals("8 px", VoxGlintOptionCatalog.reportFogGrid(effective, true), path + " supports scene fog");
            effective.put(path, "0");
        }
        effective.put("r.VolumetricFog", "0");
        assertEquals("关闭", VoxGlintOptionCatalog.reportFogGrid(effective, true), "off ignores retained grid");
        assertEquals(null, VoxGlintOptionCatalog.reportFogGrid(Map.of(), true), "no report without renderer");
    }

    private static void verifyCloudSamplingReset(Path tempDir) throws Exception {
        Path file = tempDir.resolve("cloud-sampling-reset.txt");
        Files.deleteIfExists(file);
        var settings = BridgeGraphicsSettings.read(file);
        var keep = Map.of(Setting.CLOUD_LAYERS, 2, Setting.CLOUD_SHADOWS, 0, Setting.CLOUD_COVERAGE, 42,
                Setting.LOCAL_CLOUDS, 0, Setting.SHARPEN, 25);
        settings.changeAll(keep);
        for (var pair : java.util.List.of(Map.of(Setting.CLOUD_RENDER_MODE, 2, Setting.CLOUD_SCALE, 100),
                Map.of(Setting.CLOUD_RENDER_MODE, 1), Map.of(Setting.CLOUD_SCALE, 65))) {
            settings.changeAll(pair);
            settings.restoreCloudSampling();
            var saved = BridgeGraphicsSettings.read(file);
            assertEquals(FOLLOW, saved.get(Setting.CLOUD_RENDER_MODE), "cloud mode follows preset");
            assertEquals(FOLLOW, saved.get(Setting.CLOUD_SCALE), "sample scale follows preset");
            keep.forEach((key, value) -> assertEquals(value, saved.get(key), key + " retained"));
        }
        settings.changeAll(Map.of(Setting.CLOUD_RENDER_MODE, 2, Setting.CLOUD_SCALE, 0));
        settings.restoreCloudSampling();
        assertEquals(0, BridgeGraphicsSettings.read(file).get(Setting.CLOUD_SCALE), "clouds remain off");
        assertEquals(2, BridgeGraphicsSettings.read(file).get(Setting.CLOUD_RENDER_MODE), "disabled mode retained");
        settings.clearQualityOverrides();
        assertEquals(0, BridgeGraphicsSettings.read(file).get(Setting.LOCAL_CLOUDS), "local clouds preference retained");
    }

    private static void verifyRenderingPathAndShadowOverrides(Path tempDir) throws Exception {
        Path file = tempDir.resolve("render-path-shadows.txt");
        Files.deleteIfExists(file);
        BridgeGraphicsSettings settings = BridgeGraphicsSettings.read(file);
        settings.changeAll(Map.of(
                Setting.HARDWARE_LIGHTING, 2,
                Setting.REFLECTION_HARDWARE_TRACING, 0,
                Setting.HIGH_VISUAL_GI, 2,
                Setting.HIGH_VISUAL_SHADOWS, 1,
                Setting.HIGH_VISUAL_CSM_DISTANCE, 128,
                Setting.HIGH_VISUAL_CSM_CASCADES, 3,
                Setting.HIGH_VISUAL_CSM_RESOLUTION, 2048,
                Setting.HIGH_VISUAL_PROBE_DOWNSAMPLE, 16,
                Setting.HIGH_VISUAL_RADIANCE_BUDGET, 128,
                Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG, 1
        ));
        BridgeGraphicsSettings reloaded = BridgeGraphicsSettings.read(file);
        assertEquals(2, reloaded.get(Setting.HARDWARE_LIGHTING), "software render path roundtrip");
        settings.changeAll(Map.of(Setting.VOXEL_GI, 0));
        assertEquals(0, BridgeGraphicsSettings.read(file).get(Setting.VOXEL_GI), "software Lumen override");
        settings.changeAll(Map.of(Setting.VOXEL_GI, 1));
        reloaded = BridgeGraphicsSettings.read(file);
        assertEquals(1, reloaded.get(Setting.VOXEL_GI), "native voxel DDA override");
        assertEquals(0, reloaded.get(Setting.REFLECTION_HARDWARE_TRACING), "reflection tracing mode roundtrip");
        assertEquals(2, reloaded.get(Setting.HIGH_VISUAL_GI), "highVisualGi Hit Lighting roundtrip");
        assertEquals(1, reloaded.get(Setting.HIGH_VISUAL_SHADOWS), "highVisualShadows Tuned VSM roundtrip");
        assertEquals(128, reloaded.get(Setting.HIGH_VISUAL_CSM_DISTANCE), "highVisualCsmDistance roundtrip");
        assertEquals(3, reloaded.get(Setting.HIGH_VISUAL_CSM_CASCADES), "highVisualCsmCascades roundtrip");
        assertEquals(2048, reloaded.get(Setting.HIGH_VISUAL_CSM_RESOLUTION), "highVisualCsmResolution roundtrip");
        assertEquals(16, reloaded.get(Setting.HIGH_VISUAL_PROBE_DOWNSAMPLE), "highVisualProbeDownsample roundtrip");
        assertEquals(128, reloaded.get(Setting.HIGH_VISUAL_RADIANCE_BUDGET), "highVisualRadianceBudget roundtrip");
        assertEquals(1, reloaded.get(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG), "highVisualOneFrameThreadLag roundtrip");
        reloaded.changeAll(Map.of(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG, 2));
        assertEquals(2, BridgeGraphicsSettings.read(file).get(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG),
                "RHI overlap must remain distinct from a one-frame buffer");
        reloaded.changeAll(Map.of(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG, 0));
        assertEquals(0, BridgeGraphicsSettings.read(file).get(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG),
                "explicit full sync must survive a reload");
        assertTrue(reloaded.hasQualityOrExpertOverrides(), "render path & shadow overrides mark preset custom");

        reloaded.clearQualityOverrides();
        BridgeGraphicsSettings cleared = BridgeGraphicsSettings.read(file);
        assertEquals(FOLLOW, cleared.get(Setting.HARDWARE_LIGHTING), "hardwareLighting cleared on preset switch");
        assertEquals(FOLLOW, cleared.get(Setting.VOXEL_GI), "voxelGi cleared on preset switch");
        assertEquals(FOLLOW, cleared.get(Setting.HIGH_VISUAL_SHADOWS), "highVisualShadows cleared on preset switch");
        assertEquals(FOLLOW, cleared.get(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG), "expert lag cleared on preset switch");
    }

    private static void verifySoftwareTracingMethod(Path tempDir) throws IOException {
        Path file = tempDir.resolve("software-tracing.txt");
        Files.deleteIfExists(file);
        var settings = BridgeGraphicsSettings.read(file);
        assertReleaseGraphicsDefaults(settings, "fresh profile");
        assertTrue(!Files.exists(file), "reading defaults must not create a graphics profile");
        for (int path : new int[]{FOLLOW, 0, 1, 2}) {
            settings.change(Setting.HARDWARE_LIGHTING, path);
            for (int method : new int[]{1, 0, 1, FOLLOW}) {
                settings.change(Setting.VOXEL_GI, method);
                settings = BridgeGraphicsSettings.read(file);
                assertEquals(path, settings.get(Setting.HARDWARE_LIGHTING), "method preserves rendering path");
                assertEquals(method, settings.get(Setting.VOXEL_GI), "explicit method and reset round-trip");
                assertEquals(method == 1 ? 1 : 0,
                        settings.getOrDefault(Setting.VOXEL_GI, BridgeGraphicsSettings.DEFAULT_VOXEL_GI),
                        "only an explicit voxelGi=1 selects DDA");
            }
        }
    }

    private static void verifyRenderResolutionAndWindowResize(Path tempDir) throws Exception {
        Path file = tempDir.resolve("render-resolution.txt");
        Files.deleteIfExists(file);
        BridgeGraphicsSettings settings = BridgeGraphicsSettings.read(file);
        settings.changeAll(Map.of(
                Setting.RENDER_RESOLUTION, 1080,
                Setting.RENDER_SCALE, 150,
                Setting.UPSCALER_QUALITY, 4
        ));
        settings.requestWindowPreset(1);
        settings.requestWindowPreset(3);

        BridgeGraphicsSettings reloaded = BridgeGraphicsSettings.read(file);
        assertEquals(1080, reloaded.get(Setting.RENDER_RESOLUTION), "renderResolution roundtrip");
        assertEquals(150, reloaded.get(Setting.RENDER_SCALE), "widened renderScale 150 roundtrip");
        assertEquals(4, reloaded.get(Setting.UPSCALER_QUALITY), "upscalerQuality Native AA (4) roundtrip");
        assertEquals(23, reloaded.get(Setting.WINDOW_RESIZE_REQUEST), "monotonic windowResizeRequest encoding");
        assertTrue(reloaded.hasQualityOrExpertOverrides(), "renderResolution marks preset custom");

        reloaded.change(Setting.RENDER_SCALE, 33);
        reloaded.change(Setting.UPSCALER_QUALITY, 3);
        BridgeGraphicsSettings low = BridgeGraphicsSettings.read(file);
        assertEquals(33, low.get(Setting.RENDER_SCALE), "widened renderScale 33 roundtrip");
        assertEquals(3, low.get(Setting.UPSCALER_QUALITY), "upscalerQuality Ultra Performance (3) roundtrip");

        low.clearQualityOverrides();
        BridgeGraphicsSettings afterPreset = BridgeGraphicsSettings.read(file);
        assertEquals(FOLLOW, afterPreset.get(Setting.RENDER_RESOLUTION), "renderResolution cleared on preset switch");
        assertEquals(FOLLOW, afterPreset.get(Setting.RENDER_SCALE), "renderScale cleared on preset switch");
        assertEquals(FOLLOW, afterPreset.get(Setting.UPSCALER_QUALITY), "upscalerQuality cleared on preset switch");
        assertEquals(23, afterPreset.get(Setting.WINDOW_RESIZE_REQUEST), "windowResizeRequest preserved on preset switch");

        afterPreset.resetAllUserSettings();
        BridgeGraphicsSettings afterReset = BridgeGraphicsSettings.read(file);
        assertEquals(23, afterReset.get(Setting.WINDOW_RESIZE_REQUEST), "windowResizeRequest preserved on resetAll");
    }

    private static void verifyCinematicAndPresetMapping(Path tempDir) throws Exception {
        assertEquals(0, VoxGlintOptionCatalog.presetIndex(BridgeQuality.Performance), "Performance index");
        assertEquals(1, VoxGlintOptionCatalog.presetIndex(BridgeQuality.Balanced), "Balanced index");
        assertEquals(2, VoxGlintOptionCatalog.presetIndex(BridgeQuality.High), "High index");
        assertEquals(3, VoxGlintOptionCatalog.presetIndex(BridgeQuality.Ultra), "Ultra index");
        assertEquals(4, VoxGlintOptionCatalog.presetIndex(BridgeQuality.Cinematic), "Cinematic index");
        assertEquals(5, VoxGlintOptionCatalog.presetIndex(BridgeQuality.RasterHigh), "RasterHigh index");
        assertEquals(6, VoxGlintOptionCatalog.presetIndex(BridgeQuality.Startup), "Auto index");
        assertEquals(BridgeQuality.Cinematic, VoxGlintOptionCatalog.presetFromIndex(4), "index 4 -> Cinematic");
        assertEquals(BridgeQuality.RasterHigh, VoxGlintOptionCatalog.presetFromIndex(5), "index 5 -> RasterHigh");
        assertEquals(BridgeQuality.Startup, VoxGlintOptionCatalog.presetFromIndex(6), "index 6 -> Auto");
        assertTrue(VoxGlintOptionCatalog.macPerformance(BridgeQuality.Performance, true, Map.of()),
                "Mac Performance has Cinematic visuals before renderer readback");
        var raster = Map.of("QualityPreset", "Performance", "VisualTier", "4", "HWRT", "0");
        assertTrue(VoxGlintOptionCatalog.macPerformance(BridgeQuality.Performance, true, raster),
                "Mac Performance retains its ID with Cinematic visuals");
        assertTrue(!VoxGlintOptionCatalog.macPerformance(BridgeQuality.Performance, false, Map.of()),
                "Performance on other platforms keeps its original visuals");
        var lightweight = Map.of("QualityPreset", "Performance", "VisualTier", "0");
        assertTrue(!VoxGlintOptionCatalog.macPerformance(BridgeQuality.Startup, true, lightweight),
                "Auto low-VRAM fallback keeps lightweight Performance");
        assertTrue(!VoxGlintOptionCatalog.macPerformance(BridgeQuality.Performance, true, lightweight),
                "Renderer readback takes priority over local fallback");
        assertTrue(VoxGlintOptionCatalog.macPerformance(BridgeQuality.Performance, true,
                Map.of("RequestedQuality", "High", "VisualTier", "2")),
                "Previous High report must not suppress newly selected Mac Performance");
        assertTrue(VoxGlintOptionCatalog.macPerformance(BridgeQuality.Performance, true,
                Map.of("RequestedQuality", "Auto", "QualityPreset", "Performance", "VisualTier", "0")),
                "Switching from Auto fallback to explicit Performance changes visuals");
        assertTrue(!VoxGlintOptionCatalog.macPerformance(BridgeQuality.Performance, true,
                Map.of("QualityPreset", "Performance", "HWRT", "0")),
                "Legacy renderer without VisualTier uses its original Performance defaults");
        assertTrue(!VoxGlintOptionCatalog.macPerformance(BridgeQuality.Cinematic, true, Map.of()),
                "Cinematic retains its own lighting preferences");

        Path file = tempDir.resolve("cinematic-overrides.txt");
        Files.deleteIfExists(file);
        BridgeGraphicsSettings settings = BridgeGraphicsSettings.read(file);
        settings.changeAll(Map.of(
                Setting.SHADOW_QUALITY, 4,
                Setting.GI_QUALITY, 4,
                Setting.REFLECTION_QUALITY, 4,
                Setting.SHADOW_RAYS, 16,
                Setting.HIGH_VISUAL_PROBE_TRACE_RESOLUTION, 16,
                Setting.CLOUD_RENDER_MODE, 2,
                Setting.FOG_GRID, 4,
                Setting.DYNAMIC_RANGE, 48
        ));
        BridgeGraphicsSettings reloaded = BridgeGraphicsSettings.read(file);
        assertEquals(4, reloaded.get(Setting.SHADOW_QUALITY), "shadowQuality=4 (@Cine)");
        assertEquals(4, reloaded.get(Setting.GI_QUALITY), "giQuality=4 (@Cine)");
        assertEquals(4, reloaded.get(Setting.REFLECTION_QUALITY), "reflectionQuality=4 (@Cine)");
        assertEquals(16, reloaded.get(Setting.SHADOW_RAYS), "shadowRays=16");
        assertEquals(16, reloaded.get(Setting.HIGH_VISUAL_PROBE_TRACE_RESOLUTION), "probeTraceRes=16");
        assertEquals(2, reloaded.get(Setting.CLOUD_RENDER_MODE), "cloudRenderMode=2 (Mode 3 Cinematic)");
        assertEquals(4, reloaded.get(Setting.FOG_GRID), "fogGrid=4 (@Cine)");
        assertEquals(48, reloaded.get(Setting.DYNAMIC_RANGE), "dynamicRange=48");
    }

    private static void verifyLegacyConfigFiles(Path tempDir) throws Exception {
        Path quality = tempDir.resolve("legacy-quality.txt");
        for (var entry : Map.ofEntries(
                Map.entry("0", BridgeQuality.Performance),
                Map.entry("1", BridgeQuality.Balanced),
                Map.entry("2", BridgeQuality.High),
                Map.entry("3", BridgeQuality.Ultra),
                Map.entry("4", BridgeQuality.High),
                Map.entry("Baseline", BridgeQuality.High),
                Map.entry("2K_HighVisual_40Plus", BridgeQuality.High),
                Map.entry("5", BridgeQuality.RasterHigh),
                Map.entry("RasterHigh", BridgeQuality.RasterHigh),
                Map.entry("raster-high", BridgeQuality.RasterHigh),
                Map.entry("Cinematic", BridgeQuality.Cinematic)).entrySet()) {
            Files.writeString(quality, "\uFEFF  " + entry.getKey() + "\r\n");
            assertEquals(entry.getValue(), BridgeQuality.read(quality), "legacy preset " + entry.getKey());
        }
        Files.writeString(quality, " 4\r\n", StandardCharsets.UTF_16);
        assertEquals(BridgeQuality.High, BridgeQuality.read(quality), "legacy UTF-16 preset");
        BridgeQuality.RasterHigh.save(quality);
        assertEquals("RasterHigh", Files.readString(quality).strip(), "RasterHigh persists by name");
        BridgeQuality.Cinematic.save(quality);
        assertEquals("Cinematic", Files.readString(quality).strip(), "Cinematic persists by name");
        BridgeQuality.Startup.save(quality);
        assertTrue(!Files.exists(quality), "Auto removes the explicit quality file");
        assertEquals(BridgeQuality.Startup, BridgeQuality.read(quality), "missing quality is Auto");

        Path graphics = tempDir.resolve("legacy-graphics.txt");
        String overrides = "exposureBias=21\r\nEXPOSUREBIAS=23\r\nexposureBias=999\r\nrenderScale=70\r\n";
        Files.writeString(graphics, "\uFEFF" + overrides);
        assertLegacyOverrides(graphics);
        Files.writeString(graphics, overrides, StandardCharsets.UTF_16);
        assertLegacyOverrides(graphics);
        BridgeGraphicsSettings loaded = BridgeGraphicsSettings.read(graphics);
        loaded.change(Setting.SHARPEN, 20);
        assertLegacyOverrides(graphics);
        assertEquals(20, BridgeGraphicsSettings.read(graphics).get(Setting.SHARPEN), "new override after migration");
    }

    private static void assertLegacyOverrides(Path graphics) {
        BridgeGraphicsSettings loaded = BridgeGraphicsSettings.read(graphics);
        assertEquals(23, loaded.get(Setting.EXPOSURE_BIAS), "last valid duplicate wins");
        assertEquals(70, loaded.get(Setting.RENDER_SCALE), "legacy render scale survives");
    }

    private static void verifyNewReleaseDefaults(Path tempDir) throws IOException {
        Path graphics = tempDir.resolve("upgrade-graphics.txt");
        Path clipmap = tempDir.resolve("upgrade-distant.json");
        Files.deleteIfExists(clipmap);

        Files.writeString(graphics, "upscaler=2\r\nrenderScale=70\r\n", StandardCharsets.UTF_16);
        assertReleaseGraphicsDefaults(BridgeGraphicsSettings.read(graphics), "0.28.2");
        assertEquals(FarTerrainSettings.DEFAULT, FarTerrainSettings.read(clipmap), "0.28.2 without distant configuration");

        Files.writeString(graphics, "\uFEFFexposureBias=24\r\nendShell=0\r\nlightingLod=9\r\n");
        var migrated = BridgeGraphicsSettings.read(graphics);
        assertReleaseGraphicsDefaults(migrated, "0.29.x");
        assertEquals(FarTerrainSettings.DEFAULT, FarTerrainSettings.read(clipmap), "0.29.x without distant configuration");

        migrated.changeAll(Map.of(Setting.LIGHTING_LOD, 0, Setting.END_SKY_FLASH, 0));
        var switchedOff = BridgeGraphicsSettings.read(graphics);
        assertEquals(0, switchedOff.get(Setting.LIGHTING_LOD), "explicit Lighting LOD off survives restart");
        assertEquals(0, switchedOff.get(Setting.END_SKY_FLASH), "explicit End Flash off survives restart");
        assertEquals(24, switchedOff.get(Setting.EXPOSURE_BIAS), "existing override survives both toggles");
        switchedOff.clearSettings(java.util.Set.of(Setting.LIGHTING_LOD, Setting.END_SKY_FLASH));
        assertReleaseGraphicsDefaults(BridgeGraphicsSettings.read(graphics), "reset to startup defaults");

        Files.writeString(clipmap, "{\"enabled\":false,\"radius\":96}");
        var partialClipmap = FarTerrainSettings.read(clipmap);
        assertTrue(!partialClipmap.enabled() && partialClipmap.autoLoad(), "preserve explicit distant terrain off");
        assertEquals(96, partialClipmap.radius(), "preserve configured radius");
        assertEquals(FarTerrainSettings.Quality.BALANCED, partialClipmap.quality(), "missing quality uses Balanced");

        Path engineDefaults = ROOT.resolve(Path.of("..", "ue-renderer", "Config", "DefaultEngine.ini"));
        if (Files.isRegularFile(engineDefaults)) {
            Properties defaults = new Properties();
            try (var input = Files.newBufferedReader(engineDefaults)) {
                defaults.load(input);
            }
            var terrain = FarTerrainSettings.DEFAULT;
            assertEquals("1", defaults.getProperty(Setting.LIGHTING_LOD.effectiveKey), "UE Lighting LOD startup state");
            assertEquals("1", defaults.getProperty(Setting.END_SKY_FLASH.effectiveKey), "UE End Flash startup state");
            assertEquals("1", defaults.getProperty("mcue.Clipmap.Enabled"), "UE distant terrain startup state");
            assertEquals("1", defaults.getProperty("mcue.Clipmap.AutoLoad"), "UE distant terrain automatic load");
            assertEquals(Integer.toString(terrain.radius()), defaults.getProperty("mcue.Clipmap.Radius"), "UE radius parity");
            assertEquals(Integer.toString(terrain.loadBudget().ordinal()), defaults.getProperty("mcue.Clipmap.LoadBudget"), "UE loading budget parity");
            assertEquals(Integer.toString(terrain.quality().ordinal()), defaults.getProperty("mcue.Clipmap.Quality"), "UE quality parity");
            assertEquals(Integer.toString(terrain.customDensityPercent()), defaults.getProperty("mcue.Clipmap.CustomDensityPercent"), "UE custom density parity");
            assertEquals(Integer.toString(terrain.customMaxVoxelSize()), defaults.getProperty("mcue.Clipmap.CustomMaxVoxelSize"), "UE custom voxel size parity");
        }
    }

    private static void assertReleaseGraphicsDefaults(BridgeGraphicsSettings settings, String origin) {
        assertEquals(0, settings.getOrDefault(Setting.VOXEL_GI, BridgeGraphicsSettings.DEFAULT_VOXEL_GI),
                origin + " software tracing defaults to Lumen");
        assertTrue(!settings.isOverridden(Setting.VOXEL_GI), origin + " leaves software tracing at its default");
        assertEquals(1, settings.getOrDefault(Setting.LIGHTING_LOD, BridgeGraphicsSettings.DEFAULT_LIGHTING_LOD),
                origin + " Lighting LOD defaults on");
        assertEquals(1, settings.getOrDefault(Setting.END_SKY_FLASH, BridgeGraphicsSettings.DEFAULT_END_SKY_FLASH),
                origin + " End Flash defaults on");
        assertTrue(!settings.isOverridden(Setting.LIGHTING_LOD) && !settings.isOverridden(Setting.END_SKY_FLASH),
                origin + " does not introduce fixed overrides");
    }

    private static void verifyInvalidProfiles(Path tempDir) throws Exception {
        Path path = tempDir.resolve("invalid-profile.properties");
        for (String content : new String[]{"quality=missing\n", "quality=High\nmalformed=\\u1\n"}) {
            Files.writeString(path, content);
            var graphics = new BridgeGraphicsSettings();
            try {
                VoxGlintProfiles.importProfile(path, graphics);
                throw new AssertionError("Invalid profile was accepted");
            } catch (IOException expected) {
                assertTrue(graphics.snapshot().isEmpty(), "invalid profile was rejected before edits");
            }
        }

        Properties props = new Properties();
        props.setProperty("disableRayTracing", "invalid");
        props.setProperty("connectedGlass", "invalid");
        props.setProperty("terrainAnisotropy", "999");
        BridgeSettings previous = BridgeSettings.DEFAULT.withDisableRayTracing(true)
                .withConnectedGlass(false).withTerrainAnisotropy(4);
        assertEquals(previous, BridgeSettings.decode(props, previous), "bad profile values preserve bridge settings");
    }

    private static void verifyValidationGuards(Path tempDir) throws Exception {
        Path file = tempDir.resolve("invalid-test.txt");
        Files.writeString(file, """
                aaMethod=3
                regionEdge=3
                megaLightSamples=3
                fogGrid=3
                renderScale=999
                renderResolution=200
                upscalerQuality=5
                hardwareLighting=3
                voxelGi=2
                highVisualShadows=3
                highVisualProbeTraceResolution=6
                highVisualRadianceProbeResolution=24
                cloudRenderMode=3
                waterP3=1
                puddleDepressions=2
                caveBrightness=140
                """);
        BridgeGraphicsSettings loaded = BridgeGraphicsSettings.read(file);
        assertEquals(FOLLOW, loaded.get(Setting.AA_METHOD), "reject aaMethod=3");
        assertEquals(FOLLOW, loaded.get(Setting.REGION_EDGE), "reject regionEdge=3");
        assertEquals(FOLLOW, loaded.get(Setting.MEGA_LIGHT_SAMPLES), "reject megaLightSamples=3");
        assertEquals(FOLLOW, loaded.get(Setting.FOG_GRID), "reject fogGrid=3");
        assertEquals(FOLLOW, loaded.get(Setting.RENDER_SCALE), "reject out-of-range renderScale");
        assertEquals(FOLLOW, loaded.get(Setting.RENDER_RESOLUTION), "reject renderResolution in 1..359");
        assertEquals(FOLLOW, loaded.get(Setting.UPSCALER_QUALITY), "reject upscalerQuality=5");
        assertEquals(FOLLOW, loaded.get(Setting.HARDWARE_LIGHTING), "reject hardwareLighting=3");
        assertEquals(FOLLOW, loaded.get(Setting.VOXEL_GI), "reject voxelGi=2");
        assertEquals(FOLLOW, loaded.get(Setting.HIGH_VISUAL_SHADOWS), "reject highVisualShadows=3");
        assertEquals(FOLLOW, loaded.get(Setting.HIGH_VISUAL_PROBE_TRACE_RESOLUTION), "reject probe trace res=6");
        assertEquals(FOLLOW, loaded.get(Setting.HIGH_VISUAL_RADIANCE_PROBE_RESOLUTION), "reject radiance probe res=24");
        assertEquals(FOLLOW, loaded.get(Setting.CLOUD_RENDER_MODE), "reject cloudRenderMode=3");
        assertEquals(1, loaded.get(Setting.WATER_P3), "accept waterP3=1");
        assertEquals(FOLLOW, loaded.get(Setting.PUDDLE_DEPRESSIONS), "reject puddleDepressions outside 0..1");
        assertEquals(140, loaded.get(Setting.CAVE_BRIGHTNESS), "accept caveBrightness=140");
    }

    private static void verifyClarityAndColorMath() {
        assertEquals(100, BridgeGraphicsSettings.absorptionFromClarity(100), "clarity 100 -> abs 100");
        assertEquals(50, BridgeGraphicsSettings.absorptionFromClarity(200), "clarity 200 -> abs 50");
        assertEquals(25, BridgeGraphicsSettings.absorptionFromClarity(400), "clarity 400 -> abs 25");
        assertEquals(200, BridgeGraphicsSettings.absorptionFromClarity(50), "clarity 50 -> abs 200");
        assertEquals(100, BridgeGraphicsSettings.clarityFromAbsorption(100), "abs 100 -> clarity 100");
        assertEquals(200, BridgeGraphicsSettings.clarityFromAbsorption(50), "abs 50 -> clarity 200");
        assertEquals(400, BridgeGraphicsSettings.clarityFromAbsorption(25), "abs 25 -> clarity 400");
        assertEquals(50, BridgeGraphicsSettings.clarityFromAbsorption(200), "abs 200 -> clarity 50");

        assertEquals(0, VoxGlintOptionCatalog.inferColorStyle(100, 100, 6500), "natural preset");
        assertEquals(1, VoxGlintOptionCatalog.inferColorStyle(106, 106, 7100), "cinematic warm preset");
        assertEquals(2, VoxGlintOptionCatalog.inferColorStyle(118, 104, 6400), "vibrant preset");
        assertEquals(3, VoxGlintOptionCatalog.inferColorStyle(94, 112, 5900), "cool contrast preset");
        assertEquals(-1, VoxGlintOptionCatalog.inferColorStyle(110, 100, 6500), "custom color");
    }

    private static void verifyBridgeSettingsBackwardCompat(Path tempDir) throws Exception {
        Path legacy = tempDir.resolve("legacy-settings.properties");
        Files.writeString(legacy, """
                hudMaxFps=144
                debugPanel=off
                gradientNormals=on
                reliefStrengthPercent=120
                """);
        BridgeSettings readLegacy = BridgeSettings.read(legacy);
        assertEquals(BridgeSettings.Toggle.OFF, readLegacy.debugPanel(), "legacy debugPanel");
        assertEquals(BridgeSettings.Toggle.ON, readLegacy.gradientNormals(), "legacy gradientNormals");
        assertEquals(120, readLegacy.relief().strengthPercent(), "legacy relief strength");
        assertTrue(readLegacy.connectedGlass(), "legacy defaults connectedGlass to true");
        assertTrue(!readLegacy.cullInnerLeaves(), "legacy defaults cullInnerLeaves to false");
        assertTrue(!readLegacy.disableRayTracing(), "legacy defaults disableRayTracing to false");
        assertEquals(BridgeSettings.TerrainFiltering.ANISOTROPIC, readLegacy.terrainFiltering(),
                "legacy defaults terrainFiltering to ANISOTROPIC");
        assertEquals(8, readLegacy.terrainAnisotropy(), "legacy defaults terrainAnisotropy to 8");

        BridgeSettings updated = new BridgeSettings(readLegacy.debugPanel(),
                readLegacy.gradientNormals(), readLegacy.relief(), false, true, true,
                BridgeSettings.TerrainFiltering.RGSS, 4);
        updated.save(legacy);
        assertTrue(!Files.readString(legacy).contains("hudMaxFps="), "retired HUD cap is omitted when saving");
        BridgeSettings reloaded = BridgeSettings.read(legacy);
        assertTrue(!reloaded.connectedGlass(), "connectedGlass false persists");
        assertTrue(reloaded.cullInnerLeaves(), "cullInnerLeaves true persists");
        assertTrue(reloaded.disableRayTracing(), "disableRayTracing true persists");
        assertEquals(BridgeSettings.TerrainFiltering.RGSS, reloaded.terrainFiltering(), "terrainFiltering persists");
        assertEquals(4, reloaded.terrainAnisotropy(), "terrainAnisotropy persists");

        Path invalidFiltering = tempDir.resolve("invalid-filtering.properties");
        Files.writeString(invalidFiltering, """
                terrainFiltering=bogus
                terrainAnisotropy=16
                """);
        BridgeSettings sanitized = BridgeSettings.read(invalidFiltering);
        assertEquals(BridgeSettings.TerrainFiltering.ANISOTROPIC, sanitized.terrainFiltering(),
                "invalid terrainFiltering falls back to ANISOTROPIC");
        assertEquals(8, sanitized.terrainAnisotropy(), "invalid terrainAnisotropy falls back to 8");
    }

    private static void verifySodiumClassMatching() {
        assertTrue(SodiumCompat.isSodiumVideoScreenClassName("net.caffeinemc.mods.sodium.client.gui.SodiumOptionsGUI"),
                "match modern SodiumOptionsGUI");
        assertTrue(SodiumCompat.isSodiumVideoScreenClassName("net.caffeinemc.mods.sodium.client.gui.SodiumConfigScreen"),
                "match SodiumConfigScreen");
        assertTrue(SodiumCompat.isSodiumVideoScreenClassName("me.jellysquid.mods.sodium.client.gui.SodiumOptionsGUI"),
                "match legacy SodiumOptionsGUI");
        assertTrue(!SodiumCompat.isSodiumVideoScreenClassName("net.caffeinemc.mods.sodium.client.gui.PromptScreen"),
                "exclude PromptScreen");
        assertTrue(!SodiumCompat.isSodiumVideoScreenClassName("net.minecraft.client.gui.screens.options.VideoSettingsScreen"),
                "exclude vanilla VideoSettingsScreen");
    }

    private static void verifyFarTerrainSettings(Path tempDir) throws Exception {
        Path file = tempDir.resolve("clipmap-settings-test.json");
        Files.deleteIfExists(file);
        var defaults = FarTerrainSettings.read(file);
        assertTrue(defaults.enabled() && defaults.autoLoad(), "distant terrain and automatic load default on");
        assertEquals(128, defaults.radius(), "default distant radius");
        assertTrue(!defaults.generateUnexplored() && !defaults.cacheMultiplayer(), "new installs are read-only");
        Files.writeString(file, "{\"enabled\":true,\"autoLoad\":true}");
        assertEquals(defaults, FarTerrainSettings.read(file), "legacy auto-load is not permission to generate or record");
        Files.writeString(file, "{\"generateUnexplored\":\"true\",\"cacheMultiplayer\":1}");
        assertEquals(defaults, FarTerrainSettings.read(file), "wrong types never grant storage permission");
        var storage = defaults.withGeneration(true).withMultiplayerCache(true);
        assertEquals(defaults.encode(), storage.encode(), "local permissions are excluded from renderer settings");
        storage.withRadius(224).withQuality(FarTerrainSettings.Quality.HIGH).withSource(FarTerrainSettings.Source.DH)
                .withEnabled(false).withAutoLoad(false).save(file);
        var restored = FarTerrainSettings.read(file);
        assertTrue(restored.generateUnexplored() && restored.cacheMultiplayer(), "persist explicit settings across edits");
        assertTrue(!restored.allowsGeneration() && !restored.allowsCache(true), "disabled terrain stops writes");

        int[] density = {75, 100, 150, 200};
        int[] voxel = {16, 16, 8, 4};
        for (int i = 0; i < density.length; i++) {
            var preset = defaults.withQuality(FarTerrainSettings.Quality.values()[i]);
            assertEquals(density[i], preset.densityPercent(), "distant quality density " + i);
            assertEquals(voxel[i], preset.maxVoxelSize(), "distant quality voxel size " + i);
        }
        var custom = defaults.withEnabled(false).withAutoLoad(false).withRadius(498)
                .withLoadBudget(FarTerrainSettings.LoadBudget.FAST)
                .withQuality(FarTerrainSettings.Quality.CUSTOM).withCustomDensityPercent(155).withCustomMaxVoxelSize(8);
        custom.save(file);
        assertEquals(custom, FarTerrainSettings.read(file), "distant terrain JSON round trip");
        var wire = custom.encode();
        assertEquals(BridgeWire.CLIPMAP_SETTINGS_BYTES + 1, wire.getInt(), "distant terrain frame length");
        assertEquals(BridgeWire.CLIPMAP_SETTINGS, Byte.toUnsignedInt(wire.get()), "distant terrain message type");
        assertEquals(0, Byte.toUnsignedInt(wire.get()), "distant terrain disabled flags");
        assertEquals(496, Short.toUnsignedInt(wire.getShort()), "distant terrain stepped radius");
        assertEquals(2, Byte.toUnsignedInt(wire.get()), "distant terrain fast budget");
        assertEquals(4, Byte.toUnsignedInt(wire.get()), "distant terrain custom quality");
        assertEquals(155, Short.toUnsignedInt(wire.getShort()), "distant terrain custom detail");
        assertEquals(8, Byte.toUnsignedInt(wire.get()), "distant terrain custom voxel size");
        assertTrue(!wire.hasRemaining(), "distant terrain exact payload size");
        assertTrue(custom.withRadius(512).hasLargeHighDetailLayout(), "distant terrain high detail warning at 512");
        assertTrue(custom.withRadius(240).hasLargeHighDetailLayout(), "distant terrain high detail warning at 240");
        assertTrue(!custom.withRadius(128).hasLargeHighDetailLayout(), "no large-layout warning at 128");

        Files.writeString(file, """
                {"enabled":"false","autoLoad":false,"radius":-200,"quality":"invalid",
                 "customDensityPercent":5,"customMaxVoxelSize":12}
                """);
        var sanitized = FarTerrainSettings.read(file);
        assertTrue(sanitized.enabled() && !sanitized.autoLoad(), "distant terrain JSON boolean validation");
        assertEquals(32, sanitized.radius(), "distant terrain lower radius limit");
        assertEquals(FarTerrainSettings.Quality.BALANCED, sanitized.quality(), "unknown distant terrain quality fallback");
        assertEquals(50, sanitized.customDensityPercent(), "distant terrain density limit");
        assertEquals(16, sanitized.customMaxVoxelSize(), "distant terrain voxel size fallback");

        Files.writeString(file, """
                {"radius":96,"quality":"ultra","requestedNearRd":24,"executionPolicy":"GameMode"}
                """);
        var capture = FarTerrainSettings.read(file).withLoadBudget(FarTerrainSettings.LoadBudget.FAST);
        capture.save(file);
        assertEquals(capture, FarTerrainSettings.read(file), "capture request survives a distant terrain UI edit");
        assertEquals(24, capture.contractRequest(16, 0, null).nearRd(), "JSON intent wins over Minecraft option");
        assertEquals(0, capture.contractRequest(16, 0, null).strictMaxVoxel(), "GameMode does not select a strict external read detail");
        var request = capture.contractRequest(16, 32, FarTerrainSettings.ExecutionPolicy.STRICT_CAPTURE_MODE);
        assertEquals(4, request.strictMaxVoxel(), "Client CLI strict policy forwards the same requested max voxel to external providers");
        var contract = request.encode(19);
        assertEquals(13, contract.getInt(), "LOD contract frame length");
        assertEquals(46, Byte.toUnsignedInt(contract.get()), "LOD request wire type");
        assertEquals(19, contract.getInt(), "LOD world epoch");
        assertEquals(1, Byte.toUnsignedInt(contract.get()), "strict policy");
        assertEquals(32, Byte.toUnsignedInt(contract.get()), "CLI near intent wins over JSON");
        assertEquals(96, Short.toUnsignedInt(contract.getShort()), "requested radius");
        assertEquals(200, Short.toUnsignedInt(contract.getShort()), "Ultra requested density");
        assertEquals(4, Byte.toUnsignedInt(contract.get()), "Ultra requested max voxel");
        assertEquals(10, Byte.toUnsignedInt(contract.get()), "both request sources indicate client CLI");
        assertTrue(!contract.hasRemaining(), "LOD request exact payload size");
    }

    private static void verifyCppParity() throws Exception {
        Path cpp = ROOT.resolve(Path.of("..", "ue-renderer", "Source", "MinecraftUEViewer", "Private", "BridgeQuality.cpp"))
                .toAbsolutePath().normalize();
        if (!Files.isRegularFile(cpp)) {
            return;
        }
        String src = Files.readString(cpp);
        int start = src.indexOf("DetailSpecs[]");
        int end = src.indexOf("};", start);
        assertTrue(start > 0 && end > start, "found DetailSpecs in BridgeQuality.cpp");
        String block = src.substring(start, end);

        record Range(int min, int max) {}
        Map<String, Range> cppSpecs = new HashMap<>();
        Matcher m = CPP_SPEC.matcher(block);
        while (m.find()) {
            cppSpecs.put(m.group(1), new Range(Integer.parseInt(m.group(2)), Integer.parseInt(m.group(3))));
        }
        assertEquals(Setting.values().length, cppSpecs.size(), "Java/C++ setting count parity");
        for (Setting setting : Setting.values()) {
            Range r = cppSpecs.get(setting.key);
            if (r == null) {
                throw new AssertionError("Missing C++ DetailSpec for Java key: " + setting.key);
            }
            assertEquals(r.min(), setting.min, "min mismatch for " + setting.key);
            assertEquals(r.max(), setting.max, "max mismatch for " + setting.key);
        }
    }

    private static void verifyUiCatalogCoverage() throws Exception {
        Path catalog = ROOT.resolve("src/main/java/dev/minecraftue/bridge/VoxGlintOptionCatalog.java")
                .toAbsolutePath().normalize();
        if (!Files.isRegularFile(catalog)) {
            return;
        }
        String src = Files.readString(catalog);
        for (Setting setting : Setting.values()) {
            if (setting == Setting.PHOTO_TRIGGER) {
                continue;
            }
            Pattern ref = Pattern.compile("\\bSetting\\." + Pattern.quote(setting.name()) + "\\b");
            assertTrue(ref.matcher(src).find(), "VoxGlintOptionCatalog must expose Setting." + setting.name());
        }
    }

    private static void assertTrue(boolean cond, String msg) {
        if (!cond) throw new AssertionError("Assertion failed: " + msg);
    }

    private static void assertEquals(Object expected, Object actual, String msg) {
        if (!java.util.Objects.equals(expected, actual)) {
            throw new AssertionError(msg + ": expected=" + expected + ", actual=" + actual);
        }
    }
}
