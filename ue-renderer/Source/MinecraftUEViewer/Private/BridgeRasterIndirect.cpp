#include "BridgeRasterIndirect.h"

#include "Engine/World.h"
#include "GlobalShader.h"
#include "PostProcess/PostProcessInputs.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RenderUtils.h"
#include "RHIStaticStates.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "ScreenPass.h"
#include "ShaderParameterStruct.h"
#include "SystemTextures.h"

namespace
{
    DECLARE_GPU_STAT_NAMED(McRasterSsilvb, TEXT("MinecraftRasterSSILVB"));
    DECLARE_GPU_STAT_NAMED(McRasterScreenShadows, TEXT("MinecraftRasterScreenShadows"));
    DECLARE_GPU_STAT_NAMED(McRasterDeferredComposite, TEXT("MinecraftRasterDeferredComposite"));
    DECLARE_GPU_STAT_NAMED(McRasterHistoryDownsample, TEXT("MinecraftRasterHistoryDownsample"));

    struct FRasterIndirectFrame
    {
        FVector CameraPositionMC = FVector::ZeroVector;
        FVector3f KeyLightDirectionUE = FVector3f(0.0f, 0.0f, 1.0f);
        float KeyLightStrength = 0.0f;
        float Daylight = 0.0f;
        float KeyVisibility = 1.0f;
        float CaveOutdoor = 1.0f;
        float ShadowDistanceBlocks = 64.0f;
        float BlockLightScale = 1.0f;
        float FloodfillGain = 1.0f;
        float VoxelBounceStrength = 1.0f;
        float SsilvbStrength = 1.0f;
        float SsilvbAoStrength = 1.0f;
        float ColorStrength = 1.0f;
        int32 Dimension = 0;
        int32 DebugView = 0;
        uint32 SceneRevision = 0;
        uint32 FrameCounter = 0;
        bool bActive = false;
        bool bFloodfillEnabled = true;
        bool bVoxelBounceEnabled = true;
        bool bSsilvbEnabled = true;
        bool bScreenShadowsEnabled = true;
        bool bAllowSunGlassFilter = true;
    };

    class FRasterSsilvbPS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FRasterSsilvbPS);
        SHADER_USE_PARAMETER_STRUCT(FRasterSsilvbPS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTextures)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, OpaqueDepth)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, PrevLitScene)
            SHADER_PARAMETER_SAMPLER(SamplerState, PrevLitSceneSampler)
            SHADER_PARAMETER(FIntPoint, DepthMin)
            SHADER_PARAMETER(FIntPoint, DepthSize)
            SHADER_PARAMETER(FIntPoint, HalfSize)
            SHADER_PARAMETER(FVector2f, PrevQuarterInvSize)
            SHADER_PARAMETER(uint32, FrameCounter)
            SHADER_PARAMETER(uint32, bHasHistory)
            SHADER_PARAMETER(float, PrevPreExposure)
            SHADER_PARAMETER(FVector3f, DeltaPreViewTranslation)
            SHADER_PARAMETER(FMatrix44f, PrevTranslatedWorldToClip)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(Parameters.Platform);
        }
    };

    class FRasterScreenShadowsPS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FRasterScreenShadowsPS);
        SHADER_USE_PARAMETER_STRUCT(FRasterScreenShadowsPS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTextures)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, OpaqueDepth)
            SHADER_PARAMETER(FIntPoint, DepthMin)
            SHADER_PARAMETER(FIntPoint, DepthSize)
            SHADER_PARAMETER(FIntPoint, HalfSize)
            SHADER_PARAMETER(uint32, FrameCounter)
            SHADER_PARAMETER(FVector3f, KeyLightDirectionUE)
            SHADER_PARAMETER(float, KeyLightStrength)
            SHADER_PARAMETER(float, ShadowDistanceBlocks)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(Parameters.Platform);
        }
    };

    class FRasterDeferredCompositePS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FRasterDeferredCompositePS);
        SHADER_USE_PARAMETER_STRUCT(FRasterDeferredCompositePS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTextures)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, SceneColor)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, OpaqueDepth)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, SsilvbTex)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, ScreenShadowTex)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, FloodfillTex)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, BounceTex)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<uint>, OcclusionTex)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, TransmissionTex)
            SHADER_PARAMETER(FIntPoint, SceneColorMin)
            SHADER_PARAMETER(FIntPoint, SceneColorSize)
            SHADER_PARAMETER(FIntPoint, DepthMin)
            SHADER_PARAMETER(FIntPoint, DepthSize)
            SHADER_PARAMETER(FIntPoint, HalfSize)
            SHADER_PARAMETER(FVector3f, CamRelToWindow)
            SHADER_PARAMETER(FIntVector, RingWrap)
            SHADER_PARAMETER(int32, VolumeSize)
            SHADER_PARAMETER(float, FloodfillGain)
            SHADER_PARAMETER(float, VoxelBounceStrength)
            SHADER_PARAMETER(float, BlockLightScale)
            SHADER_PARAMETER(float, FadeStartBlocks)
            SHADER_PARAMETER(float, FadeEndBlocks)
            SHADER_PARAMETER(float, Daylight)
            SHADER_PARAMETER(float, KeyVisibility)
            SHADER_PARAMETER(float, CaveOutdoor)
            SHADER_PARAMETER(FVector3f, KeyLightDirectionUE)
            SHADER_PARAMETER(float, KeyLightStrength)
            SHADER_PARAMETER(float, SsilvbStrength)
            SHADER_PARAMETER(float, SsilvbAoStrength)
            SHADER_PARAMETER(float, ColorStrength)
            SHADER_PARAMETER(uint32, Dimension)
            SHADER_PARAMETER(uint32, bAllowSunGlassFilter)
            SHADER_PARAMETER(uint32, bHasFloodfill)
            SHADER_PARAMETER(uint32, bHasBounce)
            SHADER_PARAMETER(uint32, bHasOcclusion)
            SHADER_PARAMETER(uint32, bHasTransmission)
            SHADER_PARAMETER(uint32, bHasSsilvb)
            SHADER_PARAMETER(uint32, bHasScreenShadows)
            SHADER_PARAMETER(int32, DebugView)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(Parameters.Platform);
        }
    };

    class FRasterHistoryDownsamplePS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FRasterHistoryDownsamplePS);
        SHADER_USE_PARAMETER_STRUCT(FRasterHistoryDownsamplePS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, HistorySrcColor)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, OpaqueDepth)
            SHADER_PARAMETER(FIntPoint, HistorySrcMin)
            SHADER_PARAMETER(FIntPoint, HistorySrcSize)
            SHADER_PARAMETER(FIntPoint, DepthMin)
            SHADER_PARAMETER(FIntPoint, DepthSize)
            SHADER_PARAMETER(FIntPoint, QuarterSize)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FRasterSsilvbPS, "/MinecraftUEViewer/Private/McRasterSsilvb.usf", "MainPS", SF_Pixel);
    IMPLEMENT_GLOBAL_SHADER(FRasterScreenShadowsPS, "/MinecraftUEViewer/Private/McRasterScreenShadows.usf", "MainPS", SF_Pixel);
    IMPLEMENT_GLOBAL_SHADER(FRasterDeferredCompositePS, "/MinecraftUEViewer/Private/McRasterDeferredComposite.usf", "MainPS", SF_Pixel);
    IMPLEMENT_GLOBAL_SHADER(FRasterHistoryDownsamplePS, "/MinecraftUEViewer/Private/McRasterDeferredComposite.usf", "HistoryDownsamplePS", SF_Pixel);

    FRDGTextureRef CreateClearedDummyFloatVolume(FRDGBuilder& Graph, const FVector4f& ClearColor, const TCHAR* Name)
    {
        const FRDGTextureDesc Desc = FRDGTextureDesc::Create3D(
            FIntVector(1, 1, 1),
            PF_FloatRGBA,
            FClearValueBinding::None,
            TexCreate_ShaderResource | TexCreate_UAV);
        FRDGTextureRef Dummy = Graph.CreateTexture(Desc, Name);
        AddClearUAVPass(Graph, Graph.CreateUAV(Dummy), ClearColor);
        return Dummy;
    }

    FRDGTextureRef CreateClearedDummyUintVolume(FRDGBuilder& Graph, const TCHAR* Name)
    {
        const FRDGTextureDesc Desc = FRDGTextureDesc::Create3D(
            FIntVector(1, 1, 1),
            PF_R8_UINT,
            FClearValueBinding::None,
            TexCreate_ShaderResource | TexCreate_UAV);
        FRDGTextureRef Dummy = Graph.CreateTexture(Desc, Name);
        AddClearUAVPass(Graph, Graph.CreateUAV(Dummy), FUintVector4(0u, 0u, 0u, 0u));
        return Dummy;
    }

    bool IsIndirectDebugView(int32 DebugView)
    {
        return DebugView == 1 || DebugView == 2 || DebugView == 3 ||
            DebugView == 4 || DebugView == 6 || DebugView == 8 || DebugView == 9;
    }
}

class FBridgeRasterIndirect::FView final : public FWorldSceneViewExtension
{
public:
    FView(const FAutoRegister& AutoReg, UWorld* World, TSharedRef<BridgeRaster::FSharedRenderState> InSharedState)
        : FWorldSceneViewExtension(AutoReg, World)
        , SharedState(MoveTemp(InSharedState))
    {
    }

    void SetFrame(const FRasterIndirectFrame& Frame)
    {
        const bool bWasActive = bGameActive;
        bGameActive = Frame.bActive;
        if (bGameActive || bWasActive)
        {
            ENQUEUE_RENDER_COMMAND(MinecraftRasterIndirectFrame)(
                [Self = StaticCastSharedRef<FView>(AsShared()), Frame](FRHICommandListImmediate&)
                {
                    if (!Frame.bActive)
                    {
                        Self->ResetRenderThread();
                    }
                    Self->RenderFrame = Frame;
                });
        }
    }

    void Reset()
    {
        bGameActive = false;
        ENQUEUE_RENDER_COMMAND(MinecraftRasterIndirectReset)(
            [Self = StaticCastSharedRef<FView>(AsShared())](FRHICommandListImmediate&)
            {
                Self->RenderFrame = FRasterIndirectFrame{};
                Self->ResetRenderThread();
            });
    }

    virtual bool IsActiveThisFrame_Internal(const FSceneViewExtensionContext& Context) const override
    {
        // Zero overhead bypass when pure rasterization is inactive (e.g., HWRT / Software Lumen).
        return bGameActive && FWorldSceneViewExtension::IsActiveThisFrame_Internal(Context);
    }

    // Priority 10: after Floodfill (12), before Volumetrics (5), CaveGlow (2), NetherPost (1), WaterP2 (0).
    virtual int32 GetPriority() const override { return 10; }
    virtual void SetupViewFamily(FSceneViewFamily&) override {}
    virtual void SetupView(FSceneViewFamily&, FSceneView&) override {}
    virtual void BeginRenderViewFamily(FSceneViewFamily&) override {}

    virtual void PostRenderBasePassDeferred_RenderThread(FRDGBuilder& Graph, FSceneView& View,
        const FRenderTargetBindingSlots& Targets, TRDGUniformBufferRef<FSceneTextureUniformParameters>) override
    {
        if (!RenderFrame.bActive || !BridgeRaster::IsEligibleRasterView(View))
        {
            return;
        }
        SharedState->BeginFrame(Graph);
        FRDGTextureRef Depth = Targets.DepthStencil.GetTexture();
        if (Depth && Depth->Desc.NumSamples == 1)
        {
            // Snapshot opaque depth before Single Layer Water modifies or replaces the scene depth target.
            FRDGTextureRef OpaqueDepth = Graph.CreateTexture(Depth->Desc, TEXT("Minecraft.Raster.OpaqueDepth"));
            AddCopyTexturePass(Graph, Depth, OpaqueDepth);
            SharedState->OpaqueDepthByView.Add(&View, OpaqueDepth);
        }
    }

    virtual void SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& View,
        FPostProcessingPassDelegateArray& Callbacks, bool) override
    {
        if (Pass == EPostProcessingPass::BeforeDOF && RenderFrame.bActive &&
            BridgeRaster::IsEligibleRasterView(View) && IsUsingGBuffers(View.GetShaderPlatform()))
        {
            Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FView::Composite));
        }
    }

private:
    void ResetRenderThread()
    {
        PrevLitSceneRT.SafeRelease();
        PrevTranslatedWorldToClip = FMatrix44f::Identity;
        PrevPreViewTranslation = FVector::ZeroVector;
        PrevPreExposure = 1.0f;
        PrevViewRectSize = FIntPoint::ZeroValue;
        PrevQuarterSize = FIntPoint::ZeroValue;
        PrevSceneRevision = 0;
        PrevDimension = -1;
        HistoryViewState = nullptr;
        bHasHistory = false;
    }

    FScreenPassTexture Composite(FRDGBuilder& Graph, const FSceneView& View,
        const FPostProcessMaterialInputs& Inputs)
    {
        if (!RenderFrame.bActive || !BridgeRaster::IsEligibleRasterView(View))
        {
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }

        const auto SceneTextures = Inputs.SceneTextures.SceneTextures;
        if (!SceneTextures ||
            !SceneTextures->GetParameters()->GBufferATexture ||
            !SceneTextures->GetParameters()->GBufferBTexture ||
            !SceneTextures->GetParameters()->GBufferCTexture)
        {
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }

        FRDGTextureRef OpaqueDepth = nullptr;
        if (SharedState->GraphPtr == &Graph)
        {
            if (FRDGTextureRef* FoundDepth = SharedState->OpaqueDepthByView.Find(&View))
            {
                OpaqueDepth = *FoundDepth;
            }
        }
        if (!OpaqueDepth)
        {
            FRDGTextureRef FallbackDepth = SceneTextures->GetParameters()->SceneDepthTexture;
            if (FallbackDepth && FallbackDepth->Desc.NumSamples == 1)
            {
                OpaqueDepth = FallbackDepth;
            }
        }
        if (!OpaqueDepth)
        {
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }

        const FScreenPassTexture Scene = FScreenPassTexture::CopyFromSlice(
            Graph, Inputs.GetInput(EPostProcessMaterialInput::SceneColor));
        if (!Scene.IsValid())
        {
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }

        const FRasterIndirectFrame& Frame = RenderFrame;
        const int32 DebugMode = Frame.DebugView;
        const bool bIsNormalPass = (DebugMode == 0);
        const bool bIsOurDebug = IsIndirectDebugView(DebugMode);
        const bool bDebugFloodfill = (DebugMode == 1 || DebugMode == 2 || DebugMode == 8);
        const bool bDebugSsilvb = (DebugMode == 3 || DebugMode == 4);
        const bool bDebugScreenShadows = (DebugMode == 6);

        const bool bIsPrimaryView = (!View.Family || View.Family->Views.IsEmpty() || View.Family->Views[0] == &View);

        const bool bSharedValid = (SharedState->GraphPtr == &Graph) && SharedState->bFloodfillValid;
        const int32 VolumeSize = SharedState->VolumeSize;
        const bool bValidVolumeSize = (VolumeSize >= 2 && FMath::IsPowerOfTwo(VolumeSize));
        const bool bHasFloodfillTex = bSharedValid && bValidVolumeSize && (SharedState->FloodfillRDG != nullptr);
        const bool bHasBounceTex = bSharedValid && bValidVolumeSize && SharedState->bBounceValid && (SharedState->BounceRDG != nullptr);
        const bool bHasOcclusionTex = bSharedValid && bValidVolumeSize &&
            (SharedState->OcclusionRDG != nullptr) &&
            (SharedState->OcclusionRDG->Desc.Format == PF_R8_UINT ||
             SharedState->OcclusionRDG->Desc.Format == PF_R16_UINT ||
             SharedState->OcclusionRDG->Desc.Format == PF_R32_UINT);
        const bool bHasTransmissionTex = bSharedValid && bValidVolumeSize && (SharedState->TransmissionRDG != nullptr);

        const bool bWantFloodfill = Frame.bFloodfillEnabled && bHasFloodfillTex && (bIsNormalPass || bDebugFloodfill);
        const bool bWantBounce = Frame.bFloodfillEnabled && Frame.bVoxelBounceEnabled &&
            (Frame.VoxelBounceStrength > 0.001f) && bHasBounceTex && (bIsNormalPass || DebugMode == 9);
        const bool bWantSunGlass = Frame.bFloodfillEnabled && Frame.bAllowSunGlassFilter &&
            (Frame.Dimension == 0) && (Frame.KeyLightStrength > 0.01f) && (Frame.ColorStrength > 0.001f) &&
            bHasOcclusionTex && bHasTransmissionTex && bIsNormalPass;
        const bool bWantOcclusionDebug = Frame.bFloodfillEnabled && (bHasOcclusionTex || bHasTransmissionTex) && (DebugMode == 2);
        const bool bWantSsilvb = Frame.bSsilvbEnabled && (bIsNormalPass || bDebugSsilvb);
        const bool bWantScreenShadows = Frame.bScreenShadowsEnabled && (Frame.KeyLightStrength > 0.01f) &&
            (bIsNormalPass || bDebugScreenShadows);
        const bool bWantHistory = Frame.bSsilvbEnabled && bIsPrimaryView && (bIsNormalPass || DebugMode == 4);

        if (!bWantFloodfill && !bWantBounce && !bWantSunGlass && !bWantOcclusionDebug && !bWantSsilvb && !bWantScreenShadows && !bIsOurDebug && !bWantHistory)
        {
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }

        const FIntPoint SceneSize = FIntPoint(
            FMath::Max(1, Scene.ViewRect.Width()),
            FMath::Max(1, Scene.ViewRect.Height()));
        const FIntPoint DepthExtent = OpaqueDepth->Desc.Extent;
        const FIntPoint DepthMin = FIntPoint(
            FMath::Clamp(Scene.ViewRect.Min.X, 0, FMath::Max(0, DepthExtent.X - 1)),
            FMath::Clamp(Scene.ViewRect.Min.Y, 0, FMath::Max(0, DepthExtent.Y - 1)));
        const FIntPoint DepthMaxExclusive = FIntPoint(
            FMath::Clamp(Scene.ViewRect.Min.X + SceneSize.X, DepthMin.X + 1, FMath::Max(1, DepthExtent.X)),
            FMath::Clamp(Scene.ViewRect.Min.Y + SceneSize.Y, DepthMin.Y + 1, FMath::Max(1, DepthExtent.Y)));
        const FIntPoint DepthSize = DepthMaxExclusive - DepthMin;

        const FIntPoint HalfSize = FIntPoint(
            FMath::Max(1, FIntPoint::DivideAndRoundUp(DepthSize, 2).X),
            FMath::Max(1, FIntPoint::DivideAndRoundUp(DepthSize, 2).Y));
        const FIntPoint QuarterSize = FIntPoint(
            FMath::Max(1, FIntPoint::DivideAndRoundUp(SceneSize, 4).X),
            FMath::Max(1, FIntPoint::DivideAndRoundUp(SceneSize, 4).Y));

        const FVector CurPreViewTranslation = View.ViewMatrices.GetPreViewTranslation();
        const FMatrix44f CurTranslatedWorldToClip = FMatrix44f(View.ViewMatrices.GetTranslatedWorldToClip());
        const float CurPreExposure = FMath::Max(View.State ? View.State->GetPreExposure() : 1.0f, 1.0e-4f);

        // Track history strictly for the primary game view and invalidate on cuts, resizes, or scene switches.
        bool bCanReadHistory = false;
        FVector3f DeltaPreViewTranslation = FVector3f::ZeroVector;
        if (bIsPrimaryView)
        {
            const bool bSameViewState = (View.State == HistoryViewState) ||
                (View.State == nullptr && HistoryViewState == nullptr);
            if (!bSameViewState)
            {
                ResetRenderThread();
                HistoryViewState = View.State;
            }
            const FVector DeltaD = PrevPreViewTranslation - CurPreViewTranslation;
            const bool bLargeJump = DeltaD.SizeSquared() > (5000.0 * 5000.0);
            bCanReadHistory = bHasHistory && PrevLitSceneRT.IsValid() && bSameViewState &&
                !View.bCameraCut && !bLargeJump &&
                (PrevViewRectSize == SceneSize) &&
                (PrevQuarterSize.X > 0 && PrevQuarterSize.Y > 0) &&
                (PrevSceneRevision == Frame.SceneRevision) &&
                (PrevDimension == Frame.Dimension);
            if (bCanReadHistory)
            {
                DeltaPreViewTranslation = FVector3f(DeltaD);
            }
        }

        const FGlobalShaderMap* Shaders = GetGlobalShaderMap(View.GetShaderPlatform());
        const FScreenPassTextureViewport SceneViewport(Scene);

        // Sub-pass 1: Half-resolution SSILVB (Visibility Bitmask AO + 1-bounce SSGI).
        FRDGTextureRef SsilvbTex = nullptr;
        if (bWantSsilvb)
        {
            RDG_EVENT_SCOPE_STAT(Graph, McRasterSsilvb, "MinecraftRasterSSILVB");
            SsilvbTex = Graph.CreateTexture(
                FRDGTextureDesc::Create2D(HalfSize, PF_FloatRGBA, FClearValueBinding::None,
                    TexCreate_ShaderResource | TexCreate_RenderTargetable),
                TEXT("Minecraft.Raster.SSILVB"));
            FRDGTextureRef PrevHistoryRDG = bCanReadHistory
                ? Graph.RegisterExternalTexture(PrevLitSceneRT)
                : GSystemTextures.GetBlackDummy(Graph);

            auto* Parameters = Graph.AllocParameters<FRasterSsilvbPS::FParameters>();
            Parameters->View = View.ViewUniformBuffer;
            Parameters->SceneTextures = SceneTextures;
            Parameters->OpaqueDepth = OpaqueDepth;
            Parameters->PrevLitScene = PrevHistoryRDG;
            Parameters->PrevLitSceneSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
            Parameters->DepthMin = DepthMin;
            Parameters->DepthSize = DepthSize;
            Parameters->HalfSize = HalfSize;
            Parameters->PrevQuarterInvSize = bCanReadHistory
                ? FVector2f(1.0f / float(PrevQuarterSize.X), 1.0f / float(PrevQuarterSize.Y))
                : FVector2f(1.0f, 1.0f);
            Parameters->FrameCounter = Frame.FrameCounter;
            Parameters->bHasHistory = bCanReadHistory ? 1u : 0u;
            Parameters->PrevPreExposure = bCanReadHistory ? PrevPreExposure : 1.0f;
            Parameters->DeltaPreViewTranslation = DeltaPreViewTranslation;
            Parameters->PrevTranslatedWorldToClip = bCanReadHistory ? PrevTranslatedWorldToClip : FMatrix44f::Identity;
            Parameters->RenderTargets[0] = FRenderTargetBinding(SsilvbTex, ERenderTargetLoadAction::ENoAction);

            const FScreenPassTextureViewport HalfViewport{FScreenPassTexture(SsilvbTex)};
            AddDrawScreenPass(Graph, RDG_EVENT_NAME("Raster.SSILVB"), View, HalfViewport, SceneViewport,
                TShaderMapRef<FRasterSsilvbPS>(Shaders), Parameters);
        }

        // Sub-pass 2: Half-resolution distant & shadow-edge Screen-Space Shadows.
        FRDGTextureRef ScreenShadowTex = nullptr;
        if (bWantScreenShadows)
        {
            RDG_EVENT_SCOPE_STAT(Graph, McRasterScreenShadows, "MinecraftRasterScreenShadows");
            ScreenShadowTex = Graph.CreateTexture(
                FRDGTextureDesc::Create2D(HalfSize, PF_R16F, FClearValueBinding::None,
                    TexCreate_ShaderResource | TexCreate_RenderTargetable),
                TEXT("Minecraft.Raster.ScreenShadows"));

            auto* Parameters = Graph.AllocParameters<FRasterScreenShadowsPS::FParameters>();
            Parameters->View = View.ViewUniformBuffer;
            Parameters->SceneTextures = SceneTextures;
            Parameters->OpaqueDepth = OpaqueDepth;
            Parameters->DepthMin = DepthMin;
            Parameters->DepthSize = DepthSize;
            Parameters->HalfSize = HalfSize;
            Parameters->FrameCounter = Frame.FrameCounter;
            Parameters->KeyLightDirectionUE = Frame.KeyLightDirectionUE;
            Parameters->KeyLightStrength = Frame.KeyLightStrength;
            Parameters->ShadowDistanceBlocks = Frame.ShadowDistanceBlocks;
            Parameters->RenderTargets[0] = FRenderTargetBinding(ScreenShadowTex, ERenderTargetLoadAction::ENoAction);

            const FScreenPassTextureViewport HalfViewport{FScreenPassTexture(ScreenShadowTex)};
            AddDrawScreenPass(Graph, RDG_EVENT_NAME("Raster.ScreenShadows"), View, HalfViewport, SceneViewport,
                TShaderMapRef<FRasterScreenShadowsPS>(Shaders), Parameters);
        }

        // Sub-pass 3: Full-resolution deferred composite & debug views.
        FScreenPassRenderTarget Output = Inputs.OverrideOutput;
        if (!Output.IsValid())
        {
            Output = FScreenPassRenderTarget::CreateFromInput(
                Graph, Scene, ERenderTargetLoadAction::ENoAction, TEXT("Minecraft.Raster.DeferredComposite"));
        }

        const bool bNeedAnyVolume = bWantFloodfill || bWantBounce || bWantSunGlass || bWantOcclusionDebug;
        FRDGTextureRef FloodfillBinding = (bWantFloodfill && bHasFloodfillTex)
            ? SharedState->FloodfillRDG
            : CreateClearedDummyFloatVolume(Graph, FVector4f(0.0f, 0.0f, 0.0f, 0.0f), TEXT("Minecraft.Raster.DummyFloodfill"));
        FRDGTextureRef BounceBinding = (bWantBounce && bHasBounceTex)
            ? SharedState->BounceRDG
            : CreateClearedDummyFloatVolume(Graph, FVector4f(0.0f, 0.0f, 0.0f, 0.0f), TEXT("Minecraft.Raster.DummyBounce"));
        FRDGTextureRef OcclusionBinding = (bNeedAnyVolume && bHasOcclusionTex)
            ? SharedState->OcclusionRDG
            : CreateClearedDummyUintVolume(Graph, TEXT("Minecraft.Raster.DummyOcclusion"));
        FRDGTextureRef TransmissionBinding = (bNeedAnyVolume && bHasTransmissionTex)
            ? SharedState->TransmissionRDG
            : CreateClearedDummyFloatVolume(Graph, FVector4f(1.0f, 1.0f, 1.0f, 0.0f), TEXT("Minecraft.Raster.DummyTransmission"));

        // Derive camera block coordinates directly from the active render view origin (inverse of ToUnreal*100)
        // so view bobbing and camera motion stay pixel-exact with OpaqueDepth and CSM shadows (zero 1-frame slide).
        const FVector ViewOriginUE = View.ViewMatrices.GetViewOrigin();
        const FVector ViewOriginMC = ViewOriginUE.ContainsNaN()
            ? Frame.CameraPositionMC
            : FVector(-ViewOriginUE.Y * 0.01, ViewOriginUE.Z * 0.01, ViewOriginUE.X * 0.01);
        const FVector CamRelToWindowD = bSharedValid
            ? (ViewOriginMC - FVector(SharedState->WindowMinBlocks))
            : FVector::ZeroVector;
        const float EffectiveFadeStart = bSharedValid
            ? SharedState->FadeStartBlocks
            : ((VolumeSize <= 64) ? 22.0f : 48.0f);
        const float EffectiveFadeEnd = FMath::Max(
            bSharedValid ? SharedState->FadeEndBlocks : ((VolumeSize <= 64) ? 30.0f : 60.0f),
            EffectiveFadeStart + 1.0f);
        const float EffectiveFloodfillGain = bSharedValid
            ? FMath::Max(0.0f, SharedState->FloodfillGain)
            : FMath::Max(0.0f, Frame.FloodfillGain);

        {
            RDG_EVENT_SCOPE_STAT(Graph, McRasterDeferredComposite, "MinecraftRasterDeferredComposite");
            auto* Parameters = Graph.AllocParameters<FRasterDeferredCompositePS::FParameters>();
            Parameters->View = View.ViewUniformBuffer;
            Parameters->SceneTextures = SceneTextures;
            Parameters->SceneColor = Scene.Texture;
            Parameters->OpaqueDepth = OpaqueDepth;
            Parameters->SsilvbTex = SsilvbTex ? SsilvbTex : GSystemTextures.GetBlackDummy(Graph);
            Parameters->ScreenShadowTex = ScreenShadowTex ? ScreenShadowTex : GSystemTextures.GetBlackDummy(Graph);
            Parameters->FloodfillTex = FloodfillBinding;
            Parameters->BounceTex = BounceBinding;
            Parameters->OcclusionTex = OcclusionBinding;
            Parameters->TransmissionTex = TransmissionBinding;
            Parameters->SceneColorMin = Scene.ViewRect.Min;
            Parameters->SceneColorSize = SceneSize;
            Parameters->DepthMin = DepthMin;
            Parameters->DepthSize = DepthSize;
            Parameters->HalfSize = HalfSize;
            Parameters->CamRelToWindow = FVector3f(CamRelToWindowD);
            Parameters->RingWrap = bSharedValid ? SharedState->RingWrap : FIntVector::ZeroValue;
            Parameters->VolumeSize = bValidVolumeSize ? VolumeSize : 1;
            Parameters->FloodfillGain = EffectiveFloodfillGain;
            Parameters->VoxelBounceStrength = Frame.VoxelBounceStrength;
            Parameters->BlockLightScale = Frame.BlockLightScale;
            Parameters->FadeStartBlocks = EffectiveFadeStart;
            Parameters->FadeEndBlocks = EffectiveFadeEnd;
            Parameters->Daylight = Frame.Daylight;
            Parameters->KeyVisibility = Frame.KeyVisibility;
            Parameters->CaveOutdoor = Frame.CaveOutdoor;
            Parameters->KeyLightDirectionUE = Frame.KeyLightDirectionUE;
            Parameters->KeyLightStrength = Frame.KeyLightStrength;
            Parameters->SsilvbStrength = Frame.SsilvbStrength;
            Parameters->SsilvbAoStrength = Frame.SsilvbAoStrength;
            Parameters->ColorStrength = Frame.ColorStrength;
            Parameters->Dimension = uint32(FMath::Clamp(Frame.Dimension, 0, 3));
            Parameters->bAllowSunGlassFilter = bWantSunGlass ? 1u : 0u;
            Parameters->bHasFloodfill = bWantFloodfill ? 1u : 0u;
            Parameters->bHasBounce = bWantBounce ? 1u : 0u;
            Parameters->bHasOcclusion = (bNeedAnyVolume && bHasOcclusionTex) ? 1u : 0u;
            Parameters->bHasTransmission = (bNeedAnyVolume && bHasTransmissionTex) ? 1u : 0u;
            Parameters->bHasSsilvb = (SsilvbTex != nullptr) ? 1u : 0u;
            Parameters->bHasScreenShadows = (ScreenShadowTex != nullptr) ? 1u : 0u;
            Parameters->DebugView = DebugMode;
            Parameters->RenderTargets[0] = Output.GetRenderTargetBinding();

            AddDrawScreenPass(Graph, RDG_EVENT_NAME("Raster.DeferredComposite"), View,
                FScreenPassTextureViewport(Output), SceneViewport,
                TShaderMapRef<FRasterDeferredCompositePS>(Shaders), Parameters);
        }

        // Sub-pass 4: 1/4-resolution history extraction (never capture false-color debug views).
        if (bWantHistory)
        {
            // During SSGI debug view (4), capture pre-composite Scene.Texture so SSGI stays live without feedback corruption.
            const bool bUseCompositeOutput = bIsNormalPass &&
                EnumHasAnyFlags(Output.Texture->Desc.Flags, TexCreate_ShaderResource);
            FRDGTextureRef HistorySrc = bUseCompositeOutput ? Output.Texture : Scene.Texture;
            const FIntRect HistoryRect = bUseCompositeOutput ? Output.ViewRect : Scene.ViewRect;
            const FIntPoint HistorySrcSize = FIntPoint(
                FMath::Max(1, HistoryRect.Width()),
                FMath::Max(1, HistoryRect.Height()));

            RDG_EVENT_SCOPE_STAT(Graph, McRasterHistoryDownsample, "MinecraftRasterHistoryDownsample");
            FRDGTextureRef QuarterHistory = Graph.CreateTexture(
                FRDGTextureDesc::Create2D(QuarterSize, PF_FloatRGBA, FClearValueBinding::None,
                    TexCreate_ShaderResource | TexCreate_RenderTargetable),
                TEXT("Minecraft.Raster.QuarterHistory"));

            auto* Parameters = Graph.AllocParameters<FRasterHistoryDownsamplePS::FParameters>();
            Parameters->View = View.ViewUniformBuffer;
            Parameters->HistorySrcColor = HistorySrc;
            Parameters->OpaqueDepth = OpaqueDepth;
            Parameters->HistorySrcMin = HistoryRect.Min;
            Parameters->HistorySrcSize = HistorySrcSize;
            Parameters->DepthMin = DepthMin;
            Parameters->DepthSize = DepthSize;
            Parameters->QuarterSize = QuarterSize;
            Parameters->RenderTargets[0] = FRenderTargetBinding(QuarterHistory, ERenderTargetLoadAction::ENoAction);

            const FScreenPassTextureViewport QuarterViewport{FScreenPassTexture(QuarterHistory)};
            AddDrawScreenPass(Graph, RDG_EVENT_NAME("Raster.HistoryDownsample"), View, QuarterViewport,
                FScreenPassTextureViewport(HistorySrc, HistoryRect),
                TShaderMapRef<FRasterHistoryDownsamplePS>(Shaders), Parameters);

            Graph.QueueTextureExtraction(QuarterHistory, &PrevLitSceneRT);
            PrevTranslatedWorldToClip = CurTranslatedWorldToClip;
            PrevPreViewTranslation = CurPreViewTranslation;
            PrevPreExposure = CurPreExposure;
            PrevViewRectSize = SceneSize;
            PrevQuarterSize = QuarterSize;
            PrevSceneRevision = Frame.SceneRevision;
            PrevDimension = Frame.Dimension;
            HistoryViewState = View.State;
            bHasHistory = true;
        }
        else if (bIsPrimaryView && (!bIsNormalPass || !Frame.bSsilvbEnabled))
        {
            // Invalidate history across debug view or SSILVB toggle to avoid stale 1-frame flashes.
            ResetRenderThread();
        }

        return MoveTemp(Output);
    }

    TSharedRef<BridgeRaster::FSharedRenderState> SharedState;
    FRasterIndirectFrame RenderFrame;
    bool bGameActive = false;

    // RenderThread-only primary view history for SSILVB temporal reprojection.
    TRefCountPtr<IPooledRenderTarget> PrevLitSceneRT;
    FMatrix44f PrevTranslatedWorldToClip = FMatrix44f::Identity;
    FVector PrevPreViewTranslation = FVector::ZeroVector;
    float PrevPreExposure = 1.0f;
    FIntPoint PrevViewRectSize = FIntPoint::ZeroValue;
    FIntPoint PrevQuarterSize = FIntPoint::ZeroValue;
    uint32 PrevSceneRevision = 0;
    int32 PrevDimension = -1;
    const FSceneViewStateInterface* HistoryViewState = nullptr;
    bool bHasHistory = false;
};

FBridgeRasterIndirect::FBridgeRasterIndirect(UWorld* World, TSharedRef<BridgeRaster::FSharedRenderState> InSharedState)
{
    if (World)
    {
        ViewExtension = FSceneViewExtensions::NewExtension<FView>(World, MoveTemp(InSharedState));
    }
}

FBridgeRasterIndirect::~FBridgeRasterIndirect()
{
    Reset();
}

void FBridgeRasterIndirect::UpdateFrame(const BridgeRaster::FFrameContext& Frame)
{
    if (!ViewExtension)
    {
        return;
    }

    FRasterIndirectFrame Next;
    Next.bActive = Frame.bRasterModeActive;
    Next.CameraPositionMC = Frame.CameraPositionMC;
    Next.KeyLightDirectionUE = Frame.KeyLightDirectionUE.GetSafeNormal(1.0e-4f, FVector3f(0.0f, 0.0f, 1.0f));
    Next.KeyLightStrength = FMath::Max(0.0f, Frame.KeyLightStrength);
    Next.Daylight = FMath::Clamp(Frame.Daylight, 0.0f, 1.0f);
    Next.KeyVisibility = Frame.KeyVisibility;
    Next.CaveOutdoor = FMath::Clamp(Frame.CaveOutdoor, 0.0f, 1.0f);
    Next.ShadowDistanceBlocks = FMath::Max(0.0f, Frame.ShadowDistanceBlocks);
    Next.BlockLightScale = FMath::Max(0.0f, Frame.BlockLightScale);
    Next.FloodfillGain = FMath::Max(0.0f, Frame.FloodfillGain);
    Next.VoxelBounceStrength = FMath::Clamp(Frame.VoxelBounceStrength, 0.0f, 3.0f);
    Next.SsilvbStrength = FMath::Max(0.0f, Frame.SsilvbStrength);
    Next.SsilvbAoStrength = FMath::Clamp(Frame.SsilvbAoStrength, 0.0f, 2.0f);
    Next.ColorStrength = FMath::Clamp(Frame.ColorStrength, 0.0f, 2.5f);
    Next.Dimension = Frame.Dimension;
    Next.DebugView = Frame.DebugView;
    Next.SceneRevision = Frame.SceneRevision;
    Next.FrameCounter = Frame.FrameCounter;
    Next.bFloodfillEnabled = Frame.bFloodfillEnabled;
    Next.bVoxelBounceEnabled = Frame.bVoxelBounceEnabled;
    Next.bSsilvbEnabled = Frame.bSsilvbEnabled;
    Next.bScreenShadowsEnabled = Frame.bScreenShadowsEnabled;
    Next.bAllowSunGlassFilter = Frame.bAllowSunGlassFilter;

    ViewExtension->SetFrame(Next);
}

void FBridgeRasterIndirect::Reset()
{
    if (ViewExtension)
    {
        ViewExtension->Reset();
    }
}
