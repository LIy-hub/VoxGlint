#pragma once

#include "CoreMinimal.h"

namespace BridgeFrameSync
{
    // Values 0 and 1 preserve existing saved settings.
    constexpr int32 Full = 0;
    constexpr int32 OneFrame = 1;
    constexpr int32 OverlapRhi = 2;

    constexpr int32 Effective(int32 Mode, bool bLagEnabled)
    {
        if (!bLagEnabled) return Full;
        return Mode == OverlapRhi ? OverlapRhi : OneFrame;
    }

    constexpr int32 Resolve(int32 Requested, bool bThreadedGame, int32 GTSyncType)
    {
        if (Requested == OneFrame) return OneFrame;
        // UE modes <= 0 allow two or more outstanding RHI frames.
        return Requested == OverlapRhi && bThreadedGame && GTSyncType >= 1 ? OverlapRhi : Full;
    }
}
