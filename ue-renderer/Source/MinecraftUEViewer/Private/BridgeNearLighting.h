#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "BridgeLightingLod.h"
#include "BridgeNearLighting.generated.h"

class AActor;
class ULocalLightComponent;
class UTexture2D;
class UTextureLightProfile;
class UCameraComponent;
class UDirectionalLightComponent;
class USkyAtmosphereComponent;
class FBridgeLavaLighting;
class FBridgeGlassLighting;
struct FBridgeWaterSunInputs;

// Scene-local near-light selection, fades and pooled components. Actor owns the
// reflected struct; pooled component and profile references remain GC tracked.
USTRUCT()
struct FBridgeNearLighting
{
    GENERATED_BODY()

public:
    void CreateBlockLightProfiles(AActor& ResourceOwner);
    void ResetSectionRects();
    void RebuildSectionLightRects(const FIntVector& Section, TConstArrayView<BridgeWire::FSectionLight> Lights);
    void RequestReselection() { NextPointLightUpdate = 0.0; }

    struct FSelectionInput
    {
        AActor& ResourceOwner;
        FVector CameraPositionMC;
        FVector CameraForwardMC;
        uint32 SceneSerial;
        int32 CameraFrames;
        bool bTrace;
        TOptional<BridgeWire::EDimension> Dimension;
        TFunctionRef<const UCameraComponent*()> ReadCameraComponent;
        const TMap<FIntVector, TArray<BridgeWire::FSectionLight>>& SectionLights;
        TFunctionRef<UTexture2D*()> ReadAlbedo;
        TFunctionRef<UTexture2D*()> ReadPbr;
        const FBridgeLavaLighting* LavaLighting;
        FBridgeLightingLod* LightingLod;
        FBridgeGlassLighting& GlassLighting;
    };
    void Select(const FSelectionInput& Input);
    void TickFades(float DeltaSeconds, const FVector& CameraPositionMC,
        const FBridgeLightingLod* LightingLod, FBridgeGlassLighting& GlassLighting);
    void ResetActive(FBridgeGlassLighting& GlassLighting);

    bool HasNearbyFixture() const { return bNearbyFixture; }
    int32 ActiveCount() const { return ActivePointLights.Num(); }
    int32 PoolCount() const { return PointLightPool.Num(); }
    int32 ShadowBlendCount() const { return ActiveShadowBlends; }
    int32 MergedLavaCount() const { return ActiveMergedLavaLightCount; }
    bool HasAdmittedLightNear(const FVector& Eye, double RadiusSq) const;
    void VisitCoverage(FBridgeLightingLod::FNearVisitor Visit) const;
    void GatherWaterLights(FBridgeWaterSunInputs& Sun) const;
    void UpdateGlassLighting(FBridgeGlassLighting& Glass, AActor& Owner,
        const FVector& Eye, UDirectionalLightComponent& Sun, const USkyAtmosphereComponent* Atmosphere,
        bool bHardwareLighting) const;
    void TraceBreakdown(const FVector& CamPos, const FVector& CamFwd,
        int32 LodClusters, bool bMegaLights) const;

private:
#if WITH_DEV_AUTOMATION_TESTS
    friend class FBridgeNearLightStateTest;
#endif
    bool bNearbyFixture = false;
    UPROPERTY()
    TArray<TObjectPtr<ULocalLightComponent>> PointLightPool;

    UPROPERTY(Transient)
    TObjectPtr<UTextureLightProfile> SmallEmitterIesProfile;

    void RecyclePointLight(int32 Slot, FBridgeGlassLighting& GlassLighting);

    struct FMergedLightRect
    {
        FIntVector Anchor;
        FVector Center;
        FVector WidthAxis;
        int32 SourceIndex;
        int32 Count;
        uint8 GeometricFace;
        float Width;
        float Height;
    };

    struct FSectionLightRects
    {
        TArray<FMergedLightRect> Rects;
        TArray<int16> Membership;
    };

    void BuildRects(const FIntVector& Section, TConstArrayView<BridgeWire::FSectionLight> Lights, FSectionLightRects* LavaGroups = nullptr);
    TMap<FIntVector, FSectionLightRects> SectionLightRects;
    int32 SectionLightRectMode = 1;
    int32 ActiveMergedLavaLightCount = 0;
    struct FActiveBlockLight
    {
        FIntVector Block = FIntVector::ZeroValue;
        FVector CenterMC = FVector::ZeroVector;
        int32 Slot = INDEX_NONE;
        int32 AlternateSlot = INDEX_NONE;
        float Admission = 0.0f;
        float BaseIntensity = 0.0f;
        float TargetIntensity = 0.0f;
        float ShadowMix = 0.0f;
        uint8 MergedWidthX = 0;
        uint8 MergedWidthZ = 0;
        bool bSelected = false;
        bool bFadeSelected = true;
        bool bFadePending = false;
        bool bShadowEligible = false;
        bool bKeepShadowBlend = false;
        bool bHandoffPriority = false;
        int32 MergedSourceCount = 1;
    };

    TMap<FIntVector, FActiveBlockLight> ActivePointLights;
    int32 ActiveShadowBlends = 0;
    int32 PointLightFadeStart = 0;
    FVector LastLightFadePosition = FVector::ZeroVector;
    FVector LastPointLightForwardMC = FVector::ZeroVector;
    float LastLightFadeNearDistance = 0.0f;
    TArray<int32> FreePointLights;
    TArray<int32> FreeProfiledLights;
    TArray<int32> FreeFaceLights;
    double NextPointLightUpdate = 0.0;
    double LastPointLightUpdate = 0.0;
    uint64 PointLightRevision = 0;

};
