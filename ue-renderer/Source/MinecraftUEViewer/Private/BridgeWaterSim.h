#pragma once

#include "CoreMinimal.h"
#include "BridgeFluidLease.h"
#include "Engine/Texture.h"
#include "BridgeWaterSim.generated.h"

class FBridgeWaterViewExtension;
class FTextureResource;
class UMaterialInstanceDynamic;
class UWorld;

// Material-visible texture backed by an RHI texture with a writable mip chain.
UCLASS(Transient)
class UBridgeWaterTexture final : public UTexture
{
    GENERATED_BODY()

public:
    void Init(int32 InSize, int32 InSlices, EPixelFormat InFormat, int32 InMips = 0, int32 InHeight = 0);
    virtual FTextureResource* CreateResource() override;
    virtual ETextureClass GetTextureClass() const override;
    virtual EMaterialValueType GetMaterialType() const override;
    virtual float GetSurfaceWidth() const override { return float(Size); }
    virtual float GetSurfaceHeight() const override { return float(Height); }
    virtual float GetSurfaceDepth() const override { return 0.0f; }
    virtual uint32 GetSurfaceArraySize() const override { return Slices; }

private:
    int32 Size = 0;
    int32 Height = 0;
    int32 Slices = 0;
    int32 Mips = 0;
    EPixelFormat Format = PF_Unknown;
};

// X/Z in Minecraft coordinates. Fixed units let both quality tiers scroll on exact texels.
struct FBridgeRippleDomain
{
    static constexpr int32 UnitsPerBlock = 32;
    static constexpr int32 TileSize = 8;

    FIntPoint Origin = FIntPoint::ZeroValue; // texels
    int32 Size = 0;
    int32 TexelUnits = 4;

    static FBridgeRippleDomain Around(const FVector& EyeMC, int32 Tier);
    float GetTexelMeters() const { return float(TexelUnits) / UnitsPerBlock; }
    float GetWidthMeters() const { return Size * GetTexelMeters(); }
    FVector2d GetOriginMeters() const { return FVector2d(Origin.X, Origin.Y) * GetTexelMeters(); }
};

// Shape is radius (m), vertical velocity impulse (m/s), foam coverage, and surface Y minus MinY.
// Heading encodes the footprint without expanding the GPU record. A unit
// vector is a hull direction, a 0.5 m half-span is a fall, zero is a point.
// All positions are relative to the ripple domain.
struct FBridgeRippleImpulse
{
    FVector2f Position;
    FVector2f Heading;
    FVector4f Shape;
};

struct FBridgeRippleFrame
{
    FBridgeRippleDomain Domain;
    FIntPoint GridOrigin = FIntPoint::ZeroValue;
    FTextureResource* Grid = nullptr;
    FTextureResource* Field = nullptr;
    // Optional 256x512 RGBA32F. Each 256-row page holds (Cell low16, Cell high16,
    // compatible group, two bits per edge in -X,+X,-Z,+Z order). Consumed on GT.
    UTexture* Topology = nullptr;
    UTexture* Flow = nullptr;
    int32 Transport = 0;
    uint16 TransportGroup = 0;
    bool bTracer = false;
    int32 Layers = 1;
    bool bResetHistory = false;
    uint32 LeaseScene = 0;
    bool bHasConsumer = false, bContinuous = false;
    BridgeFluid::Lease::FPlan LeasePlan;
    TArray<FBridgeRippleImpulse> Impulses;
    FVector4f PlungePhase = FVector4f::Zero();
    float DeltaSeconds = 0.0f;
    bool bActive = false;
};

struct FBridgeWaterDemand
{
    bool bNearFFT = false;
    bool bFarFFT = false;
    bool bCaustics = false;
};

class FBridgeWaterSim
{
public:
    explicit FBridgeWaterSim(UWorld* World);
    void Bind(UMaterialInstanceDynamic& Material) const;
    UTexture* GetCausticTexture() const { return bCausticsActive ? Caustics.Get() : nullptr; }
    // PF_FloatRGBA, one Size x Size page per layer, stacked vertically: slope XY, foam, height (m).
    UTexture* GetRippleTexture() const { return RippleSurface.Get(); }
    const BridgeFluid::Lease::FPlan* GetLeasePlan() const
    {
        return bLeaseMode ? &LeasePolicy.Current() : nullptr;
    }
    UTexture* GetDerivativesTexture() const { return Derivatives.Get(); }
    UTexture* GetSlopeMomentsTexture() const { return SlopeMoments.Get(); }
    bool IsReady() const { return bStarted && Derivatives.IsValid() && SlopeMoments.IsValid(); }
    void Update(UMaterialInstanceDynamic* Material, float EnvClock, float DeltaSeconds,
        const FVector2f& WindVector, float WindStrength,
        float Rain, const FVector3f& SunDirection, float SunPower, FBridgeWaterDemand Demand);
    void UpdateRipples(UMaterialInstanceDynamic& Material, FBridgeRippleFrame&& Frame);
    void Reset();

private:
    void EnsureFFT(bool bNeedCaustics);
    void ReleaseRippleLease();
    BridgeFluid::Lease::FPolicy LeasePolicy;
    TWeakObjectPtr<UMaterialInstanceDynamic> LeaseMaterial;
    bool bLeaseMode = false;
    TStrongObjectPtr<UBridgeWaterTexture> Displacement;
    TStrongObjectPtr<UBridgeWaterTexture> Derivatives;
    TStrongObjectPtr<UBridgeWaterTexture> SlopeMoments;
    TStrongObjectPtr<UBridgeWaterTexture> Caustics;
    TStrongObjectPtr<UBridgeWaterTexture> RippleSurface, FoamAge;
    TSharedPtr<FBridgeWaterViewExtension, ESPMode::ThreadSafe> Extension;
    double SimulationTime = 0.0;
    float LastEnvClock = 0.0f;
    bool bStarted = false;
    bool bCausticsActive = false;
    bool bNearReady = false;
};
