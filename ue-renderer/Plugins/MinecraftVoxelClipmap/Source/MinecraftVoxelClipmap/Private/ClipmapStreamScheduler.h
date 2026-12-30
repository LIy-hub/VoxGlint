#pragma once

#include "ClipmapBuild.h"
#include "ClipmapHeightMorph.h"
#include "ClipmapSunOcclusion.h"
#include "HAL/PlatformTime.h"
#include "Templates/PimplPtr.h"

class FQueuedThreadPool;

namespace MinecraftVoxelClipmap
{
struct FClipmapPageKey
{
    FTileKey Tile;
    bool bCoarse = false;
    bool operator==(const FClipmapPageKey&) const = default;

    friend uint32 GetTypeHash(const FClipmapPageKey& Key)
    {
        return HashCombine(GetTypeHash(Key.Tile), uint32(Key.bCoarse));
    }
};

using FStreamGeneration = TSharedPtr<TAtomic<uint64>, ESPMode::ThreadSafe>;

struct FClipmapPageTicket
{
    FStreamGeneration Epoch, Slot, Revision;
    uint64 WorldEpoch = 0, SlotGeneration = 0, PageRevision = 0;
    int32 RingIndex = INDEX_NONE, SlotIndex = INDEX_NONE;
    FStreamGeneration Position;
    uint64 PositionGeneration = 0;

    bool IsCurrent() const
    {
        return Epoch && Epoch->Load() == WorldEpoch && Slot->Load() == SlotGeneration
            && Revision->Load() == PageRevision && (!Position || Position->Load() == PositionGeneration);
    }
};

class FToroidalRingPageTable
{
public:
    static int32 PositiveMod(int32 Coordinate, int32 Modulus);
    static int32 Snap(int32 Camera, int32 Step, int32 Previous, double Hysteresis);

    void Initialize(int32 InGridDim);
    int32 SetBounds(const FIntRect& InBounds, bool bAdvanceLeavingSlots = true);
    void Invalidate();
    int32 GetSlotIndex(FIntPoint Coordinate) const;
    FStreamGeneration GetSlot(FIntPoint Coordinate) const;
    FStreamGeneration ClaimSlot(FIntPoint Coordinate);
    const FIntRect& GetBounds() const { return Bounds; }

private:
    FIntRect Bounds{0, 0, 0, 0};
    int32 GridDim = 0;
    mutable TArray<FStreamGeneration> Slots;
    TArray<FIntPoint> Occupants;
};

struct FClipmapStreamPlan
{
    // Publication identity. Neither field participates in tile content stamps.
    uint64 Revision = 0, PositionGeneration = 0;
    FIntRect Requested{0, 0, 0, 0};
    FIntRect Bands[LevelCount]{};
    int32 OuterLod = 0, FirstLod = 0, MinY = MinBlockY, Height = MaxBlockY - MinBlockY;
    bool bSaveWater = false;
    bool bHasSky = false;

    FIntRect GetCrop(const FTileKey& Key) const;
    TOptional<FTileKey> Find(const FIntVector& World) const;
    bool Includes(const FTileKey& Key) const;
    uint64 GetContext(const FTileKey& Key) const;
    void GetDependencies(const FTileKey& Key, TArray<FTileKey, TInlineAllocator<64>>& Out) const;
};

using FClipmapStreamPlanRef = TSharedPtr<const FClipmapStreamPlan, ESPMode::ThreadSafe>;

// Immutable once sent. The layout specifies scale and crop, the bits specify
// which geometry actually reached this bucket during progressive loading.
class FClipmapStreamPublication
{
public:
    using FPtr = TSharedPtr<const FClipmapStreamPublication, ESPMode::ThreadSafe>;
    FClipmapStreamPublication(FClipmapStreamPlanRef InPlan, FIntPoint InRegion);
    void Add(const FTileKey& Key);
    bool Contains(const FTileKey& Key) const;
    int8 DirectChange(const FTileKey& Key) const;
    const FClipmapStreamPlanRef Plan;
    const FIntPoint Region;

private:
    int32 Index(const FTileKey& Key) const;
    int32 Offsets[LevelCount]{};
    int32 ParentOffset = 0;
    TBitArray<> Bits;
};

struct FClipmapStreamView
{
    FVector Position = FVector::ZeroVector; // Minecraft block coordinates.
    FVector Direction = FVector::ForwardVector;
    FVector Right = FVector(0.0, 0.0, 1.0);
    FVector Up = FVector(0.0, 1.0, 0.0);
    FVector Velocity = FVector::ZeroVector;
    int32 MinY = MinBlockY;
    double TanHorizontalHalfFov = 1.0;
    double TanVerticalHalfFov = 9.0 / 16.0;
};

struct FClipmapBandSelection
{
    FIntPoint Centers[LevelCount]{};
    FIntRect Bands[LevelCount]{};
    FIntPoint JoinAnchor = FIntPoint::ZeroValue;
    int32 BasePages = 0, SelectedPages = 0;
    uint32 Refined = 0;
    // A missing viewport (startup or headless) leaves the selected preset intact.
    static double FocalPixels(FIntPoint Viewport, double TanHorizontalHalfFov, double TanVerticalHalfFov);
    static int32 GridDimension(TConstArrayView<int32> Radii, int32 Lod);
    bool Update(TConstArrayView<int32> Radii, const FBuildSettings& Settings, int32 Height,
        FIntPoint CameraChunk, double Hysteresis, bool bReset, double Focal, int64 UsedBytes);
};

bool IsClipmapPageInView(const FTileKey& Key, const FClipmapStreamView& View);
double ScoreClipmapPage(const FClipmapPageKey& Key, const FClipmapStreamView& View, bool bBootstrap);
double ScoreClipmapPageBounds(const FBox& Bounds, const FClipmapStreamView& View, bool bBootstrapCoarse);

struct FClipmapPressure
{
    enum class EDecision : uint8 { None, Reduce, Restore, Reject };
    EDecision Observe(double Now, bool bPressure, bool bHeadroom, ELodExecutionPolicy Policy);

    double PressureSince = -1.0, HeadroomSince = -1.0;
};

struct FClipmapStreamCoverage
{
    FIntRect Requested{0, 0, 0, 0};
    TArray<uint8> Distance;
    TMap<FIntPoint, int32> AvailableColumns;
    int32 InnerChunks = 0;
    FSourceStats Source;
};

struct FClipmapStreamReady
{
    FClipmapPageKey Key;
    FClipmapPageTicket Ticket;
    FTileMesh Mesh;
    FClipmapHeightMask::FPtr HeightMask;
    FClipmapSunTile::FPtr SunTile;
    uint64 ContentStamp = 0;
    bool bSameContent = false;

    int64 GetAllocatedSize() const
    {
        return (Mesh.Packed ? Mesh.Packed->GetAllocatedSize() + sizeof(FPackedTileMesh) : 0)
            + (HeightMask ? HeightMask->Words.GetAllocatedSize() + sizeof(FClipmapHeightMask) : 0)
            + (SunTile ? SunTile->GetAllocatedSize() : 0);
    }
};

struct FClipmapStreamStatistics
{
    int64 StagingCurrent = 0, StagingPeak = 0;
    int64 Cancelled = 0, CacheHits = 0, Meshed = 0;
    int32 PendingIo = 0, PendingMesh = 0, PendingUpload = 0;
    int32 CoarsePages = 0, ReadyCoarsePages = 0, FinalPages = 0, ReadyFinalPages = 0;
    double TileReuseRate = 0.0;

    bool operator==(const FClipmapStreamStatistics&) const = default;
};

struct FClipmapStreamGroupPlan
{
    FClipmapStreamPlanRef Plan;
    TArray<FClipmapPageKey> Coarse, Final;
};

using FClipmapStreamGroupPlans = TMap<FIntPoint, FClipmapStreamGroupPlan>;

// Leave room for one bounded queue operation before the measured 0.5 ms limit.
inline constexpr double ClipmapScheduleBudgetSeconds = 0.0005;
inline constexpr double ClipmapScheduleYieldMarginSeconds = 0.000175;

class FClipmapStreamScheduler
{
public:
    FClipmapStreamScheduler(TSharedRef<IVoxelSource, ESPMode::ThreadSafe> Source, uint64 WorldEpoch,
        FBuildSettings InSettings);
    ~FClipmapStreamScheduler();

    static void StartWorkers(bool bProtectedScheduling, int32 MeshThreads);
    static void StopWorkers();
    static bool QueueExternalRead(TUniqueFunction<void()>&& Task);
    static bool QueueExternalMesh(TUniqueFunction<void()>&& Task);
    static int64 GetExternalStagingLimit();
    static int64 GetExternalStagingUsedBytes();
    static bool ReserveExternalStaging(int64 Bytes);
    static void ReleaseExternalStaging(int64 Bytes);
    bool SetCenter(FIntPoint CameraChunk, double Hysteresis, bool bTeleport, double Focal = 0, int64 UsedBytes = 0);
    void Tick(const FClipmapStreamView& View, double Now, double Deadline, int64 UploadStagingBytes,
        TFunctionRef<uint64(const FClipmapPageKey&)> RetainedContent);
    void QueueSavedColumns(TConstArrayView<FIntPoint> Columns);
    void Cancel();

    const FClipmapStreamPlan& GetFinalPlan() const;
    const FClipmapBandSelection& GetSelection() const;
    FIntPoint GetDrawCenter() const;
    uint64 GetPlanRevision() const;
    FIntPoint GetGroup(const FTileKey& Key) const;
    bool IsResident(const FClipmapPageKey& Key) const;
    bool IsFinalGroupReady(FIntPoint Group) const;
    bool CanPublishReplacement(FIntPoint Group) const;
    TOptional<FIntPoint> ReadyRefinement() const;
    void NoteGroupPublished(FIntPoint Group, const FClipmapStreamPublication::FPtr& Sent);
    bool HasCurrentPosition() const;
    bool IsPlanned(const FTileKey& Key) const;
    bool IsCoveragePending() const;
    bool IsPlanning() const;
    bool AreCoarsePagesReady() const;
    TOptional<FClipmapStreamGroupPlans> ConsumeGroupPlans();
    // Game-thread-only, bounded synchronous prefix drain. The display side
    // receives a read-only candidate and takes ownership only after admission.
    // Take requires an empty destination; no mutable queue element escapes.
    // No scheduler Tick/Cancel/ destruction while the drain is active.
    class FReadyDrain
    {
    public:
        FReadyDrain(const FReadyDrain&) = delete;
        FReadyDrain& operator=(const FReadyDrain&) = delete;
        FReadyDrain(FReadyDrain&&) = delete;
        FReadyDrain& operator=(FReadyDrain&&) = delete;
        ~FReadyDrain();

        bool HasNext() const;
        const FClipmapStreamReady& Peek() const;
        bool DiscardStale();
        void Take(FClipmapStreamReady& Out);
        void Finish();

    private:
        friend class FClipmapStreamScheduler;
        explicit FReadyDrain(FClipmapStreamScheduler& InOwner);
        FClipmapStreamScheduler& Owner;
        int32 Cursor = 0;
        int32 End = 0;
        bool bFinished = false;
    };
    FReadyDrain DrainReady();
    int32 NumReady() const;
    TOptional<FClipmapStreamCoverage> ConsumeCoverage();
    const FSourceStats& GetSourceStats() const;
    const FSourceStats& GetLastPatchStats() const;
    const FClipmapStreamStatistics& GetStats() const;
    int64 GetCurrentStagingBytes() const;
    bool HasPendingSaves() const;
    bool HasSourceFailure() const;
    bool HasFatalMemoryFailure() const;
    void MarkResident(const FClipmapStreamReady& Page, bool bGeometry);
    void MarkEvicted(const FClipmapPageKey& Key);

private:
#if WITH_DEV_AUTOMATION_TESTS
    friend class FClipmapColdHandoffTest;
    friend class FClipmapReadyDrainTest;
#endif
    struct FState;
    TPimplPtr<FState> State;
};
}
