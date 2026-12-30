#include "BridgeViewer.h"

#include "BridgeViewportClient.h"
#include "SocketSubsystem.h"
#include "Sockets.h"

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftInput, Log, All);

void ABridgeViewer::CloseMinecraft()
{
    if (!SessionSockets.HasClient() || !WindowHandoff.IsSingleWindow() || OutboundTail.IsCloseSent() || WindowHandoff.IsDetaching())
    {
        return;
    }
    if (OutboundTail.FileOffset() != 0 && (!FlushFileDrop() || OutboundTail.FileOffset() != 0))
    {
        return;
    }
    int32 Sent = 0;
    if (InputState.GetOffset() > 0 && (!SendClient(InputState.GetCurrentData(), InputState.GetRemaining(), Sent) ||
        InputState.GetOffset() + Sent != InputState.GetSize()))
    {
        return;
    }
    if (InputState.GetOffset() > 0) RecordCandidateSent();
    InputState.ResetOffset();
    TerrainLeaseBook.AbandonEncodedPrefix();
    InputState.ClearPending();
    constexpr uint8 CloseFrame[] = {0, 0, 0, 1, uint8(BridgeWire::EMessage::Close)};
    OutboundTail.SetCloseSent(SendClient(CloseFrame, sizeof(CloseFrame), Sent) && Sent == int32(sizeof(CloseFrame)));
}

bool ABridgeViewer::ApplyInputAvailability(BridgeWire::FReader Reader, int32 Size)
{
    if (Size != 1)
    {
        return false;
    }
    const uint8 Mode = Reader.Byte();
    if (Mode > uint8(BridgeWire::EInputMode::Keyboard))
    {
        return false;
    }
    if (WindowHandoff.IsDetaching())
    {
        return true;
    }
    InputState.SetMode(static_cast<BridgeWire::EInputMode>(Mode));
    if (!IsGameplayInput())
    {
        InputState.ClearLook();
        CameraTiming.ClearPendingLook();
        PerfCapture.ResolveLocalLook(false);
        InputState.MarkDirtyIf(InputState.GetCapture() != 0);
    }
    UE_CLOG(bTrace, LogMinecraftInput, Display, TEXT("Minecraft input mode %u."), uint32(Mode));
    if (InputState.GetMode() == BridgeWire::EInputMode::Unavailable)
    {
        if (UBridgeViewportClient* Viewport = InputViewport.Get())
        {
            // A delayed unavailable can arrive after the viewport regained focus.
            // Re-arm only for a live managed capture; Detach disables auto-capture.
            Viewport->ReleaseControl(TEXT("Minecraft gameplay unavailable"), WindowHandoff.IsRuntime());
        }
    }
    return true;
}

bool ABridgeViewer::StartControl()
{
    if (!InputState.BeginCapture({SessionSockets.HasClient(), Session.IsReady(), WindowHandoff.IsDetaching(),
        WindowHandoff.IsSingleWindow(), WindowHandoff.GetPresentingWindow() != 0, CameraPose.Frames() != 0, Height != 0, bool(UiTexture)}))
    {
        return false;
    }
    LocalLook.InvalidateSync();
    PollControlShm();
    if (!IsZeroLatencyLookReady())
    {
        PublishLocalLook(0, false);
    }
    InputState.MarkDirty();
    UE_LOG(LogMinecraftInput, Verbose, TEXT("Control captured (%u)."), InputState.GetCapture());
    return true;
}

void ABridgeViewer::StopControl(const TCHAR* Reason)
{
    if (InputState.GetCapture() == 0)
    {
        return;
    }
    UE_LOG(LogMinecraftInput, Verbose, TEXT("Control released (%u): %s."), InputState.GetCapture(), Reason);
    InputState.ReleaseCapture();
    LocalLook.InvalidateSync();
    PublishLocalLook(0, false);
    InputState.ClearLook();
    CameraTiming.ClearPendingLook();
    PerfCapture.ResolveLocalLook(false);
    InputState.ClearEvents();
    // A partially written frame must finish before its release, but an unsent one can be discarded.
    if (InputState.CanAbandonUnsent())
    {
        HudState.RestoreUnsentRelease(InputState.GetEncodedReleaseMask());
        TerrainLeaseBook.AbandonEncodedPrefix();
        InputState.AbandonUnsent();
    }
    InputState.MarkDirty();
}

void ABridgeViewer::AddControlLook(float DX, float DY)
{
    if (!InputState.CanAcceptLook(DX, DY))
    {
        return;
    }
    using namespace BridgeWire;
    const double Now = FPlatformTime::Seconds();
    const uint64 Counter = PerfCapture.IsCapturing() ? FPlatformTime::Cycles64() : 0;
    if (bTrace || PerfCapture.IsCapturing())
    {
        CameraTiming.RecordLookInput(Now);
    }
    PollControlShm();
    PollVisualEffectsShm();
    if (IsZeroLatencyLookReady())
    {
        // Exact match to Minecraft 26.2 MouseHandler::turnPlayer + Entity::turn (including GCD step size).
        const double Factor = (bHasVisualEffects && VisualEffects.WorldSerial == SceneState.Serial() &&
            VisualEffects.EffectiveMouseFactor > 0.0 && FMath::IsFinite(VisualEffects.EffectiveMouseFactor))
            ? VisualEffects.EffectiveMouseFactor : McState.MouseFactor;
        const double DeltaX = double(DX) * Factor * ((McState.Flags & BridgeShm::FlagInvertX) ? -1.0 : 1.0);
        const double DeltaY = double(DY) * Factor * ((McState.Flags & BridgeShm::FlagInvertY) ? -1.0 : 1.0);
        LocalLook.AddDelta(DeltaX, DeltaY);
        if (++NextLookSerial == 0)
        {
            ++NextLookSerial;
        }
        if (bTrace || PerfCapture.IsCapturing())
        {
            CameraTiming.RecordLocalLook(NextLookSerial, Now);
        }
        PublishLocalLook(NextLookSerial, true);
        if (Counter)
        {
            PerfCapture.Mark(FBridgePerfCommand::EStage::LookInputLocal, SceneState.Serial(), NextLookSerial, InputState.GetCapture(), Counter);
        }
        return;
    }
    CameraTiming.RememberRemoteCounter(Counter);
    InputState.AccumulateLook(DX, DY);
}

bool ABridgeViewer::AddControlEvent(const BridgeWire::FInputEvent& Event)
{
    if (!InputState.GetCapture())
    {
        return false;
    }
    using BridgeWire::EInputAction;
    if (InputState.IsEventQueueFull())
    {
        if (UBridgeViewportClient* Viewport = InputViewport.Get())
        {
            Viewport->RequestControlRelease(TEXT("input queue full"));
        }
        return true;
    }
    InputState.Enqueue(Event);
    // A gameplay edge can still catch the next MC tick while Slate is dispatching
    // input. Don't fragment pointer motion, overtake partial writes or re-enter
    // viewport teardown from an input callback. Tick handles fatal send errors.
    const bool bEdge = Event.Action == EInputAction::Press || Event.Action == EInputAction::Release ||
        Event.Action == EInputAction::GameplayDown || Event.Action == EInputAction::GameplayUp;
    if (bEdge && IsGameplayInput() && IsInGameThread() && !InputState.HasFailed() &&
        !OutboundTail.HasAuxClose() && CanStartOutboundFrame())
    {
        InputState.SetWriteFailed(!FlushInput(true));
    }
    UE_CLOG(bTrace && IsGameplayInput() && Event.Action < EInputAction::Character, LogMinecraftInput,
        Display, TEXT("Key scan=0x%03x action=%u modifiers=0x%02x."),
        Event.Value, uint32(Event.Action), uint32(Event.Flags));
    UE_CLOG(bTrace && Event.Action >= EInputAction::PointerDown, LogMinecraftInput,
        Display, TEXT("Mouse action=%u value=0x%08x flags=0x%02x."), uint32(Event.Action), Event.Value, uint32(Event.Flags));
    return true;
}

void ABridgeViewer::UpdateReportedViewport()
{
    const UBridgeViewportClient* Viewport = InputViewport.Get();
    if (!WindowHandoff.HasWindow() || !Viewport)
    {
        return;
    }
    const FIntPoint Size = Viewport->GetBridgeViewportSize();
    if (!ViewportState.Observe({Size.X, Size.Y}))
    {
        return;
    }
    if (WindowHandoff.IsSingleWindow() && WindowHandoff.GetPresentingWindow())
    {
        HudState.SetOpaque(false);
    }
    // A minimized or oversized viewport retains the last supported request for input.
    if (!ViewportState.FinishObservation({Size.X, Size.Y}, BridgeWire::IsUiSize(Size.X, Size.Y)))
    {
        return;
    }
    InputState.MarkDirty();
    UE_CLOG(bTrace, LogMinecraftInput, Display, TEXT("Minecraft viewport generation=%u size=%dx%d."),
        ViewportState.GetGeneration(), Size.X, Size.Y);
}

bool ABridgeViewer::FlushInput(bool bControlOnly)
{
    if (!SessionSockets.HasClient())
    {
        return true;
    }
    if (!FlushSessionReply())
    {
        return false;
    }
    if (Session.IsReplyPending() || !Session.IsReady())
    {
        return true;
    }
    if (OutboundTail.FileOffset() != 0)
    {
        if (!FlushFileDrop())
        {
            return false;
        }
        if (OutboundTail.FileOffset() != 0)
        {
            return true;
        }
    }
    if (WindowHandoff.IsDetaching() && InputState.GetOffset() == 0)
    {
        return FlushPresentationReply();
    }
    if (!WindowHandoff.HasWindow())
    {
        return true;
    }
    const double Now = FPlatformTime::Seconds();
    if (!bControlOnly)
    {
        if (UBridgeViewportClient* Viewport = InputViewport.Get(); Viewport && WindowHandoff.CanPollWindow())
        {
            InputState.MarkDirtyIf(WindowHandoff.PollPresentingWindow([Viewport]() { return Viewport->PollMinecraftPresentation(); }));
        }
        if (SceneState.PublishReady([this] { return CameraPose.Frames() > 0; }, [this] { return GetPendingSectionCount(); }))
        {
            InputState.MarkDirty();
        }
        SampleDebugStats(Now);
    }
    for (int32 I = 0; I < 2; ++I)
    {
        if (!InputState.IsPending())
        {
            if (!InputState.NeedsFrame([this]() { return TerrainLeaseBook.HasPendingReleases(); }, Now))
            {
                return bControlOnly || FlushFileDrop();
            }
            if (!EncodeInput(Now)) return false;
        }
        int32 Sent = 0;
        if (!SendClient(InputState.GetCurrentData(), InputState.GetRemaining(), Sent))
        {
            const auto Error = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode();
            return Error == SE_EWOULDBLOCK;
        }
        if (!InputState.Advance(Sent))
        {
            return true;
        }
        RecordCandidateSent();
        if ((bTrace || PerfCapture.IsCapturing()) && CameraTiming.RecordRemoteLookSent(EncodedLookSerial))
        {
            PerfCapture.Mark(FBridgePerfCommand::EStage::LookRemoteSent, SceneState.Serial(), EncodedLookSerial);
        }
        if (!TerrainLeaseBook.FinishEncodedPrefix(InputState.GetOffset(), InputState.GetSize())) return false;
        InputState.CompleteFrame();
        if (WindowHandoff.IsDetaching())
        {
            return FlushPresentationReply();
        }
    }
    return true;
}

bool ABridgeViewer::ApplyRuntimePresentation(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != RuntimePresentationBytes)
    {
        return false;
    }
    const auto Command = static_cast<EPresentationCommand>(Reader.Byte());
    const uint32 Transition = Reader.U32();
    if (Transition == 0)
    {
        return false;
    }
    UBridgeViewportClient* Viewport = InputViewport.Get();
    switch (Command)
    {
        case EPresentationCommand::Prepare:
            if (!WindowHandoff.Prepare(Transition))
            {
                return false;
            }
            UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff prepareReceived transition=%u scene=%u viewport=%u qpc=%llu"),
                Transition, SceneState.Serial(), ViewportState.GetGeneration(), FPlatformTime::Cycles64());
            if (Viewport)
            {
                Viewport->HoldMinecraftWorld(true);
            }
            return true;
        case EPresentationCommand::Grant:
            if (!WindowHandoff.Grant(Transition))
            {
                return false;
            }
            UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff grantReceived transition=%u scene=%u viewport=%u readyScene=%u qpc=%llu"),
                Transition, SceneState.Serial(), ViewportState.GetGeneration(), SceneState.Ready(), FPlatformTime::Cycles64());
            if (Viewport)
            {
                Viewport->HoldMinecraftWorld(false);
            }
            return true;
        case EPresentationCommand::Detach:
            if (!WindowHandoff.Detach(Transition))
            {
                return false;
            }
            UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff detachReceived transition=%u scene=%u viewport=%u qpc=%llu"),
                Transition, SceneState.Serial(), ViewportState.GetGeneration(), FPlatformTime::Cycles64());
            if (Viewport)
            {
                Viewport->ReleaseMinecraftPresentation();
            }
            StopControl(TEXT("VoxGlint mode switch"));
            InputState.SetMode(EInputMode::Unavailable);
            ResetGpuUi();
            WindowHandoff.EncodeReleasedReply(Transition);
            return true;
        case EPresentationCommand::Exit:
            if (!WindowHandoff.CanExit(Transition))
            {
                return false;
            }
            UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff exitReceived transition=%u scene=%u viewport=%u qpc=%llu"),
                Transition, SceneState.Serial(), ViewportState.GetGeneration(), FPlatformTime::Cycles64());
            RequestEngineExit(TEXT("VoxGlint mode switch"));
            return true;
        default:
            return false;
    }
}

bool ABridgeViewer::FlushPresentationReply()
{
    if (WindowHandoff.IsReplyPending())
    {
        int32 Sent = 0;
        if (!SendClient(WindowHandoff.GetReplyCurrentData(), WindowHandoff.GetReplyRemaining(), Sent))
        {
            return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode() == SE_EWOULDBLOCK;
        }
        if (WindowHandoff.AdvanceReply(Sent))
        {
            UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff releasedSent transition=%u scene=%u viewport=%u qpc=%llu"),
                WindowHandoff.GetTransition(), SceneState.Serial(), ViewportState.GetGeneration(), FPlatformTime::Cycles64());
        }
    }
    return true;
}

void ABridgeViewer::RecordCandidateSent()
{
    if (!WindowHandoff.OnInputSent()) return;
    const auto Candidate = WindowHandoff.GetEncodedCandidate();
    UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff candidateSent transition=%u scene=%u viewport=%u readyScene=%u qpc=%llu"),
        Candidate.Transition, Candidate.Scene, Candidate.Viewport, Candidate.ReadyScene, FPlatformTime::Cycles64());
}

bool ABridgeViewer::AddDroppedFiles(const TArray<FString>& Files)
{
    using namespace BridgeWire;
    if (!SessionSockets.HasClient() || !Session.IsReady() || (WindowHandoff.IsSingleWindow() && !WindowHandoff.GetPresentingWindow()) || !IsScreenInput() ||
        Files.IsEmpty() || Files.Num() > MaxDroppedFiles || OutboundTail.HasFileFrame())
    {
        return false;
    }
    TArray<uint8> Frame;
    Frame.SetNumUninitialized(10);
    Frame[4] = uint8(EMessage::FileDrop);
    WriteBigEndian(Frame.GetData() + 5, SceneState.Serial());
    Frame[9] = uint8(Files.Num());
    for (const FString& File : Files)
    {
        const FTCHARToUTF8 Path(*File);
        const int32 Length = Path.Length();
        if (Length == 0 || Length > MaxFilePathBytes || Frame.Num() + 2 + Length > 4 + MaxFileDropBytes)
        {
            return false;
        }
        Frame.Add(uint8(Length >> 8));
        Frame.Add(uint8(Length));
        Frame.Append(reinterpret_cast<const uint8*>(Path.Get()), Length);
    }
    WriteBigEndian(Frame.GetData(), Frame.Num() - 4);
    OutboundTail.QueueFile(MoveTemp(Frame));
    return true;
}

bool ABridgeViewer::FlushFileDrop()
{
    return OutboundTail.FlushFile(
        [this](const uint8* Data, int32 Size, int32& Sent) { return SendClient(Data, Size, Sent); },
        [] { return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode() == SE_EWOULDBLOCK; });
}

bool ABridgeViewer::EncodeInput(double Now)
{
    using namespace BridgeWire;
    const int32 EventCount = InputState.GetFrameEventCount();
    const int32 EncodedTerrainReleaseCount = TerrainLeaseBook.StartEncodedPrefix(MaxTerrainReleases);
    if (EncodedTerrainReleaseCount < 0) return false;
    InputState.Encode(EventCount, EncodedTerrainReleaseCount, [this, EventCount, EncodedTerrainReleaseCount](uint8* FrameBytes)
    {
        WriteBigEndian(FrameBytes + 5, InputState.GetCapture());
        WriteFloat(FrameBytes + 9, InputState.GetLookX());
        WriteFloat(FrameBytes + 13, InputState.GetLookY());
        WriteBigEndian(FrameBytes + 17, ViewportState.GetReported());
        WriteBigEndian(FrameBytes + 21, SceneState.Ready());
        FrameBytes[ReleasedUiSlotsOffset] = HudState.GetReleased();
        FrameBytes[26] = uint8(EventCount);
        WriteBigEndian(FrameBytes + 27, SceneState.Serial());
        WriteFloat(FrameBytes + 31, DebugStats.FrameMs);
        WriteBigEndian(FrameBytes + 35, DebugStats.LoadedSections);
        WriteBigEndian(FrameBytes + 39, DebugStats.PendingSections);
        FrameBytes[43] = uint8(DebugStats.ReceivedColumns >> 8);
        FrameBytes[44] = uint8(DebugStats.ReceivedColumns);
        FrameBytes[45] = ViewDistance;
        FrameBytes[46] = uint8(FpsLimit >> 8);
        FrameBytes[47] = uint8(FpsLimit);
        FrameBytes[48] = bVSync ? 1 : 0;
        FrameBytes[49] = uint8(DebugPanelBottom >> 8);
        FrameBytes[50] = uint8(DebugPanelBottom);
        EncodedLookSerial = 0;
        if (InputState.GetLookX() != 0.0f || InputState.GetLookY() != 0.0f)
        {
            if (++NextLookSerial == 0)
            {
                ++NextLookSerial;
            }
            EncodedLookSerial = NextLookSerial;
            if (PerfCapture.ContainsCounter(CameraTiming.GetPendingRemoteCounter()))
                PerfCapture.Mark(FBridgePerfCommand::EStage::LookInputRemote, SceneState.Serial(), EncodedLookSerial, InputState.GetCapture(), CameraTiming.GetPendingRemoteCounter());
        }
        CameraTiming.EncodeLookTime();
        WriteBigEndian(FrameBytes + 51, EncodedLookSerial);
        WriteBigEndian(FrameBytes + 55, uint32(WindowHandoff.GetPresentingWindow() >> 32));
        WriteBigEndian(FrameBytes + 59, uint32(WindowHandoff.GetPresentingWindow()));
        WriteBigEndian(FrameBytes + 63, AtlasReply.GetScene());
        FrameBytes[67] = uint8(AtlasReply.GetStatus());
        FrameBytes[68] = uint8(EncodedTerrainReleaseCount);
        WriteBigEndian(FrameBytes + InputViewportGenerationOffset, ViewportState.GetWireGeneration());
        if (WindowHandoff.OnInputEncoded(SceneState.Serial(), SceneState.Ready(), ViewportState.GetWireGeneration()))
        {
            const auto Candidate = WindowHandoff.GetEncodedCandidate();
            UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff candidateEncoded transition=%u scene=%u viewport=%u readyScene=%u qpc=%llu"),
                Candidate.Transition, Candidate.Scene, Candidate.Viewport, Candidate.ReadyScene, FPlatformTime::Cycles64());
        }
    }, [this, EncodedTerrainReleaseCount](uint8* Cursor)
    {
        for (int32 Index = 0; Index < EncodedTerrainReleaseCount; ++Index)
        {
            const uint64 Token = TerrainLeaseBook.EncodedToken(Index);
            WriteBigEndian(Cursor, uint32(Token >> 32));
            WriteBigEndian(Cursor + 4, uint32(Token));
            Cursor += 8;
        }
    });
    if (!TerrainLeaseBook.BindEncodedFrame(InputState.GetSize())) return false;
    HudState.ClearReleased();
    InputState.ClearLook();
    CameraTiming.ClearPendingLook();
    InputState.FinishEncoded(Now);
    return true;
}
