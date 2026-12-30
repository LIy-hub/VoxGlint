#include "BridgeQuality.h"
#include "BridgeSessionPerf.h"
#include "BridgeCloudBudget.h"
#include "BridgeGlassSun.h"
#include "BridgeImpactSequence.h"
#include "BridgeScalabilityState.h"
#include "BridgeQualityFileState.h"
#include "BridgeQualityPresetPolicy.h"
#include "BridgeRasterCommon.h"
#include "Misc/App.h"

#include "BridgeFrameGeneration.h"
#include "BridgeHdr.h"
#include "BridgeFrameSync.h"
#include "RenderCommandFence.h"
#include "RHICommandList.h"
#include "BridgeUpscaling.h"
#include "BridgeMetalFX.h"
#include "BridgeLightingPolicy.h"
#include "BridgeVoxelLighting.h"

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
#include "Misc/CoreDelegates.h"
#include "Misc/EngineVersion.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "ProfilingDebugging/TraceAuxiliary.h"
#include "RenderGraphBuilder.h"
#include "RenderTimer.h"
#include "RenderUtils.h"
#include "SceneManagement.h"
#include "SceneUtils.h"
#include "RHI.h"
#include "RHIStats.h"
#include "Scalability.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "UnrealClient.h"

#if PLATFORM_WINDOWS
#include "VoxGlintWorkScheduling.h"
#include "Windows/WindowsHWrapper.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftBridgeQuality, Log, All);

namespace
{
    TAutoConsoleVariable<int32> CVarVoxelGI(TEXT("mcue.VoxelGI"), 0,
        TEXT("Software GI: 0 = software Lumen (default), 1 = voxel DDA when VXG1 data is available."));
    TAutoConsoleVariable<float> CVarTravelTarget(TEXT("mcue.Lumen.TravelTargetMs"), 33.33f,
        TEXT("GPU budget for software Balanced/High in fast travel. Zero disables adaptation."));
    TAutoConsoleVariable<int32> CVarTravelClouds(TEXT("mcue.Lumen.TravelClouds"), 1,
        TEXT("Reduce default cloud samples while software Balanced/High is over budget in fast travel."));
    TAutoConsoleVariable<float> CVarCloudNearFilter(TEXT("mcue.Clouds.NearFilter"), 1.f,
        TEXT("Regional cloud noise footprint in ray steps. Zero disables near filtering for comparison."));
    TAutoConsoleVariable<int32> CVarCloudAdaptive(TEXT("mcue.Clouds.Adaptive"), 1,
        TEXT("0 fixed, 1 adapt realtime defaults, 2 preview adaptive sampling over enabled manual clouds for this process only."));
    TAutoConsoleVariable<float> CVarCloudTarget(TEXT("mcue.Clouds.TargetMs"), 0.f,
        TEXT("Whole-frame GPU target in ms. Zero follows the requested dynamic resolution FPS target or 60 FPS."));
    TAutoConsoleVariable<int32> CVarCloudAsync(TEXT("mcue.Clouds.AsyncCompute"), 1,
        TEXT("Request the UE volumetric render target async pass on eligible RHIs. Does not force async on unsupported hardware."));
    TAutoConsoleVariable<int32> CVarCloudMapBudget(TEXT("mcue.Clouds.MapBudget"), 1,
        TEXT("Use a fixed pair of directional and sky occlusion map sizes per automatic preset. 0 uses the manual sizes."));
    using BridgeQualityPreset::PresetPerformance;
    using BridgeQualityPreset::PresetBalanced;
    using BridgeQualityPreset::PresetHigh;
    using BridgeQualityPreset::PresetUltra;
    using BridgeQualityPreset::PresetCinematic;
    using BridgeQualityPreset::PresetRasterHigh;
    using BridgeQualityPreset::PresetCount;
    using BridgeQualityPreset::PresetNames;
    using BridgeQualityPreset::VisualTierForPreset;
    using BridgeQualityPreset::Automatic;
    using BridgeQualityPreset::Invalid;
    using BridgeQualityPreset::MiB;
    using BridgeQualityPreset::FResolvedPreset;
    using BridgeQualityPreset::ResolvePreset;
    using BridgeQualityPreset::ResolveVoxelGi;
    using BridgeQualityPreset::Parse;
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
        WaterSurfaceParticlesCvar, WaterFoamCvar, WaterSmoothingCvar,
        PhotoLongEdgeCvar, PhotoSamplesCvar, PhotoSaveExrCvar, PhotoDenoiserCvar, GlassLightingCvar,
        CloudTargetModeCvar, CloudViewSamplesCvar, CloudShadowSamplesCvar, CloudSampleDistanceCvar,
        CloudZeroDensityStepCvar, CloudMinSamplesCvar, CloudUpsamplingCvar, CloudDistantSkyCvar,
        CloudFogEdgesCvar, CloudPreferAsyncCvar, CloudMapSizeCvar, CloudSkyAOSizeCvar, FogGridSlicesCvar,
        VirtualShadows, WaterVsmFiltering, CsmCascades, VsmDirectionalBias, VsmDirectionalMovingBias,
        SpgHardwareTracing, RadianceHardwareTracing, SceneDirectHardwareTracing, RadiosityHardwareTracing,
        TranslucencyVolumeHardwareTracing, ReflectionHardwareTracing, ReflectionHitLightingFallback,
        SpgDownsample, RadianceBudget, RadianceProbeResolution, WaterReflectionDownsample, FoliageReflectionRoughness,
        OpaqueRayFoliage, RigidTerrainShadowCache,
        CsmResolution, SpgIntegrateDownsample, SpgTraceResolution, SpgShortRangeAoDownsample,
        WaterReflectionCheckerboard, WaterReflectionDenoising, ReflectionAsyncCompute, OneFrameThreadLag, CsmCullTerrainPages,
        MegaLightDownsample, MegaLightScreenTraces, MegaSoftware, MegaHardware, TemporalUpsampling, DiffuseHistory, GlossyHistory, RejectNormal,
        EndSkyFlashCvar, EndShellCvar, EndAutoShellRadiusCvar, EndRimDarkeningCvar, EndLensCvar, EndBlackHoleStepsCvar,
        CloudBackendCvar, WeatherBackendCvar, LightingLodCvar,
        MegaLightVolumeGridPixelSize, MegaLightVolumeGridSizeZ,
        LumenTranslucencyVolumeGridPixelSize, SpgShortRangeAoHzb,
        MegaLightFrontLayerTranslucency, VsmClipmapLastLevel, VsmMinCameraViewportWidth, VsmMaxPhysicalPages,
        VsmSmrtSamplesDirectional, VolumetricFogLightFunctionScale, LocalCloudsCvar,
        CloudScale, CloudLayersField, CloudShadowsField, SunShadowSmoothField,
        FogDensityField, RainWetnessField, PuddleDepressionsField, PrecipDensityField, BlockLightIntensityField,
        ColoredLightStrengthField,
        RegionEdge, DynamicRange, DynamicBudget, HardwareGi, HardwareReflections, TranslucencyReflectionsField,
        DirectionalShadows, ContactShadowsField, DynamicResField, DynamicResTargetFpsField,
        ExposureModeField, ExposureBiasField, LocalExposureField, CaveBrightnessField,
        BloomIntensityField, SaturationField, ContrastField, ColorTempField, VignetteIntensityField, MotionBlurField,
        WaterAbsorption, WaterScattering, WaterParticlesField, WaterLensFxField, NaturalWaterField,
        DebugOverlayField, ShowUeFpsField, PhotoTriggerField, UpscalerField, UpscalerQualityField,
        FrameGenBackendField, FrameGenMultiplierField,
        HighVisualGiField, HighVisualShadowsField, HighVisualLocalShadowRangeField,
        HighVisualReflectionDownsampleField, HighVisualCsmDistanceField,
        RenderResolutionField, WindowResizeRequestField, SoftwareLumenField, VoxelGiField,
        WeatherLensFxField, FoliageWindField, DynamicSnowField, CloudLightRaysField, CloudRenderModeField,
        HdrOutputField, HdrPeakField, HdrPaperField, HdrUiField, HdrCalibrationField, FieldCount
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
        TEXT("mcue.Water.LabPbrNormalWeight"), TEXT("mc.Water.P3.SurfaceParticles"), TEXT("mc.Water.Foam"), TEXT("mc.Water.Smoothing"),
        TEXT("mcue.Photo.LongEdge"), TEXT("mcue.Photo.Samples"), TEXT("mcue.Photo.SaveExr"),
        TEXT("mcue.Photo.Denoiser"), TEXT("mcue.Glass.Lighting"),
        TEXT("r.VolumetricRenderTarget.Mode"), TEXT("r.VolumetricCloud.ViewRaySampleMaxCount"),
        TEXT("r.VolumetricCloud.Shadow.ViewRaySampleMaxCount"), TEXT("r.VolumetricCloud.DistanceToSampleMaxCount"),
        TEXT("r.VolumetricCloud.StepSizeOnZeroConservativeDensity"), TEXT("r.VolumetricCloud.SampleMinCount"),
        TEXT("r.VolumetricRenderTarget.UpsamplingMode"), TEXT("r.VolumetricCloud.EnableDistantSkyLightSampling"),
        TEXT("r.VolumetricCloud.ApplyFogOnAllPixel"), TEXT("r.VolumetricRenderTarget.PreferAsyncCompute"),
        TEXT("r.VolumetricCloud.ShadowMap.MaxResolution"), TEXT("r.VolumetricCloud.SkyAO.MaxResolution"),
        TEXT("r.VolumetricFog.GridSizeZ"),
        TEXT("r.Shadow.Virtual.Enable"), TEXT("r.Water.SingleLayer.VSMFiltering"), TEXT("r.Shadow.CSM.MaxCascades"),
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
        TEXT("r.Water.SingleLayer.Reflection.DownsampleCheckerboard"), TEXT("r.Water.SingleLayer.Reflection.Denoising"),
        TEXT("r.Lumen.Reflections.AsyncCompute"),
        TEXT("r.OneFrameThreadLag"), TEXT("mcue.Shadows.CsmCullTerrainPages"),
        TEXT("r.MegaLights.DownsampleMode"), TEXT("r.MegaLights.ScreenTraces"),
        TEXT("r.MegaLights.SoftwareRayTracing.Allow"), TEXT("r.MegaLights.HardwareRayTracing"), TEXT("r.TemporalAA.Upsampling"),
        TEXT("r.Lumen.ScreenProbeGather.Temporal.MaxFramesAccumulated"),
        TEXT("r.Lumen.Reflections.Temporal.MaxFramesAccumulated"),
        TEXT("r.Lumen.ScreenProbeGather.Temporal.RejectBasedOnNormal"),
        TEXT("r.VoxGlint.End.SupernovaEnable"), TEXT("mcue.End.Shell.Enabled"), TEXT("r.VoxGlint.End.AutoShellRadius"),
        TEXT("r.VoxGlint.End.RimDarkening"), TEXT("r.VoxGlint.End.LensEnable"),
        TEXT("mcue.End.BlackHole.Steps"),
        TEXT("r.VoxGlint.CloudBackend"), TEXT("r.VoxGlint.WeatherBackend"), TEXT("mcue.LightingLod.Enabled"),
        TEXT("r.MegaLights.Volume.GridPixelSize"), TEXT("r.MegaLights.Volume.GridSizeZ"),
        TEXT("r.Lumen.TranslucencyVolume.GridPixelSize"),
        TEXT("r.Lumen.ScreenProbeGather.ShortRangeAO.HorizonSearch.HZB"),
        TEXT("r.MegaLights.FrontLayerTranslucency.Allow"),
        TEXT("r.Shadow.Virtual.Clipmap.LastLevel"),
        TEXT("r.Shadow.Virtual.Clipmap.MinCameraViewportWidth"),
        TEXT("r.Shadow.Virtual.MaxPhysicalPages"),
        TEXT("r.Shadow.Virtual.SMRT.SamplesPerRayDirectional"),
        TEXT("r.VolumetricFog.LightFunction.DirectionalLightSupersampleScale"),
        TEXT("mcue.Clouds.Local")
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
        int32 GlassLighting;         // 0=Off, 1=Physical (legacy on), 2=Lightweight, 3=Enhanced
        int32 CloudViewCap;
        int32 CloudShadowCap;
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

    constexpr FPresetProfile Presets[PresetCount] = {
        // 0: Performance — Pure Raster (SSR + MC lighting), Tuned VSM (stepped sun, 4096 page pool), lightweight sky/water
        {
            1, 1, 1, 1, 2, 58, 100,
            0, 0, 1, 32, 2, 4, 32, 16, 0,
            0, 0, 0, 2, 1, 20, 10, 1, 0,
            2, 1, 2,
            1, 3, 1024, 64, 4, 24, 0, 0, 0,
            0, 2, 2, 0, 24, 2,
            96, 8, 0, 1, 0, 0, 16,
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
            1, 2, 2, 512, 48, 2,
            96, 8, 65, 1, 1, 1, 16,
            1, 1, 0, 0, 1, 1, 1,
            8, 16, 32, 48
        },
        // 2: High — HWRT Surface Cache + Cave Hit, MegaLights 2x2@2spp, CSM 1536x4, 8px/96 fog, half-res checkerboard water refl, AA@2
        {
            3, 3, 3, 3, 2, 67, 100,
            1, 1, 0, 32, 2, 8, 56, 16, 1,
            1, 1, 0, 2, 1, 30, 18, 1, 1,
            2, 1, 1,
            0, 4, 1536, 96, 8, 24, 1, 1, 0,
            1, 2, 2, 2048, 48, 2,
            256, 16, 100, 3, 1, 1, 8,
            1, 1, 1, 1, 1, 1, 1,
            0, 32, 96, 56
        },
        // 3: Ultra — 85% scene scale, Mode 3 clouds at 100%, 8px/128 fog, full-res two-bounce reflections, Tuned VSM (stepped sun)
        {
            3, 3, 3, 3, 3, 85, 100,
            1, 1, 0, 16, 1, 8, 150, 32, 1,
            1, 1, 1, 1, 2, 45, 30, 1, 1,
            1, 0, 1,
            1, 4, 2048, 128, 8, 48, 1, 0, 0,
            1, 1, 4, 2048, 80, 1,
            256, 16, 100, 3, 1, 1, 8,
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
            1, 0, 4, 2048, 128, 1,
            512, 32, 100, 3, 1, 1, 4,
            1, 1, 1, 1, 1, 1, 1,
            0, 48, 256, 64
        },
        // 5: RasterHigh — Dedicated Pure Raster High preset (zero RT/Lumen/MegaLights): 85% scale, Tuned VSM (stepped sun, 8192 page cache pool), 40b local shadows (32b full), SSR@3, full 3-layer clouds, 8px fog, full P1+P2+P3 water, upgraded Floodfill+Volumetrics+SSILVB
        {
            3, 2, 3, 3, 2, 85, 100,
            0, 0, 1, 32, 2, 4, 32, 16, 0,
            0, 0, 0, 2, 1, 20, 10, 1, 0,
            1, 0, 1,
            1, 4, 4096, 128, 16, 40, 1, 0, 0,
            0, 2, 2, 0, 64, 2,
            256, 16, 100, 3, 1, 1, 8,
            1, 1, 1, 1, 1, 1, 1,
            0, 32, 96, 56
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

    // Pure-rasterization upgrade CVars (intentionally excluded from Fields/ApplyFields so CLI overrides always win for A/B testing).
    TAutoConsoleVariable<int32> CVarRasterEnabled(
        TEXT("mcue.Raster.Enabled"), 1,
        TEXT("Master switch for the upgraded pure-rasterization passes (Floodfill LPV, Volumetrics, SSILVB, Screen Shadows, Directional Sky)."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarRasterFloodfill(
        TEXT("mcue.Raster.Floodfill"), 1,
        TEXT("Enable 3D colored blocklight floodfill LPV propagation in pure raster mode."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarRasterFloodfillSize(
        TEXT("mcue.Raster.FloodfillSize"), 128,
        TEXT("3D floodfill volume edge size in blocks (normalized to 64 when <= 80, otherwise 128)."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarRasterFloodfillSteps(
        TEXT("mcue.Raster.FloodfillSteps"), 2,
        TEXT("Floodfill propagation iterations per frame (clamped to 1..8)."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<float> CVarRasterFloodfillGain(
        TEXT("mcue.Raster.FloodfillGain"), 1.0f,
        TEXT("Intensity multiplier for sampled 3D floodfill radiance (clamped to 0.0..4.0)."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarRasterVoxelBounce(
        TEXT("mcue.Raster.VoxelBounce"), 1,
        TEXT("Enable 1-block 3D voxel colored diffuse bounce (sunlit colored surfaces, stained-glass floor bounce, and block-lit colored walls) in pure raster mode."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<float> CVarRasterVoxelBounceStrength(
        TEXT("mcue.Raster.VoxelBounceStrength"), 1.0f,
        TEXT("Intensity multiplier for 3D voxel colored diffuse bounce ambient lighting (clamped to 0.0..3.0)."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarRasterVolumetrics(
        TEXT("mcue.Raster.Volumetrics"), 1,
        TEXT("Enable half-resolution exponential-step volumetric sun/moon shafts, stained-glass beams, and 3D LPV fog."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarRasterVolumetricSteps(
        TEXT("mcue.Raster.VolumetricSteps"), 10,
        TEXT("Raymarch step count for half-resolution raster volumetrics (clamped to 6..16)."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<float> CVarRasterLpvFogStrength(
        TEXT("mcue.Raster.LpvFogStrength"), 1.0f,
        TEXT("Intensity multiplier for 3D colored LPV local fog and Nether rising smoke (clamped to 0.0..3.0)."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarRasterLpvCloudyFog(
        TEXT("mcue.Raster.LpvCloudyFog"), 1,
        TEXT("Modulate 3D LPV local fog with drifting procedural 3D noise for soft wispy layers."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarRasterSsilvb(
        TEXT("mcue.Raster.SSILVB"), 1,
        TEXT("Enable screen-space indirect lighting with visibility bitmask (SSILVB) in pure raster mode."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<float> CVarRasterSsilvbStrength(
        TEXT("mcue.Raster.SSILVBStrength"), 1.0f,
        TEXT("Multiplier for SSILVB indirect bounce lighting (clamped to 0.0..3.0)."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<float> CVarRasterSsilvbAoStrength(
        TEXT("mcue.Raster.SSILVBAoStrength"), 1.0f,
        TEXT("Multiplier for SSILVB bent-horizon ambient occlusion (clamped to 0.0..2.0)."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarRasterScreenShadows(
        TEXT("mcue.Raster.ScreenShadows"), 1,
        TEXT("Enable screen-space contact shadows in pure raster mode."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarRasterDirectionalSky(
        TEXT("mcue.Raster.DirectionalSky"), 1,
        TEXT("Enable directional hemispherical skylight weighting in pure raster mode."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<float> CVarRasterAtmosphereLook(
        TEXT("mcue.Raster.AtmosphereLook"), 0.0f,
        TEXT("Optional stylized atmospheric look blend in pure raster mode (0 = neutral physical baseline, 1 = vibrant warm-cool look)."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<float> CVarRasterColorStrength(
        TEXT("mcue.Raster.ColorStrength"), -1.0f,
        TEXT("Colored lighting & stained-glass chromatic strength override in pure raster mode (-1 = follow coloredLightStrength setting, 0.0..2.5 = direct override)."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarRasterDebugView(
        TEXT("mcue.Raster.DebugView"), 0,
        TEXT("Pure raster debug visualization mode (0 = off, 1..9 = pass buffers; forced to 0 in Shipping builds)."),
        ECVF_RenderThreadSafe);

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
        {TEXT("voxelGi"), VoxelGiField, 0, 1},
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
        {TEXT("coloredLightStrength"), ColoredLightStrengthField, 0, 250},
        {TEXT("glassLighting"), GlassLightingCvar, 0, 3},
        {TEXT("cloudBackend"), CloudBackendCvar, 0, 1},
        {TEXT("cloudRenderMode"), CloudRenderModeField, 0, 2},
        {TEXT("cloudScale"), CloudScale, 0, 100},
        {TEXT("cloudCoverage"), CloudCoverageCvar, 0, 100},
        {TEXT("localClouds"), LocalCloudsCvar, 0, 1},
        {TEXT("cloudLayers"), CloudLayersField, 1, 3},
        {TEXT("cloudShadows"), CloudShadowsField, 0, 1},
        {TEXT("fogGrid"), FogGrid, 0, 32},
        {TEXT("fogDensity"), FogDensityField, 0, 200},
        {TEXT("weatherBackend"), WeatherBackendCvar, 0, 1},
        {TEXT("weatherLensFx"), WeatherLensFxField, 0, 2},
        {TEXT("foliageWind"), FoliageWindField, 0, 1},
        {TEXT("dynamicSnow"), DynamicSnowField, 0, 1},
        {TEXT("cloudLightRays"), CloudLightRaysField, 0, 1},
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
        {TEXT("naturalWater"), NaturalWaterField, 0, 1},
        {TEXT("waterP3"), WaterP3Cvar, 0, 1},
        {TEXT("waterWaves"), WaterWavesCvar, 0, 1},
        {TEXT("waterVolume"), WaterVolumeCvar, 0, 1},
        {TEXT("waterCaustics"), WaterCausticsCvar, 0, 1},
        {TEXT("waterParticles"), WaterParticlesField, 0, 1},
        {TEXT("waterSurfaceParticles"), WaterSurfaceParticlesCvar, 0, 1},
        {TEXT("waterSmoothing"), WaterSmoothingCvar, 0, 1},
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
        {TEXT("hdrOutput"), HdrOutputField, 0, 2},
        {TEXT("hdrPeakNits"), HdrPeakField, 0, 10000},
        {TEXT("hdrPaperWhiteNits"), HdrPaperField, 80, 500},
        {TEXT("hdrUiNits"), HdrUiField, 80, 500},
        {TEXT("hdrCalibrationRequest"), HdrCalibrationField, 0, 1000000},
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
        {TEXT("highVisualCsmResolution"), CsmResolution, 1024, 4096},
        {TEXT("highVisualProbeIntegrateDownsample"), SpgIntegrateDownsample, 1, 2},
        {TEXT("highVisualProbeTraceResolution"), SpgTraceResolution, 4, 16},
        {TEXT("highVisualWaterReflectionCheckerboard"), WaterReflectionCheckerboard, 0, 1},
        {TEXT("highVisualWaterReflectionDenoising"), WaterReflectionDenoising, 0, 1},
        {TEXT("highVisualReflectionAsync"), ReflectionAsyncCompute, 0, 1},
        {TEXT("highVisualOneFrameThreadLag"), OneFrameThreadLag, 0, 2},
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

    // The first quality tick runs during ConfigureEnvironment, before OpenListener.
    // Freeze this profile for the session: both mesh generation and the habitat
    // handshake must see the same profile, even if the player changes presets.
    bool WantsNaturalWater(int32 Preset, int32 Preference, bool bPlayer, bool bForceOn, bool bForceOff)
    {
        if (bForceOff || bForceOn) return !bForceOff;
        if (Preference != INDEX_NONE) return Preference == 1;
        return bPlayer && VisualTierForPreset(Preset) >= PresetHigh;
    }

    bool RequestedNaturalWater(int32 Preset, int32 Preference)
    {
        static const bool bPlayer = PLATFORM_WINDOWS && FParse::Param(FCommandLine::Get(), TEXT("BridgeRuntimePresentation"));
        static const bool bForceOn = FParse::Param(FCommandLine::Get(), TEXT("BridgeNaturalWater"));
        static const bool bForceOff = FParse::Param(FCommandLine::Get(), TEXT("BridgeNoNaturalWater"));
        return WantsNaturalWater(Preset, Preference, bPlayer, bForceOn, bForceOff);
    }

    constexpr struct { const TCHAR* Name; int32 Value; } NaturalWaterOptions[] = {
        {TEXT("mc.WaterFlowMap"), 2}, {TEXT("mc.Water.Curves"), 1},
        {TEXT("mc.Water.Foam"), 1}, {TEXT("mc.Water.FoamTransport"), 3},
        {TEXT("mc.Fluid.Falls"), 1}, {TEXT("mc.Fluid.Impacts"), 1},
        {TEXT("mc.Fluid.Impacts.Mist"), 2}, {TEXT("mc.Water.Habitat"), 1},
        {TEXT("mc.Water.Habitat.Mist"), 1}
    };
    bool ConfigureNaturalWater()
    {
        // Validate the full set before modifying anything. Individual higher
        // priority overrides (including the user's foam option) still win.
        IConsoleVariable* Variables[UE_ARRAY_COUNT(NaturalWaterOptions)];
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(NaturalWaterOptions); ++Index)
        {
            const TCHAR* Name = NaturalWaterOptions[Index].Name;
            Variables[Index] = IConsoleManager::Get().FindConsoleVariable(Name);
            if (!Variables[Index])
            {
                UE_LOG(LogMinecraftBridgeQuality, Error, TEXT("Cannot apply natural water: missing %s"), Name);
                return false;
            }
        }
        FString Applied;
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(NaturalWaterOptions); ++Index)
        {
            const auto& Option = NaturalWaterOptions[Index];
            Variables[Index]->Set(Option.Value, ECVF_SetByProjectSetting);
            Applied += FString::Printf(TEXT(" %s=%d"), Option.Name, Variables[Index]->GetInt());
        }
        UE_LOG(LogMinecraftBridgeQuality, Display, TEXT("Natural water profile:%s"), *Applied);
        return true;
    }

    bool VoxelGiRequested(const FDetailValues& Details)
    {
        return ResolveVoxelGi(Details.Values[VoxelGiField], CVarVoxelGI.GetValueOnGameThread(), CVarVoxelGI->GetFlags());
    }

    bool SoftwareTracingAvailable(const FDetailValues& Details)
    {
        return (DoesPlatformSupportLumenGI(GMaxRHIShaderPlatform) && DoesProjectSupportDistanceFields()) ||
            (FBridgeVoxelLighting::Supported() && VoxelGiRequested(Details));
    }

    int32 ChooseAutomaticPreset(uint64 DedicatedVideoMemory, uint64 LocalBudget, const FDetailValues& Details)
    {
        return BridgeQualityPreset::ChooseAutomaticPreset(DedicatedVideoMemory, LocalBudget,
            [] { return BridgeQuality::HardwareRayTracingAvailable(); },
            [&Details] { return SoftwareTracingAvailable(Details); });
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

    class FQualityFiles
    {
    public:
        void Initialize()
        {
            if (!FParse::Value(FCommandLine::Get(), TEXT("BridgeQualityFile="), Path))
            {
                Path = FPlatformMisc::GetEnvironmentVariable(TEXT("MCUE_QUALITY_FILE"));
            }
            if (!Path.IsEmpty())
            {
                Path = FPaths::ConvertRelativePathToFull(Path);
                DetailsPath = FPaths::Combine(FPaths::GetPath(Path), TEXT("minecraftue-graphics.txt"));
            }
        }

        bool HasPath() const { return !Path.IsEmpty(); }
        bool Begin(double Now) { return Poll.Begin(Now); }
        bool Observe(double Now, bool bReadSettings)
        {
            if (!HasPath()) return bReadSettings;
            const FSettingsFileStamp QualityStamp = ReadSettingsFileStamp(Path);
            const FSettingsFileStamp DetailsStamp = ReadSettingsFileStamp(DetailsPath);
            return Poll.Observe(Now, bReadSettings, QualityStamp, DetailsStamp);
        }

        int32 ReadRequested(bool bReadSettings, int32 LaunchPreset, int32 CurrentPreset, bool& bRetryRead)
        {
            int32 Requested = bReadSettings ? LaunchPreset : CurrentPreset;
            if (bReadSettings && HasPath())
            {
                const int64 Bytes = IFileManager::Get().FileSize(*Path);
                FString Text;
                bRetryRead = Bytes >= 0 && Bytes <= 128 && !FFileHelper::LoadFileToString(Text, *Path);
                const bool bReadError = Bytes > 128 || bRetryRead;
                Text.TrimStartAndEndInline();
                if (bReadError || !Text.IsEmpty())
                {
                    Requested = bReadError ? Invalid : Parse(Text);
                    if (Requested == Invalid)
                    {
                        if (bReadError) Text = TEXT("<unreadable>");
                        UE_CLOG(Text != LastValue, LogMinecraftBridgeQuality, Warning,
                            TEXT("Invalid value in BridgeQualityFile; keeping the current quality."));
                        LastValue = MoveTemp(Text);
                        Requested = CurrentPreset == Invalid ? LaunchPreset : CurrentPreset;
                    }
                }
            }
            return Requested;
        }
        FDetailValues ReadDetails(const FDetailValues& ActiveDetails, bool* bRetryRead = nullptr) const;
        void CompleteRead(double Now, bool bRetryRead) { Poll.CompleteRead(Now, bRetryRead); }

        bool HasReportDirectory() const
        {
            return HasPath() && IFileManager::Get().DirectoryExists(*FPaths::GetPath(Path));
        }
        bool WritePhotoDirectory() const
        {
            const FString PhotoDir = FPaths::ConvertRelativePathToFull(FPaths::ScreenShotDir() / TEXT("PathTracing"));
            return FFileHelper::SaveStringToFile(PhotoDir + TEXT("\n"),
                *FPaths::Combine(FPaths::GetPath(Path), TEXT("minecraftue-photo-dir.txt")),
                FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        }
        bool WriteEffective(const FString& Content) const { return WriteEffectiveSettings(Path, Content); }

    private:
        FString Path;
        FString DetailsPath;
        FString LastValue;
        BridgeQualityPolicy::TFilePollState<FSettingsFileStamp> Poll;
    };

    struct FQualityState
    {
        FQualityFiles Files;
        BridgeQualityPolicy::TEffectiveStatusState<BridgeQuality::FSceneStatus, FString> EffectiveStatus;
        bool bNaturalWater = false;
        int32 LaunchPreset = Automatic;
        int32 RequestedPreset = Invalid;
        FResolvedPreset ActivePreset;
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
        BridgeQualityPolicy::TScalabilityState<GroupFieldCount> ScalabilityState;

        bool bCaveHitLighting = false;
        bool bRegionalCloudVolume = false;
        BridgeQuality::FCloudVolume Volume;
        bool bCloudAsync = false;
        bool bCloudMapBudget = false;
        int32 AdaptiveCloudTier = 0;
        int32 NearCloudBand = 0;
        float CloudTargetMs = 0.f;
        BridgeCloudBudget::FController CloudBudget;
        double LastCloudSample = 0;
        int32 CloudFramesToSkip = 0;
        bool bHasWindows = false;
        bool bHasEmitters = false;
        bool bWaterUnderside = false;
        bool bVoxelGi = false;
        BridgeLightingPolicy::FTravelBudget Travel;
        FVector LastCamera = FVector::ZeroVector;
        double LastCameraTime = 0;
        double LastGpuSample = 0;
        uint32 LastScene = 0;
        BridgeQualityPolicy::FRenderPercentageState RenderPercentageState;
        FDetailValues ActiveDetails;
        BridgeQualityPolicy::TAppliedFieldState<FDetailValues> FieldState;
        int32 FrameSyncMode = BridgeFrameSync::Full;
        FIntPoint LastViewportSize = FIntPoint::ZeroValue;
        uint64 ReportedDimensions = 0;
        BridgeUpscaling::FSettings Upscaling;
        BridgeUpscaling::EMethod ReportedUpscaler = BridgeUpscaling::EMethod::Pending;
        BridgeFrameGeneration::FStatus FrameGeneration;
    };

    FQualityState& Quality()
    {
        static FQualityState State = []
        {
            FQualityState Value;
            Value.Files.Initialize();
            if (Value.Files.HasPath())
            {
                const FDetailValues Initial = Value.Files.ReadDetails(Value.ActiveDetails);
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

    void BeginTemporaryScalability()
    {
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
    }

    FDetailValues ParseDetailsText(const FString& Text, FDetailValues Details, bool bLocalFab)
    {
#if !WITH_EDITOR
        (void)bLocalFab;
#endif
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
                    (Spec.Field == HdrPeakField && Number > 0 && Number < 200) ||
                    (Spec.Field == SpgTraceResolution && Number != 4 && Number != 8 && Number != 16) ||
                    (Spec.Field == RadianceProbeResolution && Number != 16 && Number != 32))
                {
                    break;
                }
#if WITH_EDITOR
                if (bLocalFab && (Spec.Field == CloudBackendCvar || Spec.Field == WeatherBackendCvar)) break;
#endif
                Details.Values[Spec.Field] = Number;
                break;
            }
        }
        return Details;
    }

    FDetailValues FQualityFiles::ReadDetails(const FDetailValues& ActiveDetails, bool* bRetryRead) const
    {
        FDetailValues Details;
#if WITH_EDITOR
        // An explicit local launch must work even with old saved backend overrides.
        const bool bLocalFab = FParse::Param(FCommandLine::Get(), TEXT("BridgeLocalFab"));
        if (bLocalFab)
        {
            Details.Values[CloudBackendCvar] = 1;
            Details.Values[WeatherBackendCvar] = 1;
        }
#endif
        if (DetailsPath.IsEmpty()) return Details;
        const int64 Bytes = IFileManager::Get().FileSize(*DetailsPath);
        if (Bytes < 0) return Details;
        if (Bytes > 8192)
        {
            return ActiveDetails;
        }
        FString Text;
        if (!FFileHelper::LoadFileToString(Text, *DetailsPath))
        {
            if (bRetryRead) *bRetryRead = true;
            return ActiveDetails;
        }
#if WITH_EDITOR
        return ParseDetailsText(Text, Details, bLocalFab);
#else
        return ParseDetailsText(Text, Details, false);
#endif
    }

    int32 DetailOrDefault(const FDetailValues& Details, EQualityField Field, int32 Default)
    {
        const int32 Value = Details.Values[Field];
        return Value == INDEX_NONE ? Default : Value;
    }

    void ApplyPresetLightingFields(FDetailValues& Chosen, const FDetailValues& Details, const FPresetProfile& Preset,
        bool bHasWindows, bool bHasEmitters = false, bool bWaterUnderside = false)
    {
        const bool bHardwareTracing = Chosen.Values[HardwareTracing] == 1;
        const bool bSoftwareLumen = Chosen.Values[SoftwareLumenField] == 1;
        const bool bPureRasterMode = !bHardwareTracing && !bSoftwareLumen;
        const bool bHardwareGi = bHardwareTracing && Chosen.Values[HardwareGi] == 1;
        const int32 GiMode = DetailOrDefault(Details, HighVisualGiField, Preset.GiMode);
        const bool bHitLighting = bHardwareGi && GiMode == 2;
        const bool bSoftwareGi = !bHardwareGi || GiMode == 1;
        // Pure rasterization always defaults to Tuned VSM (1) unless the user explicitly overrides to CSM/Native VSM.
        const int32 DefaultShadowMode = (bPureRasterMode && Preset.ShadowBackend == 0) ? 1 : Preset.ShadowBackend;
        const int32 ShadowMode = DetailOrDefault(Details, HighVisualShadowsField, DefaultShadowMode);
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
        // Procedural terrain can have an RT hit without a valid Lumen card.
        // With front-layer reflections those hits otherwise turn windows black.
        // Only retry misses. An explicit choice still controls this global UE pass.
        const bool bFrontLayer = DetailOrDefault(Details, TranslucencyReflectionsField, Preset.TranslucencyReflections) != 0;
        // Total internal reflection sees off-screen terrain through the SLW
        // pass, independent of front-layer glass. No card means black there.
        const bool bRetryHits = bWaterUnderside || bHasEmitters || (bFrontLayer && bHasWindows);
        Chosen.Values[ReflectionHitLightingFallback] = bHardReflections
            ? DetailOrDefault(Details, ReflectionHitLightingFallback, bRetryHits ? 1 : Preset.ReflectionHitFallback) : 0;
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
        Chosen.Values[WaterSmoothingCvar] = DetailOrDefault(Details, WaterSmoothingCvar, 0);
        // Follow the appearance preference unless the advanced reflection setting overrides it.
        Chosen.Values[WaterReflectionDenoising] = DetailOrDefault(
            Details, WaterReflectionDenoising, Chosen.Values[WaterSmoothingCvar]);
        Chosen.Values[WaterRefractionDownsample] = Preset.WaterRefractionDownsample;
        Chosen.Values[ReflectionAsyncCompute] = DetailOrDefault(Details, ReflectionAsyncCompute, 0);

        const bool bDirectionalRayShadows = BridgeQuality::HardwareRayTracingAvailable() &&
            DetailOrDefault(Details, DirectionalShadows, Preset.DirectionalRayShadows) == 1;
        Chosen.Values[DirectionalShadows] = bDirectionalRayShadows;
        Chosen.Values[VirtualShadows] = bCsm ? 0 : 1;
        Chosen.Values[WaterVsmFiltering] = !bCsm && !bDirectionalRayShadows;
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

    using BridgeLightingPolicy::ResolveTracing;
    static_assert(ResolveTracing(1, false, true) == 2 && ResolveTracing(1, true, true) == 1);
    static_assert(ResolveTracing(0, true, true) == 0 && ResolveTracing(2, true, true) == 2);
    static_assert(ResolveTracing(2, true, false) == 0 && ResolveTracing(1, false, false) == 0);

    bool SupportsSoftwareMega()
    {
        return ShouldCompileMegaLightsShaders(GMaxRHIShaderPlatform) && DoesProjectSupportDistanceFields()
            && Enabled(TEXT("r.MegaLights.EnableForProject"));
    }

    int32 AdaptiveCloudTier(bool bRegional, FResolvedPreset Selection, const FDetailValues& Details)
    {
        // Explicit Mac Performance keeps Cinematic raster visuals. Start regional
        // clouds at Balanced before the first GPU timing can arrive.
        const bool bMetalCinema = PLATFORM_MAC && Selection.Id == PresetCinematic;
        const int32 Tier = bMetalCinema || (Selection.Id == PresetPerformance && Selection.VisualTier == PresetCinematic)
            ? PresetBalanced : VisualTierForPreset(Selection.VisualTier);
        return BridgeCloudBudget::Automatic(Tier, bRegional, false,
            Details.Values[CloudScale] != INDEX_NONE, CVarCloudAdaptive.GetValueOnGameThread()) ? Tier : 0;
    }

    bool CanRequestCloudAsync()
    {
        // UE 5.8 schedules this work after Lumen, before the opaque lighting
        // passes. RDG owns the fences, resource transitions and fallback.
        if (!GSupportsEfficientAsyncCompute || !GRHISupportsSeparateDepthStencilCopyAccess ||
            CVarCloudAsync.GetValueOnGameThread() == 0) return false;
        // Match ShouldUseComputeCloud in UE before advertising an eligible
        // compute path. A renderer with MSAA cannot bind its scene target UAV.
        if (!UE::PixelFormat::HasCapabilities(PF_FloatRGBA, EPixelFormatCapabilities::TypedUAVLoad) ||
            !UE::PixelFormat::HasCapabilities(PF_G16R16F, EPixelFormatCapabilities::TypedUAVLoad) ||
            GetDefaultMSAACount(GMaxRHIFeatureLevel) > 1) return false;
        auto& Console = IConsoleManager::Get();
        static const auto* Vrt = Console.FindConsoleVariable(TEXT("r.VolumetricRenderTarget"));
        static const auto* Mode = Console.FindConsoleVariable(TEXT("r.VolumetricRenderTarget.Mode"));
        static const auto* FogLate = Console.FindConsoleVariable(TEXT("r.VolumetricCloud.ApplyFogLate"));
        static const auto* DisableCompute = Console.FindConsoleVariable(TEXT("r.VolumetricCloud.DisableCompute"));
        static const auto* HighAP = Console.FindConsoleVariable(TEXT("r.VolumetricCloud.HighQualityAerialPerspective"));
        static const auto* ShadowDebug = Console.FindConsoleVariable(TEXT("r.VolumetricCloud.ShadowMap.Debug"));
        static const auto* AODebug = Console.FindConsoleVariable(TEXT("r.VolumetricCloud.SkyAO.Debug"));
        static const auto* Async = Console.FindConsoleVariable(TEXT("r.RDG.AsyncCompute"));
        static const auto* Immediate = Console.FindConsoleVariable(TEXT("r.RDG.ImmediateMode"));
        static const auto* Merge = Console.FindConsoleVariable(TEXT("r.RDG.MergeRenderPasses"));
        // RDG cannot move cross-queue fences into a merged tile render pass.
        if (Merge && Merge->GetInt() && RHIHasTiledGPU(GMaxRHIShaderPlatform)) return false;
        // The native async path skips high-quality aerial perspective and
        // cloud debug views. Preserve those choices on the graphics queue.
        return Vrt && Vrt->GetInt() > 0 && Mode && BridgeCloudBudget::SupportsLateFog(Mode->GetInt()) &&
            FogLate && FogLate->GetInt() > 0 &&
            DisableCompute && DisableCompute->GetInt() == 0 && HighAP && HighAP->GetInt() == 0 &&
            (!Async || Async->GetInt() > 0) && (!Immediate || Immediate->GetInt() == 0) &&
            (!ShadowDebug || ShadowDebug->GetInt() == 0) && (!AODebug || AODebug->GetInt() == 0);
    }

    int32 DefaultFrameSync(FResolvedPreset Selection)
    {
        // ResolveFrameSync still requires threaded rendering and an RHI or present fence.
        return PLATFORM_MAC && Selection.Id == PresetCinematic ? BridgeFrameSync::OverlapRhi : BridgeFrameSync::Full;
    }

    bool SupportsGlassProjection()
    {
#if MC_GLASS_RGB
        return FBridgeGlassSun::Enabled();
#else
        return false;
#endif
    }

    constexpr int32 ResolveGlassMode(int32 Requested, bool bCanProject)
    {
        return Requested >= 2 && !bCanProject ? 1 : Requested;
    }

    FDetailValues FieldsFor(const FQualityState& State, FResolvedPreset Selection, const FDetailValues& Details)
    {
        const int32 PresetIndex = Selection.VisualTier;
        FPresetProfile Preset = PresetProfile(PresetIndex);
        // Keep the three decks, cloud shadows, software Lumen and full water.
        // Budget secondary lighting before resolving explicit user overrides.
        const bool bMetalCinema = PLATFORM_MAC && Selection.Id == PresetCinematic;
        if (bMetalCinema)
        {
            Preset.RenderScale = 85;
            Preset.HistoryScale = 100;
            Preset.AntiAliasingQuality = 2;
            Preset.PostProcessQuality = 3;
            Preset.ShadowQuality = 3;
            Preset.ShadowBackend = 0;
            Preset.CsmResolution = 1536;
            Preset.GiQuality = 2;
            Preset.ReflectionQuality = 2;
            Preset.SpgDownsample = 32;
            Preset.SpgIntegrateDownsample = 2;
            Preset.SpgTraceResolution = 8;
            Preset.RadianceBudget = 56;
            Preset.RadianceProbeResolution = 16;
            Preset.ReflectionDownsample = 2;
            Preset.ReflectionBounces = 1;
            Preset.ReflectionRoughness = 30;
            Preset.FogGrid = 8;
        }
        FDetailValues Chosen = Details;
        if (Selection.Id == PresetPerformance && PresetIndex == PresetCinematic)
        {
            // Match the Mac raster reference without replacing saved user preferences.
            Chosen.Values[TonemapperSharpen] = DetailOrDefault(Details, TonemapperSharpen, 25);
            Chosen.Values[LightingLodCvar] = DetailOrDefault(Details, LightingLodCvar, 0);
        }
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
        Chosen.Values[GlassLightingCvar] = ResolveGlassMode(
            DetailOrDefault(Details, GlassLightingCvar, Preset.GlassLighting), SupportsGlassProjection());
        Chosen.Values[EndBlackHoleStepsCvar] = Preset.EndBlackHoleSteps;

        const int32 RequestedMode = DetailOrDefault(Details, HardwareTracing, PresetProfile(Selection.Id).HardwareLighting);
        const int32 Mode = ResolveTracing(RequestedMode, BridgeQuality::HardwareRayTracingAvailable(), SoftwareTracingAvailable(Details));
        const bool bHardwareTracing = Mode == 1;
        const bool bSoftwareLumen = Mode == 2;
        const bool bLumen = bHardwareTracing || bSoftwareLumen;
        Chosen.Values[HardwareTracing] = bHardwareTracing;
        Chosen.Values[SoftwareLumenField] = bSoftwareLumen;
        Chosen.Values[HardwareGi] = bLumen && DetailOrDefault(Details, HardwareGi, bSoftwareLumen ? 1 : Preset.HardwareGi) != 0;
        Chosen.Values[HardwareReflections] = bLumen &&
            DetailOrDefault(Details, HardwareReflections, bSoftwareLumen ? 1 : Preset.HardwareReflections) != 0;
        // Distance-field visibility is approximate. Keep it opt-in for thin/covered emitters.
        const bool bSoftwareMega = bSoftwareLumen && Details.Values[MegaLightsAllowed] == 1 && SupportsSoftwareMega();
        Chosen.Values[MegaLightsAllowed] = bSoftwareMega || (bHardwareTracing &&
            Chosen.Values[MegaLightsAllowed] == 1 && ShouldCompileMegaLightsShaders(GMaxRHIShaderPlatform));
        Chosen.Values[MegaSoftware] = bSoftwareMega;
        Chosen.Values[MegaHardware] = bHardwareTracing;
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
        const float CloudBudgetScale = CloudScalePct * 0.01f;
        // One native full-resolution trace path, independent of the sample budget.
        Chosen.Values[CloudTargetModeCvar] = 3;
        const int32 VisualTier = VisualTierForPreset(PresetIndex);
        const bool bCinematic = VisualTier >= PresetCinematic;
        const bool bHigh = VisualTier >= PresetHigh;
        const int32 CloudTier = AdaptiveCloudTier(State.bRegionalCloudVolume, Selection, Details);
        const auto Maps = BridgeCloudBudget::Maps(CloudTier ? CloudTier : VisualTier, CloudTier && State.bCloudMapBudget);
        Chosen.Values[CloudMapSizeCvar] = Maps.ShadowMax;
        Chosen.Values[CloudSkyAOSizeCvar] = Maps.SkyAOMax;
        const bool bTravelClouds = !CloudTier && BridgeLightingPolicy::ReduceClouds(PresetIndex, bSoftwareLumen, State.Travel.CloudsLimited,
            Details.Values[CloudScale] == INDEX_NONE) &&
            CVarTravelClouds.GetValueOnGameThread() != 0;
        Chosen.Values[CloudViewSamplesCvar] = FMath::Max(2,
            FMath::RoundToInt(Preset.CloudViewCap * CloudBudgetScale * (bTravelClouds ? (State.Travel.Limited ? .5625f : .6875f) : 1.f)));
        Chosen.Values[CloudShadowSamplesCvar] = FMath::Max(2,
            FMath::RoundToInt(Preset.CloudShadowCap * CloudBudgetScale * (bTravelClouds ? .75f : 1.f)));
        // Keep fixed-budget sample spacing tied to the deck and preset.
        Chosen.Values[CloudSampleDistanceCvar] = State.bRegionalCloudVolume && State.Volume.Physical
            ? (bCinematic ? 42 : (bHigh ? 80 : 48))
            : (bCinematic ? 15 : (bHigh ? 30 : (State.bRegionalCloudVolume ? 11 : 70)));
        if (bHigh)
        {
            Chosen.Values[CloudZeroDensityStepCvar] =
                BridgeLightingPolicy::CloudEmptyStep(VisualTier, PLATFORM_MAC != 0, bTravelClouds);
            Chosen.Values[CloudMinSamplesCvar] = VisualTier >= PresetUltra ? 6 : 4;
            Chosen.Values[CloudUpsamplingCvar] = 4;
            Chosen.Values[CloudDistantSkyCvar] = 1;
            Chosen.Values[CloudFogEdgesCvar] = 1;
        }
        if (CloudTier)
        {
            const auto Trace = BridgeCloudBudget::Trace(CloudTier, State.CloudBudget.Level, State.NearCloudBand,
                State.Volume.Physical, State.Volume.Cyclone > 0);
            Chosen.Values[CloudViewSamplesCvar] = Trace.View;
            Chosen.Values[CloudShadowSamplesCvar] = Trace.Shadow;
            Chosen.Values[CloudSampleDistanceCvar] = Trace.DistanceTenthsKm;
            Chosen.Values[CloudMinSamplesCvar] = 4 + 2 * State.NearCloudBand;
            Chosen.Values[CloudZeroDensityStepCvar] = 1;
        }
        // Mode 3 does not support the late-fog async route.
        if (State.bRegionalCloudVolume)
            Chosen.Values[CloudPreferAsyncCvar] = int32(State.bCloudAsync &&
                BridgeCloudBudget::SupportsLateFog(Chosen.Values[CloudTargetModeCvar]));
        // Single owner for fog depth slices across all presets (Perf/Balanced=64, High/RasterHigh=96, Ultra/Cinematic=128).
        Chosen.Values[FogGridSlicesCvar] = bMetalCinema ? 96 : VisualTier >= PresetUltra ? 128 : (bHigh ? 96 : 64);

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
        Chosen.Values[WaterSurfaceParticlesCvar] = DetailOrDefault(Details, WaterSurfaceParticlesCvar, bHigh ? WaterParticles : 0);
        Chosen.Values[WaterP3Cvar] = DetailOrDefault(Details, WaterP3Cvar, Preset.WaterP3);
        Chosen.Values[WaterWavesCvar] = DetailOrDefault(Details, WaterWavesCvar, Preset.WaterWaves);
        if (Details.Values[WaterLensFxField] != INDEX_NONE)
        {
            Chosen.Values[WaterFilmCvar] = Details.Values[WaterLensFxField];
            Chosen.Values[WaterDistortionCvar] = Details.Values[WaterLensFxField];
        }

        ApplyPresetLightingFields(Chosen, Details, Preset, State.bHasWindows, State.bHasEmitters, State.bWaterUnderside);
        Chosen.Values[OneFrameThreadLag] = DetailOrDefault(Details, OneFrameThreadLag, DefaultFrameSync(Selection));
#if PLATFORM_MAC
        const float Scale = State.Upscaling.RenderPercentage > 0 ? State.Upscaling.RenderPercentage : Chosen.Values[RenderScale];
        if (BridgeMetalFX::Requested() && Scale > 0 && Scale < 100 && Chosen.Values[DynamicResMode] == 0 &&
            State.Upscaling.Requested == BridgeUpscaling::EMethod::TSR && Details.Values[AntiAliasingMethod] == INDEX_NONE)
        {
            Chosen.Values[AntiAliasingMethod] = AAM_TemporalAA;
            Chosen.Values[TemporalUpsampling] = 0;
        }
#endif
        if (bSoftwareLumen)
        {
            // Separate diffuse and specular histories, rejecting discontinuities at block edges.
            Chosen.Values[RejectNormal] = 1;
            if (PresetIndex == PresetBalanced || PresetIndex == PresetHigh)
            {
                Chosen.Values[DiffuseHistory] = State.Travel.Limited ? 7 : 10;
                Chosen.Values[GlossyHistory] = State.Travel.Limited ? 5 : 12;
                if (State.Travel.Limited && Details.Values[ReflectionRoughness] == INDEX_NONE)
                    Chosen.Values[ReflectionRoughness] = FMath::Min(18, Preset.ReflectionRoughness);
            }
        }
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
            Chosen.Values[MegaLightScreenTraces] = bSoftwareMega;
            if (bSoftwareMega)
            {
                Chosen.Values[MegaLightBudget] = FMath::Min(Chosen.Values[MegaLightBudget], 256);
            }
        }
        // Trim the heaviest sg=3 defaults on High/RasterHigh (RTX 3060 baseline) while preserving lighter sg<=2 and full Ultra/Cinematic grids.
        if (VisualTier == PresetHigh && Chosen.Values[ShadowQuality] == 3)
        {
            Chosen.Values[MegaLightVolumeGridPixelSize] = 16;
            Chosen.Values[MegaLightVolumeGridSizeZ] = 64;
        }
        // Front-layer translucency has tiny screen coverage (glass panes) and burns heavy Async Compute on mid-range GPUs; keep full pass for Ultra/Cinematic.
        if (VisualTier <= PresetHigh)
        {
            Chosen.Values[MegaLightFrontLayerTranslucency] = 0;
        }
        // Generous VSM physical page cache pool prevents page eviction & shadow flashing across large Minecraft vistas.
        if (Chosen.Values[VirtualShadows] == 1)
        {
            if (VisualTier >= PresetCinematic)
            {
                Chosen.Values[VsmMaxPhysicalPages] = 10240;
                Chosen.Values[VsmSmrtSamplesDirectional] = 8;
            }
            else if (VisualTier >= PresetUltra || PresetIndex == PresetRasterHigh)
            {
                Chosen.Values[VsmMaxPhysicalPages] = 8192;
                Chosen.Values[VsmSmrtSamplesDirectional] = 8;
            }
            else if (VisualTier >= PresetBalanced)
            {
                Chosen.Values[VsmMaxPhysicalPages] = 6144;
#if MC_GLASS_RGB
                // Local VSM requests adapt before creating the first shadow. Avoid reserving
                // extra pages for the old unbounded local resolution on this tier.
                if (FBridgeGlassSun::LocalShadows())
                    Chosen.Values[VsmMaxPhysicalPages] = 4096;
#endif
                Chosen.Values[VsmSmrtSamplesDirectional] = 4;
            }
            else
            {
                Chosen.Values[VsmMaxPhysicalPages] = 4096;
                Chosen.Values[VsmSmrtSamplesDirectional] = 4;
            }
        }
        // Tuned VSM keeps native directional resolution on RasterHigh/Ultra (matching static & moving bias to prevent
        // camera-motion blur shifts) while trimming only the topmost clipmap levels on lighter tiers.
        if (Chosen.Values[VirtualShadows] == 1 && Chosen.Values[RigidTerrainShadowCache] == 1)
        {
            if (PresetIndex == PresetRasterHigh)
            {
                Chosen.Values[VsmDirectionalBias] = 0;
                Chosen.Values[VsmDirectionalMovingBias] = 0;
                Chosen.Values[VsmClipmapLastLevel] = 20;
            }
            else if (VisualTier <= PresetHigh)
            {
                Chosen.Values[VsmDirectionalBias] = 5;
                Chosen.Values[VsmDirectionalMovingBias] = 5;
                Chosen.Values[VsmClipmapLastLevel] = 19;
            }
            else if (VisualTier == PresetUltra)
            {
                Chosen.Values[VsmClipmapLastLevel] = 20;
            }
        }
        // Only physical glass needs a full-resolution directional light function for shafts.
        if (Chosen.Values[GlassLightingCvar] != 1)
        {
            Chosen.Values[VolumetricFogLightFunctionScale] = 5;
        }
        if (VisualTier == PresetHigh && Chosen.Values[GlobalIlluminationQuality] == 3)
        {
            Chosen.Values[LumenTranslucencyVolumeGridPixelSize] = 64;
            Chosen.Values[SpgShortRangeAoHzb] = 1;
        }
        return Chosen;
    }

    int32 ResolveFrameSync(int32 Requested)
    {
        static const auto* SyncType = IConsoleManager::Get().FindConsoleVariable(TEXT("r.GTSyncType"));
        return BridgeFrameSync::Resolve(Requested,
            FApp::IsGame() && GIsThreadedRendering && IsRunningRHIInSeparateThread(), SyncType ? SyncType->GetInt() : 0);
    }

    int32 ActualFrameSync(const FQualityState& State)
    {
        static const auto* Lag = IConsoleManager::Get().FindConsoleVariable(TEXT("r.OneFrameThreadLag"));
        return BridgeFrameSync::Effective(State.FrameSyncMode, Lag && Lag->GetInt() > 0);
    }

    int32 DirectionalClipmapMinWidth(float StaticBias, float MovingBias)
    {
        // UE scales directional shadow texel size as 2^LOD bias / internal view width. Coarse texels
        // make flat blocks shadow themselves in bands at grazing angles. Match the tested 1920 px
        // reference at +0.5 bias, lowering the floor for finer presets and leaving larger views alone.
        const float Bias = FMath::Min(FMath::Max(StaticBias, MovingBias), 0.5f);
        return FMath::CeilToInt(1920.0f * FMath::Exp2(Bias - 0.5f));
    }

    void ApplyFields(FQualityState& State, FDetailValues Chosen)
    {
        // Keep the boolean engine CVar separate from our three scheduling modes.
        State.FrameSyncMode = ResolveFrameSync(Chosen.Values[OneFrameThreadLag]);
        Chosen.Values[OneFrameThreadLag] = State.FrameSyncMode == BridgeFrameSync::Full ? 0 : 1;
        State.ScalabilityState.Apply(Chosen.Values, INDEX_NONE,
            [](int32 Index) { return IConsoleManager::Get().FindConsoleVariable(Fields[Index])->GetInt(); },
            []() { return Scalability::IsTemporaryQualityLevelActive(); },
            []() { BeginTemporaryScalability(); },
            [](int32 Index, int32 Target)
            {
                IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Fields[Index]);
                if (Variable->GetInt() != Target) Variable->SetWithCurrentPriority(Target);
            },
            []() { Scalability::ToggleTemporaryQualityLevels(false); });

        static const FName Tag(TEXT("MinecraftBridgeQuality"));
        const bool bDynamicRes = Chosen.Values[DynamicResMode] == 1;
        const bool bFsr = State.Upscaling.Active == BridgeUpscaling::EMethod::FSR;
        const bool bFsrCustom = bFsr && State.Upscaling.bCustomScale && !bDynamicRes;
        const bool bFsrPreset = bFsr && !bFsrCustom;
        const float RenderPercentage = (bDynamicRes || bFsrPreset) ? 0.0f
            : (State.Upscaling.RenderPercentage > 0.0f ? State.Upscaling.RenderPercentage : float(Chosen.Values[RenderScale]));
        const bool bUseCodePriority = bFsrCustom;
        State.RenderPercentageState.Apply(bFsrPreset, bFsrCustom, RenderPercentage, bUseCodePriority,
            [](float A, float B) { return FMath::IsNearlyEqual(A, B, 0.001f); },
            [&]() { return IConsoleManager::Get().FindConsoleVariable(Fields[RenderScale]); },
            [&](IConsoleVariable* Variable) { Variable->Unset(ECVF_SetByGameOverride, Tag); },
            [&](IConsoleVariable* Variable, float Percentage, bool bCode)
            {
                if (bCode) Variable->Set(Percentage, ECVF_SetByCode);
                else Variable->Set(Percentage, ECVF_SetByGameOverride, Tag);
            });
        State.FieldState.Apply(Chosen, GroupFieldCount, int32(UE_ARRAY_COUNT(Fields)), RenderScale,
            [&](int32 Index, FDetailValues& Chosen)
            {
            if (Index == VsmMinCameraViewportWidth && Chosen.Values[VirtualShadows] == 1 && Chosen.Values[DirectionalShadows] == 0)
            {
                // Read both biases after applying or releasing the tuned overrides earlier in this loop.
                static_assert(VsmDirectionalBias < VsmMinCameraViewportWidth && VsmDirectionalMovingBias < VsmMinCameraViewportWidth);
                const auto* StaticBias = IConsoleManager::Get().FindConsoleVariable(Fields[VsmDirectionalBias]);
                const auto* MovingBias = IConsoleManager::Get().FindConsoleVariable(Fields[VsmDirectionalMovingBias]);
                if (ensure(StaticBias && MovingBias))
                {
                    Chosen.Values[Index] = DirectionalClipmapMinWidth(StaticBias->GetFloat(), MovingBias->GetFloat());
                }
            }
            },
            [&](int32 Index, int32 Next, int32 Previous)
            {
            if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Fields[Index]))
            {
                const int32 Target = Next;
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
                    else if (Index == CloudSampleDistanceCvar || Index == VsmDirectionalBias ||
                        Index == VsmDirectionalMovingBias || Index == VolumetricFogLightFunctionScale)
                    {
                        Variable->Set(Target * 0.1f, ECVF_SetByGameOverride, Tag);
                    }
                    else if (Index == ContactShadowLengthCvar)
                    {
                        Variable->Set(float(Target), ECVF_SetByGameOverride, Tag);
                    }
                    else
                    {
                        Variable->Set(Target, ECVF_SetByGameOverride, Tag);
                    }
                }
                else if (Previous != INDEX_NONE)
                {
                    Variable->Unset(ECVF_SetByGameOverride, Tag);
                }
            }
            });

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

#if !UE_BUILD_SHIPPING
#include "BridgeGlassTiming.inl"
#endif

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
        // Movement qualification may trim the idle lead-in from a longer raw capture.
        const int32 FrameCount = []
        {
            int32 Frames = 240;
            FParse::Value(FCommandLine::Get(), TEXT("BridgePerformanceFrames="), Frames);
            return FMath::Clamp(Frames, 240, 480);
        }();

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

        bool WriteMetadata(const FString& Dir, uint32 Scene, uint64 Dims, const FTransform& Camera, int32 Lights) const
        {
            const auto& State = Quality();
            const TCHAR* Label = State.ActivePreset.Id >= 0 ? PresetNames[State.ActivePreset.Id] : TEXT("Auto");
            FString Info = FString::Printf(
                TEXT("engine=%s\npreset=%s\nscene=%u\nqualityRevision=%u\nframes=%d\ninput=%ux%u\noutput=%ux%u\n")
                TEXT("voxelGi=%d\nvoxelReflections=%d\nlumenGi=%d\nhardwareGi=%d\nhardwareReflections=%d\nmegaLights=%d\nactiveBlockLightProxies=%d\n")
                TEXT("cameraUE=%s\nrotationUE=%s\nHighVisualCsmDistanceBlocks=%d\nHighVisualLocalShadowRange=%d\n"),
                *FEngineVersion::Current().ToString(), Label, Scene, State.Revision, FrameCount,
                uint32(Dims & 0xffff), uint32((Dims >> 16) & 0xffff), uint32((Dims >> 32) & 0xffff), uint32(Dims >> 48),
                BridgeQuality::VoxelGiEnabled(), BridgeQuality::VoxelReflectionRoughness() > 0,
                BridgeQuality::LumenGiEnabled(), BridgeQuality::HardwareGiEnabled(),
                BridgeQuality::HardwareReflectionsEnabled(), BridgeQuality::MegaLights(),
                Lights, *Camera.GetLocation().ToString(), *Camera.Rotator().ToString(),
                BridgeQuality::HighVisualCsmDistance(), BridgeQuality::HighVisualLocalShadowRange());
            constexpr const TCHAR* ExtraFields[] = {TEXT("r.RDG.AsyncCompute"), TEXT("r.Lumen.AsyncCompute"),
                TEXT("r.Lumen.DiffuseIndirect.Allow"), TEXT("r.Lumen.Reflections.Allow"), TEXT("r.VSync"),
                TEXT("r.GTSyncType"), TEXT("r.OneFrameThreadLag"), TEXT("t.MaxFPS"), TEXT("mcue.Shadows.LightAngleStep"),
                TEXT("r.VolumetricCloud.ShadowMap.MaxResolution"), TEXT("r.VolumetricCloud.SkyAO.MaxResolution"),
                TEXT("r.VolumetricFog.GridSizeZ"), TEXT("r.Water.SingleLayer.Reflection"),
                TEXT("r.Lumen.Reflections.RadianceCache"), TEXT("r.VoxGlint.NearBridge.OptimizedPipeline"),
                TEXT("r.ParallelBasePass"), TEXT("r.ParallelTranslucency"), TEXT("r.Shadow.CSMCaching"),
                TEXT("r.RHICmd.ParallelTranslate.Enable"), TEXT("r.RHICmd.ParallelTranslate.MaxCommandsPerTranslate")};
            const auto AppendField = [&Info](const TCHAR* Name)
            {
                if (const auto* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
                {
                    Info += FString::Printf(TEXT("%s=%s\n"), Name, *Variable->GetString());
                }
            };
            for (const TCHAR* Field : Fields) AppendField(Field);
            Info += FString::Printf(TEXT("mcue.VoxelGI=%d\n"), VoxelGiRequested(State.ActiveDetails));
            for (const TCHAR* Field : ExtraFields) AppendField(Field);
#if PLATFORM_WINDOWS
            Info += FString::Printf(TEXT("voxglintProtectedScheduling=%d\n"), MinecraftVoxelClipmap::UsesProtectedWorkScheduling());
#endif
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

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeAutomaticPresetPolicyTest, "MinecraftUEViewer.Quality.AutomaticPresetPolicy",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeAutomaticPresetPolicyTest::RunTest(const FString&)
{
    using BridgeQualityPreset::GiB;
    int32 HardwareQueries = 0;
    int32 SoftwareQueries = 0;
    bool bHardware = true;
    bool bSoftware = false;
    const auto H = [&] { ++HardwareQueries; return bHardware; };
    const auto S = [&] { ++SoftwareQueries; return bSoftware; };
    const auto Choose = [&](uint64 Dedicated, uint64 Budget)
    {
        return BridgeQualityPreset::ChooseAutomaticPreset(Dedicated, Budget, H, S);
    };
    TestEqual(TEXT("At 4 GiB dedicated, Performance"), Choose(4 * GiB, 9 * GiB), int32(PresetPerformance));
    TestEqual(TEXT("At 3 GiB budget, Performance"), Choose(9 * GiB, 3 * GiB), int32(PresetPerformance));
    TestEqual(TEXT("Low-memory avoids hardware capability query"), HardwareQueries, 0);
    TestEqual(TEXT("Low-memory avoids software capability query"), SoftwareQueries, 0);
    TestEqual(TEXT("Known memory at 6 GiB dedicated, Balanced"), Choose(6 * GiB, 9 * GiB), int32(PresetBalanced));
    TestEqual(TEXT("Known budget at 5 GiB, Balanced"), Choose(9 * GiB, 5 * GiB), int32(PresetBalanced));
    TestEqual(TEXT("Both memory unknown with hardware, Balanced"), Choose(0, 0), int32(PresetBalanced));
    TestEqual(TEXT("Hardware and memory just above both limits, High"), Choose(6 * GiB + 1, 5 * GiB + 1), int32(PresetHigh));
    TestEqual(TEXT("Hardware queries once for each non-low-memory selection"), HardwareQueries, 4);
    TestEqual(TEXT("Hardware availability avoids software query"), SoftwareQueries, 0);
    bHardware = false;
    TestEqual(TEXT("No tracing, Performance"), Choose(9 * GiB, 9 * GiB), int32(PresetPerformance));
    bSoftware = true;
    TestEqual(TEXT("Software available at 5 GiB, Balanced"), Choose(5 * GiB, 0), int32(PresetBalanced));
    TestEqual(TEXT("Software available one byte below 5 GiB, Performance"), Choose(5 * GiB - 1, 0), int32(PresetPerformance));
    TestEqual(TEXT("No hardware queries twice per selection"), HardwareQueries, 7);
    TestEqual(TEXT("Software capability evaluated only after absent hardware"), SoftwareQueries, 3);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeAutomaticLightsPresetTest, "MinecraftUEViewer.Quality.AutomaticLights",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeAutomaticLightsPresetTest::RunTest(const FString&)
{
    using BridgeQualityPreset::AllowsAutomaticLights;
    for (int32 Id = 0; Id < PresetCount; ++Id)
    {
        const bool Expected = Id == PresetUltra || Id == PresetCinematic;
        TestEqual(PresetNames[Id], AllowsAutomaticLights(ResolvePreset(Id, PresetHigh, false).Id), Expected);
        TestEqual(TEXT("Use the resolved automatic choice"), AllowsAutomaticLights(ResolvePreset(Automatic, Id, false).Id), Expected);
    }
    TestFalse(TEXT("Mac Performance keeps its own light budget"),
        AllowsAutomaticLights(ResolvePreset(PresetPerformance, PresetHigh, true).Id));
    TestFalse(TEXT("Unresolved quality does not request lamps"), AllowsAutomaticLights(Invalid));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeGlassDefaultsTest, "MinecraftUEViewer.Quality.GlassLighting",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeGlassDefaultsTest::RunTest(const FString&)
{
    const FQualityState State{};
    for (int32 Id = 0; Id < PresetCount; ++Id)
    {
        const auto Selection = ResolvePreset(Id, PresetHigh, false);
        const int32 DefaultMode = VisualTierForPreset(Id) <= PresetHigh ? 2 : 1;
        TestEqual(PresetNames[Id], PresetProfile(Id).GlassLighting, DefaultMode);
        const int32 EffectiveDefault = ResolveGlassMode(DefaultMode, SupportsGlassProjection());
        for (const auto& Follow : {Selection, ResolvePreset(Automatic, Id, false)})
        {
            TestEqual(TEXT("Glass follows the selected preset when no override is saved"),
                FieldsFor(State, Follow, FDetailValues{}).Values[GlassLightingCvar], EffectiveDefault);
        }
        for (int32 Option : {int32(INDEX_NONE), 0, 1, 2, 3, 4})
        {
            const auto Details = ParseDetailsText(FString::Printf(TEXT("glassLighting=%d"), Option), FDetailValues{}, false);
            const bool bExplicit = Option >= 0 && Option <= 3;
            TestEqual(TEXT("Accept only valid glass modes"), Details.Values[GlassLightingCvar],
                bExplicit ? Option : int32(INDEX_NONE));
            const auto Chosen = FieldsFor(State, Selection, Details);
            const int32 Request = bExplicit ? Option : DefaultMode;
            TestEqual(TEXT("Glass projection preserves all modes"), ResolveGlassMode(Request, true), Request);
            TestEqual(TEXT("Unsupported renderer preserves old off/on values"),
                ResolveGlassMode(Request, false), Request == 0 ? 0 : 1);
            TestEqual(TEXT("Glass respects preset, override and renderer support"),
                Chosen.Values[GlassLightingCvar], ResolveGlassMode(Request, SupportsGlassProjection()));
        }
    }
    const FPresetProfile& High = PresetProfile(PresetHigh);
    FDetailValues Detail;
    FDetailValues Chosen;
    Chosen.Values[HardwareTracing] = Chosen.Values[HardwareReflections] = Chosen.Values[HardwareGi] = 1;
    ApplyPresetLightingFields(Chosen, Detail, High, true);
    TestEqual(TEXT("Front reflections retry uncached hits"), Chosen.Values[ReflectionHitLightingFallback], 1);
    TestEqual(TEXT("Surface cache GI is unchanged"), Chosen.Values[HitLighting], 0);
    ApplyPresetLightingFields(Chosen, Detail, High, false);
    TestEqual(TEXT("Last window removed releases automatic fallback"), Chosen.Values[ReflectionHitLightingFallback], High.ReflectionHitFallback);
    Detail.Values[ReflectionHitLightingFallback] = 1;
    ApplyPresetLightingFields(Chosen, Detail, High, false);
    TestEqual(TEXT("Explicit fallback is independent of window presence"), Chosen.Values[ReflectionHitLightingFallback], 1);
    Detail.Values[ReflectionHitLightingFallback] = 0;
    ApplyPresetLightingFields(Chosen, Detail, High, true);
    TestEqual(TEXT("Explicit reflection fallback off wins"), Chosen.Values[ReflectionHitLightingFallback], 0);
    ApplyPresetLightingFields(Chosen, Detail, High, false, true);
    TestEqual(TEXT("Manual opt out also controls emitter hits"), Chosen.Values[ReflectionHitLightingFallback], 0);
    Detail.Values[ReflectionHitLightingFallback] = INDEX_NONE;
    ApplyPresetLightingFields(Chosen, Detail, High, false, true);
    TestEqual(TEXT("Retry uncached emitter hits without glass"), Chosen.Values[ReflectionHitLightingFallback], 1);
    Detail.Values[ReflectionHitLightingFallback] = INDEX_NONE;
    Detail.Values[TranslucencyReflectionsField] = 0;
    ApplyPresetLightingFields(Chosen, Detail, High, true);
    TestEqual(TEXT("Keep the existing opaque-only preset"), Chosen.Values[ReflectionHitLightingFallback], High.ReflectionHitFallback);
    ApplyPresetLightingFields(Chosen, Detail, High, false, false, true);
    TestEqual(TEXT("Underwater hits do not require front-layer glass"), Chosen.Values[ReflectionHitLightingFallback], 1);
    TestEqual(TEXT("Underwater leaves GI unchanged"), Chosen.Values[HitLighting], 0);
    Detail.Values[ReflectionHitLightingFallback] = 0;
    ApplyPresetLightingFields(Chosen, Detail, High, true, true, true);
    TestEqual(TEXT("Explicit off also wins underwater"), Chosen.Values[ReflectionHitLightingFallback], 0);
    Detail.Values[ReflectionHitLightingFallback] = 1;
    Chosen.Values[HardwareTracing] = 0;
    ApplyPresetLightingFields(Chosen, Detail, High, true);
    TestEqual(TEXT("No RT fallback without hardware tracing"), Chosen.Values[ReflectionHitLightingFallback], 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeNaturalWaterTest, "MinecraftUEViewer.Quality.NaturalWater",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeNaturalWaterTest::RunTest(const FString&)
{
    for (int32 Id = 0; Id < PresetCount; ++Id)
    {
        const bool Expected = Id != PresetPerformance && Id != PresetBalanced;
        TestEqual(PresetNames[Id], WantsNaturalWater(Id, INDEX_NONE, true, false, false), Expected);
        TestEqual(TEXT("Automatic uses resolved preset"),
            WantsNaturalWater(ResolvePreset(Automatic, Id, false).Id, INDEX_NONE, true, false, false), Expected);
        TestFalse(TEXT("Bare replay stays opt-in"), WantsNaturalWater(Id, INDEX_NONE, false, false, false));
        TestTrue(TEXT("Explicit preference"), WantsNaturalWater(Id, 1, true, false, false));
        TestFalse(TEXT("Opt out"), WantsNaturalWater(Id, 0, true, false, false));
        TestTrue(TEXT("Developer opt-in"), WantsNaturalWater(Id, 0, false, true, false));
        TestFalse(TEXT("Developer opt-out"), WantsNaturalWater(Id, 1, true, false, true));
    }
    for (const auto& Option : NaturalWaterOptions)
    {
        TestNotNull(Option.Name, IConsoleManager::Get().FindConsoleVariable(Option.Name));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterSmoothingTest, "MinecraftUEViewer.Quality.WaterSmoothing",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterSmoothingTest::RunTest(const FString&)
{
    const FQualityState State{};
    constexpr int32 Options[] = {INDEX_NONE, 0, 1};
    for (int32 Id = 0; Id < PresetCount; ++Id)
    {
        const auto Selection = ResolvePreset(Id, PresetHigh, false);
        FDetailValues Details;
        for (int32 Smoothing : Options)
        {
            Details.Values[WaterSmoothingCvar] = Smoothing;
            for (int32 Denoising : Options)
            {
                Details.Values[WaterReflectionDenoising] = Denoising;
                const auto Chosen = FieldsFor(State, Selection, Details);
                const int32 Expected = Smoothing == 1 ? 1 : 0;
                TestEqual(TEXT("Water smoothing defaults off across presets"), Chosen.Values[WaterSmoothingCvar], Expected);
                TestEqual(TEXT("Reflection override takes precedence"), Chosen.Values[WaterReflectionDenoising],
                    Denoising == INDEX_NONE ? Expected : Denoising);
            }
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeSoftwareGiPreferenceTest, "MinecraftUEViewer.Quality.SoftwareGiPreference",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeSoftwareGiPreferenceTest::RunTest(const FString&)
{
    TestEqual(TEXT("Software GI defaults to Lumen"), CVarVoxelGI->GetDefaultValue(), FString(TEXT("0")));
    TestFalse(TEXT("Follow uses Lumen by default"), ResolveVoxelGi(INDEX_NONE, 0, ECVF_SetByConstructor));
    TestTrue(TEXT("Explicit voxel DDA"), ResolveVoxelGi(1, 0, ECVF_SetByConstructor));
    TestFalse(TEXT("Explicit Lumen"), ResolveVoxelGi(0, 1, ECVF_SetByProjectSetting));
    TestTrue(TEXT("Command line can select DDA"), ResolveVoxelGi(0, 1, ECVF_SetByCommandline));
    TestFalse(TEXT("Capture pass can select Lumen"), ResolveVoxelGi(1, 0, ECVF_SetByConsole));
    static_assert(VoxelGiField >= UE_ARRAY_COUNT(Fields), "File preferences must not overwrite the console default");
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeMacPerformanceTest, "MinecraftUEViewer.Quality.MacPerformance",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeMacPerformanceTest::RunTest(const FString&)
{
    const FQualityState State{};
    const auto Mac = ResolvePreset(PresetPerformance, PresetBalanced, true);
    TestTrue(TEXT("Performance keeps its ID and drives Cinematic tier consumers"),
        Mac.Id == PresetPerformance && Mac.VisualTier == PresetCinematic);
    const FDetailValues Defaults = FieldsFor(State, Mac, {});
    FDetailValues Reference;
    Reference.Values[HardwareTracing] = 0;
    Reference.Values[TonemapperSharpen] = 25;
    Reference.Values[LightingLodCvar] = 0;
    const auto Cine = ResolvePreset(PresetCinematic, PresetPerformance, true);
    TestTrue(TEXT("Performance keeps its reference preferences independently of Metal Cinema"),
        Defaults == FieldsFor(State, Mac, Reference));
    TestTrue(TEXT("Raster stays off both tracing paths"),
        Defaults.Values[HardwareTracing] == 0 && Defaults.Values[SoftwareLumenField] == 0 &&
        Defaults.Values[HardwareGi] == 0 && Defaults.Values[HardwareReflections] == 0 && Defaults.Values[MegaLightsAllowed] == 0);
    TestTrue(TEXT("Native resolution, full cloud tracing and water"),
        Defaults.Values[RenderScale] == 100 && Defaults.Values[HistoryScale] == 150 &&
        Defaults.Values[CloudViewSamplesCvar] == 512 && Defaults.Values[WaterP3Cvar] == 1);

    FDetailValues Custom;
    Custom.Values[RenderScale] = 80;
    Custom.Values[TonemapperSharpen] = 0;
    Custom.Values[LightingLodCvar] = 1;
    const auto Edited = FieldsFor(State, Mac, Custom);
    TestTrue(TEXT("Explicit settings take precedence"),
        Edited.Values[RenderScale] == 80 && Edited.Values[TonemapperSharpen] == 0 && Edited.Values[LightingLodCvar] == 1);

    FQualityState Regional;
    Regional.bRegionalCloudVolume = true;
    Regional.bCloudMapBudget = true;
    Regional.Volume.Physical = true;
    if (CVarCloudAdaptive.GetValueOnGameThread() == 1)
    {
        const auto Live = FieldsFor(Regional, Mac, {});
        TestTrue(TEXT("Mac Performance limits first-frame regional clouds while preserving native resolution"),
            Live.Values[CloudTargetModeCvar] == 3 && Live.Values[CloudViewSamplesCvar] == 62 &&
            Live.Values[CloudShadowSamplesCvar] == 5 && Live.Values[CloudMapSizeCvar] == 320 &&
            Live.Values[RenderScale] == 100 && Live.Values[WaterP3Cvar] == 1);
        FDetailValues Manual;
        Manual.Values[CloudScale] = 100;
        TestTrue(TEXT("Manual tracing remains explicit and Mac Cinematic starts with bounded cloud cost"),
            FieldsFor(Regional, Mac, Manual).Values[CloudTargetModeCvar] == 3 &&
            FieldsFor(Regional, Cine, Manual).Values[CloudViewSamplesCvar] == 512 &&
            FieldsFor(Regional, Cine, {}).Values[CloudViewSamplesCvar] == (PLATFORM_MAC ? 62 : 512));
    }

    const auto LowMemory = ResolvePreset(Automatic, PresetPerformance, true);
    TestTrue(TEXT("Auto and other platforms keep lightweight Performance"),
        LowMemory == ResolvePreset(PresetPerformance, PresetHigh, false) &&
        LowMemory.VisualTier == PresetPerformance && FieldsFor(State, LowMemory, {}).Values[RenderScale] == 58);
    for (int32 Id = PresetBalanced; Id < PresetCount; ++Id)
    {
        TestTrue(TEXT("Other tiers are unchanged"), ResolvePreset(Id, PresetPerformance, true) == FResolvedPreset{Id, Id});
    }
    return true;
}
#endif

int32 BridgeQuality::StartupFrameGenerationBackend()
{
    const FQualityState& State = Quality();
    return State.Files.ReadDetails(State.ActiveDetails).Values[FrameGenBackendField];
}

int32 BridgeQuality::ActiveFrameSync()
{
    return ActualFrameSync(Quality());
}

bool BridgeQuality::IsRhiOverlapConfigured()
{
    return Quality().FrameSyncMode == BridgeFrameSync::OverlapRhi;
}

void BridgeQuality::SyncEndFrame()
{
    if (!GIsThreadedRendering || ActiveFrameSync() != BridgeFrameSync::OverlapRhi)
    {
        return;
    }
    // OnEndFrame runs after UE's N-1 pipeline fence and before the next input pump.
    // Retire this frame's scene commands on the RT. Only RHI submission can overlap the next tick.
    FRenderCommandFence Fence;
    Fence.BeginFence(FRenderCommandFence::ESyncDepth::RenderThread);
    BridgeSessionPerf::Mark(TEXT("rt_wait"));
    Fence.Wait(true);
    BridgeSessionPerf::Mark(nullptr);
}

void BridgeQuality::Tick()
{
    FQualityState& State = Quality();
    const double Now = FPlatformTime::Seconds();
    if (!State.Files.Begin(Now))
    {
        return;
    }
    bool bReadSettings = State.ActivePreset.Id == Invalid;
    if (State.ActivePreset.Id == Invalid)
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
    }
    bReadSettings = State.Files.Observe(Now, bReadSettings);
    bool bRetryRead = false;
    int32 Requested = State.Files.ReadRequested(bReadSettings, State.LaunchPreset, State.RequestedPreset, bRetryRead);
#if WITH_EDITOR
    if (FParse::Param(FCommandLine::Get(), TEXT("BridgeLocalFab")) &&
        FParse::Param(FCommandLine::Get(), TEXT("BridgeLockLaunchQuality")))
    {
        Requested = State.LaunchPreset;
    }
#endif
    const FDetailValues Details = bReadSettings ? State.Files.ReadDetails(State.ActiveDetails, &bRetryRead) : State.ActiveDetails;
    if (State.ActivePreset.Id == Invalid)
    {
        State.AutomaticPreset = ChooseAutomaticPreset(State.DedicatedVideoMemory, State.LocalVramBudget, Details);
    }
    const FResolvedPreset Selected = ResolvePreset(Requested, State.AutomaticPreset, PLATFORM_MAC != 0);
    const bool bWantsWater = RequestedNaturalWater(Selected.Id, Details.Values[NaturalWaterField]);
    if (State.ActivePreset.Id == Invalid && bWantsWater)
    {
        State.bNaturalWater = ConfigureNaturalWater();
    }
    if (bReadSettings)
    {
        State.Files.CompleteRead(Now, bRetryRead);
    }

    if (BridgeHdr::Update({
            DetailOrDefault(Details, HdrOutputField, 0), DetailOrDefault(Details, HdrPeakField, 0),
            DetailOrDefault(Details, HdrPaperField, 203), DetailOrDefault(Details, HdrUiField, 203),
            DetailOrDefault(Details, HdrCalibrationField, 0)}, Now))
    {
        State.EffectiveStatus.MarkImmediate();
    }
    // Moving a calibration slider must not reapply unrelated lighting, GI or upscaler settings.
    for (int32 I = HdrOutputField; I <= HdrCalibrationField; ++I)
    {
        State.ActiveDetails.Values[I] = Details.Values[I];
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
        Details != State.ActiveDetails ||
        ResolveFrameSync(DetailOrDefault(Details, OneFrameThreadLag, DefaultFrameSync(Selected))) != State.FrameSyncMode;
    const bool bViewportScaleChanged = !bSettingsChanged && EffectiveTargetHeight > 0 &&
        ViewportSize.Y > 0 && ViewportSize != State.LastViewportSize;
    const bool bDimensionsChanged = ObservedDims != State.ReportedDimensions;
    const bool bRuntimeFallback = !bSettingsChanged && State.Upscaling.Active != EMethod::TSR &&
        Observed != EMethod::Pending && Observed != State.Upscaling.Active;
    if (!bSettingsChanged && !bViewportScaleChanged && !bRuntimeFallback && !bFrameGenerationChanged &&
        Observed == State.ReportedUpscaler && !bDimensionsChanged && FrameGenerationTrace.IsEmpty() &&
        !State.EffectiveStatus.Due(Now))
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
        State.RenderPercentageState.RequestForce(State.Upscaling.Active == EMethod::FSR && State.Upscaling.bCustomScale);
        UE_CLOG(bSettingsChanged && Details.Values[GlassLightingCvar] >= 2 && !SupportsGlassProjection(),
            LogMinecraftBridgeQuality, Warning,
            TEXT("Requested glassLighting=%d requires the RGB deferred projection hook. Using glassLighting=1 on this renderer."),
            Details.Values[GlassLightingCvar]);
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
    Effective += FString::Printf(TEXT(" NaturalWater=%d NaturalWaterRestart=%d"),
        int32(State.bNaturalWater), int32(bWantsWater != State.bNaturalWater));
    for (const auto& Option : NaturalWaterOptions)
    {
        if (const auto* Var = IConsoleManager::Get().FindConsoleVariable(Option.Name))
        {
            // Foam already has an independent setting in Fields.
            if (FCString::Strcmp(Option.Name, Fields[WaterFoamCvar]) != 0)
            {
                Effective += FString::Printf(TEXT(" %s=%d"), Option.Name, Var->GetInt());
            }
        }
    }
    Effective += FString::Printf(TEXT(" mcue.VoxelGI=%d GlassProjectionAvailable=%d"),
        VoxelGiRequested(State.ActiveDetails), SupportsGlassProjection());
    Effective += FString::Printf(TEXT(" CloudAdaptive=%d CloudBudgetLevel=%d CloudNearBand=%d CloudTargetMs=%.2f")
        TEXT(" CloudAsyncRHI=%d CloudAsyncRequested=%d"),
        int32(State.AdaptiveCloudTier != 0), BridgeQuality::ActiveCloudBudgetLevel(),
        State.NearCloudBand, State.CloudTargetMs, int32(GSupportsEfficientAsyncCompute), int32(State.bCloudAsync));
    const auto& Volume = State.Volume;
    Effective += FString::Printf(TEXT(" CloudScaleMode=%d CloudBaseKm=%.4f CloudHeightKm=%.4f CloudTraceKm=%.3f")
        TEXT(" CloudLocalVolumes=%d CloudCyclone=%d CloudCachedLight=%d"), int32(Volume.Physical), Volume.BottomKm,
        Volume.HeightKm, Volume.TraceKm, Volume.LocalVolumes, Volume.Cyclone, int32(Volume.CachedLight));
    Effective += FString::Printf(TEXT(" SoftwareMegaAvailable=%d TravelLighting=%d TravelClouds=%d VoxelGi=%d VoxelReflections=%d VoxelRoughness=%.2f VoxelGiTier=%d"),
        SupportsSoftwareMega(), State.Travel.Limited, State.Travel.CloudsLimited, VoxelGiEnabled(), VoxelReflectionRoughness() > 0,
        VoxelReflectionRoughness(), VoxelGiTier());
    for (const TCHAR* Field : {TEXT("mcue.Clouds.ScaleMode"), TEXT("mcue.Clouds.Adaptive"), TEXT("mcue.Clouds.NearFilter"), TEXT("mcue.Clouds.AsyncCompute"), TEXT("r.VolumetricCloud.ApplyFogLate"),
        TEXT("r.VolumetricCloud.DisableCompute"), TEXT("r.VolumetricCloud.HighQualityAerialPerspective"),
        TEXT("r.RDG.AsyncCompute"), TEXT("r.RDG.ImmediateMode"), TEXT("r.RDG.MergeRenderPasses"),
        TEXT("mcue.Clipmap.Enabled"), TEXT("mcue.Clipmap.AutoLoad"), TEXT("mcue.Clipmap.Radius"),
        TEXT("mcue.Clipmap.LoadBudget"), TEXT("mcue.Clipmap.Quality"), TEXT("mcue.Clipmap.CustomDensityPercent"),
        TEXT("mcue.Clipmap.CustomMaxVoxelSize"),
        TEXT("r.MegaLights.EnableForProject"), TEXT("r.MegaLights.ScreenTraces.Quality"),
        TEXT("r.MegaLights.HardwareRayTracing.EvaluateMaterialMode"), TEXT("r.MegaLights.Temporal"),
        TEXT("r.MegaLights.Temporal.MaxFramesAccumulated"), TEXT("r.MegaLights.Temporal.HistoryDistanceThreshold"),
        TEXT("r.MegaLights.Temporal.MinFramesAccumulatedForHistoryMiss"), TEXT("r.MegaLights.Temporal.NeighborhoodClampScale"),
        TEXT("mcue.Raster.Enabled"), TEXT("mcue.Raster.Floodfill"), TEXT("mcue.Raster.FloodfillSize"),
        TEXT("mcue.Raster.VoxelBounce"), TEXT("mcue.Raster.VoxelBounceStrength"),
        TEXT("mcue.Raster.Volumetrics"), TEXT("mcue.Raster.SSILVB"), TEXT("mcue.Raster.ScreenShadows"),
        TEXT("mcue.Raster.DirectionalSky"), TEXT("mcue.Raster.AtmosphereLook"), TEXT("mcue.Raster.ColorStrength")})
    {
        if (const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Field))
        {
            Effective += FString::Printf(TEXT(" %s=%s"), Field, *Variable->GetString());
        }
    }
    Effective += FString::Printf(TEXT(" mcue.FrameSyncMode=%d"), ActualFrameSync(State));
    const TCHAR* Label = PresetNames[Selected.Id];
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
    State.EffectiveStatus.BeginReport();
    if (State.Files.HasReportDirectory())
    {
        State.EffectiveStatus.EnsurePhotoDirectory([&State] { return State.Files.WritePhotoDirectory(); });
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
            TEXT("DetailsVersion=2 RendererPid=%u QualityPreset=%s RequestedQuality=%s VisualTier=%d DedicatedVramMiB=%llu VramBudgetMiB=%llu ")
            TEXT("VramBudgetSource=%s ")
            TEXT("ShadowLodBias=%.2f RayTracingAvailable=%d LumenGi=%d HardGi=%d HardReflections=%d ")
            TEXT("TranslucencyReflections=%d DirectionalRayShadows=%d SunShadowSmooth=%d RegionChunks=%d DynamicRange=%d DynamicBudget=%d ")
            TEXT("ExposureMode=%d ExposureBias=%d LocalExposure=%d CaveBrightness=%d BlockLightIntensity=%d ColoredLightStrength=%d ")
            TEXT("BloomIntensity=%d Saturation=%d Contrast=%d ColorTemp=%d VignetteIntensity=%d MotionBlur=%d ")
            TEXT("CloudLayers=%d CloudShadows=%d FogDensity=%d RainWetness=%d PuddleDepressions=%d PrecipDensity=%d ")
            TEXT("WeatherLensFx=%d FoliageWind=%d DynamicSnow=%d CloudLightRays=%d ")
            TEXT("WaterAbsorption=%d WaterScattering=%d WaterP3=%d WaterWaves=%d HighVisualLocalShadowRange=%d ")
            TEXT("SoftwareLumen=%d LumenReflections=%d HighVisualCsmDistanceBlocks=%d CaveHitLighting=%d%s\n")
            TEXT("FrameGenBackend=%s FrameGenModes=%d FrameGenMultiplier=%d FrameGenRestartRequired=%d\n")
            TEXT("RenderInput=%ux%u RenderOutput=%ux%u\n"),
            Label, HardwareLighting(), MegaLights(), CloudSamples(), *Effective,
            FPlatformProcess::GetCurrentProcessId(), Label, RequestedLabel, Tier,
            State.DedicatedVideoMemory / MiB, State.LocalVramBudget / MiB, State.VramBudgetSource,
            ShadowBias ? ShadowBias->GetFloat() : 0.0f,
            HardwareRayTracingAvailable(), LumenGiEnabled(), HardwareGiEnabled(), HardwareReflectionsEnabled(),
            TranslucencyReflectionsEnabled(), DirectionalRayShadows(), SunShadowSmooth(Tier),
            TerrainRegionEdge(), DynamicRayRange(), DynamicRayBudget(),
            ExposureMode(), ExposureBiasSetting(), LocalExposureStrength(),
            FMath::RoundToInt(CaveBrightnessScale() * 100.0f), FMath::RoundToInt(BlockLightScale() * 100.0f),
            FMath::RoundToInt(ColoredLightStrength() * 100.0f),
            FMath::RoundToInt(BloomScale() * 100.0f), FMath::RoundToInt(ColorSaturation() * 100.0f),
            FMath::RoundToInt(ColorContrast() * 100.0f), FMath::RoundToInt(ColorTemp()),
            FMath::RoundToInt(VignetteIntensity() * 100.0f), FMath::RoundToInt(MotionBlurAmount() * 200.0f),
            CloudLayers(), CloudShadowsEnabled(Tier), FMath::RoundToInt(FogDensityScale() * 100.0f),
            RainWetnessMode(), PuddleDepressionsEnabled(), FMath::RoundToInt(PrecipDensityScale() * 100.0f),
            WeatherLensFx(), FoliageWindEnabled(), DynamicSnowEnabled(), CloudLightRaysEnabled(),
            FMath::RoundToInt(WaterScale.X * 100.0f), FMath::RoundToInt(WaterScale.Y * 100.0f),
            WaterP3Enabled(Tier), WaterWavesEnabled(), HighVisualLocalShadowRange(),
            SoftwareLumen(), LumenReflectionsEnabled(), HighVisualCsmDistance(),
            CaveHitLightingActive(), *Upscaling,
            BridgeFrameGeneration::Name(FrameGeneration.Backend), FrameGeneration.SupportedModes,
            FrameGeneration.Multiplier, FrameGeneration.bRestartRequired,
            RenderInW, RenderInH, RenderOutW, RenderOutH);
        const auto& Scene = State.EffectiveStatus.GetScene();
        const FString SceneReport = FString::Printf(
            TEXT("SceneDimension=%d EndFlashBursts=%u ClipmapSettingsReceived=%d ClipmapVisibleTiles=%d ")
            TEXT("ClipmapParsedChunks=%d ClipmapCachedChunks=%d ClipmapResidentBytes=%lld\n"),
            Scene.Dimension, Scene.EndFlashBursts, Scene.bClipmapSettingsReceived, Scene.ClipmapVisibleTiles,
            Scene.ClipmapParsedChunks, Scene.ClipmapCachedChunks, Scene.ClipmapResidentBytes);
        BridgeSessionPerf::Settings(Status + SceneReport);
        State.EffectiveStatus.CompleteWrite(Now, State.Files.WriteEffective(
            Status + BridgeHdr::Status() + SceneReport + State.EffectiveStatus.GetAtlas() + FrameGenerationTrace));
    }
}

void BridgeQuality::SetTerrainAtlasStatus(const TCHAR* Filter, int32 Anisotropy, int32 Mips, int32 BoundSprites)
{
    FQualityState& State = Quality();
    State.EffectiveStatus.SetAtlas(FString::Printf(
        TEXT("TerrainFilter=%s TerrainAF=%d TerrainMips=%d TerrainBoundSprites=%d\n"),
        Filter, Anisotropy, Mips, BoundSprites));
}

void BridgeQuality::SetSceneStatus(const FSceneStatus& Status)
{
    FQualityState& State = Quality();
    State.EffectiveStatus.SetScene(Status);
}

uint32 BridgeQuality::Revision()
{
    return Quality().Revision;
}

int32 BridgeQuality::ActivePresetIndex()
{
    const FQualityState& State = Quality();
    return State.ActivePreset.VisualTier >= 0 ? State.ActivePreset.VisualTier : State.AutomaticPreset;
}

bool BridgeQuality::AutomaticLightsEnabled()
{
    return BridgeQualityPreset::AllowsAutomaticLights(Quality().ActivePreset.Id);
}

int32 BridgeQuality::PresetTier()
{
    return VisualTierForPreset(ActivePresetIndex());
}

bool BridgeQuality::IsRasterHighPreset()
{
    return ActivePresetIndex() == PresetRasterHigh;
}

float BridgeQuality::CloudSamples()
{
    const auto& State = Quality();
    const int32 Custom = State.ActiveDetails.Values[CloudScale];
    if (Custom != INDEX_NONE)
    {
        return Custom * 0.01f;
    }
    return PresetProfile(State.ActivePreset.VisualTier).CloudScale * 0.01f;
}

BridgeQuality::FCloudRendering BridgeQuality::CloudRendering(int32 LightMode, bool bPhysical)
{
    const auto& State = Quality();
    const int32 Tier = PresetTier();
    const bool bAdaptive = AdaptiveCloudTier(true, State.ActivePreset, State.ActiveDetails) != 0;
    constexpr int32 FullTracePolicy = 2; // Budget helper index for native VRT 3.
    return {
        BridgeCloudBudget::CachedLighting(LightMode, bAdaptive, PLATFORM_MAC != 0, bPhysical,
            Tier, FullTracePolicy),
        BridgeCloudBudget::ShortNearTrace(bAdaptive, bPhysical, Tier, FullTracePolicy)
    };
}

int32 BridgeQuality::ActiveCloudBudgetLevel()
{
    const auto& State = Quality();
    return State.AdaptiveCloudTier ? State.CloudBudget.Level : -1;
}

int32 BridgeQuality::ActiveNearCloudBand()
{
    return Quality().NearCloudBand;
}

BridgeQuality::FCloudSampling BridgeQuality::CloudSampling()
{
    // Read the live settings, including console overrides, without issuing any
    // render commands. The material writer also applies the component limit.
    static const auto* View = IConsoleManager::Get().FindConsoleVariable(Fields[CloudViewSamplesCvar]);
    static const auto* Distance = IConsoleManager::Get().FindConsoleVariable(Fields[CloudSampleDistanceCvar]);
    static const auto* MinCount = IConsoleManager::Get().FindConsoleVariable(Fields[CloudMinSamplesCvar]);
    return {View ? FMath::Max(2.f, View->GetFloat()) : 256.f,
        Distance ? FMath::Max(0.f, Distance->GetFloat()) : 3.f,
        FMath::Clamp(CVarCloudNearFilter.GetValueOnGameThread(), 0.f, 3.f),
        MinCount ? FMath::Max(1.f, MinCount->GetFloat()) : 2.f};
}

int32 BridgeQuality::CloudLayers()
{
    const auto& State = Quality();
    const int32 Selected = State.ActiveDetails.Values[CloudLayersField];
    if (Selected != INDEX_NONE)
    {
        return Selected;
    }
    return PresetProfile(State.ActivePreset.VisualTier).CloudLayers;
}

bool BridgeQuality::CloudShadowsEnabled(int32 Tier)
{
    const int32 Selected = Quality().ActiveDetails.Values[CloudShadowsField];
    const int32 ProfileIndex = (Tier == PresetTier()) ? ActivePresetIndex() : Tier;
    return Selected != INDEX_NONE ? (Selected != 0) : (PresetProfile(ProfileIndex).CloudShadows != 0);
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
    return SoftwareTracing() && !VoxelGiEnabled() &&
        DoesPlatformSupportLumenGI(GMaxRHIShaderPlatform) && DoesProjectSupportDistanceFields();
}

bool BridgeQuality::SoftwareTracing()
{
    return Quality().FieldState.Get(SoftwareLumenField) == 1;
}

void BridgeQuality::SetVoxelDataReady(bool bReady)
{
    FQualityState& State = Quality();
    const bool bOn = bReady && FBridgeVoxelLighting::Supported() && SoftwareTracing() && State.FieldState.Get(HardwareGi) == 1 &&
        VoxelGiRequested(State.ActiveDetails);
    if (bOn == State.bVoxelGi) return;
    State.bVoxelGi = bOn;
    ++State.Revision;
    State.EffectiveStatus.MarkImmediate();
    // The plugin replaces opaque reflections only. Keep UE's separate water SSR pass.
    if (IConsoleVariable* Water = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Water.SingleLayer.Reflection")))
    {
        static const FName Tag(TEXT("MinecraftVoxelWater"));
        if (bOn && Water->GetInt() == 1) Water->Set(3, ECVF_SetByGameOverride, Tag);
        if (!bOn) Water->Unset(ECVF_SetByGameOverride, Tag);
    }
}

bool BridgeQuality::VoxelGiEnabled()
{
    return Quality().bVoxelGi;
}

int32 BridgeQuality::VoxelGiTier()
{
    return DetailOrDefault(Quality().ActiveDetails, GlobalIlluminationQuality, PresetTier());
}

float BridgeQuality::VoxelReflectionRoughness()
{
    const auto& FieldsApplied = Quality().FieldState;
    if (!VoxelGiEnabled() || FieldsApplied.Get(HardwareReflections) != 1) return 0.f;
    const auto& Details = Quality().ActiveDetails;
    if (Details.Values[ReflectionRoughness] == INDEX_NONE && Details.Values[ReflectionQuality] != INDEX_NONE)
    {
        const float Roughness = PresetProfile(Details.Values[ReflectionQuality]).ReflectionRoughness * .01f;
        return TravelLimited() ? FMath::Min(.18f, Roughness) : Roughness;
    }
    return FMath::Clamp(FieldsApplied.Get(ReflectionRoughness) * 0.01f, 0.f, 1.f);
}

bool BridgeQuality::TravelLimited()
{
    return Quality().Travel.Limited;
}

bool BridgeQuality::LumenGiEnabled()
{
    static const IConsoleVariable* Allow = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Lumen.DiffuseIndirect.Allow"));
    return (HardwareLighting() || SoftwareLumen()) && Quality().FieldState.Get(HardwareGi) == 1 &&
        Allow && Allow->GetBool();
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

void BridgeQuality::NotifyCloudReadback()
{
    // The next few GPU timestamps can refer to a PNG or a staging copy.
    // Drain them asynchronously, leaving the current trace caps untouched.
    auto& State = Quality();
    State.CloudBudget.ClearWindow();
    State.CloudFramesToSkip = 5;
}

void BridgeQuality::UpdateTravelLighting(const FVector& Position, uint32 Scene)
{
    static FRHIGPUFrameTimeHistory::FState History;
    FQualityState& State = Quality();
    const double Now = FPlatformTime::Seconds();
    const double Dt = Now - State.LastCameraTime;
    const double Speed = Dt > 0 ? FVector::Distance(Position, State.LastCamera) / Dt : 0;
    const bool WasLimited = State.Travel.Limited;
    const bool WereCloudsLimited = State.Travel.CloudsLimited;
    const double Budget = CVarTravelTarget.GetValueOnGameThread();
    const int32 Tier = State.ActivePreset.VisualTier;
    const bool Active = Budget > 0 && SoftwareTracing() && (VoxelGiEnabled() || LumenGiEnabled() || LumenReflectionsEnabled()) &&
        (Tier == PresetBalanced || Tier == PresetHigh) && Scene == State.LastScene && Dt > 0 && Dt < 0.5;
    if (!Active) State.Travel = {};
    const bool AllowClouds = Active && !State.AdaptiveCloudTier && CVarTravelClouds.GetValueOnGameThread() != 0 &&
        State.FieldState.Get(VolumetricCloud) > 0 && State.ActiveDetails.Values[CloudScale] == INDEX_NONE;
    uint64 Cycles = 0;
    bool Received = false;
    // Consume the same completed frames as the travel policy. No additional
    // timestamp queries or fences, and no double-counting a stale GPU value.
    bool bCloudChanged = false;
    bool bObserve = State.AdaptiveCloudTier && Scene == State.LastScene && Dt > 0 && Dt < 0.5;
    if (!bObserve || Now - State.LastCloudSample > 1.0) State.CloudBudget.ClearWindow();
    if (Scene != State.LastScene || Dt >= .5) State.CloudFramesToSkip = 5;
    for (;;)
    {
        const auto Result = History.PopFrameCycles(Cycles);
        if (Result == FRHIGPUFrameTimeHistory::EResult::Empty) break;
        if (Result == FRHIGPUFrameTimeHistory::EResult::Disjoint)
        {
            State.CloudBudget.ClearWindow();
            bObserve = false;
        }
        const double Ms = FPlatformTime::ToMilliseconds64(Cycles);
        if (State.CloudFramesToSkip > 0)
            --State.CloudFramesToSkip;
        else if (bObserve && Ms > 0 && Ms < 250)
        {
            State.LastCloudSample = Now;
            bCloudChanged = State.CloudBudget.Sample(Ms, State.CloudTargetMs);
            // Any remaining frames in this batch were drawn on the old budget.
            if (bCloudChanged) bObserve = false;
        }
        if (Active && Ms > 0 && Ms < 250)
        {
            State.Travel.Sample(Speed, Ms, Budget, AllowClouds);
            Received = true;
        }
    }
    if (Received) State.LastGpuSample = Now;
    if (Now - State.LastGpuSample > 1.0) State.Travel = {};
    State.LastCamera = Position;
    State.LastCameraTime = Now;
    State.LastScene = Scene;
    if ((bCloudChanged || WasLimited != State.Travel.Limited || WereCloudsLimited != State.Travel.CloudsLimited) && Tier >= 0)
    {
        ApplyFields(State, FieldsFor(State, State.ActivePreset, State.ActiveDetails));
        State.EffectiveStatus.MarkDirty();
    }
}

const BridgeQuality::FCloudVolume& BridgeQuality::RegionalCloudVolume()
{
    return Quality().Volume;
}

void BridgeQuality::SetRegionalCloudVolume(bool bEnabled, float OutsideMetres, FCloudVolume Volume)
{
    FQualityState& State = Quality();
    const int32 Tier = AdaptiveCloudTier(bEnabled, State.ActivePreset, State.ActiveDetails);
    const int32 Near = Tier ? BridgeCloudBudget::Proximity(State.NearCloudBand, OutsideMetres, Volume.Physical) : 0;
    const int32 TargetFps = DetailOrDefault(State.ActiveDetails, DynamicResTargetFpsField, 60);
    const float Target = CVarCloudTarget.GetValueOnGameThread();
    const float TargetMs = Tier ? (Target > 0 ? FMath::Clamp(Target, 4.f, 100.f) : 1000.f / TargetFps) : 0.f;
    const bool bAsync = bEnabled && CanRequestCloudAsync();
    const bool bMapBudget = Tier && CVarCloudMapBudget.GetValueOnGameThread() != 0;
    const bool bRouteChanged = State.bRegionalCloudVolume != bEnabled || Tier != State.AdaptiveCloudTier ||
        State.bCloudAsync != bAsync || State.bCloudMapBudget != bMapBudget || State.Volume.Physical != Volume.Physical ||
        (State.Volume.Cyclone > 0) != (Volume.Cyclone > 0);
    if (bRouteChanged || State.Volume.LocalVolumes != Volume.LocalVolumes || State.Volume.Cyclone != Volume.Cyclone ||
        State.Volume.TraceKm != Volume.TraceKm || State.Volume.HeightKm != Volume.HeightKm ||
        State.Volume.CachedLight != Volume.CachedLight)
        State.EffectiveStatus.MarkDirty();
    State.Volume = Volume;
    if (!bRouteChanged && State.NearCloudBand == Near && State.CloudTargetMs == TargetMs) return;
    if (Tier != State.AdaptiveCloudTier) State.CloudBudget = {};
    else if (bRouteChanged || State.CloudTargetMs != TargetMs) State.CloudBudget.ClearWindow();
    if (bRouteChanged) State.CloudFramesToSkip = 5;
    State.bRegionalCloudVolume = bEnabled;
    State.bCloudAsync = bAsync;
    State.bCloudMapBudget = bMapBudget;
    State.AdaptiveCloudTier = Tier;
    State.CloudTargetMs = TargetMs;
    State.NearCloudBand = Near;
    if (State.ActivePreset.VisualTier < 0) return;
    ApplyFields(State, FieldsFor(State, State.ActivePreset, State.ActiveDetails));
    if (bRouteChanged) State.EffectiveStatus.MarkImmediate();
    else State.EffectiveStatus.MarkDirty();
}

bool BridgeQuality::AutomaticWindowHitLighting()
{
    const FQualityState& State = Quality();
    // A preset or a manual override that already asks for hit lighting must
    // keep it on opaque surfaces and water, independently of nearby windows.
    if (State.ActivePreset.VisualTier < 0 || State.ActiveDetails.Values[ReflectionHitLightingFallback] != INDEX_NONE ||
        State.bHasEmitters || State.bWaterUnderside || PresetProfile(State.ActivePreset.VisualTier).ReflectionHitFallback != 0 ||
        !HardwareReflectionsEnabled() || !TranslucencyReflectionsEnabled())
        return false;
    static const IConsoleVariable* Retry = IConsoleManager::Get().FindConsoleVariable(
        TEXT("r.Lumen.Reflections.HardwareRayTracing.HitLighting"));
    return Retry && (Retry->GetFlags() & ECVF_SetByMask) <= ECVF_SetByGameOverride;
}

void BridgeQuality::SetReflectionHitLighting(bool bHasWindows, bool bHasEmitters, bool bWaterUnderside)
{
    FQualityState& State = Quality();
    if (State.bHasWindows == bHasWindows && State.bHasEmitters == bHasEmitters &&
        State.bWaterUnderside == bWaterUnderside) return;
    State.bHasEmitters = bHasEmitters;
    State.bHasWindows = bHasWindows;
    State.bWaterUnderside = bWaterUnderside;
    if (State.ActivePreset.VisualTier < 0 || State.ActiveDetails.Values[ReflectionHitLightingFallback] != INDEX_NONE) return;
    // Procedural emitters need uncached material hits on opaque surfaces and water too.
    const FDetailValues Chosen = FieldsFor(State, State.ActivePreset, State.ActiveDetails);
    if (State.FieldState.Get(ReflectionHitLightingFallback) == Chosen.Values[ReflectionHitLightingFallback]) return;
    ApplyFields(State, Chosen);
    State.EffectiveStatus.MarkImmediate();
}

void BridgeQuality::SetCaveHitLighting(bool bEnabled)
{
    FQualityState& State = Quality();
    if (State.bCaveHitLighting == bEnabled) return;
    State.bCaveHitLighting = bEnabled;
    ApplyFields(State, FieldsFor(State, State.ActivePreset, State.ActiveDetails));
    State.EffectiveStatus.MarkImmediate();
}

bool BridgeQuality::LumenReflectionsEnabled()
{
    static const IConsoleVariable* Allow = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Lumen.Reflections.Allow"));
    return (HardwareLighting() || SoftwareLumen()) && Quality().FieldState.Get(HardwareReflections) == 1 &&
        Allow && Allow->GetBool();
}

bool BridgeQuality::HardwareReflectionsEnabled()
{
    return LumenReflectionsEnabled() && HardwareLighting() && Enabled(Fields[ReflectionHardwareTracing]);
}

int32 BridgeQuality::HighVisualCsmCascades()
{
    if (Enabled(Fields[VirtualShadows])) return 0;
    const int32 Selected = Quality().FieldState.Get(CsmCascades);
    return Selected == INDEX_NONE ? 0 : Selected;
}

int32 BridgeQuality::HighVisualCsmDistance()
{
    const auto& State = Quality();
    return HighVisualCsmCascades() > 0
        ? DetailOrDefault(State.ActiveDetails, HighVisualCsmDistanceField, PresetProfile(State.ActivePreset.VisualTier).CsmDistance) : 0;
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
    const FPresetProfile& Preset = PresetProfile(State.ActivePreset.VisualTier);
    const int32 ShadowMode = DetailOrDefault(State.ActiveDetails, HighVisualShadowsField, Preset.ShadowBackend);
    return ShadowMode != 2
        ? DetailOrDefault(State.ActiveDetails, HighVisualLocalShadowRangeField, Preset.LocalShadowRange) : 0;
}

int32 BridgeQuality::LightingLodShadowOverride()
{
    const auto& State = Quality();
    const FPresetProfile& Preset = PresetProfile(State.ActivePreset.VisualTier);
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
        PresetProfile(State.ActivePreset.VisualTier).TranslucencyReflections) != 0;
}

int32 BridgeQuality::DirectionalRayShadows()
{
    return Quality().FieldState.Get(DirectionalShadows) == 1;
}

bool BridgeQuality::SunShadowSmooth(int32 Tier)
{
    const int32 Selected = Quality().ActiveDetails.Values[SunShadowSmoothField];
    if (Selected != INDEX_NONE)
    {
        return Selected != 0;
    }
    // Tuned VSM uses stepped sun rotation by default so static terrain shadow pages stay cached without flashing.
    if (Enabled(Fields[VirtualShadows]) && UsesRigidTerrainShadowCache())
    {
        return false;
    }
    const int32 ProfileIndex = (Tier == PresetTier()) ? ActivePresetIndex() : Tier;
    return PresetProfile(ProfileIndex).SunShadowSmooth != 0;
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
    return DetailOrDefault(State.ActiveDetails, DynamicRange, PresetProfile(State.ActivePreset.VisualTier).DynamicRange);
}

int32 BridgeQuality::DynamicRayBudget()
{
    const auto& State = Quality();
    return DetailOrDefault(State.ActiveDetails, DynamicBudget, PresetProfile(State.ActivePreset.VisualTier).DynamicBudget);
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

float BridgeQuality::ColoredLightStrength()
{
    const int32 Selected = Quality().ActiveDetails.Values[ColoredLightStrengthField];
    return Selected == INDEX_NONE ? 1.0f : FMath::Clamp(Selected * 0.01f, 0.0f, 2.5f);
}

float BridgeQuality::FogDensityScale()
{
    const int32 Selected = Quality().ActiveDetails.Values[FogDensityField];
    return Selected == INDEX_NONE ? 1.0f : (Selected * 0.01f);
}

int32 BridgeQuality::WeatherLensFx()
{
    constexpr int32 Lens[] = {0, 0, 1, 1, 2, 1};
    static_assert(UE_ARRAY_COUNT(Lens) == PresetCount);
    const int32 Index = FMath::Clamp(ActivePresetIndex(), 0, PresetCount - 1);
    return DetailOrDefault(Quality().ActiveDetails, WeatherLensFxField, Lens[Index]);
}

bool BridgeQuality::FoliageWindEnabled()
{
    return DetailOrDefault(Quality().ActiveDetails, FoliageWindField, PresetTier() >= 1) != 0;
}

bool BridgeQuality::DynamicSnowEnabled()
{
    return DetailOrDefault(Quality().ActiveDetails, DynamicSnowField, PresetTier() >= 1) != 0;
}

bool BridgeQuality::CloudLightRaysEnabled()
{
    return DetailOrDefault(Quality().ActiveDetails, CloudLightRaysField, PresetTier() >= 3) != 0;
}

bool BridgeQuality::FrameGenerationActive()
{
    return Quality().FrameGeneration.Multiplier > 1;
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
    const int32 ProfileIndex = (Tier == PresetTier()) ? ActivePresetIndex() : Tier;
    return Selected != INDEX_NONE ? (Selected != 0) : (PresetProfile(ProfileIndex).WaterP3 != 0);
}

bool BridgeQuality::WaterWavesEnabled()
{
    const auto& State = Quality();
    return DetailOrDefault(State.ActiveDetails, WaterWavesCvar, PresetProfile(State.ActivePreset.VisualTier).WaterWaves) != 0;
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

bool BridgeQuality::IsPureRasterMode()
{
    return BridgeRaster::IsPureRasterActive();
}

bool BridgeQuality::MegaLights()
{
    static const IConsoleVariable* Project = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MegaLights.EnableForProject"));
    static const IConsoleVariable* Allowed = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MegaLights.Allowed"));
    static const IConsoleVariable* Hardware = IConsoleManager::Get().FindConsoleVariable(Fields[MegaHardware]);
    static const IConsoleVariable* Software = IConsoleManager::Get().FindConsoleVariable(Fields[MegaSoftware]);
    if (!Project || !Project->GetBool() || !Allowed || !Allowed->GetBool() || !ShouldCompileMegaLightsShaders(GMaxRHIShaderPlatform))
        return false;
    const bool bHardware = Hardware && Hardware->GetBool();
    return (HardwareLighting() && bHardware) || (SoftwareTracing() && Software && Software->GetBool() && !bHardware);
}

bool BridgeRaster::IsEnabled()
{
    return CVarRasterEnabled.GetValueOnGameThread() != 0;
}

bool BridgeRaster::IsFloodfillEnabled()
{
    return IsEnabled() && CVarRasterFloodfill.GetValueOnGameThread() != 0;
}

int32 BridgeRaster::FloodfillSize()
{
    return CVarRasterFloodfillSize.GetValueOnGameThread() <= 80 ? 64 : 128;
}

int32 BridgeRaster::FloodfillSteps()
{
    const IConsoleVariable* Var = CVarRasterFloodfillSteps.AsVariable();
    const bool bDefaulted = Var && ((Var->GetFlags() & ECVF_SetByMask) == ECVF_SetByConstructor);
    const int32 Value = (bDefaulted && BridgeQuality::IsRasterHighPreset()) ? 3 : CVarRasterFloodfillSteps.GetValueOnGameThread();
    return FMath::Clamp(Value, 1, 8);
}

float BridgeRaster::FloodfillGain()
{
    return FMath::Clamp(CVarRasterFloodfillGain.GetValueOnGameThread(), 0.0f, 4.0f);
}

bool BridgeRaster::IsVoxelBounceEnabled()
{
    return IsFloodfillEnabled() && CVarRasterVoxelBounce.GetValueOnGameThread() != 0;
}

float BridgeRaster::VoxelBounceStrength()
{
    return FMath::Clamp(CVarRasterVoxelBounceStrength.GetValueOnGameThread(), 0.0f, 3.0f);
}

bool BridgeRaster::IsVolumetricsEnabled()
{
    return IsEnabled() && CVarRasterVolumetrics.GetValueOnGameThread() != 0;
}

int32 BridgeRaster::VolumetricSteps()
{
    const IConsoleVariable* Var = CVarRasterVolumetricSteps.AsVariable();
    const bool bDefaulted = Var && ((Var->GetFlags() & ECVF_SetByMask) == ECVF_SetByConstructor);
    const int32 Value = (bDefaulted && BridgeQuality::IsRasterHighPreset()) ? 12 : CVarRasterVolumetricSteps.GetValueOnGameThread();
    return FMath::Clamp(Value, 6, 16);
}

float BridgeRaster::LpvFogStrength()
{
    return FMath::Clamp(CVarRasterLpvFogStrength.GetValueOnGameThread(), 0.0f, 3.0f);
}

bool BridgeRaster::IsLpvCloudyFogEnabled()
{
    return CVarRasterLpvCloudyFog.GetValueOnGameThread() != 0;
}

bool BridgeRaster::IsSsilvbEnabled()
{
    return IsEnabled() && CVarRasterSsilvb.GetValueOnGameThread() != 0;
}

float BridgeRaster::SsilvbStrength()
{
    return FMath::Clamp(CVarRasterSsilvbStrength.GetValueOnGameThread(), 0.0f, 3.0f);
}

float BridgeRaster::SsilvbAoStrength()
{
    return FMath::Clamp(CVarRasterSsilvbAoStrength.GetValueOnGameThread(), 0.0f, 2.0f);
}

bool BridgeRaster::IsScreenShadowsEnabled()
{
    return IsEnabled() && CVarRasterScreenShadows.GetValueOnGameThread() != 0;
}

bool BridgeRaster::IsDirectionalSkyEnabled()
{
    return IsEnabled() && CVarRasterDirectionalSky.GetValueOnGameThread() != 0;
}

float BridgeRaster::AtmosphereLook()
{
    return FMath::Clamp(CVarRasterAtmosphereLook.GetValueOnGameThread(), 0.0f, 1.0f);
}

float BridgeRaster::ColorStrength()
{
    const float Override = CVarRasterColorStrength.GetValueOnGameThread();
    if (Override >= 0.0f)
    {
        return FMath::Clamp(Override, 0.0f, 2.5f);
    }
    return BridgeQuality::ColoredLightStrength();
}

int32 BridgeRaster::DebugView()
{
#if UE_BUILD_SHIPPING
    return 0;
#else
    return FMath::Clamp(CVarRasterDebugView.GetValueOnGameThread(), 0, 9);
#endif
}

bool BridgeRaster::IsPureRasterActive()
{
    return !BridgeQuality::HardwareLighting() && !BridgeQuality::SoftwareTracing() && BridgeRaster::IsEnabled();
}

bool BridgeRaster::IsEligibleRasterView(const FSceneView& View)
{
    return View.bIsGameView && View.Family != nullptr &&
        !View.bIsSceneCapture && !View.bIsReflectionCapture &&
        !View.bIsPlanarReflection && !View.bIsOfflineRender &&
        !View.Family->EngineShowFlags.PathTracing &&
        !View.Family->EngineShowFlags.VisualizeBuffer &&
        !View.Family->EngineShowFlags.RayTracingDebug &&
        IsFeatureLevelSupported(View.GetShaderPlatform(), ERHIFeatureLevel::SM5);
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
#if !UE_BUILD_SHIPPING
    McImpactSequence::Dimensions(Dims);
    FBridgeGlassTiming::Tick(*ViewTrace, bSceneReady, Scene, ActiveLights);
#endif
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
        const TCHAR* Label = State.ActivePreset.Id >= 0 ? PresetNames[State.ActivePreset.Id] : TEXT("Auto");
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

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FMinecraftBridgeRasterHighPresetTest,
    "MinecraftUEViewer.Quality.RasterHighPresetContract",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FMinecraftBridgeRasterHighPresetTest::RunTest(const FString& Parameters)
{
    TestEqual(TEXT("Parse Performance"), Parse(TEXT("0")), int32(PresetPerformance));
    TestEqual(TEXT("Parse Balanced"), Parse(TEXT("1")), int32(PresetBalanced));
    TestEqual(TEXT("Parse High"), Parse(TEXT("2")), int32(PresetHigh));
    TestEqual(TEXT("Parse Ultra"), Parse(TEXT("3")), int32(PresetUltra));
    TestEqual(TEXT("Legacy numeric 4 stays High"), Parse(TEXT("4")), int32(PresetHigh));
    TestEqual(TEXT("Legacy Baseline stays High"), Parse(TEXT("Baseline")), int32(PresetHigh));
    TestEqual(TEXT("Legacy 2K_HighVisual_40Plus stays High"), Parse(TEXT("2K_HighVisual_40Plus")), int32(PresetHigh));
    TestEqual(TEXT("Parse Cinematic by name"), Parse(TEXT("Cinematic")), int32(PresetCinematic));
    TestEqual(TEXT("Parse RasterHigh by index 5"), Parse(TEXT("5")), int32(PresetRasterHigh));
    TestEqual(TEXT("Parse RasterHigh by name"), Parse(TEXT("RasterHigh")), int32(PresetRasterHigh));
    TestEqual(TEXT("Parse RasterHigh case-insensitive"), Parse(TEXT("rasterhigh")), int32(PresetRasterHigh));
    TestEqual(TEXT("Parse RasterHigh hyphen alias"), Parse(TEXT("raster-high")), int32(PresetRasterHigh));
    TestEqual(TEXT("Parse Auto"), Parse(TEXT("Auto")), int32(Automatic));

    TestEqual(TEXT("RasterHigh maps to High visual tier (not Cinematic)"),
        VisualTierForPreset(PresetRasterHigh), int32(PresetHigh));
    TestEqual(TEXT("Cinematic visual tier stays 4"),
        VisualTierForPreset(PresetCinematic), int32(PresetCinematic));

    const FPresetProfile& Profile = Presets[PresetRasterHigh];
    TestEqual(TEXT("RasterHigh disables HardwareLighting"), Profile.HardwareLighting, 0);
    TestEqual(TEXT("RasterHigh disables HardwareGi"), Profile.HardwareGi, 0);
    TestEqual(TEXT("RasterHigh disables HardwareReflections"), Profile.HardwareReflections, 0);
    TestEqual(TEXT("RasterHigh disables MegaLights"), Profile.MegaLightsAllowed, 0);
    TestEqual(TEXT("RasterHigh uses Tuned VSM backend"), Profile.ShadowBackend, 1);
    TestEqual(TEXT("RasterHigh uses stepped sun for stable VSM caching"), Profile.SunShadowSmooth, 0);
    TestEqual(TEXT("RasterHigh keeps 4096x4 CSM fallback@128b"), Profile.CsmResolution, 4096);
    TestEqual(TEXT("RasterHigh keeps 4 CSM cascades fallback"), Profile.CsmCascades, 4);
    TestEqual(TEXT("RasterHigh keeps 128b CSM distance fallback"), Profile.CsmDistance, 128);
    TestEqual(TEXT("RasterHigh keeps full local shadows out to 2 chunks (32..40b fade)"), Profile.LocalShadowRange, 40);
    TestEqual(TEXT("Performance pure-raster also defaults to Tuned VSM"), Presets[PresetPerformance].ShadowBackend, 1);
    TestEqual(TEXT("RasterHigh enables 3-layer full clouds"), Profile.CloudLayers, 3);
    TestEqual(TEXT("RasterHigh enables volumetric fog"), Profile.VolumetricFog, 1);
    TestEqual(TEXT("RasterHigh enables full P1+P2+P3 water"), Profile.WaterP1 + Profile.WaterP2 + Profile.WaterP3, 3);
    TestEqual(TEXT("RasterHigh uses 85% render scale"), Profile.RenderScale, 85);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FMinecraftBridgeVsmClipmapTest,
    "MinecraftUEViewer.Quality.VsmClipmap",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FMinecraftBridgeVsmClipmapTest::RunTest(const FString& Parameters)
{
    TestEqual(TEXT("Performance guards low-resolution clipmaps"), DirectionalClipmapMinWidth(0.5f, 0.5f), 1920);
    TestEqual(TEXT("Native VSM at neutral bias"), DirectionalClipmapMinWidth(0.0f, 0.0f), 1358);
    TestEqual(TEXT("Finer clipmaps need a smaller floor"), DirectionalClipmapMinWidth(-1.5f, -1.5f), 480);
    TestEqual(TEXT("Use the coarser moving bias"), DirectionalClipmapMinWidth(-1.5f, 0.0f), 1358);
    TestEqual(TEXT("Use the coarser static bias"), DirectionalClipmapMinWidth(0.5f, 0.0f), 1920);
    TestEqual(TEXT("Coarser overrides stay within the tested budget"), DirectionalClipmapMinWidth(1.0f, 1.0f), 1920);
    return true;
}

#endif
