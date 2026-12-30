#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "BridgeWaterGrid.h"
#include "BridgeFluidTopology.h"
#include "BridgeWaterGridOwner.generated.h"

class UTexture2D;
class UTexture;
class UMaterialInstanceDynamic;
struct FBridgeWaterSunInputs;
struct FBridgeTerrainRegions;
struct FBridgeRippleFrame;

struct FBridgeWaterGridInputs
{
    int32 Height;
    int32 QualityTier;
    bool bFalls;
    bool bHabitat;
    TFunctionRef<void(FIntPoint)> OnEvicted;
};

// Scene-local GT storage, validated chunk admission, texture uploads and
// publication revisions. Only the host's reflected member keeps these assets.
// Independent upload buffers keep their existing render-command lifetime.
USTRUCT()
struct FBridgeWaterGridOwner
{
    GENERATED_BODY()

public:
    void Initialize();
    void Reset(UMaterialInstanceDynamic* WaterMaterial = nullptr, uint32 SceneSerial = 0,
        const FVector& Eye = FVector::ZeroVector);
    void BeginScene(bool bTopology, bool bLinked, int32 FirstSection)
    {
        bSceneFluidTopology = bTopology;
        FluidTopology.bLinked = bTopology && bLinked;
        FluidTopology.FirstSection = FirstSection;
    }
    const BridgeFluid::FTopology& Topology() const { return FluidTopology; }
    bool HasFlowTexture() const { return WaterFlowTexture != nullptr; }
    bool HasTopology() const { return bSceneFluidTopology; }
    bool HasLinkedFlow() const { return FluidTopology.bLinked; }
    BridgeFluid::FSurface LowerSurface(FIntPoint Block) const { return FluidTopology.Get(Block, 1); }
    void CommitSection(FIntVector Section, uint64 Token);
    void RemoveSection(FIntVector Section);
    void BindFlow(UMaterialInstanceDynamic& Material) const;
    float MaterialClock(float Clock) const;
#if !UE_BUILD_SHIPPING
    void TickFlowLab();
#endif
    uint32 TopWaterColumn(FIntPoint Block) const;
    bool HasFlow(FIntPoint Center, int32 Radius, double EyeY) const { return FluidTopology.HasFlow(Center, Radius, EyeY); }
    uint32 RippleColumn(FIntPoint Block, double Y, int32 MinY, bool bConfigured = false) const;
#if !UE_BUILD_SHIPPING
    const BridgeFluid::FTopology& ProbeTopology() const { return FluidTopology; }
#endif
    bool ReceiveChunk(BridgeWire::FReader Reader, int32 Size, uint32 SceneSerial, int32 Height, FIntPoint* Updated = nullptr);
    void DropChunk(FIntPoint Chunk, int32 SectionCount);
    uint32 Column(FIntPoint Block) const;
    void Update(const FVector& CameraPositionMC, int32 CameraFrames, bool bOptimizeNearBridge,
        uint32 SceneSerial, bool bTrace, const FBridgeTerrainRegions& Regions, UMaterialInstanceDynamic* WaterMaterial,
        const FBridgeWaterGridInputs& Inputs);
    bool IsReady() const { return bWaterGridReady; }
    uint64 Revision() const { return WaterGridRevision; }
    // Two-stage binding preserves the caller's original per-field order.
    void ReadSunGeometry(FBridgeWaterSunInputs& Sun, int32 MinY, bool bOptimizeNearBridge) const;
    void BindSunGrid(FBridgeWaterSunInputs& Sun) const;
    void BindRippleGrid(FBridgeRippleFrame& Frame);
    FLinearColor MaterialOrigin(int32 MinY) const;
    void BindMaterial(UMaterialInstanceDynamic& Material) const;
    void BindHandoff(UMaterialInstanceDynamic& Material, UTexture* Mask) const;

private:
#if WITH_DEV_AUTOMATION_TESTS
    friend class FBridgeWaterGridOwnerTest;
#endif
    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> WaterGridTexture;

    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> WaterFieldTexture;

    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> WaterSurfaceTexture;

    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> RippleTopologyTexture;

    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> WaterFlowTexture;

    void RefreshFlowFaces(FIntPoint Origin, bool bFull, const FBridgeTerrainRegions& Regions, int32 Height);
    void ReleaseWaterFlow(UMaterialInstanceDynamic* WaterMaterial);
    static int32 FlowMode();
    bool bFlowRequested = false;
    bool bWaterFlowInput = false, bFallsRequested = false, bHabitatRequested = false;
    BridgeFluid::FTopology FluidTopology;
    bool bSceneFluidTopology = false;
    TMap<FIntPoint, TArray<uint32>> ChunkWaterData;
    TSet<FIntPoint> DirtyWaterChunks;
    FIntPoint WaterGridOrigin = FIntPoint::ZeroValue;
    bool bWaterGridReady = false;
    uint64 WaterGridRevision = 0;
    uint64 WaterShadowGridRevision = 0;
    BridgeWaterGrid::FCache WaterGridCache;
};
