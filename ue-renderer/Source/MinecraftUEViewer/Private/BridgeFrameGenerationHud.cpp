#include "BridgeFrameGenerationHud.h"

#include "BridgeDisplayColor.h"
#include "BridgeHdr.h"
#include "GlobalShader.h"
#include "HAL/IConsoleManager.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RHIStaticStates.h"
#include "ScreenPass.h"
#include "ShaderParameterStruct.h"
#include "UnrealClient.h"
#include "Widgets/SWindow.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ClearQuad.h"
#include "Math/Float16Color.h"
#include "Misc/AutomationTest.h"
#include "RenderingThread.h"
#endif

namespace
{
    using EHudEncoding = BridgeDisplayColor::EEncoding;

    class FPresentationHudPS : public FGlobalShader
    {
        DECLARE_GLOBAL_SHADER(FPresentationHudPS);
        SHADER_USE_PARAMETER_STRUCT(FPresentationHudPS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, HudLayer)
            SHADER_PARAMETER_SAMPLER(SamplerState, HudSampler)
            SHADER_PARAMETER(uint32, HudEncoding)
            SHADER_PARAMETER(uint32, HudCalibration)
            SHADER_PARAMETER(float, PaperWhiteNits)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };
    IMPLEMENT_GLOBAL_SHADER(FPresentationHudPS, "/MinecraftUEViewer/HudComposite.usf", "PresentationHud", SF_Pixel);

    class FBridgePqHudPS : public FGlobalShader
    {
        DECLARE_GLOBAL_SHADER(FBridgePqHudPS);
        SHADER_USE_PARAMETER_STRUCT(FBridgePqHudPS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, HudLayer)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, PqScene)
            SHADER_PARAMETER(uint32, HudCalibration)
            SHADER_PARAMETER(float, PaperWhiteNits)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };
    IMPLEMENT_GLOBAL_SHADER(FBridgePqHudPS, "/MinecraftUEViewer/HudComposite.usf", "CompositePqHud", SF_Pixel);

    float HudLuminanceNits(const FRenderTarget& Scene)
    {
        // Match Slate's luminance settings using the same display snapshot as the
        // scene. Re-querying the desktop can select a different display mid-move.
        static const auto Mode = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.HDR.UI.Luminance.Mode"));
        static const auto Luminance = IConsoleManager::Get().FindTConsoleVariableDataFloat(TEXT("r.HDR.UI.Luminance"));
        static const auto Level = IConsoleManager::Get().FindTConsoleVariableDataFloat(TEXT("r.HDR.UI.Level"));
        const float Nits = Mode && Mode->GetValueOnGameThread() && Luminance
            ? Luminance->GetValueOnGameThread() : Scene.GetHDRPaperWhiteInNits();
        return Nits * (Level ? Level->GetValueOnGameThread() : 1.0f);
    }

    void AddHdrHudPass(FRDGBuilder& Graph, FRDGTextureRef Source, FRDGTextureRef Output,
        bool bScRGB, float UiNits, bool bCalibration)
    {
        const FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIFeatureLevel);
        const FScreenPassViewInfo ViewInfo(GMaxRHIFeatureLevel);
        const FScreenPassTextureViewport Rect(Output);
        if (bScRGB)
        {
            // scRGB is already linear. Fixed-function premultiplied blending can
            // composite in place without allocating or sampling a scene copy.
            auto* Params = Graph.AllocParameters<FPresentationHudPS::FParameters>();
            Params->HudLayer = Source;
            Params->HudSampler = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp>::GetRHI();
            Params->HudEncoding = uint32(EHudEncoding::ScRGB);
            Params->HudCalibration = bCalibration;
            Params->PaperWhiteNits = UiNits;
            Params->RenderTargets[0] = FRenderTargetBinding(Output, ERenderTargetLoadAction::ELoad);
            FRHIBlendState* Blend = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_InverseSourceAlpha>::GetRHI();
            const TShaderMapRef<FScreenPassVS> VertexShader(ShaderMap);
            const TShaderMapRef<FPresentationHudPS> Shader(ShaderMap);
            AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.CompositeScRGBHud"), ViewInfo,
                Rect, Rect, VertexShader, Shader, Blend, Params);
        }
        else
        {
            // PQ is nonlinear. The swap chain need not be sampleable or have UAV
            // support, so read a transient copy and replace the encoded pixels.
            FRDGTextureRef SceneCopy = Graph.CreateTexture(FRDGTextureDesc::Create2D(Output->Desc.Extent,
                Output->Desc.Format, FClearValueBinding::None, TexCreate_ShaderResource), TEXT("Minecraft.PqScene"));
            AddCopyTexturePass(Graph, Output, SceneCopy);
            auto* Params = Graph.AllocParameters<FBridgePqHudPS::FParameters>();
            Params->HudLayer = Source;
            Params->PqScene = SceneCopy;
            Params->HudCalibration = bCalibration;
            Params->PaperWhiteNits = UiNits;
            Params->RenderTargets[0] = FRenderTargetBinding(Output, ERenderTargetLoadAction::ENoAction);
            const TShaderMapRef<FBridgePqHudPS> Shader(ShaderMap);
            AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.CompositePqHud"), ViewInfo, Rect, Rect, Shader, Params);
        }
    }

    struct FQueuedHud
    {
        TWeakPtr<SWindow> Window;
        FTextureRHIRef Texture;
        uint64 RenderFrame = 0;
        EHudEncoding Encoding = EHudEncoding::SDR;
        float PaperWhiteNits = 0.0f;
        bool bCalibration = false;
    };

    // Both publication and consumption run on the render thread. A skipped
    // present or a swap-chain resize must never reuse the last frame's HUD.
    FQueuedHud QueuedHud;
    FTextureRHIRef EncodedTexture;

    // The bundled FidelityFX DX12 compositor creates its two UI PSOs at the
    // first native present (even with no UI). ResizeBuffers only replaces the
    // textures. Rebinding the old RTV format to a new one is invalid on D3D12.
    struct FFsrHudFormat
    {
        UPTRINT WindowId = 0;
        EPixelFormat Initial = PF_Unknown;

        bool Accept(UPTRINT Id, EPixelFormat Format)
        {
            if (WindowId != Id || Initial == PF_Unknown)
            {
                WindowId = Id;
                Initial = Format;
            }
            return Initial == Format;
        }
    };
    FFsrHudFormat FsrHudFormat;
    TAtomic<bool> FsrFormatBlocked{false};

    FTextureRHIRef RenderHud(SWindow& Window, FRHITexture* BackBuffer, EPixelFormat Format,
        ERHIAccess InputAccess, bool bDrawRealFrame)
    {
        check(IsInRenderingThread());
        if (!BackBuffer || !QueuedHud.Texture || QueuedHud.RenderFrame != GFrameCounterRenderThread ||
            QueuedHud.Window.Pin().Get() != &Window)
        {
            return {};
        }

        FQueuedHud Hud = MoveTemp(QueuedHud);
        const FIntPoint Size = BackBuffer->GetSizeXY();
        if (Hud.Texture->GetSizeXY() != Size)
        {
            return {};
        }

        FRHICommandListImmediate& RHICmdList = FRHICommandListExecutor::GetImmediateCommandList();
        FRDGBuilder Graph(RHICmdList);
        FRDGTextureRef Source = RegisterExternalTexture(Graph, Hud.Texture, TEXT("Minecraft.Hud.Canvas"));
        const FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIFeatureLevel);
        const TShaderMapRef<FPresentationHudPS> Shader(ShaderMap);
        const FScreenPassViewInfo ViewInfo(GMaxRHIFeatureLevel);
        const FScreenPassTextureViewport Rect(Source);
        FRHISamplerState* PointClamp = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp>::GetRHI();

        if (!EncodedTexture || EncodedTexture->GetSizeXY() != Size || EncodedTexture->GetFormat() != Format)
        {
            ETextureCreateFlags Flags = TexCreate_RenderTargetable | TexCreate_ShaderResource;
            if (InputAccess == ERHIAccess::UAVCompute)
            {
                Flags |= TexCreate_UAV;
            }
            EncodedTexture = RHICmdList.CreateTexture(FRHITextureCreateDesc::Create2D(TEXT("Minecraft.Hud.Presentation"), Size, Format)
                .SetFlags(Flags));
            UE_LOG(LogTemp, Display, TEXT("Minecraft frame-generation HUD: %dx%d %s, output encoding=%d."),
                Size.X, Size.Y, GPixelFormats[Format].Name, int32(Hud.Encoding));
        }
        FRDGTextureRef Presentation = RegisterExternalTexture(Graph, EncodedTexture, TEXT("Minecraft.Hud.Presentation"));
        auto* Prepare = Graph.AllocParameters<FPresentationHudPS::FParameters>();
        Prepare->HudLayer = Source;
        Prepare->HudSampler = PointClamp;
        Prepare->HudEncoding = uint32(Hud.Encoding);
        Prepare->HudCalibration = Hud.bCalibration;
        Prepare->PaperWhiteNits = Hud.PaperWhiteNits;
        Prepare->RenderTargets[0] = FRenderTargetBinding(Presentation, ERenderTargetLoadAction::ENoAction);
        AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.PreparePresentationHud"), ViewInfo, Rect, Rect, Shader, Prepare);

        if (bDrawRealFrame)
        {
            FRDGTextureRef Output = RegisterExternalTexture(Graph, BackBuffer, TEXT("Minecraft.RealBackBuffer"));
            auto* Params = Graph.AllocParameters<FPresentationHudPS::FParameters>();
            Params->HudLayer = Presentation;
            Params->HudSampler = PointClamp;
            Params->HudEncoding = uint32(EHudEncoding::SDR);
            Params->HudCalibration = 0;
            Params->PaperWhiteNits = 0.0f;
            Params->RenderTargets[0] = FRenderTargetBinding(Output, ERenderTargetLoadAction::ELoad);
            FRHIBlendState* Blend = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_InverseSourceAlpha>::GetRHI();
            const TShaderMapRef<FScreenPassVS> VertexShader(ShaderMap);
            AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.CompositeHudOnRealFrame"), ViewInfo,
                Rect, Rect, VertexShader, Shader, Blend, Params);
            Graph.SetTextureAccessFinal(Output, ERHIAccess::Present);
        }
        Graph.SetTextureAccessFinal(Presentation, InputAccess);
        Graph.Execute();
        return EncodedTexture;
    }
}

bool BridgeFrameGeneration::IsFsrHudFormatBlocked()
{
    return FsrFormatBlocked.Load();
}

void BridgeFrameGeneration::CompositeHdrHud(FRenderTarget& Hud, FRenderTarget& Scene)
{
    const bool bScRGB = BridgeDisplayColor::Encoding(Scene.GetDisplayOutputFormat()) == EHudEncoding::ScRGB;
    const float UiNits = HudLuminanceNits(Scene);
    const bool bCalibration = BridgeHdr::GetCalibration().bShow;
    // Like FCanvas::Flush_GameThread, resolve the current frame's targets on the
    // render thread between viewport begin/end. Never retain the back buffer.
    ENQUEUE_RENDER_COMMAND(CompositeMinecraftHdrHud)(
        [Layer = &Hud, Target = &Scene, bScRGB, UiNits, bCalibration](FRHICommandListImmediate& RHICmdList)
        {
            const FTextureRHIRef& Source = Layer->GetRenderTargetTexture();
            const FTextureRHIRef& Output = Target->GetRenderTargetTexture();
            if (!Source || !Output || Source->GetSizeXY() != Output->GetSizeXY())
            {
                return;
            }
            FRDGBuilder Graph(RHICmdList);
            FRDGTextureRef Canvas = RegisterExternalTexture(Graph, Source, TEXT("Minecraft.Hud.Canvas"));
            FRDGTextureRef Display = RegisterExternalTexture(Graph, Output, TEXT("Minecraft.HdrScene"));
            AddHdrHudPass(Graph, Canvas, Display, bScRGB, UiNits, bCalibration);
            Graph.Execute();
        });
}

void BridgeFrameGeneration::QueueHud(FRenderTarget& Hud, const TSharedRef<SWindow>& Window, const FViewport& Viewport)
{
    EHudEncoding Encoding = EHudEncoding::SDR;
    float PaperWhiteNits = 0.0f;
    if (Viewport.GetSceneHDREnabled())
    {
        Encoding = BridgeDisplayColor::Encoding(Viewport.GetDisplayOutputFormat());
        PaperWhiteNits = HudLuminanceNits(Viewport);
    }

    const bool bCalibration = Viewport.GetSceneHDREnabled() && BridgeHdr::GetCalibration().bShow;
    ENQUEUE_RENDER_COMMAND(QueueMinecraftPresentationHud)(
        [Target = &Hud, WeakWindow = TWeakPtr<SWindow>(Window), Encoding, PaperWhiteNits, bCalibration](FRHICommandList&)
        {
            QueuedHud = {WeakWindow, Target->GetRenderTargetTexture(), GFrameCounterRenderThread,
                Encoding, PaperWhiteNits, bCalibration};
        });
}

void BridgeFrameGeneration::ReleaseHudOutput()
{
    ENQUEUE_RENDER_COMMAND(ReleaseMinecraftPresentationHud)(
        [](FRHICommandList&)
        {
            QueuedHud = {};
            EncodedTexture.SafeRelease();
        });
}

FTextureRHIRef BridgeFrameGeneration::RenderFsrHud(SWindow& Window, FRHITexture* BackBuffer)
{
    check(IsInRenderingThread());
    if (!BackBuffer)
    {
        return {};
    }
    const bool bBlocked = !FsrHudFormat.Accept(reinterpret_cast<UPTRINT>(&Window), BackBuffer->GetFormat());
    if (bBlocked != FsrFormatBlocked.Load())
    {
        FsrFormatBlocked.Store(bBlocked);
        UE_LOG(LogTemp, Display, TEXT("Minecraft FSR UI format: first=%s current=%s frame generation blocked=%d."),
            GPixelFormats[FsrHudFormat.Initial].Name, GPixelFormats[BackBuffer->GetFormat()].Name, bBlocked);
    }
    // FidelityFX composites this texture on both of its presents.
    const EPixelFormat Format = QueuedHud.Encoding == EHudEncoding::SDR ? PF_R8G8B8A8 : PF_FloatRGBA;
    if (bBlocked)
    {
        // A monitor move can precede the game-thread settings poll. Draw the
        // last queued HUD locally and unregister the vendor UI immediately.
        RenderHud(Window, BackBuffer, Format, ERHIAccess::SRVCompute, true);
        return {};
    }
    return RenderHud(Window, BackBuffer, Format, ERHIAccess::SRVCompute, false);
}

FTextureRHIRef BridgeFrameGeneration::RenderXeSSHud(SWindow& Window, FRHITexture* BackBuffer)
{
    // Preserve byte alpha on SDR swap chains, including UE's RGB10 default.
    const EPixelFormat Format = BackBuffer && BackBuffer->GetFormat() == PF_B8G8R8A8 ? PF_B8G8R8A8 : PF_R8G8B8A8;
    return RenderHud(Window, BackBuffer, Format, ERHIAccess::UAVCompute, true);
}

FTextureRHIRef BridgeFrameGeneration::RenderStreamlineHud(SWindow& Window, FRHITexture* BackBuffer)
{
    // Streamline requires an independent alpha with more than two bits even for HDR10 output.
    return RenderHud(Window, BackBuffer, PF_B8G8R8A8, ERHIAccess::CopySrc, true);
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeFsrHudFormatTest, "MinecraftUEViewer.HDR.FsrHudFormat",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeFsrHudFormatTest::RunTest(const FString&)
{
    FFsrHudFormat Format;
    TestTrue(TEXT("Initial DXGI presentation"), Format.Accept(1, PF_A2B10G10R10));
    TestTrue(TEXT("Changing SDR to HDR10 with the same format"), Format.Accept(1, PF_A2B10G10R10));
    TestFalse(TEXT("FP16 cannot reuse an RGB10 PSO"), Format.Accept(1, PF_FloatRGBA));
    TestFalse(TEXT("A second FP16 frame must remain blocked"), Format.Accept(1, PF_FloatRGBA));
    TestTrue(TEXT("Restoring the initial format"), Format.Accept(1, PF_A2B10G10R10));
    TestTrue(TEXT("New presentation window"), Format.Accept(2, PF_FloatRGBA));
    TestFalse(TEXT("RGB10 cannot reuse an FP16 PSO"), Format.Accept(2, PF_A2B10G10R10));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeHdrHudTest, "MinecraftUEViewer.HDR.HudComposite",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::NonNullRHI | EAutomationTestFlags::EngineFilter)

bool FBridgeHdrHudTest::RunTest(const FString&)
{
    // Both encodings can be exercised offscreen, even on an SDR test machine.
    // The scene is 40 nits, HUD white is 200 nits. Column 2 must yield 120 nits,
    // not the arithmetic mean of the two PQ code values.
    TArray<FFloat16Color> ScRgbPixels, PqPixels;
    ENQUEUE_RENDER_COMMAND(TestMinecraftHdrHud)(
        [&ScRgbPixels, &PqPixels](FRHICommandListImmediate& Cmd)
        {
            for (bool bScRGB : {true, false})
            {
                const FIntPoint Size(4, 2);
                const float Gray = bScRGB ? 0.5f : 0.419284f;
                const auto Flags = TexCreate_ShaderResource | TexCreate_RenderTargetable;
                FTextureRHIRef Target = Cmd.CreateTexture(FRHITextureCreateDesc::Create2D(
                    TEXT("Minecraft.TestHdrScene"), Size, PF_FloatRGBA).SetFlags(Flags));
                FRDGBuilder Graph(Cmd);
                FRDGTextureRef Display = RegisterExternalTexture(Graph, Target, TEXT("Minecraft.TestHdrScene"));
                FRDGTextureRef Hud = Graph.CreateTexture(FRDGTextureDesc::Create2D(Size, PF_FloatRGBA,
                    FClearValueBinding::Transparent, Flags), TEXT("Minecraft.TestHdrHud"));
                AddClearRenderTargetPass(Graph, Display, FLinearColor(Gray, Gray, Gray, 0.375f));
                auto* Params = Graph.AllocParameters<FRenderTargetParameters>();
                Params->RenderTargets[0] = FRenderTargetBinding(Hud, ERenderTargetLoadAction::EClear);
                Graph.AddPass(RDG_EVENT_NAME("Minecraft.HudTestPattern"), Params, ERDGPassFlags::Raster,
                    [](FRDGAsyncTask, FRHICommandList& Draw)
                    {
                        Draw.SetViewport(1, 0, 0, 2, 2, 1);
                        DrawClearQuad(Draw, FLinearColor::White);
                        Draw.SetViewport(2, 0, 0, 3, 2, 1);
                        DrawClearQuad(Draw, FLinearColor(0.5f, 0.5f, 0.5f, 0.5f));
                        Draw.SetViewport(3, 0, 0, 4, 2, 1);
                        DrawClearQuad(Draw, FLinearColor::Red);
                    });
                AddHdrHudPass(Graph, Hud, Display, bScRGB, 200.0f, true);
                Graph.Execute();
                Cmd.ReadSurfaceFloatData(Target, FIntRect(0, 0, 4, 2), bScRGB ? ScRgbPixels : PqPixels,
                    FReadSurfaceDataFlags(RCM_MinMax));
            }
        });
    FlushRenderingCommands();
    if (!TestEqual(TEXT("scRGB readback"), ScRgbPixels.Num(), 8) || !TestEqual(TEXT("PQ readback"), PqPixels.Num(), 8))
    {
        return false;
    }
    auto CheckPixel = [this](const TCHAR* Label, const FFloat16Color& Pixel, float R, float G, float B)
    {
        const FLinearColor Actual = Pixel.GetFloats();
        TestTrue(FString::Printf(TEXT("%s, observed %s"), Label, *Actual.ToString()),
            Actual.Equals(FLinearColor(R, G, B, 0.375f), 0.002f));
    };
    CheckPixel(TEXT("scRGB calibration area"), ScRgbPixels[1], 0.5f, 0.5f, 0.5f);
    CheckPixel(TEXT("scRGB transparent"), ScRgbPixels[4], 0.5f, 0.5f, 0.5f);
    CheckPixel(TEXT("scRGB white"), ScRgbPixels[5], 2.5f, 2.5f, 2.5f);
    CheckPixel(TEXT("scRGB half white"), ScRgbPixels[6], 1.5f, 1.5f, 1.5f);
    CheckPixel(TEXT("scRGB red"), ScRgbPixels[7], 2.5f, 0.0f, 0.0f);
    CheckPixel(TEXT("PQ calibration area"), PqPixels[1], 0.419284f, 0.419284f, 0.419284f);
    CheckPixel(TEXT("PQ transparent"), PqPixels[4], 0.419284f, 0.419284f, 0.419284f);
    CheckPixel(TEXT("PQ white"), PqPixels[5], 0.579133f, 0.579133f, 0.579133f);
    CheckPixel(TEXT("PQ half white"), PqPixels[6], 0.526487f, 0.526487f, 0.526487f);
    CheckPixel(TEXT("PQ Rec.2020 red"), PqPixels[7], 0.531028f, 0.325797f, 0.219126f);
    return true;
}
#endif
