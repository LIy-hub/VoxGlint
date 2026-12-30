#pragma once

#include "CoreMinimal.h"
#include "BridgeFluidFrame.h"
#include "Components/MeshComponent.h"
#include "BridgeFluidImpacts.generated.h"

struct FMcImpactStream;

// One transient component per active scene. No collision bodies, mesh pool
// slots per particle, or game-thread material changes per impact.
UCLASS(Transient)
class UMcFluidImpactComponent final : public UMeshComponent
{
    GENERATED_BODY()

public:
    UMcFluidImpactComponent();
    TSharedPtr<FMcImpactStream, ESPMode::ThreadSafe> Stream;

private:
    FPrimitiveSceneProxy* CreateSceneProxy() override;
    FBoxSphereBounds CalcBounds(const FTransform& LocalToWorld) const override;
    bool ShouldCreatePhysicsState() const override { return false; }
    bool SupportsWorldPositionOffsetVelocity() const override { return true; }
    int32 GetNumMaterials() const override { return 1; }
};

class FBridgeFluidImpacts final
{
public:
    FBridgeFluidImpacts();
    ~FBridgeFluidImpacts();

    bool Enabled();
    static bool CanTimeWaterBurst();
    bool ReplacesParticle(const FVector& WorldPosition, bool bBubble) const;
    void Reset();
    void Tick(UWorld& World, const BridgeFluid::FFrame& Frame,
        TConstArrayView<BridgeFluid::FContact> Contacts,
        TFunctionRef<void(const BridgeFluid::FContact&)> Secondary);

private:
    struct FState;
    TUniquePtr<FState> State;
    TStrongObjectPtr<UMaterialInterface> Material;
    bool bTriedMaterial = false;
};
