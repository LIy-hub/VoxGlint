#include "BridgeRasterFloodfill.h"

#include "DataDrivenShaderPlatformInfo.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "GlobalShader.h"
#include "Math/Float16.h"
#include "Misc/App.h"
#include "PixelFormat.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGlobals.h"
#include "RHIStaticStates.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "ShaderParameterStruct.h"
#include "SystemTextures.h"
#include "TextureResource.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace
{
    constexpr int32 MaxSectionUploadsPerFrame = 64;
    constexpr float DefaultFalloffMul = 0.985f;
    constexpr float DefaultFalloffSub = 0.052f;
    constexpr uint32 HeaderFlagResetFlood = 1u << 0;
    constexpr uint32 HeaderFlagEmptyClear = 1u << 1;

    DECLARE_GPU_STAT_NAMED(McRasterFloodfill, TEXT("Minecraft Raster Floodfill"));

    struct FUploadSectionHeader
    {
        int32 OriginX = 0;
        int32 OriginY = 0;
        int32 OriginZ = 0;
        uint32 PackedFlags = 0; // bit 0: ResetFloodfill, bit 1: EmptyClear, bits 8..31: DataIndex
    };
    static_assert(sizeof(FUploadSectionHeader) == 16);

    struct FPackedHalf4
    {
        uint32 Low = 0;
        uint32 High = 0;
    };
    static_assert(sizeof(FPackedHalf4) == 8);

    FORCEINLINE FPackedHalf4 PackHalf4(const FVector4f& V)
    {
        const float X = FMath::IsFinite(V.X) ? V.X : 0.0f;
        const float Y = FMath::IsFinite(V.Y) ? V.Y : 0.0f;
        const float Z = FMath::IsFinite(V.Z) ? V.Z : 0.0f;
        const float W = FMath::IsFinite(V.W) ? V.W : 0.0f;
        const uint32 R = uint32(FFloat16(X).Encoded);
        const uint32 G = uint32(FFloat16(Y).Encoded);
        const uint32 B = uint32(FFloat16(Z).Encoded);
        const uint32 A = uint32(FFloat16(W).Encoded);
        return {R | (G << 16u), B | (A << 16u)};
    }

    struct FUploadBatch
    {
        TArray<FUploadSectionHeader> Headers;
        TArray<uint32> OcclusionWords;
        TArray<FPackedHalf4> TransmissionHalf4;
        TArray<FPackedHalf4> EmissionHalf4;
        TArray<uint32> SurfaceColors;
        TArray<uint32> SurfaceUVs;

        bool IsEmpty() const { return Headers.IsEmpty(); }
    };

    struct FPendingWindowOp
    {
        FIntVector OldMin = FIntVector::ZeroValue;
        FIntVector NewMin = FIntVector::ZeroValue;
        int32 VolumeSize = 128;
        bool bFullClear = false;
        FUploadBatch Batch;
    };

    struct FFloodfillRenderFrame
    {
        bool bActive = false;
        bool bBounceEnabled = true;
        int32 VolumeSize = 128;
        int32 StepsThisFrame = 2;
        int32 BounceStepsThisFrame = 2;
        int32 Dimension = 0;
        float FloodfillGain = 1.0f;
        float KeyVisibility = 1.0f;
        FVector3f KeyLightDirMC = FVector3f(0.0f, 1.0f, 0.0f);
        float KeyLightStrength = 0.0f;
        FVector3f KeyLightColor = FVector3f(1.0f, 0.96f, 0.90f);
        float ColorStrength = 1.0f;
        float BlockLightScale = 1.0f;
        FIntVector WindowMinBlocks = FIntVector::ZeroValue;
        FTextureRHIRef BlockAtlasRHI;
    };

    // These are all non-texture inputs to InjectSurfaceBounceCS. Volume
    // writes and reallocations are tracked separately on the render thread.
    struct FBounceInputs
    {
        FIntVector Origin;
        int32 Size, Dimension;
        FVector3f Direction, Color;
        float Visibility, Strength, ColorStrength, BlockScale, Gain;

        bool operator==(const FBounceInputs&) const = default;
    };

    class FFloodfillClearCS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FFloodfillClearCS);
        SHADER_USE_PARAMETER_STRUCT(FFloodfillClearCS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER(FIntVector, NewWindowMinBlocks)
            SHADER_PARAMETER(FIntVector, OldWindowMinBlocks)
            SHADER_PARAMETER(int32, VolumeSize)
            SHADER_PARAMETER(uint32, FullClear)
            SHADER_PARAMETER(uint32, bHasBounce)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<uint>, OutOcclusion)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutTransmission)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutEmission)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutFloodfillA)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutFloodfillB)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutAlbedo)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutBounceA)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutBounceB)
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    class FFloodfillUploadCS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FFloodfillUploadCS);
        SHADER_USE_PARAMETER_STRUCT(FFloodfillUploadCS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER(FIntVector, WindowMinBlocks)
            SHADER_PARAMETER(int32, VolumeSize)
            SHADER_PARAMETER(uint32, SectionCount)
            SHADER_PARAMETER(uint32, bHasBlockAtlas)
            SHADER_PARAMETER(uint32, bHasBounce)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, BlockAtlas)
            SHADER_PARAMETER_SAMPLER(SamplerState, BlockAtlasSampler)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FSectionUploadHeader>, SectionHeaders)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, UploadOcclusion)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint2>, UploadTransmission)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint2>, UploadEmission)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, UploadSurfaceColor)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, UploadSurfaceUV)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<uint>, OutOcclusion)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutTransmission)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutEmission)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutFloodfill)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutAlbedo)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutBounce)
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    class FFloodfillStepCS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FFloodfillStepCS);
        SHADER_USE_PARAMETER_STRUCT(FFloodfillStepCS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER(FIntVector, WindowMinBlocks)
            SHADER_PARAMETER(int32, VolumeSize)
            SHADER_PARAMETER(float, FalloffMul)
            SHADER_PARAMETER(float, FalloffSub)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<uint>, InOcclusion)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, InTransmission)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, InEmission)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, InFloodfill)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutFloodfill)
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    class FInjectSurfaceBounceCS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FInjectSurfaceBounceCS);
        SHADER_USE_PARAMETER_STRUCT(FInjectSurfaceBounceCS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER(FIntVector, WindowMinBlocks)
            SHADER_PARAMETER(int32, VolumeSize)
            SHADER_PARAMETER(uint32, Dimension)
            SHADER_PARAMETER(float, KeyVisibility)
            SHADER_PARAMETER(FVector3f, KeyLightDirMC)
            SHADER_PARAMETER(float, KeyLightStrength)
            SHADER_PARAMETER(FVector3f, KeyLightColor)
            SHADER_PARAMETER(float, ColorStrength)
            SHADER_PARAMETER(float, BlockLightScale)
            SHADER_PARAMETER(float, FloodfillGain)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<uint>, InOcclusion)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, InTransmission)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, InAlbedo)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, InFloodfill)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutBounceDirect)
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    class FBounceStepCS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FBounceStepCS);
        SHADER_USE_PARAMETER_STRUCT(FBounceStepCS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER(FIntVector, WindowMinBlocks)
            SHADER_PARAMETER(int32, VolumeSize)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<uint>, InOcclusion)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, InTransmission)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, InBounceDirect)
            SHADER_PARAMETER_RDG_TEXTURE(Texture3D<float4>, InBounce)
            SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<float4>, OutBounce)
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FFloodfillClearCS, "/MinecraftUEViewer/Private/McRasterFloodfill.usf", "ClearVolumeCS", SF_Compute);
    IMPLEMENT_GLOBAL_SHADER(FFloodfillUploadCS, "/MinecraftUEViewer/Private/McRasterFloodfill.usf", "UploadSectionsCS", SF_Compute);
    IMPLEMENT_GLOBAL_SHADER(FFloodfillStepCS, "/MinecraftUEViewer/Private/McRasterFloodfill.usf", "FloodfillStepCS", SF_Compute);
    IMPLEMENT_GLOBAL_SHADER(FInjectSurfaceBounceCS, "/MinecraftUEViewer/Private/McRasterFloodfill.usf", "InjectSurfaceBounceCS", SF_Compute);
    IMPLEMENT_GLOBAL_SHADER(FBounceStepCS, "/MinecraftUEViewer/Private/McRasterFloodfill.usf", "BounceStepCS", SF_Compute);

    FRDGTextureRef CreateVolumeTexture(FRDGBuilder& Graph, const TCHAR* Name, int32 VolumeSize, EPixelFormat Format)
    {
        const FRDGTextureDesc Desc = FRDGTextureDesc::Create3D(
            FIntVector(VolumeSize, VolumeSize, VolumeSize),
            Format,
            FClearValueBinding::None,
            TexCreate_ShaderResource | TexCreate_UAV);
        return Graph.CreateTexture(Desc, Name);
    }

    FVector3f ToLinearSRGB(const FColor& Color)
    {
        const FLinearColor Linear = FLinearColor::FromSRGBColor(Color);
        return FVector3f(
            FMath::Max(Linear.R, 0.0f),
            FMath::Max(Linear.G, 0.0f),
            FMath::Max(Linear.B, 0.0f));
    }

    FVector3f SqrtColor(const FVector3f& Linear)
    {
        return FVector3f(
            FMath::Sqrt(FMath::Max(Linear.X, 0.0f)),
            FMath::Sqrt(FMath::Max(Linear.Y, 0.0f)),
            FMath::Sqrt(FMath::Max(Linear.Z, 0.0f)));
    }
}

class FBridgeRasterFloodfill::FView final : public FWorldSceneViewExtension
{
public:
    FView(const FAutoRegister& AutoReg, UWorld* World, TSharedRef<BridgeRaster::FSharedRenderState> InSharedState)
        : FWorldSceneViewExtension(AutoReg, World)
        , SharedState(MoveTemp(InSharedState))
    {
    }

    void PushFrame(const FFloodfillRenderFrame& Frame, TOptional<FPendingWindowOp>&& Op)
    {
        const bool bPrevActive = bGameActive;
        bGameActive = Frame.bActive;

        if (!Frame.bActive)
        {
            if (bPrevActive)
            {
                ENQUEUE_RENDER_COMMAND(MinecraftRasterFloodfillDeactivate)(
                    [Self = StaticCastSharedRef<FView>(AsShared())](FRHICommandListImmediate&)
                    {
                        Self->ReleaseRenderTargets();
                    });
            }
            return;
        }

        ENQUEUE_RENDER_COMMAND(MinecraftRasterFloodfillUpdate)(
            [Self = StaticCastSharedRef<FView>(AsShared()), Frame, Op = MoveTemp(Op)](FRHICommandListImmediate&) mutable
            {
                Self->RenderFrame = Frame;
                if (Op.IsSet())
                {
                    if (Op->bFullClear)
                    {
                        Self->PendingOps.Reset();
                    }
                    Self->PendingOps.Add(MoveTemp(*Op));
                }
            });
    }

    void EnqueueRelease(bool bClearPending)
    {
        bGameActive = false;
        ENQUEUE_RENDER_COMMAND(MinecraftRasterFloodfillRelease)(
            [Self = StaticCastSharedRef<FView>(AsShared()), bClearPending](FRHICommandListImmediate&)
            {
                Self->ReleaseRenderTargets();
                if (bClearPending)
                {
                    Self->PendingOps.Reset();
                }
            });
    }

    virtual bool IsActiveThisFrame_Internal(const FSceneViewExtensionContext& Context) const override
    {
        return bGameActive && FWorldSceneViewExtension::IsActiveThisFrame_Internal(Context);
    }

    virtual int32 GetPriority() const override { return 12; }
    virtual void SetupViewFamily(FSceneViewFamily&) override {}
    virtual void SetupView(FSceneViewFamily&, FSceneView&) override {}
    virtual void BeginRenderViewFamily(FSceneViewFamily&) override {}

    virtual void PreRenderViewFamily_RenderThread(FRDGBuilder& Graph, FSceneViewFamily& Family) override
    {
        if (!RenderFrame.bActive)
        {
            return;
        }

        bool bHasEligibleView = false;
        for (const FSceneView* SceneView : Family.Views)
        {
            if (SceneView && BridgeRaster::IsEligibleRasterView(*SceneView))
            {
                bHasEligibleView = true;
                break;
            }
        }
        if (!bHasEligibleView)
        {
            return;
        }

        SharedState->BeginFrame(Graph);

        const int32 VolumeSize = BridgeRasterFloodfillMath::ClampVolumeSize(RenderFrame.VolumeSize);
        if (!GPixelFormats[PF_R8_UINT].Supported || !GPixelFormats[PF_FloatRGBA].Supported)
        {
            return;
        }

        const bool bWantBounce = RenderFrame.bBounceEnabled && GPixelFormats[PF_R8G8B8A8].Supported;
        if (!bWantBounce && (AlbedoRT.IsValid() || BounceDirectRT.IsValid() || BounceRT[0].IsValid() || BounceRT[1].IsValid()))
        {
            AlbedoRT.SafeRelease();
            BounceDirectRT.SafeRelease();
            BounceRT[0].SafeRelease();
            BounceRT[1].SafeRelease();
            CurrentBounceIndex = 0;
        }

        const bool bSizeMismatch = AllocatedVolumeSize != VolumeSize;
        const bool bNeedsCreate = bSizeMismatch ||
                                  !OcclusionRT.IsValid() ||
                                  !TransmissionRT.IsValid() ||
                                  !EmissionRT.IsValid() ||
                                  !FloodfillRT[0].IsValid() ||
                                  !FloodfillRT[1].IsValid();
        const bool bNeedsCreateBounce = bWantBounce && (bNeedsCreate ||
                                  !AlbedoRT.IsValid() ||
                                  !BounceDirectRT.IsValid() ||
                                  !BounceRT[0].IsValid() ||
                                  !BounceRT[1].IsValid());

        FRDGTextureRef OcclusionRDG = nullptr;
        FRDGTextureRef TransmissionRDG = nullptr;
        FRDGTextureRef EmissionRDG = nullptr;
        FRDGTextureRef FloodRDG[2] = {nullptr, nullptr};
        FRDGTextureRef AlbedoRDG = nullptr;
        FRDGTextureRef BounceDirectRDG = nullptr;
        FRDGTextureRef BounceRDG[2] = {nullptr, nullptr};

        if (bNeedsCreate)
        {
            OcclusionRDG = CreateVolumeTexture(Graph, TEXT("McRaster.FloodfillOcclusion"), VolumeSize, PF_R8_UINT);
            TransmissionRDG = CreateVolumeTexture(Graph, TEXT("McRaster.FloodfillTransmission"), VolumeSize, PF_FloatRGBA);
            EmissionRDG = CreateVolumeTexture(Graph, TEXT("McRaster.FloodfillEmission"), VolumeSize, PF_FloatRGBA);
            FloodRDG[0] = CreateVolumeTexture(Graph, TEXT("McRaster.FloodfillA"), VolumeSize, PF_FloatRGBA);
            FloodRDG[1] = CreateVolumeTexture(Graph, TEXT("McRaster.FloodfillB"), VolumeSize, PF_FloatRGBA);
            AllocatedVolumeSize = VolumeSize;
            CurrentBufferIndex = 0;
        }
        else
        {
            OcclusionRDG = Graph.RegisterExternalTexture(OcclusionRT);
            TransmissionRDG = Graph.RegisterExternalTexture(TransmissionRT);
            EmissionRDG = Graph.RegisterExternalTexture(EmissionRT);
            FloodRDG[0] = Graph.RegisterExternalTexture(FloodfillRT[0]);
            FloodRDG[1] = Graph.RegisterExternalTexture(FloodfillRT[1]);
        }

        if (bWantBounce)
        {
            if (bNeedsCreateBounce)
            {
                AlbedoRDG = CreateVolumeTexture(Graph, TEXT("McRaster.VoxelAlbedo"), VolumeSize, PF_R8G8B8A8);
                BounceDirectRDG = CreateVolumeTexture(Graph, TEXT("McRaster.BounceDirect"), VolumeSize, PF_FloatRGBA);
                BounceRDG[0] = CreateVolumeTexture(Graph, TEXT("McRaster.BounceA"), VolumeSize, PF_FloatRGBA);
                BounceRDG[1] = CreateVolumeTexture(Graph, TEXT("McRaster.BounceB"), VolumeSize, PF_FloatRGBA);
                CurrentBounceIndex = 0;
            }
            else
            {
                AlbedoRDG = Graph.RegisterExternalTexture(AlbedoRT);
                BounceDirectRDG = Graph.RegisterExternalTexture(BounceDirectRT);
                BounceRDG[0] = Graph.RegisterExternalTexture(BounceRT[0]);
                BounceRDG[1] = Graph.RegisterExternalTexture(BounceRT[1]);
            }
        }
        else
        {
            AlbedoRDG = CreateVolumeTexture(Graph, TEXT("McRaster.DummyAlbedo"), 1, PF_R8G8B8A8);
            BounceRDG[0] = CreateVolumeTexture(Graph, TEXT("McRaster.DummyBounceA"), 1, PF_FloatRGBA);
            BounceRDG[1] = CreateVolumeTexture(Graph, TEXT("McRaster.DummyBounceB"), 1, PF_FloatRGBA);
        }

        FGlobalShaderMap* Shaders = GetGlobalShaderMap(Family.GetShaderPlatform());
        RDG_EVENT_SCOPE_STAT(Graph, McRasterFloodfill, "Minecraft.Raster.Floodfill");

        const FIntVector VolumeGroups = FIntVector(VolumeSize / 8, VolumeSize / 8, VolumeSize / 8);

        auto DispatchClear = [&](const FIntVector& OldMin, const FIntVector& NewMin, bool bFullClear)
        {
            auto* Params = Graph.AllocParameters<FFloodfillClearCS::FParameters>();
            Params->NewWindowMinBlocks = NewMin;
            Params->OldWindowMinBlocks = OldMin;
            Params->VolumeSize = VolumeSize;
            Params->FullClear = bFullClear ? 1u : 0u;
            Params->bHasBounce = bWantBounce ? 1u : 0u;
            Params->OutOcclusion = Graph.CreateUAV(FRDGTextureUAVDesc(OcclusionRDG, 0));
            Params->OutTransmission = Graph.CreateUAV(FRDGTextureUAVDesc(TransmissionRDG, 0));
            Params->OutEmission = Graph.CreateUAV(FRDGTextureUAVDesc(EmissionRDG, 0));
            Params->OutFloodfillA = Graph.CreateUAV(FRDGTextureUAVDesc(FloodRDG[0], 0));
            Params->OutFloodfillB = Graph.CreateUAV(FRDGTextureUAVDesc(FloodRDG[1], 0));
            Params->OutAlbedo = Graph.CreateUAV(FRDGTextureUAVDesc(AlbedoRDG, 0));
            Params->OutBounceA = Graph.CreateUAV(FRDGTextureUAVDesc(BounceRDG[0], 0));
            Params->OutBounceB = Graph.CreateUAV(FRDGTextureUAVDesc(BounceRDG[1], 0));
            FComputeShaderUtils::AddPass(
                Graph,
                RDG_EVENT_NAME("McRaster.FloodfillClear(%s)", bFullClear ? TEXT("Full") : TEXT("Slide")),
                TShaderMapRef<FFloodfillClearCS>(Shaders),
                Params,
                VolumeGroups);
        };

        if ((bNeedsCreate || bNeedsCreateBounce) && (PendingOps.IsEmpty() || !PendingOps[0].bFullClear))
        {
            DispatchClear(RenderFrame.WindowMinBlocks, RenderFrame.WindowMinBlocks, true);
        }

        FRDGTextureRef BlockAtlasRDG = GSystemTextures.GetWhiteDummy(Graph);
        bool bHasBlockAtlas = false;
        if (bWantBounce && RenderFrame.BlockAtlasRHI.IsValid())
        {
            BlockAtlasRDG = RegisterExternalTexture(Graph, RenderFrame.BlockAtlasRHI, TEXT("McRaster.BlockAtlas"));
            bHasBlockAtlas = true;
        }

        for (FPendingWindowOp& Op : PendingOps)
        {
            if (Op.VolumeSize != VolumeSize)
            {
                continue;
            }

            if (Op.bFullClear)
            {
                DispatchClear(Op.OldMin, Op.NewMin, true);
                CurrentBufferIndex = 0;
                CurrentBounceIndex = 0;
            }
            else if (Op.OldMin != Op.NewMin)
            {
                DispatchClear(Op.OldMin, Op.NewMin, false);
            }

            if (!Op.Batch.IsEmpty())
            {
                if (Op.Batch.OcclusionWords.IsEmpty())
                {
                    Op.Batch.OcclusionWords.Add(0u);
                }
                if (Op.Batch.TransmissionHalf4.IsEmpty())
                {
                    Op.Batch.TransmissionHalf4.Add(PackHalf4(FVector4f(1.0f, 1.0f, 1.0f, 0.0f)));
                }
                if (Op.Batch.EmissionHalf4.IsEmpty())
                {
                    Op.Batch.EmissionHalf4.Add(PackHalf4(FVector4f(0.0f, 0.0f, 0.0f, 0.0f)));
                }
                if (Op.Batch.SurfaceColors.IsEmpty())
                {
                    Op.Batch.SurfaceColors.Add(0u);
                }
                if (Op.Batch.SurfaceUVs.IsEmpty())
                {
                    Op.Batch.SurfaceUVs.Add(0u);
                }

                const int32 SectionCount = Op.Batch.Headers.Num();
                auto* Params = Graph.AllocParameters<FFloodfillUploadCS::FParameters>();
                Params->WindowMinBlocks = Op.NewMin;
                Params->VolumeSize = VolumeSize;
                Params->SectionCount = uint32(SectionCount);
                Params->bHasBlockAtlas = bHasBlockAtlas ? 1u : 0u;
                Params->bHasBounce = bWantBounce ? 1u : 0u;
                Params->BlockAtlas = BlockAtlasRDG;
                Params->BlockAtlasSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
                Params->SectionHeaders = Graph.CreateSRV(CreateStructuredBuffer(
                    Graph,
                    TEXT("McRaster.FloodfillSectionHeaders"),
                    MakeConstArrayView(Op.Batch.Headers)));
                Params->UploadOcclusion = Graph.CreateSRV(CreateStructuredBuffer(
                    Graph,
                    TEXT("McRaster.FloodfillUploadOcclusion"),
                    MakeConstArrayView(Op.Batch.OcclusionWords)));
                Params->UploadTransmission = Graph.CreateSRV(CreateStructuredBuffer(
                    Graph,
                    TEXT("McRaster.FloodfillUploadTransmission"),
                    MakeConstArrayView(Op.Batch.TransmissionHalf4)));
                Params->UploadEmission = Graph.CreateSRV(CreateStructuredBuffer(
                    Graph,
                    TEXT("McRaster.FloodfillUploadEmission"),
                    MakeConstArrayView(Op.Batch.EmissionHalf4)));
                Params->UploadSurfaceColor = Graph.CreateSRV(CreateStructuredBuffer(
                    Graph,
                    TEXT("McRaster.FloodfillUploadSurfaceColor"),
                    MakeConstArrayView(Op.Batch.SurfaceColors)));
                Params->UploadSurfaceUV = Graph.CreateSRV(CreateStructuredBuffer(
                    Graph,
                    TEXT("McRaster.FloodfillUploadSurfaceUV"),
                    MakeConstArrayView(Op.Batch.SurfaceUVs)));
                Params->OutOcclusion = Graph.CreateUAV(FRDGTextureUAVDesc(OcclusionRDG, 0));
                Params->OutTransmission = Graph.CreateUAV(FRDGTextureUAVDesc(TransmissionRDG, 0));
                Params->OutEmission = Graph.CreateUAV(FRDGTextureUAVDesc(EmissionRDG, 0));
                Params->OutFloodfill = Graph.CreateUAV(FRDGTextureUAVDesc(FloodRDG[CurrentBufferIndex], 0));
                Params->OutAlbedo = Graph.CreateUAV(FRDGTextureUAVDesc(AlbedoRDG, 0));
                Params->OutBounce = Graph.CreateUAV(FRDGTextureUAVDesc(BounceRDG[CurrentBounceIndex], 0));

                // Each 16^3 section maps cleanly to 2x2x2 threadgroups of [numthreads(8,8,8)].
                FComputeShaderUtils::AddPass(
                    Graph,
                    RDG_EVENT_NAME("McRaster.FloodfillUpload(%d)", SectionCount),
                    TShaderMapRef<FFloodfillUploadCS>(Shaders),
                    Params,
                    FIntVector(SectionCount * 2, 2, 2));
            }
        }
        int32 Steps = FMath::Clamp(RenderFrame.StepsThisFrame, 0, 8);
#if PLATFORM_MAC
        // Count actual render dispatches, not game ticks. Upload, slide and
        // clear all invalidate the retained field. Emission is <= 1 and each
        // hop loses at least 0.052, so allow two full propagation distances.
        if (bNeedsCreate || bNeedsCreateBounce || !PendingOps.IsEmpty()) RemainingLightSteps = 40;
        Steps = FMath::Min(Steps, RemainingLightSteps);
        RemainingLightSteps -= Steps;
#endif
        if (!bWantBounce || bNeedsCreateBounce || !PendingOps.IsEmpty() || Steps != 0)
            LastInjection.Reset();
        PendingOps.Reset();

        int32 ReadIdx = CurrentBufferIndex;
        for (int32 Step = 0; Step < Steps; ++Step)
        {
            const int32 WriteIdx = 1 - ReadIdx;
            auto* Params = Graph.AllocParameters<FFloodfillStepCS::FParameters>();
            Params->WindowMinBlocks = RenderFrame.WindowMinBlocks;
            Params->VolumeSize = VolumeSize;
            Params->FalloffMul = DefaultFalloffMul;
            Params->FalloffSub = DefaultFalloffSub;
            Params->InOcclusion = OcclusionRDG;
            Params->InTransmission = TransmissionRDG;
            Params->InEmission = EmissionRDG;
            Params->InFloodfill = FloodRDG[ReadIdx];
            Params->OutFloodfill = Graph.CreateUAV(FRDGTextureUAVDesc(FloodRDG[WriteIdx], 0));
            FComputeShaderUtils::AddPass(
                Graph,
                RDG_EVENT_NAME("McRaster.FloodfillStep(%d)", Step),
                TShaderMapRef<FFloodfillStepCS>(Shaders),
                Params,
                VolumeGroups);
            ReadIdx = WriteIdx;
        }
        CurrentBufferIndex = ReadIdx;

        if (bWantBounce)
        {
            const FBounceInputs Inputs{RenderFrame.WindowMinBlocks, VolumeSize, RenderFrame.Dimension,
                RenderFrame.KeyLightDirMC, RenderFrame.KeyLightColor, RenderFrame.KeyVisibility,
                RenderFrame.KeyLightStrength, RenderFrame.ColorStrength, RenderFrame.BlockLightScale, RenderFrame.FloodfillGain};
            // BounceDirectRT survives extraction. Reuse only for identical
            // inputs, and keep running every iteration of the bounce solver.
            if (!LastInjection.IsSet() || !(LastInjection.GetValue() == Inputs))
            {
                LastInjection = Inputs;
                auto* InjectParams = Graph.AllocParameters<FInjectSurfaceBounceCS::FParameters>();
                InjectParams->WindowMinBlocks = RenderFrame.WindowMinBlocks;
                InjectParams->VolumeSize = VolumeSize;
                InjectParams->Dimension = uint32(FMath::Clamp(RenderFrame.Dimension, 0, 3));
                InjectParams->KeyVisibility = RenderFrame.KeyVisibility;
                InjectParams->KeyLightDirMC = RenderFrame.KeyLightDirMC;
                InjectParams->KeyLightStrength = FMath::Max(0.0f, RenderFrame.KeyLightStrength);
                InjectParams->KeyLightColor = RenderFrame.KeyLightColor;
                InjectParams->ColorStrength = FMath::Clamp(RenderFrame.ColorStrength, 0.0f, 2.5f);
                InjectParams->BlockLightScale = FMath::Max(0.0f, RenderFrame.BlockLightScale);
                InjectParams->FloodfillGain = FMath::Max(0.0f, RenderFrame.FloodfillGain);
                InjectParams->InOcclusion = OcclusionRDG;
                InjectParams->InTransmission = TransmissionRDG;
                InjectParams->InAlbedo = AlbedoRDG;
                InjectParams->InFloodfill = FloodRDG[CurrentBufferIndex];
                InjectParams->OutBounceDirect = Graph.CreateUAV(FRDGTextureUAVDesc(BounceDirectRDG, 0));
                FComputeShaderUtils::AddPass(
                    Graph,
                    RDG_EVENT_NAME("McRaster.InjectSurfaceBounce"),
                    TShaderMapRef<FInjectSurfaceBounceCS>(Shaders),
                    InjectParams,
                    VolumeGroups);
            }

            int32 BounceRead = CurrentBounceIndex;
            const int32 BounceSteps = FMath::Clamp(RenderFrame.BounceStepsThisFrame, 1, 8);
            for (int32 Step = 0; Step < BounceSteps; ++Step)
            {
                const int32 BounceWrite = 1 - BounceRead;
                auto* BounceParams = Graph.AllocParameters<FBounceStepCS::FParameters>();
                BounceParams->WindowMinBlocks = RenderFrame.WindowMinBlocks;
                BounceParams->VolumeSize = VolumeSize;
                BounceParams->InOcclusion = OcclusionRDG;
                BounceParams->InTransmission = TransmissionRDG;
                BounceParams->InBounceDirect = BounceDirectRDG;
                BounceParams->InBounce = BounceRDG[BounceRead];
                BounceParams->OutBounce = Graph.CreateUAV(FRDGTextureUAVDesc(BounceRDG[BounceWrite], 0));
                FComputeShaderUtils::AddPass(
                    Graph,
                    RDG_EVENT_NAME("McRaster.BounceStep(%d)", Step),
                    TShaderMapRef<FBounceStepCS>(Shaders),
                    BounceParams,
                    VolumeGroups);
                BounceRead = BounceWrite;
            }
            CurrentBounceIndex = BounceRead;

            Graph.QueueTextureExtraction(AlbedoRDG, &AlbedoRT);
            Graph.QueueTextureExtraction(BounceDirectRDG, &BounceDirectRT);
            Graph.QueueTextureExtraction(BounceRDG[0], &BounceRT[0]);
            Graph.QueueTextureExtraction(BounceRDG[1], &BounceRT[1]);
        }

        Graph.QueueTextureExtraction(OcclusionRDG, &OcclusionRT);
        Graph.QueueTextureExtraction(TransmissionRDG, &TransmissionRT);
        Graph.QueueTextureExtraction(EmissionRDG, &EmissionRT);
        Graph.QueueTextureExtraction(FloodRDG[0], &FloodfillRT[0]);
        Graph.QueueTextureExtraction(FloodRDG[1], &FloodfillRT[1]);

        SharedState->FloodfillRDG = FloodRDG[CurrentBufferIndex];
        SharedState->BounceRDG = bWantBounce ? BounceRDG[CurrentBounceIndex] : nullptr;
        SharedState->OcclusionRDG = OcclusionRDG;
        SharedState->TransmissionRDG = TransmissionRDG;
        SharedState->WindowMinBlocks = RenderFrame.WindowMinBlocks;
        SharedState->RingWrap = BridgeRasterFloodfillMath::WorldToRing(RenderFrame.WindowMinBlocks, VolumeSize);
        SharedState->VolumeSize = VolumeSize;
        SharedState->FloodfillGain = RenderFrame.FloodfillGain;
        SharedState->FadeStartBlocks = (VolumeSize <= 64) ? 22.0f : 48.0f;
        SharedState->FadeEndBlocks = (VolumeSize <= 64) ? 30.0f : 60.0f;
        SharedState->bFloodfillValid = true;
        SharedState->bBounceValid = bWantBounce;
    }

private:
    void ReleaseRenderTargets()
    {
        RenderFrame = {};
        PendingOps.Reset();
        OcclusionRT.SafeRelease();
        TransmissionRT.SafeRelease();
        EmissionRT.SafeRelease();
        FloodfillRT[0].SafeRelease();
        FloodfillRT[1].SafeRelease();
        AlbedoRT.SafeRelease();
        BounceDirectRT.SafeRelease();
        LastInjection.Reset();
        BounceRT[0].SafeRelease();
        BounceRT[1].SafeRelease();
        AllocatedVolumeSize = 0;
        CurrentBufferIndex = 0;
        CurrentBounceIndex = 0;
        SharedState->ResetAll();
    }

    TSharedRef<BridgeRaster::FSharedRenderState> SharedState;
    bool bGameActive = false;
    FFloodfillRenderFrame RenderFrame;
    TArray<FPendingWindowOp> PendingOps;

    TRefCountPtr<IPooledRenderTarget> OcclusionRT;
    TRefCountPtr<IPooledRenderTarget> TransmissionRT;
    TRefCountPtr<IPooledRenderTarget> EmissionRT;
    TRefCountPtr<IPooledRenderTarget> FloodfillRT[2];
    TRefCountPtr<IPooledRenderTarget> AlbedoRT;
    TRefCountPtr<IPooledRenderTarget> BounceDirectRT;
    TOptional<FBounceInputs> LastInjection;
    TRefCountPtr<IPooledRenderTarget> BounceRT[2];
    int32 AllocatedVolumeSize = 0;
    int32 CurrentBufferIndex = 0;
    int32 CurrentBounceIndex = 0;
#if PLATFORM_MAC
    int32 RemainingLightSteps = 0;
#endif
};

FBridgeRasterFloodfill::FBridgeRasterFloodfill(UWorld* World, TSharedRef<BridgeRaster::FSharedRenderState> InSharedState)
    : SharedState(MoveTemp(InSharedState))
{
    if (World && FApp::CanEverRender() && GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5)
    {
        View = FSceneViewExtensions::NewExtension<FView>(World, SharedState);
    }
}

FBridgeRasterFloodfill::~FBridgeRasterFloodfill()
{
    if (View)
    {
        View->EnqueueRelease(true);
        View.Reset();
    }
}

void FBridgeRasterFloodfill::BuildGlassCells(
    TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes,
    TArray<FSparseGlassCell>& OutGlass)
{
    OutGlass.Reset();
    if (GlassVolumes.IsEmpty())
    {
        return;
    }

    // Aggregate glass boxes per voxel. Using the maximum single-box traversal thickness avoids
    // double-attenuating intersecting cross-shaped glass panes while keeping full blocks at 1.0.
    // Thin stained-glass panes (2/16 = 0.125 blocks) share reference_thickness=1.0 with full cubes,
    // so lift thin panes to >= 0.82 effective reference depth to preserve vivid stained-glass tinting.
    struct FGlassAccum
    {
        float MaxPath = 0.0f;
        FVector3f MinTransmission = FVector3f(1.0f, 1.0f, 1.0f);
        bool bHasOpaque = false;
    };
    TMap<uint16, FGlassAccum> GlassByCell;
    GlassByCell.Reserve(GlassVolumes.Num());

    for (const FBridgeGlassLighting::FSectionGlassVolume& Volume : GlassVolumes)
    {
        if (Volume.Extinction.IsNearlyZero(1.e-6f))
        {
            continue;
        }
        // Invert BridgeGlassLighting's UE-axis block coordinates: UE=(+MC.Z, -MC.X, +MC.Y).
        const FVector3f MCMin(-Volume.MaxUE.Y, Volume.MinUE.Z, Volume.MinUE.X);
        const FVector3f MCMax(-Volume.MinUE.Y, Volume.MaxUE.Z, Volume.MaxUE.X);
        const int32 X0 = FMath::Max(0, FMath::FloorToInt32(MCMin.X + 1.e-4f));
        const int32 Y0 = FMath::Max(0, FMath::FloorToInt32(MCMin.Y + 1.e-4f));
        const int32 Z0 = FMath::Max(0, FMath::FloorToInt32(MCMin.Z + 1.e-4f));
        const int32 X1 = FMath::Min(15, FMath::CeilToInt32(MCMax.X - 1.e-4f) - 1);
        const int32 Y1 = FMath::Min(15, FMath::CeilToInt32(MCMax.Y - 1.e-4f) - 1);
        const int32 Z1 = FMath::Min(15, FMath::CeilToInt32(MCMax.Z - 1.e-4f) - 1);

        for (int32 Y = Y0; Y <= Y1; ++Y)
        for (int32 Z = Z0; Z <= Z1; ++Z)
        for (int32 X = X0; X <= X1; ++X)
        {
            const float OX = FMath::Min(MCMax.X, float(X + 1)) - FMath::Max(MCMin.X, float(X));
            const float OY = FMath::Min(MCMax.Y, float(Y + 1)) - FMath::Max(MCMin.Y, float(Y));
            const float OZ = FMath::Min(MCMax.Z, float(Z + 1)) - FMath::Max(MCMin.Z, float(Z));
            if (OX <= 1.e-4f || OY <= 1.e-4f || OZ <= 1.e-4f)
            {
                continue;
            }

            const float RawPath = FMath::Clamp(FMath::Min3(OX, OY, OZ), 0.0f, 1.0f);
            const float EffectivePath = FMath::Lerp(0.82f, 1.0f, RawPath);
            const FVector3f Trans = BridgeRasterFloodfillMath::ExtinctionToTransmission(Volume.Extinction, EffectivePath);
            const uint16 CellIdx = uint16(McTerrain::FSectionVoxelOpacity::Index(X, Y, Z));
            FGlassAccum& Accum = GlassByCell.FindOrAdd(CellIdx);
            Accum.MaxPath = FMath::Max(Accum.MaxPath, RawPath);
            Accum.MinTransmission = FVector3f(
                FMath::Min(Accum.MinTransmission.X, Trans.X),
                FMath::Min(Accum.MinTransmission.Y, Trans.Y),
                FMath::Min(Accum.MinTransmission.Z, Trans.Z));
            Accum.bHasOpaque |= (Volume.Extinction.X < 0.0f || Volume.Extinction.Y < 0.0f || Volume.Extinction.Z < 0.0f);
        }
    }

    if (!GlassByCell.IsEmpty())
    {
        OutGlass.Reserve(GlassByCell.Num());
        for (const auto& Pair : GlassByCell)
        {
            const FGlassAccum& A = Pair.Value;
            const float Presence = A.bHasOpaque ? 1.0f : FMath::Clamp(A.MaxPath, 0.0f, 1.0f);
            OutGlass.Add({Pair.Key, 0u, FVector4f(A.MinTransmission, Presence)});
        }
    }
}

FBridgeRasterFloodfill::FSectionSource FBridgeRasterFloodfill::BuildSectionSource(
    const FIntVector& Section,
    const McTerrain::FSectionVoxelOpacity* Opacity,
    TConstArrayView<BridgeWire::FSectionLight> Lights,
    TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes)
{
    FSectionSource Source;
    bool bHasAnyOcclusion = false;
    if (Opacity)
    {
        for (int32 I = 0; I < 4096; ++I)
        {
            if (Opacity->Cells[I] != 0u)
            {
                bHasAnyOcclusion = true;
                break;
            }
        }
        if (bHasAnyOcclusion)
        {
            Source.Occlusion.SetNumUninitialized(4096);
            FMemory::Memcpy(Source.Occlusion.GetData(), Opacity->Cells.GetData(), 4096);
        }
        if (!Opacity->Surfaces.IsEmpty())
        {
            Source.Surfaces = Opacity->Surfaces;
        }
    }

    BuildGlassCells(GlassVolumes, Source.Glass);

    if (!Lights.IsEmpty())
    {
        const FIntVector Origin = Section * 16;
        Source.Emissions.Reserve(Lights.Num());
        for (const BridgeWire::FSectionLight& Light : Lights)
        {
            if (Light.Level == 0 || (Light.bMaterial && Light.Patches.IsEmpty()))
            {
                continue;
            }
            const FIntVector Local = Light.Block - Origin;
            if (!McTerrain::FSectionVoxelOpacity::IsInBounds(Local.X, Local.Y, Local.Z))
            {
                continue;
            }

            FVector3f LinearRGB = ToLinearSRGB(Light.Color);
            float FixtureWeight = 1.0f;
            if (!Light.Patches.IsEmpty())
            {
                FVector3f PatchSum = FVector3f::ZeroVector;
                float PowerSum = 0.0f;
                float MaxArea = 0.0f;
                bool bHasCenteredPoint = false;
                for (const BridgeWire::FEmitterPatch& Patch : Light.Patches)
                {
                    if (Patch.IsCenteredPoint())
                    {
                        bHasCenteredPoint = true;
                    }
                    MaxArea = FMath::Max(MaxArea, FMath::Max(0.0f, Patch.Width * Patch.Height));
                    if (Patch.Power > 0.0f)
                    {
                        PatchSum += ToLinearSRGB(Patch.Color) * Patch.Power;
                        PowerSum += Patch.Power;
                    }
                }
                if (PowerSum > 1.e-4f && PatchSum.GetMax() > 1.e-4f)
                {
                    LinearRGB = PatchSum;
                }
                if (bHasCenteredPoint || MaxArea < 0.25f)
                {
                    const float AreaFrac = FMath::Clamp(MaxArea / 0.25f, 0.0f, 1.0f);
                    FixtureWeight = FMath::Lerp(0.84f, 1.0f, AreaFrac);
                }
            }

            const float MaxChannel = FMath::Max3(LinearRGB.X, LinearRGB.Y, LinearRGB.Z);
            if (MaxChannel <= 1.e-5f)
            {
                continue;
            }
            const FVector3f TintLinear = LinearRGB / MaxChannel;
            const float LevelNorm = FMath::Clamp(float(Light.Level) / 15.0f, 0.0f, 1.0f);
            const float PropStrength = LevelNorm * FixtureWeight;
            const FVector3f EmissionProp = SqrtColor(TintLinear) * PropStrength;
            const uint16 CellIdx = uint16(McTerrain::FSectionVoxelOpacity::Index(Local.X, Local.Y, Local.Z));
            // Pack directional emitting face bits (1..63) in Emission.W instead of clearing solid occlusion,
            // so solid glowing cubes (Sea Lantern, Glowstone) block external light from above/behind while
            // still radiating their own direct surface light through FloodfillStepCS.
            const uint8 EmitFaceMask = BridgeRasterFloodfillMath::LightFaceMaskToEmissionMask(Light.Flags);
            Source.Emissions.Add({CellIdx, EmitFaceMask, 0u, FVector4f(EmissionProp, float(EmitFaceMask))});
        }
    }

    return Source;
}

bool FBridgeRasterFloodfill::NeedsFloodfillReset(const FSectionSource* OldSource, const FSectionSource& NewSource)
{
    if (!OldSource)
    {
        return true;
    }

    // Added occlusion bits or newly darkened glass require clearing stale light trapped behind them.
    if (!NewSource.Occlusion.IsEmpty())
    {
        if (OldSource->Occlusion.IsEmpty())
        {
            return true;
        }
        for (int32 I = 0; I < 4096; ++I)
        {
            if ((NewSource.Occlusion[I] & ~OldSource->Occlusion[I]) != 0u)
            {
                return true;
            }
        }
    }

    if (NewSource.Glass.Num() != OldSource->Glass.Num())
    {
        return true;
    }
    if (!NewSource.Glass.IsEmpty())
    {
        TMap<uint16, FVector4f> OldGlass;
        OldGlass.Reserve(OldSource->Glass.Num());
        for (const FSparseGlassCell& Cell : OldSource->Glass)
        {
            OldGlass.Add(Cell.CellIndex, Cell.Transmission);
        }
        for (const FSparseGlassCell& Cell : NewSource.Glass)
        {
            const FVector4f* Prev = OldGlass.Find(Cell.CellIndex);
            if (!Prev ||
                Cell.Transmission.X < Prev->X - 0.01f ||
                Cell.Transmission.Y < Prev->Y - 0.01f ||
                Cell.Transmission.Z < Prev->Z - 0.01f)
            {
                return true;
            }
        }
    }

    // Removed or dimmed emitters require clearing to eliminate lingering ghosts.
    if (!OldSource->Emissions.IsEmpty())
    {
        TMap<uint16, FVector3f> NewEmits;
        NewEmits.Reserve(NewSource.Emissions.Num());
        for (const FSparseEmissionCell& Cell : NewSource.Emissions)
        {
            NewEmits.Add(Cell.CellIndex, FVector3f(Cell.Emission.X, Cell.Emission.Y, Cell.Emission.Z));
        }
        for (const FSparseEmissionCell& OldCell : OldSource->Emissions)
        {
            const FVector3f* Next = NewEmits.Find(OldCell.CellIndex);
            if (!Next ||
                Next->X < OldCell.Emission.X - 0.01f ||
                Next->Y < OldCell.Emission.Y - 0.01f ||
                Next->Z < OldCell.Emission.Z - 0.01f)
            {
                return true;
            }
        }
    }

    return false;
}

void FBridgeRasterFloodfill::CommitSection(
    const FIntVector& Section,
    const McTerrain::FSectionVoxelOpacity* Opacity,
    TConstArrayView<BridgeWire::FSectionLight> Lights,
    TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes)
{
    FSectionSource NewSource = BuildSectionSource(Section, Opacity, Lights, GlassVolumes);
    const FSectionSource* OldSource = CachedSections.Find(Section);

    if (NewSource.IsEmpty())
    {
        if (OldSource)
        {
            CachedSections.Remove(Section);
            PendingUploads.Add(Section, true);
        }
        return;
    }

    const bool bReset = NeedsFloodfillReset(OldSource, NewSource);
    CachedSections.Add(Section, MoveTemp(NewSource));
    if (bool* Existing = PendingUploads.Find(Section))
    {
        *Existing |= bReset;
    }
    else
    {
        PendingUploads.Add(Section, bReset);
    }
}

void FBridgeRasterFloodfill::UpdateSectionGlass(
    const FIntVector& Section,
    TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes)
{
    TArray<FSparseGlassCell> NewGlass;
    BuildGlassCells(GlassVolumes, NewGlass);

    FSectionSource* Existing = CachedSections.Find(Section);
    if (!Existing)
    {
        if (NewGlass.IsEmpty())
        {
            return;
        }
        FSectionSource GlassOnly;
        GlassOnly.Glass = MoveTemp(NewGlass);
        CachedSections.Add(Section, MoveTemp(GlassOnly));
        PendingUploads.Add(Section, true);
        return;
    }

    FSectionSource Updated = *Existing;
    Updated.Glass = MoveTemp(NewGlass);
    if (Updated.IsEmpty())
    {
        CachedSections.Remove(Section);
        PendingUploads.Add(Section, true);
        return;
    }

    const bool bReset = NeedsFloodfillReset(Existing, Updated);
    *Existing = MoveTemp(Updated);
    if (bool* Pending = PendingUploads.Find(Section))
    {
        *Pending |= bReset;
    }
    else
    {
        PendingUploads.Add(Section, bReset);
    }
}

void FBridgeRasterFloodfill::DropSection(const FIntVector& Section)
{
    const bool bRemoved = CachedSections.Remove(Section) > 0;
    if (bRemoved || PendingUploads.Contains(Section))
    {
        PendingUploads.Add(Section, true);
    }
}

void FBridgeRasterFloodfill::DropColumn(const FIntPoint& Column)
{
    TArray<FIntVector, TInlineAllocator<32>> ToDrop;
    for (const auto& Pair : CachedSections)
    {
        if (Pair.Key.X == Column.X && Pair.Key.Z == Column.Y)
        {
            ToDrop.Add(Pair.Key);
        }
    }
    for (const FIntVector& Section : ToDrop)
    {
        CachedSections.Remove(Section);
        PendingUploads.Add(Section, true);
    }
}

void FBridgeRasterFloodfill::Reset()
{
    CachedSections.Reset();
    PendingUploads.Reset();
    ActiveWindowMin = FIntVector::ZeroValue;
    ActiveVolumeSize = 128;
    ActiveDimension = 0;
    ActiveSceneRevision = 0;
    BurstFramesRemaining = 0;
    BounceBurstFramesRemaining = 0;
    LastKeyLightDirMC = FVector3f(0.0f, 1.0f, 0.0f);
    LastKeyLightStrength = -1.0f;
    LastColorStrength = -1.0f;
    bHasWindow = false;
    bPendingReset = true;
    bAtlasWasBound = false;
    bBounceWasEnabled = false;
    if (View)
    {
        View->EnqueueRelease(true);
    }
}

void FBridgeRasterFloodfill::UpdateFrame(const BridgeRaster::FFrameContext& Frame)
{
    if (!View)
    {
        return;
    }

    const bool bActive = Frame.bRasterModeActive && Frame.bFloodfillEnabled;
    if (!bActive)
    {
        if (bWasActive)
        {
            FFloodfillRenderFrame InactiveFrame;
            InactiveFrame.bActive = false;
            View->PushFrame(InactiveFrame, {});
            bWasActive = false;
            // Re-seed all cached sections when raster floodfill is re-enabled later.
            bHasWindow = false;
            BurstFramesRemaining = 0;
            BounceBurstFramesRemaining = 0;
            LastKeyLightStrength = -1.0f;
            LastColorStrength = -1.0f;
        }
        return;
    }

    const int32 DesiredSize = BridgeRasterFloodfillMath::ClampVolumeSize(Frame.FloodfillSize);
    const FIntVector CameraBlock(
        FMath::FloorToInt32(Frame.CameraPositionMC.X),
        FMath::FloorToInt32(Frame.CameraPositionMC.Y),
        FMath::FloorToInt32(Frame.CameraPositionMC.Z));

    FTextureRHIRef BlockAtlasRHI;
    if (Frame.BlockAtlasTexture)
    {
        if (FTextureResource* Resource = Frame.BlockAtlasTexture->GetResource(); Resource && Resource->TextureRHI)
        {
            BlockAtlasRHI = Resource->TextureRHI;
        }
    }
    const bool bAtlasNowBound = BlockAtlasRHI.IsValid();
    const bool bBounceNowEnabled = Frame.bVoxelBounceEnabled;
    const bool bNeedSurfaceReupload = (bBounceNowEnabled && !bBounceWasEnabled) ||
                                      (bBounceNowEnabled && bAtlasNowBound && !bAtlasWasBound && !CachedSections.IsEmpty());

    const bool bStateInvalidated = !bHasWindow ||
                                   !bWasActive ||
                                   bPendingReset ||
                                   bNeedSurfaceReupload ||
                                   DesiredSize != ActiveVolumeSize ||
                                   Frame.Dimension != ActiveDimension ||
                                   Frame.SceneRevision != ActiveSceneRevision;

    bool bShiftFullReset = false;
    const FIntVector OldWindowMin = ActiveWindowMin;
    const FIntVector NewWindowMin = BridgeRasterFloodfillMath::ComputeNextWindowMin(
        ActiveWindowMin, !bStateInvalidated, CameraBlock, DesiredSize, bShiftFullReset);

    const bool bFullClear = bStateInvalidated || bShiftFullReset;
    const bool bWindowMoved = !bFullClear && (NewWindowMin != OldWindowMin);

    // Update only sections whose ownership changed, including a light returning
    // to the floodfill budget. CachedSections retains the original source data.
    if (!DirectEmitters.IsEmpty() || !Frame.DirectEmitters.IsEmpty())
    {
        const auto MarkChanges = [&](const TSet<FIntVector>& From, const TSet<FIntVector>& To)
        {
            for (const FIntVector& Block : From)
            {
                if (To.Contains(Block)) continue;
                const FIntVector Section(BridgeRasterFloodfillMath::FloorDiv16(Block.X),
                    BridgeRasterFloodfillMath::FloorDiv16(Block.Y), BridgeRasterFloodfillMath::FloorDiv16(Block.Z));
                if (CachedSections.Contains(Section)) PendingUploads.Add(Section, true);
            }
        };
        MarkChanges(DirectEmitters, Frame.DirectEmitters);
        MarkChanges(Frame.DirectEmitters, DirectEmitters);
        DirectEmitters = Frame.DirectEmitters;
    }

    if (bFullClear)
    {
        PendingUploads.Reset();
        for (const auto& Pair : CachedSections)
        {
            if (BridgeRasterFloodfillMath::SectionIntersectsWindow(Pair.Key, NewWindowMin, DesiredSize))
            {
                PendingUploads.Add(Pair.Key, true);
            }
        }
    }
    else if (bWindowMoved)
    {
        for (auto It = PendingUploads.CreateIterator(); It; ++It)
        {
            if (!BridgeRasterFloodfillMath::SectionIntersectsWindow(It.Key(), NewWindowMin, DesiredSize))
            {
                It.RemoveCurrent();
            }
        }
        for (const auto& Pair : CachedSections)
        {
            if (BridgeRasterFloodfillMath::SectionIntersectsWindow(Pair.Key, NewWindowMin, DesiredSize) &&
                !BridgeRasterFloodfillMath::SectionIntersectsWindow(Pair.Key, OldWindowMin, DesiredSize))
            {
                PendingUploads.Add(Pair.Key, true);
            }
        }
    }
    else
    {
        // Prune edits outside the active window; CachedSections retains them if the camera moves there later.
        for (auto It = PendingUploads.CreateIterator(); It; ++It)
        {
            if (!BridgeRasterFloodfillMath::SectionIntersectsWindow(It.Key(), NewWindowMin, DesiredSize))
            {
                It.RemoveCurrent();
            }
        }
    }

    // Prioritize sections closest to the camera when exceeding the per-frame upload budget.
    TArray<FIntVector> SelectedSections;
    if (!PendingUploads.IsEmpty())
    {
        TArray<FIntVector> Candidates;
        PendingUploads.GetKeys(Candidates);
        if (Candidates.Num() > MaxSectionUploadsPerFrame)
        {
            const FIntVector CamSection(
                BridgeRasterFloodfillMath::FloorDiv16(CameraBlock.X),
                BridgeRasterFloodfillMath::FloorDiv16(CameraBlock.Y),
                BridgeRasterFloodfillMath::FloorDiv16(CameraBlock.Z));
            Candidates.Sort([CamSection](const FIntVector& A, const FIntVector& B)
            {
                const int64 AX = int64(A.X) - int64(CamSection.X);
                const int64 AY = int64(A.Y) - int64(CamSection.Y);
                const int64 AZ = int64(A.Z) - int64(CamSection.Z);
                const int64 BX = int64(B.X) - int64(CamSection.X);
                const int64 BY = int64(B.Y) - int64(CamSection.Y);
                const int64 BZ = int64(B.Z) - int64(CamSection.Z);
                return (AX * AX + AY * AY + AZ * AZ) < (BX * BX + BY * BY + BZ * BZ);
            });
            Candidates.SetNum(MaxSectionUploadsPerFrame);
        }
        SelectedSections = MoveTemp(Candidates);
    }

    FUploadBatch Batch;
    if (!SelectedSections.IsEmpty())
    {
        Batch.Headers.Reserve(SelectedSections.Num());
        uint32 NextDataSlot = 0;
        for (const FIntVector& Section : SelectedSections)
        {
            const bool bResetFlood = PendingUploads.FindAndRemoveChecked(Section);
            const FSectionSource* Source = CachedSections.Find(Section);
            const FIntVector Origin = Section * 16;

            if (!Source || Source->IsEmpty())
            {
                FUploadSectionHeader Header;
                Header.OriginX = Origin.X;
                Header.OriginY = Origin.Y;
                Header.OriginZ = Origin.Z;
                Header.PackedFlags = HeaderFlagResetFlood | HeaderFlagEmptyClear;
                Batch.Headers.Add(Header);
                continue;
            }

            const uint32 DataSlot = NextDataSlot++;
            FUploadSectionHeader Header;
            Header.OriginX = Origin.X;
            Header.OriginY = Origin.Y;
            Header.OriginZ = Origin.Z;
            Header.PackedFlags = (bResetFlood ? HeaderFlagResetFlood : 0u) | (DataSlot << 8u);
            Batch.Headers.Add(Header);

            TStaticArray<uint8, 4096> Occ;
            if (!Source->Occlusion.IsEmpty())
            {
                FMemory::Memcpy(Occ.GetData(), Source->Occlusion.GetData(), 4096);
            }
            else
            {
                FMemory::Memzero(Occ.GetData(), 4096);
            }

            const int32 TransBase = Batch.TransmissionHalf4.AddUninitialized(4096);
            const FPackedHalf4 ClearTrans = PackHalf4(FVector4f(1.0f, 1.0f, 1.0f, 0.0f));
            for (int32 I = 0; I < 4096; ++I)
            {
                Batch.TransmissionHalf4[TransBase + I] = ClearTrans;
            }
            for (const FSparseGlassCell& Glass : Source->Glass)
            {
                Batch.TransmissionHalf4[TransBase + Glass.CellIndex] = PackHalf4(Glass.Transmission);
                Occ[Glass.CellIndex] |= McTerrain::FSectionVoxelOpacity::GlassFilter;
                // Transmissive glass never acts as a solid opaque voxel.
                if (Glass.Transmission.X > 0.0f || Glass.Transmission.Y > 0.0f || Glass.Transmission.Z > 0.0f)
                {
                    Occ[Glass.CellIndex] &= uint8(~McTerrain::FSectionVoxelOpacity::SolidVoxel);
                }
            }

            const int32 EmitBase = Batch.EmissionHalf4.AddUninitialized(4096);
            const FPackedHalf4 ZeroEmit = PackHalf4(FVector4f(0.0f, 0.0f, 0.0f, 0.0f));
            for (int32 I = 0; I < 4096; ++I)
            {
                Batch.EmissionHalf4[EmitBase + I] = ZeroEmit;
            }
            for (const FSparseEmissionCell& Emit : Source->Emissions)
            {
                const int32 I = Emit.CellIndex;
                if (DirectEmitters.Contains(Origin + FIntVector(I & 15, I >> 8, (I >> 4) & 15))) continue;
                Batch.EmissionHalf4[EmitBase + Emit.CellIndex] = PackHalf4(Emit.Emission);
            }

            const int32 OccBase = Batch.OcclusionWords.AddUninitialized(1024);
            for (int32 W = 0; W < 1024; ++W)
            {
                const int32 B = W * 4;
                Batch.OcclusionWords[OccBase + W] =
                    uint32(Occ[B + 0]) |
                    (uint32(Occ[B + 1]) << 8u) |
                    (uint32(Occ[B + 2]) << 16u) |
                    (uint32(Occ[B + 3]) << 24u);
            }

            if (bBounceNowEnabled)
            {
                const int32 SurfColorBase = Batch.SurfaceColors.AddZeroed(4096);
                const int32 SurfUVBase = Batch.SurfaceUVs.AddZeroed(4096);
                for (const McTerrain::FSectionVoxelOpacity::FSurfaceCell& Surf : Source->Surfaces)
                {
                    if (Surf.CellIndex < 4096)
                    {
                        Batch.SurfaceColors[SurfColorBase + Surf.CellIndex] =
                            uint32(Surf.R) |
                            (uint32(Surf.G) << 8u) |
                            (uint32(Surf.B) << 16u) |
                            (uint32(Surf.Sky & 0x0Fu) << 24u) |
                            0x80000000u;
                        Batch.SurfaceUVs[SurfUVBase + Surf.CellIndex] =
                            uint32(Surf.U) | (uint32(Surf.V) << 16u);
                    }
                }
            }
        }
    }

    const FVector3f KeyDirUE = Frame.KeyLightDirectionUE.GetSafeNormal(1.0e-4f, FVector3f(0.0f, 0.0f, 1.0f));
    const FVector3f KeyDirMC = FVector3f(-KeyDirUE.Y, KeyDirUE.Z, KeyDirUE.X).GetSafeNormal(1.0e-4f, FVector3f(0.0f, 1.0f, 0.0f));

    const bool bTriggerBurst = bFullClear || bWindowMoved || !Batch.IsEmpty();
    if (bTriggerBurst)
    {
        BurstFramesRemaining = 4;
    }

    const float KeyStrengthNow = FMath::Max(0.0f, Frame.KeyLightStrength);
    const float ColorStrengthNow = FMath::Clamp(Frame.ColorStrength, 0.0f, 2.5f);
    const bool bSunOrColorChanged = bTriggerBurst ||
        (LastKeyLightStrength < 0.0f) ||
        (FVector3f::DotProduct(KeyDirMC, LastKeyLightDirMC) < 0.999999f) ||
        (FMath::Abs(KeyStrengthNow - LastKeyLightStrength) > 0.03f * FMath::Max(1.0f, LastKeyLightStrength)) ||
        (FMath::Abs(ColorStrengthNow - LastColorStrength) > 0.01f);
    if (bSunOrColorChanged)
    {
        BounceBurstFramesRemaining = FMath::Max(BounceBurstFramesRemaining, 3);
        LastKeyLightDirMC = KeyDirMC;
        LastKeyLightStrength = KeyStrengthNow;
        LastColorStrength = ColorStrengthNow;
    }

    const int32 BaseSteps = FMath::Max(0, Frame.FloodfillSteps);
    int32 StepsThisFrame = FMath::Clamp(BaseSteps, 0, 8);
    if (BurstFramesRemaining > 0)
    {
        StepsThisFrame = FMath::Clamp(FMath::Max(1, BaseSteps) * 3, 4, 8);
        --BurstFramesRemaining;
    }
    int32 BounceStepsThisFrame = FMath::Clamp(FMath::Max(1, StepsThisFrame), 1, 8);
    if (BounceBurstFramesRemaining > 0)
    {
        // Fast bounce convergence during sun rotation or time stepping without adding extra Floodfill passes.
        BounceStepsThisFrame = FMath::Clamp(FMath::Max(BounceStepsThisFrame, 6), 1, 8);
        --BounceBurstFramesRemaining;
    }

#if PLATFORM_MAC
    // During streaming, repeated section uploads otherwise keep both passes
    // at the burst rate indefinitely. Respect manual iteration counts.
    StepsThisFrame = FMath::Min(StepsThisFrame, FMath::Max(2, BaseSteps));
    BounceStepsThisFrame = FMath::Min(BounceStepsThisFrame, FMath::Max(2, BaseSteps));
#endif

    TOptional<FPendingWindowOp> Op;
    if (bFullClear || bWindowMoved || !Batch.IsEmpty())
    {
        FPendingWindowOp NewOp;
        NewOp.OldMin = OldWindowMin;
        NewOp.NewMin = NewWindowMin;
        NewOp.VolumeSize = DesiredSize;
        NewOp.bFullClear = bFullClear;
        NewOp.Batch = MoveTemp(Batch);
        Op = MoveTemp(NewOp);
    }

    ActiveWindowMin = NewWindowMin;
    ActiveVolumeSize = DesiredSize;
    ActiveDimension = Frame.Dimension;
    ActiveSceneRevision = Frame.SceneRevision;
    bHasWindow = true;
    bWasActive = true;
    bPendingReset = false;
    bAtlasWasBound = bAtlasNowBound;
    bBounceWasEnabled = bBounceNowEnabled;

    FFloodfillRenderFrame RenderFrame;
    RenderFrame.bActive = true;
    RenderFrame.bBounceEnabled = bBounceNowEnabled;
    RenderFrame.VolumeSize = DesiredSize;
    RenderFrame.StepsThisFrame = StepsThisFrame;
    RenderFrame.BounceStepsThisFrame = BounceStepsThisFrame;
    RenderFrame.Dimension = Frame.Dimension;
    RenderFrame.FloodfillGain = Frame.FloodfillGain;
    // Only the solar key injects directional surface bounce into the volume.
    RenderFrame.KeyVisibility = Frame.Daylight > 0.0f ? Frame.KeyVisibility : 0.0f;
    RenderFrame.KeyLightDirMC = KeyDirMC;
    RenderFrame.KeyLightStrength = Frame.KeyLightStrength;
    RenderFrame.KeyLightColor = Frame.KeyLightColor;
    RenderFrame.ColorStrength = Frame.ColorStrength;
    RenderFrame.BlockLightScale = Frame.BlockLightScale;
    RenderFrame.WindowMinBlocks = NewWindowMin;
    RenderFrame.BlockAtlasRHI = MoveTemp(BlockAtlasRHI);
    View->PushFrame(RenderFrame, MoveTemp(Op));
}

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRasterFloodfillOpacityEncodingTest,
    "MinecraftUEViewer.NearBridge.RasterFloodfill.OpacityEncoding",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRasterFloodfillOpacityEncodingTest::RunTest(const FString&)
{
    using McTerrain::FSectionVoxelOpacity;

    // Verify all 6 MC cardinal directions map cleanly to their documented bits.
    TestEqual(TEXT("+X bit"), FSectionVoxelOpacity::FaceBitForMCNormal(FVector3f(1, 0, 0)), FSectionVoxelOpacity::FacePosX);
    TestEqual(TEXT("-X bit"), FSectionVoxelOpacity::FaceBitForMCNormal(FVector3f(-1, 0, 0)), FSectionVoxelOpacity::FaceNegX);
    TestEqual(TEXT("+Y bit"), FSectionVoxelOpacity::FaceBitForMCNormal(FVector3f(0, 1, 0)), FSectionVoxelOpacity::FacePosY);
    TestEqual(TEXT("-Y bit"), FSectionVoxelOpacity::FaceBitForMCNormal(FVector3f(0, -1, 0)), FSectionVoxelOpacity::FaceNegY);
    TestEqual(TEXT("+Z bit"), FSectionVoxelOpacity::FaceBitForMCNormal(FVector3f(0, 0, 1)), FSectionVoxelOpacity::FacePosZ);
    TestEqual(TEXT("-Z bit"), FSectionVoxelOpacity::FaceBitForMCNormal(FVector3f(0, 0, -1)), FSectionVoxelOpacity::FaceNegZ);
    TestEqual(TEXT("Non-cardinal rejected"), FSectionVoxelOpacity::FaceBitForMCNormal(FVector3f(0.707f, 0.707f, 0.0f)), uint8(0));

    // Helper: MC section-local block coords -> UE section-local cm coords.
    auto ToUE = [](float MX, float MY, float MZ) -> FVector3f
    {
        return FVector3f(MZ, -MX, MY) * 100.0f;
    };

    FSectionVoxelOpacity Opacity;
    uint8 BoundaryMask[4096];
    FMemory::Memzero(BoundaryMask, sizeof(BoundaryMask));

    // Single-block thick solid wall at (5, 10, 5): emit +X face at x=6 and -X face at x=5.
    const FVector3f WallPosX[4] = {ToUE(6, 10, 5), ToUE(6, 11, 5), ToUE(6, 11, 6), ToUE(6, 10, 6)};
    const FVector3f WallNegX[4] = {ToUE(5, 10, 5), ToUE(5, 10, 6), ToUE(5, 11, 6), ToUE(5, 11, 5)};
    TestTrue(TEXT("Wall +X accepted"), FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, WallPosX, FVector3f(0, -1, 0), true, false));
    TestTrue(TEXT("Wall -X accepted"), FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, WallNegX, FVector3f(0, 1, 0), true, false));

    const uint8 WallBits = Opacity.Get(5, 10, 5);
    TestEqual(TEXT("Wall owns +X, -X, and SolidVoxel"),
        WallBits, uint8(FSectionVoxelOpacity::FacePosX | FSectionVoxelOpacity::FaceNegX | FSectionVoxelOpacity::SolidVoxel));
    TestEqual(TEXT("Air west of wall remains clear"), Opacity.Get(4, 10, 5), uint8(0));
    TestEqual(TEXT("Air east of wall remains clear"), Opacity.Get(6, 10, 5), uint8(0));

    // Bottom slab at (2, 3, 4): full bottom (-Y at y=3.0) and top (+Y at y=3.5), half side faces.
    const FVector3f SlabTop[4] = {ToUE(2, 3.5f, 4), ToUE(3, 3.5f, 4), ToUE(3, 3.5f, 5), ToUE(2, 3.5f, 5)};
    const FVector3f SlabBot[4] = {ToUE(2, 3.0f, 4), ToUE(2, 3.0f, 5), ToUE(3, 3.0f, 5), ToUE(3, 3.0f, 4)};
    const FVector3f SlabSide[4] = {ToUE(3, 3.0f, 4), ToUE(3, 3.5f, 4), ToUE(3, 3.5f, 5), ToUE(3, 3.0f, 5)};
    TestTrue(TEXT("Slab top accepted"), FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, SlabTop, FVector3f(0, 0, 1), true, false));
    TestTrue(TEXT("Slab bottom accepted"), FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, SlabBot, FVector3f(0, 0, -1), true, false));
    TestFalse(TEXT("Slab half-side rejected"), FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, SlabSide, FVector3f(0, -1, 0), true, false));

    const uint8 SlabBits = Opacity.Get(2, 3, 4);
    TestEqual(TEXT("Slab blocks +Y/-Y without SolidVoxel flag"),
        SlabBits, uint8(FSectionVoxelOpacity::FacePosY | FSectionVoxelOpacity::FaceNegY));

    // Bottom slab in reverse quad order (bottom boundary face first, interior top face second) must also clear SolidVoxel.
    const FVector3f RevSlabBot[4] = {ToUE(3, 3.0f, 4), ToUE(3, 3.0f, 5), ToUE(4, 3.0f, 5), ToUE(4, 3.0f, 4)};
    const FVector3f RevSlabTop[4] = {ToUE(3, 3.5f, 4), ToUE(4, 3.5f, 4), ToUE(4, 3.5f, 5), ToUE(3, 3.5f, 5)};
    TestTrue(TEXT("Reverse slab bottom accepted"), FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, RevSlabBot, FVector3f(0, 0, -1), true, false));
    TestTrue(TEXT("Reverse slab top accepted"), FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, RevSlabTop, FVector3f(0, 0, 1), true, false));
    TestEqual(TEXT("Reverse-order slab clears SolidVoxel"),
        Opacity.Get(3, 3, 4), uint8(FSectionVoxelOpacity::FacePosY | FSectionVoxelOpacity::FaceNegY));

    // Single-face floor block (+Y only) and room corner block (-X and -Z) must be marked SolidVoxel to prevent light leaks.
    const FVector3f FloorTop[4] = {ToUE(6, 2.0f, 6), ToUE(7, 2.0f, 6), ToUE(7, 2.0f, 7), ToUE(6, 2.0f, 7)};
    TestTrue(TEXT("Floor top accepted"), FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, FloorTop, FVector3f(0, 0, 1), true, false));
    TestEqual(TEXT("Single-face floor marked SolidVoxel"),
        Opacity.Get(6, 1, 6), uint8(FSectionVoxelOpacity::FacePosY | FSectionVoxelOpacity::SolidVoxel));

    const FVector3f CornerNegX[4] = {ToUE(10, 4, 10), ToUE(10, 4, 11), ToUE(10, 5, 11), ToUE(10, 5, 10)};
    const FVector3f CornerNegZ[4] = {ToUE(10, 4, 10), ToUE(11, 4, 10), ToUE(11, 5, 10), ToUE(10, 5, 10)};
    TestTrue(TEXT("Corner -X accepted"), FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, CornerNegX, FVector3f(0, 1, 0), true, false));
    TestTrue(TEXT("Corner -Z accepted"), FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, CornerNegZ, FVector3f(-1, 0, 0), true, false));
    TestEqual(TEXT("Room corner marked SolidVoxel"),
        Opacity.Get(10, 4, 10), uint8(FSectionVoxelOpacity::FaceNegX | FSectionVoxelOpacity::FaceNegZ | FSectionVoxelOpacity::SolidVoxel));

    // Full solid opaque glowing cubes (Sea Lantern, Glowstone, Redstone Lamp) must populate FaceBit + SolidVoxel
    // so sunlight/volumetrics/bounce/floodfill above them cannot leak through their underside, whereas thin
    // cutout emissives (glow lichen) and partial fixtures remain open.
    const FVector3f SeaLanternTop[4] = {ToUE(8, 9, 8), ToUE(9, 9, 8), ToUE(9, 9, 9), ToUE(8, 9, 9)};
    TestTrue(TEXT("Full solid emissive cube top accepted"),
        FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, SeaLanternTop, FVector3f(0, 0, 1), true, true));
    TestEqual(TEXT("Full solid emissive cube marked SolidVoxel"),
        Opacity.Get(8, 8, 8), uint8(FSectionVoxelOpacity::FacePosY | FSectionVoxelOpacity::SolidVoxel));

    const FVector3f CutoutGlow[4] = {ToUE(9, 9, 8), ToUE(10, 9, 8), ToUE(10, 9, 9), ToUE(9, 9, 9)};
    TestFalse(TEXT("Cutout emissive face skipped"),
        FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, CutoutGlow, FVector3f(0, 0, 1), false, true));
    TestEqual(TEXT("Cutout emissive block remains open"), Opacity.Get(9, 8, 8), uint8(0));

    const FVector3f SmallGlowFixture[4] = {ToUE(9.3f, 8.6f, 9.3f), ToUE(9.7f, 8.6f, 9.3f), ToUE(9.7f, 8.6f, 9.7f), ToUE(9.3f, 8.6f, 9.7f)};
    TestFalse(TEXT("Small emissive fixture skipped"),
        FSectionVoxelOpacity::IncludeQuad(Opacity, BoundaryMask, SmallGlowFixture, FVector3f(0, 0, 1), true, true));
    TestEqual(TEXT("Small emissive fixture remains open"), Opacity.Get(9, 8, 9), uint8(0));

    // Surface albedo capture prioritizes +Y top face (grass top) over side/underside while preserving max sky light.
    int16 SurfaceSlot[4096];
    uint8 SurfacePriority[4096];
    FMemory::Memset(SurfaceSlot, 0xFF, sizeof(SurfaceSlot));
    FMemory::Memzero(SurfacePriority, sizeof(SurfacePriority));
    const FVector2f SideUVs[4] = {FVector2f(0.1f, 0.1f), FVector2f(0.2f, 0.1f), FVector2f(0.2f, 0.2f), FVector2f(0.1f, 0.2f)};
    const FVector2f TopUVs[4] = {FVector2f(0.6f, 0.4f), FVector2f(0.7f, 0.4f), FVector2f(0.7f, 0.5f), FVector2f(0.6f, 0.5f)};
    const FColor BrownSide[4] = {FColor(140, 90, 50, 255), FColor(140, 90, 50, 255), FColor(140, 90, 50, 255), FColor(140, 90, 50, 255)};
    const FColor GreenTop[4] = {FColor(60, 210, 70, 255), FColor(60, 210, 70, 255), FColor(60, 210, 70, 255), FColor(60, 210, 70, 255)};
    const uint8 SideLight[4] = {0xE0, 0xE0, 0xE0, 0xE0};
    const uint8 TopLight[4] = {0x90, 0x90, 0x90, 0x90};
    const FVector3f GrassSide[4] = {ToUE(4, 5, 4), ToUE(4, 6, 4), ToUE(4, 6, 5), ToUE(4, 5, 5)};
    const FVector3f GrassTop[4] = {ToUE(3, 6, 4), ToUE(4, 6, 4), ToUE(4, 6, 5), ToUE(3, 6, 5)};
    FSectionVoxelOpacity::IncludeSurfaceQuad(Opacity, SurfaceSlot, SurfacePriority, GrassSide, SideUVs, BrownSide, SideLight, FVector3f(0, -1, 0), false, false);
    FSectionVoxelOpacity::IncludeSurfaceQuad(Opacity, SurfaceSlot, SurfacePriority, GrassTop, TopUVs, GreenTop, TopLight, FVector3f(0, 0, 1), false, false);
    const int32 GrassIdx = FSectionVoxelOpacity::Index(3, 5, 4);
    TestTrue(TEXT("Grass voxel captured"), SurfaceSlot[GrassIdx] >= 0);
    if (SurfaceSlot[GrassIdx] >= 0)
    {
        const auto& Cell = Opacity.Surfaces[SurfaceSlot[GrassIdx]];
        TestEqual(TEXT("Top face tint wins over side"), Cell.G, uint8(210));
        TestEqual(TEXT("Max sky preserved across faces"), Cell.Sky, uint8(14));
    }

    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRasterFloodfillRingWindowTest,
    "MinecraftUEViewer.NearBridge.RasterFloodfill.RingWindowAndHysteresis",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRasterFloodfillRingWindowTest::RunTest(const FString&)
{
    using namespace BridgeRasterFloodfillMath;

    // Negative world coordinates wrap strictly into [0, VolumeSize - 1].
    for (const int32 Size : {64, 128})
    {
        for (const int32 Coord : {-1000, -512, -128, -64, -1, 0, 1, 63, 64, 127, 128, 1000})
        {
            const FIntVector Ring = WorldToRing(FIntVector(Coord, -Coord, Coord - 17), Size);
            TestTrue(TEXT("Ring X in bounds"), Ring.X >= 0 && Ring.X < Size);
            TestTrue(TEXT("Ring Y in bounds"), Ring.Y >= 0 && Ring.Y < Size);
            TestTrue(TEXT("Ring Z in bounds"), Ring.Z >= 0 && Ring.Z < Size);
            TestEqual(TEXT("Ring wrap X congruent mod Size"), PositiveMod(Ring.X - Coord, Size), 0);
        }
    }

    TestEqual(TEXT("RingWrap(-1000, 128)"), PositiveMod(-1000, 128), 24);
    TestEqual(TEXT("RingWrap(-512, 128)"), PositiveMod(-512, 128), 0);
    TestEqual(TEXT("RingWrap(-64, 128)"), PositiveMod(-64, 128), 64);
    TestEqual(TEXT("RingWrap(-64, 64)"), PositiveMod(-64, 64), 0);

    // 16-block alignment and hysteresis around a negative coordinate.
    bool bFullReset = false;
    const FIntVector InitMin = ComputeNextWindowMin(FIntVector::ZeroValue, false, FIntVector(-1000, 64, -64), 128, bFullReset);
    TestTrue(TEXT("Initial window requests full reset"), bFullReset);
    TestEqual(TEXT("InitMin X 16-aligned"), PositiveMod(InitMin.X, 16), 0);
    TestEqual(TEXT("InitMin Y 16-aligned"), PositiveMod(InitMin.Y, 16), 0);
    TestEqual(TEXT("InitMin Z 16-aligned"), PositiveMod(InitMin.Z, 16), 0);

    const FIntVector Center = InitMin + FIntVector(64, 64, 64);
    const FIntVector WithinDeadzone = ComputeNextWindowMin(InitMin, true, Center + FIntVector(15, -15, 0), 128, bFullReset);
    TestFalse(TEXT("Deadzone does not reset"), bFullReset);
    TestEqual(TEXT("Deadzone holds window steady"), WithinDeadzone, InitMin);

    const FIntVector ShiftedPos = ComputeNextWindowMin(InitMin, true, Center + FIntVector(16, 0, 0), 128, bFullReset);
    TestFalse(TEXT("Single-step slide does not full reset"), bFullReset);
    TestEqual(TEXT("Shift +16 on X"), ShiftedPos, InitMin + FIntVector(16, 0, 0));

    // Stepping back 15 blocks from the new center must NOT snap back.
    const FIntVector NewCenter = ShiftedPos + FIntVector(64, 64, 64);
    const FIntVector HoldBack = ComputeNextWindowMin(ShiftedPos, true, NewCenter - FIntVector(15, 0, 0), 128, bFullReset);
    TestEqual(TEXT("Hysteresis prevents thrashing back"), HoldBack, ShiftedPos);

    // Teleport triggers full reset.
    ComputeNextWindowMin(ShiftedPos, true, NewCenter + FIntVector(256, 0, 0), 128, bFullReset);
    TestTrue(TEXT("Teleport triggers full reset"), bFullReset);

    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRasterFloodfillGlassTransmissionTest,
    "MinecraftUEViewer.NearBridge.RasterFloodfill.GlassTransmission",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRasterFloodfillGlassTransmissionTest::RunTest(const FString&)
{
    using namespace BridgeRasterFloodfillMath;

    // Zero extinction -> full transmission.
    const FVector3f Clear = ExtinctionToTransmission(FVector3f::ZeroVector, 1.0f);
    TestTrue(TEXT("Clear glass transmits 1.0"), Clear.Equals(FVector3f(1.0f, 1.0f, 1.0f), 1.e-5f));

    // Negative extinction encodes exact zero transmission (e.g. tinted glass) for any positive thickness.
    const FVector3f Opaque = ExtinctionToTransmission(FVector3f(-1.0f, -1.0f, -1.0f), 0.125f);
    TestTrue(TEXT("Opaque tinted glass transmits 0.0"), Opaque.Equals(FVector3f::ZeroVector, 1.e-6f));

    // Mixed channel: R passes half at 1 block, G blocked, B clear.
    const FVector3f FullBlock = ExtinctionToTransmission(FVector3f(1.0f, -1.0f, 0.0f), 1.0f);
    TestTrue(TEXT("Full block exp2(-1) == 0.5"), FMath::IsNearlyEqual(FullBlock.X, 0.5f, 1.e-5f));
    TestEqual(TEXT("Full block opaque channel == 0.0"), FullBlock.Y, 0.0f);
    TestEqual(TEXT("Full block clear channel == 1.0"), FullBlock.Z, 1.0f);

    // Thin stained glass pane (0.125 block thickness) transmits significantly more than a 1-block cube.
    const FVector3f Pane = ExtinctionToTransmission(FVector3f(2.0f, 4.0f, 0.0f), 0.125f);
    TestTrue(TEXT("Pane R = exp2(-0.25)"), FMath::IsNearlyEqual(Pane.X, FMath::Exp2(-0.25f), 1.e-5f));
    TestTrue(TEXT("Pane G = exp2(-0.5)"), FMath::IsNearlyEqual(Pane.Y, FMath::Exp2(-0.5f), 1.e-5f));
    TestEqual(TEXT("Pane B = 1.0"), Pane.Z, 1.0f);

    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
