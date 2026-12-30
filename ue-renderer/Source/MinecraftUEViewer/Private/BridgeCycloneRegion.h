#pragma once
#include "CoreMinimal.h"
#include "BridgeCyclone.h"

class UMaterialInstanceDynamic;
struct FBridgeAtmosphereBus;

class FBridgeCycloneRegion
{
public:
    // World columns are sampled on the game thread, only for a lottery winner.
    bool Update(BridgeCyclone::FInputs Inputs, TFunctionRef<bool()> IsOpenSea);
    void Apply(FBridgeAtmosphereBus& Bus, UMaterialInstanceDynamic* Material, float Scale);
    void Reset();
    int32 Stage() const;
    BridgeLocalCloud::FForcing LowCloudForcing(int32 X, int32 Z) const;

private:
    struct FState;
    TSharedPtr<FState> State;
    TWeakObjectPtr<UMaterialInstanceDynamic> Bound;
    uint32 RejectedId = 0;
    double CheckedAt = 0.;
    void Unbind();
};
