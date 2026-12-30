#pragma once

#include "CoreMinimal.h"

#if !UE_BUILD_SHIPPING
#include "BridgeScenePresentation.h"
#include "BridgeSurfaceWetness.h"
#include "Templates/Function.h"
class UMinecraftWeatherSubsystem;
struct FBridgeTerrainWetnessOwner;

// Synchronous, read-only debug input. Frame-local functions are evaluated at
// the exact former probe read sites, including after optional GPU readback.
struct FWeatherProbeRead
{
    const FBridgeTerrainWetnessOwner& Wetness;
    const BridgeScene::FTerrainWeatherBinding& Binding;
    TFunctionRef<bool()> IsGrounded;
    TFunctionRef<uint32()> ReadTeleportEpoch;
    TFunctionRef<FVector()> ReadFeet;
    TFunctionRef<FVector()> ReadCamera;
    TFunctionRef<FBridgeSurfaceWetness::FMoisture(const FVector&)> SampleMoisture;
};
void PollBridgeWeatherProbe(const UMinecraftWeatherSubsystem& Weather, const FWeatherProbeRead& Source);
#endif
