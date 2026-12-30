#include "BridgeGlassCapture.h"

#include "Algo/AllOf.h"
#include "BridgeGlassLighting.h"
#include "BridgeGlassMotion.h"
#include "BridgeQuality.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Math/Float16Color.h"
#include "Math/PackedVector.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "RenderGraphUtils.h"
#include "RenderUtils.h"
#include "RHIGPUReadback.h"
#include "UnrealClient.h"
#if !UE_BUILD_SHIPPING
#include "BridgeGlassBurst.inl"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftBridgeExposure, Log, All);

namespace
{
    constexpr const TCHAR* LumenDiffuseIndirectName = TEXT("r.Lumen.DiffuseIndirect.Allow");

    int32 LumenDiffuseIndirectOnRenderThread()
    {
        static const auto* CVar = IConsoleManager::Get().FindTConsoleVariableDataInt(LumenDiffuseIndirectName);
        return CVar ? CVar->GetValueOnRenderThread() : INDEX_NONE;
    }
}

struct FBridgeGlassCapture::FPendingReadback
{
    explicit FPendingReadback(const FString& Base) : Path(Base + TEXT(".linear.json")) {}

    FRHIGPUTextureReadback Pixels{TEXT("MinecraftGlassLightProbe")};
    const FString Path;
    FIntRect Region;
    FIntPoint ViewSize;
    EPixelFormat Format = PF_Unknown;
    float PreExposure = 1.f;
    float EyeAdaptationExposure = 0.f;
    float ExposureMinEv100 = 0.f;
    float LocalHighlightContrastScale = 1.f;
    float LocalShadowContrastScale = 1.f;
    float ExposureMaxEv100 = 0.f;
    int32 LumenDiffuseIndirect = INDEX_NONE;
    int32 LocalExposureStrength = INDEX_NONE;
    int32 PlanarGrids = 0;
    FBridgeGlassLighting::FLocalShadowCounts GlassShadows;
    bool bViewUsesLumenMethod = false;
    bool bHardwareLighting = false;
    bool bMegaLights = false;
    bool bFixedExposure = false;
    bool bVirtualShadowMaps = false;
};

#if !UE_BUILD_SHIPPING
struct FBridgeGlassCapture::FEyeAdaptationReadback
{
    FRHIGPUBufferReadback Data{TEXT("MinecraftExposureProbe")};
    double SampleAt = 0.0;
    float DeltaSeconds = 0.0f;
    FVector Eye = FVector::ZeroVector;
    float MinEV = 0.0f;
    float MaxEV = 0.0f;
};
#endif

FBridgeGlassCapture::FBridgeGlassCapture(const FAutoRegister& AutoReg, UWorld* World, const FString& InDirectory, bool bInReportSettings)
    : FWorldSceneViewExtension(AutoReg, World), Directory(InDirectory),
        bTraceHandoffs(FParse::Param(FCommandLine::Get(), TEXT("BridgeGlassTraceHandoffs"))),
#if !UE_BUILD_SHIPPING
        bTraceExposure(FParse::Param(FCommandLine::Get(), TEXT("BridgeExposureTrace"))),
#endif
        bReportSettings(bInReportSettings),
        bCaptureLateHdr(FParse::Param(FCommandLine::Get(), TEXT("BridgeCaptureLateHdr")))
{
#if !UE_BUILD_SHIPPING
    if (FParse::Param(FCommandLine::Get(), TEXT("BridgeGlassBurst")))
        Burst = MakeShared<FBridgeGlassBurst, ESPMode::ThreadSafe>();
#endif
}

TSharedPtr<FBridgeGlassCapture, ESPMode::ThreadSafe> FBridgeGlassCapture::Create(UWorld* World)
{
    FString Path;
    if (!FParse::Value(FCommandLine::Get(), TEXT("BridgeGlassCaptureDir="), Path) || Path.IsEmpty() ||
        !IFileManager::Get().MakeDirectory(*Path, true))
    {
        return nullptr;
    }
    int32 RequestedGi = INDEX_NONE;
    const bool bOverrideGi = FParse::Value(FCommandLine::Get(), TEXT("BridgeGlassQADiffuseGI="), RequestedGi) &&
        (RequestedGi == 0 || RequestedGi == 1);
    if (bOverrideGi)
    {
        if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(LumenDiffuseIndirectName))
        {
            CVar->Set(RequestedGi, ECVF_SetByCommandline);
        }
    }
    return FSceneViewExtensions::NewExtension<FBridgeGlassCapture>(World, Path, bOverrideGi);
}

void FBridgeGlassCapture::Tick(bool bSceneReady, const FBridgeGlassLighting& Lighting)
{
    const int32 PendingHandoffs = Lighting.PendingHandoffCount();
    const double Now = FPlatformTime::Seconds();
    if (bTraceHandoffs && LastPendingHandoffs != PendingHandoffs)
    {
        const FString Path = Directory / TEXT("light-handoffs.csv");
        const FString Row = FString::Printf(TEXT("%.6f,%d\n"), Now, PendingHandoffs);
        if (LastPendingHandoffs == INDEX_NONE)
        {
            FFileHelper::SaveStringToFile(TEXT("time_seconds,pending_sources\n") + Row, *Path,
                FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        }
        else
        {
            FFileHelper::SaveStringToFile(Row, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
                &IFileManager::Get(), FILEWRITE_Append);
        }
        LastPendingHandoffs = PendingHandoffs;
    }
    if (!bSceneReady || PendingHandoffs != 0 || Now < NextCheck)
    {
        return;
    }
    NextCheck = Now + 0.065;
    const FString Path = Directory / TEXT("capture-request.txt");
    const int64 Length = IFileManager::Get().FileSize(*Path);
    FString Request;
    if (Length <= 0 || Length > 66 || !FFileHelper::LoadFileToString(Request, *Path))
    {
        return;
    }
    Request.TrimStartAndEndInline();
    if (Request.IsEmpty() || Request.Len() > 64 || Request == LastRequest ||
        !Algo::AllOf(Request, [](TCHAR C) { return FChar::IsAlnum(C) || C == TEXT('-'); }))
    {
        return;
    }
#if !UE_BUILD_SHIPPING
    if (Burst || BridgeGlassMotion::Mode() != BridgeGlassMotion::EMode::Off)
    {
        // A "-pNN" suffix requests a specific point along the path. Do not
        // consume the request before that frame, even if the game thread runs fast.
        const int32 N = Request.Len();
        if (N >= 4 && Request[N - 4] == TEXT('-') && Request[N - 3] == TEXT('p') &&
            FChar::IsDigit(Request[N - 2]) && FChar::IsDigit(Request[N - 1]))
        {
            const int32 Target = FCString::Atoi(*Request.Right(2));
            if (Target >= BridgeGlassMotion::Period)
            {
                UE_LOG(LogTemp, Error, TEXT("Invalid glass replay phase %s"), *Request);
                LastRequest = Request;
                return;
            }
            if (BridgeGlassMotion::Phase() != Target)
            {
                NextCheck = 0.;
                return;
            }
        }
        UE_LOG(LogTemp, Display, TEXT("GlassMotion request=%s frame=%llu phase=%d"),
            *Request, GFrameCounter, BridgeGlassMotion::Phase());
    }
#endif
    LastRequest = Request;
    const FString Basename = Directory / Request;
#if !UE_BUILD_SHIPPING
    if (Burst && Request.Len() >= 10 && Request.LeftChop(2).EndsWith(TEXT("-burst-p")))
    {
        ENQUEUE_RENDER_COMMAND(MinecraftGlassBurst)(
            [Recorder = Burst, Basename, Start = GFrameCounter](FRHICommandListImmediate&)
            {
                Recorder->Begin(Basename, Start);
            });
        return;
    }
#endif
    const bool bHardwareLighting = BridgeQuality::HardwareLighting();
    const bool bMegaLights = BridgeQuality::MegaLights();
    const bool bFixedExposure = BridgeQuality::ExposureMode() == 0;
    const int32 ExposureStrength = BridgeQuality::LocalExposureStrength();
    const int32 PlanarGrids = Lighting.PlanarGridCount();
    const auto Shadows = Lighting.LocalShadowCounts();
    FScreenshotRequest::RequestScreenshot(Basename + TEXT(".png"), false, false);
    ENQUEUE_RENDER_COMMAND(MinecraftGlassRequestCapture)(
        [Self = StaticCastSharedRef<FBridgeGlassCapture>(AsShared()), Basename, bHardwareLighting, bMegaLights,
            bFixedExposure, ExposureStrength, PlanarGrids, Shadows](FRHICommandListImmediate&)
        {
            Self->Readback = MakeShared<FPendingReadback, ESPMode::ThreadSafe>(Basename);
            Self->Readback->bHardwareLighting = bHardwareLighting;
            Self->Readback->bMegaLights = bMegaLights;
            Self->Readback->bFixedExposure = bFixedExposure;
            Self->Readback->LocalExposureStrength = ExposureStrength;
            Self->Readback->PlanarGrids = PlanarGrids;
            Self->Readback->GlassShadows = Shadows;
        });
}

void FBridgeGlassCapture::SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& View,
    FPostProcessingPassDelegateArray& Callbacks, bool bIsPassEnabled)
{
    if (!View.bIsGameView || View.bIsSceneCapture || View.bIsReflectionCapture || View.bIsOfflineRender)
    {
        return;
    }
    const EPostProcessingPass HdrPass = bCaptureLateHdr ? EPostProcessingPass::MotionBlur : EPostProcessingPass::BeforeDOF;
    if (Pass == HdrPass && Readback && Readback->Format == PF_Unknown)
    {
        Callbacks.Add(FAfterPassCallbackDelegate::CreateRaw(this, &FBridgeGlassCapture::CaptureHdr));
    }
#if !UE_BUILD_SHIPPING
    if (Burst && (Pass == EPostProcessingPass::BeforeDOF || Pass == EPostProcessingPass::Tonemap))
        Burst->Subscribe(View, Callbacks, Pass == EPostProcessingPass::BeforeDOF);
    if (Pass == EPostProcessingPass::Tonemap && bTraceExposure && bIsPassEnabled)
    {
        Callbacks.Add(FAfterPassCallbackDelegate::CreateRaw(this, &FBridgeGlassCapture::TraceExposure));
    }
#endif
}

#if !UE_BUILD_SHIPPING
FScreenPassTexture FBridgeGlassCapture::TraceExposure(FRDGBuilder& Graph, const FSceneView& View,
    const FPostProcessMaterialInputs& Inputs)
{
    constexpr int32 MaxOutstandingSamples = 12;
    if (FRDGPooledBuffer* Buffer = View.GetEyeAdaptationBuffer();
        Buffer && ExposureReadbacks.Num() < MaxOutstandingSamples)
    {
        auto Sample = MakeShared<FEyeAdaptationReadback, ESPMode::ThreadSafe>();
        Sample->SampleAt = FPlatformTime::Seconds();
        Sample->DeltaSeconds = View.Family->Time.GetDeltaWorldTimeSeconds();
        Sample->Eye = View.ViewLocation;
        Sample->MinEV = View.FinalPostProcessSettings.AutoExposureMinBrightness;
        Sample->MaxEV = View.FinalPostProcessSettings.AutoExposureMaxBrightness;
        AddEnqueueCopyPass(Graph, &Sample->Data, Graph.RegisterExternalBuffer(Buffer), sizeof(FVector4f));
        ExposureReadbacks.Add(MoveTemp(Sample));
    }
    return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
}
#endif

FScreenPassTexture FBridgeGlassCapture::CaptureHdr(FRDGBuilder& Graph, const FSceneView& View,
    const FPostProcessMaterialInputs& Inputs)
{
    const FScreenPassTexture Output = Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
    if (!Readback || Readback->Format != PF_Unknown || !Output.IsValid() ||
        (Output.Texture->Desc.Format != PF_FloatRGBA && Output.Texture->Desc.Format != PF_A32B32G32R32F &&
            Output.Texture->Desc.Format != PF_FloatR11G11B10))
    {
        return Output;
    }
    const FIntPoint Middle = Output.ViewRect.Min + Output.ViewRect.Size() / 2;
    const FIntPoint Margin(4, 4);
    Readback->Region = FIntRect((Middle - Margin).ComponentMax(Output.ViewRect.Min),
        (Middle + Margin + FIntPoint(1, 1)).ComponentMin(Output.ViewRect.Max));
    Readback->ViewSize = Output.ViewRect.Size();
#if !UE_BUILD_SHIPPING
    if (BridgeGlassMotion::Mode() != BridgeGlassMotion::EMode::Off && View.Family)
    {
        const FVector Eye = View.ViewMatrices.GetViewOrigin();
        const uint64 Frame = View.Family->FrameCounter;
        UE_LOG(LogTemp, Display, TEXT("GlassMotion rendered=%s frame=%llu phase=%d eyeUE=%.3f,%.3f,%.3f"),
            *Readback->Path, Frame, int32(Frame % BridgeGlassMotion::Period), Eye.X, Eye.Y, Eye.Z);
    }
#endif
    Readback->Format = Output.Texture->Desc.Format;
    Readback->PreExposure = View.State ? View.State->GetPreExposure() : 1.f;
    Readback->EyeAdaptationExposure = View.GetLastEyeAdaptationExposure();
    Readback->LocalHighlightContrastScale = View.FinalPostProcessSettings.LocalExposureHighlightContrastScale;
    Readback->LocalShadowContrastScale = View.FinalPostProcessSettings.LocalExposureShadowContrastScale;
    Readback->LumenDiffuseIndirect = LumenDiffuseIndirectOnRenderThread();
    Readback->bViewUsesLumenMethod = View.FinalPostProcessSettings.DynamicGlobalIlluminationMethod ==
        EDynamicGlobalIlluminationMethod::Lumen;
    Readback->bVirtualShadowMaps = UseVirtualShadowMaps(View.GetShaderPlatform(), View.GetFeatureLevel());
    Readback->ExposureMinEv100 = View.FinalPostProcessSettings.AutoExposureMinBrightness;
    Readback->ExposureMaxEv100 = View.FinalPostProcessSettings.AutoExposureMaxBrightness;
    // UE blends the two bounds independently into the view. Allow float rounding at an equal EV.
    constexpr float EqualExposureToleranceEv = 1.e-4f;
    Readback->bFixedExposure &= FMath::IsNearlyEqual(Readback->ExposureMinEv100, Readback->ExposureMaxEv100,
        EqualExposureToleranceEv);
    const FIntRect& Rect = Readback->Region;
    AddEnqueueCopyPass(Graph, &Readback->Pixels, Output.Texture, FResolveRect(Rect.Min.X, Rect.Min.Y, Rect.Max.X, Rect.Max.Y));
    return Output;
}

void FBridgeGlassCapture::PreRenderViewFamily_RenderThread(FRDGBuilder&, FSceneViewFamily&)
{
#if !UE_BUILD_SHIPPING
    if (Burst) Burst->Poll();
    if (bTraceExposure)
    {
        ExposureReadbacks.RemoveAll([](const auto& Sample)
        {
            if (!Sample->Data.IsReady())
            {
                return false;
            }
            if (const auto* Data = static_cast<const FVector4f*>(Sample->Data.Lock(sizeof(FVector4f))))
            {
                // PostProcessVisualizeHDR.usf reads scale (white), scale/bias (purple) and metered luminance.
                UE_LOG(LogMinecraftBridgeExposure, Display,
                    TEXT("ExposureFrame at=%.6f dt=%.6f eye=(%.2f,%.2f,%.2f) min=%.6f max=%.6f exposure=%.9g metered=%.9g compensation=%.9g"),
                    Sample->SampleAt, Sample->DeltaSeconds, Sample->Eye.X, Sample->Eye.Y, Sample->Eye.Z,
                    Sample->MinEV, Sample->MaxEV, Data->X, Data->Z, Data->W);
                Sample->Data.Unlock();
            }
            return true;
        });
    }
#endif
    if (bReportSettings && !bSettingsReported)
    {
        bSettingsReported = true;
        const FString Actual = FString::Printf(TEXT("{\"lumen_diffuse_indirect_allow\":%d}\n"), LumenDiffuseIndirectOnRenderThread());
        FFileHelper::SaveStringToFile(Actual, *(Directory / TEXT("glass-qa-settings.json")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
    }
    if (!Readback || Readback->Format == PF_Unknown || !Readback->Pixels.IsReady())
    {
        return;
    }
    auto Completed = MoveTemp(Readback);
    int32 Pitch = 0;
    const void* Bytes = Completed->Pixels.Lock(Pitch);
    if (!Bytes)
    {
        return;
    }
    FVector Sum = FVector::ZeroVector;
    const FIntPoint Size = Completed->Region.Size();
    for (int32 Y = 0; Y < Size.Y; ++Y)
    {
        for (int32 X = 0; X < Size.X; ++X)
        {
            const int32 Index = Y * Pitch + X;
            FLinearColor Color;
            switch (Completed->Format)
            {
                case PF_FloatR11G11B10:
                    Color = static_cast<const FFloat3Packed*>(Bytes)[Index].ToLinearColor();
                    break;
                case PF_FloatRGBA:
                    Color = static_cast<const FFloat16Color*>(Bytes)[Index].GetFloats();
                    break;
                default:
                    Color = static_cast<const FLinearColor*>(Bytes)[Index];
                    break;
            }
            Sum += FVector(Color.R, Color.G, Color.B);
        }
    }
    Completed->Pixels.Unlock();
    const FVector Linear = Sum / (double(Size.X * Size.Y) * FMath::Max(Completed->PreExposure, UE_SMALL_NUMBER));
    const auto BoolValue = [](bool bSet) { return bSet ? TEXT("true") : TEXT("false"); };
    const FString Json = FString::Printf(TEXT("{\"rgb\":[%.9g,%.9g,%.9g],\"pre_exposure\":%.9g,\"sample_width\":%d,\"sample_height\":%d,"
        "\"view_width\":%d,\"view_height\":%d,\"lumen_diffuse_indirect_allow\":%d,\"view_uses_lumen_method\":%s,"
        "\"hardware_lighting\":%s,\"virtual_shadow_maps\":%s,\"mega_lights\":%s,\"fixed_exposure\":%s,\"local_exposure_strength\":%d,"
        "\"eye_adaptation_exposure\":%.9g,\"local_highlight_contrast_scale\":%.9g,\"local_shadow_contrast_scale\":%.9g,"
        "\"exposure_min_ev100\":%.9g,\"exposure_max_ev100\":%.9g,\"exposure_span_ev100\":%.9g,"
        "\"glass_ray_shadow_sources\":%d,\"glass_vsm_shadow_sources\":%d,\"glass_conventional_shadow_sources\":%d,\"glass_planar_grids\":%d}\n"),
        Linear.X, Linear.Y, Linear.Z, double(Completed->PreExposure), Size.X, Size.Y, Completed->ViewSize.X,
        Completed->ViewSize.Y, Completed->LumenDiffuseIndirect, BoolValue(Completed->bViewUsesLumenMethod),
        BoolValue(Completed->bHardwareLighting), BoolValue(Completed->bVirtualShadowMaps), BoolValue(Completed->bMegaLights),
        BoolValue(Completed->bFixedExposure), Completed->LocalExposureStrength, double(Completed->EyeAdaptationExposure),
        double(Completed->LocalHighlightContrastScale), double(Completed->LocalShadowContrastScale), double(Completed->ExposureMinEv100),
        double(Completed->ExposureMaxEv100), double(Completed->ExposureMaxEv100) - double(Completed->ExposureMinEv100),
        Completed->GlassShadows.RayTraced,
        Completed->bVirtualShadowMaps ? Completed->GlassShadows.ShadowMapped : 0,
        Completed->bVirtualShadowMaps ? 0 : Completed->GlassShadows.ShadowMapped, Completed->PlanarGrids);
    const FString Temp = Completed->Path + TEXT(".tmp");
    if (FFileHelper::SaveStringToFile(Json, *Temp, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
    {
        IFileManager::Get().Move(*Completed->Path, *Temp);
    }
}
