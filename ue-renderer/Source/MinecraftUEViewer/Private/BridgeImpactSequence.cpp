#include "BridgeImpactSequence.h"

#if !UE_BUILD_SHIPPING
#include "Async/Async.h"
#include "BridgeDisplayCapture.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "RHIGPUReadback.h"
#include "UnrealClient.h"

namespace McImpactSequence
{
namespace
{
constexpr int32 Width = 1600, Height = 900;
constexpr int32 MaxFrames = 96;

struct FSample
{
    int32 Entries = 0, Legacy = 0;
    uint32 Id = 0;
    FVector At = FVector::ZeroVector, Velocity = FVector::ZeroVector;
    int32 Sheets = 0, Solids = 0, Pixels = 0, Other = 0;
};

struct FCopy
{
    FRHIGPUTextureReadback Transfer{TEXT("Bridge.ImpactSequence")};
    FString Path;
    EPixelFormat Format = PF_Unknown;
    BridgeDisplayCapture::FDiagnosticFrame Display;
};

// Slots are reserved BEFORE enqueuing the render command and released only
// after encoding. There is no unbounded CPU queue when the disk falls behind.
struct FQueue
{
    TAtomic<int32> Outstanding{0};
    TAtomic<bool> Failed{false};
    TArray<TUniquePtr<FCopy>> Pending; // RT only
};
using FQueueRef = TSharedRef<FQueue, ESPMode::ThreadSafe>;

void Finish(const FQueueRef& Q, bool bOk)
{
    if (!bOk) Q->Failed.Store(true);
    --Q->Outstanding;
}

void Pump(FRHICommandListImmediate& Cmd, const FQueueRef& Q, FViewport* Viewport, const FString& Path)
{
    for (int32 I = Q->Pending.Num() - 1; I >= 0; --I)
    {
        auto& Item = *Q->Pending[I];
        if (!Item.Transfer.IsReady()) continue;
        if (Item.Display.Copy(Item.Transfer, Item.Format, FIntPoint(Width, Height)))
        {
            Async(EAsyncExecution::ThreadPool,
                [Q, File = Item.Path, Display = MoveTemp(Item.Display)]()
                {
                    FImage Image;
                    Display.ToSdr(Image);
                    Finish(Q, FImageUtils::SaveImageByExtension(*File, Image));
                });
        }
        else
        {
            UE_LOG(LogTemp, Error, TEXT("ImpactSequence invalid display readback format=%d encoding=%d"),
                int32(Item.Format), int32(Item.Display.Encoding));
            Finish(Q, false);
        }
        Q->Pending.RemoveAtSwap(I);
    }
    if (Path.IsEmpty()) return;

    // The viewport lives through its enqueued end-render command. Get the
    // current render-thread texture, not the GT's potentially stale buffer.
    FRHITexture* Source = Viewport->GetShaderResourceTexture();
    if (!Source || Source->GetSizeX() != Width || Source->GetSizeY() != Height || Source->IsMultisampled() ||
        (Source->GetFormat() != PF_B8G8R8A8 && Source->GetFormat() != PF_R8G8B8A8 &&
         Source->GetFormat() != PF_A2B10G10R10 && Source->GetFormat() != PF_FloatRGBA && Source->GetFormat() != PF_A32B32G32R32F))
    {
        UE_LOG(LogTemp, Error, TEXT("ImpactSequence unsupported viewport format=%d extent=%ux%u"),
            Source ? int32(Source->GetFormat()) : -1, Source ? Source->GetSizeX() : 0u, Source ? Source->GetSizeY() : 0u);
        Finish(Q, false);
        return;
    }
    auto Copy = MakeUnique<FCopy>();
    Copy->Path = Path;
    Copy->Format = Source->GetFormat();
    Copy->Display.SetDisplay(*Viewport);
    Cmd.Transition(FRHITransitionInfo(Source, ERHIAccess::Unknown, ERHIAccess::CopySrc));
    Copy->Transfer.EnqueueCopy(Cmd, Source, FIntVector::ZeroValue, 0, FIntVector(Width, Height, 1));
    Cmd.Transition(FRHITransitionInfo(Source, ERHIAccess::CopySrc, ERHIAccess::SRVMask));
    Q->Pending.Add(MoveTemp(Copy));
}

int32 Setting(const TCHAR* Name)
{
    const auto* Var = IConsoleManager::Get().FindConsoleVariable(Name);
    return Var ? Var->GetInt() : -1;
}

struct FRecorder
{
    FString Dir, View;
    int32 Mask = 15;
    int32 Limit = 6;
    uint64 Dims = 0, Last = MAX_uint64;
    FSample Sample;
    FQueueRef Queue = MakeShared<FQueue, ESPMode::ThreadSafe>();
    double First = 0., Impact = -1., LastPoll = 0.;
    int32 Count = 0;
    bool bDrain = false;
    FString Next;
    uint64 Tagged = 0;

    // Called on GT immediately before ProcessScreenShots/EnqueueEndRenderFrame.
    void OnRender(FViewport* VP)
    {
        if (!GEngine || !GEngine->GameViewport || GEngine->GameViewport->Viewport != VP) return;
        if (!Next.IsEmpty() && Tagged != GFrameCounter)
        {
            Queue->Failed.Store(true);
            Next.Reset();
        }
        if (Next.IsEmpty() && !Queue->Outstanding.Load()) return;
        if (!Next.IsEmpty()) ++Queue->Outstanding;
        ENQUEUE_RENDER_COMMAND(McImpactSequenceReadback)(
            [VP, Q = Queue, Path = MoveTemp(Next)](FRHICommandListImmediate& Cmd)
            {
                Pump(Cmd, Q, VP, Path);
            });
        Next.Reset();
    }

    void Advance(double Sim, const FVector& Eye, const FVector& Forward, bool bActive, int32 Transport);
};

FRecorder* Recorder()
{
    static const bool bEnabled = FParse::Param(FCommandLine::Get(), TEXT("BridgeImpactSequence"));
    if (!bEnabled) return nullptr;
    static FRecorder R;
    static const bool bValid = []()
    {
        int32 Mask = 0;
        if (!FParse::Value(FCommandLine::Get(), TEXT("BridgeRippleProbe="), R.Dir) || R.Dir.IsEmpty() ||
            !FParse::Value(FCommandLine::Get(), TEXT("BridgeImpactMask="), Mask) ||
            (Mask != 0 && Mask != 1 && Mask != 2 && Mask != 6 && Mask != 15)) return false;
        R.Mask = Mask;
        // A short burst can outrun PNG encoding. Keep the default light on
        // memory, and bound the larger opt-in diagnostic queue (1600x900).
        int32 RequestedLimit = 0;
        if (FParse::Value(FCommandLine::Get(), TEXT("BridgeImpactQueue="), RequestedLimit))
            R.Limit = FMath::Clamp(RequestedLimit, 1, 64);
        UGameViewportClient::OnViewportRendered().AddRaw(&R, &FRecorder::OnRender);
        return true;
    }();
    return bValid ? &R : nullptr;
}

void FRecorder::Advance(double Sim, const FVector& Eye, const FVector& Forward, bool bActive, int32 Transport)
{
    const double Now = FPlatformTime::Seconds();
    if (View.IsEmpty())
    {
        if (Now - LastPoll < .1) return;
        LastPoll = Now;
        FString Label;
        const FString Request = Dir / TEXT("impact-sequence.txt");
        if (!IFileManager::Get().FileExists(*Request) ||
            !FFileHelper::LoadFileToString(Label, *Request)) return;
        Label.TrimStartAndEndInline();
        if (Label != TEXT("side") && Label != TEXT("top")) return;
        if (!IFileManager::Get().Delete(*Request)) return;
        View = Label;
        Count = 0;
        Last = MAX_uint64;
        Impact = -1.;
        First = Sim;
        bDrain = false;
    }
    if (!Next.IsEmpty())
    {
        Next.Reset();
        Queue->Failed.Store(true);
    }
    if (Queue->Failed.Load())
    {
        UE_LOG(LogTemp, Error, TEXT("ImpactSequence failed view=%s frame=%llu pending=%d"),
            *View, GFrameCounter, Queue->Outstanding.Load());
        View.Reset();
        return;
    }
    if (bDrain)
    {
        if (Queue->Outstanding.Load()) return;
        UE_LOG(LogTemp, Display, TEXT("ImpactSequence done view=%s count=%d"), *View, Count);
        View.Reset();
        return;
    }
    if (Sample.Entries && Impact < 0.) Impact = Sim;
    const bool bFull = Queue->Outstanding.Load() >= Limit;
    const uint64 Gap = Last == MAX_uint64 ? 0 : GFrameCounter - Last - 1;
    Last = Tagged = GFrameCounter;
    if (!bFull) Next = Dir / FString::Printf(TEXT("%s-%04d.png"), *View, Count);
    UE_LOG(LogTemp, Display, TEXT("ImpactSequence sample view=%s n=%d frame=%llu sim=%.6f wall=%.6f dt=%.6f ")
        TEXT("gap=%llu skipped=%d dims=%llu mask=%d active=%d transport=%d particles=%d aa=%d dynamic=%d ")
        TEXT("scale=%d fft=%d flow=%d foam=%d hdr=%d eye=%.5f,%.5f,%.5f forward=%.5f,%.5f,%.5f ")
        TEXT("entries=%d id=%u at=%.5f,%.5f,%.5f speed=%.5f,%.5f,%.5f legacy=%d draw=%d,%d,%d,%d"),
        *View, Count, GFrameCounter, Sim, Now, FApp::GetDeltaTime(), Gap, int32(bFull),
        Dims, Mask, int32(bActive), Transport, Setting(TEXT("mc.Water.P3.SurfaceParticles")),
        Setting(TEXT("r.AntiAliasingMethod")), Setting(TEXT("r.DynamicRes.OperationMode")),
        Setting(TEXT("r.ScreenPercentage")), Setting(TEXT("mc.WaterFFT")), Setting(TEXT("mc.WaterFlowMap")),
        Setting(TEXT("mc.Water.Foam")), Setting(TEXT("r.HDR.EnableHDROutput")),
        Eye.X, Eye.Y, Eye.Z, Forward.X, Forward.Y, Forward.Z,
        Sample.Entries, Sample.Id, Sample.At.X, Sample.At.Y, Sample.At.Z,
        Sample.Velocity.X, Sample.Velocity.Y, Sample.Velocity.Z,
        Sample.Legacy, Sample.Sheets, Sample.Solids, Sample.Pixels, Sample.Other);
    ++Count;
    bDrain = Count >= MaxFrames || Sim - First >= 5. || (Impact >= 0. && Sim - Impact >= 1.35);
}
}

void Dimensions(uint64 Dims)
{
    if (auto* R = Recorder()) R->Dims = Dims;
}

void Entry(uint32 Body, const FVector& At, const FVector& Velocity)
{
    if (auto* R = Recorder())
    {
        ++R->Sample.Entries;
        R->Sample.Id = Body;
        R->Sample.At = At;
        R->Sample.Velocity = Velocity;
    }
}

void LegacySpawn()
{
    if (auto* R = Recorder()) ++R->Sample.Legacy;
}

void Tick(double Clock, const FVector& Eye, const FVector& Forward, bool bActive, int32 Transport)
{
    if (auto* R = Recorder())
    {
        R->Advance(Clock, Eye, Forward, bActive, Transport);
        R->Sample = {};
    }
}

int32 DrawMask()
{
    if (auto* R = Recorder()) return R->Mask;
    return -1;
}

void Packet(int32 Sheets, int32 Solids, int32 Pixels, int32 Other)
{
    if (auto* R = Recorder())
    {
        R->Sample.Sheets = Sheets;
        R->Sample.Solids = Solids;
        R->Sample.Pixels = Pixels;
        R->Sample.Other = Other;
    }
}
}
#endif
