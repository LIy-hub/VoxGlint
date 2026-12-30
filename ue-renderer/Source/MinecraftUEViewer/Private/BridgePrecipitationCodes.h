#pragma once

#include "CoreTypes.h"

namespace BridgeWire
{
    // Two-bit biome codes from PrecipType(). The public weather enum
    // reserves zero for Unknown and must not be cast to these values.
    inline constexpr uint8 PrecipNone = 0;
    inline constexpr uint8 PrecipRain = 1;
    inline constexpr uint8 PrecipSnow = 2;
}
