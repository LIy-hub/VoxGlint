#pragma once

#include "MinecraftVoxelClipmap.h"
#include "Async/Future.h"
#include "Math/Float16.h"
#include "UObject/StrongObjectPtr.h"

class UMaterialInstanceDynamic;
class UTexture2D;

namespace MinecraftVoxelClipmap
{
// Retained by resident pages, never written to the mesh cache. Mutable only
// until the last piece is appended and the page is published.
struct FClipmapSunTile
{
    using FPtr = TSharedPtr<FClipmapSunTile, ESPMode::ThreadSafe>;
    static FPtr FromMesh(const FTileMesh& Mesh);
    static void AppendNative(FPtr& Tile, const FPackedTileMesh& Mesh, int32 WidthBlocks);

    FClipmapSunTile(FIntPoint InOrigin, int32 WidthBlocks);
    void AddTop(FIntPoint Min, FIntPoint Max, float Y);
    int64 GetAllocatedSize() const { return sizeof(*this) + Tops.GetAllocatedSize(); }
    FIntPoint Origin;
    int32 Step;
    int32 Edge;
    TArray<int16> Tops; // Quarter blocks. MIN_int16 is unknown.
};

struct FClipmapSunRaster
{
    static constexpr int32 Side = 512, Pitch = 2 * Side;
    static constexpr float Unknown = -65504.0f;
    TArray<FFloat16> Pixels;
    FIntPoint Center;
    int32 FarStep;
    int32 Known[2]{};
    int32 NumTiles = 0;
    int64 ResidentBytes = 0;

    void Build(TConstArrayView<FClipmapSunTile::FPtr> Tiles, FIntPoint InCenter, int32 InFarStep);
};

class FClipmapSunOcclusion
{
public:
    using FTiles = TArray<FClipmapSunTile::FPtr>;
    void Invalidate() { bDirty = true; }
    void Reset();
    void Tick(FIntPoint CenterChunk, int32 Radius, TConstArrayView<UMaterialInstanceDynamic*> Materials,
        TFunctionRef<void(FTiles&)> Gather);

private:
    TFuture<TUniquePtr<FClipmapSunRaster>> Pending;
    TStrongObjectPtr<UTexture2D> Texture;
    FIntPoint Center = FIntPoint::ZeroValue;
    TArray<TWeakObjectPtr<UMaterialInstanceDynamic>, TInlineAllocator<8>> Bound;
    int32 FarStep = 0, BoundMode = -1;
    double NextBuildAt = 0.0;
    bool bDirty = true, bReportedFailure = false;
};
}
