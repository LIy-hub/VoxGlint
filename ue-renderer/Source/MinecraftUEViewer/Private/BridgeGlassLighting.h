#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "UObject/StrongObjectPtr.h"

class AActor;
class UTexture2D;

class FBridgeGlassLighting
{
public:
    bool Receive(const FIntVector& Section, BridgeWire::FReader Reader, int32 Size, bool bDefer);
    void BindDeferredSection(const FIntVector& Section);
    void CommitDeferredSection(const FIntVector& Section);
    void Drop(const FIntVector& Section);
    void Reset();
    void Update(AActor& Owner, const FVector& CameraCm);
    bool IsEnabled() const;
    bool NeedsUpdate() const { return PublishedScene || (IsEnabled() && !Sections.IsEmpty()); }
    bool HasSections() const
    {
        return !Sections.IsEmpty() || !Pending.IsEmpty() || !AwaitingMesh.IsEmpty() || !Staged.IsEmpty();
    }
    int32 PlanarGridCount() const { return PackedPlanes; }
private:
    struct FVolume
    {
        FVector3f Min, Max, Extinction;
        int32 GridAxis = INDEX_NONE;
        int32 FirstGridCell = INDEX_NONE;
        bool operator==(const FVolume& Other) const = default;
    };

    struct FPendingSection
    {
        uint16 Next = 0;
        uint16 Parts = 0;
        TArray<FVolume> Volumes;
    };

    struct FNode
    {
        FBox3f Bounds{ForceInit};
        int32 Escape = 0;
        int32 Volume = INDEX_NONE;
        int32 GridAxis = INDEX_NONE;
        int32 FirstGridCell = INDEX_NONE;
    };

    void SetSection(const FIntVector& Section, TArray<FVolume>&& Volumes);
    void Rebuild(const FVector& CameraCm);
    void BuildNodes(FVolume* Begin, FVolume* End, FVolume* Root);
    bool AppendPlanarGrid(const TArray<FVolume>& Section, const FVector3f& Offset,
        TArray<FVolume>& Gathered, TArray<FVector4f>& GridData);
    TMap<FIntVector, TArray<FVolume>> Sections;
    TMap<FIntVector, FPendingSection> Pending;
    TMap<FIntVector, TArray<FVolume>> AwaitingMesh;
    TMap<FIntVector, TArray<FVolume>> Staged;
    class FSceneInterface* PublishedScene = nullptr;
    FIntVector WorldOrigin = FIntVector::ZeroValue;
    TArray<FVector4f> Previous;
    TArray<FNode> Nodes;
    TStrongObjectPtr<UTexture2D> VolumeTexture;
    FVector AnchorCm = FVector::ZeroVector;
    uint64 Revision = 0;
    uint64 BuiltRevision = MAX_uint64;
    int32 PackedPlanes = 0;
    bool bReportedVolumeLimit = false;
};
