#pragma once

#include "MinecraftVoxelClipmap.h"

namespace MinecraftVoxelClipmap
{
// Four bits per full-grid solid quad. Half-grid sub-bricks (outer seams
// and canopy contours) stay stationary. Pin contacts and half-voxel gaps
// inside the sweep of an otherwise movable top corner.
struct FClipmapHeightMask
{
    using FPtr = TSharedPtr<const FClipmapHeightMask, ESPMode::ThreadSafe>;
    TArray<uint32> Words;
    int32 MovingCorners = 0;
    static FPtr Build(const FTileMesh& Mesh);
};

struct FClipmapHeightMorph
{
    static constexpr uint64 Frames = 10;
    static constexpr float MaxLift = 0.75f; // Keep at least a quarter voxel of a one-step wall.
    uint64 Start = 0;
    float From = 0, To = 0;

    float Lift(uint64 Frame) const
    {
        const float T = Frame <= Start ? 0.0f : FMath::Min(1.0f, float(Frame - Start) / float(Frames));
        return FMath::Lerp(From, To, T * T * (3.0f - 2.0f * T));
    }

    void Begin(uint64 Frame, bool bToParent, bool bNewTile = false)
    {
        From = bNewTile ? MaxLift : Lift(Frame);
        To = bToParent ? MaxLift : 0;
        Start = Frame;
    }
};

inline FTileKey ClipmapParentTile(const FTileKey& Key)
{
    const auto Half = [](int32 V) { return V / 2 - (V % 2 < 0); };
    return {FIntVector(Half(Key.Coordinate.X), Key.Coordinate.Y / 2, Half(Key.Coordinate.Z)), uint8(Key.Lod + 1)};
}
}
