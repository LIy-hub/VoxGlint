#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Math/IntRect.h"
#include "Math/UnrealMathUtility.h"

namespace BridgeAtlasSampling
{
    inline uint16 EncodeAtlasUV(float Value, float Center)
    {
        // Round the endpoints towards the interior of this quad. Nearest UNORM16
        // can move a UV across a sprite boundary by 1/8 texel on a 16K atlas.
        const float Scaled = FMath::Clamp(Value, 0.0f, 1.0f) * 65535.0f;
        // A float32 endpoint near 1 can round to an exact integer code even
        // when the decoded value equals the neighbour's first texel.
        if (Value < Center) return uint16(FMath::Min(65535, FMath::FloorToInt(Scaled) + 1));
        if (Value > Center) return uint16(FMath::Max(0, FMath::CeilToInt(Scaled) - 1));
        return uint16(FMath::RoundToInt(Scaled));
    }

    // The four channels are uploaded verbatim as PF_A16B16G16R16 (UNORM).
    struct FSpriteBox { uint16 X0, Y0, X1, Y1; };
    static_assert(sizeof(FSpriteBox) == 8);
    constexpr int32 MaxLookupEdge = 2048;

    // Rectangles were validated by DecodeAtlasSpriteBounds on the game thread.
    inline FIntPoint BuildLookup(FIntPoint Size, TConstArrayView<FIntRect> AtlasSpriteBounds,
        TArray<FSpriteBox>& Cells, bool& bCoarsened)
    {
        // Use the largest exact power-of-two grid along each axis. Vanilla 16px tiles
        // need only one RGBA16 entry per 256 texels. Bound memory even for a single
        // odd-sized sprite in a 16K resource pack. Cells straddling multiple sprites
        // are deliberately left empty: only the original point texel is safe there.
        uint32 MaskX = uint32(Size.X), MaskY = uint32(Size.Y);
        for (const FIntRect& R : AtlasSpriteBounds)
        {
            MaskX |= uint32(R.Min.X | R.Max.X);
            MaskY |= uint32(R.Min.Y | R.Max.Y);
        }
        const int32 ExactX = Size.X >> FMath::CountTrailingZeros(MaskX);
        const int32 ExactY = Size.Y >> FMath::CountTrailingZeros(MaskY);
        const int32 Columns = FMath::Min(ExactX, MaxLookupEdge);
        const int32 Rows = FMath::Min(ExactY, MaxLookupEdge);
        Cells.Reset();
        Cells.SetNumZeroed(Columns * Rows);
        for (const FIntRect& R : AtlasSpriteBounds)
        {
            const FSpriteBox Box{uint16(R.Min.X), uint16(R.Min.Y), uint16(R.Max.X), uint16(R.Max.Y)};
            const int32 Left = FMath::DivideAndRoundUp(R.Min.X * Columns, Size.X);
            const int32 Top = FMath::DivideAndRoundUp(R.Min.Y * Rows, Size.Y);
            const int32 Right = R.Max.X * Columns / Size.X;
            const int32 Bottom = R.Max.Y * Rows / Size.Y;
            for (int32 Y = Top; Y < Bottom; ++Y)
            {
                for (int32 X = Left; X < Right; ++X)
                {
                    Cells[Y * Columns + X] = Box;
                }
            }
        }
        bCoarsened = ExactX > Columns || ExactY > Rows;
        return {Columns, Rows};
    }
}
