#include "VoxelClipmapActor.h"

#include "ClipmapShaderPlatform.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "ClipmapExternalLodRenderer.h"
#include "ClipmapRingComponent.h"
#include "ClipmapStreamScheduler.h"
#include "ClipmapSunOcclusion.h"
#include "ClipmapTileComponent.h"
#include "ClipmapVertexFactory.h"
#include "Engine/Texture2D.h"
#include "Engine/Texture2DArray.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "MinecraftAnvil.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "PSOPrecache.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "RenderCommandFence.h"
#include "Rendering/Texture2DResource.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "UObject/ConstructorHelpers.h"
#include "UObject/StrongObjectPtr.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

using namespace MinecraftVoxelClipmap;

DEFINE_LOG_CATEGORY_STATIC(LogVoxelClipmap, Log, All);

static TAutoConsoleVariable<int32> CVarClipmapWaterbedLighting(TEXT("mcue.Clipmap.WaterbedLighting"), 1,
    TEXT("Render fine water receivers with the live terrain lighting inputs."));

namespace
{
constexpr int32 UploadLimit = 8;
constexpr int32 RetirementLimit = 12;
constexpr int32 RecenterChunks = 4;
constexpr float EdgeFadeStart = 0.86f;
constexpr double ChunkCm = BlockCentimeters * ChunkEdge;

TAutoConsoleVariable<int32> CVarClipmapUploadKiB(TEXT("mcue.Clipmap.UploadKiBPerFrame"), 768,
    TEXT("Process-wide clipmap geometry upload budget in KiB per frame. One oversize tile can advance alone."));
TAutoConsoleVariable<int32> CVarClipmapBackend(TEXT("r.VoxGlint.Clipmap.Backend"), 1,
    TEXT("Distant terrain renderer. 0: Legacy tile components, 1: PackedArena. Capture locks keep the active backend."));
TAutoConsoleVariable<int32> CVarPyramidCache(TEXT("r.VoxGlint.Clipmap.PyramidCache"), 1,
    TEXT("Anvil clipmap storage. 0: legacy MCA reader. 1: voxel pyramid. Capture locks defer switching."));

TAutoConsoleVariable<int32> CVarIncrementalStreaming(TEXT("r.VoxGlint.Clipmap.IncrementalStreaming"), 1,
    TEXT("Pyramid streaming: 0 keeps the complete-layout path; 1 pages through the packed arena."));
TAutoConsoleVariable<float> CVarStreamHysteresis(TEXT("r.VoxGlint.Clipmap.RecenterHysteresis"), 0.5f,
    TEXT("Incremental ring recenter threshold in tile widths, applied before alignment to the parent ring."));

bool GetRequestedIncrementalStreaming()
{
    static const bool bInitialized = []
    {
        FString Value;
        if (FParse::Value(FCommandLine::Get(), TEXT("ClipmapIncrementalStreaming="), Value))
        {
            if (Value == TEXT("0") || Value == TEXT("1"))
                CVarIncrementalStreaming->Set(Value == TEXT("1") ? 1 : 0, ECVF_SetByCommandline);
            else UE_LOG(LogVoxelClipmap, Warning, TEXT("ClipmapIncrementalStreaming expects 0 or 1."));
        }
        return true;
    }();
    (void)bInitialized;
    return CVarIncrementalStreaming.GetValueOnGameThread() != 0;
}

bool GetRequestedPyramidCache()
{
    static const bool bInitialized = []
    {
        FString Value;
        if (FParse::Value(FCommandLine::Get(), TEXT("ClipmapPyramidCache="), Value))
        {
            if (Value == TEXT("0") || Value == TEXT("1"))
                CVarPyramidCache->Set(Value == TEXT("1") ? 1 : 0, ECVF_SetByCommandline);
            else UE_LOG(LogVoxelClipmap, Warning, TEXT("ClipmapPyramidCache expects 0 or 1."));
        }
        return true;
    }();
    (void)bInitialized;
    return CVarPyramidCache.GetValueOnGameThread() != 0;
}

EClipmapBackend GetRequestedBackend()
{
    static const bool bInitialized = []
    {
        FString Value;
        if (FParse::Value(FCommandLine::Get(), TEXT("ClipmapBackend="), Value))
        {
            if (Value == TEXT("0") || Value == TEXT("1"))
            {
                CVarClipmapBackend->Set(Value == TEXT("0") ? 0 : 1, ECVF_SetByCommandline);
            }
            else
            {
                UE_LOG(LogVoxelClipmap, Warning, TEXT("ClipmapBackend expects 0 (Legacy) or 1 (PackedArena)."));
            }
        }
        return true;
    }();
    (void)bInitialized;
    return CVarClipmapBackend.GetValueOnGameThread() == 0 ? EClipmapBackend::Legacy : EClipmapBackend::PackedArena;
}

int32 ChunkDistance(FIntPoint A, FIntPoint B)
{
    return FMath::Max(FMath::Abs(A.X - B.X), FMath::Abs(A.Y - B.Y));
}

FIntRect TileChunkBounds(const FTileKey& Key)
{
    const int32 Width = TileEdge * Key.GetVoxelSize() / ChunkEdge;
    const FIntPoint Base(Key.Coordinate.X * Width, Key.Coordinate.Z * Width);
    return FIntRect(Base, Base + FIntPoint(Width));
}

// Shared by all clipmap actors. A stalled RenderThread cannot accumulate several frames of uploads.
struct FUploadBudget
{
    bool TryClaim(int64 Bytes, int32 PresetKiB, bool bThrottleLoading)
    {
        if (Frame != GFrameCounter)
        {
            Frame = GFrameCounter;
            Remaining = Fence.IsFenceComplete() ? UploadLimit : 0;
            UsedBytes = 0;
        }
        int32 LimitKiB = (CVarClipmapUploadKiB->GetFlags() & ECVF_SetByMask) != ECVF_SetByConstructor
            ? CVarClipmapUploadKiB.GetValueOnGameThread() : PresetKiB;
        if (bThrottleLoading) LimitKiB = FMath::Min(LimitKiB, 768);
        const int64 Limit = int64(FMath::Max(1, LimitKiB)) * 1024;
        if (Remaining == 0 || (UsedBytes > 0 && UsedBytes + Bytes > Limit))
        {
            return false;
        }
        --Remaining;
        UsedBytes += Bytes;
        return true;
    }

    FRenderCommandFence Fence;
    uint64 Frame = MAX_uint64;
    int32 Remaining = 0;
    int64 UsedBytes = 0;
};

FUploadBudget GUploadBudget;

struct FClipmapProjectionStartup
{
    double Reference = 0;
    double Since = 0;
    bool bReady = false;

    double Sample(double Pixels, double Now)
    {
        if (!(Pixels > 0)) return 0;
        if (bReady) return Pixels;
        // The client animates its FOV from a narrow initial view. Start the
        // preset immediately, but defer speculative pages until it settles.
        if (!Reference || FMath::Abs(Pixels - Reference) > Reference * 0.05)
        {
            Reference = Pixels;
            Since = Now;
        }
        bReady = Now - Since >= 0.25;
        return bReady ? Pixels : 0;
    }
};

class FClipmapVisibility final : public FWorldSceneViewExtension
{
public:
    FClipmapVisibility(const FAutoRegister& AutoRegister, UWorld* World)
        : FWorldSceneViewExtension(AutoRegister, World) {}

    void SetupViewFamily(FSceneViewFamily&) override {}
    void SetupView(FSceneViewFamily&, FSceneView& View) override
    {
        // Game thread. Use the actual constrained output rect and projection of the
        // last game view. Dynamic resolution should not re-page the world every frame.
        if (!View.bIsGameView || View.bIsSceneCapture || View.bIsReflectionCapture || !View.IsPerspectiveProjection()) return;
        const FMatrix& Projection = View.ViewMatrices.GetViewToClip();
        const double X = FMath::Abs(Projection.M[0][0]), Y = FMath::Abs(Projection.M[1][1]);
        if (X > 0 && Y > 0 && View.UnscaledViewRect.Width() > 0 && View.UnscaledViewRect.Height() > 0)
        {
            Viewport = View.UnscaledViewRect.Size();
            FocalPixels = FClipmapBandSelection::FocalPixels(Viewport, 1.0 / X, 1.0 / Y);
        }
    }
    void BeginRenderViewFamily(FSceneViewFamily&) override {}

    void PreRenderView_RenderThread(FRDGBuilder&, FSceneView& View) override
    {
        // Staged proxies already have cached draw commands. Keep them out of frustum
        // and HZB visibility until commit so an outgoing tile cannot seed their occlusion history.
        if (!Hidden.IsEmpty())
        {
            View.HiddenPrimitives.Append(Hidden);
        }
        if (!FullyMasked.IsEmpty())
        {
            View.HiddenPrimitives.Append(FullyMasked);
        }
    }

    TSet<FPrimitiveComponentId> Hidden;
    TSet<FPrimitiveComponentId> FullyMasked;
    FIntPoint Viewport = FIntPoint::ZeroValue;
    double FocalPixels = 0;
};

struct FResidentTile
{
    UClipmapTileComponent* Component;
    FXxHash128 Hash;
    FClipmapSunTile::FPtr SunTile;
};

struct FResidentPackedTile
{
    uint64 StreamContent = 0;
    FClipmapSunTile::FPtr SunTile;
    FClipmapHeightMask::FPtr HeightMask;
    FClipmapArenaAllocation Allocation;
    FXxHash128 Hash;
    FBox Bounds{ForceInit};
    TArray<FClipmapRingBrick> Bricks;
    int64 PayloadBytes = 0;
    int32 QuadCount = 0;
};

struct FStreamGpuPage
{
    FClipmapStreamReady Page;
    TOptional<FResidentPackedTile> Tile;

private:
    friend class FStreamUploadReceipts;
    int32 LogicalFinalDelta = 0;
};

// Game-thread ownership of queued upload receipts. GPU allocations remain
// owned by the arena; a receipt is not a completion until its slot fence opens.
class FStreamUploadReceipts
{
public:
    void Reset()
    {
        for (auto& Batch : Slots) Batch.Reset();
        PendingFinalBricks = 0;
    }

    int32 Count() const
    {
        int32 Count = 0;
        for (const auto& Batch : Slots) Count += Batch.Num();
        return Count;
    }

    int32 PendingBricks() const { return PendingFinalBricks; }

    uint32 PendingMask() const
    {
        uint32 Mask = 0;
        for (int32 Slot = 0; Slot < ClipmapStagingSlots; ++Slot)
            if (!Slots[Slot].IsEmpty()) Mask |= 1u << Slot;
        return Mask;
    }

    // The current upload loop has already reserved an allocation. The caller
    // fills a single borrowed entry before appending another or queueing uploads.
    FStreamGpuPage& BeginReceipt(int32 Slot, int32 Replacement)
    {
        check(Slot >= 0 && Slot < ClipmapStagingSlots);
        PendingFinalBricks += Replacement;
        FStreamGpuPage& Result = Slots[Slot].AddDefaulted_GetRef();
        Result.LogicalFinalDelta = Replacement;
        return Result;
    }

    // Do not inspect or consume a slot before its fence completes. Keep the
    // baseline's descending receipt order within each slot and deadline checks.
    template <typename FComplete, typename FNow, typename FApply>
    void Harvest(double Deadline, FComplete&& Complete, FNow&& Now, FApply&& Apply)
    {
        for (int32 Slot = 0; Slot < ClipmapStagingSlots; ++Slot)
        {
            if (!Complete(Slot)) continue;
            auto& Submitted = Slots[Slot];
            while (!Submitted.IsEmpty() && Now() < Deadline)
            {
                FStreamGpuPage Result = Submitted.Pop(EAllowShrinking::No);
                // Both stale and current receipts settle the pending capacity.
                PendingFinalBricks -= Result.LogicalFinalDelta;
                Apply(MoveTemp(Result));
            }
        }
    }

    int64 GetAllocatedSize() const
    {
        int64 Bytes = 0;
        for (const auto& Batch : Slots)
        {
            Bytes += Batch.GetAllocatedSize();
            for (const FStreamGpuPage& Page : Batch)
            {
                if (!Page.Tile) continue;
                Bytes += Page.Tile->Bricks.GetAllocatedSize();
                if (const auto& Mask = Page.Tile->HeightMask) Bytes += Mask->Words.GetAllocatedSize() + sizeof(FClipmapHeightMask);
                if (Page.Tile->SunTile) Bytes += Page.Tile->SunTile->GetAllocatedSize();
            }
        }
        return Bytes;
    }

private:
    TArray<FStreamGpuPage> Slots[ClipmapStagingSlots];
    int32 PendingFinalBricks = 0;
};

struct FStreamDrawGroup
{
    FClipmapStreamPlanRef TargetPlan;
    FClipmapStreamPublication::FPtr DisplayedPlan;
    TArray<FClipmapPageKey> Coarse, Final;
    TSet<FClipmapPageKey> Allocated;
    TSet<FClipmapPageKey> Displayed;
    TArray<FClipmapArenaAllocation> Retired;
    FClipmapRingGeometry DisplayedGeometry;
    uint64 DisplayedRevision = 0;
    uint64 DisplayedContentRevision = 0;
    uint64 PlanRevision = 0;
    uint64 ContentRevision = 0;
    bool bShowingFine = false;
    bool bNeedsPrune = false;
    bool bReplacing = false;
    uint64 MorphEnd = 0;

    bool TryReusePublication(const FClipmapStreamGroupPlan& Plan, uint64 Revision)
    {
        TargetPlan = Plan.Plan;
        PlanRevision = Revision;
        // A receipt can finish just before a plan switch. Its queue entry may
        // expire while adoption is time-sliced, even if every key stays put.
        if ((DisplayedPlan && TargetPlan && DisplayedPlan->Plan->PositionGeneration != TargetPlan->PositionGeneration)
            || bNeedsPrune || ContentRevision != DisplayedContentRevision || !Retired.IsEmpty()
            || Coarse != Plan.Coarse || Final != Plan.Final) return false;
        DisplayedRevision = Revision;
        return true;
    }

    void MarkPublished()
    {
        DisplayedRevision = PlanRevision;
        DisplayedContentRevision = ContentRevision;
    }

    void MarkChanged(FIntPoint At, TSet<FIntPoint>& Dirty)
    {
        ++ContentRevision;
        Dirty.Add(At);
    }

    void EvictUnpublished(FIntPoint At, const FClipmapPageKey& Key, TSet<FIntPoint>& Dirty)
    {
        check(!Displayed.Contains(Key) && Allocated.Contains(Key));
        Allocated.Remove(Key);
        // A paused publication may already have copied this allocation into
        // its candidate geometry. Invalidate it before returning the GPU range.
        MarkChanged(At, Dirty);
    }
};

// Own group-map storage, plan adoption work, retirement batches and publication
// queues. All callbacks below are borrowed within the bounded GT operation.
class FStreamGroupLifecycle
{
public:
    void Reset()
    {
        StreamGroups.Reset();
        PendingStreamGroups.Reset();
        AssignedStreamGroups.Reset();
        RetiringStreamGroupSets.Reset();
    }

    void ResetPublicationQueues()
    {
        DirtyStreamGroups.Reset();
        WaitingStreamGroups.Reset();
    }

    void ReplacePlans(FClipmapStreamGroupPlans&& Plans)
    {
        if (!AssignedStreamGroups.IsEmpty()) RetiringStreamGroupSets.Add(MoveTemp(AssignedStreamGroups));
        AssignedStreamGroups.Reset();
        PendingStreamGroups = MoveTemp(Plans);
    }

    const TMap<FIntPoint, FStreamDrawGroup>& View() const { return StreamGroups; }
    FStreamDrawGroup* Find(FIntPoint At) { return StreamGroups.Find(At); }
    FStreamDrawGroup& FindOrAdd(FIntPoint At) { return StreamGroups.FindOrAdd(At); }
    FStreamDrawGroup& FindChecked(FIntPoint At) { return StreamGroups.FindChecked(At); }
    bool HasPendingPlans() const { return !PendingStreamGroups.IsEmpty(); }
    bool HasDirty() const { return !DirtyStreamGroups.IsEmpty(); }
    bool IsDirty(FIntPoint At) const { return DirtyStreamGroups.Contains(At); }
    const TSet<FIntPoint>& DirtyView() const { return DirtyStreamGroups; }
    void MarkChanged(FIntPoint At, FStreamDrawGroup& Group) { Group.MarkChanged(At, DirtyStreamGroups); }
    void FinishPublication(FIntPoint At) { DirtyStreamGroups.Remove(At); }
    void EvictUnpublished(FIntPoint At, FStreamDrawGroup& Group, const FClipmapPageKey& Key)
    {
        Group.EvictUnpublished(At, Key, DirtyStreamGroups);
    }

    bool HasWaiting() const { return !WaitingStreamGroups.IsEmpty(); }
    bool IsWaiting(FIntPoint At) const { return WaitingStreamGroups.Contains(At); }
    int32 WaitingCount() const { return WaitingStreamGroups.Num(); }
    void Wait(FIntPoint At) { WaitingStreamGroups.Add(At); }
    void StopWaiting(FIntPoint At) { WaitingStreamGroups.Remove(At); }

    template <typename FFrame, typename FRevision, typename FCanPublish>
    void ReleaseWaiting(FFrame&& Frame, FRevision&& Revision, FCanPublish&& CanPublish)
    {
        for (auto It = WaitingStreamGroups.CreateIterator(); It; ++It)
        {
            const auto* Group = StreamGroups.Find(*It);
            if (!Group || Group->PlanRevision != Revision()) It.RemoveCurrent();
            else if (Group->MorphEnd <= Frame() && CanPublish(*It))
            {
                DirtyStreamGroups.Add(*It);
                It.RemoveCurrent();
            }
        }
    }

    template <typename FNow, typename FRevision, typename FDrop, typename FEvicted, typename FRetiredGroup>
    void Retire(double Deadline, FNow&& Now, FRevision&& Revision, FDrop&& Drop,
        FEvicted&& Evicted, FRetiredGroup&& RetiredGroup)
    {
        while (!RetiringStreamGroupSets.IsEmpty() && Now() < Deadline)
        {
            auto& Candidates = RetiringStreamGroupSets.Last();
            auto It = Candidates.CreateIterator();
            if (!It)
            {
                RetiringStreamGroupSets.Pop(EAllowShrinking::No);
                continue;
            }
            const FIntPoint At = *It;
            FStreamDrawGroup* Group = StreamGroups.Find(At);
            if (!Group || Group->PlanRevision == Revision())
            {
                It.RemoveCurrent();
                continue;
            }
            if (!Group->Allocated.IsEmpty())
            {
                const FClipmapPageKey Key = *Group->Allocated.CreateConstIterator();
                Drop(*Group, Key);
                Evicted(Key);
                continue;
            }
            RetiredGroup(At, MoveTemp(Group->Retired));
            StreamGroups.Remove(At);
            It.RemoveCurrent();
        }
    }

    template <typename FNow, typename FReplaceGeometry>
    void Adopt(uint64 Revision, double Deadline, FNow&& Now, FReplaceGeometry&& ReplaceGeometry)
    {
        for (auto It = PendingStreamGroups.CreateIterator(); It && Now() < Deadline; ++It)
        {
            auto& Plan = It.Value();
            FStreamDrawGroup& Group = StreamGroups.FindOrAdd(It.Key());
            AssignedStreamGroups.Add(It.Key());
            if (!Group.TryReusePublication(Plan, Revision))
            {
                Group.Coarse = MoveTemp(Plan.Coarse);
                Group.Final = MoveTemp(Plan.Final);
                Group.bNeedsPrune = true;
                ReplaceGeometry(It.Key(), Group);
                WaitingStreamGroups.Remove(It.Key());
                Group.MarkChanged(It.Key(), DirtyStreamGroups);
            }
            It.RemoveCurrent();
        }
    }

private:
    TMap<FIntPoint, FStreamDrawGroup> StreamGroups;
    FClipmapStreamGroupPlans PendingStreamGroups;
    TSet<FIntPoint> AssignedStreamGroups;
    TArray<TSet<FIntPoint>> RetiringStreamGroupSets;
    TSet<FIntPoint> DirtyStreamGroups, WaitingStreamGroups;
};

// Display-owned resident geometry and final-brick budget. The arena owns the
// allocations until the original retirement commands complete; removal here
// is not a GPU free. All inspection is const and mutations are explicit.
class FStreamResidency
{
public:
    void Reset()
    {
        Tiles.Reset();
    }

    // Called at the original reset's accounting point, after clearing maps.
    void ResetBudget() { FinalBricks = 0; }

    int32 Num() const { return Tiles.Num(); }
    int32 GetFinalBricks() const { return FinalBricks; }
    bool Contains(const FClipmapPageKey& Key) const { return Tiles.Contains(Key); }
    const FResidentPackedTile* Find(const FClipmapPageKey& Key) const { return Tiles.Find(Key); }
    const TMap<FClipmapPageKey, FResidentPackedTile>& View() const { return Tiles; }

    void Insert(FStreamDrawGroup& Group, const FClipmapPageKey& Key, FResidentPackedTile&& Tile)
    {
        if (!Key.bCoarse) FinalBricks += Tile.Bricks.Num();
        Group.Allocated.Add(Key);
        Tiles.Add(Key, MoveTemp(Tile));
    }

    template <typename FAdjust, typename FRetire>
    void Drop(FStreamDrawGroup& Group, const FClipmapPageKey& Key, FAdjust&& Adjust, FRetire&& Retire)
    {
        if (FResidentPackedTile* Tile = Tiles.Find(Key))
        {
            Adjust(*Tile, -1);
            if (!Key.bCoarse) FinalBricks -= Tile->Bricks.Num();
            if (Group.Displayed.Contains(Key)) Group.Retired.Add(Tile->Allocation);
            else
            {
                TArray<FClipmapArenaAllocation> Unused;
                Unused.Add(Tile->Allocation);
                Retire(MoveTemp(Unused));
            }
            Tiles.Remove(Key);
            Group.Allocated.Remove(Key);
        }
    }

    template <typename FAdjust>
    FResidentPackedTile Evict(const FClipmapPageKey& Key, FAdjust&& Adjust)
    {
        FResidentPackedTile Tile = MoveTemp(Tiles.FindChecked(Key));
        Adjust(Tile, -1);
        if (!Key.bCoarse) FinalBricks -= Tile.Bricks.Num();
        Tiles.Remove(Key);
        return Tile;
    }

private:
    TMap<FClipmapPageKey, FResidentPackedTile> Tiles;
    int32 FinalBricks = 0;
};

struct FStreamGroupPublication
{
    TSharedPtr<FClipmapStreamPublication, ESPMode::ThreadSafe> Source;
    enum class EStage { TestFine, Collect, Prune };
    FIntPoint At = FIntPoint::ZeroValue;
    uint64 ContentRevision = 0;
    uint64 PlanRevision = 0;
    EStage Stage = EStage::TestFine;
    int32 Cursor = 0;
    bool bFine = false;
    TSet<FClipmapPageKey> Displayed;
    FClipmapRingGeometry Geometry;
    TArray<FClipmapPageKey> Candidates;
    TArray<FClipmapPageKey> Prune;
};

// Continue a partial copy first. Among unstarted groups, use the
// completed refinement before an arbitrary dirty group can consume the slice.
static FIntPoint NextStreamPublication(const TSet<FIntPoint>& Dirty,
    const TOptional<FStreamGroupPublication>& Pending, const TOptional<FIntPoint>& Ready)
{
    if (Pending) return Pending->At;
    if (Ready && Dirty.Contains(*Ready)) return *Ready;
    return *Dirty.CreateConstIterator();
}

// Own the partial publication cursor and its identity. The display side can
// advance one scoped work record; a changed content/plan always starts anew.
class FStreamPublicationWork
{
public:
    FIntPoint Next(const TSet<FIntPoint>& Dirty, const TOptional<FIntPoint>& Ready) const
    {
        return NextStreamPublication(Dirty, Pending, Ready);
    }

    FStreamGroupPublication& Resume(FIntPoint At, const FStreamDrawGroup& Group)
    {
        if (!Pending || Pending->At != At
            || Pending->ContentRevision != Group.ContentRevision
            || Pending->PlanRevision != Group.PlanRevision)
        {
            auto& Work = Pending.Emplace();
            Work.At = At;
            Work.ContentRevision = Group.ContentRevision;
            Work.PlanRevision = Group.PlanRevision;
        }
        return *Pending;
    }

    void Reset() { Pending.Reset(); }
    bool HasPending() const { return Pending.IsSet(); }
    const FStreamGroupPublication* GetPending() const { return Pending ? &*Pending : nullptr; }

private:
    TOptional<FStreamGroupPublication> Pending;
};

// Own the scene's GT receipt sequence and RT witness. Old callbacks can update
// the old shared receipt but never the receipt of a newly started scene.
class FStreamSlotPublication
{
public:
    void Reset()
    {
        Receipt.Reset();
        Sequence = Plan = 0;
    }

    void Start()
    {
        Receipt = MakeShared<FStreamSlotReceipt, ESPMode::ThreadSafe>();
    }

    bool NeedsIssue(uint64 Revision) const { return Plan != Revision; }

    void Issue(uint64 Revision)
    {
        Plan = Revision;
        PublishClipmapStreamReceipt(Receipt.ToSharedRef(), ++Sequence);
    }

    bool IsApplied(uint64 Revision) const
    {
        return Sequence && Plan == Revision && Receipt->Sequence.Load() == Sequence;
    }

    uint64 GetPlan() const { return Plan; }
    uint64 GetSequence() const { return Sequence; }
    uint64 GetApplied() const { return Receipt->Sequence.Load(); }
    uint64 GetRenderFrame() const { return Receipt->RenderFrame.Load(); }

private:
    TSharedPtr<FStreamSlotReceipt, ESPMode::ThreadSafe> Receipt;
    uint64 Sequence = 0, Plan = 0;
};

struct FStreamRenderBucket
{
    // Last submission, not the latest group adoption or pending GT copy.
    FClipmapStreamPublication::FPtr Sent;
    TArray<FTileKey> Keys[LevelCount];
    TArray<FClipmapRingRoute> Routes[LevelCount];
    TArray<FClipmapArenaAllocation> Retired;
    int32 CoarseTiles = 0;

    bool SwitchesLayout(const FClipmapStreamPublication::FPtr& Next) const
    {
        return Sent && Next && Sent->Plan->PositionGeneration == Next->Plan->PositionGeneration
            && Sent->Plan->Revision != Next->Plan->Revision;
    }

    static bool CanSend(const FClipmapStreamPublication::FPtr& Next, uint64 Position)
    {
        return !Next || Next->Plan->PositionGeneration == Position;
    }

#if !UE_BUILD_SHIPPING
    void TagHandoff(FClipmapStreamDrawPart (&Parts)[LevelCount], uint64 Sequence, uint64 Frame,
        int32& Refined, int32& Coarsened) const
    {
        // Use the keys last sent to the render slots, including deferred
        // publications. Empty pages and mere halo/revision changes do not count.
        check(Sent);
        for (auto& Part : Parts)
        {
            const auto& Tiles = Part.Geometry.Tiles;
            for (int32 I = 0; I < Tiles.Num(); ++I)
            {
                const FTileKey& Key = Tiles[I].Key;
                const int8 Change = Sent->DirectChange(Key);
                if (!Change) continue;
                if (Part.Changes.IsEmpty())
                {
                    Part.Changes.SetNumZeroed(Tiles.Num());
                    Part.HandoffSequence = Sequence;
                    Part.HandoffFrame = Frame;
                }
                Part.Changes[I] = Change;
                Refined += Change > 0;
                Coarsened += Change < 0;
            }
        }
    }
#endif
};

constexpr int32 StreamBucketSpan = TileEdge << (LevelCount - 1);
constexpr int32 StreamBucketSpanChunks = StreamBucketSpan / ChunkEdge;

FIntPoint RenderBucketOfChunk(FIntPoint Column)
{
    return (Column - FIntPoint(FToroidalRingPageTable::PositiveMod(Column.X, StreamBucketSpanChunks),
        FToroidalRingPageTable::PositiveMod(Column.Y, StreamBucketSpanChunks))) / StreamBucketSpanChunks;
}

struct FTileVisibilityChange
{
    FTileRenderPtr Resources;
    FPrimitiveComponentId Id;
    bool bDrawn;
};

bool MatchesSurfaceMaterial(UMaterialInterface* Material)
{
    return Material && Material->GetMaterial()->MaterialDomain == MD_Surface
        && !Material->IsUsingWorldPositionOffset_Concurrent(GMaxRHIShaderPlatform)
        && Material->CheckMaterialUsage_Concurrent(MATUSAGE_StaticMesh);
}

bool MatchesMaterial(UMaterialInterface* Material, EBlendMode Blend)
{
    if (!MatchesSurfaceMaterial(Material) || Material->GetBlendMode() != Blend) return false;
    // Metal only compiles the built-in terrain shading model for packed rings.
    return GMaxRHIShaderPlatform == SP_PCD3D_SM6 || Material->GetShadingModels().HasOnlyShadingModel(MSM_ClearCoat);
}

bool MatchesWaterMaterial(UMaterialInterface* Material)
{
    if (!MatchesSurfaceMaterial(Material)) return false;
    const EBlendMode Blend = Material->GetBlendMode();
    return (Blend == BLEND_Masked || Blend == BLEND_Opaque)
        && Material->GetShadingModels().HasOnlyShadingModel(MSM_SingleLayerWater);
}

struct FClipmapMaterials
{
    FClipmapMaterials() = default;
    explicit FClipmapMaterials(const AVoxelClipmapActor& Owner)
        : Terrain(Owner.TerrainMaterial.Get()), Edge(GetEdgeMaterial(Owner)), Water(Owner.WaterMaterial.Get()),
          bShadows(Owner.bCastLod0DynamicShadows)
    {
    }

    bool Matches(const AVoxelClipmapActor& Owner) const
    {
        return Terrain.Get() == Owner.TerrainMaterial && Edge.Get() == GetEdgeMaterial(Owner)
            && Water.Get() == Owner.WaterMaterial
            && bShadows == Owner.bCastLod0DynamicShadows;
    }

    bool IsUsable() const
    {
        return MatchesMaterial(Terrain.Get(), BLEND_Opaque) && (!Edge || MatchesMaterial(Edge.Get(), BLEND_Masked))
            && MatchesWaterMaterial(Water.Get());
    }

    TStrongObjectPtr<UMaterialInterface> Terrain;
    TStrongObjectPtr<UMaterialInterface> Edge;
    TStrongObjectPtr<UMaterialInterface> Water;
    bool bShadows = false;

private:
    static UMaterialInterface* GetEdgeMaterial(const AVoxelClipmapActor& Owner)
    {
        const AVoxelClipmapActor* Defaults = GetDefault<AVoxelClipmapActor>();
        // Preserve custom opaque terrain overrides unless they also supply a matching masked graph.
        return Owner.TerrainMaterial == Defaults->TerrainMaterial || Owner.TerrainEdgeMaterial != Defaults->TerrainEdgeMaterial
            ? Owner.TerrainEdgeMaterial.Get() : nullptr;
    }

};

UMaterialInstanceDynamic* CreateClipmapMaterial(UMaterialInterface* Parent, AVoxelClipmapActor& Owner,
    bool bOverworld, bool bDetail = true)
{
    UMaterialInstanceDynamic* Material = Parent ? UMaterialInstanceDynamic::Create(Parent, &Owner) : nullptr;
    if (Material && bOverworld)
    {
        Material->SetScalarParameterValue(TEXT("ClipmapOverworld"), 1.0f);
        Material->SetScalarParameterValue(TEXT("ClipmapSurfaceDetail"), bDetail ? 1.0f : 0.0f);
    }
    return Material;
}

// Display-owned render buckets and deferred publication requests. A bounded
// publish callback owns the actual Ring/RT/arena command order; this owner
// determines the original ready-first/dirty-set visitation and erasure.
class FStreamRenderBuckets
{
public:
    void ResetBuckets() { Buckets.Reset(); }
    void ResetRequests() { Dirty.Reset(); }
    bool HasDirty() const { return !Dirty.IsEmpty(); }
    bool IsDirty(FIntPoint At) const { return Dirty.Contains(At); }
    void MarkDirty(FIntPoint At) { Dirty.Add(At); }
    const FStreamRenderBucket* Find(FIntPoint At) const { return Buckets.Find(At); }
    FStreamRenderBucket& FindOrAdd(FIntPoint At) { return Buckets.FindOrAdd(At); }

    void AddRetired(FIntPoint At, TArray<FClipmapArenaAllocation>&& Retired)
    {
        Buckets.FindOrAdd(At).Retired.Append(MoveTemp(Retired));
        Dirty.Add(At);
    }

    template <typename FUpdate>
    void UpdateAll(FUpdate&& Update)
    {
        for (auto& Pair : Buckets) Update(Pair.Key, Pair.Value);
    }

    template <typename FUpdate>
    void UpdateAt(FIntPoint At, FUpdate&& Update)
    {
        if (FStreamRenderBucket* Bucket = Buckets.Find(At)) Update(At, *Bucket);
    }

    template <typename FNow, typename FPublish>
    void Publish(double Deadline, const TOptional<FIntPoint>& Ready, FNow&& Now, FPublish&& Send)
    {
        auto PublishAt = [&](FIntPoint At)
        {
            FStreamRenderBucket& Bucket = Buckets.FindChecked(At);
            // true means a real empty publication has completed. A stale
            // candidate callback returns false, preserving old binding/retirements.
            if (Send(At, Bucket)) Buckets.Remove(At);
        };
        if (Ready && Now() < Deadline && Dirty.Remove(*Ready))
            PublishAt(*Ready);
        for (auto It = Dirty.CreateIterator(); It && Now() < Deadline; ++It)
        {
            PublishAt(*It);
            It.RemoveCurrent();
        }
    }

private:
    TMap<FIntPoint, FStreamRenderBucket> Buckets;
    TSet<FIntPoint> Dirty;
};

struct FClipmapDrawLayout
{
    TArray<UMaterialInstanceDynamic*, TInlineAllocator<8>> MaskedMaterials() const
    {
        TArray<UMaterialInstanceDynamic*, TInlineAllocator<8>> Materials{Edge.Get(), CoarseEdge.Get(), Water.Get()};
        Materials.Append(VoxyMaterials);
        return Materials;
    }

    TArray<UMaterialInstanceDynamic*, TInlineAllocator<8>> SolidMaterials() const
    {
        TArray<UMaterialInstanceDynamic*, TInlineAllocator<8>> Materials{Terrain.Get(), CoarseTerrain.Get(), Edge.Get(), CoarseEdge.Get()};
        Materials.Append(VoxyMaterials);
        return Materials;
    }

    FClipmapMaterials Parents;
    TStrongObjectPtr<UMaterialInstanceDynamic> Terrain, CoarseTerrain, Edge, CoarseEdge, Water;
    TArray<UMaterialInstanceDynamic*, TInlineAllocator<4>> VoxyMaterials;
    TStrongObjectPtr<UTexture2D> SaveDistance;
    FIntPoint Center = FIntPoint::ZeroValue;
    int32 Radius = RadiusChunks;
    int32 OuterLod = LevelCount - 1;
    int32 MinY = MinBlockY, Height = MaxBlockY - MinBlockY;
    float SaveEdgeStart = -1.0f;
    float Ring0RadiusCm = float(16 * ChunkCm);
    FVector2f Ring0OffsetCm = FVector2f::ZeroVector;

    void SetRing0Bounds(const FIntRect& Band)
    {
        // Subtract the common world origin as integers before float conversion.
        const FIntPoint Offset = (Band.Min - Center * ChunkEdge) + Band.Size() / 2;
        Ring0OffsetCm = FVector2f(float(Offset.Y * BlockCentimeters), float(-Offset.X * BlockCentimeters));
        Ring0RadiusCm = float(FMath::Min(Band.Width(), Band.Height()) * 0.5 * BlockCentimeters);
    }
    bool bOpaqueInterior = false;
    bool bUsePackedRing0 = false;
};

void ApplyVisibilityChanges(TSharedRef<FClipmapVisibility, ESPMode::ThreadSafe> Visibility,
    TArray<FTileVisibilityChange>&& Changes)
{
    if (!Changes.IsEmpty())
    {
        ENQUEUE_RENDER_COMMAND(SwitchClipmapTiles)(
            [Visibility = MoveTemp(Visibility), Changes = MoveTemp(Changes)](FRHICommandListImmediate&)
            {
                TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_SwitchVisibility);
                for (const FTileVisibilityChange& Change : Changes)
                {
                    SetTileVisibility_RenderThread(Change.Resources, Change.bDrawn);
                    if (Change.bDrawn)
                    {
                        Visibility->Hidden.Remove(Change.Id);
                    }
                    else
                    {
                        Visibility->Hidden.Add(Change.Id);
                    }
                }
            });
    }
}
}

// Own the externally supplied stream, renderer, layout identity and near-mask
// witness. Shared near-mask resources remain in the display adapter; generation
// invalidation follows the original source/region transition rules.
class FExternalClipmapSession
{
public:
    bool IsActive() const { return NativeStream.IsValid(); }
    FExternalLodStream& Stream() const { return *NativeStream; }
    FExternalLodRenderer& Renderer() { return NativeRenderer; }
    const FExternalLodRenderer& Renderer() const { return NativeRenderer; }
    int64 ArenaBudgetBytes() const { return NativeArenaBudgetBytes; }
    uint32 DrawEpoch() const { return NativeDrawEpoch; }
    uint64 MaskRevision() const { return NativeMaskRevision; }
    int32 CoverageMaxVoxel() const { return NativeCoverageMaxVoxel; }

    // Synchronous callbacks reset shared sun/layout precisely where the old
    // adapter did so. Mask revision, coverage preference and sun revision
    // intentionally survive source replacement, as in the donor.
    template <typename FResetSun, typename FResetDraw>
    void Bind(TSharedPtr<FExternalLodStream, ESPMode::ThreadSafe> InStream, int64 ArenaBudget,
        FResetSun&& ResetSun, FResetDraw&& ResetDraw)
    {
        if (NativeStream == InStream)
        {
            check(!InStream || NativeArenaBudgetBytes == ArenaBudget);
            return;
        }
        check(!InStream || ArenaBudget > 0);
        NativeRenderer.Reset();
        ResetSun();
        NativeWaterField.Reset();
        ResetDraw();
        NativeDrawEpoch = NativeDrawWorld = 0;
        NativeArenaBudgetBytes = InStream ? ArenaBudget : 0;
        NativeStream = MoveTemp(InStream);
    }

    bool IsNewLayout(const FExternalLodConfig& Config, int32 Radius, int32 PriorRadius) const
    {
        return NativeDrawEpoch != Config.Epoch || NativeDrawWorld != Config.World.Serial || Radius != PriorRadius;
    }

    void ObserveLayout(const FExternalLodConfig& Config)
    {
        NativeDrawEpoch = Config.Epoch;
        NativeDrawWorld = Config.World.Serial;
    }

    void AdvanceMaskRevision() { ++NativeMaskRevision; }
    void SetCoverageMaxVoxel(int32 MaxVoxel) { NativeCoverageMaxVoxel = MaxVoxel > 0 ? FMath::Min(MaxVoxel, 256) : 16; }
    bool SunChanged() const { return NativeSunRevision != NativeRenderer.GetSunRevision(); }
    void ObserveSunRevision() { NativeSunRevision = NativeRenderer.GetSunRevision(); }

    const FClipmapVoxyWaterField::FPtr& WaterField() const { return NativeWaterField; }
    void ClearWaterField() { NativeWaterField.Reset(); }
    void UpdateWaterField(FClipmapVoxyWaterField::FPtr Field) { NativeWaterField = MoveTemp(Field); }

private:
    uint64 NativeSunRevision = 0;
    TSharedPtr<FExternalLodStream, ESPMode::ThreadSafe> NativeStream;
    FExternalLodRenderer NativeRenderer;
    FClipmapVoxyWaterField::FPtr NativeWaterField;
    int64 NativeArenaBudgetBytes = 0;
    uint32 NativeDrawEpoch = 0, NativeDrawWorld = 0;
    uint64 NativeMaskRevision = 0;
    int32 NativeCoverageMaxVoxel = 16;
};

// CPU near-mask cache and route invalidation footprint. UE texture ownership
// and queued upload-byte lifetime remain with the display adapter.
class FClipmapNearMaskCache
{
public:
    struct FUpdate
    {
        int32 Count = 0;
        FIntPoint Min = FIntPoint::ZeroValue, Max = FIntPoint::ZeroValue;
        TArray<FIntPoint> NewlyMasked;
    };

    void Reset()
    {
        MaskChanges.Reset();
        MaskPixels.Reset();
        MaskAffected = FIntRect(0, 0, 0, 0);
        RoutedLoadedBounds = FIntRect(0, 0, 0, 0);
        MaskPreviousBounds = MaskCurrentBounds = FIntRect(0, 0, 0, 0);
        // Center/MinY intentionally survive the reset, as in the donor.
    }

    bool Matches(FIntPoint Center, int32 MinY) const { return MaskCenter == Center && MaskMinY == MinY; }
    bool IsCenteredAt(FIntPoint Center) const { return MaskCenter == Center; }
    int32 NumPixels() const { return MaskPixels.Num(); }
    const uint32* Pixels() const { return MaskPixels.GetData(); }
    void SetLayout(FIntPoint Center, int32 MinY) { MaskCenter = Center; MaskMinY = MinY; }
    void MarkChanged(FIntPoint Chunk) { MaskChanges.Add(Chunk); }
    bool HasChanges() const { return !MaskChanges.IsEmpty(); }

    FUpdate Update(bool bFull, int32 Edge, FIntPoint Origin, FIntPoint Center, int32 MinY,
        int32 PriorCount, bool bTraceMask, const TMap<FIntPoint, uint32>& LoadedChunkSections)
    {
        FUpdate Result;
        int32& Count = Result.Count;
        Count = bFull ? 0 : PriorCount;
        FIntPoint& Min = Result.Min;
        FIntPoint& Max = Result.Max;
        Min = FIntPoint(Edge);
        Max = FIntPoint(0);
        TArray<FIntPoint>& NewlyMasked = Result.NewlyMasked;
        if (bFull)
        {
            MaskCenter = Center;
            MaskMinY = MinY;
            MaskPixels.Empty();
            MaskPixels.SetNumZeroed(Edge * Edge);
            for (const auto& Pair : LoadedChunkSections)
            {
                if (Pair.Value == 0u) continue;
                const FIntPoint Pixel = Pair.Key - Origin;
                if (uint32(Pixel.X) >= uint32(Edge) || uint32(Pixel.Y) >= uint32(Edge)) continue;
                MaskPixels[Pixel.X + Pixel.Y * Edge] = Pair.Value;
                if (bTraceMask) NewlyMasked.Add(Pair.Key);
                ++Count;
            }
            Min = FIntPoint(0);
            Max = FIntPoint(Edge);
        }
        else
        {
            for (FIntPoint Chunk : MaskChanges)
            {
                const FIntPoint Pixel = Chunk - Origin;
                if (uint32(Pixel.X) >= uint32(Edge) || uint32(Pixel.Y) >= uint32(Edge)) continue;
                uint32& Old = MaskPixels[Pixel.X + Pixel.Y * Edge];
                const uint32 Now = LoadedChunkSections.FindRef(Chunk);
                if (Now == Old) continue;
                if ((Old == 0u) != (Now == 0u)) Count += Now ? 1 : -1;
                if (bTraceMask && Old == 0u && Now != 0u) NewlyMasked.Add(Chunk);
                Old = Now;
                Min.X = FMath::Min(Min.X, Pixel.X);
                Min.Y = FMath::Min(Min.Y, Pixel.Y);
                Max.X = FMath::Max(Max.X, Pixel.X + 1);
                Max.Y = FMath::Max(Max.Y, Pixel.Y + 1);
            }
        }
        MaskChanges.Reset();

        return Result;
    }

    void RecordUpload(bool bFull, FIntPoint Origin, FIntPoint Min, FIntPoint Max, FIntRect LoadedChunkBounds)
    {
        MaskAffected = bFull ? LoadedChunkBounds : FIntRect(Origin + Min, Origin + Max);
        if (RoutedLoadedBounds != LoadedChunkBounds)
        {
            MaskPreviousBounds = RoutedLoadedBounds;
            MaskCurrentBounds = LoadedChunkBounds;
        }
        RoutedLoadedBounds = LoadedChunkBounds;
    }

    bool Touches(const FIntRect& Bounds) const
    {
        return (MaskAffected.Area() && Bounds.Intersect(MaskAffected))
            || (MaskPreviousBounds.Area() && Bounds.Intersect(MaskPreviousBounds))
            || (MaskCurrentBounds.Area() && Bounds.Intersect(MaskCurrentBounds));
    }
    FIntRect Affected() const { return MaskAffected; }
    FIntRect PreviousBounds() const { return MaskPreviousBounds; }
    FIntRect CurrentBounds() const { return MaskCurrentBounds; }
    void ClearRouteFootprint() { MaskAffected = MaskPreviousBounds = MaskCurrentBounds = FIntRect(0, 0, 0, 0); }

private:
    TArray<uint32> MaskPixels;
    TSet<FIntPoint> MaskChanges;
    FIntPoint MaskCenter = FIntPoint::ZeroValue;
    int32 MaskMinY = 0;
    FIntRect MaskAffected{0, 0, 0, 0};
    FIntRect RoutedLoadedBounds{0, 0, 0, 0};
    FIntRect MaskPreviousBounds{0, 0, 0, 0}, MaskCurrentBounds{0, 0, 0, 0};
};

// Input ownership for the shared near mask. The CPU mask cache consumes the
// const column view; texture/RT resource lifetime stays with display adapter.
class FClipmapLoadedColumns
{
public:
    struct FSnapshot
    {
        TMap<FIntPoint, uint32> Columns;
        FIntRect Bounds{0, 0, 0, 0};
    };

    bool IsEnabled() const { return bUseLoadedChunks; }
    bool IsDirty() const { return bMaskDirty; }
    void Enable() { bUseLoadedChunks = true; }
    void Invalidate() { bMaskDirty = true; }
    void ClearDirty() { bMaskDirty = false; }

    void Reset()
    {
        LoadedChunkSections.Reset();
        LoadedChunkBounds = FIntRect(0, 0, 0, 0);
        bMaskDirty = true;
        // Mask enablement belongs to the Actor/session and survives reset.
    }

    const TMap<FIntPoint, uint32>& View() const { return LoadedChunkSections; }
    const FIntRect& Bounds() const { return LoadedChunkBounds; }

    FSnapshot TakeSnapshot()
    {
        return {MoveTemp(LoadedChunkSections), LoadedChunkBounds};
    }

    void RestoreSnapshot(FSnapshot&& Snapshot)
    {
        LoadedChunkSections = MoveTemp(Snapshot.Columns);
        LoadedChunkBounds = Snapshot.Bounds;
    }

    template <typename FTrack>
    bool Replace(const TMap<FIntPoint, uint32>& ColumnSectionMasks, FClipmapNearMaskCache& Cache, FTrack&& Track)
    {
        TMap<FIntPoint, uint32> Filtered;
        Filtered.Reserve(ColumnSectionMasks.Num());
        for (const auto& Pair : ColumnSectionMasks)
        {
            if (Pair.Value != 0u)
            {
                Filtered.Add(Pair.Key, Pair.Value);
            }
        }
        if (Track())
        {
            for (const auto& Old : LoadedChunkSections)
            {
                if (Filtered.FindRef(Old.Key) != Old.Value) Cache.MarkChanged(Old.Key);
            }
            for (const auto& New : Filtered)
            {
                if (LoadedChunkSections.FindRef(New.Key) != New.Value) Cache.MarkChanged(New.Key);
            }
            if (!Cache.HasChanges()) return false;
        }
        LoadedChunkSections = MoveTemp(Filtered);
        return true;
    }

    template <typename FTrack>
    bool ApplyChanges(const TMap<FIntPoint, uint32>& Changes, FClipmapNearMaskCache& Cache, FTrack&& Track)
    {
        bool bAnyChanged = false;
        for (const auto& Pair : Changes)
        {
            const uint32 Old = LoadedChunkSections.FindRef(Pair.Key);
            if (Pair.Value == Old) continue;
            bAnyChanged = true;
            if (Pair.Value != 0u) LoadedChunkSections.Add(Pair.Key, Pair.Value);
            else LoadedChunkSections.Remove(Pair.Key);
            if (Track()) Cache.MarkChanged(Pair.Key);
        }
        return bAnyChanged;
    }

    void RebuildBounds()
    {
        LoadedChunkBounds = FIntRect(0, 0, 0, 0);
        if (!LoadedChunkSections.IsEmpty())
        {
            FIntPoint Min(MAX_int32), Max(MIN_int32);
            for (const auto& Pair : LoadedChunkSections)
            {
                Min.X = FMath::Min(Min.X, Pair.Key.X);
                Min.Y = FMath::Min(Min.Y, Pair.Key.Y);
                Max.X = FMath::Max(Max.X, Pair.Key.X);
                Max.Y = FMath::Max(Max.Y, Pair.Key.Y);
            }
            // Include neighboring planes so rounding at a chunk or tile boundary cannot expose an unmasked face.
            LoadedChunkBounds = FIntRect(Min - FIntPoint(1), Max + FIntPoint(2));
        }
        bMaskDirty = true;
    }

private:
    TMap<FIntPoint, uint32> LoadedChunkSections;
    FIntRect LoadedChunkBounds{0, 0, 0, 0};
    bool bUseLoadedChunks = false;
    bool bMaskDirty = false;
};

// Shared far-material input owner. Strong/weak UE references retain their
// original lifetime; the actor still decides which draw layouts receive writes.
class FClipmapMaterialInputs
{
public:
    struct FNightChanges
    {
        bool bEnergy = false, bMoon = false, bDirection = false;
        bool Any() const { return bEnergy || bMoon || bDirection; }
    };

    FNightChanges SetNight(float Energy, const FLinearColor& Moon, const FLinearColor& Direction)
    {
        const FNightChanges Changes{BlockLightEnergy != Energy, MoonIlluminance != Moon, MoonDirection != Direction};
        if (!Changes.Any()) return Changes;
        BlockLightEnergy = Energy;
        MoonIlluminance = Moon;
        MoonDirection = Direction;
        return Changes;
    }

    bool SetEnd(const FLinearColor& DirectionAndIlluminance, const FLinearColor& Color)
    {
        if (EndKeyDirectionAndIlluminance == DirectionAndIlluminance && EndKeyColor == Color) return false;
        EndKeyDirectionAndIlluminance = DirectionAndIlluminance;
        EndKeyColor = Color;
        return true;
    }
    bool HasEndKey() const { return EndKeyDirectionAndIlluminance.A > 0.0f; }

    void SetWater(UTexture* DerivativesTex, UTexture* SlopeMomentsTex,
        float Ready, float WindStrength, float WaterP2, float ReflectionHaze, float Rain, FVector2f OpticalScale,
        UMaterialInstanceDynamic* NearWater, UTexture* BoundaryTint, const FLinearColor& BoundaryInfo,
        const FLinearColor& BoundaryBounds)
    {
        WaterSim.Derivatives.Reset(DerivativesTex);
        WaterSim.SlopeMoments.Reset(SlopeMomentsTex);
        WaterSim.Ready = Ready;
        WaterSim.WindStrength = WindStrength;
        WaterSim.WaterP2 = WaterP2;
        WaterSim.ReflectionHaze = ReflectionHaze;
        WaterSim.Rain = Rain;
        WaterSim.OpticalScale = OpticalScale;
        WaterSim.NearWater = NearWater;
        WaterSim.BoundaryTint = BoundaryTint;
        WaterSim.BoundaryInfo = BoundaryInfo;
        WaterSim.BoundaryBounds = BoundaryBounds;
        WaterSim.bSet = true;
    }

    void SetDynamicProps(TConstArrayView<MinecraftAnvil::FCanonicalBlockVisualProps> DynamicProps)
    {
        DynamicMaterialProps.Reset(DynamicProps.Num());
        DynamicMaterialProps.Append(DynamicProps.GetData(), DynamicProps.Num());
    }
    const TArray<MinecraftAnvil::FCanonicalBlockVisualProps>& DynamicProps() const { return DynamicMaterialProps; }

    void SetAtlas(UTexture2DArray* AtlasArray, TConstArrayView<FClipmapRing0FaceLutGpu> FaceLut, UTexture* SourceRects)
    {
        Ring0Atlas.Reset(AtlasArray);
        Ring0SourceRects.Reset(SourceRects);
        if (AtlasArray && !FaceLut.IsEmpty())
        {
            Ring0FaceLut.Reset(FaceLut.Num());
            Ring0FaceLut.Append(FaceLut.GetData(), FaceLut.Num());
        }
        else
        {
            Ring0FaceLut.Reset();
        }
    }
    const TArray<FClipmapRing0FaceLutGpu>& FaceLut() const { return Ring0FaceLut; }
    bool SetAllLodTextures(bool bEnabled)
    {
        if (bAllLodTextures == bEnabled)
        {
            return false;
        }
        bAllLodTextures = bEnabled;
        return true;
    }

    void ResetAssets()
    {
        WaterSim = {};
        Ring0Atlas.Reset();
        Ring0SourceRects.Reset();
        Ring0FaceLut.Reset();
    }

    void ApplyNightLighting(UMaterialInstanceDynamic& Material, bool bEnergy, bool bMoon, bool bDirection) const
    {
        static const FName EnergyParam(TEXT("ClipmapBlockLightEnergy"));
        static const FName MoonParam(TEXT("ClipmapMoonIlluminance"));
        static const FName DirectionParam(TEXT("ClipmapMoonDirection"));
        if (bEnergy) Material.SetScalarParameterValue(EnergyParam, BlockLightEnergy);
        if (bMoon) Material.SetVectorParameterValue(MoonParam, MoonIlluminance);
        if (bDirection) Material.SetVectorParameterValue(DirectionParam, MoonDirection);
    }

    void ApplyEndKeyLighting(UMaterialInstanceDynamic& Material) const
    {
        static const FName KeyParam(TEXT("ClipmapEndKey"));
        static const FName ColorParam(TEXT("ClipmapEndKeyColor"));
        Material.SetVectorParameterValue(KeyParam, EndKeyDirectionAndIlluminance);
        Material.SetVectorParameterValue(ColorParam, EndKeyColor);
    }

    void ApplyWaterSimParameters(const FClipmapDrawLayout& Draw) const
    {
        UMaterialInstanceDynamic* Material = Draw.Water.Get();
        if (!WaterSim.bSet || !Material) return;
        if (UTexture* Derivatives = WaterSim.Derivatives.Get())
        {
            Material->SetTextureParameterValue(TEXT("DerivativesTex"), Derivatives);
        }
        if (UTexture* Moments = WaterSim.SlopeMoments.Get())
        {
            Material->SetTextureParameterValue(TEXT("SlopeMomentsTex"), Moments);
        }
        Material->SetScalarParameterValue(TEXT("WaterSimReady"), WaterSim.Ready);
        Material->SetScalarParameterValue(TEXT("WindStrength"), WaterSim.WindStrength);
        Material->SetScalarParameterValue(TEXT("WaterP2"), WaterSim.WaterP2);
        Material->SetScalarParameterValue(TEXT("WaterReflectionHaze"), WaterSim.ReflectionHaze);
        Material->SetScalarParameterValue(TEXT("LocalRain"), WaterSim.Rain);
        Material->SetVectorParameterValue(TEXT("WaterOpticalScale"), FLinearColor(WaterSim.OpticalScale.X, WaterSim.OpticalScale.Y, 0, 0));
        Material->SetVectorParameterValue(TEXT("WaterBoundaryInfo"), WaterSim.BoundaryInfo);
        Material->SetVectorParameterValue(TEXT("WaterBoundaryBounds"), WaterSim.BoundaryBounds);
        if (UTexture* BoundaryTint = WaterSim.BoundaryTint.Get())
        {
            Material->SetTextureParameterValue(TEXT("WaterBoundaryTint"), BoundaryTint);
        }
        if (const UMaterialInstanceDynamic* Near = WaterSim.NearWater.Get())
        {
            static const FName Scalars[] = {TEXT("WaterSmoothing"), TEXT("WaterP1"), TEXT("WaterP3Enabled"), TEXT("WaterEyeInWater"), TEXT("StormWaterTurbidity"),
                TEXT("WaterSkyFallback"), TEXT("WaterNightReflectionEnabled"), TEXT("WaterNightMoonGlintScale"),
                TEXT("MoonAngularDiameterDegrees"), TEXT("SunCaustics"), TEXT("UseSceneCaustics"), TEXT("WaterReflectionHaze"),
                TEXT("PrecipGridValid"), TEXT("GlobalWaterRain"), TEXT("WaterRippleRain"), TEXT("WaterRippleLayers")};
            static const FName Vectors[] = {TEXT("WaterStrike"), TEXT("WaterSkyFlash"), TEXT("WaterNightMoon"),
                TEXT("WaterSunDirection"), TEXT("PrecipGridOrigin"), TEXT("WaterGridInfo"), TEXT("WaterRippleInfo")};
            static const FName Textures[] = {TEXT("CausticsTex"), TEXT("WaterNightProjection"), TEXT("PrecipGrid"),
                TEXT("WaterGrid"), TEXT("WaterField"), TEXT("WaterSurface"), TEXT("WaterRipple"), TEXT("WaterRippleTopology")};
            for (FName Name : Scalars)
            {
                float Value;
                if (Near->GetScalarParameterValue(FMaterialParameterInfo(Name), Value)) Material->SetScalarParameterValue(Name, Value);
            }
            for (FName Name : Vectors)
            {
                FLinearColor Value;
                if (Near->GetVectorParameterValue(FMaterialParameterInfo(Name), Value)) Material->SetVectorParameterValue(Name, Value);
            }
            for (FName Name : Textures)
            {
                UTexture* Value = nullptr;
                if (Near->GetTextureParameterValue(FMaterialParameterInfo(Name), Value) && Value)
                    Material->SetTextureParameterValue(Name, Value);
            }
        }
    }

    template <typename FExternal>
    void ApplyRing0AtlasParameters(const FClipmapDrawLayout& Draw, FExternal&& IsExternal) const
    {
        const bool bEnable = Draw.bUsePackedRing0 && Ring0Atlas.IsValid() && !Ring0FaceLut.IsEmpty();
        const float FadeStart = Draw.Ring0RadiusCm * 0.82f;
        const float FadeEnd = Draw.Ring0RadiusCm * 0.98f;
        const FLinearColor FadeParam(FadeStart, FadeEnd, Draw.Ring0OffsetCm.X, Draw.Ring0OffsetCm.Y);
        const float FineMode = bEnable ? (bAllLodTextures || IsExternal() ? 2.0f : 1.0f) : 0.0f;
        // Mode 3 uses the same per-face 1x1 mip as the end of the fine ring fade.
        const float CoarseMode = bEnable ? (bAllLodTextures ? 2.0f : 3.0f) : 0.0f;
        TArray<UMaterialInstanceDynamic*, TInlineAllocator<6>> FineMaterials{Draw.Terrain.Get(), Draw.Edge.Get()};
        FineMaterials.Append(Draw.VoxyMaterials);
        for (UMaterialInstanceDynamic* Material : FineMaterials)
        {
            if (!Material) continue;
            if (Ring0Atlas)
            {
                Material->SetTextureParameterValue(TEXT("ClipmapRing0Atlas"), Ring0Atlas.Get());
            }
            if (Ring0SourceRects)
            {
                Material->SetTextureParameterValue(TEXT("ClipmapRing0SourceRects"), Ring0SourceRects.Get());
            }
            Material->SetScalarParameterValue(TEXT("ClipmapUseSourceRects"), bEnable && Ring0SourceRects ? 1.0f : 0.0f);
            Material->SetScalarParameterValue(TEXT("ClipmapUseRing0Atlas"), FineMode);
            Material->SetVectorParameterValue(TEXT("ClipmapRing0Fade"), FadeParam);
        }
        for (UMaterialInstanceDynamic* Material : {Draw.CoarseTerrain.Get(), Draw.CoarseEdge.Get()})
        {
            if (!Material) continue;
            if (Ring0Atlas)
            {
                Material->SetTextureParameterValue(TEXT("ClipmapRing0Atlas"), Ring0Atlas.Get());
            }
            Material->SetScalarParameterValue(TEXT("ClipmapUseRing0Atlas"), CoarseMode);
            Material->SetVectorParameterValue(TEXT("ClipmapRing0Fade"), FadeParam);
        }
    }

private:
    struct FWaterSimParams
    {
        TStrongObjectPtr<UTexture> Derivatives;
        TStrongObjectPtr<UTexture> SlopeMoments;
        float Ready = 0.0f;
        float WindStrength = 0.18f;
        float WaterP2 = 1.0f;
        float ReflectionHaze = 1.0f;
        float Rain = 0.0f;
        FVector2f OpticalScale{1.0f, 1.0f};
        TWeakObjectPtr<UMaterialInstanceDynamic> NearWater;
        TWeakObjectPtr<UTexture> BoundaryTint;
        FLinearColor BoundaryInfo{0, 0, 0, 0};
        FLinearColor BoundaryBounds{0, 0, 0, 0};
        bool bSet = false;
    };
    FWaterSimParams WaterSim;
    float BlockLightEnergy = 0.0f;
    FLinearColor MoonIlluminance{0, 0, 0, 0};
    FLinearColor MoonDirection{0, 0, 1, 0};
    FLinearColor EndKeyDirectionAndIlluminance{0, 0, 1, 0};
    FLinearColor EndKeyColor{FLinearColor::Black};
    TStrongObjectPtr<UTexture2DArray> Ring0Atlas;
    TStrongObjectPtr<UTexture> Ring0SourceRects;
    TArray<MinecraftAnvil::FCanonicalBlockVisualProps> DynamicMaterialProps;
    TArray<FClipmapRing0FaceLutGpu> Ring0FaceLut;
    bool bAllLodTextures = false;

};

// Own the GT ring-component registration list and active/prepared arena
// handles. The Actor remains the UObject outer/instance-component owner; the
// arena's RT references and fence retirement logic are unchanged.
class FClipmapDisplayResources
{
public:
    int32 NumRings() const { return Rings.Num(); }
    bool RingsEmpty() const { return Rings.IsEmpty(); }
    UClipmapRingComponent* RingAt(int32 Index) const { return Rings[Index]; }
    const TArray<UClipmapRingComponent*, TInlineAllocator<MaxLevelCount>>& RingView() const { return Rings; }

    void RegisterRing(AVoxelClipmapActor& Owner, const FIntVector& Origin, FClipmapRingGeometry&& Geometry,
        const TArray<UMaterialInterface*>& Materials, TArray<FClipmapRingRoute>&& Routes, bool bShadows)
    {
        UClipmapRingComponent* Ring = NewObject<UClipmapRingComponent>(&Owner, NAME_None, RF_Transient);
        Owner.AddInstanceComponent(Ring);
        Ring->Initialize(ActiveArena, Origin, MoveTemp(Geometry), Materials, MoveTemp(Routes), bShadows);
        Ring->RegisterComponent();
        Rings.Add(Ring);
    }

    void DestroyRings(uint32 LodMask)
    {
        for (int32 Index = Rings.Num() - 1; Index >= 0; --Index)
        {
            UClipmapRingComponent* Ring = Rings[Index];
            if (!Ring->IsStreamingRing() && !(LodMask & (1u << Ring->GetRingGeometry().Tiles[0].Key.Lod))) continue;
            Ring->DestroyComponent();
            Rings.RemoveAtSwap(Index, EAllowShrinking::No);
        }
    }

    const FClipmapArena::FPtr& Active() const { return ActiveArena; }
    const FClipmapArena::FPtr& Prepared() const { return PackedArena; }

    // Preserve old selection policy and expose whether the prepared arena
    // was reselected. Only a new distinct arena receives initial LUT writes.
    template <typename FCreate>
    bool SelectPrepared(int64 Limit, int32 BrickCap, FCreate&& Create)
    {
        if (PackedArena && PackedArena->Matches(Limit, BrickCap)) return false;
        PackedArena = ActiveArena && ActiveArena->Matches(Limit, BrickCap) ? ActiveArena : Create();
        return true;
    }

    void CommitPrepared() { ActiveArena = PackedArena; }
    void ResetPrepared() { PackedArena.Reset(); }
    void ResetActive() { ActiveArena.Reset(); }

    void Pump()
    {
        if (ActiveArena) ActiveArena->Pump();
        if (PackedArena && PackedArena != ActiveArena) PackedArena->Pump();
    }

private:
    FClipmapArena::FPtr ActiveArena, PackedArena;
    TArray<UClipmapRingComponent*, TInlineAllocator<MaxLevelCount>> Rings;
};

// Own the near-mask UTexture strong reference and queued upload storage.
// UE UpdateTextureRegions owns the completion callback; the bytes and region
// are released only by the original render-command cleanup. No actor pointer
// or owner's lifetime is captured by that callback.
class FClipmapNearMaskTexture
{
public:
    struct FUpload
    {
        FUpdateTextureRegion2D Region;
        TArray<uint32> Pixels;
    };

    void Reset() { MaskTexture.Reset(); }
    UTexture2D* Get() const { return MaskTexture.Get(); }

    bool NeedsSize(int32 Edge) const
    {
        return !MaskTexture || MaskTexture->GetSizeX() != Edge
            || MaskTexture->GetPixelFormat() != PF_R8G8B8A8;
    }

    // Called only at the original allocation decision. The texture may fail,
    // in which case the caller preserves the original cache/dirty failure path.
    bool Allocate(int32 Edge)
    {
        MaskTexture.Reset(UTexture2D::CreateTransient(Edge, Edge, PF_R8G8B8A8));
        if (!MaskTexture) return false;
        MaskTexture->SRGB = false;
        MaskTexture->NeverStream = true;
        MaskTexture->Filter = TF_Nearest;
        MaskTexture->UpdateResource();
        return true;
    }

    // Upload ownership moves from GT to an RT cleanup. The immutable region
    // and payload allocation remain address-stable until the callback.
    void Submit(FUpload* Upload, int32 Width)
    {
        MaskTexture->UpdateTextureRegions(0, 1, &Upload->Region, uint32(Width) * sizeof(uint32), sizeof(uint32),
            reinterpret_cast<uint8*>(Upload->Pixels.GetData()),
            [Upload](uint8*, const FUpdateTextureRegion2D*) { delete Upload; });
    }

private:
    TStrongObjectPtr<UTexture2D> MaskTexture;
};

// Legacy (nonincremental) display tile ownership. The Actor retains UObject
// instance-component references; this owner tracks which active/staged/retiring
// components participate in display and explicit destruction. Packed allocations
// are only bookkeeping here: the arena retains its existing fenced lifetime.
class FLegacyClipmapTiles
{
public:
    const TMap<FTileKey, FResidentTile>& ActiveView() const { return Active; }
    const TMap<FTileKey, FResidentTile>& StagedView() const { return Staged; }
    const TArray<UClipmapTileComponent*>& RetiringView() const { return Retiring; }
    const TMap<FTileKey, FResidentPackedTile>& PackedActiveView() const { return PackedActive; }
    const TMap<FTileKey, FResidentPackedTile>& PackedStagedView() const { return PackedStaged; }
    const FResidentTile* FindActive(const FTileKey& Key) const { return Active.Find(Key); }
    const FResidentPackedTile* FindPackedActive(const FTileKey& Key) const { return PackedActive.Find(Key); }
    const FResidentPackedTile& FindPackedStagedChecked(const FTileKey& Key) const { return PackedStaged.FindChecked(Key); }
    void Stage(const FTileKey& Key, FResidentTile&& Tile) { Staged.Add(Key, MoveTemp(Tile)); }
    void StagePacked(const FTileKey& Key, FResidentPackedTile&& Tile) { PackedStaged.Add(Key, MoveTemp(Tile)); }
    void ClearActive() { Active.Reset(); }
    void ClearStaged() { Staged.Reset(); }
    void ClearPackedActive() { PackedActive.Reset(); }
    void ClearPackedStaged() { PackedStaged.Reset(); }
    void ClearRetiring() { Retiring.Reset(); }
    void CommitStaged() { Active = MoveTemp(Staged); }
    void CommitPackedStaged() { PackedActive = MoveTemp(PackedStaged); }

    void DestroyComponents()
    {
        for (const TMap<FTileKey, FResidentTile>* Set : {&Active, &Staged})
        {
            for (const auto& Tile : *Set)
            {
                Tile.Value.Component->DestroyComponent();
            }
        }
        for (UClipmapTileComponent* Tile : Retiring)
        {
            Tile->DestroyComponent();
        }
    }

    // Capture primitive IDs before DestroyComponent. The caller queues the
    // original visibility cleanup only after this exact bounded LIFO batch.
    bool RetireBatch(TArray<FPrimitiveComponentId>& Ids)
    {
        if (Retiring.IsEmpty()) return false;
        const int32 Count = FMath::Min(RetirementLimit, Retiring.Num());
        for (int32 Index = 0; Index < Count; ++Index)
        {
            UClipmapTileComponent* Tile = Retiring.Pop(EAllowShrinking::No);
            Ids.Add(Tile->GetPrimitiveSceneId());
            Tile->DestroyComponent();
        }
        return true;
    }

    void HideStaged(TArray<FTileVisibilityChange>& Hidden)
    {
        for (const auto& Pair : Staged)
        {
            auto* Tile = Pair.Value.Component;
            Hidden.Add({Tile->GetTileResources(), Tile->GetPrimitiveSceneId(), false});
            Retiring.Add(Tile);
        }
    }

    void ShowStaged(TArray<FTileVisibilityChange>& Changes) const
    {
        for (const auto& Tile : Staged)
        {
            const UClipmapTileComponent& Component = *Tile.Value.Component;
            Changes.Add({Component.GetTileResources(), Component.GetPrimitiveSceneId(), true});
        }
    }

    int32 ReuseOrHideActive(const TSet<FTileKey>& Reused, TArray<FTileVisibilityChange>& Changes)
    {
        int32 RetiredNow = 0;
        for (const auto& Tile : Active)
        {
            if (Reused.Contains(Tile.Key))
            {
                Staged.Add(Tile.Key, Tile.Value);
            }
            else
            {
                UClipmapTileComponent* Component = Tile.Value.Component;
                Changes.Add({Component->GetTileResources(), Component->GetPrimitiveSceneId(), false});
                Retiring.Add(Component);
                ++RetiredNow;
            }
        }
        return RetiredNow;
    }

    void HideActive(TArray<FTileVisibilityChange>& Hidden, int32& RetiredNow)
    {
        for (const auto& Pair : Active)
        {
            UClipmapTileComponent* Tile = Pair.Value.Component;
            Hidden.Add({Tile->GetTileResources(), Tile->GetPrimitiveSceneId(), false});
            Retiring.Add(Tile);
            ++RetiredNow;
        }
    }

    void ReuseOrRetirePacked(const TSet<FTileKey>& Reused, TArray<FClipmapArenaAllocation>& RetiredAllocations)
    {
        for (auto& Pair : PackedActive)
        {
            if (Reused.Contains(Pair.Key))
            {
                PackedStaged.Add(Pair.Key, MoveTemp(Pair.Value));
            }
            else
            {
                RetiredAllocations.Add(Pair.Value.Allocation);
            }
        }
    }

    template <typename FCountTile>
    void ReplacePacked(const FTileKey& Key, FCountTile&& CountTile, TArray<FClipmapArenaAllocation>& Retire,
        uint32& ChangedLods, int32& Added)
    {
        if (const FResidentPackedTile* Old = PackedActive.Find(Key))
        {
            ChangedLods |= 1u << Key.Lod;
            CountTile(*Old, -1);
            Retire.Add(Old->Allocation);
            PackedActive.Remove(Key);
        }
        if (FResidentPackedTile* New = PackedStaged.Find(Key))
        {
            ChangedLods |= 1u << Key.Lod;
            CountTile(*New, 1);
            PackedActive.Add(Key, MoveTemp(*New));
            ++Added;
        }
    }

private:
    TMap<FTileKey, FResidentTile> Active, Staged;
    TMap<FTileKey, FResidentPackedTile> PackedActive, PackedStaged;
    TArray<UClipmapTileComponent*> Retiring;
};

struct FClipmapStreamState
{
    void UpdateLoadedChunkBounds();

    FClipmapSunOcclusion Sun;

    void TickSun()
    {
        if (External.IsActive())
        {
            if (!External.Renderer().GetCommittedConfig().Epoch) return;
            if (External.SunChanged())
            {
                Sun.Invalidate();
                External.ObserveSunRevision();
            }
            const auto Materials = NativeDraw.SolidMaterials();
            Sun.Tick(NativeDraw.Center, NativeDraw.Radius, Materials, [this](auto& Tiles) { External.Renderer().GatherSunTiles(Tiles); });
            return;
        }
        if (!ActiveDraw.Terrain || !Source || !Source->UsesOverworldPresentation()) return;
        const auto Materials = ActiveDraw.SolidMaterials();
        Sun.Tick(ActiveDraw.Center, ActiveDraw.Radius, Materials, [this](FClipmapSunOcclusion::FTiles& Tiles)
        {
            if (Incremental)
            {
                Tiles.Reserve(Residency.Num());
                // Do not project speculative or superseded coarse residents.
                for (const auto& Group : Groups.View())
                for (const auto& Key : Group.Value.Displayed)
                {
                    const auto* Tile = Residency.Find(Key);
                    if (Tile && Tile->SunTile) Tiles.Add(Tile->SunTile);
                }
            }
            else
            {
                Tiles.Reserve(LegacyTiles.ActiveView().Num() + LegacyTiles.PackedActiveView().Num());
                for (const auto& Pair : LegacyTiles.ActiveView()) if (Pair.Value.SunTile) Tiles.Add(Pair.Value.SunTile);
                for (const auto& Pair : LegacyTiles.PackedActiveView()) if (Pair.Value.SunTile) Tiles.Add(Pair.Value.SunTile);
            }
        });
    }

    void Reset()
    {
        Sun.Reset();
        Incremental.Reset();
        Groups.Reset();
        PublicationWork.Reset();
        SlotPublication.Reset();
        RenderBuckets.ResetBuckets();
        Residency.Reset();
        Groups.ResetPublicationQueues();
        MorphFinishFrame = 0;
        RefiningTiles = CoarseningTiles = MovingCorners = 0;
        StreamMaskTiles = 0;
        LoggedWaitingPlan = 0;
        RenderBuckets.ResetRequests();
        StreamReceipts.Reset();
        StreamAvailableColumns.Reset();
        StreamLastCamera.Reset();
        ProjectionStartup = {};
        LoggedStreamFocal = 0;
        StreamLastCameraPosition.Reset();
        bRetainingTransfer = false;
        StreamPressure = {};
        StreamVisibleTiles = StreamDisplayedCoarseTiles = 0;
        Residency.ResetBudget();
        bStreamCoverageReady = bStreamFinalCommitted = bStreamBudgetRejected = bStreamRefreshPending = false;
        StreamRefreshStartTiles = StreamRefreshStartBytes = 0;
        if (Cancellation)
        {
            Cancellation->Store(true);
        }
        Cancellation.Reset();
        BuildFuture = {};
        RequestedMaterials = {};
        LegacyTiles.DestroyComponents();
        LegacyTiles.ClearActive();
        LegacyTiles.ClearStaged();
        DestroyRingComponents();
        LegacyTiles.ClearPackedActive();
        LegacyTiles.ClearPackedStaged();
        DisplayResources.ResetPrepared();
        DisplayResources.ResetActive();
        LegacyTiles.ClearRetiring();
        Waiting.Empty();
        Reused.Reset();
        PendingSavedColumns.Reset();
        BuildingSavedColumns.Reset();
        LastRefreshedColumns.Reset();
        RefreshTiles.Reset();
        Visibility.Reset();
        ActiveDraw = {};
        PreparedDraw = {};
        NearTexture.Reset();
        NearMask.Reset();
        LoadedColumns.Reset();
        SourceStats = {};
        PreparedSourceStats = {};
        LodStatus = {};
        PlanningFlags = AttemptFlags = CommittedFlags = ELodFallbackFlags::None;
        Cursor = 0;
        bLayoutPending = false;
        bRefreshPending = false;
        bRestoreCached = false;
        bGeometryDirty = true;
        bBuildBlocked = false;
        NextBuild = DesiredBuild;
        RetryAfter = 0.0;
        Status = {};
        FullyMaskedTileCount = 0;
        FullyMaskedPackedTiles = 0;
    }

    void AbandonLayout()
    {
        TArray<FTileVisibilityChange> Hidden;
        LegacyTiles.HideStaged(Hidden);
        if (!Hidden.IsEmpty())
        {
            ApplyVisibilityChanges(Visibility.ToSharedRef(), MoveTemp(Hidden));
        }
        LegacyTiles.ClearStaged();
        if (!LegacyTiles.PackedStagedView().IsEmpty())
        {
            TArray<FClipmapArenaAllocation> Allocations;
            for (int32 Index = 0; Index < Waiting.Num(); ++Index)
            {
                const FClipmapArenaAllocation& Allocation = LegacyTiles.FindPackedStagedChecked(Waiting[Index].Key).Allocation;
                if (Index < Cursor) Allocations.Add(Allocation);
                else DisplayResources.Prepared()->FreeUnsubmitted(Allocation);
            }
            DisplayResources.Prepared()->Retire(MoveTemp(Allocations));
            LegacyTiles.ClearPackedStaged();
        }
        Reused.Reset();
        Waiting.Empty();
        PreparedDraw = {};
        RefreshTiles.Reset();
        Cursor = 0;
        bLayoutPending = false;
        bRefreshPending = false;
        bRestoreCached = false;
    }

    void BlockBuild()
    {
        bBuildBlocked = true;
        BlockedCenter = RequestedCenter;
    }

    void RetryAtLowerDetail(const FBuildSettings& Attempt, const TCHAR* Issue)
    {
        NextBuild = Attempt;
        if (Attempt.Policy == ELodExecutionPolicy::GameMode && NextBuild.ReduceDetail())
        {
            UE_LOG(LogVoxelClipmap, Warning,
                TEXT("Clipmap memory limit: %s requested_radius=%d effective_radius=%d density=%d max_voxel=%d (retry)."),
                Issue, DesiredBuild.Radius, NextBuild.Radius, NextBuild.DensityPercent, NextBuild.MaxVoxelSize);
        }
        else
        {
            BlockBuild();
            UE_LOG(LogVoxelClipmap, Warning,
                TEXT("Clipmap memory limit: %s requested_radius=%d effective_radius=%d (holding current layout)."),
                Issue, DesiredBuild.Radius, Status.CommittedLayouts ? ActiveDraw.Radius : 0);
        }
    }

    void RetireTiles()
    {
        TArray<FPrimitiveComponentId> Ids;
        if (!LegacyTiles.RetireBatch(Ids)) return;
        ENQUEUE_RENDER_COMMAND(ForgetRetiredClipmapTiles)(
            [Visibility = Visibility.ToSharedRef(), Ids = MoveTemp(Ids)](FRHICommandListImmediate&)
            {
                for (FPrimitiveComponentId Id : Ids)
                {
                    Visibility->Hidden.Remove(Id);
                }
            });
    }

    void ApplyNightLighting(UMaterialInstanceDynamic& Material, bool bEnergy, bool bMoon, bool bDirection) const
    {
        MaterialInputs.ApplyNightLighting(Material, bEnergy, bMoon, bDirection);
    }

    void ApplyEndKeyLighting(UMaterialInstanceDynamic& Material) const
    {
        MaterialInputs.ApplyEndKeyLighting(Material);
    }

    void ApplyWaterSimParameters(const FClipmapDrawLayout& Draw) const
    {
        MaterialInputs.ApplyWaterSimParameters(Draw);
    }

    void ApplyRing0AtlasParameters(const FClipmapDrawLayout& Draw) const
    {
        MaterialInputs.ApplyRing0AtlasParameters(Draw, [this]() { return External.IsActive(); });
    }

    void ApplyLayoutParameters(const FClipmapDrawLayout& Draw)
    {
        const FVector2D WorldCenter(Draw.Center.Y * ChunkCm, -Draw.Center.X * ChunkCm);
        const FVector2f High(WorldCenter);
        const FVector2f Low(WorldCenter - FVector2D(High));
        const FLinearColor CenterHigh(High.X, High.Y, 0.0f, float(Draw.Radius * ChunkCm * EdgeFadeStart));
        const FLinearColor CenterLow(Low.X, Low.Y, 0.0f, float(Draw.Radius * ChunkCm));
        if (Draw.Terrain)
        {
            Draw.Terrain->SetVectorParameterValue(TEXT("ClipmapCenterHigh"), CenterHigh);
            Draw.Terrain->SetVectorParameterValue(TEXT("ClipmapCenterLow"), CenterLow);
        }
        for (UMaterialInstanceDynamic* Material : Draw.MaskedMaterials())
        {
            if (Material)
            {
                Material->SetVectorParameterValue(TEXT("ClipmapCenterHigh"), CenterHigh);
                Material->SetVectorParameterValue(TEXT("ClipmapCenterLow"), CenterLow);
                Material->SetScalarParameterValue(TEXT("ClipmapMinY"), float(Draw.MinY));
                Material->SetScalarParameterValue(TEXT("ClipmapSaveEdgeStart"), Draw.SaveEdgeStart);
                if (Draw.SaveDistance)
                {
                    Material->SetTextureParameterValue(TEXT("ClipmapSaveDistance"), Draw.SaveDistance.Get());
                }
            }
        }
        ApplyWaterSimParameters(Draw);
        ApplyRing0AtlasParameters(Draw);
        LoadedColumns.Invalidate();
        UploadChunkMask(Draw);
    }

    bool UploadChunkMask(const FClipmapDrawLayout& Draw)
    {
        if (Incremental || External.IsActive()) return UploadStreamChunkMask(Draw);
        if (!LoadedColumns.IsEnabled() || !LoadedColumns.IsDirty() || (!Draw.Edge && !Draw.Water)) { return false; }
        const int32 Edge = Draw.Radius * 2;
        auto* Upload = new FClipmapNearMaskTexture::FUpload;
        Upload->Region = FUpdateTextureRegion2D(0, 0, 0, 0, Edge, Edge);
        Upload->Pixels.SetNumZeroed(Edge * Edge);
        int32 Count = 0;
        FIntPoint BoundsMin(MAX_int32), BoundsMax(MIN_int32);
        for (const auto& Pair : LoadedColumns.View())
        {
            if (Pair.Value == 0u) { continue; }
            const FIntPoint Relative = Pair.Key - Draw.Center;
            const FIntPoint Local = Relative + FIntPoint(Draw.Radius);
            if (uint32(Local.X) >= uint32(Edge) || uint32(Local.Y) >= uint32(Edge)) { continue; }
            Upload->Pixels[Local.X + Local.Y * Edge] = Pair.Value;
            BoundsMin.X = FMath::Min(BoundsMin.X, Relative.X);
            BoundsMin.Y = FMath::Min(BoundsMin.Y, Relative.Y);
            BoundsMax.X = FMath::Max(BoundsMax.X, Relative.X + 1);
            BoundsMax.Y = FMath::Max(BoundsMax.Y, Relative.Y + 1);
            ++Count;
        }
        if (NearTexture.NeedsSize(Edge) && !NearTexture.Allocate(Edge)) { delete Upload; return false; }
        NearTexture.Submit(Upload, Edge);
        const FLinearColor Bounds = Count ? FLinearColor(BoundsMin.X, BoundsMin.Y, BoundsMax.X, BoundsMax.Y)
            : FLinearColor(0, 0, 0, 0);
        for (UMaterialInstanceDynamic* Material : Draw.MaskedMaterials())
        {
            if (Material)
            {
                Material->SetTextureParameterValue(TEXT("ClipmapLoadedChunks"), NearTexture.Get());
                Material->SetVectorParameterValue(TEXT("ClipmapLoadedBounds"), Bounds);
                Material->SetScalarParameterValue(TEXT("ClipmapMinY"), float(Draw.MinY));
                Material->SetScalarParameterValue(TEXT("ClipmapUseLoadedChunks"), 1.0f);
            }
        }
        Status.MaskedChunks = Count;
        NearMask.SetLayout(Draw.Center, Draw.MinY);
        LoadedColumns.ClearDirty();
        return true;
    }


    bool UploadStreamChunkMask(const FClipmapDrawLayout& Draw)
    {
        if (!LoadedColumns.IsEnabled() || !LoadedColumns.IsDirty() || (!Draw.Edge && !Draw.Water)) return false;
        static const bool bTraceMask = FParse::Param(FCommandLine::Get(), TEXT("ClipmapNearMaskTrace"));
        const int32 Edge = Draw.Radius * 2;
        const FIntPoint Origin = Draw.Center - FIntPoint(Draw.Radius);
        const bool bNewSize = NearTexture.NeedsSize(Edge);
        const bool bFull = bNewSize || !NearMask.Matches(Draw.Center, Draw.MinY) || NearMask.NumPixels() != Edge * Edge;
        if (bNewSize && !NearTexture.Allocate(Edge)) return false;
        auto Update = NearMask.Update(bFull, Edge, Origin, Draw.Center, Draw.MinY, Status.MaskedChunks,
            bTraceMask, LoadedColumns.View());
        const int32 Count = Update.Count;
        const FIntPoint Min = Update.Min, Max = Update.Max;
        TArray<FIntPoint>& NewlyMasked = Update.NewlyMasked;
        LoadedColumns.ClearDirty();
        if (Max.X <= Min.X || Max.Y <= Min.Y) return false;

        auto* Upload = new FClipmapNearMaskTexture::FUpload;
        const FIntPoint Size = Max - Min;
        Upload->Region = FUpdateTextureRegion2D(Min.X, Min.Y, 0, 0, Size.X, Size.Y);
        Upload->Pixels.SetNumUninitialized(Size.X * Size.Y);
        for (int32 Row = 0; Row < Size.Y; ++Row)
        {
            FMemory::Memcpy(Upload->Pixels.GetData() + Row * Size.X, NearMask.Pixels() + (Min.Y + Row) * Edge + Min.X,
                size_t(Size.X) * sizeof(uint32));
        }
        NearTexture.Submit(Upload, Size.X);
        if (bTraceMask)
        {
            const uint64 SubmitFrame = GFrameCounter, Epoch = SourceEpoch;
            ENQUEUE_RENDER_COMMAND(ClipmapNearMaskPublished)(
                [SubmitFrame, Epoch, Origin, Min, Max, Columns = MoveTemp(NewlyMasked)](FRHICommandListImmediate&)
                {
                    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_NearMaskReadyRT);
                    UE_LOG(LogVoxelClipmap, Display,
                        TEXT("Clipmap near mask ordered: gt=%llu rt=%u origin=(%d,%d) pixels=(%d,%d)-(%d,%d)"),
                        SubmitFrame, GFrameNumberRenderThread, Origin.X, Origin.Y, Min.X, Min.Y, Max.X, Max.Y);
                    for (const FIntPoint Column : Columns)
                    {
                        UE_LOG(LogVoxelClipmap, Display,
                            TEXT("Clipmap near mask set: epoch=%llu gt=%llu rt=%u column=(%d,%d)"),
                            Epoch, SubmitFrame, GFrameNumberRenderThread, Column.X, Column.Y);
                    }
                });
        }
        NearMask.RecordUpload(bFull, Origin, Min, Max, LoadedColumns.Bounds());
        const auto Relative = [&](FIntPoint At)
        {
            At -= Draw.Center;
            return FIntPoint(FMath::Clamp(At.X, -Draw.Radius, Draw.Radius),
                FMath::Clamp(At.Y, -Draw.Radius, Draw.Radius));
        };
        const FIntPoint Begin = Relative(LoadedColumns.Bounds().Min);
        const FIntPoint End = Relative(LoadedColumns.Bounds().Max);
        const FLinearColor Bounds = Count ? FLinearColor(Begin.X, Begin.Y, End.X, End.Y) : FLinearColor(0, 0, 0, 0);
        for (UMaterialInstanceDynamic* Material : Draw.MaskedMaterials())
        {
            if (!Material) continue;
            Material->SetTextureParameterValue(TEXT("ClipmapLoadedChunks"), NearTexture.Get());
            Material->SetVectorParameterValue(TEXT("ClipmapLoadedBounds"), Bounds);
            Material->SetScalarParameterValue(TEXT("ClipmapMinY"), float(Draw.MinY));
            Material->SetScalarParameterValue(TEXT("ClipmapUseLoadedChunks"), 1.0f);
        }
        Status.MaskedChunks = Count;
        if (&Draw == &NativeDraw) External.AdvanceMaskRevision();
        return true;
    }

    void HideFullyMaskedTiles()
    {
        if (!LoadedColumns.IsEnabled() || !Visibility) { return; }
        TSet<FPrimitiveComponentId> Hidden;
        for (const auto& Pair : LegacyTiles.ActiveView())
        {
            if (IsFullyMasked(Pair.Key)) { Hidden.Add(Pair.Value.Component->GetPrimitiveSceneId()); }
        }
        FullyMaskedTileCount = Hidden.Num();
        ENQUEUE_RENDER_COMMAND(ClipmapHideCoveredTiles)(
            [Extension = Visibility.ToSharedRef(), Hidden = MoveTemp(Hidden)](FRHICommandListImmediate&) mutable
            {
                Extension->FullyMasked = MoveTemp(Hidden);
            });
    }

    uint32 RequiredSectionMask(const FTileKey& Key) const
    {
        const int32 SpanBlocks = TileEdge * Key.GetVoxelSize();
        const int32 FirstSection = FMath::Clamp((Key.Coordinate.Y * SpanBlocks) / ChunkEdge, 0, 31);
        const int32 MaxYOffset = FMath::Min((Key.Coordinate.Y + 1) * SpanBlocks, ActiveDraw.Height);
        const int32 EndSection = FMath::Clamp(FMath::DivideAndRoundUp(MaxYOffset, ChunkEdge), FirstSection, 32);
        uint32 Mask = 0u;
        for (int32 Section = FirstSection; Section < EndSection; ++Section)
        {
            Mask |= (1u << uint32(Section));
        }
        return Mask;
    }

    bool IsFullyMasked(const FTileKey& Key) const
    {
        const FIntRect Bounds = TileChunkBounds(Key);
        const int32 Width = Bounds.Width();
        if (!LoadedColumns.IsEnabled() || Width * Width > LoadedColumns.View().Num() || !Bounds.Intersect(LoadedColumns.Bounds())) return false;
        const uint32 Required = RequiredSectionMask(Key);
        if (Required == 0u) return false;
        for (int32 Z = Bounds.Min.Y; Z < Bounds.Max.Y; ++Z)
        {
            for (int32 X = Bounds.Min.X; X < Bounds.Max.X; ++X)
            {
                if ((LoadedColumns.View().FindRef(FIntPoint(X, Z)) & Required) != Required) return false;
            }
        }
        return true;
    }

    UMaterialInterface& TerrainFor(const FTileKey& Key, const FClipmapDrawLayout& Draw) const
    {
        UMaterialInterface* Edge = Key.Lod >= 1 && Draw.CoarseEdge ? Draw.CoarseEdge.Get() : Draw.Edge.Get();
        // Fine-ring foliage needs a cutout even when the tile is wholly
        // outside the near mask. Coarse crowns use the opaque area average.
        if (Edge && Draw.bOpaqueInterior && Draw.bUsePackedRing0 && Key.Lod == 0) return *Edge;
        if (Edge && !Draw.bOpaqueInterior && (LoadedColumns.IsEnabled() || Key.Lod == Draw.OuterLod))
        {
            return *Edge;
        }
        if (Edge)
        {
            const FIntRect Bounds = TileChunkBounds(Key);
            const int32 MaxDistance = FMath::Max(ChunkDistance(Bounds.Min, Draw.Center), ChunkDistance(Bounds.Max, Draw.Center));
            const bool bTouchesLive = LoadedColumns.IsEnabled() && LoadedColumns.Bounds().Width() > 0 && Bounds.Intersect(LoadedColumns.Bounds());
            if (bTouchesLive || MaxDistance > Draw.Radius * EdgeFadeStart
                || (Draw.SaveDistance && MaxDistance > Draw.SaveEdgeStart / ChunkCm))
            {
                return *Edge;
            }
        }
        UMaterialInterface* Terrain = Key.Lod >= 1 && Draw.CoarseTerrain ? Draw.CoarseTerrain.Get() : Draw.Terrain.Get();
        return *(Terrain ? Terrain : Draw.Parents.Terrain.Get());
    }

    UMaterialInterface& WaterFor(const FClipmapDrawLayout& Draw) const
    {
        return *Draw.Water;
    }

    void RefreshActiveMaterials()
    {
        for (const auto& Pair : LegacyTiles.ActiveView())
        {
            UClipmapTileComponent& Tile = *Pair.Value.Component;
            Tile.SetTileMaterials(TerrainFor(Pair.Key, ActiveDraw), WaterFor(ActiveDraw));
        }
        if (Incremental)
        {
            RefreshStreamRoutes();
            return;
        }
        FullyMaskedPackedTiles = 0;
        for (UClipmapRingComponent* Ring : DisplayResources.RingView())
        {
            TArray<FClipmapRingRoute> Routes;
            const TArray<FClipmapRingTile>& Tiles = Ring->GetRingGeometry().Tiles;
            Routes.Reserve(Tiles.Num());
            for (int32 Index = 0; Index < Tiles.Num(); ++Index)
            {
                const FTileKey& Key = Tiles[Index].Key;
                const FClipmapRingRoute Route{Ring->FindMaterial(TerrainFor(Key, ActiveDraw)),
                    Ring->FindMaterial(WaterFor(ActiveDraw)), IsFullyMasked(Key)};
                check(Route.Terrain != INDEX_NONE && Route.Water != INDEX_NONE);
                FullyMaskedPackedTiles += int32(Route.bFullyMasked);
                Routes.Add(Route);
            }
            Ring->SetRoutes(MoveTemp(Routes));
        }
    }

    void DestroyRingComponents(uint32 LodMask = MAX_uint32)
    {
        DisplayResources.DestroyRings(LodMask);
        FullyMaskedPackedTiles = 0;
    }

    void RetirePackedLayout()
    {
        DestroyRingComponents();
        if (DisplayResources.Active())
        {
            TArray<FClipmapArenaAllocation> Retire;
            for (const auto& Pair : LegacyTiles.PackedActiveView()) Retire.Add(Pair.Value.Allocation);
            DisplayResources.Active()->Retire(MoveTemp(Retire));
        }
        LegacyTiles.ClearPackedActive();
        DisplayResources.ResetActive();
        DisplayResources.ResetPrepared();
        LodStatus.Packed = {};
    }

    FResidentPackedTile MakePackedResident(const FTileMesh& Mesh, const FClipmapArenaAllocation& Allocation)
    {
        const double Scale = Mesh.Key.GetVoxelSize() * BlockCentimeters;
        const FVector Origin = FVector(Mesh.Origin.Z, -double(Mesh.Origin.X), Mesh.Origin.Y) * BlockCentimeters;
        const auto WorldBounds = [&Origin, Scale](const FBox3f& Local)
        {
            return FBox(Origin + FVector(Local.Min) * Scale, Origin + FVector(Local.Max) * Scale)
                .ExpandBy(FMath::Max(2.0, Scale / 64.0));
        };
        FResidentPackedTile Resident;
        if (!Incremental && Source && Source->UsesOverworldPresentation()) Resident.SunTile = FClipmapSunTile::FromMesh(Mesh);
        Resident.Hash = Mesh.MeshHash;
        Resident.Allocation = Allocation;
        Resident.Bounds = WorldBounds(Mesh.LocalBounds);
        Resident.PayloadBytes = Mesh.Packed->GetGpuBytes();
        Resident.QuadCount = Mesh.Packed->Quads.Num();
        Resident.Bricks.Reserve(Mesh.Packed->Bricks.Num());
        for (const FPackedClipmapBrick& Brick : Mesh.Packed->Bricks)
        {
            const uint32 FirstQuad = Allocation.QuadBytes.Start / sizeof(FPackedClipmapQuad) + Brick.FirstQuad;
            Resident.Bricks.Add({WorldBounds(Brick.LocalBounds), FirstQuad, uint32(Brick.QuadCount), Brick.Channel});
        }
        return Resident;
    }

    bool PreparePacked(AVoxelClipmapActor& Owner, const FBuildStats& Stats)
    {
        const int64 Limit = PreparedBuild.MemoryBudgetBytes;
        const int32 BrickCap = PreparedBuild.CandidateTileLimit;
        if (DisplayResources.SelectPrepared(Limit, BrickCap, [&]()
            { return FClipmapArena::Create(Limit, BrickCap, Owner.GetWorld()->Scene->GetFeatureLevel()); }))
        {
            if (DisplayResources.Prepared() && DisplayResources.Prepared() != DisplayResources.Active())
            {
                if (!MaterialInputs.DynamicProps().IsEmpty()) DisplayResources.Prepared()->UpdateMaterialLut(MaterialInputs.DynamicProps());
                if (!MaterialInputs.FaceLut().IsEmpty())
                {
                    DisplayResources.Prepared()->UpdateRing0FaceLut(MaterialInputs.FaceLut());
                }
            }
        }
        if (!DisplayResources.Prepared())
        {
            AbandonLayout();
            return false;
        }
        int32 Pending = 0;
        for (int32 Index = 0; Index < Waiting.Num(); ++Index)
        {
            FTileMesh& Mesh = Waiting[Index];
            const FResidentPackedTile* Old = DisplayResources.Prepared() == DisplayResources.Active() ? LegacyTiles.FindPackedActive(Mesh.Key) : nullptr;
            if (Old && Old->Hash == Mesh.MeshHash)
            {
                Reused.Add(Mesh.Key);
                Mesh = FTileMesh{};
                continue;
            }
            FClipmapArenaAllocation Allocation;
            if (!DisplayResources.Prepared()->Allocate(*Mesh.Packed, Allocation))
            {
                UE_LOG(LogVoxelClipmap, Warning,
                    TEXT("Clipmap arena exhausted: use=%lld reserve=%lld needed_quad=%lld needed_bricks=%d budget=%lld fragmentation=%.4f"),
                    DisplayResources.Prepared()->GetUsedBytes(), DisplayResources.Prepared()->GetReservedBytes(), Mesh.Packed->GetQuadBytes(),
                    Mesh.Packed->Bricks.Num(), Limit, DisplayResources.Prepared()->GetFragmentation());
                for (const auto& Pair : LegacyTiles.PackedStagedView()) DisplayResources.Prepared()->FreeUnsubmitted(Pair.Value.Allocation);
                LegacyTiles.ClearPackedStaged();
                AbandonLayout();
                return false;
            }
            LegacyTiles.StagePacked(Mesh.Key, MakePackedResident(Mesh, Allocation));
            if (Index != Pending) Waiting[Pending] = MoveTemp(Mesh);
            ++Pending;
        }
        Waiting.SetNum(Pending, EAllowShrinking::Yes);
        PreparedGpuBytes = Stats.BufferBytes;
        PreparedPackedBricks = Stats.PackedSubBricks;
        PreparedPackedQuads = Stats.PackedQuads;
        return true;
    }

    void RegisterRingComponents(AVoxelClipmapActor& Owner, uint32 LodMask = MAX_uint32)
    {
        TArray<UMaterialInterface*> Materials;
        for (UMaterialInterface* Material : {ActiveDraw.Terrain.Get(), ActiveDraw.CoarseTerrain.Get(), ActiveDraw.Edge.Get(),
            ActiveDraw.CoarseEdge.Get(), ActiveDraw.Water.Get()})
        {
            if (Material) Materials.AddUnique(Material);
        }
        Materials.AddUnique(ActiveDraw.Parents.Terrain.Get());
        FClipmapRingGeometry Geometry[MaxLevelCount];
        TArray<FClipmapRingRoute> Routes[MaxLevelCount];
        for (const auto& Pair : LegacyTiles.PackedActiveView())
        {
            const FTileKey& Key = Pair.Key;
            if (!(LodMask & (1u << Key.Lod))) continue;
            const FResidentPackedTile& Tile = Pair.Value;
            FClipmapRingGeometry& Ring = Geometry[Key.Lod];
            Ring.Tiles.Add({Key, Tile.Bounds, Tile.Allocation, Ring.Bricks.Num(), Tile.Bricks.Num()});
            Ring.Bricks.Append(Tile.Bricks);
            Ring.WorldBounds += Tile.Bounds;
            const FClipmapRingRoute Route{Materials.IndexOfByKey(&TerrainFor(Key, ActiveDraw)),
                Materials.IndexOfByKey(&WaterFor(ActiveDraw)), IsFullyMasked(Key)};
            check(Route.Terrain != INDEX_NONE && Route.Water != INDEX_NONE);
            FullyMaskedPackedTiles += Route.bFullyMasked;
            Routes[Key.Lod].Add(Route);
        }
        const FIntVector Origin(ActiveDraw.Center.X * ChunkEdge, 0, ActiveDraw.Center.Y * ChunkEdge);
        for (int32 Lod = 0; Lod < MaxLevelCount; ++Lod)
        {
            if (Geometry[Lod].Tiles.IsEmpty()) continue;
            DisplayResources.RegisterRing(Owner, Origin, MoveTemp(Geometry[Lod]), Materials, MoveTemp(Routes[Lod]),
                ActiveDraw.Parents.bShadows && Lod == 0);
        }
    }

    bool PrepareRefresh(FBuildResult&& Built, const FVector& Camera, AVoxelClipmapActor& Owner)
    {
        PreparedBuild = Built.Settings;
        PreparedDraw = ActiveDraw;
        Waiting = MoveTemp(Built.Tiles);
        RefreshTiles = MoveTemp(Built.RefreshedTiles);
        PreparedRefreshFlags = Built.FallbackFlags;
        LodStatus.LastRefreshSource = Built.Stats.Source;
        if (!PreparePacked(Owner, Built.Stats)) return false;
        RefreshUploadBytes = 0;
        for (const FTileMesh& Mesh : Waiting) RefreshUploadBytes += Mesh.Packed->GetGpuBytes();
        SortWaiting(Camera);
        bRefreshPending = true;
        bLayoutPending = true;
        return true;
    }

    bool Prepare(FBuildResult&& Built, const FVector& Camera, AVoxelClipmapActor& Owner)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_PrepareLayout);
        PreparedBuild = Built.Settings;
        PreparedDraw = ActiveDraw;
        PreparedDraw.Center = RequestedCenter;
        PreparedDraw.Radius = PreparedBuild.Radius;
        PreparedDraw.OuterLod = Built.OuterLod;
        PreparedDraw.MinY = Built.DimensionMinY;
        PreparedDraw.Height = Built.DimensionHeight;
        bRestoreCached = Built.bLayoutCacheHit && !Status.CommittedLayouts
            && (CVarClipmapUploadKiB->GetFlags() & ECVF_SetByMask) == ECVF_SetByConstructor;
        bPreparedLayoutCacheHit = Built.bLayoutCacheHit;
        bPreparedSavedColumnsDeferred = Built.bDeferredSavedColumns;
        const bool bOverworld = Source->UsesOverworldPresentation();
        PreparedDraw.bUsePackedRing0 = bOverworld && PreparedBuild.Backend == EClipmapBackend::PackedArena;
        if (Incremental)
        {
            PreparedDraw.SetRing0Bounds(Incremental->GetFinalPlan().Bands[0]);
        }
        else
        {
            TArray<int32, TInlineAllocator<MaxLevelCount>> BandRadii;
            const bool bLiveJoin = Source->NeedsFullResolutionJoin();
            GetClipmapBandRadii(PreparedBuild, bLiveJoin, Source->UsesSaveWaterSurfaces() && bOverworld, BandRadii);
            TArray<FIntPoint, TInlineAllocator<MaxLevelCount>> Centers;
            Centers.Init(PreparedDraw.Center, BandRadii.Num());
            FIntRect Bounds[MaxLevelCount];
            GetClipmapBandBounds(BandRadii, Centers, PreparedDraw.Center, bLiveJoin ? PreparedBuild.MinRing0Chunks : 0, Bounds);
            PreparedDraw.SetRing0Bounds(Bounds[0]);
        }
        const AVoxelClipmapActor* Defaults = GetDefault<AVoxelClipmapActor>();
        PreparedDraw.bOpaqueInterior = bOverworld && RequestedMaterials.Terrain.Get() == Defaults->TerrainMaterial
            && RequestedMaterials.Edge.Get() == Defaults->TerrainEdgeMaterial;
        if (RequestedMaterials.Terrain.Get() != ActiveDraw.Parents.Terrain.Get())
        {
            PreparedDraw.Terrain.Reset(CreateClipmapMaterial(RequestedMaterials.Terrain.Get(), Owner, bOverworld));
            PreparedDraw.CoarseTerrain.Reset(bOverworld ? CreateClipmapMaterial(RequestedMaterials.Terrain.Get(), Owner, true, false) : nullptr);
            if (PreparedDraw.bOpaqueInterior && LoadedColumns.IsEnabled())
            {
                PreparedDraw.Terrain->SetScalarParameterValue(TEXT("ClipmapUseLoadedChunks"), 1.0f);
                PreparedDraw.CoarseTerrain->SetScalarParameterValue(TEXT("ClipmapUseLoadedChunks"), 1.0f);
            }
        }
        if (RequestedMaterials.Edge.Get() != ActiveDraw.Parents.Edge.Get())
        {
            PreparedDraw.Edge.Reset(CreateClipmapMaterial(RequestedMaterials.Edge.Get(), Owner, bOverworld));
            PreparedDraw.CoarseEdge.Reset(bOverworld ? CreateClipmapMaterial(RequestedMaterials.Edge.Get(), Owner, true, false) : nullptr);
        }
        if (RequestedMaterials.Water.Get() != ActiveDraw.Parents.Water.Get())
        {
            PreparedDraw.Water.Reset(CreateClipmapMaterial(RequestedMaterials.Water.Get(), Owner, bOverworld));
        }
        const auto ActiveMaterials = ActiveDraw.SolidMaterials();
        for (UMaterialInstanceDynamic* Material : PreparedDraw.SolidMaterials())
        {
            if (Material && !ActiveMaterials.Contains(Material))
            {
                ApplyNightLighting(*Material, true, true, true);
                if (MaterialInputs.HasEndKey()) ApplyEndKeyLighting(*Material);
            }
        }
        ApplyWaterSimParameters(PreparedDraw);
        ApplyRing0AtlasParameters(PreparedDraw);
        PreparedDraw.SaveDistance.Reset();
        PreparedDraw.SaveEdgeStart = -1.0f;
        if (bOverworld && !Built.SaveEdgeDistance.IsEmpty())
        {
            const int32 Width = PreparedBuild.Radius * 2;
            check(Built.SaveEdgeDistance.Num() == Width * Width);
            PreparedDraw.SaveDistance.Reset(UTexture2D::CreateTransient(Width, Width, PF_G8));
            if (PreparedDraw.SaveDistance)
            {
                UTexture2D& Texture = *PreparedDraw.SaveDistance;
                Texture.SRGB = false;
                Texture.NeverStream = true;
                Texture.Filter = TF_Bilinear;
                Texture.AddressX = Texture.AddressY = TA_Clamp;
                FTexture2DMipMap& Mip = Texture.GetPlatformData()->Mips[0];
                FMemory::Memcpy(Mip.BulkData.Lock(LOCK_READ_WRITE), Built.SaveEdgeDistance.GetData(), Built.SaveEdgeDistance.Num());
                Mip.BulkData.Unlock();
                Texture.UpdateResource();
                PreparedDraw.SaveEdgeStart = float(Built.SaveEdgeInnerChunks * ChunkCm);
            }
        }
        PreparedDraw.Parents = MoveTemp(RequestedMaterials);
        PreparedSourceStats = Built.Stats.Source;
        Waiting = MoveTemp(Built.Tiles);
        if (PreparedBuild.Backend == EClipmapBackend::PackedArena)
        {
            if (!PreparePacked(Owner, Built.Stats)) return false;
            SortWaiting(Camera);
            bLayoutPending = true;
            UE_LOG(LogVoxelClipmap, Display,
                TEXT("PackedArena built (%d,%d) worker_ms=%.1f uploads=%d reused=%d quads=%lld sub_bricks=%d payload=%lld used=%lld reserved=%lld"),
                RequestedCenter.X, RequestedCenter.Y, Built.Stats.WorkerMs, Waiting.Num(), Reused.Num(),
                PreparedPackedQuads, PreparedPackedBricks, PreparedGpuBytes, DisplayResources.Prepared()->GetUsedBytes(), DisplayResources.Prepared()->GetReservedBytes());
            return true;
        }
        int32 Pending = 0;
        int64 WaitingBytes = 0;
        PreparedGpuBytes = 0;
        for (int32 Index = 0; Index < Waiting.Num(); ++Index)
        {
            FTileMesh& Mesh = Waiting[Index];
            check(Mesh.LocalBounds.IsValid);
            const int64 Bytes = Mesh.Solid.GetUploadBytes() + Mesh.Water.GetUploadBytes();
            PreparedGpuBytes += Bytes;
            const FResidentTile* Old = LegacyTiles.FindActive(Mesh.Key);
            if (Old && Old->Hash == Mesh.MeshHash
                && bool(Old->Component->bCastDynamicShadow) == (PreparedDraw.Parents.bShadows && Mesh.Key.Lod == 0))
            {
                Reused.Add(Mesh.Key);
                Mesh = FTileMesh{};
            }
            else
            {
                WaitingBytes += Bytes;
                if (Pending != Index) Waiting[Pending] = MoveTemp(Mesh);
                ++Pending;
            }
        }
        Waiting.SetNum(Pending, EAllowShrinking::Yes);
        if (PreparedBuild.bLimitLayoutMemory)
        {
            const int64 ResidentBytes = Owner.GetGeometryStatus().ResidentBufferBytes;
            if (ResidentBytes + WaitingBytes > PreparedBuild.MemoryBudgetBytes)
            {
                UE_LOG(LogVoxelClipmap, Log, TEXT("Clipmap buffer budget: resident=%lld pending=%lld limit=%lld."),
                    ResidentBytes, WaitingBytes, PreparedBuild.MemoryBudgetBytes);
                AbandonLayout();
                return false;
            }
        }
        if (Status.CommittedLayouts == 0)
        {
            ApplyLayoutParameters(PreparedDraw);
        }
        SortWaiting(Camera);
        bLayoutPending = true;
        UE_LOG(LogVoxelClipmap, Log, TEXT("Built (%d,%d) in %.1f ms: %d uploads, %d reused, %lld packed bytes, save edge starts after %.1f chunks"),
            RequestedCenter.X, RequestedCenter.Y, Built.Stats.WorkerMs, Waiting.Num(), Reused.Num(), Built.Stats.BufferBytes,
            PreparedDraw.SaveEdgeStart >= 0.0f ? PreparedDraw.SaveEdgeStart / ChunkCm : -1.0);
        return true;
    }

    void SortWaiting(const FVector& Camera)
    {
        const FVector Eye = FVector(-Camera.Y, Camera.Z, Camera.X) / BlockCentimeters;
        const auto DistanceSquared = [&Eye](const FTileMesh& Mesh)
        {
            const double HalfSpan = 0.5 * TileEdge * Mesh.Key.GetVoxelSize();
            return FVector::DistSquared(Eye, FVector(Mesh.Origin) + FVector(HalfSpan));
        };
        Waiting.Sort([&DistanceSquared](const FTileMesh& A, const FTileMesh& B)
        {
            return DistanceSquared(A) < DistanceSquared(B);
        });
        Cursor = 0;
    }

    void UploadTiles(AVoxelClipmapActor& Owner)
    {
        if (bRestoreCached)
        {
            for (int32 Slot = 0; Slot < ClipmapStagingSlots && Cursor < Waiting.Num(); ++Slot)
            {
                const int32 Before = Cursor;
                UploadPackedTiles(Waiting.Num() - Cursor, false, true);
                if (Before == Cursor) break;
            }
            return;
        }
        const bool bThrottleLoading = PreparedBuild.ShouldThrottleLoading();
        const int32 EffectiveTileLimit = bThrottleLoading ? FMath::Min(Owner.MaxTilesPerFrame, 6)
            : Owner.MaxTilesPerFrame;
        const int32 PerActorRemaining = FMath::Max(0, FMath::Clamp(EffectiveTileLimit, 1, UploadLimit) - Status.UploadedThisFrame);
        const int32 CandidateCount = FMath::Min(Waiting.Num() - Cursor, PerActorRemaining);
        if (!CandidateCount)
        {
            return;
        }
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_SubmitUploads);
        if (PreparedBuild.Backend == EClipmapBackend::PackedArena)
        {
            UploadPackedTiles(CandidateCount, bThrottleLoading);
            return;
        }
        TArray<FTileUpload> Uploads;
        TArray<UClipmapTileComponent*, TInlineAllocator<UploadLimit>> Components;
        Uploads.Reserve(CandidateCount);
        int64 BatchBytes = 0;
        const bool bShowImmediately = Status.CommittedLayouts == 0 && !LoadedColumns.IsEnabled();
        UWorld* World = Owner.GetWorld();
        for (int32 Index = 0; Index < CandidateCount; ++Index)
        {
            FTileMesh& Mesh = Waiting[Cursor];
            const int64 Bytes = Mesh.Solid.GetUploadBytes() + Mesh.Water.GetUploadBytes();
            if (!GUploadBudget.TryClaim(Bytes, UploadKiBPerFrame, bThrottleLoading))
            {
                break;
            }
            ++Cursor;
            BatchBytes += Bytes;
            auto SunTile = Source && Source->UsesOverworldPresentation() ? FClipmapSunTile::FromMesh(Mesh) : nullptr;
            FTileUpload& Upload = Uploads.Emplace_GetRef(MoveTemp(Mesh), World->Scene->GetFeatureLevel(), bShowImmediately);
            UClipmapTileComponent* Tile = NewObject<UClipmapTileComponent>(&Owner, NAME_None, RF_Transient);
            Owner.AddInstanceComponent(Tile);
            Tile->Initialize(Mesh, Upload.Resources, TerrainFor(Mesh.Key, PreparedDraw), WaterFor(PreparedDraw),
                PreparedDraw.Parents.bShadows);
            Components.Add(Tile);
            LegacyTiles.Stage(Mesh.Key, {Tile, Mesh.MeshHash, MoveTemp(SunTile)});
        }
        if (Uploads.IsEmpty())
        {
            return;
        }
        UploadClipmapTiles(MoveTemp(Uploads));
        TArray<FTileVisibilityChange> Hidden;
        for (UClipmapTileComponent* Tile : Components)
        {
            Tile->RegisterComponent();
            if (!bShowImmediately)
            {
                Hidden.Add({Tile->GetTileResources(), Tile->GetPrimitiveSceneId(), false});
            }
        }
        ApplyVisibilityChanges(Visibility.ToSharedRef(), MoveTemp(Hidden));
        NoteUploads(Components.Num(), BatchBytes);
    }

    void UploadPackedTiles(int32 Candidates, bool bThrottleLoading, bool bRestore = false)
    {
        const int32 Slot = DisplayResources.Prepared()->FindAvailableStagingSlot();
        if (Slot == INDEX_NONE) return;
        TArray<FClipmapArenaUpload> Uploads;
        Uploads.Reserve(FMath::Min(Candidates, 256));
        uint32 BatchBytes = 0;
        for (int32 Index = 0; Index < Candidates; ++Index)
        {
            FTileMesh& Mesh = Waiting[Cursor];
            const uint32 Bytes = uint32(Mesh.Packed->GetGpuBytes());
            check(Bytes <= ClipmapStagingSlotBytes);
            if (BatchBytes + Bytes > ClipmapStagingSlotBytes
                || (!bRestore && !GUploadBudget.TryClaim(Bytes, UploadKiBPerFrame, bThrottleLoading)))
            {
                break;
            }
            Uploads.Emplace(LegacyTiles.FindPackedStagedChecked(Mesh.Key).Allocation, MoveTemp(*Mesh.Packed));
            Mesh.Packed.Reset();
            BatchBytes += Bytes;
            ++Cursor;
        }
        if (Uploads.IsEmpty()) return;
        const int32 Count = Uploads.Num();
        DisplayResources.Prepared()->QueueUploads(Slot, MoveTemp(Uploads), BatchBytes);
        NoteUploads(Count, BatchBytes);
    }

    void NoteUploads(int32 NumTiles, int64 BatchBytes)
    {
        GUploadBudget.Fence.BeginFence();
        Status.UploadedThisFrame += NumTiles;
        UploadedBytesThisFrame += BatchBytes;
        Status.PeakUploadsPerFrame = FMath::Max(Status.PeakUploadsPerFrame, Status.UploadedThisFrame);
        Status.PeakUploadBytesPerFrame = FMath::Max(Status.PeakUploadBytesPerFrame, UploadedBytesThisFrame);
        CSV_CUSTOM_STAT_GLOBAL(ClipmapUploadedTiles, NumTiles, ECsvCustomStatOp::Accumulate);
        CSV_CUSTOM_STAT_GLOBAL(ClipmapUploadedKiB, double(BatchBytes) / 1024.0, ECsvCustomStatOp::Accumulate);
    }

    void Commit(AVoxelClipmapActor& Owner)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_CommitLayout);
        if (bRefreshPending)
        {
            CommitRefresh(Owner);
            return;
        }
        if (PreparedBuild.Backend == EClipmapBackend::PackedArena)
        {
            CommitPacked(Owner);
            return;
        }
        if (DisplayResources.Active()) RetirePackedLayout();
        TArray<FTileVisibilityChange> Changes;
        if (Status.CommittedLayouts != 0 || LoadedColumns.IsEnabled())
        {
            ApplyLayoutParameters(PreparedDraw);
            LegacyTiles.ShowStaged(Changes);
        }
        const int32 RetiredNow = LegacyTiles.ReuseOrHideActive(Reused, Changes);
        ActiveDraw = MoveTemp(PreparedDraw);
        LegacyTiles.CommitStaged();
        RefreshActiveMaterials();
        ApplyVisibilityChanges(Visibility.ToSharedRef(), MoveTemp(Changes));
        HideFullyMaskedTiles();
        LegacyTiles.ClearStaged();
        FinishCommit(LegacyTiles.ActiveView().Num(), RetiredNow);
    }

    void AcknowledgeSavedColumns()
    {
        for (const auto& Pair : BuildingSavedColumns)
            if (PendingSavedColumns.FindRef(Pair.Key) == Pair.Value) PendingSavedColumns.Remove(Pair.Key);
        BuildingSavedColumns.Reset();
    }

    bool HasSavedTerrainInLayout() const
    {
        if (!Status.CommittedLayouts || !NextBuild.bPyramidCache) return false;
        const FIntPoint Center = Status.CenterChunk;
        const FIntRect Bounds(Center - FIntPoint(ActiveDraw.Radius), Center + FIntPoint(ActiveDraw.Radius));
        for (const auto& Pair : PendingSavedColumns)
            if (Bounds.Contains(Pair.Key)) return true;
        return false;
    }

    void UpdateRefreshedColumnMask()
    {
        Status.LastRefreshMaskedColumns = 0;
        for (const FIntPoint Chunk : LastRefreshedColumns)
            Status.LastRefreshMaskedColumns += LoadedColumns.View().Contains(Chunk);
    }

    void CommitRefresh(AVoxelClipmapActor& Owner)
    {
        Sun.Invalidate();
        check(DisplayResources.Active() && DisplayResources.Active() == DisplayResources.Prepared());
        TArray<FClipmapArenaAllocation> Retire;
        uint32 ChangedLods = 0;
        int32 Added = 0;
        const auto CountTile = [&](const FResidentPackedTile& Resident, int32 Sign)
        {
            LodStatus.GpuMemoryBytes += Sign * Resident.PayloadBytes;
            LodStatus.Packed.ResidentQuads += Sign * Resident.QuadCount;
            LodStatus.Packed.ResidentSubBricks += Sign * Resident.Bricks.Num();
        };
        for (const FTileKey& Key : RefreshTiles)
        {
            if (Reused.Contains(Key)) continue;
            LegacyTiles.ReplacePacked(Key, CountTile, Retire, ChangedLods, Added);
        }
        if (ChangedLods)
        {
            DestroyRingComponents(ChangedLods);
            const int32 RetiredCount = Retire.Num();
            DisplayResources.Active()->Retire(MoveTemp(Retire));
            RegisterRingComponents(Owner, ChangedLods);
            RefreshActiveMaterials();
            ++Status.CommittedRefreshes;
            BuildingSavedColumns.GenerateKeyArray(LastRefreshedColumns);
            UpdateRefreshedColumnMask();
            LodStatus.Packed.RingProxies = DisplayResources.NumRings();
            UE_LOG(LogVoxelClipmap, Display,
                TEXT("PackedArena local refresh %d: columns=%d candidates=%d uploads=%d reused=%d retired=%d bytes=%lld lod_mask=0x%x mca_decompressions=%d rt_blases=0"),
                Status.CommittedRefreshes, BuildingSavedColumns.Num(), RefreshTiles.Num(), Added, Reused.Num(), RetiredCount,
                RefreshUploadBytes, ChangedLods, LodStatus.LastRefreshSource.McaDecompressions);
        }
        else
        {
            UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap saved columns unchanged: columns=%d mca_decompressions=%d"),
                BuildingSavedColumns.Num(), LodStatus.LastRefreshSource.McaDecompressions);
        }
        LodStatus.LastRefreshTiles = Added;
        LodStatus.LastRefreshUploadBytes = RefreshUploadBytes;
        CommittedFlags |= PreparedRefreshFlags;
        AttemptFlags = ELodFallbackFlags::None;
        AcknowledgeSavedColumns();
        LegacyTiles.ClearPackedStaged();
        Reused.Reset();
        Waiting.Empty();
        RefreshTiles.Reset();
        Cursor = 0;
        bLayoutPending = false;
        bRefreshPending = false;
    }

    void CommitPacked(AVoxelClipmapActor& Owner)
    {
        ApplyLayoutParameters(PreparedDraw);
        DestroyRingComponents();
        TArray<FClipmapArenaAllocation> RetiredAllocations;
        LegacyTiles.ReuseOrRetirePacked(Reused, RetiredAllocations);
        int32 RetiredNow = RetiredAllocations.Num();
        if (DisplayResources.Active()) DisplayResources.Active()->Retire(MoveTemp(RetiredAllocations));
        TArray<FTileVisibilityChange> Hidden;
        LegacyTiles.HideActive(Hidden, RetiredNow);
        ApplyVisibilityChanges(Visibility.ToSharedRef(), MoveTemp(Hidden));
        LegacyTiles.ClearActive();
        HideFullyMaskedTiles();
        ActiveDraw = MoveTemp(PreparedDraw);
        DisplayResources.CommitPrepared();
        LegacyTiles.CommitPackedStaged();
        RegisterRingComponents(Owner);
        LodStatus.Packed.ResidentSubBricks = PreparedPackedBricks;
        LodStatus.Packed.ResidentQuads = PreparedPackedQuads;
        LodStatus.Packed.RingProxies = DisplayResources.NumRings();
        int32 HzbQueryCount = 0;
        for (const UClipmapRingComponent* Ring : DisplayResources.RingView()) HzbQueryCount += Ring->GetRingGeometry().HzbClusters.Num();
        UE_LOG(LogVoxelClipmap, Display,
            TEXT("PackedArena committed rings=%d sub_bricks=%d quads=%lld payload=%lld used=%lld reserved=%lld ")
            TEXT("staging_reserved=%u staging_peak=%lld fragmentation=%.4f hzb_query_boxes=%d rt_blases=0"),
            DisplayResources.NumRings(), PreparedPackedBricks, PreparedPackedQuads, PreparedGpuBytes, DisplayResources.Active()->GetUsedBytes(),
            DisplayResources.Active()->GetReservedBytes(), ClipmapStagingBytes, DisplayResources.Active()->GetPeakStagingBytes(),
            DisplayResources.Active()->GetFragmentation(), HzbQueryCount);
        FinishCommit(LegacyTiles.PackedActiveView().Num(), RetiredNow);
    }

    void FinishCommit(int32 Tiles, int32 RetiredNow)
    {
        Sun.Invalidate();
        Status.ReusedTiles = Reused.Num();
        Reused.Reset();
        Waiting.Empty();
        bLayoutPending = false;
        bRestoreCached = false;
        bGeometryDirty = false;
        Status.CenterChunk = RequestedCenter;
        SourceStats = PreparedSourceStats;
        if (!bPreparedSavedColumnsDeferred) AcknowledgeSavedColumns();
        LodStatus.bLayoutCacheHit = bPreparedLayoutCacheHit;
        LodStatus.CommittedBuild = PreparedBuild;
        LodStatus.CommittedOuterVoxel = 1 << ActiveDraw.OuterLod;
        LodStatus.GpuMemoryBytes = PreparedGpuBytes;
        CommittedFlags = PlanningFlags | AttemptFlags;
        ++Status.CommittedLayouts;
        UE_LOG(LogVoxelClipmap, Display, TEXT("Committed layout %d center=(%d,%d) visible=%d reused=%d retired=%d peak_uploads/frame=%d ")
            TEXT("radius=%d density=%d outer_voxel=%d requested_radius=%d backend=%d"),
            Status.CommittedLayouts, Status.CenterChunk.X, Status.CenterChunk.Y, Tiles, Status.ReusedTiles,
            RetiredNow, Status.PeakUploadsPerFrame, PreparedBuild.Radius, PreparedBuild.DensityPercent, 1 << ActiveDraw.OuterLod,
            DesiredBuild.Radius, int32(PreparedBuild.Backend));
        CSV_CUSTOM_STAT_GLOBAL(ClipmapLayoutCommit, 1, ECsvCustomStatOp::Accumulate);
    }

    int32 CountStreamSubmitted() const
    {
        return StreamReceipts.Count();
    }

    void RegisterStreamRings(AVoxelClipmapActor& Owner, FIntPoint Center)
    {
        check(DisplayResources.RingsEmpty());
        StreamProxyStart = GetClipmapRingProxyLifetimeCounts();
        TArray<UMaterialInterface*> Materials;
        for (UMaterialInstanceDynamic* Material : {ActiveDraw.Terrain.Get(), ActiveDraw.CoarseTerrain.Get(), ActiveDraw.Edge.Get(),
            ActiveDraw.CoarseEdge.Get(), ActiveDraw.Water.Get()})
            if (Material) Materials.AddUnique(Material);
        Materials.AddUnique(ActiveDraw.Parents.Terrain.Get());
        const FIntVector Origin(Center.X * ChunkEdge, 0, Center.Y * ChunkEdge);
        constexpr double Extent = double(MAX_int32) * BlockCentimeters;
        for (int32 Lod = 0; Lod < LevelCount; ++Lod)
        {
            FClipmapRingGeometry Empty;
            Empty.bStreamingGroup = true;
            // Each proxy persists across movement. The view culls live world-space groups, tiles and bricks.
            Empty.WorldBounds = FBox(FVector(-Extent, -Extent, -2048 * BlockCentimeters),
                FVector(Extent, Extent, 2048 * BlockCentimeters));
            DisplayResources.RegisterRing(Owner, Origin, MoveTemp(Empty), Materials, {}, ActiveDraw.Parents.bShadows && Lod == 0);
        }
    }

    FClipmapRingRoute StreamRoute(const FTileKey& Key, const UClipmapRingComponent& Ring) const
    {
        const FClipmapRingRoute Route{ Ring.FindMaterial(TerrainFor(Key, ActiveDraw)),
            Ring.FindMaterial(WaterFor(ActiveDraw)), IsFullyMasked(Key) };
        check(Route.Terrain != INDEX_NONE && Route.Water != INDEX_NONE);
        return Route;
    }

    float StreamTerrainEdge() const
    {
        const float Distance = float(ActiveDraw.Radius) * EdgeFadeStart;
        return ActiveDraw.SaveDistance ? FMath::Min(Distance, float(ActiveDraw.SaveEdgeStart / ChunkCm)) : Distance;
    }

    void RefreshStreamRoutes(TOptional<FIntPoint> PriorCenter = {}, float PriorTerrainEdge = 0)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_UpdateStreamMaskRoutes);
        const FIntPoint Center = ActiveDraw.Center;
        const float TerrainEdge = StreamTerrainEdge();
        const auto MinimumDistance = [](const FIntRect& Bounds, FIntPoint At)
        {
            return FMath::Max3(0, FMath::Max(Bounds.Min.X - At.X, At.X - Bounds.Max.X),
                FMath::Max(Bounds.Min.Y - At.Y, At.Y - Bounds.Max.Y));
        };
        const auto MaximumDistance = [](const FIntRect& Bounds, FIntPoint At)
        {
            return FMath::Max(ChunkDistance(Bounds.Min, At), ChunkDistance(Bounds.Max, At));
        };
        const auto MaskTouches = [&](const FIntRect& Bounds)
        {
            return NearMask.Touches(Bounds);
        };
        const auto UpdateBucket = [&](FIntPoint At, FStreamRenderBucket& Bucket)
        {
            const FIntRect Cell(At * StreamBucketSpanChunks, (At + FIntPoint(1)) * StreamBucketSpanChunks);
            const bool bRouteTerrain = PriorCenter
                && !(MaximumDistance(Cell, Center) <= TerrainEdge && MaximumDistance(Cell, *PriorCenter) <= PriorTerrainEdge)
                && !(MinimumDistance(Cell, Center) > TerrainEdge && MinimumDistance(Cell, *PriorCenter) > PriorTerrainEdge);
            if (!bRouteTerrain && !MaskTouches(Cell)) return;
            for (int32 Lod = 0; Lod < DisplayResources.NumRings(); ++Lod)
            {
                UClipmapRingComponent& Ring = *DisplayResources.RingAt(Lod);
                auto& Routes = Bucket.Routes[Lod];
                bool bChanged = false;
                for (int32 Index = 0; Index < Routes.Num(); ++Index)
                {
                    const FTileKey& Key = Bucket.Keys[Lod][Index];
                    const bool bMaskChanged = MaskTouches(TileChunkBounds(Key));
                    if (!bMaskChanged && !bRouteTerrain) continue;
                    FClipmapRingRoute& Old = Routes[Index];
                    FClipmapRingRoute Next = Old;
                    if (bMaskChanged || bRouteTerrain)
                        Next.Terrain = Ring.FindMaterial(TerrainFor(Key, ActiveDraw));
                    if (bMaskChanged)
                        Next.bFullyMasked = IsFullyMasked(Key);
                    FullyMaskedPackedTiles += int32(Next.bFullyMasked) - int32(Old.bFullyMasked);
                    bChanged |= Next != Old;
                    Old = Next;
                }
                if (bChanged) Ring.SetStreamRoutes(At, TArray<FClipmapRingRoute>(Routes));
            }
        };
        if (PriorCenter)
        {
            RenderBuckets.UpdateAll(UpdateBucket);
        }
        else
        {
            TSet<FIntPoint> Dirty;
            for (const FIntRect Bounds : {NearMask.Affected(), NearMask.PreviousBounds(), NearMask.CurrentBounds()})
            {
                if (Bounds.Area() <= 0) continue;
                const FIntPoint From = RenderBucketOfChunk(Bounds.Min);
                const FIntPoint To = RenderBucketOfChunk(Bounds.Max - FIntPoint(1));
                for (int32 Z = From.Y; Z <= To.Y; ++Z)
                    for (int32 X = From.X; X <= To.X; ++X) Dirty.Add(FIntPoint(X, Z));
            }
            for (const FIntPoint At : Dirty)
                RenderBuckets.UpdateAt(At, UpdateBucket);
        }
        NearMask.ClearRouteFootprint();
    }

    void AdjustStreamResident(const FResidentPackedTile& Tile, int32 Sign)
    {
        if (Tile.HeightMask) StreamMaskTiles += Sign;
        LodStatus.GpuMemoryBytes += Sign * Tile.PayloadBytes;
        LodStatus.Packed.ResidentQuads += Sign * Tile.QuadCount;
        LodStatus.Packed.ResidentSubBricks += Sign * Tile.Bricks.Num();
    }

    void DropStreamResident(FStreamDrawGroup& Group, const FClipmapPageKey& Key)
    {
        Residency.Drop(Group, Key,
            [this](const FResidentPackedTile& Tile, int32 Sign) { AdjustStreamResident(Tile, Sign); },
            [this](TArray<FClipmapArenaAllocation>&& Unused) { DisplayResources.Active()->Retire(MoveTemp(Unused)); });
    }

    void RetireObsoleteStreamGroups(double Deadline)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_RetireObsoleteGroupsGT);
        Groups.Retire(Deadline, []() { return FPlatformTime::Seconds(); },
            [this]() { return Incremental->GetPlanRevision(); },
            [this](FStreamDrawGroup& Group, const FClipmapPageKey& Key) { DropStreamResident(Group, Key); },
            [this](const FClipmapPageKey& Key) { Incremental->MarkEvicted(Key); },
            [this](FIntPoint At, TArray<FClipmapArenaAllocation>&& Retired)
            {
                RenderBuckets.AddRetired(At, MoveTemp(Retired));
            });
    }

    void ApplyStreamGroupPlans(double Deadline)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_AdoptGroupPlansGT);
        const uint64 Revision = Incremental->GetPlanRevision();
        Groups.Adopt(Revision, Deadline, []() { return FPlatformTime::Seconds(); },
            [this](FIntPoint At, FStreamDrawGroup& Group)
            {
                // A reversal can re-enter a previously removed page that is
                // still drawn. Keep that drawable until its fresh ticket lands.
                Group.bReplacing = (Group.bReplacing || bRetainingTransfer) && !Group.Displayed.IsEmpty();
                // A newer plan can reverse a handoff. Only undo an outgoing
                // transition if we no longer want its parent.
                bool bStillCoarsening = false;
                for (auto& Draw : Group.DisplayedGeometry.Tiles)
                {
                    Group.bReplacing |= !Incremental->IsPlanned(Draw.Key);
                    if (Draw.Morph.To == 0) continue;
                    if (Incremental->IsPlanned(ClipmapParentTile(Draw.Key))) bStillCoarsening = true;
                    else
                    {
                        Draw.Morph.Begin(GFrameCounter, false);
                        MorphFinishFrame = FMath::Max(MorphFinishFrame, GFrameCounter + FClipmapHeightMorph::Frames);
                        RenderBuckets.MarkDirty(At);
                    }
                }
                if (!bStillCoarsening) Group.MorphEnd = 0;
            });
    }

    bool AdvanceStreamGroupPublication(FStreamGroupPublication& Work, FStreamDrawGroup& Group, double Deadline)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_PublishStreamGroupGT);
        using EStage = FStreamGroupPublication::EStage;
        while (FPlatformTime::Seconds() < Deadline)
        {
            if (Work.Stage == EStage::TestFine)
            {
                if (Group.Coarse.IsEmpty())
                {
                    // Initial load remains progressive. During a change of scale keep
                    // exactly one drawable set until its replacement is fully uploaded.
                    if (Group.bReplacing)
                    {
                        if (!Incremental->CanPublishReplacement(Work.At))
                        {
                            Groups.Wait(Work.At);
                            return true;
                        }
                        if (!Group.MorphEnd)
                        {
                            const auto* Bucket = RenderBuckets.Find(Work.At);
                            for (auto& Draw : Group.DisplayedGeometry.Tiles)
                            {
                                const FTileKey Parent = ClipmapParentTile(Draw.Key);
                                if (!Draw.HeightMask || !Bucket || !Bucket->Sent || !Bucket->Sent->Contains(Draw.Key)
                                    || Bucket->Sent->Plan->PositionGeneration != Group.TargetPlan->PositionGeneration
                                    || !Incremental->IsPlanned(Parent)
                                    || !Residency.Contains({Parent, false})) continue;
                                Draw.Morph.Begin(GFrameCounter, true);
                                Group.MorphEnd = GFrameCounter + FClipmapHeightMorph::Frames;
                                ++CoarseningTiles;
                                MovingCorners += Draw.HeightMask->MovingCorners;
                            }
                            if (Group.MorphEnd) RenderBuckets.MarkDirty(Work.At);
                        }
                        if (Group.MorphEnd > GFrameCounter)
                        {
                            Groups.Wait(Work.At);
                            return true;
                        }
                        Groups.StopWaiting(Work.At);
                    }
                    Work.bFine = true;
                    Work.Candidates = Group.Allocated.Array();
                    Work.Cursor = 0;
                    Work.Stage = EStage::Collect;
                }
                else
                {
                    if (Group.Final.IsValidIndex(Work.Cursor) && Incremental->IsResident(Group.Final[Work.Cursor]))
                    {
                        ++Work.Cursor;
                        continue;
                    }
                    Work.bFine = !Group.Final.IsEmpty() && Work.Cursor == Group.Final.Num();
                    if (!Work.bFine && Group.bShowingFine) return true;
                    Work.Cursor = 0;
                    Work.Stage = EStage::Collect;
                }
            }
            if (Work.Stage == EStage::Collect)
            {
                const auto& Pages = (Work.bFine && Group.Coarse.IsEmpty())
                    ? Work.Candidates : (Work.bFine ? Group.Final : Group.Coarse);
                if (Pages.IsValidIndex(Work.Cursor))
                {
                    const FClipmapPageKey& Page = Pages[Work.Cursor++];
                    if (Work.bFine && Page.bCoarse) continue;
                    if (Group.Coarse.IsEmpty() && Group.bNeedsPrune && !Incremental->IsPlanned(Page.Tile)) continue;
                    if (!Incremental->IsResident(Page)) continue;
                    if (const FResidentPackedTile* Tile = Residency.Find(Page))
                    {
                        if (!Work.Source)
                            Work.Source = MakeShared<FClipmapStreamPublication, ESPMode::ThreadSafe>(Group.TargetPlan, Work.At);
                        Work.Source->Add(Page.Tile);
                        auto& Geometry = Work.Geometry;
                        Work.Displayed.Add(Page);
                        auto& Draw = Geometry.Tiles.Add_GetRef(
                            {Page.Tile, Tile->Bounds, Tile->Allocation, Geometry.Bricks.Num(), Tile->Bricks.Num()});
                        Draw.HeightMask = Tile->HeightMask;
                        Geometry.Bricks.Append(Tile->Bricks);
                        Geometry.WorldBounds += Tile->Bounds;
                    }
                    continue;
                }
                if (Group.bNeedsPrune)
                {
                    // The progressive candidate array is already the whole
                    // allocation set. Any mutation invalidates ContentRevision.
                    if (Work.bFine && Group.Coarse.IsEmpty()) Work.Prune = MoveTemp(Work.Candidates);
                    else Work.Prune = Group.Allocated.Array();
                }
                Work.Cursor = 0;
                Work.Stage = EStage::Prune;
            }
            if (Work.Prune.IsValidIndex(Work.Cursor))
            {
                const FClipmapPageKey& Key = Work.Prune[Work.Cursor++];
                if (Key.bCoarse ? !Group.Coarse.Contains(Key) : !Incremental->IsPlanned(Key.Tile)) DropStreamResident(Group, Key);
                continue;
            }
            Group.bNeedsPrune = false;
            const bool bFreshPosition = Work.Source && Group.DisplayedPlan
                && Work.Source->Plan->PositionGeneration != Group.DisplayedPlan->Plan->PositionGeneration;
            const bool bGeometryChanged = bFreshPosition || Group.Retired.Num() || Work.Displayed.Num() != Group.Displayed.Num()
                || !Work.Displayed.Includes(Group.Displayed) || Work.bFine != Group.bShowingFine;
            if (bGeometryChanged)
            {
                // Keep incoming motion continuous if a save or another page update
                // republishes this group within the short transition window.
                TMap<FTileKey, FClipmapHeightMorph> ActiveMorphs;
                if (MorphFinishFrame > GFrameCounter)
                    for (const auto& Draw : Group.DisplayedGeometry.Tiles)
                        if (Draw.Morph.Start + FClipmapHeightMorph::Frames > GFrameCounter && Draw.Morph.To == 0)
                            ActiveMorphs.Add(Draw.Key, Draw.Morph);
                auto& Bucket = RenderBuckets.FindOrAdd(Work.At);
                const bool bSwitching = Bucket.SwitchesLayout(Work.Source);
                for (auto& Draw : Work.Geometry.Tiles)
                {
                    if (!Draw.HeightMask) continue;
                    if (bSwitching && Bucket.Sent->DirectChange(Draw.Key) > 0)
                    {
                        Draw.Morph.Begin(GFrameCounter, false, true);
                        MorphFinishFrame = GFrameCounter + FClipmapHeightMorph::Frames;
                        ++RefiningTiles;
                        MovingCorners += Draw.HeightMask->MovingCorners;
                    }
                    else if (!bFreshPosition)
                    {
                        if (const auto* Existing = ActiveMorphs.Find(Draw.Key)) Draw.Morph = *Existing;
                    }
                }
                Group.DisplayedGeometry = MoveTemp(Work.Geometry);
                Group.DisplayedPlan = MoveTemp(Work.Source);
                Bucket.Retired.Append(MoveTemp(Group.Retired));
                RenderBuckets.MarkDirty(Work.At);
            }
            Group.Displayed = MoveTemp(Work.Displayed);
            Group.MorphEnd = 0;
            Group.bReplacing = false;
            Group.bShowingFine = Work.bFine;
            Group.MarkPublished();
            return true;
        }
        return false;
    }

    bool RefreshStreamRenderBuckets(double Deadline, const TOptional<FIntPoint>& Ready)
    {
        if (!RenderBuckets.HasDirty()) return false;
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_PublishLocalRenderBuckets);
        bool bChanged = false;
        TArray<TPair<uint64, int32>, TInlineAllocator<4>> Handoffs;
        const auto Publish = [&](FIntPoint At, FStreamRenderBucket& Bucket) -> bool
        {
            FClipmapStreamDrawPart Parts[LevelCount];
            const FStreamDrawGroup* Group = Groups.Find(At);
            const FClipmapStreamPublication::FPtr Next = Group ? Group->DisplayedPlan : nullptr;
            if (!FStreamRenderBucket::CanSend(Next, Incremental->GetFinalPlan().PositionGeneration))
            {
                // A teleport invalidated this unsent geometry. Keep the
                // last bindings and their retirements until a fresh copy
                // (or the empty retirement) dirties this bucket again.
                return false;
            }
            const bool bSwitching = Bucket.SwitchesLayout(Next);
            const int32 CoarseTiles = Group && !Group->bShowingFine ? Group->DisplayedGeometry.Tiles.Num() : 0;
            StreamDisplayedCoarseTiles += CoarseTiles - Bucket.CoarseTiles;
            Bucket.CoarseTiles = CoarseTiles;
            if (Group)
            {
                const FClipmapRingGeometry& Part = Group->DisplayedGeometry;
                for (const FClipmapRingTile& Tile : Part.Tiles)
                {
                    const int32 Lod = Tile.Key.Lod;
                    FClipmapRingGeometry& Geometry = Parts[Lod].Geometry;
                    FClipmapRingTile& Draw = Geometry.Tiles.Add_GetRef(Tile);
                    Draw.FirstBrick = Geometry.Bricks.Num();
                    Geometry.Bricks.Append(Part.Bricks.GetData() + Tile.FirstBrick, Tile.NumBricks);
                    Geometry.WorldBounds += Tile.WorldBounds;
                    Parts[Lod].Routes.Add(StreamRoute(Tile.Key, *DisplayResources.RingAt(Lod)));
                }
            }

#if !UE_BUILD_SHIPPING
            int32 Refined = 0, Coarsened = 0;
            if (bSwitching)
                Bucket.TagHandoff(Parts, SlotPublication.GetSequence() + 1, GFrameCounter, Refined, Coarsened);
#endif
            bool bAnyVisible = false;
            for (int32 Lod = 0; Lod < LevelCount; ++Lod)
            {
                FClipmapStreamDrawPart& Part = Parts[Lod];
                auto& Keys = Bucket.Keys[Lod];
                auto& Routes = Bucket.Routes[Lod];
                if (Keys.IsEmpty() && Part.Geometry.Tiles.IsEmpty()) continue;
                StreamVisibleTiles += Part.Geometry.Tiles.Num() - Keys.Num();
                for (const auto& Route : Routes) FullyMaskedPackedTiles -= Route.bFullyMasked;
                for (const auto& Route : Part.Routes) FullyMaskedPackedTiles += Route.bFullyMasked;
                Keys.Reset(Part.Geometry.Tiles.Num());
                for (const auto& Tile : Part.Geometry.Tiles) Keys.Add(Tile.Key);
                bAnyVisible |= !Keys.IsEmpty();
                Routes = Part.Routes;
                DisplayResources.RingAt(Lod)->SetStreamPart(At, MoveTemp(Part));
            }
            // Each update is queued before the retirement fence. A previously recorded draw
            // can use the old range until that fence signals.
            DisplayResources.Active()->Retire(MoveTemp(Bucket.Retired), FClipmapArena::ERetirementSource::Published);
            check(bAnyVisible == Next.IsValid());
            if (bSwitching)
            {
                const uint64 SentPlan = Next->Plan->Revision;
#if !UE_BUILD_SHIPPING
                UE_LOG(LogVoxelClipmap, Display,
                    TEXT("Clipmap handoff coverage plan=%llu sequence=%llu frame=%llu region=(%d,%d) refined=%d coarsened=%d"),
                    SentPlan, SlotPublication.GetSequence() + 1, GFrameCounter, At.X, At.Y, Refined, Coarsened);
#endif
                if (auto* Found = Handoffs.FindByPredicate([SentPlan](const auto& Pair) { return Pair.Key == SentPlan; }))
                    ++Found->Value;
                else Handoffs.Emplace(SentPlan, 1);
            }
            if (Bucket.Sent != Next)
            {
                Incremental->NoteGroupPublished(At, Next);
                Bucket.Sent = Next;
            }
            bChanged = true;
            return !bAnyVisible;
        };
        RenderBuckets.Publish(Deadline, Ready, []() { return FPlatformTime::Seconds(); }, Publish);
        for (const auto& Handoff : Handoffs)
        {
            // Match this queued command to StreamSlotApplied / StreamSlotRenderFrame
            // in the trace. View submission and visibility are measured separately.
            UE_LOG(LogVoxelClipmap, Display,
                TEXT("Clipmap handoff queued plan=%llu sequence=%llu regions=%d waiting=%d frame=%llu"),
                Handoff.Key, SlotPublication.GetSequence() + 1, Handoff.Value, Groups.WaitingCount(), GFrameCounter);
        }
        return bChanged;
    }

    void ApplyStreamPage(FStreamGpuPage&& Result)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_ApplyUploadReceiptGT);
        if (!Result.Page.Ticket.IsCurrent())
        {
            if (Result.Tile)
            {
                TArray<FClipmapArenaAllocation> Retire;
                Retire.Add(Result.Tile->Allocation);
                DisplayResources.Active()->Retire(MoveTemp(Retire));
            }
            return;
        }
        const FClipmapPageKey& Key = Result.Page.Key;
        const FIntPoint At = Incremental->GetGroup(Key.Tile);
        FStreamDrawGroup& Group = Groups.FindOrAdd(At);
        const bool bChanged = Result.Page.bSameContent
            ? Group.Allocated.Contains(Key) && !Group.Displayed.Contains(Key)
            : Result.Tile.IsSet() || Group.Allocated.Contains(Key);
        if (!Result.Page.bSameContent)
        {
            DropStreamResident(Group, Key);
            if (Result.Tile)
            {
                AdjustStreamResident(*Result.Tile, 1);
                Residency.Insert(Group, Key, MoveTemp(*Result.Tile));
            }
        }
        Incremental->MarkResident(Result.Page, Residency.Contains(Key));
        // Empty / unchanged receipts release their replacement votes too,
        // without restarting a time-sliced geometry copy for every sky page.
        if (bChanged) Groups.MarkChanged(At, Group);
    }

    void CollectStreamUploads(double Deadline)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_HarvestArenaFencesGT);
        StreamReceipts.Harvest(Deadline,
            [this](int32 Slot) { return DisplayResources.Active()->IsStagingSlotComplete(Slot); },
            []() { return FPlatformTime::Seconds(); },
            [this](FStreamGpuPage&& Result) { ApplyStreamPage(MoveTemp(Result)); });
    }

    FStreamGroupPublication& ResumeStreamPublication(FIntPoint At, const FStreamDrawGroup& Group)
    {
        return PublicationWork.Resume(At, Group);
    }

    void PublishStreamUpdates(double Now)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_CommitVisibleStreamGroupsGT);
        if (!Incremental->HasCurrentPosition()) return;
        const double Start = FPlatformTime::Seconds();
        const double PrepareUntil = Start + 0.0008;
        const auto Ready = Incremental->ReadyRefinement();
        const int64 PreviousMoving = MovingCorners;
        Groups.ReleaseWaiting([]() { return GFrameCounter; },
            [this]() { return Incremental->GetPlanRevision(); },
            [this](FIntPoint At) { return Incremental->CanPublishReplacement(At); });
        while (Groups.HasDirty() && FPlatformTime::Seconds() < PrepareUntil)
        {
            const FIntPoint At = PublicationWork.Next(Groups.DirtyView(), Ready);
            FStreamDrawGroup* Group = Groups.Find(At);
            if (Group && Group->PlanRevision == Incremental->GetPlanRevision())
            {
                if (!AdvanceStreamGroupPublication(ResumeStreamPublication(At, *Group), *Group, PrepareUntil)) break;
            }
            PublicationWork.Reset();
            Groups.FinishPublication(At);
        }
        if (PreviousMoving != MovingCorners)
            UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap height morph refined_tiles=%lld coarsened_tiles=%lld moving_corners=%lld frames=%llu"),
                RefiningTiles, CoarseningTiles, MovingCorners, FClipmapHeightMorph::Frames);
        if (Groups.HasWaiting() && LoggedWaitingPlan != Incremental->GetPlanRevision())
        {
            LoggedWaitingPlan = Incremental->GetPlanRevision();
            const auto& Progress = Incremental->GetStats();
            UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap replacement plan=%llu waiting_regions=%d mask_tiles=%d ready=%d/%d"),
                LoggedWaitingPlan, Groups.WaitingCount(), StreamMaskTiles, Progress.ReadyFinalPages, Progress.FinalPages);
        }
        if (bRetainingTransfer && !Groups.HasPendingPlans() && Incremental->AreCoarsePagesReady()
            && !Groups.HasDirty() && AreStreamSlotsPublished()
            && !Incremental->HasSourceFailure())
            bRetainingTransfer = false;
        if (!bRetainingTransfer && !Groups.HasPendingPlans() && !Incremental->IsPlanning())
            RetireObsoleteStreamGroups(Start + 0.0010);
        const bool bUpdatedSlots = RefreshStreamRenderBuckets(Start + 0.0016, Ready);
        if (bUpdatedSlots) Sun.Invalidate();
        const uint64 Revision = Incremental->GetPlanRevision();
        if (bUpdatedSlots || (SlotPublication.NeedsIssue(Revision) && !Groups.HasPendingPlans() && !Groups.HasDirty()
            && !RenderBuckets.HasDirty()))
        {
            SlotPublication.Issue(Revision);
        }
#if !UE_BUILD_SHIPPING
        if (Ready)
        {
            const auto* Bucket = RenderBuckets.Find(*Ready);
            const bool bSent = Bucket && Bucket->Sent && Bucket->Sent->Plan->Revision == Revision;
            const auto* Pending = PublicationWork.GetPending();
            const bool bCopying = Pending && Pending->At == *Ready;
            UE_LOG(LogVoxelClipmap, Display,
                TEXT("Clipmap ready group plan=%llu region=(%d,%d) frame=%llu sent=%d waiting=%d dirty=%d stage=%d cursor=%d other_copy=%d dirty_bucket=%d"),
                Revision, Ready->X, Ready->Y, GFrameCounter, int32(bSent), int32(Groups.IsWaiting(*Ready)),
                int32(Groups.IsDirty(*Ready)), bCopying ? int32(Pending->Stage) : INDEX_NONE,
                bCopying ? Pending->Cursor : 0, int32(PublicationWork.HasPending() && !bCopying),
                int32(RenderBuckets.IsDirty(*Ready)));
        }
#endif
        LodStatus.Packed.RingProxies = DisplayResources.NumRings();
        if (LodStatus.FirstCommitAt == 0.0)
        {
            for (const UClipmapRingComponent* Ring : DisplayResources.RingView())
            {
                const auto View = Ring->GetViewStats();
                if (!View.Frame || !View.Bricks) continue;
                LodStatus.FirstCommitAt = Now;
                UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap first submitted game-view draw: center=(%d,%d) bricks=%u rt_blases=0"),
                    ActiveDraw.Center.X, ActiveDraw.Center.Y, View.Bricks);
                break;
            }
        }
    }

    bool AreStreamSlotsPublished() const
    {
        return !Groups.HasWaiting() && GFrameCounter >= MorphFinishFrame
            && SlotPublication.GetSequence() && SlotPublication.IsApplied(Incremental->GetPlanRevision())
            && !RenderBuckets.HasDirty();
    }

    bool EvictStreamPage(const FClipmapStreamView& View)
    {
        FClipmapPageKey Best;
        FIntPoint BestGroup = FIntPoint::ZeroValue;
        double BestDistance = -1.0;
        for (const auto& Pair : Residency.View())
        {
            const FTileKey& Key = Pair.Key.Tile;
            // A rapid reversal can leave a superseded, never-published child in
            // an otherwise visible group. Prefer it to evicting a needed page.
            const FIntPoint At = Incremental->GetGroup(Key);
            const FStreamDrawGroup* Group = Groups.Find(At);
            if (!Group || Group->Displayed.Contains(Pair.Key)) continue;
            if (Group->bReplacing)
            {
                if (Incremental->IsPlanned(Key)) continue;
                Best = Pair.Key;
                BestGroup = At;
                BestDistance = 0.0;
                break;
            }
            const double Span = TileEdge * Key.GetVoxelSize();
            const FVector Relative(Key.Coordinate.X * Span + Span / 2.0 - View.Position.X, 0.0,
                Key.Coordinate.Z * Span + Span / 2.0 - View.Position.Z);
            const double Distance = Relative.SizeSquared();
            if (Distance <= BestDistance || IsClipmapPageInView(Key, View)) continue;
            if (Pair.Key.bCoarse && !Group->bShowingFine) continue;
            Best = Pair.Key;
            BestGroup = At;
            BestDistance = Distance;
        }
        if (BestDistance < 0.0) return false;
        FStreamDrawGroup& Group = Groups.FindChecked(BestGroup);
        FResidentPackedTile Tile = Residency.Evict(Best,
            [this](const FResidentPackedTile& Removed, int32 Sign) { AdjustStreamResident(Removed, Sign); });
        Groups.EvictUnpublished(BestGroup, Group, Best);
        TArray<FClipmapArenaAllocation> Retire;
        Retire.Add(Tile.Allocation);
        DisplayResources.Active()->Retire(MoveTemp(Retire));
        Incremental->MarkEvicted(Best);
        ++LodStatus.ArenaEvictionCount;
        return true;
    }

    ELodFallbackFlags UploadStreamPages(AVoxelClipmapActor& Owner, double Deadline, bool bBurst)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_QueueArenaUploadsGT);
        auto Ready = Incremental->DrainReady();
        const bool bStrict = NextBuild.Policy == ELodExecutionPolicy::StrictCaptureMode;
        const int32 PresetKiB = (CVarClipmapUploadKiB->GetFlags() & ECVF_SetByMask) != ECVF_SetByConstructor
            ? CVarClipmapUploadKiB.GetValueOnGameThread() : UploadKiBPerFrame;
        const uint32 MaxBytes = bStrict || bBurst ? ClipmapStagingSlotBytes : uint32(FMath::Clamp(PresetKiB, 1, 2048)) * 1024;
        const int32 MaxTiles = bStrict || bBurst ? 128 : FMath::Clamp(Owner.MaxTilesPerFrame, 1, UploadLimit);
        ELodFallbackFlags Pressure = ELodFallbackFlags::None;
        int32 SubmittedTiles = 0, SubmittedFinalTiles = 0;
        int64 StartedBytes = 0;
        uint32 PendingReceipts = StreamReceipts.PendingMask();
        for (int32 Batch = 0; Batch < (bStrict || bBurst ? ClipmapStagingSlots : 1); ++Batch)
        {
            const int32 Slot = DisplayResources.Active()->FindAvailableStagingSlot(PendingReceipts);
            TArray<FClipmapArenaUpload> Uploads;
            uint32 BatchBytes = 0;
            while (Ready.HasNext() && FPlatformTime::Seconds() < Deadline)
            {
                if (Ready.DiscardStale()) continue;
                const FClipmapStreamReady& Page = Ready.Peek();
                if (Page.bSameContent || !Page.Mesh.Packed)
                {
                    FStreamGpuPage Receipt;
                    Ready.Take(Receipt.Page);
                    ApplyStreamPage(MoveTemp(Receipt));
                    continue;
                }
                const auto& Packed = *Page.Mesh.Packed;
                const uint32 Bytes = uint32(Packed.GetGpuBytes());
                if (Slot == INDEX_NONE || SubmittedFinalTiles >= MaxTiles || (Page.Key.bCoarse && SubmittedTiles >= 128)) break;
                if (BatchBytes + Bytes > MaxBytes && (BatchBytes || Bytes > ClipmapStagingSlotBytes)) break;
                int32 Replacement = 0;
                if (!Page.Key.bCoarse)
                {
                    const FResidentPackedTile* Existing = Residency.Find(Page.Key);
                    Replacement = Packed.Bricks.Num() - (Existing ? Existing->Bricks.Num() : 0);
                    if (NextBuild.bLimitLayoutMemory
                        && Residency.GetFinalBricks() + StreamReceipts.PendingBricks() + Replacement > NextBuild.CandidateTileLimit)
                    {
                        Pressure |= ELodFallbackFlags::TileCapExceeded;
                        break;
                    }
                }
                FClipmapArenaAllocation Allocation;
                if (!DisplayResources.Active()->Allocate(Packed, Allocation))
                {
                    Pressure |= ELodFallbackFlags::MemoryBudgetExceeded;
                    break;
                }
                // Only take ownership after every original admission check
                // and successful allocation. Breaks leave this page queued.
                FStreamGpuPage& Submitted = StreamReceipts.BeginReceipt(Slot, Replacement);
                Ready.Take(Submitted.Page);
                FClipmapStreamReady& Accepted = Submitted.Page;
                Submitted.Tile = MakePackedResident(Accepted.Mesh, Allocation);
                Submitted.Tile->StreamContent = Accepted.ContentStamp;
                Submitted.Tile->HeightMask = MoveTemp(Accepted.HeightMask);
                Submitted.Tile->SunTile = MoveTemp(Accepted.SunTile);
                if (Submitted.Tile->HeightMask)
                {
                    const double Lift = Accepted.Key.Tile.GetVoxelSize() * BlockCentimeters * FClipmapHeightMorph::MaxLift;
                    Submitted.Tile->Bounds.Max.Z += Lift;
                    Submitted.Tile->Bricks[0].WorldBounds.Max.Z += Lift;
                }
                Uploads.Emplace(Allocation, MoveTemp(*Accepted.Mesh.Packed));
                Accepted.Mesh.Packed.Reset();
                BatchBytes += Bytes;
                SubmittedFinalTiles += !Submitted.Page.Key.bCoarse;
                ++SubmittedTiles;
            }
            if (Uploads.IsEmpty()) break;
            StartedBytes += BatchBytes;
            PendingReceipts |= 1u << Slot;
            DisplayResources.Active()->QueueUploads(Slot, MoveTemp(Uploads), BatchBytes);
        }
        Ready.Finish();
        if (SubmittedTiles)
        {
            LodStatus.StreamUploadedTiles += SubmittedTiles;
            LodStatus.StreamUploadedBytes += StartedBytes;
            NoteUploads(SubmittedTiles, StartedBytes);
        }
        return Pressure;
    }

    void AdoptStreamCoverage(FClipmapStreamCoverage&& Coverage)
    {
        bStreamCoverageReady = true;
        StreamAvailableColumns = MoveTemp(Coverage.AvailableColumns);
        const float PriorTerrainEdge = StreamTerrainEdge();
        ActiveDraw.SaveDistance.Reset();
        ActiveDraw.SaveEdgeStart = -1.0f;
        if (!Coverage.Distance.IsEmpty())
        {
            const int32 Size = ActiveDraw.Radius * 2;
            check(Coverage.Distance.Num() == Size * Size);
            ActiveDraw.SaveDistance.Reset(UTexture2D::CreateTransient(Size, Size, PF_G8));
            if (ActiveDraw.SaveDistance)
            {
                auto& Texture = *ActiveDraw.SaveDistance;
                Texture.SRGB = false;
                Texture.NeverStream = true;
                Texture.Filter = TF_Bilinear;
                Texture.AddressX = Texture.AddressY = TA_Clamp;
                FTexture2DMipMap& Mip = Texture.GetPlatformData()->Mips[0];
                FMemory::Memcpy(Mip.BulkData.Lock(LOCK_READ_WRITE), Coverage.Distance.GetData(), Coverage.Distance.Num());
                Mip.BulkData.Unlock();
                Texture.UpdateResource();
                ActiveDraw.SaveEdgeStart = float(Coverage.InnerChunks * ChunkCm);
            }
        }
        ApplyLayoutParameters(ActiveDraw);
        if (StreamTerrainEdge() != PriorTerrainEdge) RefreshStreamRoutes(ActiveDraw.Center, PriorTerrainEdge);
    }

    bool StartIncremental(AVoxelClipmapActor& Owner, FIntPoint CameraChunk, const FVector& Camera)
    {
        auto Reader = Source->CreatePyramidStreamReader();
        IPyramidVoxelSource* Pyramid = Reader ? Reader->GetPyramidSource() : nullptr;
        if (!Pyramid) return false;
        const int32 Height = Pyramid->GetHeight(), MinY = Pyramid->GetMinY();
        if (Height <= 0 || Height > 1024 || Height % ChunkEdge || MinY % ChunkEdge
            || MinY < -2048 || int64(MinY) + Height > 2048) return false;
        FClipmapMaterials Materials(Owner);
        if (!Materials.IsUsable())
        {
            AttemptFlags |= ELodFallbackFlags::PlatformUnsupported;
            return false;
        }
        auto Mask = LoadedColumns.TakeSnapshot();
        const FBuildSettings Build = NextBuild;
        const int32 OldCommitCount = Status.CommittedLayouts;
        const auto Flags = PlanningFlags;
        const double FirstAt = LodStatus.FirstCommitAt;
        TArray<FIntPoint> Saves;
        PendingSavedColumns.GenerateKeyArray(Saves);
        Reset();
        NextBuild = Build;
        PlanningFlags = Flags;
        Status.CommittedLayouts = OldCommitCount;
        LodStatus.FirstCommitAt = FirstAt;
        LoadedColumns.RestoreSnapshot(MoveTemp(Mask));
        Visibility = FSceneViewExtensions::NewExtension<FClipmapVisibility>(Owner.GetWorld());
        Incremental = MakeUnique<FClipmapStreamScheduler>(Reader.ToSharedRef(), SourceEpoch, NextBuild);
        Incremental->QueueSavedColumns(Saves);
        Incremental->SetCenter(CameraChunk, FMath::Clamp(double(CVarStreamHysteresis.GetValueOnGameThread()), 0.5, 1.5), false);
        RequestedCenter = Incremental->GetDrawCenter();
        const auto& Plan = Incremental->GetFinalPlan();
        FBuildResult Empty;
        Empty.Settings = NextBuild;
        Empty.DimensionMinY = Plan.MinY;
        Empty.DimensionHeight = Plan.Height;
        Empty.OuterLod = Plan.OuterLod;
        RequestedMaterials = MoveTemp(Materials);
        if (!Prepare(MoveTemp(Empty), Camera, Owner))
        {
            Incremental.Reset();
            PlanningFlags |= ELodFallbackFlags::MemoryBudgetExceeded;
            return false;
        }
        ActiveDraw = MoveTemp(PreparedDraw);
        DisplayResources.CommitPrepared();
        bLayoutPending = bGeometryDirty = false;
        LodStatus.bIncrementalStreaming = true;
        SlotPublication.Start();
        ApplyLayoutParameters(ActiveDraw);
        RegisterStreamRings(Owner, RequestedCenter);
        if (UploadChunkMask(ActiveDraw)) RefreshStreamRoutes();
        UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap IncrementalStreaming=1 epoch=%llu radius=%d density=%d max_voxel=%d"),
            SourceEpoch, NextBuild.Radius, NextBuild.DensityPercent, NextBuild.MaxVoxelSize);
        return true;
    }

    int64 GetActiveStreamStaging() const
    {
        int64 Bytes = Incremental->GetCurrentStagingBytes() + DisplayResources.Active()->GetQueuedCpuBytes()
            + DisplayResources.Active()->GetOutstandingStagingBytes();
        return Bytes + StreamReceipts.GetAllocatedSize();
    }

    void UpdateIncrementalStats(double Now)
    {
        const auto& S = Incremental->GetStats();
        const FIntPoint Lifetime = GetClipmapRingProxyLifetimeCounts() - StreamProxyStart;
        LodStatus.Packed.RingProxyCreated = Lifetime.X;
        LodStatus.Packed.RingProxyDestroyed = Lifetime.Y;
        SourceStats = LodStatus.Source = Incremental->GetSourceStats();
        LodStatus.LastRefreshSource = Incremental->GetLastPatchStats();
        LodStatus.CancelledTaskCount = S.Cancelled;
        LodStatus.MeshCacheHits = S.CacheHits;
        LodStatus.MeshedPages = S.Meshed;
        LodStatus.TileReuseRate = S.TileReuseRate;
        LodStatus.PendingIoTasks = S.PendingIo;
        LodStatus.PendingMeshTasks = S.PendingMesh;
        LodStatus.PendingUploadTasks = Incremental->NumReady() + CountStreamSubmitted();
        LodStatus.CpuStagingPeakBytes = S.StagingPeak;
        LodStatus.StagingMemoryCurrentBytes = GetActiveStreamStaging();
        LodStatus.StagingMemoryBytes = FMath::Max(LodStatus.StagingMemoryBytes,
            FMath::Max(LodStatus.StagingMemoryCurrentBytes, S.StagingPeak));
        LodStatus.CoarsePages = S.CoarsePages;
        LodStatus.ReadyCoarsePages = S.ReadyCoarsePages;
        LodStatus.FinalPages = S.FinalPages;
        LodStatus.ReadyFinalPages = S.ReadyFinalPages;

        const bool bSlotsReady = AreStreamSlotsPublished() && !Groups.HasPendingPlans() && !Groups.HasDirty();
        LodStatus.StreamSlotPlan = SlotPublication.GetPlan();
        LodStatus.StreamSlotIssued = SlotPublication.GetSequence();
        LodStatus.StreamSlotApplied = SlotPublication.GetApplied();
        LodStatus.StreamSlotRenderFrame = SlotPublication.GetRenderFrame();
        LodStatus.StreamDisplayedCoarseTiles = StreamDisplayedCoarseTiles;
        if (S.CoarsePages > 0 && Incremental->AreCoarsePagesReady() && bSlotsReady
            && !LodStatus.CoarseCompleteAt
            && LodStatus.FirstCommitAt && !Incremental->HasSourceFailure())
        {
            LodStatus.CoarseCompleteAt = Now;
            UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap coarse pages committed: pages=%d"), S.CoarsePages);
        }
        if (!bStreamCoverageReady || Incremental->IsCoveragePending() || Incremental->HasSourceFailure()) return;
        if (bStreamRefreshPending && !Incremental->HasPendingSaves() && bSlotsReady)
        {
            bStreamRefreshPending = false;
            LodStatus.LastRefreshTiles = int32(LodStatus.StreamUploadedTiles - StreamRefreshStartTiles);
            LodStatus.LastRefreshUploadBytes = LodStatus.StreamUploadedBytes - StreamRefreshStartBytes;
            if (LodStatus.LastRefreshTiles) ++Status.CommittedRefreshes;
        }
        if (SourceStats.MissingChunks || SourceStats.SkippedChunks) AttemptFlags |= ELodFallbackFlags::SourceDataMissing;
        else AttemptFlags &= ~ELodFallbackFlags::SourceDataMissing;
        int32 Available = 0, Covered = 0;
        if (!LodStatus.CoverageT95At && LodStatus.FirstCommitAt && bSlotsReady && !Incremental->IsPlanning())
        {
            for (const auto& Pair : StreamAvailableColumns)
            {
                Available += Pair.Value;
                const FStreamDrawGroup* Group = Groups.Find(Pair.Key);
                if (Group && Group->bShowingFine && Group->DisplayedRevision == Incremental->GetPlanRevision()
                    && Incremental->IsFinalGroupReady(Pair.Key)) Covered += Pair.Value;
            }
            if (Available > 0 && Covered * 100 >= Available * 95)
            {
                LodStatus.CoverageT95At = Now;
                UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap streamed quality T95: loaded_columns=%d/%d missing=%d"),
                    Covered, Available, SourceStats.MissingChunks);
            }
        }
        const bool bReady = S.FinalPages > 0 && S.ReadyFinalPages == S.FinalPages && !Incremental->IsPlanning() && bSlotsReady
            && !Incremental->HasPendingSaves() && !bStreamBudgetRejected;
        LodStatus.bIncrementalFinalReady = bReady;
        if (!bReady || bStreamFinalCommitted) return;
        if (NextBuild.Policy == ELodExecutionPolicy::StrictCaptureMode && SourceStats.MissingChunks + SourceStats.SkippedChunks > 0) return;
        bStreamFinalCommitted = true;
        LodStatus.FullCoverageAt = Now;
        LodStatus.CommittedBuild = NextBuild;
        LodStatus.CommittedOuterVoxel = 1 << ActiveDraw.OuterLod;
        Status.CenterChunk = ActiveDraw.Center;
        ++Status.CommittedLayouts;
        UE_LOG(LogVoxelClipmap, Display,
            TEXT("Committed layout %d center=(%d,%d) visible=%d radius=%d density=%d outer_voxel=%d incremental=1 ")
            TEXT("meshed=%lld mesh_cache_hits=%lld read_bricks=%d mca_decompressions=%d missing=%d rt_blases=0"),
            Status.CommittedLayouts, Status.CenterChunk.X, Status.CenterChunk.Y, StreamVisibleTiles, NextBuild.Radius,
            NextBuild.DensityPercent, LodStatus.CommittedOuterVoxel, S.Meshed, S.CacheHits, SourceStats.PyramidBricksRead,
            SourceStats.McaDecompressions, SourceStats.MissingChunks);
    }

    bool TickIncremental(AVoxelClipmapActor& Owner, bool bEnabled, FIntPoint CameraChunk, const FVector& Camera,
        double Now, float DeltaSeconds)
    {
        if (!bEnabled)
        {
            if (Incremental)
            {
                auto Mask = LoadedColumns.TakeSnapshot();
                const int32 OldCommitCount = Status.CommittedLayouts;
                Reset();
                Status.CommittedLayouts = OldCommitCount;
                LoadedColumns.RestoreSnapshot(MoveTemp(Mask));
                UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap IncrementalStreaming=0"));
            }
            return false;
        }
        if (!Incremental || bGeometryDirty || !ActiveDraw.Parents.Matches(Owner))
        {
            if (!StartIncremental(Owner, CameraChunk, Camera)) return false;
        }
        const bool bTeleport = StreamLastCamera && ChunkDistance(CameraChunk, *StreamLastCamera) > 32;
        StreamLastCamera = CameraChunk;
        bRetainingTransfer |= bTeleport;
        const double CenterStart = FPlatformTime::Seconds();
        const double StreamFocal = ProjectionStartup.Sample(Visibility->FocalPixels, Now);
        const bool bMoved = Incremental->SetCenter(CameraChunk,
            FMath::Clamp(double(CVarStreamHysteresis.GetValueOnGameThread()), 0.5, 1.5), bTeleport,
            StreamFocal, DisplayResources.Active()->GetUsedBytes());
        const double CenterSeconds = FPlatformTime::Seconds() - CenterStart;
        if (bMoved)
        {
            bStreamFinalCommitted = false;
            LodStatus.bIncrementalFinalReady = false;
            LodStatus.CoarseCompleteAt = LodStatus.CoverageT95At = LodStatus.FullCoverageAt = 0.0;
            if (bTeleport || ActiveDraw.Center != Incremental->GetDrawCenter())
            {
                bStreamCoverageReady = false;
                const FIntPoint PreviousCenter = ActiveDraw.Center;
                const float PreviousEdge = StreamTerrainEdge();
                ActiveDraw.Center = Incremental->GetDrawCenter();
                ActiveDraw.SetRing0Bounds(Incremental->GetFinalPlan().Bands[0]);
                ActiveDraw.SaveDistance.Reset();
                ActiveDraw.SaveEdgeStart = -1;
                ApplyLayoutParameters(ActiveDraw);
                UploadChunkMask(ActiveDraw);
                RefreshStreamRoutes(PreviousCenter, PreviousEdge);
            }
            else
            {
                const FVector2f Previous = ActiveDraw.Ring0OffsetCm;
                const float PreviousRadius = ActiveDraw.Ring0RadiusCm;
                ActiveDraw.SetRing0Bounds(Incremental->GetFinalPlan().Bands[0]);
                if (Previous != ActiveDraw.Ring0OffsetCm || PreviousRadius != ActiveDraw.Ring0RadiusCm)
                    ApplyRing0AtlasParameters(ActiveDraw);
            }
        }
        if (bMoved || (StreamFocal > 0
            && FMath::Abs(StreamFocal - LoggedStreamFocal) > FMath::Max(1.0, LoggedStreamFocal * 0.05)))
        {
            const auto& Selection = Incremental->GetSelection();
            FString Bands;
            for (int32 Lod = 0; Lod <= ActiveDraw.OuterLod; ++Lod)
            {
                const FIntPoint Lo = Selection.Bands[Lod].Min / ChunkEdge - CameraChunk;
                const FIntPoint Hi = Selection.Bands[Lod].Max / ChunkEdge - CameraChunk;
                Bands += FString::Printf(TEXT(" %d:[%d,%d;%d,%d)"), 1 << Lod, Lo.X, Lo.Y, Hi.X, Hi.Y);
            }
            UE_LOG(LogVoxelClipmap, Display,
                TEXT("Clipmap projection camera=(%d,%d) viewport=%dx%d focal_px=%.1f refined=0x%x pages=%d base=%d relative_chunks=%s plan=%llu position=%llu"),
                CameraChunk.X, CameraChunk.Y, Visibility->Viewport.X, Visibility->Viewport.Y, StreamFocal,
                Selection.Refined, Selection.SelectedPages, Selection.BasePages, *Bands,
                Incremental->GetFinalPlan().Revision, Incremental->GetFinalPlan().PositionGeneration);
            LoggedStreamFocal = StreamFocal;
        }

        const APlayerController* Controller = Owner.GetWorld()->GetFirstPlayerController();
        const APlayerCameraManager* Manager = Controller ? Controller->PlayerCameraManager.Get() : nullptr;
        const FQuat Orientation = IsValid(Owner.CameraTarget) ? Owner.CameraTarget->GetActorQuat()
            : Manager ? Manager->GetCameraRotation().Quaternion() : FQuat::Identity;
        const auto ToMinecraft = [](const FVector& V) { return FVector(-V.Y, V.Z, V.X); };
        FClipmapStreamView View;
        View.MinY = ActiveDraw.MinY;
        View.Position = ToMinecraft(Camera) / BlockCentimeters;
        View.Direction = ToMinecraft(Orientation.GetForwardVector());
        View.Right = ToMinecraft(Orientation.GetRightVector());
        View.Up = ToMinecraft(Orientation.GetUpVector());
        if (StreamLastCameraPosition && !bTeleport)
            View.Velocity = (View.Position - *StreamLastCameraPosition) / FMath::Max(0.001f, DeltaSeconds);
        StreamLastCameraPosition = View.Position;
        const ACameraActor* CameraActor = Cast<ACameraActor>(Owner.CameraTarget);
        const UCameraComponent* CameraComponent = CameraActor ? CameraActor->GetCameraComponent() : nullptr;
        int32 Width = 16, Height = 9;
        if (Controller) Controller->GetViewportSize(Width, Height);
        const double Aspect = Width > 0 && Height > 0 ? double(Width) / Height : 16.0 / 9.0;
        const double Fov = CameraComponent ? CameraComponent->FieldOfView : Manager ? Manager->GetFOVAngle() : 90.0;
        View.TanHorizontalHalfFov = FMath::Tan(FMath::DegreesToRadians(FMath::Clamp(Fov, 1.0, 179.0) / 2.0));
        View.TanVerticalHalfFov = View.TanHorizontalHalfFov / Aspect;

        if (bStreamBudgetRejected) return true;
        if (!bStreamRefreshPending && bStreamFinalCommitted && Incremental->HasPendingSaves())
        {
            bStreamRefreshPending = true;
            StreamRefreshStartTiles = LodStatus.StreamUploadedTiles;
            StreamRefreshStartBytes = LodStatus.StreamUploadedBytes;
        }
        const double SliceStart = FPlatformTime::Seconds();
        const double Deadline = SliceStart + ClipmapScheduleBudgetSeconds - ClipmapScheduleYieldMarginSeconds - CenterSeconds;
        CollectStreamUploads(FMath::Min(Deadline, SliceStart + 0.000090));
        Incremental->Tick(View, Now, Deadline - 0.000095,
            DisplayResources.Active()->GetQueuedCpuBytes() + DisplayResources.Active()->GetOutstandingStagingBytes(),
            [this](const FClipmapPageKey& Key) -> uint64
            {
                const auto* Tile = Residency.Find(Key);
                return Tile ? Tile->StreamContent : 0;
            });
        if (auto GroupPlans = Incremental->ConsumeGroupPlans())
        {
            Groups.ReplacePlans(MoveTemp(*GroupPlans));
        }
        ApplyStreamGroupPlans(Deadline - 0.000055);
        const bool bBurst = !bStreamFinalCommitted || View.Velocity.SizeSquared() < 100.0;
        ELodFallbackFlags Pressure = UploadStreamPages(Owner, Deadline, bBurst);
        const double ScheduleMs = (CenterSeconds + FPlatformTime::Seconds() - SliceStart) * 1000.0;
        LodStatus.PeakScheduleMs = FMath::Max(LodStatus.PeakScheduleMs, ScheduleMs);
        LodStatus.ScheduleOverruns += ScheduleMs > ClipmapScheduleBudgetSeconds * 1000.0;
        CSV_CUSTOM_STAT_GLOBAL(ClipmapScheduleMilliseconds, ScheduleMs, ECsvCustomStatOp::Set);
        PublishStreamUpdates(Now);
        if (auto Coverage = Incremental->ConsumeCoverage()) AdoptStreamCoverage(MoveTemp(*Coverage));
        if (Incremental->HasFatalMemoryFailure() || GetActiveStreamStaging() > 64 * 1024 * 1024)
        {
            Pressure |= ELodFallbackFlags::MemoryBudgetExceeded;
        }
        if (Pressure != ELodFallbackFlags::None && NextBuild.Policy == ELodExecutionPolicy::GameMode) EvictStreamPage(View);
        if (Incremental->HasSourceFailure()) AttemptFlags |= ELodFallbackFlags::SourceDataMissing;
        const auto Decision = StreamPressure.Observe(Now, Pressure != ELodFallbackFlags::None,
            DisplayResources.Active()->GetUsedBytes() < NextBuild.MemoryBudgetBytes * 7 / 10, NextBuild.Policy);
        if (Decision == FClipmapPressure::EDecision::Reject)
        {
            PlanningFlags |= Pressure;
            bStreamBudgetRejected = true;
            Incremental->Cancel();
        }
        else if (Decision == FClipmapPressure::EDecision::Reduce)
        {
            PlanningFlags |= Pressure;
            bGeometryDirty = NextBuild.ReduceDetail();
        }
        else if (Decision == FClipmapPressure::EDecision::Restore && !NextBuild.SameGeometry(DesiredBuild))
        {
            PlanningFlags &= ~(ELodFallbackFlags::MemoryBudgetExceeded | ELodFallbackFlags::TileCapExceeded);
            NextBuild = DesiredBuild;
            bGeometryDirty = true;
        }
        UpdateIncrementalStats(Now);
        return true;
    }

    void UpdateOptions()
    {
        const EClipmapBackend Backend = GetRequestedBackend();
        const bool bPyramid = Source->SupportsPyramidCache() && GetRequestedPyramidCache();
        if (DesiredBuild.Backend == Backend && DesiredBuild.bPyramidCache == bPyramid) return;
        UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap options: backend=%d pyramid_cache=%d"), int32(Backend), int32(bPyramid));
        DesiredBuild.Backend = Backend;
        DesiredBuild.bPyramidCache = bPyramid;
        NextBuild = DesiredBuild;
        bGeometryDirty = true;
        bBuildBlocked = false;
        PlanningFlags = AttemptFlags = ELodFallbackFlags::None;
        LodStatus.StagingMemoryBytes = 0;
        LodStatus.Source = {};
        RetryAfter = 0.0;
        AbandonLayout();
        if (Cancellation) Cancellation->Store(true);
    }

    void ApplyNativeWaterField(FClipmapVoxyWaterField::FPtr Field)
    {
        const int32 Width = NativeDraw.Radius * 2;
        const float PreviousStart = NativeDraw.SaveEdgeStart;
        const bool bAllocate = !NativeDraw.SaveDistance;
        if (Field && !Field->Pixels.IsEmpty())
        {
            check(Field->Center == NativeDraw.Center && Field->Radius == NativeDraw.Radius
                && Field->Pixels.Num() == Width * Width);
            if (bAllocate)
            {
                NativeDraw.SaveDistance.Reset(UTexture2D::CreateTransient(Width, Width, PF_G8));
                if (!NativeDraw.SaveDistance)
                {
                    UE_LOG(LogVoxelClipmap, Error, TEXT("Unable to create Voxy water edge texture (%dx%d)."), Width, Width);
                    External.Renderer().InvalidateVoxyWaterEdge();
                    return;
                }
                auto& Texture = *NativeDraw.SaveDistance;
                Texture.SRGB = false;
                Texture.NeverStream = true;
                Texture.Filter = TF_Bilinear;
                Texture.AddressX = Texture.AddressY = TA_Clamp;
                Texture.UpdateResource();
                UE_LOG(LogVoxelClipmap, Display, TEXT("Voxy water edge epoch=%u center=(%d,%d) inner=%d bytes=%d"),
                    External.DrawEpoch(), Field->Center.X, Field->Center.Y, Field->InnerChunks, Field->Pixels.Num());
            }
            auto* Region = new FUpdateTextureRegion2D(0, 0, 0, 0, Width, Width);
            // The texture API takes a mutable pointer but only reads it. Hold
            // this exact snapshot until the render command releases the bytes.
            NativeDraw.SaveDistance->UpdateTextureRegions(0, 1, Region, Width, 1,
                const_cast<uint8*>(Field->Pixels.GetData()),
                [Field](uint8*, const FUpdateTextureRegion2D* Area) { delete Area; });
            NativeDraw.SaveEdgeStart = float(Field->InnerChunks * ChunkCm);
        }
        else NativeDraw.SaveEdgeStart = -1.0f;
        External.UpdateWaterField(MoveTemp(Field));
        // Applying the whole layout here would invalidate the independent
        // near-section mask on every streamed water update.
        if (!bAllocate && PreviousStart == NativeDraw.SaveEdgeStart) return;
        for (auto* Material : NativeDraw.MaskedMaterials())
        {
            if (!Material) continue;
            if (bAllocate && NativeDraw.SaveDistance)
                Material->SetTextureParameterValue(TEXT("ClipmapSaveDistance"), NativeDraw.SaveDistance.Get());
            Material->SetScalarParameterValue(TEXT("ClipmapSaveEdgeStart"), NativeDraw.SaveEdgeStart);
        }
    }

    void TickNativeLod(AVoxelClipmapActor& Owner, FIntPoint CameraChunk)
    {
        const FExternalLodConfig Target = External.Stream().GetConfig();
        if (!Target.Epoch) return;
        const FExternalLodConfig Start = External.Renderer().GetCommittedConfig().Epoch
            ? External.Renderer().GetCommittedConfig() : Target;
        if (!NativeDraw.Water)
        {
            FClipmapMaterials Materials(Owner);
            if (!Materials.Edge || !Materials.Water || !Materials.IsUsable())
            {
                UE_LOG(LogVoxelClipmap, Warning, TEXT("External clipmap requires masked terrain and Single Layer Water graph assets."));
                External.Stream().TakeReady();
                return;
            }
            const bool bOverworld = Start.World.Dimension == TEXT("minecraft:overworld");
            NativeDraw.Edge.Reset(CreateClipmapMaterial(Materials.Edge.Get(), Owner, bOverworld));
            NativeDraw.Water.Reset(CreateClipmapMaterial(Materials.Water.Get(), Owner, true));
            NativeDraw.bUsePackedRing0 = true;
            NativeDraw.Parents = MoveTemp(Materials);
            ApplyNightLighting(*NativeDraw.Edge, true, true, true);
            if (MaterialInputs.HasEndKey()) ApplyEndKeyLighting(*NativeDraw.Edge);
            LoadedColumns.Invalidate();
        }
        const auto SetDrawRegion = [&](const FExternalLodConfig& Config)
        {
            const int32 Radius = FMath::Clamp(Config.Radius, MinRadiusChunks, MaxRadiusChunks);
            const bool bNewLayout = External.IsNewLayout(Config, Radius, NativeDraw.Radius);
            if (bNewLayout || ChunkDistance(CameraChunk, NativeDraw.Center) >= RecenterChunks)
            {
                if (bNewLayout)
                {
                    Sun.Reset();
                    External.ClearWaterField();
                    NativeDraw.SaveDistance.Reset();
                    NativeDraw.SaveEdgeStart = -1.0f;
                }
                External.ObserveLayout(Config);
                NativeDraw.Center = CameraChunk;
                NativeDraw.Radius = Radius;
                NativeDraw.MinY = Config.World.MinY;
                NativeDraw.Height = Config.World.Height;
                if (External.WaterField()) ApplyNativeWaterField(External.WaterField()->Recenter(CameraChunk));
                ApplyLayoutParameters(NativeDraw);
                External.Renderer().RefreshMask(LoadedColumns.View(), NearMask.Affected(), NativeDraw.MinY);
            }
        };
        SetDrawRegion(Start);
        if (UploadChunkMask(NativeDraw)) External.Renderer().RefreshMask(LoadedColumns.View(), NearMask.Affected(), NativeDraw.MinY);
        External.Renderer().Tick(Owner, External.Stream(), *NativeDraw.Edge, *NativeDraw.Water, CameraChunk,
            External.ArenaBudgetBytes(), UploadKiBPerFrame, Owner.MaxTilesPerFrame, LoadedColumns.View(), MaterialInputs.FaceLut());
        NativeDraw.VoxyMaterials = External.Renderer().GetVoxyMaterials();
        const auto& Committed = External.Renderer().GetCommittedConfig();
        if (Committed.Epoch) SetDrawRegion(Committed);
        if (auto Field = External.Renderer().UpdateVoxyWaterEdge(NativeDraw.Center)) ApplyNativeWaterField(MoveTemp(Field));
        const FIntPoint MaskRadius(NativeDraw.Radius);
        const FIntRect MaskBounds(NativeDraw.Center - MaskRadius, NativeDraw.Center + MaskRadius);
        const bool bNearMaskReady = !LoadedColumns.IsDirty() && LoadedColumns.IsEnabled() && External.MaskRevision() && NearTexture.Get()
            && NearMask.IsCenteredAt(NativeDraw.Center) && NearTexture.Get()->GetSizeX() == MaskBounds.Width()
            && NearTexture.Get()->GetSizeY() == MaskBounds.Height() && NearMask.NumPixels() == MaskBounds.Area();
        External.Renderer().UpdateCoverage(Target, NativeDraw.Center, External.CoverageMaxVoxel(), bNearMaskReady, External.MaskRevision(),
            MaskBounds, LoadedColumns.View());
    }

    TUniquePtr<FClipmapStreamScheduler> Incremental;
    FExternalClipmapSession External;
    FStreamGroupLifecycle Groups;
    FStreamPublicationWork PublicationWork;
    FStreamSlotPublication SlotPublication;
    FStreamRenderBuckets RenderBuckets;
    FStreamResidency Residency;
    uint64 MorphFinishFrame = 0;
    uint64 LoggedWaitingPlan = 0;
    int32 StreamMaskTiles = 0;
    int64 RefiningTiles = 0, CoarseningTiles = 0, MovingCorners = 0;
    FStreamUploadReceipts StreamReceipts;
    TMap<FIntPoint, int32> StreamAvailableColumns;
    TOptional<FIntPoint> StreamLastCamera;
    FClipmapProjectionStartup ProjectionStartup;
    double LoggedStreamFocal = 0;
    TOptional<FVector> StreamLastCameraPosition;
    FClipmapPressure StreamPressure;
    int32 StreamVisibleTiles = 0;
    int32 StreamDisplayedCoarseTiles = 0;
    uint64 SourceEpoch = 0;
    bool bStreamCoverageReady = false, bStreamFinalCommitted = false, bStreamBudgetRejected = false;
    bool bStreamRefreshPending = false;
    bool bRetainingTransfer = false;
    FIntPoint StreamProxyStart = FIntPoint::ZeroValue;
    int64 StreamRefreshStartTiles = 0, StreamRefreshStartBytes = 0;

    TSharedPtr<IVoxelSource, ESPMode::ThreadSafe> Source;
    TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation;
    TSharedPtr<FClipmapVisibility, ESPMode::ThreadSafe> Visibility;
    TFuture<FBuildResult> BuildFuture;
    FClipmapMaterials RequestedMaterials;
    FClipmapDrawLayout ActiveDraw, PreparedDraw, NativeDraw;
    FClipmapMaterialInputs MaterialInputs;

    FClipmapNearMaskTexture NearTexture;
    FClipmapNearMaskCache NearMask;
    FClipmapLoadedColumns LoadedColumns;
    FSourceStats SourceStats, PreparedSourceStats;
    FLegacyClipmapTiles LegacyTiles;
    FClipmapDisplayResources DisplayResources;
    TSet<FTileKey> Reused;
    TArray<FTileKey> RefreshTiles;
    TMap<FIntPoint, uint64> PendingSavedColumns, BuildingSavedColumns;
    TArray<FIntPoint> LastRefreshedColumns;
    TArray<FTileMesh> Waiting;
    FStreamingStatus Status;
    FLodLayoutStatus LodStatus;
    ELodFallbackFlags PlanningFlags = ELodFallbackFlags::None;
    ELodFallbackFlags AttemptFlags = ELodFallbackFlags::None;
    ELodFallbackFlags CommittedFlags = ELodFallbackFlags::None;
    ELodFallbackFlags PreparedRefreshFlags = ELodFallbackFlags::None;
    FIntPoint RequestedCenter = FIntPoint::ZeroValue;
    FIntPoint BlockedCenter = FIntPoint::ZeroValue;
    FBuildSettings DesiredBuild, NextBuild, PreparedBuild;
    uint64 UploadFrame = MAX_uint64;
    uint64 SavedRevision = 0;
    int64 UploadedBytesThisFrame = 0;
    int64 PreparedGpuBytes = 0;
    int64 PreparedPackedQuads = 0;
    int32 PreparedPackedBricks = 0;
    int64 RefreshUploadBytes = 0;
    int32 Cursor = 0;
    int32 UploadKiBPerFrame = 768;
    int32 FullyMaskedTileCount = 0;
    int32 FullyMaskedPackedTiles = 0;
    double RetryAfter = 0.0;
    bool bLayoutPending = false;
    bool bRefreshPending = false;
    bool bRestoreCached = false;
    bool bPreparedLayoutCacheHit = false;
    bool bPreparedSavedColumnsDeferred = false;
    bool bGeometryDirty = true;
    bool bBuildBlocked = false;
};

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapUploadReceiptsTest, "MinecraftVoxelClipmap.Architecture.UploadReceipts",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapUploadReceiptsTest::RunTest(const FString&)
{
    FStreamUploadReceipts Receipts;
    TestEqual(TEXT("No initial pending geometry"), Receipts.PendingBricks(), 0);
    Receipts.BeginReceipt(0, 5).Page.ContentStamp = 1;
    Receipts.BeginReceipt(0, -3).Page.ContentStamp = 2;
    Receipts.BeginReceipt(1, 2).Page.ContentStamp = 3;
    TestEqual(TEXT("Replacement deltas may be negative"), Receipts.PendingBricks(), 4);
    TestEqual(TEXT("Occupied slot mask"), Receipts.PendingMask(), uint32(3));
    int32 ClockCalls = 0;
    TArray<uint64> Order;
    TArray<int32> Pending;
    auto Apply = [&](FStreamGpuPage&& Page)
    {
        Order.Add(Page.Page.ContentStamp);
        Pending.Add(Receipts.PendingBricks());
    };
    Receipts.Harvest(1.0, [](int32 Slot) { return Slot == 0; },
        [&]() { return double(ClockCalls++); }, Apply);
    TestTrue(TEXT("Partial slot harvested newest first"), Order.Num() == 1 && Order[0] == 2);
    TestTrue(TEXT("Negative delta settles before callback"), Pending.Num() == 1 && Pending[0] == 7);
    TestEqual(TEXT("Blocked and partly drained slots cannot be reused"), Receipts.PendingMask(), uint32(3));
    TestEqual(TEXT("Two receipts survive partial deadline"), Receipts.Count(), 2);
    Receipts.Harvest(100.0, [](int32) { return true; }, []() { return 0.0; }, Apply);
    TestTrue(TEXT("Remaining receipts follow ascending slots then LIFO"),
        Order.Num() == 3 && Order[1] == 1 && Order[2] == 3);
    TestTrue(TEXT("All receipt deltas settle exactly once"), Pending.Num() == 3 && Pending[1] == 2 && Pending[2] == 0);
    TestEqual(TEXT("All slots free after harvest"), Receipts.PendingMask(), uint32(0));
    Receipts.BeginReceipt(1, 7);
    Receipts.Reset();
    TestEqual(TEXT("Scene reset clears receipt accounting"), Receipts.PendingBricks(), 0);
    TestEqual(TEXT("Scene reset clears receipt entries"), Receipts.Count(), 0);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapLoadedColumnsTest, "MinecraftVoxelClipmap.Architecture.LoadedColumns",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapLoadedColumnsTest::RunTest(const FString&)
{
    FClipmapLoadedColumns Input;
    FClipmapNearMaskCache Cache;
    Input.Enable();
    TMap<FIntPoint, uint32> Columns;
    const FIntPoint A(-2, 3), B(1, -4), Zero(10, 10);
    Columns.Add(A, 1u);
    Columns.Add(B, 2u);
    Columns.Add(Zero, 0u);
    TestTrue(TEXT("First tracked source updates"), Input.Replace(Columns, Cache, []() { return true; }));
    Input.RebuildBounds();
    TestEqual(TEXT("Zero mask filtered"), Input.View().Num(), 2);
    TestTrue(TEXT("Bounds padded across negative coordinates"), Input.Bounds() == FIntRect(-3, -5, 3, 5));
    TestTrue(TEXT("Tracked source marks cache dirty"), Cache.HasChanges() && Input.IsDirty());
    Cache.Reset();
    Input.ClearDirty();
    TestFalse(TEXT("Unchanged tracked replacement avoids bounds rebuild"), Input.Replace(Columns, Cache, []() { return true; }));
    TestFalse(TEXT("No dirty cache or upload after no-op"), Cache.HasChanges() || Input.IsDirty());
    TestTrue(TEXT("Untracked direct replacement still follows legacy refresh"), Input.Replace(Columns, Cache, []() { return false; }));
    Input.RebuildBounds();
    TMap<FIntPoint, uint32> Delta;
    Delta.Add(A, 0u);
    Delta.Add(B, 2u);
    int32 TrackCalls = 0;
    TestTrue(TEXT("Delta changes only removed live column"), Input.ApplyChanges(Delta, Cache, [&]() { ++TrackCalls; return true; }));
    TestEqual(TEXT("Tracking queried only on changed entry"), TrackCalls, 1);
    Input.RebuildBounds();
    TestTrue(TEXT("Bounds shrink around surviving live column"), Input.Bounds() == FIntRect(0, -5, 3, -2));
    auto Snapshot = Input.TakeSnapshot();
    Input.Reset();
    TestTrue(TEXT("Reset preserves enablement and needs fresh upload"), Input.IsEnabled() && Input.IsDirty() && Input.View().IsEmpty());
    Input.RestoreSnapshot(MoveTemp(Snapshot));
    TestTrue(TEXT("Incremental reset restores exact snapshot"), Input.View().Num() == 1 && Input.View().FindRef(B) == 2u
        && Input.Bounds() == FIntRect(0, -5, 3, -2));
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapNearMaskCacheTest, "MinecraftVoxelClipmap.Architecture.NearMaskCache",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapNearMaskCacheTest::RunTest(const FString&)
{
    FClipmapNearMaskCache Cache;
    TMap<FIntPoint, uint32> Columns;
    const FIntPoint Center(0, 0), Origin(-2, -2);
    Columns.Add(FIntPoint(-2, -2), 1u);
    Columns.Add(FIntPoint(1, 1), 3u);
    Columns.Add(FIntPoint(2, 2), 15u);
    Cache.MarkChanged(FIntPoint(-2, -2));
    auto Full = Cache.Update(true, 4, Origin, Center, 0, 0, true, Columns);
    TestEqual(TEXT("Full rebuild includes only in-range live columns"), Full.Count, 2);
    TestEqual(TEXT("Full rebuild covers 16 pixels"), Cache.NumPixels(), 16);
    TestTrue(TEXT("Full rebuild retains exact section masks"), Cache.Pixels()[0] == 1u && Cache.Pixels()[15] == 3u);
    TestEqual(TEXT("Full update consumes prior dirty columns"), Cache.HasChanges(), false);
    Columns.Remove(FIntPoint(-2, -2));
    Columns.Add(FIntPoint(-1, -2), 4u);
    Cache.MarkChanged(FIntPoint(-2, -2));
    Cache.MarkChanged(FIntPoint(-1, -2));
    Cache.MarkChanged(FIntPoint(2, 2));
    auto Delta = Cache.Update(false, 4, Origin, Center, 0, Full.Count, true, Columns);
    TestTrue(TEXT("Delta updates exact dirty rectangle"), Delta.Min == FIntPoint(0, 0) && Delta.Max == FIntPoint(2, 1));
    TestEqual(TEXT("Replacement count unchanged"), Delta.Count, 2);
    TestTrue(TEXT("Added mask and removed mask exact"), Cache.Pixels()[0] == 0u && Cache.Pixels()[1] == 4u);
    TestTrue(TEXT("Only newly nonempty live column traced"), Delta.NewlyMasked.Num() == 1 && Delta.NewlyMasked[0] == FIntPoint(-1, -2));
    Cache.RecordUpload(false, Origin, Delta.Min, Delta.Max, FIntRect(-3, -3, 3, 3));
    TestTrue(TEXT("Upload stores route footprint and new bounds"), Cache.Affected() == FIntRect(-2, -2, 0, -1)
        && Cache.CurrentBounds() == FIntRect(-3, -3, 3, 3));
    Cache.ClearRouteFootprint();
    Cache.RecordUpload(true, Origin, Full.Min, Full.Max, FIntRect(-1, -1, 2, 2));
    TestTrue(TEXT("Moving mask includes previous routing bounds"), Cache.PreviousBounds() == FIntRect(-3, -3, 3, 3));
    Cache.Reset();
    TestEqual(TEXT("Reset clears pixel cache"), Cache.NumPixels(), 0);
    TestTrue(TEXT("Reset retains prior CPU layout identity but clears route footprints"),
        Cache.Matches(Center, 0) && Cache.Affected().Area() == 0 && Cache.CurrentBounds().Area() == 0);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapRenderBucketOwnerTest, "MinecraftVoxelClipmap.Architecture.RenderBucketOwner",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapRenderBucketOwnerTest::RunTest(const FString&)
{
    FStreamRenderBuckets Buckets;
    const FIntPoint A(0, 0), B(1, 0);
    Buckets.FindOrAdd(A);
    Buckets.FindOrAdd(B);
    TArray<FClipmapArenaAllocation> Retired;
    Retired.AddDefaulted();
    Buckets.AddRetired(A, MoveTemp(Retired));
    Buckets.MarkDirty(B);
    TArray<FIntPoint> Sent;
    int32 Clock = 0;
    Buckets.Publish(1.0, TOptional<FIntPoint>(A), [&]() { return double(Clock++); },
        [&](FIntPoint At, FStreamRenderBucket&) { Sent.Add(At); return false; });
    TestTrue(TEXT("Ready hint takes first bounded turn"), Sent.Num() == 1 && Sent[0] == A);
    TestTrue(TEXT("Stale candidate leaves old retirement and bucket intact"), Buckets.Find(A) && Buckets.Find(A)->Retired.Num() == 1);
    TestTrue(TEXT("Other dirty work remains queued"), Buckets.IsDirty(B));
    Buckets.Publish(1.0, {}, []() { return 0.0; },
        [&](FIntPoint At, FStreamRenderBucket&) { Sent.Add(At); return true; });
    TestTrue(TEXT("Completed empty publication removes bucket"), !Buckets.Find(B));
    TestTrue(TEXT("Unsent retired bucket survives until dirtied again"), Buckets.Find(A) && !Buckets.HasDirty());
    Buckets.ResetBuckets();
    Buckets.ResetRequests();
    TestTrue(TEXT("Owner resets both storage and requests"), !Buckets.Find(A) && !Buckets.HasDirty());
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapGroupLifecycleTest, "MinecraftVoxelClipmap.Architecture.GroupLifecycle",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapGroupLifecycleTest::RunTest(const FString&)
{
    FStreamGroupLifecycle Groups;
    const FIntPoint Old(0, 0), Kept(1, 0), New(2, 0);
    const FClipmapPageKey Page{{FIntVector(0, 0, 0), 0}, false};
    FClipmapStreamGroupPlans Plans;
    Plans.FindOrAdd(Old).Final.Add(Page);
    Plans.FindOrAdd(Kept).Final.Add(Page);
    Groups.ReplacePlans(MoveTemp(Plans));
    int32 Adopted = 0;
    const auto Adopt = [&](FIntPoint, FStreamDrawGroup&) { ++Adopted; };
    Groups.Adopt(1, 0.0, []() { return 1.0; }, Adopt);
    TestTrue(TEXT("Deadline does not consume pending plans"), Groups.HasPendingPlans() && Groups.View().IsEmpty());
    Groups.Adopt(1, 1.0, []() { return 0.0; }, Adopt);
    TestEqual(TEXT("Two groups adopted"), Adopted, 2);
    TestFalse(TEXT("Adopted plans drained"), Groups.HasPendingPlans());
    Groups.FindChecked(Old).Allocated.Add(Page);
    Groups.FindChecked(Old).Retired.AddDefaulted();
    Groups.FindChecked(Kept).Allocated.Add(Page);
    Groups.Wait(Kept);
    Groups.Wait(New);
    FClipmapStreamGroupPlans Replacement;
    Replacement.FindOrAdd(Kept).Final.Add(Page);
    Replacement.FindOrAdd(New).Final.Add(Page);
    Groups.ReplacePlans(MoveTemp(Replacement));
    Groups.Adopt(2, 1.0, []() { return 0.0; }, Adopt);
    TestTrue(TEXT("Retained group has new revision"), Groups.FindChecked(Kept).PlanRevision == 2);
    TArray<FClipmapPageKey> Evicted;
    int32 RetireCount = 0;
    auto Drop = [](FStreamDrawGroup& Group, const FClipmapPageKey& Key) { Group.Allocated.Remove(Key); };
    auto Evict = [&](const FClipmapPageKey& Key) { Evicted.Add(Key); };
    auto Retired = [&](FIntPoint At, TArray<FClipmapArenaAllocation>&& R)
    {
        TestTrue(TEXT("Only obsolete group retires"), At == Old);
        RetireCount += R.Num();
    };
    Groups.Retire(1.0, []() { return 0.0; }, []() { return uint64(2); }, Drop, Evict, Retired);
    TestTrue(TEXT("Obsolete group removed; retained allocations survive"), !Groups.Find(Old)
        && Groups.Find(Kept) && Groups.FindChecked(Kept).Allocated.Contains(Page));
    TestTrue(TEXT("Obsolete allocation handed off exactly once"), Evicted.Num() == 1 && Evicted[0] == Page && RetireCount == 1);
    Groups.Retire(1.0, []() { return 0.0; }, []() { return uint64(2); }, Drop, Evict, Retired);
    TestEqual(TEXT("Second retirement cannot repeat handoff"), RetireCount, 1);
    Groups.Wait(Kept);
    Groups.Wait(Old);
    Groups.ReleaseWaiting([]() { return uint64(0); }, []() { return uint64(2); }, [](FIntPoint) { return true; });
    TestFalse(TEXT("Missing group and completed waiting group removed"), Groups.HasWaiting());
    TestTrue(TEXT("Completed group becomes dirty"), Groups.IsDirty(Kept));
    Groups.Reset();
    Groups.ResetPublicationQueues();
    TestTrue(TEXT("Reset clears group ownership"), Groups.View().IsEmpty() && !Groups.HasPendingPlans()
        && !Groups.HasWaiting() && !Groups.HasDirty());
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapResidencyOwnerTest, "MinecraftVoxelClipmap.Architecture.ResidencyOwner",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapResidencyOwnerTest::RunTest(const FString&)
{
    FStreamResidency Resident;
    FStreamDrawGroup Group;
    int32 AdjustedBricks = 0, RetireCount = 0;
    auto Adjust = [&](const FResidentPackedTile& Tile, int32 Sign) { AdjustedBricks += Sign * Tile.Bricks.Num(); };
    auto Retire = [&](TArray<FClipmapArenaAllocation>&& Allocations) { RetireCount += Allocations.Num(); };
    const FClipmapPageKey Final{{FIntVector(1, 0, 0), 0}, false};
    const FClipmapPageKey Coarse{{FIntVector(2, 0, 0), 1}, true};
    FResidentPackedTile FineTile, CoarseTile;
    FineTile.Bricks.AddDefaulted(3);
    CoarseTile.Bricks.AddDefaulted(2);
    Adjust(FineTile, 1);
    Resident.Insert(Group, Final, MoveTemp(FineTile));
    Adjust(CoarseTile, 1);
    Resident.Insert(Group, Coarse, MoveTemp(CoarseTile));
    TestEqual(TEXT("Final budget excludes coarse"), Resident.GetFinalBricks(), 3);
    TestEqual(TEXT("Both allocations admitted"), Group.Allocated.Num(), 2);
    Group.Displayed.Add(Final);
    Resident.Drop(Group, Final, Adjust, Retire);
    TestEqual(TEXT("Displayed allocation waits for render publication"), Group.Retired.Num(), 1);
    TestEqual(TEXT("No immediate retirement of displayed allocation"), RetireCount, 0);
    TestEqual(TEXT("Fine budget removed"), Resident.GetFinalBricks(), 0);
    Resident.Drop(Group, Coarse, Adjust, Retire);
    TestEqual(TEXT("Unpublished allocation can retire immediately"), RetireCount, 1);
    TestEqual(TEXT("Both removed exactly once"), AdjustedBricks, 0);
    Resident.Drop(Group, Coarse, Adjust, Retire);
    TestEqual(TEXT("Missing allocation does not retire again"), RetireCount, 1);
    TestTrue(TEXT("Residency and allocation set empty"), Resident.Num() == 0 && Group.Allocated.IsEmpty());
    FResidentPackedTile Evicted;
    Evicted.Bricks.AddDefaulted(4);
    Adjust(Evicted, 1);
    Resident.Insert(Group, Final, MoveTemp(Evicted));
    FResidentPackedTile Out = Resident.Evict(Final, Adjust);
    TestEqual(TEXT("Eviction transfers allocation"), Out.Bricks.Num(), 4);
    TestEqual(TEXT("Eviction settles final budget"), Resident.GetFinalBricks(), 0);
    TestEqual(TEXT("Eviction settles statistics"), AdjustedBricks, 0);
    Resident.Reset();
    Resident.ResetBudget();
    TestEqual(TEXT("Reset clears owner"), Resident.Num(), 0);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapProjectionStartupTest, "MinecraftVoxelClipmap.Geometry.ProjectionStartup",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapProjectionStartupTest::RunTest(const FString&)
{
    FBuildSettings Settings;
    Settings.Backend = EClipmapBackend::PackedArena;
    Settings.MinRing0Chunks = 16;
    TArray<int32, TInlineAllocator<MaxLevelCount>> Radii;
    GetClipmapBandRadii(Settings, true, true, Radii);
    FClipmapBandSelection Selection;
    FClipmapProjectionStartup Startup;
    const auto TickProjection = [&](double Pixels, double Now)
    {
        return Selection.Update(Radii, Settings, 384, FIntPoint(-16, 0), 0.5, !Selection.BasePages,
            Startup.Sample(Pixels, Now), 0);
    };
    TestTrue(TEXT("Preset is available before the first view"), TickProjection(0, 0) && Selection.BasePages > 0);
    TestFalse(TEXT("Loading FOV does not trigger temporary pages"), TickProjection(6686.9, 0.02));
    TestFalse(TEXT("FOV animation settles without a second plan"), TickProjection(588.2, 0.219));
    TestFalse(TEXT("Standard view keeps the preset"), TickProjection(565.7, 0.48));
    TestTrue(TEXT("Subsequent stationary zoom is immediate"), TickProjection(1550, 0.49) && Selection.Refined != 0);
    Startup = {};
    Selection = {};
    TestTrue(TEXT("Narrow initial view also starts with preset"), TickProjection(1550, 1) && !Selection.Refined);
    TestTrue(TEXT("Stable stationary view activates refinement"), TickProjection(1550, 1.26) && Selection.Refined != 0);
    return true;
}

#if !UE_BUILD_SHIPPING
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapHandoffEvidenceTest, "MinecraftVoxelClipmap.Geometry.HandoffEvidence",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapHandoffEvidenceTest::RunTest(const FString&)
{
    FStreamRenderBucket Bucket;
    const FTileKey ChildA{{-1, 2, -3}, 0}, ChildB{{-2, 3, -4}, 0}, ChildC{{-3, 2, -3}, 0};
    const FTileKey Parent = ClipmapParentTile(ChildA), Other = ClipmapParentTile(ChildC);
    const FTileKey Unchanged{{-6, 2, -3}, 0};
    const auto Plan = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>();
    Plan->Revision = 18;
    Plan->PositionGeneration = 3;
    const FIntPoint At(-1, -1);
    const auto Previous = MakeShared<FClipmapStreamPublication, ESPMode::ThreadSafe>(Plan, At);
    for (const auto& Key : {Parent, ChildC, Unchanged}) Previous->Add(Key);
    Bucket.Sent = Previous;
    FClipmapStreamDrawPart Parts[LevelCount];
    for (const FTileKey& Key : {ChildA, ChildB, Other, Unchanged})
        Parts[Key.Lod].Geometry.Tiles.AddDefaulted_GetRef().Key = Key;
    int32 Refined = 0, Coarsened = 0;
    Bucket.TagHandoff(Parts, 301, 7123, Refined, Coarsened);
    TestTrue(TEXT("Only actual parent/child swaps enter the view tags"),
        Refined == 2 && Coarsened == 1 && Parts[0].Changes.Num() == 3 && !Parts[0].Changes.Last());
    TestTrue(TEXT("A single submission spans both new levels"),
        Parts[0].HandoffSequence == 301 && Parts[1].HandoffSequence == 301
        && Parts[0].HandoffFrame == 7123 && Parts[1].HandoffFrame == 7123);
    const auto Intermediate = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>(*Plan);
    Intermediate->Revision = 19;
    const auto Pending = MakeShared<FClipmapStreamPublication, ESPMode::ThreadSafe>(Intermediate, At);
    Pending->Add(ChildA);
    TestTrue(TEXT("New same-position publication can switch levels"), Bucket.SwitchesLayout(Pending));
    FStreamDrawGroup Group;
    Group.DisplayedPlan = Pending;
    Group.DisplayedRevision = 19;
    FClipmapStreamGroupPlan Return;
    Return.Plan = Plan;
    Group.TryReusePublication(Return, 20);
    TestTrue(TEXT("Adoption cannot relabel a delayed bucket"), Group.DisplayedPlan->Plan->Revision == 19
        && Group.PlanRevision == 20 && Bucket.Sent->Plan->Revision == 18);
    // Coalesced A -> B -> A. B was built but never reached the render slots.
    FClipmapStreamDrawPart Returned[LevelCount];
    for (const auto& Key : {Parent, ChildC, Unchanged})
        Returned[Key.Lod].Geometry.Tiles.AddDefaulted_GetRef().Key = Key;
    Refined = Coarsened = 0;
    Bucket.TagHandoff(Returned, 302, 7124, Refined, Coarsened);
    TestTrue(TEXT("A cancelled refinement creates no game-view tags"),
        Refined == 0 && Coarsened == 0 && Returned[0].Changes.IsEmpty() && Returned[1].Changes.IsEmpty());
    const auto Jump = MakeShared<FClipmapStreamPlan, ESPMode::ThreadSafe>(*Intermediate);
    Jump->PositionGeneration = 4;
    Return.Plan = Jump;
    TestFalse(TEXT("Teleport cannot adopt a same-key publication"), Group.TryReusePublication(Return, 21));
    TestFalse(TEXT("Teleport cannot start a morph from old geometry"),
        Bucket.SwitchesLayout(MakeShared<FClipmapStreamPublication, ESPMode::ThreadSafe>(Jump, At)));
    TestFalse(TEXT("Old unsent geometry is invalid after teleport"), FStreamRenderBucket::CanSend(Pending, 4));
    TestTrue(TEXT("Late same-position geometry remains valid"), FStreamRenderBucket::CanSend(Pending, 3));
    TestTrue(TEXT("An empty retirement clears even a pre-teleport bucket"), FStreamRenderBucket::CanSend(nullptr, 4));
    TestFalse(TEXT("An empty submission is not a level change"), Bucket.SwitchesLayout(nullptr));
    return !HasAnyErrors();
}
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapDeferredPublicationTest, "MinecraftVoxelClipmap.Geometry.DeferredPublication",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapDeferredPublicationTest::RunTest(const FString&)
{
    const FClipmapPageKey Page{{FIntVector(-1, 0, 0), 1}, false};
    FClipmapStreamGroupPlan Plan;
    Plan.Final.Add(Page);
    FStreamDrawGroup Group;
    Group.PlanRevision = 1;
    Group.Final = Plan.Final;
    Group.MarkPublished();
    TestTrue(TEXT("Clean same-key plan reuses published geometry"), Group.TryReusePublication(Plan, 2));

    // Last upload finishes on revision 2. Its stale queue entry is discarded
    // before this group adopts revision 3 on the next frame.
    Group.Allocated.Add(Page);
    ++Group.ContentRevision;
    TestFalse(TEXT("Unpublished last page forces rebuild on adoption"), Group.TryReusePublication(Plan, 3));
    TestEqual(TEXT("New plan is not displayed prematurely"), Group.DisplayedRevision, uint64(2));
    Group.Displayed.Add(Page);
    Group.MarkPublished();
    ++Group.ContentRevision;
    TestFalse(TEXT("Same keys after save still require publication"), Group.TryReusePublication(Plan, 4));
    Group.MarkPublished();

    Group.Allocated.Remove(Page);
    Group.Retired.AddDefaulted();
    ++Group.ContentRevision;
    TestFalse(TEXT("Empty replacement cannot reuse old geometry"), Group.TryReusePublication(Plan, 5));
    Group.bNeedsPrune = true;
    FStreamGroupPublication Work;
    Work.At = FIntPoint(-1, 0);
    Work.PlanRevision = Group.PlanRevision;
    Work.ContentRevision = Group.ContentRevision;
    auto State = MakeUnique<FClipmapStreamState>();
    TestTrue(TEXT("Empty group completes its actual publication"),
        State->AdvanceStreamGroupPublication(Work, Group, FPlatformTime::Seconds() + 1.0));
    TestTrue(TEXT("Old geometry cleared"), Group.Displayed.IsEmpty() && Group.Retired.IsEmpty());
    const auto* Bucket = State->RenderBuckets.Find(Work.At);
    TestTrue(TEXT("Old allocation queued for renderer retirement"),
        State->RenderBuckets.IsDirty(Work.At) && Bucket && Bucket->Retired.Num() == 1);
    TestTrue(TEXT("Completed publication is reusable"), Group.TryReusePublication(Plan, 6));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapPublicationEvictionTest, "MinecraftVoxelClipmap.Geometry.PublicationEviction",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapPublicationEvictionTest::RunTest(const FString&)
{
    const FIntPoint At(-1, 0);
    const FClipmapPageKey Page{{FIntVector(-1, 0, 0), 0}, false};
    auto State = MakeUnique<FClipmapStreamState>();
    FStreamDrawGroup Group;
    Group.PlanRevision = 7;
    Group.Allocated.Add(Page);
    State->Groups.MarkChanged(At, Group);
    auto& Work = State->ResumeStreamPublication(At, Group);
    Work.Stage = FStreamGroupPublication::EStage::Collect;
    Work.Candidates.Add(Page);
    Work.Displayed.Add(Page);
    Work.Geometry.Tiles.AddDefaulted_GetRef().Key = Page.Tile;
    Work.Cursor = 1;
    TestEqual(TEXT("Without mutation the next slice continues"), State->ResumeStreamPublication(At, Group).Cursor, 1);
    const TOptional<FIntPoint> Ready(FIntPoint(1, 0));
    FStreamDrawGroup ReadyGroup;
    State->Groups.MarkChanged(*Ready, ReadyGroup);
    TestTrue(TEXT("A ready group does not abandon a half-finished publication"),
        State->PublicationWork.Next(State->Groups.DirtyView(), Ready) == At);
    TestTrue(TEXT("With no partial work, submit the complete refinement before other dirty groups"),
        NextStreamPublication(State->Groups.DirtyView(), {}, Ready) == *Ready);
    State->Groups.FinishPublication(*Ready);
    TestTrue(TEXT("A stale hint never adds a group to the queue"),
        NextStreamPublication(State->Groups.DirtyView(), {}, Ready) == At);
    State->Groups.EvictUnpublished(At, Group, Page);
    auto& Restarted = State->ResumeStreamPublication(At, Group);
    TestTrue(TEXT("Eviction invalidates the paused allocation before reuse"),
        Restarted.Cursor == 0 && Restarted.Geometry.Tiles.IsEmpty() && Restarted.Displayed.IsEmpty()
        && Restarted.Candidates.IsEmpty() && Group.Allocated.IsEmpty() && State->Groups.IsDirty(At));
    TestTrue(TEXT("Restarted publication finishes without the evicted page"),
        State->AdvanceStreamGroupPublication(Restarted, Group, FPlatformTime::Seconds() + 1.0)
        && Group.Displayed.IsEmpty() && Group.DisplayedGeometry.Tiles.IsEmpty());
    return true;
}
#endif

AVoxelClipmapActor::AVoxelClipmapActor() : Stream(MakePimpl<FClipmapStreamState>())
{
    PrimaryActorTick.bCanEverTick = true;
    PrimaryActorTick.TickGroup = TG_PostUpdateWork;
    // The material build commandlet must load these graphs after the startup root set closes.
    if (IsRunningCommandlet() && FParse::Param(FCommandLine::Get(), TEXT("ClipmapEditMaterials")))
    {
        return;
    }
    static ConstructorHelpers::FObjectFinderOptional<UMaterialInterface> Terrain(
        TEXT("/MinecraftVoxelClipmap/Materials/M_ClipmapTerrain.M_ClipmapTerrain"));
    static ConstructorHelpers::FObjectFinderOptional<UMaterialInterface> Edge(
        TEXT("/MinecraftVoxelClipmap/Materials/M_ClipmapTerrainEdge.M_ClipmapTerrainEdge"));
    static ConstructorHelpers::FObjectFinderOptional<UMaterialInterface> Water(
        TEXT("/MinecraftVoxelClipmap/Materials/M_ClipmapWater.M_ClipmapWater"));
    TerrainMaterial = Terrain.Get();
    TerrainEdgeMaterial = Edge.Get();
    WaterMaterial = Water.Get();
}

AVoxelClipmapActor::~AVoxelClipmapActor() = default;

void AVoxelClipmapActor::SetVoxelSource(TSharedPtr<IVoxelSource, ESPMode::ThreadSafe> InSource, uint64 WorldEpoch)
{
    check(IsInGameThread());
    Stream->Reset();
    Stream->Source = MoveTemp(InSource);
    Stream->SourceEpoch = WorldEpoch;
}

void AVoxelClipmapActor::SetExternalLodStream(TSharedPtr<FExternalLodStream, ESPMode::ThreadSafe> InStream,
    int64 ArenaBudgetBytes)
{
    check(IsInGameThread());
    Stream->External.Bind(MoveTemp(InStream), ArenaBudgetBytes,
        [this]() { Stream->Sun.Reset(); },
        [this]() { Stream->NativeDraw = {}; });
}

void AVoxelClipmapActor::SetExternalLodCoverageMaxVoxel(int32 MaxVoxel)
{
    check(IsInGameThread());
    Stream->External.SetCoverageMaxVoxel(MaxVoxel);
}

FExternalLodStatus AVoxelClipmapActor::GetExternalLodStatus() const
{
    if (!Stream->External.IsActive()) return {};
    FExternalLodStatus Result = Stream->External.Stream().GetStatus();
    const auto Render = Stream->External.Renderer().GetStatus();
    Result.CommittedSource = Render.CommittedSource;
    Result.CommittedEpoch = Render.CommittedEpoch;
    Result.AppliedRevision = Render.AppliedRevision;
    Result.BootstrapEpoch = Render.BootstrapEpoch;
    Result.BootstrapRevision = Render.BootstrapRevision;
    Result.BootstrapWaitingForDrawable = Render.BootstrapWaitingForDrawable;
    Result.DrawablePublicationEpoch = Render.DrawablePublicationEpoch;
    Result.DrawablePublicationRevision = Render.DrawablePublicationRevision;
    Result.DrawablePublicationRenderFrame = Render.DrawablePublicationRenderFrame;
    Result.ArenaBudgetBytes = Stream->External.ArenaBudgetBytes();
    Result.ArenaBytes = Render.ArenaBytes;
    Result.ArenaReservedBytes = Render.ArenaReservedBytes;
    Result.UploadBytes = Render.UploadBytes;
    Result.ResidentPages = Render.ResidentPages;
    Result.MaskedPages = Render.MaskedPages;
    Result.PendingPages += Render.PendingPages;
    Result.StagingPagesRemaining = Render.StagingPagesRemaining;
    Result.UploadFencesPending = Render.UploadFencesPending;
    Result.WaterQuads = Render.WaterQuads;
    Result.SlopedWaterQuads = Render.SlopedWaterQuads;
    Result.VoxyAtlasBytes = Render.VoxyAtlasBytes;
    Result.VoxyAtlasUploadBytes = Render.VoxyAtlasUploadBytes;
    Result.VoxyModelsUploaded = Render.VoxyModelsUploaded;
    Result.bVoxyAtlasError = Render.bVoxyAtlasError;
    Result.SolidQuads = Render.SolidQuads;
    Result.UnresolvedBlocks = Render.UnresolvedBlocks;
    Result.UnresolvedBiomes = Render.UnresolvedBiomes;
    Result.WaterBatches = Render.WaterBatches;
    Result.SolidBatches = Render.SolidBatches;
    Result.FirstGpuCommitMs = Render.FirstGpuCommitMs;
    Result.bMemoryPressure |= Render.bMemoryPressure;
    Result.Coverage = Render.Coverage;
    if (Result.Coverage.Epoch)
    {
        const bool bCurrent = Result.Coverage.WorldSerial == Result.WorldSerial && Result.Coverage.Epoch == Result.Epoch
            && Result.CommittedSource == Result.Source
            && !Stream->LoadedColumns.IsDirty() && Result.Coverage.MaxVoxel == Stream->External.CoverageMaxVoxel()
            && Result.Coverage.CenterBlock == Stream->NativeDraw.Center * ChunkEdge;
        if (!bCurrent) Result.Coverage = {};
    }
    return Result;
}

void AVoxelClipmapActor::QueueSavedColumns(TConstArrayView<FIntPoint> Chunks)
{
    check(IsInGameThread());
    if (!Stream->Source || !Stream->Source->SupportsPyramidCache()) return;
    FClipmapStreamState& State = *Stream;
    if (State.Incremental)
    {
        State.Incremental->QueueSavedColumns(Chunks);
        return;
    }
    const FIntRect Requested(State.RequestedCenter - FIntPoint(State.NextBuild.Radius),
        State.RequestedCenter + FIntPoint(State.NextBuild.Radius));
    bool bTouchesWork = false;
    const uint64 Revision = ++State.SavedRevision;
    for (const FIntPoint Chunk : Chunks)
    {
        State.PendingSavedColumns.Add(Chunk, Revision);
        bTouchesWork |= Requested.Contains(Chunk) || State.BuildingSavedColumns.Contains(Chunk);
    }
    if (State.NextBuild.bPyramidCache && bTouchesWork)
    {
        State.bBuildBlocked = false;
        // The initial layout can provide a coherent earlier snapshot. New saves stay pending and
        // hold the strict capture barrier until they have been applied.
        if (State.Status.CommittedLayouts > 0)
        {
            if (State.Cancellation) State.Cancellation->Store(true);
            if (State.bLayoutPending) State.AbandonLayout();
        }
    }
}

void AVoxelClipmapActor::EnableLoadedChunkMask()
{
    check(IsInGameThread() && !Stream->Source);
    Stream->LoadedColumns.Enable();
}

UTexture* AVoxelClipmapActor::GetWaterHandoffMask(FLinearColor& Info) const
{
    check(IsInGameThread());
    Info = FLinearColor::Transparent;
    const FClipmapDrawLayout& Draw = Stream->External.IsActive() ? Stream->NativeDraw : Stream->ActiveDraw;
    if (IsHidden() || !Stream->LoadedColumns.IsEnabled() || !Stream->NearTexture.Get() || !Draw.Water ||
        !Stream->NearMask.Matches(Draw.Center, Draw.MinY) || Stream->NearTexture.Get()->GetSizeX() != 2 * Draw.Radius)
    {
        return nullptr;
    }
    const FIntPoint Origin = (Draw.Center - FIntPoint(Draw.Radius)) * ChunkEdge;
    Info = FLinearColor(float(Origin.X), float(Origin.Y), float(Draw.MinY), float(2 * Draw.Radius));
    return Stream->NearTexture.Get();
}

void AVoxelClipmapActor::SetRenderRadius(int32 Radius)
{
    check(IsInGameThread() && !Stream->Source);
    Stream->DesiredBuild.Radius = NormalizeRadius(Radius);
    Stream->NextBuild = Stream->DesiredBuild;
}

void AVoxelClipmapActor::SetStreamingSettings(const FStreamingSettings& Settings)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    FBuildSettings Build = Settings.Build;
    Build.Backend = State.DesiredBuild.Backend;
    Build.bPyramidCache = State.DesiredBuild.bPyramidCache;
    const bool bNewLayout = !State.DesiredBuild.SameGeometry(Build);
    const bool bNewParseBudget = State.DesiredBuild.ParseWorkers != Settings.Build.ParseWorkers;
    State.DesiredBuild = Build;
    if (MaxTilesPerFrame != Settings.TilesPerFrame || State.UploadKiBPerFrame != Settings.UploadKiBPerFrame)
    {
        State.Status.PeakUploadsPerFrame = 0;
        State.Status.PeakUploadBytesPerFrame = 0;
    }
    MaxTilesPerFrame = Settings.TilesPerFrame;
    State.UploadKiBPerFrame = Settings.UploadKiBPerFrame;
    if (bNewLayout)
    {
        State.NextBuild = State.DesiredBuild;
        State.bGeometryDirty = true;
        State.bBuildBlocked = false;
        State.PlanningFlags = State.AttemptFlags = ELodFallbackFlags::None;
        State.LodStatus.StagingMemoryBytes = 0;
        State.LodStatus.Source = {};
        State.RetryAfter = 0.0;
        State.AbandonLayout();
    }
    State.NextBuild.ParseWorkers = Settings.Build.ParseWorkers;
    State.NextBuild.bQueueWhenBusy = Settings.Build.bQueueWhenBusy;
    if ((bNewLayout || bNewParseBudget) && State.Cancellation)
    {
        State.Cancellation->Store(true);
    }
}

void AVoxelClipmapActor::SetLayoutLocked(bool bLocked)
{
    check(IsInGameThread());
    Stream->LodStatus.bLayoutLocked = bLocked;
}

bool AVoxelClipmapActor::IsLayoutLocked() const
{
    return Stream->LodStatus.bLayoutLocked;
}

FLodLayoutStatus AVoxelClipmapActor::GetLodLayoutStatus() const
{
    check(IsInGameThread());
    FLodLayoutStatus Status = Stream->LodStatus;
    Status.EffectiveBuild = Stream->NextBuild;
    Status.FallbackFlags = Stream->PlanningFlags | Stream->AttemptFlags | Stream->CommittedFlags;
    if (const FClipmapArena* Arena = Stream->DisplayResources.Active() ? Stream->DisplayResources.Active().Get() : Stream->DisplayResources.Prepared().Get())
    {
        Status.Packed.ArenaUsedBytes = Arena->GetUsedBytes();
        Status.Packed.ArenaReservedBytes = Arena->GetReservedBytes();
        Status.Packed.ArenaFragmentation = Arena->GetFragmentation();
        Status.Packed.StagingReservedBytes = ClipmapStagingBytes;
        Status.Packed.StagingPeakInFlightBytes = Arena->GetPeakStagingBytes();
        TArray<FClipmapRingViewStats, TInlineAllocator<MaxLevelCount>> Views;
        uint64 Frame = 0;
        for (const UClipmapRingComponent* Ring : Stream->DisplayResources.RingView())
        {
            Frame = FMath::Max(Frame, Views.Add_GetRef(Ring->GetViewStats()).Frame);
        }
        if (Frame > 0 && GFrameCounter - Frame <= 8)
        {
            for (const auto& View : Views)
            {
                if (View.Frame != Frame) continue;
                Status.Packed.ViewVisibleSubBricks += View.Bricks;
                Status.Packed.ViewVisibleQuads += View.Quads;
                Status.Packed.HzbCulledTiles += View.HzbCulledTiles;
                Status.Packed.RingBatches += View.Batches;
            }
        }
    }
    return Status;
}

void AVoxelClipmapActor::SetLoadedChunks(const TSet<FIntPoint>& Chunks)
{
    check(IsInGameThread());
    TMap<FIntPoint, uint32> SectionMasks;
    SectionMasks.Reserve(Chunks.Num());
    for (FIntPoint Chunk : Chunks)
    {
        SectionMasks.Add(Chunk, 0xFFFFFFFFu);
    }
    SetLoadedChunkSections(SectionMasks);
}

void AVoxelClipmapActor::ApplyLoadedChunkChanges(const TMap<FIntPoint, bool>& Changes)
{
    check(IsInGameThread());
    if (Changes.IsEmpty()) return;
    TMap<FIntPoint, uint32> SectionChanges;
    SectionChanges.Reserve(Changes.Num());
    for (const auto& Pair : Changes)
    {
        SectionChanges.Add(Pair.Key, Pair.Value ? 0xFFFFFFFFu : 0u);
    }
    ApplyLoadedChunkSectionChanges(SectionChanges);
}

void AVoxelClipmapActor::SetLoadedChunkSections(const TMap<FIntPoint, uint32>& ColumnSectionMasks)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    if (State.LoadedColumns.Replace(ColumnSectionMasks, State.NearMask,
        [&]() { return State.Incremental || State.External.IsActive(); }))
    {
        State.UpdateLoadedChunkBounds();
    }
}

void AVoxelClipmapActor::ApplyLoadedChunkSectionChanges(const TMap<FIntPoint, uint32>& Changes)
{
    check(IsInGameThread());
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_ApplyNearMaskDeltaGT);
    if (Changes.IsEmpty()) return;
    FClipmapStreamState& State = *Stream;
    if (State.LoadedColumns.ApplyChanges(Changes, State.NearMask,
        [&]() { return State.Incremental || State.External.IsActive(); }))
    {
        State.UpdateLoadedChunkBounds();
    }
}

void AVoxelClipmapActor::SetNightLighting(float BlockLightEnergy, const FLinearColor& MoonIlluminance,
    const FLinearColor& MoonDirection)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    const auto Changes = State.MaterialInputs.SetNight(BlockLightEnergy, MoonIlluminance, MoonDirection);
    if (!Changes.Any()) return;

    TArray<UMaterialInstanceDynamic*, TInlineAllocator<8>> Materials;
    for (const FClipmapDrawLayout* Draw : {&State.ActiveDraw, &State.PreparedDraw, &State.NativeDraw})
    {
        for (UMaterialInstanceDynamic* Material : Draw->SolidMaterials())
        {
            if (Material) Materials.AddUnique(Material);
        }
    }
    for (UMaterialInstanceDynamic* Material : Materials)
        State.ApplyNightLighting(*Material, Changes.bEnergy, Changes.bMoon, Changes.bDirection);
}

void AVoxelClipmapActor::SetEndKeyLighting(const FLinearColor& DirectionAndIlluminance, const FLinearColor& Color)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    if (!State.MaterialInputs.SetEnd(DirectionAndIlluminance, Color)) return;
    for (const FClipmapDrawLayout* Draw : {&State.ActiveDraw, &State.PreparedDraw, &State.NativeDraw})
    {
        for (UMaterialInstanceDynamic* Material : Draw->SolidMaterials())
        {
            if (Material) State.ApplyEndKeyLighting(*Material);
        }
    }
}

void AVoxelClipmapActor::SetWaterSimulationTextures(UTexture* DerivativesTex, UTexture* SlopeMomentsTex,
    float Ready, float WindStrength, float WaterP2, float ReflectionHaze, float Rain, FVector2f OpticalScale,
    UMaterialInstanceDynamic* NearWater, UTexture* BoundaryTint, const FLinearColor& BoundaryInfo,
    const FLinearColor& BoundaryBounds)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    State.MaterialInputs.SetWater(DerivativesTex, SlopeMomentsTex, Ready, WindStrength, WaterP2, ReflectionHaze,
        Rain, OpticalScale, NearWater, BoundaryTint, BoundaryInfo, BoundaryBounds);
    State.ApplyWaterSimParameters(State.ActiveDraw);
    State.ApplyWaterSimParameters(State.PreparedDraw);
    State.ApplyWaterSimParameters(State.NativeDraw);
}

void AVoxelClipmapActor::RefreshMaterialLut(TConstArrayView<MinecraftAnvil::FCanonicalBlockVisualProps> DynamicProps)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    State.MaterialInputs.SetDynamicProps(DynamicProps);
    if (State.DisplayResources.Active()) State.DisplayResources.Active()->UpdateMaterialLut(State.MaterialInputs.DynamicProps());
    if (State.DisplayResources.Prepared() && State.DisplayResources.Prepared() != State.DisplayResources.Active())
        State.DisplayResources.Prepared()->UpdateMaterialLut(State.MaterialInputs.DynamicProps());
}

void AVoxelClipmapActor::SetRing0TextureAtlas(UTexture2DArray* AtlasArray,
    TConstArrayView<FClipmapRing0FaceLutGpu> FaceLut, UTexture* SourceRects)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    State.MaterialInputs.SetAtlas(AtlasArray, FaceLut, SourceRects);
    if (State.DisplayResources.Active())
    {
        State.DisplayResources.Active()->UpdateRing0FaceLut(State.MaterialInputs.FaceLut());
    }
    if (State.DisplayResources.Prepared() && State.DisplayResources.Prepared() != State.DisplayResources.Active())
    {
        State.DisplayResources.Prepared()->UpdateRing0FaceLut(State.MaterialInputs.FaceLut());
    }
    State.ApplyRing0AtlasParameters(State.ActiveDraw);
    State.ApplyRing0AtlasParameters(State.PreparedDraw);
    State.ApplyRing0AtlasParameters(State.NativeDraw);
    State.External.Renderer().SetFaceLut(State.MaterialInputs.FaceLut());
}

void AVoxelClipmapActor::SetWaterbedLighting(const UMaterialInstanceDynamic* NearSolid)
{
    check(IsInGameThread());
    const bool bEnabled = NearSolid && CVarClipmapWaterbedLighting.GetValueOnGameThread() != 0;
    const FClipmapStreamState& State = *Stream;
    const FClipmapDrawLayout& Draw = State.External.IsActive() ? State.NativeDraw : State.ActiveDraw;
    TArray<UMaterialInstanceDynamic*, TInlineAllocator<8>> Materials;
    for (const FClipmapDrawLayout* Layout : {&Draw, State.External.IsActive() ? nullptr : &State.PreparedDraw})
    {
        if (!Layout) continue;
        for (UMaterialInstanceDynamic* Material : {Layout->Terrain.Get(), Layout->Edge.Get()})
        {
            if (Material) Materials.AddUnique(Material);
        }
        for (UMaterialInstanceDynamic* Material : Layout->VoxyMaterials) Materials.AddUnique(Material);
    }
    for (UMaterialInstanceDynamic* Material : Materials)
        Material->SetScalarParameterValue(TEXT("ClipmapWaterbedLighting"), bEnabled ? 1.0f : 0.0f);
    if (!bEnabled || Materials.IsEmpty()) return;

    static const FName Scalars[] = {TEXT("TerrainFilter"), TEXT("OverworldSkyOcclusion"), TEXT("FallbackBlockFill"),
        TEXT("EmissiveBase"), TEXT("EmissiveDayBoost")};
    static const FName Vectors[] = {TEXT("AtlasDimensions"), TEXT("FallbackSkyFill"), TEXT("AmbientFloor")};
    static const FName Textures[] = {TEXT("VoxelAtlas"), TEXT("NormalAtlas"), TEXT("PbrAtlas"), TEXT("LightingLodVolume")};
    for (const FName Name : Scalars)
    {
        float Value;
        if (NearSolid->GetScalarParameterValue(FMaterialParameterInfo(Name), Value))
            for (UMaterialInstanceDynamic* Material : Materials) Material->SetScalarParameterValue(Name, Value);
    }
    for (const FName Name : Vectors)
    {
        FLinearColor Value;
        if (NearSolid->GetVectorParameterValue(FMaterialParameterInfo(Name), Value))
            for (UMaterialInstanceDynamic* Material : Materials) Material->SetVectorParameterValue(Name, Value);
    }
    for (const FName Name : Textures)
    {
        UTexture* Value = nullptr;
        if (NearSolid->GetTextureParameterValue(FMaterialParameterInfo(Name), Value) && Value)
            for (UMaterialInstanceDynamic* Material : Materials) Material->SetTextureParameterValue(Name, Value);
    }
}

void AVoxelClipmapActor::SetAllLodTextures(bool bEnabled)
{
    check(IsInGameThread());
    FClipmapStreamState& State = *Stream;
    if (!State.MaterialInputs.SetAllLodTextures(bEnabled)) return;
    State.ApplyRing0AtlasParameters(State.ActiveDraw);
    State.ApplyRing0AtlasParameters(State.PreparedDraw);
}

void FClipmapStreamState::UpdateLoadedChunkBounds()
{
    UpdateRefreshedColumnMask();
    LoadedColumns.RebuildBounds();
}

int32 AVoxelClipmapActor::GetFullyMaskedTileCount() const
{
    check(IsInGameThread());
    return Stream->FullyMaskedTileCount + Stream->FullyMaskedPackedTiles;
}

FStreamingStatus AVoxelClipmapActor::GetStreamingStatus() const
{
    check(IsInGameThread());
    FStreamingStatus Status = Stream->Status;
    Status.VisibleTiles = Stream->LegacyTiles.ActiveView().Num() + Stream->LegacyTiles.PackedActiveView().Num()
        + (Status.CommittedLayouts == 0 && !Stream->LoadedColumns.IsEnabled() ? Stream->LegacyTiles.StagedView().Num() : 0);
    Status.StagedTiles = Stream->LegacyTiles.StagedView().Num()
        + (Stream->PreparedBuild.Backend == EClipmapBackend::PackedArena && Stream->bLayoutPending ? Stream->Cursor : 0);
    Status.PendingUploads = Stream->bLayoutPending ? Stream->Waiting.Num() - Stream->Cursor : 0;
    Status.RetiringTiles = Stream->LegacyTiles.RetiringView().Num() + (Stream->DisplayResources.Active() ? Stream->DisplayResources.Active()->GetRetiringTiles() : 0);
    Status.bBuilding = Stream->BuildFuture.IsValid();
    Status.bSavedTerrainPending = Stream->HasSavedTerrainInLayout();
    if (Stream->Incremental)
    {
        Status.VisibleTiles = Stream->StreamVisibleTiles;
        Status.StagedTiles = Stream->CountStreamSubmitted();
        Status.PendingUploads = Stream->Incremental->NumReady();
        Status.bBuilding = !Stream->bStreamFinalCommitted;
        Status.bSavedTerrainPending = Stream->Incremental->HasPendingSaves() || Stream->bStreamRefreshPending;
    }
    return Status;
}

FGeometryStatus AVoxelClipmapActor::GetGeometryStatus() const
{
    check(IsInGameThread());
    FGeometryStatus Geometry;
    Geometry.Source = Stream->SourceStats;
    if (Stream->DisplayResources.Active())
    {
        Geometry.ResidentBufferBytes += Stream->DisplayResources.Active()->GetUsedBytes();
        Geometry.ActiveBufferBytes += Stream->DisplayResources.Active()->GetSharedGeometryBytes();
        const auto AddActiveRanges = [&Geometry](const auto& Map)
        {
            for (const auto& Pair : Map)
            {
                const auto& Allocation = Pair.Value.Allocation;
                Geometry.ActiveBufferBytes += Allocation.QuadBytes.Size
                    + int64(Allocation.BrickIndices.Size) * sizeof(FPackedClipmapBrickGpu);
            }
        };
        if (Stream->Incremental) AddActiveRanges(Stream->Residency.View());
        else AddActiveRanges(Stream->LegacyTiles.PackedActiveView());
        Geometry.ActiveTriangles += Stream->LodStatus.Packed.ResidentQuads * 2;
    }
    if (Stream->DisplayResources.Prepared() && Stream->DisplayResources.Prepared() != Stream->DisplayResources.Active())
    {
        Geometry.ResidentBufferBytes += Stream->DisplayResources.Prepared()->GetUsedBytes();
    }
    const auto Add = [&](const UClipmapTileComponent& Tile, bool bActive)
    {
        const int64 Bytes = Tile.GetBufferBytes();
        Geometry.ResidentBufferBytes += Bytes;
        if (bActive)
        {
            Geometry.ActiveTriangles += Tile.GetTriangleCount();
            Geometry.ActiveBufferBytes += Bytes;
        }
    };
    for (const auto& Tile : Stream->LegacyTiles.ActiveView())
    {
        Add(*Tile.Value.Component, true);
    }
    for (const auto& Tile : Stream->LegacyTiles.StagedView())
    {
        Add(*Tile.Value.Component, Stream->Status.CommittedLayouts == 0 && !Stream->LoadedColumns.IsEnabled());
    }
    for (const UClipmapTileComponent* Tile : Stream->LegacyTiles.RetiringView())
    {
        Add(*Tile, false);
    }
    return Geometry;
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GClipmapStats(TEXT("mcue.Clipmap.Stats"),
    TEXT("Show active clipmap tiles, triangles and vertex/index buffer memory in this world."),
    FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda(
        [](const TArray<FString>&, UWorld* World, FOutputDevice& Output)
        {
            if (!World)
            {
                return;
            }
            int32 Tiles = 0, Staged = 0, Retiring = 0, Masked = 0, MaskedTiles = 0;
            int64 Triangles = 0, ActiveBytes = 0, ResidentBytes = 0, PeakBytes = 0;
            FSourceStats Source;
            for (TActorIterator<AVoxelClipmapActor> It(World); It; ++It)
            {
                const FStreamingStatus Status = It->GetStreamingStatus();
                const FGeometryStatus Geometry = It->GetGeometryStatus();
                Tiles += Status.VisibleTiles;
                Staged += Status.StagedTiles;
                Retiring += Status.RetiringTiles;
                Masked += Status.MaskedChunks;
                MaskedTiles += It->GetFullyMaskedTileCount();
                Source.ParsedChunks += Geometry.Source.ParsedChunks;
                Source.CachedChunks += Geometry.Source.CachedChunks;
                Source.MissingChunks += Geometry.Source.MissingChunks;
                Source.SkippedChunks += Geometry.Source.SkippedChunks;
                Source.CacheWriteFailures += Geometry.Source.CacheWriteFailures;
                Source.CacheBytes += Geometry.Source.CacheBytes;
                Source.ParseMs += Geometry.Source.ParseMs;
                Triangles += Geometry.ActiveTriangles;
                ActiveBytes += Geometry.ActiveBufferBytes;
                ResidentBytes += Geometry.ResidentBufferBytes;
                PeakBytes = FMath::Max(PeakBytes, Status.PeakUploadBytesPerFrame);
            }
            constexpr double MiB = 1024.0 * 1024.0;
            Output.Logf(TEXT("Clipmap active_tiles=%d triangles=%lld geometry_vram=%.2f MiB (%lld B active, %lld B resident) "
                "staged=%d retiring=%d masked_chunks=%d fully_masked_tiles=%d peak_actor_upload=%.1f KiB/frame "
                "mca_parse_ms=%.2f parsed=%d cached=%d missing=%d skipped=%d cache_mib=%.2f cache_write_errors=%d"),
                Tiles, Triangles, ResidentBytes / MiB, ActiveBytes, ResidentBytes, Staged, Retiring, Masked, MaskedTiles, PeakBytes / 1024.0,
                Source.ParseMs, Source.ParsedChunks, Source.CachedChunks, Source.MissingChunks, Source.SkippedChunks,
                Source.CacheBytes / MiB, Source.CacheWriteFailures);
        }));

void AVoxelClipmapActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    SetExternalLodStream(nullptr, 0);
    SetVoxelSource(nullptr);
    Stream->MaterialInputs.ResetAssets();
    Super::EndPlay(EndPlayReason);
}

void AVoxelClipmapActor::Tick(float DeltaSeconds)
{
    Super::Tick(DeltaSeconds);
    UWorld* World = GetWorld();
    if ((!Stream->Source && !Stream->External.IsActive()) || !World->Scene || !MinecraftVoxelClipmap::SupportsBuiltinClipmap(World->Scene->GetShaderPlatform()))
    {
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_StreamTick);
    FClipmapStreamState& State = *Stream;
    if (State.UploadFrame != GFrameCounter)
    {
        State.UploadFrame = GFrameCounter;
        State.Status.UploadedThisFrame = 0;
        State.UploadedBytesThisFrame = 0;
    }
    State.RetireTiles();
    State.DisplayResources.Pump();
    const FClipmapDrawLayout& CurrentDraw = State.Status.CommittedLayouts || State.Incremental
        ? State.ActiveDraw : State.PreparedDraw;
    const bool bMaskUpdated = State.UploadChunkMask(CurrentDraw);
    if (bMaskUpdated)
    {
        State.HideFullyMaskedTiles();
    }

    FVector Camera;
    if (IsValid(CameraTarget))
    {
        Camera = CameraTarget->GetActorLocation();
    }
    else
    {
        const APlayerController* Player = World->GetFirstPlayerController();
        if (!Player || !Player->PlayerCameraManager)
        {
            return;
        }
        Camera = Player->PlayerCameraManager->GetCameraLocation();
    }
    constexpr double MaxCenter = MAX_int32 / ChunkEdge - 2 * MaxRadiusChunks - 1;
    const double X = -Camera.Y / ChunkCm, Z = Camera.X / ChunkCm;
    if (!FMath::IsFinite(X) || !FMath::IsFinite(Z) || !FMath::IsFinite(Camera.Z)
        || FMath::Abs(X) > MaxCenter || FMath::Abs(Z) > MaxCenter)
    {
        return;
    }
    const FIntPoint CameraChunk(FMath::FloorToInt32(X), FMath::FloorToInt32(Z));
    if (State.External.IsActive())
    {
        if (!State.LodStatus.bLayoutLocked) State.TickNativeLod(*this, CameraChunk);
        State.TickSun();
        return;
    }
    State.TickSun();
    if (bMaskUpdated) State.RefreshActiveMaterials();
    if (State.LodStatus.bLayoutLocked) return;
    State.UpdateOptions();
    const double Now = FPlatformTime::Seconds();
    const bool bIncremental = GetRequestedIncrementalStreaming() && State.DesiredBuild.bPyramidCache
        && State.DesiredBuild.Backend == EClipmapBackend::PackedArena;
    if (State.TickIncremental(*this, bIncremental, CameraChunk, Camera, Now, DeltaSeconds)) return;
    if (State.bBuildBlocked)
    {
        if (ChunkDistance(CameraChunk, State.BlockedCenter) < RecenterChunks) return;
        State.bBuildBlocked = false;
        State.NextBuild = State.DesiredBuild;
        State.PlanningFlags = State.AttemptFlags = ELodFallbackFlags::None;
        State.LodStatus.StagingMemoryBytes = 0;
        State.LodStatus.Source = {};
    }
    if (State.BuildFuture.IsValid())
    {
        if (ChunkDistance(CameraChunk, State.RequestedCenter) >= State.NextBuild.Radius)
        {
            State.Cancellation->Store(true);
        }
        if (!State.BuildFuture.IsReady())
        {
            return;
        }
        if (!State.Cancellation->Load() && State.NextBuild.Backend == EClipmapBackend::PackedArena
            && State.DisplayResources.Prepared() && State.DisplayResources.Prepared()->GetRetiringTiles())
        {
            return; // Submitted ranges can be reused once the in-flight GPU fence passes.
        }
        FBuildResult Built = State.BuildFuture.Consume();
        const bool bCancelled = State.Cancellation->Load();
        State.Cancellation.Reset();
        if (!bCancelled && Built.bLocalRefresh)
        {
            State.LodStatus.LastRefreshSource = Built.Stats.Source;
            if (!Built.Error.IsEmpty())
            {
                State.AttemptFlags |= Built.FallbackFlags;
                State.RetryAfter = Now + 0.5;
                UE_LOG(LogVoxelClipmap, Warning, TEXT("Clipmap saved columns refresh deferred: %s"), *Built.Error);
            }
            else if (Built.bNeedsFullBuild)
            {
                State.AcknowledgeSavedColumns();
                State.bGeometryDirty = true; // A coverage change needs a new edge-distance texture.
            }
            else if (!State.PrepareRefresh(MoveTemp(Built), Camera, *this))
            {
                State.AttemptFlags |= ELodFallbackFlags::MemoryBudgetExceeded;
                State.RetryAfter = Now + 0.5;
            }
        }
        else if (!bCancelled)
        {
            constexpr auto BudgetFlags = ELodFallbackFlags::MemoryBudgetExceeded | ELodFallbackFlags::TileCapExceeded;
            State.PlanningFlags |= Built.FallbackFlags & BudgetFlags;
            State.AttemptFlags = Built.FallbackFlags & ~BudgetFlags;
            State.LodStatus.StagingMemoryBytes = FMath::Max(State.LodStatus.StagingMemoryBytes, Built.Stats.StagingMemoryBytes);
            State.LodStatus.Source = Built.Stats.Source;
            if (Built.Settings.bPyramidCache && State.Source->SupportsPyramidCache())
            {
                const FSourceStats& S = Built.Stats.Source;
                UE_LOG(LogVoxelClipmap, Display, TEXT("Voxel pyramid build: layout_hit=%d regions=%d cold_regions=%d patched_regions=%d cached_columns=%d parsed_columns=%d missing=%d skipped=%d deferred=%d mca_decompressions=%d read_bricks=%d baked_bricks=%d bytes_written=%lld header_ms=%.2f parse_ms=%.2f mip_ms=%.2f brick_read_ms=%.2f write_ms=%.2f mesh_ms=%.2f snapshot_read_ms=%.2f snapshot_write_ms=%.2f worker_ms=%.2f"),
                    int32(Built.bLayoutCacheHit), S.PyramidRegions, S.PyramidRegionsBuilt, S.PyramidRegionsPatched,
                    S.CachedChunks, S.ParsedChunks, S.MissingChunks, S.SkippedChunks, S.DeferredColumns, S.McaDecompressions,
                    S.PyramidBricksRead, S.PyramidBricksBaked, S.CacheBytes, S.HeaderMs, S.ParseMs, S.MipMs,
                    S.PyramidReadMs, S.PyramidWriteMs, Built.Stats.MeshingMs, Built.Stats.SnapshotReadMs,
                    Built.Stats.SnapshotWriteMs, Built.Stats.WorkerMs);
            }
            if (Built.Settings.bLimitLayoutMemory && Built.Stats.StagingMemoryBytes > 0)
            {
                const FStagingMemoryUsage& M = Built.Stats.StagingAtPeak;
                UE_LOG(LogVoxelClipmap, Display, TEXT("Clipmap CPU staging: radius=%d density=%d max_voxel=%d candidates=%d mesh_tiles=%d peak=%lld working_peak=%lld result_peak=%lld result_final=%lld at_peak_candidate=%lld sampling_scratch=%lld materials=%lld occupancy=%lld coverage=%lld meshing_scratch=%lld quads=%lld seam=%lld result_metadata=%lld result_buffer=%lld"),
                    Built.Settings.Radius, Built.Settings.DensityPercent, Built.Settings.MaxVoxelSize, Built.Stats.TileCount,
                    Built.Stats.NonEmptyTiles, Built.Stats.StagingMemoryBytes, Built.Stats.PeakWorkingBytes, Built.Stats.PeakResultBytes,
                    Built.Stats.AllocatedMeshBytes, M.CandidateBytes, M.SamplingScratchBytes, M.TileMaterialBytes,
                    M.TileOccupancyBytes, M.CoverageBytes, M.MeshingScratchBytes, M.QuadBytes, M.SeamBytes,
                    M.ResultMetadataBytes, M.ResultBufferBytes);
            }
            if (EnumHasAnyFlags(Built.FallbackFlags, BudgetFlags) && !Built.Error.IsEmpty())
            {
                State.RetryAtLowerDetail(Built.Settings, *Built.Error);
            }
            else if (Built.Error.IsEmpty())
            {
                if (!State.NextBuild.SameGeometry(Built.Settings))
                {
                    UE_LOG(LogVoxelClipmap, Warning,
                        TEXT("Clipmap build settings adjusted: cap=%d requested_radius=%d effective_radius=%d density=%d max_voxel=%d."),
                        Built.Settings.CandidateTileLimit, State.DesiredBuild.Radius, Built.Settings.Radius,
                        Built.Settings.DensityPercent, Built.Settings.MaxVoxelSize);
                    State.NextBuild = Built.Settings;
                }
                const FBuildSettings Attempt = Built.Settings;
                if (!State.Prepare(MoveTemp(Built), Camera, *this))
                {
                    State.PlanningFlags |= ELodFallbackFlags::MemoryBudgetExceeded;
                    const FString Issue = FString::Printf(TEXT("resident plus pending GPU buffers exceed %lld bytes"),
                        Attempt.MemoryBudgetBytes);
                    State.RetryAtLowerDetail(Attempt, *Issue);
                }
            }
            else
            {
                UE_LOG(LogVoxelClipmap, Warning, TEXT("Clipmap build failed: %s"), *Built.Error);
                if (State.NextBuild.Policy == ELodExecutionPolicy::StrictCaptureMode) State.BlockBuild();
                else State.RetryAfter = Now + 1.0;
            }
        }
        State.RequestedMaterials = {};
    }
    if (State.bBuildBlocked) return;
    if (State.bLayoutPending && ChunkDistance(CameraChunk, State.RequestedCenter) >= State.PreparedBuild.Radius)
    {
        State.AbandonLayout();
    }
    if (State.bLayoutPending)
    {
        State.UploadTiles(*this);
        if (State.Cursor == State.Waiting.Num()
            && (!(State.bRestoreCached || State.bRefreshPending) || State.DisplayResources.Prepared()->GetOutstandingStagingBytes() == 0))
        {
            State.Commit(*this);
        }
        return;
    }
    if (Now < State.RetryAfter)
    {
        return;
    }
    const bool bSameMaterials = State.ActiveDraw.Parents.Matches(*this);
    const bool bSavedColumns = State.NextBuild.bPyramidCache && State.Source->SupportsPyramidCache()
        && !State.PendingSavedColumns.IsEmpty();
    const bool bKeepLayout = !State.bGeometryDirty && State.Status.CommittedLayouts
        && ChunkDistance(CameraChunk, State.Status.CenterChunk) < RecenterChunks && bSameMaterials;
    if (bKeepLayout && !bSavedColumns)
    {
        return;
    }
    FClipmapMaterials Materials(*this);
    if (!Materials.IsUsable())
    {
        State.AttemptFlags |= ELodFallbackFlags::PlatformUnsupported;
        UE_LOG(LogVoxelClipmap, Warning, TEXT("Clipmap requires opaque terrain, a masked terrain edge, and Single Layer Water "
            "surface materials with Static Mesh usage and fixed positions. Terrain=%s edge=%s water=%s."),
            *GetNameSafe(Materials.Terrain.Get()), *GetNameSafe(Materials.Edge.Get()), *GetNameSafe(Materials.Water.Get()));
        State.RetryAfter = Now + 1.0;
        return;
    }
    if (!State.Visibility)
    {
        State.Visibility = FSceneViewExtensions::NewExtension<FClipmapVisibility>(World);
    }
#if UE_WITH_PSO_PRECACHING
    if (!bSameMaterials || State.LodStatus.CommittedBuild.Backend != State.NextBuild.Backend)
    {
        FVertexFactoryType* Factory = State.NextBuild.Backend == EClipmapBackend::PackedArena
            ? &FClipmapQuadVertexFactory::StaticType : &FClipmapVertexFactory::StaticType;
        FPSOPrecacheParams Params;
        Params.bStaticLighting = false;
        Params.bAffectDynamicIndirectLighting = false;
        Params.bCastShadow = bCastLod0DynamicShadows;
        TerrainMaterial->PrecachePSOs(Factory, Params);
        Params.bCastShadow = false;
        for (UMaterialInterface* Material : {Materials.Edge.Get(), Materials.Water.Get()})
        {
            if (Material)
            {
                Material->PrecachePSOs(Factory, Params);
            }
        }
    }
#endif
    const bool bPartial = bSavedColumns && bKeepLayout && State.DisplayResources.Active()
        && State.LodStatus.CommittedBuild.SameGeometry(State.NextBuild);
    State.RequestedCenter = bPartial ? State.Status.CenterChunk : CameraChunk;
    State.RequestedMaterials = MoveTemp(Materials);
    State.Cancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
    State.BuildingSavedColumns.Reset();
    TArray<FIntPoint> SavedColumns;
    if (bSavedColumns)
    {
        State.BuildingSavedColumns = State.PendingSavedColumns;
        State.BuildingSavedColumns.GenerateKeyArray(SavedColumns);
    }
    State.BuildFuture = IMinecraftVoxelClipmapModule::Get().BuildAsync(State.RequestedCenter, State.Source.ToSharedRef(),
        State.Cancellation, State.NextBuild, MoveTemp(SavedColumns), bPartial);
}
