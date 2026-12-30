#pragma once

#include "CoreMinimal.h"

class ABridgeViewer;
class UMinecraftWeatherSubsystem;

// Only the viewer lifecycle can install a source. Every later operation has
// to match the current weak identity, even while two actors share a world.
class FBridgeWeatherWriter final
{
    friend class ABridgeViewer;
#if WITH_DEV_AUTOMATION_TESTS
    friend class FBridgeWeatherWriterTest;
#endif
    static void Bind(UMinecraftWeatherSubsystem& Weather, ABridgeViewer& Viewer);
    static void Unbind(UMinecraftWeatherSubsystem& Weather, const ABridgeViewer& Viewer);
    static void Reset(UMinecraftWeatherSubsystem& Weather, const ABridgeViewer& Viewer, bool bHasWorld);
    static bool RecordLightning(UMinecraftWeatherSubsystem& Weather, const ABridgeViewer& Viewer,
        uint32 Scene, uint32 EntityId, uint32 Seed, const FVector& PositionMC, float Remaining);
};
