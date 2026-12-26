#include "BridgeFrameGenerationHud.h"

#include "GenericPlatform/GenericWindow.h"
#include "GlobalShader.h"
#include "HAL/IConsoleManager.h"
#include "HDRHelper.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RHIStaticStates.h"
#include "ScreenPass.h"
#include "ShaderParameterStruct.h"
#include "UnrealClient.h"
#include "Widgets/SWindow.h"

namespace
{
    enum class EHudEncoding : uint32 { Passthrough, ScRGB, HDR10 };

    class FPresentationHudPS : public FGlobalShader
    {
        DECLARE_GLOBAL_SHADER(FPresentationHudPS);
        SHADER_USE_PARAMETER_STRUCT(FPresentationHudPS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, HudLayer)
            SHADER_PARAMETER_SAMPLER(SamplerState, HudSampler)
            SHADER_PARAMETER(uint32, HudEncoding)
            SHADER_PARAMETER(float, PaperWhiteNits)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };
    IMPLEMENT_GLOBAL_SHADER(FPresentationHudPS, "/MinecraftUEViewer/HudComposite.usf", "PresentationHud", SF_Pixel);

    struct FQueuedHud
    {
        TWeakPtr<SWindow> Window;
        FTextureRHIRef Texture;
        uint64 RenderFrame = 0;
        EHudEncoding Encoding = EHudEncoding::Passthrough;
        float PaperWhiteNits = 0.0f;
    };

    // Both publication and consumption run on the render thread. A skipped
    // present or a swap-chain resize must never reuse the last frame's HUD.
    FQueuedHud QueuedHud;
    FTextureRHIRef EncodedTexture;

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
        Prepare->PaperWhiteNits = Hud.PaperWhiteNits;
        Prepare->RenderTargets[0] = FRenderTargetBinding(Presentation, ERenderTargetLoadAction::ENoAction);
        AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.PreparePresentationHud"), ViewInfo, Rect, Rect, Shader, Prepare);

        if (bDrawRealFrame)
        {
            FRDGTextureRef Output = RegisterExternalTexture(Graph, BackBuffer, TEXT("Minecraft.RealBackBuffer"));
            auto* Params = Graph.AllocParameters<FPresentationHudPS::FParameters>();
            Params->HudLayer = Presentation;
            Params->HudSampler = PointClamp;
            Params->HudEncoding = uint32(EHudEncoding::Passthrough);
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

bool BridgeFrameGeneration::IsScRGB(EDisplayOutputFormat Format)
{
    return Format == EDisplayOutputFormat::HDR_ACES_1000nit_ScRGB ||
        Format == EDisplayOutputFormat::HDR_ACES_2000nit_ScRGB;
}

void BridgeFrameGeneration::QueueHud(FRenderTarget& Hud, const TSharedRef<SWindow>& Window, const FViewport& Viewport)
{
    EHudEncoding Encoding = EHudEncoding::Passthrough;
    float PaperWhiteNits = 0.0f;
    if (Viewport.GetSceneHDREnabled())
    {
        Encoding = IsScRGB(Viewport.GetDisplayOutputFormat()) ? EHudEncoding::ScRGB : EHudEncoding::HDR10;
        FHDRMetaData Metadata{};
        const FSlateRect Bounds = Window->GetRectInScreen();
        const TSharedPtr<FGenericWindow> Native = Window->GetNativeWindow();
        HDRGetMetaDataForWindow(Metadata, FVector2D(Bounds.Left, Bounds.Top), FVector2D(Bounds.Right, Bounds.Bottom),
            Native ? Native->GetOSWindowHandle() : nullptr);
        static const auto LuminanceMode = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.HDR.UI.Luminance.Mode"));
        static const auto Luminance = IConsoleManager::Get().FindTConsoleVariableDataFloat(TEXT("r.HDR.UI.Luminance"));
        static const auto Level = IConsoleManager::Get().FindTConsoleVariableDataFloat(TEXT("r.HDR.UI.Level"));
        PaperWhiteNits = (LuminanceMode && LuminanceMode->GetValueOnGameThread() && Luminance ?
            Luminance->GetValueOnGameThread() : Metadata.HDRPaperWhiteInNits) * (Level ? Level->GetValueOnGameThread() : 1.0f);
    }

    ENQUEUE_RENDER_COMMAND(QueueMinecraftPresentationHud)(
        [Target = &Hud, WeakWindow = TWeakPtr<SWindow>(Window), Encoding, PaperWhiteNits](FRHICommandList&)
        {
            QueuedHud = {WeakWindow, Target->GetRenderTargetTexture(), GFrameCounterRenderThread, Encoding, PaperWhiteNits};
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
    // FidelityFX composites this texture on both of its presents.
    const EPixelFormat Format = QueuedHud.Encoding == EHudEncoding::Passthrough ? PF_R8G8B8A8 : PF_FloatRGBA;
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
