#pragma once

#include "AnvilNbt.h"

namespace MinecraftAnvil
{
// Prepared once per decoded chunk so the exposed band can follow neighboring columns.
struct FClipmapHeights
{
    int16 Opaque[ChunkWidth * ChunkWidth];
    int32 TopY = -1;
};

void FindClipmapHeights(const FDecodedChunk& Chunk, FClipmapHeights& Heights);
void ExtractClipmapSurface(const FDecodedChunk& Chunk, const FClipmapHeights& Heights,
    const FClipmapHeights* West, const FClipmapHeights* East, const FClipmapHeights* North,
    const FClipmapHeights* South, bool bHasSky, FChunkTile& Tile, TArray<FSurfaceVoxel>& Samples);
inline constexpr int32 MaxSamplesPerChunk = ChunkVoxels / (SampleStride * SampleStride * SampleStride);

void ExtractSurface(const FDecodedChunk& Chunk, const FDecodedChunk& West, const FDecodedChunk& East,
    const FDecodedChunk& North, const FDecodedChunk& South, FChunkTile& Tile, TArray<FSurfaceVoxel>& Samples,
    int32 Stride = SampleStride);
}
