#pragma once

#include "CoreMinimal.h"
#include "UnrealClient.h"

namespace BridgeDisplayColor
{
    // Keep in sync with MC_DISPLAY_ENCODING in McGameplayVision.usf. A scene-linear
    // capture (including a photo EXR) is never a display-encoded HDR image.
    enum class EEncoding : int32 { SDR, ScRGB, PQ };

    constexpr EEncoding Encoding(EDisplayOutputFormat Format)
    {
        switch (Format)
        {
        case EDisplayOutputFormat::HDR_ACES_1000nit_ScRGB:
        case EDisplayOutputFormat::HDR_ACES_2000nit_ScRGB:
            return EEncoding::ScRGB;
        case EDisplayOutputFormat::HDR_ACES_1000nit_ST2084:
        case EDisplayOutputFormat::HDR_ACES_2000nit_ST2084:
            return EEncoding::PQ;
        default:
            return EEncoding::SDR;
        }
    }
}
