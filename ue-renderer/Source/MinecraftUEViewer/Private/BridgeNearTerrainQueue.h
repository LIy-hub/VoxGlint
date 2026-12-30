#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "BridgePerfCommand.h"
#include "BridgeWire.h"
#include "McTerrainRegionComponent.h"
#include "Templates/Function.h"

namespace BridgeNearTerrain
{
    struct FPendingSection
    {
        uint64 Token;
        uint32 Offset;
        int32 MeshBytes;
        int32 LightBytes;
        bool bUrgent;
        double ReceivedAt;
        TArray<uint8> OwnedPayload;
        FBridgePerfCommand::FStamp CaptureStamp{};
    };

    struct FDecodedTerrainSection
    {
        McTerrain::FSectionData Geometry;
        TArray<BridgeWire::FSectionLight> Lights;
        bool bLightsValid = true;
        uint64 DecodeStart = 0;
        uint64 DecodeEnd = 0;
    };

    struct FSectionDecodeJob
    {
        FIntVector Section;
        uint64 Revision;
        uint64 Token;
        int32 PayloadBytes;
        bool bUrgent;
        double ReceivedAt;
        FBridgePerfCommand::FStamp CaptureStamp;
        TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Cancelled;
        TFuture<FDecodedTerrainSection> Result;
    };

    struct FStagedTerrainSection
    {
        McTerrain::FSectionData Data;
        TArray<BridgeWire::FSectionLight> Lights;
        uint64 Token;
        double ReceivedAt;
        bool bUrgent;
        int32 PayloadBytes;
        FBridgePerfCommand::FStamp CaptureStamp;
    };

    struct FTerrainEditBatch
    {
        TSet<FIntVector> Members;
        TMap<FIntVector, FStagedTerrainSection> Staged;
        double StartedAt = 0.0;
        double LastProgressAt = 0.0;
    };

    struct FSectionEdit
    {
        uint64 ExpectedBatch;
        uint64 CommitBatch;
    };

    // GT-owned near-terrain queue. Contains CPU data and future handles only.
    // No mapping or UObject ownership; the viewer still validates descriptors,
    // makes detached worker data, supplies release callbacks and publishes meshes.
    // Short synchronous const borrows are invalid after queue mutation.
    class FQueue final
    {
    public:
        static constexpr double EditIdleTimeout = 0.200;
        static constexpr double EditMaxWait = 2.0;
        static constexpr int64 MaxOwnedBytes = 24 * 1024 * 1024;

        bool CanReceiveLease(uint32 Offset, uint32 BodyBytes, int32 MaxLeases) const;
        bool CanDetach(uint32 Bytes, int32 MaxLeases) const;
        void DetachPayload(FPendingSection& Pending, const uint8* Data, uint32 Bytes);
        TArray<uint8> MoveDetachedPayload(const FIntVector& Section);
        const TMap<FIntVector, FPendingSection>& PendingView() const { return PendingSections; }
        const FPendingSection& PendingForDispatch(const FIntVector& Section) const { return PendingSections.FindChecked(Section); }
        const FPendingSection* FindPending(const FIntVector& Section) const { return PendingSections.Find(Section); }
        void AddPending(const FIntVector& Section, FPendingSection Pending) { PendingSections.Add(Section, MoveTemp(Pending)); }
        bool HasPending(const FIntVector& Section) const { return PendingSections.Contains(Section); }
        int32 PendingCount() const { return PendingSections.Num(); }
        int64 GetOwnedBytes() const { return OwnedTerrainBytes; }

        uint64 NextRevision() { return ++NextDecodeRevision; }
        void MarkDispatched(const FIntVector& Section, uint64 Revision);
        void AddJob(FSectionDecodeJob Job) { DecodeJobs.Add(MoveTemp(Job)); }
        const TArray<FSectionDecodeJob>& JobsView() const { return DecodeJobs; }
        const FSectionDecodeJob& JobForHarvest(int32 Index) const { return DecodeJobs[Index]; }
        // GT-only admission: a ready stale job never consumes its future.
        // The replacement invalidates only this job's matching revision.
        enum class EHarvestAdmission : uint8 { Waiting, Stale, Current };
        EHarvestAdmission ClassifyForHarvest(int32 Index);
        // Revalidate the existing latest-wins predicate at the actual consume
        // boundary, including in Shipping. False leaves the future untouched.
        bool TryConsumeForHarvest(int32 Index, FDecodedTerrainSection& Out);
        void RemoveJob(int32 Index) { DecodeJobs.RemoveAtSwap(Index, EAllowShrinking::No); }
        bool HasJobs() const { return !DecodeJobs.IsEmpty(); }
        int32 JobCount() const { return DecodeJobs.Num(); }
        bool HasDecoding(const FIntVector& Section) const { return DecodingSections.Contains(Section); }
        bool IsCurrent(const FIntVector& Section, uint64 Revision) const;

        // Callbacks are immediate and may report or enqueue a release, but must
        // never reenter this owner. Only an attached descriptor needs a return.
        void CancelSection(const FIntVector& Section,
            TFunctionRef<void(const FBridgePerfCommand::FStamp&, uint64)> Mark,
            TFunctionRef<void(uint64)> Release);

        // Cancel all jobs without consuming futures or returning detached bodies.
        // Keep current revision map/remove queue until original reset phase.
        void ClearPending(TFunctionRef<void(uint64)> Release);
        void ClearActiveAndRemovals();
        void AddRemoval(const FIntVector& Section) { PendingRemoval.Add(Section); }
        void RemoveRemoval(const FIntVector& Section) { PendingRemoval.Remove(Section); }
        int32 RemovalCount() const { return PendingRemoval.Num(); }
        // Existing budget/selection logic remains in caller; visitor chooses which
        // entries to remove. Stop/Keep/Take preserve TSet iterator order.
        enum class ERemovalVisit : uint8 { Stop, Keep, Take };
        void VisitRemovals(TFunctionRef<ERemovalVisit(const FIntVector&)> Visit);
        FIntVector TakeFirstRemoval();


        bool IsNewManifest(uint64 Id) const { return Id > LastTerrainEditBatch; }
        bool IsKnownManifest(uint64 Id) const { return Id != 0 && Id <= LastTerrainEditBatch; }
        const FSectionEdit* FindEdit(const FIntVector& Section) const { return SectionEdits.Find(Section); }
        bool HasEdit(const FIntVector& Section) const { return SectionEdits.Contains(Section); }
        int32 BatchCount() const { return TerrainEditBatches.Num(); }
        bool HasReadyEditGroup() const;

        // Preserve old sibling members, invalidate only overlap, and preserve
        // trace callback ordering relative to cancel and insertion. Cancel may
        // synchronously cancel pending/decode entries (not edit map mutation).
        void MergeManifest(uint64 Id, const TSet<FIntVector>& Members, const TSet<uint64>& MergeBatches,
            TFunctionRef<void(const FIntVector&)> Cancel,
            TFunctionRef<void(const FStagedTerrainSection&)> MarkSuperseded,
            TFunctionRef<void(int32)> MarkBegin);
        void ReplaceEdit(const FIntVector& Section, uint64 BatchId,
            TFunctionRef<void(const FStagedTerrainSection&)> MarkSuperseded);
        void DropEdit(const FIntVector& Section,
            TFunctionRef<void(const FStagedTerrainSection&, uint64)> MarkDropped);
        void StageEdit(const FIntVector& Section, uint64 CommitBatch, FStagedTerrainSection Staged,
            TFunctionRef<void(int32, int32)> MarkStaged);
        void RemoveEdit(const FIntVector& Section) { SectionEdits.Remove(Section); }

        // Complete or time out according to the same owner clock; caller
        // retains commit budget, trace and GPU submission. Only accepted
        // groups settle, and late versions stay valid until their next edit.
        // Commit may remove queued removals, but must not mutate edit maps.
        void VisitReadyBatches(TFunctionRef<bool(uint64, const FTerrainEditBatch&, bool, double)> Admit,
            TFunctionRef<void(const FIntVector&, FStagedTerrainSection&&, uint64)> Commit);

        void AdvanceEditClock(double TickAt);
        void SetEditClockPaused(bool bPaused) { bTerrainEditClockPaused = bPaused; }
        double GetEditClock() const { return TerrainEditClock; }
        int32 GetPendingSectionCount() const;
        bool ShouldLateHarvest(double FrameStart) const;
        int32 GetConsecutiveUrgentCommits() const { return ConsecutiveUrgentCommits; }
        void RecordCommit(bool bUrgent)
        {
            ConsecutiveUrgentCommits = bUrgent ? FMath::Min(ConsecutiveUrgentCommits + 1, 3) : 0;
        }

    private:
        // Preserve original declaration/destruction order for jobs and maps.
        TMap<FIntVector, FPendingSection> PendingSections;
        int64 OwnedTerrainBytes = 0;
        TSet<FIntVector> PendingRemoval;
        TArray<FSectionDecodeJob> DecodeJobs;
        TMap<FIntVector, uint64> DecodingSections;
        TMap<uint64, FTerrainEditBatch> TerrainEditBatches;
        TMap<FIntVector, FSectionEdit> SectionEdits;
        uint64 LastTerrainEditBatch = 0;
        double TerrainEditClock = 0.0;
        double LastTerrainEditTickAt = 0.0;
        bool bTerrainEditClockPaused = false;
        uint64 NextDecodeRevision = 0;
        int32 ConsecutiveUrgentCommits = 0;
    };
}
