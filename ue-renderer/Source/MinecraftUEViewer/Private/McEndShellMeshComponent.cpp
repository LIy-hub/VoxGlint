#include "McEndShellMeshComponent.h"

#include "LocalVertexFactory.h"
#include "Materials/MaterialInterface.h"
#include "PrimitiveSceneProxy.h"
#include "RawIndexBuffer.h"
#include "SceneManagement.h"
#include "SceneView.h"
#include "StaticMeshResources.h"

using namespace BridgeEndSkyContract;

class FEndShellMeshBuffers final
{
public:
    FStaticMeshVertexBuffers Vertices;
    FRawStaticIndexBuffer Indices;
    FLocalVertexFactory Factory;
    const int32 VertexCount;
    const int32 TriangleCount;

    FEndShellMeshBuffers(TConstArrayView<FDynamicMeshVertex> Source, const TArray<uint32>& Triangles,
        ERHIFeatureLevel::Type FeatureLevel)
        : Factory(FeatureLevel, "MinecraftEndShell"), VertexCount(Source.Num()), TriangleCount(Triangles.Num() / 3)
    {
        Vertices.PositionVertexBuffer.Init(VertexCount, false);
        Vertices.StaticMeshVertexBuffer.Init(VertexCount, 4, false);
        Vertices.ColorVertexBuffer.Init(VertexCount, false);
        for (int32 Index = 0; Index < VertexCount; ++Index)
        {
            const FDynamicMeshVertex& Vertex = Source[Index];
            Vertices.PositionVertexBuffer.VertexPosition(Index) = Vertex.Position;
            Vertices.StaticMeshVertexBuffer.SetVertexTangents(Index,
                Vertex.TangentX.ToFVector3f(), Vertex.GetTangentY(), Vertex.TangentZ.ToFVector3f());
            for (int32 UV = 0; UV < 4; ++UV)
                Vertices.StaticMeshVertexBuffer.SetVertexUV(Index, UV, Vertex.TextureCoordinate[UV]);
            Vertices.ColorVertexBuffer.VertexColor(Index) = Vertex.Color;
        }
        Indices.SetIndices(Triangles, EIndexBufferStride::AutoDetect);
    }

    void InitResources(FRHICommandListBase& RHICmdList)
    {
        if (Factory.IsInitialized()) return;
        Vertices.PositionVertexBuffer.InitResource(RHICmdList);
        Vertices.StaticMeshVertexBuffer.InitResource(RHICmdList);
        Vertices.ColorVertexBuffer.InitResource(RHICmdList);
        Indices.InitResource(RHICmdList);

        FLocalVertexFactory::FDataType Data;
        Vertices.PositionVertexBuffer.BindPositionVertexBuffer(&Factory, Data);
        Vertices.StaticMeshVertexBuffer.BindTangentVertexBuffer(&Factory, Data);
        Vertices.StaticMeshVertexBuffer.BindPackedTexCoordVertexBuffer(&Factory, Data);
        Vertices.StaticMeshVertexBuffer.BindLightMapVertexBuffer(&Factory, Data, 0);
        Vertices.ColorVertexBuffer.BindColorVertexBuffer(&Factory, Data);
        Factory.SetData(RHICmdList, Data);
        Factory.InitResource(RHICmdList);
    }

    void ReleaseResources()
    {
        Factory.ReleaseResource();
        Indices.ReleaseResource();
        Vertices.ColorVertexBuffer.ReleaseResource();
        Vertices.StaticMeshVertexBuffer.ReleaseResource();
        Vertices.PositionVertexBuffer.ReleaseResource();
    }
};

FEndShellMeshPtr CookEndShellMesh(TConstArrayView<FDynamicMeshVertex> Vertices, const TArray<uint32>& Indices,
    ERHIFeatureLevel::Type FeatureLevel)
{
    return MakeShareable(new FEndShellMeshBuffers(Vertices, Indices, FeatureLevel), [](FEndShellMeshBuffers* Buffers)
    {
        if (!Buffers->Factory.IsInitialized())
        {
            delete Buffers;
            return;
        }
        ENQUEUE_RENDER_COMMAND(ReleaseEndShellMesh)([Buffers](FRHICommandListBase&)
        {
            Buffers->ReleaseResources();
            delete Buffers;
        });
    });
}

namespace
{
    struct FInterval
    {
        double Min, Max;

        FInterval operator*(FInterval Other) const
        {
            const double A = Min * Other.Min, B = Min * Other.Max;
            const double C = Max * Other.Min, D = Max * Other.Max;
            return {FMath::Min(FMath::Min(A, B), FMath::Min(C, D)),
                FMath::Max(FMath::Max(A, B), FMath::Max(C, D))};
        }

        double NearestAbs() const { return FMath::Max3(Min, -Max, 0.0); }
        double FarthestAbs() const { return FMath::Max(-Min, Max); }
    };

    FInterval UnitDirection(FInterval Axis, FInterval Cross, bool bContainsPole)
    {
        const double NearCross = Cross.NearestAbs();
        const double FarCross = Cross.FarthestAbs();
        auto Normalize = [](double Along, double Across)
        {
            const double Length = FMath::Sqrt(FMath::Square(Along) + FMath::Square(Across));
            return Length > 0.0 ? Along / Length : 0.0;
        };
        const double Min = Normalize(Axis.Min, Axis.Min < 0.0 ? NearCross : FarCross);
        const double Max = Normalize(Axis.Max, Axis.Max > 0.0 ? NearCross : FarCross);
        return {bContainsPole ? FMath::Min(0.0, Min) : Min, bContainsPole ? FMath::Max(0.0, Max) : Max};
    }

    bool IntersectsEndShell(const FSceneView& View, const FBox& Source, const FEndShellRenderView& Shell)
    {
        const FShellFrame& Frame = Shell.Frame;
        const FVector Lo = Source.Min - Frame.PlayerCm;
        const FVector Hi = Source.Max - Frame.PlayerCm;
        const FInterval X{Lo.X, Hi.X}, Y{Lo.Y, Hi.Y};
        const double Near = FVector2D(X.NearestAbs(), Y.NearestAbs()).Size();
        const double PrecisionMarginCm = 32.0 + FMath::Max(FMath::Abs(Lo.Z), FMath::Abs(Hi.Z)) * 2.0e-6;
        const double NearArc = Frame.ArcDistance(Near);
        if (Shell.VisibleArcCm <= 0.0 || NearArc > Shell.VisibleArcCm + PrecisionMarginCm)
            return false;

        const double Far = FVector2D(X.FarthestAbs(), Y.FarthestAbs()).Size();
        const double MinAngle = FMath::Min(NearArc / Frame.RadiusCm, Frame.MaxPolarAngle);
        const double MaxAngle = Frame.PolarAngle(Far);
        double SinMin, SinMax, CosMin, CosMax;
        FMath::SinCos(&SinMin, &CosMax, MinAngle);
        FMath::SinCos(&SinMax, &CosMin, MaxAngle);

        // Sine can peak inside the interval. Direction and height account for every
        // vertex in the source box, including vertices straddling the material fade.
        const bool bCrossesEquator = MinAngle <= UE_DOUBLE_HALF_PI && MaxAngle >= UE_DOUBLE_HALF_PI;
        const FInterval Sin{FMath::Min(SinMin, SinMax), bCrossesEquator ? 1.0 : FMath::Max(SinMin, SinMax)};
        const FInterval RadialHeight{Frame.RadiusCm - Hi.Z, Frame.RadiusCm - Lo.Z};
        const FInterval Horizontal = RadialHeight * Sin;
        const FInterval Z = RadialHeight * FInterval{CosMin, CosMax};
        const FInterval DX = UnitDirection(X, Y, Near <= 1.0) * Horizontal;
        const FInterval DY = UnitDirection(Y, X, Near <= 1.0) * Horizontal;
        const FVector Min(DX.Min, DY.Min, Frame.RadiusCm - Z.Max);
        const FVector Max(DX.Max, DY.Max, Frame.RadiusCm - Z.Min);
        return View.GetCullingFrustum().IntersectBox(Frame.PlayerCm + (Min + Max) * 0.5,
            (Max - Min) * 0.5 + FVector(PrecisionMarginCm));
    }

    class FEndShellSceneProxy final : public FPrimitiveSceneProxy
    {
    public:
        FEndShellSceneProxy(const UMcEndShellMeshComponent& Component, FEndShellMeshPtr InMesh,
            const FBox& InSourceBounds, TSharedRef<FEndShellRenderView, ESPMode::ThreadSafe> InRenderView)
            : FPrimitiveSceneProxy(&Component), Mesh(MoveTemp(InMesh)), SourceBounds(InSourceBounds),
              RenderView(MoveTemp(InRenderView)), Material(Component.GetMaterial(0)),
              MaterialRelevance(Material->GetRelevance_Concurrent(GetScene().GetShaderPlatform()))
        {
            EnableGPUSceneSupportFlags();
        }

        SIZE_T GetTypeHash() const override
        {
            static int32 Type;
            return reinterpret_cast<SIZE_T>(&Type);
        }

        uint32 GetMemoryFootprint() const override { return sizeof(*this) + GetAllocatedSize(); }
        bool CanBeOccluded() const override { return false; }

        void CreateRenderThreadResources(FRHICommandListBase& RHICmdList) override
        {
            Mesh->InitResources(RHICmdList);
        }

        void DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) override
        {
            FMeshBatch Batch;
            Batch.VertexFactory = &Mesh->Factory;
            Batch.MaterialRenderProxy = Material->GetRenderProxy();
            Batch.Type = PT_TriangleList;
            Batch.DepthPriorityGroup = SDPG_World;
            Batch.LODIndex = 0;
            Batch.CastShadow = false;
            Batch.bUseAsOccluder = false;
            Batch.bCanApplyViewModeOverrides = false;
            FMeshBatchElement& Element = Batch.Elements[0];
            Element.IndexBuffer = &Mesh->Indices;
            Element.FirstIndex = 0;
            Element.NumPrimitives = Mesh->TriangleCount;
            Element.MinVertexIndex = 0;
            Element.MaxVertexIndex = Mesh->VertexCount - 1;
            PDI->DrawMesh(Batch, FLT_MAX);
        }

        FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override
        {
            FPrimitiveViewRelevance Relevance;
            if (!IsShown(View) || !IntersectsEndShell(*View, SourceBounds, *RenderView))
                return Relevance;
            MaterialRelevance.SetPrimitiveViewRelevance(Relevance);
            Relevance.bDrawRelevance = true;
            Relevance.bStaticRelevance = true;
            Relevance.bRenderInMainPass = ShouldRenderInMainPass();
            return Relevance;
        }

    private:
        FEndShellMeshPtr Mesh;
        const FBox SourceBounds;
        const TSharedRef<FEndShellRenderView, ESPMode::ThreadSafe> RenderView;
        UMaterialInterface* const Material;
        const FMaterialRelevance MaterialRelevance;
    };
}

UMcEndShellMeshComponent::UMcEndShellMeshComponent()
{
    SetMobility(EComponentMobility::Static);
    SetCollisionEnabled(ECollisionEnabled::NoCollision);
    SetGenerateOverlapEvents(false);
    SetCanEverAffectNavigation(false);
    SetCastShadow(false);
    bAffectDistanceFieldLighting = false;
    bAffectDynamicIndirectLighting = false;
    bVisibleInRayTracing = false;
    bUseAsOccluder = false;
}

void UMcEndShellMeshComponent::Initialize(FEndShellMeshPtr InMesh, const FBox& InSourceBounds,
    TSharedRef<FEndShellRenderView, ESPMode::ThreadSafe> InRenderView)
{
    Mesh = MoveTemp(InMesh);
    SourceBounds = InSourceBounds;
    RenderView = MoveTemp(InRenderView);
}

void UMcEndShellMeshComponent::OnComponentDestroyed(bool bDestroyingHierarchy)
{
    Super::OnComponentDestroyed(bDestroyingHierarchy);
    Mesh.Reset();
    RenderView.Reset();
}

FPrimitiveSceneProxy* UMcEndShellMeshComponent::CreateSceneProxy()
{
    return Mesh && GetMaterial(0) ? new FEndShellSceneProxy(*this, Mesh, SourceBounds, RenderView.ToSharedRef()) : nullptr;
}

FBoxSphereBounds UMcEndShellMeshComponent::CalcBounds(const FTransform& LocalToWorld) const
{
    if (!SourceBounds.IsValid) return Super::CalcBounds(LocalToWorld);
    // UE's broad-phase proxy has a fixed envelope. The exact per-view test above
    // replaces stale occlusion queries for this shader-deformed geometry.
    const FVector Origin = SourceBounds.GetCenter();
    const double MaxPlayerZ = BridgeWire::MaxBlockCoordinate * BlockCm;
    const double MaxHeightDifference = MaxPlayerZ + FMath::Max(FMath::Abs(SourceBounds.Min.Z), FMath::Abs(SourceBounds.Max.Z));
    const double Horizontal = MaxSeedWindowRadiusBlocks * BlockCm + MaxHeightDifference + SourceBounds.GetSize().Size2D();
    constexpr double MaxRadius = 2000000.0;
    const FVector Extent = SourceBounds.GetExtent() + FVector(Horizontal, Horizontal, 2.0 * (MaxRadius + MaxHeightDifference));
    return FBoxSphereBounds(Origin, Extent, Extent.Size());
}
