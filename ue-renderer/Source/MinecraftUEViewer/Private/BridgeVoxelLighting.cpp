#include "BridgeVoxelLighting.h"

#if VOXGLINT_GI_DELEGATE
#include "BridgeLightingPolicy.h"
#include "BridgeVoxelShaders.h"
#include "DeferredShadingRenderer.h"
#include "HAL/IConsoleManager.h"
#include "PixelShaderUtils.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"

IMPLEMENT_GLOBAL_SHADER(FMcVoxelIrradianceCS, "/MinecraftUEViewer/Private/McVoxelLighting.usf", "IrradianceCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FMcVoxelTraceCS, "/MinecraftUEViewer/Private/McVoxelLighting.usf", "TraceCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FMcVoxelTemporalCS, "/MinecraftUEViewer/Private/McVoxelDenoise.usf", "TemporalCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FMcVoxelSpatialCS, "/MinecraftUEViewer/Private/McVoxelDenoise.usf", "SpatialCS", SF_Compute);
IMPLEMENT_GLOBAL_SHADER(FMcVoxelCompositePS, "/MinecraftUEViewer/Private/McVoxelDenoise.usf", "CompositePS", SF_Pixel);

CSV_DEFINE_CATEGORY(McVoxel, true);

namespace
{
    DECLARE_GPU_STAT_NAMED(McVoxelLighting, TEXT("MinecraftVoxelLighting"));
    DECLARE_GPU_STAT_NAMED(McVoxelUpload, TEXT("MinecraftVoxelUpload"));
    DECLARE_GPU_STAT_NAMED(McVoxelIrradiance, TEXT("MinecraftVoxelIrradiance"));
    DECLARE_GPU_STAT_NAMED(McVoxelTrace, TEXT("MinecraftVoxelTrace"));
    DECLARE_GPU_STAT_NAMED(McVoxelTemporal, TEXT("MinecraftVoxelTemporal"));
    DECLARE_GPU_STAT_NAMED(McVoxelSpatial, TEXT("MinecraftVoxelSpatial"));
    DECLARE_GPU_STAT_NAMED(McVoxelComposite, TEXT("MinecraftVoxelComposite"));

    TAutoConsoleVariable<int32> CVarCache(TEXT("mcue.VoxelGI.Cache"), 1,
        TEXT("0 omit secondary bounce, 1 cached irradiance, 2 trace each secondary bounce (non-shipping diagnostics)."), ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarTemporal(TEXT("mcue.VoxelGI.Temporal"), 1, TEXT("Reproject and clip separate diffuse and reflection histories."), ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarSpatial(TEXT("mcue.VoxelGI.Spatial"), -1, TEXT("Spatial iterations: -1 preset, 0 off, 1-3 override."), ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarStep(TEXT("mcue.VoxelGI.Downsample"), 0, TEXT("Trace spacing: 0 preset, 1-4 override."), ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarRays(TEXT("mcue.VoxelGI.Rays"), 0, TEXT("Diffuse rays per sample: 0 preset, 1-16 override."), ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarGlossyReference(TEXT("mcue.VoxelGI.GlossyReference"), 0,
        TEXT("16 samples per glossy point for non-shipping diagnostics. Incompatible with per-hit bounce."), ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarDebug(TEXT("mcue.VoxelGI.Debug"), 0,
        TEXT("0 normal, 1 incident diffuse, 2 incident reflections, 3 history age, 4 cache support, 5 omit voxel reflections, 6 omit voxel contribution."), ECVF_RenderThreadSafe);
    TAutoConsoleVariable<float> CVarGain(TEXT("mcue.VoxelGI.Intensity"), 1.f, TEXT("Indirect light multiplier."), ECVF_RenderThreadSafe);
#if !UE_BUILD_SHIPPING && PLATFORM_MAC
    TAutoConsoleVariable<int32> CVarSplitTiming(TEXT("mcue.VoxelGI.SplitTiming"), 0,
        TEXT("Diagnostic only: separate Metal compute encoders with a one-record blit. Adds overhead."), ECVF_RenderThreadSafe);
#endif

    constexpr uint32 ProbeCount = 64 * 32 * 64;
}

class FBridgeVoxelRenderer final
{
public:
    explicit FBridgeVoxelRenderer(FSceneInterface* InScene) : Scene(InScene) {}

    void Start()
    {
        Handle = FGlobalIlluminationPluginDelegates::RenderDiffuseIndirectLight().AddRaw(this, &FBridgeVoxelRenderer::Render);
    }

    void Stop()
    {
        FGlobalIlluminationPluginDelegates::RenderDiffuseIndirectLight().Remove(Handle);
        Reset();
    }

    void Reset()
    {
        Frame = {};
        Pool = {};
        History = {};
        Probes.SafeRelease();
        LastSequence = 0;
    }

    void Receive(const FBridgeVoxelFrame& Next, BridgeVoxel::FWindowUpdate&& Delta)
    {
        if (Frame.Scene != Next.Scene) Reset();
        Frame = Next;
        Pool.Receive(MoveTemp(Delta));
    }

private:
    void Render(const FScene&, const FViewInfo& View, FRDGBuilder& Graph, FGlobalIlluminationPluginResources& Resources);

    struct FHistory
    {
        TRefCountPtr<IPooledRenderTarget> Geometry, Diffuse, Specular, Moments;
        FIntPoint Size = FIntPoint::ZeroValue;
        FIntRect Rect;
        FMcVoxelRays Rays{};
        uint32 Key = 0;
        int32 Step = 0;
        int32 ProbeBlocks = 0;
        FVector Eye = FVector::ZeroVector;
        FVector3f Sky = FVector3f::ZeroVector, Sun = FVector3f::ZeroVector, ToSun = FVector3f::ZeroVector;
        float Emission = 0;
        float Roughness = 0;
        bool bCache = false;
        bool bPerHit = false;
        bool bGlossyReference = false;
    };

    FDelegateHandle Handle;
    FSceneInterface* Scene;
    FBridgeVoxelFrame Frame;
    FMcVoxelPagePool Pool;
    FHistory History;
    TRefCountPtr<FRDGPooledBuffer> Probes;
    uint32 LastSequence = 0;
};

FBridgeVoxelLighting::FBridgeVoxelLighting(FSceneInterface* Scene)
    : Renderer(MakeShared<FBridgeVoxelRenderer, ESPMode::ThreadSafe>(Scene))
{
    ENQUEUE_RENDER_COMMAND(StartVoxelGI)([State = Renderer](FRHICommandListImmediate&) { State->Start(); });
}

FBridgeVoxelLighting::~FBridgeVoxelLighting()
{
    ENQUEUE_RENDER_COMMAND(StopVoxelGI)([State = MoveTemp(Renderer)](FRHICommandListImmediate&) { State->Stop(); });
}

bool FBridgeVoxelLighting::Supported()
{
    return !GUsingNullRHI && GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5 && IsUsingGBuffers(GMaxRHIShaderPlatform);
}

void FBridgeVoxelLighting::Reset()
{
    Window.Reset();
    bActive = false;
    Sequence = 0;
    ENQUEUE_RENDER_COMMAND(ResetVoxelGI)([State = Renderer](FRHICommandListImmediate&) { State->Reset(); });
}

void FBridgeVoxelLighting::Update(const FVector& Eye, FBridgeVoxelFrame Frame, bool bEnabled)
{
    if (!bEnabled)
    {
        if (bActive)
        {
            Window.Invalidate();
            ENQUEUE_RENDER_COMMAND(SuspendVoxelGI)([State = Renderer](FRHICommandListImmediate&) { State->Reset(); });
        }
        bActive = false;
        return;
    }
    bActive = true;
    // The low six bits of a probe key store its sample count. Rotate the epoch
    // before tags wrap, even in clients left open for many days.
    if (Sequence >= (1u << 26) - 1u)
    {
        Sequence = 0;
        Window.Invalidate();
        ENQUEUE_RENDER_COMMAND(RotateVoxelEpoch)([State = Renderer](FRHICommandListImmediate&) { State->Reset(); });
    }
    Frame.Frame = ++Sequence;
    BridgeVoxel::FWindowUpdate Delta;
    if (!Window.Prepare(Eye, Frame.Frame, Delta)) Delta.Pages.Reset();
    CSV_CUSTOM_STAT(McVoxel, Sections, Window.Num(), ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, Uploads, Delta.Uploads.Num(), ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, Travel, int32(Frame.bTravel), ECsvCustomStatOp::Set);
    ENQUEUE_RENDER_COMMAND(UpdateVoxelGI)(
        [State = Renderer, Frame, Update = MoveTemp(Delta)](FRHICommandListImmediate&) mutable
        {
            State->Receive(Frame, MoveTemp(Update));
        });
}

void FMcVoxelPagePool::Receive(BridgeVoxel::FWindowUpdate&& Delta)
{
    if (Delta.Pages.IsEmpty()) return;
    Window.Origin = Delta.Origin;
    Window.Resident = Delta.Resident;
    Window.Pages = MoveTemp(Delta.Pages);
    Window.Uploads.Append(MoveTemp(Delta.Uploads));
}

void FMcVoxelPagePool::Upload(FRDGBuilder& Graph, FMcVoxelGrid& Grid)
{
    using namespace BridgeVoxel;
    FRDGBufferRef Volume = Cells ? Graph.RegisterExternalBuffer(Cells) : Graph.CreateBuffer(
        FRDGBufferDesc::CreateStructuredDesc(4, PageCount * PageWords), TEXT("McVoxel.Cells"));
    if (!Cells)
    {
        AddClearUAVPass(Graph, Graph.CreateUAV(Volume), 0u);
        Graph.QueueBufferExtraction(Volume, &Cells);
    }

    FRDGBufferRef Table = nullptr;
    if (!Window.Pages.IsEmpty())
    {
        RDG_EVENT_SCOPE_STAT(Graph, McVoxelUpload, "MinecraftVoxelUpload");
        Table = CreateStructuredBuffer(Graph, TEXT("McVoxel.Pages"), Window.Pages);
        Graph.QueueBufferExtraction(Table, &Pages);
        Window.Pages.Reset();
        for (const auto& Pair : Window.Uploads)
        {
            const FRDGBufferRef Data = CreateStructuredBuffer(Graph, TEXT("McVoxel.Upload"), Pair.Value);
            AddCopyBufferPass(Graph, Volume, uint64(Pair.Key) * PageWords * 4, Data, 0, Pair.Value.Num() * 4);
        }
        Window.Uploads.Reset();
    }
    else
    {
        Table = Graph.RegisterExternalBuffer(Pages);
    }
    Grid.VoxelCells = Graph.CreateSRV(Volume);
    Grid.VoxelPages = Graph.CreateSRV(Table);
    Grid.GridMin = Window.Origin;
}

void FBridgeVoxelRenderer::Render(const FScene&, const FViewInfo& View, FRDGBuilder& Graph,
    FGlobalIlluminationPluginResources& Resources)
{
    if (!Frame.Frame || Frame.Frame == LastSequence || View.Family->Scene != Scene ||
        !View.bIsGameView || View.bIsSceneCapture || View.bIsReflectionCapture || !Resources.SceneColor ||
        !Resources.SceneDepthZ || View.ViewRect.IsEmpty() || !Pool.IsReady()) return;

    RDG_EVENT_SCOPE_STAT(Graph, McVoxelLighting, "MinecraftVoxelLighting");
    const FGlobalShaderMap* Map = GetGlobalShaderMap(View.GetFeatureLevel());
    auto Budget = BridgeLightingPolicy::VoxelBudget(Frame.Tier, Frame.bTravel);
    // Travel reduces how many probes we refresh, not the lighting they measure.
    // Otherwise a short ray that missed a wall can bias a stationary probe for
    // many update periods after the screen-space budget has already recovered.
    const int32 ProbeBlocks = BridgeLightingPolicy::VoxelBudget(Frame.Tier, false).TraceBlocks;
    const int32 Step = CVarStep.GetValueOnRenderThread();
    const int32 Rays = CVarRays.GetValueOnRenderThread();
    const int32 Filters = CVarSpatial.GetValueOnRenderThread();
    if (Step > 0) Budget.Downsample = FMath::Min(Step, 4);
    if (Rays > 0) Budget.DiffuseRays = FMath::Min(Rays, 16);
    if (Filters >= 0) Budget.FilterPasses = FMath::Min(Filters, 3);
    const int32 CacheMode = CVarCache.GetValueOnRenderThread();
    const bool bPerHit = !UE_BUILD_SHIPPING && CacheMode == 2;
    const bool bGlossyReference = !UE_BUILD_SHIPPING && !bPerHit && CVarGlossyReference.GetValueOnRenderThread() != 0;
    const bool bCache = CacheMode != 0 && !bPerHit;
    const FVector WorldEye = View.ViewMatrices.GetViewOrigin();
    const FVector Eye(-WorldEye.Y * .01, WorldEye.Z * .01, WorldEye.X * .01);
    const FIntPoint Size = FIntPoint::DivideAndRoundUp(View.ViewRect.Size(), Budget.Downsample);
    const auto Changed = [](const FVector3f& A, const FVector3f& B)
    {
        return (A - B).SizeSquared() > FMath::Max(.01f, A.SizeSquared() * .04f);
    };
    const bool bLightCut = ProbeBlocks != History.ProbeBlocks || Changed(Frame.Sky, History.Sky) || Changed(Frame.Sun, History.Sun) ||
        FVector3f::DotProduct(Frame.ToSun, History.ToSun) < 0.98f || FMath::Abs(Frame.Emission - History.Emission) > .5f;
    const bool bHistory = History.Geometry && LastSequence + 1 == Frame.Frame && !View.bCameraCut &&
        History.Key == View.GetViewKey() && History.Rect == View.ViewRect && History.Size == Size &&
        History.Step == Budget.Downsample && FVector::DistSquared(History.Eye, Eye) < 64. &&
        History.bCache == bCache && History.bPerHit == bPerHit && History.bGlossyReference == bGlossyReference &&
        !bLightCut && History.Roughness == Frame.Roughness &&
        CVarTemporal.GetValueOnRenderThread() != 0;

    FMcVoxelLight Light{};
    Pool.Upload(Graph, Light.Grid);
#if !UE_BUILD_SHIPPING && PLATFORM_MAC
    // Apple GPUs report timestamps at encoder boundaries. Without an intervening blit
    // the whole compute chain is often attributed to its first dispatch in UE CSV.
    FRDGBufferRef TimingMarker = nullptr;
    if (CVarSplitTiming.GetValueOnRenderThread())
    {
        TimingMarker = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(BridgeVoxel::FPage), 1), TEXT("McVoxel.TimingMarker"));
        Graph.ConvertToExternalBuffer(TimingMarker);
    }
    const auto SplitTiming = [&]()
    {
        if (TimingMarker)
            AddCopyBufferPass(Graph, TimingMarker, 0, Light.Grid.VoxelPages->GetParent(), 0, sizeof(BridgeVoxel::FPage));
    };
#else
    const auto SplitTiming = []() {};
#endif
    Light.SkyLightRGB = Frame.Sky;
    Light.SunLightRGB = Frame.Sun;
    Light.ToSunMC = Frame.ToSun;
    Light.EmissionGain = Frame.Emission;
    Light.Sequence = Frame.Frame;
    Light.MaxDistance = Budget.TraceBlocks;
    Light.ProbeMin = FIntVector(FMath::FloorToInt(Eye.X) - 32, FMath::FloorToInt(Eye.Y) - 16, FMath::FloorToInt(Eye.Z) - 32);
    FMcVoxelView Screen{};
    Screen.View = View.ViewUniformBuffer;
    Screen.SceneTextures = CreateSceneTextureUniformBuffer(Graph, View, ESceneTextureSetupMode::SceneDepth |
        ESceneTextureSetupMode::GBuffers | ESceneTextureSetupMode::SceneVelocity);
    Screen.PixelMin = View.ViewRect.Min;
    Screen.PixelSize = View.ViewRect.Size();
    Screen.PixelStep = Budget.Downsample;
    Screen.WorkSize = Size;

    const FMatrix ScreenToWorld = View.ViewMatrices.GetScreenToClipMatrix() * View.ViewMatrices.GetClipToTranslatedWorld();
    const auto RowMC = [&](int32 Index)
    {
        const auto& Row = ScreenToWorld.M[Index];
        return FVector3f(-Row[1], Row[2], Row[0]);
    };
    FMcVoxelRays Directions{};
    const float Shift = Screen.PixelStep / 2 + .5f;
    Directions.RayDx = RowMC(0) * (2.f * Screen.PixelStep / Screen.PixelSize.X);
    Directions.RayDy = RowMC(1) * (-2.f * Screen.PixelStep / Screen.PixelSize.Y);
    Directions.Ray00 = RowMC(2) + RowMC(0) * (2.f * Shift / Screen.PixelSize.X - 1.f) +
        RowMC(1) * (1.f - 2.f * Shift / Screen.PixelSize.Y);
    Directions.LastSample = (FVector2f(Screen.PixelSize) - FVector2f(Shift + .5f)) / float(Screen.PixelStep);

    if (!LastSequence)
    {
        UE_LOG(LogTemp, Display, TEXT("VoxelGI rendered: scene=%u pages=%d input=%dx%d work=%dx%d rays=%d cache=%d filter=%d refl=%.2f"),
            Frame.Scene, Pool.Resident(), Screen.PixelSize.X, Screen.PixelSize.Y, Size.X, Size.Y, Budget.DiffuseRays,
            bCache, Budget.FilterPasses, Frame.Roughness);
    }
    CSV_CUSTOM_STAT(McVoxel, Resident, Pool.Resident(), ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, Step, Budget.Downsample, ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, History, int32(bHistory), ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, Debug, CVarDebug.GetValueOnRenderThread(), ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, Rays, Budget.DiffuseRays, ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, GlossyRays, Frame.Roughness > 0.f ? (bGlossyReference ? 16 : 1) : 0, ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, Reach, Budget.TraceBlocks, ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, ProbeReach, bCache ? ProbeBlocks : 0, ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, PerHit, int32(bPerHit), ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, ProbePeriod, bCache ? Budget.CachePeriod : 0, ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, Spatial, Budget.FilterPasses, ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, GlossyLimit, Frame.Roughness, ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, Width, Screen.PixelSize.X, ECsvCustomStatOp::Set);
    CSV_CUSTOM_STAT(McVoxel, Height, Screen.PixelSize.Y, ECsvCustomStatOp::Set);

    FRDGBufferRef Cache = nullptr;
    if (bCache)
    {
        RDG_EVENT_SCOPE_STAT(Graph, McVoxelIrradiance, "MinecraftVoxelIrradiance");
        if (!Probes)
        {
            Cache = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, ProbeCount * 4), TEXT("McVoxel.Probes"));
        }
        else Cache = Graph.RegisterExternalBuffer(Probes);
        if (!Probes || bLightCut) AddClearUAVPass(Graph, Graph.CreateUAV(Cache), 0u);
        auto* P = Graph.AllocParameters<FMcVoxelIrradianceCS::FParameters>();
        P->Light = Light;
        P->Light.MaxDistance = ProbeBlocks;
        P->ProbeOutput = Graph.CreateUAV(Cache);
        P->ProbePeriod = Budget.CachePeriod;
        P->ProbeRays = Budget.ProbeRays;
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("Voxel irradiance 1/%d", Budget.CachePeriod),
            TShaderMapRef<FMcVoxelIrradianceCS>(Map), P, FIntVector(ProbeCount / Budget.CachePeriod / 64, 1, 1));
        if (!Probes) Graph.QueueBufferExtraction(Cache, &Probes);
    }
    else
    {
        Probes.SafeRelease();
        Cache = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, 4), TEXT("McVoxel.NoProbes"));
        AddClearUAVPass(Graph, Graph.CreateUAV(Cache), 0u);
    }

    SplitTiming();
    const FIntVector Groups = FComputeShaderUtils::GetGroupCount(Size, FIntPoint(8, 8));
    const auto NewTexture = [&](const TCHAR* Name)
    {
        return Graph.CreateTexture(FRDGTextureDesc::Create2D(Size, PF_FloatRGBA, FClearValueBinding::None,
            TexCreate_ShaderResource | TexCreate_UAV), Name);
    };
    FRDGTextureRef Geometry = NewTexture(TEXT("McVoxel.Geometry"));
    FRDGTextureRef Motion = NewTexture(TEXT("McVoxel.Motion"));
    FRDGTextureRef Diffuse = NewTexture(TEXT("McVoxel.Diffuse"));
    FRDGTextureRef Specular = NewTexture(TEXT("McVoxel.Specular"));
    {
        RDG_EVENT_SCOPE_STAT(Graph, McVoxelTrace, "MinecraftVoxelTrace");
        auto* P = Graph.AllocParameters<FMcVoxelTraceCS::FParameters>();
        P->Screen = Screen;
        P->Light = Light;
        P->Probes = Graph.CreateSRV(Cache);
        P->CameraInGrid = FVector3f(Eye - FVector(Light.Grid.GridMin));
        P->FarSkyVisibility = Frame.FarSkyVisibility;
        P->ReflectionLimit = Frame.Roughness;
        P->DiffuseRays = Budget.DiffuseRays;
        P->UseCache = bCache;
        P->LastSequence = LastSequence;
        P->OutDiffuse = Graph.CreateUAV(Diffuse);
        P->OutSpecular = Graph.CreateUAV(Specular);
        P->OutGeo = Graph.CreateUAV(Geometry);
        P->OutReproject = Graph.CreateUAV(Motion);
        FMcVoxelTraceCS::FPermutationDomain Permutation;
        Permutation.Set<FMcVoxelTraceCS::FPerHitBounce>(bPerHit);
        Permutation.Set<FMcVoxelTraceCS::FGlossyReference>(bGlossyReference);
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("Voxel DDA %dx%d", Size.X, Size.Y),
            TShaderMapRef<FMcVoxelTraceCS>(Map, Permutation), P, Groups);
    }

    SplitTiming();
    FRDGTextureRef Moments = nullptr;
    if (Budget.FilterPasses > 0 || CVarTemporal.GetValueOnRenderThread() != 0)
    {
        Moments = NewTexture(TEXT("McVoxel.Moments"));
        RDG_EVENT_SCOPE_STAT(Graph, McVoxelTemporal, "MinecraftVoxelTemporal");
        auto* P = Graph.AllocParameters<FMcVoxelTemporalCS::FParameters>();
        P->Input.InGeo = Geometry;
        P->Input.InDiffuse = Diffuse;
        P->Input.InSpecular = Specular;
        P->Reproject = Motion;
        P->Rays = Directions;
        P->PrevRay00 = History.Rays.Ray00;
        P->PrevRayDx = History.Rays.RayDx;
        P->PrevRayDy = History.Rays.RayDy;
        P->PrevGeo = bHistory ? Graph.RegisterExternalTexture(History.Geometry) : Geometry;
        P->PrevDiffuse = bHistory ? Graph.RegisterExternalTexture(History.Diffuse) : Diffuse;
        P->PrevSpecular = bHistory ? Graph.RegisterExternalTexture(History.Specular) : Specular;
        P->PrevMoments = bHistory ? Graph.RegisterExternalTexture(History.Moments) : Motion;
        P->WorkSize = Size;
        P->HistoryValid = bHistory;
        P->HistoryLimit = FVector2f(Budget.DiffuseFrames, Budget.GlossyFrames);
        Diffuse = NewTexture(TEXT("McVoxel.DiffuseHistory"));
        Specular = NewTexture(TEXT("McVoxel.SpecularHistory"));
        P->OutDiffuse = Graph.CreateUAV(Diffuse);
        P->OutSpecular = Graph.CreateUAV(Specular);
        P->OutMoments = Graph.CreateUAV(Moments);
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("Voxel reproject"), TShaderMapRef<FMcVoxelTemporalCS>(Map), P, Groups);
        // Feed only the temporal signal back. Reusing the spatial result would blur motion every frame.
        Graph.QueueTextureExtraction(Geometry, &History.Geometry);
        Graph.QueueTextureExtraction(Diffuse, &History.Diffuse);
        Graph.QueueTextureExtraction(Specular, &History.Specular);
        Graph.QueueTextureExtraction(Moments, &History.Moments);
    }
    else History = {};
    SplitTiming();
    if (Budget.FilterPasses)
    {
        RDG_EVENT_SCOPE_STAT(Graph, McVoxelSpatial, "MinecraftVoxelSpatial");
        for (int32 I = 0; I < Budget.FilterPasses; ++I)
        {
            auto* P = Graph.AllocParameters<FMcVoxelSpatialCS::FParameters>();
            P->Input.InGeo = Geometry;
            P->Input.InDiffuse = Diffuse;
            P->Input.InSpecular = Specular;
            P->Moments = Moments;
            P->Rays = Directions;
            P->WorkSize = Size;
            // Reprojection has already gathered the immediate coplanar neighbors.
            P->FilterStep = 1 << (I + int32(bHistory));
            Diffuse = NewTexture(TEXT("McVoxel.DiffuseFilter"));
            Specular = NewTexture(TEXT("McVoxel.SpecularFilter"));
            P->OutDiffuse = Graph.CreateUAV(Diffuse);
            P->OutSpecular = Graph.CreateUAV(Specular);
            FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("Voxel edge filter %d", P->FilterStep), TShaderMapRef<FMcVoxelSpatialCS>(Map), P, Groups);
        }
    }
    {
        RDG_EVENT_SCOPE_STAT(Graph, McVoxelComposite, "MinecraftVoxelComposite");
        auto* P = Graph.AllocParameters<FMcVoxelCompositePS::FParameters>();
        P->Screen = Screen;
        P->Input.InGeo = Geometry;
        P->Rays = Directions;
        P->Input.InDiffuse = Diffuse;
        P->Input.InSpecular = Specular;
        P->SkyLightRGB = Frame.Sky;
        P->FarSkyVisibility = Frame.FarSkyVisibility;
        P->ReflectionLimit = Frame.Roughness;
        P->IndirectScale = FMath::Clamp(CVarGain.GetValueOnRenderThread(), 0.f, 8.f);
        P->DebugMode = CVarDebug.GetValueOnRenderThread();
        P->RenderTargets[0] = FRenderTargetBinding(Resources.SceneColor, ERenderTargetLoadAction::ELoad);
        FPixelShaderUtils::AddFullscreenPass(Graph, Map, RDG_EVENT_NAME("Voxel joint upsample and composite"),
            TShaderMapRef<FMcVoxelCompositePS>(Map), P, View.ViewRect,
            TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_One>::GetRHI());
    }
    LastSequence = Frame.Frame;
    History.Eye = Eye;
    History.Key = View.GetViewKey();
    History.Rect = View.ViewRect;
    History.Size = Size;
    History.Rays = Directions;
    History.Step = Budget.Downsample;
    History.ProbeBlocks = ProbeBlocks;
    History.Sky = Frame.Sky;
    History.Sun = Frame.Sun;
    History.ToSun = Frame.ToSun;
    History.Emission = Frame.Emission;
    History.Roughness = Frame.Roughness;
    History.bCache = bCache;
    History.bPerHit = bPerHit;
    History.bGlossyReference = bGlossyReference;
}

#else

// Older installed distributions may ship without the private GI hook.
// No renderer is instantiated and the quality policy keeps UE's normal GI.
FBridgeVoxelLighting::FBridgeVoxelLighting(FSceneInterface*) {}
FBridgeVoxelLighting::~FBridgeVoxelLighting() = default;
bool FBridgeVoxelLighting::Supported() { return false; }
void FBridgeVoxelLighting::Reset() { Window.Reset(); }
void FBridgeVoxelLighting::Update(const FVector&, FBridgeVoxelFrame, bool) {}

#endif
