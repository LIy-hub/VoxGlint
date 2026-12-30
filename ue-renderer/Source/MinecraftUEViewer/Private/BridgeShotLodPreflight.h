#pragma once
#if PLATFORM_WINDOWS || PLATFORM_MAC
#include "BridgeLodContract.h"

namespace BridgeShotLod
{
    inline MinecraftVoxelClipmap::ELodFallbackFlags GetConclusivePreflightFlags(const FLodContractSnapshot& Snapshot)
    {
        using namespace MinecraftVoxelClipmap;
        // Native source negotiation and asynchronous reads can still fill missing source data before capture.
        ELodFallbackFlags Flags = Snapshot.FallbackFlags;
        if (!Snapshot.External.bStreamError) Flags &= ~ELodFallbackFlags::SourceDataMissing;
        // The integrated server may report its startup radius before applying the requested view.
        if (!Snapshot.bNearViewStable) Flags &= ~ELodFallbackFlags::ClientViewMismatch;
        return Flags;
    }
}
#endif
