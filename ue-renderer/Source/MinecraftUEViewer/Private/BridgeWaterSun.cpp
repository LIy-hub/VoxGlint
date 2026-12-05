#include "BridgeWaterSun.h"

#include "BridgeWire.h"
#include "CommonRenderResources.h"
#include "Components/DirectionalLightComponent.h"
#include "Engine/TextureRenderTarget2D.h"
#include "GlobalShader.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "PipelineStateCache.h"
#include "RenderGraphUtils.h"
#include "SceneView.h"
#include "ShaderParameterStruct.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace
{
    DEFINE_LOG_CATEGORY_STATIC(LogMinecraftWaterSun, Log, All);

    constexpr int32 ShadowSize = 512;
    constexpr int32 MaxCasterQuads = 196608;
    constexpr float WaterIOR = 1.333f;
    constexpr double SnapCm = 1600.0;
    constexpr double CasterGatherLimitCm = 100.0 * (84.0 + 14.0);

    bool IsBridgeTraceEnabled()
    {
        static const bool bEnabled = FParse::Param(FCommandLine::Get(), TEXT("BridgeTrace"));
        return bEnabled;
    }

    bool IsInCasterRange(const FVector& Delta)
    {
        return FMath::Abs(Delta.X) < CasterGatherLimitCm &&
               FMath::Abs(Delta.Y) < CasterGatherLimitCm &&
               FMath::Abs(Delta.Z) < CasterGatherLimitCm;
    }

    DECLARE_GPU_STAT_NAMED(McWaterP2Shadows, TEXT("MinecraftWaterP2Shadows"));

    class FWaterSunShadowVS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FWaterSunShadowVS);
        SHADER_USE_PARAMETER_STRUCT(FWaterSunShadowVS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float3>, CasterPositions)
            SHADER_PARAMETER(FVector3f, ShadowAxis)
            SHADER_PARAMETER(FVector3f, ShadowCenterM)
            SHADER_PARAMETER(float, ShadowRadiusM)
            SHADER_PARAMETER(uint32, StartQuad)
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
        {
            return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM5);
        }
    };

    class FWaterSunShadowPS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FWaterSunShadowPS);
        SHADER_USE_PARAMETER_STRUCT(FWaterSunShadowPS, FGlobalShader);

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, WaterGrid)
            SHADER_PARAMETER(uint32, WaterOnly)
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
        {
            return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM5);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FWaterSunShadowVS, "/MinecraftUEViewer/Private/McWaterSunShadow.usf", "MainVS", SF_Vertex);
    IMPLEMENT_GLOBAL_SHADER(FWaterSunShadowPS, "/MinecraftUEViewer/Private/McWaterSunShadow.usf", "MainPS", SF_Pixel);

    BEGIN_SHADER_PARAMETER_STRUCT(FWaterSunShadowPass, )
        SHADER_PARAMETER_STRUCT_INCLUDE(FWaterSunShadowVS::FParameters, VS)
        SHADER_PARAMETER_STRUCT_INCLUDE(FWaterSunShadowPS::FParameters, PS)
        RENDER_TARGET_BINDING_SLOTS()
    END_SHADER_PARAMETER_STRUCT()

    FVector SectionOrigin(const FIntVector& Section)
    {
        return BridgeWire::ToUnreal(Section.X * 16.0, Section.Y * 16.0, Section.Z * 16.0) * BridgeWire::BlockSize;
    }

    FVector CasterOffsetFromCenter(const FIntVector& Section, const FVector& Center)
    {
        return SectionOrigin(Section) + FVector(800, -800, 800) - Center;
    }

    UTextureRenderTarget2D* MakeShadow(UObject* Owner)
    {
        auto* Shadow = NewObject<UTextureRenderTarget2D>(Owner);
        Shadow->ClearColor = FLinearColor::Black;
        Shadow->Filter = TF_Nearest;
        Shadow->AddressX = Shadow->AddressY = TA_Clamp;
        Shadow->InitCustomFormat(ShadowSize, ShadowSize, PF_R32_FLOAT, true);
        return Shadow;
    }

    FRDGTextureRef RegisterTexture(FRDGBuilder& Graph, FTextureResource* Resource, const TCHAR* Name)
    {
        if (!Resource || !Resource->TextureRHI)
        {
            return nullptr;
        }
        return RegisterExternalTexture(Graph, Resource->TextureRHI, Name);
    }

    void DrawShadowSlice(FRDGBuilder& Graph, const FGlobalShaderMap* ShaderMap, const FBridgeWaterSunFrame& Frame,
        FRDGBufferSRVRef Casters, FRDGTextureRef Grid, FRDGTextureRef Target, FRDGTextureRef Depth, bool bWater,
        uint32 StartQuad, uint32 QuadCount, bool bClear)
    {
        if (QuadCount == 0) return;
        const FIntPoint Size = Target->Desc.Extent;
        auto* Parameters = Graph.AllocParameters<FWaterSunShadowPass>();
        Parameters->VS.CasterPositions = Casters;
        Parameters->VS.ShadowAxis = bWater ? Frame.SunWater : Frame.SunAir;
        Parameters->VS.ShadowCenterM = Frame.CenterM;
        Parameters->VS.ShadowRadiusM = Frame.RadiusM;
        Parameters->VS.StartQuad = StartQuad;
        Parameters->PS.WaterGrid = Grid;
        Parameters->PS.WaterOnly = bWater;
        const ERenderTargetLoadAction LoadAction = bClear ? ERenderTargetLoadAction::EClear : ERenderTargetLoadAction::ELoad;
        Parameters->RenderTargets[0] = FRenderTargetBinding(Target, LoadAction);
        Parameters->RenderTargets.DepthStencil = FDepthStencilBinding(Depth, LoadAction,
            ERenderTargetLoadAction::ENoAction, FExclusiveDepthStencil::DepthWrite_StencilNop);
        const TShaderMapRef<FWaterSunShadowVS> VS(ShaderMap);
        const TShaderMapRef<FWaterSunShadowPS> PS(ShaderMap);
        const uint32 PrimCount = QuadCount * 2;
        Graph.AddPass(bWater ? RDG_EVENT_NAME("WaterP2.RefractedShadow") : RDG_EVENT_NAME("WaterP2.AirShadow"),
            Parameters, ERDGPassFlags::Raster | ERDGPassFlags::NeverCull,
            [Parameters, VS, PS, Size, PrimCount](FRHICommandList& RHICmd)
            {
                RHICmd.SetViewport(0, 0, 0.0f, Size.X, Size.Y, 1.0f);
                FGraphicsPipelineStateInitializer Pipeline;
                RHICmd.ApplyCachedRenderTargets(Pipeline);
                Pipeline.BlendState = TStaticBlendState<>::GetRHI();
                Pipeline.RasterizerState = TStaticRasterizerState<FM_Solid, CM_None>::GetRHI();
                Pipeline.DepthStencilState = TStaticDepthStencilState<true, CF_GreaterEqual>::GetRHI();
                Pipeline.PrimitiveType = PT_TriangleList;
                Pipeline.BoundShaderState.VertexDeclarationRHI = GEmptyVertexDeclaration.VertexDeclarationRHI;
                Pipeline.BoundShaderState.VertexShaderRHI = VS.GetVertexShader();
                Pipeline.BoundShaderState.PixelShaderRHI = PS.GetPixelShader();
                SetGraphicsPipelineState(RHICmd, Pipeline, 0);
                SetShaderParameters(RHICmd, VS, VS.GetVertexShader(), Parameters->VS);
                SetShaderParameters(RHICmd, PS, PS.GetPixelShader(), Parameters->PS);
                RHICmd.DrawPrimitive(0, PrimCount, 1);
            });
    }
}

FBridgeWaterSun::FBridgeWaterSun() = default;
FBridgeWaterSun::~FBridgeWaterSun() = default;

void FBridgeWaterSun::CommitSection(const FIntVector& Section, const FVector3f& RegionOffset,
    TConstArrayView<FVector3f> Positions)
{
    if (Positions.IsEmpty())
    {
        RemoveSection(Section);
        return;
    }
    const bool bExisting = SectionCasters.Contains(Section);
    FWaterCasterPositions& Casters = SectionCasters.FindOrAdd(Section);
    if (Casters.Num() == Positions.Num())
    {
        bool bEqual = true;
        for (int32 I = 0; I < Positions.Num(); ++I)
        {
            if (Casters[I] != (Positions[I] - RegionOffset) * 0.01f)
            {
                bEqual = false;
                break;
            }
        }
        if (bEqual)
        {
            if (IsBridgeTraceEnabled())
            {
                ++TraceStats.SkippedSame;
            }
            return;
        }
    }
    Casters.SetNumUninitialized(Positions.Num());
    for (int32 I = 0; I < Positions.Num(); ++I)
    {
        Casters[I] = (Positions[I] - RegionOffset) * 0.01f;
    }
    MarkSectionChanged(Section);
    if (IsBridgeTraceEnabled())
    {
        if (bExisting) ++TraceStats.Modified; else ++TraceStats.Added;
    }
}

void FBridgeWaterSun::RemoveSection(const FIntVector& Section)
{
    if (SectionCasters.Remove(Section))
    {
        MarkSectionChanged(Section);
        if (IsBridgeTraceEnabled()) ++TraceStats.Removed;
    }
}

void FBridgeWaterSun::MarkSectionChanged(const FIntVector& Section)
{
    const FVector Center = FVector(CachedCenterCell) * SnapCm + FVector(SnapCm * 0.5);
    const bool bAffectsGather = !CombinedCasters || IsInCasterRange(CasterOffsetFromCenter(Section, Center));
    bCastersDirty |= bAffectsGather;
    if (IsBridgeTraceEnabled())
    {
        if (bAffectsGather) ++TraceStats.InRange; else ++TraceStats.OutOfRange;
    }
}

void FBridgeWaterSun::Reset()
{
    if (BoundLight.IsValid())
    {
        SetLightFunction(*BoundLight.Get(), false);
    }
    CombinedCasters.Reset();
    SectionCasters.Reset();
    bCastersDirty = true;
}

void FBridgeWaterSun::SetLightFunction(UDirectionalLightComponent& Light, bool bEnabled)
{
    if (!bEnabled && BoundLight.Get() != &Light)
    {
        return;
    }
    UMaterialInterface* Material = bEnabled ? static_cast<UMaterialInterface*>(LightFunction.Get()) : LightFunction->Parent.Get();
    if (Light.LightFunctionMaterial != Material)
    {
        Light.SetLightFunctionMaterial(Material);
    }
    BoundLight = bEnabled ? &Light : nullptr;
}

FBridgeWaterSunFrame FBridgeWaterSun::Update(const FBridgeWaterSunInputs& Input, bool bVolume, bool bCaustics)
{
    FBridgeWaterSunFrame Frame;
    const auto FlushGtTrace = [this]()
    {
        if (!IsBridgeTraceEnabled()) return;
        const double Now = FPlatformTime::Seconds();
        if (TraceStats.LastLogTime == 0.0) TraceStats.LastLogTime = Now;
        if (Now - TraceStats.LastLogTime >= 1.0)
        {
            UE_LOG(LogMinecraftWaterSun, Display,
                TEXT("WaterSunGT added=%u mod=%u rem=%u same=%u inRange=%u outRange=%u gathers=%u gatherVerts=%llu active=%u inactive=%u reasons(cell=%u origin=%u geom=%u) totalSections=%d"),
                TraceStats.Added, TraceStats.Modified, TraceStats.Removed, TraceStats.SkippedSame,
                TraceStats.InRange, TraceStats.OutOfRange, TraceStats.Gathers, TraceStats.GatherVertices,
                TraceStats.Active, TraceStats.Inactive, TraceStats.ReasonCell, TraceStats.ReasonOrigin,
                TraceStats.ReasonGeom, SectionCasters.Num());
            TraceStats = {};
            TraceStats.LastLogTime = Now;
        }
    };
    if (!Input.Light || !Input.Grid || !Input.bNearWater || Input.Direction.Z < 0.035f || (!bVolume && !bCaustics))
    {
        if (BoundLight.IsValid()) SetLightFunction(*BoundLight.Get(), false);
        if (IsBridgeTraceEnabled())
        {
            ++TraceStats.Inactive;
            FlushGtTrace();
        }
        return Frame;
    }

    if (!AirShadow.IsValid())
    {
        AirShadow.Reset(MakeShadow(Input.Light));
        WaterShadow.Reset(MakeShadow(Input.Light));
    }
    if (bCaustics && !bTriedMaterial)
    {
        bTriedMaterial = true;
        auto* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McSunCausticsLF.M_McSunCausticsLF"),
            nullptr, LOAD_NoWarn);
        if (Base) LightFunction.Reset(UMaterialInstanceDynamic::Create(Base, Input.Light));
    }

    const FIntVector Cell(FMath::FloorToInt(Input.Eye.X / SnapCm), FMath::FloorToInt(Input.Eye.Y / SnapCm),
        FMath::FloorToInt(Input.Eye.Z / SnapCm));
    const FVector Center = FVector(Cell) * SnapCm + FVector(SnapCm * 0.5);
    const bool bWide = Input.Tier >= 2;
    Frame.RadiusM = bWide ? 80.0f : 56.0f;
    const bool bNeedGather = !CombinedCasters || CachedCenterCell != Cell || CachedGridOrigin != Input.GridOrigin || bCastersDirty;
    if (bNeedGather)
    {
        if (IsBridgeTraceEnabled())
        {
            ++TraceStats.Gathers;
            if (CachedCenterCell != Cell || !CombinedCasters) ++TraceStats.ReasonCell;
            if (CachedGridOrigin != Input.GridOrigin) ++TraceStats.ReasonOrigin;
            if (bCastersDirty) ++TraceStats.ReasonGeom;
        }
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftWaterP2CasterGather);
        struct FCandidate { const FIntVector* Section; const FWaterCasterPositions* Data; double Distance; };
        TArray<FCandidate> Candidates;
        for (const auto& Pair : SectionCasters)
        {
            const FVector Delta = CasterOffsetFromCenter(Pair.Key, Center);
            if (IsInCasterRange(Delta))
            {
                Candidates.Add({&Pair.Key, &Pair.Value, Delta.SquaredLength()});
            }
        }
        Candidates.Sort([](const FCandidate& A, const FCandidate& B) { return A.Distance < B.Distance; });
        auto Combined = MakeShared<FWaterCasterPositions, ESPMode::ThreadSafe>();
        const int32 LimitVertices = MaxCasterQuads * 4;
        for (const FCandidate& Candidate : Candidates)
        {
            const FVector3f Offset((SectionOrigin(*Candidate.Section) - Input.GridOrigin) * 0.01);
            const int32 Count = FMath::Min(Candidate.Data->Num(), LimitVertices - Combined->Num());
            for (int32 I = 0; I < Count; ++I)
            {
                Combined->Add((*Candidate.Data)[I] + Offset);
            }
            if (Combined->Num() == LimitVertices) break;
        }
        if (IsBridgeTraceEnabled())
        {
            TraceStats.GatherVertices += Combined->Num();
        }
        CombinedCasters = MoveTemp(Combined);
        ++CombinedRevision;
        CachedCenterCell = Cell;
        CachedGridOrigin = Input.GridOrigin;
        bCastersDirty = false;
    }
    if (CombinedCasters->IsEmpty())
    {
        if (BoundLight.IsValid()) SetLightFunction(*BoundLight.Get(), false);
        if (IsBridgeTraceEnabled())
        {
            ++TraceStats.Inactive;
            FlushGtTrace();
        }
        return Frame;
    }
    Frame.Casters = CombinedCasters;
    Frame.Revision = CombinedRevision;
    Frame.Grid = Input.Grid;
    Frame.GridRevision = Input.GridRevision;
    Frame.Pattern = Input.CausticPattern;
    Frame.AirShadow = AirShadow->GetResource();
    Frame.WaterShadow = WaterShadow->GetResource();
    Frame.Origin = Input.GridOrigin;
    Frame.PatternPhaseM = FVector2f(float(FMath::Fmod(Frame.Origin.X, 900.0) * 0.01),
        float(FMath::Fmod(Frame.Origin.Y, 900.0) * 0.01));
    Frame.CenterM = FVector3f((Center - Frame.Origin) * 0.01);
    Frame.SunAir = Input.Direction.GetSafeNormal();
    const FVector2f Horizontal = FVector2f(Frame.SunAir.X, Frame.SunAir.Y) / WaterIOR;
    Frame.SunWater = FVector3f(Horizontal.X, Horizontal.Y, FMath::Sqrt(FMath::Max(0.0f, 1.0f - Horizontal.SquaredLength())));
    Frame.Radiance = Input.Radiance;
    Frame.Steps = bVolume ? (Input.Tier >= 4 ? 24 : Input.Tier >= 3 ? 16 : Input.Tier >= 2 ? 14 : 6) : 0;
    Frame.bCaustics = bCaustics && LightFunction.IsValid() && Input.CausticTexture;

    if (Frame.bCaustics)
    {
        auto& Mat = *LightFunction.Get();
        const auto Vector = [](const FVector3f& V) { return FLinearColor(V.X, V.Y, V.Z); };
        Mat.SetVectorParameterValue(TEXT("P2GridOriginCm"), Vector(FVector3f(Frame.Origin)));
        Mat.SetVectorParameterValue(TEXT("P2ShadowCenterM"), Vector(Frame.CenterM));
        Mat.SetVectorParameterValue(TEXT("P2SunAir"), Vector(Frame.SunAir));
        Mat.SetVectorParameterValue(TEXT("P2SunWater"), Vector(Frame.SunWater));
        Mat.SetVectorParameterValue(TEXT("P2PatternPhaseM"), FLinearColor(Frame.PatternPhaseM.X, Frame.PatternPhaseM.Y, 0.0f));
        Mat.SetScalarParameterValue(TEXT("P2ShadowRadiusM"), Frame.RadiusM);
        Mat.SetScalarParameterValue(TEXT("P2CausticStrength"), 0.34f);
        Mat.SetTextureParameterValue(TEXT("P2WaterGrid"), Input.GridTexture);
        Mat.SetTextureParameterValue(TEXT("P2AirShadow"), AirShadow.Get());
        Mat.SetTextureParameterValue(TEXT("P2WaterShadow"), WaterShadow.Get());
        Mat.SetTextureParameterValue(TEXT("CausticsTex"), Input.CausticTexture);
    }
    SetLightFunction(*Input.Light, Frame.bCaustics);
    if (IsBridgeTraceEnabled())
    {
        ++TraceStats.Active;
        FlushGtTrace();
    }
    return Frame;
}

FBridgeWaterSunTextures FBridgeWaterSunRenderState::Prepare(FRDGBuilder& Graph, const FSceneViewFamily& Family,
    const FBridgeWaterSunFrame& Frame)
{
    const auto FlushRtTrace = [this]()
    {
        if (!IsBridgeTraceEnabled()) return;
        const double Now = FPlatformTime::Seconds();
        if (RtTraceStats.LastLogTime == 0.0) RtTraceStats.LastLogTime = Now;
        if (Now - RtTraceStats.LastLogTime >= 1.0)
        {
            UE_LOG(LogMinecraftWaterSun, Display,
                TEXT("WaterSunRT active=%u cacheHit=%u redraw=%u inactive=%u uploads=%u uploadVerts=%llu airDraws=%u waterDraws=%u reasons(first=%u geom=%u origin=%u center=%u grid=%u sun=%u radius=%u)"),
                RtTraceStats.Active, RtTraceStats.CacheHit, RtTraceStats.Redraw, RtTraceStats.Inactive,
                RtTraceStats.Uploads, RtTraceStats.UploadVertices, RtTraceStats.AirDraws, RtTraceStats.WaterDraws,
                RtTraceStats.ReasonFirst, RtTraceStats.ReasonGeom, RtTraceStats.ReasonOrigin, RtTraceStats.ReasonCenter,
                RtTraceStats.ReasonGrid, RtTraceStats.ReasonSun, RtTraceStats.ReasonRadius);
            RtTraceStats = {};
            RtTraceStats.LastLogTime = Now;
        }
    };
    if (Family.GetFeatureLevel() < ERHIFeatureLevel::SM5)
    {
        return {};
    }
    if (!Frame.IsActive())
    {
        Staging = {};
        bHasPublished = false;
        if (IsBridgeTraceEnabled())
        {
            ++RtTraceStats.Inactive;
            FlushRtTrace();
        }
        return {};
    }
    FBridgeWaterSunTextures Textures;
    Textures.Grid = RegisterTexture(Graph, Frame.Grid, TEXT("Minecraft.WaterP2.Grid"));
    Textures.Pattern = RegisterTexture(Graph, Frame.Pattern, TEXT("Minecraft.WaterP2.Pattern"));
    Textures.AirShadow = RegisterTexture(Graph, Frame.AirShadow, TEXT("Minecraft.WaterP2.AirShadow"));
    Textures.WaterShadow = RegisterTexture(Graph, Frame.WaterShadow, TEXT("Minecraft.WaterP2.WaterShadow"));
    if (!Textures.Grid || !Textures.AirShadow || !Textures.WaterShadow || !Frame.Casters)
    {
        Staging = {};
        bHasPublished = false;
        if (IsBridgeTraceEnabled())
        {
            ++RtTraceStats.Inactive;
            FlushRtTrace();
        }
        return {};
    }
    constexpr uint32 QuadsPerSlice = 12288;
    constexpr float SunAngleThreshold = 0.010f;
    const bool bFirstInit = !bHasPublished || !CasterBuffer;
    const bool bOrigin = CachedOrigin != Frame.Origin;
    const bool bCenter = CachedCenter != Frame.CenterM;
    const bool bRadius = CachedRadius != Frame.RadiusM;
    const bool bGeomRev = GeometryRevision != Frame.Revision;
    const bool bGridRev = GridRevision != Frame.GridRevision;
    const bool bSunDir = !Frame.SunAir.Equals(CachedSun, SunAngleThreshold);

    // Both shadow maps must use the same projection when the sun direction changes.
    if (bFirstInit || bOrigin || bCenter || bRadius || bSunDir)
    {
        Staging = {};
        RDG_EVENT_SCOPE_STAT(Graph, McWaterP2Shadows, "MinecraftWaterP2Shadows");
        const bool bUploadCasters = !CasterBuffer || UploadedRevision != Frame.Revision;
        FRDGBufferRef Buffer;
        if (bUploadCasters)
        {
            Buffer = CreateStructuredBuffer(Graph, TEXT("Minecraft.WaterP2.Casters"), *Frame.Casters);
            Graph.QueueBufferExtraction(Buffer, &CasterBuffer);
        }
        else
        {
            Buffer = Graph.RegisterExternalBuffer(CasterBuffer);
        }
        FRDGBufferSRVRef Casters = Graph.CreateSRV(Buffer);
        const FGlobalShaderMap* Shaders = GetGlobalShaderMap(Family.GetShaderPlatform());
        const FIntPoint Size = Textures.AirShadow->Desc.Extent;
        FRDGTextureRef Depth = Graph.CreateTexture(FRDGTextureDesc::Create2D(Size, PF_DepthStencil, FClearValueBinding::DepthFar,
            TexCreate_DepthStencilTargetable), TEXT("Minecraft.WaterP2.ShadowDepth"));
        const uint32 TotalQuads = uint32(Frame.Casters->Num() / 4);
        DrawShadowSlice(Graph, Shaders, Frame, Casters, Textures.Grid, Textures.AirShadow, Depth, false, 0, TotalQuads, true);
        DrawShadowSlice(Graph, Shaders, Frame, Casters, Textures.Grid, Textures.WaterShadow, Depth, true, 0, TotalQuads, true);
        FRDGViewableResource* Outputs[] = {Textures.AirShadow, Textures.WaterShadow};
        Graph.UseExternalAccessMode(Outputs, ERHIAccess::SRVMask);
        GeometryRevision = Frame.Revision;
        UploadedRevision = Frame.Revision;
        GridRevision = Frame.GridRevision;
        CachedOrigin = Frame.Origin;
        CachedSun = Frame.SunAir;
        CachedSunWater = Frame.SunWater;
        CachedCenter = Frame.CenterM;
        CachedRadius = Frame.RadiusM;
        bHasPublished = true;
        if (IsBridgeTraceEnabled())
        {
            ++RtTraceStats.Active;
            ++RtTraceStats.Redraw;
            if (bUploadCasters)
            {
                ++RtTraceStats.Uploads;
                RtTraceStats.UploadVertices += Frame.Casters->Num();
            }
            ++RtTraceStats.AirDraws;
            ++RtTraceStats.WaterDraws;
            if (bFirstInit) ++RtTraceStats.ReasonFirst;
            if (bGeomRev) ++RtTraceStats.ReasonGeom;
            if (bOrigin) ++RtTraceStats.ReasonOrigin;
            if (bCenter) ++RtTraceStats.ReasonCenter;
            if (bGridRev) ++RtTraceStats.ReasonGrid;
            if (bSunDir) ++RtTraceStats.ReasonSun;
            if (bRadius) ++RtTraceStats.ReasonRadius;
        }
    }
    else if (bGeomRev || bGridRev || Staging.bActive)
    {
        if (!Staging.bActive)
        {
            Staging.bActive = true;
            Staging.bNeedAir = bGeomRev;
            Staging.bDrawingWater = !Staging.bNeedAir;
            Staging.NextQuad = 0;
            Staging.Frame = Frame;
            Staging.Frame.SunAir = CachedSun;
            Staging.Frame.SunWater = CachedSunWater;
            if (IsBridgeTraceEnabled())
            {
                ++RtTraceStats.Redraw;
                if (bGeomRev) ++RtTraceStats.ReasonGeom;
                if (bGridRev) ++RtTraceStats.ReasonGrid;
            }
        }

        if (IsBridgeTraceEnabled())
        {
            ++RtTraceStats.Active;
        }

        RDG_EVENT_SCOPE_STAT(Graph, McWaterP2Shadows, "MinecraftWaterP2Shadows");
        const bool bUploadCasters = Staging.Frame.Revision != UploadedRevision;
        FRDGBufferRef Buffer;
        if (bUploadCasters)
        {
            Buffer = CreateStructuredBuffer(Graph, TEXT("Minecraft.WaterP2.Casters"), *Staging.Frame.Casters);
            Graph.QueueBufferExtraction(Buffer, &CasterBuffer);
            UploadedRevision = Staging.Frame.Revision;
            if (IsBridgeTraceEnabled())
            {
                ++RtTraceStats.Uploads;
                RtTraceStats.UploadVertices += Staging.Frame.Casters->Num();
            }
        }
        else
        {
            Buffer = Graph.RegisterExternalBuffer(CasterBuffer);
        }

        const FIntPoint Size = Textures.AirShadow->Desc.Extent;
        const auto GetOrCreatePooled = [&](TRefCountPtr<IPooledRenderTarget>& Pool, const FRDGTextureDesc& Desc, const TCHAR* Name, bool& bCreated) -> FRDGTextureRef
        {
            if (Pool && Pool->GetDesc().Extent == Desc.Extent && Pool->GetDesc().Format == Desc.Format)
            {
                bCreated = false;
                return Graph.RegisterExternalTexture(Pool, Name);
            }
            bCreated = true;
            return Graph.CreateTexture(Desc, Name);
        };
        const FRDGTextureDesc ColorDesc = FRDGTextureDesc::Create2D(Size, PF_R32_FLOAT, FClearValueBinding::Black,
            TexCreate_RenderTargetable | TexCreate_ShaderResource);
        const FRDGTextureDesc DepthDesc = FRDGTextureDesc::Create2D(Size, PF_DepthStencil, FClearValueBinding::DepthFar,
            TexCreate_DepthStencilTargetable | TexCreate_ShaderResource);
        TRefCountPtr<IPooledRenderTarget>& TargetPool = Staging.bDrawingWater ? StagingWaterShadow : StagingAirShadow;
        bool bCreatedTarget = false;
        bool bCreatedDepth = false;
        FRDGTextureRef StageTarget = GetOrCreatePooled(
            TargetPool,
            ColorDesc,
            Staging.bDrawingWater ? TEXT("Minecraft.WaterP2.StageWater") : TEXT("Minecraft.WaterP2.StageAir"),
            bCreatedTarget);
        FRDGTextureRef StageDepth = GetOrCreatePooled(StagingDepth, DepthDesc, TEXT("Minecraft.WaterP2.StageDepth"), bCreatedDepth);

        FRDGBufferSRVRef Casters = Graph.CreateSRV(Buffer);
        const FGlobalShaderMap* Shaders = GetGlobalShaderMap(Family.GetShaderPlatform());
        const uint32 TotalQuads = uint32(Staging.Frame.Casters->Num() / 4);
        const uint32 StartQuad = Staging.NextQuad;
        const uint32 SliceQuads = FMath::Min(QuadsPerSlice, TotalQuads > StartQuad ? TotalQuads - StartQuad : 0u);
        const bool bClear = StartQuad == 0;

        FRDGTextureRef SliceGrid = Textures.Grid;
        if (Staging.bDrawingWater)
        {
            if (bClear)
            {
                Staging.Frame.GridRevision = Frame.GridRevision;
            }
            if (TotalQuads > QuadsPerSlice)
            {
                constexpr TCHAR SnapshotName[] = TEXT("Minecraft.WaterP2.StageGrid");
                if (bClear)
                {
                    // The live grid can change while the remaining water slices are drawn.
                    const FRDGTextureDesc GridDesc = FRDGTextureDesc::Create2D(Textures.Grid->Desc.Extent,
                        Textures.Grid->Desc.Format, FClearValueBinding::None, TexCreate_ShaderResource);
                    bool bCreatedGrid = false;
                    SliceGrid = GetOrCreatePooled(StagingGrid, GridDesc, SnapshotName, bCreatedGrid);
                    AddCopyTexturePass(Graph, Textures.Grid, SliceGrid);
                    if (bCreatedGrid)
                    {
                        Graph.QueueTextureExtraction(SliceGrid, &StagingGrid);
                    }
                }
                else
                {
                    SliceGrid = Graph.RegisterExternalTexture(StagingGrid, SnapshotName);
                }
            }
        }

        DrawShadowSlice(Graph, Shaders, Staging.Frame, Casters, SliceGrid,
            StageTarget, StageDepth, Staging.bDrawingWater, StartQuad, SliceQuads, bClear);

        if (bCreatedTarget)
        {
            Graph.QueueTextureExtraction(StageTarget, &TargetPool);
        }
        if (bCreatedDepth)
        {
            Graph.QueueTextureExtraction(StageDepth, &StagingDepth);
        }

        if (IsBridgeTraceEnabled())
        {
            if (Staging.bDrawingWater) ++RtTraceStats.WaterDraws; else ++RtTraceStats.AirDraws;
        }

        Staging.NextQuad = StartQuad + SliceQuads;
        if (Staging.NextQuad >= TotalQuads)
        {
            if (!Staging.bDrawingWater)
            {
                Staging.bDrawingWater = true;
                Staging.NextQuad = 0;
            }
            else
            {
                TArray<FRDGViewableResource*, TInlineAllocator<2>> Outputs;
                if (Staging.bNeedAir && StagingAirShadow.IsValid())
                {
                    FRDGTextureRef StageAir = Graph.RegisterExternalTexture(StagingAirShadow, TEXT("Minecraft.WaterP2.StageAir"));
                    AddCopyTexturePass(Graph, StageAir, Textures.AirShadow);
                    Outputs.Add(Textures.AirShadow);
                }
                AddCopyTexturePass(Graph, StageTarget, Textures.WaterShadow);
                Outputs.Add(Textures.WaterShadow);
                Graph.UseExternalAccessMode(Outputs, ERHIAccess::SRVMask);

                GeometryRevision = Staging.Frame.Revision;
                GridRevision = Staging.Frame.GridRevision;
                Staging = {};
            }
        }
    }
    else
    {
        if (IsBridgeTraceEnabled())
        {
            ++RtTraceStats.Active;
            ++RtTraceStats.CacheHit;
        }
    }
    if (IsBridgeTraceEnabled())
    {
        FlushRtTrace();
    }
    return Textures;
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterSunCacheTest, "VoxGlint.Water.SunShadowCache",
    EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterSunCacheTest::RunTest(const FString& Parameters)
{
    // 1. Boundary & negative coordinate checks for CasterOffsetFromCenter / IsInCasterRange
    const FVector CenterZero = FVector(800.0, 800.0, 800.0); // Cell (0, 0, 0)
    // Section (0,0,0) center is (800, -800, 800) -> Delta = (0, -1600, 0) -> in range
    TestTrue(TEXT("Section (0,0,0) in range"), IsInCasterRange(CasterOffsetFromCenter(FIntVector(0, 0, 0), CenterZero)));
    // Section (0,0,6) -> X = 6*1600 + 800 = 10400 -> Delta.X = 9600 < 9800 -> in range
    TestTrue(TEXT("Section (0,0,6) in range"), IsInCasterRange(CasterOffsetFromCenter(FIntVector(0, 0, 6), CenterZero)));
    // Section (0,0,7) -> X = 7*1600 + 800 = 12000 -> Delta.X = 11200 >= 9800 -> out of range
    TestFalse(TEXT("Section (0,0,7) out of range"), IsInCasterRange(CasterOffsetFromCenter(FIntVector(0, 0, 7), CenterZero)));
    // Negative section (-6,0,0) -> Y = -(-6)*1600 - 800 = 8800 -> Delta.Y = 8000 < 9800 -> in range
    TestTrue(TEXT("Negative section (-6,0,0) in range"), IsInCasterRange(CasterOffsetFromCenter(FIntVector(-6, 0, 0), CenterZero)));
    // Negative section (-8,0,0) -> Y = 12800 - 800 = 12000 -> Delta.Y = 11200 >= 9800 -> out of range
    TestFalse(TEXT("Negative section (-8,0,0) out of range"), IsInCasterRange(CasterOffsetFromCenter(FIntVector(-8, 0, 0), CenterZero)));

    // 2. End-to-end FBridgeWaterSun cache invalidation & retention test
    FBridgeWaterSun Sun;
    UDirectionalLightComponent* Light = NewObject<UDirectionalLightComponent>(GetTransientPackage());
    FTextureResource DummyGrid;
    FBridgeWaterSunInputs Input;
    Input.Eye = FVector(100.0, 100.0, 100.0); // Cell (0,0,0)
    Input.GridOrigin = FVector::ZeroVector;
    Input.Direction = FVector3f(0.0f, 0.0f, 1.0f);
    Input.Radiance = FVector3f(1.0f, 1.0f, 1.0f);
    Input.Grid = &DummyGrid;
    Input.Light = Light;
    Input.Tier = 4;
    Input.bNearWater = true;

    const FVector3f RegionOffset = FVector3f::ZeroVector;
    const FVector3f QuadPos[4] = {{0, 0, 0}, {100, 0, 0}, {100, 100, 0}, {0, 100, 0}};

    // Commit in-range section (0,0,0)
    Sun.CommitSection(FIntVector(0, 0, 0), RegionOffset, QuadPos);
    const FBridgeWaterSunFrame F1 = Sun.Update(Input, true, false);
    TestTrue(TEXT("Frame1 casters valid"), F1.Casters.IsValid());
    TestEqual(TEXT("Frame1 caster verts"), F1.Casters.IsValid() ? F1.Casters->Num() : 0, 4);

    // Identical commit must not bump revision
    Sun.CommitSection(FIntVector(0, 0, 0), RegionOffset, QuadPos);
    const FBridgeWaterSunFrame F2 = Sun.Update(Input, true, false);
    TestEqual(TEXT("Identical commit keeps revision"), F2.Revision, F1.Revision);

    // Out-of-range commit (positive and negative) must NOT bump revision
    Sun.CommitSection(FIntVector(0, 0, 10), RegionOffset, QuadPos);
    Sun.CommitSection(FIntVector(-10, 0, -10), RegionOffset, QuadPos);
    const FBridgeWaterSunFrame F3 = Sun.Update(Input, true, false);
    TestEqual(TEXT("Out-of-range commit keeps revision"), F3.Revision, F1.Revision);

    // Out-of-range removal must NOT bump revision
    Sun.RemoveSection(FIntVector(-10, 0, -10));
    const FBridgeWaterSunFrame F4 = Sun.Update(Input, true, false);
    TestEqual(TEXT("Out-of-range remove keeps revision"), F4.Revision, F1.Revision);

    // Moving camera into range of (0,0,10) must pick up retained section
    Input.Eye = FVector(10 * 1600.0 + 100.0, 100.0, 100.0);
    const FBridgeWaterSunFrame F5 = Sun.Update(Input, true, false);
    TestTrue(TEXT("Moved camera casters valid"), F5.Casters.IsValid());
    TestNotEqual(TEXT("Moved camera updates revision"), F5.Revision, F4.Revision);
    TestEqual(TEXT("Moved camera picked up distant section"), F5.Casters.IsValid() ? F5.Casters->Num() : 0, 4);

    // Removing the last in-range caster must clear casters
    Sun.RemoveSection(FIntVector(0, 0, 10));
    const FBridgeWaterSunFrame F6 = Sun.Update(Input, true, false);
    TestFalse(TEXT("Removing last caster clears casters"), F6.Casters.IsValid());

    Sun.Reset();
    return true;
}
#endif
