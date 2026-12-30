#include "ClipmapTileComponent.h"

#include "ClipmapShaderPlatform.h"
#include "ClipmapVertexFactory.h"
#include "Containers/ResourceArray.h"
#include "Materials/MaterialInterface.h"
#include "MeshBatch.h"
#include "PrimitiveSceneProxy.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderDeferredCleanup.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "SceneManagement.h"

namespace MinecraftVoxelClipmap
{
namespace
{
#if WITH_DEV_AUTOMATION_TESTS
TAtomic<int32> GLiveTileResources{0};
#endif

struct FClipmapChannelResources
{
    FClipmapChannelResources(ERHIFeatureLevel::Type FeatureLevel, const FMeshBuffers& Mesh)
        : Factory(FeatureLevel, VertexBuffer), NumVertices(Mesh.VertexWords.Num() / 2), NumIndices(Mesh.Indices.Num())
        , IndexStride(Mesh.GetGpuIndexStride()) {}

    void Init(FRHICommandListBase& RHICmdList, const FMeshBuffers& Mesh)
    {
        if (!NumIndices)
        {
            return;
        }
        check(NumVertices >= 3 && Mesh.VertexWords.Num() == NumVertices * 2 && NumIndices % 3 == 0);
        VertexBuffer.InitResource(RHICmdList);
        IndexBuffer.InitResource(RHICmdList);
        // D3D12 copies directly into upload memory during CreateBuffer.
        FResourceArrayUploadArrayView Vertices(Mesh.VertexWords);
        VertexBuffer.VertexBufferRHI = RHICmdList.CreateBuffer(
            FRHIBufferCreateDesc::CreateVertex(TEXT("Clipmap.PackedVertices"), Vertices.SizeInBytes)
                .AddUsage(BUF_Static).SetInitActionResourceArray(&Vertices).DetermineInitialState());
        const auto UploadIndices = [&](const auto& Source)
        {
            FResourceArrayUploadArrayView Indices(Source);
            IndexBuffer.IndexBufferRHI = RHICmdList.CreateBuffer(
                FRHIBufferCreateDesc::CreateIndex(TEXT("Clipmap.Indices"), Indices.SizeInBytes, IndexStride)
                    .AddUsage(BUF_Static).SetInitActionResourceArray(&Indices).DetermineInitialState());
        };
        if (IndexStride == sizeof(uint16))
        {
            TArray<uint16> Compact;
            Compact.SetNumUninitialized(NumIndices);
            for (int32 I = 0; I < NumIndices; ++I)
            {
                Compact[I] = uint16(Mesh.Indices[I]);
            }
            UploadIndices(Compact);
        }
        else
        {
            UploadIndices(Mesh.Indices);
        }
        Factory.InitResource(RHICmdList);
    }

    void BeginRelease()
    {
        if (NumIndices)
        {
            BeginReleaseResource(&Factory);
            BeginReleaseResource(&IndexBuffer);
            BeginReleaseResource(&VertexBuffer);
        }
    }

    int64 GetBufferBytes() const { return sizeof(uint32) * int64(NumVertices) * 2 + IndexStride * int64(NumIndices); }

    FVertexBuffer VertexBuffer;
    FIndexBuffer IndexBuffer;
    FClipmapVertexFactory Factory;
    const int32 NumVertices;
    const int32 NumIndices;
    const uint32 IndexStride;
};
}

struct FTileRenderResources final : FDeferredCleanupInterface
{
    FTileRenderResources(const FTileMesh& Mesh, ERHIFeatureLevel::Type FeatureLevel, bool bVisible)
        : Solid(FeatureLevel, Mesh.Solid), Water(FeatureLevel, Mesh.Water), bDrawn(bVisible)
    {
#if WITH_DEV_AUTOMATION_TESTS
        ++GLiveTileResources;
#endif
    }

    ~FTileRenderResources() override
    {
#if WITH_DEV_AUTOMATION_TESTS
        --GLiveTileResources;
#endif
    }

    FClipmapChannelResources Solid;
    FClipmapChannelResources Water;
    TAtomic<bool> bDrawn;
};

FTileUpload::FTileUpload(FTileMesh&& Mesh, ERHIFeatureLevel::Type FeatureLevel, bool bVisible)
    : Resources(MakeShareable(new FTileRenderResources(Mesh, FeatureLevel, bVisible), [](FTileRenderResources* Tile)
        {
            // The proxy holds a reference through scene removal and cached-command teardown.
            // The deferred cleanup queue then protects the storage until releases execute.
            Tile->Solid.BeginRelease();
            Tile->Water.BeginRelease();
            BeginCleanup(Tile);
        }))
    , Solid(MoveTemp(Mesh.Solid))
    , Water(MoveTemp(Mesh.Water))
{
}

void UploadClipmapTiles(TArray<FTileUpload>&& Tiles)
{
    ENQUEUE_RENDER_COMMAND(UploadPackedClipmapTiles)(
        [Tiles = MoveTemp(Tiles)](FRHICommandListImmediate& RHICmdList)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_Upload);
            for (const FTileUpload& Tile : Tiles)
            {
                Tile.Resources->Solid.Init(RHICmdList, Tile.Solid);
                Tile.Resources->Water.Init(RHICmdList, Tile.Water);
            }
        });
}

void SetTileVisibility_RenderThread(const FTileRenderPtr& Resources, bool bVisible)
{
    Resources->bDrawn.Store(bVisible);
}

#if WITH_DEV_AUTOMATION_TESTS
int32 GetLiveTileResources()
{
    return GLiveTileResources.Load();
}
#endif

namespace
{
class FClipmapTileSceneProxy final : public FPrimitiveSceneProxy
{
public:
    FClipmapTileSceneProxy(const UClipmapTileComponent& Component, const UMaterialInterface& Terrain,
        const UMaterialInterface& Water)
        : FPrimitiveSceneProxy(&Component)
        , Resources(Component.GetTileResources().ToSharedRef())
        , TerrainMaterial(Terrain.GetRenderProxy())
        , WaterMaterial(Water.GetRenderProxy())
        , bWaterTranslucent(IsTranslucentBlendMode(Water.GetBlendMode()))
    {
        EnableGPUSceneSupportFlags();
        const EShaderPlatform Platform = GetScene().GetShaderPlatform();
        if (Resources->Solid.NumIndices)
        {
            MaterialRelevance |= Terrain.GetRelevance_Concurrent(Platform);
        }
        if (Resources->Water.NumIndices)
        {
            MaterialRelevance |= Water.GetRelevance_Concurrent(Platform);
        }
    }

    void DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) override
    {
        DrawChannel(PDI, Resources->Solid, TerrainMaterial, 0, CastsDynamicShadow(), true);
        DrawChannel(PDI, Resources->Water, WaterMaterial, 1, false, !bWaterTranslucent);
    }

    FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override
    {
        FPrimitiveViewRelevance Relevance;
        if (Resources->bDrawn.Load())
        {
            Relevance.bDrawRelevance = IsShown(View);
            Relevance.bStaticRelevance = true;
            Relevance.bShadowRelevance = IsShadowCast(View);
            Relevance.bRenderInMainPass = ShouldRenderInMainPass();
            Relevance.bRenderInDepthPass = ShouldRenderInDepthPass();
            MaterialRelevance.SetPrimitiveViewRelevance(Relevance);
        }
        return Relevance;
    }

    bool CanBeOccluded() const override { return !MaterialRelevance.bDisableDepthTest; }
    uint32 GetMemoryFootprint() const override { return sizeof(*this) + GetAllocatedSize(); }
    SIZE_T GetTypeHash() const override
    {
        static const uint8 Type = 0;
        return reinterpret_cast<SIZE_T>(&Type);
    }

private:
    void DrawChannel(FStaticPrimitiveDrawInterface* PDI, const FClipmapChannelResources& Channel,
        const FMaterialRenderProxy* Material, uint16 MeshId, bool bCastShadow, bool bDepthWriter)
    {
        if (!Channel.NumIndices)
        {
            return;
        }
        FMeshBatch Mesh;
        Mesh.VertexFactory = &Channel.Factory;
        Mesh.MaterialRenderProxy = Material;
        Mesh.MeshIdInPrimitive = MeshId;
        Mesh.Type = PT_TriangleList;
        Mesh.DepthPriorityGroup = SDPG_World;
        Mesh.LODIndex = 0; // The clipmap has selected this tile's LOD already.
        Mesh.ReverseCulling = IsLocalToWorldDeterminantNegative();
        Mesh.CastShadow = bCastShadow;
        Mesh.bUseAsOccluder = bDepthWriter;
        Mesh.bUseForDepthPass = bDepthWriter;
#if RHI_RAYTRACING
        Mesh.CastRayTracedShadow = false;
#endif
        FMeshBatchElement& Element = Mesh.Elements[0];
        Element.IndexBuffer = &Channel.IndexBuffer;
        Element.FirstIndex = 0;
        Element.NumPrimitives = Channel.NumIndices / 3;
        Element.MinVertexIndex = 0;
        Element.MaxVertexIndex = Channel.NumVertices - 1;
        PDI->DrawMesh(Mesh, FLT_MAX);
    }

    const TSharedRef<FTileRenderResources, ESPMode::ThreadSafe> Resources;
    const FMaterialRenderProxy* const TerrainMaterial;
    const FMaterialRenderProxy* const WaterMaterial;
    const bool bWaterTranslucent;
    FMaterialRelevance MaterialRelevance;
};
}
}

using namespace MinecraftVoxelClipmap;

UClipmapTileComponent::UClipmapTileComponent()
{
    PrimaryComponentTick.bCanEverTick = false;
    SetMobility(EComponentMobility::Static);
    SetCollisionEnabled(ECollisionEnabled::NoCollision);
    SetGenerateOverlapEvents(false);
    bCanEverAffectNavigation = false;
    bAllowCullDistanceVolume = false;
    bUseAsOccluder = true;
    bReceivesDecals = false;
    bVisibleInRayTracing = false;
    bVisibleInReflectionCaptures = false;
    bVisibleInRealTimeSkyCaptures = false;
    bAffectDistanceFieldLighting = false;
    bAffectDynamicIndirectLighting = false;
    bAffectIndirectLightingWhileHidden = false;
    bEmissiveLightSource = false;
    CastShadow = false;
    bCastStaticShadow = false;
    bCastDynamicShadow = false;
}

UClipmapTileComponent::~UClipmapTileComponent() = default;

void UClipmapTileComponent::Initialize(const FTileMesh& Mesh, const FTileRenderPtr& InResources,
    UMaterialInterface& InTerrain, UMaterialInterface& InWater, bool bLod0Shadows)
{
    check(!IsRegistered());
    TerrainMaterial = &InTerrain;
    WaterMaterial = &InWater;
    Resources = InResources;
    // A small margin keeps planar surfaces conservative for HZB in both views and depth.
    LocalBounds = FBox(FVector(Mesh.LocalBounds.Min), FVector(Mesh.LocalBounds.Max)).ExpandBy(1.0 / 64.0);
    const FIntVector& Origin = Mesh.Origin;
    const FVector WorldOrigin = FVector(Origin.Z, -double(Origin.X), Origin.Y) * BlockCentimeters;
    const FVector Scale(BlockCentimeters * Mesh.Key.GetVoxelSize());
    SetWorldTransform(FTransform(FQuat::Identity, WorldOrigin, Scale));
    CastShadow = bCastDynamicShadow = bLod0Shadows && Mesh.Key.Lod == 0;
}

void UClipmapTileComponent::OnComponentDestroyed(bool bDestroyingHierarchy)
{
    Super::OnComponentDestroyed(bDestroyingHierarchy);
    Resources.Reset();
}

FPrimitiveSceneProxy* UClipmapTileComponent::CreateSceneProxy()
{
    return Resources && TerrainMaterial && WaterMaterial && MinecraftVoxelClipmap::SupportsBuiltinClipmap(GetScene()->GetShaderPlatform())
        ? new FClipmapTileSceneProxy(*this, *TerrainMaterial, *WaterMaterial)
        : nullptr;
}

FBoxSphereBounds UClipmapTileComponent::CalcBounds(const FTransform& LocalToWorld) const
{
    return LocalBounds.IsValid ? FBoxSphereBounds(LocalBounds).TransformBy(LocalToWorld) : Super::CalcBounds(LocalToWorld);
}

void UClipmapTileComponent::GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials) const
{
    if (Resources && Resources->Solid.NumIndices)
    {
        OutMaterials.Add(TerrainMaterial);
    }
    if (Resources && Resources->Water.NumIndices)
    {
        OutMaterials.AddUnique(WaterMaterial);
    }
}

bool UClipmapTileComponent::UsesMaterials(const UMaterialInterface& InTerrain, const UMaterialInterface& InWater) const
{
    return (!Resources->Solid.NumIndices || TerrainMaterial == &InTerrain)
        && (!Resources->Water.NumIndices || WaterMaterial == &InWater);
}

bool UClipmapTileComponent::UsesWaterMaterial(const UMaterialInterface& InWater) const
{
    return Resources && Resources->Water.NumIndices && WaterMaterial == &InWater;
}

bool UClipmapTileComponent::SetTileMaterials(UMaterialInterface& InTerrain, UMaterialInterface& InWater)
{
    check(IsInGameThread() && Resources);
    if (UsesMaterials(InTerrain, InWater))
    {
        return false;
    }
    TerrainMaterial = &InTerrain;
    WaterMaterial = &InWater;
    MarkRenderStateDirty();
    return true;
}

int64 UClipmapTileComponent::GetTriangleCount() const
{
    return (int64(Resources->Solid.NumIndices) + Resources->Water.NumIndices) / 3;
}

int64 UClipmapTileComponent::GetBufferBytes() const
{
    return Resources->Solid.GetBufferBytes() + Resources->Water.GetBufferBytes();
}
