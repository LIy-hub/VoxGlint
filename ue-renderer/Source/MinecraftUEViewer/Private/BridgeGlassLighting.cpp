#include "BridgeGlassLighting.h"
#include "BridgeGlassSun.h"

#if VOXGLINT_NATIVE_LIGHTS
#include "ColoredTransmissionParameters.h"
#include "EngineModule.h"
#include "Engine/World.h"
#include "TextureResource.h"
#include "PixelShaderUtils.h"
#include "RendererInterface.h"
#include "SceneRendering.h"
#else
#include "Algo/AllOf.h"
#include "BridgeQuality.h"
#include "BridgeQualityPresetPolicy.h"
#include "Engine/GameViewportClient.h"
#include "UnrealClient.h"
#include "Engine/World.h"
#include "TextureResource.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Rendering/SkyAtmosphereCommonData.h"
#endif
#include "Engine/Texture2D.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RHIGlobals.h"

#include <algorithm>

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftGlassLighting, Log, All);

namespace
{
    constexpr int32 TextureWidth = 512;
    constexpr float BlockCm = float(BridgeWire::BlockSize);

    TAutoConsoleVariable<int32> GlassLightingEnabled(TEXT("mcue.Glass.Lighting"), 1,
        TEXT("Direct glass filtering: 0 off, 1 physical, 2 projected sunlight, 3 sunlight and two local windows."));
#if !VOXGLINT_NATIVE_LIGHTS

#if MC_GLASS_RGB
    TAutoConsoleVariable<int32> LocalCubeFace(TEXT("mcue.Shadows.LocalCubeFace"), 0,
        TEXT("Local shadow cube face cap under sustained high light counts. 0=automatic, "
            "512/640/768/896=compact, 1024=preserve full resolution. Does not affect virtual shadows."));
#endif
    TAutoConsoleVariable<int32> GlassLocalRayShadowBudget(TEXT("mcue.Glass.LocalRayShadowBudget"), 12,
        TEXT("Maximum affected local light samples using hardware ray traced shadows. "
            "-1 uses hardware when available, 0 uses native shadow maps, positive values switch to shadow maps above budget."));

    int32 LocalRayShadowBudget()
    {
        static const TOptional<int32> Override = []
        {
            int32 Budget;
            if (FParse::Value(FCommandLine::Get(), TEXT("BridgeGlassLocalRayShadowBudget="), Budget))
            {
                return TOptional<int32>(Budget);
            }
            return TOptional<int32>();
        }();
        return FMath::Max(-1, Override.Get(GlassLocalRayShadowBudget.GetValueOnGameThread()));
    }

    uint8 VisibleChannels(const FLinearColor& Color)
    {
        return (Color.R > 0.f ? 1u : 0u) | (Color.G > 0.f ? 2u : 0u) | (Color.B > 0.f ? 4u : 0u);
    }

    int32 SamplesPerEmitter(const ULightComponent& Light)
    {
        return Light.IsA<URectLightComponent>() ? 4 : 1;
    }

    FLinearColor Parameter(const FVector3f& Value, float W = 0.f)
    {
        return FLinearColor(Value.X, Value.Y, Value.Z, W);
    }
#endif

    float Extinction(float T, float ReferenceDepth)
    {
        // Reserve a negative value for exact zero transmission through any positive thickness.
        return T == 0.f ? -1.f : float(FMath::Min(1.e30, -FMath::Log2(double(T)) / double(ReferenceDepth)));
    }

    FIntPoint PlanarAxes(int32 Normal)
    {
        return FIntPoint((Normal + 1) % 3, (Normal + 2) % 3);
    }

#if !VOXGLINT_NATIVE_LIGHTS
    void ApplyWaterCaustics(UMaterialInstanceDynamic& Target, UMaterialInterface* Function)
    {
        auto* Source = Cast<UMaterialInstanceDynamic>(Function);
        const FName Strength(TEXT("P2CausticStrength"));
        const float Factor = Source ? Source->K2_GetScalarParameterValue(Strength) : 0.f;
        Target.SetScalarParameterValue(Strength, Factor);
        if (Factor <= 0.f)
        {
            return;
        }
        for (const FName Name : {FName(TEXT("P2GridOriginCm")), FName(TEXT("P2ShadowCenterM")),
            FName(TEXT("P2SunAir")), FName(TEXT("P2SunWater")), FName(TEXT("P2PatternPhaseM"))})
        {
            Target.SetVectorParameterValue(Name, Source->K2_GetVectorParameterValue(Name));
        }
        for (const FName Name : {FName(TEXT("P2WaterGrid")), FName(TEXT("P2AirShadow")),
            FName(TEXT("P2WaterShadow")), FName(TEXT("CausticsTex"))})
        {
            Target.SetTextureParameterValue(Name, Source->K2_GetTextureParameterValue(Name));
        }
        const FName Radius(TEXT("P2ShadowRadiusM"));
        Target.SetScalarParameterValue(Radius, Source->K2_GetScalarParameterValue(Radius));
    }
#endif
}

#if VOXGLINT_NATIVE_LIGHTS
class FMcGlassViewPS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcGlassViewPS);
    SHADER_USE_PARAMETER_STRUCT(FMcGlassViewPS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, OpaqueDepth)
        SHADER_PARAMETER_STRUCT_INCLUDE(FColoredTransmissionParameters, Glass)
        RENDER_TARGET_BINDING_SLOTS()
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(P.Platform);
    }
};
IMPLEMENT_GLOBAL_SHADER(FMcGlassViewPS, "/MinecraftUEViewer/Private/McGlassView.usf", "MainPS", SF_Pixel);

// Direct lighting traces from the receiver to the light. The separate segment
// from the eye to the receiver also filters a bright background (including sky).
class FBridgeGlassScene
{
public:
    explicit FBridgeGlassScene(FSceneInterface* InScene) : Scene(InScene) {}
    FSceneInterface* const Scene;

    void Publish(FTextureResource* Resource, FVector InOrigin, uint32 InCount, FBox3f InBounds)
    {
        check(IsInRenderingThread());
        SetColoredTransmission(Scene, Resource, InOrigin, BlockCm, InCount, InBounds);
        Volumes = Resource ? Resource->TextureRHI : FTextureRHIRef();
        Origin = InOrigin;
        Count = InCount;
        Bounds = InBounds;
        if (Volumes && Count)
        {
            if (!Handle.IsValid())
                Handle = GetRendererModule().RegisterPostOpaqueRenderDelegate(
                    FPostOpaqueRenderDelegate::CreateRaw(this, &FBridgeGlassScene::Render));
        }
        else if (Handle.IsValid())
        {
            GetRendererModule().RemovePostOpaqueRenderDelegate(Handle);
            Handle.Reset();
        }
    }

    void Clear() { Publish(nullptr, FVector::ZeroVector, 0, FBox3f(ForceInit)); }

private:
    void Render(FPostOpaqueRenderParameters& Pass)
    {
        const FViewInfo& View = *Pass.View;
        if (View.Family->Scene != Scene || !View.bIsGameView || View.bIsSceneCapture || View.bIsReflectionCapture ||
            !View.IsPerspectiveProjection() || View.Family->EngineShowFlags.PathTracing ||
            !Pass.ColorTexture || !Pass.DepthTexture || Pass.ViewportRect.IsEmpty() ||
            View.GetFeatureLevel() < ERHIFeatureLevel::SM5 || !IsUsingGBuffers(View.GetShaderPlatform())) return;
        if (!View.ViewFrustum.IntersectBox(Origin + FVector(Bounds.GetCenter()) * BlockCm,
            FVector(Bounds.GetExtent()) * BlockCm)) return;

        FRDGBuilder& Graph = *Pass.GraphBuilder;
        auto* P = Graph.AllocParameters<FMcGlassViewPS::FParameters>();
        P->View = View.ViewUniformBuffer;
        P->OpaqueDepth = Pass.DepthTexture;
        P->Glass.CTVolumes = Volumes;
        P->Glass.CTOriginScale = FVector4f(FVector3f(Origin + View.ViewMatrices.GetPreViewTranslation()), 1.f / BlockCm);
        P->Glass.CTCount = Count;
        P->Glass.CTMin = Bounds.Min;
        P->Glass.CTMax = Bounds.Max;
        P->RenderTargets[0] = FRenderTargetBinding(Pass.ColorTexture, ERenderTargetLoadAction::ELoad);
        const auto* Map = GetGlobalShaderMap(View.GetFeatureLevel());
        FPixelShaderUtils::AddFullscreenPass(Graph, Map, RDG_EVENT_NAME("Minecraft glass view transmission"),
            TShaderMapRef<FMcGlassViewPS>(Map), P, Pass.ViewportRect,
            TStaticBlendState<CW_RGB, BO_Add, BF_DestColor, BF_Zero>::GetRHI());
    }

    FDelegateHandle Handle;
    FTextureRHIRef Volumes;
    FVector Origin;
    FBox3f Bounds;
    uint32 Count = 0;
};
#endif

bool FBridgeGlassLighting::Receive(const FIntVector& Section, BridgeWire::FReader Reader, int32 Size, bool bDefer)
{
    using namespace BridgeWire;
    if (Size < SectionGlassHeaderBytes - 16)
    {
        return false;
    }
    const uint16 Part = Reader.U16();
    const uint16 Parts = Reader.U16();
    const uint16 MaterialCount = Reader.U16();
    const uint16 BoxCount = Reader.U16();
    if (Parts == 0 || Parts > MaxGlassParts || Part >= Parts || MaterialCount > MaxGlassPartEntries ||
        BoxCount > MaxGlassPartEntries || Size != SectionGlassHeaderBytes - 16 +
            MaterialCount * GlassMaterialBytes + BoxCount * GlassBoxBytes ||
        (BoxCount == 0 && (Part != 0 || Parts != 1 || MaterialCount != 0)))
    {
        return false;
    }

    TArray<FVector3f> Materials;
    Materials.Reserve(MaterialCount);
    for (uint16 I = 0; I < MaterialCount; ++I)
    {
        const float R = Reader.Float();
        const float G = Reader.Float();
        const float B = Reader.Float();
        const float Depth = Reader.Float();
        if (!(R >= 0.f && R <= 1.f && G >= 0.f && G <= 1.f && B >= 0.f && B <= 1.f &&
            Depth > 0.f && FMath::IsFinite(Depth)))
        {
            return false;
        }
        Materials.Emplace(Extinction(R, Depth), Extinction(G, Depth), Extinction(B, Depth));
    }

    TArray<FVolume> Volumes;
    Volumes.Reserve(BoxCount);
    for (uint16 I = 0; I < BoxCount; ++I)
    {
        const uint16 Cell = Reader.U16();
        const uint16 Material = Reader.U16();
        const float X0 = Reader.Float(), Y0 = Reader.Float(), Z0 = Reader.Float();
        const float X1 = Reader.Float(), Y1 = Reader.Float(), Z1 = Reader.Float();
        if (Cell >= 4096 || Material >= MaterialCount ||
            !FMath::IsFinite(X0) || !FMath::IsFinite(Y0) || !FMath::IsFinite(Z0) ||
            !FMath::IsFinite(X1) || !FMath::IsFinite(Y1) || !FMath::IsFinite(Z1) ||
            !(X0 < X1 && Y0 < Y1 && Z0 < Z1))
        {
            return false;
        }
        if (Materials[Material] != FVector3f::ZeroVector)
        {
            const float X = Cell & 15u;
            const float Y = (Cell >> 4u) & 15u;
            const float Z = (Cell >> 8u) & 15u;
            Volumes.Add({FVector3f(Z + Z0, -(X + X1), Y + Y0), FVector3f(Z + Z1, -(X + X0), Y + Y1), Materials[Material]});
        }
    }

    if (Parts > 1)
    {
        FPendingSection* State = Pending.Find(Section);
        if (Part == 0)
        {
            State = &Pending.Add(Section, FPendingSection{0, Parts, {}});
        }
        if (!State || State->Parts != Parts || State->Next != Part)
        {
            return false;
        }
        State->Volumes.Append(MoveTemp(Volumes));
        if (++State->Next < Parts)
        {
            return true;
        }
        Volumes = MoveTemp(State->Volumes);
    }
    Pending.Remove(Section);

    if (bDefer)
    {
        AwaitingMesh.Add(Section, MoveTemp(Volumes));
    }
    else
    {
        AwaitingMesh.Remove(Section);
        Staged.Remove(Section);
        SetSection(Section, MoveTemp(Volumes));
    }
    return true;
}

void FBridgeGlassLighting::BindDeferredSection(const FIntVector& Section)
{
    TArray<FVolume> Volumes;
    if (AwaitingMesh.RemoveAndCopyValue(Section, Volumes))
    {
        Staged.Add(Section, MoveTemp(Volumes));
    }
}

void FBridgeGlassLighting::CommitDeferredSection(const FIntVector& Section, const FBox& WindowBounds)
{
    if (WindowBounds.IsValid) WindowSections.Add(Section, WindowBounds);
    else if (WindowSections.Remove(Section) && WindowSections.IsEmpty()) WindowGraceFrames = 0;
    TArray<FVolume> Volumes;
    if (Staged.RemoveAndCopyValue(Section, Volumes))
    {
        SetSection(Section, MoveTemp(Volumes));
    }
}

void FBridgeGlassLighting::SetSection(const FIntVector& Section, TArray<FVolume>&& Volumes)
{
    if (Volumes.IsEmpty())
    {
        if (Sections.Remove(Section)) ++Revision;
    }
    else if (const TArray<FVolume>* Old = Sections.Find(Section); !Old || *Old != Volumes)
    {
        Sections.Add(Section, MoveTemp(Volumes));
        ++Revision;
    }
}

void FBridgeGlassLighting::Drop(const FIntVector& Section)
{
    if (WindowSections.Remove(Section) && WindowSections.IsEmpty()) WindowGraceFrames = 0;
    Pending.Remove(Section);
    AwaitingMesh.Remove(Section);
    Staged.Remove(Section);
    if (Sections.Remove(Section)) ++Revision;
}

bool FBridgeGlassLighting::WindowInView(const FTransform& AbsoluteView, double HorizontalFov, double Aspect)
{
    if (WindowSections.IsEmpty())
    {
        WindowGraceFrames = 0;
        return false;
    }
    // UE retries reflection hits for the whole view. A shadow-casting volume
    // behind the eye does not need that pass. Use the actual committed window
    // bounds, including clear glass, and allow a small guard angle for jitter.
    const FMatrix ToView = AbsoluteView.ToInverseMatrixWithScale();
    const double HalfWidth = FMath::Tan(FMath::DegreesToRadians(FMath::Clamp(HorizontalFov * .5, .5, 89.9)));
    const double HalfHeight = HalfWidth / FMath::Max(Aspect, .01);
    for (const auto& Pair : WindowSections)
    {
        const FBox CameraBox = Pair.Value.TransformBy(ToView);
        const double Far = CameraBox.Max.X;
        if (Far < 0.) continue;
        const double W = (HalfWidth + .06) * Far;
        const double H = (HalfHeight + .06) * Far;
        if (CameraBox.Min.Y > W || CameraBox.Max.Y < -W || CameraBox.Min.Z > H || CameraBox.Max.Z < -H) continue;
        WindowGraceFrames = 12;
        return true;
    }
    if (WindowGraceFrames == 0) return false;
    --WindowGraceFrames;
    return true;
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWindowPresenceTest, "MinecraftUEViewer.Glass.WindowPresence",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWindowPresenceTest::RunTest(const FString&)
{
    FBridgeGlassLighting Lighting;
    const FIntVector A(-3, 4, 5), B(-2, 4, 5);
    TestFalse(TEXT("Empty scene needs no window pass"), Lighting.HasWindowSurfaces());
    const FBox Pane(FVector(200, -15, -15), FVector(205, 15, 15));
    const FTransform Turned(FRotator(0, 180, 0));
    Lighting.CommitDeferredSection(A, Pane);
    Lighting.CommitDeferredSection(A, Pane);
    TestFalse(TEXT("No window behind the eye"), Lighting.WindowInView(Turned, 90, 1.5));
    TestTrue(TEXT("Enable on the first visible frame"), Lighting.WindowInView(FTransform::Identity, 90, 1.5));
    for (int32 I = 0; I < 12; ++I)
        TestTrue(TEXT("Hold while crossing an edge"), Lighting.WindowInView(Turned, 90, 1.5));
    TestFalse(TEXT("Release when looking away"), Lighting.WindowInView(Turned, 90, 1.5));
    TestTrue(TEXT("Clear windows are tracked even without absorption"), Lighting.HasWindowSurfaces() && Lighting.HasSections());
    TestFalse(TEXT("Clear windows allow shadow slot fades"), Lighting.NeedsTransmissionUpdate());
    Lighting.CommitDeferredSection(B, Pane);
    Lighting.CommitDeferredSection(A, FBox(ForceInit));
    TestTrue(TEXT("Neighbour keeps its window"), Lighting.HasWindowSurfaces());
    Lighting.Drop(B);
    TestFalse(TEXT("No double count after remesh"), Lighting.HasSections());
    Lighting.CommitDeferredSection(B, Pane);
    Lighting.Reset();
    TestFalse(TEXT("World reset releases the last window"), Lighting.HasWindowSurfaces());
    return true;
}
#endif

void FBridgeGlassLighting::CopySectionVolumes(const FIntVector& Section, TArray<FSectionGlassVolume>& Out) const
{
    Out.Reset();
    if (const TArray<FVolume>* Found = Sections.Find(Section))
    {
        Out.Reserve(Found->Num());
        for (const FVolume& Volume : *Found)
        {
            Out.Add({Volume.Min, Volume.Max, Volume.Extinction});
        }
    }
}

void FBridgeGlassLighting::Reset()
{
#if VOXGLINT_NATIVE_LIGHTS
    if (PublishedScene)
    {
        ENQUEUE_RENDER_COMMAND(RemoveTransmission)([State = MoveTemp(PublishedScene)](FRHICommandListImmediate&)
        {
            State->Clear();
        });
    }
    Previous.Reset();
#else
    for (auto& Pair : Replacements)
    {
        Release(*Pair.Key, Pair.Value, true);
    }
    ApplyPageBudget(0);
    ApplyCubeBudget(0);
    Replacements.Reset();
    GlassSun.Reset();
    Lite.Reset();
    ProjectedApiLights.Reset();
    PendingHandoffs = 0;
    GridOccupancy.Reset();
#endif
    BuiltRevision = MAX_uint64;
    PackedPlanes = 0;
    WindowSections.Reset();
    WindowGraceFrames = 0;
    Sections.Reset();
    Pending.Reset();
    AwaitingMesh.Reset();
    Staged.Reset();
    Nodes.Reset();
    VolumeTexture.Reset();
    bReportedVolumeLimit = false;
    ++Revision;
}

#if !VOXGLINT_NATIVE_LIGHTS
void FBridgeGlassLighting::Forget(ULocalLightComponent& Light)
{
    if (FReplacement* Replacement = Replacements.Find(&Light))
    {
        if (!Replacement->bSourceSuppressed) --PendingHandoffs;
        Release(Light, *Replacement, false);
        Replacements.Remove(&Light);
    }
}

void FBridgeGlassLighting::UpdateLocalIntensity(ULocalLightComponent& Light) const
{
    if (const FReplacement* Replacement = Replacements.Find(&Light))
    {
        for (const FEmitterSample& Sample : Replacement->Samples)
        {
            Sample.Light->SetIntensity(Light.Intensity * Sample.IntensityFactor);
        }
    }
}

bool FBridgeGlassLighting::Replaces(ULightComponent& Light) const
{
    const FReplacement* Replacement = Replacements.Find(&Light);
    return Replacement && Replacement->bSourceSuppressed;
}

#if MC_GLASS_RGB
// Page demand is approximately proportional to covered pixels and to the
// number of overlapping shadow views. Bias half a mip per doubling. React
// before rendering newly arrived lights and require sustained headroom to
// restore detail. A moving light uses the same LOD as its stationary pose.
static bool UpdateLocalShadowBias(int32 Lights, int32 Pages, float AreaScale, int32& Quarters, int32& Recovery)
{
    // Calibrated for full-screen 1440p receivers with UE's pressure feedback on.
    constexpr float PagesPerLight = 352.f;
    constexpr int32 RecoveryFrames = 48;
    const float Demand = float(Lights) * PagesPerLight * AreaScale / FMath::Max(Pages, 1);
    const int32 Next = Lights > 0 ? FMath::Max(0, FMath::CeilToInt(2.f * FMath::Log2(Demand))) : INDEX_NONE;
    if (Next != INDEX_NONE && Next < Quarters && ++Recovery < RecoveryFrames) return false;
    Recovery = 0;
    if (Next == Quarters) return false;
    Quarters = Next;
    return true;
}

static int32 LocalCubeFaceSize(int32 Requested, uint64 VideoBytes)
{
    // Stick to the same size for a given adapter. DXGI free space changes as
    // the maps themselves are allocated, so following it can oscillate.
    constexpr uint64 GiB = 1ull << 30;
    if (Requested <= 0)
    {
        if (VideoBytes && VideoBytes <= 6 * GiB) return 512;
        if (VideoBytes && VideoBytes <= 8 * GiB) return 768;
        return 1024;
    }
    return FMath::Clamp(FMath::DivideAndRoundUp(FMath::Min(Requested, 1024), 128) * 128, 512, 1024);
}

// Enter immediately before scene rendering. Leave only after a sustained drop.
// An empty scene, a preset change or an explicit override releases immediately.
static bool LocalMapPressure(int32 Count, bool bActive, int32& Headroom)
{
    if (bActive && Count > 0 && Count <= 16 && ++Headroom < 48) return true;
    Headroom = 0;
    return Count >= (bActive ? 17 : 24);
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeShadowBudgetTest, "MinecraftUEViewer.Lighting.LocalShadowBudget",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeShadowBudgetTest::RunTest(const FString&)
{
    FBridgeGlassLighting Lighting;
    Lighting.LocalLodQuarters = 5;
    TestTrue(TEXT("VSM recovery ticks without suppressing near-light fades"),
        Lighting.NeedsUpdate() && !Lighting.NeedsTransmissionUpdate());
    Lighting.LocalLodQuarters = INDEX_NONE;
    Lighting.bCubePressure = true;
    TestTrue(TEXT("Cube budget ticks without suppressing near-light fades"),
        Lighting.NeedsUpdate() && !Lighting.NeedsTransmissionUpdate());
    int32 Bias = INDEX_NONE;
    int32 Recovery = 0;
    auto Tick = [&](int32 Count, int32 Pages = 4096, float Area = 1.f)
    {
        return UpdateLocalShadowBias(Count, Pages, Area, Bias, Recovery);
    };
    TestFalse(TEXT("Idle leaves the scene alone"), Tick(0));
    TestTrue(TEXT("A few lights keep full resolution"), Tick(4) && Bias == 0);
    TestTrue(TEXT("64 lights react before first view"), Tick(64) && Bias == 5);
    TestTrue(TEXT("Smaller pool raises bias"), Tick(64, 2048) && Bias == 7);
    TestTrue(TEXT("Larger viewport raises bias"), Tick(64, 2048, 2.25f) && Bias > 7);
    for (int32 I = 0; I < 47; ++I) TestFalse(TEXT("Short headroom retains detail level"), Tick(4));
    TestFalse(TEXT("Repeated demand resets recovery"), Tick(64, 2048, 2.25f));
    for (int32 I = 0; I < 47; ++I) TestFalse(TEXT("Recovery must be consecutive"), Tick(4));
    TestTrue(TEXT("Stable headroom restores detail"), Tick(4) && Bias == 0);
    TestTrue(TEXT("Leaving the last light releases override"), Tick(0) && Bias == INDEX_NONE);
    TestEqual(TEXT("Unknown adapter retains detail"), LocalCubeFaceSize(0, 0), 1024);
    TestEqual(TEXT("Low VRAM"), LocalCubeFaceSize(0, 6ull << 30), 512);
    TestEqual(TEXT("Medium VRAM"), LocalCubeFaceSize(0, 8ull << 30), 768);
    TestEqual(TEXT("Full size"), LocalCubeFaceSize(0, 12ull << 30), 1024);
    TestEqual(TEXT("Manual cap rounds up"), LocalCubeFaceSize(650, 0), 768);
    TestEqual(TEXT("Never enlarge"), LocalCubeFaceSize(MAX_int32, 0), 1024);
    TestFalse(TEXT("Normal cube maps"), LocalMapPressure(23, false, Recovery));
    TestTrue(TEXT("Large cube allocation"), LocalMapPressure(24, false, Recovery));
    for (int32 I = 0; I < 47; ++I) TestTrue(TEXT("Hold cube cap"), LocalMapPressure(16, true, Recovery));
    TestTrue(TEXT("Hysteresis"), LocalMapPressure(17, true, Recovery) && Recovery == 0);
    for (int32 I = 0; I < 47; ++I) TestTrue(TEXT("Recheck headroom"), LocalMapPressure(12, true, Recovery));
    TestFalse(TEXT("Restore cube detail"), LocalMapPressure(12, true, Recovery));
    TestFalse(TEXT("Empty scene"), LocalMapPressure(0, true, Recovery));
    return true;
}
#endif
#endif

void FBridgeGlassLighting::ApplyCubeBudget(int32 Lights)
{
#if MC_GLASS_RGB
    if (!Lights && !bCubePressure) return;
    const bool bHighOrBelow = BridgeQuality::PresetTier() <= BridgeQualityPreset::PresetHigh;
    bCubePressure = LocalMapPressure(bHighOrBelow ? Lights : 0, bCubePressure, CubeHeadroomFrames);
    // UE 5.8.4 tests the same pre-frame cache usage for every new shadow.
    // A burst of point lights can allocate many full static depth cubes before
    // it notices the limit. Re-render those depths directly under pressure.
    // This CVar only affects conventional local maps, not VSM or directional CSM.
    static IConsoleVariable* Cache = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.CacheWholeSceneShadows"));
    static const FName CacheTag(TEXT("MinecraftLocalShadowCache"));
    if (Cache)
    {
        const auto CachePriority = Cache->GetFlags() & ECVF_SetByMask;
        const bool bDefault = bSuspendedShadowCache
            ? CachePriority == ECVF_SetByGameOverride && Cache->GetInt() == 0
            : CachePriority <= ECVF_SetByScalability && Cache->GetInt() == 1;
        const bool bSuspend = bCubePressure && bDefault;
        if (bSuspend != bSuspendedShadowCache)
        {
            if (bSuspend) Cache->Set(0, ECVF_SetByGameOverride, CacheTag);
            else Cache->Unset(ECVF_SetByGameOverride, CacheTag);
            bSuspendedShadowCache = bSuspend;
            UE_CLOG(FParse::Param(FCommandLine::Get(), TEXT("BridgeTrace")), LogMinecraftGlassLighting, Display,
                TEXT("Local shadow cache sources=%d enabled=%d"), Lights, Cache->GetInt());
        }
    }

    // MaxResolution determines the top cube face (half its value) and the
    // local shadow atlas. Directional cascades use MaxCSMResolution separately.
    // Only take ownership of the stock 2048 setting, never manual or Ultra.
    static IConsoleVariable* Cap = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.MaxResolution"));
    static const FName Tag(TEXT("MinecraftLocalCubeBudget"));
    if (!Cap) return;
    const auto Priority = Cap->GetFlags() & ECVF_SetByMask;
    const bool bStock = CubeCap ? (Priority == ECVF_SetByGameOverride && Cap->GetInt() == CubeCap)
        : (Priority <= ECVF_SetByScalability && Cap->GetInt() == 2048);
    const int32 Face = LocalCubeFaceSize(LocalCubeFace.GetValueOnGameThread(), GRHIGlobals.GpuInfo.DedicatedVideoMemory);
    const int32 Next = bStock && Face < 1024 && bCubePressure ? 2 * Face : 0;
    if (Next == CubeCap) return;
    if (CubeCap) Cap->Unset(ECVF_SetByGameOverride, Tag);
    if (Next) Cap->Set(Next, ECVF_SetByGameOverride, Tag);
    CubeCap = Cap->GetInt() == Next ? Next : 0;
    UE_CLOG(FParse::Param(FCommandLine::Get(), TEXT("BridgeTrace")), LogMinecraftGlassLighting, Display,
        TEXT("Local cube budget sources=%d cap=%d compact=%d"), Lights, Cap->GetInt(), int32(CubeCap != 0));
#endif
}

void FBridgeGlassLighting::ApplyPageBudget(int32 ProjectedLights, const UWorld* World)
{
#if MC_GLASS_RGB
    if (!ProjectedLights && LocalLodQuarters == INDEX_NONE) return;
    static IConsoleVariable* Pool = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.Virtual.MaxPhysicalPages"));
    static IConsoleVariable* Stationary = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.Virtual.ResolutionLodBiasLocal"));
    static IConsoleVariable* Moving = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.Virtual.ResolutionLodBiasLocalMoving"));
    static const FName Tag(TEXT("MinecraftLocalShadowBudget"));
    if (!Pool || !Stationary || !Moving) return;
    const int32 Pages = FMath::Max(Pool->GetInt(), 1);
    float AreaScale = 1.f;
    if (const UGameViewportClient* Client = World ? World->GetGameViewport() : nullptr; Client && Client->Viewport)
    {
        const FIntPoint Size = Client->Viewport->GetSizeXY();
        AreaScale = FMath::Max(1.f, float(Size.X) * float(Size.Y) / (2560.f * 1440.f));
    }
    if (!UpdateLocalShadowBias(ProjectedLights, Pages, AreaScale, LocalLodQuarters, LocalHeadroomFrames)) return;
    for (IConsoleVariable* Variable : {Stationary, Moving})
    {
        if (LocalLodQuarters == INDEX_NONE) Variable->Unset(ECVF_SetByGameOverride, Tag);
        else Variable->Set(LocalLodQuarters * 0.25f, ECVF_SetByGameOverride, Tag);
    }
    UE_CLOG(FParse::Param(FCommandLine::Get(), TEXT("BridgeTrace")), LogMinecraftGlassLighting, Display,
        TEXT("Local VSM budget sources=%d pool=%d bias=%.2f moving=%.2f"), ProjectedLights, Pages, Stationary->GetFloat(), Moving->GetFloat());
#endif
}

FBridgeGlassLighting::FLocalShadowCounts FBridgeGlassLighting::LocalShadowCounts() const
{
    FLocalShadowCounts Counts;
    for (const auto& Pair : Replacements)
    {
        const FReplacement& Source = Pair.Value;
        if (!Source.bSun && Source.bSourceSuppressed)
        {
            if (Source.bHardwareShadows) ++Counts.RayTraced;
            else ++Counts.ShadowMapped;
        }
    }
    return Counts;
}

bool FBridgeGlassLighting::FiltersSun(UDirectionalLightComponent* Sun) const
{
    return Sun && Replaces(*Sun);
}
#endif

void FBridgeGlassLighting::BuildNodes(FVolume* Begin, FVolume* End, FVolume* Root)
{
    FBox3f Bounds(ForceInit);
    FBox3f Centers(ForceInit);
    for (const FVolume* It = Begin; It != End; ++It)
    {
        Bounds += It->Min;
        Bounds += It->Max;
        Centers += It->Min * 0.5f + It->Max * 0.5f;
    }
    const int32 Index = Nodes.AddDefaulted();
    Nodes[Index].Bounds = Bounds;
    if (End - Begin == 1)
    {
        Nodes[Index].Volume = int32(Begin - Root);
        Nodes[Index].GridAxis = Begin->GridAxis;
        Nodes[Index].FirstGridCell = Begin->FirstGridCell;
    }
    else
    {
        const FVector3f Extent = Centers.GetSize();
        const int32 Axis = Extent.X >= Extent.Y && Extent.X >= Extent.Z ? 0 : (Extent.Y >= Extent.Z ? 1 : 2);
        FVolume* Middle = Begin + (End - Begin) / 2;
        std::nth_element(Begin, Middle, End, [Axis](const FVolume& A, const FVolume& B)
        {
            return A.Min[Axis] * 0.5f + A.Max[Axis] * 0.5f < B.Min[Axis] * 0.5f + B.Max[Axis] * 0.5f;
        });
        BuildNodes(Begin, Middle, Root);
        BuildNodes(Middle, End, Root);
    }
    Nodes[Index].Escape = Nodes.Num();
}

bool FBridgeGlassLighting::AppendPlanarGrid(const TArray<FVolume>& Section, const FVector3f& Offset,
    TArray<FVolume>& Gathered, TArray<FVector4f>& GridData)
{
    if (Section.Num() < 32)
    {
        return false;
    }
    FBox3f Bounds(ForceInit);
    for (const FVolume& Cell : Section)
    {
        const FVector3f& P = Cell.Min;
        if (P.X < 0.f || P.X >= 16.f || P.Y < -16.f || P.Y >= 0.f || P.Z < 0.f || P.Z >= 16.f ||
            P.X != FMath::FloorToFloat(P.X) || P.Y != FMath::FloorToFloat(P.Y) || P.Z != FMath::FloorToFloat(P.Z) ||
            Cell.Max != P + FVector3f::OneVector)
        {
            return false;
        }
        Bounds += P;
        Bounds += Cell.Max;
    }
    const FVector3f Span = Bounds.GetSize();
    int32 Normal = INDEX_NONE;
    for (int32 Axis = 0; Axis < 3; ++Axis)
    {
        if (Span[Axis] == 1.f)
        {
            Normal = Axis;
            break;
        }
    }
    if (Normal == INDEX_NONE)
    {
        return false;
    }
    const FIntPoint Axes = PlanarAxes(Normal);
    const int32 Width = int32(Span[Axes.X]);
    const int32 CellCount = Width * int32(Span[Axes.Y]);
    if (CellCount > 6 * (Section.Num() - 1))
    {
        // Retain the existing texture capacity guarantee even for a very sparse wall.
        return false;
    }
    TArray<FVector4f, TInlineAllocator<256>> Cells;
    Cells.SetNumZeroed(CellCount);
    for (const FVolume& Volume : Section)
    {
        const FVector3f Local = Volume.Min - Bounds.Min;
        const int32 Index = int32(Local[Axes.X]) + Width * int32(Local[Axes.Y]);
        if (Cells[Index].W != 0.f)
        {
            return false;
        }
        Cells[Index] = FVector4f(Volume.Extinction, 1.f);
    }
    const int32 FirstCell = GridData.Num();
    GridData.Append(Cells.GetData(), Cells.Num());
#if !VOXGLINT_NATIVE_LIGHTS
    for (const FVector4f& Cell : Cells)
    {
        GridOccupancy.Add(Cell.W != 0.f);
    }
#endif
    Gathered.Add({Bounds.Min + Offset, Bounds.Max + Offset, FVector3f::ZeroVector, Normal, FirstCell});
    return true;
}

void FBridgeGlassLighting::Rebuild(const FVector& CameraCm)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftGlassBuildVolumes);
    BuiltRevision = Revision;
    PackedPlanes = 0;
    Nodes.Reset();
#if !VOXGLINT_NATIVE_LIGHTS
    GridOccupancy.Reset();
    VolumeTexture.Reset();
#endif
    if (Sections.IsEmpty())
    {
        return;
    }
#if VOXGLINT_NATIVE_LIGHTS
    // Keep packed coordinates stable across edits as the camera moves.
    if (!PublishedScene || FVector::DistSquared(CameraCm, AnchorCm) > FMath::Square(1024.0 * BlockCm))
    {
        AnchorCm = CameraCm.GridSnap(128.0 * BlockCm);
    }
#else
    AnchorCm = CameraCm.GridSnap(128.0 * BlockCm);
#endif
    // A binary tree needs two nodes per box, minus its missing last branch. The device's
    // maximum 2D texture size is the limit for packing its three-texel nodes.
    const int32 MaxTextureDimension = int32(GetMax2DTextureDimension());
    if (MaxTextureDimension < TextureWidth)
    {
        return;
    }
    const int32 MaxRenderedBoxes = (TextureWidth * MaxTextureDimension / 3 + 1) / 2;
    struct FSectionVolumes
    {
        FVector Offset;
        const TArray<FVolume>* Volumes;
    };
    TArray<FSectionVolumes> Loaded;
    Loaded.Reserve(Sections.Num());
    int64 BoxCount = 0;
    for (const auto& Pair : Sections)
    {
        const FVector Offset = BridgeWire::ToUnreal(Pair.Key) * 16.0 - AnchorCm / BlockCm;
        Loaded.Add({Offset, &Pair.Value});
        BoxCount += Pair.Value.Num();
    }
    if (BoxCount > MaxRenderedBoxes)
    {
        UE_CLOG(!bReportedVolumeLimit, LogMinecraftGlassLighting, Warning,
            TEXT("Glass volume limit reached. Rendering the nearest %d of %lld boxes."), MaxRenderedBoxes, BoxCount);
        bReportedVolumeLimit = true;
        Loaded.Sort([](const FSectionVolumes& A, const FSectionVolumes& B)
        {
            return A.Offset.SizeSquared() < B.Offset.SizeSquared();
        });
    }
    TArray<FVolume> Volumes;
    Volumes.Reserve(int32(FMath::Min<int64>(MaxRenderedBoxes, BoxCount)));
    TArray<FVector4f> GridData;
    int32 UploadedBoxes = 0;
    static const bool bPackPlanes = !FParse::Param(FCommandLine::Get(), TEXT("BridgeGlassUseBoxBvh"));
    for (const FSectionVolumes& Section : Loaded)
    {
        const FVector3f Offset(Section.Offset);
        const int32 Count = FMath::Min(Section.Volumes->Num(), MaxRenderedBoxes - UploadedBoxes);
        if (bPackPlanes && Count == Section.Volumes->Num() && AppendPlanarGrid(*Section.Volumes, Offset, Volumes, GridData))
        {
            ++PackedPlanes;
        }
        else
        {
            for (int32 I = 0; I < Count; ++I)
            {
                const FVolume& Volume = (*Section.Volumes)[I];
                Volumes.Add({Volume.Min + Offset, Volume.Max + Offset, Volume.Extinction});
            }
        }
        UploadedBoxes += Count;
        if (UploadedBoxes == MaxRenderedBoxes) break;
    }

    Nodes.Reserve(Volumes.Num() * 2 - 1);
    BuildNodes(Volumes.GetData(), Volumes.GetData() + Volumes.Num(), Volumes.GetData());
    const int32 NodeTexels = Nodes.Num() * 3;
    const int32 Rows = FMath::DivideAndRoundUp(NodeTexels + GridData.Num(), TextureWidth);
    TArray<FVector4f> Data;
    Data.SetNumZeroed(TextureWidth * Rows);
    for (int32 I = 0; I < Nodes.Num(); ++I)
    {
        const FNode& Node = Nodes[I];
        Data[I * 3 + 0] = FVector4f(Node.Bounds.Min, float(Node.Escape));
        // Type 0 is a branch, 1 a box, and 2–4 a grid with the corresponding normal axis.
        const float Type = Node.Volume == INDEX_NONE ? 0.f : float(Node.GridAxis + 2);
        Data[I * 3 + 1] = FVector4f(Node.Bounds.Max, Type);
        if (Node.GridAxis != INDEX_NONE)
        {
            Data[I * 3 + 2] = FVector4f(float(NodeTexels + Node.FirstGridCell), 0.f, 0.f, 0.f);
        }
        else if (Node.Volume != INDEX_NONE)
        {
            Data[I * 3 + 2] = FVector4f(Volumes[Node.Volume].Extinction, 0.f);
        }
    }
    if (!GridData.IsEmpty())
    {
        FMemory::Memcpy(Data.GetData() + NodeTexels, GridData.GetData(), GridData.Num() * sizeof(FVector4f));
    }
#if VOXGLINT_NATIVE_LIGHTS
    if (VolumeTexture && Previous.Num() >= Data.Num())
    {
        const int32 Pitch = TextureWidth * sizeof(FVector4f);
        for (int32 Row = 0; Row < Rows;)
        {
            auto Changed = [&](int32 Y) {
                return FMemory::Memcmp(&Previous[Y * TextureWidth], &Data[Y * TextureWidth], Pitch) != 0;
            };
            if (!Changed(Row)) { ++Row; continue; }
            const int32 First = Row++;
            while (Row < Rows && Changed(Row)) ++Row;
            const int32 Bytes = Pitch * (Row - First);
            auto* Copy = new uint8[Bytes];
            FMemory::Memcpy(Copy, &Data[First * TextureWidth], Bytes);
            FMemory::Memcpy(&Previous[First * TextureWidth], Copy, Bytes);
            VolumeTexture->UpdateTextureRegions(0, 1, new FUpdateTextureRegion2D(0, First, 0, 0, TextureWidth, Row - First),
                Pitch, sizeof(FVector4f), Copy, [](uint8* Buffer, const FUpdateTextureRegion2D* Region)
                { delete[] Buffer; delete Region; });
        }
    }
    else
    {
        Data.SetNumZeroed(TextureWidth * FMath::Min(MaxTextureDimension, int32(FMath::RoundUpToPowerOfTwo(uint32(Rows)))));
        Previous = MoveTemp(Data);
        VolumeTexture.Reset(UTexture2D::CreateTransient(TextureWidth, Previous.Num() / TextureWidth, PF_A32B32G32R32F, NAME_None,
            TConstArrayView64<uint8>(reinterpret_cast<const uint8*>(Previous.GetData()), int64(Previous.Num()) * sizeof(FVector4f))));
        if (VolumeTexture)
        {
            VolumeTexture->SRGB = false;
            VolumeTexture->NeverStream = true;
            VolumeTexture->UpdateResource();
        }
    }
#else
#if MC_GLASS_RGB
    if (FBridgeGlassSun::Enabled()) FBridgeGlassSun::AppendSpatialIndex(Data, Nodes.Num(), MaxTextureDimension);
#endif
    VolumeTexture.Reset(UTexture2D::CreateTransient(TextureWidth, Data.Num() / TextureWidth, PF_A32B32G32R32F, NAME_None,
        TConstArrayView64<uint8>(reinterpret_cast<const uint8*>(Data.GetData()), int64(Data.Num()) * sizeof(FVector4f))));
    if (VolumeTexture)
    {
        VolumeTexture->SRGB = false;
        VolumeTexture->NeverStream = true;
        VolumeTexture->Filter = TF_Nearest;
        VolumeTexture->UpdateResource();
    }
#endif
    UE_CLOG(FParse::Param(FCommandLine::Get(), TEXT("BridgeTrace")), LogMinecraftGlassLighting, Display,
        TEXT("Glass volumes: sections=%d uploaded=%d received=%lld nodes=%d planarGrids=%d."),
        Sections.Num(), UploadedBoxes, BoxCount, Nodes.Num(), PackedPlanes);
}

#if !VOXGLINT_NATIVE_LIGHTS
bool FBridgeGlassLighting::OverlapsGridCell(const FNode& Node, const FVector3f& Center, float RadiusSquared) const
{
    const FIntPoint Axes = PlanarAxes(Node.GridAxis);
    const FVector3f Span = Node.Bounds.GetSize();
    const int32 Width = int32(Span[Axes.X]);
    const int32 Height = int32(Span[Axes.Y]);
    for (int32 Y = 0; Y < Height; ++Y)
    {
        for (int32 X = 0; X < Width; ++X)
        {
            const int32 Index = Node.FirstGridCell + X + Y * Width;
            if (!GridOccupancy[Index]) continue;
            FVector3f Min = Node.Bounds.Min;
            Min[Axes.X] += float(X);
            Min[Axes.Y] += float(Y);
            const FBox3f Cell(Min, Min + FVector3f::OneVector);
            if (Cell.ComputeSquaredDistanceToPoint(Center) <= RadiusSquared) return true;
        }
    }
    return false;
}

bool FBridgeGlassLighting::OverlapsLocalLight(const ULocalLightComponent& Light) const
{
    const FVector3f Center((Light.GetComponentLocation() + FVector(WorldOrigin) - AnchorCm) / BlockCm);
    const float RadiusSquared = FMath::Square(Light.AttenuationRadius / BlockCm);
    for (int32 Index = 0; Index < Nodes.Num();)
    {
        const FNode& Node = Nodes[Index];
        if (Node.Bounds.ComputeSquaredDistanceToPoint(Center) > RadiusSquared)
        {
            Index = Node.Escape;
        }
        else if (Node.Volume != INDEX_NONE && (Node.GridAxis == INDEX_NONE || OverlapsGridCell(Node, Center, RadiusSquared)))
        {
            return true;
        }
        else
        {
            ++Index;
        }
    }
    return false;
}

bool FBridgeGlassLighting::UpdateReplacement(AActor& Owner, ULightComponent& Source, bool bSun, bool bHardwareShadows,
    const FLinearColor& AtmosphereTransmission)
{
    const FLinearColor Color = Source.GetLightColor() * AtmosphereTransmission;
    const float Radiance[] = {Color.R, Color.G, Color.B};
    const uint8 Visible = VisibleChannels(Color);
#if MC_GLASS_RGB
    const bool bSingle = FBridgeGlassSun::Enabled();
    // RGB local transmission runs in deferred lighting. Its old material would
    // return 1 but still require a light-function pass and a shadow mask.
    // The sun also uses that material for terrain visibility and water caustics.
    static const bool bSkipLocalFilter = FBridgeGlassSun::Sparse() &&
        !FParse::Param(FCommandLine::Get(), TEXT("BridgeGlassKeepFilter"));
    const bool bBindFilter = bSun || !bSingle || !bSkipLocalFilter;
#else
    constexpr bool bSingle = false;
    constexpr bool bBindFilter = true;
#endif
    const uint8 ChannelMask = bSingle && Visible ? 1 : Visible;
    if (ChannelMask == 0 || Source.Intensity <= 0.f)
    {
        return false;
    }

    const auto* Rect = Cast<URectLightComponent>(&Source);
    const auto* Point = Cast<UPointLightComponent>(&Source);
    const auto* Directional = Cast<UDirectionalLightComponent>(&Source);
    if (FReplacement* Previous = Replacements.Find(&Source); Previous && (Previous->ChannelMask != ChannelMask || Previous->bSingle != bSingle))
    {
        Release(Source, *Previous, true);
        Replacements.Remove(&Source);
    }
    FReplacement* State = Replacements.Find(&Source);
    const bool bNew = State == nullptr;
    if (!State)
    {
        State = &Replacements.Add(&Source, {});
        State->bSun = bSun;
        State->bSingle = bSingle;
        State->ChannelMask = ChannelMask;
        State->IndirectIntensity = Source.IndirectLightingIntensity;
        State->DiffuseScale = Source.DiffuseScale;
        State->SpecularScale = Source.SpecularScale;
        State->bAffectsTranslucency = Source.bAffectTranslucentLighting;
        State->bAffectsReflection = Source.bAffectReflection;
        State->bAffectsGi = Source.bAffectGlobalIllumination;
    }

    const auto ShadowMode = bHardwareShadows ? ECastRayTracedShadow::Enabled : ECastRayTracedShadow::Disabled;
    const int32 SampleCount = SamplesPerEmitter(Source);
    const FVector SourcePosition = Source.GetComponentLocation();
    const FQuat Rotation = Source.GetComponentQuat();
    const FVector3f TowardSun = bSun ? FVector3f(-Source.GetForwardVector()) : FVector3f::ZeroVector;
    int32 Index = 0;
    for (int32 Sample = 0; Sample < SampleCount; ++Sample)
    {
        FVector Position = SourcePosition;
        if (Rect)
        {
            const double Side = (Sample & 1) != 0 ? 0.25 : -0.25;
            const double Up = (Sample & 2) != 0 ? 0.25 : -0.25;
            // Deferred shadow rays do not have the MegaLights end bias that clears the emitting face.
            const double Offset = Rect->bOverrideRayEndBias ? FMath::Max(0.5, double(Rect->RayEndBias) - 0.5) : 0.5;
            Position += Rotation.RotateVector(FVector(Offset, Side * Rect->SourceWidth, Up * Rect->SourceHeight));
        }
        FVector4f Ray(ForceInit);
        if (bBindFilter)
        {
            const FVector3f Destination = bSun ? TowardSun : FVector3f((Position + FVector(WorldOrigin) - AnchorCm) / BlockCm);
            Ray = FVector4f(Destination, bSun ? 1.f : 0.f);
        }
        for (int32 Channel = 0; Channel < 3; ++Channel)
        {
            if ((ChannelMask & (1u << Channel)) == 0) continue;
            if (bNew)
            {
                auto& SampleState = State->Samples.AddDefaulted_GetRef();
                SampleState.Light.Reset(NewObject<ULightComponent>(&Owner, Source.GetClass(), NAME_None, RF_Transient));
                ULightComponent& Light = *SampleState.Light.Get();
                Light.SetMobility(EComponentMobility::Movable);
                Light.bAllowMegaLights = false;
                Light.SetCastShadows(true);
                if (bBindFilter)
                {
                    SampleState.Filter.Reset(UMaterialInstanceDynamic::Create(Base.Get(), &Light));
                    Light.SetLightFunctionMaterial(SampleState.Filter.Get());
                    Light.SetLightFunctionFadeDistance(1.e9f);
                    Light.SetLightFunctionDisabledBrightness(1.f);
                    const FVector3f ChannelVector(Channel == 0, Channel == 1, Channel == 2);
                    SampleState.Filter->SetVectorParameterValue(TEXT("GlassChannel"), Parameter(ChannelVector));
                }
                Light.SetLightColor(bSingle ? FLinearColor::White : FLinearColor(Channel == 0, Channel == 1, Channel == 2));
                // A delayed UE PSO may leave this registered component without a scene proxy.
                // Keep any proxies that arrive early from contributing while the original light is active.
                Light.SetLightingChannels(false, false, false);
                Light.SetIndirectLightingIntensity(0.f);
                Light.SetAffectReflection(false);
                Light.SetAffectGlobalIllumination(false);
                Light.SetAffectTranslucentLighting(false);
                Light.SetVolumetricScatteringIntensity(0.f);
                if (Point)
                {
                    auto& Target = *CastChecked<UPointLightComponent>(&Light);
                    Target.SetIESBrightnessScale(Point->IESBrightnessScale);
                    Target.SetUseIESBrightness(Point->bUseIESBrightness);
                    Target.SetIESTexture(Point->IESTexture);
                }
                if (Directional)
                {
                    auto& Target = *CastChecked<UDirectionalLightComponent>(&Light);
                    Target.SetAtmosphereSunLight(false);
                    Target.SetLightSourceAngle(Directional->LightSourceAngle);
                    Target.SetLightSourceSoftAngle(Directional->LightSourceSoftAngle);
                    Target.ContactShadowLength = Directional->ContactShadowLength;
                    Target.ContactShadowLengthInWS = Directional->ContactShadowLengthInWS;
                    Target.ContactShadowCastingIntensity = Directional->ContactShadowCastingIntensity;
                    Target.ContactShadowNonCastingIntensity = Directional->ContactShadowNonCastingIntensity;
                }
            }
            auto& SampleState = State->Samples[Index++];
            ULightComponent& Light = *SampleState.Light.Get();
            if (bBindFilter)
            {
                UMaterialInstanceDynamic& Filter = *SampleState.Filter.Get();
                if (SampleState.UploadedRevision != BuiltRevision)
                {
                    const FVector RelativeAnchor = AnchorCm - FVector(WorldOrigin);
                    const FVector3f High(RelativeAnchor);
                    const FVector3f Low(RelativeAnchor - FVector(High));
                    Filter.SetVectorParameterValue(TEXT("GlassAnchorHigh"), Parameter(High));
                    Filter.SetVectorParameterValue(TEXT("GlassAnchorLow"), Parameter(Low));
                    Filter.SetScalarParameterValue(TEXT("GlassNodeCount"), bSingle ? 0.f : float(Nodes.Num()));
                    Filter.SetTextureParameterValue(TEXT("GlassVolumes"), VolumeTexture.Get());
                    SampleState.UploadedRevision = BuiltRevision;
                }
                if (bNew || Ray != SampleState.LastRay)
                {
                    Filter.SetVectorParameterValue(TEXT("GlassRay"), Parameter(FVector3f(Ray.X, Ray.Y, Ray.Z), Ray.W));
                    SampleState.LastRay = Ray;
                }
                if (bSun) ApplyWaterCaustics(Filter, Source.LightFunctionMaterial);
            }
            if (bNew || Light.GetComponentLocation() != Position || !Light.GetComponentQuat().Equals(Rotation))
            {
                Light.SetWorldLocationAndRotation(Position, Rotation);
            }
            if (bNew || State->bHardwareShadows != bHardwareShadows)
            {
                Light.SetCastRaytracedShadows(ShadowMode);
            }
            // Keep GI and translucent lighting close to the source. The deferred pass
            // corrects the component's quantized sRGB color back to exact linear radiance.
            if (bSingle) Light.SetLightColor(bSun ? Color.GetClamped(0.001f, 1.f) : Color);
            SampleState.IntensityFactor = (bSingle ? 1.f : Radiance[Channel]) / float(SampleCount);
            Light.SetIntensity(Source.Intensity * SampleState.IntensityFactor);
            Light.SetDiffuseScale(State->bSourceSuppressed ? (bSun ? State->DiffuseScale : Source.DiffuseScale) : 0.f);
            Light.SetSpecularScale(State->bSourceSuppressed ? (bSun ? State->SpecularScale : Source.SpecularScale) : 0.f);
            if (const auto* Local = Cast<ULocalLightComponent>(&Source))
            {
                auto& Target = *CastChecked<ULocalLightComponent>(&Light);
                Target.SetIntensityUnits(Local->IntensityUnits);
                Target.SetAttenuationRadius(Local->AttenuationRadius);
            }
            if (Rect)
            {
                auto& Target = *CastChecked<URectLightComponent>(&Light);
                Target.SetSourceWidth(FMath::Max(0.01f, Rect->SourceWidth * 0.5f));
                Target.SetSourceHeight(FMath::Max(0.01f, Rect->SourceHeight * 0.5f));
                Target.SetBarnDoorAngle(Rect->BarnDoorAngle);
                Target.SetBarnDoorLength(Rect->BarnDoorLength);
            }
            else if (Point)
            {
                auto& Target = *CastChecked<UPointLightComponent>(&Light);
                Target.SetSourceRadius(Point->SourceRadius);
                Target.SetSoftSourceRadius(Point->SoftSourceRadius);
            }
            if (bNew)
            {
                Light.RegisterComponentWithWorld(Owner.GetWorld());
            }
        }
    }
    State->bHardwareShadows = bHardwareShadows;
    return true;
}

bool FBridgeGlassLighting::TryActivateReplacement(ULightComponent& Source, FReplacement& Replacement)
{
    if (Replacement.bSourceSuppressed)
    {
        return true;
    }
    if (!Algo::AllOf(Replacement.Samples, [](const FEmitterSample& Sample) { return Sample.Light->SceneProxy != nullptr; }))
    {
        return false;
    }

    for (const FEmitterSample& Sample : Replacement.Samples)
    {
        ULightComponent& Light = *Sample.Light.Get();
        Light.SetLightingChannels(true, false, false);
        Light.SetDiffuseScale(Replacement.bSun ? Replacement.DiffuseScale : Source.DiffuseScale);
        Light.SetSpecularScale(Replacement.bSun ? Replacement.SpecularScale : Source.SpecularScale);
        Light.SetIndirectLightingIntensity(Replacement.IndirectIntensity);
        Light.SetAffectReflection(Replacement.bAffectsReflection);
        Light.SetAffectGlobalIllumination(Replacement.bAffectsGi);
        Light.SetAffectTranslucentLighting(Replacement.bAffectsTranslucency);
        Light.SetVolumetricScatteringIntensity(Replacement.bSun ? 0.f : Source.VolumetricScatteringIntensity);
    }
    if (Replacement.bSun)
    {
        // The atmospheric sun keeps its sky and water state while the filtered lamps supply the surface light.
        Source.SetLightingChannels(false, false, false);
        Source.SetDiffuseScale(0.f);
        Source.SetSpecularScale(0.f);
        Source.SetAffectTranslucentLighting(false);
        Source.SetAffectReflection(false);
        Source.SetAffectGlobalIllumination(false);
        Source.SetIndirectLightingIntensity(0.f);
    }
    else
    {
        Source.SetVisibility(false);
    }
    Replacement.bSourceSuppressed = true;
    return true;
}

void FBridgeGlassLighting::Release(ULightComponent& Source, FReplacement& Replacement, bool bRestore)
{
    for (auto& Sample : Replacement.Samples)
    {
        Sample.Light->DestroyComponent();
    }
    if (!bRestore || !Replacement.bSourceSuppressed)
    {
        return;
    }
    if (Replacement.bSun)
    {
        Source.SetLightingChannels(true, false, false);
        Source.SetDiffuseScale(Replacement.DiffuseScale);
        Source.SetSpecularScale(Replacement.SpecularScale);
        Source.SetAffectTranslucentLighting(Replacement.bAffectsTranslucency);
        Source.SetAffectReflection(Replacement.bAffectsReflection);
        Source.SetAffectGlobalIllumination(Replacement.bAffectsGi);
        Source.SetIndirectLightingIntensity(Replacement.IndirectIntensity);
    }
    else
    {
        Source.SetVisibility(true);
    }
}
#endif

int32 FBridgeGlassLighting::ProjectionMode() const
{
#if MC_GLASS_RGB
    const int32 Mode = GlassLightingEnabled.GetValueOnGameThread();
    if ((Mode == 2 || Mode == 3) && IsEnabled() && FBridgeGlassSun::Enabled()) return Mode;
#endif
    return 0;
}

bool FBridgeGlassLighting::UsesPhysical() const
{
    return IsEnabled() && !ProjectionMode();
}

#if MC_GLASS_RGB
#include "BridgeGlassLite.inl"
#endif

bool FBridgeGlassLighting::IsEnabled() const
{
    static const bool bDisabled = FParse::Param(FCommandLine::Get(), TEXT("BridgeGlassDisabled"));
    return !bDisabled && GlassLightingEnabled.GetValueOnGameThread() != 0;
}

#if VOXGLINT_NATIVE_LIGHTS
void FBridgeGlassLighting::Update(AActor& Owner, const FVector& CameraCm)
{
    UWorld* World = Owner.GetWorld();
    FSceneInterface* Scene = World && IsEnabled() && !Sections.IsEmpty() ? World->Scene : nullptr;
    if (Scene && PublishedScene && Scene == PublishedScene->Scene && WorldOrigin == World->OriginLocation && BuiltRevision == Revision &&
        FVector::DistSquared(CameraCm + FVector(WorldOrigin), AnchorCm) <= FMath::Square(1024.0 * BlockCm)) return;

    if (Scene)
    {
        WorldOrigin = World->OriginLocation;
        Rebuild(CameraCm + FVector(WorldOrigin));
        if (!VolumeTexture || Nodes.IsEmpty()) Scene = nullptr;
    }
    if (PublishedScene && PublishedScene->Scene != Scene)
    {
        ENQUEUE_RENDER_COMMAND(UnpublishTransmission)([Old = MoveTemp(PublishedScene)](FRHICommandListImmediate&)
        {
            Old->Clear();
        });
    }
    if (Scene)
    {
        if (!PublishedScene) PublishedScene = MakeShared<FBridgeGlassScene, ESPMode::ThreadSafe>(Scene);
        ENQUEUE_RENDER_COMMAND(PublishTransmission)([State = PublishedScene, Resource = VolumeTexture->GetResource(),
            Origin = AnchorCm - FVector(WorldOrigin), Count = Nodes.Num(), Bounds = Nodes[0].Bounds](FRHICommandListImmediate&)
        {
            State->Publish(Resource, Origin, Count, Bounds);
        });
    }
    else
    {
        VolumeTexture.Reset();
        Previous.Empty();
        Nodes.Empty();
        PackedPlanes = 0;
    }
}
#else
void FBridgeGlassLighting::Update(AActor& Owner, const FVector& CameraCm, UDirectionalLightComponent& Sun,
    const USkyAtmosphereComponent* Atmosphere, TConstArrayView<ULocalLightComponent*> Lights,
    uint64 LocalLightsRevision, bool bHardwareShadows)
{
    const int32 LiteMode = ProjectionMode();
    const bool bEnabled = !LiteMode && IsEnabled() && !Sections.IsEmpty();
    if (bEnabled && !bTriedMaterial)
    {
        bTriedMaterial = true;
        Base.Reset(LoadObject<UMaterialInterface>(nullptr,
            TEXT("/Game/Bridge/M_McGlassLightFunction.M_McGlassLightFunction"), nullptr, LOAD_NoWarn));
        if (Base)
        {
            Base->EnsureIsComplete();
        }
        else
        {
            UE_LOG(LogMinecraftGlassLighting, Warning, TEXT("The cooked glass light function is unavailable."));
        }
    }

    FLinearColor Transmission = FLinearColor::White;
    TSet<ULightComponent*> Keep;
    bool bRecheckLocal = true;
    if (bEnabled && Base)
    {
        const FIntVector Origin = Owner.GetWorld()->OriginLocation;
        const FVector AbsoluteCamera = CameraCm + FVector(Origin);
        if (BuiltRevision != Revision || Origin != WorldOrigin || FVector::DistSquared(AbsoluteCamera, AnchorCm) > FMath::Square(1024.0 * BlockCm))
        {
            // Moving the anchor also invalidates per-light material parameters.
            if (BuiltRevision == Revision) ++Revision;
            WorldOrigin = Origin;
            Rebuild(AbsoluteCamera);
        }
        if (VolumeTexture)
        {
            if (Sun.IsVisible())
            {
                static const IConsoleVariable* SkyEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("r.SkyAtmosphere"));
                Transmission = Atmosphere && Atmosphere->IsVisible() && (!SkyEnabled || SkyEnabled->GetInt())
                    ? FAtmosphereSetup(*Atmosphere).GetTransmittanceAtGroundLevel(-Sun.GetForwardVector()) : FLinearColor::White;
                const bool bUseSunHardwareShadow = bHardwareShadows && Sun.GetCastRaytracedShadow() == ECastRayTracedShadow::Enabled;
                if (UpdateReplacement(Owner, Sun, true, bUseSunHardwareShadow, Transmission))
                {
                    Keep.Add(&Sun);
                }
            }
            const int32 Budget = LocalRayShadowBudget();
            const bool bPolicyChanged = LastLocalRayShadowBudget != Budget || bLocalHardwareShadows != bHardwareShadows;
            bRecheckLocal = LastLocalLightsRevision != LocalLightsRevision || LastLocalVolumesRevision != BuiltRevision || bPolicyChanged;
            if (bRecheckLocal)
            {
                LastLocalLightsRevision = LocalLightsRevision;
                LastLocalVolumesRevision = BuiltRevision;
                LastLocalRayShadowBudget = Budget;
                bLocalHardwareShadows = bHardwareShadows;
                TArray<ULocalLightComponent*, TInlineAllocator<64>> Affected;
                int32 FilteredLightCount = 0;
                for (ULocalLightComponent* Light : Lights)
                {
                    if (Light->Intensity > 0.f && OverlapsLocalLight(*Light))
                    {
                        Affected.Add(Light);
                        int32 Channels = FMath::CountBits(uint32(VisibleChannels(Light->GetLightColor())));
#if MC_GLASS_RGB
                        if (FBridgeGlassSun::Enabled()) Channels = FMath::Min(Channels, 1);
#endif
                        FilteredLightCount += Channels * SamplesPerEmitter(*Light);
                    }
                }

                // Enter native shadow maps above the budget and wait for headroom before
                // switching back. This avoids thrashing shadow caches as lights stream in and out.
                const int32 Threshold = bPolicyChanged || bLocalUsesRayShadows ? Budget : Budget - Budget / 4;
                const bool bUseRayShadows = bHardwareShadows && (Budget < 0 || (Budget > 0 && FilteredLightCount <= Threshold));
                UE_CLOG((bPolicyChanged || bUseRayShadows != bLocalUsesRayShadows) && FParse::Param(FCommandLine::Get(), TEXT("BridgeTrace")),
                    LogMinecraftGlassLighting, Display, TEXT("Glass local shadows: mode=%s affected=%d filteredLights=%d rayBudget=%d."),
                    bUseRayShadows ? TEXT("ray tracing") : TEXT("shadow maps"), Affected.Num(), FilteredLightCount, Budget);
                bLocalUsesRayShadows = bUseRayShadows;

                for (ULocalLightComponent* Light : Affected)
                {
                    if (UpdateReplacement(Owner, *Light, false, bUseRayShadows))
                    {
                        Keep.Add(Light);
                    }
                }
            }
        }
    }
    else
    {
        PackedPlanes = 0;
        Nodes.Reset();
        GridOccupancy.Reset();
        VolumeTexture.Reset();
        BuiltRevision = MAX_uint64;
    }
    if (!bEnabled || !VolumeTexture)
    {
        LastLocalVolumesRevision = MAX_uint64;
        LastLocalRayShadowBudget = MAX_int32;
    }
    PendingHandoffs = 0;
    for (auto It = Replacements.CreateIterator(); It; ++It)
    {
        if ((It.Value().bSun || bRecheckLocal) && !Keep.Contains(It.Key()))
        {
            Release(*It.Key(), It.Value(), true);
            It.RemoveCurrent();
        }
        else if (!TryActivateReplacement(*It.Key(), It.Value()))
        {
            ++PendingHandoffs;
        }
    }
#if MC_GLASS_RGB
    const FReplacement* ActiveSun = Replacements.Find(&Sun);
    int32 ShadowMaps = 0;
    static const IConsoleVariable* VsmEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.Virtual.Enable"));
    if (FBridgeGlassSun::LocalShadows())
    {
        ShadowMaps = ExtraGlassShadows;
        for (const auto& Pair : Replacements)
        {
            const FReplacement& Replacement = Pair.Value;
            if (!Replacement.bSun && !Replacement.bHardwareShadows)
                ShadowMaps += Replacement.Samples.Num();
        }
        const bool bMegaLights = BridgeQuality::MegaLights();
        for (ULocalLightComponent* Light : Lights)
        {
            if (Light->Intensity > 0.f && Light->CastShadows && !Replacements.Contains(Light) &&
                !(bMegaLights && Light->bAllowMegaLights) && Light->GetCastRaytracedShadow() != ECastRayTracedShadow::Enabled)
                ++ShadowMaps;
        }
    }
    const bool bVirtual = VsmEnabled && VsmEnabled->GetBool();
    // A distant cluster can cover only a small part of the viewport. Count
    // every cube allocation, but scale VSM demand by projected coverage.
    const int32 ClusterCount = FBridgeGlassSun::LocalShadows() ? ClusterShadowMaps : 0;
    ApplyPageBudget(bVirtual ? ShadowMaps + (ClusterCount ? ClusterScreenEquivalents : 0) : 0, Owner.GetWorld());
    ShadowMaps += ClusterCount;
    ApplyCubeBudget(bVirtual ? 0 : ShadowMaps);
    const FVector OriginCm(Owner.GetWorld()->OriginLocation);
    PrepareLite(LiteMode, CameraCm + OriginCm);
    const bool bProjected = Lite && !Lite->Data->Vertices.IsEmpty();
    const bool bTransmission = FBridgeGlassSun::Enabled() && VolumeTexture && !Nodes.IsEmpty();
    const bool bWindowOnly = HasWindowSurfaces() && BridgeQuality::AutomaticWindowHitLighting() && FBridgeGlassSun::Enabled();
    if (bProjected || bTransmission || bWindowOnly || ShadowMaps || (FBridgeGlassSun::LocalShadows() && !ExtraGlassOrigins.IsEmpty()))
    {
        // The sign scopes automatic material retries to front-layer reflections.
        // Use a stable per-view tag, independent of camera motion and cache hits.
        const float Mode = FBridgeGlassSun::LocalShadows() ? (CubeCap ? 73523.f : 73522.f) : 73524.f;
        const float Tag = bWindowOnly ? -Mode : Mode;
        if (!GlassSun || !GlassSun->Matches(Owner.GetWorld(), !bTransmission, Tag, bProjected ? LiteMode : 0))
        {
            GlassSun = FSceneViewExtensions::NewExtension<FBridgeGlassSun>(Owner.GetWorld(), !bTransmission, Tag, bProjected ? LiteMode : 0);
            UE_CLOG(FParse::Param(FCommandLine::Get(), TEXT("BridgeTrace")), LogMinecraftGlassLighting, Display,
                TEXT("Glass view frontRetryOnly=%d volumes=%d"), int32(bWindowOnly), int32(bTransmission));
        }
        if (bProjected) PublishLite(CameraCm, OriginCm, Sun, Lights);
        if (!bTransmission) return;
        const bool bSunReady = ActiveSun && ActiveSun->bSourceSuppressed && ActiveSun->bSingle;
        const FLinearColor Correction = bSunReady
            ? Sun.GetLightColor() * Transmission / ActiveSun->Samples[0].Light->GetLightColor()
            : FLinearColor::White;
        TArray<FVector3f> Origins;
        TArray<FVector4f> Candidates;
        TArray<FBridgeGlassSun::FCostNode> CostTree;
        const bool bSparse = FBridgeGlassSun::Sparse();
        if (bSparse && GlassSun->CostVersionGT != BuiltRevision)
        {
            const int32 Count = FMath::Min(Nodes.Num(), 2048);
            CostTree.Reserve(Count);
            for (int32 I = 0; I < Count; ++I)
            {
                const FNode& Node = Nodes[I];
                CostTree.Add({Node.Bounds, Node.Escape, Node.Volume != INDEX_NONE});
            }
            GlassSun->CostVersionGT = BuiltRevision;
        }
        if (bSparse || FBridgeGlassSun::DeepResolution())
        {
            const FVector BaseCm = AnchorCm - FVector(WorldOrigin);
            TMap<FVector3f, int32> ByOrigin;
            if (bSparse)
            {
                Candidates.Reserve(ExtraGlassOrigins.Num() + Lights.Num());
                ByOrigin.Reserve(ExtraGlassOrigins.Num() + Lights.Num());
            }
            const auto Add = [&](FVector Position, float RadiusCm)
            {
                const FVector3f Relative((Position - BaseCm) / BlockCm);
                if (!bSparse)
                {
                    if (Origins.Num() < 16) Origins.AddUnique(Relative);
                    return;
                }
                // Co-located emitters share a transmission record. Cover the
                // union of their attenuation volumes without changing order.
                const float Radius = RadiusCm / BlockCm;
                if (const int32* Index = ByOrigin.Find(Relative))
                {
                    float& Existing = Candidates[*Index].W;
                    Existing = FMath::Max(Existing, Radius);
                }
                else ByOrigin.Add(Relative, Candidates.Emplace(Relative, Radius));
            };
            check(!bSparse || ExtraGlassOrigins.Num() == ExtraGlassRadii.Num());
            for (int32 I = 0; I < ExtraGlassOrigins.Num(); ++I)
                Add(ExtraGlassOrigins[I], bSparse ? ExtraGlassRadii[I] : 0.f);
            for (ULocalLightComponent* Light : Lights)
            {
                if (!bSparse && Origins.Num() >= 16) break;
                if (const auto* State = Replacements.Find(Light); State && State->bSourceSuppressed)
                {
                    for (const auto& Sample : State->Samples)
                        if (Sample.Light->Intensity > 0) Add(Sample.Light->GetComponentLocation(), Light->AttenuationRadius);
                }
                else if (Light->Intensity > 0 && Light->IsVisible()) Add(Light->GetComponentLocation(), Light->AttenuationRadius);
            }
        }
        ENQUEUE_RENDER_COMMAND(PublishGlassSun)([State = GlassSun, Origins = MoveTemp(Origins), Resource = VolumeTexture->GetResource(),
            bSparse, Candidates = MoveTemp(Candidates), CostTree = MoveTemp(CostTree),
            Anchor = AnchorCm - FVector(WorldOrigin), Count = Nodes.Num(), Version = BuiltRevision,
            Dir = bSunReady ? FVector3f(-Sun.GetForwardVector()).GetSafeNormal() : FVector3f::ZeroVector, Tint = FVector3f(Correction.R, Correction.G, Correction.B)]
            (FRHICommandListImmediate&) mutable
        {
            if (bSparse)
            {
                State->Candidates = MoveTemp(Candidates);
                if (!CostTree.IsEmpty()) State->CostTree = MoveTemp(CostTree);
            }
            else State->DeepOrigins = MoveTemp(Origins);
            State->Publish(Resource, Anchor, Count, Dir, Tint, Version);
        });
    }
    else GlassSun.Reset();
#endif
}

void FBridgeGlassLighting::UpdateLocalMotion(TConstArrayView<FSphere> Motion)
{
#if MC_GLASS_RGB
    static const bool PreserveHistory = FParse::Param(FCommandLine::Get(), TEXT("BridgeShadowKeepHistory"));
    if (!GlassSun || PreserveHistory || !FBridgeGlassSun::LocalShadows()) return;
    if (Motion.IsEmpty() && !GlassSun->bHadMotionGT) return;
    GlassSun->bHadMotionGT = !Motion.IsEmpty();
    ENQUEUE_RENDER_COMMAND(PublishMovingLightBounds)([State = GlassSun, Bounds = TArray<FSphere>(Motion)](FRHICommandListImmediate&) mutable
    {
        State->MovingBounds = MoveTemp(Bounds);
    });
#endif
}
#endif

bool FBridgeGlassLighting::MayIntersect(const FBox& Bounds) const
{
    if (ProjectionMode()) return false; // Projection never requires splitting a merged emitter.
    const auto IntersectsSection = [&Bounds](const auto& Entries)
    {
        for (const auto& Pair : Entries)
        {
            const FVector Min = FVector(Pair.Key) * 16.0;
            if (Bounds.Intersect(FBox(Min, Min + FVector(16.0)))) return true;
        }
        return false;
    };
    return IntersectsSection(Sections) || IntersectsSection(Pending) ||
        IntersectsSection(AwaitingMesh) || IntersectsSection(Staged);
}
