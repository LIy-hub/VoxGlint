#include "ClipmapStreamScheduler.h"

#include "Async/Async.h"
#include "HAL/PlatformTime.h"
#include "Misc/QueuedThreadPool.h"
#include "Misc/ScopeExit.h"
#include "PyramidLayoutCache.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace MinecraftVoxelClipmap
{
namespace
{
constexpr int32 IoBatchPages = 64;
constexpr int32 BootstrapIoBatchPages = 256;
constexpr int32 MaxBlockedPages = 1024;
constexpr int32 FineDuringBootstrap = 4;
constexpr int32 MeshWorkers = 6;
constexpr int32 MaxWaitingMeshes = 48;
constexpr int32 RetainedHalos = 256;
constexpr int64 CpuStagingLimit = 48 * 1024 * 1024;
constexpr int64 IoBatchLimit = 10 * 1024 * 1024;
constexpr int64 MeshScratchReserve = 3 * 1024 * 1024;
constexpr int64 IoLocalReserve = 6 * 1024 * 1024;
// Retained neighbors have no consumer that will free them while dispatch
// is stalled. A count limit alone can use up the entire next I/O allowance.
constexpr int64 HaloByteLimit = 12 * 1024 * 1024;
static_assert(HaloByteLimit + MeshWorkers * MeshScratchReserve + IoLocalReserve + IoBatchLimit <= CpuStagingLimit);
constexpr int64 DecodedCellBytes = TileCells * int64(sizeof(uint8));
constexpr int32 GroupSpanBlocks = TileEdge << (LevelCount - 1);
constexpr int32 GroupSpanChunks = GroupSpanBlocks / ChunkEdge;

TUniquePtr<FQueuedThreadPool> IoPool, MeshPool, PlanPool;
TAtomic<int64> ExternalStagingBytes{0};

int32 StreamFloorDiv(int32 Value, int32 Step)
{
    return Value / Step - (Value % Step < 0);
}

FIntPoint StreamFloorDiv(FIntPoint Point, int32 Step)
{
    return FIntPoint(StreamFloorDiv(Point.X, Step), StreamFloorDiv(Point.Y, Step));
}

FIntRect ClipRect(const FIntRect& A, const FIntRect& B)
{
    const FIntPoint Min(FMath::Max(A.Min.X, B.Min.X), FMath::Max(A.Min.Y, B.Min.Y));
    const FIntPoint Max(FMath::Min(A.Max.X, B.Max.X), FMath::Min(A.Max.Y, B.Max.Y));
    return Max.X > Min.X && Max.Y > Min.Y ? FIntRect(Min, Max) : FIntRect(0, 0, 0, 0);
}

FIntRect TileBounds(const FTileKey& Key)
{
    const int32 Span = TileEdge * Key.GetVoxelSize();
    const FIntPoint Min = FIntPoint(Key.Coordinate.X, Key.Coordinate.Z) * Span;
    return FIntRect(Min, Min + FIntPoint(Span));
}

FIntVector TileOrigin(const FTileKey& Key, int32 MinY)
{
    return Key.Coordinate * (TileEdge * Key.GetVoxelSize()) + FIntVector(0, MinY, 0);
}

FIntRect Expand(const FIntRect& Bounds, int32 By)
{
    return FIntRect(Bounds.Min - FIntPoint(By), Bounds.Max + FIntPoint(By));
}

FIntRect Union(const FIntRect& A, const FIntRect& B)
{
    if (!A.Width()) return B;
    if (!B.Width()) return A;
    return FIntRect(FIntPoint(FMath::Min(A.Min.X, B.Min.X), FMath::Min(A.Min.Y, B.Min.Y)),
        FIntPoint(FMath::Max(A.Max.X, B.Max.X), FMath::Max(A.Max.Y, B.Max.Y)));
}

FIntRect AlignedBounds(FIntPoint Center, int32 Radius, int32 Step)
{
    const FIntPoint Min = StreamFloorDiv(Center - FIntPoint(Radius), Step) * Step;
    const FIntPoint Max = StreamFloorDiv(Center + FIntPoint(Radius + Step - 1), Step) * Step;
    return FIntRect(Min * ChunkEdge, Max * ChunkEdge);
}

template <typename FVisit>
void VisitDifference(const FIntRect& Rect, const FIntRect& Subtract, FVisit&& Visit)
{
    if (!Rect.Width() || !Rect.Height()) return;
    const FIntRect Intersection = ClipRect(Rect, Subtract);
    const auto Rows = [&](int32 From, int32 To, int32 Min, int32 Max)
    {
        for (int32 Y = From; Y < To; ++Y)
            for (int32 X = Min; X < Max; ++X) Visit(FIntPoint(X, Y));
    };
    if (!Intersection.Width())
    {
        Rows(Rect.Min.Y, Rect.Max.Y, Rect.Min.X, Rect.Max.X);
        return;
    }
    Rows(Rect.Min.Y, Intersection.Min.Y, Rect.Min.X, Rect.Max.X);
    Rows(Intersection.Max.Y, Rect.Max.Y, Rect.Min.X, Rect.Max.X);
    Rows(Intersection.Min.Y, Intersection.Max.Y, Rect.Min.X, Intersection.Min.X);
    Rows(Intersection.Min.Y, Intersection.Max.Y, Intersection.Max.X, Rect.Max.X);
}

int64 GetWorkingBytes(const FWorkingTile& Tile)
{
    return Tile.GetOccupancyBytes()
        + Tile.Cells.GetAllocatedSize() + Tile.Quads.GetAllocatedSize();
}

using FPlanRef = TSharedPtr<const FClipmapStreamPlan, ESPMode::ThreadSafe>;

struct FStreamWork
{
    FClipmapPageKey Key;
    FClipmapPageTicket Ticket;
    FPlanRef Plan;
    uint64 Context = 0, ResidentContent = 0;
    bool bEarlyFine = false;
};

FIntPoint StreamRegion(const FTileKey& Key)
{
    return StreamFloorDiv(FIntPoint(Key.Coordinate.X, Key.Coordinate.Z),
        GroupSpanBlocks / (TileEdge * Key.GetVoxelSize()));
}

using FMissingRegions = TArray<FIntPoint, TInlineAllocator<4>>;

struct FRegionBlockedPage
{
    FStreamWork Work;
    FMissingRegions Regions;
};

struct FStreamMeshInput
{
    FStreamWork Work;
    FWorkingTile Primary;
    TArray<TSharedPtr<const FWorkingTile, ESPMode::ThreadSafe>, TInlineAllocator<32>> Neighbors;
    FString CacheFile;
    uint64 Content = 0;
    int64 Bytes = 0;
};

struct FStreamMeshOutput
{
    FClipmapStreamReady Page;
    int64 Peak = 0;
    bool bMemoryFailure = false;
};

struct FStreamMeshStaging
{
    TAtomic<int64> Bytes[MeshWorkers]{};
};

struct FStreamReadBatch
{
    TArray<FStreamMeshInput> Meshes;
    TArray<FClipmapStreamReady> Ready;
    TArray<FStreamWork> RegionsReady, Deferred, Retries, NeedsBake;
    TArray<FIntPoint> BootstrapRevalidation;
    FSourceStats Source;
    int64 CpuBytes = 0;
    int64 Peak = 0;
    int32 CacheHits = 0;
    bool bSourceFailure = false;
};

struct FStreamControl
{
    FSourceStats Source, PatchStats;
    TOptional<FClipmapStreamCoverage> Coverage;
    TArray<FIntPoint> Changed, FailedSaves;
    int64 Peak = 0;
    bool bSourceFailure = false, bPatched = false;
};

struct FStreamReader
{
    FStreamReader(TSharedRef<IVoxelSource, ESPMode::ThreadSafe> InSource, int32 InParseWorkers)
        : Source(MoveTemp(InSource)), ParseWorkers(FMath::Clamp(InParseWorkers, 1, 6)) {}
    ~FStreamReader() = default; // The source-owned store closes its handles on destruction.

    bool Start()
    {
        if (bOpen) return true;
        if (bStopped.Load()) return false;
        Source->SetPyramidCacheEnabled(true);
        Source->SetParseWorkers(ParseWorkers);
        FString Error;
        bOpen = Source->BeginBuild([this]
        {
            return bStopped.Load() || (Active && !Active->IsCurrent())
                || (BatchPosition && BatchPosition->Load() != BatchGeneration);
        }, Error);
        Pyramid = bOpen ? Source->GetPyramidSource() : nullptr;
        AccountingSource.Store(Pyramid);
        return Pyramid != nullptr;
    }

    bool Read(const FStreamWork& Work, FStreamReadBatch& Out, int64 BatchAllowance, bool bAllowBake,
        bool bUseBootstrapSnapshot)
    {
        if (!Work.Ticket.IsCurrent()) return true;
        Active = &Work.Ticket;
        ON_SCOPE_EXIT { Active = nullptr; };

        TArray<FTileKey, TInlineAllocator<64>> Dependencies;
        Dependencies.Add(Work.Key.Tile);
        Work.Plan->GetDependencies(Work.Key.Tile, Dependencies);
        int64 DecodeReserve = Dependencies.Num() * (DecodedCellBytes + sizeof(FWorkingTile))
            + TileCells * int64(sizeof(FCellMaterial)) * 2;
        if (Work.Plan->bSaveWater)
        {
            for (const FTileKey& Key : Dependencies)
            {
                if (Key.Lod > 0) DecodeReserve += TileCells;
            }
        }
        if (!Out.Meshes.IsEmpty() && Out.CpuBytes + DecodeReserve > BatchAllowance)
        {
            Out.Deferred.Add(Work);
            return true;
        }
        FXxHash64Builder Signature;
        Signature.Update(&Work.Context, sizeof(Work.Context));

        const bool bDeferredRegionBake = Pyramid->SupportsDeferredRegionBake();
        FMissingRegions Missing;
        const auto WaitForRegions = [&]
        {
            if (Work.bEarlyFine || Blocked.Num() >= MaxBlockedPages) Out.Deferred.Add(Work);
            else if (!bDeferredRegionBake) Out.NeedsBake.Add(Work);
            else Blocked.Add({Work, MoveTemp(Missing)});
            return true;
        };
        uint64 Stamp = 0;
        const auto Lookup = [&](const FTileKey& Key, bool& bGeometry, bool& bOpaque)
        {
            const EPyramidBrickLookup Result = Pyramid->QueryStreamBrick(Key, Stamp, bGeometry, bOpaque,
                bAllowBake && !bDeferredRegionBake, bUseBootstrapSnapshot && Work.Key.bCoarse);
            if (Result == EPyramidBrickLookup::NeedsBake) Missing.AddUnique(StreamRegion(Key));
            return Result;
        };
        bool bGeometry = false, bOpaque = false;
        const EPyramidBrickLookup Primary = Lookup(Work.Key.Tile, bGeometry, bOpaque);
        if (Primary == EPyramidBrickLookup::Unavailable) return false;
        if (Primary == EPyramidBrickLookup::NeedsBake && (!bDeferredRegionBake || Work.bEarlyFine)) return WaitForRegions();
        Signature.Update(&Stamp, sizeof(Stamp));
        const FIntVector Origin = TileOrigin(Work.Key.Tile, Work.Plan->MinY);
        const int32 Step = Work.Key.Tile.GetVoxelSize();
        const int32 Span = Step * TileEdge;
        bool bOccluded = bOpaque && Work.Plan->Requested.Contains(Expand(TileBounds(Work.Key.Tile), Step).Min)
            && Work.Plan->Requested.Contains(Expand(TileBounds(Work.Key.Tile), Step).Max - FIntPoint(1))
            && Origin.Y > Work.Plan->MinY && Origin.Y + Span < Work.Plan->MinY + Work.Plan->Height;
        TArray<uint64, TInlineAllocator<64>> DependencyStamps;
        if (bGeometry || Primary == EPyramidBrickLookup::NeedsBake)
        {
            for (int32 Index = 1; Index < Dependencies.Num(); ++Index)
            {
                if (Primary == EPyramidBrickLookup::NeedsBake && Missing.Contains(StreamRegion(Dependencies[Index]))) continue;
                bool bNeighborGeometry = false, bNeighborOpaque = false;
                const EPyramidBrickLookup Neighbor = Lookup(Dependencies[Index], bNeighborGeometry, bNeighborOpaque);
                if (Neighbor == EPyramidBrickLookup::Unavailable) return false;
                if (Neighbor == EPyramidBrickLookup::NeedsBake) continue;
                DependencyStamps.Add(Stamp);
                Signature.Update(&Stamp, sizeof(Stamp));
                bOccluded &= bNeighborOpaque;
            }
        }
        if (!Missing.IsEmpty()) return WaitForRegions();
        if (!Work.Ticket.IsCurrent()) return true;

        FClipmapStreamReady Page;
        Page.Key = Work.Key;
        Page.Ticket = Work.Ticket;
        Page.Mesh.Key = Work.Key.Tile;
        Page.Mesh.Origin = TileOrigin(Work.Key.Tile, Work.Plan->MinY);
        Page.ContentStamp = Signature.Finalize().Hash;
        Page.bSameContent = Work.ResidentContent != 0 && Work.ResidentContent == Page.ContentStamp;
        if (Page.bSameContent || !bGeometry || bOccluded)
        {
            Out.Ready.Add(MoveTemp(Page));
            return true;
        }

        const FIntVector At = Work.Key.Tile.Coordinate;
        const FIntPoint Region = StreamRegion(Work.Key.Tile);
        FString CacheFile = Pyramid->GetPyramidDirectory() / TEXT("stream-mesh")
            / FString::Printf(TEXT("r.%d.%d"), Region.X, Region.Y)
            / FString::Printf(TEXT("%d.%d.%d.%d.%d.vgtile"), Work.Key.Tile.Lod, At.X, At.Y, At.Z, int32(Work.Key.bCoarse));
        if (RestoreStreamTile(CacheFile, Page.ContentStamp, Page.Mesh))
        {
            ++Out.CacheHits;
            const int64 NewBytes = Page.GetAllocatedSize();
            if (Out.CpuBytes && Out.CpuBytes + NewBytes > BatchAllowance)
            {
                Out.Deferred.Add(Work);
                return true;
            }
            Out.CpuBytes += NewBytes;
            OwnedBytes.Store(Out.CpuBytes + Brick.Cells.GetAllocatedSize());
            Out.Ready.Add(MoveTemp(Page));
            return true;
        }

        if (!bAllowBake)
        {
            // Mesh cache absent or changed. Do not decode a halo in the fast, verified cache pass.
            Out.NeedsBake.Add(Work);
            return true;
        }
        FStreamMeshInput Input;
        Input.Work = Work;
        Input.Content = Page.ContentStamp;
        Input.CacheFile = MoveTemp(CacheFile);
        Input.Neighbors.Reserve(Dependencies.Num() - 1);
        FString Error;
        const auto Decode = [&](const FTileKey& Key, FWorkingTile& Tile, FIntRect Crop, bool bShade)
        {
            if (!Work.Ticket.IsCurrent()) return false;
            const EPyramidBrickLookup Result = Pyramid->ReadPreparedStreamBrick(Key, Brick, Error);
            if (Result == EPyramidBrickLookup::NeedsBake) Missing.AddUnique(StreamRegion(Key));
            if (Result != EPyramidBrickLookup::Ready) return false;
            Tile.Key = Key;
            Tile.Origin = TileOrigin(Key, Work.Plan->MinY);
            FBuildStats Discard;
            DecodePyramidBrick(Brick, Tile, Crop, bShade, true, Discard);
            return true;
        };
        if (!Decode(Work.Key.Tile, Input.Primary, Work.Plan->GetCrop(Work.Key.Tile), true))
            return !Missing.IsEmpty() && WaitForRegions();
        Input.Bytes = GetWorkingBytes(Input.Primary);
        for (int32 Index = 1; Index < Dependencies.Num(); ++Index)
        {
            const FTileKey& Key = Dependencies[Index];
            const FIntRect Crop = Work.Plan->GetCrop(Key);
            const uint64 NeighborStamp = DependencyStamps[Index - 1];
            FRetainedHalo* Retained = Halo.Find(Key);
            if (Retained && (Retained->Stamp != NeighborStamp || Retained->Crop != Crop))
            {
                ReleaseHalo(Key);
                Retained = nullptr;
            }
            if (!Retained)
            {
                const auto Neighbor = MakeShared<FWorkingTile, ESPMode::ThreadSafe>();
                if (!Decode(Key, *Neighbor, Crop, false)) return !Missing.IsEmpty() && WaitForRegions();
                const int64 Size = GetWorkingBytes(*Neighbor) + sizeof(FWorkingTile);
                if (Size > HaloByteLimit)
                {
                    Input.Neighbors.Add(Neighbor);
                    Input.Bytes += Size;
                    OwnedBytes.Store(Out.CpuBytes + Input.Bytes + Brick.Cells.GetAllocatedSize());
                    continue;
                }
                while (Halo.Num() >= RetainedHalos || CachedHaloBytes.Load() + Size > HaloByteLimit)
                {
                    FTileKey Oldest;
                    uint64 FirstUse = MAX_uint64;
                    for (const auto& Candidate : Halo)
                    {
                        if (Candidate.Value.LastUse >= FirstUse) continue;
                        Oldest = Candidate.Key;
                        FirstUse = Candidate.Value.LastUse;
                    }
                    ReleaseHalo(Oldest);
                }
                Retained = &Halo.Add(Key, {Neighbor, Crop, NeighborStamp, Size, 0});
                CachedHaloBytes.AddExchange(Size);
            }
            Retained->LastUse = ++HaloUse;
            Input.Neighbors.Add(Retained->Tile);
            Input.Bytes += Retained->Bytes;
            OwnedBytes.Store(Out.CpuBytes + Input.Bytes + Brick.Cells.GetAllocatedSize());
        }
        Input.Bytes += Input.Neighbors.GetAllocatedSize() + Input.CacheFile.GetAllocatedSize();
        Out.CpuBytes += Input.Bytes;
        Out.Peak = FMath::Max(Out.Peak, Out.CpuBytes + int64(Brick.Cells.GetAllocatedSize()));
        Out.Meshes.Add(MoveTemp(Input));
        return true;
    }

    void PrepareBlockedRegions(FStreamReadBatch& Out, int64 ScratchBudget, int64 JobBytes, int32 Lanes, bool bCoarseFirst)
    {
        TArray<FTileKey, TInlineAllocator<64>> Requests;
        TSet<FIntPoint> Seen;
        for (bool bCoarse : {true, false})
        {
            for (const FRegionBlockedPage& Page : Blocked)
            {
                if (Page.Work.Key.bCoarse != bCoarse || !Page.Work.Ticket.IsCurrent()) continue;
                for (const FIntPoint At : Page.Regions)
                {
                    if (Seen.Contains(At)) continue;
                    Seen.Add(At);
                    Requests.Add({FIntVector(At.X, 0, At.Y), uint8(LevelCount - 1)});
                }
            }
            // Only expand the cold queue to fine requests when coarse dependencies are clear.
            if (bCoarseFirst && !Requests.IsEmpty()) break;
        }
        if (Requests.IsEmpty()) return;
        const int64 Working = JobBytes + Brick.Cells.GetAllocatedSize() + Requests.GetAllocatedSize() + Seen.GetAllocatedSize()
            + Out.Deferred.GetAllocatedSize() + Out.Retries.GetAllocatedSize() + Out.NeedsBake.GetAllocatedSize();
        OwnedBytes.Store(Working);
        int64 Reserved = 0;
        const int64 Queued = BlockedMemory();
        BlockedBytes.Store(Queued);
        const TArray<FIntPoint> Prepared = Pyramid->PrepareStreamRegionBatch(Requests, Lanes,
            ScratchBudget - Working - Queued - CachedHaloBytes.Load(), &Reserved);
        Out.Peak = FMath::Max(Out.Peak, Working + Reserved + Queued + CachedHaloBytes.Load());
        Blocked.RemoveAll([&](FRegionBlockedPage& Page)
        {
            if (!Page.Work.Ticket.IsCurrent()) return true;
            for (const FIntPoint At : Prepared) Page.Regions.RemoveSingleSwap(At, EAllowShrinking::No);
            if (!Page.Regions.IsEmpty()) return false;
            Out.RegionsReady.Add(MoveTemp(Page.Work));
            return true;
        });
    }

    int64 BlockedMemory() const
    {
        int64 Bytes = Blocked.GetAllocatedSize();
        for (const FRegionBlockedPage& Page : Blocked) Bytes += Page.Regions.GetAllocatedSize();
        return Bytes;
    }

    FStreamReadBatch ReadBatch(TArray<FStreamWork> Jobs, FStreamGeneration Position, uint64 Generation,
        int64 BatchAllowance, int64 RegionScratchBudget, bool bAllowBake, bool bHighThroughput,
        bool bUseBootstrapSnapshot, bool bCoarseFirst)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_StreamIO);
        FStreamReadBatch Out;
        const int64 JobBytes = Jobs.GetAllocatedSize();
        OwnedBytes.Store(JobBytes + Brick.Cells.GetAllocatedSize());
        if (!Start())
        {
            Out.bSourceFailure = !bStopped.Load();
            Out.Retries = MoveTemp(Jobs);
            return Out;
        }
        BatchPosition = MoveTemp(Position);
        BatchGeneration = Generation;
        ON_SCOPE_EXIT { BatchPosition.Reset(); };
        Blocked.RemoveAll([](const FRegionBlockedPage& Page) { return !Page.Work.Ticket.IsCurrent(); });
        // A region bake can take seconds. Drain a bounded run of usable pages
        // after a bake instead of putting the next cold batch in front of them.
        const bool bPrepareFirst = bAllowBake && !Blocked.IsEmpty() && WarmBatches >= 24;
        const int32 Lanes = bHighThroughput && Pyramid->GetHeight() <= 384
            ? FMath::Clamp(FMath::Max(ParseWorkers, 4), 1, 6)
            : FMath::Clamp(ParseWorkers, 1, 2);
        if (bPrepareFirst) PrepareBlockedRegions(Out, RegionScratchBudget, JobBytes, Lanes, bCoarseFirst);
        const double WorkStart = FPlatformTime::Seconds();
        for (FStreamWork& Work : Jobs)
        {
            if (!Work.Ticket.IsCurrent()) continue;
            const bool bHasResults = !Out.Meshes.IsEmpty() || !Out.Ready.IsEmpty();
            if ((!bHighThroughput && bHasResults && FPlatformTime::Seconds() - WorkStart >= 0.010)
                || Out.CpuBytes >= BatchAllowance || Out.Meshes.Num() >= MaxWaitingMeshes)
            {
                Out.Deferred.Add(MoveTemp(Work));
                continue;
            }
            if (!Read(Work, Out, BatchAllowance, bAllowBake, bUseBootstrapSnapshot) && Work.Ticket.IsCurrent())
            {
                Out.bSourceFailure = true;
                Out.Retries.Add(MoveTemp(Work));
            }
        }
        if (bAllowBake && !bPrepareFirst && Out.Meshes.IsEmpty() && Out.Ready.IsEmpty() && !Blocked.IsEmpty())
            PrepareBlockedRegions(Out, RegionScratchBudget, JobBytes, Lanes, bCoarseFirst);
        WarmBatches = (bPrepareFirst || Blocked.IsEmpty() || (Out.Meshes.IsEmpty() && Out.Ready.IsEmpty()))
            ? 0 : WarmBatches + 1;
        int32 WaitingCoarse = 0;
        for (const FRegionBlockedPage& Page : Blocked)
            WaitingCoarse += Page.Work.Key.bCoarse;
        const int64 QueueBytes = BlockedMemory();
        BlockedBytes.Store(QueueBytes);
        BlockedPages.Store(Blocked.Num());
        BlockedCoarsePages.Store(WaitingCoarse);
        Out.BootstrapRevalidation = Pyramid->TakeBootstrapRevalidation();
        Out.Source = Pyramid->GetStreamingStats();
        const int64 ResultBytes = Out.RegionsReady.GetAllocatedSize() + Out.Deferred.GetAllocatedSize()
            + Out.Retries.GetAllocatedSize() + Out.NeedsBake.GetAllocatedSize() + Out.BootstrapRevalidation.GetAllocatedSize();
        OwnedBytes.Store(Out.CpuBytes + Brick.Cells.GetAllocatedSize() + ResultBytes);
        Out.Peak = FMath::Max(Out.Peak, OwnedBytes.Load() + JobBytes + QueueBytes + CachedHaloBytes.Load());
        return Out;
    }

    void ReleaseHalo(FTileKey Key)
    {
        if (FRetainedHalo* Entry = Halo.Find(Key)) CachedHaloBytes.AddExchange(-Entry->Bytes);
        Halo.Remove(Key);
    }

    FStreamControl Control(FPlanRef Plan, TArray<FIntPoint> Saves, bool bRescanCoverage)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_StreamCoverageAndSaves);
        FStreamControl Out;
        if (!Start())
        {
            Out.bSourceFailure = !bStopped.Load();
            Out.FailedSaves = MoveTemp(Saves);
            return Out;
        }
        bool bCoverageChanged = false;
        if (!Saves.IsEmpty())
        {
            Out.bPatched = true;
            const FSourceStats Before = Pyramid->GetStreamingStats();
            Pyramid->PatchStreamingColumns(Saves, Out.Changed, Out.FailedSaves, bCoverageChanged);
            Out.bSourceFailure = !Out.FailedSaves.IsEmpty();
            const FSourceStats After = Pyramid->GetStreamingStats();
            Out.PatchStats = After;
            Out.PatchStats.McaDecompressions -= Before.McaDecompressions;
            Out.PatchStats.PyramidRegionsPatched -= Before.PyramidRegionsPatched;
            Out.PatchStats.PyramidBricksBaked -= Before.PyramidBricksBaked;
        }
        if (Plan && !bStopped.Load() && (bCoverageChanged || bRescanCoverage))
        {
            const FIntRect Bounds(Plan->Requested.Min / ChunkEdge, Plan->Requested.Max / ChunkEdge);
            FClipmapStreamCoverage Coverage;
            Coverage.Requested = Plan->Requested;
            if (Source->UsesOverworldPresentation()) Coverage.Distance.SetNumZeroed(Bounds.Width() * Bounds.Height());
            Pyramid->VisitStreamingColumns(Bounds, [&](FIntPoint Column, bool bAvailable)
            {
                if (bAvailable) ++Coverage.AvailableColumns.FindOrAdd(StreamFloorDiv(Column, GroupSpanChunks));
                if (bAvailable && !Coverage.Distance.IsEmpty())
                {
                    const FIntPoint Local = Column - Bounds.Min;
                    Coverage.Distance[Local.Y * Bounds.Width() + Local.X] = 8;
                }
            });
            Coverage.Source = Pyramid->GetStreamingStats();
            Out.Peak = Coverage.Distance.GetAllocatedSize();
            OwnedBytes.Store(Out.Peak);
            if (!Coverage.Distance.IsEmpty())
            {
                int64 Scratch = 0;
                Coverage.InnerChunks = MakeSaveEdgeDistance(Coverage.Distance, Bounds.Width(), Scratch);
                Out.Peak += Scratch;
            }
            OwnedBytes.Store(Coverage.Distance.GetAllocatedSize() + Coverage.AvailableColumns.GetAllocatedSize());
            Out.Coverage = MoveTemp(Coverage);
        }
        Out.Source = Pyramid->GetStreamingStats();
        return Out;
    }

    const TSharedRef<IVoxelSource, ESPMode::ThreadSafe> Source;
    const int32 ParseWorkers = 2;
    TAtomic<bool> bStopped{false};
    TAtomic<IPyramidVoxelSource*> AccountingSource{nullptr}; // Underlying source outlives its worker and the GT reader.
    TAtomic<int64> OwnedBytes{0}; // Decoded and finished I/O buffers remain owned until the GT consumes the future.
    TAtomic<int64> BlockedBytes{0};
    TAtomic<int32> BlockedPages{0}, BlockedCoarsePages{0};
    TArray<FRegionBlockedPage> Blocked;
    int32 WarmBatches = 0;
    const FClipmapPageTicket* Active = nullptr; // I/O worker exclusively owns this pointer and the source session.
    FStreamGeneration BatchPosition;
    uint64 BatchGeneration = 0;
    struct FRetainedHalo
    {
        TSharedPtr<const FWorkingTile, ESPMode::ThreadSafe> Tile;
        FIntRect Crop;
        uint64 Stamp;
        int64 Bytes;
        uint64 LastUse;
    };
    TMap<FTileKey, FRetainedHalo> Halo;
    uint64 HaloUse = 0;
    TAtomic<int64> CachedHaloBytes{0};
    IPyramidVoxelSource* Pyramid = nullptr;
    FPyramidBrick Brick;
    bool bOpen = false;
};

FStreamMeshOutput BuildStreamMesh(FStreamMeshInput Input, FBuildSettings Settings, TAtomic<int64>& LiveBytes)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_StreamMesh);
    FStreamMeshOutput Out;
    Out.Page.Key = Input.Work.Key;
    Out.Page.Ticket = Input.Work.Ticket;
    Out.Page.ContentStamp = Input.Content;
    if (!Input.Work.Ticket.IsCurrent()) return Out;

    FLayout Layout;
    Layout.MinY = Input.Work.Plan->MinY;
    Layout.Height = Input.Work.Plan->Height;
    Layout.bUseSaveWaterSurfaces = Input.Work.Plan->bSaveWater;
    Layout.bHasSky = Input.Work.Plan->bHasSky;
    TMap<FTileKey, const FWorkingTile*> Samples;
    Samples.Reserve(Input.Neighbors.Num() + 1);
    Samples.Add(Input.Primary.Key, &Input.Primary);
    for (const auto& Tile : Input.Neighbors) Samples.Add(Tile->Key, Tile.Get());
    Layout.FindStreamTile = [&Samples, Plan = Input.Work.Plan](const FIntVector& World)
    {
        const TOptional<FTileKey> Key = Plan->Find(World);
        return Key ? Samples.FindRef(*Key) : nullptr;
    };

    FBuildResult Built;
    Built.Settings = Settings;
    FBuildMemoryTracker Memory{Built};
    Memory.LiveBytes = &LiveBytes;
    Memory.Bytes.CandidateBytes = Input.Neighbors.GetAllocatedSize() + Samples.GetAllocatedSize();
    Memory.Bytes.TileMaterialBytes = Input.Primary.Cells.GetAllocatedSize();
    Memory.Bytes.TileOccupancyBytes = Input.Primary.GetOccupancyBytes();
    for (const auto& Tile : Input.Neighbors)
        Memory.Bytes.TileOccupancyBytes += Tile->GetOccupancyBytes();
    FMeshScratch Scratch;
    Out.Page.Mesh.Key = Input.Work.Key.Tile;
    Out.Page.Mesh.Origin = Input.Primary.Origin;
    if (!MeshTile(Layout, Input.Primary, Scratch, Memory))
    {
        Out.bMemoryFailure = true;
        return Out;
    }
    if (!Built.Tiles.IsEmpty()) Out.Page.Mesh = MoveTemp(Built.Tiles[0]);
    Out.Peak = Built.Stats.StagingMemoryBytes;
    const int64 MaxPageBytes = Settings.Policy == ELodExecutionPolicy::StrictCaptureMode ? 4 * 1024 * 1024 : 2 * 1024 * 1024;
    if (Out.Page.Mesh.Packed && Out.Page.Mesh.Packed->GetGpuBytes() > MaxPageBytes)
    {
        Out.bMemoryFailure = true;
        return Out;
    }
    if (!Input.Work.Ticket.IsCurrent()) return Out;
    SaveStreamTile(Input.CacheFile, Input.Content, Out.Page.Mesh, [&] { return Input.Work.Ticket.IsCurrent(); });
    return Out;
}
}

int32 FToroidalRingPageTable::PositiveMod(int32 Coordinate, int32 Modulus)
{
    check(Modulus > 0);
    return ((Coordinate % Modulus) + Modulus) % Modulus;
}

int32 FToroidalRingPageTable::Snap(int32 Camera, int32 Step, int32 Previous, double Hysteresis)
{
    if (FMath::Abs(int64(Camera) - Previous) <= Step * Hysteresis) return Previous;
    return StreamFloorDiv(Camera + Step / 2, Step) * Step;
}

void FToroidalRingPageTable::Initialize(int32 InGridDim)
{
    check(InGridDim > 0 && Slots.IsEmpty());
    GridDim = InGridDim;
    Slots.SetNum(GridDim * GridDim);
    Occupants.Init(FIntPoint(MAX_int32), Slots.Num());
}

int32 FToroidalRingPageTable::GetSlotIndex(FIntPoint At) const
{
    return PositiveMod(At.Y, GridDim) * GridDim + PositiveMod(At.X, GridDim);
}

FStreamGeneration FToroidalRingPageTable::GetSlot(FIntPoint At) const
{
    FStreamGeneration& Generation = Slots[GetSlotIndex(At)];
    if (!Generation) Generation = MakeShared<TAtomic<uint64>, ESPMode::ThreadSafe>(1);
    return Generation;
}

FStreamGeneration FToroidalRingPageTable::ClaimSlot(FIntPoint At)
{
    FIntPoint& Occupant = Occupants[GetSlotIndex(At)];
    FStreamGeneration Generation = GetSlot(At);
    if (Occupant != At)
    {
        Occupant = At;
        Generation->IncrementExchange();
    }
    return Generation;
}

int32 FToroidalRingPageTable::SetBounds(const FIntRect& InBounds, bool bAdvanceLeavingSlots)
{
    check(InBounds.Width() <= GridDim && InBounds.Height() <= GridDim);
    if (InBounds == Bounds) return Bounds.Area();
    if (bAdvanceLeavingSlots) VisitDifference(Bounds, InBounds, [&](FIntPoint At) { GetSlot(At)->IncrementExchange(); });
    const int32 Kept = ClipRect(Bounds, InBounds).Area();
    Bounds = InBounds;
    return Kept;
}

void FToroidalRingPageTable::Invalidate()
{
    VisitDifference(Bounds, FIntRect(0, 0, 0, 0), [&](FIntPoint At) { GetSlot(At)->IncrementExchange(); });
    Bounds = FIntRect(0, 0, 0, 0);
}

FIntRect FClipmapStreamPlan::GetCrop(const FTileKey& Key) const
{
    return ClipRect(Requested, TileBounds(Key));
}

bool FClipmapStreamPlan::Includes(const FTileKey& Key) const
{
    if (Key.Lod < FirstLod || Key.Lod > OuterLod || GetCrop(Key).Area() == 0) return false;
    const FIntPoint Min = TileBounds(Key).Min;
    return Bands[Key.Lod].Contains(Min) && (Key.Lod == FirstLod || !Bands[Key.Lod - 1].Contains(Min));
}

TOptional<FTileKey> FClipmapStreamPlan::Find(const FIntVector& World) const
{
    if (World.Y < MinY || World.Y >= MinY + Height || !Requested.Contains(FIntPoint(World.X, World.Z))) return {};
    for (int32 Lod = FirstLod; Lod <= OuterLod; ++Lod)
    {
        if (!Bands[Lod].Contains(FIntPoint(World.X, World.Z))) continue;
        const int32 Span = TileEdge << Lod;
        return FTileKey{FIntVector(StreamFloorDiv(World.X, Span), (World.Y - MinY) / Span, StreamFloorDiv(World.Z, Span)), uint8(Lod)};
    }
    return {};
}

uint64 FClipmapStreamPlan::GetContext(const FTileKey& Key) const
{
    const FIntRect Footprint = Expand(TileBounds(Key), Key.GetVoxelSize());
    FXxHash64Builder Signature;
    Signature.Update(&MinY, sizeof(MinY));
    Signature.Update(&Height, sizeof(Height));
    Signature.Update(&bSaveWater, sizeof(bSaveWater));
    // Distinct from slot and region generations. Only a change within this tile's sampling halo invalidates it.
    const FIntRect Crop = ClipRect(Footprint, Requested);
    Signature.Update(&Crop, sizeof(Crop));
    for (int32 Lod = FirstLod; Lod <= OuterLod; ++Lod)
    {
        const FIntRect Neighbor = ClipRect(Footprint, Bands[Lod]);
        if (!Neighbor.Area()) continue;
        Signature.Update(&Lod, sizeof(Lod));
        Signature.Update(&Neighbor, sizeof(Neighbor));
        if (Neighbor == Footprint) break;
    }
    return Signature.Finalize().Hash;
}

void FClipmapStreamPlan::GetDependencies(const FTileKey& Key, TArray<FTileKey, TInlineAllocator<64>>& Out) const
{
    const int32 Step = Key.GetVoxelSize();
    const FIntRect Footprint = ClipRect(Expand(TileBounds(Key), Step), Requested);
    const int32 Y = Key.Coordinate.Y * TileEdge * Step;
    for (int32 Lod = FirstLod; Lod <= OuterLod; ++Lod)
    {
        const FIntRect Coverage = ClipRect(Footprint, Bands[Lod]);
        if (!Coverage.Area()) continue;
        const int32 Span = TileEdge << Lod;
        const int32 Y0 = FMath::Max(0, Y - Step) / Span;
        const int32 Y1 = FMath::Min(Height - 1, Y + TileEdge * Step + Step - 1) / Span;
        for (int32 Z = StreamFloorDiv(Coverage.Min.Y, Span); Z <= StreamFloorDiv(Coverage.Max.Y - 1, Span); ++Z)
        {
            for (int32 X = StreamFloorDiv(Coverage.Min.X, Span); X <= StreamFloorDiv(Coverage.Max.X - 1, Span); ++X)
            {
                if (Lod > FirstLod && Bands[Lod - 1].Contains(FIntPoint(X, Z) * Span)) continue;
                for (int32 Layer = Y0; Layer <= Y1; ++Layer)
                {
                    const FTileKey Other{FIntVector(X, Layer, Z), uint8(Lod)};
                    if (!(Other == Key)) Out.Add(Other);
                }
            }
        }
    }
}

static bool IsClipmapBoundsInView(const FBox& Bounds, const FClipmapStreamView& View)
{
    const FVector Extent = Bounds.GetExtent();
    const FVector Relative = Bounds.GetCenter() - View.Position;
    // For an axis-aligned brick, each view plane can reject it using one support point.
    const auto IntersectsPlane = [&](const FVector& Normal)
    {
        return FVector::DotProduct(Relative, Normal) + FVector::DotProduct(Normal.GetAbs(), Extent) >= 0.0;
    };
    const FVector X = View.Direction * View.TanHorizontalHalfFov;
    const FVector Y = View.Direction * View.TanVerticalHalfFov;
    return IntersectsPlane(View.Direction) && IntersectsPlane(X + View.Right) && IntersectsPlane(X - View.Right)
        && IntersectsPlane(Y + View.Up) && IntersectsPlane(Y - View.Up);
}

static FBox GetStreamBrickBounds(const FTileKey& Key, const FClipmapStreamView& View)
{
    const FVector Origin(TileOrigin(Key, View.MinY));
    return FBox(Origin, Origin + FVector(TileEdge * Key.GetVoxelSize()));
}

bool IsClipmapPageInView(const FTileKey& Key, const FClipmapStreamView& View)
{
    return IsClipmapBoundsInView(GetStreamBrickBounds(Key, View), View);
}

double ScoreClipmapPageBounds(const FBox& Bounds, const FClipmapStreamView& View, bool bBootstrapCoarse)
{
    const FVector ToPage = Bounds.GetCenter() - View.Position;
    const FVector Direction = ToPage.GetSafeNormal();
    const FVector Velocity = View.Velocity.GetSafeNormal();
    // Measure true horizontal radial distance in blocks from the camera to the closest
    // point on this tile's 2D footprint so pages stream strictly from center outward.
    const double Dx = FMath::Max3(0.0, Bounds.Min.X - View.Position.X, View.Position.X - Bounds.Max.X);
    const double Dz = FMath::Max3(0.0, Bounds.Min.Z - View.Position.Z, View.Position.Z - Bounds.Max.Z);
    const double RadialBlocks = FMath::Sqrt(Dx * Dx + Dz * Dz);
    const double RadialScore = 4000.0 / (RadialBlocks / 64.0 + 1.0);
    const double ViewScore = 400.0 * int32(IsClipmapBoundsInView(Bounds, View));
    const double MotionScore = 150.0 * FMath::Max(0.0, FVector::DotProduct(Velocity, Direction));
    // At equal X/Z a high camera used to drain empty sky layers first.
    // Prioritize both sides of sea level and the visible hillside above it.
    const double SurfaceDistance = FMath::Max3(0.0, Bounds.Min.Y - 64.0, 64.0 - Bounds.Max.Y);
    const double SurfaceScore = 320.0 / (1.0 + SurfaceDistance / 32.0);
    return (bBootstrapCoarse ? 10000.0 : 0.0) + RadialScore + ViewScore + MotionScore + SurfaceScore;
}

double ScoreClipmapPage(const FClipmapPageKey& Key, const FClipmapStreamView& View, bool bBootstrap)
{
    return ScoreClipmapPageBounds(GetStreamBrickBounds(Key.Tile, View), View, bBootstrap && Key.bCoarse);
}

FClipmapPressure::EDecision FClipmapPressure::Observe(double Now, bool bPressure, bool bHeadroom, ELodExecutionPolicy Policy)
{
    if (bPressure)
    {
        HeadroomSince = -1.0;
        if (Policy == ELodExecutionPolicy::StrictCaptureMode) return EDecision::Reject;
        if (PressureSince < 0.0) PressureSince = Now;
        if (Now - PressureSince >= 2.0)
        {
            PressureSince = Now;
            return EDecision::Reduce;
        }
        return EDecision::None;
    }
    PressureSince = -1.0;
    if (!bHeadroom || Policy == ELodExecutionPolicy::StrictCaptureMode)
    {
        HeadroomSince = -1.0;
        return EDecision::None;
    }
    if (HeadroomSince < 0.0) HeadroomSince = Now;
    if (Now - HeadroomSince < 8.0) return EDecision::None;
    HeadroomSince = Now;
    return EDecision::Restore;
}


struct FClipmapStreamScheduler::FState
{
    struct FPage
    {
        FStreamWork Work;
        bool bQueued = false, bResident = false, bCurrent = false, bGeometry = false, bNeedsBootstrapBake = false;
        double RetryAt = 0.0;
    };

    // Shard the GT index so incremental inserts never rehash the entire 512-chunk layout at once.
    class FPageIndex
    {
    public:
        FPage* Find(const FClipmapPageKey& Key) { return Bucket(Key).Find(Key); }
        const FPage* Find(const FClipmapPageKey& Key) const { return Buckets[Index(Key)].Find(Key); }
        FPage& FindChecked(const FClipmapPageKey& Key) { return Bucket(Key).FindChecked(Key); }
        FPage& Add(const FClipmapPageKey& Key) { return Bucket(Key).Add(Key); }
        void Remove(const FClipmapPageKey& Key) { Bucket(Key).Remove(Key); }

    private:
        TMap<FClipmapPageKey, FPage>& Bucket(const FClipmapPageKey& Key)
        {
            return Buckets[Index(Key)];
        }

        static uint32 Index(const FClipmapPageKey& Key) { return GetTypeHash(Key) & 63u; }
        TMap<FClipmapPageKey, FPage> Buckets[64];
    };

    FState(TSharedRef<IVoxelSource, ESPMode::ThreadSafe> Source, uint64 WorldEpoch, FBuildSettings InSettings)
        : Reader(MakeShared<FStreamReader, ESPMode::ThreadSafe>(MoveTemp(Source), InSettings.ParseWorkers)),
          Epoch(MakeShared<TAtomic<uint64>, ESPMode::ThreadSafe>(WorldEpoch)),
          Position(MakeShared<TAtomic<uint64>, ESPMode::ThreadSafe>(1)), Settings(InSettings)
    {
        Settings.Radius = NormalizeRadius(Settings.Radius);
        Settings.DensityPercent = FMath::Clamp(Settings.DensityPercent, 50, 200);
        Settings.MaxVoxelSize = Settings.MaxVoxelSize > 0 ? FMath::Min(Settings.MaxVoxelSize, 1 << (LevelCount - 1))
            : 1 << (LevelCount - 1);
        IPyramidVoxelSource* Pyramid = Reader->Source->GetPyramidSource();
        check(Pyramid);
        MinY = Pyramid->GetMinY();
        Height = Pyramid->GetHeight();
        GetClipmapBandRadii(Settings, Reader->Source->NeedsFullResolutionJoin(), Reader->Source->UsesOverworldPresentation(), Radii);
        for (int32 Lod = 0; Lod < LevelCount; ++Lod)
        {
            const int32 Span = (TileEdge / ChunkEdge) << Lod;
            const int32 Radius = Lod < Radii.Num() ? Radii[Lod] : 0;
            const int32 CoarseRadius = Lod == 3 ? FMath::Min(64, Settings.Radius) : Lod == 4 ? Settings.Radius : 0;
            Rings[Lod].Initialize(FMath::DivideAndRoundUp(2 * FMath::Max(Radius, CoarseRadius), Span) + 8);
        }
    }

    struct FPlannedPage
    {
        FClipmapPageKey Key;
        uint64 Context;
        double Score;
    };

    struct FPreparedPlan
    {
        FPlanRef Final, Coarse;
        FClipmapStreamGroupPlans Groups;
        TArray<FPlannedPage> Ordered;
        TArray<int32> LodOrder[LevelCount];
        TSet<FClipmapPageKey> Keys;
        uint64 Revision = 0, PositionGeneration = 0;
        int32 CoarsePages = 0;
    };

    struct FRankOrder
    {
        TArray<int32> Order;
        TArray<int32> LodOrder[LevelCount];
    };

    using FPreparedRef = TSharedPtr<FPreparedPlan, ESPMode::ThreadSafe>;

    void Queue(FPage& Page, double At)
    {
        PendingIo += !Page.bQueued;
        Page.bQueued = true;
        Page.RetryAt = At;
        RetryQueue.Add(Page.Work.Key);
    }

    void Invalidate(FPage& Page)
    {
        if (!Page.bCurrent) ++Stats.Cancelled;
        Page.Work.Ticket.Revision->IncrementExchange();
    }

    void ChangeUnready(const FTileKey& Tile, int32 Delta)
    {
        const FIntPoint At = StreamRegion(Tile);
        int32& Count = UnreadyByRegion.FindOrAdd(At);
        Count += Delta;
        check(Count >= 0);
        if (!Count) UnreadyByRegion.Remove(At);
    }

    void ResetDone(FPage& Page)
    {
        Invalidate(Page);
        Page.Work.Ticket.PageRevision = Page.Work.Ticket.Revision->Load();
        if (!Page.Work.Key.bCoarse && Page.bCurrent)
        {
            --Stats.ReadyFinalPages;
            ChangeUnready(Page.Work.Key.Tile, 1);
        }
        Page.bCurrent = false;
        Queue(Page, 0.0);
    }

    void RemovePage(const FClipmapPageKey& Key)
    {
        FPage* Page = Pages.Find(Key);
        if (!Page) return;
        Invalidate(*Page);
        PendingIo -= Page->bQueued;
        if (Key.bCoarse)
        {
            --Stats.CoarsePages;
            Stats.ReadyCoarsePages -= Page->bResident;
        }
        else
        {
            --Stats.FinalPages;
            Stats.ReadyFinalPages -= Page->bCurrent;
            if (!Page->bCurrent) ChangeUnready(Key.Tile, -1);
        }
        GeometryPages -= Page->bGeometry;
        DirtyPages.Remove(Key);
        Pages.Remove(Key);
    }

    void SetPlans(FPlanRef InFinal, FPlanRef InCoarse)
    {
        if (!Final || bTeleportOrStartup || Final->Requested != InFinal->Requested)
        {
            bNeedCoverage = true;
            Coverage.Reset();
        }
        Final = MoveTemp(InFinal);
        Coarse = MoveTemp(InCoarse);
        ++RequestedPlanRevision;
    }

    static FPreparedRef PreparePlan(FPlanRef Fine, FPlanRef Bootstrap, const FClipmapStreamView& View,
        uint64 Revision, FStreamGeneration At, uint64 AtGeneration)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_PlanAndRankWorker);
        FPreparedRef Result = MakeShared<FPreparedPlan, ESPMode::ThreadSafe>();
        Result->Final = Fine;
        Result->Coarse = Bootstrap;
        Result->Revision = Revision;
        Result->PositionGeneration = AtGeneration;
        for (bool bCoarse : {true, false})
        {
            const FPlanRef& Plan = bCoarse ? Bootstrap : Fine;
            for (int32 Lod = Plan->FirstLod; Lod <= Plan->OuterLod; ++Lod)
            {
                const int32 Span = TileEdge << Lod;
                const FIntRect Bounds = Plan->Bands[Lod];
                const int32 Layers = FMath::DivideAndRoundUp(Plan->Height, Span);
                for (int32 Z = Bounds.Min.Y; Z < Bounds.Max.Y; Z += Span)
                {
                    if (At->Load() != AtGeneration) return {};
                    for (int32 X = Bounds.Min.X; X < Bounds.Max.X; X += Span)
                    {
                        const FTileKey Base{FIntVector(X / Span, 0, Z / Span), uint8(Lod)};
                        if (!Plan->Includes(Base)) continue;
                        auto& Group = Result->Groups.FindOrAdd(StreamFloorDiv(FIntPoint(X, Z), GroupSpanBlocks));
                        for (int32 Y = 0; Y < Layers; ++Y)
                        {
                            const FClipmapPageKey Key{{FIntVector(Base.Coordinate.X, Y, Base.Coordinate.Z), uint8(Lod)}, bCoarse};
                            Result->Ordered.Add({Key, Plan->GetContext(Key.Tile), ScoreClipmapPage(Key, View, true)});
                            Result->Keys.Add(Key);
                            (bCoarse ? Group.Coarse : Group.Final).Add(Key);
                        }
                    }
                }
            }
            if (bCoarse) Result->CoarsePages = Result->Ordered.Num();
        }
        Result->Ordered.Sort([](const FPlannedPage& A, const FPlannedPage& B)
        {
            if (A.Key.bCoarse != B.Key.bCoarse) return A.Key.bCoarse;
            if (A.Score != B.Score) return A.Score > B.Score;
            return A.Key.Tile.Coordinate.Y > B.Key.Tile.Coordinate.Y;
        });
        for (int32 Index = Result->CoarsePages; Index < Result->Ordered.Num(); ++Index)
        {
            const uint8 Lod = Result->Ordered[Index].Key.Tile.Lod;
            if (Lod < LevelCount) Result->LodOrder[Lod].Add(Index);
        }
        return Result;
    }

    void AddPlannedPage(const FPlannedPage& Entry)
    {
        const FClipmapPageKey& Key = Entry.Key;
        const FPlanRef& Plan = Key.bCoarse ? ActivePlan->Coarse : ActivePlan->Final;
        if (FPage* Existing = Pages.Find(Key))
        {
            if (Existing->Work.Ticket.IsCurrent())
            {
                if (Existing->Work.Context != Entry.Context) ResetDone(*Existing);
                Existing->Work.Plan = Plan;
                Existing->Work.Context = Entry.Context;
                ReusedGeometry += Existing->bGeometry;
                return;
            }
            RemovePage(Key);
        }

        FPage& Page = Pages.Add(Key);
        ++(Key.bCoarse ? Stats.CoarsePages : Stats.FinalPages);
        if (!Key.bCoarse) ChangeUnready(Key.Tile, 1);
        Page.Work.Key = Key;
        Page.Work.Plan = Plan;
        Page.Work.Context = Entry.Context;
        const FIntPoint At(Key.Tile.Coordinate.X, Key.Tile.Coordinate.Z);
        auto& Ring = Rings[Key.Tile.Lod];
        auto& Ticket = Page.Work.Ticket;
        Ticket.Epoch = Epoch;
        Ticket.WorldEpoch = Epoch->Load();
        Ticket.Position = Position;
        Ticket.PositionGeneration = ActivePlan->PositionGeneration;
        Ticket.RingIndex = Key.Tile.Lod;
        Ticket.SlotIndex = Ring.GetSlotIndex(At);
        Ticket.Slot = Ring.ClaimSlot(At);
        Ticket.SlotGeneration = Ticket.Slot->Load();
        Ticket.Revision = MakeShared<TAtomic<uint64>, ESPMode::ThreadSafe>(1);
        Ticket.PageRevision = 1;
        Page.bQueued = true;
        ++PendingIo;
    }

    void AdvancePlan(const FClipmapStreamView& View, double Deadline)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_AdvancePageTableGT);
        if (Planning.IsValid() && Planning.IsReady())
        {
            FPreparedRef Prepared = Planning.Consume();
            if (Prepared && Prepared->PositionGeneration == Position->Load())
            {
                const bool bNewPosition = !ActivePlan || ActivePlan->PositionGeneration != Prepared->PositionGeneration;
                PriorPlan = MoveTemp(ActivePlan);
                ActivePlan = MoveTemp(Prepared);
                PlanRevision = ActivePlan->Revision;
                Groups = MoveTemp(ActivePlan->Groups);
                ApplyCursor = RemoveCursor = PriorityCursor = 0;
                FineBootstrapCursor = ActivePlan->CoarsePages;
                PriorityKeys.Reset();
                for (int32 Lod = 0; Lod < LevelCount; ++Lod)
                {
                    PriorityLodOrder[Lod].Reset();
                    LodCursors[Lod] = 0;
                }
                bProbeCoarseCache = bNewPosition && ActivePlan->CoarsePages > 0;
                PreviouslyResident = GeometryPages;
                ReusedGeometry = 0;
                for (int32 Lod = 0; Lod < LevelCount; ++Lod)
                {
                    const FIntRect Bounds = Union(ActivePlan->Final->Bands[Lod], ActivePlan->Coarse->Bands[Lod]);
                    const int32 Span = TileEdge << Lod;
                    Rings[Lod].SetBounds(FIntRect(Bounds.Min / Span, Bounds.Max / Span), false);
                }
            }
        }

        if (ActivePlan)
        {
            if (ActivePlan->PositionGeneration != Position->Load()) ApplyCursor = ActivePlan->Ordered.Num();
            // Bootstrap coarse pages before retiring disjoint old slots. This also lets I/O
            // start while the final ring is still being installed over later ticks.
            while (ApplyCursor < ActivePlan->CoarsePages && FPlatformTime::Seconds() < Deadline)
            {
                AddPlannedPage(ActivePlan->Ordered[ApplyCursor++]);
            }
            if (PriorPlan)
            {
                while (RemoveCursor < PriorPlan->Ordered.Num() && FPlatformTime::Seconds() < Deadline)
                {
                    const FClipmapPageKey Key = PriorPlan->Ordered[RemoveCursor++].Key;
                    if (!ActivePlan->Keys.Contains(Key)) RemovePage(Key);
                }
                if (RemoveCursor == PriorPlan->Ordered.Num())
                {
                    // Free the immutable ordered list and its index on the planner pool.
                    (void)AsyncPool(*PlanPool, [Retired = MoveTemp(PriorPlan)]() mutable { Retired.Reset(); });
                }
            }
            while (!PriorPlan && ApplyCursor < ActivePlan->Ordered.Num() && FPlatformTime::Seconds() < Deadline)
            {
                AddPlannedPage(ActivePlan->Ordered[ApplyCursor++]);
            }
            Stats.TileReuseRate = PreviouslyResident ? double(ReusedGeometry) / PreviouslyResident : 0.0;
        }
        const bool bApplying = ActivePlan && (PriorPlan || ApplyCursor < ActivePlan->Ordered.Num());
        if (!bApplying && !Planning.IsValid() && RequestedPlanRevision != PlanRevision)
        {
            Planning = AsyncPool(*PlanPool, [Fine = Final, Bootstrap = Coarse, View, Revision = RequestedPlanRevision,
                At = Position, Generation = Position->Load()]
            {
                return PreparePlan(Fine, Bootstrap, View, Revision, At, Generation);
            });
        }
    }

    void QueueChanged(const TArray<FIntPoint>& Changed)
    {
        PendingChanged.Append(Changed);
    }

    void ApplyChanged(double Deadline)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_InvalidateDirtyPagesGT);
        while (ChangeIndex < PendingChanged.Num() && FPlatformTime::Seconds() < Deadline)
        {
            const FIntPoint Column = PendingChanged[ChangeIndex];
            const int32 Lod = ChangeBrick / 9;
            const int32 Neighbor = ChangeBrick % 9;
            const int32 Span = TileEdge << Lod;
            const FIntPoint At = StreamFloorDiv(Column, Span / ChunkEdge) + FIntPoint(Neighbor % 3 - 1, Neighbor / 3 - 1);
            const int32 Layers = FMath::DivideAndRoundUp(Height, Span);
            const FTileKey Base{FIntVector(At.X, 0, At.Y), uint8(Lod)};
            if (!ChangedBricks.Contains(Base))
            {
                ChangedBricks.Add(Base);
                for (int32 Y = 0; Y < Layers; ++Y)
                {
                    for (bool bCoarse : {false, true})
                    {
                        const FClipmapPageKey Key{{FIntVector(At.X, Y, At.Y), uint8(Lod)}, bCoarse};
                        if (FPage* Page = Pages.Find(Key))
                        {
                            // Queued jobs have no in-flight read to invalidate. Preserve
                            // their radial order instead of flooding the retry queue.
                            if (Page->bQueued) continue;
                            DirtyPages.Add(Key);
                            ResetDone(*Page);
                        }
                    }
                }
            }
            if (++ChangeBrick == 9 * LevelCount)
            {
                ChangeBrick = 0;
                ++ChangeIndex;
            }
        }
        if (ChangeIndex == PendingChanged.Num())
        {
            PendingChanged.Reset();
            ChangedBricks.Reset();
            ChangeIndex = 0;
        }
    }

    void Collect(double Now, double Deadline)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_CollectStreamWorkGT);
        if (Control.IsValid() && Control.IsReady())
        {
            FStreamControl Result = Control.Consume();
            bScanningCoverage = false;
            Reader->OwnedBytes.Store(0);
            Source = Result.Source;
            if (Result.bPatched) LastPatch = Result.PatchStats;
            Stats.StagingPeak = FMath::Max(Stats.StagingPeak, ActiveControlBaseBytes + Result.Peak);
            if (Result.Coverage && Result.Coverage->Requested == Final->Requested)
                Coverage = MoveTemp(Result.Coverage);
            bPatching = false;
            if (Result.bSourceFailure)
            {
                bFailedRead = true;
                SourceRetryAt = Now + 0.35;
            }
            for (FIntPoint Column : Result.FailedSaves) Saves.Add(Column);
            QueueChanged(Result.Changed);
        }
        if (Reading.IsValid() && Reading.IsReady() && FPlatformTime::Seconds() < Deadline)
        {
            const FStreamReadBatch& Result = ReadCollection.Emplace(Reading.Consume());
            // A save may have made a region temporarily unreadable during the
            // last coverage scan. Its successful retry can finish here without
            // another save notification. Restore the source mask and T95 base.
            if (Result.Source.SkippedChunks && (Result.Source.PyramidRegionsBuilt != Source.PyramidRegionsBuilt
                || Result.Source.PyramidRegionsPatched != Source.PyramidRegionsPatched
                || Result.Source.StreamingRegionRetries != Source.StreamingRegionRetries))
                bNeedCoverage = true;
            Source = Result.Source;
            Stats.CacheHits += Result.CacheHits;
            // A preceding sample may already include this same region's active scratch.
            Stats.StagingPeak = FMath::Max(Stats.StagingPeak, ActiveReadBaseBytes + Result.Peak);
            if (Result.bSourceFailure)
            {
                bFailedRead = true;
                bNeedCoverage = true;
            }
            else if (Result.Retries.IsEmpty())
            {
                bFailedRead = false;
            }
        }
        if (ReadCollection)
        {
            auto& Result = *ReadCollection;
            const auto Drain = [&](auto& Lines, auto&& Apply)
            {
                if (Lines.IsEmpty()) return true;
                while (Lines.IsValidIndex(ReadCollectionCursor) && FPlatformTime::Seconds() < Deadline)
                    Apply(Lines[ReadCollectionCursor++]);
                if (ReadCollectionCursor < Lines.Num()) return false;
                Lines.Reset();
                ReadCollectionCursor = 0;
                return true;
            };
            if (Drain(Result.RegionsReady, [&](const FStreamWork& Job)
                {
                    if (Job.Ticket.IsCurrent()) Queue(Pages.FindChecked(Job.Key), 0.0);
                })
                && Drain(Result.Meshes, [&](FStreamMeshInput& Input)
                {
                    const int64 Bytes = Input.Bytes;
                    if (Input.Work.Ticket.IsCurrent()) MeshWaiting.Add(MoveTemp(Input));
                    Input = {};
                    Reader->OwnedBytes.AddExchange(-Bytes);
                })
                && Drain(Result.Ready, [&](FClipmapStreamReady& Page)
                {
                    const int64 Bytes = Page.GetAllocatedSize();
                    if (Page.Ticket.IsCurrent()) Ready.Add(MoveTemp(Page));
                    Page = {};
                    if (Bytes <= Reader->OwnedBytes.Load()) Reader->OwnedBytes.AddExchange(-Bytes);
                })
                && Drain(Result.Deferred, [&](const FStreamWork& Job)
                {
                    if (Job.Ticket.IsCurrent()) Queue(Pages.FindChecked(Job.Key), 0.0);
                })
                && Drain(Result.Retries, [&](const FStreamWork& Job)
                {
                    if (Job.Ticket.IsCurrent()) Queue(Pages.FindChecked(Job.Key), Now + 0.35);
                })
                && Drain(Result.NeedsBake, [&](const FStreamWork& Job)
                {
                    if (!Job.Ticket.IsCurrent()) return;
                    FPage& Pending = Pages.FindChecked(Job.Key);
                    Pending.bNeedsBootstrapBake = true;
                    Queue(Pending, 0.0);
                })
                && Drain(Result.BootstrapRevalidation, [&](FIntPoint Column) { Saves.Add(Column); }))
            {
                ReadCollection.Reset();
                Reader->OwnedBytes.Store(0);
                ActiveIoPages = 0;
            }
        }
        for (int32 Slot = 0; Slot < MeshWorkers; ++Slot)
        {
            if (FPlatformTime::Seconds() >= Deadline) break;
            if (!Meshing[Slot].IsValid() || !Meshing[Slot].IsReady()) continue;
            FStreamMeshOutput Output = Meshing[Slot].Consume();
            Stats.StagingPeak = FMath::Max(Stats.StagingPeak, Stats.StagingCurrent - SampledMeshBytes[Slot] + Output.Peak);
            MeshStaging->Bytes[Slot].Store(0);
            ActiveMeshBytes[Slot] = 0;
            if (!Output.Page.Ticket.IsCurrent()) continue;
            if (Output.bMemoryFailure)
            {
                bFatalMemory = true;
                continue;
            }
            ++Stats.Meshed;
            Ready.Add(MoveTemp(Output.Page));
        }
    }

    void Mesh()
    {
        for (int32 Slot = 0; Slot < MeshWorkers; ++Slot)
        {
            if (Meshing[Slot].IsValid()) continue;
            while (!MeshWaiting.IsEmpty())
            {
                FStreamMeshInput Input = MoveTemp(MeshWaiting[0]);
                MeshWaiting.RemoveAt(0, EAllowShrinking::No);
                if (!Input.Work.Ticket.IsCurrent()) continue;
                ActiveMeshBytes[Slot] = Input.Bytes;
                MeshStaging->Bytes[Slot].Store(Input.Bytes);
                Meshing[Slot] = AsyncPool(*MeshPool, [Input = MoveTemp(Input), Build = Settings, Staging = MeshStaging, Slot]() mutable
                {
                    FStreamMeshOutput Output = BuildStreamMesh(MoveTemp(Input), Build, Staging->Bytes[Slot]);
                    Staging->Bytes[Slot].Store(Output.Page.GetAllocatedSize());
                    return Output;
                });
                break;
            }
        }
    }

    void Read(const FClipmapStreamView& View, double Now, double Deadline, int64 UploadStagingBytes)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_DispatchIOGT);
        if (Reading.IsValid() || ReadCollection || Control.IsValid() || !ActivePlan || FPlatformTime::Seconds() >= Deadline) return;
        if (ActivePlan->PositionGeneration != Position->Load()) return;
        int64 ActiveScratch = 0;
        for (int64 Bytes : ActiveMeshBytes) if (Bytes) ActiveScratch += MeshScratchReserve;
        const int64 Allowance = FMath::Min(IoBatchLimit, CpuStagingLimit - Stats.StagingCurrent - ActiveScratch - IoLocalReserve);
        if (Allowance < 2 * 1024 * 1024) return;
        const bool bBootstrapping = bTeleportOrStartup && (ApplyCursor < ActivePlan->CoarsePages || PriorPlan
            || Stats.ReadyCoarsePages < Stats.CoarsePages);
        if (!bBootstrapping)
        {
            bTeleportOrStartup = false;
            bProbeCoarseCache = false;
        }
        const bool bPatchDue = !Saves.IsEmpty() && PendingChanged.IsEmpty() && !bBootstrapping;
        if (Now >= SourceRetryAt && (bPatchDue || (!bBootstrapping && bNeedCoverage)))
        {
            TArray<FIntPoint> Columns = Saves.Array();
            Saves.Reset();
            const bool bScan = bNeedCoverage && !bBootstrapping;
            bScanningCoverage = bScan;
            if (bScan) bNeedCoverage = false;
            bPatching = !Columns.IsEmpty();
            ActiveControlBaseBytes = Stats.StagingCurrent;
            Control = AsyncPool(*IoPool, [Store = Reader, Plan = ActivePlan->Final, bScan, Columns = MoveTemp(Columns)]() mutable
            {
                return Store->Control(MoveTemp(Plan), MoveTemp(Columns), bScan);
            });
            return;
        }
        const bool bProbeThisBatch = bProbeCoarseCache;
        const bool bBlocked = Reader->BlockedPages.Load() > 0;
        if (MeshWaiting.Num() >= MaxWaitingMeshes || Ready.Num() >= 512 || (PendingIo <= 0 && !bBlocked)) return;
        TArray<FStreamWork> Jobs;
        const int32 BatchPages = bProbeThisBatch ? BootstrapIoBatchPages : IoBatchPages;
        Jobs.Reserve(BatchPages);
        const auto AddPage = [&](const FClipmapPageKey& Key, bool bEarlyFine = false)
        {
            FPage* Page = Pages.Find(Key);
            if (!Page || !Page->bQueued || !Page->Work.Ticket.IsCurrent() || Now < Page->RetryAt) return;
            if (bProbeThisBatch && (!Key.bCoarse || Page->bNeedsBootstrapBake)) return;
            if (bBootstrapping && !Key.bCoarse && !bEarlyFine && !DirtyPages.Contains(Key)) return;
            Jobs.Add_GetRef(Page->Work).bEarlyFine = bEarlyFine;
            Page->bQueued = false;
            --PendingIo;
        };
        const int32 RetryEnd = RetryQueue.Num();
        while (Jobs.Num() < BatchPages && RetryCursor < RetryEnd && FPlatformTime::Seconds() < Deadline)
            AddPage(RetryQueue[RetryCursor++]);
        if (RetryCursor == RetryQueue.Num())
        {
            RetryQueue.Reset();
            RetryCursor = 0;
        }
        if (bBootstrapping)
        {
            while (Jobs.Num() < BatchPages && PriorityCursor < ApplyCursor && FPlatformTime::Seconds() < Deadline)
            {
                const FClipmapPageKey& Key = ActivePlan->Ordered[PriorityKeys.IsEmpty() ? PriorityCursor : PriorityKeys[PriorityCursor]].Key;
                if (!Key.bCoarse) break;
                ++PriorityCursor;
                AddPage(Key);
            }
        }
        else
        {
            // Interleave radially-sorted pages across all LOD rings concurrently so different
            // detail levels stream and mesh in parallel on the worker pool while still favoring
            // inner rings expanding outward from the player.
            static constexpr int32 LodQuotas[LevelCount] = {24, 16, 10, 8, 6};
            const auto PullFromLod = [&](int32 Lod, int32 Limit)
            {
                const TArray<int32>& List = PriorityLodOrder[Lod].IsEmpty() ? ActivePlan->LodOrder[Lod] : PriorityLodOrder[Lod];
                int32& Cursor = LodCursors[Lod];
                const int32 Target = FMath::Min(BatchPages, Jobs.Num() + Limit);
                while (Jobs.Num() < Target && Cursor < List.Num() && FPlatformTime::Seconds() < Deadline)
                {
                    const int32 EntryIndex = List[Cursor];
                    if (EntryIndex >= ApplyCursor)
                    {
                        if (PriorityLodOrder[Lod].IsEmpty()) break;
                        ++Cursor;
                        continue;
                    }
                    ++Cursor;
                    AddPage(ActivePlan->Ordered[EntryIndex].Key);
                }
            };
            for (int32 Lod = 0; Lod < LevelCount && Jobs.Num() < BatchPages && FPlatformTime::Seconds() < Deadline; ++Lod)
            {
                PullFromLod(Lod, LodQuotas[Lod]);
            }
            for (int32 Lod = 0; Lod < LevelCount && Jobs.Num() < BatchPages && FPlatformTime::Seconds() < Deadline; ++Lod)
            {
                PullFromLod(Lod, BatchPages - Jobs.Num());
            }
        }
        if (Jobs.Num() < BatchPages && PriorityCursor >= ActivePlan->CoarsePages && bProbeCoarseCache)
        {
            bProbeCoarseCache = false;
            PriorityCursor = 0;
        }
        bool bAllLodCursorsDone = true;
        for (int32 Lod = 0; Lod < LevelCount; ++Lod)
        {
            const TArray<int32>& List = PriorityLodOrder[Lod].IsEmpty() ? ActivePlan->LodOrder[Lod] : PriorityLodOrder[Lod];
            if (LodCursors[Lod] < List.Num() && (PriorityLodOrder[Lod].IsEmpty() ? List[LodCursors[Lod]] < ApplyCursor : true))
            {
                bAllLodCursorsDone = false;
                break;
            }
        }
        if (Jobs.IsEmpty() && !bProbeCoarseCache
            && (bBootstrapping ? PriorityCursor >= ActivePlan->CoarsePages : bAllLodCursorsDone) && Now >= NextRescan)
        {
            PriorityCursor = 0;
            for (int32 Lod = 0; Lod < LevelCount; ++Lod) LodCursors[Lod] = 0;
            NextRescan = Now + 0.10;
        }
        if (bBootstrapping && !bProbeThisBatch && Jobs.Num() < IoBatchPages - FineDuringBootstrap
            && Reader->BlockedCoarsePages.Load() > 0)
        {
            const int32 FineBatchEnd = Jobs.Num() + FineDuringBootstrap;
            while (Jobs.Num() < FineBatchEnd && FineBootstrapCursor < ApplyCursor && FPlatformTime::Seconds() < Deadline)
                AddPage(ActivePlan->Ordered[FineBootstrapCursor++].Key, true);
        }
        if (Jobs.IsEmpty() && (bProbeThisBatch || !bBlocked)) return;
        ActiveIoPages = Jobs.Num();
        const bool bAllowBake = !bProbeThisBatch;
        const bool bFinalPending = Stats.FinalPages == 0 || Stats.ReadyFinalPages < Stats.FinalPages;
        const bool bHighThroughput = bBootstrapping
            || (bFinalPending && View.Velocity.SizeSquared() < 100.0)
            || View.Velocity.SizeSquared() < 1.0;
        const bool bUseBootstrapSnapshot = bProbeThisBatch && bBootstrapping && Settings.Policy == ELodExecutionPolicy::GameMode;
        // The worker reports its own buffers, waiters and halo cache together. The
        // dispatch snapshot supplies the other owners once, with room for mesh growth.
        ActiveReadBaseBytes = Stats.StagingCurrent - Reader->BlockedBytes.Load() - Reader->CachedHaloBytes.Load();
        const int64 RegionScratchBudget = 52 * 1024 * 1024 - ActiveReadBaseBytes - UploadStagingBytes - ActiveScratch;
        Reading = AsyncPool(*IoPool, [Store = Reader, Jobs = MoveTemp(Jobs), Allowance, RegionScratchBudget,
            At = Position, Generation = ActivePlan->PositionGeneration, bAllowBake, bHighThroughput, bUseBootstrapSnapshot,
            bBootstrapping]() mutable
        {
            return Store->ReadBatch(MoveTemp(Jobs), MoveTemp(At), Generation, Allowance, RegionScratchBudget,
                bAllowBake, bHighThroughput, bUseBootstrapSnapshot, bBootstrapping);
        });
    }

    void UpdatePriority(const FClipmapStreamView& View, double Now)
    {
        if (Ranking.IsValid() && Ranking.IsReady())
        {
            FRankOrder Ranks = Ranking.Consume();
            if (RankRevision == PlanRevision)
            {
                PriorityKeys = MoveTemp(Ranks.Order);
                PriorityCursor = 0;
                for (int32 Lod = 0; Lod < LevelCount; ++Lod)
                {
                    PriorityLodOrder[Lod] = MoveTemp(Ranks.LodOrder[Lod]);
                    LodCursors[Lod] = 0;
                }
            }
        }
        if (!ActivePlan || PriorPlan || Planning.IsValid() || Ranking.IsValid() || Now < NextRank
            || bTeleportOrStartup || bProbeCoarseCache || ApplyCursor != ActivePlan->Ordered.Num() || PendingIo <= IoBatchPages)
            return;
        if (FVector::DistSquared(View.Position, LastRankView.Position) < 24.0 * 24.0
            && FVector::DotProduct(View.Direction, LastRankView.Direction) > 0.98) return;
        RankRevision = PlanRevision;
        LastRankView = View;
        NextRank = Now + 0.35;
        Ranking = AsyncPool(*PlanPool, [Plan = ActivePlan, View, At = Position]()
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_RefreshPriorityWorker);
            FRankOrder Result;
            if (Plan->PositionGeneration != At->Load()) return Result;
            TArray<double> Scores;
            Scores.Reserve(Plan->Ordered.Num());
            Result.Order.Reserve(Plan->Ordered.Num());
            for (const FPlannedPage& Entry : Plan->Ordered)
                Result.Order.Add(Scores.Add(ScoreClipmapPage(Entry.Key, View, false)));
            Result.Order.Sort([&](int32 A, int32 B)
            {
                if (Scores[A] != Scores[B]) return Scores[A] > Scores[B];
                return Plan->Ordered[A].Key.Tile.Coordinate.Y > Plan->Ordered[B].Key.Tile.Coordinate.Y;
            });
            for (int32 Index : Result.Order)
            {
                const FClipmapPageKey& Key = Plan->Ordered[Index].Key;
                if (!Key.bCoarse && Key.Tile.Lod < LevelCount) Result.LodOrder[Key.Tile.Lod].Add(Index);
            }
            return Result;
        });
    }

    TSharedRef<FStreamReader, ESPMode::ThreadSafe> Reader;
    FStreamGeneration Epoch, Position;
    FBuildSettings Settings;
    TArray<int32, TInlineAllocator<MaxLevelCount>> Radii;
    FToroidalRingPageTable Rings[LevelCount];
    FPageIndex Pages;
    TMap<FIntPoint, int32> UnreadyByRegion;
    FPlanRef Final, Coarse;
    uint64 PlanRevision = 0, RequestedPlanRevision = 0;
    FPreparedRef ActivePlan, PriorPlan;
    TFuture<FPreparedRef> Planning;
    TOptional<FClipmapStreamGroupPlans> Groups;
    int32 ApplyCursor = 0, RemoveCursor = 0, GeometryPages = 0, ReusedGeometry = 0, PreviouslyResident = 0;
    FIntPoint DrawCenter = FIntPoint::ZeroValue;
    FIntPoint RingCenters[LevelCount]{};
    int32 MinY = MinBlockY, Height = MaxBlockY - MinBlockY;
    bool bTeleportOrStartup = true, bProbeCoarseCache = true;
    bool bNeedCoverage = false, bScanningCoverage = false;
    bool bPatching = false, bFailedRead = false, bFatalMemory = false;
    TSet<FIntPoint> Saves;
    TSet<FClipmapPageKey> DirtyPages;
    TArray<FIntPoint> PendingChanged;
    TSet<FTileKey> ChangedBricks;
    int32 ChangeIndex = 0, ChangeBrick = 0;
    FSourceStats Source, LastPatch;
    FClipmapStreamStatistics Stats;
    TOptional<FClipmapStreamCoverage> Coverage;
    TFuture<FStreamReadBatch> Reading;
    TOptional<FStreamReadBatch> ReadCollection;
    int32 ReadCollectionCursor = 0;
    TFuture<FStreamControl> Control;
    TFuture<FStreamMeshOutput> Meshing[MeshWorkers];
    int64 ActiveMeshBytes[MeshWorkers]{};
    int64 SampledMeshBytes[MeshWorkers]{};
    int64 ActiveReadBaseBytes = 0, ActiveControlBaseBytes = 0;
    const TSharedRef<FStreamMeshStaging, ESPMode::ThreadSafe> MeshStaging = MakeShared<FStreamMeshStaging, ESPMode::ThreadSafe>();
    TArray<FStreamMeshInput> MeshWaiting;
    TArray<FClipmapStreamReady> Ready;
    TArray<FClipmapPageKey> RetryQueue;
    TArray<int32> PriorityKeys;
    TArray<int32> PriorityLodOrder[LevelCount];
    int32 LodCursors[LevelCount]{};
    TFuture<FRankOrder> Ranking;
    uint64 RankRevision = 0;
    double NextRank = 0.0;
    FClipmapStreamView LastRankView;
    int32 PendingIo = 0, ActiveIoPages = 0, PriorityCursor = 0, RetryCursor = 0, FineBootstrapCursor = 0;
    double SourceRetryAt = 0.0, NextRescan = 0.0;

    int64 MeasureStaging(int64* SampledMesh = nullptr) const
    {
        int64 Bytes = Reader->OwnedBytes.Load() + Reader->CachedHaloBytes.Load() + Reader->BlockedBytes.Load();
        if (const IPyramidVoxelSource* Accounting = Reader->AccountingSource.Load())
            Bytes += Accounting->GetStreamingRegionScratchBytes();
        for (const FStreamMeshInput& Input : MeshWaiting) Bytes += Input.Bytes;
        for (int32 Slot = 0; Slot < MeshWorkers; ++Slot)
        {
            const int64 MeshBytes = MeshStaging->Bytes[Slot].Load();
            Bytes += MeshBytes;
            if (SampledMesh) SampledMesh[Slot] = MeshBytes;
        }
        for (const FClipmapStreamReady& Page : Ready) Bytes += Page.GetAllocatedSize();
        if (Coverage) Bytes += Coverage->Distance.GetAllocatedSize();
        return Bytes;
    }
};

void FClipmapStreamScheduler::StartWorkers(bool bProtectedScheduling, int32 MeshThreads)
{
    IoPool.Reset(FQueuedThreadPool::Allocate());
    MeshPool.Reset(FQueuedThreadPool::Allocate());
    PlanPool.Reset(FQueuedThreadPool::Allocate());
    const EThreadPriority ComputePriority = bProtectedScheduling ? TPri_BelowNormal : TPri_Normal;
    if (!PlanPool->Create(1, 512 * 1024, ComputePriority, TEXT("VoxGlintClipmapPlan"))) PlanPool.Reset();
    if (!IoPool->Create(1, 512 * 1024, ComputePriority, TEXT("VoxGlintClipmapIO"))) IoPool.Reset();
    if (!MeshPool->Create(MeshThreads, 512 * 1024, ComputePriority, TEXT("VoxGlintClipmapMesh"))) MeshPool.Reset();
}

void FClipmapStreamScheduler::StopWorkers()
{
    if (IoPool) IoPool->Destroy();
    if (MeshPool) MeshPool->Destroy();
    if (PlanPool) PlanPool->Destroy();
    PlanPool.Reset();
    IoPool.Reset();
    MeshPool.Reset();
}

bool FClipmapStreamScheduler::QueueExternalRead(TUniqueFunction<void()>&& Task)
{
    if (!IoPool) return false;
    (void)AsyncPool(*IoPool, MoveTemp(Task), nullptr, EQueuedWorkPriority::High);
    return true;
}

bool FClipmapStreamScheduler::QueueExternalMesh(TUniqueFunction<void()>&& Task)
{
    if (!MeshPool) return false;
    (void)AsyncPool(*MeshPool, MoveTemp(Task));
    return true;
}

int64 FClipmapStreamScheduler::GetExternalStagingLimit()
{
    return CpuStagingLimit;
}

int64 FClipmapStreamScheduler::GetExternalStagingUsedBytes()
{
    return ExternalStagingBytes.Load();
}

bool FClipmapStreamScheduler::ReserveExternalStaging(int64 Bytes)
{
    int64 Total = ExternalStagingBytes.Load();
    do
    {
        if (Bytes > CpuStagingLimit - Total) return false;
    }
    while (!ExternalStagingBytes.CompareExchange(Total, Total + Bytes));
    return true;
}

void FClipmapStreamScheduler::ReleaseExternalStaging(int64 Bytes)
{
    ExternalStagingBytes -= Bytes;
}

FClipmapStreamScheduler::FClipmapStreamScheduler(TSharedRef<IVoxelSource, ESPMode::ThreadSafe> Source, uint64 WorldEpoch,
    FBuildSettings InSettings) : State(MakePimpl<FState>(MoveTemp(Source), WorldEpoch, InSettings))
{
}

FClipmapStreamScheduler::~FClipmapStreamScheduler()
{
    Cancel();
    if (PlanPool) (void)AsyncPool(*PlanPool, [Cancelled = MoveTemp(State)]() mutable { Cancelled.Reset(); });
}

bool FClipmapStreamScheduler::SetCenter(FIntPoint CameraChunk, double Hysteresis, bool bTeleport)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_StreamCenterGT);
    const bool bFirst = !State->Final;
    if (bTeleport)
    {
        State->Position->IncrementExchange();
        State->bProbeCoarseCache = true;
        State->bFailedRead = false;
    }
    bool bMoved = bFirst || bTeleport;
    const int32 Outer = State->Radii.Num() - 1;
    const auto Nearest = [](int32 Camera, int32 Step) { return StreamFloorDiv(Camera + Step / 2, Step) * Step; };
    for (int32 Lod = 0; Lod <= Outer; ++Lod)
    {
        const int32 Step = (TileEdge / ChunkEdge) << FMath::Min(Lod + 1, Outer);
        const FIntPoint Old = State->RingCenters[Lod];
        const FIntPoint Center(bFirst || bTeleport ? Nearest(CameraChunk.X, Step)
                : FToroidalRingPageTable::Snap(CameraChunk.X, Step, Old.X, Hysteresis),
            bFirst || bTeleport ? Nearest(CameraChunk.Y, Step)
                : FToroidalRingPageTable::Snap(CameraChunk.Y, Step, Old.Y, Hysteresis));
        bMoved |= Center != Old;
        State->RingCenters[Lod] = Center;
    }
    const FIntPoint Old = State->DrawCenter;
    const int32 DrawStep = (TileEdge / ChunkEdge) << Outer;
    const FIntPoint DrawCenter(bFirst || bTeleport ? Nearest(CameraChunk.X, DrawStep)
            : FToroidalRingPageTable::Snap(CameraChunk.X, DrawStep, Old.X, Hysteresis),
        bFirst || bTeleport ? Nearest(CameraChunk.Y, DrawStep)
            : FToroidalRingPageTable::Snap(CameraChunk.Y, DrawStep, Old.Y, Hysteresis));
    bMoved |= DrawCenter != Old;
    if (!bMoved) return false;
    State->DrawCenter = DrawCenter;
    auto Final = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>();
    Final->MinY = State->MinY;
    Final->Height = State->Height;
    Final->OuterLod = Outer;
    Final->bSaveWater = State->Reader->Source->UsesSaveWaterSurfaces();
    Final->bHasSky = State->Reader->Source->UsesOverworldPresentation();
    const int32 Radius = State->Settings.Radius;
    Final->Requested = FIntRect((DrawCenter - FIntPoint(Radius)) * ChunkEdge, (DrawCenter + FIntPoint(Radius)) * ChunkEdge);
    for (int32 Lod = 0; Lod <= Outer; ++Lod)
    {
        Final->Bands[Lod] = AlignedBounds(Lod == Outer ? DrawCenter : State->RingCenters[Lod], State->Radii[Lod],
            (TileEdge / ChunkEdge) << FMath::Min(Lod + 1, Outer));
    }
    auto Coarse = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>();
    Coarse->MinY = State->MinY;
    Coarse->Height = State->Height;
    Coarse->bSaveWater = Final->bSaveWater;
    Coarse->bHasSky = Final->bHasSky;
    Coarse->Requested = Final->Requested;
    // Progressive center-out radial streaming publishes each fine tile directly without a duplicate
    // coarse LOD3/4 overlay pass, eliminating coarse-to-fine 512x512m patch pop-in and coarse walls.
    Coarse->FirstLod = LevelCount;
    Coarse->OuterLod = -1;
    State->bTeleportOrStartup = false;
    State->SetPlans(MoveTemp(Final), MoveTemp(Coarse));
    return true;
}

void FClipmapStreamScheduler::Tick(const FClipmapStreamView& View, double Now, double Deadline, int64 UploadStagingBytes)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_SchedulerTimesliceGT);
    if (!State->Final || !IoPool || !MeshPool || !PlanPool) return;
    if (FPlatformTime::Seconds() < Deadline) State->Collect(Now, Deadline);
    if (FPlatformTime::Seconds() < Deadline) State->Mesh();
    // Reserve part of the slice for dispatch even while a new 512-ring page table is being installed.
    const double StageEnd = FPlatformTime::Seconds() + FMath::Max(0.0, Deadline - FPlatformTime::Seconds()) * 0.65;
    State->ApplyChanged(StageEnd);
    State->AdvancePlan(View, StageEnd);
    if (FPlatformTime::Seconds() < Deadline) State->UpdatePriority(View, Now);
    auto& Stats = State->Stats;
    Stats.StagingCurrent = State->MeasureStaging(State->SampledMeshBytes);
    Stats.StagingPeak = FMath::Max(Stats.StagingPeak, Stats.StagingCurrent);
    State->Read(View, Now, Deadline, UploadStagingBytes + ExternalStagingBytes.Load());
    Stats.PendingIo = FMath::Max(0, State->PendingIo) + State->ActiveIoPages + State->Reader->BlockedPages.Load()
        + int32(State->Reading.IsValid() && !State->ActiveIoPages) + int32(State->Control.IsValid());
    Stats.PendingMesh = State->MeshWaiting.Num();
    for (const auto& Work : State->Meshing) Stats.PendingMesh += Work.IsValid();
    Stats.PendingUpload = State->Ready.Num();
}

void FClipmapStreamScheduler::QueueSavedColumns(TConstArrayView<FIntPoint> Columns)
{
    if (!State->Final)
    {
        for (FIntPoint Column : Columns) State->Saves.Add(Column);
        return;
    }
    const FIntRect Requested(State->Final->Requested.Min / ChunkEdge, State->Final->Requested.Max / ChunkEdge);
    for (FIntPoint Column : Columns)
        if (Requested.Contains(Column)) State->Saves.Add(Column);
}

void FClipmapStreamScheduler::Cancel()
{
    State->Reader->bStopped.Store(true);
    State->Epoch->IncrementExchange();
    State->Position->IncrementExchange();
}

const FClipmapStreamPlan& FClipmapStreamScheduler::GetFinalPlan() const { return *State->Final; }
FIntPoint FClipmapStreamScheduler::GetDrawCenter() const { return State->DrawCenter; }
uint64 FClipmapStreamScheduler::GetPlanRevision() const { return State->PlanRevision; }
FIntPoint FClipmapStreamScheduler::GetGroup(const FTileKey& Key) const { return StreamFloorDiv(TileBounds(Key).Min, GroupSpanBlocks); }
TArray<FClipmapStreamReady>& FClipmapStreamScheduler::GetReady() { return State->Ready; }
TOptional<FClipmapStreamCoverage> FClipmapStreamScheduler::ConsumeCoverage()
{
    TOptional<FClipmapStreamCoverage> Result = MoveTemp(State->Coverage);
    State->Coverage.Reset();
    return Result;
}
const FSourceStats& FClipmapStreamScheduler::GetSourceStats() const { return State->Source; }
const FSourceStats& FClipmapStreamScheduler::GetLastPatchStats() const { return State->LastPatch; }
const FClipmapStreamStatistics& FClipmapStreamScheduler::GetStats() const { return State->Stats; }

int64 FClipmapStreamScheduler::GetCurrentStagingBytes() const
{
    return State->MeasureStaging();
}
bool FClipmapStreamScheduler::HasPendingSaves() const
{
    return State->bPatching || !State->Saves.IsEmpty() || !State->DirtyPages.IsEmpty() || !State->PendingChanged.IsEmpty();
}
bool FClipmapStreamScheduler::HasSourceFailure() const { return State->bFailedRead; }
bool FClipmapStreamScheduler::HasFatalMemoryFailure() const { return State->bFatalMemory; }

bool FClipmapStreamScheduler::IsResident(const FClipmapPageKey& Key) const
{
    const FState::FPage* Page = State->Pages.Find(Key);
    return Page && Page->bResident && Page->Work.Ticket.IsCurrent();
}

bool FClipmapStreamScheduler::IsFinalGroupReady(FIntPoint Group) const
{
    return !State->UnreadyByRegion.Contains(Group);
}

bool FClipmapStreamScheduler::IsCoveragePending() const
{
    return State->bNeedCoverage || State->bScanningCoverage;
}

bool FClipmapStreamScheduler::IsPlanning() const
{
    return State->RequestedPlanRevision != State->PlanRevision || !State->ActivePlan || State->PriorPlan
        || State->ApplyCursor < State->ActivePlan->Ordered.Num();
}

bool FClipmapStreamScheduler::AreCoarsePagesReady() const
{
    return State->ActivePlan && !State->PriorPlan && State->PlanRevision == State->RequestedPlanRevision
        && State->ApplyCursor >= State->ActivePlan->CoarsePages
        && State->Stats.CoarsePages == State->Stats.ReadyCoarsePages;
}

TOptional<FClipmapStreamGroupPlans> FClipmapStreamScheduler::ConsumeGroupPlans()
{
    TOptional<FClipmapStreamGroupPlans> Result = MoveTemp(State->Groups);
    State->Groups.Reset();
    return Result;
}

void FClipmapStreamScheduler::MarkResident(const FClipmapStreamReady& Page, bool bGeometry)
{
    if (!Page.Ticket.IsCurrent()) return;
    FState::FPage& Current = State->Pages.FindChecked(Page.Key);
    Current.Work.ResidentContent = Page.ContentStamp;
    State->DirtyPages.Remove(Page.Key);
    if (Page.Key.bCoarse) State->Stats.ReadyCoarsePages += !Current.bResident;
    else if (!Current.bCurrent)
    {
        ++State->Stats.ReadyFinalPages;
        State->ChangeUnready(Page.Key.Tile, -1);
    }
    State->GeometryPages += int32(bGeometry) - int32(Current.bGeometry);
    Current.bResident = Current.bCurrent = true;
    Current.bGeometry = bGeometry;
}

void FClipmapStreamScheduler::MarkEvicted(const FClipmapPageKey& Key)
{
    FState::FPage* Page = State->Pages.Find(Key);
    if (!Page || !Page->bResident) return;
    if (Key.bCoarse) --State->Stats.ReadyCoarsePages;
    Page->Work.ResidentContent = 0;
    Page->bResident = false;
    State->GeometryPages -= Page->bGeometry;
    Page->bGeometry = false;
    State->ResetDone(*Page);
}
}
