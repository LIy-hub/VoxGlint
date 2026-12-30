#pragma once

#include "CoreMinimal.h"
#include "BridgeGlassLighting.h"
#include "BridgeWire.h"

class FBridgeRasterFloodfill;
class FBridgeRasterIndirect;
class FBridgeRasterVolumetrics;
class UWorld;

namespace BridgeRaster
{
    struct FFrameContext;
    struct FSharedRenderState;
}

namespace McTerrain
{
    struct FSectionVoxelOpacity;
}

// Owns the terrain raster passes in their existing GT dispatch order.
// Individual view extensions still own their asynchronous RT/GPU retirement.
// This group never waits for GPU completion or claims that Reset/Shutdown completes it.
class FBridgeRasterGroup final
{
public:
    FBridgeRasterGroup();
    ~FBridgeRasterGroup();

    FBridgeRasterGroup(const FBridgeRasterGroup&) = delete;
    FBridgeRasterGroup& operator=(const FBridgeRasterGroup&) = delete;

    void Initialize(UWorld* World);
    void Shutdown();
    void Reset();
    bool HasAny() const;
    bool HasFloodfill() const;

    void UpdateFrame(const BridgeRaster::FFrameContext& Frame);
    void CommitSection(
        const FIntVector& Section,
        const McTerrain::FSectionVoxelOpacity* Opacity,
        TConstArrayView<BridgeWire::FSectionLight> Lights,
        TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes);
    void UpdateSectionGlass(
        const FIntVector& Section,
        TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes);
    void DropColumn(const FIntPoint& Column);
    void DropSection(const FIntVector& Section);

    // The Viewer still builds the frame and updates terrain lighting parameters
    // at their original phase. Keep these two state values with the raster group.
    bool UpdateMaterialParameterHash(uint32 Hash);
    void ResetMaterialParameterHistory();
    uint32 NextFrameCounter();

private:
    // Declaration order preserves reverse-order fallback destruction, including
    // destruction without EndPlay. SharedState outlives all three GT owners.
    TSharedPtr<BridgeRaster::FSharedRenderState> SharedState;
    TUniquePtr<FBridgeRasterFloodfill> Floodfill;
    TUniquePtr<FBridgeRasterIndirect> Indirect;
    TUniquePtr<FBridgeRasterVolumetrics> Volumetrics;
    uint32 FrameCounter = 0;
    uint32 LastMaterialParameterHash = MAX_uint32;
};
