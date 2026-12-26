#include "BridgePerfCommand.h"

#include "BridgeQuality.h"
#include "BridgeUpscaling.h"
#include "Containers/Ticker.h"
#include "DynamicRHI.h"
#include "GPUProfiler.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformTime.h"
#include "Misc/DateTime.h"
#include "Misc/EngineVersion.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "RHI.h"
#include "RHIStats.h"
#include "RenderTimer.h"
#include "UnrealClient.h"

#if !UE_BUILD_SHIPPING && CSV_PROFILER
#include "ProfilingDebugging/CsvProfiler.h"
#endif
#if !UE_BUILD_SHIPPING && UE_TRACE_ENABLED
#include "ProfilingDebugging/TraceAuxiliary.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogBridgePerf, Log, All);

namespace
{
    constexpr int32 TimingLimit = 16384;
#if !UE_BUILD_SHIPPING && CSV_PROFILER
    bool CsvBusy(const FCsvProfiler& Csv)
    {
        return Csv.IsCapturing() || Csv.IsWritingFile() || Csv.IsEndCapturePending();
    }

    bool OwnsCsv(const FCsvProfiler& Csv, const FString& Directory)
    {
        return FPaths::IsSamePath(FPaths::GetPath(Csv.GetOutputFilename()), Directory);
    }
#endif

    bool Save(const FString& Text, const FString& Directory, const TCHAR* Name)
    {
        const FString Path = Directory / Name;
        const bool bSaved = FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        UE_CLOG(!bSaved, LogBridgePerf, Error, TEXT("Could not write %s"), *Path);
        return bSaved;
    }
}

class FBridgePerfCommand::FRenderTiming
{
public:
    FCriticalSection Lock;
    TArray<FEvent> Events;
    bool bClosed = false;
    int32 Dropped = 0;
};

FBridgePerfCommand::FBridgePerfCommand(FString InRoot, bool bInUseEngineProfilers)
    : Root(MoveTemp(InRoot)), bUseEngineProfilers(bInUseEngineProfilers)
{
}

FBridgePerfCommand::~FBridgePerfCommand()
{
    CancelIfRunning();
}

int32 FBridgePerfCommand::FrameLimit(uint16 Requested)
{
    return Requested == 0 ? 240 : FMath::Clamp(int32(Requested), 60, 600);
}

TOptional<BridgeWire::FPerfCaptureResult> FBridgePerfCommand::Handle(
    const BridgeWire::FPerfCaptureControl& Control, bool bPhoto, uint64 Session)
{
    check(IsInGameThread());
    auto Reply = [&Control](EStatus Status)
    {
        BridgeWire::FPerfCaptureResult Value;
        Value.RequestId = Control.RequestId;
        Value.Status = Status;
        return Value;
    };
    if (Control.RequestId == 0 || Control.Command < 1 || Control.Command > 3 || Control.Flags > 3)
    {
        return Reply(Invalid);
    }
    if (Control.Command == 3)
    {
        if (RequestId != 0) return Result(Control.RequestId, Running);
        auto Value = LastResult.Get(Reply(Idle));
        Value.RequestId = Control.RequestId;
        return Value;
    }
    if (Control.Command == 2)
    {
        const bool bGraceful = (Control.Flags & FlagFinishGracefully) != 0;
        if (RequestId == 0)
        {
            // The frame cap may have completed while the duration stop was in transit.
            if (bGraceful && LastResult.IsSet() && LastResult->RequestId == Control.RequestId) return LastResult;
            return Reply(Idle);
        }
        if (RequestId != Control.RequestId) return Reply(Busy);
        if (!bGraceful || Samples.IsEmpty()) return Finish(Cancelled);
        EndSampling(FPlatformTime::Seconds());
        return {};
    }
    if (bPhoto || RequestId != 0) return Reply(Busy);

#if !UE_BUILD_SHIPPING && CSV_PROFILER
    FCsvProfiler* Csv = bUseEngineProfilers ? FCsvProfiler::Get() : nullptr;
    if (Csv && CsvBusy(*Csv)) return Reply(Busy);
#endif
    const FString Base = Root.IsEmpty() ? FPaths::ProjectSavedDir() / TEXT("VoxGlint/Perf") : Root;
    Directory = FPaths::ConvertRelativePathToFull(Base / (
        FDateTime::Now().ToString(TEXT("%Y%m%d-%H%M%S")) + TEXT("-") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
    if (!IFileManager::Get().MakeDirectory(*Directory, true)) return Reply(Failed);
    LastResult.Reset();
    RequestId = Control.RequestId;
    Timing.Reset();
    PendingMouseSamples.Reset();
    Timing.Reserve(4096);
    SessionId = Session;
    StartCounter = EndCounter = 0;
    DroppedEvents = InvalidClocks = 0;
    ResetSceneTiming();
    TargetFrames = FrameLimit(Control.FrameCount);
    Samples.Reset(TargetFrames);
    FinishedSampling = 0.0;
    bWaitingForTraceClose = false;
    TraceState = (Control.Flags & 1) ? TEXT("unavailable") : TEXT("not-requested");
#if !UE_BUILD_SHIPPING && CSV_PROFILER
    bCsv = Csv != nullptr;
#endif
    if (!WriteSettings())
    {
        auto Value = Result(RequestId, Failed);
        RequestId = 0;
        bCsv = false;
        return Value;
    }
#if !UE_BUILD_SHIPPING && CSV_PROFILER
    // EndSampling owns both the frame limit and graceful stop. A second, engine-side
    // limit can enqueue a duplicate stop at the end of the same engine frame.
    if (Csv) Csv->BeginCapture(-1, Directory, TEXT("frames.csv"));
#endif
#if !UE_BUILD_SHIPPING && UE_TRACE_ENABLED
    if (bUseEngineProfilers && (Control.Flags & 1))
    {
        if (FTraceAuxiliary::IsConnected())
        {
            TraceState = TEXT("busy");
        }
        else
        {
            TStringBuilder<512> Channels;
            FTraceAuxiliary::GetActiveChannelsString(Channels);
            OriginalChannels = FString(Channels.ToView());
            bRestoreTraceChannels = true;
            bOwnTrace = FTraceAuxiliary::Start(FTraceAuxiliary::EConnectionType::File,
                *(Directory / TEXT("timing.utrace")), TEXT("cpu,gpu,frame,bookmark"));
            TraceState = bOwnTrace ? TEXT("recorded") : TEXT("start-failed");
            if (!bOwnTrace) StopTrace();
        }
    }
#endif
    Started = PreviousFrame = FPlatformTime::Seconds();
    StartCounter = FPlatformTime::Cycles64();
    RenderTiming = MakeShared<FRenderTiming, ESPMode::ThreadSafe>();
    return {};
}

TOptional<BridgeWire::FPerfCaptureResult> FBridgePerfCommand::Tick()
{
    if (RequestId == 0) return {};
    const double Now = FPlatformTime::Seconds();
    if (FinishedSampling == 0.0)
    {
        FSample& Sample = Samples.Add_GetRef({
            (Now - PreviousFrame) * 1000.0,
            FPlatformTime::ToMilliseconds(GGameThreadTime),
            FPlatformTime::ToMilliseconds(GRenderThreadTime),
            FPlatformTime::ToMilliseconds(GDynamicRHI ? RHIGetGPUFrameCycles() : 0),
            FPlatformMemory::GetStats().UsedPhysical
        });
#if PLATFORM_WINDOWS
        Sample.ExternalLod = ExternalLodFrame;
#endif
        PreviousFrame = Now;
        if (Samples.Num() < TargetFrames) return {};
        EndSampling(Now);
    }
#if !UE_BUILD_SHIPPING && UE_TRACE_ENABLED
    // Stop queues the final flush on the trace worker. Do not publish "complete"
    // while our trace is still being written, or interfere with a pre-existing session.
    if (bWaitingForTraceClose && FTraceAuxiliary::IsConnected())
    {
        if (Now - FinishedSampling < 3.0) return {};
        return Finish(Failed);
    }
    bWaitingForTraceClose = false;
#endif
#if !UE_BUILD_SHIPPING && CSV_PROFILER
    if (bCsv)
    {
        const FCsvProfiler& Csv = *FCsvProfiler::Get();
        if (CsvBusy(Csv) && OwnsCsv(Csv, Directory))
        {
            if (Now - FinishedSampling < 3.0) return {};
            return Finish(Failed);
        }
        if (!IFileManager::Get().FileExists(*(Directory / TEXT("frames.csv"))))
        {
            if (IFileManager::Get().FileExists(*(Directory / TEXT("frames.csv.gz"))))
            {
                // Honor the engine's global compression option and provide the requested plain timing CSV too.
                return Finish(Complete);
            }
            return Finish(Failed);
        }
    }
#endif
    return Finish(Complete);
}

void FBridgePerfCommand::EndSampling(double Now)
{
    if (FinishedSampling != 0.0) return;
    FinishedSampling = Now;
    if (RenderTiming)
    {
        FScopeLock Guard(&RenderTiming->Lock);
        RenderTiming->bClosed = true;
        EndCounter = FPlatformTime::Cycles64();
        for (const FEvent& Sample : RenderTiming->Events)
        {
            if (Timing.Num() == TimingLimit) ++DroppedEvents;
            else Timing.Add(Sample);
        }
        DroppedEvents += RenderTiming->Dropped;
    }
    else EndCounter = FPlatformTime::Cycles64();
    RenderTiming.Reset();
    StopTrace();
    StopCsv();
}

BridgeWire::FPerfCaptureResult FBridgePerfCommand::Result(uint32 Id, EStatus Status) const
{
    BridgeWire::FPerfCaptureResult Report;
    Report.RequestId = Id;
    Report.Status = Status;
    Report.Mode = bCsv ? CsvProfiler : Lightweight;
    Report.Path = Directory;
    Report.CapturedFrames = uint16(Samples.Num());
    TArray<double, TInlineAllocator<600>> Times;
    double TotalFrameMs = 0.0, TotalGpuMs = 0.0;
    int32 ValidGpuFrames = 0;
    for (const FSample& Sample : Samples)
    {
        Times.Add(Sample.FrameMs);
        TotalFrameMs += Sample.FrameMs;
        if (Sample.GpuMs > 0.0)
        {
            TotalGpuMs += Sample.GpuMs;
            ++ValidGpuFrames;
        }
    }
    if (!Times.IsEmpty())
    {
        Times.Sort();
        Report.AvgFrameMs = float(TotalFrameMs / Times.Num());
        Report.P95FrameMs = float(Times[FMath::CeilToInt(Times.Num() * 0.95) - 1]);
    }
    Report.AvgGpuMs = ValidGpuFrames > 0 ? float(TotalGpuMs / ValidGpuFrames) : 0.0f;
    return Report;
}

BridgeWire::FPerfCaptureResult FBridgePerfCommand::Finish(EStatus Status)
{
    if (FinishedSampling == 0.0) EndSampling(FPlatformTime::Seconds());
    StopTrace();
    if (Status != Complete) StopCsv();
    auto Report = Result(RequestId, Status);
    if (!WriteReports(Report)) Report.Status = Failed;
    LastResult = Report;
    RequestId = 0;
    bCsv = false;
    return Report;
}

bool FBridgePerfCommand::WriteSettings() const
{
    const auto* VSync = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VSync"));
    return Save(FString::Printf(TEXT("engine=%s\nprotocol=%u\nmode=%s\ntargetFrames=%d\nqualityTier=%d\n")
        TEXT("upscaler=%s\nvsync=%d\nhardwareLighting=%d\nlumenGi=%d\nmegalights=%d\n")
        TEXT("voxelGi=%d\nvoxelGiTier=%d\nvoxelReflectionRoughness=%.2f\ntravelLighting=%d\n"),
        *FEngineVersion::Current().ToString(), BridgeWire::Version,
        bCsv ? TEXT("csv-profiler") : TEXT("lightweight"), TargetFrames, BridgeQuality::PresetTier(),
        BridgeUpscaling::Name(BridgeUpscaling::ObservedMethod()), VSync ? VSync->GetInt() : -1,
        BridgeQuality::HardwareLighting(), BridgeQuality::LumenGiEnabled(), BridgeQuality::MegaLights(),
        BridgeQuality::VoxelGiEnabled(), BridgeQuality::VoxelGiTier(), BridgeQuality::VoxelReflectionRoughness(),
        BridgeQuality::TravelLimited()),
        Directory, TEXT("settings.txt"));
}

bool FBridgePerfCommand::WriteReports(const BridgeWire::FPerfCaptureResult& Report) const
{
    bool bOk = WriteTiming();
    // Never write over a file that the engine profiler owns, including during cancellation.
    const bool bCompressedCsv = bCsv && Report.Status == Complete
        && !IFileManager::Get().FileExists(*(Directory / TEXT("frames.csv")));
    if (!bCsv || bCompressedCsv)
    {
        FString Csv(TEXT("Frame,FrameMs,GameMs,RenderMs,GpuMs,PhysicalBytes\n"));
        for (int32 I = 0; I < Samples.Num(); ++I)
        {
            const FSample& Sample = Samples[I];
            Csv += FString::Printf(TEXT("%d,%.6f,%.6f,%.6f,%.6f,%llu\n"), I, Sample.FrameMs, Sample.GameMs,
                Sample.RenderMs, Sample.GpuMs, static_cast<unsigned long long>(Sample.PhysicalBytes));
        }
        bOk = Save(Csv, Directory, TEXT("frames.csv")) && bOk;
    }
#if PLATFORM_WINDOWS
    if (Samples.ContainsByPredicate([](const FSample& Sample) { return Sample.ExternalLod.bMapped || Sample.ExternalLod.bStreamError; }))
    {
        FString Csv(TEXT("Frame,Source,CommittedSource,Epoch,CommittedEpoch,Revision,AppliedRevision,ConsumedRecords,QueueDepth,")
            TEXT("FullQueuePolls,ReceivedBytes,PageBytes,MeshStagingBytes,ArenaBytes,UploadBytes,Pages,ResidentPages,PendingPages,MaskedPages,")
            TEXT("CoveredSamples,MissingSamples,WaterSpans,ColumnsWithWaterbed,SolidQuads,WaterQuads,SolidBatches,WaterBatches,")
            TEXT("DecodeMs,MeshMs,FirstGpuCommitMs,StreamError,MemoryPressure,")
            TEXT("MeshPagesBuilt,MeshBatches,CoalescedBatches,CoalescedRecords,CoalesceStagingRetries,DuplicatePages,SlopedWaterQuads,")
            TEXT("WaitingMaterialPages,UnavailableMaterialPages,PendingMaterialBytes,StagingPagesRemaining,UploadFencesPending,")
            TEXT("BootstrapWaitingForDrawable,BootstrapEpoch,BootstrapRevision,DrawablePublicationEpoch,DrawablePublicationRevision,")
            TEXT("DrawablePublicationRenderFrame,PublishedOwnershipSource,PublishedOwnershipEpoch,CoveragePublication,CoverageAppliedPublication,")
            TEXT("QueuedPageChanges,QueuedPageBytes,BlockedPageChanges,StagingStop,StagingCapacityFailures,StagingRollbacks,")
            TEXT("StagingDependencyPages,StagingRequiredBytes,StagingAvailableBytes,SuppressedDhPages,")
            TEXT("VoxyModelsUploaded,VoxyAtlasBytes,VoxyAtlasUploadBytes,VoxyAtlasError,")
            TEXT("VoxyModels,VoxyTexturesReady,PendingVoxyTextureBytes,WaitingVoxyModelPages,UnavailableVoxyModelPages\n"));
        for (int32 I = 0; I < Samples.Num(); ++I)
        {
            const auto& E = Samples[I].ExternalLod;
            using MinecraftVoxelClipmap::ExternalLodSourceName;
            Csv += FString::Printf(TEXT("%d,%s,%s,%u,%u,%llu,%llu,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%d,%d,%d,%d,")
                TEXT("%lld,%lld,%lld,%lld,%lld,%lld,%d,%d,%.6f,%.6f,%.6f,%d,%d,%lld,%lld,%lld,%lld,%lld,%lld,%lld"),
                I, ExternalLodSourceName(E.Source), ExternalLodSourceName(E.CommittedSource), E.Epoch, E.CommittedEpoch,
                E.Revision, E.AppliedRevision, E.ConsumedRecords, E.QueueDepth, E.FullQueuePolls, E.ReceivedBytes,
                E.PageBytes, E.MeshStagingBytes, E.ArenaBytes, E.UploadBytes, E.Pages, E.ResidentPages, E.PendingPages,
                E.MaskedPages, E.CoveredSamples, E.MissingSamples, E.WaterSpans, E.WaterbedSpans, E.SolidQuads, E.WaterQuads,
                E.SolidBatches, E.WaterBatches, E.DecodeMs, E.MeshMs, E.FirstGpuCommitMs, int32(E.bStreamError), int32(E.bMemoryPressure),
                E.MeshPagesBuilt, E.MeshBatches, E.CoalescedBatches, E.CoalescedRecords, E.CoalesceStagingRetries,
                E.DuplicatePages, E.SlopedWaterQuads);
            Csv += FString::Printf(TEXT(",%d,%d,%lld,%d,%d,%d,%u,%llu,%u,%llu,%u,%s,%u,%llu,%llu"),
                E.WaitingMaterialPages, E.UnavailableMaterialPages, E.PendingMaterialBytes, E.StagingPagesRemaining, E.UploadFencesPending,
                E.BootstrapWaitingForDrawable, E.BootstrapEpoch, E.BootstrapRevision, E.DrawablePublicationEpoch,
                E.DrawablePublicationRevision, E.DrawablePublicationRenderFrame, ExternalLodSourceName(E.PublishedOwnershipSource),
                E.PublishedOwnershipEpoch, E.Coverage.Publication, E.Coverage.AppliedPublication);
            Csv += FString::Printf(TEXT(",%d,%lld,%d,%s,%lld,%lld,%d,%lld,%lld,%d,%d,%lld,%lld,%d"), E.QueuedPageChanges, E.QueuedPageBytes,
                E.BlockedPageChanges, MinecraftVoxelClipmap::ExternalLodStagingStopName(E.StagingStop),
                E.StagingCapacityFailures, E.StagingRollbacks, E.StagingDependencyPages, E.StagingRequiredBytes, E.StagingAvailableBytes,
                E.SuppressedDhPages, E.VoxyModelsUploaded, E.VoxyAtlasBytes, E.VoxyAtlasUploadBytes, int32(E.bVoxyAtlasError));
            Csv += FString::Printf(TEXT(",%d,%d,%lld,%d,%d\n"), E.VoxyModels, E.VoxyTexturesReady,
                E.PendingVoxyTextureBytes, E.WaitingVoxyModelPages, E.UnavailableVoxyModelPages);
        }
        bOk = Save(Csv, Directory, TEXT("lod_frames.csv")) && bOk;
    }
#endif
    const double Seconds = (FinishedSampling > 0.0 ? FinishedSampling : FPlatformTime::Seconds()) - Started;
    TArray<double> FrameTimes;
    int32 Hitches = 0;
    for (const FSample& Sample : Samples)
    {
        FrameTimes.Add(Sample.FrameMs);
        Hitches += Sample.FrameMs >= 100.0;
    }
    FrameTimes.Sort();
    const double P99 = FrameTimes.IsEmpty() ? 0.0 : FrameTimes[FMath::CeilToInt(FrameTimes.Num() * 0.99) - 1];
    const int32 GpuFrames = Samples.FilterByPredicate([](const FSample& Sample) { return Sample.GpuMs > 0; }).Num();
    bOk = Save(FString::Printf(TEXT("{\"requestId\":%u,\"status\":%u,\"mode\":%u,\"capturedFrames\":%u,")
        TEXT("\"targetFrames\":%d,\"elapsedSeconds\":%.6f,\"avgFrameMs\":%.6f,\"p95FrameMs\":%.6f,")
        TEXT("\"p99FrameMs\":%.6f,\"framesOverOrAt100Ms\":%d,\"timingDropped\":%d,\"invalidClocks\":%d,")
        TEXT("\"avgGpuMs\":%.6f,\"gpuSamples\":%d,\"trace\":\"%s\"}\n"),
        Report.RequestId, uint32(Report.Status), uint32(Report.Mode), uint32(Report.CapturedFrames),
        TargetFrames, Seconds, Report.AvgFrameMs, Report.P95FrameMs, P99, Hitches, DroppedEvents, InvalidClocks, Report.AvgGpuMs, GpuFrames, *TraceState),
        Directory, TEXT("summary.json")) && bOk;
    return Save(FString::Printf(TEXT("status=%u\ntrace=%s\n"), uint32(bOk ? Report.Status : Failed), *TraceState),
        Directory, TEXT("status.txt")) && bOk;
}

void FBridgePerfCommand::ResetSceneTiming()
{
    ResolveLocalLook(false);
    WorldStamp = 0;
    WorldBatch = 0;
    ++TimingGeneration;
}

FBridgePerfCommand::FStamp FBridgePerfCommand::ReadStamp(BridgeWire::FReader Reader, double* SampleAt)
{
    const uint32 Id = Reader.U32();
    const bool bRequested = IsCapturing() && Id == RequestId;
    if (!bRequested && !SampleAt) return {};
    if (SampleAt) *SampleAt = 0.0;
    const uint64 Counter = Reader.U64();
    const uint64 Frequency = Reader.U64();
    const uint64 Now = FPlatformTime::Cycles64();
    // Both processes read QPC on Windows and mach_absolute_time on macOS.
    if (!Counter || Counter > Now || FMath::Abs(double(Frequency) * FPlatformTime::GetSecondsPerCycle64() - 1.0) > 1.e-8 ||
        FPlatformTime::ToSeconds64(Now - Counter) > 120.0)
    {
        if (bRequested) ++InvalidClocks;
        return {};
    }
    // Convert by age, since Seconds() and Cycles64() need not have the same epoch.
    if (SampleAt) *SampleAt = FPlatformTime::Seconds() - FPlatformTime::ToSeconds64(Now - Counter);
    return bRequested ? FStamp{Counter, TimingGeneration} : FStamp{};
}

void FBridgePerfCommand::Event(EStage Stage, uint32 Scene, uint64 Key, double Ms)
{
    Mark(Stage, Scene, Key, 0, 0, Ms);
}

void FBridgePerfCommand::Mark(EStage Stage, uint32 Scene, uint64 Key, uint64 Detail, uint64 Counter, double Value)
{
    if (!IsCapturing()) return;
    if (Timing.Num() >= TimingLimit)
    {
        ++DroppedEvents;
        return;
    }
    const uint64 Now = FPlatformTime::Cycles64();
    if (Counter && (Counter < StartCounter || Counter > Now))
    {
        ++InvalidClocks;
        return;
    }
    const int32 Index = Timing.Add(FEvent{GFrameCounter, Key, Counter ? Counter : Now, Detail, Scene, Stage, Value});
    if (Stage == EStage::LookInputLocal) PendingMouseSamples.Add(Index);
}

void FBridgePerfCommand::ResolveLocalLook(bool bAdopted)
{
    // A camera transform consumes every local delta since the previous transform.
    // Pair all of them with one timestamp, including the oldest sample in this frame.
    if (PendingMouseSamples.IsEmpty()) return;
    if (IsCapturing())
    {
        const uint64 At = FPlatformTime::Cycles64();
        const EStage Outcome = bAdopted ? EStage::LookLocalAdopt : EStage::LookLocalCancelled;
        for (int32 Index : PendingMouseSamples)
        {
            const FEvent Sample = Timing[Index];
            Mark(Outcome, Sample.Scene, Sample.Key, Sample.Detail, At);
        }
    }
    PendingMouseSamples.Reset();
}

void FBridgePerfCommand::MarkTerrainRender(const TSharedPtr<FRenderTiming, ESPMode::ThreadSafe>& Capture,
    uint32 Scene, uint64 GameFrame, TArrayView<const FRenderMarker> Markers)
{
    if (!Capture) return;
    FScopeLock Guard(&Capture->Lock);
    if (Capture->bClosed) return;
    const uint64 Now = FPlatformTime::Cycles64();
    for (const FRenderMarker& Marker : Markers)
    {
        if (Capture->Events.Num() == TimingLimit) ++Capture->Dropped;
        else Capture->Events.Add({GameFrame, Marker.Key, Now, Marker.Detail, Scene, EStage::EditRenderApplied, 0.0});
    }
}

void FBridgePerfCommand::CommitEdit(uint32 Scene, uint64 Token, FStamp& Stamp)
{
    const uint64 Counter = Stamp.Generation == TimingGeneration ? Stamp.Counter : 0;
    Stamp = {};
    if (Counter && IsCapturing())
        Event(EStage::EditSubmit, Scene, Token, FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - Counter) * 1000.0);
}

void FBridgePerfCommand::PresentWorld(uint32 Scene, uint32 Batch, FStamp Stamp)
{
    WorldStamp = Stamp.Generation == TimingGeneration ? Stamp.Counter : 0;
    WorldBatch = Batch;
    if (WorldStamp) Event(EStage::WorldSubmit, Scene, Batch, FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - WorldStamp) * 1000.0);
}

void FBridgePerfCommand::LookAck(uint32 Scene, uint32 Serial, double DurationMs, uint32 CaptureId)
{
    Mark(EStage::LookAck, Scene, Serial, CaptureId, 0, DurationMs);
}

void FBridgePerfCommand::FrameEnd(uint32 Scene, uint64 CameraSequence, double BridgeMs, double NearMs, double EnvironmentMs)
{
    if (WorldStamp)
        Event(EStage::WorldAge, Scene, WorldBatch, FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - WorldStamp) * 1000.0);
    Event(EStage::Bridge, Scene, CameraSequence, BridgeMs);
    Event(EStage::Near, Scene, CameraSequence, NearMs);
    Event(EStage::Environment, Scene, CameraSequence, EnvironmentMs);
}

bool FBridgePerfCommand::WriteTiming() const
{
    static const TCHAR* Names[] = { TEXT("lookAck"), TEXT("editSubmit"), TEXT("worldBatchAdopt"),
        TEXT("worldBatchAge"), TEXT("bridgeTick"), TEXT("nearTerrain"), TEXT("environment"),
        TEXT("editDescriptor"), TEXT("editDecodeDispatched"), TEXT("editDecodeStart"), TEXT("editDecodeEnd"),
        TEXT("editHarvest"), TEXT("editStaged"), TEXT("editRenderApplied"), TEXT("editSuperseded"),
        TEXT("editDropped"), TEXT("editBatchCommit"), TEXT("lookInputLocal"), TEXT("lookInputRemote"),
        TEXT("lookLocalAdopt"), TEXT("lookRemoteSent"), TEXT("lookCameraCorrection"), TEXT("worldReceived"),
        TEXT("worldReplaced"), TEXT("hudGpuReady"), TEXT("hudGpuSuperseded"), TEXT("hudGpuComposite"),
        TEXT("hudCpuReceived"), TEXT("hudCpuSuperseded"), TEXT("hudCpuUploaded"), TEXT("hudCpuComposite"),
        TEXT("worldApplied"), TEXT("worldInstanceAdopted"), TEXT("worldInstanceMissing"), TEXT("lookLocalCancelled") };
    static_assert(UE_ARRAY_COUNT(Names) == int32(EStage::Count));
    TArray<double> Values[int32(EStage::Count)];
    FString Csv(TEXT("GameFrame,Scene,Stage,Sequence,Milliseconds,Counter,Detail\n"));
    for (const FEvent& Item : Timing)
    {
        if (Item.Stage <= EStage::Environment) Values[int32(Item.Stage)].Add(Item.Ms);
        Csv += FString::Printf(TEXT("%llu,%u,%s,%llu,%.6f,%llu,%llu\n"), Item.Frame, Item.Scene,
            Names[int32(Item.Stage)], Item.Key, Item.Ms, Item.Counter, Item.Detail);
    }
    FString Summary(TEXT("Stage,Samples,P50Ms,P95Ms,P99Ms,MaxMs\n"));
    for (int32 I = 0; I <= int32(EStage::Environment); ++I)
    {
        auto& Series = Values[I];
        if (Series.IsEmpty())
        {
            Summary += FString::Printf(TEXT("%s,0,,,,\n"), Names[I]);
            continue;
        }
        Series.Sort();
        const auto P = [&](int32 Percent) { return Series[(Series.Num() * Percent - 1) / 100]; };
        Summary += FString::Printf(TEXT("%s,%d,%.6f,%.6f,%.6f,%.6f\n"), Names[I], Series.Num(), P(50), P(95), P(99), Series.Last());
    }
    return Save(Csv, Directory, TEXT("bridge-timing.csv")) && Save(Summary, Directory, TEXT("bridge-percentiles.csv")) &&
        Save(FString::Printf(TEXT("{\"requestId\":%u,\"session\":\"%llu\",\"frequency\":%llu,\"start\":%llu,\"end\":%llu}\n"),
            RequestId, SessionId, uint64(FMath::RoundToInt64(1.0 / FPlatformTime::GetSecondsPerCycle64())),
            StartCounter, EndCounter), Directory, TEXT("bridge-clock.json"));
}

void FBridgePerfCommand::StopTrace()
{
#if !UE_BUILD_SHIPPING && UE_TRACE_ENABLED
    if (bOwnTrace)
    {
        FTraceAuxiliary::Stop();
        bWaitingForTraceClose = FTraceAuxiliary::IsConnected();
    }
    if (bRestoreTraceChannels)
    {
        TStringBuilder<512> Current;
        FTraceAuxiliary::GetActiveChannelsString(Current);
        TArray<FString> Now, Before;
        FString(Current.ToView()).ParseIntoArray(Now, TEXT(","), true);
        OriginalChannels.ParseIntoArray(Before, TEXT(","), true);
        for (const FString& Name : Now)
            if (!Before.Contains(Name)) FTraceAuxiliary::DisableChannels(*Name);
        for (const FString& Name : Before)
            if (!Now.Contains(Name)) FTraceAuxiliary::EnableChannels(*Name);
    }
#endif
    bOwnTrace = false;
    bRestoreTraceChannels = false;
    OriginalChannels.Reset();
}

void FBridgePerfCommand::StopCsv()
{
#if !UE_BUILD_SHIPPING && CSV_PROFILER
    if (!bCsv) return;
    FCsvProfiler* Csv = FCsvProfiler::Get();
    if (OwnsCsv(*Csv, Directory))
    {
        if (Csv->IsCapturing() && !Csv->IsEndCapturePending()) Csv->EndCapture();
        return;
    }
    // A Start followed by Cancel in the same actor tick can precede the CSV profiler's begin-frame callback.
    FTSTicker::GetCoreTicker().AddTicker(TEXT("VoxGlintCancelCsv"), 0.0f, [Path = Directory, Remaining = 2](float) mutable
    {
        FCsvProfiler* Pending = FCsvProfiler::Get();
        if (!OwnsCsv(*Pending, Path)) return --Remaining > 0;
        if (Pending->IsCapturing() && !Pending->IsEndCapturePending()) Pending->EndCapture();
        return false;
    });
#endif
}

void FBridgePerfCommand::CancelIfRunning()
{
    if (RequestId != 0) Finish(Cancelled);
    LastResult.Reset();
}
