#pragma once
#include "CoreMinimal.h"

class AVoxelClipmapActor;

// GT-owned bridge-side adapter state. The clipmap actor owns its actual streaming/GPU state.
class FBridgeOfflineTerrainState
{
public:
    const FString& SaveDirectory() const { return Save; }
    const FString& DimensionId() const { return Dimension; }
    uint32 Epoch() const { return WorldEpoch; }
    bool IsTracking() const { return bTrack; }
    void SetIdentity(FString&& InSave, FString&& InDimension)
    {
        Save = MoveTemp(InSave);
        Dimension = MoveTemp(InDimension);
    }
    void SetTracking(uint32 Serial, bool bActive)
    {
        WorldEpoch = bActive ? Serial : 0;
        bTrack = bActive;
    }
    // A gap between two near batches can look like a fully loaded world.
    bool NearSettled(int32 PendingSections, int32 ResidentColumns, double Now)
    {
        // A slow machine can still be filling the initial footprint after a
        // fixed timeout. Only time out if coverage stops growing (e.g. travel).
        if (LastCoverageGrowth == 0 || ResidentColumns > PeakNearColumns)
        {
            PeakNearColumns = ResidentColumns;
            LastCoverageGrowth = Now;
        }
        if (Now - LastCoverageGrowth >= 10.0) return true;
        if (PendingSections > 32 || LastNearRevision != ColumnsRevision)
        {
            LastNearRevision = ColumnsRevision;
            QuietFrames = 0;
            return false;
        }
        if (QuietFrames < 8) ++QuietFrames;
        return QuietFrames == 8;
    }
    bool TrySaveProbe(double Now)
    {
        if (Now < NextProbe) return false;
        NextProbe = Now + 1.0;
        return true;
    }

    AVoxelClipmapActor* Actor() const;
    bool HasActor() const;
    void SetActor(AVoxelClipmapActor* InActor);
    void Unload();

    const TMap<FIntPoint, uint32>& SectionMasks() const { return LoadedSectionMasks; }
    const TMap<FIntPoint, uint32>& SectionDelta() const { return SectionMaskDelta; }
    bool HasDrawnColumn(FIntPoint Column) const { return LoadedChunks.Contains(Column); }
    bool HasMaskDelta(FIntPoint Column) const { return MaskDelta.Contains(Column); }
    bool IsMaskDirty() const { return bMaskDirty; }
    uint64 Revision() const { return ColumnsRevision; }
    void MarkMaskDirty() { bMaskDirty = true; }
    void ClearMaskDelta()
    {
        MaskDelta.Reset();
        SectionMaskDelta.Reset();
        bMaskDirty = false;
    }
    // Callback is synchronous and must not reenter this owner; invoked only on
    // first visible section, before recording delta/revision as in the viewer.
    void SetSectionMask(FIntPoint Column, uint32 SectionMask, TFunctionRef<void()> OnFirstDraw)
    {
        const bool bDrawn = SectionMask != 0u;
        if (SectionMask == LoadedSectionMasks.FindRef(Column)) return;
        if (bDrawn)
        {
            LoadedSectionMasks.Add(Column, SectionMask);
            if (!LoadedChunks.Contains(Column))
            {
                LoadedChunks.Add(Column);
                OnFirstDraw();
            }
        }
        else
        {
            LoadedSectionMasks.Remove(Column);
            LoadedChunks.Remove(Column);
        }
        MaskDelta.Add(Column, bDrawn);
        SectionMaskDelta.Add(Column, SectionMask);
        ++ColumnsRevision;
        bMaskDirty = true;
    }
    void RecordSaved(FIntPoint Column) { SavedColumns.Add(Column); }
    void RecordMaterialRegion(FIntPoint Region) { MaterialRegions.Add(Region); }

    // Exactly one overflow region per tick, then queue all accumulated columns
    // before clearing (synchronous consumer; no reentry).
    void FlushSavedColumns(TFunctionRef<void(const TArray<FIntPoint>&)> Queue)
    {
        if (auto Region = MaterialRegions.CreateIterator(); Region)
        {
            const FIntPoint Origin = *Region * 32;
            for (int32 Z = 0; Z < 32; ++Z)
                for (int32 X = 0; X < 32; ++X) SavedColumns.Add(Origin + FIntPoint(X, Z));
            Region.RemoveCurrent();
        }
        if (!SavedColumns.IsEmpty())
        {
            Queue(SavedColumns.Array());
            SavedColumns.Reset();
        }
    }
    // Ring atlas flag is reset by host between these two original groups.
    void ClearWorldData()
    {
        WorldEpoch = 0;
        Save.Reset();
        NextProbe = 0;
        QuietFrames = 0;
        LastCoverageGrowth = 0;
        PeakNearColumns = 0;
        Dimension.Reset();
        SavedColumns.Reset();
        MaterialRegions.Reset();
        LoadedChunks.Reset();
        MaskDelta.Reset();
        LoadedSectionMasks.Reset();
        SectionMaskDelta.Reset();
    }
    void FinishWorldReset()
    {
        ++ColumnsRevision;
        bMaskDirty = false;
        bTrack = false;
    }

private:
    FString Save, Dimension;
    uint32 WorldEpoch = 0;
    double NextProbe = 0;
    uint64 LastNearRevision = 0;
    int32 QuietFrames = 0;
    double LastCoverageGrowth = 0;
    int32 PeakNearColumns = 0;
    TWeakObjectPtr<AVoxelClipmapActor> WeakActor;
    TSet<FIntPoint> SavedColumns, MaterialRegions, LoadedChunks;
    TMap<FIntPoint, bool> MaskDelta;
    TMap<FIntPoint, uint32> LoadedSectionMasks, SectionMaskDelta;
    uint64 ColumnsRevision = 0;
    bool bMaskDirty = false, bTrack = false;
};
