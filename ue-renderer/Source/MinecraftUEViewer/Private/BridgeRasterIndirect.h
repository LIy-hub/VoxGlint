#pragma once

#include "CoreMinimal.h"
#include "BridgeRasterCommon.h"

class UWorld;

// Pure-raster deferred indirect lighting & distant contact shadow pipeline (Priority 10):
//   - Captures opaque base-pass depth into FSharedRenderState::OpaqueDepthByView for shared downstream use
//   - Half-resolution 32-bit Visibility Bitmask SSILVB (directional AO + 1-bounce SSGI)
//   - Half-resolution distant / shadow-edge Screen-Space Shadows
//   - Full-resolution joint bilateral composite + 1-block colored Floodfill surface evaluation + debug views
//   - 1/4-resolution soft firefly-clamped LitScene+LinearDepth history extraction for next-frame reprojection
class FBridgeRasterIndirect final
{
public:
    explicit FBridgeRasterIndirect(UWorld* World, TSharedRef<BridgeRaster::FSharedRenderState> InSharedState);
    ~FBridgeRasterIndirect();

    FBridgeRasterIndirect(const FBridgeRasterIndirect&) = delete;
    FBridgeRasterIndirect& operator=(const FBridgeRasterIndirect&) = delete;

    void UpdateFrame(const BridgeRaster::FFrameContext& Frame);
    void Reset();

private:
    class FView;
    TSharedPtr<FView, ESPMode::ThreadSafe> ViewExtension;
};
