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
    bool bVegetation;
    uint16 PackedMaterialId = 0xFFFF;
    uint16 PackedTint = 0;
    uint8 BlockLight = 0;
};

struct FQuad
{
    uint32 Material;
    uint8 Plane, MinU, MinV, MaxU, MaxV; // Half-cell coordinates.
    uint8 Face, Sky, Ao;
    bool bSkirt;
    bool bVegetation;
    uint16 PackedMaterialId = 0xFFFF;
    uint16 PackedTint = 0;
    uint8 BlockLight = 0; // Peak and tangent slopes, packed by PackClipmapFaceLight.
    uint8 WaterTopDrop = 0; // 0: unchanged. N: lower the top by (N - 1) blocks and 1/8.
    uint8 WaterBottomRise = 0; // 0: unchanged. N: raise the bottom by N blocks minus 1/8.
    bool bWaterReceiver = false;
};

struct FWorkingTileLight
{
    TArray<uint8> Nibbles;
    TArray<uint32> Faces;
};

struct FWorkingTile
{
    FTileKey Key;
    FIntVector Origin;
    int32 StackIndex = INDEX_NONE;
    TArray<FCellMaterial> Cells;
    TArray<uint8> Occupancy; // Occupancy flags in bits 0..2, saved neighbor skylight in bits 3..6.
    TArray<uint8> WaterTopDrops; // Allocated only when a water top falls below its coarse grid plane.
    TArray<FQuad> Quads;
    TUniquePtr<FWorkingTileLight> Lighting;
    FCellMaterial UniformMaterial{};
    uint32 UniformBlockLight = 0;
    uint8 UniformOccupancy = 0;
    uint8 UniformSky = 0;
    uint8 UniformWaterTopDrop = 0;
    bool bAllOpaque = false;
    bool bUsesAdjacentSky = false;

    uint8 GetOccupancy(const FIntVector& Local) const
    {
        return Occupancy.IsEmpty() ? UniformOccupancy : Occupancy[CellIndex(Local)] & 7;
    }

    uint8 GetSky(const FIntVector& Local) const
    {
        return Occupancy.IsEmpty() ? UniformSky : Occupancy[CellIndex(Local)] >> 3;
    }

    uint8 GetWaterTopDrop(const FIntVector& Local) const
    {
        return WaterTopDrops.IsEmpty() ? UniformWaterTopDrop : WaterTopDrops[CellIndex(Local)];
    }
    void SetWaterTopDrop(int32 Index, uint8 Drop)
    {
        if (!Drop) return;
        if (WaterTopDrops.IsEmpty()) WaterTopDrops.SetNumZeroed(TileCells);
        WaterTopDrops[Index] = Drop;
    }

    void SetBlockLight(int32 Index, uint32 Packed);
    uint8 GetBlockLight(const FIntVector& Local) const
    {
        if (!Lighting || Lighting->Nibbles.IsEmpty()) return UniformBlockLight & 15;
        const int32 At = CellIndex(Local);
        return (Lighting->Nibbles[At / 2] >> ((At & 1) * 4)) & 15;
    }
    uint8 GetRetainedBlockLight(const FIntVector& Local, int32 Face) const
    {
        const uint32 Packed = Lighting && !Lighting->Faces.IsEmpty() ? Lighting->Faces[CellIndex(Local)] : UniformBlockLight;
        return (Packed >> (4 + 4 * Face)) & 15;
    }
    int64 GetOccupancyBytes() const
    {
        return Occupancy.GetAllocatedSize() + WaterTopDrops.GetAllocatedSize() + (Lighting ? sizeof(FWorkingTileLight)
            + Lighting->Nibbles.GetAllocatedSize() + Lighting->Faces.GetAllocatedSize() : 0);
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
    int32 MinY = MinBlockY, Height = MaxBlockY - MinBlockY;
    bool bUseSaveWaterSurfaces = false;
    bool bHasSky = false;
    bool bBuildSaveDistance = false;
    bool bTileLimitReached = false;
    TFunction<const FWorkingTile*(const FIntVector&)> FindStreamTile;
    bool Schedule(FIntPoint CenterChunk, bool bFullResolutionJoin, const FBuildSettings& Settings, bool bOverworldSave);
    const FWorkingTile* FindTile(const FIntVector& World) const;
    uint8 Sample(const FIntVector& World) const;
    uint8 SampleSky(const FIntVector& World) const;
    uint8 SampleBlockLight(const FIntVector& World) const;
    int64 GetCandidateBytes() const;
};

struct FBuildCancellation
{
    const TAtomic<bool>& Shutdown;
    TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Request;

    bool IsCancelled() const { return Shutdown.Load() || (Request && Request->Load()); }
};

struct FBuildMemoryTracker
{
    FBuildResult& Result;
    FStagingMemoryUsage Bytes;
    TAtomic<int64>* LiveBytes = nullptr;

    bool Record();
};

struct FMaskVoxel
{
    uint32 Material;
    uint8 Sky;
    uint8 Ao;
    bool bAgainstWater = false;
    bool bVegetation = false;
    uint16 PackedMaterialId = 0xFFFF;
    uint16 PackedTint = 0;
    uint8 BlockLight = 0;
    uint8 RawBlockLight = 0;
    uint8 WaterTopDrop = 0;
    uint8 WaterBottomRise = 0;
    bool bWaterReceiver = false;

    bool SameSurface(const FMaskVoxel& Other) const
    {
        return Sky == Other.Sky && Ao == Other.Ao && Material == Other.Material
            && bAgainstWater == Other.bAgainstWater && bVegetation == Other.bVegetation
            && PackedMaterialId == Other.PackedMaterialId && PackedTint == Other.PackedTint
            && WaterTopDrop == Other.WaterTopDrop && WaterBottomRise == Other.WaterBottomRise
            && bWaterReceiver == Other.bWaterReceiver;
    }

    bool operator==(const FMaskVoxel& Other) const
    {
        return SameSurface(Other) && BlockLight == Other.BlockLight;
    }
};

struct FMeshScratch
{
    static constexpr int32 WaterReceiverBrick = 9;
    static constexpr int32 BrickSlots = WaterReceiverBrick + 1;
    TArray<FCellMaterial> Shading;
    TArray<FMaskVoxel> Mask;
    TArray<FPackedClipmapQuad> BrickQuads[2][BrickSlots]; // Full grid, eight half-grid bricks, then the fine solid water receivers.
    TArray<uint8> BrickLight[BrickSlots]; // Only solid sub-bricks receive block light.

    void Load(const FWorkingTile& Tile);
    int64 GetAllocatedSize() const;
};

int32 GetClipmapBandRadii(const FBuildSettings& Settings, bool bLiveJoin, bool bOverworld,
    TArray<int32, TInlineAllocator<MaxLevelCount>>& OutRadii);
int32 MakeSaveEdgeDistance(TArray<uint8>& Distance, int32 Width, int64& ScratchPeak);

void DecodePyramidBrick(const FPyramidBrick& Brick, FWorkingTile& Tile, const FIntRect& Crop, bool bShade,
    bool bPacked, FBuildStats& Stats);

FBuildResult Build(FIntPoint CenterChunk, IVoxelSource& Source, const FBuildCancellation& Cancellation,
    FBuildSettings Settings, TConstArrayView<FIntPoint> SavedColumns = {}, bool bPatchCommittedLayout = false);
bool MeshTile(const FLayout& Layout, FWorkingTile& Tile, FMeshScratch& Scratch, FBuildMemoryTracker& Memory);
bool BuildMeshes(FLayout& Layout, FBuildMemoryTracker& Memory, const FBuildCancellation& Cancellation);
}
