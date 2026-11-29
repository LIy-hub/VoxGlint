#pragma once

#include "BridgeWire.h"
#include "Containers/StaticArray.h"
#include "UObject/StrongObjectPtr.h"

class ABridgeViewer;
class UMaterialParameterCollection;
class UPointLightComponent;
class UVolumeTexture;
namespace McTerrain { struct FBlockLightingGeometry; }

class FBridgeLightingLod
{
public:
    static constexpr float Level15Lumens = 1200.0f;
    static constexpr float FadeSeconds = 0.28f;

    FBridgeLightingLod();
    ~FBridgeLightingLod();

    void CommitSection(const FIntVector& Section, const McTerrain::FBlockLightingGeometry* Geometry,
        TConstArrayView<BridgeWire::FSectionLight> Lights);
    void RoofChanged() { bCheckSafety = true; }
    void BeginFrame(ABridgeViewer& Viewer, float DeltaSeconds);
    void FinishFrame(ABridgeViewer& Viewer, float DeltaSeconds);
    void BindTerrainMaterials(ABridgeViewer& Viewer) const;
    void Reset(ABridgeViewer& Viewer);

    bool IsEnabled() const { return bEnabled; }
    float NearDistance() const { return Distances.X; }
    int32 ActiveClusterCount() const { return ActiveClusters.Num(); }
    void SetNearDemand(int32 Budget, int32 Candidates) { TotalBudget = Budget; NearDemand = Candidates; }

private:
    static constexpr int32 TextureEdge = 128;

    struct FSourceBin
    {
        FVector WeightedPosition = FVector::ZeroVector;
        FVector3f WeightedColor = FVector3f::ZeroVector;
        FBox Bounds{ForceInit};
        float Power = 0.0f;
        float Peak = 0.0f;
        uint8 Level = 0;
        bool bCanCluster = true;

        FVector Center() const { return WeightedPosition / Power; }
        bool operator==(const FSourceBin& Other) const = default;
    };

    struct FCluster
    {
        FVector Center = FVector::ZeroVector;
        FVector3f Color = FVector3f::OneVector;
        FBox SourceBounds{ForceInit};
        float Power = 0.0f;
        float SafeRadius = 0.0f;
        uint64 SafetyRevision = 0;
    };

    struct FActiveCluster
    {
        FCluster Source;
        int32 Slot = INDEX_NONE;
        float Radius = 0.0f;
        float Admission = 0.0f;
        float Coverage = 0.0f;
        bool bSelected = false;
    };

    struct FReceiver
    {
        FIntVector Source;
        FColor Tint;
        float Weight = 0.0f;
    };

    bool InWindow(const FIntVector& Cell) const;
    void RefreshWindow(const FVector& Eye);
    void QueueTint(const FIntVector& Source, const FIntVector* PreviousWindow = nullptr);
    void UpdateTint();
    bool IsTintOccluded(const FVector& Start, const FVector& End) const;
    void RebuildCluster(const FIntVector& ClusterKey);
    float SafeRadius(const ABridgeViewer& Viewer, const FCluster& Cluster) const;
    void UpdateClusters(ABridgeViewer& Viewer, float DeltaSeconds);
    void RecycleCluster(FActiveCluster& Cluster);
    void UpdateCoverage(const ABridgeViewer& Viewer, float DeltaSeconds);
    void WriteCell(const FIntVector& Cell, FColor Value);
    void UploadVolume();
    void PublishParameters(ABridgeViewer& Viewer) const;

    TMap<FIntVector, FSourceBin> Sources;
    TMap<FIntVector, FBox> Barriers;
    TMap<FIntVector, uint64> SectionSky;
    TMap<FIntVector, FCluster> Clusters;
    TMap<FIntVector, FActiveCluster> ActiveClusters;
    TArray<TStrongObjectPtr<UPointLightComponent>> ClusterPool;
    TArray<int32> FreeClusters;

    TMap<FIntVector, FReceiver> Receivers;
    TMultiMap<FIntVector, FIntVector> ReceiversBySource;
    TSet<FIntVector> DirtyTint;
    TSet<FIntVector> CoverageSources;
    TArray<FColor> Pixels;
    TStaticArray<FIntRect, TextureEdge> DirtySlices;
    TStrongObjectPtr<UMaterialParameterCollection> Collection;
    TStrongObjectPtr<UVolumeTexture> Volume;

    FIntVector WindowMin = FIntVector::ZeroValue;
    FVector3f Distances = FVector3f(24.0f, 64.0f, 96.0f);
    double NextSelection = 0.0;
    double NextTrace = 0.0;
    uint64 SafetyRevision = 1;
    float CoverageSeconds = 0.0f;
    float MiddleWeight = 0.0f;
    int32 TotalBudget = 0;
    int32 NearDemand = 0;
    int32 Mode = 0;
    bool bHasWindow = false;
    bool bEnabled = false;
    bool bCheckSafety = false;
};
