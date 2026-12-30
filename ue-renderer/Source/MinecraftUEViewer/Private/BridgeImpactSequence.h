#pragma once

#include "CoreMinimal.h"

#if !UE_BUILD_SHIPPING
// Explicit -BridgeImpactSequence only. All public entry points run on GT.
namespace McImpactSequence
{
    void Dimensions(uint64 Dims);
    void Entry(uint32 Body, const FVector& At, const FVector& Velocity);
    void LegacySpawn();
    void Tick(double Clock, const FVector& Eye, const FVector& Forward, bool bActive, int32 Transport);
    // Sheet / solid droplet / pixel / bubbles and mist. Filter only the render packet.
    int32 DrawMask();
    void Packet(int32 Sheets, int32 Solids, int32 Pixels, int32 Other);
}
#endif
