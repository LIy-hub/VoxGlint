#pragma once

#include "CoreMinimal.h"
#include "BridgeWaterBoundaryTint.h"

namespace BridgeWire { struct FEnvironmentState; }
namespace McTerrain { struct FSectionData; }
class FBridgeUnderwaterView;
class FBridgeWaterSun;
struct FBridgeWaterSunInputs;
class UTexture2D;
class UWorld;

struct FBridgeScreenEffects
{
    FVector4f Strengths = FVector4f::Zero(); // NightVision, Blindness, Darkness, BossFog
    float FogRangeBlocks = 128.0f;
    bool bPowderSnow = false;
    bool bUnderwater = false;
    bool bCustomFluidFog = false;
    FVector3f CustomFluidColor = FVector3f::ZeroVector;

    float VignetteDarkness = 0.0f;
    float WorldBorderWarning = 0.0f;
    float PortalIntensity = 0.0f;
    float NauseaIntensity = 0.0f;
    float ScreenEffectScale = 1.0f;
    float SpinningPhaseRad = 0.0f;
    float MenuBlurRadius = 0.0f;
    float HurtFlash = 0.0f;
    float FireOpacity = 0.0f;
    FVector4f FireUV = FVector4f::Zero();
    FVector4f SuffocateUV = FVector4f::Zero();
    uint32 PostFilterId = 0;
    float EffectClock = 0.0f;
    UTexture2D* BlockAtlasTexture = nullptr;
};

class FBridgeWaterOptics
{
public:
    explicit FBridgeWaterOptics(UWorld* World);
    ~FBridgeWaterOptics();

    static bool IsEnabled();
    static bool IsInterfaceEnabled();
    bool UseSceneCaustics() const { return bSceneCaustics; }
    void UpdateLighting(const FBridgeWaterSunInputs& Input);
    void SetGameplayViewEffects(FVector4f Strengths, bool bPowderSnow, bool bUnderwater, float FogRangeBlocks, float DeltaSeconds);
    void SetScreenEffects(const FBridgeScreenEffects& Effects, float DeltaSeconds);
    void RequestCameraCut();

    void CommitSection(const FIntVector& Section, int32 RegionWidth, int32 MinY, const McTerrain::FSectionData& Data);
    void RemoveSection(const FIntVector& Section);
    void Reset();
    void ResetCamera();
    void UpdateCamera(const FVector& EyeCm, bool bMinecraftWet, uint32 Column, int32 MinY,
        float DeltaSeconds, const FVector3f& Ambient, const FVector3f& OpenLight, float Clock, int32 Tier,
        const BridgeWire::FEnvironmentState* Fluid = nullptr);

    bool HasWaterGeometry() const { return !Sections.IsEmpty(); }
    bool IsEyeWet() const { return bEyeWet; }
    FVector3f GetAmbientRadiance(bool bUnderwater) const { return bUnderwater ? AmbientRadiance : OpenRadiance; }
    float GetExposureWeight() const { return ExposureWeight; }
    FBridgeWaterBoundaryTint& GetBoundaryTint() { return BoundaryTint; }

private:
    struct FWaterQuad
    {
        FVector3f Vertices[4];
        FBox3f Bounds{ForceInit};
        FColor Tint;
        uint8 Role = 0;
    };

    TMap<FIntVector, TArray<FWaterQuad>> Sections;
    FBridgeWaterBoundaryTint BoundaryTint;
    TSharedPtr<FBridgeUnderwaterView, ESPMode::ThreadSafe> Extension;
    TUniquePtr<FBridgeWaterSun> Sun;
    FVector LastEye = FVector::ZeroVector;
    FVector3f AmbientRadiance = FVector3f::ZeroVector;
    FVector3f OpenRadiance = FVector3f::ZeroVector;
    FVector3f Tint = FVector3f(0.0497f, 0.183f, 0.955f);
    float ExposureWeight = 0.0f;
    float FilmSeconds = 0.0f;
    float NightVisionBlend = 0.0f;
    bool bHasCamera = false;
    bool bEyeWet = false;
    bool bFilmArmed = false;
    bool bSceneCaustics = false;
};
