#include "ClipmapBuild.h"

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

FIntRect GetBandBounds(FIntPoint Center, int32 Lod, int32 NumBands, int32 Radius)
{
    const int32 Snap = (TileEdge / ChunkEdge) << FMath::Min(Lod + 1, NumBands - 1);
    const FIntPoint Min(FloorDiv(Center.X - Radius, Snap), FloorDiv(Center.Y - Radius, Snap));
    const FIntPoint Max(-FloorDiv(-Center.X - Radius, Snap), -FloorDiv(-Center.Y - Radius, Snap));
    return FIntRect(Min * (Snap * ChunkEdge), Max * (Snap * ChunkEdge));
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
    bool bOpaque = false;
    bool bEmissive = false;

    void Add(const FSourceVoxel& Voxel)
    {
        Red += ToLinearUnits(Voxel.LinearRGBA.R);
        Green += ToLinearUnits(Voxel.LinearRGBA.G);
        Blue += ToLinearUnits(Voxel.LinearRGBA.B);
        Roughness += ToLinearUnits(Voxel.Roughness);
        TopY = Count == 0 ? Voxel.Position.Y : FMath::Max(TopY, Voxel.Position.Y);
        ++Count;
        Sky = FMath::Max(Sky, FMath::Min<uint8>(Voxel.SkyLight, 15));
        bOpaque |= Voxel.bOpaque;
        bEmissive |= Voxel.Emissive > 0.0f;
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
};

struct FReadScratch
{
    TArray<FCellSum> Sums;
    TArray<int32> Occupied;

    FReadScratch() { Sums.SetNumZeroed(WorldHeight * TileEdge * TileEdge); }
};

int32 BuildSaveEdgeDistance(TArray<uint8>& Distance, int32 Width)
{
    if (!Distance.Contains(0))
    {
        Distance.Reset();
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
        Distance.Reset();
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

bool ReadStack(IVoxelSource& Source, const FTileStack& Stack, FLayout& Layout,
    FReadScratch& Scratch, FBuildResult& Result, const FBuildCancellation& Cancellation)
{
    const FWorkingTile& Bottom = Layout.Tiles[Stack.FirstTile];
    const int32 Step = Bottom.Key.GetVoxelSize();
    const FIntRect& Requested = Layout.RequestedBounds;
    const FSourceBox Bounds{
        FIntVector(FMath::Max(Bottom.Origin.X, Requested.Min.X), MinBlockY, FMath::Max(Bottom.Origin.Z, Requested.Min.Y)),
        FIntVector(FMath::Min(Bottom.Origin.X + TileEdge * Step, Requested.Max.X), MaxBlockY,
            FMath::Min(Bottom.Origin.Z + TileEdge * Step, Requested.Max.Y))};

    Scratch.Occupied.Reset();
    int32 OccupiedPerTile[WorldHeight / TileEdge]{};
    const uint32 CellCapacity = Step * Step * Step;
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
        FCellSum& Cell = Scratch.Sums[Index];
        const uint32 CellSamples = Cell.Solid.Count + Cell.Water.Count;
        if (CellSamples >= CellCapacity)
        {
            Result.Error = TEXT("Voxel source exceeded cell capacity. Emit each block only once.");
            return false;
        }
        if (CellSamples == 0)
        {
            Scratch.Occupied.Add(Index);
            ++OccupiedPerTile[Index / TileCells];
        }
        (Voxel.Channel == EChannel::Solid ? Cell.Solid : Cell.Water).Add(Voxel);
        ++Result.Stats.SourceVoxels;
        return true;
    }, [&](FIntPoint Chunk)
    {
        const int32 Width = Requested.Width() / ChunkEdge;
        const FIntPoint Local = Chunk - Requested.Min / ChunkEdge;
        if (uint32(Local.X) < uint32(Width) && uint32(Local.Y) < uint32(Width))
        {
            if (Result.SaveEdgeDistance.IsEmpty())
            {
                Result.SaveEdgeDistance.SetNumZeroed(Width * Width);
            }
            Result.SaveEdgeDistance[Local.Y * Width + Local.X] = SaveEdgeFadeChunks;
        }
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
    for (int32 Index : Scratch.Occupied)
    {
        FWorkingTile& Tile = Layout.Tiles[Stack.FirstTile + Index / TileCells];
        const int32 LocalIndex = Index % TileCells;
        FCellSum& Cell = Scratch.Sums[Index];
        Result.Stats.MixedCells += Cell.Solid.Count != 0 && Cell.Water.Count != 0;
        // Preserve a coarse water surface over its submerged bed. Solid above the water
        // or predominant shoreline material still owns the cell.
        const bool bWater = Cell.Solid.Count == 0 || (Layout.bUseSaveWaterSurfaces && Step > 1
            && Cell.Water.Count > 0 && Cell.Water.Count * 2 >= Cell.Solid.Count && Cell.Water.TopY > Cell.Solid.TopY);
        const FChannelSum& Channel = bWater ? Cell.Water : Cell.Solid;
        Tile.Cells.Add({Channel.Pack(bWater), uint16(LocalIndex), Channel.Sky});
        Tile.Occupancy[LocalIndex] = bWater ? WaterCell : SolidCell | (Channel.bOpaque ? OpaqueCell : 0);
        Cell = FCellSum{};
    }
    return true;
}
}

bool FLayout::Schedule(FIntPoint CenterChunk, bool bFullResolutionJoin, const FBuildSettings& Settings, bool bOverworldSave)
{
    constexpr int32 MaxCenter = MAX_int32 / ChunkEdge - 2 * MaxRadiusChunks;
    if (int64(CenterChunk.X) < -MaxCenter || CenterChunk.X > MaxCenter
        || int64(CenterChunk.Y) < -MaxCenter || CenterChunk.Y > MaxCenter)
    {
        return false;
    }

    const int32 Radius = Settings.Radius;
    const int32 LodLimit = Settings.MaxVoxelSize > 0
        ? FMath::Min(int32(FMath::FloorLog2(uint32(Settings.MaxVoxelSize))) + 1, MaxLevelCount)
        : MaxLevelCount;
    int32 BandRadii[MaxLevelCount]{};
    constexpr int32 TileChunks = TileEdge / ChunkEdge;
    NumBands = 0;
    for (int32 Lod = 0; Lod < LodLimit; ++Lod)
    {
        int32 Base = bFullResolutionJoin ? JoinRingRadii[Lod] : RingRadii[Lod];
        if (bOverworldSave && Lod == 1)
        {
            Base = 32;
        }
        // A complete coarser tile must fit between adjacent ring edges, including after snapping.
        // Keep the original single-block join around the 12 real-time chunks at every quality.
        const int32 MinBand = Lod == 0 ? (bFullResolutionJoin ? JoinRingRadii[0] : 1)
            : BandRadii[Lod - 1] + (TileChunks << Lod);
        const int32 Target = FMath::Max(MinBand, (Base * Settings.DensityPercent + 50) / 100);
        const bool bOuterBand = Lod + 1 == LodLimit || Target + (TileChunks << (Lod + 1)) > Radius;
        BandRadii[NumBands++] = bOuterBand ? Radius : Target;
        if (bOuterBand) break;
    }
    RequestedBounds = FIntRect((CenterChunk - FIntPoint(Radius)) * ChunkEdge,
        (CenterChunk + FIntPoint(Radius)) * ChunkEdge);
    for (int32 Lod = 0; Lod < NumBands; ++Lod)
    {
        FBand& Band = Bands[Lod];
        Band.Bounds = GetBandBounds(CenterChunk, Lod, NumBands, BandRadii[Lod]);
        const int32 Span = TileEdge << Lod;
        const int32 Height = FMath::DivideAndRoundUp(WorldHeight, Span);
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
                if (Settings.bLimitLayoutMemory && Tiles.Num() + Height > LayoutCandidateTileLimit)
                {
                    bTileLimitReached = true;
                    return false;
                }
                const int32 Index = (Z - Band.Bounds.Min.Y) / Span * Band.Width + (X - Band.Bounds.Min.X) / Span;
                const int32 FirstTile = Tiles.Num();
                Band.FirstTiles[Index] = FirstTile;
                Stacks.Add({FirstTile, Height});
                for (int32 Y = 0; Y < Height; ++Y)
                {
                    FWorkingTile& Tile = Tiles.AddDefaulted_GetRef();
                    Tile.Key = {FIntVector(X / Span, Y, Z / Span), uint8(Lod)};
                    Tile.Origin = FIntVector(X, MinBlockY + Y * Span, Z);
                }
            }
        }
    }
    return true;
}

const FWorkingTile* FLayout::FindTile(const FIntVector& World) const
{
    if (World.Y < MinBlockY || World.Y >= MaxBlockY)
    {
        return nullptr;
    }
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
            return &Tiles[FirstTile + (World.Y - MinBlockY) / Span];
        }
    }
    return nullptr;
}

uint8 FLayout::Sample(const FIntVector& World) const
{
    const FWorkingTile* Tile = FindTile(World);
    return Tile ? Tile->GetOccupancy((World - Tile->Origin) / Tile->Key.GetVoxelSize()) : 0;
}

FBuildResult Build(FIntPoint CenterChunk, IVoxelSource& Source, const FBuildCancellation& Cancellation, FBuildSettings Settings)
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
    const bool bSaveWater = Source.UsesSaveWaterSurfaces();
    const bool bOverworldSave = bSaveWater && Source.UsesOverworldPresentation();
    while (!Layout.Schedule(CenterChunk, Source.NeedsFullResolutionJoin(), Settings, bOverworldSave))
    {
        if (Cancellation.IsCancelled())
        {
            Result.Error = TEXT("Clipmap request was cancelled.");
            return Result;
        }
        if (!Layout.bTileLimitReached || !Settings.ReduceDetail())
        {
            Result.Settings = Settings;
            Result.bMemoryBudgetExceeded = Layout.bTileLimitReached;
            Result.Error = Layout.bTileLimitReached ? TEXT("Clipmap tile count reached the memory budget.")
                : TEXT("Clipmap center is outside the supported block coordinate range.");
            return Result;
        }
        Layout = {};
    }
    Layout.bUseSaveWaterSurfaces = bSaveWater;
    Result.Settings = Settings;
    Result.OuterLod = Layout.NumBands - 1;
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_ReadSource);
        Source.SetParseWorkers(Settings.ShouldThrottleLoading() ? FMath::Min(Settings.ParseWorkers, 2) : Settings.ParseWorkers);
        if (!Source.BeginBuild([&Cancellation] { return Cancellation.IsCancelled(); }, Result.Error))
        {
            return Result;
        }
        FReadScratch Scratch;
        int64 WorkingBytes = int64(Layout.Tiles.GetAllocatedSize() + Scratch.Sums.GetAllocatedSize());
        for (const FTileStack& Stack : Layout.Stacks)
        {
            if (Cancellation.IsCancelled() || !ReadStack(Source, Stack, Layout, Scratch, Result, Cancellation))
            {
                Source.EndBuild();
                if (Result.Error.IsEmpty())
                {
                    Result.Error = TEXT("Clipmap source read failed or the request was cancelled.");
                }
                return Result;
            }
            if (Settings.bLimitLayoutMemory)
            {
                for (int32 Index = 0; Index < Stack.Height; ++Index)
                {
                    const FWorkingTile& Tile = Layout.Tiles[Stack.FirstTile + Index];
                    WorkingBytes += int64(Tile.Cells.GetAllocatedSize() + Tile.Occupancy.GetAllocatedSize());
                }
                if (WorkingBytes > LayoutBufferLimitBytes)
                {
                    Source.EndBuild();
                    Result.bMemoryBudgetExceeded = true;
                    Result.Error = TEXT("Clipmap voxel buffers reached the memory budget.");
                    return Result;
                }
            }
        }
        Result.Stats.Source = Source.EndBuild();
    }
    Result.SaveEdgeInnerChunks = BuildSaveEdgeDistance(Result.SaveEdgeDistance, Layout.RequestedBounds.Width() / ChunkEdge);
    if (!BuildMeshes(Layout, Result, Cancellation))
    {
        Result.Tiles.Reset();
        Result.Error = Result.bMemoryBudgetExceeded ? TEXT("Clipmap mesh buffers reached the memory budget.")
            : TEXT("Clipmap request was cancelled.");
    }
    Result.Stats.WorkerMs = (FPlatformTime::Seconds() - Start) * 1000.0;
    return Result;
}
}
