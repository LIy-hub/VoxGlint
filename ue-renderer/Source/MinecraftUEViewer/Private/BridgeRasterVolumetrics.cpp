#include "BridgeRasterVolumetrics.h"

#include "Engine/World.h"
#include "GlobalShader.h"
#include "PostProcess/PostProcessInputs.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIStaticStates.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "ScreenPass.h"
#include "SystemTextures.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#endif

namespace
{
    bool IsUintPixelFormat(EPixelFormat Format)
    {
        return Format == PF_R8_UINT || Format == PF_R16_UINT || Format == PF_R32_UINT ||
            Format == PF_R8G8B8A8_UINT || Format == PF_R32G32B32A32_UINT;
    }

    bool IsFloatOrUnormPixelFormat(EPixelFormat Format)
    {
        return !IsUintPixelFormat(Format) &&
            Format != PF_R8_SINT && Format != PF_R16_SINT && Format != PF_R32_SINT;
    }

    bool WantsAirVolume(const BridgeRaster::FFrameContext& Frame)
    {
        // Zero is the explicit Off setting. Other dimensions have their own
        // minimum haze and the debug view still needs the volume.
        return Frame.bVolumetricsEnabled && (Frame.Dimension != 0 || Frame.FogDensityScale > 0.0f);
    }

    bool ShouldRunExtension(const BridgeRaster::FFrameContext& Frame)
    {
        return Frame.bRasterModeActive &&
            (WantsAirVolume(Frame) || Frame.AtmosphereLook > 0.001f || Frame.DebugView == 5);
    }

    DECLARE_GPU_STAT_NAMED(McRasterVolumetricsRaymarch, TEXT("MinecraftRasterVolumetricsRaymarch"));
    DECLARE_GPU_STAT_NAMED(McRasterVolumetricsComposite, TEXT("MinecraftRasterVolumetricsComposite"));

    class FRasterVolumetricsRaymarchPS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FRasterVolumetricsRaymarchPS);
        SHADER_USE_PARAMETER_STRUCT(FRasterVolumetricsRaymarchPS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, OpaqueDepth)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, FloodfillVolume)
            SHADER_PARAMETER_SAMPLER(SamplerState, FloodfillSampler)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<uint>, OcclusionVolume)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, TransmissionVolume)
            SHADER_PARAMETER(FIntPoint, PixelMin)
            SHADER_PARAMETER(FIntPoint, PixelMax)
            SHADER_PARAMETER(FIntVector, VolumeRingWrap)
            SHADER_PARAMETER(int32, VolumeSize)
            SHADER_PARAMETER(FIntVector, VolumeWindowMin3)
            SHADER_PARAMETER(float, InvVolumeSize)
            SHADER_PARAMETER(FVector3f, CameraPositionMC)
            SHADER_PARAMETER(float, FloodfillGain)
            SHADER_PARAMETER(FVector3f, KeyLightDirUE)
            SHADER_PARAMETER(float, KeyLightStrength)
            SHADER_PARAMETER(FVector3f, KeyLightDirMC)
            SHADER_PARAMETER(float, Daylight)
            SHADER_PARAMETER(FVector3f, KeyLightColor)
            SHADER_PARAMETER(float, Overcast)
            SHADER_PARAMETER(FVector3f, SkyHorizonColor)
            SHADER_PARAMETER(float, CaveOutdoor)
            SHADER_PARAMETER(FVector3f, NetherFogColor)
            SHADER_PARAMETER(float, FogDensityScale)
            SHADER_PARAMETER(float, Clock)
            SHADER_PARAMETER(float, LpvFogStrength)
            SHADER_PARAMETER(float, FadeStartBlocks)
            SHADER_PARAMETER(float, FadeEndBlocks)
            SHADER_PARAMETER(float, AtmosphereLook)
            SHADER_PARAMETER(float, ColorStrength)
            SHADER_PARAMETER(float, AirMediaWeight)
            SHADER_PARAMETER(uint32, VolumetricSteps)
            SHADER_PARAMETER(uint32, Dimension)
            SHADER_PARAMETER(uint32, FrameCounter)
            SHADER_PARAMETER(uint32, bHasFloodfillVolume)
            SHADER_PARAMETER(uint32, bLpvCloudyFog)
            SHADER_PARAMETER(float, KeyVisibility)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    class FRasterVolumetricsCompositePS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FRasterVolumetricsCompositePS);
        SHADER_USE_PARAMETER_STRUCT(FRasterVolumetricsCompositePS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, OpaqueDepth)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, SceneColor)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, VolumetricTex)
            SHADER_PARAMETER(FIntPoint, PixelMin)
            SHADER_PARAMETER(FIntPoint, PixelMax)
            SHADER_PARAMETER(FIntPoint, HalfMax)
            SHADER_PARAMETER(float, AtmosphereLook)
            SHADER_PARAMETER(uint32, DebugView)
            SHADER_PARAMETER(uint32, bHasVolumeTex)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FRasterVolumetricsRaymarchPS, "/MinecraftUEViewer/Private/McRasterVolumetrics.usf", "RaymarchPS", SF_Pixel);
    IMPLEMENT_GLOBAL_SHADER(FRasterVolumetricsCompositePS, "/MinecraftUEViewer/Private/McRasterVolumetrics.usf", "CompositePS", SF_Pixel);
}

class FBridgeRasterVolumetrics::FView final : public FWorldSceneViewExtension
{
public:
    FView(const FAutoRegister& AutoReg, UWorld* World, TSharedRef<BridgeRaster::FSharedRenderState> InSharedState)
        : FWorldSceneViewExtension(AutoReg, World)
        , SharedState(MoveTemp(InSharedState))
    {
    }

    void SetFrame(const BridgeRaster::FFrameContext& Frame)
    {
        const bool bWasActive = bGameActive;
        bGameActive = ShouldRunExtension(Frame);
        if (bGameActive || bWasActive)
        {
            ENQUEUE_RENDER_COMMAND(MinecraftRasterVolumetricsFrame)(
                [Self = StaticCastSharedRef<FView>(AsShared()), Frame](FRHICommandListImmediate&)
                {
                    Self->RenderFrame = Frame;
                });
        }
    }

    void ClearFrame()
    {
        bGameActive = false;
        ENQUEUE_RENDER_COMMAND(MinecraftRasterVolumetricsReset)(
            [Self = StaticCastSharedRef<FView>(AsShared())](FRHICommandListImmediate&)
            {
                Self->RenderFrame = BridgeRaster::FFrameContext{};
                Self->FallbackDepths.Reset();
            });
    }

    virtual bool IsActiveThisFrame_Internal(const FSceneViewExtensionContext& Context) const override
    {
        return bGameActive && FWorldSceneViewExtension::IsActiveThisFrame_Internal(Context);
    }

    // Run after RasterIndirect (10) and before CaveGlow (2) / NetherPost (1) / WaterP2 (0).
    virtual int32 GetPriority() const override { return 5; }
    virtual void SetupViewFamily(FSceneViewFamily&) override {}
    virtual void SetupView(FSceneViewFamily&, FSceneView&) override {}
    virtual void BeginRenderViewFamily(FSceneViewFamily&) override {}

    virtual void PreRenderViewFamily_RenderThread(FRDGBuilder&, FSceneViewFamily&) override
    {
        FallbackDepths.Reset();
    }

    virtual void PrePostProcessPass_RenderThread(FRDGBuilder&, const FSceneView& View,
        const FPostProcessingInputs& Inputs) override
    {
        if (!ShouldRunExtension(RenderFrame) || !Inputs.SceneTextures || !BridgeRaster::IsEligibleRasterView(View))
        {
            return;
        }
        if (FRDGTextureRef Depth = Inputs.SceneTextures->GetParameters()->SceneDepthTexture)
        {
            FallbackDepths.Add(&View, Depth);
        }
    }

    virtual void SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& View,
        FPostProcessingPassDelegateArray& Callbacks, bool) override
    {
        if (Pass == EPostProcessingPass::BeforeDOF && ShouldRunExtension(RenderFrame) &&
            BridgeRaster::IsEligibleRasterView(View))
        {
            Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FView::Execute));
        }
    }

private:
    FScreenPassTexture Execute(FRDGBuilder& Graph, const FSceneView& View, const FPostProcessMaterialInputs& Inputs)
    {
        const FScreenPassTexture Scene = FScreenPassTexture::CopyFromSlice(Graph,
            Inputs.GetInput(EPostProcessMaterialInput::SceneColor));
        if (!Scene.IsValid() || Scene.ViewRect.Width() <= 0 || Scene.ViewRect.Height() <= 0)
        {
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }

        FRDGTextureRef OpaqueDepth = nullptr;
        if (SharedState->GraphPtr == &Graph)
        {
            if (const FRDGTextureRef* Found = SharedState->OpaqueDepthByView.Find(&View))
            {
                OpaqueDepth = *Found;
            }
        }
        if (!OpaqueDepth)
        {
            if (const FRDGTextureRef* Fallback = FallbackDepths.Find(&View))
            {
                OpaqueDepth = *Fallback;
            }
        }
        if (!OpaqueDepth)
        {
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }

        const BridgeRaster::FFrameContext& Frame = RenderFrame;
        const FIntPoint SafeMin(
            FMath::Clamp(Scene.ViewRect.Min.X, 0, OpaqueDepth->Desc.Extent.X - 1),
            FMath::Clamp(Scene.ViewRect.Min.Y, 0, OpaqueDepth->Desc.Extent.Y - 1));
        const FIntPoint SafeMax(
            FMath::Clamp(Scene.ViewRect.Max.X - 1, SafeMin.X, OpaqueDepth->Desc.Extent.X - 1),
            FMath::Clamp(Scene.ViewRect.Max.Y - 1, SafeMin.Y, OpaqueDepth->Desc.Extent.Y - 1));

        const FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(View.GetShaderPlatform());
        // Suppress air volumetrics when fully submerged in water/lava, especially with WaterP2 active.
        const float WaterSuppress = Frame.bHasWaterP2 ? 1.0f : 0.82f;
        const float AirMediaWeight = FMath::Clamp(1.0f - Frame.InWaterWeight * WaterSuppress, 0.0f, 1.0f)
            * FMath::Clamp(1.0f - Frame.InLavaWeight, 0.0f, 1.0f);
        const bool bRunRaymarch = (WantsAirVolume(Frame) && AirMediaWeight > 0.001f) || Frame.DebugView == 5;
        if (!bRunRaymarch && Frame.AtmosphereLook <= 0.001f)
        {
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }
        FRDGTextureRef HalfVolTex = nullptr;
        FIntPoint HalfMax(0, 0);

        if (bRunRaymarch)
        {
            bool bHasVolume = false;
            FRDGTextureRef FloodfillTex = nullptr;
            FRDGTextureRef OcclusionTex = nullptr;
            FRDGTextureRef TransmissionTex = nullptr;
            FIntVector WindowMin = FIntVector::ZeroValue;
            FIntVector RingWrap = FIntVector::ZeroValue;
            int32 VolumeSize = 1;
            float FloodfillGain = FMath::Clamp(Frame.FloodfillGain, 0.0f, 4.0f);
            float FadeStart = 48.0f;
            float FadeEnd = 60.0f;

            if (SharedState->GraphPtr == &Graph && SharedState->bFloodfillValid &&
                SharedState->FloodfillRDG && SharedState->OcclusionRDG && SharedState->TransmissionRDG)
            {
                const int32 S = SharedState->VolumeSize;
                const bool bPow2 = S > 0 && (S & (S - 1)) == 0;
                const FRDGTextureDesc& FDesc = SharedState->FloodfillRDG->Desc;
                const FRDGTextureDesc& ODesc = SharedState->OcclusionRDG->Desc;
                const FRDGTextureDesc& TDesc = SharedState->TransmissionRDG->Desc;
                const bool bValid3D = bPow2 &&
                    FDesc.Dimension == ETextureDimension::Texture3D &&
                    ODesc.Dimension == ETextureDimension::Texture3D &&
                    TDesc.Dimension == ETextureDimension::Texture3D &&
                    FDesc.Extent == FIntPoint(S, S) && FDesc.Depth == S &&
                    ODesc.Extent == FIntPoint(S, S) && ODesc.Depth == S &&
                    TDesc.Extent == FIntPoint(S, S) && TDesc.Depth == S &&
                    IsUintPixelFormat(ODesc.Format) &&
                    IsFloatOrUnormPixelFormat(FDesc.Format) &&
                    IsFloatOrUnormPixelFormat(TDesc.Format);

                if (bValid3D)
                {
                    bHasVolume = true;
                    FloodfillTex = SharedState->FloodfillRDG;
                    OcclusionTex = SharedState->OcclusionRDG;
                    TransmissionTex = SharedState->TransmissionRDG;
                    WindowMin = SharedState->WindowMinBlocks;
                    RingWrap = SharedState->RingWrap;
                    VolumeSize = S;
                    FloodfillGain = FMath::Clamp(SharedState->FloodfillGain, 0.0f, 4.0f);
                    FadeStart = FMath::Max(1.0f, SharedState->FadeStartBlocks);
                    FadeEnd = FMath::Max(FadeStart + 1.0f, SharedState->FadeEndBlocks);
                }
            }

            if (!bHasVolume)
            {
                const FRDGTextureDesc DummyFloatDesc = FRDGTextureDesc::Create3D(
                    FIntVector(1, 1, 1), PF_FloatRGBA, FClearValueBinding::None,
                    TexCreate_ShaderResource | TexCreate_UAV);
                FloodfillTex = Graph.CreateTexture(DummyFloatDesc, TEXT("Minecraft.RasterVol.DummyFloodfill"));
                AddClearUAVPass(Graph, Graph.CreateUAV(FloodfillTex), FVector4f(0.0f, 0.0f, 0.0f, 0.0f));

                TransmissionTex = Graph.CreateTexture(DummyFloatDesc, TEXT("Minecraft.RasterVol.DummyTransmission"));
                AddClearUAVPass(Graph, Graph.CreateUAV(TransmissionTex), FVector4f(1.0f, 1.0f, 1.0f, 1.0f));

                const FRDGTextureDesc DummyUintDesc = FRDGTextureDesc::Create3D(
                    FIntVector(1, 1, 1), PF_R32_UINT, FClearValueBinding::None,
                    TexCreate_ShaderResource | TexCreate_UAV);
                OcclusionTex = Graph.CreateTexture(DummyUintDesc, TEXT("Minecraft.RasterVol.DummyOcclusion"));
                AddClearUAVPass(Graph, Graph.CreateUAV(OcclusionTex), FUintVector4(0u, 0u, 0u, 0u));
            }

            const FIntPoint HalfSize = FIntPoint::DivideAndRoundUp(Scene.ViewRect.Size(), 2);
            HalfMax = FIntPoint(FMath::Max(0, HalfSize.X - 1), FMath::Max(0, HalfSize.Y - 1));
            HalfVolTex = Graph.CreateTexture(
                FRDGTextureDesc::Create2D(HalfSize, PF_FloatRGBA, FClearValueBinding::None,
                    TexCreate_ShaderResource | TexCreate_RenderTargetable),
                TEXT("Minecraft.RasterVol.Half"));

            const FVector3f KeyDirUE = Frame.KeyLightDirectionUE.GetSafeNormal(1.0e-4f, FVector3f(0.0f, 0.0f, 1.0f));
            const FVector3f KeyDirMC = FVector3f(-KeyDirUE.Y, KeyDirUE.Z, KeyDirUE.X).GetSafeNormal(1.0e-4f, FVector3f(0.0f, 1.0f, 0.0f));

            RDG_EVENT_SCOPE_STAT(Graph, McRasterVolumetricsRaymarch, "MinecraftRasterVolumetricsRaymarch");
            auto* RayParams = Graph.AllocParameters<FRasterVolumetricsRaymarchPS::FParameters>();
            RayParams->View = View.ViewUniformBuffer;
            RayParams->OpaqueDepth = OpaqueDepth;
            RayParams->FloodfillVolume = FloodfillTex;
            RayParams->FloodfillSampler = TStaticSamplerState<SF_Trilinear, AM_Wrap, AM_Wrap, AM_Wrap>::GetRHI();
            RayParams->OcclusionVolume = OcclusionTex;
            RayParams->TransmissionVolume = TransmissionTex;
            RayParams->PixelMin = SafeMin;
            RayParams->PixelMax = SafeMax;
            RayParams->VolumeRingWrap = RingWrap;
            RayParams->VolumeSize = VolumeSize;
            RayParams->VolumeWindowMin3 = WindowMin;
            RayParams->InvVolumeSize = 1.0f / float(FMath::Max(1, VolumeSize));
            // Lock raymarch origin to the active render view origin (inverse of ToUnreal*100) so view bobbing
            // and walking never cause volumetric shafts to drift relative to terrain geometry.
            const FVector ViewOriginUE = View.ViewMatrices.GetViewOrigin();
            const FVector ViewOriginMC = ViewOriginUE.ContainsNaN()
                ? Frame.CameraPositionMC
                : FVector(-ViewOriginUE.Y * 0.01, ViewOriginUE.Z * 0.01, ViewOriginUE.X * 0.01);
            RayParams->CameraPositionMC = FVector3f(ViewOriginMC);
            RayParams->FloodfillGain = FloodfillGain;
            RayParams->KeyLightDirUE = KeyDirUE;
            RayParams->KeyLightStrength = FMath::Max(0.0f, Frame.KeyLightStrength);
            RayParams->KeyLightDirMC = KeyDirMC;
            RayParams->Daylight = FMath::Clamp(Frame.Daylight, 0.0f, 1.0f);
            RayParams->KeyLightColor = Frame.KeyLightColor;
            RayParams->Overcast = FMath::Clamp(Frame.Overcast, 0.0f, 1.0f);
            RayParams->SkyHorizonColor = Frame.SkyHorizonColor;
            RayParams->CaveOutdoor = FMath::Clamp(Frame.CaveOutdoor, 0.0f, 1.0f);
            RayParams->NetherFogColor = Frame.NetherFogColor;
            RayParams->FogDensityScale = FMath::Clamp(Frame.FogDensityScale, 0.15f, 2.0f);
            RayParams->Clock = Frame.Clock;
            RayParams->LpvFogStrength = FMath::Clamp(Frame.LpvFogStrength, 0.0f, 3.0f);
            RayParams->FadeStartBlocks = FadeStart;
            RayParams->FadeEndBlocks = FadeEnd;
            RayParams->AtmosphereLook = FMath::Clamp(Frame.AtmosphereLook, 0.0f, 1.0f);
            RayParams->ColorStrength = FMath::Clamp(Frame.ColorStrength, 0.0f, 2.5f);
            RayParams->AirMediaWeight = AirMediaWeight;
            RayParams->VolumetricSteps = uint32(FMath::Clamp(Frame.VolumetricSteps, 6, 16));
            RayParams->Dimension = uint32(FMath::Clamp(Frame.Dimension, 0, 3));
            RayParams->FrameCounter = Frame.FrameCounter;
            RayParams->bHasFloodfillVolume = bHasVolume ? 1u : 0u;
            RayParams->bLpvCloudyFog = Frame.bLpvCloudyFog ? 1u : 0u;
            RayParams->KeyVisibility = Frame.KeyVisibility;
            RayParams->RenderTargets[0] = FRenderTargetBinding(HalfVolTex, ERenderTargetLoadAction::ENoAction);

            AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.RasterVol.Raymarch"), View,
                FScreenPassTextureViewport(HalfVolTex), FScreenPassTextureViewport(Scene),
                TShaderMapRef<FRasterVolumetricsRaymarchPS>(ShaderMap), RayParams);
        }

        RDG_EVENT_SCOPE_STAT(Graph, McRasterVolumetricsComposite, "MinecraftRasterVolumetricsComposite");
        FScreenPassRenderTarget Output = Inputs.OverrideOutput;
        if (!Output.IsValid())
        {
            Output = FScreenPassRenderTarget::CreateFromInput(Graph, Scene, ERenderTargetLoadAction::ENoAction,
                TEXT("Minecraft.RasterVol.Composite"));
        }

        auto* CompParams = Graph.AllocParameters<FRasterVolumetricsCompositePS::FParameters>();
        CompParams->View = View.ViewUniformBuffer;
        CompParams->OpaqueDepth = OpaqueDepth;
        CompParams->SceneColor = Scene.Texture;
        CompParams->VolumetricTex = HalfVolTex ? HalfVolTex : GSystemTextures.GetBlackDummy(Graph);
        CompParams->PixelMin = SafeMin;
        CompParams->PixelMax = SafeMax;
        CompParams->HalfMax = HalfMax;
        CompParams->AtmosphereLook = FMath::Clamp(Frame.AtmosphereLook, 0.0f, 1.0f);
        CompParams->DebugView = uint32(FMath::Clamp(Frame.DebugView, 0, 8));
        CompParams->bHasVolumeTex = HalfVolTex != nullptr ? 1u : 0u;
        CompParams->RenderTargets[0] = Output.GetRenderTargetBinding();

        AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.RasterVol.Composite"), View,
            FScreenPassTextureViewport(Output), FScreenPassTextureViewport(Scene),
            TShaderMapRef<FRasterVolumetricsCompositePS>(ShaderMap), CompParams);

        return MoveTemp(Output);
    }

    TSharedRef<BridgeRaster::FSharedRenderState> SharedState;
    bool bGameActive = false;
    BridgeRaster::FFrameContext RenderFrame;
    TMap<const FSceneView*, FRDGTextureRef> FallbackDepths;
};

FBridgeRasterVolumetrics::FBridgeRasterVolumetrics(UWorld* World, TSharedRef<BridgeRaster::FSharedRenderState> InSharedState)
{
    if (World)
    {
        ViewExtension = FSceneViewExtensions::NewExtension<FView>(World, MoveTemp(InSharedState));
    }
}

FBridgeRasterVolumetrics::~FBridgeRasterVolumetrics()
{
    Reset();
    ViewExtension.Reset();
}

void FBridgeRasterVolumetrics::UpdateFrame(const BridgeRaster::FFrameContext& Frame)
{
    if (ViewExtension)
    {
        ViewExtension->SetFrame(Frame);
    }
}

void FBridgeRasterVolumetrics::Reset()
{
    if (ViewExtension)
    {
        ViewExtension->ClearFrame();
    }
}

float FBridgeRasterVolumetrics::HenyeyGreensteinPhase(float CosTheta, float G)
{
    const float ClampedCos = FMath::Clamp(CosTheta, -1.0f, 1.0f);
    const float ClampedG = FMath::Clamp(G, -0.99f, 0.99f);
    const float G2 = ClampedG * ClampedG;
    const float Denom = FMath::Max(1.0f + G2 - 2.0f * ClampedG * ClampedCos, 1.0e-4f);
    return (1.0f - G2) / (4.0f * UE_PI * Denom * FMath::Sqrt(Denom));
}

void FBridgeRasterVolumetrics::ComputeLogStepInterval(int32 StepIndex, int32 StepCount, float MinDistM, float MaxDistM,
    float Jitter01, float& OutStartM, float& OutEndM, float& OutSampleM, float& OutDeltaM)
{
    const int32 N = FMath::Clamp(StepCount, 1, 64);
    const int32 I = FMath::Clamp(StepIndex, 0, N - 1);
    const float SafeMin = FMath::Max(MinDistM, 1.0e-3f);
    const float SafeMax = FMath::Max(MaxDistM, SafeMin);
    const float Ratio = SafeMax / SafeMin;
    const float T0 = float(I) / float(N);
    const float T1 = float(I + 1) / float(N);
    const float Xi = FMath::Clamp(Jitter01, 0.0f, 1.0f);
    const float TS = float(I + Xi) / float(N);

    OutStartM = SafeMin * FMath::Pow(Ratio, T0);
    OutEndM = (I + 1 == N) ? SafeMax : (SafeMin * FMath::Pow(Ratio, T1));
    OutSampleM = FMath::Clamp(SafeMin * FMath::Pow(Ratio, TS), OutStartM, OutEndM);
    OutDeltaM = FMath::Max(OutEndM - OutStartM, 0.0f);
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeRasterConfigAndVolumetricsTest,
    "MinecraftUEViewer.NearBridge.RasterConfigAndVolumetrics",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeRasterConfigAndVolumetricsTest::RunTest(const FString&)
{
    struct FScopedCVarInt
    {
        IConsoleVariable* Var = nullptr;
        int32 Prev = 0;
        explicit FScopedCVarInt(const TCHAR* Name)
            : Var(IConsoleManager::Get().FindConsoleVariable(Name))
        {
            if (Var) Prev = Var->GetInt();
        }
        ~FScopedCVarInt()
        {
            if (Var) Var->SetWithCurrentPriority(Prev);
        }
    };

    struct FScopedCVarFloat
    {
        IConsoleVariable* Var = nullptr;
        float Prev = 0.0f;
        explicit FScopedCVarFloat(const TCHAR* Name)
            : Var(IConsoleManager::Get().FindConsoleVariable(Name))
        {
            if (Var) Prev = Var->GetFloat();
        }
        ~FScopedCVarFloat()
        {
            if (Var) Var->SetWithCurrentPriority(Prev);
        }
    };

    {
        BridgeRaster::FFrameContext Frame;
        Frame.bRasterModeActive = true;
        Frame.AtmosphereLook = 0.0f;
        Frame.FogDensityScale = 0.0f;
        TestFalse(TEXT("Overworld fog off skips the volume pass"), ShouldRunExtension(Frame));
        Frame.AtmosphereLook = 1.0f;
        TestTrue(TEXT("Keep atmosphere grading without raymarch"), ShouldRunExtension(Frame) && !WantsAirVolume(Frame));
        Frame.AtmosphereLook = 0.0f;
        Frame.DebugView = 5;
        TestTrue(TEXT("Volume debug still works"), ShouldRunExtension(Frame));
        Frame.DebugView = 0;
        Frame.Dimension = 1;
        TestTrue(TEXT("Nether retains its minimum haze"), WantsAirVolume(Frame));
        Frame.Dimension = 0;
        Frame.FogDensityScale = 0.05f;
        TestTrue(TEXT("Positive density re-enables fog"), WantsAirVolume(Frame));
    }

    // 1. Validate BridgeRaster::FloodfillSize normalization (<= 80 -> 64, else 128).
    {
        FScopedCVarInt SizeVar(TEXT("mcue.Raster.FloodfillSize"));
        TestNotNull(TEXT("mcue.Raster.FloodfillSize exists"), SizeVar.Var);
        if (SizeVar.Var)
        {
            for (int32 Input : { -16, 0, 32, 64, 80 })
            {
                SizeVar.Var->SetWithCurrentPriority(Input);
                TestEqual(*FString::Printf(TEXT("FloodfillSize(%d) normalizes to 64"), Input),
                    BridgeRaster::FloodfillSize(), 64);
            }
            for (int32 Input : { 81, 96, 128, 256 })
            {
                SizeVar.Var->SetWithCurrentPriority(Input);
                TestEqual(*FString::Printf(TEXT("FloodfillSize(%d) normalizes to 128"), Input),
                    BridgeRaster::FloodfillSize(), 128);
            }
        }
    }

    // 2. Validate VolumetricSteps clamping (6..16) and AtmosphereLook clamping (0..1).
    {
        FScopedCVarInt StepsVar(TEXT("mcue.Raster.VolumetricSteps"));
        TestNotNull(TEXT("mcue.Raster.VolumetricSteps exists"), StepsVar.Var);
        if (StepsVar.Var)
        {
            StepsVar.Var->SetWithCurrentPriority(-3);
            TestEqual(TEXT("VolumetricSteps clamps negative to 6"), BridgeRaster::VolumetricSteps(), 6);
            StepsVar.Var->SetWithCurrentPriority(5);
            TestEqual(TEXT("VolumetricSteps clamps 5 to 6"), BridgeRaster::VolumetricSteps(), 6);
            StepsVar.Var->SetWithCurrentPriority(10);
            TestEqual(TEXT("VolumetricSteps keeps 10"), BridgeRaster::VolumetricSteps(), 10);
            StepsVar.Var->SetWithCurrentPriority(32);
            TestEqual(TEXT("VolumetricSteps clamps 32 to 16"), BridgeRaster::VolumetricSteps(), 16);
        }

        FScopedCVarFloat LookVar(TEXT("mcue.Raster.AtmosphereLook"));
        TestNotNull(TEXT("mcue.Raster.AtmosphereLook exists"), LookVar.Var);
        if (LookVar.Var)
        {
            LookVar.Var->SetWithCurrentPriority(-0.5f);
            TestNearlyEqual(TEXT("AtmosphereLook clamps negative to 0"), BridgeRaster::AtmosphereLook(), 0.0f, 1.0e-5f);
            LookVar.Var->SetWithCurrentPriority(0.42f);
            TestNearlyEqual(TEXT("AtmosphereLook keeps 0.42"), BridgeRaster::AtmosphereLook(), 0.42f, 1.0e-5f);
            LookVar.Var->SetWithCurrentPriority(2.5f);
            TestNearlyEqual(TEXT("AtmosphereLook clamps >1 to 1"), BridgeRaster::AtmosphereLook(), 1.0f, 1.0e-5f);
        }

        FScopedCVarFloat ColorVar(TEXT("mcue.Raster.ColorStrength"));
        TestNotNull(TEXT("mcue.Raster.ColorStrength exists"), ColorVar.Var);
        if (ColorVar.Var)
        {
            ColorVar.Var->SetWithCurrentPriority(-1.0f);
            TestNearlyEqual(TEXT("ColorStrength auto follows default 1.0"), BridgeRaster::ColorStrength(), 1.0f, 1.0e-5f);
            ColorVar.Var->SetWithCurrentPriority(0.0f);
            TestNearlyEqual(TEXT("ColorStrength allows 0.0 disable"), BridgeRaster::ColorStrength(), 0.0f, 1.0e-5f);
            ColorVar.Var->SetWithCurrentPriority(1.85f);
            TestNearlyEqual(TEXT("ColorStrength keeps 1.85"), BridgeRaster::ColorStrength(), 1.85f, 1.0e-5f);
            ColorVar.Var->SetWithCurrentPriority(4.0f);
            TestNearlyEqual(TEXT("ColorStrength clamps >2.5 to 2.5"), BridgeRaster::ColorStrength(), 2.5f, 1.0e-5f);
        }

        FScopedCVarFloat BounceVar(TEXT("mcue.Raster.VoxelBounceStrength"));
        TestNotNull(TEXT("mcue.Raster.VoxelBounceStrength exists"), BounceVar.Var);
        if (BounceVar.Var)
        {
            BounceVar.Var->SetWithCurrentPriority(-0.25f);
            TestNearlyEqual(TEXT("VoxelBounceStrength clamps negative to 0"), BridgeRaster::VoxelBounceStrength(), 0.0f, 1.0e-5f);
            BounceVar.Var->SetWithCurrentPriority(1.4f);
            TestNearlyEqual(TEXT("VoxelBounceStrength keeps 1.4"), BridgeRaster::VoxelBounceStrength(), 1.4f, 1.0e-5f);
            BounceVar.Var->SetWithCurrentPriority(5.0f);
            TestNearlyEqual(TEXT("VoxelBounceStrength clamps >3 to 3"), BridgeRaster::VoxelBounceStrength(), 3.0f, 1.0e-5f);
        }
    }

    // 3. Validate Henyey-Greenstein phase normalization and forward scattering lobe.
    {
        const float Iso = FBridgeRasterVolumetrics::HenyeyGreensteinPhase(0.25f, 0.0f);
        TestNearlyEqual(TEXT("HG(g=0) equals 1/(4*pi)"), Iso, 1.0f / (4.0f * UE_PI), 1.0e-5f);

        const float Fwd = FBridgeRasterVolumetrics::HenyeyGreensteinPhase(0.95f, 0.72f);
        const float Back = FBridgeRasterVolumetrics::HenyeyGreensteinPhase(-0.95f, 0.72f);
        TestTrue(TEXT("HG forward lobe exceeds backward lobe"), Fwd > Back * 10.0f);

        // Numerical sphere integral of 2*pi * HG(cosTheta, g) d(cosTheta) should equal 1.0.
        constexpr int32 QuadSteps = 1024;
        double Integral = 0.0;
        for (int32 I = 0; I < QuadSteps; ++I)
        {
            const float Mu = -1.0f + (2.0f * (float(I) + 0.5f)) / float(QuadSteps);
            Integral += double(FBridgeRasterVolumetrics::HenyeyGreensteinPhase(Mu, 0.72f)) * (2.0 / double(QuadSteps));
        }
        Integral *= 2.0 * double(UE_PI);
        TestNearlyEqual(TEXT("HG(g=0.72) sphere integral equals 1"), float(Integral), 1.0f, 2.0e-3f);
    }

    // 4. Validate logarithmic step interval sum conservation across N=6, 10, 16 (including 320m far range).
    {
        constexpr float MinDistM = 0.75f;
        for (const float MaxDistM : { 160.0f, 320.0f })
        {
            const float ExpectedSpan = MaxDistM - MinDistM;
            for (int32 N : { 6, 10, 16 })
            {
                for (float Jitter : { 0.0f, 0.5f, 0.93f })
                {
                    double SumDelta = 0.0;
                    float PrevEnd = MinDistM;
                    for (int32 I = 0; I < N; ++I)
                    {
                        float S0 = 0.0f, S1 = 0.0f, SMid = 0.0f, Delta = 0.0f;
                        FBridgeRasterVolumetrics::ComputeLogStepInterval(I, N, MinDistM, MaxDistM, Jitter, S0, S1, SMid, Delta);
                        TestNearlyEqual(*FString::Printf(TEXT("Contiguous interval R=%.0f N=%d i=%d"), MaxDistM, N, I), S0, PrevEnd, 1.0e-3f);
                        TestTrue(*FString::Printf(TEXT("Positive delta R=%.0f N=%d i=%d"), MaxDistM, N, I), Delta > 0.0f);
                        TestTrue(*FString::Printf(TEXT("Sample inside interval R=%.0f N=%d i=%d"), MaxDistM, N, I), SMid >= S0 - 1.0e-4f && SMid <= S1 + 1.0e-4f);
                        if (FMath::IsNearlyEqual(Jitter, 0.5f))
                        {
                            TestNearlyEqual(*FString::Printf(TEXT("Geometric midpoint R=%.0f N=%d i=%d"), MaxDistM, N, I),
                                SMid, FMath::Sqrt(S0 * S1), 2.0e-3f);
                        }
                        SumDelta += double(Delta);
                        PrevEnd = S1;
                    }
                    TestNearlyEqual(*FString::Printf(TEXT("Total log step sum conserved R=%.0f N=%d xi=%.2f"), MaxDistM, N, Jitter),
                        float(SumDelta), ExpectedSpan, 2.0e-2f);
                }
            }
        }
    }

    return true;
}
#endif
