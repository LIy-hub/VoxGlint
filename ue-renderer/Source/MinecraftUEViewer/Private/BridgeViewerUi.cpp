#include "BridgeViewer.h"

#include "BridgeViewportClient.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Engine/Texture2D.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

bool ABridgeViewer::ApplyWindow(BridgeWire::FReader Reader, int32 Size)
{
    if (WindowHandoff.HasWindow() || Size != 13)
    {
        return false;
    }
    const FIntPoint Position{Reader.I32(), Reader.I32()};
    const FIntPoint Dimensions{Reader.U16(), Reader.U16()};
    const uint8 Flags = Reader.Byte();
    if (Flags > 1 || !BridgeWire::IsUiSize(Dimensions.X, Dimensions.Y))
    {
        return false;
    }
    WindowHandoff.AcceptWindow(Flags == 1);
    Camera->GetCameraComponent()->SetConstraintAspectRatio(!WindowHandoff.IsSingleWindow());
    if (WindowHandoff.IsSingleWindow())
    {
        if (UBridgeViewportClient* Viewport = InputViewport.Get())
        {
            Viewport->ApplyInitialMinecraftWindow(Position, Dimensions);
        }
    }
    UpdateReportedViewport();
    InputState.MarkDirty();
    UE_LOG(LogTemp, Display, TEXT("Minecraft window: client origin=%d,%d size=%dx%d singleWindow=%d."),
        Position.X, Position.Y, Dimensions.X, Dimensions.Y, int32(WindowHandoff.IsSingleWindow()));
    return true;
}

bool ABridgeViewer::ApplyWindowMode(BridgeWire::FReader Reader, int32 Size)
{
    if (!WindowHandoff.HasWindow() || !WindowHandoff.IsSingleWindow() || Size != 1)
    {
        return false;
    }
    const uint8 Fullscreen = Reader.Byte();
    if (Fullscreen > 1)
    {
        return false;
    }
    if (UBridgeViewportClient* Viewport = InputViewport.Get())
    {
        Viewport->SetMinecraftFullscreen(Fullscreen == 1);
    }
    return true;
}

bool ABridgeViewer::MatchesViewportGeneration(uint32 Generation) const
{
    if (!WindowHandoff.IsSingleWindow() || !WindowHandoff.GetPresentingWindow())
    {
        // The first CPU HUD frame makes the viewer visible so Minecraft can hand it the window.
        return ViewportState.Matches(Generation, WindowHandoff.IsSingleWindow(), bool(WindowHandoff.GetPresentingWindow()), false,
            []() { return BridgePresentation::FViewportSize{}; });
    }
    const UBridgeViewportClient* Viewport = InputViewport.Get();
    return ViewportState.Matches(Generation, WindowHandoff.IsSingleWindow(), bool(WindowHandoff.GetPresentingWindow()), Viewport != nullptr,
        [Viewport]()
        {
            const FIntPoint Size = Viewport->GetBridgeViewportSize();
            return BridgePresentation::FViewportSize{Size.X, Size.Y};
        });
}

bool ABridgeViewer::MatchesHudViewport(uint32 Generation, FIntPoint Dimensions) const
{
    return MatchesViewportGeneration(Generation) &&
        ViewportState.MatchesHudDimensions({Dimensions.X, Dimensions.Y}, WindowHandoff.IsSingleWindow(), bool(WindowHandoff.GetPresentingWindow()));
}

const UTexture2D* ABridgeViewer::GetUiTexture() const
{
    return UiTexture && MatchesViewportGeneration(HudState.GetTextureGeneration()) ? UiTexture.Get() : nullptr;
}

bool ABridgeViewer::ApplyUi(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (!WindowHandoff.HasWindow() || Size != UiNoticeBytes)
    {
        return false;
    }
    const FGuid MemoryId{Reader.U32(), Reader.U32(), Reader.U32(), Reader.U32()};
    const FIntPoint Dimensions{Reader.U16(), Reader.U16()};
    const int32 Slot = Reader.Byte();
    const uint8 Flags = Reader.Byte();
    const uint32 ReadbackMicros = Reader.U32();
    const uint32 Generation = Reader.U32();
    if (!MemoryId.IsValid() || !IsUiSize(Dimensions.X, Dimensions.Y) || Slot >= UiSlots || Flags > 1 ||
        !HudState.CanAccept(Slot, UiSlots))
    {
        return false;
    }
    if (!CpuHudResources.MatchesMemory(MemoryId))
    {
        return false;
    }
    if (!MatchesHudViewport(Generation, Dimensions))
    {
        UE_CLOG(bTrace, LogTemp, Display, TEXT("Minecraft CPU HUD skipped generation=%u expected=%u size=%dx%d."),
            Generation, ViewportState.GetGeneration(), Dimensions.X, Dimensions.Y);
        HudState.ReleaseNotice(Slot);
        InputState.MarkDirty();
        return true;
    }
    if (!CpuHudResources.EnsureMapped(MemoryId))
    {
        return false;
    }

    if (HudState.HasPending())
    {
        const auto Timing = HudState.GetPendingTiming();
        if (PerfCapture.ContainsCounter(Timing.Counter))
            PerfCapture.Mark(FBridgePerfCommand::EStage::HudCpuSuperseded, SceneState.Serial(), Timing.Key, Timing.Detail);
        HudState.ReleasePending();
        InputState.MarkDirty();
    }
    HudState.SetNotice({Slot, {Dimensions.X, Dimensions.Y}, Generation, Flags == 1}, ReadbackMicros);
    if (PerfCapture.IsCapturing())
    {
        const BridgePresentation::FHudTiming Timing{((uint64(MemoryId.A) << 32) | MemoryId.B) ^ uint64(Slot),
            (uint64(Generation) << 32) | ReadbackMicros, FPlatformTime::Cycles64()};
        HudState.SetPendingTiming(Timing);
        PerfCapture.Mark(FBridgePerfCommand::EStage::HudCpuReceived, SceneState.Serial(), Timing.Key, Timing.Detail, Timing.Counter);
    }
    return true;
}

void ABridgeViewer::UploadUi()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftHudUpload);
    if (!HudState.HasPending() || !CpuHudResources.HasMemory())
    {
        return;
    }
    const auto Notice = HudState.GetPending();
    if (!MatchesHudViewport(Notice.Generation, FIntPoint(Notice.Size.X, Notice.Size.Y)))
    {
        const auto Timing = HudState.GetPendingTiming();
        if (PerfCapture.ContainsCounter(Timing.Counter))
            PerfCapture.Mark(FBridgePerfCommand::EStage::HudCpuSuperseded, SceneState.Serial(), Timing.Key, Timing.Detail);
        HudState.ClearPendingTiming();
        HudState.ReleasePending();
        InputState.MarkDirty();
        return;
    }
    const double StartedAt = FPlatformTime::Seconds();
    const int32 Width = Notice.Size.X;
    const int32 HeightPx = Notice.Size.Y;
    const int32 Pitch = Width * 4;

    TSharedPtr<FBridgeCpuHudResources::FUpload> Upload = CpuHudResources.AcquireUpload();
    if (!Upload)
    {
        // Keep the latest notice until a render-thread upload completes or a newer notice arrives.
        return;
    }
    TArray<uint8>& Pixels = Upload->Pixels;
    CpuHudResources.CopyPixels(*Upload, Pitch * HeightPx, Notice.Slot);
    HudState.ReleasePending();
    InputState.MarkDirty();

    // MC's transparent target contains premultiplied sRGB bytes. UE samples straight sRGB.
    if (!Notice.bOpaque)
    {
        static const struct FUnpremulTable
        {
            uint8 Values[256][256]{};
            FUnpremulTable()
            {
                for (int32 Alpha = 1; Alpha < 255; ++Alpha)
                {
                    for (int32 Channel = 0; Channel < 256; ++Channel)
                    {
                        Values[Alpha][Channel] = uint8(FMath::Min(255, (Channel * 255 + Alpha / 2) / Alpha));
                    }
                }
            }
        } Table;

        uint32* Words = reinterpret_cast<uint32*>(Pixels.GetData());
        const int32 PixelCount = Pixels.Num() / 4;
        for (int32 Index = 0; Index < PixelCount; ++Index)
        {
            const uint32 Word = Words[Index];
            const uint32 Alpha = Word >> 24;
            if (Alpha != 0 && Alpha != 255 && (Word & 0x00FFFFFFu) != 0)
            {
                const uint8* Row = Table.Values[Alpha];
                uint8* Color = reinterpret_cast<uint8*>(&Words[Index]);
                Color[0] = Row[Color[0]];
                Color[1] = Row[Color[1]];
                Color[2] = Row[Color[2]];
            }
        }
    }

    if (!UiTexture || UiTexture->GetSizeX() != Width || UiTexture->GetSizeY() != HeightPx)
    {
        UiTexture = UTexture2D::CreateTransient(Width, HeightPx, PF_R8G8B8A8, NAME_None, Pixels);
        if (!UiTexture)
        {
            return;
        }
        UiTexture->SRGB = true;
        UiTexture->Filter = TF_Nearest;
        UiTexture->AddressX = TA_Clamp;
        UiTexture->AddressY = TA_Clamp;
        UiTexture->UpdateResource();
    }
    else
    {
        Upload->Region = FUpdateTextureRegion2D(0, 0, 0, 0, Width, HeightPx);
        UiTexture->UpdateTextureRegions(0, 1, &Upload->Region, Pitch, 4, Upload->Pixels.GetData(),
            [Upload](uint8*, const FUpdateTextureRegion2D*) {});
    }
    HudState.SetOpaque(Notice.bOpaque);
    UE_CLOG(bTrace && (HudState.GetTextureGeneration() != Notice.Generation || HudState.GetFrames() == 0), LogTemp, Display,
        TEXT("Minecraft CPU HUD uploaded generation=%u size=%dx%d opaque=%d."),
        Notice.Generation, Width, HeightPx, int32(Notice.bOpaque));
    HudState.CommitTextureGeneration();
    HudState.RecordUploadMs((FPlatformTime::Seconds() - StartedAt) * 1000);
    const auto Previous = HudState.GetUploadedTiming();
    if (PerfCapture.ContainsCounter(Previous.Counter))
        PerfCapture.Mark(FBridgePerfCommand::EStage::HudCpuSuperseded, SceneState.Serial(), Previous.Key, Previous.Detail);
    HudState.PromoteTiming();
    const auto Uploaded = HudState.GetUploadedTiming();
    if (PerfCapture.ContainsCounter(Uploaded.Counter))
        PerfCapture.Mark(FBridgePerfCommand::EStage::HudCpuUploaded, SceneState.Serial(), Uploaded.Key, Uploaded.Detail);
    HudState.CountUpload();
}
