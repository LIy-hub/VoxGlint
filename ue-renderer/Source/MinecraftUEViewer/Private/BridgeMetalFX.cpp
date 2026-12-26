#include "BridgeMetalFX.h"

#if PLATFORM_MAC && __has_include("PostProcess/PostProcessUpscale.h")
#include "IMetalDynamicRHI.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "ScreenPass.h"
#include "PostProcess/PostProcessUpscale.h"
#include "RenderGraphBuilder.h"
#include <MetalFX/MetalFX.h>

namespace BridgeMetalFX
{
    static TAtomic<bool> LastEncoded(false);

    bool ConsumeEncoded() { return LastEncoded.Exchange(false); }

    bool Requested()
    {
        static const bool OptIn = FParse::Param(FCommandLine::Get(), TEXT("BridgeMetalFX"));
        return OptIn && IsRHIMetal() &&
            [MTLFXSpatialScalerDescriptor supportsDevice:(id<MTLDevice>)GDynamicRHI->RHIGetNativeDevice()];
    }

    BEGIN_SHADER_PARAMETER_STRUCT(FScaleParameters, )
        RDG_TEXTURE_ACCESS(Input, ERHIAccess::SRVCompute)
        RDG_TEXTURE_ACCESS(Output, ERHIAccess::UAVCompute)
    END_SHADER_PARAMETER_STRUCT()

    struct FScaler
    {
        id<MTLFXSpatialScaler> Scaler = nil;
        ~FScaler() { [Scaler release]; }

        bool Prepare(FIntPoint In, FIntPoint Out)
        {
            if (Scaler && Scaler.inputWidth == NSUInteger(In.X) && Scaler.inputHeight == NSUInteger(In.Y) &&
                Scaler.outputWidth == NSUInteger(Out.X) && Scaler.outputHeight == NSUInteger(Out.Y)) return true;
            MTLFXSpatialScalerDescriptor* Desc = [[MTLFXSpatialScalerDescriptor alloc] init];
            Desc.inputWidth = In.X;
            Desc.inputHeight = In.Y;
            Desc.outputWidth = Out.X;
            Desc.outputHeight = Out.Y;
            Desc.colorTextureFormat = MTLPixelFormatRGBA16Float;
            Desc.outputTextureFormat = MTLPixelFormatRGBA16Float;
            Desc.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
            [Scaler release];
            Scaler = [Desc newSpatialScalerWithDevice:(id<MTLDevice>)GDynamicRHI->RHIGetNativeDevice()];
            [Desc release];
            return Scaler != nil;
        }
    };

    class FSpatial final : public ISpatialUpscaler
    {
    public:
        explicit FSpatial(FIntRect Rect) : OutputRect(Rect) {}
        const TCHAR* GetDebugName() const override { return TEXT("VoxGlint MetalFX Spatial"); }
        ISpatialUpscaler* Fork_GameThread(const FSceneViewFamily&) const override { return new FSpatial(OutputRect); }

        FScreenPassTexture AddPasses(FRDGBuilder& Graph, const FViewInfo& View, const FInputs& Args) const override
        {
            LastEncoded.Store(false);
            const FIntPoint In = Args.SceneColor.ViewRect.Size();
            const FIntPoint Out = OutputRect.Size();
            static FScaler State; // render thread, single game view
            if (Args.Stage != EUpscaleStage::PrimaryToOutput || OutputRect.Min != FIntPoint::ZeroValue ||
                In.X >= Out.X || In.Y >= Out.Y || (Args.OverrideOutput.IsValid() && Args.OverrideOutput.ViewRect != OutputRect)
                || !State.Prepare(In, Out))
            {
                return AddDefaultUpscalePass(Graph, View, Args, EUpscaleMethod::CatmullRom);
            }

            // Keep MetalFX away from framebuffer-only drawables and padded scene extents.
            auto MakeTexture = [&](FIntPoint Size, const TCHAR* Name)
            {
                return Graph.CreateTexture(FRDGTextureDesc::Create2D(Size, PF_FloatRGBA, FClearValueBinding::None,
                    TexCreate_ShaderResource | TexCreate_RenderTargetable | TexCreate_UAV), Name);
            };
            auto* Params = Graph.AllocParameters<FScaleParameters>();
            FRDGTextureRef Input = MakeTexture(In, TEXT("VoxGlint.MetalFX.Input"));
            FRDGTextureRef Output = MakeTexture(Out, TEXT("VoxGlint.MetalFX.Output"));
            Params->Input = Input;
            Params->Output = Output;
            AddDrawTexturePass(Graph, FScreenPassViewInfo(), Args.SceneColor.Texture, Input,
                Args.SceneColor.ViewRect.Min, FIntPoint::ZeroValue, In);
            Graph.AddPass(RDG_EVENT_NAME("VoxGlint MetalFX Spatial"), Params, ERDGPassFlags::Compute,
                [Input, Output](FRHICommandListImmediate& Cmd)
                {
                    // Submit the producing work before scheduling an external buffer on the same queue.
                    Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
                    auto* Src = Input->GetRHI();
                    auto* Dst = Output->GetRHI();
                    GetIMetalDynamicRHI()->RHIRunOnQueue([Src, Dst](MTL::CommandQueue* Queue)
                    {
                        @autoreleasepool
                        {
                            id<MTLCommandBuffer> Buffer = [(id<MTLCommandQueue>)Queue commandBuffer];
                            Buffer.label = @"VoxGlint MetalFX Spatial";
                            State.Scaler.colorTexture = (id<MTLTexture>)Src->GetNativeResource();
                            State.Scaler.outputTexture = (id<MTLTexture>)Dst->GetNativeResource();
                            [State.Scaler encodeToCommandBuffer:Buffer];
                            [Buffer commit];
                            State.Scaler.colorTexture = nil;
                            State.Scaler.outputTexture = nil;
                            LastEncoded.Store(true);
                        }
                    }, true);
                });
            if (!Args.OverrideOutput.IsValid()) return FScreenPassTexture(Output, OutputRect);
            AddDrawTexturePass(Graph, FScreenPassViewInfo(), Output, Args.OverrideOutput.Texture,
                FIntPoint::ZeroValue, OutputRect.Min, Out);
            return Args.OverrideOutput;
        }
    private:
        FIntRect OutputRect;
    };

    void Attach(FSceneViewFamily& Family)
    {
        if (!Requested()) return;
        static const auto* Spatial = IConsoleManager::Get().FindConsoleVariable(TEXT("r.TemporalAA.Upsampling"));
        if (!Spatial || Spatial->GetInt() != 0 || Family.Views.Num() != 1 || Family.GetPrimarySpatialUpscalerInterface() ||
            Family.GetTemporalUpscalerInterface()) return;
        const FSceneView& View = *Family.Views[0];
        if (View.bIsGameView && !View.bIsSceneCapture && !View.bIsReflectionCapture && !View.bIsPlanarReflection &&
            View.AntiAliasingMethod == AAM_TemporalAA)
        {
            Family.SetPrimarySpatialUpscalerInterface(new FSpatial(View.UnscaledViewRect));
        }
    }
}
#elif PLATFORM_MAC
// An installed engine can omit the private spatial upscaler interface.
namespace BridgeMetalFX
{
    bool Requested() { return false; }
    void Attach(FSceneViewFamily&) {}
    bool ConsumeEncoded() { return false; }
}
#endif
