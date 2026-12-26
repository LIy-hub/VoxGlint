#pragma once

#include "BridgeWire.h"
#include "HAL/CriticalSection.h"
#if PLATFORM_WINDOWS
#include "ClipmapExternalLod.h"
#endif

class FBridgePerfCommand
{
public:
    enum EStatus : uint8 { Complete, Running, Busy, Invalid, Cancelled, Failed, Idle };
    enum EMode : uint8 { Lightweight = 1, CsvProfiler = 2 };
    static constexpr uint8 FlagFinishGracefully = 2;

    explicit FBridgePerfCommand(FString InRoot = {}, bool bInUseEngineProfilers = true);
    ~FBridgePerfCommand();

    static int32 FrameLimit(uint16 Requested);
    TOptional<BridgeWire::FPerfCaptureResult> Handle(const BridgeWire::FPerfCaptureControl& Control, bool bPhoto,
        uint64 Session = 0);
    TOptional<BridgeWire::FPerfCaptureResult> Tick();
#if PLATFORM_WINDOWS
    void SetExternalLodFrame(const MinecraftVoxelClipmap::FExternalLodStatus& Status) { ExternalLodFrame = Status; }
#endif
    bool IsCapturing() const { return RequestId != 0 && FinishedSampling == 0.0; }
    void CancelIfRunning();

    // These timestamps end at software observation points before GPU scanout.
    static constexpr int32 StampBytes = 20;
    // Captured work can outlive both its scene and its diagnostic request.
    // Store the validated stamp with the work instead of retaining its token.
    struct FStamp
    {
        uint64 Counter = 0;
        uint64 Generation = 0;
    };
    FStamp ReadStamp(BridgeWire::FReader Reader, double* SampleAt = nullptr);
    void CommitEdit(uint32 Scene, uint64 Token, FStamp& Stamp);
    void PresentWorld(uint32 Scene, uint32 Batch, FStamp Stamp);
    void LookAck(uint32 Scene, uint32 Serial, double DurationMs, uint32 CaptureId = 0);
    void FrameEnd(uint32 Scene, uint64 CameraSequence, double BridgeMs, double NearMs, double EnvironmentMs);
    void ResetSceneTiming();
    void ResolveLocalLook(bool bAdopted);

    enum class EStage : uint8
    {
        LookAck, EditSubmit, WorldSubmit, WorldAge, Bridge, Near, Environment,
        EditDescriptor, EditDecodeDispatched, EditDecodeStart, EditDecodeEnd, EditHarvest,
        EditStaged, EditRenderApplied, EditSuperseded, EditDropped, EditBatchCommit,
        LookInputLocal, LookInputRemote, LookLocalAdopt, LookRemoteSent, LookCameraCorrection,
        WorldReceived, WorldReplaced, HudGpuReady, HudGpuSuperseded, HudGpuComposite,
        HudCpuReceived, HudCpuSuperseded, HudCpuUploaded, HudCpuComposite,
        WorldApplied, WorldInstanceAdopted, WorldInstanceMissing, LookLocalCancelled, Count
    };
    bool Tracks(FStamp Stamp) const { return IsCapturing() && Stamp.Counter != 0 && Stamp.Generation == TimingGeneration; }
    bool ContainsCounter(uint64 Counter) const { return IsCapturing() && Counter != 0 && Counter >= StartCounter; }
    void Mark(EStage Stage, uint32 Scene, uint64 Key, uint64 Detail = 0, uint64 Counter = 0, double Value = 0);

    struct FRenderMarker
    {
        uint64 Key = 0;
        uint64 Detail = 0;
    };
    class FRenderTiming;
    TSharedPtr<FRenderTiming, ESPMode::ThreadSafe> GetRenderTiming() const { return IsCapturing() ? RenderTiming : nullptr; }
    static void MarkTerrainRender(const TSharedPtr<FRenderTiming, ESPMode::ThreadSafe>& Capture,
        uint32 Scene, uint64 GameFrame, TArrayView<const FRenderMarker> Markers);

private:
    struct FSample
    {
        double FrameMs, GameMs, RenderMs, GpuMs;
        uint64 PhysicalBytes;
#if PLATFORM_WINDOWS
        MinecraftVoxelClipmap::FExternalLodStatus ExternalLod;
#endif
    };

    BridgeWire::FPerfCaptureResult Result(uint32 Id, EStatus Status) const;
    BridgeWire::FPerfCaptureResult Finish(EStatus Status);
    void EndSampling(double Now);
    bool WriteReports(const BridgeWire::FPerfCaptureResult& Report) const;
    bool WriteSettings() const;
    void StopTrace();
    void StopCsv();

    FString Root;
    bool bUseEngineProfilers;
    FString Directory;
    FString TraceState;
    FString OriginalChannels;
    bool bOwnTrace = false;
    bool bWaitingForTraceClose = false;
    bool bRestoreTraceChannels = false;
    bool bCsv = false;
    uint32 RequestId = 0;
    int32 TargetFrames = 0;
    double Started = 0.0;
    double PreviousFrame = 0.0;
    double FinishedSampling = 0.0;
    TArray<FSample> Samples;
    struct FEvent
    {
        uint64 Frame, Key, Counter, Detail;
        uint32 Scene;
        EStage Stage;
        double Ms;
    };
    void Event(EStage Stage, uint32 Scene, uint64 Key, double Ms);
    bool WriteTiming() const;
    TArray<FEvent> Timing;
    TArray<int32, TInlineAllocator<16>> PendingMouseSamples;
    uint64 TimingGeneration = 0;
    uint64 SessionId = 0;
    uint64 StartCounter = 0;
    uint64 EndCounter = 0;
    TSharedPtr<FRenderTiming, ESPMode::ThreadSafe> RenderTiming;
    uint64 WorldStamp = 0;
    uint32 WorldBatch = 0;
    int32 DroppedEvents = 0;
    int32 InvalidClocks = 0;
#if PLATFORM_WINDOWS
    MinecraftVoxelClipmap::FExternalLodStatus ExternalLodFrame;
#endif
    TOptional<BridgeWire::FPerfCaptureResult> LastResult;
};
