#pragma once

#include "MinecraftVoxelClipmap.h"
#include "Templates/Atomic.h"

namespace MinecraftVoxelClipmap
{
inline constexpr int32 TileCells = TileEdge * TileEdge * TileEdge;
inline constexpr uint8 SolidCell = 1, WaterCell = 2, OpaqueCell = 4;

inline int32 CellIndex(const FIntVector& P)
{
    return (P.Y * TileEdge + P.Z) * TileEdge + P.X;
}

struct FCellMaterial
{
    uint32 Word;
    uint16 Index;
    uint8 Sky;
};

struct FQuad
{
    uint32 Material;
    uint8 Plane, MinU, MinV, MaxU, MaxV; // Half-cell coordinates.
    uint8 Face, Sky, Ao;
    bool bSkirt;
};

struct FWorkingTile
{
    FTileKey Key;
    FIntVector Origin;
    TArray<FCellMaterial> Cells;
    TArray<uint8> Occupancy;
    TArray<FQuad> Quads;

    uint8 GetOccupancy(const FIntVector& Local) const
    {
        return Occupancy.IsEmpty() ? 0 : Occupancy[CellIndex(Local)];
    }
};

struct FTileStack
{
    int32 FirstTile;
    int32 Height;
};

struct FBand
{
    FIntRect Bounds; // Horizontal bounds in blocks.
    int32 Width = 0;
    TArray<int32> FirstTiles;
};

struct FLayout
{
    FIntRect RequestedBounds;
    FBand Bands[MaxLevelCount];
    TArray<FTileStack> Stacks;
    TArray<FWorkingTile> Tiles;

    int32 NumBands = LevelCount;
    bool bUseSaveWaterSurfaces = false;
    bool bTileLimitReached = false;
    bool Schedule(FIntPoint CenterChunk, bool bFullResolutionJoin, const FBuildSettings& Settings, bool bOverworldSave);
    const FWorkingTile* FindTile(const FIntVector& World) const;
    uint8 Sample(const FIntVector& World) const;
};

struct FBuildCancellation
{
    const TAtomic<bool>& Shutdown;
    TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Request;

    bool IsCancelled() const { return Shutdown.Load() || (Request && Request->Load()); }
};

FBuildResult Build(FIntPoint CenterChunk, IVoxelSource& Source, const FBuildCancellation& Cancellation, FBuildSettings Settings);
bool BuildMeshes(FLayout& Layout, FBuildResult& Result, const FBuildCancellation& Cancellation);
}
