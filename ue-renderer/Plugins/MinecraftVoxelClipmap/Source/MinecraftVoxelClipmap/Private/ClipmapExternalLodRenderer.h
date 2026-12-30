#pragma once

#include "Async/Future.h"
#include "ClipmapExternalLodData.h"
#include "ClipmapExternalLodCoverageRuntime.h"
#include "ClipmapRingComponent.h"
#include "ClipmapSunOcclusion.h"
#include "ClipmapVoxyAtlas.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "UObject/StrongObjectPtr.h"

class AVoxelClipmapActor;
struct FStreamableHandle;

namespace MinecraftVoxelClipmap
{
// Uses the same fenced arena and stream slot publication as the built-in scheduler.
// The upstream page keys are kept independent of Anvil's resampled brick keys.
class FExternalLodRenderer
{
public:
    void Tick(AVoxelClipmapActor& Owner, FExternalLodStream& Stream, UMaterialInterface& Terrain, UMaterialInterface& Water,
        FIntPoint CameraChunk, int64 ArenaLimit, int32 UploadKiBPerFrame, int32 PagesPerFrame,
        const TMap<FIntPoint, uint32>& LoadedSections, TConstArrayView<FClipmapRing0FaceLutGpu> FaceLut);
    void RefreshMask(const TMap<FIntPoint, uint32>& LoadedSections, const FIntRect& Affected, int32 MinY);
    void UpdateCoverage(const FExternalLodConfig& Target, FIntPoint LayoutCenter, int32 MaxVoxel,
        bool bNearMaskReady, uint64 NearMaskRevision, const FIntRect& NearMaskBounds,
        const TMap<FIntPoint, uint32>& LoadedSections);
    void Reset();
    void SetFaceLut(TConstArrayView<FClipmapRing0FaceLutGpu> FaceLut);
    FExternalLodStatus GetStatus() const;
    const FExternalLodConfig& GetCommittedConfig() const { return Committed; }
    TArray<UMaterialInstanceDynamic*, TInlineAllocator<4>> GetVoxyMaterials() const;
    uint64 GetSunRevision() const { return Status.AppliedRevision; }
    void GatherSunTiles(FClipmapSunOcclusion::FTiles& Out) const;
    FClipmapVoxyWaterField::FPtr UpdateVoxyWaterEdge(FIntPoint LayoutCenter);
    void InvalidateVoxyWaterEdge() { bWaterEdgeDirty = true; }

private:
    struct FResidentPage
    {
        FClipmapSunTile::FPtr SunTile;
        FClipmapVoxySurfaceTile::FPtr VoxySurface;
        TArray<FClipmapArenaAllocation, TInlineAllocator<1>> Allocations;
        FClipmapRingGeometry Geometry;
        FIntPoint Slot = FIntPoint::ZeroValue;
        int32 SolidFaces = 0, WaterFaces = 0, SlopedWaterFaces = 0;
        int64 UnresolvedBlocks = 0, UnresolvedBiomes = 0;
        bool bMasked = false;
    };

    struct FVoxyMaterials
    {
        TStrongObjectPtr<UMaterialInstanceDynamic> Masked, Translucent;
    };

    struct FVoxyAtlasState
    {
        uint32 WorldSerial = 0, Epoch = 0;
        TStrongObjectPtr<UClipmapVoxyAtlas> Texture;
        FVoxyMaterials Materials;
        TSharedPtr<FStreamableHandle> MaterialLoad;
        TSharedPtr<FExternalLodVoxyModelUploads, ESPMode::ThreadSafe> Upload;
        TSharedPtr<FClipmapVoxyAtlasReceipt, ESPMode::ThreadSafe> Receipt;
        int32 NextTexture = 0;
        TBitArray<> Installed{false, 65536};
        bool bMaterialsReady = false;
    };

    uint32 PumpVoxyAtlas(AVoxelClipmapActor& Owner, FExternalLodStream& Stream, UMaterialInterface& Terrain,
        const FExternalLodConfig& Target, uint32 UploadBudget);
    void FailVoxyAtlas(const TCHAR* Reason);
    void CancelPending();
    void DeferBootstrap();
    void PublishBootstrap(AVoxelClipmapActor& Owner, UMaterialInterface& Terrain, UMaterialInterface& Water, FIntPoint CameraChunk,
        int32 DrawablePage, const TMap<FIntPoint, uint32>& LoadedSections);
    void Commit(const TMap<FIntPoint, uint32>& LoadedSections);
    static int32 FindDrawablePage(const FExternalLodRenderBatch& Candidate, FIntPoint CameraChunk,
        const TMap<FIntPoint, uint32>& LoadedSections);
    void RemoveActive();
    static void Append(const FExternalLodKey& Key, const FPackedTileMesh& Mesh, const FClipmapArenaAllocation& Allocation,
        FResidentPage& Page, bool bDh);

    FExternalLodStatus Status;
    FExternalLodConfig Committed;
    FExternalLodCoverageRuntime Coverage;
    TUniquePtr<FVoxyAtlasState> VoxyAtlas;
    FVoxyMaterials ActiveVoxyMaterials;
    TStrongObjectPtr<UClipmapVoxyAtlas> ActiveVoxyTexture;
    FClipmapArena::FPtr ActiveArena, PendingArena;
    TWeakObjectPtr<UClipmapRingComponent> Ring;
    TWeakObjectPtr<UClipmapRingComponent> BootstrapRing;
    TSharedPtr<FStreamSlotReceipt, ESPMode::ThreadSafe> BootstrapReceipt;
    TMap<FExternalLodKey, FResidentPage> Residents;
    TFuture<FClipmapVoxyWaterField::FPtr> WaterEdgeWorker;
    FIntPoint WaterEdgeCenter = FIntPoint::ZeroValue;
    double NextWaterEdgeAt = 0.0;
    uint64 WaterLayout = 0, PendingWaterLayout = 0;
    bool bWaterEdgeDirty = true;
    TArray<FResidentPage> Preparing;
    TSharedPtr<FExternalLodRenderBatch, ESPMode::ThreadSafe> DeferredBootstrap;
    TSharedPtr<FExternalLodRenderBatch, ESPMode::ThreadSafe> Batch;
    // GT batch progress; GPU completion remains owned by FClipmapArena.
    class FUploadProgress
    {
    public:
        int32 Page() const { return NextPage; }
        int32 Piece() const { return NextPiece; }
        void AdvancePage() { ++NextPage; NextPiece = 0; }
        void AdvancePiece() { ++NextPiece; }
        bool RecordAllocationFailure() { return ++ArenaFailedFrames >= 8; }
        void RecordAllocationSuccess() { ArenaFailedFrames = 0; }
        void RefreshFences(FClipmapArena& Arena)
        {
            for (int32 Slot = 0; Slot < ClipmapStagingSlots; ++Slot)
                if ((PendingFences & (1u << Slot)) && Arena.IsStagingSlotComplete(Slot)) PendingFences &= ~(1u << Slot);
        }
        int32 FindSlot(FClipmapArena& Arena) const { return Arena.FindAvailableStagingSlot(PendingFences); }
        void RecordQueued(int32 Slot) { PendingFences |= 1u << Slot; }
        bool IsComplete(int32 PageCount) const { return NextPage == PageCount && !PendingFences; }
        uint32 FenceCount() const { return FMath::CountBits(PendingFences); }
        void ResetAfterCommit() { NextPage = NextPiece = 0; ArenaFailedFrames = 0; }
        void ResetAfterCancel() { PendingFences = 0; ResetAfterCommit(); }
    private:
        int32 NextPage = 0, NextPiece = 0, ArenaFailedFrames = 0;
        uint32 PendingFences = 0;
    };

    // Release sequence belongs to the committed layout, not the pending batch.
    class FArenaReleaseReceipt
    {
    public:
        void Enable() { bReport = true; }
        bool IsEnabled() const { return bReport; }
        uint64 Advance() { return ++Sequence; }
        uint64 Current() const { return Sequence; }
        void Reset() { bReport = false; Sequence = 0; }
    private:
        uint64 Sequence = 0;
        bool bReport = false;
    };

    FUploadProgress UploadProgress;
    FArenaReleaseReceipt ArenaRelease;
    int32 NextSlotId = 0, BootstrapSlots = 0;
    bool bRetestBootstrapMask = false, bOwnerWasHidden = false;
};
}
