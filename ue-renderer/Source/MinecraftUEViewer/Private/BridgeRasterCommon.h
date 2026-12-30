#pragma once

#include "CoreMinimal.h"
#include "RenderGraphFwd.h"
#include "RendererInterface.h"

class FSceneView;
class UTexture2D;

namespace BridgeRaster
{
    // Shared immutable per-frame snapshot pushed from GameThread to RenderThread.
    // All directions are unit vectors in UE world space (cm, Z-Up, left-handed).
    // CameraPositionMC is in Minecraft world block coordinates (Y-Up, 1 unit = 1 block).
    struct FFrameContext
    {
        bool bRasterModeActive = false;
        int32 Dimension = 0; // 0=Overworld, 1=Nether, 2=End, 3=Other

        FVector CameraPositionMC = FVector::ZeroVector;
        FVector3f SunDirectionUE = FVector3f(0.0f, 0.0f, 1.0f);
        FVector3f MoonDirectionUE = FVector3f(0.0f, 0.0f, -1.0f);
        FVector3f KeyLightDirectionUE = FVector3f(0.0f, 0.0f, 1.0f);
        FVector3f KeyLightColor = FVector3f(1.0f, 0.96f, 0.90f);
        float KeyLightStrength = 0.0f; // Directional illuminance in lux for both sun and moon.
        float KeyVisibility = 1.0f;    // Unquantized twilight fade, independent of the shadow grid.

        float Daylight = 0.0f;
        float Overcast = 0.0f;
        float Wetness = 0.0f;
        float CaveOutdoor = 1.0f; // 1 = outdoor sky exposure, 0 = deep cave
        float ShadowDistanceBlocks = 64.0f;
        float BlockLightScale = 1.0f;
        float FogDensityScale = 1.0f;
        float Clock = 0.0f;
        float AmbientBoost = 1.0f;

        FVector3f SkyZenithColor = FVector3f(0.18f, 0.36f, 0.72f);
        FVector3f SkyHorizonColor = FVector3f(0.55f, 0.72f, 0.92f);
        FVector3f SkyGroundColor = FVector3f(0.16f, 0.14f, 0.12f);
        FVector3f NetherFogColor = FVector3f(0.32f, 0.09f, 0.06f);
        FVector3f EndAmbientColor = FVector3f(0.05f, 0.04f, 0.11f);

        float InWaterWeight = 0.0f;
        float InLavaWeight = 0.0f;
        bool bHasWaterP2 = false;
        UTexture2D* BlockAtlasTexture = nullptr;
        uint32 SceneRevision = 0;
        uint32 FrameCounter = 0;

        // Per-frame CVar snapshot (captured on GameThread for lock-free RT consumption).
        bool bFloodfillEnabled = true;
        int32 FloodfillSize = 128; // Power of two: 64 or 128
        int32 FloodfillSteps = 2;
        float FloodfillGain = 1.0f;
        bool bVoxelBounceEnabled = true;
        float VoxelBounceStrength = 1.0f;

        bool bVolumetricsEnabled = true;
        int32 VolumetricSteps = 10;
        float LpvFogStrength = 1.0f;
        bool bLpvCloudyFog = true;

        bool bSsilvbEnabled = true;
        float SsilvbStrength = 1.0f;
        float SsilvbAoStrength = 1.0f;

        bool bScreenShadowsEnabled = true;
        bool bDirectionalSkyEnabled = true;
        // Direct emitters must not re-inject unshadowed energy through the diffuse grid.
        TSet<FIntVector> DirectEmitters;
        bool bAllowSunGlassFilter = true; // Disabled only when experimental mcue.Glass.Lighting replaces the sun
        float AtmosphereLook = 0.0f; // 0 = neutral physical baseline, 1 = vibrant stylized raster look
        float ColorStrength = 1.0f;  // 0..2.5 colored light & stained-glass chromatic strength (1.0 = default)
        int32 DebugView = 0;
    };

    // RenderThread-only per-frame shared RDG handles published by FBridgeRasterFloodfill (Priority 12)
    // and FBridgeRasterIndirect (Priority 10) for downstream raster passes in the SAME FRDGBuilder frame.
    struct FSharedRenderState
    {
        // Active graph pointer for the current frame; downstream passes validate GraphPtr == &Graph
        // before binding any FRDGTextureRef.
        const FRDGBuilder* GraphPtr = nullptr;

        // Published by FBridgeRasterFloodfill in PreRenderViewFamily_RenderThread.
        FRDGTextureRef FloodfillRDG = nullptr;
        FRDGTextureRef BounceRDG = nullptr;
        FRDGTextureRef OcclusionRDG = nullptr;
        FRDGTextureRef TransmissionRDG = nullptr;
        FIntVector WindowMinBlocks = FIntVector::ZeroValue;
        FIntVector RingWrap = FIntVector::ZeroValue;
        int32 VolumeSize = 128;
        float FloodfillGain = 1.0f;
        float FadeStartBlocks = 48.0f;
        float FadeEndBlocks = 60.0f;
        bool bFloodfillValid = false;
        bool bBounceValid = false;

        // Published by FBridgeRasterIndirect in PostRenderBasePassDeferred_RenderThread.
        // Keyed per view so multiple views in a family never collide.
        TMap<const FSceneView*, FRDGTextureRef> OpaqueDepthByView;

        void BeginFrame(const FRDGBuilder& Graph)
        {
            if (GraphPtr != &Graph)
            {
                GraphPtr = &Graph;
                FloodfillRDG = nullptr;
                BounceRDG = nullptr;
                OcclusionRDG = nullptr;
                TransmissionRDG = nullptr;
                bFloodfillValid = false;
                bBounceValid = false;
                OpaqueDepthByView.Reset();
            }
        }

        void ResetAll()
        {
            GraphPtr = nullptr;
            FloodfillRDG = nullptr;
            BounceRDG = nullptr;
            OcclusionRDG = nullptr;
            TransmissionRDG = nullptr;
            bFloodfillValid = false;
            bBounceValid = false;
            OpaqueDepthByView.Reset();
        }
    };

    // GameThread CVar accessors (implemented in BridgeQuality.cpp and exported to .effective).
    bool IsEnabled();
    bool IsFloodfillEnabled();
    int32 FloodfillSize();
    int32 FloodfillSteps();
    float FloodfillGain();
    bool IsVoxelBounceEnabled();
    float VoxelBounceStrength();
    bool IsVolumetricsEnabled();
    int32 VolumetricSteps();
    float LpvFogStrength();
    bool IsLpvCloudyFogEnabled();
    bool IsSsilvbEnabled();
    float SsilvbStrength();
    float SsilvbAoStrength();
    bool IsScreenShadowsEnabled();
    bool IsDirectionalSkyEnabled();
    float AtmosphereLook();
    float ColorStrength();
    int32 DebugView();

    // True when current quality state runs pure rasterization (!HWRT && !SoftwareLumen) and mcue.Raster.Enabled != 0.
    bool IsPureRasterActive();

    // Convenience helper to fill CVar fields of FFrameContext on GameThread.
    inline void PopulateSettings(FFrameContext& Context)
    {
        Context.bFloodfillEnabled = IsFloodfillEnabled();
        Context.FloodfillSize = FloodfillSize();
        Context.FloodfillSteps = FloodfillSteps();
        Context.FloodfillGain = FloodfillGain();
        Context.bVoxelBounceEnabled = IsVoxelBounceEnabled();
        Context.VoxelBounceStrength = VoxelBounceStrength();
        Context.bVolumetricsEnabled = IsVolumetricsEnabled();
        Context.VolumetricSteps = VolumetricSteps();
        Context.LpvFogStrength = LpvFogStrength();
        Context.bLpvCloudyFog = IsLpvCloudyFogEnabled();
        Context.bSsilvbEnabled = IsSsilvbEnabled();
        Context.SsilvbStrength = SsilvbStrength();
        Context.SsilvbAoStrength = SsilvbAoStrength();
        Context.bScreenShadowsEnabled = IsScreenShadowsEnabled();
        Context.bDirectionalSkyEnabled = IsDirectionalSkyEnabled();
        Context.AtmosphereLook = AtmosphereLook();
        Context.ColorStrength = ColorStrength();
        Context.DebugView = DebugView();
    }

    // Standard view eligibility guard shared across all raster SVE passes.
    bool IsEligibleRasterView(const FSceneView& View);
}
