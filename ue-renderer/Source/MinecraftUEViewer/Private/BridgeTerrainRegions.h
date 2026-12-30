#pragma once

#include "CoreMinimal.h"
#include "McTerrainRegionComponent.h"
#include "Templates/Function.h"
#include "BridgeTerrainRegions.generated.h"

class AActor;
class USceneComponent;
class UMaterialInstanceDynamic;

// Reflected regional component owner. Viewer retains this struct as a
// UPROPERTY, preserving GC reachability of each terrain region.
USTRUCT()
struct FBridgeTerrainRegions
{
    GENERATED_BODY()

public:
    using FUpdates = TMap<FIntPoint, TArray<McTerrain::FSectionUpdate>>;

    struct FCreationInput
    {
        AActor& Owner;
        USceneComponent* Root;
        const TArray<TObjectPtr<UMaterialInstanceDynamic>>& Materials;
        int32 RegionWidth;
        int32 MinY;
        bool bOptimizeNearBridge;
        // Synchronous callback retains quality evaluation at original
        // new-region creation location, after attachment/material set.
        TFunctionRef<void(UMcTerrainRegionComponent&)> ApplyCreationQuality;
    };

    int32 SectionCount() const { return LoadedSections; }
    int32 RegionCount() const { return Regions.Num(); }
    bool IsHiddenForSpace() const { return bHiddenForSpace; }
    // Synchronous only; transfer the same eligible RT snapshots in original map iteration order.
    void VisitCaveGlowSnapshots(TFunctionRef<void(UMcTerrainRegionComponent::FCaveGlowSnapshot&&)> Visit) const;
    const UMcTerrainRegionComponent* FindRegion(const FIntPoint& Key) const;
    bool HasSection(const FIntVector& Section, int32 MinY, int32 RegionWidth) const;

    void InvalidateMaskedShadows(const McTerrain::FShadowAtlasCoverage* ChangedAlpha = nullptr);
    void ApplyQuality(bool bOpaqueRayFoliage, bool bRigidCache, bool bAnimatedFoliage);
    void SetHiddenForSpace(bool bHideNearTerrain);
    void Publish(FUpdates& Commits, const FCreationInput& Input, bool bTrace, uint64 SubmitFrame);
    void Reset();

private:
    UPROPERTY()
    TMap<FIntPoint, TObjectPtr<UMcTerrainRegionComponent>> Regions;
    int32 LoadedSections = 0;
    bool bHiddenForSpace = false;
};
