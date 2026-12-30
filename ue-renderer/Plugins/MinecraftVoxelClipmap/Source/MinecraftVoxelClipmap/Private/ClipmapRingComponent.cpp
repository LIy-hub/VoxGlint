#include "ClipmapRingComponent.h"

#include "ClipmapShaderPlatform.h"
#include "ClipmapTileComponent.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "DynamicBufferAllocator.h"
#include "HAL/IConsoleManager.h"
#include "MaterialShared.h"
#include "Materials/MaterialInterface.h"
#include "MeshBatch.h"
#include "MeshElementCollector.h"
#include "Misc/ScopeLock.h"
#include "PrimitiveSceneProxy.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "SceneManagement.h"
#include "SceneView.h"

CSV_DEFINE_CATEGORY(ClipmapNative, true);

namespace MinecraftVoxelClipmap
{
namespace
{
constexpr int32 MaxHzbQueriesPerRing = 384;
TAtomic<int32> RingProxyConstructed{0};
TAtomic<int32> RingProxyDestroyed{0};

void BuildHzbClusters(FClipmapRingGeometry& Geometry)
{
    // The renderer's previous-frame results use the cluster index as part of
    // the history key. The grid and indices stay fixed for this layout.
    TMap<FIntVector, int32> Cells;
    TArray<FBox> Bounds;
    const int32 QueryLimit = Geometry.bStreamingGroup ? 64 : MaxHzbQueriesPerRing;
    for (int32 Shift = Geometry.bStreamingGroup ? 2 : 0;; ++Shift)
    {
        Cells.Reset();
        Bounds.Reset();
        for (FClipmapRingTile& Tile : Geometry.Tiles)
        {
            const FIntVector Key = Geometry.bStreamingGroup ? Tile.Key.Coordinate * Tile.Key.GetVoxelSize()
                : Tile.Key.Coordinate;
            const FIntVector Cell(Key.X >> Shift, Geometry.bStreamingGroup ? Key.Y >> Shift : Key.Y, Key.Z >> Shift);
            int32& Index = Cells.FindOrAdd(Cell, INDEX_NONE);
            if (Index == INDEX_NONE) Index = Bounds.Add(FBox(ForceInit));
            Bounds[Index] += Tile.WorldBounds;
            Tile.HzbCluster = Index;
        }
        if (Bounds.Num() <= QueryLimit) break;
    }
    Geometry.HzbClusters.Reserve(Bounds.Num());
    for (const FBox& Box : Bounds) Geometry.HzbClusters.Emplace(Box);
    Geometry.ClusterTileStarts.Init(0, Bounds.Num() + 1);
    Geometry.ClusterTiles.SetNumUninitialized(Geometry.Tiles.Num());
    for (const FClipmapRingTile& Tile : Geometry.Tiles) ++Geometry.ClusterTileStarts[Tile.HzbCluster + 1];
    for (int32 Index = 1; Index < Geometry.ClusterTileStarts.Num(); ++Index)
        Geometry.ClusterTileStarts[Index] += Geometry.ClusterTileStarts[Index - 1];
    TArray<int32> WriteAt = Geometry.ClusterTileStarts;
    for (int32 Index = 0; Index < Geometry.Tiles.Num(); ++Index)
        Geometry.ClusterTiles[WriteAt[Geometry.Tiles[Index].HzbCluster]++] = Index;
}

bool UsesClusterHzb(const FSceneView* View)
{
    static const IConsoleVariable* Hzb = IConsoleManager::Get().FindConsoleVariable(TEXT("r.HZBOcclusion"));
    const int32 Mode = Hzb ? Hzb->GetInt() : 0;
    // Without HZB, use one hardware occlusion query for the ring.
    return (Mode == 2 || (Mode == 1 && FDataDrivenShaderPlatformInfo::GetSupportsHZBOcclusion(View->GetShaderPlatform())))
        && View->bIsGameView
        && !View->bIsSceneCapture && !View->bIsReflectionCapture && !View->bIsPlanarReflection;
}
}

FIntPoint GetClipmapRingProxyLifetimeCounts()
{
    return FIntPoint(RingProxyConstructed.Load(), RingProxyDestroyed.Load());
}

namespace
{
void BindRingDrawPart(const FClipmapArena& Arena, FIntVector Origin, const FClipmapRingGeometry& Part,
    TArray<FClipmapQuadDraw>& Out)
{
    Out.SetNumUninitialized(Part.Bricks.Num());
    for (const FClipmapRingTile& Tile : Part.Tiles)
        for (int32 Brick = 0; Brick < Tile.NumBricks; ++Brick)
            Out[Tile.FirstBrick + Brick] = Arena.GetDrawData(Tile.Allocation, Origin, Brick);
}
}

// The component owns this state. A material change can replace its proxy without
// dropping the live arena bindings. Render commands are the sole writers.
struct FClipmapRingStreamSlots
{
    explicit FClipmapRingStreamSlots(const FClipmapArena::FPtr& InArena, FIntVector InOrigin, bool bDeferSubmission)
        : Arena(InArena.ToSharedRef()), Origin(InOrigin), SubmissionEnabled(!bDeferSubmission) {}

    struct FBootstrap
    {
        FIntPoint DrawableSlot;
        TSharedRef<FStreamSlotReceipt, ESPMode::ThreadSafe> Receipt;
        TSharedPtr<FClipmapRingStreamSlots, ESPMode::ThreadSafe> Previous;
    };

    void ApplyBootstrap()
    {
        check(IsInRenderingThread());
        if (!Bootstrap || !RegisteredProxies || !Indices.Contains(Bootstrap->DrawableSlot)) return;
        if (Bootstrap->Previous) Bootstrap->Previous->SubmissionEnabled.Store(false);
        SubmissionEnabled.Store(true);
        Bootstrap->Receipt->RenderFrame.Store(GFrameNumberRenderThread);
        Bootstrap->Receipt->Sequence.Store(1);
        Bootstrap.Reset();
    }

    void SetPart(FIntPoint Cell, FClipmapStreamDrawPart&& Part)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_UpdateRingSlotsRT);
        check(IsInRenderingThread());
        const int32* Existing = Indices.Find(Cell);
        if (Part.Geometry.Tiles.IsEmpty())
        {
            if (Existing)
            {
                Slots[*Existing] = {};
                FreeSlots.Add(*Existing);
                Clusters[*Existing] = FBoxSphereBounds(EForceInit::ForceInit);
                Indices.Remove(Cell);
                bOcclusionBoundsDirty = true;
            }
            return;
        }
        int32 Slot;
        if (Existing)
        {
            Slot = *Existing;
        }
        else
        {
            if (FreeSlots.IsEmpty())
            {
                Slot = Slots.AddDefaulted();
                Clusters.Add(FBoxSphereBounds(EForceInit::ForceInit));
            }
            else
            {
                Slot = FreeSlots.Pop(EAllowShrinking::No);
            }
            Indices.Add(Cell, Slot);
        }
        FSlot& Entry = Slots[Slot];
        if (!Existing || Entry.Part.Geometry.WorldBounds != Part.Geometry.WorldBounds)
        {
            // HZB history belongs to a slot and references previous-frame bounds.
            Entry.ValidFromFrame = GFrameNumberRenderThread + 3;
            Clusters[Slot] = FBoxSphereBounds(Part.Geometry.WorldBounds);
            bOcclusionBoundsDirty = true;
        }
        BindRingDrawPart(*Arena, Origin, Part.Geometry, Entry.Bindings);
        Entry.Part = MoveTemp(Part);
    }

    void SetRoutes(FIntPoint Cell, TArray<FClipmapRingRoute>&& Updated)
    {
        if (const int32* At = Indices.Find(Cell))
        {
            check(Slots[*At].Part.Geometry.Tiles.Num() == Updated.Num());
            Slots[*At].Part.Routes = MoveTemp(Updated);
        }
    }

    struct FSlot
    {
        FClipmapStreamDrawPart Part;
        TArray<FClipmapQuadDraw> Bindings;
        uint32 ValidFromFrame = 0;
    };

    struct FNativeOcclusion
    {
        TArray<FBoxSphereBounds> Bounds;
        TArray<uint32> ValidFromFrame;
        TArray<int32> GroupBySlot;
    };

    void RefreshNativeOcclusion()
    {
        check(IsInRenderingThread());
        if (!NativeOcclusion || !bOcclusionBoundsDirty) return;
        bOcclusionBoundsDirty = false;
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_GroupNativeHzbQueries);
        auto& Queries = *NativeOcclusion;
        TArray<FBox> Boxes;
        TMap<FIntPoint, int32> Groups;
        Queries.GroupBySlot.SetNumUninitialized(Slots.Num());
        // One conservative query covers nearby slots. Rebuild only on slot bounds
        // changes. Grow the grid cells until the existing ring query budget fits.
        for (int32 Shift = 8;; ++Shift)
        {
            Boxes.Reset();
            Groups.Reset();
            for (int32 Slot = 0; Slot < Slots.Num(); ++Slot)
            {
                int32& Group = Queries.GroupBySlot[Slot];
                Group = INDEX_NONE;
                if (Slots[Slot].Part.Geometry.Tiles.IsEmpty()) continue;
                const FVector Position = Clusters[Slot].Origin / BlockCentimeters;
                const FIntPoint Cell(FMath::FloorToInt32(Position.X) >> Shift, FMath::FloorToInt32(Position.Y) >> Shift);
                int32& At = Groups.FindOrAdd(Cell, INDEX_NONE);
                if (At == INDEX_NONE) At = Boxes.Add(FBox(ForceInit));
                Group = At;
                Boxes[At] += Slots[Slot].Part.Geometry.WorldBounds;
            }
            if (Boxes.Num() <= MaxHzbQueriesPerRing) break;
        }
        const int32 PreviousCount = Queries.Bounds.Num();
        Queries.Bounds.SetNum(Boxes.Num(), EAllowShrinking::No);
        Queries.ValidFromFrame.SetNum(Boxes.Num(), EAllowShrinking::No);
        for (int32 Index = 0; Index < Boxes.Num(); ++Index)
        {
            const FBoxSphereBounds Bounds(Boxes[Index]);
            auto& Previous = Queries.Bounds[Index];
            if (Index >= PreviousCount || Previous.Origin != Bounds.Origin || Previous.BoxExtent != Bounds.BoxExtent)
            {
                // The engine reuses the query index across frames. Ignore its
                // prior results when a group occupies a different volume.
                Queries.ValidFromFrame[Index] = GFrameNumberRenderThread + 3;
                Previous = Bounds;
            }
        }
    }

    const TArray<FBoxSphereBounds>& GetQueryBounds() const
    {
        return NativeOcclusion ? NativeOcclusion->Bounds : Clusters;
    }

    bool IsSlotOccluded(int32 Slot, const TBitArray<>& Occluded) const
    {
        const int32 Query = NativeOcclusion ? NativeOcclusion->GroupBySlot[Slot] : Slot;
        if (!Occluded.IsValidIndex(Query) || !Occluded[Query]) return false;
        const uint32 ValidFrom = NativeOcclusion ? NativeOcclusion->ValidFromFrame[Query] : Slots[Slot].ValidFromFrame;
        return GFrameNumberRenderThread >= ValidFrom;
    }

    TArray<FSlot> Slots;
    TArray<FBoxSphereBounds> Clusters;
    TMap<FIntPoint, int32> Indices;
    TArray<int32> FreeSlots;
    const TSharedRef<FClipmapArena, ESPMode::ThreadSafe> Arena;
    const FIntVector Origin;
    TAtomic<bool> SubmissionEnabled;
    int32 RegisteredProxies = 0;
    TOptional<FBootstrap> Bootstrap;
    TOptional<FNativeOcclusion> NativeOcclusion;
    bool bOcclusionBoundsDirty = true;
};

void PublishClipmapStreamReceipt(TSharedRef<FStreamSlotReceipt, ESPMode::ThreadSafe> Receipt, uint64 Sequence)
{
    check(IsInGameThread());
    ENQUEUE_RENDER_COMMAND(ClipmapStreamSlotReceipt)(
        [Receipt = MoveTemp(Receipt), Sequence](FRHICommandListImmediate&)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_ApplyVisibleSlotReceiptRT);
            Receipt->RenderFrame.Store(GFrameNumberRenderThread);
            Receipt->Sequence.Store(Sequence);
        });
}

class FClipmapRingSceneProxy final : public FPrimitiveSceneProxy
{
public:
    explicit FClipmapRingSceneProxy(const UClipmapRingComponent& Component)
        : FPrimitiveSceneProxy(&Component), Arena(Component.Arena.ToSharedRef()),
        Geometry(Component.Geometry.ToSharedRef()), ViewCounters(Component.ViewCounters.ToSharedRef()),
        Routes(Component.Routes), Origin(Component.BrickOrigin), StreamSlots(Component.StreamSlots)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_ConstructRingProxy);
        RingProxyConstructed.IncrementExchange();
        EnableGPUSceneSupportFlags();
        const EShaderPlatform Platform = GetScene().GetShaderPlatform();
        for (const UMaterialInterface* Material : Component.Materials)
        {
            const FMaterialRelevance Relevance = Material->GetRelevance_Concurrent(Platform);
            Materials.Add({Material->GetRenderProxy(), IsTranslucentBlendMode(Material->GetBlendMode()),
                Material->GetShadingModels().HasShadingModel(MSM_SingleLayerWater),
                !Material->IsTwoSided() && !Relevance.bUsesWorldPositionOffset});
            MaterialRelevance |= Relevance;
        }
        RingOcclusionBounds.Emplace(Geometry->WorldBounds);
    }

    ~FClipmapRingSceneProxy() override
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_DestroyRingProxy);
        RingProxyDestroyed.IncrementExchange();
    }

    void CreateRenderThreadResources(FRHICommandListBase&) override
    {
        check(!IsVisibleInRayTracing());
#if RHI_RAYTRACING
        check(!HasRayTracingRepresentation() && !IsRayTracingRelevant());
#endif
        CreatedFrame = GFrameNumberRenderThread;
        if (StreamSlots)
        {
            ++StreamSlots->RegisteredProxies;
            StreamSlots->ApplyBootstrap();
        }
        else BindRingDrawPart(*Arena, Origin, *Geometry, Bindings);
    }

    void DestroyRenderThreadResources() override
    {
        if (StreamSlots) --StreamSlots->RegisteredProxies;
    }

    void SetRoutes_RenderThread(TArray<FClipmapRingRoute>&& Updated)
    {
        Routes = MoveTemp(Updated);
    }

    const TArray<FBoxSphereBounds>* GetOcclusionQueries(const FSceneView* View) const override
    {
        if (StreamSlots && !StreamSlots->SubmissionEnabled.Load())
        {
            static const TArray<FBoxSphereBounds> Empty;
            return &Empty;
        }
        if (!UsesClusterHzb(View)) return &RingOcclusionBounds;
        return StreamSlots ? &StreamSlots->GetQueryBounds() : &Geometry->HzbClusters;
    }

    void AcceptOcclusionResults(const FSceneView* View, TArray<bool>* Results, int32 Start, int32 Count) override
    {
        const int32 Expected = StreamSlots ? StreamSlots->GetQueryBounds().Num() : Geometry->HzbClusters.Num();
        if (GFrameNumberRenderThread == CreatedFrame || Count != Expected || !UsesClusterHzb(View)) return;
        const FScopeLock Lock(&OcclusionLock);
        if (OcclusionFrame != GFrameNumberRenderThread)
        {
            OcclusionFrame = GFrameNumberRenderThread;
            OccludedClusters.Reset();
        }
        // A shadow or capture view has its own view object and never receives
        // the main camera's occlusion result. Keep only this ring's result range.
        TBitArray<>& Occluded = OccludedClusters.FindOrAdd(View);
        Occluded.Init(false, Count);
        for (int32 Index = 0; Index < Count; ++Index) Occluded[Index] = (*Results)[Start + Index];
    }

    void GetDynamicMeshElements(const TArray<const FSceneView*>& Views, const FSceneViewFamily& ViewFamily,
        uint32 VisibilityMap, FMeshElementCollector& Collector) const override
    {
        if (StreamSlots && !StreamSlots->SubmissionEnabled.Load()) return;
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_CullRing);
        for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
        {
            if (!(VisibilityMap & (1u << ViewIndex))) continue;
            const FSceneView& View = *Views[ViewIndex];
            const TBitArray<> Occluded = GetOccludedClusters(View);
            const FVector Eye = View.ViewMatrices.GetViewOrigin();
            const bool bCull = StreamSlots && View.bIsGameView && View.IsPerspectiveProjection()
                && !View.bIsSceneCapture && !View.bIsReflectionCapture && !View.bReverseCulling
                && !ViewFamily.EngineShowFlags.Wireframe && !CastsDynamicShadow() && !IsLocalToWorldDeterminantNegative();
            uint32 VisibleBricks = 0, VisibleQuads = 0, HzbCulledTiles = 0, Batches = 0, WaterBatches = 0;
#if !UE_BUILD_SHIPPING
            uint64 HandoffSequence = 0;
            int32 HandoffLod = 0;
            uint32 RefinedQuads = 0, CoarsenedQuads = 0, Refined = 0, Coarsened = 0;
#endif
            TArray<FDrawBatch, TInlineAllocator<8>> Groups;
            struct FTranslucentBrick
            {
                const FClipmapRingBrick* Brick;
                const FClipmapQuadDraw* Binding;
                int32 Material;
                double DistanceSq;
            };
            TArray<FTranslucentBrick, TInlineAllocator<64>> Translucent;
            const auto DrawTile = [&](const FClipmapRingGeometry& Part, const TArray<FClipmapRingRoute>& PartRoutes,
                const TArray<FClipmapQuadDraw>& PartBindings, int32 TileIndex)
            {
                const FClipmapRingTile& Tile = Part.Tiles[TileIndex];
                const FClipmapRingRoute& Route = PartRoutes[TileIndex];
                if (Route.bFullyMasked || !View.ViewFrustum.IntersectBox(Tile.WorldBounds.GetCenter(), Tile.WorldBounds.GetExtent()))
                    return;
                for (int32 Index = Tile.FirstBrick; Index < Tile.FirstBrick + Tile.NumBricks; ++Index)
                {
                    const FClipmapRingBrick& Brick = Part.Bricks[Index];
                    if (Tile.NumBricks > 1
                        && !View.ViewFrustum.IntersectBox(Brick.WorldBounds.GetCenter(), Brick.WorldBounds.GetExtent()))
                    {
                        continue;
                    }
                    int32 Material = INDEX_NONE;
                    switch (Brick.Channel)
                    {
                    case EChannel::Solid: Material = Route.Terrain; break;
                    case EChannel::Water: Material = Route.Water; break;
                    case EChannel::VoxyMasked: Material = Route.VoxyMasked; break;
                    case EChannel::VoxyTranslucent: Material = Route.VoxyTranslucent; break;
                    }
                    check(Materials.IsValidIndex(Material));
                    if (Materials[Material].bTranslucent)
                    {
                        Translucent.Add({&Brick, &PartBindings[Index], Material,
                            FVector::DistSquared(View.ViewLocation, Brick.WorldBounds.GetCenter())});
                    }
                    else
                    {
                        const float Lift = Index == Tile.FirstBrick && Tile.HeightMask
                            ? Tile.Morph.Lift(ViewFamily.FrameCounter) * Tile.Key.GetVoxelSize() : 0.0f;
                        const uint32 Submitted = AppendBrick(Groups, Brick, PartBindings[Index], Material,
                            Tile.Key.Lod == 0 && Brick.Channel == EChannel::Solid && CastsDynamicShadow(),
                            bCull && Materials[Material].bCullBackFaces ? &Eye : nullptr,
                            Lift > 0 ? Tile.HeightMask.Get() : nullptr, Lift);
                        if (!Submitted) continue;
                        VisibleQuads += Submitted;
                    }
                    ++VisibleBricks;
                    if (Materials[Material].bTranslucent) VisibleQuads += Brick.NumQuads;
                }
            };
            if (StreamSlots)
            {
                for (int32 Slot = 0; Slot < StreamSlots->Slots.Num(); ++Slot)
                {
                    const auto& Entry = StreamSlots->Slots[Slot];
                    const auto& Part = Entry.Part;
                    if (Part.Geometry.Tiles.IsEmpty()) continue;
                    const FBoxSphereBounds& ClusterBounds = StreamSlots->Clusters[Slot];
                    if (!View.ViewFrustum.IntersectBox(ClusterBounds.Origin, ClusterBounds.BoxExtent)) continue;
                    if (StreamSlots->IsSlotOccluded(Slot, Occluded))
                    {
                        HzbCulledTiles += Part.Geometry.Tiles.Num();
                        continue;
                    }
#if !UE_BUILD_SHIPPING
                    if (Part.HandoffSequence && Part.HandoffFrame == ViewFamily.FrameCounter)
                    {
                        for (int32 Tile = 0; Tile < Part.Geometry.Tiles.Num(); ++Tile)
                        {
                            const uint32 Before = VisibleQuads;
                            DrawTile(Part.Geometry, Part.Routes, Entry.Bindings, Tile);
                            if (!Part.Changes[Tile] || VisibleQuads == Before) continue;
                            HandoffSequence = Part.HandoffSequence;
                            HandoffLod = Part.Geometry.Tiles[Tile].Key.Lod;
                            if (Part.Changes[Tile] > 0)
                            {
                                ++Refined;
                                RefinedQuads += VisibleQuads - Before;
                            }
                            else
                            {
                                ++Coarsened;
                                CoarsenedQuads += VisibleQuads - Before;
                            }
                        }
                        continue;
                    }
#endif
                    for (int32 Tile = 0; Tile < Part.Geometry.Tiles.Num(); ++Tile)
                        DrawTile(Part.Geometry, Part.Routes, Entry.Bindings, Tile);
                }
            }
            else for (int32 Cluster = 0; Cluster < Geometry->HzbClusters.Num(); ++Cluster)
            {
                const FBoxSphereBounds& ClusterBounds = Geometry->HzbClusters[Cluster];
                if (!View.ViewFrustum.IntersectBox(ClusterBounds.Origin, ClusterBounds.BoxExtent)) continue;
                const int32 From = Geometry->ClusterTileStarts[Cluster];
                const int32 To = Geometry->ClusterTileStarts[Cluster + 1];
                if (!Occluded.IsEmpty() && Occluded[Cluster])
                {
                    HzbCulledTiles += To - From;
                    continue;
                }
                for (int32 Index = From; Index < To; ++Index)
                    DrawTile(*Geometry, Routes, Bindings, Geometry->ClusterTiles[Index]);
            }
            Translucent.Sort([](const FTranslucentBrick& A, const FTranslucentBrick& B) { return A.DistanceSq > B.DistanceSq; });
            for (const FTranslucentBrick& Entry : Translucent)
            {
                AppendBrick(Groups, *Entry.Brick, *Entry.Binding, Entry.Material, false);
            }
            uint32 TotalBlocks = 0, ExtraWords = 0;
            for (const FDrawBatch& Batch : Groups)
            {
                TotalBlocks += Batch.Blocks.Num();
                ExtraWords += Batch.MorphWords.Num();
            }
            if (TotalBlocks)
            {
                // Each view of this ring uses one allocation and one SRV for all material groups.
                const auto Allocation = Collector.GetDynamicReadBuffer().AllocateUInt32(TotalBlocks * 2 + ExtraWords);
                uint32 BaseBlock = 0, Tail = TotalBlocks * 2;
                for (FDrawBatch& Batch : Groups)
                {
                    if (Batch.Blocks.IsEmpty()) continue;
                    if (!Batch.MorphWords.IsEmpty())
                    {
                        for (FVisibleBlock& Block : Batch.Blocks)
                            if (Block.FirstQuad & MorphBlockFlag) Block.FirstQuad += Tail;
                        FMemory::Memcpy(Allocation.Buffer + Tail * sizeof(uint32), Batch.MorphWords.GetData(),
                            Batch.MorphWords.Num() * sizeof(uint32));
                        Tail += Batch.MorphWords.Num();
                    }
                    FMemory::Memcpy(Allocation.Buffer + BaseBlock * sizeof(FVisibleBlock), Batch.Blocks.GetData(),
                        Batch.Blocks.Num() * sizeof(FVisibleBlock));
                    const uint32 Submitted = DrawBatch(Batch, Allocation.SRV, BaseBlock, ViewIndex, Collector);
                    Batches += Submitted;
                    if (Materials[Batch.Material].bSingleLayerWater) WaterBatches += Submitted;
                    BaseBlock += Batch.Blocks.Num();
                }
            }
            if (ViewFamily.Views.IsValidIndex(0) && ViewFamily.Views[0] == &View
                && View.bIsGameView && !View.bIsSceneCapture && !View.bIsReflectionCapture)
            {
                ViewCounters->Counts.Store((uint64(VisibleBricks) << 32) | VisibleQuads);
                ViewCounters->HzbCulledTiles.Store(HzbCulledTiles);
                ViewCounters->Batches.Store(Batches);
                ViewCounters->WaterBatches.Store(WaterBatches);
                ViewCounters->Frame.Store(ViewFamily.FrameCounter);
#if !UE_BUILD_SHIPPING
                if ((RefinedQuads || CoarsenedQuads) && Batches)
                    UE_LOG(LogTemp, Display, TEXT("Clipmap handoff view sequence=%llu frame=%llu lod=%d tiles=%u quads=%u refined=%u coarsened=%u refined_quads=%u coarsened_quads=%u"),
                        HandoffSequence, ViewFamily.FrameCounter, HandoffLod, Refined + Coarsened,
                        RefinedQuads + CoarsenedQuads, Refined, Coarsened, RefinedQuads, CoarsenedQuads);
#endif
                if (ExtraWords && !bLoggedHeightMorph.Exchange(true))
                    UE_LOG(LogTemp, Display, TEXT("Clipmap height morph submitted to game view frame=%llu auxiliary_bytes=%u"),
                        ViewFamily.FrameCounter, ExtraWords * 4u);
                if (StreamSlots && StreamSlots->NativeOcclusion)
                {
                    CSV_CUSTOM_STAT(ClipmapNative, HzbQueries, StreamSlots->GetQueryBounds().Num(), ECsvCustomStatOp::Set);
                }
            }
        }
    }

    FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override
    {
        FPrimitiveViewRelevance Relevance;
        if (StreamSlots && (!StreamSlots->SubmissionEnabled.Load() || StreamSlots->Indices.IsEmpty())) return Relevance;
        Relevance.bDrawRelevance = IsShown(View);
        Relevance.bDynamicRelevance = true;
        Relevance.bShadowRelevance = IsShadowCast(View);
        Relevance.bRenderInMainPass = ShouldRenderInMainPass();
        Relevance.bRenderInDepthPass = ShouldRenderInDepthPass();
        MaterialRelevance.SetPrimitiveViewRelevance(Relevance);
        return Relevance;
    }

    bool CanBeOccluded() const override { return !MaterialRelevance.bDisableDepthTest; }
    bool HasSubprimitiveOcclusionQueries() const override { return true; }
#if RHI_RAYTRACING
    bool HasRayTracingRepresentation() const override { return false; }
    bool IsRayTracingRelevant() const override { return false; }
#endif
    uint32 GetMemoryFootprint() const override { return sizeof(*this) + GetAllocatedSize(); }
    SIZE_T GetTypeHash() const override
    {
        static const uint8 Type = 0;
        return reinterpret_cast<SIZE_T>(&Type);
    }

private:
    // The slab byte offset is 32-bit and a quad takes at least eight bytes.
    // A tagged entry addresses [first quad, lift, up to 8 corner-mask words]
    // appended to this view's existing visible-block buffer.
    static constexpr uint32 MorphBlockFlag = 1u << 31;
    struct FVisibleBlock
    {
        uint32 FirstQuad;
        uint32 BrickAndCount;
    };
    static_assert(sizeof(FVisibleBlock) == sizeof(uint32) * 2 && ClipmapVisibleQuadsPerBlock == 64);

    struct FDrawBatch
    {
        FClipmapQuadDraw Binding;
        TArray<FVisibleBlock> Blocks;
        int32 Material;
        bool bShadow;
        TArray<uint32> MorphWords;
    };

    struct FMaterialRoute
    {
        const FMaterialRenderProxy* Proxy;
        bool bTranslucent;
        bool bSingleLayerWater;
        bool bCullBackFaces;
    };

    TBitArray<> GetOccludedClusters(const FSceneView& View) const
    {
        const FScopeLock Lock(&OcclusionLock);
        if (OcclusionFrame == GFrameNumberRenderThread)
        {
            if (const TBitArray<>* Result = OccludedClusters.Find(&View)) return *Result;
        }
        return {};
    }

    static uint32 AppendBrick(TArray<FDrawBatch, TInlineAllocator<8>>& Groups, const FClipmapRingBrick& Brick,
        const FClipmapQuadDraw& Binding, int32 Material, bool bShadow, const FVector* Eye = nullptr,
        const FClipmapHeightMask* Morph = nullptr, float Lift = 0)
    {
        FDrawBatch* Batch = Groups.FindByPredicate([&](const FDrawBatch& Group)
        {
            // Geometry and light offsets are relative to the same slab SRV.
            return Group.Material == Material && Group.bShadow == bShadow && Group.Binding.Quads == Binding.Quads;
        });
        if (!Batch) Batch = &Groups.Add_GetRef({Binding, {}, Material, bShadow, {}});
        const uint32 BrickIndex = Binding.OriginAndBrick.W;
        check(BrickIndex < (1u << 26u));
        uint32 Submitted = 0;
        Brick.VisitRanges(Eye, [&](uint32 Start, uint32 End)
        {
            Submitted += End - Start;
            for (uint32 First = Start; First < End; First += ClipmapVisibleQuadsPerBlock)
            {
                const uint32 Count = FMath::Min(ClipmapVisibleQuadsPerBlock, End - First);
                uint32 Header = Brick.FirstQuad + First * Brick.QuadStride;
                if (Morph)
                {
                    check(Brick.QuadStride == 1 && First % 8 == 0 && (First + Count + 7) / 8 <= uint32(Morph->Words.Num()));
                    auto& Words = Batch->MorphWords;
                    const uint32 At = Words.Add(Header);
                    uint32 Height;
                    FMemory::Memcpy(&Height, &Lift, sizeof(Height));
                    Words.Add(Height);
                    Words.Append(Morph->Words.GetData() + First / 8, (Count + 7) / 8);
                    Header = MorphBlockFlag | At;
                }
                Batch->Blocks.Add({Header, BrickIndex | ((Count - 1) << 26u)});
            }
        });
        return Submitted;
    }

    uint32 DrawBatch(const FDrawBatch& Batch, FRHIShaderResourceView* VisibleBlocks, uint32 BaseBlock,
        int32 ViewIndex, FMeshElementCollector& Collector) const
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_SubmitRingBatches);
        if (Batch.Blocks.IsEmpty()) return 0;
        constexpr uint32 BlocksPerDraw = ClipmapQuadsPerDraw / ClipmapVisibleQuadsPerBlock;
        const FMaterialRoute& Material = Materials[Batch.Material];
        uint32 Submitted = 0;
        for (uint32 First = 0; First < uint32(Batch.Blocks.Num()); First += BlocksPerDraw)
        {
            const uint32 BlockCount = FMath::Min(BlocksPerDraw, uint32(Batch.Blocks.Num()) - First);
            const uint32 LastCount = (Batch.Blocks[First + BlockCount - 1].BrickAndCount >> 26u) + 1;
            const uint32 Count = (BlockCount - 1) * ClipmapVisibleQuadsPerBlock + LastCount;
            FClipmapQuadDraw& Draw = Collector.AllocateOneFrameResource<FClipmapQuadDraw>(Batch.Binding);
            Draw.VisibleBlocks = VisibleBlocks;
            Draw.FirstBlock = BaseBlock + First;
            FMeshBatch& Mesh = Collector.AllocateMesh();
            Mesh.VertexFactory = &Arena->GetVertexFactory();
            Mesh.MaterialRenderProxy = Material.Proxy;
            Mesh.Type = PT_TriangleList;
            Mesh.DepthPriorityGroup = SDPG_World;
            Mesh.LODIndex = 0;
            Mesh.ReverseCulling = IsLocalToWorldDeterminantNegative();
            Mesh.CastShadow = Batch.bShadow;
            Mesh.bUseAsOccluder = !Material.bTranslucent && !Material.bSingleLayerWater;
            Mesh.bUseForDepthPass = !Material.bTranslucent;
#if RHI_RAYTRACING
            Mesh.CastRayTracedShadow = false;
#endif
            FMeshBatchElement& Element = Mesh.Elements[0];
            Element.UserData = &Draw;
            Element.IndexBuffer = &Arena->GetIndexBuffer();
            Element.FirstIndex = 0;
            Element.BaseVertexIndex = 0;
            Element.NumPrimitives = Count * 2;
            Element.MinVertexIndex = 0;
            Element.MaxVertexIndex = Count * 4 - 1;
            Collector.AddMesh(ViewIndex, Mesh);
            ++Submitted;
        }
        return Submitted;
    }

    const TSharedRef<FClipmapArena, ESPMode::ThreadSafe> Arena;
    const TSharedRef<const FClipmapRingGeometry, ESPMode::ThreadSafe> Geometry;
    const TSharedRef<FClipmapRingViewCounters, ESPMode::ThreadSafe> ViewCounters;
    mutable TAtomic<bool> bLoggedHeightMorph{false};
    TArray<FClipmapRingRoute> Routes;
    const FIntVector Origin;
    TArray<FMaterialRoute, TInlineAllocator<8>> Materials;
    TArray<FClipmapQuadDraw> Bindings;
    FMaterialRelevance MaterialRelevance;
    TArray<FBoxSphereBounds> RingOcclusionBounds;
    const TSharedPtr<FClipmapRingStreamSlots, ESPMode::ThreadSafe> StreamSlots;
    mutable FCriticalSection OcclusionLock;
    TMap<const FSceneView*, TBitArray<>> OccludedClusters;
    uint32 CreatedFrame = 0;
    uint32 OcclusionFrame = 0;
};
}

using namespace MinecraftVoxelClipmap;

UClipmapRingComponent::UClipmapRingComponent()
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

void UClipmapRingComponent::Initialize(const FClipmapArena::FPtr& InArena, FIntVector Origin,
    FClipmapRingGeometry&& InGeometry, const TArray<UMaterialInterface*>& InMaterials, TArray<FClipmapRingRoute>&& InRoutes,
    bool bLod0Shadows, bool bDeferSubmission)
{
    check(IsInGameThread() && !IsRegistered() && InGeometry.WorldBounds.IsValid && InGeometry.Tiles.Num() == InRoutes.Num());
    Arena = InArena;
    if (!InGeometry.bStreamingGroup) BuildHzbClusters(InGeometry);
    else StreamSlots = MakeShared<FClipmapRingStreamSlots, ESPMode::ThreadSafe>(InArena, Origin, bDeferSubmission);
    Geometry = MakeShared<FClipmapRingGeometry, ESPMode::ThreadSafe>(MoveTemp(InGeometry));
    ViewCounters = MakeShared<FClipmapRingViewCounters, ESPMode::ThreadSafe>();
    Routes = MoveTemp(InRoutes);
    for (UMaterialInterface* Material : InMaterials) Materials.Add(Material);
    BrickOrigin = Origin;
    const FVector WorldOrigin = FVector(Origin.Z, -double(Origin.X), Origin.Y) * BlockCentimeters;
    LocalBounds = Geometry->WorldBounds.ShiftBy(-WorldOrigin);
    SetWorldTransform(FTransform(FQuat::Identity, WorldOrigin));
    CastShadow = bCastDynamicShadow = bLod0Shadows;
}

void UClipmapRingComponent::SetRoutes(TArray<FClipmapRingRoute>&& InRoutes)
{
    check(IsInGameThread() && InRoutes.Num() == Routes.Num());
    if (InRoutes == Routes) return;
    Routes = MoveTemp(InRoutes);
    if (auto* Proxy = static_cast<FClipmapRingSceneProxy*>(GetSceneProxy()))
    {
        ENQUEUE_RENDER_COMMAND(UpdateClipmapRingRoutes)([Proxy, Updated = Routes](FRHICommandListImmediate&) mutable
        {
            Proxy->SetRoutes_RenderThread(MoveTemp(Updated));
        });
    }
}

void UClipmapRingComponent::SetStreamPart(FIntPoint Cell, FClipmapStreamDrawPart&& Part)
{
    check(IsInGameThread() && StreamSlots && Part.Geometry.Tiles.Num() == Part.Routes.Num());
    ENQUEUE_RENDER_COMMAND(UpdateClipmapRingSlots)(
        [Slots = StreamSlots, Cell, Updated = MoveTemp(Part)](FRHICommandListImmediate&) mutable
        {
            Slots->SetPart(Cell, MoveTemp(Updated));
        });
}

void UClipmapRingComponent::SetStreamParts(TArray<TPair<FIntPoint, FClipmapStreamDrawPart>>&& Parts)
{
    check(IsInGameThread() && StreamSlots);
    ENQUEUE_RENDER_COMMAND(UpdateNativeClipmapPages)(
        [Slots = StreamSlots, Updated = MoveTemp(Parts)](FRHICommandListImmediate&) mutable
        {
            for (auto& Pair : Updated) Slots->SetPart(Pair.Key, MoveTemp(Pair.Value));
            Slots->RefreshNativeOcclusion();
        });
}

void UClipmapRingComponent::PublishStreamBootstrap(TArray<TPair<FIntPoint, FClipmapStreamDrawPart>>&& Parts,
    FIntPoint DrawableSlot, TSharedRef<FStreamSlotReceipt, ESPMode::ThreadSafe> Receipt, UClipmapRingComponent* Previous)
{
    check(IsInGameThread() && StreamSlots);
    FClipmapRingStreamSlots::FBootstrap Bootstrap{DrawableSlot, MoveTemp(Receipt), Previous ? Previous->StreamSlots : nullptr};
    ENQUEUE_RENDER_COMMAND(PublishNativeClipmapBootstrap)(
        [Slots = StreamSlots, Updated = MoveTemp(Parts), Bootstrap = MoveTemp(Bootstrap)](FRHICommandListImmediate&) mutable
        {
            for (auto& Pair : Updated) Slots->SetPart(Pair.Key, MoveTemp(Pair.Value));
            if (!Slots->NativeOcclusion)
            {
                Slots->NativeOcclusion.Emplace();
                Slots->bOcclusionBoundsDirty = true;
            }
            Slots->RefreshNativeOcclusion();
            Slots->Bootstrap.Emplace(MoveTemp(Bootstrap));
            Slots->ApplyBootstrap();
        });
}

void UClipmapRingComponent::CancelStreamBootstrap(UClipmapRingComponent* Previous)
{
    check(IsInGameThread() && StreamSlots);
    ENQUEUE_RENDER_COMMAND(CancelNativeClipmapBootstrap)(
        [Slots = StreamSlots, Old = Previous ? Previous->StreamSlots : nullptr](FRHICommandListImmediate&)
        {
            Slots->Bootstrap.Reset();
            Slots->SubmissionEnabled.Store(false);
            if (Old) Old->SubmissionEnabled.Store(true);
        });
}

void UClipmapRingComponent::SetStreamRoutes(FIntPoint Cell, TArray<FClipmapRingRoute>&& InRoutes)
{
    check(IsInGameThread() && StreamSlots);
    ENQUEUE_RENDER_COMMAND(UpdateClipmapRingStreamRoutes)(
        [Slots = StreamSlots, Cell, Updated = MoveTemp(InRoutes)](FRHICommandListImmediate&) mutable
        {
            Slots->SetRoutes(Cell, MoveTemp(Updated));
        });
}

FClipmapRingViewStats UClipmapRingComponent::GetViewStats() const
{
    const uint64 Frame = ViewCounters->Frame.Load();
    const uint64 Counts = ViewCounters->Counts.Load();
    return {Frame, uint32(Counts >> 32), uint32(Counts), ViewCounters->HzbCulledTiles.Load(), ViewCounters->Batches.Load(),
        ViewCounters->WaterBatches.Load()};
}

FPrimitiveSceneProxy* UClipmapRingComponent::CreateSceneProxy()
{
    return Arena && Geometry && MinecraftVoxelClipmap::SupportsBuiltinClipmap(GetScene()->GetShaderPlatform()) ? new FClipmapRingSceneProxy(*this) : nullptr;
}

FBoxSphereBounds UClipmapRingComponent::CalcBounds(const FTransform& LocalToWorld) const
{
    return LocalBounds.IsValid ? FBoxSphereBounds(LocalBounds).TransformBy(LocalToWorld) : Super::CalcBounds(LocalToWorld);
}

void UClipmapRingComponent::GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials) const
{
    for (UMaterialInterface* Material : Materials) OutMaterials.AddUnique(Material);
}

void UClipmapRingComponent::OnComponentDestroyed(bool bDestroyingHierarchy)
{
    Super::OnComponentDestroyed(bDestroyingHierarchy);
    Arena.Reset();
    Geometry.Reset();
    StreamSlots.Reset();
    ViewCounters.Reset();
}
