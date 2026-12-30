#include "BridgeNearTerrainQueue.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace BridgeNearTerrain
{
    bool FQueue::CanReceiveLease(uint32 Offset, uint32 BodyBytes, int32 MaxLeases) const
    {
        int32 HeldLeases = 0;
        for (const auto& Pair : PendingSections)
        {
            const FPendingSection& Pending = Pair.Value;
            if (!Pending.OwnedPayload.IsEmpty()) continue;
            ++HeldLeases;
            if (Pending.Offset < Offset + BodyBytes && Offset < Pending.Offset + Pending.MeshBytes + Pending.LightBytes)
            {
                return false;
            }
        }
        return HeldLeases < MaxLeases;
    }

    bool FQueue::CanDetach(uint32 Bytes, int32 MaxLeases) const
    {
        return PendingSections.Num() < MaxLeases * 2 && OwnedTerrainBytes + Bytes <= MaxOwnedBytes;
    }

    void FQueue::DetachPayload(FPendingSection& Pending, const uint8* Data, uint32 Bytes)
    {
        Pending.OwnedPayload.Append(Data, Bytes);
        OwnedTerrainBytes += Bytes;
    }

    TArray<uint8> FQueue::MoveDetachedPayload(const FIntVector& Section)
    {
        FPendingSection& Pending = PendingSections.FindChecked(Section);
        OwnedTerrainBytes -= Pending.OwnedPayload.Num();
        return MoveTemp(Pending.OwnedPayload);
    }

    bool FQueue::IsCurrent(const FIntVector& Section, uint64 Revision) const
    {
        const uint64* Current = DecodingSections.Find(Section);
        return Current && *Current == Revision;
    }

    FQueue::EHarvestAdmission FQueue::ClassifyForHarvest(int32 Index)
    {
        const FSectionDecodeJob& Job = DecodeJobs[Index];
        if (!Job.Result.IsReady()) return EHarvestAdmission::Waiting;
        const bool bCurrent = IsCurrent(Job.Section, Job.Revision);
        if (!bCurrent || HasPending(Job.Section))
        {
            if (bCurrent) DecodingSections.Remove(Job.Section);
            return EHarvestAdmission::Stale;
        }
        return EHarvestAdmission::Current;
    }

    bool FQueue::TryConsumeForHarvest(int32 Index, FDecodedTerrainSection& Out)
    {
        FSectionDecodeJob& Job = DecodeJobs[Index];
        if (!IsCurrent(Job.Section, Job.Revision) || HasPending(Job.Section) || !Job.Result.IsReady())
        {
            return false;
        }
        DecodingSections.Remove(Job.Section);
        Out = Job.Result.Consume();
        return true;
    }

    void FQueue::MarkDispatched(const FIntVector& Section, uint64 Revision)
    {
        PendingSections.Remove(Section);
        DecodingSections.Add(Section, Revision);
    }

    void FQueue::CancelSection(const FIntVector& Section,
        TFunctionRef<void(const FBridgePerfCommand::FStamp&, uint64)> Mark,
        TFunctionRef<void(uint64)> Release)
    {
        FPendingSection Pending;
        if (PendingSections.RemoveAndCopyValue(Section, Pending))
        {
            Mark(Pending.CaptureStamp, Pending.Token);
            if (Pending.OwnedPayload.IsEmpty()) Release(Pending.Token);
            OwnedTerrainBytes -= Pending.OwnedPayload.Num();
        }
        uint64 Revision;
        if (DecodingSections.RemoveAndCopyValue(Section, Revision))
        {
            for (const FSectionDecodeJob& Job : DecodeJobs)
            {
                if (Job.Revision == Revision)
                {
                    Mark(Job.CaptureStamp, Job.Token);
                    if (Job.Cancelled) Job.Cancelled->Store(true);
                    break;
                }
            }
        }
    }

    void FQueue::ClearPending(TFunctionRef<void(uint64)> Release)
    {
        for (const auto& Pair : PendingSections)
        {
            if (Pair.Value.OwnedPayload.IsEmpty()) Release(Pair.Value.Token);
        }
        PendingSections.Reset();
        OwnedTerrainBytes = 0;
        for (const FSectionDecodeJob& Job : DecodeJobs)
        {
            if (Job.Cancelled) Job.Cancelled->Store(true);
        }
        TerrainEditBatches.Reset();
        SectionEdits.Reset();
        LastTerrainEditBatch = 0;
        ConsecutiveUrgentCommits = 0;
    }

    void FQueue::ClearActiveAndRemovals()
    {
        PendingRemoval.Reset();
        DecodingSections.Reset();
    }

    void FQueue::VisitRemovals(TFunctionRef<ERemovalVisit(const FIntVector&)> Visit)
    {
        for (auto It = PendingRemoval.CreateIterator(); It; ++It)
        {
            const auto Action = Visit(*It);
            if (Action == ERemovalVisit::Stop) break;
            if (Action == ERemovalVisit::Take) It.RemoveCurrent();
        }
    }

    FIntVector FQueue::TakeFirstRemoval()
    {
        auto First = PendingRemoval.CreateIterator();
        const FIntVector Result = *First;
        First.RemoveCurrent();
        return Result;
    }

    void FQueue::MergeManifest(uint64 Id, const TSet<FIntVector>& Members, const TSet<uint64>& MergeBatches,
        TFunctionRef<void(const FIntVector&)> Cancel,
        TFunctionRef<void(const FStagedTerrainSection&)> MarkSuperseded,
        TFunctionRef<void(int32)> MarkBegin)
    {
        FTerrainEditBatch Next;
        Next.StartedAt = Next.LastProgressAt = TerrainEditClock;
        for (const uint64 MergeId : MergeBatches)
        {
            FTerrainEditBatch& Previous = TerrainEditBatches.FindChecked(MergeId);
            Next.StartedAt = FMath::Min(Next.StartedAt, Previous.StartedAt);
            for (const FIntVector& Section : Previous.Members)
            {
                SectionEdits.FindChecked(Section).CommitBatch = Id;
                Next.Members.Add(Section);
            }
            for (auto& Pair : Previous.Staged)
            {
                Next.Staged.Add(Pair.Key, MoveTemp(Pair.Value));
            }
            TerrainEditBatches.Remove(MergeId);
        }
        for (const FIntVector& Section : Members)
        {
            Cancel(Section);
            if (const FStagedTerrainSection* Staged = Next.Staged.Find(Section)) MarkSuperseded(*Staged);
            Next.Staged.Remove(Section);
            Next.Members.Add(Section);
            SectionEdits.Add(Section, {Id, Id});
        }
        MarkBegin(Next.Members.Num());
        TerrainEditBatches.Add(Id, MoveTemp(Next));
        LastTerrainEditBatch = Id;
    }

    void FQueue::ReplaceEdit(const FIntVector& Section, uint64 BatchId,
        TFunctionRef<void(const FStagedTerrainSection&)> MarkSuperseded)
    {
        FSectionEdit& Edit = SectionEdits.FindChecked(Section);
        Edit.ExpectedBatch = BatchId;
        if (Edit.CommitBatch != 0)
        {
            FTerrainEditBatch& Batch = TerrainEditBatches.FindChecked(Edit.CommitBatch);
            if (const FStagedTerrainSection* Staged = Batch.Staged.Find(Section)) MarkSuperseded(*Staged);
            Batch.Staged.Remove(Section);
            Batch.LastProgressAt = TerrainEditClock;
        }
    }

    void FQueue::DropEdit(const FIntVector& Section,
        TFunctionRef<void(const FStagedTerrainSection&, uint64)> MarkDropped)
    {
        FSectionEdit Edit;
        if (SectionEdits.RemoveAndCopyValue(Section, Edit) && Edit.CommitBatch != 0)
        {
            FTerrainEditBatch& Batch = TerrainEditBatches.FindChecked(Edit.CommitBatch);
            if (const FStagedTerrainSection* Staged = Batch.Staged.Find(Section)) MarkDropped(*Staged, Edit.CommitBatch);
            Batch.Members.Remove(Section);
            Batch.Staged.Remove(Section);
            if (Batch.Members.IsEmpty()) TerrainEditBatches.Remove(Edit.CommitBatch);
        }
    }

    void FQueue::StageEdit(const FIntVector& Section, uint64 CommitBatch, FStagedTerrainSection Staged,
        TFunctionRef<void(int32, int32)> MarkStaged)
    {
        FTerrainEditBatch& Batch = TerrainEditBatches.FindChecked(CommitBatch);
        Batch.Staged.Add(Section, MoveTemp(Staged));
        Batch.LastProgressAt = TerrainEditClock;
        MarkStaged(Batch.Staged.Num(), Batch.Members.Num());
    }

    bool FQueue::HasReadyEditGroup() const
    {
        for (const auto& Pair : TerrainEditBatches)
        {
            const FTerrainEditBatch& Batch = Pair.Value;
            if (!Batch.Staged.IsEmpty() && (Batch.Staged.Num() == Batch.Members.Num() ||
                TerrainEditClock - Batch.LastProgressAt >= EditIdleTimeout || TerrainEditClock - Batch.StartedAt >= EditMaxWait))
            {
                return true;
            }
        }
        return false;
    }

    void FQueue::VisitReadyBatches(TFunctionRef<bool(uint64, const FTerrainEditBatch&, bool, double)> Admit,
        TFunctionRef<void(const FIntVector&, FStagedTerrainSection&&, uint64)> Commit)
    {
        const double BatchNow = TerrainEditClock;
        for (auto It = TerrainEditBatches.CreateIterator(); It; ++It)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CommitEditBatch);
            const uint64 Id = It.Key();
            FTerrainEditBatch& Batch = It.Value();
            const bool bComplete = Batch.Staged.Num() == Batch.Members.Num();
            if (!bComplete && BatchNow - Batch.LastProgressAt < EditIdleTimeout &&
                BatchNow - Batch.StartedAt < EditMaxWait)
            {
                continue;
            }
            if (!Admit(Id, Batch, bComplete, BatchNow)) continue;
            for (auto& Pair : Batch.Staged)
            {
                Commit(Pair.Key, MoveTemp(Pair.Value), Id);
                SectionEdits.Remove(Pair.Key);
            }
            for (const FIntVector& Section : Batch.Members)
            {
                if (FSectionEdit* Edit = SectionEdits.Find(Section)) Edit->CommitBatch = 0;
            }
            It.RemoveCurrent();
        }
    }

    void FQueue::AdvanceEditClock(double TickAt)
    {
        if (LastTerrainEditTickAt > 0.0 && !bTerrainEditClockPaused)
        {
            TerrainEditClock += TickAt - LastTerrainEditTickAt;
        }
        LastTerrainEditTickAt = TickAt;
    }

    int32 FQueue::GetPendingSectionCount() const
    {
        int32 Count = PendingSections.Num() + DecodingSections.Num() + PendingRemoval.Num();
        for (const auto& Pair : TerrainEditBatches)
        {
            for (const FIntVector& Section : Pair.Value.Members)
            {
                Count += !PendingSections.Contains(Section) && !DecodingSections.Contains(Section);
            }
        }
        return Count;
    }

    bool FQueue::ShouldLateHarvest(double FrameStart) const
    {
        return DecodeJobs.Num() == 1 && DecodeJobs[0].bUrgent
            && DecodeJobs[0].ReceivedAt >= FrameStart && !DecodeJobs[0].Result.IsReady()
            && PendingSections.IsEmpty() && PendingRemoval.IsEmpty() && TerrainEditBatches.IsEmpty();
    }
}
