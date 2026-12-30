#pragma once
#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "BridgeHudState.h"
#include "BridgeGpuHudPoolOwner.h"

class FBridgePerfCommand;
class UCanvas;

// GT GPU HUD adapter. Pool resources are independently retained by queued RT/RHI
// commands; no command captures this owner or the viewer.
class FBridgeGpuHud
{
public:
    bool Apply(BridgeWire::FReader Reader, int32 Size, bool bHasWindow, bool bSingleWindow,
        TFunctionRef<bool(uint32, FIntPoint)> MatchesHudViewport);
    void Poll(TFunctionRef<bool(uint32)> MatchesViewportGeneration, BridgePresentation::FCpuHudState& HudState,
        FBridgePerfCommand& PerfCapture, uint32 Scene);
    void RefreshForDraw(TFunctionRef<bool(uint32)> MatchesViewportGeneration, BridgePresentation::FCpuHudState& HudState,
        FBridgePerfCommand& PerfCapture, uint32 Scene);
    bool HasReady(TFunctionRef<bool(uint32)> MatchesViewportGeneration) const;
    void Draw(UCanvas* Canvas, bool bWriteAlpha, const BridgePresentation::FCpuHudState& HudState,
        FBridgePerfCommand& PerfCapture, uint32 Scene);
    void Reset();
    void Trace(double Now);
private:
    struct FGpuUi;
    TBridgeGpuHudPoolOwner<FGpuUi> PoolOwner;
};
