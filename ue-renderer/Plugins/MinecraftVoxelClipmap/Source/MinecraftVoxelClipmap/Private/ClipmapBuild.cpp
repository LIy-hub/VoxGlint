#include "ClipmapBuild.h"

#include "ClipmapPackedData.h"
#include "PyramidLayoutCache.h"
#include "VoxelPyramidStore.h"
#include "Algo/AllOf.h"
#include "HAL/PlatformTime.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace MinecraftVoxelClipmap
{
namespace
{
constexpr int32 WorldHeight = MaxBlockY - MinBlockY;
constexpr int32 RingRadii[MaxLevelCount] = {8, 16, 32, 64, RadiusChunks, 256, MaxRadiusChunks};
constexpr int32 JoinRingRadii[MaxLevelCount] = {16, 24, 40, 64, RadiusChunks, 256, MaxRadiusChunks};
constexpr int32 SaveEdgeFadeChunks = 8;

int32 FloorDiv(int32 Value, int32 Divisor)
{
    return Value / Divisor - (Value % Divisor < 0 ? 1 : 0);
}

uint32 ToLinearUnits(float Value)
{
    return FMath::IsFinite(Value) ? FMath::RoundToInt(FMath::Clamp(Value, 0.0f, 1.0f) * 65535.0f) : 0;
}

struct FChannelSum
{
    uint64 Red = 0, Green = 0, Blue = 0, Roughness = 0;
    uint32 Count = 0;
    int32 TopY = 0;
    uint8 Sky = 0;
    uint8 BlockLight = 0;
    bool bOpaque = false;
    bool bEmissive = false;
    bool bVegetation = false;

    void Add(const FSourceVoxel& Voxel)
    {
        Red += ToLinearUnits(Voxel.LinearRGBA.R);
        Green += ToLinearUnits(Voxel.LinearRGBA.G);
        Blue += ToLinearUnits(Voxel.LinearRGBA.B);
        Roughness += ToLinearUnits(Voxel.Roughness);
        TopY = Count == 0 ? Voxel.Position.Y : FMath::Max(TopY, Voxel.Position.Y);
        ++Count;
        Sky = FMath::Max(Sky, FMath::Min<uint8>(Voxel.SkyLight, 15));
        BlockLight = FMath::Max(BlockLight, FMath::Min<uint8>(Voxel.BlockLight, 15));
        bOpaque |= Voxel.bOpaque;
        bEmissive |= Voxel.Emissive > 0.0f;
        bVegetation |= Voxel.bVegetation;
    }

    uint32 Pack(bool bWater) const
    {
        const uint64 Denominator = 65535ull * Count;
        const auto Average = [Denominator](uint64 Sum, uint32 MaxValue) -> uint32
        {
            return (uint64(Sum) * MaxValue + Denominator / 2) / Denominator;
        };
        return Average(Red, 255) | (Average(Green, 255) << 8) | (Average(Blue, 255) << 16)
            | (Average(Roughness, 31) << 24) | (bWater ? MaterialWater : 0)
            | (!bWater && bOpaque ? MaterialOpaque : 0) | (bEmissive ? MaterialEmissive : 0);
    }
};

struct FCellSum
{
    FChannelSum Solid;
    FChannelSum Water;
    int32 Index;
};

struct FReadScratch
{
    TArray<FCellSum> Sums;
    TArray<int32> Slots; // One-based index into Sums, zero for a cell that received no sample.
    FPyramidBrick Brick;

    int64 GetAllocatedSize() const
    {
        return int64(Sums.GetAllocatedSize()) + Slots.GetAllocatedSize() + Brick.Cells.GetAllocatedSize()
            + Brick.WideWaterTopDrops.GetAllocatedSize();
    }
};

void WriteCell(FWorkingTile& Tile, int32 Index, const FChannelSum& Channel, bool bWater, bool bPacked)
{
    Tile.Cells.Add({Channel.Pack(bWater), uint16(Index), Channel.Sky, bPacked && Channel.bVegetation, 0xFFFF, 0,
        Channel.BlockLight});
    Tile.Occupancy[Index] = bWater ? WaterCell : SolidCell | (Channel.bOpaque ? OpaqueCell : 0);
}

int32 BuildSaveEdgeDistance(TArray<uint8>& Distance, int32 Width, FBuildMemoryTracker& Memory)
{
    if (!Distance.Contains(0))
    {
        Distance.Empty();
        return 0;
    }
    constexpr uint8 Outside = MAX_uint8;
    TArray<int32> Missing;
    const auto MarkOutside = [&](int32 Index)
    {
        if (Distance[Index] == 0)
        {
            Distance[Index] = Outside;
            Missing.Add(Index);
        }
    };
    for (int32 I = 0; I < Width; ++I)
    {
        MarkOutside(I);
        MarkOutside((Width - 1) * Width + I);
        MarkOutside(I * Width);
        MarkOutside(I * Width + Width - 1);
    }
    if (Missing.IsEmpty())
    {
        Distance.Empty();
        return 0;
    }
    // An isolated unreadable chunk is a hole in the snapshot, not its outer boundary.
    for (int32 Cursor = 0; Cursor < Missing.Num(); ++Cursor)
    {
        const int32 Index = Missing[Cursor];
        const int32 Column = Index % Width, Row = Index / Width;
        if (Column > 0) { MarkOutside(Index - 1); }
        if (Column + 1 < Width) { MarkOutside(Index + 1); }
        if (Row > 0) { MarkOutside(Index - Width); }
        if (Row + 1 < Width) { MarkOutside(Index + Width); }
    }
    Memory.Bytes.CoverageBytes += Missing.GetAllocatedSize();
    const bool bWithinBudget = Memory.Record();
    Memory.Bytes.CoverageBytes -= Missing.GetAllocatedSize();
    if (!bWithinBudget) return 0;

    for (uint8& Pixel : Distance)
    {
        Pixel = Pixel == Outside ? 0 : SaveEdgeFadeChunks;
    }
    // Two passes find the nearest missing chunk in eight directions. The requested
    // layout boundary has its own fade, so pixels outside this grid need no extra seed.
    for (int32 Direction : {1, -1})
    {
        const int32 Start = Direction > 0 ? 0 : Width - 1;
        const int32 End = Direction > 0 ? Width : -1;
        for (int32 Row = Start; Row != End; Row += Direction)
        {
            const int32 PreviousRow = Row - Direction;
            for (int32 Column = Start; Column != End; Column += Direction)
            {
                uint8& Pixel = Distance[Row * Width + Column];
                if (Pixel == 0) { continue; }
                if (Column != Start)
                {
                    Pixel = FMath::Min<int32>(Pixel, Distance[Row * Width + Column - Direction] + 1);
                }
                if (Row != Start)
                {
                    for (int32 Adjacent = FMath::Max(0, Column - 1); Adjacent <= FMath::Min(Width - 1, Column + 1); ++Adjacent)
                    {
                        Pixel = FMath::Min<int32>(Pixel, Distance[PreviousRow * Width + Adjacent] + 1);
                    }
                }
            }
        }
    }
    int32 Interior = Width / 2;
    for (int32 Index = 0; Index < Distance.Num(); ++Index)
    {
        uint8& Pixel = Distance[Index];
        if (Pixel < SaveEdgeFadeChunks)
        {
            const int32 X = Index % Width - Width / 2, Z = Index / Width - Width / 2;
            Interior = FMath::Min(Interior, FMath::Max(FMath::Abs(X), FMath::Abs(Z)) - 1);
        }
        Pixel = (Pixel * 255 + SaveEdgeFadeChunks / 2) / SaveEdgeFadeChunks;
    }
    return FMath::Max(0, Interior);
}

void MarkCovered(FBuildResult& Result, const FIntRect& Requested, FIntPoint Chunk)
{
    const int32 Width = Requested.Width() / ChunkEdge;
    const FIntPoint Local = Chunk - Requested.Min / ChunkEdge;
    if (uint32(Local.X) < uint32(Width) && uint32(Local.Y) < uint32(Width))
    {
        if (Result.SaveEdgeDistance.IsEmpty()) Result.SaveEdgeDistance.SetNumZeroed(Width * Width);
        Result.SaveEdgeDistance[Local.Y * Width + Local.X] = SaveEdgeFadeChunks;
    }
}

bool ReadPyramidStack(IPyramidVoxelSource& Source, const FTileStack& Stack, FLayout& Layout,
    FReadScratch& Scratch, FBuildResult& Result, bool bShade)
{
    const FWorkingTile& Bottom = Layout.Tiles[Stack.FirstTile];
    const int32 Span = TileEdge * Bottom.Key.GetVoxelSize();
    const FIntRect& Requested = Layout.RequestedBounds;
    const FIntRect Footprint(FIntPoint(Bottom.Origin.X, Bottom.Origin.Z), FIntPoint(Bottom.Origin.X + Span, Bottom.Origin.Z + Span));
    const FIntRect Crop(FIntPoint(FMath::Max(Footprint.Min.X, Requested.Min.X), FMath::Max(Footprint.Min.Y, Requested.Min.Y)),
        FIntPoint(FMath::Min(Footprint.Max.X, Requested.Max.X), FMath::Min(Footprint.Max.Y, Requested.Max.Y)));
    Source.VisitColumns(FIntRect(Crop.Min / ChunkEdge, Crop.Max / ChunkEdge), [&](FIntPoint Chunk)
    {
        if (Layout.bBuildSaveDistance && !Result.bLocalRefresh && !Source.HasKnownEmptyColumn(Chunk))
            MarkCovered(Result, Requested, Chunk);
    });
    FPyramidBrick& Brick = Scratch.Brick;
    for (int32 Layer = 0; Layer < Stack.Height; ++Layer)
    {
        FWorkingTile& Tile = Layout.Tiles[Stack.FirstTile + Layer];
        if (!Source.ReadBrick(Tile.Key, Brick, Result.Error)) return false;
        DecodePyramidBrick(Brick, Tile, Crop, bShade, Result.Settings.Backend == EClipmapBackend::PackedArena, Result.Stats);
    }
    return true;
}

void DecodeBrick(const FPyramidBrick& Brick, FWorkingTile& Tile, const FIntRect& Crop, bool bShade,
    bool bPacked, FBuildStats& Stats)
{
    Tile.bUsesAdjacentSky = true;
    if (Brick.Cells.IsEmpty() && Brick.Uniform == FPyramidCell{}) return;
    const int32 Step = Tile.Key.GetVoxelSize();
    const FIntPoint Min(Tile.Origin.X, Tile.Origin.Z);
    const FIntRect Footprint(Min, Min + FIntPoint(TileEdge * Step));
    const bool bFullWidth = Crop == Footprint;
    Tile.bAllOpaque = bFullWidth && Brick.bAllOpaque;
        const auto Occupancy = [](uint32 Material) -> uint8
        {
            if (!Material) return 0;
            return Material & PyramidWater ? WaterCell : SolidCell | ((Material & PyramidOpaque) ? OpaqueCell : 0);
        };
        const auto Shading = [bPacked](uint32 Material, int32 Index) -> FCellMaterial
        {
            const uint32 Id = Material & 4095u;
            const bool bCanonical = bPacked && !(Material & PyramidWater) && IsCanonicalVisualMaterialId(Id);
            const bool bVeg = bCanonical
                ? (((GetPackedClipmapMaterial(Id).Properties >> 16u) & PackedVegetation) != 0)
                : (bPacked && (Material & (PackedVegetation << 9)));
            return {DecodePyramidMaterial(Material), uint16(Index), uint8((Material >> 24) & 15), bVeg,
                bCanonical ? uint16(Id) : uint16(0xFFFF),
                bCanonical ? uint16((Material >> 12) & 4095u) : uint16(0)};
        };
        if (bFullWidth && Brick.Cells.IsEmpty())
        {
            const uint32 Material = SelectPyramidMaterial(Brick.Uniform);
            Tile.UniformMaterial = Shading(Material, 0);
            Tile.UniformOccupancy = Occupancy(Material);
            if (Material & PyramidWater) Tile.UniformWaterTopDrop = GetPyramidWaterTopDrop(Brick.Uniform);
            Tile.UniformSky = GetPyramidNeighborSky(Brick.Uniform);
            Tile.UniformBlockLight = GetPyramidLight(Brick.Uniform);
            if (Material) Stats.SourceVoxels += TileCells;
            return;
        }
        const FIntPoint From = (Crop.Min - Footprint.Min) / Step;
        const FIntPoint To = (Crop.Max - Footprint.Min + FIntPoint(Step - 1)) / Step;
        Tile.Occupancy.SetNumZeroed(TileCells);
        for (int32 Y = 0; Y < TileEdge; ++Y)
        {
            for (int32 Z = From.Y; Z < To.Y; ++Z)
            {
                for (int32 X = From.X; X < To.X; ++X)
                {
                    const int32 Index = CellIndex(FIntVector(X, Y, Z));
                    const FPyramidCell& Cell = Brick.At(Index);
                    const uint32 Material = SelectPyramidMaterial(Cell);
                    Tile.Occupancy[Index] = Occupancy(Material) | (GetPyramidNeighborSky(Cell) << 3);
                    if (Material & PyramidWater)
                        Tile.SetWaterTopDrop(Index, Brick.WideWaterTopDrops.IsEmpty()
                            ? GetPyramidWaterTopDrop(Cell) : Brick.WideWaterTopDrops[Index]);
                    if (const uint32 Light = GetPyramidLight(Cell)) Tile.SetBlockLight(Index, Light);
                    if (!Material) continue;
                    ++Stats.SourceVoxels;
                    Stats.MixedCells += (Cell.Solid & PyramidPresent) && (Cell.Water & PyramidPresent);
                    if (!bShade) continue;
                    const bool bBoundary = X == From.X || X == To.X - 1 || Y == 0 || Y == TileEdge - 1
                        || Z == From.Y || Z == To.Y - 1;
                    const bool bWater = (Material & PyramidWater) != 0;
                    if (bBoundary || ((bPacked || bWater) && !Tile.bAllOpaque))
                    {
                        FCellMaterial& Sample = Tile.Cells.Add_GetRef(Shading(Material, Index));
                        if (bPacked && Step > 1)
                        {
                            static_assert(FCellMaterial::Mixed == PyramidMixedLog);
                            Sample.Shape = GetPyramidLeafOctants(Cell);
                            if (Step == 2 && bFullWidth && GetPyramidLogShape(Cell))
                                Sample.Shape = FCellMaterial::Log | GetPyramidLogShape(Cell);
                        }
                    }
                    else if (!bPacked && !Tile.bAllOpaque)
                    {
                        // The legacy mesher only reads shading at exposed faces. Keep all boundary
                        // shading for mixed-LOD seams, and skip fully enclosed interior samples.
                        const auto Exposed = [&](int32 NeighborIndex)
                        {
                            const uint32 Neighbor = SelectPyramidMaterial(Brick.At(NeighborIndex));
                            return !Neighbor || (Neighbor & PyramidWater);
                        };
                        constexpr int32 Slice = TileEdge * TileEdge;
                        if (Exposed(Index - 1) || Exposed(Index + 1) || Exposed(Index - TileEdge)
                            || Exposed(Index + TileEdge) || Exposed(Index - Slice) || Exposed(Index + Slice))
                            Tile.Cells.Add(Shading(Material, Index));
                    }
                }
            }
        }
        if (Tile.Cells.IsEmpty() && Tile.Occupancy.Num() && !(Tile.Occupancy[0] & 7))
        {
            const uint8 Light = Tile.Occupancy[0];
            if (Algo::AllOf(Tile.Occupancy, [Light](uint8 Cell) { return Cell == Light; }))
            {
                Tile.UniformSky = Light >> 3;
                Tile.Occupancy.Empty();
            }
        }
}

bool ReadStack(IVoxelSource& Source, const FTileStack& Stack, FLayout& Layout,
    FReadScratch& Scratch, FBuildResult& Result, const FBuildCancellation& Cancellation, bool bShade)
{
    if (IPyramidVoxelSource* Pyramid = Source.GetPyramidSource())
        return ReadPyramidStack(*Pyramid, Stack, Layout, Scratch, Result, bShade);
    const FWorkingTile& Bottom = Layout.Tiles[Stack.FirstTile];
    const int32 Step = Bottom.Key.GetVoxelSize();
    const FIntRect& Requested = Layout.RequestedBounds;
    const FSourceBox Bounds{
        FIntVector(FMath::Max(Bottom.Origin.X, Requested.Min.X), MinBlockY, FMath::Max(Bottom.Origin.Z, Requested.Min.Y)),
        FIntVector(FMath::Min(Bottom.Origin.X + TileEdge * Step, Requested.Max.X), MaxBlockY,
            FMath::Min(Bottom.Origin.Z + TileEdge * Step, Requested.Max.Y))};

    if (Step > 1) Scratch.Slots.SetNumZeroed(Stack.Height * TileCells, EAllowShrinking::No);
    int32 OccupiedPerTile[WorldHeight / TileEdge]{};
    const uint32 CellCapacity = Step * Step * Step;
    const bool bPacked = Result.Settings.Backend == EClipmapBackend::PackedArena;
    const int64 CountBefore = Result.Stats.SourceVoxels;
    const bool bRead = Source.VisitWithCoverage(Bounds, [&](const FSourceVoxel& Voxel)
    {
        // Check cancellation periodically without an atomic load for every block.
        if (((Result.Stats.SourceVoxels - CountBefore) & 4095) == 0 && Cancellation.IsCancelled())
        {
            return false;
        }
        const FIntVector& P = Voxel.Position;
        if (P.X < Bounds.Min.X || P.X >= Bounds.Max.X || P.Y < Bounds.Min.Y || P.Y >= Bounds.Max.Y
            || P.Z < Bounds.Min.Z || P.Z >= Bounds.Max.Z
            || (Voxel.Channel != EChannel::Solid && Voxel.Channel != EChannel::Water))
        {
            Result.Error = TEXT("Voxel source returned a block outside the requested bounds or an invalid channel.");
            return false;
        }
        const int32 Index = CellIndex((P - Bottom.Origin) / Step);
        const int32 TileInStack = Index / TileCells;
        const int32 LocalIndex = Index % TileCells;
        const bool bWater = Voxel.Channel == EChannel::Water;
        if (Step == 1)
        {
            FWorkingTile& Tile = Layout.Tiles[Stack.FirstTile + TileInStack];
            if (Tile.Occupancy.IsEmpty()) Tile.Occupancy.SetNumZeroed(TileCells);
            if (Tile.Occupancy[LocalIndex] != 0)
            {
                Result.Error = TEXT("Voxel source exceeded cell capacity. Emit each block only once.");
                return false;
            }
            FChannelSum Channel;
            Channel.Add(Voxel);
            WriteCell(Tile, LocalIndex, Channel, bWater, bPacked);
        }
        else
        {
            int32& Slot = Scratch.Slots[Index];
            if (Slot == 0)
            {
                FCellSum& New = Scratch.Sums.AddDefaulted_GetRef();
                New.Index = Index;
                Slot = Scratch.Sums.Num();
                ++OccupiedPerTile[TileInStack];
            }
            FCellSum& Cell = Scratch.Sums[Slot - 1];
            if (Cell.Solid.Count + Cell.Water.Count >= CellCapacity)
            {
                Result.Error = TEXT("Voxel source exceeded cell capacity. Emit each block only once.");
                return false;
            }
            (bWater ? Cell.Water : Cell.Solid).Add(Voxel);
        }
        ++Result.Stats.SourceVoxels;
        return true;
    }, [&](FIntPoint Chunk)
    {
        MarkCovered(Result, Requested, Chunk);
    }, Result.Error);

    if (!bRead || !Result.Error.IsEmpty() || Cancellation.IsCancelled())
    {
        return false;
    }

    for (int32 Y = 0; Y < Stack.Height; ++Y)
    {
        if (OccupiedPerTile[Y] != 0)
        {
            FWorkingTile& Tile = Layout.Tiles[Stack.FirstTile + Y];
            Tile.Cells.Reserve(OccupiedPerTile[Y]);
            Tile.Occupancy.SetNumZeroed(TileCells);
        }
    }
    for (const FCellSum& Cell : Scratch.Sums)
    {
        FWorkingTile& Tile = Layout.Tiles[Stack.FirstTile + Cell.Index / TileCells];
        Result.Stats.MixedCells += Cell.Solid.Count != 0 && Cell.Water.Count != 0;
        // Preserve a coarse water surface over its submerged bed. Solid above the water
        // or predominant shoreline material still owns the cell.
        const bool bWater = Cell.Solid.Count == 0 || (Layout.bUseSaveWaterSurfaces && Step > 1
            && Cell.Water.Count > 0 && Cell.Water.Count * 2 >= Cell.Solid.Count && Cell.Water.TopY > Cell.Solid.TopY);
        const FChannelSum& Channel = bWater ? Cell.Water : Cell.Solid;
        const int32 LocalIndex = Cell.Index % TileCells;
        WriteCell(Tile, LocalIndex, Channel, bWater, bPacked);
        if (bWater && Layout.bUseSaveWaterSurfaces)
        {
            const int32 CellTop = Tile.Origin.Y + (LocalIndex / (TileEdge * TileEdge) + 1) * Step;
            Tile.SetWaterTopDrop(LocalIndex, uint8(CellTop - 1 - Channel.TopY));
        }
        Scratch.Slots[Cell.Index] = 0;
    }
    Scratch.Sums.Reset();
    return true;
}

template <typename FVisit>
void VisitAdjacentStacks(const FLayout& Layout, int32 StackIndex, FVisit&& Visit)
{
    const FWorkingTile& Bottom = Layout.Tiles[Layout.Stacks[StackIndex].FirstTile];
    const int32 Span = TileEdge * Bottom.Key.GetVoxelSize();
    // Face AO can touch diagonal neighbors. Aligned clipmap grids differ by at most 2:1
    // across an edge, so testing both halves and the corners covers every sampled stack.
    for (int32 Z : {-1, 0, Span / 2, Span})
    {
        for (int32 X : {-1, 0, Span / 2, Span})
        {
            if (uint32(X) < uint32(Span) && uint32(Z) < uint32(Span)) continue;
            if (const FWorkingTile* Tile = Layout.FindTile(Bottom.Origin + FIntVector(X, 0, Z)))
            {
                Visit(Tile->StackIndex);
            }
        }
    }
}

struct FStackTiming
{
    int32 ReadAt = INDEX_NONE;
    int32 MeshAt = INDEX_NONE;
    int32 ReleaseAt = INDEX_NONE;
};

bool ReadAndMeshTiles(IVoxelSource& Source, FLayout& Layout, FBuildMemoryTracker& Memory,
    const FBuildCancellation& Cancellation, const TBitArray<>& RefreshStacks)
{
    TArray<int32> ReadOrder, MeshOrder, ReleaseOrder;
    TArray<FStackTiming> Timing;
    const int32 StackCount = Layout.Stacks.Num();
    const bool bFullLayout = RefreshStacks.IsEmpty();
    TBitArray<> NeedsRead(true, StackCount);
    if (!bFullLayout)
    {
        NeedsRead = RefreshStacks;
        for (TConstSetBitIterator<> Bit(RefreshStacks); Bit; ++Bit)
            VisitAdjacentStacks(Layout, Bit.GetIndex(), [&](int32 Adjacent) { NeedsRead[Adjacent] = true; });
    }
    Timing.SetNum(StackCount);
    ReadOrder.Reserve(StackCount);
    for (TConstSetBitIterator<> Bit(NeedsRead); Bit; ++Bit) ReadOrder.Add(Bit.GetIndex());
    ReadOrder.Sort([&Layout](int32 A, int32 B)
    {
        constexpr int32 StripeWidth = 4 * TileEdge;
        const FIntVector& Left = Layout.Tiles[Layout.Stacks[A].FirstTile].Origin;
        const FIntVector& Right = Layout.Tiles[Layout.Stacks[B].FirstTile].Origin;
        const int32 LeftStripe = FloorDiv(Left.Z, StripeWidth), RightStripe = FloorDiv(Right.Z, StripeWidth);
        if (LeftStripe != RightStripe) return LeftStripe < RightStripe;
        if (Left.X != Right.X) return Left.X < Right.X;
        return Left.Z < Right.Z;
    });
    for (int32 Index = 0; Index < ReadOrder.Num(); ++Index)
    {
        Timing[ReadOrder[Index]].ReadAt = Index;
        Timing[ReadOrder[Index]].ReleaseAt = Index;
    }
    for (const int32 StackIndex : ReadOrder)
    {
        if (!bFullLayout && !RefreshStacks[StackIndex]) continue;
        MeshOrder.Add(StackIndex);
        FStackTiming& Stack = Timing[StackIndex];
        Stack.MeshAt = Stack.ReadAt;
        VisitAdjacentStacks(Layout, StackIndex, [&](int32 Adjacent)
        {
            Stack.MeshAt = FMath::Max(Stack.MeshAt, Timing[Adjacent].ReadAt);
        });
        Stack.ReleaseAt = FMath::Max(Stack.ReleaseAt, Stack.MeshAt);
        VisitAdjacentStacks(Layout, StackIndex, [&](int32 Adjacent)
        {
            Timing[Adjacent].ReleaseAt = FMath::Max(Timing[Adjacent].ReleaseAt, Stack.MeshAt);
        });
    }

    MeshOrder.Sort([&Timing](int32 A, int32 B) { return Timing[A].MeshAt < Timing[B].MeshAt; });
    ReleaseOrder = ReadOrder;
    ReleaseOrder.Sort([&Timing](int32 A, int32 B) { return Timing[A].ReleaseAt < Timing[B].ReleaseAt; });
    Memory.Bytes.CandidateBytes += Timing.GetAllocatedSize() + ReadOrder.GetAllocatedSize()
        + MeshOrder.GetAllocatedSize() + ReleaseOrder.GetAllocatedSize();
    if (!Memory.Record()) return false;

    FReadScratch ReadScratch;
    FMeshScratch MeshScratch;
    int32 MeshCursor = 0, ReleaseCursor = 0;
    for (int32 ReadIndex = 0; ReadIndex < ReadOrder.Num(); ++ReadIndex)
    {
        if (Cancellation.IsCancelled()) return false;
        const int32 ReadStackIndex = ReadOrder[ReadIndex];
        const FTileStack& Read = Layout.Stacks[ReadStackIndex];
        const bool bRead = ReadStack(Source, Read, Layout, ReadScratch, Memory.Result, Cancellation,
            bFullLayout || RefreshStacks[ReadStackIndex]);
        Memory.Bytes.SamplingScratchBytes = ReadScratch.GetAllocatedSize();
        Memory.Bytes.CoverageBytes = Memory.Result.SaveEdgeDistance.GetAllocatedSize();
        for (int32 Index = 0; Index < Read.Height; ++Index)
        {
            const FWorkingTile& Tile = Layout.Tiles[Read.FirstTile + Index];
            Memory.Bytes.TileMaterialBytes += Tile.Cells.GetAllocatedSize();
        Memory.Bytes.TileOccupancyBytes += Tile.GetOccupancyBytes();
        }
        if (!Memory.Record() || !bRead) return false;

        while (MeshCursor < MeshOrder.Num() && Timing[MeshOrder[MeshCursor]].MeshAt == ReadIndex)
        {
            const double MeshStart = FPlatformTime::Seconds();
            const FTileStack& Ready = Layout.Stacks[MeshOrder[MeshCursor++]];
            for (int32 Index = 0; Index < Ready.Height; ++Index)
            {
                if (Cancellation.IsCancelled()) return false;
                FWorkingTile& Tile = Layout.Tiles[Ready.FirstTile + Index];
                if (!bFullLayout) Memory.Result.RefreshedTiles.Add(Tile.Key);
                if (!MeshTile(Layout, Tile, MeshScratch, Memory)) return false;
            }
            Memory.Result.Stats.MeshingMs += (FPlatformTime::Seconds() - MeshStart) * 1000.0;
        }
        while (ReleaseCursor < ReleaseOrder.Num() && Timing[ReleaseOrder[ReleaseCursor]].ReleaseAt == ReadIndex)
        {
            const FTileStack& Released = Layout.Stacks[ReleaseOrder[ReleaseCursor++]];
            for (int32 Index = 0; Index < Released.Height; ++Index)
            {
                FWorkingTile& Tile = Layout.Tiles[Released.FirstTile + Index];
                Memory.Bytes.TileOccupancyBytes -= Tile.GetOccupancyBytes();
                Tile.Occupancy.Empty();
                Tile.WaterTopDrops.Empty();
                Tile.Lighting.Reset();
                Tile.UniformBlockLight = 0;
                Tile.UniformOccupancy = 0;
                Tile.bAllOpaque = false;
            }
        }
    }
    check(MeshCursor == MeshOrder.Num() && ReleaseCursor == ReleaseOrder.Num());
    check(Memory.Bytes.TileMaterialBytes == 0 && Memory.Bytes.TileOccupancyBytes == 0);
    Memory.Bytes.SamplingScratchBytes = 0;
    Memory.Bytes.MeshingScratchBytes = 0;
    Memory.Bytes.CandidateBytes = Layout.Tiles.GetAllocatedSize();
    return true;
}
}

void DecodePyramidBrick(const FPyramidBrick& Brick, FWorkingTile& Tile, const FIntRect& Crop, bool bShade,
    bool bPacked, FBuildStats& Stats)
{
    DecodeBrick(Brick, Tile, Crop, bShade, bPacked, Stats);
}

int32 GetClipmapBandRadii(const FBuildSettings& Settings, bool bFullResolutionJoin, bool bOverworldSave,
    TArray<int32, TInlineAllocator<MaxLevelCount>>& BandRadii)
{
    const int32 Radius = Settings.Radius;
    const int32 MaxBands = Settings.Backend == EClipmapBackend::PackedArena ? LevelCount : MaxLevelCount;
    const int32 LodLimit = Settings.MaxVoxelSize > 0
        ? FMath::Min(int32(FMath::FloorLog2(uint32(Settings.MaxVoxelSize))) + 1, MaxBands)
        : MaxBands;
    BandRadii.Reset();
    constexpr int32 TileChunks = TileEdge / ChunkEdge;
    for (int32 Lod = 0; Lod < LodLimit; ++Lod)
    {
        int32 Base = bFullResolutionJoin ? JoinRingRadii[Lod] : RingRadii[Lod];
        if (bOverworldSave && Lod == 1)
        {
            Base = 32;
        }
        // Minimum nominal spacing. GetClipmapBandBounds enforces this again after snapping.
        // Keep the single-block join wide enough to cover the active live view distance plus hysteresis.
        const int32 MinBand = Lod == 0 ? (bFullResolutionJoin ? FMath::Max(JoinRingRadii[0], Settings.MinRing0Chunks) : 1)
            : BandRadii[Lod - 1] + (TileChunks << Lod);
        const int32 Target = FMath::Max(MinBand, (Base * Settings.DensityPercent + 50) / 100);
        const bool bOuterBand = Lod + 1 == LodLimit || Target + (TileChunks << (Lod + 1)) > Radius;
        BandRadii.Add(bOuterBand ? Radius : Target);
        if (bOuterBand) break;
    }
    return BandRadii.Num();
}

void GetClipmapBandBounds(TConstArrayView<int32> Radii, TConstArrayView<FIntPoint> Centers,
    FIntPoint CameraChunk, int32 MinRing0Chunks, TArrayView<FIntRect> OutBounds)
{
    const int32 Outer = Radii.Num() - 1;
    check(Outer >= 0 && Centers.Num() > Outer && OutBounds.Num() > Outer);
    const auto SnapOut = [](FIntPoint Min, FIntPoint Max, int32 Step)
    {
        return FIntRect(FIntPoint(FloorDiv(Min.X, Step), FloorDiv(Min.Y, Step)) * Step,
            FIntPoint(-FloorDiv(-Max.X, Step), -FloorDiv(-Max.Y, Step)) * Step);
    };
    constexpr int32 TileChunks = TileEdge / ChunkEdge;
    const FIntRect Limit = SnapOut(Centers[Outer] - FIntPoint(Radii[Outer]),
        Centers[Outer] + FIntPoint(Radii[Outer]), TileChunks << Outer);
    FIntRect Previous = Limit;
    for (int32 Lod = 0; Lod <= Outer; ++Lod)
    {
        FIntRect Band = Limit;
        if (Lod < Outer)
        {
            // Independently snapped centers can put two edges on the same line. Expand
            // only the deficient side, on the *next* tile grid. At the extent of the
            // entire draw there is no coarser neighbor, so no padding is needed there.
            const FIntPoint Margin(Lod ? TileChunks << Lod : MinRing0Chunks);
            const FIntPoint Min = Lod ? Previous.Min : CameraChunk;
            const FIntPoint Max = Lod ? Previous.Max : CameraChunk;
            Band = SnapOut((Centers[Lod] - FIntPoint(Radii[Lod])).ComponentMin(Min - Margin),
                (Centers[Lod] + FIntPoint(Radii[Lod])).ComponentMax(Max + Margin), TileChunks << (Lod + 1));
            Band.Min = Band.Min.ComponentMax(Limit.Min);
            Band.Max = Band.Max.ComponentMin(Limit.Max);
        }
        OutBounds[Lod] = FIntRect(Band.Min * ChunkEdge, Band.Max * ChunkEdge);
        Previous = Band;
    }
}

int32 MakeSaveEdgeDistance(TArray<uint8>& Distance, int32 Width, int64& ScratchPeak)
{
    FBuildResult Result;
    FBuildMemoryTracker Memory{Result};
    const int32 Interior = BuildSaveEdgeDistance(Distance, Width, Memory);
    ScratchPeak = Result.Stats.StagingMemoryBytes;
    return Interior;
}

bool FLayout::Schedule(FIntPoint CenterChunk, bool bFullResolutionJoin, const FBuildSettings& Settings, bool bOverworldSave)
{
    constexpr int32 MaxCenter = MAX_int32 / ChunkEdge - 2 * MaxRadiusChunks;
    if (int64(CenterChunk.X) < -MaxCenter || CenterChunk.X > MaxCenter
        || int64(CenterChunk.Y) < -MaxCenter || CenterChunk.Y > MaxCenter)
    {
        return false;
    }
    TArray<int32, TInlineAllocator<MaxLevelCount>> BandRadii;
    const int32 Radius = Settings.Radius;
    NumBands = GetClipmapBandRadii(Settings, bFullResolutionJoin, bOverworldSave, BandRadii);
    RequestedBounds = FIntRect((CenterChunk - FIntPoint(Radius)) * ChunkEdge,
        (CenterChunk + FIntPoint(Radius)) * ChunkEdge);
    TArray<FIntPoint, TInlineAllocator<MaxLevelCount>> Centers;
    Centers.Init(CenterChunk, NumBands);
    FIntRect Bounds[MaxLevelCount];
    GetClipmapBandBounds(BandRadii, Centers, CenterChunk, bFullResolutionJoin ? Settings.MinRing0Chunks : 0, Bounds);
    for (int32 Lod = 0; Lod < NumBands; ++Lod)
    {
        FBand& Band = Bands[Lod];
        Band.Bounds = Bounds[Lod];
        const int32 Span = TileEdge << Lod;
        const int32 TileHeight = FMath::DivideAndRoundUp(Height, Span);
        Band.Width = Band.Bounds.Width() / Span;
        Band.FirstTiles.Init(INDEX_NONE, Band.Width * (Band.Bounds.Height() / Span));
        for (int32 Z = Band.Bounds.Min.Y; Z < Band.Bounds.Max.Y; Z += Span)
        {
            for (int32 X = Band.Bounds.Min.X; X < Band.Bounds.Max.X; X += Span)
            {
                if (Lod > 0 && Bands[Lod - 1].Bounds.Contains(FIntPoint(X, Z)))
                {
                    continue; // The previous band's bounds are aligned to this band's tile grid.
                }
                if (Settings.bLimitLayoutMemory && Settings.Backend == EClipmapBackend::Legacy
                    && Tiles.Num() + TileHeight > Settings.CandidateTileLimit)
                {
                    bTileLimitReached = true;
                    return false;
                }
                const int32 Index = (Z - Band.Bounds.Min.Y) / Span * Band.Width + (X - Band.Bounds.Min.X) / Span;
                const int32 FirstTile = Tiles.Num();
                Band.FirstTiles[Index] = FirstTile;
                const int32 StackIndex = Stacks.Add({FirstTile, TileHeight});
                for (int32 Y = 0; Y < TileHeight; ++Y)
                {
                    FWorkingTile& Tile = Tiles.AddDefaulted_GetRef();
                    Tile.Key = {FIntVector(X / Span, Y, Z / Span), uint8(Lod)};
                    Tile.Origin = FIntVector(X, MinY + Y * Span, Z);
                    Tile.StackIndex = StackIndex;
                }
            }
        }
    }
    return true;
}

const FWorkingTile* FLayout::FindTile(const FIntVector& World) const
{
    if (World.Y < MinY || World.Y >= MinY + Height)
    {
        return nullptr;
    }
    if (FindStreamTile) return FindStreamTile(World);
    const FIntPoint Horizontal(World.X, World.Z);
    for (int32 Lod = 0; Lod < NumBands; ++Lod)
    {
        const FBand& Band = Bands[Lod];
        if (Band.Bounds.Contains(Horizontal))
        {
            const int32 Span = TileEdge << Lod;
            const FIntPoint Offset = Horizontal - Band.Bounds.Min;
            const int32 FirstTile = Band.FirstTiles[Offset.Y / Span * Band.Width + Offset.X / Span];
            check(FirstTile != INDEX_NONE);
            return &Tiles[FirstTile + (World.Y - MinY) / Span];
        }
    }
    return nullptr;
}

uint8 FLayout::Sample(const FIntVector& World) const
{
    const FWorkingTile* Tile = FindTile(World);
    return Tile ? Tile->GetOccupancy((World - Tile->Origin) / Tile->Key.GetVoxelSize()) : 0;
}

uint8 FLayout::SampleSky(const FIntVector& World) const
{
    const FWorkingTile* Tile = FindTile(World);
    if (Tile) return Tile->GetSky((World - Tile->Origin) / Tile->Key.GetVoxelSize());
    return bHasSky && World.Y >= MinY ? 15 : 0;
}

uint8 FLayout::SampleBlockLight(const FIntVector& World) const
{
    const FWorkingTile* Tile = FindTile(World);
    return Tile ? Tile->GetBlockLight((World - Tile->Origin) / Tile->Key.GetVoxelSize()) : 0;
}

void FWorkingTile::SetBlockLight(int32 Index, uint32 Packed)
{
    check(Packed);
    if (!Lighting) Lighting = MakeUnique<FWorkingTileLight>();
    if (const uint32 Medium = Packed & 15)
    {
        if (Lighting->Nibbles.IsEmpty()) Lighting->Nibbles.SetNumZeroed(TileCells / 2);
        Lighting->Nibbles[Index / 2] |= uint8(Medium << ((Index & 1) * 4));
    }
    if (Packed >> 4)
    {
        if (Lighting->Faces.IsEmpty()) Lighting->Faces.SetNumZeroed(TileCells);
        Lighting->Faces[Index] = Packed & ~15u;
    }
}

int64 FLayout::GetCandidateBytes() const
{
    int64 Bytes = int64(Tiles.GetAllocatedSize()) + Stacks.GetAllocatedSize();
    for (const FBand& Band : Bands) Bytes += Band.FirstTiles.GetAllocatedSize();
    return Bytes;
}

bool FBuildMemoryTracker::Record()
{
    FBuildStats& Stats = Result.Stats;
    const int64 Total = Bytes.GetTotalBytes();
    if (LiveBytes) LiveBytes->Store(Total);
    if (Total > Stats.StagingMemoryBytes)
    {
        Stats.StagingMemoryBytes = Total;
        Stats.StagingAtPeak = Bytes;
    }
    Stats.PeakWorkingBytes = FMath::Max(Stats.PeakWorkingBytes, Bytes.GetWorkingBytes());
    Stats.PeakResultBytes = FMath::Max(Stats.PeakResultBytes, Bytes.GetResultBytes());
    // Packed CPU working space is telemetry. Only its GPU payload can exhaust the arena.
    const int64 BudgetedBytes = Result.Settings.Backend == EClipmapBackend::PackedArena ? Stats.BufferBytes : Total;
    if (!Result.Settings.bLimitLayoutMemory || BudgetedBytes <= Result.Settings.MemoryBudgetBytes) return true;
    Result.FallbackFlags |= ELodFallbackFlags::MemoryBudgetExceeded;
    return false;
}

FBuildResult Build(FIntPoint CenterChunk, IVoxelSource& Source, const FBuildCancellation& Cancellation,
    FBuildSettings Settings, TConstArrayView<FIntPoint> SavedColumns, bool bPatchCommittedLayout)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_Build);
    check(!IsInGameThread());
    FBuildResult Result;
    if (Cancellation.IsCancelled())
    {
        Result.Error = TEXT("Clipmap request was cancelled.");
        return Result;
    }
    Settings.Radius = NormalizeRadius(Settings.Radius);
    Settings.DensityPercent = FMath::Clamp(Settings.DensityPercent, 50, 200);
    const double Start = FPlatformTime::Seconds();
    FLayout Layout;
    FBuildMemoryTracker Memory{Result};
    Source.SetPyramidCacheEnabled(Settings.bPyramidCache);
    IPyramidVoxelSource* Pyramid = Source.GetPyramidSource();
    if (Pyramid)
    {
        Layout.MinY = Result.DimensionMinY = Pyramid->GetMinY();
        Layout.Height = Result.DimensionHeight = Pyramid->GetHeight();
        if (Layout.Height <= 0 || Layout.Height > 1024 || Layout.Height % ChunkEdge || Layout.MinY % ChunkEdge
            || Layout.MinY < -2048 || Layout.MinY + Layout.Height > 2048)
        {
            Result.Settings = Settings;
            Result.FallbackFlags |= ELodFallbackFlags::SourceDataMissing;
            Result.Error = TEXT("Voxel pyramid dimension height is outside the Anvil decoder range.");
            return Result;
        }
    }
    const bool bSaveWater = Source.UsesSaveWaterSurfaces();
    const bool bOverworldSave = bSaveWater && Source.UsesOverworldPresentation();
    while (!Layout.Schedule(CenterChunk, Source.NeedsFullResolutionJoin(), Settings, bOverworldSave))
    {
        if (Cancellation.IsCancelled())
        {
            Result.Error = TEXT("Clipmap request was cancelled.");
            return Result;
        }
        if (Layout.bTileLimitReached) Result.FallbackFlags |= ELodFallbackFlags::TileCapExceeded;
        if (!Layout.bTileLimitReached || Settings.Policy == ELodExecutionPolicy::StrictCaptureMode || !Settings.ReduceDetail())
        {
            Result.Settings = Settings;
            Result.Error = Layout.bTileLimitReached ? TEXT("Clipmap candidate tile limit exceeded.")
                : TEXT("Clipmap center is outside the supported block coordinate range.");
            return Result;
        }
        Layout = {};
        Layout.MinY = Result.DimensionMinY;
        Layout.Height = Result.DimensionHeight;
    }
    Layout.bUseSaveWaterSurfaces = bSaveWater;
    Layout.bHasSky = bOverworldSave;
    Layout.bBuildSaveDistance = bOverworldSave;
    Result.Settings = Settings;
    Result.OuterLod = Layout.NumBands - 1;
    Result.Stats.TileCount = Layout.Tiles.Num();
    Memory.Bytes.CandidateBytes = Layout.GetCandidateBytes();
    if (!Memory.Record())
    {
        Result.Error = TEXT("Clipmap candidate metadata reached the memory budget.");
        return Result;
    }
    FString SnapshotPath;
    TOptional<uint64> SnapshotStamp;
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_ReadAndMeshTiles);
        Source.SetParseWorkers(Settings.ShouldThrottleLoading() ? FMath::Min(Settings.ParseWorkers, 2) : Settings.ParseWorkers);
        if (!Source.BeginBuild([&Cancellation] { return Cancellation.IsCancelled(); }, Result.Error))
        {
            Result.FallbackFlags |= ELodFallbackFlags::SourceDataMissing;
            if (Result.Error.IsEmpty()) Result.Error = TEXT("Clipmap source could not be opened.");
            return Result;
        }
        TBitArray<> RefreshStacks;
        if (Pyramid && !SavedColumns.IsEmpty())
        {
            Result.bLocalRefresh = bPatchCommittedLayout && Settings.Backend == EClipmapBackend::PackedArena;
            TArray<FIntPoint> Changed;
            bool bCoverageChanged = false;
            const bool bPatched = Pyramid->PatchColumns(SavedColumns, Changed, bCoverageChanged);
            if (!bPatched)
            {
                Result.bDeferredSavedColumns = true;
                Result.FallbackFlags |= ELodFallbackFlags::SourceDataMissing;
                if (Result.bLocalRefresh)
                {
                    Result.Stats.Source = Source.EndBuild();
                    Result.Error = TEXT("The saved columns changed while being read, or could not be persisted.");
                    Result.Stats.WorkerMs = (FPlatformTime::Seconds() - Start) * 1000.0;
                    return Result;
                }
            }
            if (Result.bLocalRefresh)
            {
                Result.bNeedsFullBuild = bCoverageChanged;
                if (bCoverageChanged)
                {
                    Result.Stats.Source = Source.EndBuild();
                    Result.Stats.WorkerMs = (FPlatformTime::Seconds() - Start) * 1000.0;
                    return Result;
                }
                RefreshStacks.Init(false, Layout.Stacks.Num());
                TSet<int32> DirtyStacks;
                for (const FIntPoint Chunk : Changed)
                {
                    const FIntPoint Block = Chunk * ChunkEdge;
                    if (!Layout.RequestedBounds.Contains(Block)) continue;
                    if (const FWorkingTile* Tile = Layout.FindTile(FIntVector(Block.X, Layout.MinY, Block.Y)))
                        DirtyStacks.Add(Tile->StackIndex);
                }
                for (const int32 Stack : DirtyStacks)
                {
                    RefreshStacks[Stack] = true;
                    VisitAdjacentStacks(Layout, Stack, [&](int32 Adjacent) { RefreshStacks[Adjacent] = true; });
                }
            }
        }
        if (Pyramid && !Result.bLocalRefresh && Settings.Backend == EClipmapBackend::PackedArena)
        {
            SnapshotPath = GetPyramidLayoutCachePath(*Pyramid, Settings, Source.NeedsFullResolutionJoin());
            if (SavedColumns.IsEmpty()) Result.bLayoutCacheHit = RestorePyramidLayout(SnapshotPath, *Pyramid, Layout, Cancellation, Memory);
        }
        const bool bBuilt = Result.bLayoutCacheHit || ReadAndMeshTiles(Source, Layout, Memory, Cancellation, RefreshStacks);
        if (bBuilt && !Result.bLayoutCacheHit && !SnapshotPath.IsEmpty())
        {
            const FIntRect Columns(Layout.RequestedBounds.Min / ChunkEdge, Layout.RequestedBounds.Max / ChunkEdge);
            uint64 Stamp = 0;
            if (Pyramid->GetLayoutStamp(Columns, Stamp)) SnapshotStamp = Stamp;
        }
        Result.Stats.Source = Source.EndBuild();
        if (Result.Stats.Source.MissingChunks || Result.Stats.Source.SkippedChunks)
        {
            Result.FallbackFlags |= ELodFallbackFlags::SourceDataMissing;
        }
        if (!bBuilt)
        {
            if (EnumHasAnyFlags(Result.FallbackFlags, ELodFallbackFlags::MemoryBudgetExceeded))
            {
                Result.Error = Settings.Backend == EClipmapBackend::PackedArena
                    ? TEXT("Clipmap packed GPU payload reached the memory budget.")
                    : TEXT("Clipmap sampling or greedy meshing buffers reached the memory budget.");
            }
            else if (EnumHasAnyFlags(Result.FallbackFlags, ELodFallbackFlags::TileCapExceeded))
            {
                Result.Error = TEXT("Clipmap nonempty sub-brick limit exceeded.");
            }
            else
            {
                if (!Cancellation.IsCancelled()) Result.FallbackFlags |= ELodFallbackFlags::SourceDataMissing;
                if (Result.Error.IsEmpty())
                {
                    Result.Error = TEXT("Clipmap source read failed or the request was cancelled.");
                }
            }
            Result.Tiles.Empty();
            Result.Stats.WorkerMs = (FPlatformTime::Seconds() - Start) * 1000.0;
            return Result;
        }
    }
    if (Settings.Policy == ELodExecutionPolicy::StrictCaptureMode
        && EnumHasAnyFlags(Result.FallbackFlags, ELodFallbackFlags::SourceDataMissing))
    {
        Result.Tiles.Empty();
        Result.Error = TEXT("Clipmap source has missing or unreadable chunks in the requested layout.");
        Result.Stats.WorkerMs = (FPlatformTime::Seconds() - Start) * 1000.0;
        return Result;
    }
    if (Result.bLayoutCacheHit)
    {
        Result.Stats.WorkerMs = (FPlatformTime::Seconds() - Start) * 1000.0;
        return Result;
    }
    Layout.Stacks.Empty();
    for (FBand& Band : Layout.Bands) Band.FirstTiles.Empty();
    if (!Result.bLocalRefresh && !Result.SaveEdgeDistance.IsEmpty())
        Result.SaveEdgeInnerChunks = BuildSaveEdgeDistance(Result.SaveEdgeDistance, Layout.RequestedBounds.Width() / ChunkEdge, Memory);
    Memory.Bytes.CoverageBytes = Result.SaveEdgeDistance.GetAllocatedSize();
    const double MeshStart = FPlatformTime::Seconds();
    if (EnumHasAnyFlags(Result.FallbackFlags, ELodFallbackFlags::MemoryBudgetExceeded) || !BuildMeshes(Layout, Memory, Cancellation))
    {
        Result.Tiles.Reset();
        Result.Error = EnumHasAnyFlags(Result.FallbackFlags, ELodFallbackFlags::MemoryBudgetExceeded)
            ? TEXT("Clipmap mesh buffers reached the memory budget.")
            : TEXT("Clipmap request was cancelled.");
    }
    Result.Stats.MeshingMs += (FPlatformTime::Seconds() - MeshStart) * 1000.0;
    if (SnapshotStamp && Result.Error.IsEmpty() && !Result.Tiles.IsEmpty())
    {
        const double SaveStart = FPlatformTime::Seconds();
        if (!SavePyramidLayout(SnapshotPath, *SnapshotStamp, CenterChunk, Result, Cancellation) && !Cancellation.IsCancelled())
            ++Result.Stats.Source.CacheWriteFailures;
        Result.Stats.SnapshotWriteMs = (FPlatformTime::Seconds() - SaveStart) * 1000.0;
    }
    Result.Stats.WorkerMs = (FPlatformTime::Seconds() - Start) * 1000.0;
    return Result;
}
}
