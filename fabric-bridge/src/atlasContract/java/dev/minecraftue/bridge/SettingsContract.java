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
    private static final Pattern CPP_SPEC = Pattern.compile(
            "\\{TEXT\\(\"([^\"]+)\"\\),\\s*[A-Za-z0-9_]+,\\s*(-?\\d+),\\s*(-?\\d+)\\}");

    public static void main(String[] args) throws Exception {
        Path tempDir = args.length > 0 ? Path.of(args[0]) : Files.createTempDirectory("voxglint-settings-test-");
        Files.createDirectories(tempDir);

        verifyDomainSeparationAndPersistence(tempDir);
        verifyFrameGenerationAndCloudPresetOverrides(tempDir);
        verifyRenderingPathAndShadowOverrides(tempDir);
        verifyRenderResolutionAndWindowResize(tempDir);
        verifyCinematicAndPresetMapping(tempDir);
        verifyLegacyConfigFiles(tempDir);
        verifyNewReleaseDefaults(tempDir);
        verifyInvalidProfiles(tempDir);
        verifyValidationGuards(tempDir);
        verifyClarityAndColorMath();
        verifyBridgeSettingsBackwardCompat(tempDir);
        verifyFarTerrainSettings(tempDir);
        verifySodiumClassMatching();
        verifyCppParity();
        verifyUiCatalogCoverage();

        System.out.println("SettingsContract OK (" + Setting.values().length + " graphics settings verified)");
    }

    private static void verifyDomainSeparationAndPersistence(Path tempDir) throws Exception {
        Path file = tempDir.resolve("graphics-test.txt");
        Files.deleteIfExists(file);

        BridgeGraphicsSettings settings = BridgeGraphicsSettings.read(file);
        assertEquals(0, settings.getOrDefault(Setting.GLASS_LIGHTING, 0), "glassLighting defaults off");
        assertEquals(0, settings.getOrDefault(Setting.PUDDLE_DEPRESSIONS, 0), "puddleDepressions defaults off for old settings");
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
        var preferenceOverrides = Map.of(Setting.END_SHELL, 0, Setting.END_AUTO_SHELL_RADIUS, 0,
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
        preferenceOverrides.forEach((setting, value) -> assertEquals(value, reloaded.get(setting), setting + " roundtrip"));
        assertEquals(1, reloaded.get(Setting.PHOTO_TRIGGER), "photoTrigger roundtrip");
        assertTrue(reloaded.hasQualityOrExpertOverrides(), "hasQualityOrExpertOverrides before clear");

        // Switching total quality preset must clear QUALITY & EXPERT overrides while preserving PREFERENCE & SYSTEM!
        reloaded.clearQualityOverrides();
        BridgeGraphicsSettings afterPresetSwitch = BridgeGraphicsSettings.read(file);
        assertEquals(FOLLOW, afterPresetSwitch.get(Setting.RENDER_SCALE), "renderScale cleared");
        assertEquals(FOLLOW, afterPresetSwitch.get(Setting.SHADOW_QUALITY), "shadowQuality cleared");
        assertEquals(FOLLOW, afterPresetSwitch.get(Setting.GLASS_LIGHTING), "glassLighting cleared");
        assertEquals(FOLLOW, afterPresetSwitch.get(Setting.REGION_EDGE), "regionEdge cleared");
        assertEquals(24, afterPresetSwitch.get(Setting.EXPOSURE_BIAS), "exposureBias kept");
        assertEquals(150, afterPresetSwitch.get(Setting.CAVE_BRIGHTNESS), "caveBrightness kept");
        assertEquals(50, afterPresetSwitch.get(Setting.WATER_ABSORPTION), "waterAbsorption kept");
        assertEquals(1, afterPresetSwitch.get(Setting.PUDDLE_DEPRESSIONS), "puddleDepressions kept across presets");
        assertEquals(1, afterPresetSwitch.get(Setting.SHOW_UE_FPS), "showUeFps kept across presets");
        preferenceOverrides.forEach((setting, value) -> assertEquals(value, afterPresetSwitch.get(setting), setting + " kept across presets"));
        assertEquals(60, afterPresetSwitch.get(Setting.BLOOM_INTENSITY), "bloomIntensity kept");
        assertEquals(118, afterPresetSwitch.get(Setting.SATURATION), "saturation kept");
        assertEquals(3840, afterPresetSwitch.get(Setting.PHOTO_LONG_EDGE), "photoLongEdge kept");
        assertEquals(1, afterPresetSwitch.get(Setting.PHOTO_TRIGGER), "photoTrigger kept");
        assertTrue(!afterPresetSwitch.hasQualityOrExpertOverrides(), "no quality overrides after clear");

        afterPresetSwitch.change(Setting.PUDDLE_DEPRESSIONS, 0);
        assertEquals(0, BridgeGraphicsSettings.read(file).get(Setting.PUDDLE_DEPRESSIONS), "puddleDepressions off roundtrip");

        // Reset all user settings keeps SYSTEM photo trigger so UE won't refire old triggers.
        afterPresetSwitch.resetAllUserSettings();
        BridgeGraphicsSettings afterResetAll = BridgeGraphicsSettings.read(file);
        assertEquals(FOLLOW, afterResetAll.get(Setting.EXPOSURE_BIAS), "exposureBias reset");
        assertEquals(FOLLOW, afterResetAll.get(Setting.CAVE_BRIGHTNESS), "caveBrightness reset");
        assertEquals(FOLLOW, afterResetAll.get(Setting.PUDDLE_DEPRESSIONS), "puddleDepressions reset to default");
        assertEquals(FOLLOW, afterResetAll.get(Setting.SHOW_UE_FPS), "showUeFps reset to default");
        preferenceOverrides.keySet().forEach(setting -> assertEquals(FOLLOW, afterResetAll.get(setting), setting + " reset to default"));
        assertEquals(1, afterResetAll.get(Setting.PHOTO_TRIGGER), "photoTrigger preserved on resetAll");
    }

    private static void verifyFrameGenerationAndCloudPresetOverrides(Path tempDir) throws Exception {
        Path file = tempDir.resolve("preset-overrides.txt");
        Files.deleteIfExists(file);
        for (var override : Map.of(Setting.FRAME_GEN_MULTIPLIER, 2, Setting.CLOUD_RENDER_MODE, 1).entrySet()) {
            BridgeGraphicsSettings settings = BridgeGraphicsSettings.read(file);
            settings.change(override.getKey(), override.getValue());
            BridgeGraphicsSettings reloaded = BridgeGraphicsSettings.read(file);
            assertTrue(reloaded.hasQualityOrExpertOverrides(), override.getKey() + " makes the preset custom");
            reloaded.clearQualityOverrides();
            assertTrue(!BridgeGraphicsSettings.read(file).hasQualityOrExpertOverrides(),
                    override.getKey() + " follows the newly selected preset");
        }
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
        assertEquals(2, reloaded.get(Setting.HARDWARE_LIGHTING), "software Lumen render path roundtrip");
        assertEquals(0, reloaded.get(Setting.REFLECTION_HARDWARE_TRACING), "reflection tracing mode roundtrip");
        assertEquals(2, reloaded.get(Setting.HIGH_VISUAL_GI), "highVisualGi Hit Lighting roundtrip");
        assertEquals(1, reloaded.get(Setting.HIGH_VISUAL_SHADOWS), "highVisualShadows Tuned VSM roundtrip");
        assertEquals(128, reloaded.get(Setting.HIGH_VISUAL_CSM_DISTANCE), "highVisualCsmDistance roundtrip");
        assertEquals(3, reloaded.get(Setting.HIGH_VISUAL_CSM_CASCADES), "highVisualCsmCascades roundtrip");
        assertEquals(2048, reloaded.get(Setting.HIGH_VISUAL_CSM_RESOLUTION), "highVisualCsmResolution roundtrip");
        assertEquals(16, reloaded.get(Setting.HIGH_VISUAL_PROBE_DOWNSAMPLE), "highVisualProbeDownsample roundtrip");
        assertEquals(128, reloaded.get(Setting.HIGH_VISUAL_RADIANCE_BUDGET), "highVisualRadianceBudget roundtrip");
        assertEquals(1, reloaded.get(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG), "highVisualOneFrameThreadLag roundtrip");
        assertTrue(reloaded.hasQualityOrExpertOverrides(), "render path & shadow overrides mark preset custom");

        reloaded.clearQualityOverrides();
        BridgeGraphicsSettings cleared = BridgeGraphicsSettings.read(file);
        assertEquals(FOLLOW, cleared.get(Setting.HARDWARE_LIGHTING), "hardwareLighting cleared on preset switch");
        assertEquals(FOLLOW, cleared.get(Setting.HIGH_VISUAL_SHADOWS), "highVisualShadows cleared on preset switch");
        assertEquals(FOLLOW, cleared.get(Setting.HIGH_VISUAL_ONE_FRAME_THREAD_LAG), "expert lag cleared on preset switch");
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
        assertEquals(5, VoxGlintOptionCatalog.presetIndex(BridgeQuality.Startup), "Auto index");
        assertEquals(BridgeQuality.Cinematic, VoxGlintOptionCatalog.presetFromIndex(4), "index 4 -> Cinematic");
        assertEquals(BridgeQuality.Startup, VoxGlintOptionCatalog.presetFromIndex(5), "index 5 -> Auto");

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
        for (var entry : Map.of(
                "0", BridgeQuality.Performance,
                "1", BridgeQuality.Balanced,
                "2", BridgeQuality.High,
                "3", BridgeQuality.Ultra,
                "4", BridgeQuality.High,
                "Baseline", BridgeQuality.High,
                "2K_HighVisual_40Plus", BridgeQuality.High,
                "Cinematic", BridgeQuality.Cinematic).entrySet()) {
            Files.writeString(quality, "\uFEFF  " + entry.getKey() + "\r\n");
            assertEquals(entry.getValue(), BridgeQuality.read(quality), "legacy preset " + entry.getKey());
        }
        Files.writeString(quality, " 4\r\n", StandardCharsets.UTF_16);
        assertEquals(BridgeQuality.High, BridgeQuality.read(quality), "legacy UTF-16 preset");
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

        Path engineDefaults = Path.of("..", "ue-renderer", "Config", "DefaultEngine.ini");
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
        props.setProperty("hudMaxFps", "999");
        BridgeSettings previous = BridgeSettings.DEFAULT.withDisableRayTracing(true)
                .withConnectedGlass(false).withHudMaxFps(90);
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
        assertEquals(144, readLegacy.hudMaxFps(), "legacy hudMaxFps");
        assertEquals(BridgeSettings.Toggle.OFF, readLegacy.debugPanel(), "legacy debugPanel");
        assertEquals(BridgeSettings.Toggle.ON, readLegacy.gradientNormals(), "legacy gradientNormals");
        assertEquals(120, readLegacy.relief().strengthPercent(), "legacy relief strength");
        assertTrue(readLegacy.connectedGlass(), "legacy defaults connectedGlass to true");
        assertTrue(!readLegacy.cullInnerLeaves(), "legacy defaults cullInnerLeaves to false");
        assertTrue(!readLegacy.disableRayTracing(), "legacy defaults disableRayTracing to false");
        assertEquals(BridgeSettings.TerrainFiltering.ANISOTROPIC, readLegacy.terrainFiltering(),
                "legacy defaults terrainFiltering to ANISOTROPIC");
        assertEquals(8, readLegacy.terrainAnisotropy(), "legacy defaults terrainAnisotropy to 8");

        BridgeSettings updated = new BridgeSettings(readLegacy.hudMaxFps(), readLegacy.debugPanel(),
                readLegacy.gradientNormals(), readLegacy.relief(), false, true, true,
                BridgeSettings.TerrainFiltering.RGSS, 4);
        updated.save(legacy);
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
    }

    private static void verifyCppParity() throws Exception {
        Path cpp = Path.of("..", "ue-renderer", "Source", "MinecraftUEViewer", "Private", "BridgeQuality.cpp")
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
        Path catalog = Path.of("src", "main", "java", "dev", "minecraftue", "bridge", "VoxGlintOptionCatalog.java")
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
