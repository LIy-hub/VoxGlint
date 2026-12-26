#include "ClipmapExternalLodCoverageRuntime.h"
#include "ClipmapRingComponent.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace MinecraftVoxelClipmap
{
DEFINE_LOG_CATEGORY_STATIC(LogExternalLodCoverage, Log, All);

namespace
{
// Bounds the references and their worker views even if the raw page budget is filled with small pages.
static_assert(int64(FExternalLodCoverageSnapshot::PageLimit)
    * (sizeof(FExternalLodCoveragePagePtr) + sizeof(FExternalLodCoveragePage)) <= 8 * 1024 * 1024);
constexpr double CoverageMeasureInterval = 0.25;
TAtomic<bool> CoverageWorkerBusy{false};

bool IntersectsSquare(const FIntRect& Square, int64 X, int64 Z, int32 Edge)
{
    return X < Square.Max.X && Z < Square.Max.Y && X + Edge > Square.Min.X && Z + Edge > Square.Min.Y;
}

int32 CoverageWordCount(const FExternalLodPage& Page)
{
    return Page.Covered && Page.Covered < Page.NumColumns() ? FMath::DivideAndRoundUp(Page.NumColumns(), 64) : 0;
}

void MeasureBand(FExternalLodCoverageStatus& Status, FExternalLodCoverageBand& Band,
    const FExternalLodCoverageQuery& Query, TConstArrayView<FExternalLodCoveragePage> Pages,
    const TMap<FIntPoint, uint32>& NearSections)
{
    if (Status.State != EExternalLodCoverageState::Measured) return;
    const auto Result = MeasureExternalLodCoverage(Query, Pages, NearSections);
    if (Result.Error != EExternalLodCoverageError::None)
    {
        Status.State = Result.Error == EExternalLodCoverageError::CapacityExceeded
            ? EExternalLodCoverageState::CapacityExceeded : EExternalLodCoverageState::InvalidInput;
        return;
    }
    Band = {Result.RequiredColumns, Result.RequiredVolume, Result.NativeFullHeightColumns, Result.NativeVolume,
        Result.FullHeightColumns, Result.KnownVolume, Result.FullHeightColumnsAtDetail, Result.KnownVolumeAtDetail,
        Result.FirstMissing, Result.FirstTooCoarse};
}
}

int64 FExternalLodPage::GetBytes() const
{
    // Reserve the eventual snapshot while the page is still waiting on materials.
    // Admission can then replace the pending page without expanding its reservation.
    const int32 Words = CoverageWordCount(*this);
    using FCoverageAllocation = SharedPointerInternals::TIntrusiveReferenceController<
        FExternalLodCoveragePageSnapshot, ESPMode::ThreadSafe>;
    const int64 CoverageBytes = Covered ? sizeof(FCoverageAllocation) + (Words > 1 ? Words * sizeof(uint64) : 0) : 0;
    return sizeof(*this) + Columns.GetAllocatedSize() + Spans.GetAllocatedSize() + PackedColumns.GetAllocatedSize()
        + MaterialKeys.GetAllocatedSize() + CoverageBytes;
}

FExternalLodCoveragePagePtr MakeExternalLodCoverageSnapshot(const FExternalLodPage& Page)
{
    if (!Page.Covered) return {};
    auto Snapshot = MakeShared<FExternalLodCoveragePageSnapshot, ESPMode::ThreadSafe>();
    Snapshot->Key = Page.Key;
    Snapshot->Height = Page.Height;
    Snapshot->Edge = uint8(Page.Width);
    Snapshot->WordCount = uint8(CoverageWordCount(Page));
    if (Snapshot->WordCount)
    {
        if (Snapshot->WordCount > 1) Snapshot->ExtraKnown = MakeUnique<uint64[]>(Snapshot->WordCount);
        uint64* Known = Snapshot->ExtraKnown ? Snapshot->ExtraKnown.Get() : &Snapshot->InlineKnown;
        FMemory::Memzero(Known, Snapshot->WordCount * sizeof(uint64));
        for (int32 Index = 0; Index < Page.NumColumns(); ++Index)
        {
            if (Page.IsKnownColumn(Index))
                Known[Index >> 6] |= 1ull << (Index & 63);
        }
    }
    return Snapshot;
}

bool FExternalLodCoverageSnapshot::Capture(const TMap<FExternalLodKey, FExternalLodCoveragePagePtr>& Ledger,
    const FIntRect& RequestedSquare, const FIntRect& NearMaskBounds, const TMap<FIntPoint, uint32>& NearSections)
{
    Pages.Reset(FMath::Min(Ledger.Num(), PageLimit));
    for (const auto& Pair : Ledger)
    {
        const auto& Page = Pair.Value;
        const FIntVector Origin = Page->Key.Origin;
        if (!IntersectsSquare(RequestedSquare, Origin.X, Origin.Z, int32(Page->Edge) << Page->Key.Detail)) continue;
        if (Pages.Num() == PageLimit) return false;
        Pages.Add(Page);
    }

    Near.Reset();
    Near.Reserve(FMath::Min(NearSections.Num(), NearChunkLimit));
    for (const auto& Pair : NearSections)
    {
        if (!Pair.Value || !NearMaskBounds.Contains(Pair.Key)
            || !IntersectsSquare(RequestedSquare, int64(Pair.Key.X) * ChunkEdge, int64(Pair.Key.Y) * ChunkEdge, ChunkEdge))
            continue;
        if (Near.Num() == NearChunkLimit) return false;
        Near.Add(Pair.Key, Pair.Value);
    }
    return true;
}

void FExternalLodCoverageRuntime::ResetLayout()
{
    Ledger.Reset();
    Receipt.Reset();
    Accepted.Reset();
    Status = {};
    IssuedNearMask = 0;
    NextMeasureAt = 0;
    bPublicationDirty = true;
    bLoggedLargeSnapshot = false;
    // Retain the handle until it completes. A new layout still gets only one worker.
}

void FExternalLodCoverageRuntime::ApplyPage(const FExternalLodKey& Key, FExternalLodCoveragePagePtr Page)
{
    if (Page) Ledger.Add(Key, MoveTemp(Page));
    else Ledger.Remove(Key);
    bPublicationDirty = true;
}

void FExternalLodCoverageRuntime::Advance(const FExternalLodConfig& Target, const FExternalLodConfig& Committed,
    uint64 PageRevision, FIntPoint CenterBlock, int32 MaxVoxel, bool bNearMaskReady, uint64 NearMaskRevision,
    const FIntRect& NearMaskBounds, const TMap<FIntPoint, uint32>& NearSections)
{
    check(IsInGameThread());
    TOptional<FWorkerResult> Finished;
    if (Worker.IsValid() && Worker.IsCompleted())
    {
        Finished = Worker.GetResult();
        Worker = {};
    }
    if (!Committed.Epoch || Target.Epoch != Committed.Epoch || Target.Source != Committed.Source
        || Target.World != Committed.World)
    {
        Accepted.Reset();
        Status = {};
        return;
    }
    if (!bNearMaskReady)
    {
        Accepted.Reset();
        Status = {};
        Status.State = EExternalLodCoverageState::AwaitingPublication;
        return;
    }
    if (bPublicationDirty || IssuedNearMask != NearMaskRevision)
    {
        if (!Receipt) Receipt = MakeShared<FStreamSlotReceipt, ESPMode::ThreadSafe>();
        IssuedNearMask = NearMaskRevision;
        bPublicationDirty = false;
        // Geometry slots, near-mask texture updates and mask routes were all queued earlier this tick.
        PublishClipmapStreamReceipt(Receipt.ToSharedRef(), ++NextPublication);
    }

    const FQueryKey Key{Committed.World.Serial, Committed.Epoch, Committed.Source, PageRevision, NextPublication,
        NearMaskRevision, CenterBlock, Committed.Radius, MaxVoxel, Committed.World.MinY, Committed.World.Height};
    const uint64 Applied = Receipt ? Receipt->Sequence.Load() : 0;
    const bool bApplied = Applied && Applied == Key.Publication;
    if (bApplied && Finished && Finished->Key == Key)
    {
        Status = MoveTemp(Finished->Value);
        Accepted = Key;
    }
    if (bApplied && Accepted && *Accepted == Key) return;
    Accepted.Reset();
    Status = {};
    Status.State = bApplied ? EExternalLodCoverageState::Measuring : EExternalLodCoverageState::AwaitingPublication;
    Status.WorldSerial = Key.WorldSerial;
    Status.Epoch = Key.Epoch;
    Status.PageRevision = Key.PageRevision;
    Status.Publication = Key.Publication;
    Status.AppliedPublication = Applied;
    Status.NearMaskRevision = Key.NearMaskRevision;
    Status.CenterBlock = CenterBlock;
    Status.RadiusChunks = Key.RadiusChunks;
    Status.MaxVoxel = Key.MaxVoxel;
    Status.PageCount = Ledger.Num();
    if (!bApplied) return;
    Status.RenderFrame = Receipt->RenderFrame.Load();
    const double Now = FPlatformTime::Seconds();
    if (Worker.IsValid() || Now < NextMeasureAt || CoverageWorkerBusy.Exchange(true)) return;
    NextMeasureAt = Now + CoverageMeasureInterval;

    const FIntPoint Radius(Key.RadiusChunks * ChunkEdge);
    FExternalLodCoverageSnapshot Snapshot;
    if (!Snapshot.Capture(Ledger, FIntRect(CenterBlock - Radius, CenterBlock + Radius + FIntPoint(1)),
        NearMaskBounds, NearSections))
    {
        CoverageWorkerBusy.Store(false);
        Status.State = EExternalLodCoverageState::CapacityExceeded;
        Accepted = Key;
        return;
    }
    if (!bLoggedLargeSnapshot && Ledger.Num() > 65'536)
    {
        bLoggedLargeSnapshot = true;
        UE_LOG(LogExternalLodCoverage, Display, TEXT("Native coverage snapshot world=%u epoch=%u revision=%llu "
            "ledger=%d requestedSquarePages=%d outsideSquarePages=%d measuredNearChunks=%d"),
            Key.WorldSerial, Key.Epoch, Key.PageRevision, Ledger.Num(), Snapshot.Pages.Num(),
            Ledger.Num() - Snapshot.Pages.Num(), Snapshot.Near.Num());
    }

    Worker = UE::Tasks::Launch(UE_SOURCE_LOCATION,
        [Key, Initial = Status, Snapshot = MoveTemp(Snapshot)]() mutable
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_MeasureNativeCoverage);
            ON_SCOPE_EXIT { CoverageWorkerBusy.Store(false); };
            TArray<FExternalLodCoveragePage> Views;
            Views.Reserve(Snapshot.Pages.Num());
            for (const auto& Page : Snapshot.Pages) Views.Add(Page->View());
            FExternalLodCoverageQuery Query{Key.CenterBlock, 0, Key.RadiusChunks * ChunkEdge, Key.MinY, Key.Height,
                uint8(FMath::FloorLog2(uint32(Key.MaxVoxel))), EExternalLodCoverageFootprint::Square};
            Initial.State = EExternalLodCoverageState::Measured;
            MeasureBand(Initial, Initial.RequestedSquare, Query, Views, Snapshot.Near);
            Query.Footprint = EExternalLodCoverageFootprint::Circle;
            Query.OuterRadius = FMath::Min(Key.RadiusChunks, 256) * ChunkEdge;
            MeasureBand(Initial, Initial.CircleTo256, Query, Views, Snapshot.Near);
            if (Key.RadiusChunks > 256)
            {
                Query.InnerRadius = 256 * ChunkEdge;
                Query.OuterRadius = Key.RadiusChunks * ChunkEdge;
                MeasureBand(Initial, Initial.CircleBeyond256, Query, Views, Snapshot.Near);
            }
            return FWorkerResult(Key, MoveTemp(Initial));
        }, UE::Tasks::ETaskPriority::BackgroundNormal);
}
}
