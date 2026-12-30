#include "ClipmapStreamScheduler.h"

#include "Async/Async.h"
#include "HAL/PlatformTime.h"
#include "Misc/QueuedThreadPool.h"
#include "Misc/ScopeExit.h"
#include "PyramidLayoutCache.h"
#include "VoxelPyramidStore.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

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
constexpr int32 RetainedHalos = 512;
constexpr int64 CpuStagingLimit = 48 * 1024 * 1024;
constexpr int64 IoBatchLimit = 10 * 1024 * 1024;
constexpr int64 MeshScratchReserve = 3 * 1024 * 1024;
constexpr int64 IoLocalReserve = 6 * 1024 * 1024;
// Retained neighbors have no consumer that will free them while dispatch
// is stalled. A count limit alone can use up the entire next I/O allowance.
constexpr int64 HaloByteLimit = 12 * 1024 * 1024;
static_assert(HaloByteLimit + MeshWorkers * MeshScratchReserve + IoLocalReserve + IoBatchLimit <= CpuStagingLimit);
constexpr int64 NeighborCellBytes = FClipmapNeighborShell::Count * int64(sizeof(uint16));
constexpr int32 GroupSpanBlocks = TileEdge << (LevelCount - 1);
constexpr int32 GroupSpanChunks = GroupSpanBlocks / ChunkEdge;

// Process/module-scoped workers. Scene schedulers borrow a pool only for
// synchronous enqueue; only the existing module StartWorkers/StopWorkers
// entrypoints create or destroy shared threads. External staging is the
// existing process-wide atomic reservation counter, not actor-owned storage.
class FClipmapWorkerService
{
public:
    FQueuedThreadPool* Io() const { return IoPool.Get(); }
    FQueuedThreadPool* Mesh() const { return MeshPool.Get(); }
    FQueuedThreadPool* Plan() const { return PlanPool.Get(); }
    bool IsReady() const { return IoPool && MeshPool && PlanPool; }

    void Start(bool bProtectedScheduling, int32 MeshThreads)
    {
        IoPool.Reset(FQueuedThreadPool::Allocate());
        MeshPool.Reset(FQueuedThreadPool::Allocate());
        PlanPool.Reset(FQueuedThreadPool::Allocate());
        const EThreadPriority ComputePriority = bProtectedScheduling ? TPri_BelowNormal : TPri_Normal;
        if (!PlanPool->Create(1, 512 * 1024, ComputePriority, TEXT("VoxGlintClipmapPlan"))) PlanPool.Reset();
        if (!IoPool->Create(1, 512 * 1024, ComputePriority, TEXT("VoxGlintClipmapIO"))) IoPool.Reset();
        if (!MeshPool->Create(MeshThreads, 512 * 1024, ComputePriority, TEXT("VoxGlintClipmapMesh"))) MeshPool.Reset();
    }

    void Stop()
    {
        if (IoPool) IoPool->Destroy();
        if (MeshPool) MeshPool->Destroy();
        if (PlanPool) PlanPool->Destroy();
        PlanPool.Reset();
        IoPool.Reset();
        MeshPool.Reset();
    }

    bool QueueExternalRead(TUniqueFunction<void()>&& Task)
    {
        if (!IoPool) return false;
        (void)AsyncPool(*IoPool, MoveTemp(Task), nullptr, EQueuedWorkPriority::High);
        return true;
    }

    bool QueueExternalMesh(TUniqueFunction<void()>&& Task)
    {
        if (!MeshPool) return false;
        (void)AsyncPool(*MeshPool, MoveTemp(Task));
        return true;
    }

    int64 GetExternalStagingLimit() const
    {
        return CpuStagingLimit;
    }

    int64 GetExternalStagingUsedBytes() const
    {
        return ExternalStagingBytes.Load();
    }

    bool ReserveExternalStaging(int64 Bytes)
    {
        int64 Total = ExternalStagingBytes.Load();
        do
        {
            if (Bytes > CpuStagingLimit - Total) return false;
        }
        while (!ExternalStagingBytes.CompareExchange(Total, Total + Bytes));
        return true;
    }

    void ReleaseExternalStaging(int64 Bytes)
    {
        ExternalStagingBytes -= Bytes;
    }


private:
    TUniquePtr<FQueuedThreadPool> IoPool, MeshPool, PlanPool;
    TAtomic<int64> ExternalStagingBytes{0};
};

FClipmapWorkerService Workers;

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

// The clipmap enforces a one-level difference even across the AO diagonals.
// Walk only the six exposed strips. A water side may also ask for the cell
// above its neighbor, which remains in the same strip. Full and cropped
// uniform pages keep the original decoder's exact sky / missing semantics.
void DecodeStreamNeighbor(const FPyramidBrick& Brick, FWorkingTile& Tile, const FIntRect& Crop)
{
    if (Brick.Cells.IsEmpty() || !Brick.WideWaterTopDrops.IsEmpty() || Crop != TileBounds(Tile.Key))
    {
        FBuildStats Discard;
        DecodePyramidBrick(Brick, Tile, Crop, false, true, Discard);
        return;
    }
    Tile.bAllOpaque = Brick.bAllOpaque;
    Tile.bUsesAdjacentSky = true;
    using FShell = FClipmapNeighborShell;
    Tile.NeighborShell.SetNumUninitialized(FShell::Count);
    const auto Copy = [&](int32 X, int32 Y, int32 Z, int32 Length)
    {
        const FIntVector P(X, Y, Z);
        uint16* Out = Tile.NeighborShell.GetData() + FShell::Index(P);
        const FPyramidCell* Cells = Brick.Cells.GetData() + CellIndex(P);
        for (int32 I = 0; I < Length; ++I)
        {
            const FPyramidCell& Cell = Cells[I];
            const uint32 Material = SelectPyramidMaterial(Cell);
            const uint32 Value = !Material ? 0 : (Material & PyramidWater)
                ? WaterCell | (uint32(GetPyramidWaterTopDrop(Cell)) << 11)
                : SolidCell | ((Material & PyramidOpaque) ? OpaqueCell : 0);
            Out[I] = uint16(Value | (GetPyramidNeighborSky(Cell) << 3) | ((GetPyramidLight(Cell) & 15) << 7));
        }
    };
    for (int32 Y = 0; Y < TileEdge; ++Y)
    for (int32 Z = 0; Z < TileEdge; ++Z)
    {
        if (Y < FShell::Depth || Y >= TileEdge - FShell::Depth || Z < FShell::Depth || Z >= TileEdge - FShell::Depth)
            Copy(0, Y, Z, TileEdge);
        else
        {
            Copy(0, Y, Z, FShell::Depth);
            Copy(TileEdge - FShell::Depth, Y, Z, FShell::Depth);
        }
    }
}

using FPlanRef = FClipmapStreamPlanRef;

// One immutable reference per nonempty render bucket, even before the first
// complete layout. Old render commands and planner snapshots may still refer
// to the previous plan without changing the current view of the bucket.
struct FStreamPublishedPlans
{
    TMap<FIntPoint, FClipmapStreamPublication::FPtr> Sent;

    const FClipmapStreamPublication* At(FIntPoint Region) const
    {
        const auto* Published = Sent.Find(Region);
        return Published ? Published->Get() : nullptr;
    }

    bool Publish(FIntPoint Region, const FClipmapStreamPublication::FPtr& Group, uint64 Generation)
    {
        if (!Group)
        {
            Sent.Remove(Region);
            return false;
        }
        if (Group->Plan->PositionGeneration != Generation) return false;
        check(Group->Region == Region);
        Sent.Add(Region, Group);
        return true;
    }
};

// Reverse the exact brick footprint used by GetDependencies. The radius
// belongs to the consumer, including at a 2:1 seam. Work in 3D so a light
// change near the surface does not invalidate the whole vertical stack.
void AddStreamConsumers(const FClipmapStreamPlan& Plan, const FTileKey& Brick, TSet<FTileKey>& Out)
{
    if (!Plan.Includes(Brick)) return;
    const FIntRect Horizontal = Plan.GetCrop(Brick);
    const int32 Height = TileEdge * Brick.GetVoxelSize();
    const int32 Y = Brick.Coordinate.Y * Height;
    for (int32 Lod = Plan.FirstLod; Lod <= Plan.OuterLod; ++Lod)
    {
        const int32 Step = 1 << Lod;
        const int32 Span = TileEdge * Step;
        const FIntRect Area = ClipRect(Expand(Horizontal, Step), Plan.Bands[Lod]);
        if (!Area.Area()) continue;
        if (Lod > Plan.FirstLod && ClipRect(Area, Plan.Bands[Lod - 1]) == Area) continue;
        const int32 Y0 = FMath::Max(0, Y - Step) / Span;
        const int32 Y1 = FMath::Min(Plan.Height - 1, Y + Height + Step - 1) / Span;
        for (int32 Z = StreamFloorDiv(Area.Min.Y, Span); Z <= StreamFloorDiv(Area.Max.Y - 1, Span); ++Z)
        for (int32 X = StreamFloorDiv(Area.Min.X, Span); X <= StreamFloorDiv(Area.Max.X - 1, Span); ++X)
        {
            if (!Plan.Includes({FIntVector(X, 0, Z), uint8(Lod)})) continue;
            for (int32 Layer = Y0; Layer <= Y1; ++Layer)
                Out.Add({FIntVector(X, Layer, Z), uint8(Lod)});
        }
    }
}

struct FStreamWork
{
    FClipmapPageKey Key;
    FClipmapPageTicket Ticket;
    FPlanRef Plan;
    uint64 Context = 0, ResidentContent = 0;
    bool bEarlyFine = false;
    bool bHandoff = false;
    bool bFocus = false;

    static bool HigherPriority(const FStreamWork& A, const FStreamWork& B)
    {
        return A.bFocus != B.bFocus ? A.bFocus : A.bHandoff && !B.bHandoff;
    }
};

// All targets are absolute sizes in a single dispatch. Reserve one contender
// per ring before the large lanes, even when the retry queue never empties.
// Every fourth I/O batch keeps FIFO order. Rotating its first contender lets
// each busy ring and retries lead once per 24 regular passes, even when the
// decode budget is used by the first job alone.
struct FStreamReadBudget
{
    static constexpr uint32 FifoInterval = 4;
    static constexpr uint32 LeadPeriod = FifoInterval * (LevelCount + 1);
    int32 Capacity, Retry, Focus, Replacement, Lead;
    bool bBootstrap;

    static FStreamReadBudget Make(bool bStartup, bool bProbe, bool bReplacing, bool bFocus, uint32 Pass)
    {
        const int32 Cap = bStartup && bProbe ? BootstrapIoBatchPages : IoBatchPages;
        const bool bReplace = bReplacing && !bStartup;
        const bool bPrioritize = bReplace && bFocus;
        return {Cap, bReplace ? Cap / 4 : Cap / 2, bPrioritize ? Cap / 2 : 0,
            bReplace ? Cap / (bPrioritize ? 8 : 2) : 0, int32((Pass % LeadPeriod) / FifoInterval), bStartup};
    }

    template<typename FCount, typename FRetry, typename FFocus, typename FPriority, typename FLod>
    void Fill(FCount Count, FRetry RetryPages, FFocus FocusPages, FPriority Ranked, FLod Ring) const
    {
        const auto Target = [&](int32 Slots) { return FMath::Min(Capacity, Count() + Slots); };
        if (bBootstrap)
        {
            RetryPages(Retry);
            Ranked(Capacity);
            RetryPages(Capacity);
            return;
        }
        if (Lead == LevelCount) RetryPages(1);
        const int32 Taken = Count();
        for (int32 I = 0; I < LevelCount; ++I) Ring((Lead + I) % LevelCount, Target(1), true);
        RetryPages(Target(Retry - Taken));
        if (Focus) FocusPages(Target(Focus));
        if (Replacement) Ranked(Target(Replacement));

        // Share the remaining seats in the original 24/16/10/8/6 ratio.
        // If a level is empty, subsequent rings can consume its allowance.
        constexpr int32 Cumulative[LevelCount] = {24, 40, 50, 58, 64};
        const int32 Used = Count();
        for (int32 Lod = 0; Lod < LevelCount && Count() < Capacity; ++Lod)
            Ring(Lod, Used + ((Capacity - Used) * Cumulative[Lod] + 32) / 64, false);
        for (int32 Lod = 0; Lod < LevelCount && Count() < Capacity; ++Lod)
            Ring(Lod, Capacity, false);
        RetryPages(Capacity);
    }
};

FIntPoint StreamRegion(const FTileKey& Key)
{
    return StreamFloorDiv(FIntPoint(Key.Coordinate.X, Key.Coordinate.Z),
        GroupSpanBlocks / (TileEdge * Key.GetVoxelSize()));
}

// One near, visible refinement at a time. Complete the whole publication
// unit (including offscreen halo and empty layers) instead of spreading
// the first few reads over every region touched by a recenter.
struct FStreamFocus
{
    TOptional<FIntPoint> Region;
    FTileKey TargetKey;
    FClipmapStreamView StartView;
    int32 Arrivals = 0, RetryBatches = 0, RetryNoJobs = 0;
    double Started = 0, LastMotion = 0, FinishBy = 0;
    double ReadSeconds = 0, ControlSeconds = 0, PatchOwnerSeconds = 0;
    bool bCoarsening = false, bPublished = false, bReweighted = false;

    void ObserveOwner(double Start, double Now, bool bControl, bool bPatch)
    {
        if (!Region) return;
        const double Seconds = FMath::Max(0.0, Now - FMath::Max(Started, Start));
        if (bControl)
        {
            ControlSeconds += Seconds;
            if (bPatch) PatchOwnerSeconds += Seconds;
        }
        else ReadSeconds += Seconds;
    }

    // Tie-break nearby visible child candidates by the group's horizontal
    // span across the forward view. This is a ranking hint, never coverage.
    static constexpr double MaxFrontGain = 256.0;
    static bool CanFavorFront(const FClipmapStreamView& View, bool bPreviousOverride)
    {
        const FVector Motion(View.Velocity.X, 0, View.Velocity.Z);
        const FVector Facing(View.Direction.X, 0, View.Direction.Z);
        return !bPreviousOverride && Motion.SizeSquared() >= 100.0 && Facing.SizeSquared() >= 0.25
            && FVector::DotProduct(Motion.GetSafeNormal(), Facing.GetSafeNormal()) >= 0.65;
    }

    static double FrontGain(const FIntRect& FineBand, FIntPoint At, const FVector& Direction)
    {
        const FIntPoint Base = At * GroupSpanBlocks;
        const FIntRect Box = ClipRect(FineBand, FIntRect(Base, Base + FIntPoint(GroupSpanBlocks)));
        const double X = FMath::Abs(Direction.X), Z = FMath::Abs(Direction.Z);
        const double Width = Box.Width() * Z + Box.Height() * X;
        return X + Z > 0 ? MaxFrontGain * Width / ((X + Z) * GroupSpanBlocks) : 0.0;
    }

    bool WouldLoseDetail(const FClipmapStreamPlan& Active, const FClipmapStreamPlan& Latest,
        const FStreamPublishedPlans& Displayed) const
    {
        if (!Region || !bCoarsening || bPublished || !TargetKey.Lod || Active.Revision == Latest.Revision
            || Active.PositionGeneration != Latest.PositionGeneration || Active.Requested != Latest.Requested) return false;
        const auto* Shown = Displayed.At(*Region);
        if (!Shown || Shown->Plan->PositionGeneration != Active.PositionGeneration
            || Shown->DirectChange(TargetKey) != -1) return false;
        const int32 Finer = TargetKey.Lod - 1;
        const FIntPoint Base = *Region * GroupSpanBlocks;
        const FIntRect Box(Base, Base + FIntPoint(GroupSpanBlocks));
        const FIntRect Kept = ClipRect(Box, ClipRect(Shown->Plan->Bands[Finer], Latest.Bands[Finer]));
        return Kept.Area() && ClipRect(Kept, Active.Bands[Finer]) != Kept;
    }

    bool Matches(const FClipmapPageKey& Key) const
    {
        return Region && !Key.bCoarse && StreamRegion(Key.Tile) == *Region;
    }

    bool Select(const FTileKey& Tile, const FClipmapStreamPublication& Prior, const FClipmapStreamView& View)
    {
        // A fixed camera can fly backwards. The old children on that side
        // need their replacement parent (and its halo) before they can lift.
        const int8 Change = Prior.DirectChange(Tile);
        if (!Change || !IsClipmapPageInView(Tile, View)) return false;
        Region = StreamRegion(Tile);
        TargetKey = Tile;
        StartView = View;
        bCoarsening = Change < 0;
        return true;
    }

    bool StillNeeded(const FStreamPublishedPlans& Displayed) const
    {
        const auto* Shown = Region ? Displayed.At(*Region) : nullptr;
        return Shown && Shown->DirectChange(TargetKey) == (bCoarsening ? -1 : 1);
    }

    bool Follow(const FClipmapStreamView& View, double Now, bool bSameWindow)
    {
        if (!Region || !bSameWindow || FVector::DotProduct(StartView.Direction, View.Direction) < 0.90
            || FMath::Abs(StartView.TanHorizontalHalfFov - View.TanHorizontalHalfFov) > StartView.TanHorizontalHalfFov * 0.05
            || FMath::Abs(StartView.TanVerticalHalfFov - View.TanVerticalHalfFov) > StartView.TanVerticalHalfFov * 0.05)
            return false;
        const FVector Motion(View.Velocity.X, 0, View.Velocity.Z);
        if (Motion.SizeSquared() >= 100)
        {
            const FVector Initial(StartView.Velocity.X, 0, StartView.Velocity.Z);
            if (Initial.SizeSquared() >= 100 && FVector::DotProduct(Initial, Motion) <= 0) return false;
            if (Initial.SizeSquared() < 100) StartView.Velocity = Motion;
            LastMotion = Now;
        }
        return true;
    }

    bool FinishBeforeReplan(double Now)
    {
        // Never extend the deadline for later requests, saves or retries.
        // SetCenter has already advanced the requested revision. IsPlanning()
        // remains true and no final-ready receipt can be issued for this plan.
        if (!Arrivals || Now - LastMotion > 0.25 || Now - Started >= 4.5) return false;
        if (!FinishBy) FinishBy = Now + 2.75;
        return Now < FinishBy;
    }
};

using FMissingRegions = TArray<FIntPoint, TInlineAllocator<4>>;

// Saving one region can involve a full archive rewrite. Coalesce by region,
// but never hold the page reader through a sequence of unrelated rewrites.
struct FStreamSaveQueue
{
    static_assert(GroupSpanChunks == 32);
    using FFindDeferred = TFunctionRef<TBitArray<>*(FIntPoint)>;
    TMap<FIntPoint, TBitArray<>> Columns;
    TArray<FIntPoint> Order;
    FIntRect Window{0, 0, 0, 0};
    int64 DeferredCount = 0;
    int32 PageBatches = 0;
    double NextPatch = 0;
    double SlowUntil = 0;
    TOptional<FIntPoint> RetryRegion;

    void Completed(double Now, double Seconds, TConstArrayView<FIntPoint> Failed = {})
    {
        NextPatch = Now + 0.25;
        SlowUntil = Seconds >= 0.25 ? Now + 0.65 : 0;
        RetryRegion.Reset();
        if (!Failed.IsEmpty() && SlowUntil)
            RetryRegion = StreamFloorDiv(Failed[0], GroupSpanChunks);
    }

    void CancelRetryTurn()
    {
        if (RetryRegion) SlowUntil = 0;
        RetryRegion.Reset();
    }

    bool MayYieldAfterFailure(double Now, double RetryAt, bool bPageFailure, bool bReadable) const
    {
        if (!RetryRegion || Order.IsEmpty() || Order[0] != *RetryRegion || bPageFailure || !bReadable
            || Now < RetryAt || Now >= SlowUntil || PageBatches >= 20) return false;
        const FIntPoint Base = *RetryRegion * GroupSpanChunks;
        return ClipRect(Window, FIntRect(Base, Base + FIntPoint(GroupSpanChunks))).Area() > 0;
    }

    TBitArray<>& Activate(FIntPoint Region)
    {
        auto& Pending = Columns.FindOrAdd(Region);
        if (Pending.IsEmpty())
        {
            Order.Add(Region);
            Pending.Init(false, GroupSpanChunks * GroupSpanChunks);
        }
        return Pending;
    }

    void Add(FIntPoint Chunk)
    {
        const FIntPoint Region = StreamFloorDiv(Chunk, GroupSpanChunks);
        const FIntPoint Local = Chunk - Region * GroupSpanChunks;
        Activate(Region)[Local.Y * GroupSpanChunks + Local.X] = true;
    }

    void Notify(FIntPoint Chunk, FFindDeferred FindDeferred)
    {
        if (!Window.Width() || Window.Contains(Chunk)) return Add(Chunk);
        const FIntPoint Region = StreamFloorDiv(Chunk, GroupSpanChunks);
        TBitArray<>* Bits = FindDeferred(Region);
        if (!Bits) return; // No retained source snapshot to invalidate.
        if (Bits->IsEmpty()) Bits->Init(false, GroupSpanChunks * GroupSpanChunks);
        const FIntPoint Local = Chunk - Region * GroupSpanChunks;
        const int32 Index = Local.Y * GroupSpanChunks + Local.X;
        DeferredCount += !(*Bits)[Index];
        (*Bits)[Index] = true;
    }

    void SetWindow(FIntRect Next, FFindDeferred FindDeferred)
    {
        const FIntRect Old = Window;
        Window = Next;
        if (!DeferredCount || Next == Old) return;
        // Probe entering strips only, including partial regions at either
        // boundary. A full row of 32 columns occupies one bit-array word.
        const FIntPoint Margin(GroupSpanChunks - 1);
        const FIntRect Touched(StreamFloorDiv(Next.Min, GroupSpanChunks), StreamFloorDiv(Next.Max + Margin, GroupSpanChunks));
        const FIntRect Interior(StreamFloorDiv(Old.Min + Margin, GroupSpanChunks), StreamFloorDiv(Old.Max, GroupSpanChunks));
        VisitDifference(Touched, Interior, [&](FIntPoint Region)
        {
            if (!DeferredCount) return;
            const FIntPoint Base = Region * GroupSpanChunks;
            const FIntRect Part = ClipRect(Next, FIntRect(Base, Base + FIntPoint(GroupSpanChunks)));
            if (ClipRect(Part, Old) == Part) return;
            TBitArray<>* Bits = FindDeferred(Region);
            if (!Bits || Bits->IsEmpty()) return;
            const FIntPoint From = Part.Min - Base, To = Part.Max - Base;
            const uint32 Mask = uint32((1ull << To.X) - (1ull << From.X));
            for (int32 Row = From.Y; Row < To.Y; ++Row)
            {
                uint32& Pending = Bits->GetData()[Row];
                const uint32 Entering = Pending & Mask;
                if (!Entering) continue;
                Activate(Region).GetData()[Row] |= Entering;
                Pending &= ~Entering;
                DeferredCount -= FMath::CountBits(Entering);
            }
            if (!Bits->Contains(true)) Bits->Empty();
        });
    }

    bool IsEmpty() const { return Order.IsEmpty(); }

    bool Due(double Now, bool bHasPageWork, bool bMovingHandoff = false) const
    {
        if (IsEmpty() || !bHasPageWork) return !IsEmpty();
        // A slow archive can monopolize the single I/O owner on a flight.
        // Give ready page reads one bounded turn between archive rewrites.
        // This is a dispatch limit, not a delay for an idle queue or retries.
        if (bMovingHandoff && Now < SlowUntil) return PageBatches >= 20;
        return Now >= NextPatch || PageBatches >= 8;
    }

    TArray<FIntPoint> Take(double Now)
    {
        const FIntPoint Front = Order[0];
        Order.RemoveAt(0, EAllowShrinking::No);
        PageBatches = 0;
        NextPatch = Now + 0.25;
        const auto Pending = Columns.FindAndRemoveChecked(Front);
        TArray<FIntPoint> Batch;
        Batch.Reserve(Pending.CountSetBits());
        for (TConstSetBitIterator<> Bit(Pending); Bit; ++Bit)
            Batch.Add(Front * GroupSpanChunks + FIntPoint(Bit.GetIndex() % GroupSpanChunks, Bit.GetIndex() / GroupSpanChunks));
        return Batch;
    }
};

// Every replacement page and every affected sampling halo has one outstanding
// vote. Re-invalidating a page, or receiving an empty result, must not leave a
// region blocked. Unrelated saves are tracked by the final coverage counters.
struct FStreamReplacementTracker
{
    TMap<FIntPoint, int32> Pending;

    void Set(const FClipmapPageKey& Key, bool& bTracked, bool bWaiting)
    {
        if (Key.bCoarse || bTracked == bWaiting) return;
        bTracked = bWaiting;
        const FIntPoint At = StreamRegion(Key.Tile);
        int32& Count = Pending.FindOrAdd(At);
        Count += bWaiting ? 1 : -1;
        check(Count >= 0);
        if (!Count) Pending.Remove(At);
    }
};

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
    TArray<FTileKey> Invalidated;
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
    double PatchSeconds = 0;
    TArray<FTileKey> Invalidated;
    FSourceStats Source, PatchStats;
    TOptional<FClipmapStreamCoverage> Coverage;
    TArray<FIntPoint> Changed, FailedSaves;
    int64 Peak = 0;
    bool bSourceFailure = false, bPatched = false;
};

struct FStreamSourceFailures
{
    // Scans and save patches may recover without producing any page reads.
    // Conversely a successful scan cannot certify an outstanding page retry.
    bool bControl = false;
    bool bPages = false;
    void Collect(const FStreamControl& Result) { bControl = Result.bSourceFailure; }
    void Collect(const FStreamReadBatch& Result)
    {
        if (Result.bSourceFailure || Result.Retries.IsEmpty()) bPages = Result.bSourceFailure;
    }
    bool Any() const { return bControl || bPages; }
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
        bool bUseBootstrapSnapshot, bool bDirectoryOnly = false)
    {
        if (!Work.Ticket.IsCurrent()) return true;
        Active = &Work.Ticket;
        ON_SCOPE_EXIT { Active = nullptr; };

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
        if (bDirectoryOnly && (Primary != EPyramidBrickLookup::Ready
            || (bGeometry && !bOpaque && !Work.ResidentContent))) return false;
        if (Primary == EPyramidBrickLookup::NeedsBake && (!bDeferredRegionBake || Work.bEarlyFine)) return WaitForRegions();
        Signature.Update(&Stamp, sizeof(Stamp));
        const FIntVector Origin = TileOrigin(Work.Key.Tile, Work.Plan->MinY);
        const int32 Step = Work.Key.Tile.GetVoxelSize();
        const int32 Span = Step * TileEdge;
        bool bOccluded = bOpaque && Work.Plan->Requested.Contains(Expand(TileBounds(Work.Key.Tile), Step).Min)
            && Work.Plan->Requested.Contains(Expand(TileBounds(Work.Key.Tile), Step).Max - FIntPoint(1))
            && Origin.Y > Work.Plan->MinY && Origin.Y + Span < Work.Plan->MinY + Work.Plan->Height;
        TArray<FTileKey, TInlineAllocator<64>> Dependencies;
        TArray<uint64, TInlineAllocator<64>> DependencyStamps;
        if (bGeometry || Primary == EPyramidBrickLookup::NeedsBake)
        {
            Dependencies.Add(Work.Key.Tile);
            Work.Plan->GetDependencies(Work.Key.Tile, Dependencies);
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
        if (!Missing.IsEmpty()) return !bDirectoryOnly && WaitForRegions();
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
        if (bDirectoryOnly) return false;

        // A directory-only result needs no mesh scratch. Never put those
        // votes back behind an expensive decode just for lack of mesh room.
        int64 DecodeReserve = TileCells * int64(sizeof(FCellMaterial)) * 2;
        for (int32 Index = 1; Index < Dependencies.Num(); ++Index)
        {
            const FTileKey& Key = Dependencies[Index];
            const bool bCropped = Work.Plan->GetCrop(Key) != TileBounds(Key);
            DecodeReserve += sizeof(FWorkingTile) + (bCropped ? 7 * int64(TileCells) : NeighborCellBytes);
        }
        if (Out.CpuBytes && Out.CpuBytes + DecodeReserve > BatchAllowance)
        {
            Out.Deferred.Add(Work);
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
            if (Work.Key.Tile.Lod < Work.Plan->OuterLod) Page.HeightMask = FClipmapHeightMask::Build(Page.Mesh);
            if (Work.Plan->bHasSky) Page.SunTile = FClipmapSunTile::FromMesh(Page.Mesh);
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
            if (bShade)
            {
                FBuildStats Discard;
                DecodePyramidBrick(Brick, Tile, Crop, true, true, Discard);
            }
            else DecodeStreamNeighbor(Brick, Tile, Crop);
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

    void PrepareBlockedRegions(FStreamReadBatch& Out, int64 ScratchBudget, int64 JobBytes, int32 Lanes, bool bCoarseFirst,
        const TOptional<FIntPoint>& RetryRegion)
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
                    // Only the outstanding forced patch should rebuild this
                    // archive during its short read turn. Keep every waiter.
                    if ((RetryRegion && At == *RetryRegion) || Seen.Contains(At)) continue;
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

    bool FindStreamChanges(const FClipmapStreamPlan& Plan, TArray<FTileKey>& Out, int64& Peak)
    {
        TArray<FTileKey> Changed;
        if (!Pyramid->TakeStreamBrickChanges(Changed)) return false;
        if (Changed.IsEmpty()) return true;
        TSet<FTileKey> Consumers;
        for (const auto& BrickKey : Changed)
        {
            if (bStopped.Load()) break;
            AddStreamConsumers(Plan, BrickKey, Consumers);
        }
        Out = Consumers.Array();
        Peak = FMath::Max(Peak, OwnedBytes.Load() + CachedHaloBytes.Load() + BlockedBytes.Load()
            + int64(Changed.GetAllocatedSize() + Consumers.GetAllocatedSize() + Out.GetAllocatedSize()));
        return true;
    }

    FStreamReadBatch ReadBatch(TArray<FStreamWork> Jobs, FPlanRef DrawPlan, FStreamGeneration Position, uint64 Generation,
        int64 BatchAllowance, int64 RegionScratchBudget, bool bAllowBake, bool bHighThroughput,
        bool bUseBootstrapSnapshot, bool bCoarseFirst, TOptional<FIntPoint> RetryRegion = {})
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
        if (bPrepareFirst) PrepareBlockedRegions(Out, RegionScratchBudget, JobBytes, Lanes, bCoarseFirst, RetryRegion);
        // Give handoffs first use of a bounded decode batch, but reserve
        // every fourth pass for FIFO retries / regular pages. A re-rank on
        // the GT cannot preempt the jobs already held by this reader.
        if (!bCoarseFirst && (++DispatchNumber % FStreamReadBudget::FifoInterval) != 0)
            Jobs.StableSort(&FStreamWork::HigherPriority);
        const double WorkStart = FPlatformTime::Seconds();
        // First classify the cheap part of the vertical stack. An empty
        // primary, a fully occluded brick or matching resident can finish
        // from the directory, with the very same stamps as a normal read.
        // No extra jobs, no region bakes, no extension to the batch deadline.
        uint64 Completed = 0;
        static_assert(IoBatchPages <= 64);
        if (Jobs.Num() <= IoBatchPages && !bCoarseFirst && Pyramid->SupportsDeferredRegionBake())
        {
            for (int32 Index = 0; Index < Jobs.Num(); ++Index)
            {
                const auto& Work = Jobs[Index];
                if (!Work.bHandoff) continue;
                if (FPlatformTime::Seconds() - WorkStart >= 0.001) break;
                if (Read(Work, Out, BatchAllowance, false, false, true)) Completed |= 1ull << Index;
            }
        }
        for (int32 Index = 0; Index < Jobs.Num(); ++Index)
        {
            if (Index < 64 && (Completed & (1ull << Index))) continue;
            FStreamWork& Work = Jobs[Index];
            if (!Work.Ticket.IsCurrent()) continue;
            const bool bHasResults = !Out.Meshes.IsEmpty() || !Out.Ready.IsEmpty();
            if ((!bHighThroughput && bHasResults && FPlatformTime::Seconds() - WorkStart >= 0.018)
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
            PrepareBlockedRegions(Out, RegionScratchBudget, JobBytes, Lanes, bCoarseFirst, RetryRegion);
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
        FindStreamChanges(*DrawPlan, Out.Invalidated, Out.Peak);
        const int64 ResultBytes = Out.Invalidated.GetAllocatedSize() + Out.RegionsReady.GetAllocatedSize() + Out.Deferred.GetAllocatedSize()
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

    FStreamControl Control(FPlanRef Plan, FPlanRef DrawPlan, TArray<FIntPoint> Saves, bool bRescanCoverage)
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
            const double StartPatch = FPlatformTime::Seconds();
            Pyramid->PatchStreamingColumns(Saves, Out.Changed, Out.FailedSaves, bCoverageChanged);
            Out.PatchSeconds = FPlatformTime::Seconds() - StartPatch;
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
                // File presence is still the source/T95 contract. A protochunk
                // containing just structures/biomes has no surface to fade.
                if (bAvailable && !Coverage.Distance.IsEmpty() && !Pyramid->HasKnownEmptyColumn(Column))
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
        if (FindStreamChanges(*DrawPlan, Out.Invalidated, Out.Peak)) Out.Changed.Reset();
        OwnedBytes.AddExchange(Out.Invalidated.GetAllocatedSize());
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
    uint32 DispatchNumber = 0;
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
    if (Input.Work.Plan->bHasSky)
    {
        Out.Page.SunTile = FClipmapSunTile::FromMesh(Out.Page.Mesh);
        if (Out.Page.SunTile) Out.Peak += Out.Page.SunTile->GetAllocatedSize();
    }
    if (Input.Work.Key.Tile.Lod < Input.Work.Plan->OuterLod)
    {
        Out.Page.HeightMask = FClipmapHeightMask::Build(Out.Page.Mesh);
        if (Out.Page.HeightMask) Out.Peak += Out.Page.HeightMask->Words.GetAllocatedSize() + sizeof(FClipmapHeightMask);
    }
    return Out;
}
}

FClipmapStreamPublication::FClipmapStreamPublication(FClipmapStreamPlanRef InPlan, FIntPoint InRegion)
    : Plan(MoveTemp(InPlan)), Region(InRegion)
{
    int32 Count = 0;
    for (int32 Lod = 0; Lod < LevelCount; ++Lod)
    {
        const int32 Side = GroupSpanBlocks / (TileEdge << Lod);
        Offsets[Lod] = Count;
        Count += Side * Side * FMath::DivideAndRoundUp(Plan->Height, TileEdge << Lod);
    }
    // Second range stores only potential parent keys (levels 1 and up).
    // At 384 blocks high both ranges together take under 512 bytes.
    ParentOffset = Count - Offsets[1];
    Bits.Init(false, Count + ParentOffset);
}

int32 FClipmapStreamPublication::Index(const FTileKey& Key) const
{
    const int32 Side = GroupSpanBlocks / (TileEdge << Key.Lod);
    const FIntVector& At = Key.Coordinate;
    return Offsets[Key.Lod] + (At.Y * Side + (At.Z & (Side - 1))) * Side + (At.X & (Side - 1));
}

void FClipmapStreamPublication::Add(const FTileKey& Key)
{
    check(Key.Lod < LevelCount && StreamRegion(Key) == Region);
    check(Key.Coordinate.Y >= 0 && Key.Coordinate.Y * (TileEdge << Key.Lod) < Plan->Height);
    Bits[Index(Key)] = true;
    if (Key.Lod + 1 < LevelCount) Bits[ParentOffset + Index(ClipmapParentTile(Key))] = true;
}

bool FClipmapStreamPublication::Contains(const FTileKey& Key) const
{
    return Key.Lod < LevelCount && Key.Coordinate.Y >= 0 && Key.Coordinate.Y * (TileEdge << Key.Lod) < Plan->Height
        && StreamRegion(Key) == Region && Bits[Index(Key)];
}

int8 FClipmapStreamPublication::DirectChange(const FTileKey& Key) const
{
    if (Key.Lod >= LevelCount || Key.Coordinate.Y < 0 || Key.Coordinate.Y * (TileEdge << Key.Lod) >= Plan->Height
        || StreamRegion(Key) != Region) return 0;
    if (Key.Lod + 1 < LevelCount && Bits[Index(ClipmapParentTile(Key))]) return 1;
    return Key.Lod && Bits[ParentOffset + Index(Key)] ? -1 : 0;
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

double FClipmapBandSelection::FocalPixels(FIntPoint Viewport, double TanHorizontal, double TanVertical)
{
    if (Viewport.X <= 0 || Viewport.Y <= 0 || !(TanHorizontal > 0) || !(TanVertical > 0)) return 0;
    return 0.5 * FMath::Max(Viewport.X / TanHorizontal, Viewport.Y / TanVertical);
}

int32 FClipmapBandSelection::GridDimension(TConstArrayView<int32> Radii, int32 Lod)
{
    // Bound the atlas by the largest admissible rectangle, including the one-step
    // projection extension and the maximum center hysteresis on either side.
    constexpr int32 TileChunks = TileEdge / ChunkEdge;
    const int32 Outer = Radii.Num() - 1;
    if (Lod > Outer) return 1;
    const int32 Total = FMath::DivideAndRoundUp(2 * Radii[Outer], TileChunks << Outer) + 2;
    int32 Reach = 0;
    for (int32 I = 0; I <= Lod; ++I)
    {
        const int32 Span = TileChunks << I;
        const int32 Snap = Span * 2;
        Reach = FMath::Max(Reach + Span + Snap, Align(Radii[I], Snap) + 5 * Snap / 2);
    }
    return FMath::Min(Total << (Outer - Lod), FMath::DivideAndRoundUp(2 * Reach, TileChunks << Lod));
}

bool FClipmapBandSelection::Update(TConstArrayView<int32> Radii, const FBuildSettings& Settings, int32 Height,
    FIntPoint CameraChunk, double Hysteresis, bool bReset, double Focal, int64 UsedBytes)
{
    constexpr int32 TileChunks = TileEdge / ChunkEdge;
    const int32 Outer = Radii.Num() - 1;
    const int32 MinJoin = FMath::Clamp(Settings.MinRing0Chunks, 0, Settings.Radius);
    check(Outer >= 0 && Outer < LevelCount);
    Hysteresis = FMath::Clamp(Hysteresis, 0.5, 1.5);
    for (int32 Lod = 0; Lod <= Outer; ++Lod)
    {
        int32 Step = TileChunks << FMath::Min(Lod + 1, Outer);
        // On short draws the outer anchor must not cut into the requested live join.
        if (Lod == Outer)
            while (Step > 1 && Step * Hysteresis > Settings.Radius - MinJoin) Step /= 2;
        const auto Snap = [&](int32 Camera, int32 Old)
        {
            return bReset || Old % Step || Step == 1 ? StreamFloorDiv(Camera + Step / 2, Step) * Step
                : FToroidalRingPageTable::Snap(Camera, Step, Old, Hysteresis);
        };
        Centers[Lod] = FIntPoint(Snap(CameraChunk.X, Centers[Lod].X), Snap(CameraChunk.Y, Centers[Lod].Y));
    }
    // If the camera returns to the exact threshold, retain the previously added
    // side until the next chunk. A 0,1,0,1 walk must not rebuild a strip each time.
    for (int32 Axis : {0, 1})
    {
        const int32 Camera = CameraChunk[Axis];
        if (bReset || !MinJoin || !Outer || FMath::Abs(int64(Camera) - JoinAnchor[Axis]) > 1
            || FMath::Abs(Camera - Centers[0][Axis]) + MinJoin > Align(Radii[0], TileChunks * 2))
            JoinAnchor[Axis] = Camera;
    }
    const auto CountPages = [&](const FIntRect* Bounds)
    {
        int32 Count = 0;
        for (int32 Lod = 0; Lod <= Outer; ++Lod)
        {
            const int32 Span = TileEdge << Lod;
            const int32 Inner = Lod ? (Bounds[Lod - 1].Width() / Span) * (Bounds[Lod - 1].Height() / Span) : 0;
            const int32 Columns = (Bounds[Lod].Width() / Span) * (Bounds[Lod].Height() / Span) - Inner;
            Count += Columns * FMath::DivideAndRoundUp(Height, Span);
        }
        return Count;
    };
    FIntRect Selected[LevelCount];
    GetClipmapBandBounds(Radii, Centers, JoinAnchor, MinJoin, Selected);
    BasePages = SelectedPages = CountPages(Selected);
    const uint32 Prior = bReset ? 0 : Refined;
    Refined = 0;
    // Keep user quality as the floor. Refine the cheapest distant bands first.
    // Cap speculative work to 1/8 of this layout. The page estimate also reserves
    // 32 KiB per extra page. Actual bytes and brick counts are checked on upload.
    const int64 Spare = Settings.MemoryBudgetBytes * (Prior ? 85 : 75) / 100 - UsedBytes;
    const int32 Extra = int32(FMath::Max<int64>(0, FMath::Min<int64>(BasePages / 8, Spare / (32 * 1024))));
    const int32 Limit = FMath::Min(BasePages + Extra, Settings.CandidateTileLimit);
    TArray<int32, TInlineAllocator<LevelCount>> Targets;
    Targets.Append(Radii.GetData(), Radii.Num());
    for (int32 Lod = Outer - 1; Lod >= 0 && Limit > BasePages; --Lod)
    {
        const int32 Snap = TileChunks << (Lod + 1);
        const int32 Edge = Align(Radii[Lod], Snap);
        const double CoarsePixels = Focal * (2 << Lod) / (Edge * ChunkEdge);
        const bool bPreviously = (Prior & (1u << Lod)) != 0;
        const double TargetPixels = 12.0 * 100.0 / Settings.DensityPercent;
        if (CoarsePixels < TargetPixels * (bPreviously ? 0.90 : 1.10)) continue;
        Targets[Lod] = FMath::Min(Edge + Snap, Settings.Radius);
        FIntRect Trial[LevelCount];
        GetClipmapBandBounds(Targets, Centers, JoinAnchor, MinJoin, Trial);
        const int32 Pages = CountPages(Trial);
        if (Pages <= Limit && Pages > SelectedPages)
        {
            for (int32 Index = 0; Index <= Outer; ++Index) Selected[Index] = Trial[Index];
            SelectedPages = Pages;
            Refined |= 1u << Lod;
        }
        else Targets[Lod] = Radii[Lod];
    }
    bool bChanged = bReset;
    for (int32 Lod = 0; Lod <= Outer; ++Lod)
    {
        bChanged = bChanged || Selected[Lod] != Bands[Lod];
        Bands[Lod] = Selected[Lod];
    }
    return bChanged;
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
        bool bAwaitingReplacement = false;
        uint64 FocusReceipt = 0;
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

        // TMap itself selects buckets with the low bits of the same hash.
        // Sharding by those bits collapses small shards into one linked list.
        static uint32 Index(const FClipmapPageKey& Key) { return GetTypeHash(Key) >> 26; }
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
        const bool bLiveJoin = Reader->Source->NeedsFullResolutionJoin();
        if (!bLiveJoin) Settings.MinRing0Chunks = 0;
        GetClipmapBandRadii(Settings, bLiveJoin, Reader->Source->UsesOverworldPresentation(), Radii);
        for (int32 Lod = 0; Lod < LevelCount; ++Lod)
        {
            Rings[Lod].Initialize(FClipmapBandSelection::GridDimension(Radii, Lod));
        }
    }

    struct FPlannedPage
    {
        FClipmapPageKey Key;
        uint64 Context;
        double Score;
        int32 SkipTo = INDEX_NONE;
    };

    struct FPreparedPlan
    {
        FPlanRef Final, Coarse;
        FStreamFocus Focus;
        TArray<FClipmapPageKey> FocusPages;
        FClipmapStreamGroupPlans Groups;
        TArray<FPlannedPage> Ordered;
        TArray<FClipmapPageKey> Removed;
        TArray<int32> LodOrder[LevelCount];
        TMap<FClipmapPageKey, uint64> Keys;
        uint64 Revision = 0, PositionGeneration = 0;
        int32 CoarsePages = 0;
    };

    struct FRankOrder
    {
        TArray<int32> Order;
        TArray<int32> LodOrder[LevelCount];
    };

    using FPreparedRef = TSharedPtr<FPreparedPlan, ESPMode::ThreadSafe>;

    void SetQueued(FPage& Page, bool bQueued)
    {
        if (Page.bQueued == bQueued) return;
        Page.bQueued = bQueued;
        const int32 Delta = bQueued ? 1 : -1;
        PendingIo += Delta;
        if (!Page.Work.Key.bCoarse)
        {
            int32& Count = QueuedByLod[Page.Work.Key.Tile.Lod];
            Count += Delta;
            check(Count >= 0);
        }
    }

    void Queue(FPage& Page, double At)
    {
        SetQueued(Page, true);
        Page.RetryAt = At;
        if (!At && Page.bAwaitingReplacement && Focus.Matches(Page.Work.Key))
            FocusRetries.Add(Page.Work.Key);
        else RetryQueue.Add(Page.Work.Key);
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

    void SetAwaitingReplacement(FPage& Page, bool bWaiting)
    {
        Replacements.Set(Page.Work.Key, Page.bAwaitingReplacement, bWaiting);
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
        SetAwaitingReplacement(*Page, false);
        Invalidate(*Page);
        SetQueued(*Page, false);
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
        ReusedGeometry -= Page->bGeometry;
        DirtyPages.Remove(Key);
        Pages.Remove(Key);
    }

    void SetPlans(FPlanRef InFinal, FPlanRef InCoarse, bool bTeleport)
    {
        if (!Final || bTeleport || Final->Requested != InFinal->Requested)
        {
            Saves.CancelRetryTurn();
            bCurrentPatch = false;
            Saves.SetWindow(FIntRect(InFinal->Requested.Min / ChunkEdge, InFinal->Requested.Max / ChunkEdge),
                [this](FIntPoint Region) { return FindDeferredSaves(Region); });
            bNeedCoverage = true;
            Coverage.Reset();
        }
        Final = MoveTemp(InFinal);
        Coarse = MoveTemp(InCoarse);
        ++RequestedPlanRevision;
        // A turn may precede a band crossing. Reuse the immutable choice
        // until that bucket is published or this plan retires. Watching
        // never delays a lift unless a newer target actually needs the strip.
        if (bRecheckCoarsening)
        {
            HeldCoarsening.Reset();
            if (bTeleport || ActivePlan->Final->Requested != Final->Requested)
                bRecheckCoarsening = false;
            else if (ActivePlan->Focus.WouldLoseDetail(*ActivePlan->Final, *Final, Displayed))
                HeldCoarsening = ActivePlan->Focus.Region;
        }
    }

    TBitArray<>* FindDeferredSaves(FIntPoint Region) const
    {
        IPyramidVoxelSource* SourceSession = Reader->AccountingSource.Load();
        return SourceSession ? SourceSession->FindDeferredStreamSaves(Region) : nullptr;
    }

    static FPreparedRef PreparePlan(FPlanRef Fine, FPlanRef Bootstrap, const FClipmapStreamView& View,
        uint64 Revision, FStreamGeneration At, uint64 AtGeneration, const FPreparedRef& Previous,
        const FStreamPublishedPlans& Published, ELodExecutionPolicy Policy = ELodExecutionPolicy::GameMode)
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
                        if (!Group.Plan) Group.Plan = Fine;
                        const uint64 Context = Plan->GetContext(Base);
                        for (int32 Y = 0; Y < Layers; ++Y)
                        {
                            const FClipmapPageKey Key{{FIntVector(Base.Coordinate.X, Y, Base.Coordinate.Z), uint8(Lod)}, bCoarse};
                            Result->Ordered.Add({Key, Context, ScoreClipmapPage(Key, View, true)});
                            Result->Keys.Add(Key, Context);
                            (bCoarse ? Group.Coarse : Group.Final).Add(Key);
                        }
                    }
                }
            }
            if (bCoarse) Result->CoarsePages = Result->Ordered.Num();
        }
        // Previous->Ordered and Keys are immutable after preparation. Diff on
        // this worker instead of probing the entire prior layout on the GT.
        if (Previous)
            for (const FPlannedPage& Page : Previous->Ordered)
                if (!Result->Keys.Contains(Page.Key)) Result->Removed.Add(Page.Key);
        Result->Ordered.Sort([](const FPlannedPage& A, const FPlannedPage& B)
        {
            if (A.Key.bCoarse != B.Key.bCoarse) return A.Key.bCoarse;
            if (A.Score != B.Score) return A.Score > B.Score;
            return A.Key.Tile.Coordinate.Y > B.Key.Tile.Coordinate.Y;
        });
        // The previous plan was fully installed before this worker started.
        // Skip unchanged runs on the GT, retaining their pending jobs and
        // revisions. A teleport invalidates every position ticket, even on
        // overlapping tiles, and therefore always installs the full plan.
        if (Previous && Previous->PositionGeneration == AtGeneration)
        {
            int32 Next = Result->Ordered.Num();
            for (int32 Index = Next - 1; Index >= Result->CoarsePages; --Index)
            {
                FPlannedPage& Entry = Result->Ordered[Index];
                const uint64* Prior = Previous->Keys.Find(Entry.Key);
                if (Prior && *Prior == Entry.Context) Entry.SkipTo = Next;
                else Next = Index;
            }
            // Ordered already accounts for eye distance, frustum, velocity
            // and surface height. Both directions of a scale transition
            // require a complete replacement, unlike same-level refreshes.
            const bool bFront = Policy == ELodExecutionPolicy::GameMode
                && FStreamFocus::CanFavorFront(View, Previous->Focus.bReweighted);
            double Best = 0;
            int32 Extra = 0;
            FStreamFocus Candidate;
            for (const auto& Entry : Result->Ordered)
            {
                const FTileKey& Tile = Entry.Key.Tile;
                if (Entry.Key.bCoarse) continue;
                if (Result->Focus.Region)
                {
                    if (++Extra > 512 || Entry.Score + FStreamFocus::MaxFrontGain <= Best) break;
                    if (Tile.Lod != 0 || StreamRegion(Tile) == *Result->Focus.Region) continue;
                }
                const auto* Shown = Published.At(StreamRegion(Tile));
                if (!Shown || !Candidate.Select(Tile, *Shown, View)) continue;
                if (!bFront || Tile.Lod != 0 || Candidate.bCoarsening)
                {
                    Result->Focus = Candidate;
                    break;
                }
                const double Gain = FStreamFocus::FrontGain(Fine->Bands[0], *Candidate.Region, View.Direction);
                if (!Result->Focus.Region || Entry.Score + Gain > Best)
                {
                    Best = Entry.Score + Gain;
                    Candidate.bReweighted = Result->Focus.Region.IsSet();
                    Result->Focus = Candidate;
                }
            }
            // Region order is spatial (LOD, Z, X, Y); adjacent jobs
            // share decoded neighbors. GT consumes this list once.
            if (Result->Focus.Region)
                Result->FocusPages = Result->Groups.FindChecked(*Result->Focus.Region).Final;
        }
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
                if (Existing->Work.Context != Entry.Context)
                {
                    // Sampling halo or draw crop changed. An unrelated save
                    // with the same layout still has a drawable old resident.
                    SetAwaitingReplacement(*Existing, true);
                    ResetDone(*Existing);
                }
                Existing->Work.Plan = Plan;
                Existing->Work.Context = Entry.Context;
                return;
            }
            RemovePage(Key);
        }

        FPage& Page = Pages.Add(Key);
        ++(Key.bCoarse ? Stats.CoarsePages : Stats.FinalPages);
        if (!Key.bCoarse) ChangeUnready(Key.Tile, 1);
        Page.Work.Key = Key;
        SetAwaitingReplacement(Page, bReplacingLayout);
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
        SetQueued(Page, true);
    }

    void EndFocus(double Now, const TCHAR* Reason)
    {
        // GT-observed occupancy, including queue and collection latency.
        // Patch owner time is a subset of control, not worker execution time.
        if (Control.IsValid() || Reading.IsValid())
            Focus.ObserveOwner(OwnerStart, Now, Control.IsValid(), bPatching);
        UE_LOG(LogTemp, Display,
            TEXT("Clipmap focus plan=%llu region=(%d,%d) end=%s elapsed_ms=%.1f receipts=%d pending=%d gpu_reclaims=%lld read_owner_ms=%.1f control_owner_ms=%.1f patch_owner_ms=%.1f front_override=%d retry_batches=%d retry_no_jobs=%d"),
            PlanRevision, Focus.Region->X, Focus.Region->Y, Reason, 1000.0 * (Now - Focus.Started), Focus.Arrivals,
            Replacements.Pending.FindRef(*Focus.Region), GpuReclaims, 1000.0 * Focus.ReadSeconds,
            1000.0 * Focus.ControlSeconds, 1000.0 * Focus.PatchOwnerSeconds, int32(Focus.bReweighted),
            Focus.RetryBatches, Focus.RetryNoJobs);
        Focus = {};
        RetryQueue.Append(MoveTemp(FocusRetries));
    }

    void AdvancePlan(const FClipmapStreamView& View, double Now, double Deadline)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_AdvancePageTableGT);
        ReadyForPublication.Reset();
        if (Planning.IsValid() && Planning.IsReady())
        {
            FPreparedRef Prepared = Planning.Consume();
            if (Prepared && Prepared->PositionGeneration == Position->Load())
            {
                const bool bNewPosition = !ActivePlan || ActivePlan->PositionGeneration != Prepared->PositionGeneration;
                PriorPlan = MoveTemp(ActivePlan);
                bReplacingLayout = PriorPlan.IsValid();
                ActivePlan = MoveTemp(Prepared);
                PlanRevision = ActivePlan->Revision;
                Saves.CancelRetryTurn();
                bCurrentPatch = false;
                HeldCoarsening.Reset();
                bRecheckCoarsening = false;
                Focus = ActivePlan->Focus;
                // A previously prepared bucket can reach the slots while
                // this worker was ranking the next plan.
                if (Focus.Region && !Focus.StillNeeded(Displayed)) Focus = {};
                Focus.Started = Focus.LastMotion = Now;
                FocusCursor = 0;
                FocusRetries.Reset();
                Groups = MoveTemp(ActivePlan->Groups);
                ApplyCursor = RemoveCursor = PriorityCursor = 0;
                // Every queued page in this plan will be visited again by its
                // fresh ranked cursor. Discard retries ordered for the old view.
                RetryQueue.Reset();
                RetryCursor = 0;
                FineBootstrapCursor = ActivePlan->CoarsePages;
                PriorityKeys.Reset();
                for (int32 Lod = 0; Lod < LevelCount; ++Lod)
                {
                    PriorityLodOrder[Lod].Reset();
                    LodCursors[Lod] = 0;
                }
                bProbeCoarseCache = bNewPosition && ActivePlan->CoarsePages > 0;
                PreviouslyResident = GeometryPages;
                ReusedGeometry = GeometryPages;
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
                while (RemoveCursor < ActivePlan->Removed.Num() && FPlatformTime::Seconds() < Deadline)
                    RemovePage(ActivePlan->Removed[RemoveCursor++]);
                if (RemoveCursor == ActivePlan->Removed.Num())
                {
                    // Free the immutable ordered list and its index on the planner pool.
                    (void)AsyncPool(*Workers.Plan(), [Retired = MoveTemp(PriorPlan)]() mutable { Retired.Reset(); });
                }
            }
            while (!PriorPlan && ApplyCursor < ActivePlan->Ordered.Num() && FPlatformTime::Seconds() < Deadline)
            {
                const auto& Entry = ActivePlan->Ordered[ApplyCursor++];
                if (Entry.SkipTo != INDEX_NONE) ApplyCursor = Entry.SkipTo;
                else AddPlannedPage(Entry);
            }
            Stats.TileReuseRate = PreviouslyResident ? double(FMath::Max(0, ReusedGeometry)) / PreviouslyResident : 0.0;
        }
        const bool bApplying = ActivePlan && (PriorPlan || ApplyCursor < ActivePlan->Ordered.Num());
        if (Focus.Region)
        {
            if (!Focus.bPublished && !Focus.StillNeeded(Displayed))
                EndFocus(Now, TEXT("publication_changed"));
            else if (Settings.Policy == ELodExecutionPolicy::GameMode
                && Focus.WouldLoseDetail(*ActivePlan->Final, *Final, Displayed))
            {
                // Prevent a new lift for this superseded group only. Existing
                // render commands and their sequence numbers are immutable.
                HeldCoarsening = Focus.Region;
                EndFocus(Now, TEXT("detail_requested"));
            }
            else if (!Focus.Follow(View, Now, ActivePlan->PositionGeneration == Position->Load()
                && Final->Requested == ActivePlan->Final->Requested))
            {
                bRecheckCoarsening = Settings.Policy == ELodExecutionPolicy::GameMode && Focus.bCoarsening
                    && !Focus.bPublished && RequestedPlanRevision == PlanRevision;
                EndFocus(Now, TEXT("view_changed"));
            }
            // The coarse parent is not displayed until the outgoing children
            // finish their lift. Keep the existing, non-extending focus bound.
            else if (!bApplying && !Replacements.Pending.Contains(*Focus.Region)
                && (!Focus.bCoarsening || Focus.bPublished || Now - Focus.Started >= 4.5))
            {
                // One GT slice before a newer layout can supersede this
                // complete group. Do not defer planning or bypass any vote.
                if (!Focus.bPublished && !Focus.bCoarsening && Settings.Policy == ELodExecutionPolicy::GameMode)
                    ReadyForPublication = Focus.Region;
                EndFocus(Now, TEXT("uploaded"));
            }
        }
        if (!bApplying && !Planning.IsValid() && RequestedPlanRevision != PlanRevision)
        {
            if (Focus.Region)
            {
                if (Settings.Policy == ELodExecutionPolicy::GameMode && Focus.FinishBeforeReplan(Now)) return;
                EndFocus(Now, TEXT("superseded"));
            }
            Planning = AsyncPool(*Workers.Plan(), [Fine = Final, Bootstrap = Coarse, View, Revision = RequestedPlanRevision,
                At = Position, Generation = Position->Load(), Previous = ActivePlan, Published = Displayed,
                Policy = Settings.Policy]
            {
                return PreparePlan(Fine, Bootstrap, View, Revision, At, Generation, Previous, Published, Policy);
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
        while (InvalidatedCursor < Invalidated.Num() && FPlatformTime::Seconds() < Deadline)
        {
            const FClipmapPageKey Key{Invalidated[InvalidatedCursor++], false};
            FPage* Page = Pages.Find(Key);
            if (!Page || Page->bQueued) continue;
            DirtyPages.Add(Key);
            // Re-open an already satisfied vote if the single I/O owner
            // observed a newer dependent brick while this group was filling.
            if (Focus.Matches(Key) && Page->FocusReceipt == PlanRevision) SetAwaitingReplacement(*Page, true);
            ResetDone(*Page);
        }
        if (InvalidatedCursor == Invalidated.Num())
        {
            Invalidated.Reset();
            InvalidatedCursor = 0;
        }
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
            Focus.ObserveOwner(OwnerStart, Now, true, bPatching);
            FStreamControl Result = Control.Consume();
            const bool bExpectedCoverage = bScanningCoverage;
            bScanningCoverage = false;
            Reader->OwnedBytes.Store(0);
            Source = Result.Source;
            if (Result.bPatched) LastPatch = Result.PatchStats;
            Stats.StagingPeak = FMath::Max(Stats.StagingPeak, ActiveControlBaseBytes + Result.Peak);
            if (Result.Coverage && Result.Coverage->Requested == Final->Requested)
                Coverage = MoveTemp(Result.Coverage);
            else if (bExpectedCoverage)
                bNeedCoverage = true;
            bPatching = false;
            if (Result.bPatched)
            {
                Saves.Completed(Now, Result.PatchSeconds, Result.FailedSaves);
                if (!bCurrentPatch) Saves.CancelRetryTurn();
            }
            else if (Saves.RetryRegion) Saves.CancelRetryTurn();
            SourceFailures.Collect(Result);
            if (Result.bSourceFailure) SourceRetryAt = Now + 0.35;
            for (FIntPoint Column : Result.FailedSaves) Saves.Add(Column);
            QueueChanged(Result.Changed);
            Invalidated = MoveTemp(Result.Invalidated);
        }
        if (Reading.IsValid() && Reading.IsReady() && FPlatformTime::Seconds() < Deadline)
        {
            Focus.ObserveOwner(OwnerStart, Now, false, false);
            const FStreamReadBatch& Result = ReadCollection.Emplace(Reading.Consume());
            Reader->OwnedBytes.AddExchange(-int64(Result.Invalidated.GetAllocatedSize()));
            Invalidated = MoveTemp(ReadCollection->Invalidated);
            // A save may have made a region temporarily unreadable during the
            // last coverage scan. Its successful retry can finish here without
            // another save notification. Restore the source mask and T95 base.
            // A new region bake can reveal pre-terrain columns after a header-only
            // scan. Coalesce the rescans on the same I/O reader as the bake.
            if (Result.Source.PyramidRegionsBuilt != Source.PyramidRegionsBuilt
                || Result.Source.PyramidRegionsPatched != Source.PyramidRegionsPatched)
                bGeometryCoverageDirty = true;
            if (Result.Source.SkippedChunks && (Result.Source.PyramidRegionsBuilt != Source.PyramidRegionsBuilt
                || Result.Source.PyramidRegionsPatched != Source.PyramidRegionsPatched
                || Result.Source.StreamingRegionRetries != Source.StreamingRegionRetries))
                bNeedCoverage = true;
            Source = Result.Source;
            Stats.CacheHits += Result.CacheHits;
            // A preceding sample may already include this same region's active scratch.
            Stats.StagingPeak = FMath::Max(Stats.StagingPeak, ActiveReadBaseBytes + Result.Peak);
            SourceFailures.Collect(Result);
            if (Result.bSourceFailure) bNeedCoverage = true;
            if (Saves.RetryRegion && (Result.bSourceFailure || (Result.Ready.IsEmpty() && Result.Meshes.IsEmpty()
                && Result.RegionsReady.IsEmpty()))) Saves.CancelRetryTurn();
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
                Meshing[Slot] = AsyncPool(*Workers.Mesh(), [Input = MoveTemp(Input), Build = Settings, Staging = MeshStaging, Slot]() mutable
                {
                    FStreamMeshOutput Output = BuildStreamMesh(MoveTemp(Input), Build, Staging->Bytes[Slot]);
                    Staging->Bytes[Slot].Store(Output.Page.GetAllocatedSize());
                    return Output;
                });
                break;
            }
        }
    }

    void Read(const FClipmapStreamView& View, double Now, double Deadline, int64 UploadStagingBytes,
        TFunctionRef<uint64(const FClipmapPageKey&)> RetainedContent)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_DispatchIOGT);
        if (Reading.IsValid() || ReadCollection || Control.IsValid() || !ActivePlan || FPlatformTime::Seconds() >= Deadline) return;
        if (!Invalidated.IsEmpty()) return; // Apply each single-owner delta before dispatching another snapshot.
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
        if (View.Velocity.SizeSquared() >= 100.0) LastFlight = Now;
        const bool bMovingHandoff = !Replacements.Pending.IsEmpty() && Now - LastFlight < 0.20
            && Settings.Policy == ELodExecutionPolicy::GameMode;
        const bool bReadRoom = MeshWaiting.Num() < MaxWaitingMeshes && Ready.Num() < 512;
        // A failed save still occupied the sole reader. Let useful pages run
        // during the same bounded turn as a slow successful save. Never hide
        // the source failure or extend the 350ms gate for an idle reader.
        if (bGeometryCoverageDirty && (Now >= NextGeometryCoverage || !PendingIo)) bNeedCoverage = true;
        const bool bPatchAllowed = !bBootstrapping && PendingChanged.IsEmpty() && Now >= SourceRetryAt;
        const bool bRetryTurn = bPatchAllowed && bMovingHandoff && !bNeedCoverage && SourceFailures.bControl
            && Saves.MayYieldAfterFailure(Now, SourceRetryAt, SourceFailures.bPages, PendingIo > 0 && bReadRoom);
        const bool bPatchDue = bPatchAllowed && Saves.Due(Now, PendingIo > 0 || Reader->BlockedPages.Load() > 0,
            bRetryTurn || (bMovingHandoff && !SourceFailures.Any()));
        const auto DispatchControl = [&](bool bPatch)
        {
            TArray<FIntPoint> Columns;
            if (bPatch) Columns = Saves.Take(Now);
            const bool bScan = bNeedCoverage && !bBootstrapping;
            bScanningCoverage = bScan;
            if (bScan)
            {
                bNeedCoverage = bGeometryCoverageDirty = false;
                NextGeometryCoverage = Now + 0.5;
            }
            bCurrentPatch = bPatching = !Columns.IsEmpty();
            OwnerStart = Now;
            ActiveControlBaseBytes = Stats.StagingCurrent;
            // The active draw plan can lag the requested coverage by several
            // frames while its successor is being prepared.
            Control = AsyncPool(*Workers.Io(), [Store = Reader, Plan = Final, DrawPlan = ActivePlan->Final, bScan, Columns = MoveTemp(Columns)]() mutable
            {
                return Store->Control(MoveTemp(Plan), MoveTemp(DrawPlan), MoveTemp(Columns), bScan);
            });
        };
        if (bPatchDue || (Now >= SourceRetryAt && !bBootstrapping && bNeedCoverage))
        {
            DispatchControl(bPatchDue);
            return;
        }
        const bool bProbeThisBatch = bBootstrapping && bProbeCoarseCache;
        const bool bBlocked = Reader->BlockedPages.Load() > 0;
        if (!bReadRoom || (PendingIo <= 0 && !bBlocked)) return;
        TArray<FStreamWork> Jobs;
        const bool bCanFocus = Focus.Region && !PriorPlan && ApplyCursor == ActivePlan->Ordered.Num();
        const auto Budget = FStreamReadBudget::Make(bBootstrapping, bProbeThisBatch,
            !Replacements.Pending.IsEmpty(), bCanFocus, RegularPass);
        const int32 BatchPages = Budget.Capacity;
        Jobs.Reserve(BatchPages);
        const auto AddPage = [&](const FClipmapPageKey& Key, bool bEarlyFine = false)
        {
            if (Jobs.Num() >= BatchPages) return;
            FPage* Page = Pages.Find(Key);
            if (!Page || !Page->bQueued || !Page->Work.Ticket.IsCurrent() || Now < Page->RetryAt) return;
            if (bProbeThisBatch && (!Key.bCoarse || Page->bNeedsBootstrapBake)) return;
            if (bBootstrapping && !Key.bCoarse && !bEarlyFine && !DirtyPages.Contains(Key)) return;
            const uint64* Planned = ActivePlan->Keys.Find(Key);
            if (!Planned || *Planned != Page->Work.Context) return;
            FStreamWork& Job = Jobs.Add_GetRef(Page->Work);
            Job.Plan = Key.bCoarse ? ActivePlan->Coarse : ActivePlan->Final;
            Job.bEarlyFine = bEarlyFine;
            Job.bHandoff = Page->bAwaitingReplacement;
            Job.bFocus = Job.bHandoff && Focus.Matches(Key);
            // A reversal may reclaim an old drawable after its page-table
            // entry went away. Only the normal full content check can reuse it.
            if (Job.bHandoff && !Job.ResidentContent) Job.ResidentContent = RetainedContent(Key);
            SetQueued(*Page, false);
        };
        const int32 RetryEnd = RetryQueue.Num();
        const auto PullRetries = [&](int32 Limit)
        {
            while (Jobs.Num() < Limit && RetryCursor < RetryEnd && FPlatformTime::Seconds() < Deadline)
                AddPage(RetryQueue[RetryCursor++]);
        };
        const auto PullFocus = [&](int32 Target)
        {
            // Refill this small lane with deferred work first so that a
            // partially decoded neighborhood stays hot across I/O batches.
            int32 Pulled = 0;
            while (Jobs.Num() < Target && Pulled < FocusRetries.Num() && FPlatformTime::Seconds() < Deadline)
                AddPage(FocusRetries[Pulled++]);
            if (Pulled) FocusRetries.RemoveAt(0, Pulled, EAllowShrinking::No);
            const auto& Candidates = ActivePlan->FocusPages;
            while (Jobs.Num() < Target && FocusCursor < Candidates.Num() && FPlatformTime::Seconds() < Deadline)
            {
                const auto& Key = Candidates[FocusCursor++];
                const FPage* Candidate = Pages.Find(Key);
                if (Candidate && Candidate->bAwaitingReplacement) AddPage(Key);
            }
        };
        const auto PullRanked = [&](int32 Target)
        {
            while (Jobs.Num() < Target && PriorityCursor < ApplyCursor && FPlatformTime::Seconds() < Deadline)
            {
                const FClipmapPageKey& Key = ActivePlan->Ordered[PriorityKeys.IsEmpty() ? PriorityCursor : PriorityKeys[PriorityCursor]].Key;
                if (bBootstrapping && !Key.bCoarse) break;
                ++PriorityCursor;
                const FPage* Candidate = Pages.Find(Key);
                if (bBootstrapping || (Candidate && Candidate->bAwaitingReplacement)) AddPage(Key);
            }
        };
        const auto PullFromLod = [&](int32 Lod, int32 Target, bool bFair)
        {
            if (!QueuedByLod[Lod] || Jobs.Num() >= Target) return;
            const bool bRanked = !bFair && !PriorityLodOrder[Lod].IsEmpty();
            const TArray<int32>& List = bRanked ? PriorityLodOrder[Lod] : ActivePlan->LodOrder[Lod];
            int32& Cursor = bFair ? FairCursors[Lod] : LodCursors[Lod];
            // Deferred jobs can be behind an exhausted radial cursor. Seek
            // them incrementally, independently of view re-ranks. A sparse
            // ring must not take the entire GT slice away from other lanes.
            if (bFair && Cursor >= List.Num()) Cursor = 0;
            const int32 End = bFair ? FMath::Min(List.Num(), Cursor + IoBatchPages) : List.Num();
            while (Jobs.Num() < Target && Cursor < End && FPlatformTime::Seconds() < Deadline)
            {
                const int32 EntryIndex = List[Cursor];
                if (EntryIndex >= ApplyCursor)
                {
                    if (!bRanked) break;
                    ++Cursor;
                    continue;
                }
                ++Cursor;
                AddPage(ActivePlan->Ordered[EntryIndex].Key);
            }
        };
        Budget.Fill([&] { return Jobs.Num(); }, PullRetries, PullFocus, PullRanked, PullFromLod);
        if (RetryCursor == RetryQueue.Num())
        {
            RetryQueue.Reset();
            RetryCursor = 0;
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
            const int32 FineBatchEnd = FMath::Min(BatchPages, Jobs.Num() + FineDuringBootstrap);
            while (Jobs.Num() < FineBatchEnd && FineBootstrapCursor < ApplyCursor && FPlatformTime::Seconds() < Deadline)
                AddPage(ActivePlan->Ordered[FineBootstrapCursor++].Key, true);
        }
        if (Jobs.IsEmpty() && bRetryTurn && bPatchAllowed && !Saves.IsEmpty())
        {
            // All queued pages may still be in their own retry backoff.
            DispatchControl(true);
            if (Focus.Region) ++Focus.RetryNoJobs;
            return;
        }
        if (Jobs.IsEmpty() && (bProbeThisBatch || !bBlocked)) return;
        if (!bBootstrapping) ++RegularPass;
        check(Jobs.Num() <= BatchPages);
        ActiveIoPages = Jobs.Num();
        if (Saves.PageBatches < 20) ++Saves.PageBatches;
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
        OwnerStart = Now;
        Reading = AsyncPool(*Workers.Io(), [Store = Reader, DrawPlan = ActivePlan->Final, Jobs = MoveTemp(Jobs), Allowance, RegionScratchBudget,
            At = Position, Generation = ActivePlan->PositionGeneration, bAllowBake, bHighThroughput, bUseBootstrapSnapshot,
            bBootstrapping, RetryRegion = bRetryTurn ? Saves.RetryRegion : TOptional<FIntPoint>()]() mutable
        {
            return Store->ReadBatch(MoveTemp(Jobs), MoveTemp(DrawPlan), MoveTemp(At), Generation, Allowance, RegionScratchBudget,
                bAllowBake, bHighThroughput, bUseBootstrapSnapshot, bBootstrapping, RetryRegion);
        });
        if (bRetryTurn && Focus.Region) ++Focus.RetryBatches;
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
        Ranking = AsyncPool(*Workers.Plan(), [Plan = ActivePlan, View, At = Position]()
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
    FStreamReplacementTracker Replacements;
    bool bReplacingLayout = false, bRecheckCoarsening = false;
    FPlanRef Final, Coarse;
    uint64 PlanRevision = 0, RequestedPlanRevision = 0;
    FPreparedRef ActivePlan, PriorPlan;
    FStreamPublishedPlans Displayed;
    FStreamFocus Focus;
    TOptional<FIntPoint> HeldCoarsening, ReadyForPublication;
    TArray<FClipmapPageKey> FocusRetries;
    int32 FocusCursor = 0;
    int64 GpuReclaims = 0;
    TFuture<FPreparedRef> Planning;
    TOptional<FClipmapStreamGroupPlans> Groups;
    int32 ApplyCursor = 0, RemoveCursor = 0, GeometryPages = 0, ReusedGeometry = 0, PreviouslyResident = 0;
    FIntPoint DrawCenter = FIntPoint::ZeroValue;
    FClipmapBandSelection Selection;
    int32 MinY = MinBlockY, Height = MaxBlockY - MinBlockY;
    bool bTeleportOrStartup = true, bProbeCoarseCache = true;
    bool bNeedCoverage = false, bScanningCoverage = false;
    bool bGeometryCoverageDirty = false;
    double NextGeometryCoverage = 0.0;
    FStreamSourceFailures SourceFailures;
    bool bPatching = false, bCurrentPatch = false, bFatalMemory = false;
    double OwnerStart = 0;
    FStreamSaveQueue Saves;
    TSet<FClipmapPageKey> DirtyPages;
    TArray<FIntPoint> PendingChanged;
    TArray<FTileKey> Invalidated;
    int32 InvalidatedCursor = 0;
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
    bool bReadyDrainActive = false;
    TArray<FClipmapPageKey> RetryQueue;
    TArray<int32> PriorityKeys;
    TArray<int32> PriorityLodOrder[LevelCount];
    int32 LodCursors[LevelCount]{};
    int32 FairCursors[LevelCount]{}, QueuedByLod[LevelCount]{};
    uint32 RegularPass = 0;
    TFuture<FRankOrder> Ranking;
    uint64 RankRevision = 0;
    double NextRank = 0.0;
    FClipmapStreamView LastRankView;
    int32 PendingIo = 0, ActiveIoPages = 0, PriorityCursor = 0, RetryCursor = 0, FineBootstrapCursor = 0;
    double SourceRetryAt = 0.0, NextRescan = 0.0, LastFlight = -1.0;

    int64 MeasureStaging(int64* SampledMesh = nullptr) const
    {
        int64 Bytes = Reader->OwnedBytes.Load() + Reader->CachedHaloBytes.Load() + Reader->BlockedBytes.Load();
        Bytes += Invalidated.GetAllocatedSize();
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
    Workers.Start(bProtectedScheduling, MeshThreads);
}

void FClipmapStreamScheduler::StopWorkers()
{
    Workers.Stop();
}

bool FClipmapStreamScheduler::QueueExternalRead(TUniqueFunction<void()>&& Task)
{
    return Workers.QueueExternalRead(MoveTemp(Task));
}

bool FClipmapStreamScheduler::QueueExternalMesh(TUniqueFunction<void()>&& Task)
{
    return Workers.QueueExternalMesh(MoveTemp(Task));
}

int64 FClipmapStreamScheduler::GetExternalStagingLimit()
{
    return Workers.GetExternalStagingLimit();
}

int64 FClipmapStreamScheduler::GetExternalStagingUsedBytes()
{
    return Workers.GetExternalStagingUsedBytes();
}

bool FClipmapStreamScheduler::ReserveExternalStaging(int64 Bytes)
{
    return Workers.ReserveExternalStaging(Bytes);
}

void FClipmapStreamScheduler::ReleaseExternalStaging(int64 Bytes)
{
    Workers.ReleaseExternalStaging(Bytes);
}

FClipmapStreamScheduler::FClipmapStreamScheduler(TSharedRef<IVoxelSource, ESPMode::ThreadSafe> Source, uint64 WorldEpoch,
    FBuildSettings InSettings) : State(MakePimpl<FState>(MoveTemp(Source), WorldEpoch, InSettings))
{
}

FClipmapStreamScheduler::~FClipmapStreamScheduler()
{
    Cancel();
    if (Workers.Plan()) (void)AsyncPool(*Workers.Plan(), [Cancelled = MoveTemp(State)]() mutable { Cancelled.Reset(); });
}

bool FClipmapStreamScheduler::SetCenter(FIntPoint CameraChunk, double Hysteresis, bool bTeleport,
    double Focal, int64 UsedBytes)
{
    check(!State->bReadyDrainActive);
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_StreamCenterGT);
    const bool bFirst = !State->Final;
    if (bTeleport)
    {
        State->Displayed = {};
        State->Position->IncrementExchange();
        State->bProbeCoarseCache = true;
        State->SourceFailures.bPages = false;
    }
    const int32 Outer = State->Radii.Num() - 1;
    const bool bMoved = State->Selection.Update(State->Radii, State->Settings, State->Height, CameraChunk,
        Hysteresis, bFirst || bTeleport, Focal, UsedBytes);
    const FIntPoint DrawCenter = State->Selection.Centers[Outer];
    if (!bTeleport && !bMoved && DrawCenter == State->DrawCenter) return false;
    State->DrawCenter = DrawCenter;
    auto Final = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>();
    Final->Revision = State->RequestedPlanRevision + 1;
    Final->PositionGeneration = State->Position->Load();
    Final->MinY = State->MinY;
    Final->Height = State->Height;
    Final->OuterLod = Outer;
    Final->bSaveWater = State->Reader->Source->UsesSaveWaterSurfaces();
    Final->bHasSky = State->Reader->Source->UsesOverworldPresentation();
    const int32 Radius = State->Settings.Radius;
    Final->Requested = FIntRect((DrawCenter - FIntPoint(Radius)) * ChunkEdge, (DrawCenter + FIntPoint(Radius)) * ChunkEdge);
    for (int32 Lod = 0; Lod <= Outer; ++Lod)
    {
        Final->Bands[Lod] = State->Selection.Bands[Lod];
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
    State->SetPlans(MoveTemp(Final), MoveTemp(Coarse), bTeleport);
    return true;
}

void FClipmapStreamScheduler::Tick(const FClipmapStreamView& View, double Now, double Deadline, int64 UploadStagingBytes,
    TFunctionRef<uint64(const FClipmapPageKey&)> RetainedContent)
{
    check(!State->bReadyDrainActive);
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_SchedulerTimesliceGT);
    if (!State->Final || !Workers.IsReady()) return;
    if (FPlatformTime::Seconds() < Deadline) State->Collect(Now, Deadline);
    if (FPlatformTime::Seconds() < Deadline) State->Mesh();
    // Reserve part of the slice for dispatch even while a new 512-ring page table is being installed.
    const double StageEnd = FPlatformTime::Seconds() + FMath::Max(0.0, Deadline - FPlatformTime::Seconds()) * 0.65;
    State->ApplyChanged(StageEnd);
    State->AdvancePlan(View, Now, StageEnd);
    if (FPlatformTime::Seconds() < Deadline) State->UpdatePriority(View, Now);
    auto& Stats = State->Stats;
    Stats.StagingCurrent = State->MeasureStaging(State->SampledMeshBytes);
    Stats.StagingPeak = FMath::Max(Stats.StagingPeak, Stats.StagingCurrent);
    State->Read(View, Now, Deadline, UploadStagingBytes + Workers.GetExternalStagingUsedBytes(), RetainedContent);
    Stats.PendingIo = FMath::Max(0, State->PendingIo) + State->ActiveIoPages + State->Reader->BlockedPages.Load()
        + int32(State->Reading.IsValid() && !State->ActiveIoPages) + int32(State->Control.IsValid());
    Stats.PendingMesh = State->MeshWaiting.Num();
    for (const auto& Work : State->Meshing) Stats.PendingMesh += Work.IsValid();
    Stats.PendingUpload = State->Ready.Num();
}

void FClipmapStreamScheduler::QueueSavedColumns(TConstArrayView<FIntPoint> Columns)
{
    for (FIntPoint Column : Columns)
        State->Saves.Notify(Column, [this](FIntPoint Region) { return State->FindDeferredSaves(Region); });
}

void FClipmapStreamScheduler::Cancel()
{
    check(!State->bReadyDrainActive);
    State->Reader->bStopped.Store(true);
    State->Epoch->IncrementExchange();
    State->Position->IncrementExchange();
}

const FClipmapStreamPlan& FClipmapStreamScheduler::GetFinalPlan() const { return *State->Final; }
const FClipmapBandSelection& FClipmapStreamScheduler::GetSelection() const { return State->Selection; }
FIntPoint FClipmapStreamScheduler::GetDrawCenter() const { return State->DrawCenter; }
uint64 FClipmapStreamScheduler::GetPlanRevision() const { return State->PlanRevision; }
FIntPoint FClipmapStreamScheduler::GetGroup(const FTileKey& Key) const { return StreamFloorDiv(TileBounds(Key).Min, GroupSpanBlocks); }
FClipmapStreamScheduler::FReadyDrain::FReadyDrain(FClipmapStreamScheduler& InOwner)
    : Owner(InOwner), End(InOwner.State->Ready.Num())
{
    check(IsInGameThread() && !Owner.State->bReadyDrainActive);
    Owner.State->bReadyDrainActive = true;
}

FClipmapStreamScheduler::FReadyDrain::~FReadyDrain()
{
    Finish();
}

bool FClipmapStreamScheduler::FReadyDrain::HasNext() const
{
    return !bFinished && Cursor < End;
}

const FClipmapStreamReady& FClipmapStreamScheduler::FReadyDrain::Peek() const
{
    check(HasNext());
    return Owner.State->Ready[Cursor];
}

bool FClipmapStreamScheduler::FReadyDrain::DiscardStale()
{
    if (!HasNext() || Peek().Ticket.IsCurrent()) return false;
    // Keep stale storage until the one prefix compaction, as before.
    ++Cursor;
    return true;
}

void FClipmapStreamScheduler::FReadyDrain::Take(FClipmapStreamReady& Out)
{
    check(HasNext());
    // The caller already sampled the ticket in the original GT admission
    // sequence. Fence receipt still rechecks it before residency. Do not
    // insert another ticket check after arena allocation.
    Out = MoveTemp(Owner.State->Ready[Cursor++]);
}

void FClipmapStreamScheduler::FReadyDrain::Finish()
{
    if (bFinished) return;
    check(IsInGameThread() && Owner.State->bReadyDrainActive
        && Owner.State->Ready.Num() == End);
    if (Cursor) Owner.State->Ready.RemoveAt(0, Cursor, EAllowShrinking::No);
    bFinished = true;
    Owner.State->bReadyDrainActive = false;
}

FClipmapStreamScheduler::FReadyDrain FClipmapStreamScheduler::DrainReady() { return FReadyDrain(*this); }
int32 FClipmapStreamScheduler::NumReady() const { return State->Ready.Num(); }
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
    return State->bPatching || !State->Saves.IsEmpty() || !State->DirtyPages.IsEmpty()
        || !State->PendingChanged.IsEmpty() || !State->Invalidated.IsEmpty();
}
bool FClipmapStreamScheduler::HasSourceFailure() const { return State->SourceFailures.Any(); }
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

bool FClipmapStreamScheduler::HasCurrentPosition() const
{
    return State->ActivePlan && State->ActivePlan->PositionGeneration == State->Position->Load();
}

TOptional<FIntPoint> FClipmapStreamScheduler::ReadyRefinement() const
{
    const auto& Ready = State->ReadyForPublication;
    return Ready && CanPublishReplacement(*Ready) ? Ready : TOptional<FIntPoint>();
}

bool FClipmapStreamScheduler::CanPublishReplacement(FIntPoint Group) const
{
    // The region map can transiently read zero while a plan is being installed.
    return HasCurrentPosition() && !State->PriorPlan && State->ApplyCursor == State->ActivePlan->Ordered.Num()
        && (!State->HeldCoarsening || *State->HeldCoarsening != Group)
        && !State->Replacements.Pending.Contains(Group);
}

void FClipmapStreamScheduler::NoteGroupPublished(FIntPoint Group, const FClipmapStreamPublication::FPtr& Sent)
{
    const bool bSent = State->Displayed.Publish(Group, Sent, State->Position->Load());
    if (State->bRecheckCoarsening && (!Sent || bSent) && *State->ActivePlan->Focus.Region == Group)
    {
        State->bRecheckCoarsening = false;
        State->HeldCoarsening.Reset();
    }
    if (bSent && Sent->Plan->Revision == State->PlanRevision && State->Focus.Region && *State->Focus.Region == Group)
        State->Focus.bPublished = true;
}

bool FClipmapStreamScheduler::IsPlanned(const FTileKey& Key) const
{
    return State->ActivePlan && State->ActivePlan->Final->Includes(Key);
}

bool FClipmapStreamScheduler::IsCoveragePending() const
{
    return State->bNeedCoverage || State->bScanningCoverage || State->bGeometryCoverageDirty;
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
    if (Current.bAwaitingReplacement && State->Focus.Matches(Page.Key))
    {
        Current.FocusReceipt = State->PlanRevision;
        ++State->Focus.Arrivals;
    }
    if (Page.bSameContent && !Current.bResident && bGeometry) ++State->GpuReclaims;
    State->SetAwaitingReplacement(Current, false);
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
    if (!Page) return;
    if (!Page->bResident)
    {
        // An in-flight reversal may still reference the evicted content stamp.
        if (!Page->bQueued) State->ResetDone(*Page);
        return;
    }
    if (Key.bCoarse) --State->Stats.ReadyCoarsePages;
    Page->Work.ResidentContent = 0;
    Page->bResident = false;
    State->GeometryPages -= Page->bGeometry;
    Page->bGeometry = false;
    State->SetAwaitingReplacement(*Page, true);
    State->ResetDone(*Page);
}

#if WITH_DEV_AUTOMATION_TESTS
namespace ClipmapStreamTests
{
    // Instrument the same reader used by the single-owner queue. No file
    // should be opened and no missing dependency can produce a receipt.
    struct FDirectorySource final : IVoxelSource, IPyramidVoxelSource
    {
        bool bGeometry = false, bExposed = false;
        TArray<FIntPoint> Prepared;
        TArray<FIntPoint> PrepareStreamRegionBatch(TConstArrayView<FTileKey> Keys, int32, int64, int64*) override
        {
            Prepared.Reset();
            for (const auto& Key : Keys) Prepared.Add(StreamRegion(Key));
            return Prepared;
        }
        EPyramidBrickLookup Neighbor = EPyramidBrickLookup::Ready;
        uint64 Revision = 1;
        int32 Unexpected = 0;
        FString Directory;
        IPyramidVoxelSource* GetPyramidSource() override { return this; }
        int32 GetMinY() const override { return -64; }
        int32 GetHeight() const override { return 384; }
        bool SupportsDeferredRegionBake() const override { return true; }
        bool Visit(const FSourceBox&, TFunctionRef<bool(const FSourceVoxel&)>, FString&) override { ++Unexpected; return false; }
        bool ReadBrick(const FTileKey&, FPyramidBrick&, FString&) override { ++Unexpected; return false; }
        void VisitColumns(const FIntRect&, TFunctionRef<void(FIntPoint)>) override { ++Unexpected; }
        bool PatchColumns(TConstArrayView<FIntPoint>, TArray<FIntPoint>&, bool&) override { ++Unexpected; return false; }
        bool GetLayoutStamp(const FIntRect&, uint64&) override { ++Unexpected; return false; }
        const FString& GetPyramidDirectory() const override { return Directory; }
        EPyramidBrickLookup QueryStreamBrick(const FTileKey& Key, uint64& Stamp, bool& Geometry,
            bool& Opaque, bool bAllowBake, bool bBootstrap) override
        {
            Unexpected += bAllowBake || bBootstrap;
            const bool bDiagonal = Key.Coordinate == FIntVector(-1, 4, -1);
            Geometry = bGeometry;
            Opaque = bGeometry && !(bExposed && bDiagonal);
            Stamp = uint64(GetTypeHash(Key)) + (bDiagonal ? Revision : 0);
            return bDiagonal ? Neighbor : EPyramidBrickLookup::Ready;
        }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapDirectoryHandoffTest, "MinecraftVoxelClipmap.Geometry.DirectoryHandoff",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapDirectoryHandoffTest::RunTest(const FString&)
{
    auto Source = MakeShared<ClipmapStreamTests::FDirectorySource, ESPMode::ThreadSafe>();
    FStreamReader Reader(Source, 1);
    if (!TestTrue(TEXT("Directory source started"), Reader.Start())) return false;
    auto Plan = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>();
    Plan->Requested = Plan->Bands[0] = FIntRect(-512, -512, 512, 512);
    FStreamWork Job;
    Job.Key.Tile = {{0, 3, 0}, 0};
    Job.Plan = Plan;
    Job.Context = Plan->GetContext(Job.Key.Tile);
    Job.bHandoff = true;
    auto Generation = MakeShared<TAtomic<uint64>, ESPMode::ThreadSafe>(1);
    Job.Ticket.Epoch = Job.Ticket.Slot = Job.Ticket.Revision = Generation;
    Job.Ticket.WorldEpoch = Job.Ticket.SlotGeneration = Job.Ticket.PageRevision = 1;
    const auto Match = [&](bool bReuse)
    {
        FStreamReadBatch Fast, Normal;
        if (!Reader.Read(Job, Fast, IoBatchLimit, false, false, true)
            || !Reader.Read(Job, Normal, IoBatchLimit, true, false)
            || Fast.Ready.Num() != 1 || Normal.Ready.Num() != 1) return false;
        const auto& Page = Fast.Ready[0];
        Job.ResidentContent = Page.ContentStamp;
        return Page.ContentStamp == Normal.Ready[0].ContentStamp && Page.bSameContent == bReuse
            && Normal.Ready[0].bSameContent == bReuse && Page.Ticket.IsCurrent();
    };
    TestTrue(TEXT("Empty primary receives the normal content stamp"), Match(false) && Match(true));
    Source->bGeometry = true;
    TestTrue(TEXT("Full opaque halo and matching retained content"), Match(false) && Match(true));
    ++Source->Revision;
    TestTrue(TEXT("Changing a diagonal invalidates the old stamp"), Match(false));
    Source->bExposed = true;
    ++Source->Revision;
    for (auto State : {EPyramidBrickLookup::Ready, EPyramidBrickLookup::NeedsBake, EPyramidBrickLookup::Unavailable})
    {
        Source->Neighbor = State;
        FStreamReadBatch Fast;
        TestFalse(TEXT("An exposed or unavailable neighbor requires the regular reader"),
            Reader.Read(Job, Fast, IoBatchLimit, false, false, true));
        TestTrue(TEXT("No duplicate read, false receipt or retry from the probe"),
            Reader.Blocked.IsEmpty() && Fast.Ready.IsEmpty() && Fast.Retries.IsEmpty() && Fast.Deferred.IsEmpty());
    }
    Source->Neighbor = EPyramidBrickLookup::Ready;
    Source->bGeometry = false;
    TArray<FStreamWork> Batch;
    for (int32 I = 0; I < IoBatchPages; ++I)
    {
        FStreamWork& Next = Batch.Add_GetRef(Job);
        Next.Key.Tile.Coordinate = FIntVector(I % 8, 3, I / 8);
        Next.Context = Plan->GetContext(Next.Key.Tile);
    }
    const auto Result = Reader.ReadBatch(MoveTemp(Batch), Plan, Generation, 1, IoBatchLimit, IoLocalReserve,
        true, true, false, false);
    TSet<FTileKey> Receipts;
    for (const auto& Page : Result.Ready) Receipts.Add(Page.Key.Tile);
    TestTrue(TEXT("All 64 jobs received once including the high bit"),
        Result.Ready.Num() == IoBatchPages && Receipts.Num() == IoBatchPages);
    TestTrue(TEXT("The directory probe never prepares regions"), Source->Prepared.IsEmpty());
    const FIntPoint Failed(-1, -1), Other(0, 0);
    auto& Waiting = Reader.Blocked.AddDefaulted_GetRef();
    Waiting.Work = Job;
    Waiting.Regions.Add(Failed);
    Waiting.Regions.Add(Other);
    FStreamReadBatch Turn;
    Reader.PrepareBlockedRegions(Turn, IoLocalReserve, 0, 1, false, TOptional<FIntPoint>(Failed));
    TestTrue(TEXT("Only the region with a failed forced patch waits, retaining its ticket and neighbors"),
        Source->Prepared.Num() == 1 && Source->Prepared[0] == Other && Turn.RegionsReady.IsEmpty()
        && Reader.Blocked.Num() == 1 && Reader.Blocked[0].Regions.Num() == 1
        && Reader.Blocked[0].Regions[0] == Failed);
    Reader.PrepareBlockedRegions(Turn, IoLocalReserve, 0, 1, false, {});
    TestTrue(TEXT("After retry the complete ticket returns once for a fresh read"),
        Source->Prepared.Num() == 1 && Source->Prepared[0] == Failed && Reader.Blocked.IsEmpty()
        && Turn.RegionsReady.Num() == 1 && Turn.RegionsReady[0].Ticket.IsCurrent() && Turn.Ready.IsEmpty());
    Generation->IncrementExchange();
    FStreamReadBatch Expired;
    Reader.Read(Job, Expired, IoBatchLimit, false, false, true);
    TestTrue(TEXT("A stale ticket cannot complete from the directory"), Expired.Ready.IsEmpty());
    TestEqual(TEXT("Directory pass never bakes or decodes"), Source->Unexpected, 0);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapNeighborShellTest, "MinecraftVoxelClipmap.Geometry.NeighborShell",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapNeighborShellTest::RunTest(const FString&)
{
    FPyramidBrick Brick;
    Brick.Cells.SetNumUninitialized(TileCells);
    for (int32 I = 0; I < TileCells; ++I)
    {
        const uint32 Seed = uint32(I) * 2654435761u;
        FPyramidCell& Cell = Brick.Cells[I];
        Cell.Solid = (Seed & PyramidSkyMask) | (I % 4 == 0 ? 0u : PyramidPresent)
            | (I % 4 == 1 ? PyramidOpaque : 0u);
        Cell.Water = I % 5 == 0 ? PyramidPresent | PyramidSurface | (Seed & (PyramidWetLightMask
            | PyramidWetTopMask | PyramidSkyMask)) : Seed & PyramidDryLightMask;
    }
    const FTileKey Key{{-2, 1, 3}, 1};
    const FIntRect Bounds = TileBounds(Key);
    for (int32 Case = 0; Case < 3; ++Case)
    {
        FWorkingTile Dense, Neighbor;
        Dense.Key = Neighbor.Key = Key;
        Dense.Origin = Neighbor.Origin = TileOrigin(Key, -64);
        FIntRect Crop = Bounds;
        if (Case == 1) Crop.Min.X += 16;
        if (Case == 2)
        {
            Brick.Cells.Reset();
            Brick.Uniform = {PyramidKnownAirSky | (15u << 24), 9u};
        }
        FBuildStats Stats;
        DecodePyramidBrick(Brick, Dense, Crop, false, true, Stats);
        DecodeStreamNeighbor(Brick, Neighbor, Crop);
        if (Case == 0)
        {
            TestEqual(TEXT("All 2:1 neighbor samples stored once"), Neighbor.NeighborShell.Num(), 10816);
            TestTrue(TEXT("Neighbor does not store dense face lighting"), Neighbor.GetOccupancyBytes() < Dense.GetOccupancyBytes());
        }
        TBitArray<> Seen(false, FClipmapNeighborShell::Count);
        for (int32 Y = 0; Y < TileEdge; ++Y)
        for (int32 Z = 0; Z < TileEdge; ++Z)
        for (int32 X = 0; X < TileEdge; ++X)
        {
            const FIntVector At(X, Y, Z);
            if (!Case)
            {
                if (At.GetMin() >= 2 && At.GetMax() < TileEdge - 2) continue;
                const int32 Index = FClipmapNeighborShell::Index(At);
                if (Index < 0 || Index >= Seen.Num() || Seen[Index])
                {
                    AddError(TEXT("Overlapping shell cell index"));
                    return false;
                }
                Seen[Index] = true;
            }
            if (Dense.GetOccupancy(At) != Neighbor.GetOccupancy(At) || Dense.GetSky(At) != Neighbor.GetSky(At)
                || Dense.GetBlockLight(At) != Neighbor.GetBlockLight(At)
                || Dense.GetWaterTopDrop(At) != Neighbor.GetWaterTopDrop(At))
            {
                AddError(FString::Printf(TEXT("Changed neighbor sample at %s, case %d"), *At.ToString(), Case));
                return false;
            }
        }
        if (!Case) TestEqual(TEXT("No uninitialized shell indices"), Seen.CountSetBits(), Seen.Num());
    }
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapHandoffDirectionTest, "MinecraftVoxelClipmap.Geometry.HandoffDirection",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapHandoffDirectionTest::RunTest(const FString&)
{
    auto Start = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>();
    Start->Revision = 1;
    Start->PositionGeneration = 8;
    Start->OuterLod = 1;
    Start->Requested = Start->Bands[1] = FIntRect(-512, -512, 512, 512);
    Start->Bands[0] = FIntRect(-256, -256, 0, 256);
    auto Outbound = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>(*Start);
    Outbound->Revision = 2;
    Outbound->Bands[0].Max.X = 64;
    FStreamPublishedPlans Display;
    FStreamFocus Target;
    FClipmapStreamView View;
    View.Position = FVector(-128, 64, 8);
    View.Velocity = FVector(38.4, 0, 0);
    const FTileKey Child{{0, 3, 0}, 0}, Parent = ClipmapParentTile(Child);
    const FIntPoint Region(0, 0);
    const auto Initial = MakeShared<FClipmapStreamPublication, ESPMode::ThreadSafe>(Start, Region);
    Initial->Add(Parent);
    TestTrue(TEXT("The first region is tracked before any complete layout"), Display.Publish(Region, Initial, 8));
    TestFalse(TEXT("An absent page from a partly drawn region does not request a transition"),
        Target.Select({{2, 3, 0}, 0}, *Display.At(Region), View));
    TestTrue(TEXT("Outbound sees finer geometry"), Target.Select(Child, *Display.At(Region), View)
        && !Target.bCoarsening);
    View.Velocity *= -1;
    TestFalse(TEXT("An uncommitted outgoing refinement is not a visible coarsening"),
        Target.Select(Parent, *Display.At(Region), View));
    const auto Refinement = MakeShared<FClipmapStreamPublication, ESPMode::ThreadSafe>(Outbound, Region);
    Refinement->Add(Child);
    const FStreamPublishedPlans WhilePending = Display;
    Display.Publish(Region, Refinement, 8);
    TestTrue(TEXT("A planner snapshot retains the submitted parent until the pending bucket is sent"),
        Target.Select(Child, *WhilePending.At(Region), View) && !Target.bCoarsening);
    TestFalse(TEXT("A delayed bucket invalidates a stale planner choice"), Target.StillNeeded(Display));
    TestTrue(TEXT("A backwards-moving camera still sees the retreating children"),
        Target.Select(Parent, *Display.At(Region), View) && Target.bCoarsening);
    TestFalse(TEXT("Unchanged level does not claim priority"), Target.Select(Child, *Display.At(Region), View));
    TestTrue(TEXT("Another region has not been published"), !Display.At({0, -1}));
    View.Direction *= -1;
    TestFalse(TEXT("Invisible changes cannot hold the camera"), Target.Select(Parent, *Display.At(Region), View));
    Display.Publish(Region, nullptr, 8);
    TestTrue(TEXT("Clearing a bucket removes its history"), !Display.At(Region));
    TestFalse(TEXT("A late upload cannot revive the old position"), Display.Publish(Region, Refinement, 9));
    TestTrue(TEXT("Only currently submitted, nonempty regions occupy history"), Display.Sent.IsEmpty());
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapColdHandoffTest, "MinecraftVoxelClipmap.Geometry.ColdHandoff",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapColdHandoffTest::RunTest(const FString&)
{
    using FPlanner = FClipmapStreamScheduler::FState;
    auto Generation = MakeShared<TAtomic<uint64>, ESPMode::ThreadSafe>(7);
    auto Empty = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>();
    Empty->FirstLod = LevelCount;
    Empty->OuterLod = -1;
    auto A = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>();
    A->Revision = 1;
    A->PositionGeneration = 7;
    A->OuterLod = 1;
    A->Requested = A->Bands[1] = FIntRect(-128, -128, 128, 128);
    A->Bands[0] = FIntRect(-64, -64, 0, 64);
    auto B = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>(*A);
    B->Revision = 2;
    B->Bands[0].Max.X = 64;
    auto C = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>(*B);
    C->Revision = 3;
    C->Bands[0].Min.X = -128;
    FClipmapStreamView View;
    View.Position = FVector(-80, 48, 8);
    const FIntPoint At(0, 0);
    const FTileKey Child{{0, 3, 0}, 0}, Parent = ClipmapParentTile(Child);
    auto Old = MakeShared<FClipmapStreamPublication, ESPMode::ThreadSafe>(A, At);
    Old->Add(Parent);
    FStreamPublishedPlans Sent;
    Sent.Publish(At, Old, 7);
    const auto PlanA = FPlanner::PreparePlan(A, Empty, View, 1, Generation, 7, {}, Sent);
    const auto PlanB = FPlanner::PreparePlan(B, Empty, View, 2, Generation, 7, PlanA, Sent);
    const auto PlanC = FPlanner::PreparePlan(C, Empty, View, 3, Generation, 7, PlanB, Sent);
    const auto* Entry = PlanC->Ordered.FindByPredicate([&](const auto& P) { return P.Key.Tile == Child; });
    TestTrue(TEXT("The child job survives the second recenter"), Entry && Entry->SkipTo != INDEX_NONE);
    TestTrue(TEXT("Cold A -> pending B -> C retains the real refinement despite job reuse"),
        PlanC->Focus.Region && *PlanC->Focus.Region == At && !PlanC->Focus.bCoarsening);
    const auto Reverse = FPlanner::PreparePlan(A, Empty, View, 4, Generation, 7, PlanB, Sent);
    TestFalse(TEXT("A -> pending B -> A has no imaginary demotion"), Reverse->Focus.Region.IsSet());
    auto Late = MakeShared<FClipmapStreamPublication, ESPMode::ThreadSafe>(PlanB->Groups.FindChecked(At).Plan, At);
    Late->Add(Child);
    Sent.Publish(At, Late, 7);
    const auto Return = FPlanner::PreparePlan(A, Empty, View, 5, Generation, 7, PlanC, Sent);
    TestTrue(TEXT("Late plan B submitted after C activation still supplies its own geometry"),
        Sent.At(At)->Plan->Revision == 2 && Return->Focus.Region && Return->Focus.bCoarsening);
    auto Demote = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>(*A);
    Demote->Revision = 5;
    auto Restore = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>(*C);
    Restore->Revision = 6;
    TestTrue(TEXT("Retain submitted children when a new target restores their strip"),
        Return->Focus.WouldLoseDetail(*Demote, *Restore, Sent));
    auto Continue = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>(*Demote);
    Continue->Revision = 6;
    Continue->Bands[0].Min.X = -128;
    TestFalse(TEXT("Continued motion does not block ordinary demotion"),
        Return->Focus.WouldLoseDetail(*Demote, *Continue, Sent));
    TestFalse(TEXT("A settled target cannot hold itself"),
        Return->Focus.WouldLoseDetail(*Demote, *Demote, Sent));
    FStreamFocus AlreadySent = Return->Focus;
    AlreadySent.bPublished = true;
    TestFalse(TEXT("Never revoke a submitted command"), AlreadySent.WouldLoseDetail(*Demote, *Restore, Sent));

    // N: the camera turns within the current band. N+1: the last vote
    // arrives as the player crosses the snap threshold. Hold the asynchronous
    // planner open to exercise the actual publication gate between plans.
    enum class ECase { Turn, ReverseVelocity, AlreadyPublished, Retired, KeepGoing, Teleport, Strict };
    for (ECase Scenario : {ECase::Turn, ECase::ReverseVelocity, ECase::AlreadyPublished, ECase::Retired,
            ECase::KeepGoing, ECase::Teleport, ECase::Strict})
    {
        auto Source = MakeShared<ClipmapStreamTests::FDirectorySource, ESPMode::ThreadSafe>();
        FBuildSettings Build;
        if (Scenario == ECase::Strict) Build.Policy = ELodExecutionPolicy::StrictCaptureMode;
        FClipmapStreamScheduler Scheduler(Source, 1, Build);
        auto& S = Scheduler.State;
        S->Position->Store(7);
        S->Final = Demote;
        S->Coarse = Empty;
        S->PlanRevision = S->RequestedPlanRevision = 5;
        S->Displayed = Sent;
        FClipmapStreamView Flight = View;
        Flight.Velocity = Flight.Direction * 32;
        S->ActivePlan = FPlanner::PreparePlan(Demote, Empty, Flight, 5, S->Position, 7, PlanC, Sent, Build.Policy);
        S->ApplyCursor = S->ActivePlan->Ordered.Num();
        S->Focus = S->ActivePlan->Focus;
        S->Focus.Started = 10;
        S->Replacements.Pending.Add(At, 1);
        if (Scenario == ECase::ReverseVelocity) Flight.Velocity *= -1;
        else Flight.Direction *= -1;
        S->AdvancePlan(Flight, 10.02, 0.0);
        TestTrue(TEXT("Turn ends live priority without clearing the last vote"),
            !S->Focus.Region && S->ActivePlan->Focus.bCoarsening && !Scheduler.CanPublishReplacement(At));
        S->Replacements.Pending.Remove(At);
        TestTrue(TEXT("A stationary camera can retire immediately without a new request"),
            Scheduler.CanPublishReplacement(At));
        auto Posted = MakeShared<FClipmapStreamPublication, ESPMode::ThreadSafe>(Demote, At);
        Posted->Add(Parent);
        if (Scenario == ECase::AlreadyPublished) Scheduler.NoteGroupPublished(At, Posted);
        if (Scenario == ECase::Retired) Scheduler.NoteGroupPublished(At, nullptr);
        if (Scenario == ECase::Teleport) S->Position->IncrementExchange();
        S->SetPlans(Scenario == ECase::KeepGoing ? Continue : Restore, Empty, Scenario == ECase::Teleport);
        TPromise<FPlanner::FPreparedRef> Pending;
        S->Planning = Pending.GetFuture();
        S->AdvancePlan(Flight, 10.42, 0.0);
        Pending.SetValue(FPlanner::FPreparedRef{});
        const bool bGuard = Scenario == ECase::Turn || Scenario == ECase::ReverseVelocity;
        TestTrue(TEXT("Only an unsent, same-generation obsolete demotion is held"),
            S->HeldCoarsening.IsSet() == bGuard && Scheduler.CanPublishReplacement(At)
                == (!bGuard && Scenario != ECase::Teleport));
        if (Scenario != ECase::Teleport)
            TestTrue(TEXT("An unrelated group remains eligible"), Scheduler.CanPublishReplacement(FIntPoint(-1, 0)));
        if (bGuard)
        {
            Scheduler.NoteGroupPublished(At, Posted);
            TestTrue(TEXT("A command already in flight remains authoritative"),
                !S->HeldCoarsening && !S->bRecheckCoarsening && S->Displayed.At(At)
                && S->Displayed.At(At)->Plan->Revision == Demote->Revision && S->Displayed.At(At)->Contains(Parent));
        }
        TestEqual(TEXT("Crossing and publication require no source read"), Source->Unexpected, 0);
    }
    Restore->PositionGeneration = 8;
    TestFalse(TEXT("A teleport drops the previous region"), Return->Focus.WouldLoseDetail(*Demote, *Restore, Sent));
    Sent.Publish(At, nullptr, 7);
    const auto Absent = FPlanner::PreparePlan(A, Empty, View, 6, Generation, 7, PlanC, Sent);
    TestFalse(TEXT("After empty retirement, a previous request cannot stand in for a draw"),
        Absent->Focus.Region.IsSet());

    // A narrow side group is slightly nearer than the wide front.
    auto Start = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>(*A);
    Start->Requested = Start->Bands[1] = FIntRect(-384, -320, 128, 64);
    Start->Bands[0] = FIntRect(-384, -192, 128, 64);
    auto Step = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>(*Start);
    Step->Revision = 2;
    Step->Bands[0].Min.Y = -320;
    const FIntPoint Main(-1, -1), Side(0, -1);
    auto Broad = MakeShared<FClipmapStreamPublication, ESPMode::ThreadSafe>(Start, Main);
    auto Edge = MakeShared<FClipmapStreamPublication, ESPMode::ThreadSafe>(Start, Side);
    Broad->Add({FIntVector(-2, 1, -5), 1});
    Edge->Add({FIntVector(0, 1, -4), 1});
    Sent.Publish(Main, Broad, 7);
    Sent.Publish(Side, Edge, 7);
    View.Position = FVector(-108, 64, -64);
    View.Direction = FVector(0, 0, -1);
    View.Right = FVector(-1, 0, 0);
    const auto Initial = FPlanner::PreparePlan(Start, Empty, View, 1, Generation, 7, {}, Sent);
    const auto Nearest = FPlanner::PreparePlan(Step, Empty, View, 2, Generation, 7, Initial, Sent);
    View.Velocity = View.Direction * 32;
    const auto Forward = FPlanner::PreparePlan(Step, Empty, View, 2, Generation, 7, Initial, Sent);
    const auto Again = FPlanner::PreparePlan(Step, Empty, View, 3, Generation, 7, Forward, Sent);
    const auto Strict = FPlanner::PreparePlan(Step, Empty, View, 2, Generation, 7, Initial, Sent,
        ELodExecutionPolicy::StrictCaptureMode);
    TestTrue(TEXT("Strict capture keeps the original distance leader at speed"),
        Strict->Focus.Region && *Strict->Focus.Region == Side && !Strict->Focus.bReweighted);
    TestTrue(TEXT("At rest prefer the closest visible candidate"),
        Nearest->Focus.Region && *Nearest->Focus.Region == Side);
    TestTrue(TEXT("In flight choose the wider forward strip without changing the layout"),
        Forward->Focus.Region && *Forward->Focus.Region == Main && Forward->Focus.bReweighted
        && Forward->FocusPages.Num() == Forward->Groups.FindChecked(Main).Final.Num()
        && Forward->Keys.Num() == Nearest->Keys.Num());
    TestTrue(TEXT("Never override the distance leader twice in a row"),
        Again->Focus.Region && *Again->Focus.Region == Side && !Again->Focus.bReweighted);
    auto Source = MakeShared<ClipmapStreamTests::FDirectorySource, ESPMode::ThreadSafe>();
    FClipmapStreamScheduler Scheduler(Source, 1, FBuildSettings{});
    auto& S = Scheduler.State;
    S->Position->Store(7);
    S->ActivePlan = Forward;
    S->Final = Step;
    S->Coarse = Empty;
    S->Displayed = Sent;
    S->ApplyCursor = Forward->Ordered.Num();
    S->PlanRevision = S->RequestedPlanRevision = 2;
    S->Focus = Forward->Focus;
    S->Focus.Started = 10;
    S->Replacements.Pending.Add(Main, 1);
    S->AdvancePlan(View, 10.01, 0.0);
    TestFalse(TEXT("Outstanding halo votes cannot gain a publication slot"),
        Scheduler.ReadyRefinement().IsSet());
    S->Replacements.Pending.Remove(Main);
    S->AdvancePlan(View, 10.02, 0.0);
    const auto Ready = Scheduler.ReadyRefinement();
    TestTrue(TEXT("A complete group retains one publication hint after its read focus ends"),
        !S->Focus.Region && Ready && *Ready == Main);
    S->Replacements.Pending.Add(Main, 1);
    TestFalse(TEXT("A late invalidation cancels eligibility"), Scheduler.ReadyRefinement().IsSet());
    S->Replacements.Pending.Remove(Main);
    S->AdvancePlan(View, 10.03, 0.0);
    TestFalse(TEXT("A hint never repeats on subsequent frames"), Scheduler.ReadyRefinement().IsSet());
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapMovingBudgetTest, "MinecraftVoxelClipmap.Geometry.MovingBudget",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapMovingBudgetTest::RunTest(const FString&)
{
    FClipmapStreamView View;
    View.Velocity = FVector(32, 0, 16);
    TestTrue(TEXT("Oblique forward flight"), FStreamFocus::CanFavorFront(View, false));
    View.Direction = FVector(-1, 0, 0);
    TestFalse(TEXT("Looking back restores normal ordering"), FStreamFocus::CanFavorFront(View, false));
    View.Direction = FVector(0, 0, 1);
    TestFalse(TEXT("Sharp turn releases the bias"), FStreamFocus::CanFavorFront(View, false));
    View.Direction = FVector(1, 0, 1).GetSafeNormal();
    View.Velocity = View.Direction * 40;
    TestTrue(TEXT("Diagonal flight"), FStreamFocus::CanFavorFront(View, false));
    const FIntRect Centered(-256, -256, 256, 256);
    const FIntPoint West(-1, -1), East(0, -1);
    TestEqual(TEXT("Equal spans along the boundary"), FStreamFocus::FrontGain(Centered, West, View.Direction),
        FStreamFocus::FrontGain(Centered, East, View.Direction));
    TestFalse(TEXT("One override only"), FStreamFocus::CanFavorFront(View, true));

    FStreamFocus Timed;
    Timed.Region = West;
    Timed.Started = 4;
    Timed.ObserveOwner(3.5, 4.5, true, true);
    Timed.ObserveOwner(4.5, 5, true, false);
    Timed.ObserveOwner(5, 6, false, false);
    TestTrue(TEXT("Charge only overlapping owner intervals and separate scan from patch"),
        Timed.ControlSeconds == 1 && Timed.PatchOwnerSeconds == 0.5 && Timed.ReadSeconds == 1);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapDispatchFairnessTest, "MinecraftVoxelClipmap.Geometry.DispatchFairness",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapDispatchFairnessTest::RunTest(const FString&)
{
    constexpr int32 Retry = LevelCount, Focus = LevelCount + 1, Ranked = LevelCount + 2;
    for (bool bStart : {false, true})
    for (bool bProbe : {false, true})
    for (bool bReplace : {false, true})
    for (bool bFocus : {false, true})
    {
        uint32 Leaders = 0;
        for (uint32 Pass = 0; Pass < FStreamReadBudget::LeadPeriod; ++Pass)
        {
            const auto Budget = FStreamReadBudget::Make(bStart, bProbe, bReplace, bFocus, Pass);
            int32 Count = 0, First = INDEX_NONE;
            int32 Used[LevelCount + 3]{};
            const auto Append = [&](int32 Slot, int32 Target)
            {
                if (Target <= Count) return;
                if (!Count) First = Slot;
                Used[Slot] += Target - Count;
                Count = Target;
            };
            Budget.Fill([&] { return Count; }, [&](int32 N) { Append(Retry, N); },
                [&](int32 N) { Append(Focus, N); }, [&](int32 N) { Append(Ranked, N); },
                [&](int32 Lod, int32 N, bool) { Append(Lod, N); });
            if (Count != (bStart && bProbe ? BootstrapIoBatchPages : IoBatchPages)
                || Used[Focus] != (!bStart && bReplace && bFocus ? IoBatchPages / 2 : 0)
                || (bStart && (!Used[Ranked] || !Used[Retry])))
            {
                AddError(TEXT("A full queue exceeded the dispatch cap or displaced a reserved lane"));
                return false;
            }
            if (bStart) continue;
            for (int32 I = 0; I <= Retry; ++I)
                if (!Used[I]) { AddError(TEXT("A busy LOD or retry queue cannot get a slot")); return false; }
            if ((Pass + 1) % FStreamReadBudget::FifoInterval == 0) Leaders |= 1u << First;
        }
        if (!bStart)
            TestEqual(TEXT("Every level and retries lead a FIFO round under sustained load"),
                Leaders, (1u << (LevelCount + 1)) - 1);
    }
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapHandoffFocusTest, "MinecraftVoxelClipmap.Geometry.HandoffFocus",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapHandoffFocusTest::RunTest(const FString&)
{
    FStreamFocus Focus;
    Focus.Region = FIntPoint(0, -1);
    Focus.Started = 10.0;
    FClipmapStreamView View;
    View.Velocity = FVector(38.4, 0, 0);
    Focus.StartView = View;
    const FClipmapPageKey Child{{FIntVector(0, 3, -1), 0}, false};
    const FClipmapPageKey Halo{{FIntVector(1, 1, -1), 1}, false};
    const FClipmapPageKey Other{{FIntVector(0, 3, 0), 0}, false};
    TestTrue(TEXT("Complete all levels in one group"), Focus.Matches(Child) && Focus.Matches(Halo) && !Focus.Matches(Other));
    TestTrue(TEXT("Forward flight keeps focus"), Focus.Follow(View, 11.0, true));
    TestFalse(TEXT("A blocked group cannot hold a new plan"), Focus.FinishBeforeReplan(11.0));
    Focus.Arrivals = 1;
    TestTrue(TEXT("In-progress work can finish"), Focus.FinishBeforeReplan(11.0));
    TestFalse(TEXT("Stopping releases the newest plan"), Focus.FinishBeforeReplan(11.3));
    TestTrue(TEXT("Motion resumes"), Focus.Follow(View, 13.9, true));
    TestFalse(TEXT("A later request cannot slide the deadline"), Focus.FinishBeforeReplan(13.9));
    View.Velocity *= -1;
    TestFalse(TEXT("Reversal cancels even with a fixed camera direction"), Focus.Follow(View, 14.0, true));
    View = Focus.StartView;
    View.Direction *= -1;
    TestFalse(TEXT("Looking back immediately releases focus"), Focus.Follow(View, 14.0, true));
    View = Focus.StartView;
    View.TanVerticalHalfFov *= 0.5;
    TestFalse(TEXT("Zoom does not finish the prior projection"), Focus.Follow(View, 14.0, true));
    TestFalse(TEXT("Teleport or changed outer crop clears focus"), Focus.Follow(Focus.StartView, 14.0, false));

    TArray<FStreamWork> Jobs;
    for (const auto& Key : {Other, Child, Halo})
    {
        FStreamWork& Job = Jobs.AddDefaulted_GetRef();
        Job.Key = Key;
        Job.bHandoff = true;
        Job.bFocus = Focus.Matches(Key);
    }
    Jobs.StableSort(&FStreamWork::HigherPriority);
    TestTrue(TEXT("Complete the visible group before unrelated retries, preserving spatial order"),
        Jobs[0].Key == Child && Jobs[1].Key == Halo && Jobs[2].Key == Other);

    FStreamReplacementTracker Votes;
    bool bChild = false, bHalo = false;
    Votes.Set(Child, bChild, true);
    Votes.Set(Halo, bHalo, true);
    Votes.Set(Child, bChild, false);
    // A save invalidates the first receipt before its halo completes.
    Votes.Set(Child, bChild, true);
    Votes.Set(Halo, bHalo, false);
    TestTrue(TEXT("A changed source still blocks this handoff"), Votes.Pending.FindRef(*Focus.Region) == 1);
    Votes.Set(Child, bChild, false);
    TestTrue(TEXT("Fresh content unlocks the complete group"), Votes.Pending.IsEmpty());
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapStreamDependencyTest, "MinecraftVoxelClipmap.Geometry.StreamDependencies",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapStreamDependencyTest::RunTest(const FString&)
{
    FClipmapStreamPlan Plan;
    Plan.OuterLod = 2;
    Plan.Height = 160;
    Plan.Requested = FIntRect(-450, -340, 460, 325);
    Plan.Bands[0] = FIntRect(-128, -128, 128, 128);
    Plan.Bands[1] = FIntRect(-256, -256, 256, 256);
    Plan.Bands[2] = FIntRect(-512, -512, 512, 512);
    TMap<FTileKey, TSet<FTileKey>> Expected;
    for (int32 Lod = 0; Lod <= Plan.OuterLod; ++Lod)
    {
        const int32 Span = TileEdge << Lod;
        for (int32 Z = -4; Z < 4; ++Z)
        for (int32 X = -4; X < 4; ++X)
        for (int32 Y = 0; Y * Span < Plan.Height; ++Y)
        {
            const FTileKey Key{FIntVector(X, Y, Z), uint8(Lod)};
            if (!Plan.Includes(Key)) continue;
            TArray<FTileKey, TInlineAllocator<64>> Dependencies;
            Dependencies.Add(Key);
            Plan.GetDependencies(Key, Dependencies);
            for (const FTileKey& Brick : Dependencies) Expected.FindOrAdd(Brick).Add(Key);
        }
    }
    for (const auto& Pair : Expected)
    {
        TSet<FTileKey> Actual;
        AddStreamConsumers(Plan, Pair.Key, Actual);
        if (Actual.Num() != Pair.Value.Num() || !Actual.Includes(Pair.Value))
        {
            AddError(FString::Printf(TEXT("Reverse halo mismatch at %s L%d, expected %d got %d"),
                *Pair.Key.Coordinate.ToString(), Pair.Key.Lod, Pair.Value.Num(), Actual.Num()));
            return false;
        }
    }
    TestTrue(TEXT("Covered clipped edges, region corners, vertical and cross-level neighbors"), Expected.Num() > 400);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapSaveQueueTest, "MinecraftVoxelClipmap.Geometry.SaveFairness",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapSaveQueueTest::RunTest(const FString&)
{
    FStreamSaveQueue Queue;
    const FIntPoint First(-1, -1), Other(-32, -32), Next(0, 0);
    Queue.Add(First);
    Queue.Add(Next);
    Queue.Add(First);
    Queue.Add(Other);
    const auto Batch = Queue.Take(1.0);
    TestTrue(TEXT("One archive per pass, deduplicated"), Batch.Num() == 2 && Batch.Contains(First) && Batch.Contains(Other));
    Queue.Add(First);
    TestFalse(TEXT("Busy view gets page work first"), Queue.Due(1.01, true));
    TestTrue(TEXT("Idle view drains saves immediately"), Queue.Due(1.01, false));
    TestTrue(TEXT("Slow page reads cannot starve saves"), Queue.Due(1.25, true));
    Queue.PageBatches = 8;
    TestTrue(TEXT("Fast reads are limited to eight batches"), Queue.Due(1.02, true));
    TestTrue(TEXT("Busy region cannot overtake older saves"), Queue.Take(1.02).Contains(Next));
    TestTrue(TEXT("Later save in the same region survives"), Queue.Take(1.03).Contains(First) && Queue.IsEmpty());
    Queue.Add(First);
    Queue.Add(Next);
    Queue.Completed(2.0, 1.2);
    TestFalse(TEXT("Expensive save yields once to moving handoffs"), Queue.Due(2.3, true, true));
    TestTrue(TEXT("Stopping releases a pending patch"), Queue.Due(2.3, true, false));
    TestTrue(TEXT("Uncontended save never waits for movement"), Queue.Due(2.01, false, true));
    TestTrue(TEXT("Motion cannot extend the 650ms deadline"), Queue.Due(2.66, true, true));
    Queue.PageBatches = 20;
    TestTrue(TEXT("Fast handoffs yield after 20 passes"), Queue.Due(2.1, true, true));
    TestTrue(TEXT("Slow saves also preserve FIFO"), Queue.Take(2.1).Contains(First));
    Queue.Completed(2.2, 0);
    TestTrue(TEXT("Recovery does not inherit a slow-pass penalty"), Queue.Due(2.46, true, true));
    TestTrue(TEXT("Remaining archive has not been lost"), Queue.Take(2.46).Contains(Next) && Queue.IsEmpty());

    FStreamSourceFailures Failures;
    FStreamControl Failed;
    Failed.bSourceFailure = Failed.bPatched = true;
    Failed.FailedSaves.Add(First);
    Queue.Window = FIntRect(-32, -32, 32, 32);
    for (double Now : {4.0, 6.0, 8.0})
    {
        Failures.Collect(Failed);
        Queue.Add(First);
        Queue.Completed(Now, 0.7, Failed.FailedSaves);
        const auto Yield = [&](double Offset, bool bError, bool bReadable)
        {
            return Queue.MayYieldAfterFailure(Now + Offset, Now + 0.35, bError, bReadable);
        };
        TestTrue(TEXT("Limit the extra turn to the exact failed region and retry window"),
            Queue.RetryRegion && *Queue.RetryRegion == FIntPoint(-1, -1) && !Yield(0.34, false, true)
            && Yield(0.36, false, true) && !Yield(0.66, false, true));
        Queue.Window = FIntRect(0, 0, 32, 32);
        TestFalse(TEXT("Release a region that left the window"), Yield(0.4, false, true));
        Queue.Window = FIntRect(-32, -32, 32, 32);
        TestTrue(TEXT("A failed patch still blocks final readiness"), Failures.Any());
        TestFalse(TEXT("Useful reads can run after a costly failed patch"),
            Queue.Due(Now + 0.36, true, Yield(0.36, Failures.bPages, true)));
        TestTrue(TEXT("No added delay while idle or after independent page failures"),
            !Yield(0.36, false, false) && !Yield(0.36, true, true)
            && Queue.Due(Now + 0.36, true, false));
        TestTrue(TEXT("The deadline applies after every failure"), Queue.Due(Now + 0.66, true, true));
        Queue.PageBatches = 20;
        TestFalse(TEXT("The pass limit outranks the time allowance"), Yield(0.4, false, true));
        Queue.PageBatches = 0;
        Queue.CancelRetryTurn();
        TestFalse(TEXT("A new plan or a batch with no progress cancels the allowance"), Yield(0.4, false, true));
        TestTrue(TEXT("Retry the actual failed region"), Queue.Take(Now + 0.66).Contains(First));
    }
    FStreamControl Recovered;
    Recovered.bPatched = true;
    Failures.Collect(Recovered);
    Queue.Completed(9.0, 0.01);
    TestTrue(TEXT("A successful retry releases the queue and failure gate"),
        !Failures.Any() && !Queue.RetryRegion && Queue.IsEmpty());
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapSaveReentryTest, "MinecraftVoxelClipmap.Geometry.SaveReentry",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapSaveReentryTest::RunTest(const FString&)
{
    FStreamSaveQueue Queue;
    TBitArray<> Saved;
    int32 Probes = 0;
    const auto Lookup = [&](FIntPoint At) -> TBitArray<>*
    {
        ++Probes;
        return At == FIntPoint(-1, -1) ? &Saved : nullptr;
    };
    const FIntRect Home(-32, -32, 32, 32), Away(64, -32, 128, 32), Partial(-8, -32, 56, 32);
    const FIntPoint Edge(-1, -1), Far(-32, -32), Live(-2, -1);
    Queue.SetWindow(Home, Lookup);
    Queue.SetWindow(Away, Lookup);
    Queue.Notify(Edge, Lookup);
    Queue.Notify(Edge, Lookup);
    Queue.Notify(Far, Lookup);
    Queue.Notify(FIntPoint(30000, 40000), Lookup);
    TestTrue(TEXT("Late saves coalesce on a retained region without scheduling remote I/O"),
        Queue.IsEmpty() && Queue.DeferredCount == 2 && Saved.Num() == 1024 && Saved.CountSetBits() == 2);
    Probes = 0;
    Queue.SetWindow(Away, Lookup);
    TestEqual(TEXT("A fixed window never polls old regions"), Probes, 0);
    Queue.SetWindow(Partial, Lookup);
    Queue.Notify(Live, Lookup);
    Queue.Notify(Edge, Lookup);
    if (!TestFalse(TEXT("Returning strip is activated"), Queue.IsEmpty())) return false;
    const auto Batch = Queue.Take(1.0);
    TestTrue(TEXT("Only the entering part shares the live patch"),
        Batch.Num() == 2 && Batch.Contains(Edge) && Batch.Contains(Live) && Queue.DeferredCount == 1);
    Queue.SetWindow(Home, Lookup);
    if (!TestFalse(TEXT("Second part enters without crossing another archive boundary"), Queue.IsEmpty())) return false;
    const auto Rest = Queue.Take(2.0);
    TestTrue(TEXT("Reverse trip revalidates every saved column once"),
        Rest.Num() == 1 && Rest.Contains(Far) && Queue.IsEmpty() && Saved.IsEmpty() && Queue.DeferredCount == 0);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapSourceRecoveryTest, "MinecraftVoxelClipmap.Geometry.SourceRecovery",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapSourceRecoveryTest::RunTest(const FString&)
{
    FStreamSourceFailures Failures;
    FStreamControl Control;
    FStreamReadBatch Pages;
    Control.bSourceFailure = true;
    Failures.Collect(Control);
    Failures.Collect(Pages);
    TestTrue(TEXT("Page success cannot clear a failed coverage scan"), Failures.Any());
    Control.bSourceFailure = false;
    Failures.Collect(Control);
    TestFalse(TEXT("Hot-cache coverage can recover without a new page"), Failures.Any());
    Pages.bSourceFailure = true;
    Failures.Collect(Pages);
    Failures.Collect(Control);
    TestTrue(TEXT("A successful scan cannot clear a page failure"), Failures.Any());
    Pages.bSourceFailure = false;
    Failures.Collect(Pages);
    TestFalse(TEXT("Successful read restores page state"), Failures.Any());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapReplacementTrackerTest, "MinecraftVoxelClipmap.Geometry.ReplacementReadiness",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapReplacementTrackerTest::RunTest(const FString&)
{
    FStreamReplacementTracker Tracker;
    const FClipmapPageKey Parent{{FIntVector(-1, 0, 0), 1}, false};
    const FClipmapPageKey Halo{{FIntVector(-3, 0, 0), 0}, false};
    const FIntPoint Region(-1, 0);
    bool bParent = false, bHalo = false;
    Tracker.Set(Parent, bParent, true);
    Tracker.Set(Halo, bHalo, true);
    Tracker.Set(Halo, bHalo, true);
    TestEqual(TEXT("Repeated invalidation is counted once"), Tracker.Pending.FindRef(Region), 2);
    TestFalse(TEXT("Other regions remain independent"), Tracker.Pending.Contains(FIntPoint::ZeroValue));
    Tracker.Set(Parent, bParent, false);
    TestTrue(TEXT("Changed sampling halo still blocks"), Tracker.Pending.Contains(Region));
    Tracker.Set(Halo, bHalo, false);
    Tracker.Set(Halo, bHalo, false);
    TestTrue(TEXT("Empty receipt or reversal releases the region once"), Tracker.Pending.IsEmpty());
    return true;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapReadyDrainTest, "MinecraftVoxelClipmap.Architecture.ReadyDrain",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapReadyDrainTest::RunTest(const FString&)
{
    auto Source = MakeShared<ClipmapStreamTests::FDirectorySource, ESPMode::ThreadSafe>();
    FClipmapStreamScheduler Scheduler(Source, 1, FBuildSettings{});
    auto Generation = MakeShared<TAtomic<uint64>, ESPMode::ThreadSafe>(3);
    auto Add = [&](uint64 Stamp, bool bCurrent)
    {
        auto& Page = Scheduler.State->Ready.AddDefaulted_GetRef();
        Page.ContentStamp = Stamp;
        Page.Ticket.Epoch = Page.Ticket.Slot = Page.Ticket.Revision = Generation;
        Page.Ticket.WorldEpoch = bCurrent ? 3 : 2;
        Page.Ticket.SlotGeneration = Page.Ticket.PageRevision = 3;
    };
    Add(1, false);
    Add(2, true);
    Add(3, true);
    Add(4, true);
    {
        auto Drain = Scheduler.DrainReady();
        TestTrue(TEXT("Stale head is discarded"), Drain.DiscardStale());
        TestFalse(TEXT("Current head is not discarded"), Drain.DiscardStale());
        TestEqual(TEXT("Current head remains first"), Drain.Peek().ContentStamp, uint64(2));
        FClipmapStreamReady Accepted;
        Drain.Take(Accepted);
        TestEqual(TEXT("Ownership taken exactly in order"), Accepted.ContentStamp, uint64(2));
        TestEqual(TEXT("Budget rejection leaves rejected head intact"), Drain.Peek().ContentStamp, uint64(3));
        Drain.Finish();
        Drain.Finish();
        TestFalse(TEXT("Finished drain cannot advance"), Drain.HasNext());
    }
    TestEqual(TEXT("Only accepted prefix removed"), Scheduler.NumReady(), 2);
    {
        auto Drain = Scheduler.DrainReady();
        TestEqual(TEXT("Blocked page retried first"), Drain.Peek().ContentStamp, uint64(3));
        // Destructor must compact prefix when no explicit Finish.
        FClipmapStreamReady Accepted;
        Drain.Take(Accepted);
        TestEqual(TEXT("Second retry takes exactly blocked head"), Accepted.ContentStamp, uint64(3));
        TestEqual(TEXT("Remaining FIFO order"), Drain.Peek().ContentStamp, uint64(4));
    }
    TestEqual(TEXT("Destructor compacts consumed prefix"), Scheduler.NumReady(), 1);
    Generation->IncrementExchange();
    {
        auto Drain = Scheduler.DrainReady();
        TestTrue(TEXT("Late generation invalidation discards stale ticket"), Drain.DiscardStale());
        TestFalse(TEXT("Drain is bounded at original end"), Drain.HasNext());
        TestFalse(TEXT("Exhausted drain cannot discard again"), Drain.DiscardStale());
    }
    TestEqual(TEXT("All handled pages removed"), Scheduler.NumReady(), 0);
    return !HasAnyErrors();
}

#endif
}
