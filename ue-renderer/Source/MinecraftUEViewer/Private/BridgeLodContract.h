#pragma once

#if PLATFORM_WINDOWS || PLATFORM_MAC
#include "ClipmapExternalLod.h"
#include "MinecraftVoxelClipmap.h"

struct FLodQuality
{
    int32 Radius = 0, Density = 0, MaxVoxel = 0;
    bool operator==(const FLodQuality&) const = default;

    static FLodQuality FromBuild(const MinecraftVoxelClipmap::FBuildSettings& Build)
    {
        return {Build.Radius, Build.DensityPercent, Build.MaxVoxelSize};
    }
};

struct FLodContractRequest
{
    uint32 WorldEpoch = 0;
    MinecraftVoxelClipmap::ELodExecutionPolicy Policy = MinecraftVoxelClipmap::ELodExecutionPolicy::GameMode;
    int32 NearRd = 0;
    FLodQuality Quality;
    uint8 Sources = 0;
    bool operator==(const FLodContractRequest&) const = default;
};

struct FLodClientNearState
{
    uint32 WorldEpoch = 0;
    int32 EffectiveRd = 0, ClientOptionRd = 0, ServerRd = 0, SyncedColumns = 0;
    FIntPoint Center = FIntPoint::ZeroValue;
    uint8 Reasons = 0;
};

struct FLodContractSnapshot
{
    FString BuildHash;
    uint32 WorldEpoch = 0;
    uint64 LayoutEpoch = 0, FrameIndex = 0, ContractRevision = 0, SettingsRevision = 0;
    int32 RequestedNearRd = 0, EffectiveNearRd = 0, RenderedNearColumns = 0, RequiredNearColumns = 0;
    int32 ResidentNearColumns = 0;
    bool bTerrainHiddenForOrbit = false;

    void SetNearCoverage(int32 Required, int32 Resident, bool bHiddenForOrbit)
    {
        RequiredNearColumns = Required;
        ResidentNearColumns = Resident;
        bTerrainHiddenForOrbit = bHiddenForOrbit;
        RenderedNearColumns = bHiddenForOrbit ? 0 : Resident;
    }

    const TCHAR* NearCoverageBlock() const
    {
        if (bTerrainHiddenForOrbit) return TEXT("TerrainHiddenForOrbit");
        if (RequiredNearColumns == 0 || RenderedNearColumns < RequiredNearColumns) return TEXT("NearCoverageIncomplete");
        return nullptr;
    }
    int32 ClientOptionRd = 0, ServerNearRd = 0, ClientSyncedNearColumns = 0;
    FIntPoint NearCenter = FIntPoint::ZeroValue, LayoutCenter = FIntPoint::ZeroValue;
    uint8 NearLimitReasons = 0;
    FLodQuality Requested, Effective, Committed;
    int32 VisibleTileCount = 0, MaskedNearColumns = 0, CommittedOuterVoxel = 0;
    int32 MissingSourceColumns = 0, SkippedSourceColumns = 0, CandidateTileLimit = 0;
    MinecraftVoxelClipmap::ELodExecutionPolicy Policy = MinecraftVoxelClipmap::ELodExecutionPolicy::GameMode;
    MinecraftVoxelClipmap::ELodFallbackFlags FallbackFlags = MinecraftVoxelClipmap::ELodFallbackFlags::None;
    FString RequestedNearSource, RequestedFarSource, PolicySource, ClientNearSource, ClientPolicySource, BlockReason;
    bool bContractSatisfied = false, bLayoutLocked = false, bNearViewStable = false;
    int64 StagingMemoryBytes = 0, GpuMemoryBytes = 0, MemoryBudgetBytes = 0;
    double FirstCommitSeconds = 0.0, CacheHitRate = 0.0;
    MinecraftVoxelClipmap::EClipmapBackend ClipmapBackend = MinecraftVoxelClipmap::EClipmapBackend::Legacy;
    MinecraftVoxelClipmap::FPackedClipmapStatus Packed;
    MinecraftVoxelClipmap::FSourceStats PyramidSource, LastRefreshSource;
    bool bPyramidCache = true, bPackedLayoutCacheHit = false, bSavedTerrainPending = false;
    int32 CommittedRefreshes = 0, LastRefreshTiles = 0;
    int32 LastRefreshMaskedColumns = 0;
    int32 McaDecompressions = 0;
    int64 LastRefreshUploadBytes = 0;
    double PeakScheduleMs = 0.0;
    int64 ScheduleOverruns = 0;

    bool bIncrementalStreaming = false;
    bool bIncrementalFinalReady = false;
    int64 StagingMemoryCurrentBytes = 0, CpuStagingPeakBytes = 0;
    int64 CancelledTaskCount = 0, ArenaEvictionCount = 0, MeshCacheHits = 0, MeshedPages = 0;
    int64 StreamUploadedTiles = 0, StreamUploadedBytes = 0;
    uint64 StreamSlotPlan = 0, StreamSlotIssued = 0, StreamSlotApplied = 0;
    uint32 StreamSlotRenderFrame = 0;
    int32 StreamDisplayedCoarseTiles = 0;
    int32 PendingIoTasks = 0, PendingMeshTasks = 0, PendingUploadTasks = 0;
    int32 CoarsePages = 0, ReadyCoarsePages = 0, FinalPages = 0, ReadyFinalPages = 0;
    double CoarseCompleteSeconds = 0.0, CoverageT95Seconds = 0.0, FullCoverageSeconds = 0.0;
    double TileReuseRate = 0.0;
    MinecraftVoxelClipmap::FExternalLodStatus External;

    bool operator==(const FLodContractSnapshot&) const = default;
};

const TCHAR* ExternalLodCaptureCoverageBlock(const FLodContractSnapshot& State);

class FBridgeLodContract
{
public:
    FBridgeLodContract();
    ~FBridgeLodContract();

    void ResetWorld();
    void SetRequest(const FLodContractRequest& Value, uint32 Scene);
    void SetNearState(const FLodClientNearState& Value, uint32 Scene);
    const TOptional<FLodContractRequest>& GetRequest() const { return Request; }
    const TOptional<FLodClientNearState>& GetNearState() const { return NearState; }
    bool IsNearStateFresh(double Now) const { return NearState.IsSet() && Now - NearStateSeenAt <= 5.0; }
    bool IsNearViewStable(double Now) const { return IsNearStateFresh(Now) && NearStateSeenAt - NearViewChangedAt >= 0.5; }
    bool HasEpochMismatch() const { return bEpochMismatch; }
    void Observe(FLodContractSnapshot State, double Now);
    const FLodContractSnapshot& GetSnapshot() const { return Current; }
    bool HasCaptureFailure() const { return !IsTelemetryHealthy() || !CaptureFailure.IsEmpty(); }
    FString GetFailureReason() const;
    bool BeginCapture(const FString& Name);
    bool RecordCapturedFrame(int32 ShotFrame);
    void EndCapture(bool bSucceeded, const FString& Failure = {});
    bool Flush();
    bool WantsLayoutLock() const { return !CaptureId.IsEmpty() || bExternalLockLatched; }
    uint64 ObserveLayout(uint32 LayoutCount, double Now);
    void ObserveFirstCommit(double At);
    double SecondsSinceWorld(double At) const { return At > WorldResetAt ? At - WorldResetAt : 0.0; }
    double GetFirstCommitSeconds() const { return FirstCommitSeconds; }
    const FString& GetDirectory() const { return Directory; }

private:
#if WITH_DEV_AUTOMATION_TESTS
    friend class FLodTelemetrySnapshotReader;
    FBridgeLodContract(FString InDirectory, FString InId) : Directory(MoveTemp(InDirectory)), RunId(MoveTemp(InId)) {}
#endif
    struct FWriteResult
    {
        enum class EState : uint8 { Complete, JournalOnly, SnapshotBusy, SnapshotFailed, JournalFailed };
        EState State;
        FString Unpublished;
        uint32 Error = 0;
    };
    static FWriteResult WriteBatch(const FString& InDirectory, const FString& InRunId, TArray<FString> Records,
        FString Snapshot, bool bPublish, bool bFinalFlush);
    bool IsTelemetryHealthy() const { return bJournalHealthy && !bSnapshotFailed; }
    void NoteEpochMismatch();
    void WriteRecord(const TCHAR* Event, int32 ShotFrame = INDEX_NONE, const FString& Result = {});
    void PumpWriter(bool bWait);

    TOptional<FLodContractRequest> Request;
    TOptional<FLodClientNearState> NearState;
    uint64 ContractRevision = 0, LastLayoutEpoch = 0, ActiveLayoutEpoch = 0, Sequence = 0;
    uint32 ObservedLayoutCount = 0;
    double NearStateSeenAt = 0.0, NearViewChangedAt = 0.0, WorldResetAt = 0.0, FirstCommitSeconds = 0.0, NextHeartbeat = 0.0;
    bool bEpochMismatch = false, bRecordEveryFrame = false;
    bool bExternalLock = false, bExternalLockLatched = false;
    FLodContractSnapshot Current, CaptureBaseline;
    FString Directory, RunId, CaptureId, CaptureName, CaptureFailure, BuildHash;
    TFuture<FString> HashTask;
    TFuture<FWriteResult> WriteTask;
    TArray<FString> PendingRecords;
    FString PendingSnapshot;
    double SnapshotRetryAfter = 0.0;
    bool bJournalHealthy = true, bSnapshotFailed = false;
};
#endif
