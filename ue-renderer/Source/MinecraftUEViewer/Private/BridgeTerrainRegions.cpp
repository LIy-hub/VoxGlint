#include "BridgeTerrainRegions.h"
#include "BridgeWire.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

CSV_DECLARE_CATEGORY_EXTERN(NearBridge);

void FBridgeTerrainRegions::VisitCaveGlowSnapshots(
    TFunctionRef<void(UMcTerrainRegionComponent::FCaveGlowSnapshot&&)> Visit) const
{
    for (const auto& Pair : Regions)
    {
        const UMcTerrainRegionComponent& Component = *Pair.Value;
        UMcTerrainRegionComponent::FCaveGlowSnapshot Snapshot;
        if (Component.ReadCaveGlowSnapshot(Snapshot))
        {
            Visit(MoveTemp(Snapshot));
        }
    }
}

const UMcTerrainRegionComponent* FBridgeTerrainRegions::FindRegion(const FIntPoint& Key) const
{
    return Regions.FindRef(Key);
}

bool FBridgeTerrainRegions::HasSection(const FIntVector& Section, int32 MinY, int32 RegionWidth) const
{
    const auto* Region = Regions.Find(McTerrain::RegionOf(Section, RegionWidth));
    return Region && (*Region)->HasSection(McTerrain::SlotOf(Section, MinY / 16, RegionWidth));
}

void FBridgeTerrainRegions::InvalidateMaskedShadows(const McTerrain::FShadowAtlasCoverage* ChangedAlpha)
{
    for (const auto& Pair : Regions) Pair.Value->InvalidateMaskedShadows(ChangedAlpha);
}

void FBridgeTerrainRegions::ApplyQuality(bool bOpaqueRayFoliage, bool bRigidCache, bool bAnimatedFoliage)
{
    for (const auto& Region : Regions) Region.Value->ApplyQualitySettings(bOpaqueRayFoliage, bRigidCache, bAnimatedFoliage);
}

void FBridgeTerrainRegions::SetHiddenForSpace(bool bHideNearTerrain)
{
    if (bHiddenForSpace == bHideNearTerrain) return;
    bHiddenForSpace = bHideNearTerrain;
    for (const auto& Pair : Regions) Pair.Value->SetVisibility(!bHideNearTerrain);
}

void FBridgeTerrainRegions::Reset()
{
    for (const auto& Pair : Regions) Pair.Value->DestroyComponent();
    Regions.Reset();
    bHiddenForSpace = false;
    LoadedSections = 0;
}

void FBridgeTerrainRegions::Publish(FUpdates& Commits, const FCreationInput& Input, bool bTrace, uint64 SubmitFrame)
{
    TArray<McTerrain::FRegionRenderUpload> RenderUploads;
    RenderUploads.Reserve(Commits.Num());
    struct FRegionCommit
    {
        FIntPoint Key;
        UMcTerrainRegionComponent* Region;
        bool bInvalidateShadow;
    };
    TArray<FRegionCommit> RegionCommits;
    RegionCommits.Reserve(Commits.Num());
    for (auto& Pair : Commits)
    {
        UMcTerrainRegionComponent* Region = Regions.FindRef(Pair.Key);
        if (!Region)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CreateTerrainRegion);
            if (!Pair.Value.ContainsByPredicate([](const McTerrain::FSectionUpdate& Update) { return Update.Data.Bounds.IsValid; }))
            {
                continue;
            }
            Region = NewObject<UMcTerrainRegionComponent>(&Input.Owner);
            if (Input.bOptimizeNearBridge) Region->EnableOptimizedPipeline();
            Region->SetupAttachment(Input.Root);
            if (bHiddenForSpace)
            {
                Region->SetVisibility(false);
            }
            const int32 Blocks = Input.RegionWidth * 16;
            Region->SetRelativeLocation(BridgeWire::ToUnreal(Pair.Key.X * Blocks, Input.MinY, Pair.Key.Y * Blocks) * BridgeWire::BlockSize);
            for (int32 Layer = 0; Layer < McTerrain::LayerCount; ++Layer)
            {
                Region->SetMaterial(Layer, Input.Materials[Layer]);
            }
            Input.ApplyCreationQuality(*Region);
            Regions.Add(Pair.Key, Region);
        }
        LoadedSections -= Region->GetSectionCount();
        const bool bInvalidateShadow = Region->UpdateSections(MoveTemp(Pair.Value), RenderUploads);
        LoadedSections += Region->GetSectionCount();
        RegionCommits.Add({Pair.Key, Region, bInvalidateShadow});
    }
    CSV_CUSTOM_STAT(NearBridge, TerrainRegionsUploaded, RenderUploads.Num(), ECsvCustomStatOp::Set);
    if (!RenderUploads.IsEmpty())
    {
        ENQUEUE_RENDER_COMMAND(UploadMinecraftTerrainFrame)(
            [Uploads = MoveTemp(RenderUploads), bTrace, SubmitFrame](FRHICommandListImmediate& RHICmdList) mutable
            {
                TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_UploadTerrainFrameRT);
                for (auto& Upload : Uploads) Upload(RHICmdList);
                UE_CLOG(bTrace, LogTemp, Display, TEXT("Terrain render upload frame=%llu regions=%d."), SubmitFrame, Uploads.Num());
            });
    }
    int32 MarkedTerrainTransforms = 0;
    for (const FRegionCommit& Commit : RegionCommits)
    {
        UMcTerrainRegionComponent* Region = Commit.Region;
        if (Region->GetSectionCount() == 0)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_DestroyTerrainRegion);
            Region->DestroyComponent();
            Regions.Remove(Commit.Key);
        }
        else if (!Region->IsRegistered())
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_RegisterTerrainRegion);
            Region->RegisterComponent();
        }
        else if (Commit.bInvalidateShadow)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_InvalidateTerrainTransform);
            Region->MarkRenderTransformDirty();
            ++MarkedTerrainTransforms;
        }
    }
    CSV_CUSTOM_STAT(NearBridge, TerrainTransformsMarked, MarkedTerrainTransforms, ECsvCustomStatOp::Set);
}
