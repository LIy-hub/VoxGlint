#pragma once

#include "CoreMinimal.h"

namespace McTerrain { struct FSectionData; }

namespace BridgeWaterCurves
{
    // Runs on the decode worker before the immutable section is published.
    // Returns false without changing any stream if the section stays at G1.
    bool Rebuild(McTerrain::FSectionData& Data, const FVector3f& Offset, const FIntVector& Section);
}
