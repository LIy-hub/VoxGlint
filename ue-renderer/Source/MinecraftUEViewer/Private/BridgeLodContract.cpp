#include "BridgeLodContract.h"

#if PLATFORM_WINDOWS || PLATFORM_MAC
#include "Async/Async.h"
#include "Containers/StringConv.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonWriter.h"
#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#else
#include "HAL/PlatformFileManager.h"
#endif

using namespace MinecraftVoxelClipmap;

DEFINE_LOG_CATEGORY_STATIC(LogBridgeLod, Log, All);

namespace
{
const TCHAR* PolicyName(ELodExecutionPolicy Policy)
{
    return Policy == ELodExecutionPolicy::StrictCaptureMode ? TEXT("StrictCaptureMode") : TEXT("GameMode");
}

const TCHAR* CoverageStateName(EExternalLodCoverageState State)
{
    switch (State)
    {
    case EExternalLodCoverageState::AwaitingPublication: return TEXT("AwaitingPublication");
    case EExternalLodCoverageState::Measuring: return TEXT("Measuring");
    case EExternalLodCoverageState::Measured: return TEXT("Measured");
    case EExternalLodCoverageState::InvalidInput: return TEXT("InvalidInput");
    case EExternalLodCoverageState::CapacityExceeded: return TEXT("CapacityExceeded");
    default: return TEXT("Unavailable");
    }
}

TArray<FString> FallbackNames(ELodFallbackFlags Flags)
{
    const TPair<ELodFallbackFlags, const TCHAR*> Names[] = {
        {ELodFallbackFlags::ClientViewMismatch, TEXT("ClientViewMismatch")},
        {ELodFallbackFlags::MemoryBudgetExceeded, TEXT("MemoryBudgetExceeded")},
        {ELodFallbackFlags::TileCapExceeded, TEXT("TileCapExceeded")},
        {ELodFallbackFlags::SourceDataMissing, TEXT("SourceDataMissing")},
        {ELodFallbackFlags::WorldEpochMismatch, TEXT("WorldEpochMismatch")},
        {ELodFallbackFlags::PlatformUnsupported, TEXT("PlatformUnsupported")},
    };
    TArray<FString> Result;
    for (const auto& Name : Names)
    {
        if (EnumHasAnyFlags(Flags, Name.Key)) Result.Emplace(Name.Value);
    }
    return Result;
}

FString HashBinaries(const TArray<FString>& Paths)
{
    FSHA1 Hash;
    TArray<uint8> Buffer;
    Buffer.SetNumUninitialized(256 * 1024);
    for (const FString& Path : Paths)
    {
        TUniquePtr<FArchive> File(IFileManager::Get().CreateFileReader(*Path, FILEREAD_Silent));
        if (!File || File->TotalSize() <= 0) return {};
        int64 Remaining = File->TotalSize();
        Hash.Update(Remaining);
        while (Remaining > 0)
        {
            const int64 Count = FMath::Min<int64>(Remaining, Buffer.Num());
            File->Serialize(Buffer.GetData(), Count);
            if (File->IsError()) return {};
            Hash.Update(Buffer.GetData(), Count);
            Remaining -= Count;
        }
    }
    return TEXT("sha1:") + Hash.Finalize().ToString().ToLower();
}

#if PLATFORM_WINDOWS
// The previous attempt may have left a locked, partial or outdated staging file.
// Always replace its contents from the last journaled record before publishing.
uint32 StageLodSnapshot(const FString& Temp, const FTCHARToUTF8& Bytes)
{
    HANDLE File = ::CreateFileW(*Temp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (File == INVALID_HANDLE_VALUE) return ::GetLastError();
    DWORD Written = 0;
    uint32 Error = ERROR_SUCCESS;
    if (!::WriteFile(File, Bytes.Get(), DWORD(Bytes.Length()), &Written, nullptr)) Error = ::GetLastError();
    else if (Written != DWORD(Bytes.Length())) Error = ERROR_WRITE_FAULT;
    if (!::CloseHandle(File) && !Error) Error = ::GetLastError();
    return Error;
}
#endif
}

FBridgeLodContract::FWriteResult FBridgeLodContract::WriteBatch(const FString& InDirectory, const FString& InRunId,
    TArray<FString> Records, FString Snapshot, bool bPublish, bool bFinalFlush)
{
    using EState = FWriteResult::EState;
    if (!Records.IsEmpty())
    {
        const FString Telemetry = InDirectory / TEXT("lod_telemetry.jsonl");
        if (!IFileManager::Get().MakeDirectory(*InDirectory, true) ||
            !FFileHelper::SaveStringToFile(FString::Join(Records, TEXT("\n")) + TEXT("\n"), *Telemetry,
                FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_Append | FILEWRITE_AllowRead))
        {
            return {EState::JournalFailed, {}};
        }
        Snapshot = MoveTemp(Records.Last());
        Snapshot.AppendChar(TEXT('\n'));
    }
    check(!Snapshot.IsEmpty());
    if (!bPublish) return {EState::JournalOnly, MoveTemp(Snapshot)};

    const FString Status = InDirectory / TEXT("lod_status.json");
    const FString Temp = Status + TEXT(".") + InRunId + TEXT(".tmp");
#if PLATFORM_WINDOWS
    const FTCHARToUTF8 Bytes(*Snapshot);
    uint32 Error = ERROR_SUCCESS;
    const int32 Attempts = bFinalFlush ? 8 : 1;
    for (int32 Attempt = 0; Attempt < Attempts; ++Attempt)
    {
        Error = StageLodSnapshot(Temp, Bytes);
        const bool bStaged = Error == ERROR_SUCCESS;
        if (bStaged)
        {
            if (::MoveFileExW(*Temp, *Status, MOVEFILE_REPLACE_EXISTING)) return {EState::Complete, {}};
            Error = ::GetLastError();
        }
        // A reader denying delete sharing can cause ACCESS_DENIED at rename.
        if (Error != ERROR_SHARING_VIOLATION && Error != ERROR_LOCK_VIOLATION && !(bStaged && Error == ERROR_ACCESS_DENIED))
            return {EState::SnapshotFailed, MoveTemp(Snapshot), Error};
        if (Attempt + 1 < Attempts) FPlatformProcess::SleepNoStats(0.01f);
    }
    return {EState::SnapshotBusy, MoveTemp(Snapshot), Error};
#else
    // Apple platform files use rename() for same-directory moves. Readers
    // always see a complete snapshot, even when a prior snapshot is open.
    if (!FFileHelper::SaveStringToFile(Snapshot, *Temp, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)
        || !FPlatformFileManager::Get().GetPlatformFile().MoveFile(*Status, *Temp))
    {
        return {EState::SnapshotFailed, MoveTemp(Snapshot), FPlatformMisc::GetLastError()};
    }
    return {EState::Complete, {}};
#endif
}

FBridgeLodContract::FBridgeLodContract()
    : RunId(FGuid::NewGuid().ToString(EGuidFormats::Digits))
{
    const TCHAR* CommandLine = FCommandLine::Get();
    if (!FParse::Value(CommandLine, TEXT("ClipmapTelemetryDir="), Directory) || Directory.IsEmpty())
    {
        Directory = FPaths::ProjectSavedDir() / TEXT("LodTelemetry") / RunId;
    }
    Directory = FPaths::ConvertRelativePathToFull(Directory);
    FPaths::MakePlatformFilename(Directory);
    bRecordEveryFrame = FParse::Param(CommandLine, TEXT("ClipmapCaptureEveryFrame"));
    bExternalLock = FParse::Param(CommandLine, TEXT("ClipmapLockLayout"));
    TArray<FString> Binaries;
#if !IS_MONOLITHIC
    for (const TCHAR* Module : {TEXT("MinecraftUEViewer"), TEXT("MinecraftVoxelClipmap"), TEXT("MinecraftAnvil")})
    {
        FString Path = FModuleManager::Get().GetModuleFilename(FName(Module));
        if (!Path.IsEmpty()) Binaries.AddUnique(FPaths::ConvertRelativePathToFull(Path));
    }
#endif
    if (Binaries.IsEmpty()) Binaries.Add(FPlatformProcess::ExecutablePath());
    HashTask = Async(EAsyncExecution::ThreadPool, [Paths = MoveTemp(Binaries)] { return HashBinaries(Paths); });
    UE_LOG(LogBridgeLod, Display, TEXT("LOD telemetry run=%s path=%s"), *RunId, *Directory);
}

FBridgeLodContract::~FBridgeLodContract()
{
    if (HashTask.IsValid()) HashTask.Wait();
    Flush();
}

void FBridgeLodContract::ResetWorld()
{
    Request.Reset();
    NearState.Reset();
    bEpochMismatch = false;
    bExternalLockLatched = false;
    ActiveLayoutEpoch = 0;
    ObservedLayoutCount = 0;
    FirstCommitSeconds = 0.0;
    WorldResetAt = FPlatformTime::Seconds();
    ++ContractRevision;
}

void FBridgeLodContract::NoteEpochMismatch()
{
    ++ContractRevision;
    bEpochMismatch = true;
}

void FBridgeLodContract::SetRequest(const FLodContractRequest& Value, uint32 Scene)
{
    if (Value.WorldEpoch != Scene) return NoteEpochMismatch();
    if (!Request || *Request != Value) ++ContractRevision;
    Request = Value;
}

void FBridgeLodContract::SetNearState(const FLodClientNearState& Value, uint32 Scene)
{
    if (Value.WorldEpoch != Scene) return NoteEpochMismatch();
    const double Now = FPlatformTime::Seconds();
    if (!NearState || NearState->EffectiveRd != Value.EffectiveRd || NearState->ClientOptionRd != Value.ClientOptionRd
        || NearState->ServerRd != Value.ServerRd)
    {
        ++ContractRevision;
        NearViewChangedAt = Now;
    }
    NearState = Value;
    NearStateSeenAt = Now;
}

uint64 FBridgeLodContract::ObserveLayout(uint32 LayoutCount, double Now)
{
    if (LayoutCount != ObservedLayoutCount)
    {
        ObservedLayoutCount = LayoutCount;
        ActiveLayoutEpoch = LayoutCount ? ++LastLayoutEpoch : 0;
        if (LayoutCount) ObserveFirstCommit(Now);
    }
    return ActiveLayoutEpoch;
}

void FBridgeLodContract::ObserveFirstCommit(double At)
{
    if (FirstCommitSeconds == 0.0) FirstCommitSeconds = SecondsSinceWorld(At);
}

const TCHAR* ExternalLodCaptureCoverageBlock(const FLodContractSnapshot& State)
{
    const auto& External = State.External;
    const auto& Coverage = External.Coverage;
    if (External.WorldSerial != State.WorldEpoch || Coverage.WorldSerial != State.WorldEpoch ||
        !External.CommittedEpoch || Coverage.Epoch != External.CommittedEpoch || External.Epoch != External.CommittedEpoch ||
        External.Source == EExternalLodSource::Builtin || External.CommittedSource != External.Source ||
        !Coverage.RenderFrame || !Coverage.Publication ||
        !Coverage.NearMaskRevision || Coverage.AppliedPublication != Coverage.Publication ||
        Coverage.PageRevision != External.AppliedRevision)
    {
        return TEXT("ExternalLodCoverageUnverified");
    }
    if (Coverage.State == EExternalLodCoverageState::CapacityExceeded)
        return TEXT("ExternalLodCoverageCapacityExceeded");
    if (Coverage.State != EExternalLodCoverageState::Measured)
        return TEXT("ExternalLodCoverageUnverified");
    if (Coverage.RadiusChunks != State.Requested.Radius || Coverage.MaxVoxel != State.Requested.MaxVoxel)
        return TEXT("ExternalLodCoverageQualityMismatch");

    const auto& Inner = Coverage.CircleTo256;
    const auto& Outer = Coverage.CircleBeyond256;
    if (Inner.RequiredColumns <= 0 || Inner.RequiredVolume <= 0 ||
        (Coverage.RadiusChunks > 256 && (Outer.RequiredColumns <= 0 || Outer.RequiredVolume <= 0)))
    {
        return TEXT("ExternalLodCoverageUnverified");
    }
    if (Inner.FullHeightColumns != Inner.RequiredColumns || Inner.KnownVolume != Inner.RequiredVolume ||
        Outer.FullHeightColumns != Outer.RequiredColumns || Outer.KnownVolume != Outer.RequiredVolume)
    {
        return TEXT("ExternalLodCoverageIncomplete");
    }
    if (Inner.FullHeightColumnsAtDetail != Inner.RequiredColumns || Inner.KnownVolumeAtDetail != Inner.RequiredVolume ||
        Outer.FullHeightColumnsAtDetail != Outer.RequiredColumns || Outer.KnownVolumeAtDetail != Outer.RequiredVolume)
    {
        return TEXT("ExternalLodCoverageTooCoarse");
    }
    return TEXT("");
}

void FBridgeLodContract::Observe(FLodContractSnapshot State, double Now)
{
    PumpWriter(false);
    if (HashTask.IsValid() && HashTask.IsReady()) BuildHash = HashTask.Consume();
    State.BuildHash = BuildHash;
    State.ContractRevision = ContractRevision;
    if (State.BlockReason.IsEmpty() && (!IsTelemetryHealthy() || BuildHash.IsEmpty()))
    {
        State.BlockReason = IsTelemetryHealthy() ? TEXT("BuildFingerprintUnavailable") : TEXT("TelemetryWriteFailed");
    }
    State.bContractSatisfied = State.FallbackFlags == ELodFallbackFlags::None && State.BlockReason.IsEmpty();
    if (bExternalLock && State.bContractSatisfied && State.Policy == ELodExecutionPolicy::StrictCaptureMode)
    {
        bExternalLockLatched = true;
    }

    State.FrameIndex = Current.FrameIndex;
    const bool bChanged = State != Current;
    const bool bCommit = State.LayoutEpoch != 0 && State.LayoutEpoch != Current.LayoutEpoch;
    const bool bReport = bCommit || State.WorldEpoch != Current.WorldEpoch || State.Policy != Current.Policy
        || State.EffectiveNearRd != Current.EffectiveNearRd || State.RequestedNearRd != Current.RequestedNearRd
        || State.FallbackFlags != Current.FallbackFlags || State.BlockReason != Current.BlockReason;
    Current = MoveTemp(State);
    Current.FrameIndex = GFrameCounter;
    bEpochMismatch = false;
    if (!CaptureId.IsEmpty() && CaptureFailure.IsEmpty())
    {
        if (!Current.bContractSatisfied) CaptureFailure = GetFailureReason();
        else if (Current.WorldEpoch != CaptureBaseline.WorldEpoch || Current.LayoutEpoch != CaptureBaseline.LayoutEpoch
            || Current.ContractRevision != CaptureBaseline.ContractRevision || Current.SettingsRevision != CaptureBaseline.SettingsRevision
            || Current.Policy != CaptureBaseline.Policy)
        {
            CaptureFailure = TEXT("ContractChangedDuringCapture");
        }
        else if (CaptureBaseline.External.CommittedEpoch &&
            (Current.External.Coverage.Publication != CaptureBaseline.External.Coverage.Publication ||
             Current.External.Coverage.PageRevision != CaptureBaseline.External.Coverage.PageRevision ||
             Current.External.Coverage.NearMaskRevision != CaptureBaseline.External.Coverage.NearMaskRevision))
        {
            CaptureFailure = TEXT("ExternalLodPublicationChangedDuringCapture");
        }
    }
    if (bChanged || Now >= NextHeartbeat)
    {
        WriteRecord(bCommit ? TEXT("LayoutCommit") : (bChanged ? TEXT("StateChange") : TEXT("Heartbeat")));
        NextHeartbeat = Now + 1.0;
    }
    if (bRecordEveryFrame) WriteRecord(TEXT("FrameObservation"));
    if (bReport)
    {
        UE_LOG(LogBridgeLod, Display, TEXT("LOD %s world=%u layout=%llu near=%d/%d columns=%d/%d far=%d/%d/%d committed=%d/%d/%d flags=0x%x %s"),
            PolicyName(Current.Policy), Current.WorldEpoch, Current.LayoutEpoch, Current.EffectiveNearRd, Current.RequestedNearRd,
            Current.RenderedNearColumns, Current.RequiredNearColumns, Current.Requested.Radius, Current.Requested.Density,
            Current.Requested.MaxVoxel, Current.Committed.Radius, Current.Committed.Density, Current.Committed.MaxVoxel,
            uint32(Current.FallbackFlags), Current.bContractSatisfied ? TEXT("ready") : *GetFailureReason());
    }
}

FString FBridgeLodContract::GetFailureReason() const
{
    if (!IsTelemetryHealthy()) return TEXT("TelemetryWriteFailed");
    if (!CaptureFailure.IsEmpty()) return CaptureFailure;
    if (Current.FallbackFlags != ELodFallbackFlags::None)
    {
        return FString::Join(FallbackNames(Current.FallbackFlags), TEXT(", "));
    }
    return Current.BlockReason;
}

bool FBridgeLodContract::BeginCapture(const FString& Name)
{
    if (!IsTelemetryHealthy() || !CaptureId.IsEmpty() || !Current.bContractSatisfied
        || Current.Policy != ELodExecutionPolicy::StrictCaptureMode || Current.LayoutEpoch == 0) return false;
    CaptureId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
    CaptureName = Name;
    CaptureBaseline = Current;
    WriteRecord(TEXT("CaptureBegin"));
    return IsTelemetryHealthy();
}

bool FBridgeLodContract::RecordCapturedFrame(int32 ShotFrame)
{
    if (!IsTelemetryHealthy() || CaptureId.IsEmpty() || !CaptureFailure.IsEmpty()) return false;
    if (!Current.bLayoutLocked || Current.FrameIndex != GFrameCounter)
    {
        CaptureFailure = Current.bLayoutLocked ? TEXT("CaptureFrameMissingSnapshot") : TEXT("CaptureLayoutNotLocked");
        return false;
    }
    WriteRecord(TEXT("CaptureFrame"), ShotFrame);
    return IsTelemetryHealthy();
}

void FBridgeLodContract::EndCapture(bool bSucceeded, const FString& Failure)
{
    if (CaptureId.IsEmpty()) return;
    if (CaptureFailure.IsEmpty()) CaptureFailure = Failure;
    if (CaptureFailure.IsEmpty() && !IsTelemetryHealthy()) CaptureFailure = TEXT("TelemetryWriteFailed");
    WriteRecord(TEXT("CaptureEnd"), INDEX_NONE, bSucceeded && CaptureFailure.IsEmpty() ? TEXT("VALID") : TEXT("INVALID"));
    CaptureId.Reset();
    CaptureName.Reset();
    CaptureFailure.Reset();
}

void FBridgeLodContract::WriteRecord(const TCHAR* Event, int32 ShotFrame, const FString& Result)
{
    if (!bJournalHealthy) return;
    if (PendingRecords.Num() >= 2048)
    {
        bJournalHealthy = false;
        UE_LOG(LogBridgeLod, Error, TEXT("LOD telemetry writer stalled: %s"), *Directory);
        return;
    }
    using FWriter = TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>;
    FString& Line = PendingRecords.AddDefaulted_GetRef();
    TSharedRef<FWriter> Json = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Line);
    const FLodContractSnapshot& S = Current;
    Json->WriteObjectStart();
    Json->WriteValue(TEXT("SchemaVersion"), 1);
    Json->WriteValue(TEXT("Event"), Event);
    Json->WriteValue(TEXT("RunId"), RunId);
    Json->WriteValue(TEXT("Sequence"), ++Sequence);
    const FDateTime Utc = FDateTime::UtcNow();
    Json->WriteValue(TEXT("TimestampUnixMs"), Utc.ToUnixTimestamp() * 1000 + Utc.GetMillisecond());
    Json->WriteValue(TEXT("BuildHash"), S.BuildHash);
    Json->WriteValue(TEXT("WorldEpoch"), S.WorldEpoch);
    Json->WriteValue(TEXT("LayoutEpoch"), S.LayoutEpoch);
    Json->WriteValue(TEXT("FrameIndex"), S.FrameIndex);
    Json->WriteValue(TEXT("ContractRevision"), S.ContractRevision);
    Json->WriteValue(TEXT("SettingsRevision"), S.SettingsRevision);
    Json->WriteValue(TEXT("RequestedNearRd"), S.RequestedNearRd);
    Json->WriteValue(TEXT("EffectiveNearRd"), S.EffectiveNearRd);
    Json->WriteValue(TEXT("RenderedNearColumns"), S.RenderedNearColumns);
    Json->WriteValue(TEXT("ResidentNearColumns"), S.ResidentNearColumns);
    Json->WriteValue(TEXT("bTerrainHiddenForOrbit"), S.bTerrainHiddenForOrbit);
    Json->WriteValue(TEXT("RequiredNearColumns"), S.RequiredNearColumns);
    Json->WriteValue(TEXT("ClientSyncedNearColumns"), S.ClientSyncedNearColumns);
    Json->WriteValue(TEXT("ClientOptionRd"), S.ClientOptionRd);
    Json->WriteValue(TEXT("ServerNearRd"), S.ServerNearRd);
    Json->WriteValue(TEXT("NearCenterX"), S.NearCenter.X);
    Json->WriteValue(TEXT("NearCenterZ"), S.NearCenter.Y);
    Json->WriteValue(TEXT("LayoutCenterX"), S.LayoutCenter.X);
    Json->WriteValue(TEXT("LayoutCenterZ"), S.LayoutCenter.Y);
    Json->WriteValue(TEXT("NearLimitReasons"), int32(S.NearLimitReasons));
    Json->WriteArrayStart(TEXT("NearLimitNames"));
    constexpr const TCHAR* NearNames[] = {TEXT("ClientOptionBelowRequest"), TEXT("ServerViewLimit"),
        TEXT("BridgeViewLimit"), TEXT("IntegratedServer")};
    for (int32 Bit = 0; Bit < UE_ARRAY_COUNT(NearNames); ++Bit)
    {
        if ((S.NearLimitReasons & (1 << Bit)) != 0) Json->WriteValue(NearNames[Bit]);
    }
    Json->WriteArrayEnd();
    const auto WriteQuality = [&Json](const FString& Prefix, const FLodQuality& Quality)
    {
        Json->WriteValue(Prefix + TEXT("Radius"), Quality.Radius);
        Json->WriteValue(Prefix + TEXT("Density"), Quality.Density);
        Json->WriteValue(Prefix + TEXT("MaxVoxel"), Quality.MaxVoxel);
    };
    WriteQuality(TEXT("Requested"), S.Requested);
    WriteQuality(TEXT("Effective"), S.Effective);
    WriteQuality(TEXT("Committed"), S.Committed);
    Json->WriteValue(TEXT("RequestedNearSource"), S.RequestedNearSource);
    Json->WriteValue(TEXT("RequestedFarSource"), S.RequestedFarSource);
    Json->WriteValue(TEXT("PolicySource"), S.PolicySource);
    Json->WriteValue(TEXT("ClientNearSource"), S.ClientNearSource);
    Json->WriteValue(TEXT("ClientPolicySource"), S.ClientPolicySource);
    Json->WriteValue(TEXT("CommittedOuterVoxel"), S.CommittedOuterVoxel);
    Json->WriteValue(TEXT("VisibleTileCount"), S.VisibleTileCount);
    Json->WriteValue(TEXT("MaskedNearColumns"), S.MaskedNearColumns);
    Json->WriteValue(TEXT("MissingSourceColumns"), S.MissingSourceColumns);
    Json->WriteValue(TEXT("SkippedSourceColumns"), S.SkippedSourceColumns);
    Json->WriteValue(TEXT("Policy"), PolicyName(S.Policy));
    Json->WriteValue(TEXT("FallbackFlags"), uint32(S.FallbackFlags));
    Json->WriteArrayStart(TEXT("FallbackNames"));
    for (const FString& Name : FallbackNames(S.FallbackFlags)) Json->WriteValue(Name);
    Json->WriteArrayEnd();
    Json->WriteValue(TEXT("bContractSatisfied"), S.bContractSatisfied);
    Json->WriteValue(TEXT("bLayoutLocked"), S.bLayoutLocked);
    Json->WriteValue(TEXT("bNearViewStable"), S.bNearViewStable);
    Json->WriteValue(TEXT("BlockReason"), S.BlockReason);
    Json->WriteValue(TEXT("StagingMemoryBytes"), S.StagingMemoryBytes);
    Json->WriteValue(TEXT("GpuMemoryBytes"), S.GpuMemoryBytes);
    Json->WriteValue(TEXT("ClipmapBackend"), int32(S.ClipmapBackend));
    Json->WriteValue(TEXT("GpuArenaUsedBytes"), S.Packed.ArenaUsedBytes);
    Json->WriteValue(TEXT("GpuArenaReservedBytes"), S.Packed.ArenaReservedBytes);
    Json->WriteValue(TEXT("GpuArenaFragmentation"), S.Packed.ArenaFragmentation);
    Json->WriteValue(TEXT("GpuStagingReservedBytes"), S.Packed.StagingReservedBytes);
    Json->WriteValue(TEXT("GpuStagingPeakInFlightBytes"), S.Packed.StagingPeakInFlightBytes);
    Json->WriteValue(TEXT("PackedSubBrickCount"), S.Packed.ResidentSubBricks);
    Json->WriteValue(TEXT("PackedQuadCount"), S.Packed.ResidentQuads);
    Json->WriteValue(TEXT("VisibleSubBrickCount"), S.Packed.ViewVisibleSubBricks);
    Json->WriteValue(TEXT("VisibleQuadCount"), S.Packed.ViewVisibleQuads);
    Json->WriteValue(TEXT("HzbCulledTileCount"), S.Packed.HzbCulledTiles);
    Json->WriteValue(TEXT("ClipmapRingProxyCount"), S.Packed.RingProxies);
    Json->WriteValue(TEXT("ClipmapRingBatches"), S.Packed.RingBatches);
    Json->WriteValue(TEXT("ClipmapRingProxyCreated"), S.Packed.RingProxyCreated);
    Json->WriteValue(TEXT("ClipmapRingProxyDestroyed"), S.Packed.RingProxyDestroyed);
    Json->WriteValue(TEXT("ClipmapPeakScheduleMs"), S.PeakScheduleMs);
    Json->WriteValue(TEXT("ClipmapScheduleOverruns"), S.ScheduleOverruns);
    Json->WriteValue(TEXT("MemoryBudgetBytes"), S.MemoryBudgetBytes);
    Json->WriteValue(TEXT("CandidateTileLimit"), S.CandidateTileLimit);
    Json->WriteValue(TEXT("FirstCommitSeconds"), S.FirstCommitSeconds);
    Json->WriteValue(TEXT("IncrementalStreaming"), int32(S.bIncrementalStreaming));
    Json->WriteValue(TEXT("bIncrementalFinalReady"), S.bIncrementalFinalReady);
    Json->WriteValue(TEXT("StagingMemoryCurrentBytes"), S.StagingMemoryCurrentBytes);
    Json->WriteValue(TEXT("StagingMemoryPeakBytes"), S.StagingMemoryBytes);
    Json->WriteValue(TEXT("CpuStagingPeakBytes"), S.CpuStagingPeakBytes);
    Json->WriteValue(TEXT("CoarseCompleteSeconds"), S.CoarseCompleteSeconds);
    Json->WriteValue(TEXT("CoverageT95Seconds"), S.CoverageT95Seconds);
    Json->WriteValue(TEXT("FullCoverageSeconds"), S.FullCoverageSeconds);
    Json->WriteValue(TEXT("TileReuseRate"), S.TileReuseRate);
    Json->WriteValue(TEXT("CancelledTaskCount"), S.CancelledTaskCount);
    Json->WriteValue(TEXT("ArenaEvictionCount"), S.ArenaEvictionCount);
    Json->WriteValue(TEXT("PendingIoTasks"), S.PendingIoTasks);
    Json->WriteValue(TEXT("PendingMeshTasks"), S.PendingMeshTasks);
    Json->WriteValue(TEXT("PendingUploadTasks"), S.PendingUploadTasks);
    Json->WriteValue(TEXT("MeshTileCacheHits"), S.MeshCacheHits);
    Json->WriteValue(TEXT("MeshedPages"), S.MeshedPages);
    Json->WriteValue(TEXT("StreamUploadedTiles"), S.StreamUploadedTiles);
    Json->WriteValue(TEXT("StreamUploadedBytes"), S.StreamUploadedBytes);
    Json->WriteValue(TEXT("StreamSlotPlan"), S.StreamSlotPlan);
    Json->WriteValue(TEXT("StreamSlotIssued"), S.StreamSlotIssued);
    Json->WriteValue(TEXT("StreamSlotApplied"), S.StreamSlotApplied);
    Json->WriteValue(TEXT("StreamSlotRenderFrame"), S.StreamSlotRenderFrame);
    Json->WriteValue(TEXT("StreamDisplayedCoarseTiles"), S.StreamDisplayedCoarseTiles);
    Json->WriteValue(TEXT("CoarsePages"), S.CoarsePages);
    Json->WriteValue(TEXT("ReadyCoarsePages"), S.ReadyCoarsePages);
    Json->WriteValue(TEXT("FinalPages"), S.FinalPages);
    Json->WriteValue(TEXT("ReadyFinalPages"), S.ReadyFinalPages);
    if (S.External.bMapped || S.External.bStreamError)
    {
        using MinecraftVoxelClipmap::ExternalLodSourceName;
        const auto& E = S.External;
        Json->WriteObjectStart(TEXT("ExternalLod"));
        Json->WriteValue(TEXT("Source"), ExternalLodSourceName(E.Source));
        Json->WriteValue(TEXT("CommittedSource"), ExternalLodSourceName(E.CommittedSource));
        Json->WriteValue(TEXT("WorldSerial"), E.WorldSerial);
        Json->WriteValue(TEXT("Epoch"), E.Epoch);
        Json->WriteValue(TEXT("CommittedEpoch"), E.CommittedEpoch);
        Json->WriteValue(TEXT("Revision"), E.Revision);
        Json->WriteValue(TEXT("AppliedRevision"), E.AppliedRevision);
        Json->WriteValue(TEXT("BootstrapEpoch"), E.BootstrapEpoch);
        Json->WriteValue(TEXT("BootstrapRevision"), E.BootstrapRevision);
        Json->WriteValue(TEXT("BootstrapWaitingForDrawable"), E.BootstrapWaitingForDrawable);
        Json->WriteValue(TEXT("DrawablePublicationEpoch"), E.DrawablePublicationEpoch);
        Json->WriteValue(TEXT("DrawablePublicationRevision"), E.DrawablePublicationRevision);
        Json->WriteValue(TEXT("DrawablePublicationRenderFrame"), E.DrawablePublicationRenderFrame);
        Json->WriteValue(TEXT("PublishedOwnershipEpoch"), E.PublishedOwnershipEpoch);
        Json->WriteValue(TEXT("PublishedOwnershipSource"), ExternalLodSourceName(E.PublishedOwnershipSource));
        Json->WriteValue(TEXT("ReceivedBytes"), E.ReceivedBytes);
        Json->WriteValue(TEXT("PublishedRecords"), E.PublishedRecords);
        Json->WriteValue(TEXT("ConsumedRecords"), E.ConsumedRecords);
        Json->WriteValue(TEXT("RejectedRecords"), E.RejectedRecords);
        Json->WriteValue(TEXT("StaleRecords"), E.StaleRecords);
        Json->WriteValue(TEXT("QueueDepth"), E.QueueDepth);
        Json->WriteValue(TEXT("FullQueuePolls"), E.FullQueuePolls);
        Json->WriteValue(TEXT("Pages"), E.Pages);
        Json->WriteValue(TEXT("SuppressedDhPages"), E.SuppressedDhPages);
        Json->WriteValue(TEXT("ResidentPages"), E.ResidentPages);
        Json->WriteValue(TEXT("PendingPages"), E.PendingPages);
        Json->WriteValue(TEXT("QueuedPageChanges"), E.QueuedPageChanges);
        Json->WriteValue(TEXT("QueuedPageBytes"), E.QueuedPageBytes);
        Json->WriteValue(TEXT("BlockedPageChanges"), E.BlockedPageChanges);
        Json->WriteValue(TEXT("StagingStop"), MinecraftVoxelClipmap::ExternalLodStagingStopName(E.StagingStop));
        Json->WriteValue(TEXT("StagingCapacityFailures"), E.StagingCapacityFailures);
        Json->WriteValue(TEXT("StagingRollbacks"), E.StagingRollbacks);
        Json->WriteValue(TEXT("StagingDependencyPages"), E.StagingDependencyPages);
        Json->WriteValue(TEXT("StagingRequiredBytes"), E.StagingRequiredBytes);
        Json->WriteValue(TEXT("StagingAvailableBytes"), E.StagingAvailableBytes);
        Json->WriteValue(TEXT("StagingPagesRemaining"), E.StagingPagesRemaining);
        Json->WriteValue(TEXT("UploadFencesPending"), E.UploadFencesPending);
        Json->WriteValue(TEXT("WaitingMaterialPages"), E.WaitingMaterialPages);
        Json->WriteValue(TEXT("UnavailableMaterialPages"), E.UnavailableMaterialPages);
        Json->WriteValue(TEXT("PendingMaterialBytes"), E.PendingMaterialBytes);
        Json->WriteValue(TEXT("MaskedPages"), E.MaskedPages);
        Json->WriteValue(TEXT("PageBytes"), E.PageBytes);
        Json->WriteValue(TEXT("RawPageBudgetBytes"), E.RawPageBudgetBytes);
        Json->WriteValue(TEXT("RawPageBytes"), E.RawPageBytes);
        Json->WriteValue(TEXT("PeakRawPageBytes"), E.PeakRawPageBytes);
        Json->WriteArrayStart(TEXT("PageStoreByDetail"));
        for (int32 Detail = 0; Detail < E.PageStoreByDetail.Num(); ++Detail)
        {
            const auto& Usage = E.PageStoreByDetail[Detail];
            if (!Usage.Pages) continue;
            Json->WriteObjectStart();
            Json->WriteValue(TEXT("Detail"), Detail);
            Json->WriteValue(TEXT("Pages"), Usage.Pages);
            Json->WriteValue(TEXT("Bytes"), Usage.Bytes);
            Json->WriteObjectEnd();
        }
        Json->WriteArrayEnd();
        Json->WriteValue(TEXT("MeshStagingBytes"), E.MeshStagingBytes);
        Json->WriteValue(TEXT("ArenaBytes"), E.ArenaBytes);
        Json->WriteValue(TEXT("ArenaBudgetBytes"), E.ArenaBudgetBytes);
        Json->WriteValue(TEXT("ArenaReservedBytes"), E.ArenaReservedBytes);
        Json->WriteValue(TEXT("UploadBytes"), E.UploadBytes);
        Json->WriteValue(TEXT("CoveredSamples"), E.CoveredSamples);
        Json->WriteValue(TEXT("EmptySamples"), E.EmptySamples);
        Json->WriteValue(TEXT("MissingSamples"), E.MissingSamples);
        Json->WriteValue(TEXT("WaterSpans"), E.WaterSpans);
        Json->WriteValue(TEXT("ColumnsWithWaterbed"), E.WaterbedSpans);
        Json->WriteValue(TEXT("SolidQuads"), E.SolidQuads);
        Json->WriteValue(TEXT("WaterQuads"), E.WaterQuads);
        Json->WriteValue(TEXT("SlopedWaterQuads"), E.SlopedWaterQuads);
        Json->WriteValue(TEXT("VoxyModelsUploaded"), E.VoxyModelsUploaded);
        Json->WriteValue(TEXT("VoxyModels"), E.VoxyModels);
        Json->WriteValue(TEXT("VoxyTexturesReady"), E.VoxyTexturesReady);
        Json->WriteValue(TEXT("PendingVoxyTextureBytes"), E.PendingVoxyTextureBytes);
        Json->WriteValue(TEXT("WaitingVoxyModelPages"), E.WaitingVoxyModelPages);
        Json->WriteValue(TEXT("UnavailableVoxyModelPages"), E.UnavailableVoxyModelPages);
        Json->WriteValue(TEXT("VoxyAtlasBytes"), E.VoxyAtlasBytes);
        Json->WriteValue(TEXT("VoxyAtlasUploadBytes"), E.VoxyAtlasUploadBytes);
        Json->WriteValue(TEXT("bVoxyAtlasError"), E.bVoxyAtlasError);
        Json->WriteValue(TEXT("SolidBatches"), E.SolidBatches);
        Json->WriteValue(TEXT("WaterBatches"), E.WaterBatches);
        Json->WriteValue(TEXT("UnresolvedPageBlockKeys"), E.UnresolvedBlocks);
        Json->WriteValue(TEXT("UnresolvedPageBiomeKeys"), E.UnresolvedBiomes);
        Json->WriteValue(TEXT("DecodeMs"), E.DecodeMs);
        Json->WriteValue(TEXT("MeshMs"), E.MeshMs);
        Json->WriteValue(TEXT("MeshPagesBuilt"), E.MeshPagesBuilt);
        Json->WriteValue(TEXT("DuplicatePages"), E.DuplicatePages);
        Json->WriteValue(TEXT("MeshBatches"), E.MeshBatches);
        Json->WriteValue(TEXT("CoalescedBatches"), E.CoalescedBatches);
        Json->WriteValue(TEXT("CoalescedRecords"), E.CoalescedRecords);
        Json->WriteValue(TEXT("CoalesceStagingRetries"), E.CoalesceStagingRetries);
        Json->WriteValue(TEXT("FirstGpuCommitMs"), E.FirstGpuCommitMs);
        Json->WriteValue(TEXT("Mapped"), E.bMapped);
        Json->WriteValue(TEXT("StreamError"), E.bStreamError);
        Json->WriteValue(TEXT("MemoryPressure"), E.bMemoryPressure);
        const auto& Coverage = E.Coverage;
        Json->WriteObjectStart(TEXT("NativeCoverage"));
        Json->WriteValue(TEXT("State"), CoverageStateName(Coverage.State));
        Json->WriteValue(TEXT("WorldSerial"), Coverage.WorldSerial);
        Json->WriteValue(TEXT("Epoch"), Coverage.Epoch);
        Json->WriteValue(TEXT("PageRevision"), Coverage.PageRevision);
        Json->WriteValue(TEXT("Publication"), Coverage.Publication);
        Json->WriteValue(TEXT("AppliedPublication"), Coverage.AppliedPublication);
        Json->WriteValue(TEXT("NearMaskRevision"), Coverage.NearMaskRevision);
        Json->WriteValue(TEXT("RenderFrame"), Coverage.RenderFrame);
        Json->WriteValue(TEXT("CenterBlockX"), Coverage.CenterBlock.X);
        Json->WriteValue(TEXT("CenterBlockZ"), Coverage.CenterBlock.Y);
        Json->WriteValue(TEXT("RadiusChunks"), Coverage.RadiusChunks);
        Json->WriteValue(TEXT("MaxVoxel"), Coverage.MaxVoxel);
        Json->WriteValue(TEXT("PageCount"), Coverage.PageCount);
        if (Coverage.State == EExternalLodCoverageState::Measured)
        {
            const auto WriteBand = [&](const TCHAR* Name, const FExternalLodCoverageBand& Band)
            {
                Json->WriteObjectStart(Name);
                Json->WriteValue(TEXT("RequiredColumns"), Band.RequiredColumns);
                Json->WriteValue(TEXT("RequiredVolume"), Band.RequiredVolume);
                Json->WriteValue(TEXT("NativeFullHeightColumns"), Band.NativeFullHeightColumns);
                Json->WriteValue(TEXT("NativeVolume"), Band.NativeVolume);
                Json->WriteValue(TEXT("FullHeightColumns"), Band.FullHeightColumns);
                Json->WriteValue(TEXT("KnownVolume"), Band.KnownVolume);
                Json->WriteValue(TEXT("FullHeightColumnsAtDetail"), Band.FullHeightColumnsAtDetail);
                Json->WriteValue(TEXT("KnownVolumeAtDetail"), Band.KnownVolumeAtDetail);
                const auto WritePosition = [&](const TCHAR* PositionName, const FIntVector& Point)
                {
                    Json->WriteArrayStart(PositionName);
                    Json->WriteValue(Point.X);
                    Json->WriteValue(Point.Y);
                    Json->WriteValue(Point.Z);
                    Json->WriteArrayEnd();
                };
                if (Band.FirstMissing) WritePosition(TEXT("FirstMissing"), *Band.FirstMissing);
                if (Band.FirstTooCoarse) WritePosition(TEXT("FirstTooCoarse"), *Band.FirstTooCoarse);
                Json->WriteObjectEnd();
            };
            WriteBand(TEXT("RequestedSquare"), Coverage.RequestedSquare);
            WriteBand(TEXT("CircleTo256"), Coverage.CircleTo256);
            if (Coverage.RadiusChunks > 256) WriteBand(TEXT("CircleBeyond256"), Coverage.CircleBeyond256);
        }
        Json->WriteObjectEnd();
        Json->WriteObjectEnd();
    }
    Json->WriteValue(TEXT("CacheHitRate"), S.CacheHitRate);
    Json->WriteValue(TEXT("PyramidCache"), S.bPyramidCache ? 1 : 0);
    Json->WriteValue(TEXT("bPackedLayoutCacheHit"), S.bPackedLayoutCacheHit);
    Json->WriteValue(TEXT("McaDecompressions"), S.McaDecompressions);
    Json->WriteValue(TEXT("PyramidRegionCount"), S.PyramidSource.PyramidRegions);
    Json->WriteValue(TEXT("PyramidColdRegions"), S.PyramidSource.PyramidRegionsBuilt);
    Json->WriteValue(TEXT("PyramidPatchedRegions"), S.PyramidSource.PyramidRegionsPatched);
    Json->WriteValue(TEXT("PyramidCachedColumns"), S.PyramidSource.CachedChunks);
    Json->WriteValue(TEXT("PyramidParsedColumns"), S.PyramidSource.ParsedChunks);
    Json->WriteValue(TEXT("PyramidDeferredColumns"), S.PyramidSource.DeferredColumns);
    Json->WriteValue(TEXT("PyramidBricksRead"), S.PyramidSource.PyramidBricksRead);
    Json->WriteValue(TEXT("PyramidBricksBaked"), S.PyramidSource.PyramidBricksBaked);
    Json->WriteValue(TEXT("PyramidBytesWritten"), S.PyramidSource.CacheBytes);
    Json->WriteValue(TEXT("PyramidWriteFailures"), S.PyramidSource.CacheWriteFailures);
    Json->WriteValue(TEXT("PyramidRegionBackoffs"), S.PyramidSource.StreamingRegionBackoffs);
    Json->WriteValue(TEXT("PyramidRegionRetries"), S.PyramidSource.StreamingRegionRetries);
    Json->WriteValue(TEXT("PyramidColdRegionReaders"), S.PyramidSource.PyramidColdRegionReaders);
    Json->WriteValue(TEXT("PyramidRegionScratchPeakBytes"), S.PyramidSource.PyramidRegionScratchPeak);
    Json->WriteValue(TEXT("PyramidHeaderMs"), S.PyramidSource.HeaderMs);
    Json->WriteValue(TEXT("PyramidParseMs"), S.PyramidSource.ParseMs);
    Json->WriteValue(TEXT("PyramidMipMs"), S.PyramidSource.MipMs);
    Json->WriteValue(TEXT("PyramidReadMs"), S.PyramidSource.PyramidReadMs);
    Json->WriteValue(TEXT("PyramidWriteMs"), S.PyramidSource.PyramidWriteMs);
    Json->WriteValue(TEXT("bSavedTerrainPending"), S.bSavedTerrainPending);
    Json->WriteValue(TEXT("CommittedLocalRefreshes"), S.CommittedRefreshes);
    Json->WriteValue(TEXT("LastRefreshMaskedColumns"), S.LastRefreshMaskedColumns);
    Json->WriteValue(TEXT("LastRefreshTiles"), S.LastRefreshTiles);
    Json->WriteValue(TEXT("LastRefreshUploadBytes"), S.LastRefreshUploadBytes);
    Json->WriteValue(TEXT("LastRefreshMcaDecompressions"), S.LastRefreshSource.McaDecompressions);
    Json->WriteValue(TEXT("LastRefreshBricksBaked"), S.LastRefreshSource.PyramidBricksBaked);
    if (!CaptureId.IsEmpty())
    {
        Json->WriteValue(TEXT("CaptureId"), CaptureId);
        Json->WriteValue(TEXT("CaptureName"), CaptureName);
        if (ShotFrame != INDEX_NONE) Json->WriteValue(TEXT("ShotFrame"), ShotFrame);
        if (!Result.IsEmpty()) Json->WriteValue(TEXT("CaptureResult"), Result);
        if (!CaptureFailure.IsEmpty()) Json->WriteValue(TEXT("CaptureFailure"), CaptureFailure);
    }
    Json->WriteObjectEnd();
    Json->Close();
    PumpWriter(false);
}

void FBridgeLodContract::PumpWriter(bool bWait)
{
    using EState = FWriteResult::EState;
    const auto CompleteWrite = [this]
    {
        FWriteResult Result = WriteTask.Consume();
        PendingSnapshot = MoveTemp(Result.Unpublished);
        if (Result.State == EState::JournalOnly) return;
        if (Result.State == EState::JournalFailed)
        {
            // An append may have partially succeeded. Replaying could duplicate records.
            bJournalHealthy = false;
            UE_LOG(LogBridgeLod, Error, TEXT("LOD journal write failed: %s"), *Directory);
        }
        else if (Result.State == EState::Complete)
        {
            UE_CLOG(SnapshotRetryAfter > 0, LogBridgeLod, Display, TEXT("LOD status snapshot publication resumed: %s"), *Directory);
            bSnapshotFailed = false;
            SnapshotRetryAfter = 0;
        }
        else
        {
            if (Result.State == EState::SnapshotFailed)
            {
                UE_CLOG(!bSnapshotFailed, LogBridgeLod, Warning,
                    TEXT("LOD snapshot write failed (error=%u); journal continues, retry pending: %s"), Result.Error, *Directory);
                bSnapshotFailed = true;
            }
            else if (SnapshotRetryAfter == 0)
            {
                UE_LOG(LogBridgeLod, Display, TEXT("LOD status snapshot is busy; journal remains writable: %s"), *Directory);
            }
            SnapshotRetryAfter = FPlatformTime::Seconds() + (bSnapshotFailed ? 1.0 : 0.1);
        }
    };
    if (WriteTask.IsValid())
    {
        if (!bWait && !WriteTask.IsReady()) return;
        CompleteWrite();
    }
    // Only the snapshot is throttled. During backoff new records still reach
    // the journal, each superseding the one retained for atomic publication.
    const bool bPublish = bWait || FPlatformTime::Seconds() >= SnapshotRetryAfter;
    if (bJournalHealthy && (!PendingRecords.IsEmpty() || (bPublish && !PendingSnapshot.IsEmpty())))
    {
        WriteTask = Async(EAsyncExecution::ThreadPool,
            [Path = Directory, Id = RunId, Records = MoveTemp(PendingRecords),
                Snapshot = MoveTemp(PendingSnapshot), bPublish, bWait]() mutable
            {
                return WriteBatch(Path, Id, MoveTemp(Records), MoveTemp(Snapshot), bPublish, bWait);
            });
        PendingRecords.Reset();
        if (bWait) CompleteWrite();
    }
}

bool FBridgeLodContract::Flush()
{
    PumpWriter(true);
    return IsTelemetryHealthy() && PendingSnapshot.IsEmpty();
}

#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLodTelemetrySnapshotReader, "MinecraftUEViewer.Clipmap.TelemetrySnapshotReader",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FLodTelemetrySnapshotReader::RunTest(const FString&)
{
    const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
    FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir() / Id);
    FPaths::MakePlatformFilename(Directory);
    const FString Status = Directory / TEXT("lod_status.json");
    const FString Temp = Status + TEXT(".") + Id + TEXT(".tmp");
    const FString Journal = Directory / TEXT("lod_telemetry.jsonl");
    ON_SCOPE_EXIT
    {
        auto& Files = IFileManager::Get();
        Files.Delete(*Status, false, true);
        Files.Delete(*Journal, false, true);
        Files.Delete(*Temp, false, true);
        Files.DeleteDirectory(*Temp, false, false);
        Files.DeleteDirectory(*Directory, false, false);
    };
    FString Text;
    {
        FBridgeLodContract Writer(Directory, Id);
        Writer.PendingRecords.Emplace(TEXT("1"));
        if (!TestTrue(TEXT("Initial snapshot written"), Writer.Flush())) return false;
        {
            HANDLE Reader = ::CreateFileW(*Status, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (!TestTrue(TEXT("Reader denies status replacement"), Reader != INVALID_HANDLE_VALUE)) return false;
            ON_SCOPE_EXIT { ::CloseHandle(Reader); };
            Writer.PendingRecords.Emplace(TEXT("2"));
            Writer.PendingRecords.Emplace(TEXT("3"));
            Writer.PumpWriter(false);
            Writer.WriteTask.Wait();
            Writer.PumpWriter(false);
            TestTrue(TEXT("Busy status retains latest record without failing capture"),
                !Writer.HasCaptureFailure() && Writer.PendingSnapshot == TEXT("3\n"));
            HANDLE Staged = ::CreateFileW(*Temp, GENERIC_READ, FILE_SHARE_READ, nullptr,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (!TestTrue(TEXT("Reader also denies staging writes"), Staged != INVALID_HANDLE_VALUE)) return false;
            ON_SCOPE_EXIT { ::CloseHandle(Staged); };
            Writer.PendingRecords.Emplace(TEXT("4"));
            Writer.SnapshotRetryAfter = 0;
            Writer.PumpWriter(false);
            Writer.WriteTask.Wait();
            Writer.PumpWriter(false);
            TestTrue(TEXT("A staging collision retains the new record, not the old file"),
                !Writer.HasCaptureFailure() && Writer.PendingSnapshot == TEXT("4\n")
                && FFileHelper::LoadFileToString(Text, *Temp) && Text == TEXT("3\n"));
            const double RetryAt = FPlatformTime::Seconds() + 60;
            Writer.SnapshotRetryAfter = RetryAt;
            Writer.PendingRecords.Emplace(TEXT("5"));
            Writer.PumpWriter(false);
            Writer.WriteTask.Wait();
            Writer.PumpWriter(false);
            TestTrue(TEXT("A journal-only batch advances the record without resetting the retry deadline"),
                Writer.PendingSnapshot == TEXT("5\n") && Writer.SnapshotRetryAfter == RetryAt);
            TestFalse(TEXT("Final flush cannot certify an unpublished snapshot"), Writer.Flush());
            TestTrue(TEXT("Readers still see the last complete publication"),
                FFileHelper::LoadFileToString(Text, *Status) && Text == TEXT("1\n"));
        }
        if (!TestTrue(TEXT("Simulate a partial staging file"), FFileHelper::SaveStringToFile(TEXT("partial"), *Temp))) return false;
        TestTrue(TEXT("Retry restores latest snapshot without new input"),
            Writer.Flush() && FFileHelper::LoadFileToString(Text, *Status) && Text == TEXT("5\n"));

        if (!TestTrue(TEXT("Obstruct staging with a directory"), IFileManager::Get().MakeDirectory(*Temp))) return false;
        AddExpectedMessagePlain(TEXT("LOD snapshot write failed"), ELogVerbosity::Warning);
        Writer.PendingRecords.Emplace(TEXT("6"));
        TestTrue(TEXT("Hard staging failure blocks capture and leaves publication intact"),
            !Writer.Flush() && Writer.HasCaptureFailure() && Writer.bJournalHealthy
            && FFileHelper::LoadFileToString(Text, *Status) && Text == TEXT("5\n"));
        if (!TestTrue(TEXT("Remove staging obstruction"), IFileManager::Get().DeleteDirectory(*Temp))) return false;
        Writer.PendingRecords.Emplace(TEXT("7"));
        Writer.PumpWriter(false);
        TestTrue(TEXT("Flush drains in-flight journal work and clears a recovered failure"),
            Writer.Flush() && !Writer.HasCaptureFailure() && FFileHelper::LoadFileToString(Text, *Status) && Text == TEXT("7\n"));
        Writer.PendingRecords.Emplace(TEXT("8"));
        Writer.PumpWriter(false);
        Writer.PendingRecords.Emplace(TEXT("9"));
    }
    TestTrue(TEXT("Destruction drains both the running and pending batches"),
        FFileHelper::LoadFileToString(Text, *Status) && Text == TEXT("9\n"));
    {
        FBridgeLodContract Writer(Directory, Id);
        {
            HANDLE Locked = ::CreateFileW(*Journal, GENERIC_READ, FILE_SHARE_READ, nullptr,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (!TestTrue(TEXT("Reader denies journal append"), Locked != INVALID_HANDLE_VALUE)) return false;
            ON_SCOPE_EXIT { ::CloseHandle(Locked); };
            AddExpectedMessagePlain(TEXT("LOD journal write failed"), ELogVerbosity::Error);
            Writer.PendingRecords.Emplace(TEXT("10"));
            TestTrue(TEXT("An ambiguous journal failure is terminal"), !Writer.Flush() && Writer.HasCaptureFailure());
        }
        TestTrue(TEXT("Unlock does not replay a failed append or advance status"),
            !Writer.Flush() && FFileHelper::LoadFileToString(Text, *Status) && Text == TEXT("9\n"));
    }
    TestTrue(TEXT("Journal is readable"), FFileHelper::LoadFileToString(Text, *Journal));
    TestEqual(TEXT("Journal preserved sequence without duplicates"), Text, FString(TEXT("1\n2\n3\n4\n5\n6\n7\n8\n9\n")));
    return !HasAnyErrors();
}
#endif
#endif
