// Included by BridgeGlassCapture.cpp in development builds only. Record both
// passes of the same view, without issuing synchronous screenshot requests or
// changing the AA settings. A missing frame must never silently shift the run.
#include "Async/Async.h"
#include "BridgeDisplayCapture.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "SceneManagement.h"

struct FBridgeGlassBurst
{
    static constexpr uint64 Length = 12;
    struct FPair
    {
        FRHIGPUTextureReadback Linear{TEXT("GlassBurst.BeforeDOF")};
        FRHIGPUTextureReadback SDR{TEXT("GlassBurst.Tonemap")};
        FString Base;
        uint64 Requested = 0, Rendered = 0;
        FIntPoint Input, Output;
        EPixelFormat InputFormat = PF_Unknown, OutputFormat = PF_Unknown;
        BridgeDisplayCapture::FDiagnosticFrame Display;
        float PreExposure = 0.f;
        float DeltaRealTimeSeconds = 0.f;
        FVector2D Jitter = FVector2D::ZeroVector;
        uint32 Sample = 0;
    };
    using FPairPtr = TSharedPtr<FPair, ESPMode::ThreadSafe>;
    FString Prefix;
    uint64 First = 0;
    bool bAlign = false;
    TArray<FPairPtr> Pending;

    void Begin(const FString& Name, uint64 Frame)
    {
        check(IsInRenderingThread());
        if ((!Prefix.IsEmpty() && Frame < First + Length) || !Pending.IsEmpty())
        {
            UE_LOG(LogTemp, Error, TEXT("GlassBurst overlapping request %s"), *Name);
            return;
        }
        First = Frame;
        bAlign = FParse::Param(FCommandLine::Get(), TEXT("BridgeGlassBurstAlign"));
        Prefix = Name;
        UE_LOG(LogTemp, Display, TEXT("GlassBurst start=%llu prefix=%s"), Frame, *Name);
    }

    void Subscribe(const FSceneView& View, FPostProcessingPassDelegateArray& Callbacks, bool bLinear)
    {
        if (Prefix.IsEmpty() || !View.Family) return;
        const uint64 Frame = View.Family->FrameCounter;
        if (bAlign)
        {
            // At native resolution TSR has eleven samples. A 24-frame path
            // repeats through all phases of this sequence within 264 frames.
            if (Frame < First || (Frame - First) % BridgeGlassMotion::Period != 0 ||
                !View.State || View.State->GetCurrentTemporalAASampleIndex() != 0) return;
            First = Frame;
            bAlign = false;
        }
        if (Frame < First || Frame - First >= Length) return;
        if (Pending.IsEmpty() || Pending.Last()->Requested != Frame)
        {
            FPairPtr Pair = MakeShared<FPair, ESPMode::ThreadSafe>();
            Pair->Requested = Frame;
            Pair->Base = FString::Printf(TEXT("%s-%02u"), *Prefix, uint32(Frame - First));
            Pending.Add(MoveTemp(Pair));
        }
        Callbacks.Add(FPostProcessingPassDelegate::CreateLambda(
            [Pair = Pending.Last(), bLinear](FRDGBuilder& Graph, const FSceneView& V, const FPostProcessMaterialInputs& Inputs)
            {
                const FScreenPassTexture Image = Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
                if (!Image.IsValid() || !V.Family || V.Family->FrameCounter != Pair->Requested) return Image;
                FIntRect R = Image.ViewRect;
                EPixelFormat& Format = bLinear ? Pair->InputFormat : Pair->OutputFormat;
                if (Format != PF_Unknown) return Image;
                Format = Image.Texture->Desc.Format;
                if (bLinear)
                {
                    Pair->Rendered = V.Family->FrameCounter;
                    Pair->DeltaRealTimeSeconds = V.Family->Time.GetDeltaRealTimeSeconds();
                    Pair->Input = R.Size();
                    Pair->PreExposure = V.State ? V.State->GetPreExposure() : 1.f;
                    Pair->Jitter = V.ViewMatrices.GetTemporalAAJitter();
                    Pair->Sample = V.State ? V.State->GetCurrentTemporalAASampleIndex() : 0;
                    R.Min.Y += R.Height() / 2 - 4;
                    R.Max.Y = R.Min.Y + 9;
                }
                else
                {
                    Pair->Output = R.Size();
                    Pair->Display.SetDisplay(*V.Family->RenderTarget);
                }
                AddEnqueueCopyPass(Graph, bLinear ? &Pair->Linear : &Pair->SDR, Image.Texture,
                    FResolveRect(R.Min.X, R.Min.Y, R.Max.X, R.Max.Y));
                return Image;
            }));
    }

    static void Encode(FPair& P)
    {
        int32 Pitch = 0;
        const void* Hdr = P.Linear.Lock(Pitch);
        const int32 W = P.Input.X, Width = P.Output.X, Height = P.Output.Y;
        if (!Hdr || Pitch < W || W < 9 || P.PreExposure <= 0.f ||
            (P.InputFormat != PF_FloatR11G11B10 && P.InputFormat != PF_FloatRGBA && P.InputFormat != PF_A32B32G32R32F))
        {
            if (Hdr) P.Linear.Unlock();
            UE_LOG(LogTemp, Error, TEXT("GlassBurst invalid linear readback %s format=%d"), *P.Base, int32(P.InputFormat));
            return;
        }
        TArray<uint8> Scan;
        Scan.SetNumUninitialized(9 * W * 3 * sizeof(float));
        float* Dst = reinterpret_cast<float*>(Scan.GetData());
        FVector Sum = FVector::ZeroVector;
        for (int32 Y = 0; Y < 9; ++Y)
        for (int32 X = 0; X < W; ++X)
        {
            const int32 I = Y * Pitch + X;
            const FLinearColor C = P.InputFormat == PF_FloatR11G11B10
                ? static_cast<const FFloat3Packed*>(Hdr)[I].ToLinearColor()
                : P.InputFormat == PF_FloatRGBA ? static_cast<const FFloat16Color*>(Hdr)[I].GetFloats()
                : static_cast<const FLinearColor*>(Hdr)[I];
            *Dst++ = C.R / P.PreExposure;
            *Dst++ = C.G / P.PreExposure;
            *Dst++ = C.B / P.PreExposure;
            if (FMath::Abs(X - W / 2) <= 4) Sum += FVector(C.R, C.G, C.B);
        }
        P.Linear.Unlock();
        const FVector Mean = Sum / (81. * P.PreExposure);
        if (!P.Display.Copy(P.SDR, P.OutputFormat, P.Output))
        {
            UE_LOG(LogTemp, Error, TEXT("GlassBurst invalid display readback %s format=%d encoding=%d"),
                *P.Base, int32(P.OutputFormat), int32(P.Display.Encoding));
            return;
        }
        const FString Json = FString::Printf(TEXT("{\"request_frame\":%llu,\"render_frame\":%llu,\"phase\":%u,")
            TEXT("\"jitter\":[%.12g,%.12g],\"sample_index\":%u,\"rgb\":[%.9g,%.9g,%.9g],\"pre_exposure\":%.9g,")
            TEXT("\"DeltaRealTimeSeconds\":%.12g,\"view_width\":%d,\"view_height\":%d,\"output_width\":%d,\"output_height\":%d,")
            TEXT("\"scan_rows\":9,\"display_encoding\":%d,\"paper_white_nits\":%.6g}\n"),
            P.Requested, P.Rendered, uint32(P.Rendered % BridgeGlassMotion::Period), P.Jitter.X, P.Jitter.Y, P.Sample,
            Mean.X, Mean.Y, Mean.Z, double(P.PreExposure), double(P.DeltaRealTimeSeconds), W, P.Input.Y, Width, Height,
            int32(P.Display.Encoding), P.Display.PaperWhiteNits);
        Async(EAsyncExecution::ThreadPool, [Base = P.Base, Json, Display = MoveTemp(P.Display), Rows = MoveTemp(Scan)]() mutable
        {
            FImage Pixels;
            Display.ToSdr(Pixels);
            const FString Marker = Base + TEXT(".linear.json");
            const FString Temp = Marker + TEXT(".tmp");
            if (!FImageUtils::SaveImageByExtension(*(Base + TEXT(".png")), Pixels) ||
                !FFileHelper::SaveArrayToFile(Rows, *(Base + TEXT(".rgb32"))) ||
                !FFileHelper::SaveStringToFile(Json, *Temp, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM) ||
                !IFileManager::Get().Move(*Marker, *Temp))
                UE_LOG(LogTemp, Error, TEXT("GlassBurst output failed %s"), *Base);
        });
    }

    void Poll()
    {
        for (int32 I = Pending.Num() - 1; I >= 0; --I)
        {
            auto& P = *Pending[I];
            if (P.InputFormat == PF_Unknown || P.OutputFormat == PF_Unknown) continue;
            if (!P.Linear.IsReady() || !P.SDR.IsReady()) continue;
            Encode(P);
            Pending.RemoveAt(I);
        }
    }
};
