#pragma once

#include "MinecraftVoxelClipmap.h"

namespace MinecraftVoxelClipmap
{
// A Voxy page is at most 32 * 16 blocks wide. Record only actual, surviving
// top faces, after finer pages have taken ownership and hidden faces were culled.
struct FClipmapVoxySurfaceTile
{
    using FPtr = TSharedPtr<const FClipmapVoxySurfaceTile, ESPMode::ThreadSafe>;
    FIntPoint OriginChunk = FIntPoint::ZeroValue;
    uint32 Rows[32]{};
    int32 RowCount = 0;

    bool operator==(const FClipmapVoxySurfaceTile&) const = default;

    // Local half-open bounds use block units for water and Q6 for model faces.
    template <int32 UnitsPerBlock>
    void AddTop(const FIntVector& Min, const FIntVector& Max)
    {
        constexpr int32 Scale = ChunkEdge * UnitsPerBlock;
        checkSlow(Min.X >= 0 && Min.Z >= 0 && Max.X <= 32 * Scale && Max.Z <= 32 * Scale
            && Min.X < Max.X && Min.Z < Max.Z);
        const int32 X0 = Min.X / Scale, X1 = (Max.X - 1) / Scale + 1;
        const int32 Z0 = Min.Z / Scale, Z1 = (Max.Z - 1) / Scale + 1;
        const uint32 Bits = uint32((1ull << X1) - (1ull << X0));
        for (int32 Z = Z0; Z < Z1; ++Z) Rows[Z] |= Bits;
        RowCount = FMath::Max(RowCount, Z1);
    }
};

struct FClipmapVoxyWaterField
{
    using FPtr = TSharedPtr<const FClipmapVoxyWaterField, ESPMode::ThreadSafe>;
    FIntPoint Center = FIntPoint::ZeroValue;
    int32 Radius = 0, InnerChunks = 0;
    TArray<uint8> Pixels;

    static FPtr Build(TConstArrayView<FClipmapVoxySurfaceTile::FPtr> Tiles, FIntPoint InCenter, int32 InRadius);
    FPtr Recenter(FIntPoint NewCenter) const;
};
}
