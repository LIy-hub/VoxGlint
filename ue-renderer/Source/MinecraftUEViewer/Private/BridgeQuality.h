#pragma once

#include "CoreMinimal.h"

namespace BridgeQuality
{
    struct FSceneStatus
    {
        int32 Dimension = -1;
        uint32 EndFlashBursts = 0;
        bool bClipmapSettingsReceived = false;
        int32 ClipmapVisibleTiles = 0;
        int32 ClipmapParsedChunks = 0;
        int32 ClipmapCachedChunks = 0;
        int64 ClipmapResidentBytes = 0;

        bool operator==(const FSceneStatus&) const = default;
    };

    void SetSceneStatus(const FSceneStatus& Status);
    void SetTerrainAtlasStatus(const TCHAR* Filter, int32 Anisotropy, int32 Mips, int32 BoundSprites);
    int32 StartupFrameGenerationBackend();
    void Tick();
    void SyncEndFrame();
    int32 ActiveFrameSync();
    bool IsRhiOverlapConfigured();
    void UpdateTravelLighting(const FVector& Position, uint32 Scene);
    bool IsTraceRequested();
    void TraceFrame(bool bSceneReady, uint32 Scene, const FTransform& Camera, int32 ActiveLights);
    uint32 Revision();
    float CloudSamples();
    struct FCloudSampling
    {
        float ViewSteps;
        float DistanceToMaxKm;
        float NearFilter;
        float MinSteps;
    };
    FCloudSampling CloudSampling();
    struct FCloudRendering
    {
        bool bCachedLighting;
        bool bShortNearTrace;
    };
    FCloudRendering CloudRendering(int32 LightMode, bool bPhysical);
    int32 ActiveCloudBudgetLevel();
    int32 ActiveNearCloudBand();
    struct FCloudVolume
    {
        bool Physical = false;
        float BottomKm = 0;
        float HeightKm = 0;
        float TraceKm = 0;
        int32 LocalVolumes = 0;
        int32 Cyclone = 0;
        bool CachedLight = false;
    };
    void SetRegionalCloudVolume(bool bEnabled, float OutsideMetres, FCloudVolume Volume);
    const FCloudVolume& RegionalCloudVolume();
    void NotifyCloudReadback();
    int32 CloudLayers();
    bool CloudShadowsEnabled(int32 Tier);
    int32 PresetTier();
    int32 ActivePresetIndex();
    bool AutomaticLightsEnabled();
    bool IsRasterHighPreset();
    bool HardwareLighting();
    bool SoftwareLumen();
    bool SoftwareTracing();
    void SetVoxelDataReady(bool bReady);
    bool VoxelGiEnabled();
    int32 VoxelGiTier();
    float VoxelReflectionRoughness();
    bool TravelLimited();
    bool HardwareRayTracingAvailable();
    bool LumenGiEnabled();
    bool HardwareGiEnabled();
    bool CaveHitLightingActive();
    void SetCaveHitLighting(bool bEnabled);
    void SetReflectionHitLighting(bool bHasWindows, bool bHasEmitters, bool bWaterUnderside);
    bool AutomaticWindowHitLighting();
    bool LumenReflectionsEnabled();
    bool HardwareReflectionsEnabled();
    bool TranslucencyReflectionsEnabled();
    int32 HighVisualCsmCascades();
    int32 HighVisualCsmDistance();
    bool OpaqueTerrainRayFoliage();
    bool UsesRigidTerrainShadowCache();
    int32 HighVisualLocalShadowRange();
    int32 LightingLodShadowOverride();
    int32 DirectionalRayShadows();
    bool SunShadowSmooth(int32 Tier);
    int32 TerrainRegionEdge();
    int32 TerrainRayRangeOnRenderThread();
    int32 DynamicRayRange();
    int32 DynamicRayBudget();
    int32 ExposureMode();
    int32 ExposureBiasSetting();
    float ExposureBias();
    int32 LocalExposureStrength();
    float CaveBrightnessScale();
    float BlockLightScale();
    float ColoredLightStrength();
    float FogDensityScale();
    int32 WeatherLensFx();
    bool FoliageWindEnabled();
    bool DynamicSnowEnabled();
    bool CloudLightRaysEnabled();
    bool FrameGenerationActive();
    int32 RainWetnessMode();
    bool PuddleDepressionsEnabled();
    float PrecipDensityScale();
    float BloomScale();
    float ColorSaturation();
    float ColorContrast();
    float ColorTemp();
    float VignetteIntensity();
    float MotionBlurAmount();
    FVector2f WaterOpticalScale();
    bool WaterP3Enabled(int32 Tier);
    bool WaterWavesEnabled();
    bool ShowUeFps();
    int32 DebugOverlayOverride();
    uint32 DebugOverlayRevision();
    int32 PhotoTriggerCounter();
    int32 WindowResizeRequestValue();
    FIntPoint WindowPresetSize(int32 Preset);
    bool IsPureRasterMode();
    bool MegaLights();
}
