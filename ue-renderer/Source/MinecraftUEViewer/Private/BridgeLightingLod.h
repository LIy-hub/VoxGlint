#pragma once

#include "BridgeWire.h"
#include "Containers/StaticArray.h"
#include "Templates/Function.h"
#include "UObject/StrongObjectPtr.h"

class AActor;
class USceneComponent;
class UWorld;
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
        TConstArrayView<BridgeWire::FSectionLight> Lights, bool bClipTintUpdates = false);
    void RoofChanged() { bCheckSafety = true; }
    // Only immutable, synchronous frame data crosses from the near-light owner.
    struct FNearLightSample
    {
        FIntVector Block;
        uint8 MergedWidthX;
        uint8 MergedWidthZ;
        float Intensity;
    };

    using FSampleRoof = TFunctionRef<bool(int32, int32, int32&)>;
    using FNearVisitor = TFunctionRef<void(const FNearLightSample&)>;
    using FVisitNear = TFunctionRef<void(FNearVisitor)>;
    using FBindVolume = TFunctionRef<void(UVolumeTexture&)>;

    struct FFrameInput
    {
        // Borrowed only during FinishFrame; never stored or used from async work.
        AActor& ResourceOwner;
        FVector EyeMC;
        TOptional<BridgeWire::EDimension> Dimension;
        int32 NearCount;
        int32 NearShadowBlends;
        bool bHasCamera;
        bool bOptimizeNearBridge;
        FSampleRoof SampleRoof;
        FVisitNear VisitNear;
        FBindVolume BindVolume;
    };

    // True requests immediate near-light reselection at the original call site.
    bool BeginFrame(bool bHasEnvironment, bool bHasCamera, float DeltaSeconds);
    void FinishFrame(const FFrameInput& Frame, float DeltaSeconds);
    void BindTerrainMaterials(FBindVolume Bind) const;
    void Reset(UWorld* World);

    bool IntersectsBarrier(const FBox& Bounds) const;
    bool IsEnabled() const { return bEnabled; }
    float NearDistance() const { return Distances.X; }
    int32 ActiveClusterCount() const { return ActiveClusters.Num(); }
    void VisitClusterShadowMaps(TFunctionRef<void(const UPointLightComponent&)> Visit) const;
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

    struct FCellBox
    {
        FIntVector Min = FIntVector::ZeroValue;
        FIntVector Max = FIntVector::ZeroValue; // Exclusive.
        bool IsEmpty() const;
        bool Contains(const FIntVector& Cell) const;
        FCellBox Intersect(const FCellBox& Other) const;
    };

    struct FBoundaryCursor
    {
        void Begin(FCellBox Area, const FCellBox& Exclude, int32 Padding);
        bool Next(const TMap<FIntVector, uint64>& Buckets, double Deadline, FIntVector& Cell);
        bool IsFinished() const { return Slab >= Slabs.Num(); }

        TArray<FCellBox, TInlineAllocator<6>> Slabs;
        FIntVector Bucket = FIntVector::ZeroValue;
        uint64 Remaining = 0;
        int32 Slab = 0;
        int32 Padding = 0;
        bool bStarted = false;
    };

    enum class EWindowPhase : uint8 { Idle, Retiring, Entering };
    static FIntVector WindowBucket(const FIntVector& Cell);
    static void SetBucketCell(TMap<FIntVector, uint64>& Buckets, const FIntVector& Cell, bool bPresent);
    static FIntVector SelectWindowMin(const FVector& Eye, const FIntVector& Current, bool bHasWindow);
    FCellBox TintWriteWindow() const;
    void MoveIndexedWindow(const FVector& Eye);
    void QueueIndexedTint(const FIntVector& Source, const FCellBox& Slab);
    void EraseIndexedTint(const FIntVector& Cell);
    void VisitIndexedSources(const FCellBox& Area,
        TFunctionRef<void(const FIntVector&, const FSourceBin&)> Visit) const;

    bool InWindow(const FIntVector& Cell) const;
    void RefreshWindow(const FVector& Eye, bool bClipTintUpdates);
    void QueueTint(const FIntVector& Source, const FIntVector* PreviousWindow = nullptr, bool bClipTintUpdates = false);
    void UpdateTint(bool bIndexedWindow);
    bool IsTintOccluded(const FVector& Start, const FVector& End) const;
    void RebuildCluster(const FIntVector& ClusterKey);
    float SafeRadius(const FFrameInput& Frame, const FCluster& Cluster) const;
    void ConfigureClusterLight(UPointLightComponent& Light, bool bClusterMega) const;
    void UpdateClusters(const FFrameInput& Frame, float DeltaSeconds);
    void RecycleCluster(FActiveCluster& Cluster);
    static void AccumulateNearPower(TMap<FIntVector, float>& NearPower, const FNearLightSample& Near, float FullPower);
    void UpdateCoverage(FVisitNear VisitNear, float DeltaSeconds);
    void WriteCell(const FIntVector& Cell, FColor Value);
    void UploadVolume();
    void PublishParameters(UWorld* World, const FVector& Eye) const;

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
    TMap<FIntVector, uint64> SourceBuckets;
    TMap<FIntVector, uint64> DirtyTintBuckets; // Pending subset only. Cleared on consume/retire.
    TMap<FIntVector, uint64> TintBuckets; // Union of dirty and resident receiver cells.
    FBoundaryCursor Boundary;
    FIntVector TargetWindowMin = FIntVector::ZeroValue;
    EWindowPhase WindowPhase = EWindowPhase::Idle;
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
    float LastClusterMegaSourceRadius = -1.0f;
    int32 TotalBudget = 0;
    int32 NearDemand = 0;
    int32 Mode = 0;
    bool bHasWindow = false;
    bool bEnabled = false;
    bool bCheckSafety = false;
    bool bLastClusterMegaLights = false;
    bool bAllowClusterLights = false;

#if WITH_DEV_AUTOMATION_TESTS
    friend class FNearBridgeLightingWindowTest;
#endif
};
