#pragma once

#include "CoreMinimal.h"

namespace BridgeNear
{
    // No shared-memory lease, queue overtaking or competing atomic group.
    constexpr bool CanStartIsolatedDecode(int32 OwnedBytes, int32 Pending, int32 Running, int32 Groups, int32 Removals)
    {
        return OwnedBytes > 0 && OwnedBytes <= 64 * 1024 && Pending == 0 && Running == 0 && Groups == 0 && Removals == 0;
    }

    // Admission is non-preemptive. A single wire-valid section or atomic edit group
    // may exceed the byte/count limit when it runs alone.
    class FCommitBudget
    {
    public:
        // When input and inbox work overrun their share, preserve a minimum service slice
        // for edits while reserving time for the camera, environment and presentation.
        FCommitBudget(double Start, bool bPreflight, double FrameStart = 0.0)
            : Deadline(Start + (bPreflight ? 0.007 : FrameStart <= 0.0 ? 0.0025 :
                FMath::Clamp(0.004 - (Start - FrameStart), 0.001, 0.0025))),
              HarvestDeadline(Start + (bPreflight ? 0.003 : 0.001)),
              SectionLimit(bPreflight ? 96 : 40), ByteLimit((bPreflight ? 8 : 2) * 1024 * 1024)
        {
        }

        bool CanRun(double Now, int32 SectionsToAdd, int64 BytesToAdd) const
        {
            return Now < Deadline && (Sections == 0 ||
                (Sections + SectionsToAdd <= SectionLimit && Bytes + BytesToAdd <= ByteLimit));
        }

        void Add(int32 SectionsToAdd, int64 BytesToAdd)
        {
            Sections += SectionsToAdd;
            Bytes += BytesToAdd;
        }

        double GetDeadline() const { return Deadline; }

        // Staged atomic edits and removals are committed after decode harvest.
        // Under a late 1 ms slice, the ordinary harvest deadline would leave
        // no admission time for either queue.
        double GetHarvestDeadline(bool bHasCommitTail) const
        {
            return bHasCommitTail ? FMath::Min(HarvestDeadline, Deadline - 0.00025) : HarvestDeadline;
        }

    private:
        const double Deadline;
        const double HarvestDeadline;
        const int32 SectionLimit;
        const int64 ByteLimit;
        int32 Sections = 0;
        int64 Bytes = 0;
    };

    // The wire lease token is monotonic for the connection. An edit or unload can
    // retire a generation while its worker still owns the detached payload.
    inline bool IsCurrentGeneration(const TMap<FIntVector, uint64>& Active, const FIntVector& Section, uint64 Generation)
    {
        const uint64* Current = Active.Find(Section);
        return Current && *Current == Generation;
    }

    inline bool IsOuterRegionBatchFrame(const FIntVector& Section, FIntPoint Region, const FVector& Eye,
        uint64 Frame, bool bImmediate, bool bGroupRayUploads = false)
    {
        if (bImmediate) return true;
        const uint32 Phase = uint32(Region.X) ^ uint32(Region.Y);
        // Keep grouped BLAS rebuilds every third frame. Other distant uploads and drops use alternating frames.
        if (bGroupRayUploads ? Frame % 3 == Phase % 3 : (Frame & 1) == (Phase & 1)) return true;
        const int32 CameraX = FMath::FloorToInt32(Eye.X / 16.0);
        const int32 CameraZ = FMath::FloorToInt32(Eye.Z / 16.0);
        return FMath::Max(FMath::Abs(Section.X - CameraX), FMath::Abs(Section.Z - CameraZ)) <= 2;
    }
}
