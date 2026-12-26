#include "BridgeNetherAtmosphere.h"

#include "BridgeQuality.h"
#include "Camera/CameraActor.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GlobalShader.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "PostProcess/PostProcessInputs.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "ProceduralMeshComponent.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIStaticStates.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "ScreenPass.h"

namespace
{
    TAutoConsoleVariable<int32> CVarNetherEnable(TEXT("mcue.Nether.Enable"), 1,
        TEXT("Enable the modern Vibrant Psychedelic Nether lighting, fog, particle, and post-processing pipeline."));
    TAutoConsoleVariable<float> CVarNetherPsychedelic(TEXT("mcue.Nether.Psychedelic"), 1.0f,
        TEXT("Strength of psychedelic Nether vibrance, split-toning, and depth glow (0 = neutral, 1 = default)."));
    TAutoConsoleVariable<int32> CVarNetherVolumetricFog(TEXT("mcue.Nether.VolumetricFog"), 1,
        TEXT("Enable volumetric fog in the Nether."));
    TAutoConsoleVariable<float> CVarNetherHeatHaze(TEXT("mcue.Nether.HeatHaze"), 1.0f,
        TEXT("Strength of low-altitude lava heat haze distortion in the Nether (0 disables)."));
    TAutoConsoleVariable<int32> CVarNetherLavaMerge(TEXT("mcue.Nether.LavaMerge"), 1,
        TEXT("Merge compatible Nether lava top-face direct lights. Lumen cards and waterfall sides are independent."));
    TAutoConsoleVariable<float> CVarNetherEmissiveScale(TEXT("mcue.Nether.EmissiveScale"), 1.35f,
        TEXT("Emissive luminance multiplier for glowing Nether blocks (lava, shroomlight, glowstone, soul fire, portals)."));
    TAutoConsoleVariable<int32> CVarNetherParticles(TEXT("mcue.Nether.Particles"), 1,
        TEXT("Enable biome-specific ambient glowing Nether particles (embers, spores, soul dust, basalt ash)."));
    TAutoConsoleVariable<int32> CVarNetherRoofSky(TEXT("mcue.Nether.RoofSky"), 1,
        TEXT("Enable the psychedelic storm sky canopy when above the Nether bedrock roof (Y >= 127.5)."));
    TAutoConsoleVariable<int32> CVarNetherBiomeOverride(TEXT("mcue.Nether.BiomeOverride"), -1,
        TEXT("Override Nether biome look (-1 = auto, 1 = Wastes, 2 = CrimsonForest, 3 = WarpedForest, 4 = SoulSandValley, 5 = BasaltDeltas)."));

    constexpr float BiomeBlendTimeConstant = 1.8f;
    constexpr float LavaSeaHeightCm = 3100.0f;
    constexpr int32 MaxNetherParticles = 480;

    float Hash01(uint32 Seed)
    {
        Seed = (Seed ^ 61u) ^ (Seed >> 16);
        Seed *= 9u;
        Seed ^= Seed >> 4;
        Seed *= 0x27d4eb2du;
        Seed ^= Seed >> 15;
        return float(Seed & 0x00FFFFFFu) / float(0x01000000u);
    }

    FVector3f ToVec3f(const FLinearColor& C)
    {
        return FVector3f(C.R, C.G, C.B);
    }

    struct FNetherPostFrame
    {
        FVector3f CameraWorldMC = FVector3f::ZeroVector;
        float Clock = 0.0f;
        float MiddleGrey = 2.2f;
        float PsychedelicStrength = 1.0f;
        float VibranceAmount = 0.32f;
        float HeatHazeStrength = 1.0f;
        float RoofSkyWeight = 0.0f;
        float InLavaWeight = 0.0f;
        float FireResistance = 0.0f;
        float FogRangeBlocks = 128.0f;
        FVector3f ShadowSplitColor = FVector3f(0.42f, 0.08f, 0.55f);
        FVector3f HighlightSplitColor = FVector3f(1.18f, 0.62f, 0.22f);
        FVector3f HeatGlowColor = FVector3f(1.35f, 0.30f, 0.10f);
        FVector3f FarGlowColor = FVector3f(0.58f, 0.08f, 0.24f);
        bool bActive = false;
    };

    class FNetherPostPS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FNetherPostPS);
        SHADER_USE_PARAMETER_STRUCT(FNetherPostPS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, SceneColor)
            SHADER_PARAMETER_SAMPLER(SamplerState, SceneColorSampler)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, SceneDepth)
            SHADER_PARAMETER(FIntPoint, SceneColorMin)
            SHADER_PARAMETER(FIntPoint, SceneColorSize)
            SHADER_PARAMETER(FVector3f, CameraWorldMC)
            SHADER_PARAMETER(float, Clock)
            SHADER_PARAMETER(float, MiddleGrey)
            SHADER_PARAMETER(float, PsychedelicStrength)
            SHADER_PARAMETER(float, VibranceAmount)
            SHADER_PARAMETER(float, HeatHazeStrength)
            SHADER_PARAMETER(float, RoofSkyWeight)
            SHADER_PARAMETER(float, InLavaWeight)
            SHADER_PARAMETER(float, FireResistance)
            SHADER_PARAMETER(float, FogRangeBlocks)
            SHADER_PARAMETER(FVector3f, ShadowSplitColor)
            SHADER_PARAMETER(FVector3f, HighlightSplitColor)
            SHADER_PARAMETER(FVector3f, HeatGlowColor)
            SHADER_PARAMETER(FVector3f, FarGlowColor)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FNetherPostPS, "/MinecraftUEViewer/Private/McNetherPost.usf", "MainPS", SF_Pixel);

    bool IsEligibleGameView(const FSceneView& View)
    {
        return View.bIsGameView && !View.bIsSceneCapture && !View.bIsReflectionCapture &&
            !View.bIsPlanarReflection && !View.bIsOfflineRender &&
            !View.Family->EngineShowFlags.PathTracing && !View.Family->EngineShowFlags.VisualizeBuffer &&
            !View.Family->EngineShowFlags.RayTracingDebug &&
            IsFeatureLevelSupported(View.GetShaderPlatform(), ERHIFeatureLevel::SM5);
    }
}

class FBridgeNetherAtmosphere::FPostView final : public FWorldSceneViewExtension
{
public:
    FPostView(const FAutoRegister& AutoReg, UWorld* World)
        : FWorldSceneViewExtension(AutoReg, World) {}

    void SetFrame(const FNetherPostFrame& Frame)
    {
        const bool bWasActive = bGameActive;
        bGameActive = Frame.bActive;
        if (bGameActive || bWasActive)
        {
            ENQUEUE_RENDER_COMMAND(MinecraftNetherPostFrame)(
                [Self = StaticCastSharedRef<FPostView>(AsShared()), Frame](FRHICommandListImmediate&)
                {
                    Self->RenderFrame = Frame;
                });
        }
    }

    virtual bool IsActiveThisFrame_Internal(const FSceneViewExtensionContext& Context) const override
    {
        return bGameActive && FWorldSceneViewExtension::IsActiveThisFrame_Internal(Context);
    }

    // Run after CaveGlow (priority 2) so dark wall fill enters psychedelic grading & thermal haze cleanly.
    virtual int32 GetPriority() const override { return 1; }
    virtual void SetupViewFamily(FSceneViewFamily&) override {}
    virtual void SetupView(FSceneViewFamily&, FSceneView&) override {}
    virtual void BeginRenderViewFamily(FSceneViewFamily&) override {}

    virtual void PreRenderViewFamily_RenderThread(FRDGBuilder&, FSceneViewFamily&) override
    {
        Depths.Reset();
    }

    virtual void PrePostProcessPass_RenderThread(FRDGBuilder&, const FSceneView& View,
        const FPostProcessingInputs& Inputs) override
    {
        if (!RenderFrame.bActive || !Inputs.SceneTextures || !IsEligibleGameView(View))
        {
            return;
        }
        if (FRDGTextureRef Depth = Inputs.SceneTextures->GetParameters()->SceneDepthTexture)
        {
            Depths.Add(&View, Depth);
        }
    }

    virtual void SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& View,
        FPostProcessingPassDelegateArray& Callbacks, bool) override
    {
        // MotionBlur runs in linear HDR after temporal history capture and before Tonemap.
        if (Pass == EPostProcessingPass::MotionBlur && RenderFrame.bActive &&
            IsEligibleGameView(View) && Depths.Contains(&View))
        {
            Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FPostView::Composite));
        }
    }

private:
    FScreenPassTexture Composite(FRDGBuilder& Graph, const FSceneView& View, const FPostProcessMaterialInputs& Inputs)
    {
        FRDGTextureRef* DepthPtr = Depths.Find(&View);
        if (!DepthPtr || !(*DepthPtr))
        {
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }

        const FScreenPassTexture Scene = FScreenPassTexture::CopyFromSlice(Graph, Inputs.GetInput(EPostProcessMaterialInput::SceneColor));
        if (!Scene.IsValid())
        {
            return Scene;
        }

        FScreenPassRenderTarget Output = Inputs.OverrideOutput;
        if (!Output.IsValid())
        {
            Output = FScreenPassRenderTarget::CreateFromInput(Graph, Scene, ERenderTargetLoadAction::ENoAction,
                TEXT("Minecraft.NetherPost"));
        }

        const FNetherPostFrame& Frame = RenderFrame;
        auto* Parameters = Graph.AllocParameters<FNetherPostPS::FParameters>();
        Parameters->View = View.ViewUniformBuffer;
        Parameters->SceneColor = Scene.Texture;
        Parameters->SceneColorSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
        Parameters->SceneDepth = *DepthPtr;
        Parameters->SceneColorMin = Scene.ViewRect.Min;
        Parameters->SceneColorSize = Scene.ViewRect.Size();
        Parameters->CameraWorldMC = Frame.CameraWorldMC;
        Parameters->Clock = Frame.Clock;
        Parameters->MiddleGrey = Frame.MiddleGrey;
        Parameters->PsychedelicStrength = Frame.PsychedelicStrength;
        Parameters->VibranceAmount = Frame.VibranceAmount;
        Parameters->HeatHazeStrength = Frame.HeatHazeStrength;
        Parameters->RoofSkyWeight = Frame.RoofSkyWeight;
        Parameters->InLavaWeight = Frame.InLavaWeight;
        Parameters->FireResistance = Frame.FireResistance;
        Parameters->FogRangeBlocks = Frame.FogRangeBlocks;
        Parameters->ShadowSplitColor = Frame.ShadowSplitColor;
        Parameters->HighlightSplitColor = Frame.HighlightSplitColor;
        Parameters->HeatGlowColor = Frame.HeatGlowColor;
        Parameters->FarGlowColor = Frame.FarGlowColor;
        Parameters->RenderTargets[0] = Output.GetRenderTargetBinding();

        AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.NetherPost"), View, FScreenPassTextureViewport(Output),
            FScreenPassTextureViewport(Scene), TShaderMapRef<FNetherPostPS>(GetGlobalShaderMap(View.GetShaderPlatform())),
            Parameters);
        return MoveTemp(Output);
    }

    bool bGameActive = false;
    FNetherPostFrame RenderFrame;
    TMap<const FSceneView*, FRDGTextureRef> Depths;
};

FBridgeNetherAtmosphere::FBridgeNetherAtmosphere(AActor* InOwner)
    : OwnerActor(InOwner)
{
    if (InOwner && InOwner->GetWorld())
    {
        PostView = FSceneViewExtensions::NewExtension<FPostView>(InOwner->GetWorld());
    }
    CurrentStyle = GetBiomeStyle(BridgeWire::ENetherBiome::Wastes);
}

FBridgeNetherAtmosphere::~FBridgeNetherAtmosphere()
{
    if (PostView)
    {
        PostView->SetFrame(FNetherPostFrame{});
    }
    if (UProceduralMeshComponent* Mesh = ParticleMesh.Get())
    {
        Mesh->SetVisibility(false);
        Mesh->DestroyComponent();
    }
    ParticleMesh.Reset();
    ParticleMaterial.Reset();
}

bool FBridgeNetherAtmosphere::IsEnabled()
{
    return CVarNetherEnable.GetValueOnGameThread() != 0;
}

bool FBridgeNetherAtmosphere::IsLavaMergeEnabled()
{
    return IsEnabled() && CVarNetherLavaMerge.GetValueOnGameThread() != 0;
}

float FBridgeNetherAtmosphere::EmissiveScale()
{
    return IsEnabled() ? FMath::Clamp(CVarNetherEmissiveScale.GetValueOnGameThread(), 0.25f, 4.0f) : 1.0f;
}

const TCHAR* FBridgeNetherAtmosphere::BiomeName(BridgeWire::ENetherBiome Biome)
{
    using namespace BridgeWire;
    switch (Biome)
    {
    case ENetherBiome::Wastes: return TEXT("Wastes");
    case ENetherBiome::CrimsonForest: return TEXT("CrimsonForest");
    case ENetherBiome::WarpedForest: return TEXT("WarpedForest");
    case ENetherBiome::SoulSandValley: return TEXT("SoulSandValley");
    case ENetherBiome::BasaltDeltas: return TEXT("BasaltDeltas");
    default: return TEXT("Unknown");
    }
}

BridgeWire::ENetherBiome FBridgeNetherAtmosphere::ClassifyBiome(BridgeWire::ENetherBiome WireBiome, const FVector3f& FogRgb)
{
    using namespace BridgeWire;
    const int32 Override = CVarNetherBiomeOverride.GetValueOnGameThread();
    if (Override >= int32(ENetherBiome::Wastes) && Override <= int32(ENetherBiome::BasaltDeltas))
    {
        return static_cast<ENetherBiome>(Override);
    }
    if (WireBiome >= ENetherBiome::Wastes && WireBiome <= ENetherBiome::BasaltDeltas)
    {
        return WireBiome;
    }

    // Automatic fallback classification from vanilla Minecraft Nether FogRgb for legacy 72-byte packets.
    const float R = FMath::Max(0.0f, FogRgb.X);
    const float G = FMath::Max(0.0f, FogRgb.Y);
    const float B = FMath::Max(0.0f, FogRgb.Z);
    const float MaxC = FMath::Max3(R, G, B);
    const float MinC = FMath::Min3(R, G, B);

    // Basalt Deltas (#685F70): noticeably brighter, desaturated violet-grey.
    if (MaxC > 0.28f && MinC > 0.18f && B >= G)
    {
        return ENetherBiome::BasaltDeltas;
    }
    // Soul Sand Valley (#1B4745 / blue-teal): green and blue both clearly dominate red.
    if (G > R * 1.25f && B > R * 1.25f)
    {
        return ENetherBiome::SoulSandValley;
    }
    // Warped Forest (#1A051A): magenta-violet where blue closely matches red and both exceed green.
    if (B > G * 2.1f && B >= R * 0.55f)
    {
        return ENetherBiome::WarpedForest;
    }
    // Crimson Forest (#330303): deeper red with lower green than Wastes (#330808).
    if (R > 0.08f && G < 0.019f)
    {
        return ENetherBiome::CrimsonForest;
    }
    return ENetherBiome::Wastes;
}

FBridgeNetherAtmosphere::FBiomeStyle FBridgeNetherAtmosphere::GetBiomeStyle(BridgeWire::ENetherBiome Biome)
{
    using namespace BridgeWire;
    FBiomeStyle S;
    switch (Biome)
    {
    case ENetherBiome::CrimsonForest:
        S.UpperFogColor = FLinearColor(0.62f, 0.042f, 0.24f);
        S.UpperFogDensity = 0.0088f;
        S.LowerHazeColor = FLinearColor(1.30f, 0.19f, 0.14f);
        S.LowerHazeDensity = 0.030f;
        S.LowerHazeFalloff = 0.11f;
        S.VolumetricAlbedo = FLinearColor(1.00f, 0.26f, 0.56f);
        S.VolumetricEmissive = FLinearColor(0.0095f, 0.0012f, 0.0044f);
        S.VolumetricPhaseG = 0.55f;
        S.VolumetricExtinction = 0.96f;
        S.AmbientFloorHardware = FLinearColor(0.060f, 0.012f, 0.036f);
        S.AmbientFloorFallback = FLinearColor(0.24f, 0.060f, 0.125f);
        S.CaveGlowTint = FLinearColor(1.00f, 0.18f, 0.52f);
        S.ShadowSplitColor = FLinearColor(0.52f, 0.05f, 0.46f);
        S.HighlightSplitColor = FLinearColor(1.16f, 0.42f, 0.58f);
        S.HeatGlowColor = FLinearColor(1.32f, 0.22f, 0.28f);
        S.FarGlowColor = FLinearColor(0.72f, 0.06f, 0.36f);
        S.ParticlePrimaryColor = FLinearColor(1.00f, 0.18f, 0.62f);
        S.ParticleAccentColor = FLinearColor(1.00f, 0.66f, 0.14f);
        S.ParticleVelocityZ = -18.0f;
        S.ParticleDriftXY = 56.0f;
        S.ParticleSize = 4.4f;
        S.VibranceAmount = 0.35f;
        return S;

    case ENetherBiome::WarpedForest:
        // High-contrast psychedelic cool cyan/teal vs deep indigo shadow & warm lava highlights.
        S.UpperFogColor = FLinearColor(0.038f, 0.52f, 0.64f);
        S.UpperFogDensity = 0.0082f;
        S.LowerHazeColor = FLinearColor(0.06f, 0.78f, 0.72f);
        S.LowerHazeDensity = 0.024f;
        S.LowerHazeFalloff = 0.105f;
        S.VolumetricAlbedo = FLinearColor(0.22f, 0.96f, 0.92f);
        S.VolumetricEmissive = FLinearColor(0.0018f, 0.0092f, 0.0108f);
        S.VolumetricPhaseG = 0.60f;
        S.VolumetricExtinction = 0.88f;
        S.AmbientFloorHardware = FLinearColor(0.014f, 0.042f, 0.058f);
        S.AmbientFloorFallback = FLinearColor(0.065f, 0.165f, 0.215f);
        S.CaveGlowTint = FLinearColor(0.22f, 0.58f, 1.00f);
        S.ShadowSplitColor = FLinearColor(0.24f, 0.08f, 0.62f);
        S.HighlightSplitColor = FLinearColor(0.24f, 1.15f, 1.05f);
        S.HeatGlowColor = FLinearColor(0.14f, 0.85f, 0.78f);
        S.FarGlowColor = FLinearColor(0.06f, 0.48f, 0.68f);
        S.ParticlePrimaryColor = FLinearColor(0.12f, 1.00f, 0.88f);
        S.ParticleAccentColor = FLinearColor(1.00f, 0.74f, 0.18f);
        S.ParticleVelocityZ = 18.0f;
        S.ParticleDriftXY = 62.0f;
        S.ParticleSize = 4.2f;
        S.VibranceAmount = 0.36f;
        return S;

    case ENetherBiome::SoulSandValley:
        S.UpperFogColor = FLinearColor(0.048f, 0.34f, 0.68f);
        S.UpperFogDensity = 0.0085f;
        S.LowerHazeColor = FLinearColor(0.12f, 0.56f, 0.95f);
        S.LowerHazeDensity = 0.026f;
        S.LowerHazeFalloff = 0.105f;
        S.VolumetricAlbedo = FLinearColor(0.26f, 0.68f, 1.00f);
        S.VolumetricEmissive = FLinearColor(0.0018f, 0.0056f, 0.0120f);
        S.VolumetricPhaseG = 0.64f;
        S.VolumetricExtinction = 0.92f;
        S.AmbientFloorHardware = FLinearColor(0.014f, 0.032f, 0.062f);
        S.AmbientFloorFallback = FLinearColor(0.068f, 0.130f, 0.235f);
        S.CaveGlowTint = FLinearColor(0.28f, 0.50f, 1.00f);
        S.ShadowSplitColor = FLinearColor(0.16f, 0.10f, 0.62f);
        S.HighlightSplitColor = FLinearColor(0.36f, 0.88f, 1.20f);
        S.HeatGlowColor = FLinearColor(0.16f, 0.62f, 1.10f);
        S.FarGlowColor = FLinearColor(0.08f, 0.34f, 0.76f);
        S.ParticlePrimaryColor = FLinearColor(0.28f, 0.82f, 1.00f);
        S.ParticleAccentColor = FLinearColor(0.62f, 0.36f, 1.00f);
        S.ParticleVelocityZ = 38.0f;
        S.ParticleDriftXY = 44.0f;
        S.ParticleSize = 4.6f;
        S.VibranceAmount = 0.34f;
        return S;

    case ENetherBiome::BasaltDeltas:
        S.UpperFogColor = FLinearColor(0.26f, 0.18f, 0.36f);
        S.UpperFogDensity = 0.0098f;
        S.LowerHazeColor = FLinearColor(1.22f, 0.28f, 0.06f);
        S.LowerHazeDensity = 0.036f;
        S.LowerHazeFalloff = 0.12f;
        S.VolumetricAlbedo = FLinearColor(0.68f, 0.54f, 0.86f);
        S.VolumetricEmissive = FLinearColor(0.0055f, 0.0036f, 0.0080f);
        S.VolumetricPhaseG = 0.54f;
        S.VolumetricExtinction = 1.08f;
        S.AmbientFloorHardware = FLinearColor(0.036f, 0.024f, 0.052f);
        S.AmbientFloorFallback = FLinearColor(0.155f, 0.115f, 0.205f);
        S.CaveGlowTint = FLinearColor(0.58f, 0.32f, 0.92f);
        S.ShadowSplitColor = FLinearColor(0.32f, 0.14f, 0.56f);
        S.HighlightSplitColor = FLinearColor(1.16f, 0.58f, 0.24f);
        S.HeatGlowColor = FLinearColor(1.32f, 0.34f, 0.08f);
        S.FarGlowColor = FLinearColor(0.38f, 0.22f, 0.52f);
        S.ParticlePrimaryColor = FLinearColor(0.74f, 0.64f, 0.86f);
        S.ParticleAccentColor = FLinearColor(1.00f, 0.36f, 0.08f);
        S.ParticleVelocityZ = -58.0f;
        S.ParticleDriftXY = 115.0f;
        S.ParticleSize = 4.0f;
        S.VibranceAmount = 0.28f;
        return S;

    case ENetherBiome::Wastes:
    default:
        S.UpperFogColor = FLinearColor(0.48f, 0.058f, 0.16f);
        S.UpperFogDensity = 0.0072f;
        S.LowerHazeColor = FLinearColor(1.25f, 0.24f, 0.05f);
        S.LowerHazeDensity = 0.032f;
        S.LowerHazeFalloff = 0.11f;
        S.VolumetricAlbedo = FLinearColor(0.95f, 0.34f, 0.42f);
        S.VolumetricEmissive = FLinearColor(0.0082f, 0.0014f, 0.0028f);
        S.VolumetricPhaseG = 0.58f;
        S.VolumetricExtinction = 0.90f;
        S.AmbientFloorHardware = FLinearColor(0.055f, 0.015f, 0.032f);
        S.AmbientFloorFallback = FLinearColor(0.22f, 0.075f, 0.105f);
        S.CaveGlowTint = FLinearColor(0.95f, 0.24f, 0.56f);
        S.ShadowSplitColor = FLinearColor(0.42f, 0.08f, 0.55f);
        S.HighlightSplitColor = FLinearColor(1.18f, 0.62f, 0.22f);
        S.HeatGlowColor = FLinearColor(1.35f, 0.30f, 0.10f);
        S.FarGlowColor = FLinearColor(0.58f, 0.08f, 0.24f);
        S.ParticlePrimaryColor = FLinearColor(1.00f, 0.48f, 0.08f);
        S.ParticleAccentColor = FLinearColor(1.00f, 0.16f, 0.52f);
        S.ParticleVelocityZ = 92.0f;
        S.ParticleDriftXY = 48.0f;
        S.ParticleSize = 4.5f;
        S.VibranceAmount = 0.32f;
        return S;
    }
}

FBridgeNetherAtmosphere::FBiomeStyle FBridgeNetherAtmosphere::LerpStyle(const FBiomeStyle& A, const FBiomeStyle& B, float Alpha)
{
    FBiomeStyle Out;
    Out.UpperFogColor = FMath::Lerp(A.UpperFogColor, B.UpperFogColor, Alpha);
    Out.UpperFogDensity = FMath::Lerp(A.UpperFogDensity, B.UpperFogDensity, Alpha);
    Out.LowerHazeColor = FMath::Lerp(A.LowerHazeColor, B.LowerHazeColor, Alpha);
    Out.LowerHazeDensity = FMath::Lerp(A.LowerHazeDensity, B.LowerHazeDensity, Alpha);
    Out.LowerHazeFalloff = FMath::Lerp(A.LowerHazeFalloff, B.LowerHazeFalloff, Alpha);
    Out.VolumetricAlbedo = FMath::Lerp(A.VolumetricAlbedo, B.VolumetricAlbedo, Alpha);
    Out.VolumetricEmissive = FMath::Lerp(A.VolumetricEmissive, B.VolumetricEmissive, Alpha);
    Out.VolumetricPhaseG = FMath::Lerp(A.VolumetricPhaseG, B.VolumetricPhaseG, Alpha);
    Out.VolumetricExtinction = FMath::Lerp(A.VolumetricExtinction, B.VolumetricExtinction, Alpha);
    Out.AmbientFloorHardware = FMath::Lerp(A.AmbientFloorHardware, B.AmbientFloorHardware, Alpha);
    Out.AmbientFloorFallback = FMath::Lerp(A.AmbientFloorFallback, B.AmbientFloorFallback, Alpha);
    Out.CaveGlowTint = FMath::Lerp(A.CaveGlowTint, B.CaveGlowTint, Alpha);
    Out.ShadowSplitColor = FMath::Lerp(A.ShadowSplitColor, B.ShadowSplitColor, Alpha);
    Out.HighlightSplitColor = FMath::Lerp(A.HighlightSplitColor, B.HighlightSplitColor, Alpha);
    Out.HeatGlowColor = FMath::Lerp(A.HeatGlowColor, B.HeatGlowColor, Alpha);
    Out.FarGlowColor = FMath::Lerp(A.FarGlowColor, B.FarGlowColor, Alpha);
    Out.ParticlePrimaryColor = FMath::Lerp(A.ParticlePrimaryColor, B.ParticlePrimaryColor, Alpha);
    Out.ParticleAccentColor = FMath::Lerp(A.ParticleAccentColor, B.ParticleAccentColor, Alpha);
    Out.ParticleVelocityZ = FMath::Lerp(A.ParticleVelocityZ, B.ParticleVelocityZ, Alpha);
    Out.ParticleDriftXY = FMath::Lerp(A.ParticleDriftXY, B.ParticleDriftXY, Alpha);
    Out.ParticleSize = FMath::Lerp(A.ParticleSize, B.ParticleSize, Alpha);
    Out.VibranceAmount = FMath::Lerp(A.VibranceAmount, B.VibranceAmount, Alpha);
    return Out;
}

void FBridgeNetherAtmosphere::UpdateState(const BridgeWire::FEnvironmentState& State, const FVector& CameraPositionMC,
    float DeltaSeconds)
{
    EffectiveBiome = ClassifyBiome(State.NetherBiome, State.FogRgb);
    const FBiomeStyle Target = GetBiomeStyle(EffectiveBiome);
    if (!bStyleInitialized || DeltaSeconds <= 0.0f)
    {
        CurrentStyle = Target;
        bStyleInitialized = true;
    }
    else
    {
        const float Alpha = 1.0f - FMath::Exp(-DeltaSeconds / BiomeBlendTimeConstant);
        CurrentStyle = LerpStyle(CurrentStyle, Target, Alpha);
    }

    const float TargetRoof = CVarNetherRoofSky.GetValueOnGameThread() != 0
        ? FMath::SmoothStep(126.5f, 130.0f, float(CameraPositionMC.Y)) : 0.0f;
    const float TargetFireRes = (State.FireResistance > 0.0f)
        ? FMath::Clamp(State.FireResistance, 0.0f, 1.0f)
        : ((State.NetherFlags & BridgeWire::NetherFlagFireResistance) != 0 ? 1.0f : 0.0f);
    const float TargetInLava = State.Medium == BridgeWire::ECameraMedium::InLava ? 1.0f : 0.0f;

    if (!bActive || DeltaSeconds <= 0.0f)
    {
        RoofSkyWeight = TargetRoof;
        FireResistance = TargetFireRes;
        InLavaWeight = TargetInLava;
    }
    else
    {
        const float FastAlpha = 1.0f - FMath::Exp(-DeltaSeconds * 8.0f);
        RoofSkyWeight = FMath::Lerp(RoofSkyWeight, TargetRoof, FastAlpha);
        FireResistance = FMath::Lerp(FireResistance, TargetFireRes, FastAlpha);
        InLavaWeight = FMath::Lerp(InLavaWeight, TargetInLava, 1.0f - FMath::Exp(-DeltaSeconds * 14.0f));
    }
    bActive = true;
}

void FBridgeNetherAtmosphere::ApplyEffects(const BridgeWire::FEnvironmentState& State, const ACameraActor* Camera,
    const FVector& CameraPositionMC, float AnimationDt, float Clock, float EnvBaseEV,
    int32 ViewDistance, int32 QualityTier, bool bHardwareLighting, bool bLumenGi,
    UExponentialHeightFogComponent& TerrainFog)
{
    const bool bInLava = State.Medium == BridgeWire::ECameraMedium::InLava;
    const float EffectiveViewCm = float(FMath::Max(6, ViewDistance)) * 1600.0f;
    const float FogMul = FMath::Clamp(BridgeQuality::FogDensityScale(), 0.15f, 2.0f);
    const float RoofFade = 1.0f - RoofSkyWeight;

    bFogDirty = true;
    if (bInLava)
    {
        const float FireRes = FMath::Clamp(FireResistance, 0.0f, 1.0f);
        const FLinearColor LavaFogColor = FMath::Lerp(
            FLinearColor(1.15f, 0.22f, 0.03f) * 14.0f,
            FLinearColor(1.10f, 0.36f, 0.08f) * 3.8f,
            FireRes);
        TerrainFog.SetFogInscatteringColor(LavaFogColor);
        TerrainFog.SetDirectionalInscatteringColor(FLinearColor::Black);
        TerrainFog.SetFogDensity(FMath::Lerp(4.2f, 0.22f, FireRes));
        TerrainFog.SetFogHeightFalloff(0.001f);
        TerrainFog.SetStartDistance(FMath::Lerp(15.0f, 120.0f, FireRes));
        TerrainFog.SetFogMaxOpacity(FMath::Lerp(1.0f, 0.92f, FireRes));

        FExponentialHeightFogData ClearSecond;
        ClearSecond.FogDensity = 0.0f;
        ClearSecond.FogHeightFalloff = 0.2f;
        ClearSecond.FogHeightOffset = 0.0f;
        TerrainFog.SetSecondFogData(ClearSecond);
        TerrainFog.SetVolumetricFog(false);
        TerrainFog.SetVolumetricFogAlbedo(FColor::White);
        TerrainFog.SetVolumetricFogEmissive(FLinearColor::Black);
    }
    else
    {
        const float StartDistCm = FMath::Clamp(EffectiveViewCm * 0.26f, 2800.0f, 9600.0f);
        const float UpperScale = 1.25f * FMath::Lerp(0.42f, 1.0f, RoofFade);
        // Subtle low-altitude color warmth blended into the primary fog when camera descends near the lava sea.
        const float LowCamWarmth = (1.0f - FMath::SmoothStep(34.0f, 58.0f, float(CameraPositionMC.Y))) * RoofFade * 0.32f;
        const FLinearColor PrimaryFogColor = FMath::Lerp(CurrentStyle.UpperFogColor, CurrentStyle.LowerHazeColor * 0.72f, LowCamWarmth);

        TerrainFog.SetFogInscatteringColor(PrimaryFogColor * UpperScale);
        TerrainFog.SetDirectionalInscatteringColor(FLinearColor::Black);
        TerrainFog.SetFogDensity(CurrentStyle.UpperFogDensity * FogMul * FMath::Lerp(0.16f, 1.0f, RoofFade));
        TerrainFog.SetFogHeightFalloff(0.008f);
        TerrainFog.SetStartDistance(FMath::Lerp(StartDistCm * 1.45f, StartDistCm, RoofFade));
        TerrainFog.SetFogMaxOpacity(FMath::Lerp(0.28f, 0.88f, RoofFade) * FMath::Clamp(FogMul, 0.0f, 1.0f));

        // Second fog layer anchored precisely at the Y=31 lava sea plane (Z = 3100 cm).
        FExponentialHeightFogData LavaHaze;
        LavaHaze.FogDensity = CurrentStyle.LowerHazeDensity * FogMul * RoofFade;
        LavaHaze.FogHeightFalloff = CurrentStyle.LowerHazeFalloff;
        LavaHaze.FogHeightOffset = LavaSeaHeightCm - float(TerrainFog.GetComponentLocation().Z);
        TerrainFog.SetSecondFogData(LavaHaze);

        static const IConsoleVariable* EngineVolFog = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VolumetricFog"));
        const bool bUseVolFog = CVarNetherVolumetricFog.GetValueOnGameThread() != 0 &&
            EngineVolFog && EngineVolFog->GetBool() &&
            (bHardwareLighting || bLumenGi || QualityTier >= 1) && RoofFade > 0.05f;
        TerrainFog.SetVolumetricFog(bUseVolFog);
        if (bUseVolFog)
        {
            TerrainFog.SetVolumetricFogDistance(FMath::Clamp(EffectiveViewCm * 0.90f, 18000.0f, 34000.0f));
            TerrainFog.SetVolumetricFogScatteringDistribution(CurrentStyle.VolumetricPhaseG);
            TerrainFog.SetVolumetricFogExtinctionScale(CurrentStyle.VolumetricExtinction * FogMul * RoofFade);
            TerrainFog.SetVolumetricFogAlbedo(CurrentStyle.VolumetricAlbedo.ToFColor(true));
            TerrainFog.SetVolumetricFogEmissive(CurrentStyle.VolumetricEmissive * RoofFade);
        }
        else
        {
            TerrainFog.SetVolumetricFogAlbedo(FColor::White);
            TerrainFog.SetVolumetricFogEmissive(FLinearColor::Black);
        }
    }
    TerrainFog.SetVisibility(true);

    // Update biome-specific ambient glowing particles.
    const bool bWantParticles = CVarNetherParticles.GetValueOnGameThread() != 0 &&
        !bInLava && State.Medium != BridgeWire::ECameraMedium::PowderSnow &&
        RoofFade > 0.12f && Camera != nullptr;
    TickParticles(Camera, AnimationDt, Clock, EnvBaseEV, QualityTier, bWantParticles);

    // Push RDG post-processing frame parameters.
    if (PostView)
    {
        FNetherPostFrame Frame;
        Frame.bActive = true;
        Frame.CameraWorldMC = FVector3f(CameraPositionMC);
        Frame.Clock = Clock;
        Frame.MiddleGrey = 0.18f * FMath::Exp2(FMath::Clamp(EnvBaseEV, 1.5f, 10.0f));
        Frame.PsychedelicStrength = FMath::Clamp(CVarNetherPsychedelic.GetValueOnGameThread(), 0.0f, 2.0f);
        Frame.VibranceAmount = CurrentStyle.VibranceAmount;
        Frame.HeatHazeStrength = FMath::Clamp(CVarNetherHeatHaze.GetValueOnGameThread(), 0.0f, 2.0f);
        Frame.RoofSkyWeight = RoofSkyWeight;
        Frame.InLavaWeight = InLavaWeight;
        Frame.FireResistance = FireResistance;
        Frame.FogRangeBlocks = FMath::Max(32.0f, float(FMath::Max(6, ViewDistance)) * 16.0f);
        Frame.ShadowSplitColor = ToVec3f(CurrentStyle.ShadowSplitColor);
        Frame.HighlightSplitColor = ToVec3f(CurrentStyle.HighlightSplitColor);
        Frame.HeatGlowColor = ToVec3f(CurrentStyle.HeatGlowColor);
        Frame.FarGlowColor = ToVec3f(CurrentStyle.FarGlowColor);
        PostView->SetFrame(Frame);
    }
}

void FBridgeNetherAtmosphere::Deactivate(UExponentialHeightFogComponent* TerrainFog)
{
    if (PostView)
    {
        PostView->SetFrame(FNetherPostFrame{});
    }
    if (UProceduralMeshComponent* Mesh = ParticleMesh.Get())
    {
        Mesh->SetVisibility(false);
    }
    if (bFogDirty && TerrainFog)
    {
        FExponentialHeightFogData DefaultSecond;
        DefaultSecond.FogDensity = 0.0f;
        DefaultSecond.FogHeightFalloff = 0.2f;
        DefaultSecond.FogHeightOffset = 0.0f;
        TerrainFog->SetSecondFogData(DefaultSecond);
        TerrainFog->SetVolumetricFogAlbedo(FColor::White);
        TerrainFog->SetVolumetricFogEmissive(FLinearColor::Black);
        bFogDirty = false;
    }
    bActive = false;
    bStyleInitialized = false;
    bHasParticleCam = false;
    RoofSkyWeight = 0.0f;
    FireResistance = 0.0f;
    InLavaWeight = 0.0f;
}

FLinearColor FBridgeNetherAtmosphere::GetAmbientFloorColor(bool bHardwareLighting) const
{
    return bHardwareLighting ? CurrentStyle.AmbientFloorHardware : CurrentStyle.AmbientFloorFallback;
}

FLinearColor FBridgeNetherAtmosphere::GetCaveGlowTint() const
{
    return CurrentStyle.CaveGlowTint;
}

float FBridgeNetherAtmosphere::GetCaveGlowStrength(bool bHardwareLighting) const
{
    const float RoofFade = 1.0f - RoofSkyWeight;
    const float BaseStrength = FMath::Max(0.45f, BridgeQuality::CaveBrightnessScale() * 0.85f);
    return BaseStrength * (bHardwareLighting ? 1.0f : 0.40f) * RoofFade;
}

FLinearColor FBridgeNetherAtmosphere::GetInLavaSceneColorTint() const
{
    return FMath::Lerp(
        FLinearColor(1.0f, 0.56f, 0.26f),
        FLinearColor(1.0f, 0.78f, 0.54f),
        FMath::Clamp(FireResistance, 0.0f, 1.0f));
}

void FBridgeNetherAtmosphere::EnsureParticlesCreated()
{
    if (ParticleMesh.IsValid())
    {
        return;
    }
    AActor* Owner = OwnerActor.Get();
    if (!Owner || !Owner->GetRootComponent())
    {
        return;
    }
    UProceduralMeshComponent* Mesh = NewObject<UProceduralMeshComponent>(Owner, TEXT("MinecraftNetherParticles"));
    if (!Mesh)
    {
        return;
    }
    Mesh->SetupAttachment(Owner->GetRootComponent());
    Mesh->SetMobility(EComponentMobility::Movable);
    Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Mesh->SetCastShadow(false);
    Mesh->bAffectDistanceFieldLighting = false;
    Mesh->bAffectDynamicIndirectLighting = false;
    Mesh->bCastDynamicShadow = false;
    Mesh->SetVisibility(false);

    if (UMaterialInterface* PrecipBase = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McPrecipitation.M_McPrecipitation")))
    {
        PrecipBase->EnsureIsComplete();
        UMaterialInstanceDynamic* Mat = UMaterialInstanceDynamic::Create(PrecipBase, Owner);
        if (Mat)
        {
            // Mode 1 = soft radial glowing orb alpha mask with per-vertex color & luminance scaling.
            Mat->SetScalarParameterValue(TEXT("PrecipMode"), 1.0f);
            Mat->SetVectorParameterValue(TEXT("PrecipTint"), FLinearColor(1.0f, 1.0f, 1.0f, 0.92f));
            Mat->SetScalarParameterValue(TEXT("PrecipLuminance"), 4.5f);
            Mesh->SetMaterial(0, Mat);
            ParticleMaterial.Reset(Mat);
        }
    }

    Mesh->RegisterComponent();
    ParticleMesh.Reset(Mesh);

    Particles.Reset(MaxNetherParticles);
    for (int32 I = 0; I < MaxNetherParticles; ++I)
    {
        const float Angle = Hash01(uint32(I * 5 + 17)) * UE_TWO_PI;
        const float Radius = FMath::Sqrt(Hash01(uint32(I * 7 + 31))) * 2400.0f; // 24m radius
        const float Z = (Hash01(uint32(I * 11 + 53)) - 0.38f) * 2400.0f;        // -9m .. +15m
        Particles.Add({
            FVector(FMath::Cos(Angle) * Radius, FMath::Sin(Angle) * Radius, Z),
            0.65f + 0.70f * Hash01(uint32(I * 13 + 71)),
            Hash01(uint32(I * 17 + 97)) * UE_TWO_PI,
            0.65f + 0.85f * Hash01(uint32(I * 19 + 113)),
            Hash01(uint32(I * 23 + 131)) > 0.72f
        });
    }
}

void FBridgeNetherAtmosphere::TickParticles(const ACameraActor* Camera, float AnimationDt, float Clock,
    float EnvBaseEV, int32 QualityTier, bool bVisible)
{
    if (!bVisible || !Camera)
    {
        bHasParticleCam = false;
        if (UProceduralMeshComponent* Mesh = ParticleMesh.Get())
        {
            Mesh->SetVisibility(false);
        }
        return;
    }

    EnsureParticlesCreated();
    UProceduralMeshComponent* Mesh = ParticleMesh.Get();
    UMaterialInstanceDynamic* Mat = ParticleMaterial.Get();
    if (!Mesh || !Mat || Particles.IsEmpty())
    {
        return;
    }

    static constexpr int32 TierCounts[] = {240, 360, 440, 480, 480};
    const int32 ActiveCount = FMath::Min(Particles.Num(), TierCounts[FMath::Clamp(QualityTier, 0, 4)]);
    const float RoofFade = 1.0f - RoofSkyWeight;

    // Match particle emissive luminance to current Nether exposure so orbs glow vividly without blowing out.
    const float EnvMiddleGrey = 0.18f * FMath::Exp2(FMath::Clamp(EnvBaseEV, 1.8f, 8.0f));
    const float PsyScale = FMath::Clamp(CVarNetherPsychedelic.GetValueOnGameThread(), 0.25f, 1.8f);
    Mat->SetScalarParameterValue(TEXT("PrecipLuminance"), FMath::Clamp(EnvMiddleGrey * 2.4f * PsyScale, 1.8f, 18.0f));

    const FVector CamUE = Camera->GetActorLocation();
    const FVector CamFwd = Camera->GetActorForwardVector();
    const FVector CamRight = Camera->GetActorRightVector();
    const FVector CamUp = Camera->GetActorUpVector();

    constexpr float RadiusMax = 2400.0f;
    constexpr float RadiusMaxSq = RadiusMax * RadiusMax;
    constexpr float ZMin = -900.0f;
    constexpr float ZMax = 1500.0f;
    constexpr float SpanZ = ZMax - ZMin;

    // Subtract camera motion so embers and spores stay anchored in 3D world space as the player moves through them.
    FVector CamDelta = FVector::ZeroVector;
    if (bHasParticleCam)
    {
        const FVector RawDelta = CamUE - LastParticleCamUE;
        if (RawDelta.SizeSquared() < RadiusMaxSq)
        {
            CamDelta = RawDelta;
        }
    }
    LastParticleCamUE = CamUE;
    bHasParticleCam = true;

    TArray<FVector> Verts;
    TArray<int32> Tris;
    TArray<FVector2D> UVs;
    TArray<FLinearColor> Colors;
    Verts.Reserve(ActiveCount * 4);
    Tris.Reserve(ActiveCount * 6);
    UVs.Reserve(ActiveCount * 4);
    Colors.Reserve(ActiveCount * 4);

    for (int32 I = 0; I < ActiveCount; ++I)
    {
        FAmbientParticle& P = Particles[I];
        P.OffsetUE -= CamDelta;
        if (AnimationDt > 0.0f)
        {
            const float SwirlX = FMath::Sin(Clock * (0.75f + 0.35f * P.SpeedScale) + P.Phase) * CurrentStyle.ParticleDriftXY;
            const float SwirlY = FMath::Cos(Clock * (0.62f + 0.30f * P.SpeedScale) + P.Phase * 1.37f) * CurrentStyle.ParticleDriftXY;
            const float WindBiasX = CurrentStyle.ParticleVelocityZ < -30.0f ? 65.0f : 12.0f;
            const float WindBiasY = CurrentStyle.ParticleVelocityZ < -30.0f ? 32.0f : -8.0f;
            P.OffsetUE += FVector(SwirlX + WindBiasX, SwirlY + WindBiasY, CurrentStyle.ParticleVelocityZ * P.SpeedScale) * AnimationDt;
        }
        if (P.OffsetUE.Z < ZMin || P.OffsetUE.Z > ZMax)
        {
            P.OffsetUE.Z = ZMin + FMath::Fmod(FMath::Fmod(P.OffsetUE.Z - ZMin, SpanZ) + SpanZ, SpanZ);
        }
        const double RadialSq = P.OffsetUE.X * P.OffsetUE.X + P.OffsetUE.Y * P.OffsetUE.Y;
        if (RadialSq > RadiusMaxSq)
        {
            const double InvLen = FMath::InvSqrt(RadialSq);
            const double WrapR = FMath::Min(RadiusMax * 0.94, FMath::Max(180.0, 2.0 * RadiusMax - RadialSq * InvLen));
            P.OffsetUE.X = -P.OffsetUE.X * InvLen * WrapR;
            P.OffsetUE.Y = -P.OffsetUE.Y * InvLen * WrapR;
        }

        if (FVector::DotProduct(P.OffsetUE, CamFwd) < -120.0)
        {
            continue;
        }

        const float Dist = float(P.OffsetUE.Size());
        const float NearFade = FMath::SmoothStep(110.0f, 290.0f, Dist);
        const float FarFade = 1.0f - FMath::SmoothStep(1550.0f, RadiusMax, Dist);
        const float Pulse = 0.45f + 0.55f * FMath::Sin(Clock * (1.8f + 1.4f * P.SpeedScale) + P.Phase * 2.1f);
        const float Alpha = NearFade * FarFade * Pulse * RoofFade * 0.88f;
        if (Alpha <= 0.02f)
        {
            continue;
        }

        const double HalfS = double(CurrentStyle.ParticleSize * P.SizeScale) * (0.85 + 0.30 * Pulse);
        const FVector Local = P.OffsetUE;
        const int32 Base = Verts.Num();
        Verts.Append({
            Local - CamRight * HalfS - CamUp * HalfS,
            Local + CamRight * HalfS - CamUp * HalfS,
            Local + CamRight * HalfS + CamUp * HalfS,
            Local - CamRight * HalfS + CamUp * HalfS
        });
        UVs.Append({FVector2D(0.0, 0.0), FVector2D(1.0, 0.0), FVector2D(1.0, 1.0), FVector2D(0.0, 1.0)});

        const FLinearColor& BaseCol = P.bAccent ? CurrentStyle.ParticleAccentColor : CurrentStyle.ParticlePrimaryColor;
        const FLinearColor Col(BaseCol.R, BaseCol.G, BaseCol.B, Alpha);
        Colors.Append({Col, Col, Col, Col});
        Tris.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
    }

    if (!Verts.IsEmpty())
    {
        Mesh->SetWorldLocation(CamUE);
        Mesh->CreateMeshSection_LinearColor(0, Verts, Tris, {}, UVs, Colors, {}, false);
        Mesh->SetVisibility(true);
    }
    else
    {
        Mesh->SetVisibility(false);
    }
}
