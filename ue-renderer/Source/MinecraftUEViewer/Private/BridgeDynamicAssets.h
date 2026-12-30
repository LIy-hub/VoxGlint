#pragma once

#include "CoreMinimal.h"
#include "BridgeDynamicSceneState.h"
#include "BridgeDynamicAssets.generated.h"

class UTexture2D;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class UProceduralMeshComponent;
class AActor;
class ACameraActor;
class USceneComponent;
class FBridgePerfCommand;
struct FBridgeWaterArrival;

// A masked copy is needed only for translucent emitter layers or a partial
// material batch. Its transform follows the visible source component.
USTRUCT()
struct FBridgeDynamicReflectionMesh
{
    GENERATED_BODY()

    UPROPERTY()
    TObjectPtr<UProceduralMeshComponent> Mesh = nullptr;
    TArray<BridgeDynamic::FInstance> Instances;
    FVector Origin = FVector::ZeroVector;
};

// Scene-local dynamic asset ownership. The containing Viewer must hold this
// reflected struct as a UPROPERTY, keeping every UObject reference GC tracked.
USTRUCT()
struct FBridgeDynamicAssets
{
    GENERATED_BODY()

public:
    const BridgeDynamic::FSpace& ReadSpace(int32 Space) const { return Scene.ReadSpace(Space); }

    UTexture2D* FindTexture(uint32 Id) const;
    bool HasTexture(uint32 Id) const { return Textures.Contains(Id); }
    int32 TextureCount() const { return Textures.Num(); }
    bool HasReflectedEmitters() const { return bReflectedEmission || bReflectedParticles; }
    int32 DrawCount() const { return Components.Num(); }
    UProceduralMeshComponent* FindDraw(uint64 Key) const;

    // Base materials are actor-lifetime, whereas instance maps are reset per scene.
    void LoadMaterials();
    void UpdateLighting(TFunctionRef<void(UMaterialInstanceDynamic&,bool)> ApplyLightFallback);
    void UpdatePortalTime(TFunctionRef<float()> PortalClock);

    // All scene and mesh mutations remain within the owner. These callbacks
    // are synchronous host policy or resource/predicate inputs only.
    void PresentMeshes(AActor& Host, ACameraActor& Camera, BridgeWire::ELocalPlayerView LocalPlayerView,
        float& HandVerticalFov, FBridgePerfCommand& PerfCapture, const bool& bTrace,
        TFunctionRef<uint32()> SceneSerial,
        TFunctionRef<UTexture2D*()> BlockAtlas, TFunctionRef<float()> PortalClock,
        TFunctionRef<void(UMaterialInstanceDynamic&,bool)> ApplyLightFallback,
        TFunctionRef<USceneComponent*()> GetHandParent,
        TFunctionRef<USceneComponent*()> GetLocalPlayerRoot,
        TFunctionRef<bool(bool)> ShowHand, TFunctionRef<bool(bool)> HideLocalPlayer,
        TFunctionRef<bool(const FVector&, bool)> ReplacesWaterParticle,
        TConstArrayView<FBridgeWaterArrival> Arrivals);
    bool CanAddMesh(int32 Space, uint32 Id, int32 Count, int32 InstanceLimit, int32 VertexLimit) const
    {
        return Scene.CanAddMesh(Space, Id, Count, InstanceLimit, VertexLimit);
    }
    void AddMesh(int32 Space, uint32 Id, BridgeDynamic::FMesh Mesh, int32 Count)
    {
        Scene.AddMesh(Space, Id, MoveTemp(Mesh), Count);
    }
    void ReplaceBatch(int32 Space, BridgeDynamic::FBatch Batch, const TSet<uint32>& Referenced,
        TFunctionRef<void(const BridgeDynamic::FBatch&, const BridgeDynamic::FBatch*)> Notify)
    {
        Scene.ReplaceBatch(Space, MoveTemp(Batch), Referenced, Notify);
    }
    int64 TexturePixels() const { return Scene.GetTexturePixels(); }
    bool ApplyTextureRows(uint32 Id, int32 Width, int32 Height, int32 First, int32 Rows,
        int64 RowBytes, const uint8* Pixels,
        TFunctionRef<void(uint64, UMaterialInstanceDynamic*, UTexture2D*)> Bind,
        TFunctionRef<void()> OnReplacement);
    bool AbortTexture(uint32 Id) { return Scene.AbortTexture(Id); }

    // Caller's predicate uses existing material-key bit interpretation.
    // Keep old components, material and texture release order. The owner
    // does not assert that ReleaseResource implies GPU completion.
    bool EvictTexture(uint32 Id, TFunctionRef<bool(uint64,uint32)> UsesTexture,
        TFunctionRef<uint32(uint64)> SpaceId, TFunctionRef<void()> OnTextureEvicted);
    void Reset();

private:
    void VisitMaterials(TFunctionRef<void(uint64, UMaterialInstanceDynamic*)> Visit) const;
    void AddMaterial(uint64 Key, UMaterialInstanceDynamic* Material);
    UMaterialInstanceDynamic* FindMaterial(uint64 Key) const;
    UProceduralMeshComponent* FindRigid(uint32 Part) const;
    void AddRigid(uint32 Part, UProceduralMeshComponent* Component);
    void AddDraw(uint64 Key, UProceduralMeshComponent* Component);
    bool HasDraw(uint64 Key) const { return Components.Contains(Key); }
    void RemoveDraw(uint64 Key);
    void RemoveReflectionMesh(UProceduralMeshComponent* Source);
    void PresentParticleReflections(AActor& Host, const FVector& Eye, int32 Range, int32 Budget,
        TFunctionRef<UTexture2D*()> BlockAtlas, TFunctionRef<float()> PortalClock,
        TFunctionRef<void(UMaterialInstanceDynamic&,bool)> ApplyLightFallback);
    FVector ParticleReflectionEye = FVector::ZeroVector;
    bool bReflectedEmission = false;
    bool bReflectedParticles = false;
    int32 ParticleReflectionRange = INDEX_NONE;
    int32 ParticleReflectionBudget = 0;
    uint32 ParticleReflectionBatch = 0;
    void RemoveUnreferencedRigid(const TSet<uint32>& Referenced, uint32 SceneSerial);
#if WITH_DEV_AUTOMATION_TESTS
    friend struct FBridgeDynamicAssetsTestAccess;
#endif
    UMaterialInstanceDynamic* GetDynamicMaterial(AActor& Host, uint64 Key,
        TFunctionRef<UTexture2D*()> BlockAtlas, TFunctionRef<float()> PortalClock,
        TFunctionRef<void(UMaterialInstanceDynamic&,bool)> ApplyLightFallback);
    BridgeDynamic::FSceneState Scene;
    UPROPERTY()
    TArray<TObjectPtr<UMaterialInterface>> DynamicMaterialBases;
    UPROPERTY()
    TArray<TObjectPtr<UMaterialInterface>> ParticleMaterialBases;
    UPROPERTY()
    TMap<uint32, TObjectPtr<UTexture2D>> Textures;
    UPROPERTY()
    TMap<uint32, TObjectPtr<UProceduralMeshComponent>> Rigid;
    UPROPERTY()
    TMap<uint64, TObjectPtr<UMaterialInstanceDynamic>> Materials;
    UPROPERTY()
    TMap<uint64, TObjectPtr<UProceduralMeshComponent>> Components;
    UPROPERTY()
    TMap<TObjectPtr<UProceduralMeshComponent>, FBridgeDynamicReflectionMesh> ReflectionMeshes;
};
