#pragma once

#include "McTerrainRegionComponent.h"
#include "UObject/StrongObjectPtr.h"

class AActor;
class UInstancedStaticMeshComponent;
class UMaterialInterface;
class UStaticMesh;
class UTexture2D;

class FBridgeLumenTerrain final
{
public:
    explicit FBridgeLumenTerrain(AActor* InOwner);
    ~FBridgeLumenTerrain();

    static int32 GetProxyMode();

    void CommitSection(const FIntVector& Section, TConstArrayView<McTerrain::FLumenProxyBox> Boxes, UTexture2D* AlbedoAtlas);
    void RemoveSection(const FIntVector& Section);
    void Update(const FVector& CameraPositionMC, bool bSoftwareLumenActive);
    void Reset();

    int32 ActiveInstanceCount() const { return TotalInstances; }
    int32 ResidentSectionCount() const;

private:
#if WITH_DEV_AUTOMATION_TESTS
    friend class FBridgeLumenTerrainHandoffTest;
#endif

    struct FPreparedBox
    {
        FTransform LocalTransform;
        FLinearColor Albedo;
    };

    struct FSectionEntry
    {
        TArray<McTerrain::FLumenProxyBox> SourceBoxes;
        TArray<FPreparedBox> Boxes;
        TStrongObjectPtr<UInstancedStaticMeshComponent> Component;
        const UTexture2D* SampledAtlas = nullptr;
        bool bResident = false;
        bool bDirty = false;
        bool bGeometryDirty = false;
        bool bSampledAtlasPixels = false;
    };

    bool EnsureAssets();
    void ReleaseComponent(FSectionEntry& Entry);
    void ApplySectionInstances(FSectionEntry& Entry, bool bShouldBeResident);
    void ClearAllInstances();

    AActor* OwnerActor = nullptr;
    TStrongObjectPtr<UStaticMesh> CubeMesh;
    TStrongObjectPtr<UMaterialInterface> ProxyMaterial;
    TMap<FIntVector, FSectionEntry> Sections;
    TSet<FIntVector> DirtySections;
    TArray<FPreparedBox> PrepareScratch;
    FVector WindowCenterMC = FVector::ZeroVector;
    int32 WindowRadiusChunks = 0;
    int32 TotalInstances = 0;
    bool bEnabled = false;
    bool bHasWindow = false;
};
