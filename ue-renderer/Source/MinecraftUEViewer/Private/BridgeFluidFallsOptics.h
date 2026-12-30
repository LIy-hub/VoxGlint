#pragma once

#include "CoreMinimal.h"

#if !UE_BUILD_SHIPPING
namespace BridgeFluid { struct FFrame; }
namespace BridgeFluidFalls::Optics
{
    void Record(const BridgeFluid::FFrame& Frame, uint64 Snapshot);
}
#endif
