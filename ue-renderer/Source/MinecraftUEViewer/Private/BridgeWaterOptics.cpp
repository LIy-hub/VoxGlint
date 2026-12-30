#include "BridgeWaterOptics.h"

#include "BridgeDisplayColor.h"
#include "BridgeDisplayEffect.h"
#include "BridgeHdr.h"
#include "BridgeQuality.h"
#include "BridgeWire.h"
#include "BridgeWaterSun.h"
#include "SystemTextures.h"
#include "McTerrainRegionComponent.h"
#include "Engine/Texture2D.h"
#include "GlobalShader.h"
#include "RHIGPUReadback.h"
#include "RHITextureReference.h"
#include "TextureResource.h"
#include "HAL/IConsoleManager.h"
#include "PostProcess/PostProcessInputs.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "RenderGraphUtils.h"
#include "RenderUtils.h"
#include "SceneViewExtension.h"
#include "ScreenPass.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Math/Float16Color.h"
#include "Misc/AutomationTest.h"
#include "RenderingThread.h"
#endif

namespace
{
    TAutoConsoleVariable<int32> CVarWaterP2(TEXT("mc.Water.P2"), 1, TEXT("Per-pixel water column optics and half-submerged waterline."));
    TAutoConsoleVariable<int32> CVarWaterP2Interface(TEXT("mc.Water.P2.Interface"), 1, TEXT("Use the P2 waterline state for the water underside."));
    TAutoConsoleVariable<int32> CVarWaterP2Debug(TEXT("mc.Water.P2.Debug"), 0,
        TEXT("1: near-plane medium/source, 2: entry/exit/path, 3: opaque depth/water/translucency, 4: transmittance, 5: flat-interface Fresnel, 6: volume inscatter."));
    TAutoConsoleVariable<int32> CVarWaterP2Distortion(TEXT("mc.Water.P2.Distortion"), 1, TEXT("Enable subtle waterline refraction."));
    TAutoConsoleVariable<int32> CVarWaterP2Film(TEXT("mc.Water.P2.Film"), 1, TEXT("Enable lens film on sustained exit from water."));

    TAutoConsoleVariable<int32> CVarWaterP2Volume(TEXT("mc.Water.P2.Volume"), 1, TEXT("Water-side volumetric sunlight."));
    TAutoConsoleVariable<int32> CVarWaterP2Caustics(TEXT("mc.Water.P2.Caustics"), 1, TEXT("Scene-space solar caustics for Balanced and above."));

    constexpr int32 MaxTriangles = 48;
    constexpr double ActivationCm = 35.0;
    constexpr float NoBoundary = 1000.0f;
    constexpr float FilmDuration = 1.8f;
    constexpr uint32 KnownColumn = 1u << 26;
    constexpr uint32 WetColumn = 1u << 27;

    enum class ENearSource : uint8 { Unknown, LoadedDry, Interface, Minecraft, MatchedGrid };

    struct FNearTriangle
    {
        FVector4f A;
        FVector4f B;
        FVector4f C;
    };

    struct FOpticsFrame
    {
        TArray<FNearTriangle, TInlineAllocator<MaxTriangles>> Triangles;
        FBridgeWaterSunFrame Sun;
        TArray<FBridgeWaterLocalLight, TInlineAllocator<4>> LocalLights;
        FVector Origin = FVector::ZeroVector;
        uint32 FluidOptics = 0;
        FVector3f Tint = FVector3f(0.0497f, 0.183f, 0.955f);
        FVector2f OpticalScale = FVector2f(1.0f, 1.0f);
        FVector3f Ambient = FVector3f::ZeroVector;
        float EyeSignedCm = NoBoundary;
        float GridTopCm = 0.0f;
        float Clock = 0.0f;
        float Film = 0.0f;
        float MaxPathM = 80.0f;
        int32 Debug = 0;
        ENearSource Source = ENearSource::Unknown;
        bool bActive = false;
        bool bQueryNearPlane = false;
        bool bDistortion = false;
    };

    // A curved patch can exhaust the shader's triangle budget before the
    // traversal even reaches the eye's cell. Keep the actual closest faces,
    // preserving the original packed order while all candidates fit.
    struct FNearTriangleBudget
    {
        struct FEntry { float DistanceSq; int32 Slot; };
        TArray<FEntry, TInlineAllocator<MaxTriangles>> Entries;

        FNearTriangle* Acquire(FOpticsFrame& Frame, float DistanceSq)
        {
            if (DistanceSq > FMath::Square(100.0f)) return nullptr;
            const auto Farthest = [](const FEntry& A, const FEntry& B)
            {
                return A.DistanceSq > B.DistanceSq;
            };
            if (Entries.Num() < MaxTriangles)
            {
                Entries.Add({DistanceSq, Frame.Triangles.Num()});
                if (Entries.Num() == MaxTriangles) Entries.Heapify(Farthest);
                return &Frame.Triangles.AddDefaulted_GetRef();
            }
            if (DistanceSq >= Entries.HeapTop().DistanceSq) return nullptr;
            const int32 Slot = Entries.HeapTop().Slot;
            Entries.HeapPopDiscard(Farthest, EAllowShrinking::No);
            Entries.HeapPush({DistanceSq, Slot}, Farthest);
            return &Frame.Triangles[Slot];
        }
    };

    // Boundary tint keys describe whole one-block edges. Subdivided edges
    // cannot provide those keys; use the immutable pre-subdivision stream.
    void AppendWaterSourceEdges(TArray<FBridgeWaterTintEdge>& Edges, const FIntVector& Section,
        const FVector3f& Offset, const McTerrain::FLayerData& Source)
    {
        for (const auto& Face : Source.WetFaces)
        {
            if ((Face.Data.Words[0] & 3) != 0) continue;
            const int32 First = Face.Quad * 4;
            const FVector3f* V = Source.Positions.GetData() + First;
            if (FVector3f::CrossProduct(V[2] - V[0], V[1] - V[0]).Z <= 0.0f) continue;
            FVector3f Local[4];
            FBox3f Bounds(ForceInit);
            for (int32 I = 0; I < 4; ++I)
            {
                Local[I] = V[I] - Offset;
                Bounds += Local[I];
            }
            FBridgeWaterBoundaryTint::Append(Edges, Section, Bounds, Local, Source.Colors.GetData() + First);
        }
    }

    struct FGameplayViewEffects
    {
        FVector4f Strengths = FVector4f::Zero();
        float FogRangeBlocks = 128.0f;
        bool bPowderSnow = false;
        bool bUnderwater = false;
        bool bCustomFluidFog = false;
        FVector3f CustomFluidColor = FVector3f::ZeroVector;

        float VignetteDarkness = 0.0f;
        float WorldBorderWarning = 0.0f;
        float PortalIntensity = 0.0f;
        float NauseaIntensity = 0.0f;
        float ScreenEffectScale = 1.0f;
        float SpinningPhaseRad = 0.0f;
        float MenuBlurRadius = 0.0f;
        float HurtFlash = 0.0f;
        float FireOpacity = 0.0f;
        FVector4f FireUV = FVector4f::Zero();
        FVector4f SuffocateUV = FVector4f::Zero();
        uint32 PostFilterId = 0;
        float EffectClock = 0.0f;
        FTextureRHIRef BlockAtlasRHI;

        bool HasPostTonemapEffects() const
        {
            return bPowderSnow || bCustomFluidFog ||
                Strengths.Y > 0.0f || Strengths.Z > 0.0f || Strengths.W > 0.0f ||
                VignetteDarkness > 1e-4f || WorldBorderWarning > 1e-4f ||
                PortalIntensity > 1e-4f || NauseaIntensity > 1e-4f ||
                MenuBlurRadius > 0.01f || HurtFlash > 1e-4f ||
                FireOpacity > 1e-4f || (SuffocateUV.Z > SuffocateUV.X && SuffocateUV.W > SuffocateUV.Y) ||
                (PostFilterId >= 1u && PostFilterId <= 3u);
        }

        bool IsActive() const
        {
            return Strengths.X > 0.0f || HasPostTonemapEffects();
        }
    };

    class FGameplayDecodePQPS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FGameplayDecodePQPS);
        SHADER_USE_PARAMETER_STRUCT(FGameplayDecodePQPS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneColor)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FGameplayDecodePQPS, "/MinecraftUEViewer/Private/McGameplayVision.usf", "DecodePQPS", SF_Pixel);

    class FGameplayVisionPS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FGameplayVisionPS);
        SHADER_USE_PARAMETER_STRUCT(FGameplayVisionPS, FGlobalShader);
        class FEncoding : SHADER_PERMUTATION_INT("MC_DISPLAY_ENCODING", 3);
        using FPermutationDomain = TShaderPermutationDomain<FEncoding>;

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneColor)
            SHADER_PARAMETER_SAMPLER(SamplerState, SceneColorSampler)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneDepth)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, BlockAtlas)
            SHADER_PARAMETER_SAMPLER(SamplerState, BlockAtlasSampler)
            SHADER_PARAMETER(FIntPoint, SceneColorMin)
            SHADER_PARAMETER(FIntPoint, SceneColorSize)
            SHADER_PARAMETER(FVector4f, Effects)
            SHADER_PARAMETER(FVector4f, DistortionParams)
            SHADER_PARAMETER(FVector4f, ScreenOverlayParams)
            SHADER_PARAMETER(FVector4f, FireParams)
            SHADER_PARAMETER(FVector4f, FireUV)
            SHADER_PARAMETER(FVector4f, SuffocateUV)
            SHADER_PARAMETER(FVector4f, FluidAndFogParams)
            SHADER_PARAMETER(uint32, FlagsMask)
            SHADER_PARAMETER(uint32, PostFilterId)
            SHADER_PARAMETER(float, DisplayPaperWhiteNits)
            SHADER_PARAMETER(FVector3f, CalibrationNits)
            SHADER_PARAMETER(FVector3f, NightWeights)
            SHADER_PARAMETER(FVector4f, RainbowParams)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, RainbowSpectrum)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SkyBeforeTonemap)
            SHADER_PARAMETER(FVector4f, SkyBeforeTonemapUV)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FGameplayVisionPS, "/MinecraftUEViewer/Private/McGameplayVision.usf", "MainPS", SF_Pixel);

    class FNightVisionPS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FNightVisionPS);
        SHADER_USE_PARAMETER_STRUCT(FNightVisionPS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTextures)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneColor)
            SHADER_PARAMETER(FIntPoint, SceneColorMin)
            SHADER_PARAMETER(FIntPoint, SceneColorSize)
            SHADER_PARAMETER(float, Strength)
            SHADER_PARAMETER(float, Underwater)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(Parameters.Platform);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FNightVisionPS, "/MinecraftUEViewer/Private/McNightVision.usf", "MainPS", SF_Pixel);

    DECLARE_GPU_STAT_NAMED(McWaterP2Segment, TEXT("MinecraftWaterP2Segment"));
    DECLARE_GPU_STAT_NAMED(McWaterP2Composite, TEXT("MinecraftWaterP2Composite"));

    class FWaterP2SegmentPS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FWaterP2SegmentPS);
        SHADER_USE_PARAMETER_STRUCT(FWaterP2SegmentPS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, OpaqueDepth)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, MergedDepth)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FNearTriangle>, NearTriangles)
            SHADER_PARAMETER(FVector3f, EyeRelativeCm)
            SHADER_PARAMETER(float, EyeSignedCm)
            SHADER_PARAMETER(float, GridTopCm)
            SHADER_PARAMETER(float, MaxPathM)
            SHADER_PARAMETER(uint32, TriangleCount)
            SHADER_PARAMETER(uint32, NearSource)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    DECLARE_GPU_STAT_NAMED(McWaterP2Volume, TEXT("MinecraftWaterP2Volume"));

    class FWaterP2VolumePS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FWaterP2VolumePS);
        SHADER_USE_PARAMETER_STRUCT(FWaterP2VolumePS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, WaterSegment)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, WaterGrid)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, AirShadow)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, WaterShadow)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2DArray, CausticPattern)
            SHADER_PARAMETER_SAMPLER(SamplerState, CausticSampler)
            SHADER_PARAMETER(FVector2f, PatternPhaseM)
            SHADER_PARAMETER(FVector3f, WaterTint)
            SHADER_PARAMETER(uint32, FluidOptics)
            SHADER_PARAMETER(FVector2f, WaterOpticalScale)
            SHADER_PARAMETER(FVector3f, EyeInGridM)
            SHADER_PARAMETER(FVector3f, SunAir)
            SHADER_PARAMETER(FVector3f, SunWater)
            SHADER_PARAMETER(FVector3f, SunRadiance)
            SHADER_PARAMETER(FVector3f, ShadowCenterM)
            SHADER_PARAMETER(float, ShadowRadiusM)
            SHADER_PARAMETER(FIntPoint, PixelMin)
            SHADER_PARAMETER(FIntPoint, PixelMax)
            SHADER_PARAMETER(uint32, VolumeSteps)
            SHADER_PARAMETER(uint32, HasSun)
            SHADER_PARAMETER(uint32, LocalLightCount)
            SHADER_PARAMETER_ARRAY(FVector4f, LocalPositionRadius, [4])
            SHADER_PARAMETER_ARRAY(FVector4f, LocalRadiance, [4])
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, OpaqueDepth)
            SHADER_PARAMETER(uint32, HasCausticPattern)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    class FWaterP2CompositePS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FWaterP2CompositePS);
        SHADER_USE_PARAMETER_STRUCT(FWaterP2CompositePS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneColor)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, WaterVolume)
            SHADER_PARAMETER(uint32, HasVolume)
            SHADER_PARAMETER(FIntPoint, VolumeMax)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, WaterSegment)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, OpaqueDepth)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, MergedDepth)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, TransparentColor)
            SHADER_PARAMETER(FIntPoint, PixelMin)
            SHADER_PARAMETER(FIntPoint, PixelMax)
            SHADER_PARAMETER(FVector3f, WaterTint)
            SHADER_PARAMETER(uint32, FluidOptics)
            SHADER_PARAMETER(FVector2f, WaterOpticalScale)
            SHADER_PARAMETER(FVector3f, AmbientRadiance)
            SHADER_PARAMETER(float, Clock)
            SHADER_PARAMETER(float, Film)
            SHADER_PARAMETER(float, DistortionPx)
            SHADER_PARAMETER(uint32, DebugMode)
            SHADER_PARAMETER(uint32, HasTransparentColor)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FWaterP2SegmentPS, "/MinecraftUEViewer/Private/McWaterP2.usf", "SegmentPS", SF_Pixel);
    IMPLEMENT_GLOBAL_SHADER(FWaterP2VolumePS, "/MinecraftUEViewer/Private/McWaterP2.usf", "VolumePS", SF_Pixel);
    IMPLEMENT_GLOBAL_SHADER(FWaterP2CompositePS, "/MinecraftUEViewer/Private/McWaterP2.usf", "CompositePS", SF_Pixel);

    FIntVector SectionAt(const FVector& PointCm)
    {
        constexpr double SectionCm = 16.0 * BridgeWire::BlockSize;
        return FIntVector(FMath::FloorToInt32(-PointCm.Y / SectionCm), FMath::FloorToInt32(PointCm.Z / SectionCm),
            FMath::FloorToInt32(PointCm.X / SectionCm));
    }

    FVector SectionOrigin(const FIntVector& Section)
    {
        return BridgeWire::ToUnreal(Section.X * 16.0, Section.Y * 16.0, Section.Z * 16.0) * BridgeWire::BlockSize;
    }
}

class FBridgeUnderwaterView final : public FWorldSceneViewExtension
{
public:
    FBridgeUnderwaterView(const FAutoRegister& AutoReg, UWorld* World)
        : FWorldSceneViewExtension(AutoReg, World) {}

    void SetFrame(FOpticsFrame&& Next) { GameFrame = MoveTemp(Next); }
    void SetGameplayEffects(const FGameplayViewEffects& Effects) { GameEffects = Effects; }
    void RequestCameraCut() { bPendingCameraCut = true; }
    void SetLighting(FBridgeWaterSunFrame&& Sun, TConstArrayView<FBridgeWaterLocalLight> Lights)
    {
        GameFrame.Sun = MoveTemp(Sun);
        GameFrame.LocalLights.Reset(Lights.Num());
        GameFrame.LocalLights.Append(Lights.GetData(), Lights.Num());
    }

    virtual bool IsActiveThisFrame_Internal(const FSceneViewExtensionContext& Context) const override
    {
        return (bPendingCameraCut || GameFrame.bActive || GameFrame.Sun.IsActive() || GameEffects.IsActive() ||
            (Context.Viewport && Context.Viewport->GetSceneHDREnabled())) &&
            FWorldSceneViewExtension::IsActiveThisFrame_Internal(Context);
    }

    virtual void SetupView(FSceneViewFamily& InViewFamily, FSceneView& InView) override
    {
        if (bPendingCameraCut && InView.bIsGameView && !InView.bIsSceneCapture)
        {
            InView.bCameraCut = true;
            bPendingCameraCut = false;
        }
    }

    virtual void BeginRenderViewFamily(FSceneViewFamily& Family) override
    {
        ENQUEUE_RENDER_COMMAND(MinecraftWaterP2Frame)(
            [Self = StaticCastSharedRef<FBridgeUnderwaterView>(AsShared()), Frame = GameFrame,
                Effects = GameEffects](FRHICommandListImmediate&) mutable
            {
                Self->RenderFrame = MoveTemp(Frame);
                Self->RenderEffects = Effects;
            });
    }

    virtual void PreRenderViewFamily_RenderThread(FRDGBuilder& Graph, FSceneViewFamily& Family) override
    {
        Calibration = BridgeHdr::GetCalibration();
        Calibration.bShow &= Family.RenderTarget && Family.RenderTarget->GetSceneHDREnabled() &&
            BridgeDisplayColor::Encoding(Family.RenderTarget->GetDisplayOutputFormat()) != BridgeDisplayColor::EEncoding::SDR;
        Depths.Reset();
        SunTextures = SunState.Prepare(Graph, Family, RenderFrame.Sun);
    }

    virtual void PostRenderBasePassDeferred_RenderThread(FRDGBuilder& Graph, FSceneView& View,
        const FRenderTargetBindingSlots& Targets, TRDGUniformBufferRef<FSceneTextureUniformParameters> SceneTextures) override
    {
        if (!View.bIsGameView || View.bIsSceneCapture || !RenderFrame.bActive)
        {
            return;
        }
        FRDGTextureRef Depth = Targets.DepthStencil.GetTexture();
        if (Depth && Depth->Desc.NumSamples == 1)
        {
            // Single Layer Water can replace this resource or write into it, depending on the prepass.
            FViewDepths& Buffers = Depths.FindOrAdd(&View);
            Buffers.Opaque = Graph.CreateTexture(Depth->Desc, TEXT("Minecraft.WaterP2.OpaqueDepth"));
            AddCopyTexturePass(Graph, Depth, Buffers.Opaque);
        }
    }

    virtual void PrePostProcessPass_RenderThread(FRDGBuilder& Graph, const FSceneView& View,
        const FPostProcessingInputs& Inputs) override
    {
        if (!Inputs.SceneTextures || !View.bIsGameView || View.bIsSceneCapture)
        {
            return;
        }
        FBlendableEntry* Iterator = nullptr;
        const auto* Sky = View.FinalPostProcessSettings.BlendableManager.IterateBlendables<FBridgeHdrSkyEffects>(Iterator);
        FViewDepths* Buffers = (RenderEffects.HasPostTonemapEffects() || Sky) ? &Depths.FindOrAdd(&View) : Depths.Find(&View);
        if (Buffers)
        {
            Buffers->Merged = Inputs.SceneTextures->GetParameters()->SceneDepthTexture;
            if (Sky) Buffers->Sky = *Sky;
        }
    }

    virtual void SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& View,
        FPostProcessingPassDelegateArray& Callbacks, bool bIsPassEnabled) override
    {
        // This callback runs on HDR color after temporal upscaling and history capture, even with motion blur disabled.
        if (Pass == EPostProcessingPass::MotionBlur && RenderEffects.Strengths.X > 0.0f &&
            View.bIsGameView && !View.bIsSceneCapture && IsUsingGBuffers(View.GetShaderPlatform()))
        {
            Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FBridgeUnderwaterView::CompositeNightVision));
        }
        if (Pass == EPostProcessingPass::Tonemap && Calibration.bShow && View.bIsGameView && !View.bIsSceneCapture)
        {
            // The reference chart is independent of scene depth or GBuffer availability.
            Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FBridgeUnderwaterView::CompositeGameplayEffects));
            return;
        }
        const FViewDepths* Buffers = Depths.Find(&View);
        if (!Buffers || !Buffers->Merged)
        {
            return;
        }
        if (Pass == EPostProcessingPass::MotionBlur && Buffers->Sky.Night.Y > 0.f && !Calibration.bShow)
        {
            Callbacks.Add(FPostProcessingPassDelegate::CreateLambda(
                [this](FRDGBuilder& Graph, const FSceneView& V, const FPostProcessMaterialInputs& Inputs)
                {
                    FScreenPassTexture Color = Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
                    Depths.FindChecked(&V).SkyBeforeTonemap = Color;
                    return Color;
                }));
        }
        else if (Pass == EPostProcessingPass::BeforeDOF && Buffers->Opaque)
        {
            Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FBridgeUnderwaterView::Composite));
        }
        else if (Pass == EPostProcessingPass::Tonemap && (RenderEffects.HasPostTonemapEffects() || Buffers->Sky.IsActive()))
        {
            Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FBridgeUnderwaterView::CompositeGameplayEffects));
        }
    }

private:
    struct FViewDepths
    {
        FRDGTextureRef Opaque = nullptr;
        FRDGTextureRef Merged = nullptr;
        FBridgeHdrSkyEffects Sky;
        FScreenPassTexture SkyBeforeTonemap;
    };

    FScreenPassTexture CompositeNightVision(FRDGBuilder& Graph, const FSceneView& View,
        const FPostProcessMaterialInputs& Inputs)
    {
        const auto SceneTextures = Inputs.SceneTextures.SceneTextures;
        if (!SceneTextures || !SceneTextures->GetParameters()->GBufferATexture || !SceneTextures->GetParameters()->GBufferCTexture)
        {
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }
        const FScreenPassTexture Scene = FScreenPassTexture::CopyFromSlice(Graph, Inputs.GetInput(EPostProcessMaterialInput::SceneColor));
        FScreenPassRenderTarget Output = Inputs.OverrideOutput;
        if (!Output.IsValid())
        {
            Output = FScreenPassRenderTarget::CreateFromInput(Graph, Scene, ERenderTargetLoadAction::ENoAction,
                TEXT("Minecraft.NightVision"));
        }
        auto* Parameters = Graph.AllocParameters<FNightVisionPS::FParameters>();
        Parameters->View = View.ViewUniformBuffer;
        Parameters->SceneTextures = SceneTextures;
        Parameters->SceneColor = Scene.Texture;
        Parameters->SceneColorMin = Scene.ViewRect.Min;
        Parameters->SceneColorSize = Scene.ViewRect.Size();
        Parameters->Strength = RenderEffects.Strengths.X;
        Parameters->Underwater = RenderEffects.bUnderwater ? 1.0f : 0.0f;
        Parameters->RenderTargets[0] = Output.GetRenderTargetBinding();
        AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.NightVision"), View, FScreenPassTextureViewport(Output),
            FScreenPassTextureViewport(Scene), TShaderMapRef<FNightVisionPS>(GetGlobalShaderMap(View.GetShaderPlatform())), Parameters);
        return MoveTemp(Output);
    }

    FScreenPassTexture CompositeGameplayEffects(FRDGBuilder& Graph, const FSceneView& View,
        const FPostProcessMaterialInputs& Inputs)
    {
        // Composite after tonemapping so status effects never feed back into the auto-exposure histogram.
        FScreenPassTexture Scene = FScreenPassTexture::CopyFromSlice(Graph, Inputs.GetInput(EPostProcessMaterialInput::SceneColor));
        FScreenPassRenderTarget Output = Inputs.OverrideOutput;
        if (!Output.IsValid())
        {
            Output = FScreenPassRenderTarget::CreateFromInput(Graph, Scene, ERenderTargetLoadAction::ENoAction,
                TEXT("Minecraft.GameplayVision"));
        }
        const FRenderTarget& Target = *View.Family->RenderTarget;
        const auto Encoding = BridgeDisplayColor::Encoding(Target.GetDisplayOutputFormat());
        const auto* ShaderMap = GetGlobalShaderMap(View.GetShaderPlatform());
        if (Encoding == BridgeDisplayColor::EEncoding::PQ && !Calibration.bShow)
        {
            auto* Decoded = Graph.CreateTexture(FRDGTextureDesc::Create2D(Scene.Texture->Desc.Extent,
                PF_FloatRGBA, FClearValueBinding::None, TexCreate_RenderTargetable | TexCreate_ShaderResource),
                TEXT("Minecraft.GameplayLinear"));
            auto* Decode = Graph.AllocParameters<FGameplayDecodePQPS::FParameters>();
            Decode->SceneColor = Scene.Texture;
            Decode->RenderTargets[0] = FRenderTargetBinding(Decoded, ERenderTargetLoadAction::ENoAction);
            const FScreenPassTextureViewport Viewport(Scene);
            AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.GameplayDecodePQ"), View, Viewport,
                Viewport, TShaderMapRef<FGameplayDecodePQPS>(ShaderMap), Decode);
            Scene = FScreenPassTexture(Decoded, Scene.ViewRect);
        }
        auto* Parameters = Graph.AllocParameters<FGameplayVisionPS::FParameters>();
        Parameters->DisplayPaperWhiteNits = FMath::Max(1.0f, Target.GetHDRPaperWhiteInNits());
        Parameters->CalibrationNits = Calibration.bShow
            ? FVector3f(Calibration.PeakNits, Calibration.PaperWhiteNits, Calibration.UiNits) : FVector3f::ZeroVector;
        Parameters->View = View.ViewUniformBuffer;
        Parameters->SceneColor = Scene.Texture;
        Parameters->SceneColorSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
        const auto* Buffers = Calibration.bShow ? nullptr : &Depths.FindChecked(&View);
        Parameters->SceneDepth = Buffers ? Buffers->Merged : GSystemTextures.GetBlackDummy(Graph);
        Parameters->NightWeights = Buffers ? Buffers->Sky.Night : FVector3f::ZeroVector;
        Parameters->RainbowParams = FVector4f::Zero();
        Parameters->RainbowSpectrum = GSystemTextures.GetBlackDummy(Graph);
        Parameters->SkyBeforeTonemap = GSystemTextures.GetBlackDummy(Graph);
        Parameters->SkyBeforeTonemapUV = FVector4f::Zero();
        if (Buffers && Buffers->SkyBeforeTonemap.IsValid())
        {
            const auto& Sky = Buffers->SkyBeforeTonemap;
            const FVector2f Extent(Sky.Texture->Desc.Extent);
            Parameters->SkyBeforeTonemap = Sky.Texture;
            Parameters->SkyBeforeTonemapUV = FVector4f(Sky.ViewRect.Width() / Extent.X, Sky.ViewRect.Height() / Extent.Y,
                Sky.ViewRect.Min.X / Extent.X, Sky.ViewRect.Min.Y / Extent.Y);
        }
        if (Buffers && Buffers->Sky.Gradient && Buffers->Sky.Gradient->TextureReferenceRHI)
        {
            if (FRHITexture* Spectrum = Buffers->Sky.Gradient->TextureReferenceRHI->GetReferencedTexture())
            {
                Parameters->RainbowSpectrum = RegisterExternalTexture(Graph, Spectrum, TEXT("Minecraft.RainbowSpectrum"));
                Parameters->RainbowParams = Buffers->Sky.Rainbow;
            }
        }
        FRDGTextureRef AtlasTexture = GSystemTextures.GetBlackDummy(Graph);
        bool bHasBlockAtlas = false;
        if (RenderEffects.BlockAtlasRHI.IsValid())
        {
            AtlasTexture = RegisterExternalTexture(Graph, RenderEffects.BlockAtlasRHI, TEXT("Minecraft.BlockAtlas"));
            bHasBlockAtlas = true;
        }
        Parameters->BlockAtlas = AtlasTexture;
        Parameters->BlockAtlasSampler = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
        Parameters->SceneColorMin = Scene.ViewRect.Min;
        Parameters->SceneColorSize = Scene.ViewRect.Size();
        Parameters->Effects = RenderEffects.Strengths;
        Parameters->DistortionParams = FVector4f(RenderEffects.PortalIntensity, RenderEffects.NauseaIntensity,
            RenderEffects.ScreenEffectScale, RenderEffects.SpinningPhaseRad);
        Parameters->ScreenOverlayParams = FVector4f(RenderEffects.VignetteDarkness, RenderEffects.WorldBorderWarning,
            RenderEffects.MenuBlurRadius, RenderEffects.HurtFlash);
        Parameters->FireParams = FVector4f(RenderEffects.FireOpacity, RenderEffects.EffectClock, 0.0f, 0.0f);
        Parameters->FireUV = RenderEffects.FireUV;
        Parameters->SuffocateUV = RenderEffects.SuffocateUV;
        Parameters->FluidAndFogParams = FVector4f(RenderEffects.FogRangeBlocks,
            RenderEffects.CustomFluidColor.X, RenderEffects.CustomFluidColor.Y, RenderEffects.CustomFluidColor.Z);
        uint32 FlagsMask = 0u;
        if (RenderEffects.bPowderSnow) FlagsMask |= 1u;
        if (bHasBlockAtlas) FlagsMask |= 2u;
        if (RenderEffects.FireUV.Z > RenderEffects.FireUV.X && RenderEffects.FireUV.W > RenderEffects.FireUV.Y) FlagsMask |= 4u;
        if (RenderEffects.SuffocateUV.Z > RenderEffects.SuffocateUV.X && RenderEffects.SuffocateUV.W > RenderEffects.SuffocateUV.Y) FlagsMask |= 8u;
        if (RenderEffects.bCustomFluidFog) FlagsMask |= 16u;
        Parameters->FlagsMask = FlagsMask;
        Parameters->PostFilterId = RenderEffects.PostFilterId;
        Parameters->RenderTargets[0] = Output.GetRenderTargetBinding();
        FGameplayVisionPS::FPermutationDomain Permutation;
        Permutation.Set<FGameplayVisionPS::FEncoding>(int32(Encoding));
        AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.GameplayVision"), View, FScreenPassTextureViewport(Output),
            FScreenPassTextureViewport(Scene), TShaderMapRef<FGameplayVisionPS>(ShaderMap, Permutation), Parameters);
        return MoveTemp(Output);
    }

    FScreenPassTexture Composite(FRDGBuilder& Graph, const FSceneView& View, const FPostProcessMaterialInputs& Inputs)
    {
        const FViewDepths* Depth = Depths.Find(&View);
        if (!Depth || !Depth->Opaque || !Depth->Merged)
        {
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }
        const FViewDepths& Buffers = *Depth;

        const FScreenPassTexture Scene = FScreenPassTexture::CopyFromSlice(Graph, Inputs.GetInput(EPostProcessMaterialInput::SceneColor));
        const FScreenPassTextureViewport Viewport(Scene);
        const FGlobalShaderMap* Shaders = GetGlobalShaderMap(View.GetShaderPlatform());
        const FOpticsFrame& Frame = RenderFrame;
        const FNearTriangle Empty{FVector4f(0), FVector4f(0), FVector4f(0)};
        const TConstArrayView<FNearTriangle> Faces = Frame.bQueryNearPlane && !Frame.Triangles.IsEmpty()
            ? MakeArrayView<const FNearTriangle>(Frame.Triangles.GetData(), Frame.Triangles.Num())
            : MakeArrayView(&Empty, 1);
        FRDGTextureRef Segments = Graph.CreateTexture(FRDGTextureDesc::Create2D(Scene.Texture->Desc.Extent,
            PF_FloatRGBA, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable),
            TEXT("Minecraft.WaterP2.Segments"));

        {
            RDG_EVENT_SCOPE_STAT(Graph, McWaterP2Segment, "MinecraftWaterP2Segment");
            auto* Parameters = Graph.AllocParameters<FWaterP2SegmentPS::FParameters>();
            Parameters->View = View.ViewUniformBuffer;
            Parameters->OpaqueDepth = Buffers.Opaque;
            Parameters->MergedDepth = Buffers.Merged;
            Parameters->NearTriangles = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("Minecraft.WaterP2.NearTriangles"), Faces));
            Parameters->EyeRelativeCm = FVector3f(View.ViewMatrices.GetViewOrigin() - Frame.Origin);
            Parameters->EyeSignedCm = Frame.EyeSignedCm;
            Parameters->GridTopCm = Frame.GridTopCm;
            Parameters->MaxPathM = Frame.MaxPathM;
            Parameters->TriangleCount = Frame.bQueryNearPlane ? Frame.Triangles.Num() : 0;
            Parameters->NearSource = uint32(Frame.Source);
            Parameters->RenderTargets[0] = FRenderTargetBinding(Segments, ERenderTargetLoadAction::ENoAction);
            AddDrawScreenPass(Graph, RDG_EVENT_NAME("WaterP2.Segments"), View, Viewport, Viewport,
                TShaderMapRef<FWaterP2SegmentPS>(Shaders), Parameters);
        }

#if !UE_BUILD_SHIPPING
        ProbeSegment(Graph, View, Scene.ViewRect.Min + Scene.ViewRect.Size() / 2, Segments);
#endif
        const FIntPoint HalfSize = FIntPoint::DivideAndRoundUp(Scene.ViewRect.Size(), 2);
        FRDGTextureRef Volume = nullptr;
        const bool bSolar = Frame.Sun.Steps > 0 && SunTextures.Grid;
        if ((Frame.Debug == 0 || Frame.Debug == 6) && (bSolar || !Frame.LocalLights.IsEmpty()))
        {
            RDG_EVENT_SCOPE_STAT(Graph, McWaterP2Volume, "MinecraftWaterP2Volume");
            Volume = Graph.CreateTexture(FRDGTextureDesc::Create2D(HalfSize, PF_FloatRGBA,
                FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable),
                TEXT("Minecraft.WaterP2.Volume"));
            auto* P = Graph.AllocParameters<FWaterP2VolumePS::FParameters>();
            P->View = View.ViewUniformBuffer;
            P->WaterSegment = Segments;
            P->WaterGrid = bSolar ? SunTextures.Grid : GSystemTextures.GetBlackDummy(Graph);
            P->AirShadow = bSolar ? SunTextures.AirShadow : GSystemTextures.GetBlackDummy(Graph);
            P->WaterShadow = bSolar ? SunTextures.WaterShadow : GSystemTextures.GetBlackDummy(Graph);
            P->OpaqueDepth = Buffers.Opaque;
            P->HasSun = bSolar;
            P->LocalLightCount = Frame.LocalLights.Num();
            for (int32 I = 0; I < 4; ++I)
            {
                P->LocalPositionRadius[I] = FVector4f(0);
                P->LocalRadiance[I] = FVector4f(0);
                if (I < Frame.LocalLights.Num())
                {
                    const auto& Light = Frame.LocalLights[I];
                    const FVector3f Rel((Light.Position - View.ViewMatrices.GetViewOrigin()) * 0.01);
                    P->LocalPositionRadius[I] = FVector4f(Rel, Light.RadiusM);
                    P->LocalRadiance[I] = FVector4f(Light.Radiance, 0.0f);
                }
            }
            P->CausticPattern = SunTextures.Pattern ? SunTextures.Pattern : GSystemTextures.GetBlackArrayDummy(Graph);
            P->HasCausticPattern = SunTextures.Pattern != nullptr;
            P->CausticSampler = TStaticSamplerState<SF_Trilinear, AM_Wrap, AM_Wrap, AM_Clamp>::GetRHI();
            P->PatternPhaseM = Frame.Sun.PatternPhaseM;
            P->EyeInGridM = FVector3f((View.ViewMatrices.GetViewOrigin() - Frame.Sun.Origin) * 0.01);
            P->SunAir = Frame.Sun.SunAir;
            P->SunWater = Frame.Sun.SunWater;
            P->SunRadiance = Frame.Sun.Radiance;
            P->ShadowCenterM = Frame.Sun.CenterM;
            P->ShadowRadiusM = Frame.Sun.RadiusM;
            P->WaterTint = Frame.Tint;
            P->FluidOptics = Frame.FluidOptics;
            P->WaterOpticalScale = Frame.OpticalScale;
            P->PixelMin = Scene.ViewRect.Min;
            P->PixelMax = Scene.ViewRect.Max - FIntPoint(1, 1);
            P->VolumeSteps = bSolar ? Frame.Sun.Steps : 6;
            P->RenderTargets[0] = FRenderTargetBinding(Volume, ERenderTargetLoadAction::ENoAction);
            const FScreenPassTextureViewport LowViewport{FScreenPassTexture(Volume)};
            AddDrawScreenPass(Graph, RDG_EVENT_NAME("WaterP2.Volume"), View, LowViewport, Viewport,
                TShaderMapRef<FWaterP2VolumePS>(Shaders), P);
        }

        RDG_EVENT_SCOPE_STAT(Graph, McWaterP2Composite, "MinecraftWaterP2Composite");
        FScreenPassRenderTarget Output = Inputs.OverrideOutput;
        if (!Output.IsValid())
        {
            Output = FScreenPassRenderTarget::CreateFromInput(Graph, Scene, ERenderTargetLoadAction::ENoAction, TEXT("WaterP2.HDR"));
        }
        const FScreenPassTextureSlice Translucency = Inputs.GetInput(EPostProcessMaterialInput::SeparateTranslucency);
        auto* Parameters = Graph.AllocParameters<FWaterP2CompositePS::FParameters>();
        Parameters->View = View.ViewUniformBuffer;
        Parameters->SceneColor = Scene.Texture;
        Parameters->WaterVolume = Volume ? Volume : Segments;
        Parameters->HasVolume = Volume != nullptr;
        Parameters->VolumeMax = HalfSize - FIntPoint(1, 1);
        Parameters->WaterSegment = Segments;
        Parameters->OpaqueDepth = Buffers.Opaque;
        Parameters->MergedDepth = Buffers.Merged;
        Parameters->HasTransparentColor = Translucency.IsValid();
        Parameters->TransparentColor = Translucency.IsValid() ? Translucency.TextureSRV->Desc.Texture : Scene.Texture;
        Parameters->PixelMin = Scene.ViewRect.Min;
        Parameters->PixelMax = Scene.ViewRect.Max - FIntPoint(1, 1);
        Parameters->WaterTint = Frame.Tint;
        Parameters->FluidOptics = Frame.FluidOptics;
        Parameters->WaterOpticalScale = Frame.OpticalScale;
        Parameters->AmbientRadiance = Frame.Ambient;
        Parameters->Clock = Frame.Clock;
        Parameters->Film = Frame.Film;
        Parameters->DistortionPx = Frame.bDistortion
            ? FMath::Min(2.0f * Scene.ViewRect.Width() / FMath::Max(1, View.UnscaledViewRect.Width()), 2.0f) : 0.0f;
        Parameters->DebugMode = Frame.Debug;
        Parameters->RenderTargets[0] = Output.GetRenderTargetBinding();
        AddDrawScreenPass(Graph, RDG_EVENT_NAME("WaterP2.Composite"), View, FScreenPassTextureViewport(Output),
            Viewport, TShaderMapRef<FWaterP2CompositePS>(Shaders), Parameters);
        return MoveTemp(Output);
    }

#if !UE_BUILD_SHIPPING
    void ProbeSegment(FRDGBuilder& Graph, const FSceneView& View, FIntPoint Center, FRDGTextureRef Segments)
    {
        static const bool bEnabled = FParse::Param(FCommandLine::Get(), TEXT("BridgeWaterP2Probe"));
        if (!bEnabled)
        {
            return;
        }
        if (!SegmentProbe)
        {
            SegmentProbe = MakeUnique<FRHIGPUTextureReadback>(TEXT("Minecraft.WaterP2.Probe"));
        }
        if (bProbePending)
        {
            if (!SegmentProbe->IsReady()) return;
            int32 Pitch = 0;
            const auto* Pixel = static_cast<const FFloat16Color*>(SegmentProbe->Lock(Pitch));
            if (Pixel)
            {
                const uint32 Source = uint32(FMath::RoundToInt(Pixel->A.GetFloat()));
                UE_LOG(LogTemp, Display,
                    TEXT("WaterP2Probe eyeUE=(%.2f,%.2f,%.2f) entry_m=%.5f end_m=%.5f wet=%.5f source=%u exit=%u tint=%.5f,%.5f,%.5f"),
                    ProbeEye.X, ProbeEye.Y, ProbeEye.Z, Pixel->R.GetFloat(), Pixel->G.GetFloat(), Pixel->B.GetFloat(),
                    Source & 7, Source >> 3, ProbeTint.X, ProbeTint.Y, ProbeTint.Z);
                SegmentProbe->Unlock();
            }
            bProbePending = false;
        }
        const FVector Eye = View.ViewMatrices.GetViewOrigin();
        const FVector Forward = View.GetViewDirection();
        if (ProbeEye.Equals(Eye, 0.001) && ProbeForward.Equals(Forward, 0.0001) && ProbeSource == RenderFrame.Source &&
            ProbeTint.Equals(RenderFrame.Tint, 0.012f)) return;
        ProbeEye = Eye;
        ProbeForward = Forward;
        ProbeSource = RenderFrame.Source;
        ProbeTint = RenderFrame.Tint;
        bProbePending = true;
        AddEnqueueCopyPass(Graph, SegmentProbe.Get(), Segments, FResolveRect(Center.X, Center.Y, Center.X + 1, Center.Y + 1));
    }

    TUniquePtr<FRHIGPUTextureReadback> SegmentProbe;
    FVector ProbeEye = FVector(UE_DOUBLE_BIG_NUMBER);
    FVector ProbeForward = FVector::ZeroVector;
    ENearSource ProbeSource = ENearSource::Unknown;
    FVector3f ProbeTint = FVector3f::ZeroVector;
    bool bProbePending = false;
#endif

    FOpticsFrame GameFrame;
    FOpticsFrame RenderFrame;
    FGameplayViewEffects GameEffects;
    FGameplayViewEffects RenderEffects;
    BridgeHdr::FCalibration Calibration{};
    TMap<const FSceneView*, FViewDepths> Depths;
    FBridgeWaterSunRenderState SunState;
    FBridgeWaterSunTextures SunTextures;
    bool bPendingCameraCut = false;
};

FBridgeWaterOptics::FBridgeWaterOptics(UWorld* World)
    : Extension(FSceneViewExtensions::NewExtension<FBridgeUnderwaterView>(World)), Sun(MakeUnique<FBridgeWaterSun>()) {}

FBridgeWaterOptics::~FBridgeWaterOptics() = default;

void FBridgeWaterOptics::SetGameplayViewEffects(FVector4f Strengths, bool bPowderSnow, bool bUnderwater,
    float FogRangeBlocks, float DeltaSeconds)
{
    FBridgeScreenEffects Effects;
    Effects.Strengths = Strengths;
    Effects.bPowderSnow = bPowderSnow;
    Effects.bUnderwater = bUnderwater;
    Effects.FogRangeBlocks = FogRangeBlocks;
    SetScreenEffects(Effects, DeltaSeconds);
}

void FBridgeWaterOptics::SetScreenEffects(const FBridgeScreenEffects& InEffects, float DeltaSeconds)
{
    FGameplayViewEffects Next;
    NightVisionBlend = InEffects.Strengths.X > 0.0f
        ? FMath::FInterpTo(NightVisionBlend, InEffects.Strengths.X, DeltaSeconds, 9.0f) : 0.0f;
    Next.Strengths = FVector4f(NightVisionBlend, InEffects.Strengths.Y, InEffects.Strengths.Z, InEffects.Strengths.W);
    Next.FogRangeBlocks = InEffects.FogRangeBlocks;
    Next.bPowderSnow = InEffects.bPowderSnow;
    Next.bUnderwater = InEffects.bUnderwater;
    Next.bCustomFluidFog = InEffects.bCustomFluidFog;
    Next.CustomFluidColor = InEffects.CustomFluidColor;
    Next.VignetteDarkness = InEffects.VignetteDarkness;
    Next.WorldBorderWarning = InEffects.WorldBorderWarning;
    Next.PortalIntensity = InEffects.PortalIntensity;
    Next.NauseaIntensity = InEffects.NauseaIntensity;
    Next.ScreenEffectScale = InEffects.ScreenEffectScale;
    Next.SpinningPhaseRad = InEffects.SpinningPhaseRad;
    Next.MenuBlurRadius = InEffects.MenuBlurRadius;
    Next.HurtFlash = InEffects.HurtFlash;
    Next.FireOpacity = InEffects.FireOpacity;
    Next.FireUV = InEffects.FireUV;
    Next.SuffocateUV = InEffects.SuffocateUV;
    Next.PostFilterId = InEffects.PostFilterId;
    Next.EffectClock = InEffects.EffectClock;
    if (InEffects.BlockAtlasTexture)
    {
        if (FTextureResource* Resource = InEffects.BlockAtlasTexture->GetResource(); Resource && Resource->TextureRHI)
        {
            Next.BlockAtlasRHI = Resource->TextureRHI;
        }
    }
    Extension->SetGameplayEffects(Next);
}

void FBridgeWaterOptics::RequestCameraCut()
{
    if (Extension)
    {
        Extension->RequestCameraCut();
    }
}

bool FBridgeWaterOptics::IsEnabled()
{
    return CVarWaterP2.GetValueOnGameThread() != 0;
}

bool FBridgeWaterOptics::IsInterfaceEnabled()
{
    return IsEnabled() && CVarWaterP2Interface.GetValueOnGameThread() != 0;
}

void FBridgeWaterOptics::UpdateLighting(const FBridgeWaterSunInputs& Input)
{
    const bool bEnabled = IsEnabled();
    const bool bVolume = bEnabled && CVarWaterP2Volume.GetValueOnGameThread() != 0;
    FBridgeWaterSunFrame Frame = Sun->Update(Input, bVolume, bEnabled && CVarWaterP2Caustics.GetValueOnGameThread() != 0);
    bSceneCaustics = Frame.bCaustics;
    Extension->SetLighting(MoveTemp(Frame), bVolume ? MakeArrayView(Input.LocalLights) : TConstArrayView<FBridgeWaterLocalLight>());
}

void FBridgeWaterOptics::CommitSection(const FIntVector& Section, int32 RegionWidth, int32 MinY,
    const McTerrain::FSectionData& Data)
{
    const McTerrain::FLayerData& Water = Data.Layers[McTerrain::Water];
    const int32 Mask = RegionWidth - 1;
    const FVector3f Offset(BridgeWire::ToUnreal((Section.X & Mask) * 16, Section.Y * 16 - MinY,
        (Section.Z & Mask) * 16) * BridgeWire::BlockSize);
    Sun->CommitSection(Section, Offset, Data.Layers[McTerrain::Solid].Positions);
    if (Water.WetFaces.IsEmpty())
    {
        Sections.Remove(Section);
        BoundaryTint.RemoveSection(Section);
        return;
    }
    auto& Quads = Sections.FindOrAdd(Section);
    Quads.Reset(Water.WetFaces.Num());
    TSet<FVector3f> SideCenters;
    TArray<FBridgeWaterTintEdge> BoundaryEdges;
    for (const McTerrain::FIndexedFaceData& Face : Water.WetFaces)
    {
        const int32 First = Face.Quad * 4;
        const uint8 Role = Face.Data.Words[0] & 3;
        const FVector3f* Vertices = Water.Positions.GetData() + First;
        const FVector3f Normal = FVector3f::CrossProduct(Vertices[2] - Vertices[0], Vertices[1] - Vertices[0]);
        // The renderer emits a reversed copy of free surfaces for the SLW underside.
        if ((Role == 0 && Normal.Z <= 0.0f) || (Role == 3 && Normal.Z >= 0.0f))
        {
            continue;
        }
        if (Role == 1 || Role == 2)
        {
            // Sum opposite corners together so reversed winding and rotated
            // starts give the same floating-point key on non-planar sides.
            const FVector3f Center = ((Vertices[0] + Vertices[2]) + (Vertices[1] + Vertices[3])) * 0.25f;
            bool bDuplicate = false;
            SideCenters.Add(Center, &bDuplicate);
            if (bDuplicate)
            {
                continue;
            }
        }
        FWaterQuad& Quad = Quads.AddDefaulted_GetRef();
        Quad.Role = Role;
        Quad.Tint = Water.Colors[First];
        for (int32 Index = 0; Index < 4; ++Index)
        {
            Quad.Vertices[Index] = Vertices[Index] - Offset;
            Quad.Bounds += Quad.Vertices[Index];
        }
        if (Role == 0 && !Data.WaterSource)
        {
            FBridgeWaterBoundaryTint::Append(BoundaryEdges, Section, Quad.Bounds,
                Quad.Vertices, Water.Colors.GetData() + First);
        }
    }
    if (Data.WaterSource) AppendWaterSourceEdges(BoundaryEdges, Section, Offset, *Data.WaterSource);
    BoundaryTint.CommitSection(Section, MoveTemp(BoundaryEdges));
}

void FBridgeWaterOptics::RemoveSection(const FIntVector& Section)
{
    Sections.Remove(Section);
    BoundaryTint.RemoveSection(Section);
    Sun->RemoveSection(Section);
}

void FBridgeWaterOptics::Reset()
{
    Sections.Reset();
    BoundaryTint.Reset();
    Sun->Reset();
    bSceneCaustics = false;
    Tint = FVector3f(0.0497f, 0.183f, 0.955f);
    // FVector4f(0.f) defaults W to one and would enable boss fog on disconnect.
    SetGameplayViewEffects(FVector4f::Zero(), false, false, 128.0f, 0.0f);
    ResetCamera();
}

void FBridgeWaterOptics::ResetCamera()
{
    AmbientRadiance = OpenRadiance = FVector3f::ZeroVector;
    ExposureWeight = FilmSeconds = 0.0f;
    bHasCamera = bEyeWet = bFilmArmed = false;
    Extension->SetFrame({});
}

void FBridgeWaterOptics::UpdateCamera(const FVector& EyeCm, bool bMinecraftWet, uint32 Column, int32 MinY,
    float DeltaSeconds, const FVector3f& Ambient, const FVector3f& OpenLight, float Clock, int32 Tier,
    const BridgeWire::FEnvironmentState* Fluid)
{
    if (!IsEnabled())
    {
        AmbientRadiance = OpenRadiance = FVector3f::ZeroVector;
        ExposureWeight = bMinecraftWet ? 1.0f : 0.0f;
        bEyeWet = bMinecraftWet;
        bHasCamera = bFilmArmed = false;
        FilmSeconds = 0.0f;
        Extension->SetFrame({});
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftWaterP2Query);
    const bool bCut = !bHasCamera || FVector::DistSquared(LastEye, EyeCm) > FMath::Square(800.0);
    const FIntVector EyeSection = SectionAt(EyeCm);
    const FIntVector MinSection = SectionAt(EyeCm + FVector(-100, 100, -100));
    const FIntVector MaxSection = SectionAt(EyeCm + FVector(100, -100, 100));
    FOpticsFrame Frame;
    Frame.Origin = SectionOrigin(EyeSection);
    Frame.Debug = FMath::Clamp(CVarWaterP2Debug.GetValueOnGameThread(), 0, 6);
    Frame.OpticalScale = BridgeQuality::WaterOpticalScale();
    AmbientRadiance = Ambient;
    OpenRadiance = OpenLight;
    Frame.Ambient = AmbientRadiance;
    Frame.Clock = Clock;
    Frame.MaxPathM = Tier == 0 ? 45.0f : 80.0f;
    Frame.bDistortion = CVarWaterP2Distortion.GetValueOnGameThread() != 0;

    const bool bKnownDry = (Column & (KnownColumn | WetColumn)) == KnownColumn;
    bEyeWet = bMinecraftWet && !bKnownDry;
    Frame.EyeSignedCm = bEyeWet ? -NoBoundary : NoBoundary;
    Frame.Source = bKnownDry ? ENearSource::LoadedDry : bMinecraftWet ? ENearSource::Minecraft : ENearSource::Unknown;
    float BestDistanceSq = FMath::Square(float(ActivationCm) + 1.0f);
    FVector3f TargetTint = bCut ? FVector3f(0.0497f, 0.183f, 0.955f) : Tint;
    float MatchingTopCm = -NoBoundary;
    const double ActualTop = (MinY + double(Column & 2047u) + double((Column >> 11) & 63u) / 64.0) * BridgeWire::BlockSize;
    const double ActualFloor = (FMath::CeilToDouble(ActualTop * 0.01) - ((Column >> 17) & 31u)) * BridgeWire::BlockSize;
    if (bEyeWet && (Column & WetColumn) && EyeCm.Z <= ActualTop + 1.0 &&
        (EyeCm.Z >= ActualFloor - 1.0 || (Column & (1u << 31)) != 0))
    {
        switch ((Column >> 22) & 15u)
        {
        case 1: TargetTint = FVector3f(0.11f, 0.28f, 0.19f); break;
        case 2: TargetTint = FVector3f(0.085f, 0.53f, 0.78f); break;
        case 3: TargetTint = FVector3f(0.0497f, 0.183f, 0.955f); break;
        case 4: TargetTint = FVector3f(0.056f, 0.15f, 0.69f); break;
        default: break;
        }
    }

    FNearTriangleBudget Budget;
    for (int32 Z = MinSection.Z; Z <= MaxSection.Z; ++Z)
    {
        for (int32 X = MinSection.X; X <= MaxSection.X; ++X)
        {
            for (int32 Y = MinSection.Y; Y <= MaxSection.Y; ++Y)
            {
                const FIntVector Section(X, Y, Z);
                const auto* Quads = Sections.Find(Section);
                if (!Quads)
                {
                    continue;
                }
                const FVector WorldOrigin = SectionOrigin(Section);
                const FVector Eye = EyeCm - WorldOrigin;
                const FVector3f Offset(WorldOrigin - Frame.Origin);
                for (const FWaterQuad& Quad : *Quads)
                {
                    if (Quad.Bounds.ComputeSquaredDistanceToPoint(FVector3f(Eye)) > FMath::Square(100.0f))
                    {
                        continue;
                    }
                    for (const int32 Corner : {1, 2})
                    {
                        const FVector3f A = Quad.Vertices[0];
                        const FVector3f B = Quad.Vertices[Corner];
                        const FVector3f C = Quad.Vertices[Corner + 1];
                        const FVector3f Normal = FVector3f::CrossProduct(C - A, B - A).GetSafeNormal();
                        if (Normal.IsNearlyZero())
                        {
                            continue;
                        }
                        const FVector Closest = FMath::ClosestPointOnTriangleToPoint(Eye, FVector(A), FVector(B), FVector(C));
                        const float DistanceSq = float(FVector::DistSquared(Closest, Eye));
                        if (DistanceSq < BestDistanceSq)
                        {
                            BestDistanceSq = DistanceSq;
                            Frame.EyeSignedCm = FVector::DotProduct(Eye - Closest, FVector(Normal)) < 0.0
                                ? -FMath::Sqrt(DistanceSq) : FMath::Sqrt(DistanceSq);
                            Frame.Source = ENearSource::Interface;
                            const float HeightDelta = float(WorldOrigin.Z + Closest.Z - Frame.Origin.Z);
                            MatchingTopCm = Quad.Role == 0 ? HeightDelta : -NoBoundary;
                            if ((Quad.Tint.A & 128) == 0) TargetTint = FVector3f(Quad.Tint.R, Quad.Tint.G, Quad.Tint.B) / 255.0f;
                        }
                        if (FNearTriangle* Triangle = Budget.Acquire(Frame, DistanceSq))
                        {
                            *Triangle = {FVector4f(A + Offset, float(Quad.Role)),
                                FVector4f(B + Offset, Normal.X), FVector4f(C + Offset, Normal.Y)};
                        }
                    }
                }
            }
        }
    }
    Frame.bQueryNearPlane = Frame.Source == ENearSource::Interface;
    bEyeWet = Frame.EyeSignedCm < 0.0f;
    if (bEyeWet && Frame.bQueryNearPlane && (Column & WetColumn) != 0 && MatchingTopCm > -NoBoundary)
    {
        const double TopCm = (MinY + double(Column & 2047u) + double((Column >> 11) & 63u) / 64.0) * BridgeWire::BlockSize - Frame.Origin.Z;
        if (FMath::Abs(TopCm - MatchingTopCm) < 18.0)
        {
            Frame.GridTopCm = float(TopCm);
            Frame.Source = ENearSource::MatchedGrid;
        }
    }
    Tint = bCut ? TargetTint : FMath::Lerp(Tint, TargetTint, FMath::Clamp(DeltaSeconds * 5.0f, 0.0f, 1.0f));
    // Do not accumulate custom liquids into the vanilla biome smoothing history.
    Frame.Tint = Fluid ? Fluid->FluidTransmission : Tint;
    Frame.FluidOptics = Fluid ? 0x10000u | Fluid->FluidSettings : 0;
    const float Weight = 1.0f - FMath::SmoothStep(-35.0f, 35.0f, Frame.EyeSignedCm);
    ExposureWeight = bCut ? Weight : FMath::FInterpTo(ExposureWeight, Weight, DeltaSeconds, 6.0f);
    if (bCut || Frame.EyeSignedCm < -6.0f)
    {
        FilmSeconds = 0.0f;
        bFilmArmed = !bCut;
    }
    else if (bFilmArmed && Frame.EyeSignedCm > 8.0f)
    {
        FilmSeconds = FilmDuration;
        bFilmArmed = false;
    }
    FilmSeconds = FMath::Max(0.0f, FilmSeconds - DeltaSeconds);
    Frame.Film = CVarWaterP2Film.GetValueOnGameThread() != 0 ? FilmSeconds / FilmDuration : 0.0f;
    Frame.bActive = bEyeWet || Frame.bQueryNearPlane || Frame.Film > 0.0f || Frame.Debug > 0;
    LastEye = EyeCm;
    bHasCamera = true;
    Extension->SetFrame(MoveTemp(Frame));
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeGameplayDecodePQTest, "MinecraftUEViewer.HDR.GameplayDecodePQ",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::NonNullRHI | EAutomationTestFlags::EngineFilter)

bool FBridgeGameplayDecodePQTest::RunTest(const FString&)
{
    TestFalse(TEXT("New gameplay state has no post effects"), FGameplayViewEffects{}.HasPostTonemapEffects());
    TestFalse(TEXT("New sky state has no rainbow"), FBridgeHdrSkyEffects{}.IsActive());
    const FBridgeScreenEffects Frame;
    TestEqual(TEXT("No boss fog on a new frame"), Frame.Strengths.W, 0.f);
    TestTrue(TEXT("Empty fire and suffocation texture bounds"),
        Frame.FireUV == FVector4f::Zero() && Frame.SuffocateUV == FVector4f::Zero());

    // Exercise the production ScreenPassVS/DecodePQPS linkage and the viewport
    // offset, even on an SDR desktop. A 200 nit PQ patch is 2.5 in scRGB.
    const FIntPoint Size(6, 4);
    const FIntRect Region(1, 1, 5, 3);
    TArray<FFloat16Color> Pixels;
    ENQUEUE_RENDER_COMMAND(TestMinecraftGameplayDecodePQ)(
        [Size, Region, &Pixels](FRHICommandListImmediate& Cmd)
        {
            const auto Flags = TexCreate_ShaderResource | TexCreate_RenderTargetable;
            FTextureRHIRef Target = Cmd.CreateTexture(FRHITextureCreateDesc::Create2D(
                TEXT("Minecraft.TestGameplayLinear"), Size, PF_FloatRGBA).SetFlags(Flags));
            FRDGBuilder Graph(Cmd);
            FRDGTextureRef Output = RegisterExternalTexture(Graph, Target, TEXT("Minecraft.TestGameplayLinear"));
            FRDGTextureRef Input = Graph.CreateTexture(FRDGTextureDesc::Create2D(Size, PF_A2B10G10R10,
                FClearValueBinding::Black, Flags), TEXT("Minecraft.TestGameplayPQ"));
            AddClearRenderTargetPass(Graph, Input, FLinearColor::Black);
            AddClearRenderTargetPass(Graph, Input, FLinearColor(0.579133f, 0.579133f, 0.579133f, 1.f), Region);
            AddClearRenderTargetPass(Graph, Output, FLinearColor::Transparent);
            auto* Decode = Graph.AllocParameters<FGameplayDecodePQPS::FParameters>();
            Decode->SceneColor = Input;
            Decode->RenderTargets[0] = FRenderTargetBinding(Output, ERenderTargetLoadAction::ELoad);
            const FScreenPassTextureViewport Viewport(Size, Region);
            const FScreenPassViewInfo ViewInfo(GMaxRHIFeatureLevel);
            AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.TestGameplayDecodePQ"), ViewInfo,
                Viewport, Viewport, TShaderMapRef<FGameplayDecodePQPS>(GetGlobalShaderMap(GMaxRHIFeatureLevel)), Decode);
            Graph.Execute();
            Cmd.ReadSurfaceFloatData(Target, FIntRect(FIntPoint::ZeroValue, Size), Pixels, FReadSurfaceDataFlags(RCM_MinMax));
        });
    FlushRenderingCommands();
    if (!TestEqual(TEXT("PQ decode readback"), Pixels.Num(), Size.X * Size.Y)) return false;
    for (int32 Y = 0; Y < Size.Y; ++Y)
    for (int32 X = 0; X < Size.X; ++X)
    {
        const FLinearColor Expected = Region.Contains(FIntPoint(X, Y))
            ? FLinearColor(2.5f, 2.5f, 2.5f, 1.f) : FLinearColor::Transparent;
        const FLinearColor Pixel = Pixels[Y * Size.X + X].GetFloats();
        TestTrue(FString::Printf(TEXT("PQ decode (%d, %d), observed %s"), X, Y, *Pixel.ToString()),
            Pixel.Equals(Expected, 0.025f));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterCurveOpticsTest, "MinecraftUEViewer.Water.CurveOptics",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterCurveOpticsTest::RunTest(const FString&)
{
    FNearTriangleBudget Budget;
    FOpticsFrame Frame;
    TestNull(TEXT("Reject distant geometry"), Budget.Acquire(Frame, 10001.0f));
    for (int32 I = MaxTriangles * 3 - 1; I >= 0; --I)
    {
        FNearTriangle* Slot = Budget.Acquire(Frame, float(I));
        if (!TestNotNull(TEXT("Always accept a nearer candidate"), Slot)) return false;
        Slot->A = FVector4f(float(I));
    }
    TestNull(TEXT("Farther candidates cannot displace the eye interface"), Budget.Acquire(Frame, float(MaxTriangles)));
    TestEqual(TEXT("No extra shader slots"), Frame.Triangles.Num(), MaxTriangles);
    TSet<int32> Retained;
    for (const auto& T : Frame.Triangles) Retained.Add(int32(T.A.X));
    for (int32 I = 0; I < MaxTriangles; ++I)
        TestTrue(TEXT("Late nearest triangles remain available to P2"), Retained.Contains(I));

    McTerrain::FLayerData Source;
    const FVector3f Offset(1600, -3200, 9600);
    const FVector3f A(100, -1600, 87.5f), B(100, -1500, 87.5f), C(200, -1500, 75), D(200, -1600, 75);
    Source.Positions = {A + Offset, B + Offset, C + Offset, D + Offset,
        A + Offset, D + Offset, C + Offset, B + Offset};
    Source.Colors = {FColor::Red, FColor::White, FColor::White, FColor::Blue,
        FColor::Red, FColor::Blue, FColor::White, FColor::White};
    Source.WetFaces = {{0, {}}, {1, {}}};
    TArray<FBridgeWaterTintEdge> Edges;
    AppendWaterSourceEdges(Edges, FIntVector(12, 4, -3), Offset, Source);
    if (!TestEqual(TEXT("The reversed underside contributes no duplicate edge"), Edges.Num(), 1)) return false;
    TestEqual(TEXT("The seam spans the original block"), Edges[0].Corner, FIntPoint(208, -47));
    TestEqual(TEXT("Preserve the source slope"), Edges[0].Top, FVector2f(0.875f, 0.75f));
    TestEqual(TEXT("Preserve both source colors"), Edges[0].First, FColor::Red);
    TestEqual(TEXT("Preserve the far color"), Edges[0].Last, FColor::Blue);
    return true;
}
#endif
