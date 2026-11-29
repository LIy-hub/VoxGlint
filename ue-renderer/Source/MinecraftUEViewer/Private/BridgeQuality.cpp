#include "BridgeQuality.h"

#include "BridgeFrameGeneration.h"
#include "BridgeUpscaling.h"

#include "Algo/AllOf.h"

#include "DynamicRHI.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "GPUProfiler.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Misc/CommandLine.h"
#include "Misc/EngineVersion.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "ProfilingDebugging/TraceAuxiliary.h"
#include "RenderTimer.h"
#include "RenderUtils.h"
#include "RHI.h"
#include "RHIStats.h"
#include "Scalability.h"
#include "SceneViewExtension.h"
#include "UnrealClient.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftBridgeQuality, Log, All);

namespace
{
    enum EPreset : int32
    {
        PresetPerformance = 0,
        PresetBalanced = 1,
        PresetHigh = 2,
        PresetUltra = 3,
        PresetCinematic = 4,
        PresetCount = 5
    };
    constexpr const TCHAR* PresetNames[] = {
        TEXT("Performance"), TEXT("Balanced"), TEXT("High"), TEXT("Ultra"), TEXT("Cinematic")
    };
    static_assert(UE_ARRAY_COUNT(PresetNames) == PresetCount);
    constexpr int32 Automatic = INDEX_NONE;
    constexpr int32 Invalid = -2;
    constexpr uint64 MiB = 1024ull * 1024ull;
    constexpr uint64 GiB = 1024ull * MiB;
    enum EQualityField
    {
        ShadowQuality, GlobalIlluminationQuality, ReflectionQuality, PostProcessQuality, AntiAliasingQuality,
        RenderScale, HistoryScale,
        HardwareTracing, HitLighting, LightingMode, MegaLightsAllowed, MegaLightSamples, MegaLightBudget,
        VolumetricCloud, VolumetricFog, FogGrid, ShadowRays, FallbackLightBudget, TerrainRange,
        ReflectionBounces, ReflectionRoughness, ReflectionScreenTraces, WaterRefractionDownsample, ReflectionDownsample,
        LumenProbeStochasticInterpolation,
        AntiAliasingMethod, DynamicResMode, DynamicResBudget, TonemapperSharpen,
        CloudCoverageCvar, CloudMidLayerCvar, CloudCirrusCvar, ContactShadowLengthCvar,
        WaterP1Cvar, WaterP2Cvar, WaterVolumeCvar, WaterCausticsCvar, WaterPlanktonCvar, WaterBubblesCvar,
        WaterFilmCvar, WaterDistortionCvar, WaterP3Cvar, WaterWavesCvar, WaterLabPbrNormalsCvar,
        WaterSurfaceParticlesCvar, WaterFoamCvar,
        PhotoLongEdgeCvar, PhotoSamplesCvar, PhotoSaveExrCvar, PhotoDenoiserCvar, GlassLightingCvar,
        CloudTargetModeCvar, CloudViewSamplesCvar, CloudShadowSamplesCvar, CloudSampleDistanceCvar,
        VirtualShadows, CsmCascades, VsmDirectionalBias, VsmDirectionalMovingBias,
        SpgHardwareTracing, RadianceHardwareTracing, SceneDirectHardwareTracing, RadiosityHardwareTracing,
        TranslucencyVolumeHardwareTracing, ReflectionHardwareTracing, ReflectionHitLightingFallback,
        SpgDownsample, RadianceBudget, RadianceProbeResolution, WaterReflectionDownsample, FoliageReflectionRoughness,
        OpaqueRayFoliage, RigidTerrainShadowCache,
        CsmResolution, SpgIntegrateDownsample, SpgTraceResolution, SpgShortRangeAoDownsample,
        WaterReflectionCheckerboard, ReflectionAsyncCompute, OneFrameThreadLag, CsmCullTerrainPages,
        MegaLightDownsample, MegaLightScreenTraces,
        EndSkyFlashCvar, EndShellCvar, EndAutoShellRadiusCvar, EndRimDarkeningCvar, EndLensCvar, EndBlackHoleStepsCvar,
        CloudBackendCvar, WeatherBackendCvar, LightingLodCvar,
        CloudScale, CloudLayersField, CloudShadowsField, SunShadowSmoothField,
        FogDensityField, RainWetnessField, PuddleDepressionsField, PrecipDensityField, BlockLightIntensityField,
        RegionEdge, DynamicRange, DynamicBudget, HardwareGi, HardwareReflections, TranslucencyReflectionsField,
        DirectionalShadows, ContactShadowsField, DynamicResField, DynamicResTargetFpsField,
        ExposureModeField, ExposureBiasField, LocalExposureField, CaveBrightnessField,
        BloomIntensityField, SaturationField, ContrastField, ColorTempField, VignetteIntensityField, MotionBlurField,
        WaterAbsorption, WaterScattering, WaterParticlesField, WaterLensFxField,
        DebugOverlayField, ShowUeFpsField, PhotoTriggerField, UpscalerField, UpscalerQualityField,
        FrameGenBackendField, FrameGenMultiplierField, CloudRenderModeField,
        HighVisualGiField, HighVisualShadowsField, HighVisualLocalShadowRangeField,
        HighVisualReflectionDownsampleField, HighVisualCsmDistanceField,
        RenderResolutionField, WindowResizeRequestField, SoftwareLumenField, FieldCount
    };
    constexpr int32 GroupFieldCount = RenderScale;
    constexpr const TCHAR* Fields[] = {
        TEXT("sg.ShadowQuality"), TEXT("sg.GlobalIlluminationQuality"), TEXT("sg.ReflectionQuality"),
        TEXT("sg.PostProcessQuality"), TEXT("sg.AntiAliasingQuality"),
        TEXT("r.ScreenPercentage"), TEXT("r.TSR.History.ScreenPercentage"),
        TEXT("r.Lumen.HardwareRayTracing"), TEXT("r.Lumen.HardwareRayTracing.HitLighting.Allowed"),
        TEXT("r.Lumen.HardwareRayTracing.LightingMode"), TEXT("r.MegaLights.Allowed"),
        TEXT("r.MegaLights.NumSamplesPerPixel"), TEXT("mcue.PointLights.Max"),
        TEXT("r.VolumetricCloud"), TEXT("r.VolumetricFog"), TEXT("r.VolumetricFog.GridPixelSize"),
        TEXT("r.Shadow.Virtual.SMRT.RayCountDirectional"), TEXT("mcue.PointLights.FallbackMax"),
        TEXT("mcue.RayTracing.TerrainRange"), TEXT("r.Lumen.Reflections.MaxBounces"),
        TEXT("r.Lumen.Reflections.MaxRoughnessToTrace"), TEXT("r.Lumen.Reflections.ScreenTraces"),
        TEXT("r.Water.SingleLayer.RefractionDownsampleFactor"), TEXT("r.Lumen.Reflections.DownsampleFactor"),
        TEXT("r.Lumen.ScreenProbeGather.StochasticInterpolation"),
        TEXT("r.AntiAliasingMethod"), TEXT("r.DynamicRes.OperationMode"), TEXT("r.DynamicRes.FrameTimeBudget"),
        TEXT("r.Tonemapper.Sharpen"),
        TEXT("mcue.Clouds.Coverage"), TEXT("mcue.Clouds.MidLayer"), TEXT("mcue.Clouds.Cirrus"),
        TEXT("mcue.Shadows.ContactLength"),
        TEXT("mc.Water.P1"), TEXT("mc.Water.P2"), TEXT("mc.Water.P2.Volume"), TEXT("mc.Water.P2.Caustics"),
        TEXT("mc.Water.P2.Plankton"), TEXT("mc.Water.P2.Bubbles"), TEXT("mc.Water.P2.Film"),
        TEXT("mc.Water.P2.Distortion"), TEXT("mc.Water.P3"), TEXT("mc.Water.P3.WPO"),
        TEXT("mcue.Water.LabPbrNormalWeight"), TEXT("mc.Water.P3.SurfaceParticles"), TEXT("mc.Water.Foam"),
        TEXT("mcue.Photo.LongEdge"), TEXT("mcue.Photo.Samples"), TEXT("mcue.Photo.SaveExr"),
        TEXT("mcue.Photo.Denoiser"), TEXT("mcue.Glass.Lighting"),
        TEXT("r.VolumetricRenderTarget.Mode"), TEXT("r.VolumetricCloud.ViewRaySampleMaxCount"),
        TEXT("r.VolumetricCloud.Shadow.ViewRaySampleMaxCount"), TEXT("r.VolumetricCloud.DistanceToSampleMaxCount"),
        TEXT("r.Shadow.Virtual.Enable"), TEXT("r.Shadow.CSM.MaxCascades"),
        TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional"), TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectionalMoving"),
        TEXT("r.Lumen.ScreenProbeGather.HardwareRayTracing"), TEXT("r.Lumen.RadianceCache.HardwareRayTracing"),
        TEXT("r.LumenScene.DirectLighting.HardwareRayTracing"), TEXT("r.LumenScene.Radiosity.HardwareRayTracing"),
        TEXT("r.Lumen.TranslucencyVolume.HardwareRayTracing"), TEXT("r.Lumen.Reflections.HardwareRayTracing"),
        TEXT("r.Lumen.Reflections.HardwareRayTracing.HitLighting"),
        TEXT("r.Lumen.ScreenProbeGather.DownsampleFactor"),
        TEXT("r.Lumen.ScreenProbeGather.RadianceCache.NumProbesToTraceBudget"),
        TEXT("r.Lumen.ScreenProbeGather.RadianceCache.ProbeResolution"),
        TEXT("r.Water.SingleLayer.Reflection.DownsampleFactor"),
        TEXT("r.Lumen.Reflections.MaxRoughnessToTraceForFoliage"),
        TEXT("mcue.HighVisual.OpaqueRayFoliage"), TEXT("mcue.HighVisual.RigidTerrainShadowCache"),
        TEXT("r.Shadow.MaxCSMResolution"), TEXT("r.Lumen.ScreenProbeGather.IntegrateDownsampleFactor"),
        TEXT("r.Lumen.ScreenProbeGather.TracingOctahedronResolution"),
        TEXT("r.Lumen.ScreenProbeGather.ShortRangeAO.DownsampleFactor"),
        TEXT("r.Water.SingleLayer.Reflection.DownsampleCheckerboard"), TEXT("r.Lumen.Reflections.AsyncCompute"),
        TEXT("r.OneFrameThreadLag"), TEXT("mcue.Shadows.CsmCullTerrainPages"),
        TEXT("r.MegaLights.DownsampleMode"), TEXT("r.MegaLights.ScreenTraces"),
        TEXT("r.VoxGlint.End.SupernovaEnable"), TEXT("mcue.End.Shell.Enabled"), TEXT("r.VoxGlint.End.AutoShellRadius"),
        TEXT("r.VoxGlint.End.RimDarkening"), TEXT("r.VoxGlint.End.LensEnable"),
        TEXT("mcue.End.BlackHole.Steps"),
        TEXT("r.VoxGlint.CloudBackend"), TEXT("r.VoxGlint.WeatherBackend"), TEXT("mcue.LightingLod.Enabled")
    };

    struct FPresetProfile
    {
        int32 ShadowQuality;
        int32 GiQuality;
        int32 ReflectionQuality;
        int32 PostProcessQuality;
        int32 AntiAliasingQuality;
        int32 RenderScale;
        int32 HistoryScale;
        int32 HardwareLighting;      // 0=Raster, 1=Hardware RT, 2=Software Lumen
        int32 HardwareGi;            // 0=Off, 1=On
        int32 GiMode;                // 0=HW Surface Cache (+auto cave hit), 1=SW GI, 2=Full HW Hit Lighting
        int32 SpgDownsample;
        int32 SpgIntegrateDownsample;
        int32 SpgTraceResolution;
        int32 RadianceBudget;
        int32 RadianceProbeResolution;
        int32 OpaqueRayFoliage;
        int32 HardwareReflections;   // 0=SSR, 1=Lumen Reflections
        int32 ReflectionHardwareTracing;
        int32 ReflectionHitFallback;
        int32 ReflectionDownsample;
        int32 ReflectionBounces;
        int32 ReflectionRoughness;
        int32 FoliageReflectionRoughness;
        int32 ReflectionScreenTraces;
        int32 TranslucencyReflections;
        int32 WaterReflectionDownsample;
        int32 WaterReflectionCheckerboard;
        int32 WaterRefractionDownsample;
        int32 ShadowBackend;         // 0=CSM, 1=Tuned VSM, 2=Native VSM
        int32 CsmCascades;
        int32 CsmResolution;
        int32 CsmDistance;
        int32 ShadowRays;
        int32 LocalShadowRange;      // 0=Uncapped (Native VSM)
        int32 ContactShadows;
        int32 SunShadowSmooth;
        int32 DirectionalRayShadows;
        int32 MegaLightsAllowed;
        int32 MegaLightDownsample;   // 0=1x1, 1=2x1 checkerboard, 2=2x2
        int32 MegaLightSamples;
        int32 MegaLightBudget;
        int32 FallbackLightBudget;
        int32 GlassLighting;
        int32 CloudRenderMode;       // 0=Mode 0 (88/8), 1=Mode 2 (112/11), 2=Mode 3 Cinematic (168/16)
        int32 CloudScale;            // 0..100 (0 disables volumetric cloud)
        int32 CloudLayers;
        int32 CloudShadows;
        int32 VolumetricFog;
        int32 FogGrid;
        int32 WaterP1;
        int32 WaterP2;
        int32 WaterP3;
        int32 WaterWaves;
        int32 WaterVolume;
        int32 WaterCaustics;
        int32 WaterParticles;
        int32 TerrainRange;          // 0=All loaded terrain
        int32 DynamicRange;
        int32 DynamicBudget;
        int32 EndBlackHoleSteps;
    };

    // High (index 2) is the calibrated 2K 40+ RTX 3060 baseline; other tiers scale symmetrically around it.
    constexpr FPresetProfile Presets[PresetCount] = {
        // 0: Performance — Pure Raster (SSR + MC lighting), fast CSM, lightweight sky/water
        {
            1, 1, 1, 1, 2, 58, 100,
            0, 0, 1, 32, 2, 4, 32, 16, 0,
            0, 0, 0, 2, 1, 20, 10, 1, 0,
            2, 1, 2,
            0, 3, 1024, 64, 4, 12, 0, 0, 0,
            0, 2, 2, 0, 24, 0,
            0, 0, 1, 0, 0, 16,
            1, 0, 0, 0, 0, 0, 0,
            0, 16, 32, 44
        },
        // 1: Balanced — Hybrid HWRT GI + SW Screen Reflections, 2spp MegaLights, CSM 1024x3, P1+P2 water
        {
            2, 2, 2, 2, 2, 62, 100,
            1, 1, 0, 48, 2, 4, 32, 16, 1,
            1, 0, 0, 2, 1, 20, 10, 1, 0,
            2, 1, 1,
            0, 3, 1024, 80, 4, 16, 1, 0, 0,
            1, 2, 2, 512, 48, 0,
            0, 65, 1, 1, 1, 16,
            1, 1, 0, 0, 1, 1, 1,
            8, 16, 32, 48
        },
        // 2: High — Baseline (formerly 2K_HighVisual_40Plus): HWRT Surface Cache + Cave Hit, MegaLights 2x2@4spp, CSM 1536x4, Full P3 water
        {
            3, 3, 3, 3, 3, 67, 100,
            1, 1, 0, 32, 2, 8, 56, 16, 1,
            1, 1, 1, 2, 1, 30, 18, 1, 1,
            1, 0, 1,
            0, 4, 1536, 96, 8, 24, 1, 1, 0,
            1, 2, 4, 2048, 48, 0,
            0, 100, 3, 1, 1, 8,
            1, 1, 1, 1, 1, 1, 1,
            0, 32, 96, 56
        },
        // 3: Ultra — Enthusiast playable HWRT: 85% scale, 16px full-res GI integrate, full-res 2-bounce reflections, Tuned VSM, 2x1 MegaLights, Mode 2 clouds
        {
            3, 3, 3, 3, 3, 85, 100,
            1, 1, 0, 16, 1, 8, 150, 32, 1,
            1, 1, 1, 1, 2, 45, 30, 1, 1,
            1, 0, 1,
            1, 4, 2048, 128, 8, 48, 1, 1, 0,
            1, 1, 4, 2048, 80, 0,
            1, 100, 3, 1, 1, 8,
            1, 1, 1, 1, 1, 1, 1,
            0, 36, 160, 60
        },
        // 4: Cinematic — Maximum visual fidelity (@Cine sg=4): Native 100% + 150% TSR history, full-scene Hit Lighting, cutout RT foliage, Native VSM, 1x1 MegaLights, Mode 3 clouds, 4px fog
        {
            4, 4, 4, 4, 4, 100, 150,
            1, 1, 2, 8, 1, 16, 350, 32, 0,
            1, 1, 1, 1, 4, 75, 40, 1, 1,
            1, 0, 1,
            2, 4, 2048, 160, 16, 0, 1, 1, 0,
            1, 0, 4, 2048, 128, 0,
            2, 100, 3, 1, 1, 4,
            1, 1, 1, 1, 1, 1, 1,
            0, 48, 256, 64
        }
    };

    const FPresetProfile& PresetProfile(int32 Preset)
    {
        return Presets[Preset >= 0 && Preset < PresetCount ? Preset : PresetHigh];
    }

    static_assert(UE_ARRAY_COUNT(Fields) == CloudScale);
    TAutoConsoleVariable<int32> CVarTerrainRayRange(TEXT("mcue.RayTracing.TerrainRange"), 0,
        TEXT("Terrain ray tracing instance radius in Minecraft chunks. Zero uses the loaded terrain range."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarOpaqueRayFoliage(Fields[OpaqueRayFoliage], 0,
        TEXT("Use opaque ray tracing geometry for terrain foliage segments."));
    TAutoConsoleVariable<int32> CVarRigidTerrainShadowCache(Fields[RigidTerrainShadowCache], 0,
        TEXT("Allow rigid VSM caching for terrain regions without animated shadow-casting materials."));

    struct FDetailSpec
    {
        const TCHAR* Key;
        EQualityField Field;
        int32 Min;
        int32 Max;
    };

    constexpr FDetailSpec DetailSpecs[] = {
        {TEXT("renderScale"), RenderScale, 33, 150},
        {TEXT("renderResolution"), RenderResolutionField, 0, 2160},
        {TEXT("historyScale"), HistoryScale, 100, 200},
        {TEXT("aaMethod"), AntiAliasingMethod, 0, 4},
        {TEXT("dynamicRes"), DynamicResField, 0, 1},
        {TEXT("dynamicResTargetFps"), DynamicResTargetFpsField, 30, 240},
        {TEXT("sharpen"), TonemapperSharpen, 0, 200},
        {TEXT("shadowQuality"), ShadowQuality, 1, 4},
        {TEXT("giQuality"), GlobalIlluminationQuality, 1, 4},
        {TEXT("reflectionQuality"), ReflectionQuality, 1, 4},
        {TEXT("shadowRays"), ShadowRays, 1, 16},
        {TEXT("contactShadows"), ContactShadowsField, 0, 1},
        {TEXT("sunShadowSmooth"), SunShadowSmoothField, 0, 1},
        {TEXT("hardwareLighting"), HardwareTracing, 0, 2},
        {TEXT("hardwareGi"), HardwareGi, 0, 1},
        {TEXT("hardwareReflections"), HardwareReflections, 0, 1},
        {TEXT("reflectionHardwareTracing"), ReflectionHardwareTracing, 0, 1},
        {TEXT("translucencyReflections"), TranslucencyReflectionsField, 0, 1},
        {TEXT("reflectionBounces"), ReflectionBounces, 1, 8},
        {TEXT("reflectionRoughness"), ReflectionRoughness, 0, 100},
        {TEXT("reflectionScreenTraces"), ReflectionScreenTraces, 0, 1},
        {TEXT("directionalShadows"), DirectionalShadows, 0, 1},
        {TEXT("megaLights"), MegaLightsAllowed, 0, 1},
        {TEXT("lightingLod"), LightingLodCvar, 0, 1},
        {TEXT("megaLightSamples"), MegaLightSamples, 1, 4},
        {TEXT("megaLightBudget"), MegaLightBudget, 0, 2048},
        {TEXT("fallbackLightBudget"), FallbackLightBudget, 0, 128},
        {TEXT("blockLightIntensity"), BlockLightIntensityField, 25, 250},
        {TEXT("glassLighting"), GlassLightingCvar, 0, 1},
        {TEXT("cloudBackend"), CloudBackendCvar, 0, 1},
        {TEXT("cloudRenderMode"), CloudRenderModeField, 0, 2},
        {TEXT("cloudScale"), CloudScale, 0, 100},
        {TEXT("cloudCoverage"), CloudCoverageCvar, 0, 100},
        {TEXT("cloudLayers"), CloudLayersField, 1, 3},
        {TEXT("cloudShadows"), CloudShadowsField, 0, 1},
        {TEXT("fogGrid"), FogGrid, 0, 32},
        {TEXT("fogDensity"), FogDensityField, 0, 200},
        {TEXT("weatherBackend"), WeatherBackendCvar, 0, 1},
        {TEXT("rainWetness"), RainWetnessField, 0, 2},
        {TEXT("puddleDepressions"), PuddleDepressionsField, 0, 1},
        {TEXT("precipDensity"), PrecipDensityField, 0, 150},
        {TEXT("endSkyFlash"), EndSkyFlashCvar, 0, 1},
        {TEXT("endShell"), EndShellCvar, 0, 1},
        {TEXT("endAutoShellRadius"), EndAutoShellRadiusCvar, 0, 1},
        {TEXT("endRimDarkening"), EndRimDarkeningCvar, 0, 1},
        {TEXT("endLens"), EndLensCvar, 0, 1},
        {TEXT("regionEdge"), RegionEdge, 1, 4},
        {TEXT("terrainRange"), TerrainRange, 1, 32},
        {TEXT("dynamicRange"), DynamicRange, 0, 48},
        {TEXT("dynamicBudget"), DynamicBudget, 0, 256},
        {TEXT("exposureMode"), ExposureModeField, 0, 2},
        {TEXT("exposureBias"), ExposureBiasField, 0, 40},
        {TEXT("localExposure"), LocalExposureField, 0, 100},
        {TEXT("caveBrightness"), CaveBrightnessField, 0, 200},
        {TEXT("bloomIntensity"), BloomIntensityField, 0, 200},
        {TEXT("saturation"), SaturationField, 50, 150},
        {TEXT("contrast"), ContrastField, 70, 130},
        {TEXT("colorTemp"), ColorTempField, 4500, 8500},
        {TEXT("vignetteIntensity"), VignetteIntensityField, 0, 100},
        {TEXT("motionBlur"), MotionBlurField, 0, 100},
        {TEXT("waterP1"), WaterP1Cvar, 0, 1},
        {TEXT("waterP2"), WaterP2Cvar, 0, 1},
        {TEXT("waterP3"), WaterP3Cvar, 0, 1},
        {TEXT("waterWaves"), WaterWavesCvar, 0, 1},
        {TEXT("waterVolume"), WaterVolumeCvar, 0, 1},
        {TEXT("waterCaustics"), WaterCausticsCvar, 0, 1},
        {TEXT("waterParticles"), WaterParticlesField, 0, 1},
        {TEXT("waterSurfaceParticles"), WaterSurfaceParticlesCvar, 0, 1},
        {TEXT("waterFoam"), WaterFoamCvar, 0, 1},
        {TEXT("waterLensFx"), WaterLensFxField, 0, 1},
        {TEXT("waterAbsorption"), WaterAbsorption, 25, 200},
        {TEXT("waterScattering"), WaterScattering, 0, 200},
        {TEXT("waterLabPbrNormals"), WaterLabPbrNormalsCvar, 0, 100},
        {TEXT("photoLongEdge"), PhotoLongEdgeCvar, 720, 4096},
        {TEXT("photoSamples"), PhotoSamplesCvar, 32, 1024},
        {TEXT("photoSaveExr"), PhotoSaveExrCvar, 0, 1},
        {TEXT("photoDenoiser"), PhotoDenoiserCvar, 0, 1},
        {TEXT("debugOverlay"), DebugOverlayField, 0, 1},
        {TEXT("showUeFps"), ShowUeFpsField, 0, 1},
        {TEXT("photoTrigger"), PhotoTriggerField, 0, 1000000},
        {TEXT("windowResizeRequest"), WindowResizeRequestField, 0, 10000000},
        {TEXT("upscaler"), UpscalerField, 1, 3},
        {TEXT("upscalerQuality"), UpscalerQualityField, 0, 4},
        {TEXT("frameGenBackend"), FrameGenBackendField, 1, 3},
        {TEXT("frameGenMultiplier"), FrameGenMultiplierField, 0, 8},
        {TEXT("highVisualGi"), HighVisualGiField, 0, 2},
        {TEXT("highVisualShadows"), HighVisualShadowsField, 0, 2},
        {TEXT("highVisualProbeDownsample"), SpgDownsample, 8, 64},
        {TEXT("highVisualRadianceBudget"), RadianceBudget, 16, 350},
        {TEXT("highVisualRadianceProbeResolution"), RadianceProbeResolution, 16, 32},
        {TEXT("highVisualReflectionDownsample"), HighVisualReflectionDownsampleField, 1, 2},
        {TEXT("highVisualWaterReflectionDownsample"), WaterReflectionDownsample, 1, 2},
        {TEXT("highVisualReflectionHitFallback"), ReflectionHitLightingFallback, 0, 1},
        {TEXT("highVisualLocalShadowRange"), HighVisualLocalShadowRangeField, 8, 80},
        {TEXT("highVisualOpaqueFoliage"), OpaqueRayFoliage, 0, 1},
        {TEXT("highVisualCsmDistance"), HighVisualCsmDistanceField, 48, 160},
        {TEXT("highVisualCsmCascades"), CsmCascades, 3, 4},
        {TEXT("highVisualCsmResolution"), CsmResolution, 1024, 2048},
        {TEXT("highVisualProbeIntegrateDownsample"), SpgIntegrateDownsample, 1, 2},
        {TEXT("highVisualProbeTraceResolution"), SpgTraceResolution, 4, 16},
        {TEXT("highVisualWaterReflectionCheckerboard"), WaterReflectionCheckerboard, 0, 1},
        {TEXT("highVisualReflectionAsync"), ReflectionAsyncCompute, 0, 1},
        {TEXT("highVisualOneFrameThreadLag"), OneFrameThreadLag, 0, 1},
        {TEXT("highVisualShadowPageCull"), CsmCullTerrainPages, 0, 1}
    };

    struct FDetailValues
    {
        int32 Values[FieldCount];

        FDetailValues()
        {
            for (int32& Value : Values) Value = INDEX_NONE;
        }

        bool operator==(const FDetailValues&) const = default;
    };

    int32 Parse(const FString& Raw)
    {
        const FString Value = Raw.TrimStartAndEnd();
        if (Value.Equals(TEXT("Auto"), ESearchCase::IgnoreCase) ||
            Value.Equals(TEXT("Startup"), ESearchCase::IgnoreCase))
        {
            return Automatic;
        }
        // Through 0.29.x numeric 4 selected 2K_HighVisual_40Plus.
        if (Value == TEXT("4") || Value.Equals(TEXT("Baseline"), ESearchCase::IgnoreCase) ||
            Value.Equals(TEXT("2K_HighVisual_40Plus"), ESearchCase::IgnoreCase))
        {
            return PresetHigh;
        }
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(PresetNames); ++Index)
        {
            if (Value.Equals(PresetNames[Index], ESearchCase::IgnoreCase) || Value == FString::FromInt(Index))
            {
                return Index;
            }
        }
        return Invalid;
    }

    int32 ChooseAutomaticPreset(uint64 DedicatedVideoMemory, uint64 LocalBudget)
    {
        const auto AtMost = [](uint64 Bytes, uint64 Limit) { return Bytes > 0 && Bytes <= Limit; };
        if (!BridgeQuality::HardwareRayTracingAvailable() || AtMost(DedicatedVideoMemory, 4 * GiB) ||
            AtMost(LocalBudget, 3 * GiB))
        {
            return PresetPerformance;
        }
        if ((DedicatedVideoMemory == 0 && LocalBudget == 0) || AtMost(DedicatedVideoMemory, 6 * GiB) ||
            AtMost(LocalBudget, 5 * GiB))
        {
            return PresetBalanced;
        }
        return PresetHigh;
    }

    struct FSettingsFileStamp
    {
        int64 Size = -1;
        uint64 WriteTime = 0;
        bool operator==(const FSettingsFileStamp&) const = default;
    };

    FSettingsFileStamp ReadSettingsFileStamp(const FString& Path)
    {
#if PLATFORM_WINDOWS
        // UE truncates its Windows file timestamps to seconds. Settings can be replaced several times in that interval.
        WIN32_FILE_ATTRIBUTE_DATA Data;
        if (::GetFileAttributesExW(*Path, GetFileExInfoStandard, &Data) &&
            !(Data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        {
            const int64 Size = (int64(Data.nFileSizeHigh) << 32) | Data.nFileSizeLow;
            const uint64 WriteTime = (uint64(Data.ftLastWriteTime.dwHighDateTime) << 32) | Data.ftLastWriteTime.dwLowDateTime;
            return {Size, WriteTime};
        }
#endif
        IFileManager& Files = IFileManager::Get();
        const int64 Size = Files.FileSize(*Path);
        return {Size, Size >= 0 ? uint64(Files.GetTimeStamp(*Path).GetTicks()) : 0};
    }

    bool WriteEffectiveSettings(const FString& QualityPath, const FString& Content)
    {
        const FString Path = QualityPath + TEXT(".effective");
        const FString Pending = FString::Printf(TEXT("%s.%u.tmp"), *Path, FPlatformProcess::GetCurrentProcessId());
        IFileManager& Files = IFileManager::Get();
        if (FFileHelper::SaveStringToFile(Content, *Pending, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
        {
#if PLATFORM_WINDOWS
            const FString Source = Files.ConvertToAbsolutePathForExternalAppForWrite(*Pending);
            const FString Destination = Files.ConvertToAbsolutePathForExternalAppForWrite(*Path);
            if (::MoveFileExW(*Source, *Destination, MOVEFILE_REPLACE_EXISTING)) return true;
#else
            if (Files.Move(*Path, *Pending, true, false, false, true)) return true;
#endif
        }
        Files.Delete(*Pending, false, false, true);
        return false;
    }

    struct FQualityState
    {
        FString Path;
        FString LastValue;
        FString DetailsPath;
        double NextRead = 0;
        double NextContentRead = 0;
        double NextStatusWrite = 0;
        FSettingsFileStamp LastQualityStamp;
        FSettingsFileStamp LastDetailsStamp;
        int32 LaunchPreset = Automatic;
        int32 RequestedPreset = Invalid;
        int32 ActivePreset = Invalid;
        int32 AutomaticPreset = PresetPerformance;
        uint64 DedicatedVideoMemory = 0;
        uint64 LocalVramBudget = 0;
        const TCHAR* VramBudgetSource = TEXT("Unavailable");
        int32 TerrainRegionEdge = 4;
        int32 LastDebugOverlay = INDEX_NONE;
        uint32 DebugOverlayRevision = 0;
        int32 InitialPhotoTrigger = 0;
        int32 PhotoTrigger = 0;
        int32 InitialWindowResizeRequest = 0;
        int32 WindowResizeRequest = 0;
        uint32 Revision = 0;
        bool bOwnsTemporaryScalability = false;
        bool bOverridesScalability = false;
        bool bWrotePhotoDir = false;
        bool bStatusDirty = false;
        BridgeQuality::FSceneStatus SceneStatus;
        bool bCaveHitLighting = false;
        bool bAppliedRenderPercentageByCode = false;
        bool bForceApplyRenderPercentage = false;
        int32 PreviousGroups[GroupFieldCount]{};
        FDetailValues ActiveDetails;
        FDetailValues AppliedFields;
        float AppliedRenderPercentage = INDEX_NONE;
        FIntPoint LastViewportSize = FIntPoint::ZeroValue;
        uint64 ReportedDimensions = 0;
        BridgeUpscaling::FSettings Upscaling;
        BridgeUpscaling::EMethod ReportedUpscaler = BridgeUpscaling::EMethod::Pending;
        BridgeFrameGeneration::FStatus FrameGeneration;
    };

    FDetailValues ReadDetails(const FQualityState& State, bool* bRetryRead = nullptr);

    FQualityState& Quality()
    {
        static FQualityState State = []
        {
            FQualityState Value;
            if (!FParse::Value(FCommandLine::Get(), TEXT("BridgeQualityFile="), Value.Path))
            {
                Value.Path = FPlatformMisc::GetEnvironmentVariable(TEXT("MCUE_QUALITY_FILE"));
            }
            if (!Value.Path.IsEmpty())
            {
                Value.Path = FPaths::ConvertRelativePathToFull(Value.Path);
                Value.DetailsPath = FPaths::Combine(FPaths::GetPath(Value.Path), TEXT("minecraftue-graphics.txt"));
                const FDetailValues Initial = ReadDetails(Value);
                const int32 ConfiguredEdge = Initial.Values[RegionEdge];
                if (ConfiguredEdge != INDEX_NONE) Value.TerrainRegionEdge = ConfiguredEdge;
                if (Initial.Values[PhotoTriggerField] != INDEX_NONE)
                {
                    Value.InitialPhotoTrigger = Initial.Values[PhotoTriggerField];
                    Value.PhotoTrigger = Value.InitialPhotoTrigger;
                }
                if (Initial.Values[WindowResizeRequestField] != INDEX_NONE)
                {
                    Value.InitialWindowResizeRequest = Initial.Values[WindowResizeRequestField];
                    Value.WindowResizeRequest = Value.InitialWindowResizeRequest;
                }
            }
            FString Launch;
            if (FParse::Value(FCommandLine::Get(), TEXT("BridgeQuality="), Launch))
            {
                Value.LaunchPreset = Parse(Launch);
                if (Value.LaunchPreset == Invalid)
                {
                    UE_LOG(LogMinecraftBridgeQuality, Warning, TEXT("Unknown BridgeQuality '%s'; using Auto."), *Launch);
                    Value.LaunchPreset = Automatic;
                }
            }
            return Value;
        }();
        return State;
    }

    bool Enabled(const TCHAR* Name)
    {
        const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
        return Variable && Variable->GetBool();
    }

    void BeginTemporaryScalability(FQualityState& State)
    {
        for (int32 Index = 0; Index < GroupFieldCount; ++Index)
        {
            State.PreviousGroups[Index] = IConsoleManager::Get().FindConsoleVariable(Fields[Index])->GetInt();
        }
        if (Scalability::IsTemporaryQualityLevelActive())
        {
            return;
        }
        // Leave unrelated groups eligible for normal engine writes while protecting the saved baseline.
        Scalability::FQualityLevels Unmanaged(false);
        Unmanaged.ResolutionQuality = -1;
        Unmanaged.ViewDistanceQuality = -1;
        Unmanaged.AntiAliasingQuality = -1;
        Unmanaged.ShadowQuality = -1;
        Unmanaged.GlobalIlluminationQuality = -1;
        Unmanaged.ReflectionQuality = -1;
        Unmanaged.PostProcessQuality = -1;
        Unmanaged.TextureQuality = -1;
        Unmanaged.EffectsQuality = -1;
        Unmanaged.FoliageQuality = -1;
        Unmanaged.ShadingQuality = -1;
        Unmanaged.LandscapeQuality = -1;
        Scalability::ToggleTemporaryQualityLevels(true, Unmanaged);
        State.bOwnsTemporaryScalability = true;
    }

    FDetailValues ReadDetails(const FQualityState& State, bool* bRetryRead)
    {
        FDetailValues Details;
        if (State.DetailsPath.IsEmpty()) return Details;
        const int64 Bytes = IFileManager::Get().FileSize(*State.DetailsPath);
        if (Bytes < 0) return Details;
        if (Bytes > 8192)
        {
            return State.ActiveDetails;
        }
        FString Text;
        if (!FFileHelper::LoadFileToString(Text, *State.DetailsPath))
        {
            if (bRetryRead) *bRetryRead = true;
            return State.ActiveDetails;
        }
        TArray<FString> Lines;
        Text.ParseIntoArrayLines(Lines);
        for (const FString& Line : Lines)
        {
            FString Key;
            FString Value;
            if (!Line.Split(TEXT("="), &Key, &Value)) continue;
            Key.TrimStartAndEndInline();
            Value.TrimStartAndEndInline();
            int32 Number = 0;
            if (!LexTryParseString(Number, *Value) || FString::FromInt(Number) != Value) continue;
            for (const FDetailSpec& Spec : DetailSpecs)
            {
                if (!Key.Equals(Spec.Key, ESearchCase::IgnoreCase) || Number < Spec.Min || Number > Spec.Max) continue;
                if ((Spec.Field == MegaLightSamples && Number == 3) || (Spec.Field == RegionEdge && Number == 3) ||
                    (Spec.Field == AntiAliasingMethod && Number == 3) ||
                    (Spec.Field == FogGrid && Number > 0 && Number < 4) ||
                    (Spec.Field == RenderResolutionField && Number > 0 && Number < 360) ||
                    (Spec.Field == FrameGenMultiplierField && Number == 1) ||
                    (Spec.Field == SpgTraceResolution && Number != 4 && Number != 8 && Number != 16) ||
                    (Spec.Field == RadianceProbeResolution && Number != 16 && Number != 32))
                {
                    break;
                }
                Details.Values[Spec.Field] = Number;
                break;
            }
        }
        return Details;
    }

    int32 DetailOrDefault(const FDetailValues& Details, EQualityField Field, int32 Default)
    {
        const int32 Value = Details.Values[Field];
        return Value == INDEX_NONE ? Default : Value;
    }

    void ApplyPresetLightingFields(FDetailValues& Chosen, const FDetailValues& Details, const FPresetProfile& Preset)
    {
        const bool bHardwareTracing = Chosen.Values[HardwareTracing] == 1;
        const bool bHardwareGi = bHardwareTracing && Chosen.Values[HardwareGi] == 1;
        const int32 GiMode = DetailOrDefault(Details, HighVisualGiField, Preset.GiMode);
        const bool bHitLighting = bHardwareGi && GiMode == 2;
        const bool bSoftwareGi = !bHardwareGi || GiMode == 1;
        const int32 ShadowMode = DetailOrDefault(Details, HighVisualShadowsField, Preset.ShadowBackend);
        const bool bCsm = ShadowMode == 0;
        const bool bTunedVsm = ShadowMode == 1;
        Chosen.Values[HitLighting] = bHitLighting;
        Chosen.Values[LightingMode] = bHitLighting ? 1 : 0;
        Chosen.Values[SpgHardwareTracing] = !bSoftwareGi;
        Chosen.Values[RadianceHardwareTracing] = !bSoftwareGi;
        Chosen.Values[SceneDirectHardwareTracing] = !bSoftwareGi;
        Chosen.Values[RadiosityHardwareTracing] = !bSoftwareGi;
        Chosen.Values[TranslucencyVolumeHardwareTracing] = !bSoftwareGi;
        const bool bHardReflections = bHardwareTracing && Chosen.Values[HardwareReflections] == 1 &&
            DetailOrDefault(Details, ReflectionHardwareTracing, Preset.ReflectionHardwareTracing) != 0;
        Chosen.Values[ReflectionHardwareTracing] = bHardReflections;
        // Keep an exact-material reflection fallback where a hit has no valid cached lighting.
        Chosen.Values[ReflectionHitLightingFallback] = bHardReflections
            ? DetailOrDefault(Details, ReflectionHitLightingFallback, Preset.ReflectionHitFallback) : 0;
        Chosen.Values[SpgDownsample] = DetailOrDefault(Details, SpgDownsample, Preset.SpgDownsample);
        Chosen.Values[SpgIntegrateDownsample] = DetailOrDefault(Details, SpgIntegrateDownsample, Preset.SpgIntegrateDownsample);
        Chosen.Values[SpgTraceResolution] = DetailOrDefault(Details, SpgTraceResolution, Preset.SpgTraceResolution);
        Chosen.Values[RadianceBudget] = DetailOrDefault(Details, RadianceBudget, Preset.RadianceBudget);
        Chosen.Values[RadianceProbeResolution] = DetailOrDefault(Details, RadianceProbeResolution, Preset.RadianceProbeResolution);
        Chosen.Values[ReflectionBounces] = DetailOrDefault(Details, ReflectionBounces, Preset.ReflectionBounces);
        Chosen.Values[ReflectionRoughness] = DetailOrDefault(Details, ReflectionRoughness, Preset.ReflectionRoughness);
        Chosen.Values[FoliageReflectionRoughness] = Preset.FoliageReflectionRoughness;
        Chosen.Values[ReflectionScreenTraces] = DetailOrDefault(Details, ReflectionScreenTraces, Preset.ReflectionScreenTraces);
        const int32 DefaultOpaqueFoliage = Details.Values[HighVisualGiField] != INDEX_NONE
            ? int32(!bHitLighting) : Preset.OpaqueRayFoliage;
        Chosen.Values[OpaqueRayFoliage] = bHardwareTracing
            ? DetailOrDefault(Details, OpaqueRayFoliage, DefaultOpaqueFoliage) : 0;
        Chosen.Values[RigidTerrainShadowCache] = bTunedVsm;
        const int32 DefaultReflectionDownsample = Details.Values[ReflectionQuality] != INDEX_NONE
            ? (Details.Values[ReflectionQuality] >= 3 ? 1 : 2) : Preset.ReflectionDownsample;
        Chosen.Values[ReflectionDownsample] = DetailOrDefault(
            Details, HighVisualReflectionDownsampleField, DefaultReflectionDownsample);
        Chosen.Values[WaterReflectionDownsample] = DetailOrDefault(
            Details, WaterReflectionDownsample, Preset.WaterReflectionDownsample);
        Chosen.Values[WaterReflectionCheckerboard] = DetailOrDefault(
            Details, WaterReflectionCheckerboard, Preset.WaterReflectionCheckerboard);
        Chosen.Values[WaterRefractionDownsample] = Preset.WaterRefractionDownsample;
        Chosen.Values[ReflectionAsyncCompute] = DetailOrDefault(Details, ReflectionAsyncCompute, 0);
        Chosen.Values[OneFrameThreadLag] = DetailOrDefault(Details, OneFrameThreadLag, 0);
        Chosen.Values[VirtualShadows] = bCsm ? 0 : 1;
        Chosen.Values[CsmCascades] = bCsm ? DetailOrDefault(Details, CsmCascades, Preset.CsmCascades) : INDEX_NONE;
        Chosen.Values[CsmResolution] = bCsm ? DetailOrDefault(Details, CsmResolution, Preset.CsmResolution) : INDEX_NONE;
        Chosen.Values[CsmCullTerrainPages] = bCsm ? DetailOrDefault(Details, CsmCullTerrainPages, 1) : INDEX_NONE;
        // UE uses full-resolution integration if its active short-range AO grid disagrees.
        Chosen.Values[SpgShortRangeAoDownsample] = Chosen.Values[SpgIntegrateDownsample];
        Chosen.Values[VsmDirectionalBias] = bTunedVsm ? 0 : INDEX_NONE;
        Chosen.Values[VsmDirectionalMovingBias] = bTunedVsm ? 0 : INDEX_NONE;
        Chosen.Values[AntiAliasingMethod] = DetailOrDefault(Chosen, AntiAliasingMethod, AAM_TSR);
        Chosen.Values[DynamicResMode] = DetailOrDefault(Chosen, DynamicResMode, 0);
    }

    FDetailValues FieldsFor(const FQualityState& State, int32 PresetIndex, const FDetailValues& Details)
    {
        const FPresetProfile& Preset = PresetProfile(PresetIndex);
        FDetailValues Chosen = Details;
        Chosen.Values[ShadowQuality] = DetailOrDefault(Details, ShadowQuality, Preset.ShadowQuality);
        Chosen.Values[GlobalIlluminationQuality] = DetailOrDefault(Details, GlobalIlluminationQuality, Preset.GiQuality);
        Chosen.Values[ReflectionQuality] = DetailOrDefault(Details, ReflectionQuality, Preset.ReflectionQuality);
        Chosen.Values[PostProcessQuality] = Preset.PostProcessQuality;
        Chosen.Values[AntiAliasingQuality] = Preset.AntiAliasingQuality;
        Chosen.Values[RenderScale] = DetailOrDefault(Details, RenderScale, Preset.RenderScale);
        Chosen.Values[HistoryScale] = DetailOrDefault(Details, HistoryScale, Preset.HistoryScale);
        Chosen.Values[MegaLightsAllowed] = DetailOrDefault(Details, MegaLightsAllowed, Preset.MegaLightsAllowed);
        Chosen.Values[MegaLightSamples] = DetailOrDefault(Details, MegaLightSamples, Preset.MegaLightSamples);
        Chosen.Values[MegaLightBudget] = DetailOrDefault(Details, MegaLightBudget, Preset.MegaLightBudget);
        Chosen.Values[FallbackLightBudget] = DetailOrDefault(Details, FallbackLightBudget, Preset.FallbackLightBudget);
        Chosen.Values[ShadowRays] = DetailOrDefault(Details, ShadowRays, Preset.ShadowRays);
        Chosen.Values[TerrainRange] = DetailOrDefault(Details, TerrainRange, Preset.TerrainRange);
        Chosen.Values[GlassLightingCvar] = DetailOrDefault(Details, GlassLightingCvar, Preset.GlassLighting);
        Chosen.Values[EndBlackHoleStepsCvar] = Preset.EndBlackHoleSteps;

        const int32 RequestedMode = DetailOrDefault(Details, HardwareTracing, Preset.HardwareLighting);
        const bool bHardwareTracing = RequestedMode == 1 && BridgeQuality::HardwareRayTracingAvailable();
        const bool bSoftwareLumen = RequestedMode == 2 && DoesPlatformSupportLumenGI(GMaxRHIShaderPlatform);
        const bool bLumen = bHardwareTracing || bSoftwareLumen;
        Chosen.Values[HardwareTracing] = bHardwareTracing;
        Chosen.Values[SoftwareLumenField] = bSoftwareLumen;
        Chosen.Values[HardwareGi] = bLumen && DetailOrDefault(Details, HardwareGi, bSoftwareLumen ? 1 : Preset.HardwareGi) != 0;
        Chosen.Values[HardwareReflections] = bLumen &&
            DetailOrDefault(Details, HardwareReflections, bSoftwareLumen ? 1 : Preset.HardwareReflections) != 0;
        if (!bHardwareTracing)
        {
            Chosen.Values[MegaLightsAllowed] = 0;
        }
        if (bLumen)
        {
            for (int32 Index : {GlobalIlluminationQuality, ReflectionQuality})
            {
                Chosen.Values[Index] = FMath::Max(2, Chosen.Values[Index]);
            }
        }
        if (State.Upscaling.Requested != BridgeUpscaling::EMethod::TSR)
        {
            Chosen.Values[AntiAliasingMethod] = AAM_TSR;
            Chosen.Values[DynamicResMode] = 0;
        }
        else if (Details.Values[DynamicResField] == 1)
        {
            Chosen.Values[DynamicResMode] = 1;
            const int32 TargetFps = Details.Values[DynamicResTargetFpsField] != INDEX_NONE
                ? Details.Values[DynamicResTargetFpsField] : 60;
            Chosen.Values[DynamicResBudget] = TargetFps;
            Chosen.Values[RenderScale] = INDEX_NONE;
        }
        else if (Details.Values[DynamicResField] == 0)
        {
            Chosen.Values[DynamicResMode] = 0;
            Chosen.Values[DynamicResBudget] = INDEX_NONE;
        }

        const int32 ContactOn = DetailOrDefault(Details, ContactShadowsField, Preset.ContactShadows);
        Chosen.Values[ContactShadowLengthCvar] = ContactOn ? 65 : 0;

        const int32 CloudScalePct = DetailOrDefault(Details, CloudScale, Preset.CloudScale);
        Chosen.Values[VolumetricCloud] = CloudScalePct > 0;
        const int32 CloudMode = DetailOrDefault(Details, CloudRenderModeField, Preset.CloudRenderMode);
        const float CloudBudgetScale = CloudScalePct * 0.01f;
        Chosen.Values[CloudTargetModeCvar] = CloudMode >= 2 ? 3 : (CloudMode == 1 ? 2 : 0);
        const int32 BaseViewSamples = CloudMode >= 2 ? 168 : (CloudMode == 1 ? 112 : 88);
        const int32 BaseShadowSamples = CloudMode >= 2 ? 16 : (CloudMode == 1 ? 11 : 8);
        Chosen.Values[CloudViewSamplesCvar] = FMath::Max(2, FMath::RoundToInt(BaseViewSamples * CloudBudgetScale));
        Chosen.Values[CloudShadowSamplesCvar] = FMath::Max(2, FMath::RoundToInt(BaseShadowSamples * CloudBudgetScale));
        Chosen.Values[CloudSampleDistanceCvar] = 9;

        const int32 Layers = DetailOrDefault(Details, CloudLayersField, Preset.CloudLayers);
        Chosen.Values[CloudMidLayerCvar] = Layers >= 2 ? 100 : 0;
        Chosen.Values[CloudCirrusCvar] = Layers >= 3 ? 100 : 0;

        const int32 RequestedFogGrid = Details.Values[FogGrid] != INDEX_NONE
            ? Details.Values[FogGrid] : (Preset.VolumetricFog ? Preset.FogGrid : 0);
        Chosen.Values[VolumetricFog] = RequestedFogGrid > 0;
        // A disabled fog volume still retains the preset's grid for a later restore.
        Chosen.Values[FogGrid] = RequestedFogGrid > 0 ? RequestedFogGrid : Preset.FogGrid;

        Chosen.Values[WaterP1Cvar] = DetailOrDefault(Details, WaterP1Cvar, Preset.WaterP1);
        Chosen.Values[WaterP2Cvar] = DetailOrDefault(Details, WaterP2Cvar, Preset.WaterP2);
        Chosen.Values[WaterVolumeCvar] = DetailOrDefault(Details, WaterVolumeCvar, Preset.WaterVolume);
        Chosen.Values[WaterCausticsCvar] = DetailOrDefault(Details, WaterCausticsCvar, Preset.WaterCaustics);
        const int32 WaterParticles = DetailOrDefault(Details, WaterParticlesField, Preset.WaterParticles);
        Chosen.Values[WaterPlanktonCvar] = WaterParticles;
        Chosen.Values[WaterBubblesCvar] = WaterParticles;
        Chosen.Values[WaterP3Cvar] = DetailOrDefault(Details, WaterP3Cvar, Preset.WaterP3);
        Chosen.Values[WaterWavesCvar] = DetailOrDefault(Details, WaterWavesCvar, Preset.WaterWaves);
        if (Details.Values[WaterLensFxField] != INDEX_NONE)
        {
            Chosen.Values[WaterFilmCvar] = Details.Values[WaterLensFxField];
            Chosen.Values[WaterDistortionCvar] = Details.Values[WaterLensFxField];
        }

        ApplyPresetLightingFields(Chosen, Details, Preset);
        if (State.bCaveHitLighting && Chosen.Values[SpgHardwareTracing] == 1)
        {
            Chosen.Values[HitLighting] = 1;
            Chosen.Values[LightingMode] = 1;
        }
        if (Chosen.Values[MegaLightsAllowed] == 1)
        {
            // DownsampleMode scales per preset: 2x2 on Balanced/High, 2x1 checkerboard on Ultra, 1x1 full-res on Cinematic.
            Chosen.Values[MegaLightDownsample] = Preset.MegaLightDownsample;
            // The terrain BLAS has the cutout detail. An HZB hit can end the ray before
            // material evaluation sees the opening in a thin grate.
            Chosen.Values[MegaLightScreenTraces] = 0;
        }
        return Chosen;
    }

    void ApplyFields(FQualityState& State, const FDetailValues& Chosen)
    {
        bool bNewGroups = false;
        for (int32 Index = 0; Index < GroupFieldCount; ++Index)
        {
            bNewGroups |= Chosen.Values[Index] != INDEX_NONE;
        }
        if (bNewGroups && !State.bOverridesScalability)
        {
            BeginTemporaryScalability(State);
        }
        if (bNewGroups || (State.bOverridesScalability && !State.bOwnsTemporaryScalability))
        {
            for (int32 Index = 0; Index < GroupFieldCount; ++Index)
            {
                IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Fields[Index]);
                const int32 Target = Chosen.Values[Index] == INDEX_NONE ? State.PreviousGroups[Index] : Chosen.Values[Index];
                if (Variable->GetInt() != Target) Variable->SetWithCurrentPriority(Target);
            }
        }
        if (!bNewGroups && State.bOwnsTemporaryScalability)
        {
            Scalability::ToggleTemporaryQualityLevels(false);
            State.bOwnsTemporaryScalability = false;
        }
        State.bOverridesScalability = bNewGroups;

        static const FName Tag(TEXT("MinecraftBridgeQuality"));
        const bool bDynamicRes = Chosen.Values[DynamicResMode] == 1;
        const bool bFsr = State.Upscaling.Active == BridgeUpscaling::EMethod::FSR;
        const bool bFsrCustom = bFsr && State.Upscaling.bCustomScale && !bDynamicRes;
        const bool bFsrPreset = bFsr && !bFsrCustom;
        const float RenderPercentage = (bDynamicRes || bFsrPreset) ? 0.0f
            : (State.Upscaling.RenderPercentage > 0.0f ? State.Upscaling.RenderPercentage : float(Chosen.Values[RenderScale]));
        const bool bUseCodePriority = bFsrCustom;
        // FSR applies its quality mode at ECVF_SetByCode and restores on disable; custom FSR target heights overwrite SetByCode directly.
        if (bFsrPreset)
        {
            if (State.AppliedRenderPercentage > 0.0f && !State.bAppliedRenderPercentageByCode)
            {
                if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Fields[RenderScale]))
                {
                    Variable->Unset(ECVF_SetByGameOverride, Tag);
                }
            }
            State.AppliedRenderPercentage = INDEX_NONE;
            State.bAppliedRenderPercentageByCode = false;
        }
        else if (!FMath::IsNearlyEqual(RenderPercentage, State.AppliedRenderPercentage, 0.001f) ||
            bUseCodePriority != State.bAppliedRenderPercentageByCode ||
            (bFsrCustom && State.bForceApplyRenderPercentage))
        {
            if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Fields[RenderScale]))
            {
                if (bUseCodePriority)
                {
                    if (State.AppliedRenderPercentage > 0.0f && !State.bAppliedRenderPercentageByCode)
                    {
                        Variable->Unset(ECVF_SetByGameOverride, Tag);
                    }
                    Variable->Set(RenderPercentage, ECVF_SetByCode);
                }
                else if (RenderPercentage > 0.0f)
                {
                    Variable->Set(RenderPercentage, ECVF_SetByGameOverride, Tag);
                }
                else
                {
                    Variable->Unset(ECVF_SetByGameOverride, Tag);
                }
            }
            State.AppliedRenderPercentage = RenderPercentage;
            State.bAppliedRenderPercentageByCode = bUseCodePriority;
        }
        State.bForceApplyRenderPercentage = false;
        for (int32 Index = GroupFieldCount; Index < UE_ARRAY_COUNT(Fields); ++Index)
        {
            if (Index == RenderScale || Chosen.Values[Index] == State.AppliedFields.Values[Index]) continue;
            if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Fields[Index]))
            {
                const int32 Target = Chosen.Values[Index];
                if (Target != INDEX_NONE)
                {
                    if (Index == ReflectionRoughness || Index == FoliageReflectionRoughness || Index == TonemapperSharpen ||
                        Index == CloudCoverageCvar || Index == CloudMidLayerCvar ||
                        Index == CloudCirrusCvar || Index == WaterLabPbrNormalsCvar)
                    {
                        Variable->Set(Target * 0.01f, ECVF_SetByGameOverride, Tag);
                    }
                    else if (Index == DynamicResBudget)
                    {
                        Variable->Set(1000.0f / FMath::Max(1, Target), ECVF_SetByGameOverride, Tag);
                    }
                    else if (Index == ContactShadowLengthCvar || Index == VsmDirectionalBias ||
                        Index == VsmDirectionalMovingBias)
                    {
                        Variable->Set(float(Target), ECVF_SetByGameOverride, Tag);
                    }
                    else
                    {
                        Variable->Set(Target, ECVF_SetByGameOverride, Tag);
                    }
                }
                else if (State.AppliedFields.Values[Index] != INDEX_NONE)
                {
                    Variable->Unset(ECVF_SetByGameOverride, Tag);
                }
            }
        }
        State.AppliedFields = Chosen;
    }

    class FBridgeQualityTrace final : public FSceneViewExtensionBase
    {
    public:
        explicit FBridgeQualityTrace(const FAutoRegister& AutoRegister) : FSceneViewExtensionBase(AutoRegister) {}

        void SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& View,
            FPostProcessingPassDelegateArray& Callbacks, bool) override
        {
            if (Pass == EPostProcessingPass::BeforeDOF && !View.bIsSceneCapture)
            {
                Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FBridgeQualityTrace::ReadSizes));
            }
        }

        TAtomic<uint64> Dimensions{0};

    private:
        FScreenPassTexture ReadSizes(FRDGBuilder& Graph, const FSceneView& View, const FPostProcessMaterialInputs& Inputs)
        {
            const FIntPoint Input = Inputs.GetInput(EPostProcessMaterialInput::SceneColor).ViewRect.Size();
            const FIntPoint Output = View.UnscaledViewRect.Size();
            Dimensions.Store(uint64(uint16(Input.X)) | (uint64(uint16(Input.Y)) << 16) |
                (uint64(uint16(Output.X)) << 32) | (uint64(uint16(Output.Y)) << 48));
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }
    };

#if !UE_BUILD_SHIPPING && CSV_PROFILER
    class FBridgePerformanceCapture
    {
    public:
        explicit FBridgePerformanceCapture(const FString& InRoot)
            : Root(InRoot), RequestFile(Root / TEXT("capture.request")) {}

        void Tick(bool bReady, uint32 Scene, uint64 Dims, const FTransform& Camera, int32 Lights)
        {
            const double Now = FPlatformTime::Seconds();
            const auto& State = Quality();
            const bool bChanged = LastScene != Scene || LastRevision != State.Revision || LastDims != Dims;
            LastScene = Scene;
            LastRevision = State.Revision;
            LastDims = Dims;
            if (!bReady || !Dims || bChanged)
            {
                WarmUntil = Now + 5.0;
            }

            FCsvProfiler* Csv = FCsvProfiler::Get();
            const bool bCsvBusy = Csv->IsCapturing() || Csv->IsWritingFile();
            if (!ActiveDir.IsEmpty())
            {
                bChangedDuringCapture |= bChanged;
                if (!bCsvBusy && GFrameCounter > StartFrame + 1)
                {
                    if (!bTraceStopRequested)
                    {
                        bTraceStopped = FTraceAuxiliary::Stop();
                        bTraceStopRequested = true;
                    }
                    if (bTraceStopped && FTraceAuxiliary::IsConnected())
                    {
                        return;
                    }
                    RestoreTraceChannels();
                    const bool bHasFiles = bTraceStopped && IFileManager::Get().FileSize(*(ActiveDir / TEXT("timing.utrace"))) > 0 &&
                        IFileManager::Get().FileSize(*(ActiveDir / TEXT("frames.csv"))) > 0;
                    const TCHAR* Status = !bHasFiles ? TEXT("incomplete") :
                        bChangedDuringCapture ? TEXT("scene_settings_or_resolution_changed") : TEXT("complete");
                    const bool bSaved = FFileHelper::SaveStringToFile(Status, *(ActiveDir / TEXT("status.txt")));
                    UE_LOG(LogMinecraftBridgeQuality, Display, TEXT("BridgePerformance %s: %s"),
                        bSaved ? Status : TEXT("status_write_failed"), *ActiveDir);
                    ActiveDir.Reset();
                }
                return;
            }

            if (Now < WarmUntil || Now < NextPoll)
            {
                return;
            }
            NextPoll = Now + 0.25;
            auto& Files = IFileManager::Get();
            if (!Files.FileExists(*RequestFile))
            {
                return;
            }
            if (bCsvBusy || FTraceAuxiliary::IsConnected())
            {
                return; // Keep the request pending while another capture owns a profiler.
            }
            if (!Files.Delete(*RequestFile, true))
            {
                UE_LOG(LogMinecraftBridgeQuality, Warning, TEXT("Cannot consume profiling request: %s"), *RequestFile);
                return;
            }

            const FString Dir = Root / FString::Printf(TEXT("capture-%s-%s"),
                *FDateTime::UtcNow().ToString(TEXT("%Y%m%dT%H%M%SZ")), *FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8));
            if (!Files.MakeDirectory(*Dir, true) || !WriteMetadata(Dir, Scene, Dims, Camera, Lights))
            {
                UE_LOG(LogMinecraftBridgeQuality, Error, TEXT("Cannot write performance capture metadata: %s"), *Dir);
                return;
            }

            FTraceAuxiliary::FOptions TraceOptions;
            TraceOptions.bExcludeTail = true;
            EnableTraceChannels();
            if (!FTraceAuxiliary::Start(FTraceAuxiliary::EConnectionType::File, *(Dir / TEXT("timing.utrace")),
                nullptr, &TraceOptions))
            {
                RestoreTraceChannels();
                UE_LOG(LogMinecraftBridgeQuality, Error, TEXT("Cannot start performance trace: %s"), *Dir);
                return;
            }
            ActiveDir = Dir;
            StartFrame = GFrameCounter;
            bChangedDuringCapture = false;
            bTraceStopRequested = false;
            Csv->BeginCapture(FrameCount, Dir, TEXT("frames.csv"));
            UE_LOG(LogMinecraftBridgeQuality, Display, TEXT("BridgePerformance capturing %d frames: %s"),
                FrameCount, *Dir);
        }

    private:
        static constexpr int32 FrameCount = 240;

        void EnableTraceChannels()
        {
            TStringBuilder<256> Active;
            FTraceAuxiliary::GetActiveChannelsString(Active);
            TArray<FString> Previous;
            FString(Active.ToString()).ParseIntoArray(Previous, TEXT(","));
            constexpr const TCHAR* Channels[] = {TEXT("cpu"), TEXT("gpu"), TEXT("frame"), TEXT("bookmark")};
            TArray<FString> Added;
            for (const TCHAR* Channel : Channels)
            {
                if (!Previous.Contains(Channel)) Added.Emplace(Channel);
            }
            AddedTraceChannels = FString::Join(Added, TEXT(","));
            if (!AddedTraceChannels.IsEmpty()) FTraceAuxiliary::EnableChannels(*AddedTraceChannels);
        }

        void RestoreTraceChannels()
        {
            if (!AddedTraceChannels.IsEmpty()) FTraceAuxiliary::DisableChannels(*AddedTraceChannels);
            AddedTraceChannels.Reset();
        }

        static bool WriteMetadata(const FString& Dir, uint32 Scene, uint64 Dims, const FTransform& Camera, int32 Lights)
        {
            const auto& State = Quality();
            const TCHAR* Label = State.ActivePreset >= 0 ? PresetNames[State.ActivePreset] : TEXT("Auto");
            FString Info = FString::Printf(
                TEXT("engine=%s\npreset=%s\nscene=%u\nqualityRevision=%u\nframes=%d\ninput=%ux%u\noutput=%ux%u\n")
                TEXT("lumenGi=%d\nhardwareGi=%d\nhardwareReflections=%d\nmegaLights=%d\nactiveBlockLightProxies=%d\n")
                TEXT("cameraUE=%s\nrotationUE=%s\nHighVisualCsmDistanceBlocks=%d\nHighVisualLocalShadowRange=%d\n"),
                *FEngineVersion::Current().ToString(), Label, Scene, State.Revision, FrameCount,
                uint32(Dims & 0xffff), uint32((Dims >> 16) & 0xffff), uint32((Dims >> 32) & 0xffff), uint32(Dims >> 48),
                BridgeQuality::LumenGiEnabled(), BridgeQuality::HardwareGiEnabled(),
                BridgeQuality::HardwareReflectionsEnabled(), BridgeQuality::MegaLights(),
                Lights, *Camera.GetLocation().ToString(), *Camera.Rotator().ToString(),
                BridgeQuality::HighVisualCsmDistance(), BridgeQuality::HighVisualLocalShadowRange());
            constexpr const TCHAR* ExtraFields[] = {TEXT("r.RDG.AsyncCompute"), TEXT("r.Lumen.AsyncCompute"),
                TEXT("r.Lumen.DiffuseIndirect.Allow"), TEXT("r.Lumen.Reflections.Allow"), TEXT("r.VSync"),
                TEXT("r.GTSyncType"), TEXT("t.MaxFPS"), TEXT("mcue.Shadows.LightAngleStep"),
                TEXT("r.VolumetricCloud.ShadowMap.MaxResolution"), TEXT("r.VolumetricCloud.SkyAO.MaxResolution"),
                TEXT("r.VolumetricFog.GridSizeZ"), TEXT("r.Water.SingleLayer.Reflection"),
                TEXT("r.Lumen.Reflections.RadianceCache")};
            const auto AppendField = [&Info](const TCHAR* Name)
            {
                if (const auto* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
                {
                    Info += FString::Printf(TEXT("%s=%s\n"), Name, *Variable->GetString());
                }
            };
            for (const TCHAR* Field : Fields) AppendField(Field);
            for (const TCHAR* Field : ExtraFields) AppendField(Field);
            return FFileHelper::SaveStringToFile(Info, *(Dir / TEXT("settings.txt")),
                FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        }

        const FString Root;
        const FString RequestFile;
        FString ActiveDir;
        FString AddedTraceChannels;
        double WarmUntil = 0;
        double NextPoll = 0;
        uint64 LastDims = 0;
        uint64 StartFrame = 0;
        uint32 LastScene = 0;
        uint32 LastRevision = MAX_uint32;
        bool bChangedDuringCapture = false;
        bool bTraceStopRequested = false;
        bool bTraceStopped = false;
    };
#endif
}

int32 BridgeQuality::StartupFrameGenerationBackend()
{
    return ReadDetails(Quality()).Values[FrameGenBackendField];
}

void BridgeQuality::Tick()
{
    FQualityState& State = Quality();
    const double Now = FPlatformTime::Seconds();
    if (Now < State.NextRead)
    {
        return;
    }
    State.NextRead = Now + 0.10;
    bool bReadSettings = State.ActivePreset == Invalid;
    if (State.ActivePreset == Invalid)
    {
        if (GDynamicRHI)
        {
            FRHIMemoryStats Memory;
            RHIGetMemoryStats(Memory);
            State.LocalVramBudget = Memory.BudgetLocal;
            if (State.LocalVramBudget > 0)
            {
                State.VramBudgetSource = TEXT("BudgetLocal");
            }
            else
            {
                // DX12 initializes this estimate before its live local-budget cache is populated.
                FTextureMemoryStats TextureMemory;
                RHIGetTextureMemoryStats(TextureMemory);
                if (TextureMemory.TotalGraphicsMemory > 0)
                {
                    State.LocalVramBudget = uint64(TextureMemory.TotalGraphicsMemory);
                    State.VramBudgetSource = TEXT("TextureMemoryStats");
                }
            }
        }
        State.DedicatedVideoMemory = GRHIGlobals.GpuInfo.DedicatedVideoMemory;
        State.AutomaticPreset = ChooseAutomaticPreset(State.DedicatedVideoMemory, State.LocalVramBudget);
    }
    if (!State.Path.IsEmpty())
    {
        const FSettingsFileStamp QualityStamp = ReadSettingsFileStamp(State.Path);
        const FSettingsFileStamp DetailsStamp = ReadSettingsFileStamp(State.DetailsPath);
        bReadSettings = bReadSettings || Now >= State.NextContentRead ||
            QualityStamp != State.LastQualityStamp || DetailsStamp != State.LastDetailsStamp;
        State.LastQualityStamp = QualityStamp;
        State.LastDetailsStamp = DetailsStamp;
    }

    int32 Requested = bReadSettings ? State.LaunchPreset : State.RequestedPreset;
    bool bRetryRead = false;
    if (bReadSettings && !State.Path.IsEmpty())
    {
        const int64 Bytes = IFileManager::Get().FileSize(*State.Path);
        FString Text;
        bRetryRead = Bytes >= 0 && Bytes <= 128 && !FFileHelper::LoadFileToString(Text, *State.Path);
        const bool bReadError = Bytes > 128 || bRetryRead;
        Text.TrimStartAndEndInline();
        if (bReadError || !Text.IsEmpty())
        {
            Requested = bReadError ? Invalid : Parse(Text);
            if (Requested == Invalid)
            {
                if (bReadError) Text = TEXT("<unreadable>");
                UE_CLOG(Text != State.LastValue, LogMinecraftBridgeQuality, Warning,
                    TEXT("Invalid value in BridgeQualityFile; keeping the current quality."));
                State.LastValue = MoveTemp(Text);
                Requested = State.RequestedPreset == Invalid ? State.LaunchPreset : State.RequestedPreset;
            }
        }
    }
    const int32 Selected = Requested == Automatic ? State.AutomaticPreset : Requested;
    const FDetailValues Details = bReadSettings ? ReadDetails(State, &bRetryRead) : State.ActiveDetails;
    if (bReadSettings)
    {
        State.NextContentRead = bRetryRead ? Now : Now + 1.0;
    }

    const int32 FrameGenerationMultiplier = DetailOrDefault(Details, FrameGenMultiplierField, 0);
    const BridgeFrameGeneration::FStatus FrameGeneration = BridgeFrameGeneration::Update(
        Details.Values[FrameGenBackendField], FrameGenerationMultiplier);
    const bool bFrameGenerationChanged = FrameGeneration != State.FrameGeneration;
    const FString FrameGenerationTrace = BridgeFrameGeneration::TraceStatus();
    using BridgeUpscaling::EMethod;
    const EMethod Observed = BridgeUpscaling::ObservedMethod();
    const uint64 ObservedDims = BridgeUpscaling::ObservedDimensions();
    const FIntPoint ViewportSize = (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
        ? GEngine->GameViewport->Viewport->GetSizeXY() : FIntPoint::ZeroValue;
    const int32 TargetHeight = Details.Values[RenderResolutionField] != INDEX_NONE
        ? Details.Values[RenderResolutionField] : 0;
    const bool bDynamicResRequested = Details.Values[UpscalerField] == INDEX_NONE && Details.Values[DynamicResField] == 1;
    const int32 EffectiveTargetHeight = bDynamicResRequested ? 0 : TargetHeight;
    const bool bSettingsChanged = Requested != State.RequestedPreset || Selected != State.ActivePreset ||
        Details != State.ActiveDetails;
    const bool bViewportScaleChanged = !bSettingsChanged && EffectiveTargetHeight > 0 &&
        ViewportSize.Y > 0 && ViewportSize != State.LastViewportSize;
    const bool bDimensionsChanged = ObservedDims != State.ReportedDimensions;
    const bool bRuntimeFallback = !bSettingsChanged && State.Upscaling.Active != EMethod::TSR &&
        Observed != EMethod::Pending && Observed != State.Upscaling.Active;
    if (!bSettingsChanged && !bViewportScaleChanged && !bRuntimeFallback && !bFrameGenerationChanged &&
        Observed == State.ReportedUpscaler && !bDimensionsChanged && FrameGenerationTrace.IsEmpty() &&
        !(State.bStatusDirty && Now >= State.NextStatusWrite))
    {
        return;
    }
    if (bSettingsChanged || bViewportScaleChanged || bRuntimeFallback)
    {
        const bool bWasCustomFsr = State.Upscaling.Active == EMethod::FSR && State.Upscaling.bCustomScale;
        if (bSettingsChanged || bViewportScaleChanged)
        {
            if (bSettingsChanged)
            {
#if !UE_BUILD_SHIPPING
                const int32 NextDebugOverlay = Details.Values[DebugOverlayField];
                if (NextDebugOverlay != State.LastDebugOverlay)
                {
                    State.LastDebugOverlay = NextDebugOverlay;
                    ++State.DebugOverlayRevision;
                }
#endif
                const int32 NextPhotoTrigger = Details.Values[PhotoTriggerField];
                if (NextPhotoTrigger != INDEX_NONE && NextPhotoTrigger > State.PhotoTrigger)
                {
                    State.PhotoTrigger = NextPhotoTrigger;
                }
                const int32 NextWindowResize = Details.Values[WindowResizeRequestField];
                if (NextWindowResize != INDEX_NONE && NextWindowResize > State.WindowResizeRequest)
                {
                    State.WindowResizeRequest = NextWindowResize;
                }
            }
            State.Upscaling = BridgeUpscaling::Resolve(Details.Values[UpscalerField],
                Details.Values[UpscalerQualityField], EffectiveTargetHeight, ViewportSize.Y);
            State.LastViewportSize = ViewportSize;
        }
        else
        {
            UE_LOG(LogMinecraftBridgeQuality, Warning, TEXT("%s was not active in the game view; falling back to TSR."),
                BridgeUpscaling::Name(State.Upscaling.Active));
            State.Upscaling.Active = EMethod::TSR;
            if (EffectiveTargetHeight > 0 && ViewportSize.Y > 0)
            {
                State.Upscaling.bCustomScale = true;
                State.Upscaling.RenderPercentage = FMath::Clamp(
                    float(EffectiveTargetHeight) * 100.0f / float(ViewportSize.Y), 33.0f, 150.0f);
            }
            else
            {
                State.Upscaling.bCustomScale = false;
                State.Upscaling.RenderPercentage = 0.0f;
            }
            State.LastViewportSize = ViewportSize;
        }
        const bool bForceFsrQualityRefresh = bWasCustomFsr &&
            State.Upscaling.Active == EMethod::FSR && !State.Upscaling.bCustomScale;
        BridgeUpscaling::Apply(State.Upscaling, bForceFsrQualityRefresh);
        State.bForceApplyRenderPercentage = State.Upscaling.Active == EMethod::FSR && State.Upscaling.bCustomScale;
        ApplyFields(State, FieldsFor(State, Selected, Details));
        State.ActiveDetails = Details;
        State.RequestedPreset = Requested;
        State.ActivePreset = Selected;
        ++State.Revision;
    }
    State.ReportedUpscaler = BridgeUpscaling::ObservedMethod();
    State.ReportedDimensions = ObservedDims;
    State.FrameGeneration = FrameGeneration;
    FString Effective;
    for (const TCHAR* Field : Fields)
    {
        if (const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Field))
        {
            Effective += FString::Printf(TEXT(" %s=%s"), Field, *Variable->GetString());
        }
    }
    for (const TCHAR* Field : {TEXT("mcue.Clipmap.Enabled"), TEXT("mcue.Clipmap.AutoLoad"), TEXT("mcue.Clipmap.Radius"),
        TEXT("mcue.Clipmap.LoadBudget"), TEXT("mcue.Clipmap.Quality"), TEXT("mcue.Clipmap.CustomDensityPercent"),
        TEXT("mcue.Clipmap.CustomMaxVoxelSize"),
        TEXT("r.MegaLights.EnableForProject"), TEXT("r.MegaLights.ScreenTraces.Quality"),
        TEXT("r.MegaLights.HardwareRayTracing.EvaluateMaterialMode"), TEXT("r.MegaLights.Temporal"),
        TEXT("r.MegaLights.Temporal.MaxFramesAccumulated"), TEXT("r.MegaLights.Temporal.HistoryDistanceThreshold"),
        TEXT("r.MegaLights.Temporal.MinFramesAccumulatedForHistoryMiss"), TEXT("r.MegaLights.Temporal.NeighborhoodClampScale")})
    {
        if (const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Field))
        {
            Effective += FString::Printf(TEXT(" %s=%s"), Field, *Variable->GetString());
        }
    }
    const TCHAR* Label = PresetNames[Selected];
    const TCHAR* RequestedLabel = Requested == Automatic ? TEXT("Auto") : PresetNames[Requested];
    const FString Upscaling = FString::Printf(
        TEXT(" Upscaler=%s RequestedUpscaler=%s RenderedUpscaler=%s UpscalerQuality=%d UpscalerFallback=%d"),
        BridgeUpscaling::Name(State.Upscaling.Active), BridgeUpscaling::Name(State.Upscaling.Requested),
        BridgeUpscaling::Name(State.ReportedUpscaler), State.Upscaling.Quality,
        State.Upscaling.Active != State.Upscaling.Requested);
    static const bool bTraceQuality = FParse::Param(FCommandLine::Get(), TEXT("BridgeQualityTrace"));
    UE_CLOG(bTraceQuality && (bSettingsChanged || bViewportScaleChanged || bRuntimeFallback), LogMinecraftBridgeQuality, Display,
        TEXT("BridgeQuality %s:%s%s"), Label, *Effective, *Upscaling);
    UE_CLOG(bFrameGenerationChanged, LogMinecraftBridgeQuality, Verbose,
        TEXT("FrameGeneration %s modes=%d multiplier=%d restart=%d"),
        BridgeFrameGeneration::Name(FrameGeneration.Backend), FrameGeneration.SupportedModes,
        FrameGeneration.Multiplier, FrameGeneration.bRestartRequired);
    State.bStatusDirty = false;
    if (!State.Path.IsEmpty() && IFileManager::Get().DirectoryExists(*FPaths::GetPath(State.Path)))
    {
        if (!State.bWrotePhotoDir)
        {
            const FString PhotoDir = FPaths::ConvertRelativePathToFull(FPaths::ScreenShotDir() / TEXT("PathTracing"));
            State.bWrotePhotoDir = FFileHelper::SaveStringToFile(PhotoDir + TEXT("\n"),
                *FPaths::Combine(FPaths::GetPath(State.Path), TEXT("minecraftue-photo-dir.txt")),
                FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        }
        const IConsoleVariable* ShadowBias = IConsoleManager::Get().FindConsoleVariable(
            TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional"));
        const FVector2f WaterScale = WaterOpticalScale();
        const int32 Tier = PresetTier();
        const uint32 RenderInW = uint32(ObservedDims & 0xffff);
        const uint32 RenderInH = uint32((ObservedDims >> 16) & 0xffff);
        const uint32 RenderOutW = uint32((ObservedDims >> 32) & 0xffff);
        const uint32 RenderOutH = uint32(ObservedDims >> 48);
        const FString Status = FString::Printf(
            TEXT("%s HWRT=%d MegaLights=%d CloudSamples=%.2f\n%s\n")
            TEXT("DetailsVersion=2 RendererPid=%u QualityPreset=%s RequestedQuality=%s DedicatedVramMiB=%llu VramBudgetMiB=%llu ")
            TEXT("VramBudgetSource=%s ")
            TEXT("ShadowLodBias=%.2f RayTracingAvailable=%d LumenGi=%d HardGi=%d HardReflections=%d ")
            TEXT("TranslucencyReflections=%d DirectionalRayShadows=%d SunShadowSmooth=%d RegionChunks=%d DynamicRange=%d DynamicBudget=%d ")
            TEXT("ExposureMode=%d ExposureBias=%d LocalExposure=%d CaveBrightness=%d BlockLightIntensity=%d ")
            TEXT("BloomIntensity=%d Saturation=%d Contrast=%d ColorTemp=%d VignetteIntensity=%d MotionBlur=%d ")
            TEXT("CloudLayers=%d CloudShadows=%d FogDensity=%d RainWetness=%d PuddleDepressions=%d PrecipDensity=%d ")
            TEXT("WaterAbsorption=%d WaterScattering=%d WaterP3=%d WaterWaves=%d HighVisualLocalShadowRange=%d ")
            TEXT("SoftwareLumen=%d LumenReflections=%d HighVisualCsmDistanceBlocks=%d CaveHitLighting=%d%s\n")
            TEXT("FrameGenBackend=%s FrameGenModes=%d FrameGenMultiplier=%d FrameGenRestartRequired=%d\n")
            TEXT("RenderInput=%ux%u RenderOutput=%ux%u\n"),
            Label, HardwareLighting(), MegaLights(), CloudSamples(), *Effective,
            FPlatformProcess::GetCurrentProcessId(), Label, RequestedLabel,
            State.DedicatedVideoMemory / MiB, State.LocalVramBudget / MiB, State.VramBudgetSource,
            ShadowBias ? ShadowBias->GetFloat() : 0.0f,
            HardwareRayTracingAvailable(), LumenGiEnabled(), HardwareGiEnabled(), HardwareReflectionsEnabled(),
            TranslucencyReflectionsEnabled(), DirectionalRayShadows(), SunShadowSmooth(Tier),
            TerrainRegionEdge(), DynamicRayRange(), DynamicRayBudget(),
            ExposureMode(), ExposureBiasSetting(), LocalExposureStrength(),
            FMath::RoundToInt(CaveBrightnessScale() * 100.0f), FMath::RoundToInt(BlockLightScale() * 100.0f),
            FMath::RoundToInt(BloomScale() * 100.0f), FMath::RoundToInt(ColorSaturation() * 100.0f),
            FMath::RoundToInt(ColorContrast() * 100.0f), FMath::RoundToInt(ColorTemp()),
            FMath::RoundToInt(VignetteIntensity() * 100.0f), FMath::RoundToInt(MotionBlurAmount() * 200.0f),
            CloudLayers(), CloudShadowsEnabled(Tier), FMath::RoundToInt(FogDensityScale() * 100.0f),
            RainWetnessMode(), PuddleDepressionsEnabled(), FMath::RoundToInt(PrecipDensityScale() * 100.0f),
            FMath::RoundToInt(WaterScale.X * 100.0f), FMath::RoundToInt(WaterScale.Y * 100.0f),
            WaterP3Enabled(Tier), WaterWavesEnabled(), HighVisualLocalShadowRange(),
            SoftwareLumen(), LumenReflectionsEnabled(), HighVisualCsmDistance(),
            CaveHitLightingActive(), *Upscaling,
            BridgeFrameGeneration::Name(FrameGeneration.Backend), FrameGeneration.SupportedModes,
            FrameGeneration.Multiplier, FrameGeneration.bRestartRequired,
            RenderInW, RenderInH, RenderOutW, RenderOutH);
        const auto& Scene = State.SceneStatus;
        const FString SceneReport = FString::Printf(
            TEXT("SceneDimension=%d EndFlashBursts=%u ClipmapSettingsReceived=%d ClipmapVisibleTiles=%d ")
            TEXT("ClipmapParsedChunks=%d ClipmapCachedChunks=%d ClipmapResidentBytes=%lld\n"),
            Scene.Dimension, Scene.EndFlashBursts, Scene.bClipmapSettingsReceived, Scene.ClipmapVisibleTiles,
            Scene.ClipmapParsedChunks, Scene.ClipmapCachedChunks, Scene.ClipmapResidentBytes);
        State.bStatusDirty = !WriteEffectiveSettings(State.Path, Status + SceneReport + FrameGenerationTrace);
        State.NextStatusWrite = Now + 1.0;
    }
}

void BridgeQuality::SetSceneStatus(const FSceneStatus& Status)
{
    FQualityState& State = Quality();
    if (State.SceneStatus != Status)
    {
        State.SceneStatus = Status;
        State.bStatusDirty = true;
    }
}

uint32 BridgeQuality::Revision()
{
    return Quality().Revision;
}

int32 BridgeQuality::HudFpsLimit()
{
    return 165;
}

int32 BridgeQuality::PresetTier()
{
    const FQualityState& State = Quality();
    return State.ActivePreset >= 0 ? State.ActivePreset : State.AutomaticPreset;
}

float BridgeQuality::CloudSamples()
{
    const auto& State = Quality();
    const int32 Custom = State.ActiveDetails.Values[CloudScale];
    if (Custom != INDEX_NONE)
    {
        return Custom * 0.01f;
    }
    return PresetProfile(State.ActivePreset).CloudScale * 0.01f;
}

int32 BridgeQuality::CloudLayers()
{
    const auto& State = Quality();
    const int32 Selected = State.ActiveDetails.Values[CloudLayersField];
    if (Selected != INDEX_NONE)
    {
        return Selected;
    }
    return PresetProfile(State.ActivePreset).CloudLayers;
}

bool BridgeQuality::CloudShadowsEnabled(int32 Tier)
{
    const int32 Selected = Quality().ActiveDetails.Values[CloudShadowsField];
    return Selected != INDEX_NONE ? (Selected != 0) : (PresetProfile(Tier).CloudShadows != 0);
}

bool BridgeQuality::HardwareRayTracingAvailable()
{
#if RHI_RAYTRACING
    return IsRayTracingEnabled() && GRHISupportsRayTracingShaders;
#else
    return false;
#endif
}

bool BridgeQuality::HardwareLighting()
{
    return HardwareRayTracingAvailable() && Enabled(Fields[HardwareTracing]);
}

bool BridgeQuality::SoftwareLumen()
{
    return Quality().AppliedFields.Values[SoftwareLumenField] == 1;
}

bool BridgeQuality::LumenGiEnabled()
{
    return (HardwareLighting() || SoftwareLumen()) && Quality().AppliedFields.Values[HardwareGi] == 1 &&
        Enabled(TEXT("r.Lumen.DiffuseIndirect.Allow"));
}

bool BridgeQuality::HardwareGiEnabled()
{
    return HardwareLighting() && LumenGiEnabled() && Enabled(Fields[SpgHardwareTracing]) &&
        Enabled(Fields[RadianceHardwareTracing]);
}

bool BridgeQuality::CaveHitLightingActive()
{
    return Quality().bCaveHitLighting && HardwareGiEnabled();
}

void BridgeQuality::SetCaveHitLighting(bool bEnabled)
{
    FQualityState& State = Quality();
    if (State.bCaveHitLighting == bEnabled) return;
    State.bCaveHitLighting = bEnabled;
    ApplyFields(State, FieldsFor(State, State.ActivePreset, State.ActiveDetails));
    State.bStatusDirty = true;
    State.NextStatusWrite = 0;
}

bool BridgeQuality::LumenReflectionsEnabled()
{
    return (HardwareLighting() || SoftwareLumen()) && Quality().AppliedFields.Values[HardwareReflections] == 1 &&
        Enabled(TEXT("r.Lumen.Reflections.Allow"));
}

bool BridgeQuality::HardwareReflectionsEnabled()
{
    return LumenReflectionsEnabled() && HardwareLighting() && Enabled(Fields[ReflectionHardwareTracing]);
}

int32 BridgeQuality::HighVisualCsmCascades()
{
    if (Enabled(Fields[VirtualShadows])) return 0;
    const int32 Selected = Quality().AppliedFields.Values[CsmCascades];
    return Selected == INDEX_NONE ? 0 : Selected;
}

int32 BridgeQuality::HighVisualCsmDistance()
{
    const auto& State = Quality();
    return HighVisualCsmCascades() > 0
        ? DetailOrDefault(State.ActiveDetails, HighVisualCsmDistanceField, PresetProfile(State.ActivePreset).CsmDistance) : 0;
}

bool BridgeQuality::OpaqueTerrainRayFoliage()
{
    return HardwareRayTracingAvailable() && CVarOpaqueRayFoliage.GetValueOnGameThread() != 0;
}

bool BridgeQuality::UsesRigidTerrainShadowCache()
{
    return CVarRigidTerrainShadowCache.GetValueOnGameThread() != 0;
}

int32 BridgeQuality::HighVisualLocalShadowRange()
{
    const auto& State = Quality();
    const FPresetProfile& Preset = PresetProfile(State.ActivePreset);
    const int32 ShadowMode = DetailOrDefault(State.ActiveDetails, HighVisualShadowsField, Preset.ShadowBackend);
    return ShadowMode != 2
        ? DetailOrDefault(State.ActiveDetails, HighVisualLocalShadowRangeField, Preset.LocalShadowRange) : 0;
}

int32 BridgeQuality::LightingLodShadowOverride()
{
    const auto& State = Quality();
    const FPresetProfile& Preset = PresetProfile(State.ActivePreset);
    const int32 ShadowMode = DetailOrDefault(State.ActiveDetails, HighVisualShadowsField, Preset.ShadowBackend);
    if (ShadowMode == 2) return INDEX_NONE;
    if (State.ActiveDetails.Values[HighVisualLocalShadowRangeField] != INDEX_NONE)
    {
        return State.ActiveDetails.Values[HighVisualLocalShadowRangeField];
    }
    return Preset.LocalShadowRange != 24 ? Preset.LocalShadowRange : INDEX_NONE;
}

bool BridgeQuality::TranslucencyReflectionsEnabled()
{
    if (!LumenReflectionsEnabled())
    {
        return false;
    }
    const auto& State = Quality();
    return DetailOrDefault(State.ActiveDetails, TranslucencyReflectionsField,
        PresetProfile(State.ActivePreset).TranslucencyReflections) != 0;
}

int32 BridgeQuality::DirectionalRayShadows()
{
    const auto& State = Quality();
    const int32 Selected = DetailOrDefault(State.ActiveDetails, DirectionalShadows,
        PresetProfile(State.ActivePreset).DirectionalRayShadows);
    return Selected == 1 && !HardwareLighting() ? 0 : Selected;
}

bool BridgeQuality::SunShadowSmooth(int32 Tier)
{
    const int32 Selected = Quality().ActiveDetails.Values[SunShadowSmoothField];
    return Selected != INDEX_NONE ? (Selected != 0) : (PresetProfile(Tier).SunShadowSmooth != 0);
}

int32 BridgeQuality::TerrainRegionEdge()
{
    return Quality().TerrainRegionEdge;
}

int32 BridgeQuality::TerrainRayRangeOnRenderThread()
{
    return CVarTerrainRayRange.GetValueOnRenderThread();
}

int32 BridgeQuality::DynamicRayRange()
{
    const auto& State = Quality();
    return DetailOrDefault(State.ActiveDetails, DynamicRange, PresetProfile(State.ActivePreset).DynamicRange);
}

int32 BridgeQuality::DynamicRayBudget()
{
    const auto& State = Quality();
    return DetailOrDefault(State.ActiveDetails, DynamicBudget, PresetProfile(State.ActivePreset).DynamicBudget);
}

int32 BridgeQuality::ExposureMode()
{
    const int32 Selected = Quality().ActiveDetails.Values[ExposureModeField];
    return Selected == INDEX_NONE ? 1 : Selected;
}

int32 BridgeQuality::ExposureBiasSetting()
{
    const int32 Selected = Quality().ActiveDetails.Values[ExposureBiasField];
    return Selected == INDEX_NONE ? 20 : Selected;
}

float BridgeQuality::ExposureBias()
{
    return (ExposureBiasSetting() - 20) * 0.1f;
}

int32 BridgeQuality::LocalExposureStrength()
{
    const int32 Selected = Quality().ActiveDetails.Values[LocalExposureField];
    return Selected == INDEX_NONE ? 60 : Selected;
}

float BridgeQuality::CaveBrightnessScale()
{
    const int32 Selected = Quality().ActiveDetails.Values[CaveBrightnessField];
    return Selected == INDEX_NONE ? 0.0f : (Selected * 0.01f);
}

float BridgeQuality::BlockLightScale()
{
    const int32 Selected = Quality().ActiveDetails.Values[BlockLightIntensityField];
    return Selected == INDEX_NONE ? 1.0f : (Selected * 0.01f);
}

float BridgeQuality::FogDensityScale()
{
    const int32 Selected = Quality().ActiveDetails.Values[FogDensityField];
    return Selected == INDEX_NONE ? 1.0f : (Selected * 0.01f);
}

int32 BridgeQuality::RainWetnessMode()
{
    const int32 Selected = Quality().ActiveDetails.Values[RainWetnessField];
    return Selected == INDEX_NONE ? 2 : Selected;
}

bool BridgeQuality::PuddleDepressionsEnabled()
{
    return Quality().ActiveDetails.Values[PuddleDepressionsField] == 1;
}

float BridgeQuality::PrecipDensityScale()
{
    const int32 Selected = Quality().ActiveDetails.Values[PrecipDensityField];
    return Selected == INDEX_NONE ? 1.0f : (Selected * 0.01f);
}

float BridgeQuality::BloomScale()
{
    const int32 Selected = Quality().ActiveDetails.Values[BloomIntensityField];
    return Selected == INDEX_NONE ? 1.0f : (Selected * 0.01f);
}

float BridgeQuality::ColorSaturation()
{
    const int32 Selected = Quality().ActiveDetails.Values[SaturationField];
    return Selected == INDEX_NONE ? 1.0f : (Selected * 0.01f);
}

float BridgeQuality::ColorContrast()
{
    const int32 Selected = Quality().ActiveDetails.Values[ContrastField];
    return Selected == INDEX_NONE ? 1.0f : (Selected * 0.01f);
}

float BridgeQuality::ColorTemp()
{
    const int32 Selected = Quality().ActiveDetails.Values[ColorTempField];
    return Selected == INDEX_NONE ? 6500.0f : float(Selected);
}

float BridgeQuality::VignetteIntensity()
{
    const int32 Selected = Quality().ActiveDetails.Values[VignetteIntensityField];
    return Selected == INDEX_NONE ? 0.40f : (Selected * 0.01f);
}

float BridgeQuality::MotionBlurAmount()
{
    const int32 Selected = Quality().ActiveDetails.Values[MotionBlurField];
    return Selected == INDEX_NONE ? 0.0f : (Selected * 0.005f);
}

FVector2f BridgeQuality::WaterOpticalScale()
{
    const auto& Details = Quality().ActiveDetails;
    const int32 Absorption = Details.Values[WaterAbsorption];
    const int32 Scattering = Details.Values[WaterScattering];
    return FVector2f(
        Absorption == INDEX_NONE ? 1.0f : Absorption / 100.0f,
        Scattering == INDEX_NONE ? 1.0f : Scattering / 100.0f);
}

bool BridgeQuality::WaterP3Enabled(int32 Tier)
{
    const int32 Selected = Quality().ActiveDetails.Values[WaterP3Cvar];
    return Selected != INDEX_NONE ? (Selected != 0) : (PresetProfile(Tier).WaterP3 != 0);
}

bool BridgeQuality::WaterWavesEnabled()
{
    const auto& State = Quality();
    return DetailOrDefault(State.ActiveDetails, WaterWavesCvar, PresetProfile(State.ActivePreset).WaterWaves) != 0;
}

int32 BridgeQuality::DebugOverlayOverride()
{
    return Quality().LastDebugOverlay;
}

bool BridgeQuality::ShowUeFps()
{
    return Quality().ActiveDetails.Values[ShowUeFpsField] == 1;
}

uint32 BridgeQuality::DebugOverlayRevision()
{
    return Quality().DebugOverlayRevision;
}

int32 BridgeQuality::PhotoTriggerCounter()
{
    return Quality().PhotoTrigger;
}

int32 BridgeQuality::WindowResizeRequestValue()
{
    return Quality().WindowResizeRequest;
}

FIntPoint BridgeQuality::WindowPresetSize(int32 Preset)
{
    switch (Preset)
    {
    case 1: return FIntPoint(1280, 720);
    case 2: return FIntPoint(1600, 900);
    case 3: return FIntPoint(1920, 1080);
    case 4: return FIntPoint(2560, 1440);
    case 5: return FIntPoint(3840, 2160);
    default: return FIntPoint::ZeroValue;
    }
}

bool BridgeQuality::MegaLights()
{
    return HardwareLighting() && Enabled(TEXT("r.MegaLights.EnableForProject")) && Enabled(TEXT("r.MegaLights.Allowed"));
}

bool BridgeQuality::IsTraceRequested()
{
    static const bool bRequested = []
    {
        const bool bTrace = FParse::Param(FCommandLine::Get(), TEXT("BridgeQualityTrace"));
#if UE_BUILD_SHIPPING
        FString Path;
        return bTrace && FParse::Value(FCommandLine::Get(), TEXT("BridgeQualityTraceCsv="), Path) && !Path.IsEmpty();
#elif CSV_PROFILER
        FString Path;
        return bTrace || (FParse::Value(FCommandLine::Get(), TEXT("BridgePerformanceDir="), Path) && !Path.IsEmpty());
#else
        return bTrace;
#endif
    }();
    return bRequested;
}

void BridgeQuality::TraceFrame(bool bSceneReady, uint32 Scene, const FTransform& Camera, int32 ActiveLights)
{
    static const bool bTrace = FParse::Param(FCommandLine::Get(), TEXT("BridgeQualityTrace"));
    static const auto ViewTrace = FSceneViewExtensions::NewExtension<FBridgeQualityTrace>();
    const uint64 Observed = BridgeUpscaling::ObservedDimensions();
    const uint64 Dims = Observed != 0 ? Observed : ViewTrace->Dimensions.Load();
#if !UE_BUILD_SHIPPING && CSV_PROFILER
    static const FString ProfileRoot = []
    {
        FString Path;
        FParse::Value(FCommandLine::Get(), TEXT("BridgePerformanceDir="), Path);
        return Path;
    }();
    if (!ProfileRoot.IsEmpty())
    {
        static FBridgePerformanceCapture Capture(ProfileRoot);
        Capture.Tick(bSceneReady, Scene, Dims, Camera, ActiveLights);
    }
#endif
    if (!bTrace)
    {
        return;
    }
    static const FString ShotDirectory = []
    {
        FString Directory;
        FParse::Value(FCommandLine::Get(), TEXT("BridgeQualityTraceShots="), Directory);
        return Directory;
    }();
    static const FString CsvPath = []
    {
        FString Path;
        FParse::Value(FCommandLine::Get(), TEXT("BridgeQualityTraceCsv="), Path);
        return Path;
    }();
    struct FFrameSample { double Frame, Game, Render, Gpu; };
    static TArray<FFrameSample> Samples;
#if !UE_BUILD_SHIPPING && CSV_PROFILER
    static const int32 GpuEventFrames = []
    {
        int32 Frames = 0;
        FParse::Value(FCommandLine::Get(), TEXT("BridgeGpuEventFrames="), Frames);
        return FMath::Clamp(Frames, 0, 1200);
    }();
    static uint32 GpuEventRevision = MAX_uint32;
#endif
    static uint32 Batch = 0;
    static uint32 TraceRevision = MAX_uint32;
    static uint32 ShotRevision = MAX_uint32;
    static double WarmUntil = 0;
    static double LastFrame = 0;
    static TArray<double> FrameMs;
    static double SumGameMs = 0, SumRenderMs = 0, SumGpuMs = 0;
    const double Now = FPlatformTime::Seconds();
    static const FString CaptureDir = []
    {
        FString Directory;
        FParse::Value(FCommandLine::Get(), TEXT("BridgeWaterP2CaptureDir="), Directory);
        return Directory;
    }();
    static double NextRequestRead = 0.0;
    static FString LastRequest;
    if (bSceneReady && !CaptureDir.IsEmpty() && Now >= NextRequestRead)
    {
        NextRequestRead = Now + 0.065;
        const FString RequestFile = FPaths::Combine(CaptureDir, TEXT("capture-request.txt"));
        const int64 Bytes = IFileManager::Get().FileSize(*RequestFile);
        FString Request;
        if (Bytes > 0 && Bytes <= 64 && FFileHelper::LoadFileToString(Request, *RequestFile) &&
            Request != LastRequest && Algo::AllOf(Request, [](TCHAR C) { return FChar::IsAlnum(C) || C == TEXT('-'); }))
        {
            LastRequest = Request;
            FScreenshotRequest::RequestScreenshot(FPaths::Combine(CaptureDir, Request + TEXT(".png")), false, false);
            UE_LOG(LogMinecraftBridgeQuality, Display, TEXT("Bridge screenshot requested: %s."), *Request);
        }
    }
    if (!bSceneReady || TraceRevision != Revision())
    {
        TraceRevision = Revision();
        WarmUntil = Now + 5.0;
        LastFrame = Now;
        FrameMs.Reset(240);
        Samples.Reset(240);
        SumGameMs = SumRenderMs = SumGpuMs = 0;
        return;
    }
    const double Interval = Now - LastFrame;
    LastFrame = Now;
    if (Now < WarmUntil || Dims == 0)
    {
        return;
    }
#if !UE_BUILD_SHIPPING && CSV_PROFILER
    if (ProfileRoot.IsEmpty() && GpuEventFrames > 0 && !CsvPath.IsEmpty() &&
        GpuEventRevision != TraceRevision)
    {
        GpuEventRevision = TraceRevision;
        FCsvProfiler::Get()->BeginCapture(GpuEventFrames, FPaths::GetPath(CsvPath),
            FString::Printf(TEXT("gpu-events-%03u.csv"), TraceRevision));
    }
#endif
    double GpuMs = FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles());
    if (!CsvPath.IsEmpty())
    {
        // Query completed GPU frames, so a slow render cannot repeat the previous GPU timing on faster game ticks.
        static FRHIGPUFrameTimeHistory::FState GpuHistory;
        uint64 Cycles = 0;
        uint64 LastCompleted = 0;
        while (GpuHistory.PopFrameCycles(Cycles) != FRHIGPUFrameTimeHistory::EResult::Empty)
        {
            if (Cycles != 0) LastCompleted = Cycles;
        }
        if (LastCompleted == 0)
        {
            return;
        }
        GpuMs = FPlatformTime::ToMilliseconds64(LastCompleted);
    }
    FrameMs.Add(Interval * 1000.0);
    const FFrameSample Sample{Interval * 1000.0, FPlatformTime::ToMilliseconds64(GGameThreadTime),
        FPlatformTime::ToMilliseconds64(GRenderThreadTime), GpuMs};
    SumGameMs += Sample.Game;
    SumRenderMs += Sample.Render;
    SumGpuMs += Sample.Gpu;
    if (!CsvPath.IsEmpty()) Samples.Add(Sample);
    if (FrameMs.Num() == 240)
    {
        FrameMs.Sort();
        const auto& State = Quality();
        const TCHAR* Label = State.ActivePreset >= 0 ? PresetNames[State.ActivePreset] : TEXT("Auto");
        const auto* History = IConsoleManager::Get().FindConsoleVariable(TEXT("r.TSR.History.ScreenPercentage"));
        UE_LOG(LogMinecraftBridgeQuality, Display,
            TEXT("BridgeQualityMetrics %s input=%ux%u output=%ux%u history=%d frames=240 frameP50Ms=%.3f frameP95Ms=%.3f frameP99Ms=%.3f gameMeanMs=%.3f renderMeanMs=%.3f gpuMeanMs=%.3f"),
            Label, uint32(Dims & 0xffff), uint32((Dims >> 16) & 0xffff), uint32((Dims >> 32) & 0xffff), uint32(Dims >> 48),
            History ? History->GetInt() : -1, FrameMs[119], FrameMs[227], FrameMs[237],
            SumGameMs / 240.0, SumRenderMs / 240.0, SumGpuMs / 240.0);
        if (!CsvPath.IsEmpty())
        {
            FString Rows;
            if (!IFileManager::Get().FileExists(*CsvPath))
            {
                Rows = TEXT("batch,revision,preset,input_width,input_height,output_width,output_height,frame,frame_ms,game_ms,render_ms,gpu_ms\n");
            }
            ++Batch;
            for (int32 Index = 0; Index < Samples.Num(); ++Index)
            {
                const FFrameSample& Row = Samples[Index];
                Rows += FString::Printf(TEXT("%u,%u,%s,%u,%u,%u,%u,%d,%.6f,%.6f,%.6f,%.6f\n"),
                    Batch, TraceRevision, Label, uint32(Dims & 0xffff), uint32((Dims >> 16) & 0xffff),
                    uint32((Dims >> 32) & 0xffff), uint32(Dims >> 48), Index + 1,
                    Row.Frame, Row.Game, Row.Render, Row.Gpu);
            }
            FFileHelper::SaveStringToFile(Rows, *CsvPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
                &IFileManager::Get(), FILEWRITE_Append);
            Samples.Reset();
        }
        if (ShotRevision != TraceRevision && !ShotDirectory.IsEmpty() && IFileManager::Get().DirectoryExists(*ShotDirectory))
        {
            ShotRevision = TraceRevision;
            FScreenshotRequest::RequestScreenshot(FPaths::Combine(ShotDirectory,
                FString::Printf(TEXT("%03u-%s.png"), ShotRevision, Label)), false, false);
        }
        FrameMs.Reset();
        SumGameMs = SumRenderMs = SumGpuMs = 0;
    }
}
