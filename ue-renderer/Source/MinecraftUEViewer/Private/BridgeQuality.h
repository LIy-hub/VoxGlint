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
    int32 StartupFrameGenerationBackend();
    void Tick();
    bool IsTraceRequested();
    void TraceFrame(bool bSceneReady, uint32 Scene, const FTransform& Camera, int32 ActiveLights);
    uint32 Revision();
    int32 HudFpsLimit();
    float CloudSamples();
    int32 CloudLayers();
    bool CloudShadowsEnabled(int32 Tier);
    int32 PresetTier();
    bool HardwareLighting();
    bool SoftwareLumen();
    bool HardwareRayTracingAvailable();
    bool LumenGiEnabled();
    bool HardwareGiEnabled();
    bool CaveHitLightingActive();
    void SetCaveHitLighting(bool bEnabled);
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
    float FogDensityScale();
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
    bool MegaLights();
}
