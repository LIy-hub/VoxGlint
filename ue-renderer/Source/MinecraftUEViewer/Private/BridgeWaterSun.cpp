#include "BridgeWaterSun.h"

#include "BridgeWire.h"
#include "Async/ParallelFor.h"
#include "CommonRenderResources.h"
#include "Components/DirectionalLightComponent.h"
#include "Engine/TextureRenderTarget2D.h"
#include "GlobalShader.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "PipelineStateCache.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "RenderGraphUtils.h"
#include "SceneView.h"
#include "ShaderParameterStruct.h"
#include <type_traits>
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "RHIGPUReadback.h"
#endif

CSV_DECLARE_CATEGORY_EXTERN(NearBridge);

namespace
{
    constexpr int32 ShadowSize = 512;
    constexpr int32 MaxCasterQuads = 196608;
    constexpr double CasterSnapCm = 1600.0;
    constexpr double CasterLimitCm = 100.0 * (84.0 + 14.0);
    constexpr float WaterIOR = 1.333f;

    DECLARE_GPU_STAT_NAMED(McWaterP2Shadows, TEXT("MinecraftWaterP2Shadows"));

    struct FCasterSpan
    {
        const FVector3f* Source;
        FVector3f Offset;
        int32 Start;
        int32 Num;
    };

    void TranslateCasters(const FCasterSpan& Span, FVector3f* Buffer)
    {
        // Four packed xyz vertices occupy exactly three SIMD registers. Unaligned
        // copies also handle a span starting at an arbitrary vertex.
        static_assert(sizeof(FVector3f) * 4 == sizeof(VectorRegister4Float) * 3);
        FVector3f* Dest = Buffer + Span.Start;
        const FVector3f& D = Span.Offset;
        const VectorRegister4Float X = MakeVectorRegisterFloat(D.X, D.Y, D.Z, D.X);
        const VectorRegister4Float Y = MakeVectorRegisterFloat(D.Y, D.Z, D.X, D.Y);
        const VectorRegister4Float Z = MakeVectorRegisterFloat(D.Z, D.X, D.Y, D.Z);
        int32 I = 0;
        for (; I + 4 <= Span.Num; I += 4)
        {
            VectorRegister4Float V[3];
            FMemory::Memcpy(V, Span.Source + I, sizeof(V));
            V[0] = VectorAdd(V[0], X);
            V[1] = VectorAdd(V[1], Y);
            V[2] = VectorAdd(V[2], Z);
            FMemory::Memcpy(Dest + I, V, sizeof(V));
        }
        for (; I < Span.Num; ++I) Dest[I] = Span.Source[I] + D;
    }

    void FillCasterSnapshot(TConstArrayView<FCasterSpan> Spans, FWaterCasterPositions& Snapshot)
    {
        // Section data is game-thread owned and immutable until this synchronous
        // join. Each task writes a disjoint slice of the unpublished snapshot.
        FVector3f* Buffer = Snapshot.GetData();
        const auto Fill = [Spans, Buffer](int32 Index) { TranslateCasters(Spans[Index], Buffer); };
        if (Snapshot.Num() >= 65536 && Spans.Num() >= 8)
        {
            ParallelFor(TEXT("MinecraftWaterCasterTransform"), Spans.Num(), 4, Fill, EParallelForFlags::Unbalanced);
        }
        else
        {
            for (int32 I = 0; I < Spans.Num(); ++I) Fill(I);
        }
    }

    // Coarse rejection only. The pixel shader still tests the exact water column.
    // Coordinates are relative to GridOrigin, with MC X = -UE Y and MC Z = UE X.
    struct FWaterCasterMask
    {
        static constexpr int32 Side = 256;
        static constexpr int32 Tile = 8;
        static constexpr int32 Stride = Side / Tile;
        struct FRange { float Low = MAX_flt; float High = -MAX_flt; };
        FRange Ranges[Stride * Stride];

        explicit FWaterCasterMask(TConstArrayView<FColor> Pixels)
        {
            check(Pixels.Num() == Side * Side);
            for (int32 I = 0; I < Pixels.Num(); ++I)
            {
                const FColor& C = Pixels[I];
                // Bits 26 and 27 are Known and Present, bit 31 is unbounded depth.
                if ((C.A & 12) != 12) continue;
                const int32 Ceiling = (C.R | ((C.G & 7) << 8)) + int32((C.G >> 3) || (C.B & 1));
                const int32 Depth = (C.B >> 1) & 31;
                FRange& R = Ranges[(I / Side / Tile) * Stride + (I % Side) / Tile];
                // Round out and include the vertex and layer biases of McWaterSunLayer.
                R.Low = FMath::Min(R.Low, (C.A & 128) ? -MAX_flt : float(Ceiling - Depth) - 0.125f);
                R.High = FMath::Max(R.High, float(Ceiling) + 0.125f);
            }
        }

        bool Intersects(const FVector3f* Quad) const
        {
            FVector3f Min = Quad[0], Max = Quad[0];
            for (int32 I = 1; I < 4; ++I)
            {
                Min = Min.ComponentMin(Quad[I]);
                Max = Max.ComponentMax(Quad[I]);
            }
            // Include both tiles on a boundary, even for a zero-width vertical face.
            constexpr float Margin = 0.01f;
            const int32 X0 = FMath::Max(0, FMath::FloorToInt((-Max.Y - Margin) / Tile));
            const int32 X1 = FMath::Min(Stride - 1, FMath::FloorToInt((-Min.Y + Margin) / Tile));
            const int32 Z0 = FMath::Max(0, FMath::FloorToInt((Min.X - Margin) / Tile));
            const int32 Z1 = FMath::Min(Stride - 1, FMath::FloorToInt((Max.X + Margin) / Tile));
            for (int32 Z = Z0; Z <= Z1; ++Z)
            {
                for (int32 X = X0; X <= X1; ++X)
                {
                    const FRange& R = Ranges[Z * Stride + X];
                    if (Max.Z >= R.Low && Min.Z <= R.High) return true;
                }
            }
            return false;
        }
    };

    // Matches FMcWaterCasterXYZ in McWaterSunShadow.usf on every shader platform.
    static_assert(sizeof(FVector3f) == 3 * sizeof(float));

    class FWaterSunShadowVS final : public FGlobalShader
    {
    public:
        DECLARE_GLOBAL_SHADER(FWaterSunShadowVS);
        SHADER_USE_PARAMETER_STRUCT(FWaterSunShadowVS, FGlobalShader);

        class FUseSelection : SHADER_PERMUTATION_BOOL("USE_CASTER_SELECTION");
        using FPermutationDomain = TShaderPermutationDomain<FUseSelection>;

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FMcWaterCasterXYZ>, CasterPositions)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, CasterSelection)
            SHADER_PARAMETER(FVector3f, ShadowAxis)
            SHADER_PARAMETER(FVector3f, ShadowCenterM)
            SHADER_PARAMETER(float, ShadowRadiusM)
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

        class FWaterOnly : SHADER_PERMUTATION_BOOL("WATER_SHADOW");
        using FPermutationDomain = TShaderPermutationDomain<FWaterOnly>;

        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D, WaterGrid)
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

    bool InCasterWindow(const FVector& Delta)
    {
        return Delta.GetAbsMax() < CasterLimitCm;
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

    void DrawShadow(FRDGBuilder& Graph, const FGlobalShaderMap* ShaderMap, const FBridgeWaterSunFrame& Frame,
        FRDGBufferSRVRef Casters, FRDGBufferSRVRef Selection, int32 QuadCount, FRDGTextureRef Grid,
        FRDGTextureRef Target, bool bWater)
    {
        if (QuadCount == 0)
        {
            AddClearRenderTargetPass(Graph, Target, FLinearColor::Black);
            return;
        }
        const FIntPoint Size = Target->Desc.Extent;
        FRDGTextureRef Depth = Graph.CreateTexture(FRDGTextureDesc::Create2D(Size, PF_DepthStencil, FClearValueBinding::DepthFar,
            TexCreate_DepthStencilTargetable), TEXT("Minecraft.WaterP2.ShadowDepth"));
        auto* Parameters = Graph.AllocParameters<FWaterSunShadowPass>();
        Parameters->VS.CasterPositions = Casters;
        Parameters->VS.CasterSelection = Selection;
        Parameters->VS.ShadowAxis = bWater ? Frame.SunWater : Frame.SunAir;
        Parameters->VS.ShadowCenterM = Frame.CenterM;
        Parameters->VS.ShadowRadiusM = Frame.RadiusM;
        Parameters->PS.WaterGrid = bWater ? Grid : nullptr;
        Parameters->RenderTargets[0] = FRenderTargetBinding(Target, ERenderTargetLoadAction::EClear);
        Parameters->RenderTargets.DepthStencil = FDepthStencilBinding(Depth, ERenderTargetLoadAction::EClear,
            ERenderTargetLoadAction::ENoAction, FExclusiveDepthStencil::DepthWrite_StencilNop);
        FWaterSunShadowVS::FPermutationDomain Permutation;
        Permutation.Set<FWaterSunShadowVS::FUseSelection>(Selection != nullptr);
        const TShaderMapRef<FWaterSunShadowVS> VS(ShaderMap, Permutation);
        FWaterSunShadowPS::FPermutationDomain PixelPermutation;
        PixelPermutation.Set<FWaterSunShadowPS::FWaterOnly>(bWater);
        const TShaderMapRef<FWaterSunShadowPS> PS(ShaderMap, PixelPermutation);
        const uint32 Count = QuadCount * 2;
        Graph.AddPass(bWater ? RDG_EVENT_NAME("WaterP2.RefractedShadow") : RDG_EVENT_NAME("WaterP2.AirShadow"),
            Parameters, ERDGPassFlags::Raster | ERDGPassFlags::NeverCull,
            [Parameters, VS, PS, Size, Count](FRHICommandList& RHICmd)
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
                RHICmd.DrawPrimitive(0, Count, 1);
            });
    }

    void UpdateRefractedSelection(const FWaterCasterPositions& Casters, TConstArrayView<FColor> Pixels,
        TSharedPtr<const FWaterCasterSelection, ESPMode::ThreadSafe>& Selection)
    {
        if (Pixels.Num() != FWaterCasterMask::Side * FWaterCasterMask::Side)
        {
            Selection.Reset();
            return;
        }
        const FWaterCasterMask Mask(Pixels);
        const int32 QuadCount = Casters.Num() / 4;
        FWaterCasterSelection Changed;
        int32 Matched = 0;
        bool bSameSelection = Selection.IsValid();
        for (int32 Quad = 0; Quad < QuadCount; ++Quad)
        {
            if (!Mask.Intersects(Casters.GetData() + Quad * 4)) continue;
            if (bSameSelection && Selection->IsValidIndex(Matched) && (*Selection)[Matched] == uint32(Quad))
            {
                ++Matched;
                continue;
            }
            if (bSameSelection)
            {
                if (Matched > 0) Changed.Append(Selection->GetData(), Matched);
                bSameSelection = false;
            }
            Changed.Add(uint32(Quad));
        }
        if (bSameSelection && Matched == Selection->Num()) return;
        if (bSameSelection && Matched > 0) Changed.Append(Selection->GetData(), Matched);
        if (Changed.Num() == QuadCount) Selection.Reset();
        else Selection = MakeShared<FWaterCasterSelection, ESPMode::ThreadSafe>(MoveTemp(Changed));
    }
}

FBridgeWaterSun::FBridgeWaterSun() = default;
FBridgeWaterSun::~FBridgeWaterSun() = default;

void FBridgeWaterSun::InvalidateCasters(const FIntVector& Section)
{
    ++Revision;
    const FVector Center = FVector(CachedCenterCell) * CasterSnapCm + FVector(CasterSnapCm * 0.5);
    bLocalCastersDirty |= InCasterWindow(SectionOrigin(Section) + FVector(800, -800, 800) - Center);
}

void FBridgeWaterSun::CommitSection(const FIntVector& Section, const FVector3f& RegionOffset,
    TConstArrayView<FVector3f> Positions)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CommitWaterCasters);
    if (Positions.IsEmpty())
    {
        RemoveSection(Section);
        return;
    }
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
        if (bEqual) return;
    }
    Casters.SetNumUninitialized(Positions.Num());
    for (int32 I = 0; I < Positions.Num(); ++I)
    {
        Casters[I] = (Positions[I] - RegionOffset) * 0.01f;
    }
    InvalidateCasters(Section);
}

void FBridgeWaterSun::RemoveSection(const FIntVector& Section)
{
    if (SectionCasters.Remove(Section))
    {
        InvalidateCasters(Section);
    }
}

void FBridgeWaterSun::Reset()
{
    if (BoundLight.IsValid())
    {
        SetLightFunction(*BoundLight.Get(), false);
    }
    CombinedCasters.Reset();
    RefractedSelection.Reset();
    RefractedGridRevision = MAX_uint64;
    CasterSnapshots.Reset();
    SectionCasters.Reset();
    bLocalCastersDirty = true;
    ++Revision;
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
    if (!Input.Light || !Input.Grid || !Input.bNearWater || Input.Direction.Z < 0.035f || (!bVolume && !bCaustics))
    {
        if (BoundLight.IsValid()) SetLightFunction(*BoundLight.Get(), false);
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

    const FIntVector Cell(FMath::FloorToInt(Input.Eye.X / CasterSnapCm), FMath::FloorToInt(Input.Eye.Y / CasterSnapCm),
        FMath::FloorToInt(Input.Eye.Z / CasterSnapCm));
    const FVector Center = FVector(Cell) * CasterSnapCm + FVector(CasterSnapCm * 0.5);
    const bool bWide = Input.Tier >= 2;
    Frame.RadiusM = bWide ? 80.0f : 56.0f;
    const bool bCastersChanged = Input.bOptimizeNearBridge ? bLocalCastersDirty : CombinedRevision != Revision;
    if (!CombinedCasters || CachedCenterCell != Cell || CachedGridOrigin != Input.GridOrigin || bCastersChanged ||
        Input.bOptimizeNearBridge != bOptimizedLastGather)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftWaterP2CasterGather);
        struct FCandidate { const FIntVector* Section; const FWaterCasterPositions* Data; double Distance; };
        TArray<FCandidate> Candidates;
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_SelectWaterCasters);
            for (const auto& Pair : SectionCasters)
            {
                const FVector Delta = SectionOrigin(Pair.Key) + FVector(800, -800, 800) - Center;
                if (InCasterWindow(Delta))
                {
                    Candidates.Add({&Pair.Key, &Pair.Value, Delta.SquaredLength()});
                }
            }
            Candidates.Sort([](const FCandidate& A, const FCandidate& B) { return A.Distance < B.Distance; });
        }
        TSharedPtr<FWaterCasterPositions, ESPMode::ThreadSafe> Combined;
        if (Input.bOptimizeNearBridge)
        {
            for (const auto& Snapshot : CasterSnapshots)
            {
                if (Snapshot.GetSharedReferenceCount() != 1) continue;
                Combined = Snapshot;
                break;
            }
        }
        if (!Combined)
        {
            Combined = MakeShared<FWaterCasterPositions, ESPMode::ThreadSafe>();
            if (Input.bOptimizeNearBridge && CasterSnapshots.Num() < 3) CasterSnapshots.Add(Combined);
        }
        const int32 LimitVertices = MaxCasterQuads * 4;
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CombineWaterCasters);
            if (Input.bOptimizeNearBridge)
            {
                int32 Count = 0;
                for (const FCandidate& Candidate : Candidates)
                {
                    Count = FMath::Min(Count + Candidate.Data->Num(), LimitVertices);
                    if (Count == LimitVertices) break;
                }
                Combined->SetNumUninitialized(Count, EAllowShrinking::No);
                TArray<FCasterSpan, TInlineAllocator<128>> Spans;
                int32 Start = 0;
                for (const FCandidate& Candidate : Candidates)
                {
                    const int32 Take = FMath::Min(Candidate.Data->Num(), Count - Start);
                    const FVector3f Offset((SectionOrigin(*Candidate.Section) - Input.GridOrigin) * 0.01);
                    const FVector3f* Source = Candidate.Data->GetData();
                    Spans.Add({Source, Offset, Start, Take});
                    Start += Take;
                    if (Start == Count) break;
                }
                FillCasterSnapshot(Spans, *Combined);
            }
            else
            {
                for (const FCandidate& Candidate : Candidates)
                {
                    const FVector3f Offset((SectionOrigin(*Candidate.Section) - Input.GridOrigin) * 0.01);
                    const int32 Count = FMath::Min(Candidate.Data->Num(), LimitVertices - Combined->Num());
                    for (int32 I = 0; I < Count; ++I) Combined->Add((*Candidate.Data)[I] + Offset);
                    if (Combined->Num() == LimitVertices) break;
                }
            }
        }
        CombinedCasters = MoveTemp(Combined);
        RefractedSelection.Reset();
        RefractedGridRevision = MAX_uint64;
        CombinedRevision = Revision;
        ++CasterGeneration;
        CachedCenterCell = Cell;
        CachedGridOrigin = Input.GridOrigin;
        bOptimizedLastGather = Input.bOptimizeNearBridge;
        bLocalCastersDirty = false;
    }
    if (CombinedCasters->IsEmpty())
    {
        if (BoundLight.IsValid()) SetLightFunction(*BoundLight.Get(), false);
        return Frame;
    }
    Frame.Casters = CombinedCasters;
    if (RefractedGridRevision != Input.GridRevision)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftWaterP2FilterRefracted);
        RefractedGridRevision = Input.GridRevision;
        UpdateRefractedSelection(*CombinedCasters, Input.GridPixels, RefractedSelection);
    }
    Frame.RefractedSelection = RefractedSelection;
    Frame.Revision = CasterGeneration;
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
    return Frame;
}

FBridgeWaterSunTextures FBridgeWaterSunRenderState::Prepare(FRDGBuilder& Graph, const FSceneViewFamily& Family,
    const FBridgeWaterSunFrame& Frame)
{
    if (!Frame.IsActive() || Family.GetFeatureLevel() < ERHIFeatureLevel::SM5)
    {
        return {};
    }
    FBridgeWaterSunTextures Textures;
    Textures.Grid = RegisterTexture(Graph, Frame.Grid, TEXT("Minecraft.WaterP2.Grid"));
    Textures.Pattern = RegisterTexture(Graph, Frame.Pattern, TEXT("Minecraft.WaterP2.Pattern"));
    Textures.AirShadow = RegisterTexture(Graph, Frame.AirShadow, TEXT("Minecraft.WaterP2.AirShadow"));
    Textures.WaterShadow = RegisterTexture(Graph, Frame.WaterShadow, TEXT("Minecraft.WaterP2.WaterShadow"));
    if (!Textures.Grid || !Textures.AirShadow || !Textures.WaterShadow || !Frame.Casters)
    {
        return {};
    }
    const bool bNewGeometry = !CasterBuffer || GeometryRevision != Frame.Revision;
    const bool bRedrawAir = bNewGeometry || !Frame.SunAir.Equals(CachedSun, 0.0035f) || CachedRadius != Frame.RadiusM;
    const bool bNewSelection = CachedSelection != Frame.RefractedSelection;
    const bool bNewWater = GridRevision != Frame.GridRevision || bNewSelection;
    if (bRedrawAir || bNewWater)
    {
        RDG_EVENT_SCOPE_STAT(Graph, McWaterP2Shadows, "MinecraftWaterP2Shadows");
        const auto GetBuffer = [&Graph](const auto& Snapshot, TRefCountPtr<FRDGPooledBuffer>& Cached,
            bool bUpload, const TCHAR* Name) -> FRDGBufferSRVRef
        {
            if (!bUpload && Cached) return Graph.CreateSRV(Graph.RegisterExternalBuffer(Cached));
            // Hold the immutable snapshot until the RDG upload completes.
            auto* Data = Graph.AllocObject<std::decay_t<decltype(Snapshot)>>(Snapshot);
            FRDGBufferRef Buffer = CreateStructuredBuffer(Graph, Name, **Data, ERDGInitialDataFlags::NoCopy);
            Graph.QueueBufferExtraction(Buffer, &Cached);
            return Graph.CreateSRV(Buffer);
        };
        const FGlobalShaderMap* Shaders = GetGlobalShaderMap(Family.GetShaderPlatform());
        const int32 AirQuads = Frame.Casters->Num() / 4;
        const int32 WaterQuads = Frame.RefractedSelection ? Frame.RefractedSelection->Num() : AirQuads;
        CSV_CUSTOM_STAT(NearBridge, WaterP2AirQuads, bRedrawAir ? AirQuads : 0, ECsvCustomStatOp::Accumulate);
        CSV_CUSTOM_STAT(NearBridge, WaterP2RefractedQuads, WaterQuads, ECsvCustomStatOp::Accumulate);
        FRDGBufferSRVRef Casters = nullptr;
        if ((bRedrawAir && AirQuads > 0) || WaterQuads > 0)
        {
            Casters = GetBuffer(Frame.Casters, CasterBuffer, bNewGeometry, TEXT("Minecraft.WaterP2.Casters"));
        }
        if (bRedrawAir)
        {
            DrawShadow(Graph, Shaders, Frame, Casters, nullptr, AirQuads, Textures.Grid, Textures.AirShadow, false);
            Graph.UseExternalAccessMode(Textures.AirShadow, ERHIAccess::SRVMask);
            // A grid-only refresh must not reset the accumulated sun-direction delta.
            CachedSun = Frame.SunAir;
        }
        FRDGBufferSRVRef Selection = nullptr;
        if (Frame.RefractedSelection && WaterQuads > 0)
        {
            Selection = GetBuffer(Frame.RefractedSelection, SelectionBuffer, bNewSelection,
                TEXT("Minecraft.WaterP2.RefractedSelection"));
        }
        else SelectionBuffer.SafeRelease();
        DrawShadow(Graph, Shaders, Frame, Casters, Selection, WaterQuads, Textures.Grid, Textures.WaterShadow, true);
        Graph.UseExternalAccessMode(Textures.WaterShadow, ERHIAccess::SRVMask);
        CachedSelection = Frame.RefractedSelection;
        GeometryRevision = Frame.Revision;
        GridRevision = Frame.GridRevision;
        CachedRadius = Frame.RadiusM;
    }
    return Textures;
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterCasterRasterTest, "MinecraftUEViewer.Water.P2CasterRaster",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterCasterRasterTest::RunTest(const FString&)
{
    if (GUsingNullRHI || GMaxRHIFeatureLevel < ERHIFeatureLevel::SM5)
    {
        AddInfo(TEXT("Water shadow readback requires SM5 or above."));
        return true;
    }
    // Separate strips with dry gaps expose both vertex stride and selection errors.
    constexpr int32 Size = 32;
    TArray<float> Results;
    ENQUEUE_RENDER_COMMAND(WaterCasterRasterTest)([&](FRHICommandListImmediate& Commands)
    {
        FRDGBuilder Graph(Commands);
        FBridgeWaterSunFrame Frame;
        Frame.CenterM = FVector3f(8,-8,4);
        Frame.RadiusM = 8;
        FWaterCasterPositions Vertices;
        for (int32 I = 0; I < 4; ++I)
        {
            const float X = 1 + 4 * I;
            const float Z = 2 + 3 * I;
            Vertices.Append({{X,-15,Z}, {X+2,-15,Z}, {X+2,-1,Z}, {X,-1,Z}});
        }
        auto* Casters = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("WaterTest.Casters"), Vertices));
        auto* Selection = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("WaterTest.Selection"),
            FWaterCasterSelection{0,2,3}));
        const auto Flags = TexCreate_RenderTargetable | TexCreate_ShaderResource;
        auto* Grid = Graph.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(256,256), PF_B8G8R8A8,
            FClearValueBinding::Black, Flags), TEXT("WaterTest.Grid"));
        // A known water column from 1 to 10 metres. The fourth caster is above water.
        AddClearRenderTargetPass(Graph, Grid, FLinearColor(10/255.f, 0, 18/255.f, 12/255.f));
        const auto Desc = FRDGTextureDesc::Create2D(FIntPoint(Size,Size), PF_R32_FLOAT,
            FClearValueBinding::Black, Flags);
        auto* Air = Graph.CreateTexture(Desc, TEXT("WaterTest.Air"));
        auto* Water = Graph.CreateTexture(Desc, TEXT("WaterTest.Water"));
        const auto* Map = GetGlobalShaderMap(GMaxRHIFeatureLevel);
        DrawShadow(Graph, Map, Frame, Casters, nullptr, 4, Grid, Air, false);
        DrawShadow(Graph, Map, Frame, Casters, Selection, 3, Grid, Water, true);
        FRHIGPUTextureReadback ReadAir(TEXT("WaterTest.Air")), ReadWater(TEXT("WaterTest.Water"));
        AddEnqueueCopyPass(Graph, &ReadAir, Air);
        AddEnqueueCopyPass(Graph, &ReadWater, Water);
        Graph.Execute();
        Commands.SubmitAndBlockUntilGPUIdle();
        for (auto* Reader : {&ReadAir, &ReadWater})
        {
            if (!Reader->IsReady()) return;
            int32 Pitch = 0;
            const float* Pixels = static_cast<const float*>(Reader->Lock(Pitch));
            for (int32 Y = 0; Y < Size; ++Y) Results.Append(Pixels + Pitch * Y, Size);
            Reader->Unlock();
        }
    });
    FlushRenderingCommands();
    if (!TestEqual(TEXT("Both water shadow targets read back"), Results.Num(), 2 * Size * Size)) return false;
    int32 Errors[2] = {};
    for (int32 I = 0; I < Results.Num(); ++I)
    {
        const int32 Pass = I / (Size * Size), X = I % Size, Y = (I / Size) % Size;
        const int32 Quad = X / 8;
        const bool Covered = Y >= 2 && Y < 30 && X % 8 >= 2 && X % 8 < 6;
        const bool Visible = Pass == 0 || Quad == 0 || Quad == 2;
        const float Expected = Covered && Visible ? 0.5f + (3 * Quad - 2) / 260.f : 0.f;
        if (!FMath::IsNearlyEqual(Results[I], Expected, .0001f)) ++Errors[Pass];
    }
    TestEqual(TEXT("Incorrect air shadow pixels"), Errors[0], 0);
    TestEqual(TEXT("Incorrect refracted shadow pixels"), Errors[1], 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterCasterSnapshotTest,
    "MinecraftUEViewer.NearBridge.WaterCasterSnapshot",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterCasterSnapshotTest::RunTest(const FString& Parameters)
{
    for (int32 Count : {0, 1, 7, 1536, 65537, MaxCasterQuads * 4})
    {
        FWaterCasterPositions Input, Expected, Actual;
        Input.Reserve(Count);
        for (int32 I = 0; I < Count; ++I)
            Input.Emplace(float(I % 71) / 11.0f, float(I % 97) / -5.0f, float(I % 255) / 8.0f);
        TArray<FCasterSpan> Spans;
        Actual.SetNumUninitialized(Count);
        Expected.SetNumUninitialized(Count);
        for (int32 Start = 0; Start < Count;)
        {
            const int32 Size = FMath::Min(Count - Start, 1529 + Spans.Num() % 7);
            const FVector3f Offset(-82.5f, float(Spans.Num() % 64) - 31.0f, 59.0f);
            Spans.Add({Input.GetData() + Start, Offset, Start, Size});
            for (int32 I = Start; I < Start + Size; ++I) Expected[I] = Input[I] + Offset;
            Start += Size;
        }
        FillCasterSnapshot(Spans, Actual);
        TestTrue(TEXT("All offsets, tails and span boundaries match scalar gathering"),
            !Count || FMemory::Memcmp(Actual.GetData(), Expected.GetData(), Count * sizeof(FVector3f)) == 0);
    }
    return !HasAnyErrors();
}
#endif

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterCasterMaskTest, "MinecraftUEViewer.Water.P2CasterMask",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterCasterMaskTest::RunTest(const FString& Parameters)
{
    TArray<FColor> Grid;
    Grid.Init(FColor(0, 0, 0, 0), 256 * 256);
    // MC X=8, Z=23. Top 300.5, depth 4 gives bottom 297.
    Grid[23 * 256 + 8] = FColor(44, 1, 9, 12);
    Grid[0] = FColor(70, 0, 2, 140);
    const FWaterCasterMask Mask(Grid);
    auto Hits = [&Mask](float X, float Z, float Height, float Span = 0.5f)
    {
        const FVector3f V[] = {{Z, -X, Height}, {Z, -X-Span, Height},
            {Z+Span, -X-Span, Height}, {Z+Span, -X, Height}};
        return Mask.Intersects(V);
    };
    TestTrue(TEXT("Fractional top"), Hits(8, 23, 300.3f));
    TestTrue(TEXT("Bottom bias"), Hits(8, 23, 296.93f));
    TestTrue(TEXT("Adjacent tile seam"), Hits(7.5f, 23, 299));
    TestTrue(TEXT("Spanning quad"), Hits(2, 18, 299, 16));
    TestTrue(TEXT("Deep water"), Hits(0, 0, -100));
    TestFalse(TEXT("Below bed"), Hits(8, 23, 296));
    TestFalse(TEXT("Above surface"), Hits(8, 23, 302));
    TestFalse(TEXT("Dry tile"), Hits(56, 23, 299));
    TestFalse(TEXT("Outside grid"), Hits(280, 23, 299));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterCasterSelectionTest, "MinecraftUEViewer.Water.P2CasterSelection",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterCasterSelectionTest::RunTest(const FString& Parameters)
{
    TArray<FColor> Grid;
    Grid.Init(FColor(0, 0, 0, 0), 256 * 256);
    FWaterCasterPositions Casters;
    for (const float X : {1.0f, 9.0f, 17.0f})
    {
        Casters.Append({{1, -X, 7}, {1, -X - 0.5f, 7}, {1.5f, -X - 0.5f, 7}, {1.5f, -X, 7}});
    }
    const FColor Wet(9, 0, 8, 12);
    Grid[1] = Grid[17] = Wet;
    TSharedPtr<const FWaterCasterSelection, ESPMode::ThreadSafe> Selection;
    UpdateRefractedSelection(Casters, Grid, Selection);
    if (!TestTrue(TEXT("Selected indices address the original quads in order"),
        Selection && *Selection == FWaterCasterSelection{0, 2})) return false;
    const auto Original = Selection;
    Grid[31] = Wet;
    UpdateRefractedSelection(Casters, Grid, Selection);
    TestTrue(TEXT("Unchanged selection reuses the upload snapshot"), Selection == Original);
    Grid[17] = FColor(0, 0, 0, 0);
    UpdateRefractedSelection(Casters, Grid, Selection);
    TestTrue(TEXT("Shorter matching prefix removes old casters"), Selection && *Selection == FWaterCasterSelection{0});
    TestTrue(TEXT("In-flight snapshots retain their contents"), *Original == FWaterCasterSelection{0, 2});
    Grid[1] = FColor(0, 0, 0, 0);
    Grid[9] = Wet;
    UpdateRefractedSelection(Casters, Grid, Selection);
    TestTrue(TEXT("Same count at a new location selects the new geometry"), Selection && *Selection == FWaterCasterSelection{1});
    Grid[9] = FColor(0, 0, 0, 0);
    UpdateRefractedSelection(Casters, Grid, Selection);
    TestTrue(TEXT("Dry grid uses an empty selection rather than unfiltered geometry"), Selection && Selection->IsEmpty());
    Grid[1] = Grid[9] = Grid[17] = Wet;
    UpdateRefractedSelection(Casters, Grid, Selection);
    TestFalse(TEXT("All wet quads can draw directly without an index buffer"), Selection.IsValid());
    Grid[9] = FColor(0, 0, 0, 0);
    UpdateRefractedSelection(Casters, Grid, Selection);
    UpdateRefractedSelection(Casters, {}, Selection);
    TestFalse(TEXT("Unavailable grid falls back to the full caster stream"), Selection.IsValid());
    return !HasAnyErrors();
}
#endif
