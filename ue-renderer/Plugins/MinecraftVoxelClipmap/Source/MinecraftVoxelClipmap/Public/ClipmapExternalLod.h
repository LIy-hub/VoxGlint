#pragma once

#include "CoreMinimal.h"
#include "Containers/StaticArray.h"
#include "Templates/PimplPtr.h"

namespace MinecraftAnvil { class FDynamicMaterialRegistry; }

namespace MinecraftVoxelClipmap
{
enum class EExternalLodSource : uint8 { Builtin, Voxy, DistantHorizons };

inline constexpr uint32 ExternalLodShmMagic = 0x444F4C56;
inline constexpr uint32 ExternalLodShmVersion = 1;
inline constexpr uint32 ExternalLodHeaderBytes = 256;
inline constexpr uint32 ExternalLodSlotBytes = 1'114'112;
inline constexpr uint32 ExternalLodSlotCount = 16;
inline constexpr uint32 ExternalLodMappingBytes = ExternalLodHeaderBytes + ExternalLodSlotCount * ExternalLodSlotBytes;
inline constexpr uint32 ExternalLodRecordHeaderBytes = 48;
inline constexpr int32 ExternalLodDetailCount = 24;
inline constexpr uint64 ExternalLodMapped = 1ull;
inline constexpr uint64 ExternalLodMemoryPressure = 1ull << 3;
inline constexpr uint64 ExternalLodStreamError = 1ull << 31;

struct FExternalLodWorld
{
    FString Dimension;
    uint32 Serial = 0;
    int32 MinY = 0;
    int32 Height = 0;

    bool operator==(const FExternalLodWorld&) const = default;
};

struct FExternalLodConfig
{
    FExternalLodWorld World;
    uint32 Epoch = 0;
    EExternalLodSource Source = EExternalLodSource::Builtin;
    int32 Radius = 0;
    bool bFluidCorners = false;
    bool bVoxyModels = false;
};

enum class EExternalLodCoverageState : uint8 { Unavailable, AwaitingPublication, Measuring, Measured, InvalidInput, CapacityExceeded };

enum class EExternalLodStagingStop : uint8
{
    None, RawPageCapacity, TransactionCpuCapacity, SharedCpuStaging, BootstrapCpuCapacity, ArenaCapacity,
    MaterialsChanged, ConsumerCancelled, VoxyTextureStaging, VoxyModelCatalogCapacity
};

struct FExternalLodCoverageBand
{
    int64 RequiredColumns = 0, RequiredVolume = 0;
    int64 NativeFullHeightColumns = 0, NativeVolume = 0;
    int64 FullHeightColumns = 0, KnownVolume = 0;
    int64 FullHeightColumnsAtDetail = 0, KnownVolumeAtDetail = 0;
    TOptional<FIntVector> FirstMissing, FirstTooCoarse;
    bool operator==(const FExternalLodCoverageBand&) const = default;
};

struct FExternalLodCoverageStatus
{
    EExternalLodCoverageState State = EExternalLodCoverageState::Unavailable;
    uint32 WorldSerial = 0, Epoch = 0, RenderFrame = 0;
    uint64 PageRevision = 0, Publication = 0, AppliedPublication = 0, NearMaskRevision = 0;
    FIntPoint CenterBlock = FIntPoint::ZeroValue;
    int32 RadiusChunks = 0, MaxVoxel = 0, PageCount = 0;
    FExternalLodCoverageBand RequestedSquare, CircleTo256, CircleBeyond256;
    bool operator==(const FExternalLodCoverageStatus&) const = default;
};

struct FExternalLodPageUsage
{
    int64 Bytes = 0;
    int32 Pages = 0;
    bool operator==(const FExternalLodPageUsage&) const = default;
};

struct FExternalLodStatus
{
    EExternalLodSource Source = EExternalLodSource::Builtin;
    EExternalLodSource CommittedSource = EExternalLodSource::Builtin;
    EExternalLodSource PublishedOwnershipSource = EExternalLodSource::Builtin;
    uint32 WorldSerial = 0, Epoch = 0, CommittedEpoch = 0;
    uint32 BootstrapEpoch = 0, DrawablePublicationEpoch = 0, DrawablePublicationRenderFrame = 0, PublishedOwnershipEpoch = 0;
    uint64 Revision = 0, AppliedRevision = 0;
    uint64 BootstrapRevision = 0, DrawablePublicationRevision = 0;
    int64 ReceivedBytes = 0, ConsumedRecords = 0, RejectedRecords = 0, StaleRecords = 0;
    int64 PublishedRecords = 0, QueueDepth = 0, FullQueuePolls = 0;
    int64 MeshPagesBuilt = 0, MeshBatches = 0, CoalescedBatches = 0, CoalescedRecords = 0, CoalesceStagingRetries = 0;
    int64 DuplicatePages = 0;
    int64 PageBytes = 0, MeshStagingBytes = 0, ArenaBytes = 0, UploadBytes = 0;
    int64 ArenaBudgetBytes = 0, ArenaReservedBytes = 0;
    // The raw working set also includes material waits, queued mutations and transaction undo pages.
    int64 RawPageBudgetBytes = 0, RawPageBytes = 0, PeakRawPageBytes = 0;
    TStaticArray<FExternalLodPageUsage, ExternalLodDetailCount> PageStoreByDetail;
    int64 VoxyAtlasBytes = 0, VoxyAtlasUploadBytes = 0;
    int32 VoxyModelsUploaded = 0;
    bool bVoxyAtlasError = false;
    int64 PendingMaterialBytes = 0;
    int64 PendingVoxyTextureBytes = 0;
    int64 QueuedPageBytes = 0, StagingCapacityFailures = 0, StagingRollbacks = 0;
    int64 StagingRequiredBytes = 0, StagingAvailableBytes = 0;
    int64 CoveredSamples = 0, EmptySamples = 0, MissingSamples = 0;
    int64 WaterSpans = 0, WaterbedSpans = 0, WaterQuads = 0, SolidQuads = 0;
    int64 SlopedWaterQuads = 0;
    int64 UnresolvedBlocks = 0, UnresolvedBiomes = 0;
    int32 Pages = 0, ResidentPages = 0, MaskedPages = 0, PendingPages = 0;
    int32 SuppressedDhPages = 0;
    int32 QueuedPageChanges = 0, BlockedPageChanges = 0, StagingDependencyPages = 0;
    int32 StagingPagesRemaining = 0, UploadFencesPending = 0;
    int32 BootstrapWaitingForDrawable = 0;
    int32 WaitingMaterialPages = 0, UnavailableMaterialPages = 0;
    int32 WaitingVoxyModelPages = 0, UnavailableVoxyModelPages = 0;
    int32 VoxyModels = 0, VoxyTexturesReady = 0;
    int32 SolidBatches = 0, WaterBatches = 0;
    double DecodeMs = 0.0, MeshMs = 0.0, FirstGpuCommitMs = 0.0;
    bool bMapped = false, bStreamError = false, bMemoryPressure = false;
    EExternalLodStagingStop StagingStop = EExternalLodStagingStop::None;
    FExternalLodCoverageStatus Coverage;
    bool operator==(const FExternalLodStatus&) const = default;
};

struct FExternalLodRenderBatch;
struct FExternalLodVoxyModelUploads;

// Independent contiguous ranges for one mesh piece in the shared GPU arena.
struct FExternalLodArenaSpace
{
    uint32 GeometryBytes = 0, BrickCount = 0;

    bool CanFit(const FExternalLodArenaSpace& Required) const
    {
        return Required.GeometryBytes && Required.BrickCount
            && GeometryBytes >= Required.GeometryBytes && BrickCount >= Required.BrickCount;
    }

    bool operator==(const FExternalLodArenaSpace&) const = default;
};

// The reader exclusively owns the mapping and decoded pages on a worker. Game-thread calls
// publish inputs or consume completed batches without waiting for the worker or the GPU.
class MINECRAFTVOXELCLIPMAP_API FExternalLodStream final : public TSharedFromThis<FExternalLodStream, ESPMode::ThreadSafe>
{
public:
    FExternalLodStream(FGuid Mapping, uint64 SessionNonce, bool bAllowVoxyModels = false);
    ~FExternalLodStream();

    void Pump(const FExternalLodWorld& World, const FVector& CameraPosition, const FQuat& CameraOrientation,
        TSharedPtr<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe> Materials,
        TConstArrayView<FIntPoint> InvalidatedMaterials = {});
    void PublishCommit(uint32 WorldSerial, uint32 Epoch, EExternalLodSource Source);
    void ReportArenaPressure(const FExternalLodConfig& Target, bool bBlocked);
    void ReportArenaSpaceFreed(uint32 WorldSerial, uint32 Epoch, EExternalLodSource Source, uint64 ReleaseSequence,
        FExternalLodArenaSpace Available);
    FExternalLodStatus GetStatus() const;
    FExternalLodConfig GetConfig() const;
    TSharedPtr<FExternalLodRenderBatch, ESPMode::ThreadSafe> TakeReady();
    TSharedPtr<FExternalLodVoxyModelUploads, ESPMode::ThreadSafe> TakeVoxyModelUploads();
    void ReportVoxyModelTexturesUploaded(const FExternalLodVoxyModelUploads& Uploads);
    void Stop();

#if WITH_DEV_AUTOMATION_TESTS
    void SetStagingLimitForTest(int64 Bytes);
    void SetPageStorageLimitForTest(int64 Bytes);
    void SetVoxyTextureStagingLimitForTest(int64 Bytes);
#endif

private:
    struct FState;
    TPimplPtr<FState> State;
};

MINECRAFTVOXELCLIPMAP_API const TCHAR* ExternalLodSourceName(EExternalLodSource Source);
MINECRAFTVOXELCLIPMAP_API const TCHAR* ExternalLodStagingStopName(EExternalLodStagingStop Reason);
}
