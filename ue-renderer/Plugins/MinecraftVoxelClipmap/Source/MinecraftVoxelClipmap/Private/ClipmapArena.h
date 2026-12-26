#pragma once

#include "ClipmapPackedData.h"
#include "ClipmapVertexFactory.h"
#include "VoxelClipmapActor.h"

namespace MinecraftVoxelClipmap
{
inline constexpr uint32 ClipmapArenaPageBytes = 4096;
inline constexpr uint32 ClipmapExternalArenaGeometryAlignment = 256;
inline constexpr uint32 ClipmapStagingSlotBytes = 4 * 1024 * 1024;
inline constexpr int32 ClipmapStagingSlots = 3;
inline constexpr uint32 ClipmapStagingBytes = ClipmapStagingSlotBytes * ClipmapStagingSlots;

struct FClipmapArenaRange
{
    uint32 Start = 0;
    uint32 Size = 0;
};

class FClipmapArenaFreeList
{
public:
    explicit FClipmapArenaFreeList(uint32 InCapacity);

    bool Allocate(uint32 Size, FClipmapArenaRange& Out);
    void Free(FClipmapArenaRange Range);
    uint32 GetCapacity() const { return Capacity; }
    uint32 GetFreeSize() const { return FreeSize; }
    uint32 GetLargestFree() const;

private:
    TArray<FClipmapArenaRange> Ranges;
    uint32 Capacity;
    uint32 FreeSize;
    mutable uint32 LargestFreeUpperBound;
    mutable bool bLargestFreeNeedsScan = false;
};

struct FClipmapArenaSlab;

struct FClipmapArenaAllocation
{
    FClipmapArenaSlab* Slab = nullptr;
    FClipmapArenaRange QuadBytes;
    FClipmapArenaRange BrickIndices;
};

struct FClipmapArenaUpload
{
    FClipmapArenaAllocation Allocation;
    TArray<FPackedClipmapQuad> Quads;
    TArray<uint32> BlockLightWords;
    TArray<FPackedClipmapBrickGpu, TInlineAllocator<18>> Bricks;

    explicit FClipmapArenaUpload(const FClipmapArenaAllocation& InAllocation, FPackedTileMesh&& Mesh);
};

class FClipmapArena final : public TSharedFromThis<FClipmapArena, ESPMode::ThreadSafe>
{
public:
    enum class EGeometryLayout : uint8 { Builtin, ExternalLod };
    enum class ERetirementSource : uint8 { Unpublished, Published };
    struct FFreeGeometry
    {
        int64 Bytes = 0;
        uint32 LargestRangeBytes = 0;
    };

    using FPtr = TSharedPtr<FClipmapArena, ESPMode::ThreadSafe>;
    static FPtr Create(int64 BudgetBytes, int32 SubBrickLimit, ERHIFeatureLevel::Type FeatureLevel,
        EGeometryLayout Layout = EGeometryLayout::Builtin);
    ~FClipmapArena();

    // All allocator mutation happens on the game thread. Submitted ranges must retire
    // after detaching every proxy that can draw them. Unsubmitted ranges can free at once.
    bool Matches(int64 Budget, int32 Limit, EGeometryLayout Layout = EGeometryLayout::Builtin) const;
    int64 GetAlignedGeometryBytes(const FPackedTileMesh& Mesh) const;
    bool Allocate(const FPackedTileMesh& Mesh, FClipmapArenaAllocation& Out);
    void FreeUnsubmitted(const FClipmapArenaAllocation& Allocation);
    void Retire(TArray<FClipmapArenaAllocation>&& Allocations, ERetirementSource Source = ERetirementSource::Unpublished);
    // Returns true when a published range becomes reusable after its GPU fence.
    bool Pump();

    int32 FindAvailableStagingSlot(uint32 PendingReceipts = 0) const;
    bool IsStagingSlotComplete(int32 Slot) const { return Staging[Slot].Bytes.Load() == 0; }
    void QueueUploads(int32 Slot, TArray<FClipmapArenaUpload>&& Uploads, uint32 Bytes);
    int64 GetSharedGeometryBytes() const;
    int64 GetUsedBytes() const;
    int64 GetReservedBytes() const;
    FFreeGeometry GetFreeGeometry() const;
    uint32 GetLargestAllocatableGeometryBytes() const;
    uint32 GetLargestFreeBrickCount() const { return BrickRanges.GetLargestFree(); }
    int32 GetRetiringTiles() const;
    int64 GetOutstandingStagingBytes() const;
    int64 GetQueuedCpuBytes() const;
    int64 GetPeakStagingBytes() const { return PeakStagingBytes; }
    double GetFragmentation() const;

    FClipmapQuadDraw GetDrawData(const FClipmapArenaAllocation& Allocation, FIntVector Origin, int32 LocalBrick) const;
    void UpdateRing0FaceLut(TArray<FClipmapRing0FaceLutGpu> Entries);
    void UpdateMaterialLut(TConstArrayView<MinecraftAnvil::FCanonicalBlockVisualProps> DynamicProps);
    const FIndexBuffer& GetIndexBuffer() const { return IndexBuffer; }
    const FClipmapQuadVertexFactory& GetVertexFactory() const { return VertexFactory; }

private:
    FClipmapArena(int64 InBudget, int32 InSubBrickLimit, uint32 MetadataCapacity, ERHIFeatureLevel::Type FeatureLevel,
        EGeometryLayout InLayout);
    uint32 GetUnreservedSlabBytes() const;
    FClipmapArenaSlab* AddSlab(uint32 NeededBytes);
    void InitResources(FRHICommandListImmediate& RHICmdList);
    void ReleaseResources();
    void CopyUploads(FRHICommandListImmediate& RHICmdList, int32 Slot,
        const TArray<FClipmapArenaUpload>& Uploads, uint32 Bytes);
    void UploadRing0FaceLut_RenderThread(FRHICommandListImmediate& RHICmdList,
        const TArray<FClipmapRing0FaceLutGpu>& Entries);
    void PollFences_RenderThread();

    struct FStagingSlot
    {
        FGPUFenceRHIRef Fence; // Render thread only.
        TAtomic<uint32> Bytes{0}; // Includes queued uploads before the fence is written.
        TAtomic<int64> QueuedCpuBytes{0};
    };

    struct FRetirement
    {
        TAtomic<bool> bComplete{false};
        FGPUFenceRHIRef Fence; // Render thread only.
    };

    struct FRetiredRanges
    {
        TArray<FClipmapArenaAllocation> Allocations;
        TSharedRef<FRetirement, ESPMode::ThreadSafe> Signal;
        ERetirementSource Source;
    };

    const int64 BudgetBytes;
    const int32 SubBrickLimit;
    const EGeometryLayout GeometryLayout;
    FClipmapArenaFreeList BrickRanges;
    TArray<TUniquePtr<FClipmapArenaSlab>> Slabs;
    int64 SlabBytes = 0;
    int64 PeakStagingBytes = 0;
    int32 StagingCursor = 0;
    FStagingSlot Staging[ClipmapStagingSlots];
    TArray<FRetiredRanges> Retired; // Game thread only.
    TArray<TSharedRef<FRetirement, ESPMode::ThreadSafe>> RetireFences; // Render thread only.
    TAtomic<bool> bPollQueued{false};

    FBufferRHIRef StagingBuffer, BrickBuffer, MaterialBuffer, Ring0FaceLutBuffer;
    FShaderResourceViewRHIRef BrickView, MaterialView, Ring0FaceLutView;
    FIndexBuffer IndexBuffer;
    FClipmapQuadVertexFactory VertexFactory;
};

#if WITH_DEV_AUTOMATION_TESTS
int32 GetLivePackedArenaResources();
#endif
}
