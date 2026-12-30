#pragma once

#include "CoreMinimal.h"
#include "BridgeLocalCloudField.h"
#include "Templates/Function.h"
#include "UObject/StrongObjectPtr.h"

class AActor;
class UStaticMesh;
class UStaticMeshComponent;
class UMaterialInterface;
class UMaterialInstanceDynamic;
struct FBridgeAtmosphereBus;
class FBridgeCycloneRegion;

// Bounded volume-domain meshes inject droplets into UE's existing fog grid.
// Only the game thread reads surface columns or touches the components.
class FBridgeLocalClouds
{
public:
    using FSample = TFunctionRef<BridgeLocalCloud::FSurface(int32, int32)>;
    void Prepare();
    int32 Update(AActor& Owner, const FBridgeAtmosphereBus& Bus, FVector CameraMC, uint64 Seed,
        bool bEnabled, float Dt, int32 Tier, const FBridgeCycloneRegion& Cyclone, FSample Sample);
    void Reset();
    bool HasVolume() const { return Count > 0; }
private:
    struct FTile
    {
        BridgeLocalCloud::FSite Site;
        BridgeLocalCloud::FForcing Forcing;
        TWeakObjectPtr<UStaticMeshComponent> Mesh;
        TWeakObjectPtr<UMaterialInstanceDynamic> Material;
        float Amount = 0.f;
        bool bMeasured = false;
        void Release();
    };
    TMap<FIntPoint, FTile> Tiles;
    TStrongObjectPtr<UStaticMesh> Hull;
    TStrongObjectPtr<UMaterialInterface> Medium;
    bool bRequested = false;
    float TimeToRefresh = 0;
    int32 Count = 0;
    int32 LastFixture = -1;
    FIntPoint LastCentre{MAX_int32, MAX_int32};
};
