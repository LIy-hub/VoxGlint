#pragma once

#include "BridgeWire.h"
#include "UObject/StrongObjectPtr.h"

class AActor;
class FBridgeGlassLighting;
class FBridgeLightingLod;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UProceduralMeshComponent;
class UPointLightComponent;
class UStaticMesh;
class UStaticMeshComponent;

enum class ELavaTopology : uint8
{
    Lake,
    Pool,
    Waterfall,
    Stream,
    Irregular,
    Pocket
};

struct FLavaProxyDescriptor
{
    FIntVector Key = FIntVector::ZeroValue;
    FIntVector AnchorBlock = FIntVector::ZeroValue;
    FVector CenterMC = FVector::ZeroVector;
    FVector NormalMC = FVector(0.0, 1.0, 0.0);
    FVector AxisUMC = FVector(1.0, 0.0, 0.0);
    FLinearColor Color = FLinearColor::White;
    float WidthBlocks = 1.0f;
    float HeightBlocks = 1.0f;
    float DepthBlocks = 0.0f;
    float TargetLumens = 0.0f;
    float AttenuationRadiusCm = 600.0f;
    float DistributedRadiusCm = 0.0f;
    float IndirectLightingIntensity = 0.0f;
    float SpecularScale = 0.12f;
    float VolumetricScatteringIntensity = 0.02f;
    float PriorityScore = 0.0f;
    int32 SourceCount = 1;
    uint8 Level = 15;
    uint8 GeometricFace = 1;
    ELavaTopology Topology = ELavaTopology::Pocket;
    bool bRequiresShadow = false;
    bool bHasActiveCard = false;
    bool bFlatRect = false;
};

struct FLavaLightingStats
{
    int32 Tiles = 0;
    int32 SourceFaces = 0;
    int32 Clusters = 0;
    int32 Lakes = 0;
    int32 Pools = 0;
    int32 Waterfalls = 0;
    int32 Streams = 0;
    int32 Irregulars = 0;
    int32 Pockets = 0;
    int32 ActiveCards = 0;
    int32 PooledCards = 0;
};

class FBridgeLavaLighting final
{
public:
    explicit FBridgeLavaLighting(AActor* InOwner);
    ~FBridgeLavaLighting();

    static FIntVector MakeSlotKey(const FIntVector& Block, int8 Slot);
    static float VisibleRadianceScale();
    static float ReflectionRadianceScale();
    static float GlobalGiScale();
    static float DirectProxyScale();
    static float IndirectBounceScale();
    static float SpecularScale();
    static float VolumetricScatteringScale();
    static bool IsHybridClusteringEnabled();

    void CommitSection(const FIntVector& Section, TArray<BridgeWire::FSectionLight>&& LavaSources);
    void RemoveSection(const FIntVector& Section);
    void Reset();

    void Update(const FVector& CameraPositionMC, const FBridgeLightingLod* LightingLod, bool bNetherModern, float Clock);
    void UpdateEruptions(const FVector& EyeMC, const FVector& ForwardMC, const FBridgeLightingLod* Lod, float Clock,
        UMaterialInstanceDynamic* Surface, float LightScale);
    void GatherProxyCandidates(
        const FVector& CameraPositionMC,
        const FVector& CameraForwardMC,
        double HalfFrustumConeRad,
        double TurnAlpha,
        bool bScreenImportance,
        double BaseHysteresis,
        double MaxRangeBlocks,
        bool bMegaLights,
        bool bLumenGiActive,
        bool bMergeLakeTops,
        float BaseLumens,
        const FBridgeLightingLod* LightingLod,
        const FBridgeGlassLighting* GlassLighting,
        const TFunctionRef<bool(const FIntVector&)>& IsCurrentlySelected,
        TArray<FLavaProxyDescriptor>& OutCandidates) const;

    bool IsEmpty() const { return Tiles.IsEmpty(); }
    int32 TotalSourceCount() const;
    FLavaLightingStats GetStats() const;
    int32 EruptionShadowMapCount() const;

private:
    struct FLavaFace
    {
        FIntVector Block = FIntVector::ZeroValue;
        FVector3f WorldCenterMC = FVector3f::ZeroVector;
        FVector3f NormalMC = FVector3f(0.0f, 1.0f, 0.0f);
        FVector3f WidthAxisMC = FVector3f(1.0f, 0.0f, 0.0f);
        FLinearColor LinearColor = FLinearColor::White;
        float Width = 1.0f;
        float Height = 1.0f;
        float Area = 1.0f;
        float Power = 1.0f;
        float SurfaceShare = 1.0f;
        uint8 Level = 15;
        uint8 CardinalFace = 1;
        bool bSloped = false;
        bool bVertical = false;
        bool bFromMaterial = false;
    };

    struct FLavaCluster
    {
        FIntVector StableKey = FIntVector::ZeroValue;
        FIntVector MinBlock = FIntVector::ZeroValue;
        FVector CenterMC = FVector::ZeroVector;
        FVector NormalMC = FVector(0.0, 1.0, 0.0);
        FVector AxisUMC = FVector(1.0, 0.0, 0.0);
        FLinearColor LinearColor = FLinearColor::White;
        FBox WorldBoundsMC{ForceInit};
        float WidthBlocks = 1.0f;
        float HeightBlocks = 1.0f;
        float DepthBlocks = 0.0f;
        float ActualArea = 1.0f;
        float FillRatio = 1.0f;
        float MeanPower = 1.0f;
        float MeanSurfaceShare = 1.0f;
        int32 FaceCount = 1;
        uint8 Level = 15;
        uint8 CardinalFace = 1;
        ELavaTopology Topology = ELavaTopology::Pocket;
        bool bFlatRect = false;
        bool bOmnidirectionalCard = false;
        bool bHasActiveCard = false;
    };

    struct FCardHandle
    {
        int32 PoolIndex = INDEX_NONE;
        FTransform LastTransform = FTransform::Identity;
        FLinearColor LastRadiance = FLinearColor::Black;
        FLinearColor LastDirection = FLinearColor(0, 0, 1, 0);
    };

    struct FLavaTile
    {
        TArray<FLavaFace> Faces;
        TArray<FLavaCluster> Clusters;
        TMap<FIntVector, FCardHandle> ActiveCards;
        TArray<FVector> Vents;
        bool bClustersDirty = true;
    };

    struct FEruption
    {
        TStrongObjectPtr<UProceduralMeshComponent> Mesh;
        TStrongObjectPtr<UPointLightComponent> Light;
        TStrongObjectPtr<UMaterialInstanceDynamic> Material;
        FVector Origin = FVector::ZeroVector;
        FLinearColor PreviousVent = FLinearColor::Black;
        FLinearColor PreviousImpulse = FLinearColor::Black;
        int32 LastEvent = INDEX_NONE;
        float Phase = 0.f;
        float Scale = 0.f;
        float Fade = 0.f;
        bool bSelected = false;
    };
    FEruption Jets[2];
    float LastJetClock = 0.f;
    float LastVentCheck = -100.f;
    FVector LastVentEye = FVector::ZeroVector;
    void FindVents(FLavaTile& Tile);
    bool CreateEruption(FEruption& Jet);
    void CreateEruptionLight(FEruption& Jet);

    void RebuildTile(FLavaTile& Tile, const FBridgeLightingLod* LightingLod);
    void RebuildTileLegacy(FLavaTile& Tile);
    void FitAndPartitionComponent(
        const FLavaTile& Tile,
        TArray<int32>&& Indices,
        int32 Depth,
        TArray<FLavaCluster>& OutClusters,
        TSet<FIntVector>& UsedKeys) const;
    FIntVector AllocateClusterKey(const FIntVector& MinBlock, uint8 PreferredSlot, TSet<FIntVector>& UsedKeys) const;
    void ReleaseCard(FCardHandle& Handle);
    int32 AcquireCard();

    AActor* OwnerActor = nullptr;
    TMap<FIntVector, FLavaTile> Tiles;
    TSet<FIntVector> DirtyTiles;
    TArray<TStrongObjectPtr<UStaticMeshComponent>> CardPool;
    TArray<int32> FreeCards;
    TStrongObjectPtr<UStaticMesh> CubeMesh;
    TStrongObjectPtr<UMaterialInterface> CardBaseMaterial;
    FVector WindowCenterMC = FVector::ZeroVector;
    int32 RefreshCursor = 0;
    float LastRefresh = -1.0f;
    float LastCardGain = -1.0f;
    int32 LastClusterMode = -1;
    int32 LastCardMaxEdge = -1;
    double NextDebugLogAt = 0.0;
    bool bLastNetherModern = false;
};
