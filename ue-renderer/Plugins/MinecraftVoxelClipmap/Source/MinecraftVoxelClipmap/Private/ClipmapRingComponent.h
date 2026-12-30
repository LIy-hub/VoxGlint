#pragma once

#include "ClipmapArena.h"
#include "ClipmapHeightMorph.h"
#include "Components/PrimitiveComponent.h"
#include "ClipmapRingComponent.generated.h"

namespace MinecraftVoxelClipmap
{
struct FClipmapRingBrick
{
    FBox WorldBounds;
    uint32 FirstQuad;
    uint32 NumQuads;
    EChannel Channel;
    uint8 QuadStride = 1;
    uint16 FaceEnds[6] = {}; // Exclusive DH solid offsets in EFace order. Zero means ungrouped.

    template<typename Emit>
    void VisitRanges(const FVector* Eye, Emit&& Add) const
    {
        if (!Eye || !FaceEnds[5])
        {
            Add(0u, NumQuads);
            return;
        }
        // Minecraft (x,y,z) maps to UE (z,-x,y). Reject only faces behind the entire
        // brick plane, with a centimetre margin for the view-relative vertex transform.
        const auto& Lo = WorldBounds.Min;
        const auto& Hi = WorldBounds.Max;
        const bool Hidden[] = {
            Eye->Y > Hi.Y + 1, Eye->Y < Lo.Y - 1, Eye->Z < Lo.Z - 1,
            Eye->Z > Hi.Z + 1, Eye->X < Lo.X - 1, Eye->X > Hi.X + 1
        };
        uint32 Start = 0, End = 0;
        for (int32 Face = 0; Face < 6; ++Face)
        {
            const uint32 Begin = Face ? FaceEnds[Face - 1] : 0;
            if (Hidden[Face] || FaceEnds[Face] == Begin) continue;
            // Splitting a visible run pads the previous block to 64. A smaller interior
            // gap cannot pay for that block. Leading and trailing gaps are always free.
            if (!End || Begin - End >= ClipmapVisibleQuadsPerBlock)
            {
                if (End) Add(Start, End);
                Start = Begin;
            }
            End = FaceEnds[Face];
        }
        if (End) Add(Start, End);
    }
};

struct FClipmapRingTile
{
    FTileKey Key;
    FBox WorldBounds;
    FClipmapArenaAllocation Allocation;
    int32 FirstBrick;
    int32 NumBricks;
    int32 HzbCluster = INDEX_NONE;
    FClipmapHeightMask::FPtr HeightMask;
    FClipmapHeightMorph Morph;
};

struct FClipmapRingGeometry
{
    TArray<FClipmapRingTile> Tiles;
    TArray<FClipmapRingBrick> Bricks;
    FBox WorldBounds{ForceInit};
    TArray<FBoxSphereBounds> HzbClusters;
    TArray<int32> ClusterTileStarts, ClusterTiles;
    bool bStreamingGroup = false;
};

struct FClipmapRingRoute
{
    int32 Terrain = INDEX_NONE;
    int32 Water = INDEX_NONE;
    bool bFullyMasked = false;
    int32 VoxyMasked = INDEX_NONE;
    int32 VoxyTranslucent = INDEX_NONE;
    bool operator==(const FClipmapRingRoute&) const = default;
};

struct FClipmapRingViewStats
{
    uint64 Frame = 0;
    uint32 Bricks = 0;
    uint32 Quads = 0;
    uint32 HzbCulledTiles = 0;
    uint32 Batches = 0;
    uint32 WaterBatches = 0;
};

struct FClipmapRingViewCounters
{
    TAtomic<uint64> Frame{0};
    TAtomic<uint64> Counts{0}; // Bricks high, quads low.
    TAtomic<uint32> HzbCulledTiles{0};
    TAtomic<uint32> Batches{0};
    TAtomic<uint32> WaterBatches{0};
};

struct FClipmapStreamDrawPart
{
    FClipmapRingGeometry Geometry;
    TArray<FClipmapRingRoute> Routes;
#if !UE_BUILD_SHIPPING
    // Only a submitted parent/child replacement carries these first-frame
    // tags. They never participate in visibility or material selection.
    uint64 HandoffSequence = 0, HandoffFrame = 0;
    TArray<int8> Changes;
#endif
};

FIntPoint GetClipmapRingProxyLifetimeCounts();

class FClipmapRingSceneProxy;
struct FClipmapRingStreamSlots;

struct FStreamSlotReceipt
{
    TAtomic<uint64> Sequence{0};
    TAtomic<uint32> RenderFrame{0};
};

void PublishClipmapStreamReceipt(TSharedRef<FStreamSlotReceipt, ESPMode::ThreadSafe> Receipt, uint64 Sequence);
}

UCLASS(Transient)
class UClipmapRingComponent final : public UPrimitiveComponent
{
    GENERATED_BODY()

public:
    UClipmapRingComponent();

    void Initialize(const MinecraftVoxelClipmap::FClipmapArena::FPtr& InArena, FIntVector Origin,
        MinecraftVoxelClipmap::FClipmapRingGeometry&& InGeometry, const TArray<UMaterialInterface*>& InMaterials,
        TArray<MinecraftVoxelClipmap::FClipmapRingRoute>&& InRoutes, bool bLod0Shadows, bool bDeferSubmission = false);
    void SetRoutes(TArray<MinecraftVoxelClipmap::FClipmapRingRoute>&& InRoutes);
    void SetStreamPart(FIntPoint SpatialCell, MinecraftVoxelClipmap::FClipmapStreamDrawPart&& Part);
    void SetStreamParts(TArray<TPair<FIntPoint, MinecraftVoxelClipmap::FClipmapStreamDrawPart>>&& Parts);
    void PublishStreamBootstrap(TArray<TPair<FIntPoint, MinecraftVoxelClipmap::FClipmapStreamDrawPart>>&& Parts,
        FIntPoint DrawableSlot, TSharedRef<MinecraftVoxelClipmap::FStreamSlotReceipt, ESPMode::ThreadSafe> Receipt,
        UClipmapRingComponent* Previous);
    void CancelStreamBootstrap(UClipmapRingComponent* Previous);
    void SetStreamRoutes(FIntPoint SpatialCell, TArray<MinecraftVoxelClipmap::FClipmapRingRoute>&& InRoutes);
    bool IsStreamingRing() const { return Geometry && Geometry->bStreamingGroup; }
    const MinecraftVoxelClipmap::FClipmapRingGeometry& GetRingGeometry() const { return *Geometry; }
    const TArray<MinecraftVoxelClipmap::FClipmapRingRoute>& GetRoutes() const { return Routes; }
    int32 FindMaterial(UMaterialInterface& Material) const { return Materials.IndexOfByKey(&Material); }
    UMaterialInterface* GetMaterialByRoute(int32 Index) const { return Materials.IsValidIndex(Index) ? Materials[Index].Get() : nullptr; }
    MinecraftVoxelClipmap::FClipmapRingViewStats GetViewStats() const;

    FPrimitiveSceneProxy* CreateSceneProxy() override;
    FBoxSphereBounds CalcBounds(const FTransform& LocalToWorld) const override;
    void GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials = false) const override;
    void OnComponentDestroyed(bool bDestroyingHierarchy) override;

private:
    friend class MinecraftVoxelClipmap::FClipmapRingSceneProxy;

    UPROPERTY(Transient)
    TArray<TObjectPtr<UMaterialInterface>> Materials;

    MinecraftVoxelClipmap::FClipmapArena::FPtr Arena;
    TSharedPtr<const MinecraftVoxelClipmap::FClipmapRingGeometry, ESPMode::ThreadSafe> Geometry;
    TSharedPtr<MinecraftVoxelClipmap::FClipmapRingViewCounters, ESPMode::ThreadSafe> ViewCounters;
    TSharedPtr<MinecraftVoxelClipmap::FClipmapRingStreamSlots, ESPMode::ThreadSafe> StreamSlots;
    TArray<MinecraftVoxelClipmap::FClipmapRingRoute> Routes;
    FIntVector BrickOrigin = FIntVector::ZeroValue;
    FBox LocalBounds{ForceInit};
};
