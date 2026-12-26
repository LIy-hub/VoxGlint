#include "BridgeViewer.h"

#include "BridgeViewportClient.h"
#include "SocketSubsystem.h"
#include "Sockets.h"

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftInput, Log, All);

void ABridgeViewer::CloseMinecraft()
{
    if (!Client || !bSingleWindow || bCloseSent || bPresentationDetaching)
    {
        return;
    }
    if (FileDropOffset != 0 && (!FlushFileDrop() || FileDropOffset != 0))
    {
        return;
    }
    int32 Sent = 0;
    if (InputOffset > 0 && (!Client->Send(InputBytes + InputOffset, InputSize - InputOffset, Sent) ||
        InputOffset + Sent != InputSize))
    {
        return;
    }
    if (InputOffset > 0) RecordCandidateSent();
    InputOffset = 0;
    bInputPending = false;
    constexpr uint8 CloseFrame[] = {0, 0, 0, 1, uint8(BridgeWire::EMessage::Close)};
    bCloseSent = Client->Send(CloseFrame, sizeof(CloseFrame), Sent) && Sent == int32(sizeof(CloseFrame));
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
    if (bPresentationDetaching)
    {
        return true;
    }
    InputMode = static_cast<BridgeWire::EInputMode>(Mode);
    if (!IsGameplayInput())
    {
        InputLook = FVector2f::ZeroVector;
        PendingLookInputAt = 0;
        PendingRemoteLookCounter = 0;
        PerfCapture.ResolveLocalLook(false);
        bInputDirty |= InputCapture != 0;
    }
    UE_CLOG(bTrace, LogMinecraftInput, Display, TEXT("Minecraft input mode %u."), uint32(Mode));
    if (InputMode == BridgeWire::EInputMode::Unavailable)
    {
        if (UBridgeViewportClient* Viewport = InputViewport.Get())
        {
            // A delayed unavailable can arrive after the viewport regained focus.
            // Re-arm only for a live managed capture; Detach disables auto-capture.
            Viewport->ReleaseControl(TEXT("Minecraft gameplay unavailable"), bRuntimePresentation);
        }
    }
    return true;
}

bool ABridgeViewer::StartControl()
{
    if (!Client || !bReady || bPresentationDetaching || (bSingleWindow && !PresentingWindow) ||
        InputMode == BridgeWire::EInputMode::Unavailable ||
        (IsGameplayInput() ? CameraFrames == 0 && Height != 0 : !UiTexture))
    {
        return false;
    }
    if (++CaptureSerial == 0)
    {
        ++CaptureSerial; // Zero is reserved for releasing control.
    }
    InputCapture = CaptureSerial;
    bLocalLookSynced = false;
    bLocalLookDirty = false;
    PollControlShm();
    if (!IsZeroLatencyLookReady())
    {
        PublishLocalLook(0, false);
    }
    bInputDirty = true;
    UE_LOG(LogMinecraftInput, Verbose, TEXT("Control captured (%u)."), InputCapture);
    return true;
}

void ABridgeViewer::StopControl(const TCHAR* Reason)
{
    if (InputCapture == 0)
    {
        return;
    }
    UE_LOG(LogMinecraftInput, Verbose, TEXT("Control released (%u): %s."), InputCapture, Reason);
    InputCapture = 0;
    bLocalLookSynced = false;
    bLocalLookDirty = false;
    PublishLocalLook(0, false);
    InputLook = FVector2f::ZeroVector;
    PendingLookInputAt = 0;
    PendingRemoteLookCounter = 0;
    PerfCapture.ResolveLocalLook(false);
    InputEvents.Reset();
    // A partially written frame must finish before its release, but an unsent one can be discarded.
    if (bInputPending && InputOffset == 0)
    {
        ReleasedUiSlots |= InputBytes[BridgeWire::ReleasedUiSlotsOffset];
        bInputPending = false;
    }
    bInputDirty = true;
}

void ABridgeViewer::AddControlLook(float DX, float DY)
{
    if (!InputCapture || !IsGameplayInput() || (!DX && !DY) || !FMath::IsFinite(DX) || !FMath::IsFinite(DY))
    {
        return;
    }
    using namespace BridgeWire;
    const double Now = FPlatformTime::Seconds();
    const uint64 Counter = PerfCapture.IsCapturing() ? FPlatformTime::Cycles64() : 0;
    if (bTrace || PerfCapture.IsCapturing())
    {
        LastLookInputAt = Now;
        if (PendingLookInputAt == 0)
        {
            PendingLookInputAt = Now;
        }
    }
    PollControlShm();
    PollVisualEffectsShm();
    if (IsZeroLatencyLookReady())
    {
        // Exact match to Minecraft 26.2 MouseHandler::turnPlayer + Entity::turn (including GCD step size).
        const double Factor = (bHasVisualEffects && VisualEffects.WorldSerial == SceneSerial &&
            VisualEffects.EffectiveMouseFactor > 0.0 && FMath::IsFinite(VisualEffects.EffectiveMouseFactor))
            ? VisualEffects.EffectiveMouseFactor : McState.MouseFactor;
        const double DeltaX = double(DX) * Factor * ((McState.Flags & BridgeShm::FlagInvertX) ? -1.0 : 1.0);
        const double DeltaY = double(DY) * Factor * ((McState.Flags & BridgeShm::FlagInvertY) ? -1.0 : 1.0);
        LocalYawDeg += float(DeltaX) * 0.15f;
        LocalPitchDeg = FMath::Clamp(LocalPitchDeg + float(DeltaY) * 0.15f, -90.0f, 90.0f);
        bLocalLookDirty = true;
        if (++NextLookSerial == 0)
        {
            ++NextLookSerial;
        }
        if (bTrace || PerfCapture.IsCapturing())
        {
            LookStamps[NextLookSerial % UE_ARRAY_COUNT(LookStamps)] = {NextLookSerial, Now};
            PendingLookInputAt = 0;
        }
        PublishLocalLook(NextLookSerial, true);
        if (Counter)
        {
            PerfCapture.Mark(FBridgePerfCommand::EStage::LookInputLocal, SceneSerial, NextLookSerial, InputCapture, Counter);
        }
        return;
    }
    if (PendingRemoteLookCounter == 0) PendingRemoteLookCounter = Counter;
    InputLook.X = FMath::Clamp(InputLook.X + DX, -MaxMouseDelta, MaxMouseDelta);
    InputLook.Y = FMath::Clamp(InputLook.Y + DY, -MaxMouseDelta, MaxMouseDelta);
    bInputDirty = true;
}

bool ABridgeViewer::AddControlEvent(const BridgeWire::FInputEvent& Event)
{
    if (!InputCapture)
    {
        return false;
    }
    using BridgeWire::EInputAction;
    if (InputEvents.Num() >= BridgeWire::MaxPendingInputEvents)
    {
        if (UBridgeViewportClient* Viewport = InputViewport.Get())
        {
            Viewport->RequestControlRelease(TEXT("input queue full"));
        }
        return true;
    }
    InputEvents.Add(Event);
    bInputDirty = true;
    // A gameplay edge can still catch the next MC tick while Slate is dispatching
    // input. Don't fragment pointer motion, overtake partial writes or re-enter
    // viewport teardown from an input callback. Tick handles fatal send errors.
    const bool bEdge = Event.Action == EInputAction::Press || Event.Action == EInputAction::Release ||
        Event.Action == EInputAction::GameplayDown || Event.Action == EInputAction::GameplayUp;
    if (bEdge && IsGameplayInput() && IsInGameThread() && !bInputWriteFailed &&
        !bAuxClosePending && CanStartOutboundFrame())
    {
        bInputWriteFailed = !FlushInput(true);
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
    if (!bWindowReceived || !Viewport)
    {
        return;
    }
    const FIntPoint Size = Viewport->GetBridgeViewportSize();
    if (ObservedViewportSize == Size)
    {
        return;
    }
    ObservedViewportSize = Size;
    if (bSingleWindow && PresentingWindow)
    {
        bUiOpaque = false;
    }
    // A minimized or oversized viewport retains the last supported request for input.
    if (!BridgeWire::IsUiSize(Size.X, Size.Y))
    {
        return;
    }
    ReportedViewport = (uint32(Size.X) << 16) | uint32(Size.Y);
    if (++ViewportGeneration == 0)
    {
        ++ViewportGeneration;
    }
    bInputDirty = true;
    UE_CLOG(bTrace, LogMinecraftInput, Display, TEXT("Minecraft viewport generation=%u size=%dx%d."),
        ViewportGeneration, Size.X, Size.Y);
}

bool ABridgeViewer::FlushInput(bool bControlOnly)
{
    if (!Client)
    {
        return true;
    }
    if (!FlushSessionReply())
    {
        return false;
    }
    if (bSessionReplyPending || !bReady)
    {
        return true;
    }
    if (FileDropOffset != 0)
    {
        if (!FlushFileDrop())
        {
            return false;
        }
        if (FileDropOffset != 0)
        {
            return true;
        }
    }
    if (bPresentationDetaching && InputOffset == 0)
    {
        return FlushPresentationReply();
    }
    if (!bWindowReceived)
    {
        return true;
    }
    const double Now = FPlatformTime::Seconds();
    if (!bControlOnly)
    {
        if (UBridgeViewportClient* Viewport = InputViewport.Get(); bSingleWindow && !PresentingWindow && Viewport &&
            (!bRuntimePresentation || bPresentationGranted) && !bPresentationDetaching)
        {
            PresentingWindow = Viewport->PollMinecraftPresentation();
            bInputDirty |= PresentingWindow != 0;
        }
        if (ReadyScene != SceneSerial && bSceneMeshesReceived && CameraFrames > 0 && GetPendingSectionCount() == 0)
        {
            ReadyScene = SceneSerial;
            bInputDirty = true;
        }
        SampleDebugStats(Now);
    }
    for (int32 I = 0; I < 2; ++I)
    {
        if (!bInputPending)
        {
            if (!bInputDirty && TerrainReleases.IsEmpty() && (!InputCapture || Now < NextInputHeartbeat))
            {
                return bControlOnly || FlushFileDrop();
            }
            EncodeInput(Now);
        }
        int32 Sent = 0;
        if (!Client->Send(InputBytes + InputOffset, InputSize - InputOffset, Sent))
        {
            const auto Error = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode();
            return Error == SE_EWOULDBLOCK;
        }
        InputOffset += Sent;
        if (InputOffset < InputSize)
        {
            return true;
        }
        RecordCandidateSent();
        if ((bTrace || PerfCapture.IsCapturing()) && EncodedLookSerial != 0 && EncodedLookInputAt > 0)
        {
            LookStamps[EncodedLookSerial % UE_ARRAY_COUNT(LookStamps)] = {EncodedLookSerial, EncodedLookInputAt};
            PerfCapture.Mark(FBridgePerfCommand::EStage::LookRemoteSent, SceneSerial, EncodedLookSerial);
        }
        if (EncodedTerrainReleaseCount > 0)
        {
            TerrainReleases.RemoveAt(0, EncodedTerrainReleaseCount, EAllowShrinking::No);
            EncodedTerrainReleaseCount = 0;
        }
        bInputPending = false;
        InputOffset = 0;
        if (bPresentationDetaching)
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
            if (bRuntimePresentation || bWindowReceived)
            {
                return false;
            }
            bRuntimePresentation = true;
            PresentationTransition = Transition;
            bCandidateEncoded = bCandidateSent = false;
            EncodedCandidateTransition = 0;
            UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff prepareReceived transition=%u scene=%u viewport=%u qpc=%llu"),
                Transition, SceneSerial, ViewportGeneration, FPlatformTime::Cycles64());
            if (Viewport)
            {
                Viewport->HoldMinecraftWorld(true);
            }
            return true;
        case EPresentationCommand::Grant:
            if (!bRuntimePresentation || bPresentationDetaching || Transition != PresentationTransition)
            {
                return false;
            }
            bPresentationGranted = true;
            UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff grantReceived transition=%u scene=%u viewport=%u readyScene=%u qpc=%llu"),
                Transition, SceneSerial, ViewportGeneration, ReadyScene, FPlatformTime::Cycles64());
            if (Viewport)
            {
                Viewport->HoldMinecraftWorld(false);
            }
            return true;
        case EPresentationCommand::Detach:
            if (!bRuntimePresentation || bPresentationDetaching || Transition == PresentationTransition)
            {
                return false;
            }
            bPresentationDetaching = true;
            PresentationTransition = Transition;
            UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff detachReceived transition=%u scene=%u viewport=%u qpc=%llu"),
                Transition, SceneSerial, ViewportGeneration, FPlatformTime::Cycles64());
            if (Viewport)
            {
                Viewport->ReleaseMinecraftPresentation();
            }
            StopControl(TEXT("VoxGlint mode switch"));
            InputMode = EInputMode::Unavailable;
            ResetGpuUi();
            PresentationReply[3] = 1 + RuntimePresentationBytes;
            PresentationReply[4] = uint8(EMessage::RuntimePresentation);
            PresentationReply[5] = uint8(EPresentationCommand::Released);
            PresentationReply[6] = uint8(Transition >> 24);
            PresentationReply[7] = uint8(Transition >> 16);
            PresentationReply[8] = uint8(Transition >> 8);
            PresentationReply[9] = uint8(Transition);
            PresentationReplyOffset = 0;
            return true;
        case EPresentationCommand::Exit:
            if (!bPresentationDetaching || Transition != PresentationTransition)
            {
                return false;
            }
            UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff exitReceived transition=%u scene=%u viewport=%u qpc=%llu"),
                Transition, SceneSerial, ViewportGeneration, FPlatformTime::Cycles64());
            RequestEngineExit(TEXT("VoxGlint mode switch"));
            return true;
        default:
            return false;
    }
}

bool ABridgeViewer::FlushPresentationReply()
{
    if (PresentationReplyOffset < int32(sizeof(PresentationReply)))
    {
        int32 Sent = 0;
        if (!Client->Send(PresentationReply + PresentationReplyOffset,
                sizeof(PresentationReply) - PresentationReplyOffset, Sent))
        {
            return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode() == SE_EWOULDBLOCK;
        }
        PresentationReplyOffset += Sent;
        if (PresentationReplyOffset == int32(sizeof(PresentationReply)))
        {
            UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff releasedSent transition=%u scene=%u viewport=%u qpc=%llu"),
                PresentationTransition, SceneSerial, ViewportGeneration, FPlatformTime::Cycles64());
        }
    }
    return true;
}

void ABridgeViewer::RecordCandidateSent()
{
    if (!EncodedCandidateTransition || bCandidateSent) return;
    bCandidateSent = true;
    UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff candidateSent transition=%u scene=%u viewport=%u readyScene=%u qpc=%llu"),
        EncodedCandidateTransition, EncodedCandidateScene, EncodedCandidateViewport, EncodedCandidateReadyScene, FPlatformTime::Cycles64());
}

bool ABridgeViewer::AddDroppedFiles(const TArray<FString>& Files)
{
    using namespace BridgeWire;
    if (!Client || !bReady || (bSingleWindow && !PresentingWindow) || !IsScreenInput() ||
        Files.IsEmpty() || Files.Num() > MaxDroppedFiles || !FileDropBytes.IsEmpty())
    {
        return false;
    }
    TArray<uint8> Frame;
    Frame.SetNumUninitialized(10);
    Frame[4] = uint8(EMessage::FileDrop);
    WriteBigEndian(Frame.GetData() + 5, SceneSerial);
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
    FileDropBytes = MoveTemp(Frame);
    return true;
}

bool ABridgeViewer::FlushFileDrop()
{
    if (FileDropBytes.IsEmpty())
    {
        return true;
    }
    int32 Sent = 0;
    if (!Client->Send(FileDropBytes.GetData() + FileDropOffset, FileDropBytes.Num() - FileDropOffset, Sent))
    {
        return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode() == SE_EWOULDBLOCK;
    }
    FileDropOffset += Sent;
    if (FileDropOffset == FileDropBytes.Num())
    {
        FileDropOffset = 0;
        FileDropBytes.Reset();
    }
    return true;
}

void ABridgeViewer::EncodeInput(double Now)
{
    using namespace BridgeWire;
    const int32 EventCount = FMath::Min(MaxInputEventsPerFrame, InputEvents.Num());
    EncodedTerrainReleaseCount = FMath::Min(MaxTerrainReleases, TerrainReleases.Num());
    const int32 PayloadSize = InputBaseSize + InputEventSize * EventCount + 8 * EncodedTerrainReleaseCount;
    InputSize = 4 + PayloadSize;
    WriteBigEndian(InputBytes, PayloadSize);
    InputBytes[4] = uint8(EMessage::Input);
    WriteBigEndian(InputBytes + 5, InputCapture);
    WriteFloat(InputBytes + 9, InputLook.X);
    WriteFloat(InputBytes + 13, InputLook.Y);
    WriteBigEndian(InputBytes + 17, ReportedViewport);
    WriteBigEndian(InputBytes + 21, ReadyScene);
    InputBytes[ReleasedUiSlotsOffset] = ReleasedUiSlots;
    InputBytes[26] = uint8(EventCount);
    WriteBigEndian(InputBytes + 27, SceneSerial);
    WriteFloat(InputBytes + 31, DebugStats.FrameMs);
    WriteBigEndian(InputBytes + 35, DebugStats.LoadedSections);
    WriteBigEndian(InputBytes + 39, DebugStats.PendingSections);
    InputBytes[43] = uint8(DebugStats.ReceivedColumns >> 8);
    InputBytes[44] = uint8(DebugStats.ReceivedColumns);
    InputBytes[45] = ViewDistance;
    InputBytes[46] = uint8(FpsLimit >> 8);
    InputBytes[47] = uint8(FpsLimit);
    InputBytes[48] = bVSync ? 1 : 0;
    InputBytes[49] = uint8(DebugPanelBottom >> 8);
    InputBytes[50] = uint8(DebugPanelBottom);
    EncodedLookSerial = 0;
    if (InputLook.X != 0.0f || InputLook.Y != 0.0f)
    {
        if (++NextLookSerial == 0)
        {
            ++NextLookSerial;
        }
        EncodedLookSerial = NextLookSerial;
        if (PerfCapture.ContainsCounter(PendingRemoteLookCounter))
            PerfCapture.Mark(FBridgePerfCommand::EStage::LookInputRemote, SceneSerial, EncodedLookSerial, InputCapture, PendingRemoteLookCounter);
    }
    EncodedLookInputAt = PendingLookInputAt;
    WriteBigEndian(InputBytes + 51, EncodedLookSerial);
    WriteBigEndian(InputBytes + 55, uint32(PresentingWindow >> 32));
    WriteBigEndian(InputBytes + 59, uint32(PresentingWindow));
    WriteBigEndian(InputBytes + 63, AtlasReplyScene);
    InputBytes[67] = uint8(AtlasReplyStatus);
    InputBytes[68] = uint8(EncodedTerrainReleaseCount);
    WriteBigEndian(InputBytes + InputViewportGenerationOffset, ReportedViewport != 0 ? ViewportGeneration : 0);
    EncodedCandidateTransition = 0;
    if (bRuntimePresentation && bPresentationGranted && !bPresentationDetaching && PresentingWindow && !bCandidateSent)
    {
        EncodedCandidateTransition = PresentationTransition;
        EncodedCandidateScene = SceneSerial;
        EncodedCandidateReadyScene = ReadyScene;
        EncodedCandidateViewport = ReportedViewport != 0 ? ViewportGeneration : 0;
        if (!bCandidateEncoded)
        {
            bCandidateEncoded = true;
            UE_LOG(LogMinecraftInput, Display, TEXT("VoxGlint handoff candidateEncoded transition=%u scene=%u viewport=%u readyScene=%u qpc=%llu"),
                EncodedCandidateTransition, EncodedCandidateScene, EncodedCandidateViewport, EncodedCandidateReadyScene, FPlatformTime::Cycles64());
        }
    }
    uint8* Cursor = InputBytes + 4 + InputBaseSize;
    for (int32 I = 0; I < EventCount; ++I)
    {
        const BridgeWire::FInputEvent& Event = InputEvents[I];
        Cursor[0] = uint8(Event.Action);
        WriteBigEndian(Cursor + 1, Event.Value);
        Cursor[5] = Event.Flags;
        Cursor += InputEventSize;
    }
    for (int32 Index = 0; Index < EncodedTerrainReleaseCount; ++Index)
    {
        const uint64 Token = TerrainReleases[Index];
        WriteBigEndian(Cursor, uint32(Token >> 32));
        WriteBigEndian(Cursor + 4, uint32(Token));
        Cursor += 8;
    }
    if (EventCount > 0)
    {
        InputEvents.RemoveAt(0, EventCount, EAllowShrinking::No);
    }
    ReleasedUiSlots = 0;
    InputLook = FVector2f::ZeroVector;
    PendingLookInputAt = 0;
    PendingRemoteLookCounter = 0;
    bInputDirty = !InputEvents.IsEmpty();
    bInputPending = true;
    NextInputHeartbeat = Now + 0.1;
}
