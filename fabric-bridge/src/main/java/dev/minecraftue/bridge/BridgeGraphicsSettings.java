package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import org.slf4j.Logger;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.EnumMap;
import java.util.EnumSet;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

final class BridgeGraphicsSettings {
    private static final Logger LOGGER = LogUtils.getLogger();
    static final String FILE_NAME = "minecraftue-graphics.txt";
    private static final String PHOTO_DIR_FILE = "minecraftue-photo-dir.txt";
    private static final Map<String, String> NO_RENDERER = Map.of();
    static final int FOLLOW = -1;
    static final int DEFAULT_VOXEL_GI = 0;
    static final int DEFAULT_LIGHTING_LOD = 1;
    static final int DEFAULT_END_SKY_FLASH = 1;

    enum Domain {
        QUALITY,
        PREFERENCE,
        EXPERT,
        SYSTEM
    }

    enum Setting {
        // --- Display & Upscaling ---
        UPSCALER("upscaler", "Upscaler", 1, 3, Domain.QUALITY),
        UPSCALER_QUALITY("upscalerQuality", "UpscalerQuality", 0, 4, Domain.QUALITY),
        FRAME_GEN_BACKEND("frameGenBackend", "FrameGenBackend", 1, 3, Domain.PREFERENCE),
        FRAME_GEN_MULTIPLIER("frameGenMultiplier", "FrameGenMultiplier", 0, 8, Domain.QUALITY),
        RENDER_SCALE("renderScale", "r.ScreenPercentage", 33, 150, Domain.QUALITY),
        RENDER_RESOLUTION("renderResolution", "RenderInput", 0, 2160, Domain.QUALITY),
        HISTORY_SCALE("historyScale", "r.TSR.History.ScreenPercentage", 100, 200, Domain.EXPERT),
        AA_METHOD("aaMethod", "r.AntiAliasingMethod", 0, 4, Domain.QUALITY),
        DYNAMIC_RES("dynamicRes", "r.DynamicRes.OperationMode", 0, 1, Domain.QUALITY),
        DYNAMIC_RES_TARGET_FPS("dynamicResTargetFps", "r.DynamicRes.FrameTimeBudget", 30, 240, Domain.QUALITY),
        SHARPEN("sharpen", "r.Tonemapper.Sharpen", 0, 200, Domain.PREFERENCE),
        HDR_OUTPUT("hdrOutput", "HdrOutput", 0, 2, Domain.PREFERENCE),
        HDR_PEAK_NITS("hdrPeakNits", "HdrPeakNits", 0, 10000, Domain.PREFERENCE),
        HDR_PAPER_WHITE_NITS("hdrPaperWhiteNits", "HdrPaperWhiteNits", 80, 500, Domain.PREFERENCE),
        HDR_UI_NITS("hdrUiNits", "HdrUiNits", 80, 500, Domain.PREFERENCE),

        // --- Lighting & Shadows ---
        SHADOW_QUALITY("shadowQuality", "sg.ShadowQuality", 1, 4, Domain.QUALITY),
        GI_QUALITY("giQuality", "sg.GlobalIlluminationQuality", 1, 4, Domain.QUALITY),
        REFLECTION_QUALITY("reflectionQuality", "sg.ReflectionQuality", 1, 4, Domain.QUALITY),
        SHADOW_RAYS("shadowRays", "r.Shadow.Virtual.SMRT.RayCountDirectional", 1, 16, Domain.QUALITY),
        CONTACT_SHADOWS("contactShadows", "mcue.Shadows.ContactLength", 0, 1, Domain.QUALITY),
        SUN_SHADOW_SMOOTH("sunShadowSmooth", "SunShadowSmooth", 0, 1, Domain.QUALITY),
        HARDWARE_LIGHTING("hardwareLighting", "HWRT", 0, 2, Domain.QUALITY),
        VOXEL_GI("voxelGi", "VoxelGi", 0, 1, Domain.QUALITY),
        HARDWARE_GI("hardwareGi", "HardGi", 0, 1, Domain.QUALITY),
        HARDWARE_REFLECTIONS("hardwareReflections", "HardReflections", 0, 1, Domain.QUALITY),
        REFLECTION_HARDWARE_TRACING("reflectionHardwareTracing", "r.Lumen.Reflections.HardwareRayTracing", 0, 1, Domain.QUALITY),
        TRANSLUCENCY_REFLECTIONS("translucencyReflections", "TranslucencyReflections", 0, 1, Domain.QUALITY),
        REFLECTION_BOUNCES("reflectionBounces", "r.Lumen.Reflections.MaxBounces", 1, 8, Domain.QUALITY),
        REFLECTION_ROUGHNESS("reflectionRoughness", "r.Lumen.Reflections.MaxRoughnessToTrace", 0, 100, Domain.QUALITY),
        REFLECTION_SCREEN_TRACES("reflectionScreenTraces", "r.Lumen.Reflections.ScreenTraces", 0, 1, Domain.QUALITY),
        DIRECTIONAL_SHADOWS("directionalShadows", "DirectionalRayShadows", 0, 1, Domain.QUALITY),
        MEGA_LIGHTS("megaLights", "MegaLights", 0, 1, Domain.QUALITY),
        LIGHTING_LOD("lightingLod", "mcue.LightingLod.Enabled", 0, 1, Domain.PREFERENCE),
        MEGA_LIGHT_SAMPLES("megaLightSamples", "r.MegaLights.NumSamplesPerPixel", 1, 4, Domain.EXPERT),
        MEGA_LIGHT_BUDGET("megaLightBudget", "mcue.PointLights.Max", 0, 2048, Domain.EXPERT),
        FALLBACK_LIGHT_BUDGET("fallbackLightBudget", "mcue.PointLights.FallbackMax", 0, 128, Domain.EXPERT),
        BLOCK_LIGHT_INTENSITY("blockLightIntensity", "BlockLightIntensity", 25, 250, Domain.PREFERENCE),
        COLORED_LIGHT_STRENGTH("coloredLightStrength", "ColoredLightStrength", 0, 250, Domain.PREFERENCE),
        // Missing = follow the renderer preset. Preserve legacy 0 (off) and 1 (physical).
        GLASS_LIGHTING("glassLighting", "mcue.Glass.Lighting", 0, 3, Domain.PREFERENCE),
        HIGH_VISUAL_GI("highVisualGi", "r.Lumen.ScreenProbeGather.HardwareRayTracing", 0, 2, Domain.QUALITY),
        HIGH_VISUAL_SHADOWS("highVisualShadows", "r.Shadow.Virtual.Enable", 0, 2, Domain.QUALITY),
        HIGH_VISUAL_PROBE_DOWNSAMPLE("highVisualProbeDownsample", "r.Lumen.ScreenProbeGather.DownsampleFactor", 8, 64, Domain.QUALITY),
        HIGH_VISUAL_RADIANCE_BUDGET("highVisualRadianceBudget", "r.Lumen.ScreenProbeGather.RadianceCache.NumProbesToTraceBudget", 16, 350, Domain.QUALITY),
        HIGH_VISUAL_RADIANCE_PROBE_RESOLUTION("highVisualRadianceProbeResolution", "r.Lumen.ScreenProbeGather.RadianceCache.ProbeResolution", 16, 32, Domain.QUALITY),
        HIGH_VISUAL_REFLECTION_DOWNSAMPLE("highVisualReflectionDownsample", "r.Lumen.Reflections.DownsampleFactor", 1, 2, Domain.QUALITY),
        HIGH_VISUAL_WATER_REFLECTION_DOWNSAMPLE("highVisualWaterReflectionDownsample", "r.Water.SingleLayer.Reflection.DownsampleFactor", 1, 2, Domain.QUALITY),
        HIGH_VISUAL_REFLECTION_HIT_FALLBACK("highVisualReflectionHitFallback", "r.Lumen.Reflections.HardwareRayTracing.HitLighting", 0, 1, Domain.QUALITY),
        HIGH_VISUAL_LOCAL_SHADOW_RANGE("highVisualLocalShadowRange", "HighVisualLocalShadowRange", 8, 80, Domain.QUALITY),
        HIGH_VISUAL_OPAQUE_FOLIAGE("highVisualOpaqueFoliage", "mcue.HighVisual.OpaqueRayFoliage", 0, 1, Domain.EXPERT),
        HIGH_VISUAL_CSM_DISTANCE("highVisualCsmDistance", "HighVisualCsmDistanceBlocks", 48, 160, Domain.QUALITY),
        HIGH_VISUAL_CSM_CASCADES("highVisualCsmCascades", "r.Shadow.CSM.MaxCascades", 3, 4, Domain.QUALITY),
        HIGH_VISUAL_CSM_RESOLUTION("highVisualCsmResolution", "r.Shadow.MaxCSMResolution", 1024, 4096, Domain.QUALITY),
        HIGH_VISUAL_PROBE_INTEGRATE_DOWNSAMPLE("highVisualProbeIntegrateDownsample", "r.Lumen.ScreenProbeGather.IntegrateDownsampleFactor", 1, 2, Domain.QUALITY),
        HIGH_VISUAL_PROBE_TRACE_RESOLUTION("highVisualProbeTraceResolution", "r.Lumen.ScreenProbeGather.TracingOctahedronResolution", 4, 16, Domain.QUALITY),
        HIGH_VISUAL_WATER_REFLECTION_CHECKERBOARD("highVisualWaterReflectionCheckerboard", "r.Water.SingleLayer.Reflection.DownsampleCheckerboard", 0, 1, Domain.QUALITY),
        HIGH_VISUAL_WATER_REFLECTION_DENOISING("highVisualWaterReflectionDenoising", "r.Water.SingleLayer.Reflection.Denoising", 0, 1, Domain.QUALITY),
        HIGH_VISUAL_REFLECTION_ASYNC("highVisualReflectionAsync", "r.Lumen.Reflections.AsyncCompute", 0, 1, Domain.QUALITY),
        HIGH_VISUAL_ONE_FRAME_THREAD_LAG("highVisualOneFrameThreadLag", "mcue.FrameSyncMode", 0, 2, Domain.EXPERT),
        HIGH_VISUAL_SHADOW_PAGE_CULL("highVisualShadowPageCull", "mcue.Shadows.CsmCullTerrainPages", 0, 1, Domain.QUALITY),

        // --- Sky, Atmosphere & Weather ---
        CLOUD_BACKEND("cloudBackend", "r.VoxGlint.CloudBackend", 0, 1, Domain.PREFERENCE),
        WEATHER_BACKEND("weatherBackend", "r.VoxGlint.WeatherBackend", 0, 1, Domain.PREFERENCE),
        CLOUD_RENDER_MODE("cloudRenderMode", "r.VolumetricRenderTarget.Mode", 0, 2, Domain.QUALITY),
        CLOUD_SCALE("cloudScale", "CloudSamples", 0, 100, Domain.QUALITY),
        CLOUD_COVERAGE("cloudCoverage", "mcue.Clouds.Coverage", 0, 100, Domain.PREFERENCE),
        LOCAL_CLOUDS("localClouds", "mcue.Clouds.Local", 0, 1, Domain.PREFERENCE),
        CLOUD_LAYERS("cloudLayers", "CloudLayers", 1, 3, Domain.QUALITY),
        CLOUD_SHADOWS("cloudShadows", "CloudShadows", 0, 1, Domain.QUALITY),
        FOG_GRID("fogGrid", "r.VolumetricFog.GridPixelSize", 0, 32, Domain.QUALITY),
        FOG_DENSITY("fogDensity", "FogDensity", 0, 200, Domain.PREFERENCE),
        WEATHER_LENS_FX("weatherLensFx", "WeatherLensFx", 0, 2, Domain.PREFERENCE),
        FOLIAGE_WIND("foliageWind", "FoliageWind", 0, 1, Domain.PREFERENCE),
        DYNAMIC_SNOW("dynamicSnow", "DynamicSnow", 0, 1, Domain.PREFERENCE),
        CLOUD_LIGHT_RAYS("cloudLightRays", "CloudLightRays", 0, 1, Domain.PREFERENCE),
        RAIN_WETNESS("rainWetness", "RainWetness", 0, 2, Domain.PREFERENCE),
        PUDDLE_DEPRESSIONS("puddleDepressions", "PuddleDepressions", 0, 1, Domain.PREFERENCE),
        PRECIP_DENSITY("precipDensity", "PrecipDensity", 0, 150, Domain.PREFERENCE),
        END_SKY_FLASH("endSkyFlash", "r.VoxGlint.End.SupernovaEnable", 0, 1, Domain.PREFERENCE),
        END_SHELL("endShell", "mcue.End.Shell.Enabled", 0, 1, Domain.PREFERENCE),
        END_AUTO_SHELL_RADIUS("endAutoShellRadius", "r.VoxGlint.End.AutoShellRadius", 0, 1, Domain.PREFERENCE),
        END_RIM_DARKENING("endRimDarkening", "r.VoxGlint.End.RimDarkening", 0, 1, Domain.PREFERENCE),
        END_LENS("endLens", "r.VoxGlint.End.LensEnable", 0, 1, Domain.PREFERENCE),

        // --- Water (P1 / P2 / P3) ---
        WATER_P1("waterP1", "mc.Water.P1", 0, 1, Domain.QUALITY),
        WATER_P2("waterP2", "mc.Water.P2", 0, 1, Domain.QUALITY),
        NATURAL_WATER("naturalWater", "NaturalWater", 0, 1, Domain.PREFERENCE),
        WATER_P3("waterP3", "WaterP3", 0, 1, Domain.QUALITY),
        WATER_WAVES("waterWaves", "WaterWaves", 0, 1, Domain.QUALITY),
        WATER_VOLUME("waterVolume", "mc.Water.P2.Volume", 0, 1, Domain.QUALITY),
        WATER_CAUSTICS("waterCaustics", "mc.Water.P2.Caustics", 0, 1, Domain.QUALITY),
        WATER_PARTICLES("waterParticles", "mc.Water.P2.Plankton", 0, 1, Domain.QUALITY),
        WATER_SURFACE_PARTICLES("waterSurfaceParticles", "mc.Water.P3.SurfaceParticles", 0, 1, Domain.PREFERENCE),
        WATER_SMOOTHING("waterSmoothing", "mc.Water.Smoothing", 0, 1, Domain.PREFERENCE),
        WATER_FOAM("waterFoam", "mc.Water.Foam", 0, 1, Domain.PREFERENCE),
        WATER_LENS_FX("waterLensFx", "mc.Water.P2.Film", 0, 1, Domain.PREFERENCE),
        WATER_ABSORPTION("waterAbsorption", "WaterAbsorption", 25, 200, Domain.PREFERENCE),
        WATER_SCATTERING("waterScattering", "WaterScattering", 0, 200, Domain.PREFERENCE),
        WATER_LABPBR_NORMALS("waterLabPbrNormals", "mcue.Water.LabPbrNormalWeight", 0, 100, Domain.PREFERENCE),

        // --- Exposure, Color & Post-Processing ---
        EXPOSURE_MODE("exposureMode", "ExposureMode", 0, 2, Domain.PREFERENCE),
        EXPOSURE_BIAS("exposureBias", "ExposureBias", 0, 40, Domain.PREFERENCE),
        LOCAL_EXPOSURE("localExposure", "LocalExposure", 0, 100, Domain.PREFERENCE),
        CAVE_BRIGHTNESS("caveBrightness", "CaveBrightness", 0, 200, Domain.PREFERENCE),
        BLOOM_INTENSITY("bloomIntensity", "BloomIntensity", 0, 200, Domain.PREFERENCE),
        SATURATION("saturation", "Saturation", 50, 150, Domain.PREFERENCE),
        CONTRAST("contrast", "Contrast", 70, 130, Domain.PREFERENCE),
        COLOR_TEMP("colorTemp", "ColorTemp", 4500, 8500, Domain.PREFERENCE),
        VIGNETTE_INTENSITY("vignetteIntensity", "VignetteIntensity", 0, 100, Domain.PREFERENCE),
        MOTION_BLUR("motionBlur", "MotionBlur", 0, 100, Domain.PREFERENCE),
        SHOW_UE_FPS("showUeFps", "ShowUeFps", 0, 1, Domain.PREFERENCE),

        // --- Path-Traced Photo Capture ---
        PHOTO_LONG_EDGE("photoLongEdge", "mcue.Photo.LongEdge", 720, 4096, Domain.PREFERENCE),
        PHOTO_SAMPLES("photoSamples", "mcue.Photo.Samples", 32, 1024, Domain.PREFERENCE),
        PHOTO_SAVE_EXR("photoSaveExr", "mcue.Photo.SaveExr", 0, 1, Domain.PREFERENCE),
        PHOTO_DENOISER("photoDenoiser", "mcue.Photo.Denoiser", 0, 1, Domain.PREFERENCE),

        // --- Expert Ray-Tracing Geometry ---
        REGION_EDGE("regionEdge", "RegionChunks", 1, 4, Domain.EXPERT),
        TERRAIN_RANGE("terrainRange", "mcue.RayTracing.TerrainRange", 1, 32, Domain.EXPERT),
        DYNAMIC_RANGE("dynamicRange", "DynamicRange", 0, 48, Domain.EXPERT),
        DYNAMIC_BUDGET("dynamicBudget", "DynamicBudget", 0, 256, Domain.EXPERT),

        // --- Live System Controls ---
        DEBUG_OVERLAY("debugOverlay", "DebugOverlay", 0, 1, Domain.SYSTEM),
        PHOTO_TRIGGER("photoTrigger", "PhotoTrigger", 0, 1_000_000, Domain.SYSTEM),
        HDR_CALIBRATION_REQUEST("hdrCalibrationRequest", "HdrCalibrationActive", 0, 1_000_000, Domain.SYSTEM),
        WINDOW_RESIZE_REQUEST("windowResizeRequest", "RenderOutput", 0, 10_000_000, Domain.SYSTEM);

        final String key;
        final String effectiveKey;
        final int min;
        final int max;
        final Domain domain;

        Setting(String key, String effectiveKey, int min, int max, Domain domain) {
            this.key = key;
            this.effectiveKey = effectiveKey;
            this.min = min;
            this.max = max;
            this.domain = domain;
        }

        boolean accepts(int value) {
            return value >= min && value <= max
                    && (this != MEGA_LIGHT_SAMPLES || value != 3)
                    && (this != FRAME_GEN_MULTIPLIER || value != 1)
                    && (this != REGION_EDGE || value != 3)
                    && (this != AA_METHOD || value != 3)
                    && (this != FOG_GRID || value == 0 || value >= 4)
                    && (this != RENDER_RESOLUTION || value == 0 || value >= 360)
                    && (this != HDR_PEAK_NITS || value == 0 || value >= 200)
                    && (this != HIGH_VISUAL_PROBE_TRACE_RESOLUTION || value == 4 || value == 8 || value == 16)
                    && (this != HIGH_VISUAL_RADIANCE_PROBE_RESOLUTION || value == 16 || value == 32);
        }

        boolean isUserSetting() {
            return domain != Domain.SYSTEM;
        }
    }

    private static final Map<String, Setting> SETTINGS_BY_KEY = settingsByKey();
    private final EnumMap<Setting, Integer> values = new EnumMap<>(Setting.class);
    private final Path targetPath;

    BridgeGraphicsSettings() {
        this(null);
    }

    BridgeGraphicsSettings(Path targetPath) {
        this.targetPath = targetPath;
    }

    static BridgeGraphicsSettings read() {
        return read(BridgeSettings.instanceFile(FILE_NAME));
    }

    static BridgeGraphicsSettings read(Path path) {
        BridgeGraphicsSettings result = new BridgeGraphicsSettings(path);
        try {
            if (Files.isRegularFile(path) && Files.size(path) <= 8192) {
                BridgeSettings.readText(path).lines().forEach(result::readSetting);
            }
        } catch (IOException e) {
            LOGGER.warn("Could not read Minecraft UE detailed graphics settings", e);
        }
        return result;
    }

    private static Map<String, Setting> settingsByKey() {
        var settings = new HashMap<String, Setting>();
        for (Setting setting : Setting.values()) {
            settings.put(setting.key.toLowerCase(Locale.ROOT), setting);
        }
        return Map.copyOf(settings);
    }

    private void readSetting(String line) {
        int separator = line.indexOf('=');
        if (separator < 1) {
            return;
        }
        Setting setting = SETTINGS_BY_KEY.get(line.substring(0, separator).strip().toLowerCase(Locale.ROOT));
        if (setting == null) {
            return;
        }
        String raw = line.substring(separator + 1).strip();
        try {
            int value = Integer.parseInt(raw);
            if (setting.accepts(value) && raw.equals(Integer.toString(value))) {
                values.put(setting, value);
            }
        } catch (NumberFormatException ignored) {}
    }

    int get(Setting setting) {
        return values.getOrDefault(setting, FOLLOW);
    }

    int getOrDefault(Setting setting, int fallback) {
        return values.getOrDefault(setting, fallback);
    }

    boolean isOverridden(Setting setting) {
        return values.containsKey(setting);
    }

    Map<Setting, Integer> snapshot() {
        return Map.copyOf(values);
    }

    boolean hasQualityOrExpertOverrides() {
        return hasDomainOverrides(Domain.QUALITY) || hasDomainOverrides(Domain.EXPERT);
    }

    boolean hasDomainOverrides(Domain domain) {
        // Retain the old mode for profile round trips. UE now always traces in Mode 3.
        return values.keySet().stream().anyMatch(s -> s != Setting.CLOUD_RENDER_MODE && s.domain == domain);
    }

    boolean hasAnyUserOverrides() {
        return hasQualityOrExpertOverrides() || hasDomainOverrides(Domain.PREFERENCE);
    }

    void change(Setting setting, int value) throws IOException {
        changeAll(Map.of(setting, value));
    }

    void changeAll(Map<Setting, Integer> updates) throws IOException {
        var changed = new EnumMap<>(values);
        for (var entry : updates.entrySet()) {
            Setting setting = entry.getKey();
            int value = entry.getValue();
            if (value == FOLLOW) {
                changed.remove(setting);
            } else if (setting.accepts(value)) {
                changed.put(setting, value);
            }
        }
        replaceOverrides(changed);
    }

    void clearDomains(Set<Domain> domains) throws IOException {
        var changed = new EnumMap<>(values);
        changed.keySet().removeIf(setting -> domains.contains(setting.domain));
        replaceOverrides(changed);
    }

    void clearQualityOverrides() throws IOException {
        clearDomains(EnumSet.of(Domain.QUALITY, Domain.EXPERT));
    }

    void restoreCloudSampling() throws IOException {
        if (get(Setting.CLOUD_SCALE) == 0) return;
        // Clear the obsolete mode together with the active sample override.
        clearSettings(Set.of(Setting.CLOUD_RENDER_MODE, Setting.CLOUD_SCALE));
    }

    void clearSettings(Set<Setting> settings) throws IOException {
        var changed = new EnumMap<>(values);
        changed.keySet().removeAll(settings);
        replaceOverrides(changed);
    }

    void resetAllUserSettings() throws IOException {
        var userSettings = EnumSet.allOf(Setting.class);
        userSettings.removeIf(setting -> !setting.isUserSetting());
        clearSettings(userSettings);
    }

    void triggerPhotoCapture() throws IOException {
        int next = Math.min(Setting.PHOTO_TRIGGER.max, Math.max(0, getOrDefault(Setting.PHOTO_TRIGGER, 0)) + 1);
        change(Setting.PHOTO_TRIGGER, next);
    }

    void requestWindowPreset(int presetIndex) throws IOException {
        if (presetIndex < 1 || presetIndex > 5) {
            return;
        }
        int currentCounter = Math.max(0, getOrDefault(Setting.WINDOW_RESIZE_REQUEST, 0) / 10);
        int nextCounter = Math.min(999_999, currentCounter + 1);
        change(Setting.WINDOW_RESIZE_REQUEST, nextCounter * 10 + presetIndex);
    }

    static int absorptionFromClarity(int clarityPercent) {
        int clamped = BridgeMath.clamp(clarityPercent, 50, 400);
        return BridgeMath.clamp(Math.round(10000.0f / clamped), Setting.WATER_ABSORPTION.min, Setting.WATER_ABSORPTION.max);
    }

    static int clarityFromAbsorption(int absorptionPercent) {
        int clamped = BridgeMath.clamp(absorptionPercent, Setting.WATER_ABSORPTION.min, Setting.WATER_ABSORPTION.max);
        return BridgeMath.clamp(Math.round(10000.0f / clamped), 50, 400);
    }

    static Path photoDirectory() {
        Path hint = BridgeSettings.instanceFile(PHOTO_DIR_FILE);
        try {
            if (Files.isRegularFile(hint) && Files.size(hint) <= 1024) {
                String line = Files.readString(hint).strip();
                if (!line.isEmpty()) {
                    return Path.of(line);
                }
            }
        } catch (IOException | IllegalArgumentException ignored) {}
        String configured = System.getProperty("minecraftue.renderer.directory", "minecraftue-renderer");
        return BridgeSettings.instanceFile(configured)
                .resolve("MinecraftUEViewer/Saved/Screenshots/Windows/PathTracing")
                .toAbsolutePath().normalize();
    }

    void replaceOverrides(Map<Setting, Integer> next) throws IOException {
        if (values.equals(next)) {
            return;
        }
        Path path = targetPath != null ? targetPath : BridgeSettings.instanceFile(FILE_NAME);
        if (next.isEmpty()) {
            Files.deleteIfExists(path);
        } else {
            var content = new StringBuilder();
            for (Setting setting : Setting.values()) {
                Integer value = next.get(setting);
                if (value != null) {
                    content.append(setting.key).append('=').append(value).append('\n');
                }
            }
            BridgeSettings.write(path, content.toString());
        }
        values.clear();
        values.putAll(next);
    }

    static Map<String, String> effective() {
        Path path = BridgeSettings.instanceFile(BridgeSettings.QUALITY_FILE + ".effective");
        try {
            if (!Files.isRegularFile(path) || Files.size(path) > 16384) {
                return NO_RENDERER;
            }
            var values = new HashMap<String, String>();
            for (String entry : Files.readString(path).trim().split("\\s+")) {
                addEntry(values, entry);
            }
            if ("2".equals(values.get("DetailsVersion")) && values.containsKey("RenderOutput")) {
                long pid = Long.parseLong(values.getOrDefault("RendererPid", "0"));
                if (pid > 0 && ProcessHandle.of(pid).filter(ProcessHandle::isAlive).isPresent()) {
                    return Map.copyOf(values);
                }
            }
        } catch (IOException | IllegalArgumentException ignored) {
            // The renderer updates this status file independently of the game.
        }
        return NO_RENDERER;
    }

    private static void addEntry(Map<String, String> entries, String input) {
        int separator = input.indexOf('=');
        if (separator > 0) {
            entries.put(input.substring(0, separator).strip(), input.substring(separator + 1).strip());
        }
    }
}
