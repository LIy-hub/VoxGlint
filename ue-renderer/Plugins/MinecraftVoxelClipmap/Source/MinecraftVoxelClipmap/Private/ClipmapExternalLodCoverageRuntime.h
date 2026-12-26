#pragma once

#include "ClipmapExternalLodCoverage.h"
#include "ClipmapExternalLodData.h"
#include "Tasks/Task.h"

namespace MinecraftVoxelClipmap
{
struct FExternalLodCoveragePageSnapshot
{
    FExternalLodKey Key;
    uint16 Height = 0;
    uint8 Edge = 0;
    uint8 WordCount = 0;
    uint64 InlineKnown = 0;
    TUniquePtr<uint64[]> ExtraKnown;

    FExternalLodCoveragePage View() const
    {
        return {Key.Origin, Height, Key.Detail, Edge, {ExtraKnown ? ExtraKnown.Get() : &InlineKnown, WordCount}};
    }
};

using FExternalLodCoveragePagePtr = TSharedPtr<const FExternalLodCoveragePageSnapshot, ESPMode::ThreadSafe>;
FExternalLodCoveragePagePtr MakeExternalLodCoverageSnapshot(const FExternalLodPage& Page);

// Immutable inputs for one query from the acknowledged renderer publication.
struct FExternalLodCoverageSnapshot
{
    static constexpr int32 PageLimit = 131'072;
    static constexpr int32 NearChunkLimit = 65'536;

    bool Capture(const TMap<FExternalLodKey, FExternalLodCoveragePagePtr>& Ledger, const FIntRect& RequestedSquare,
        const FIntRect& NearMaskBounds, const TMap<FIntPoint, uint32>& NearSections);

    TArray<FExternalLodCoveragePagePtr> Pages;
    TMap<FIntPoint, uint32> Near;
};

struct FStreamSlotReceipt;

// The game thread owns publication and job keys. Worker inputs own their page and mask
// snapshots, so no queued render or worker callback needs to dereference an actor.
class FExternalLodCoverageRuntime
{
public:
    void ResetLayout();
    void ApplyPage(const FExternalLodKey& Key, FExternalLodCoveragePagePtr Page);
    void Advance(const FExternalLodConfig& Target, const FExternalLodConfig& Committed, uint64 PageRevision,
        FIntPoint CenterBlock, int32 MaxVoxel, bool bNearMaskReady, uint64 NearMaskRevision,
        const FIntRect& NearMaskBounds, const TMap<FIntPoint, uint32>& NearSections);
    const FExternalLodCoverageStatus& GetStatus() const { return Status; }

private:
    struct FQueryKey
    {
        uint32 WorldSerial, Epoch;
        EExternalLodSource Source;
        uint64 PageRevision, Publication, NearMaskRevision;
        FIntPoint CenterBlock;
        int32 RadiusChunks, MaxVoxel, MinY, Height;
        bool operator==(const FQueryKey&) const = default;
    };

    using FWorkerResult = TPair<FQueryKey, FExternalLodCoverageStatus>;
    TMap<FExternalLodKey, FExternalLodCoveragePagePtr> Ledger;
    TSharedPtr<FStreamSlotReceipt, ESPMode::ThreadSafe> Receipt;
    UE::Tasks::TTask<FWorkerResult> Worker;
    TOptional<FQueryKey> Accepted;
    FExternalLodCoverageStatus Status;
    uint64 NextPublication = 0, IssuedNearMask = 0;
    double NextMeasureAt = 0.0;
    bool bPublicationDirty = true;
    bool bLoggedLargeSnapshot = false;
};
}
