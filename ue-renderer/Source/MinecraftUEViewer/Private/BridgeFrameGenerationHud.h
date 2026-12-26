#pragma once

#include "RHIResources.h"

class FRenderTarget;
class FViewport;
class SWindow;

namespace BridgeFrameGeneration
{
    void QueueHud(FRenderTarget& Hud, const TSharedRef<SWindow>& Window, const FViewport& Viewport);
    void ReleaseHudOutput();
    FTextureRHIRef RenderFsrHud(SWindow& Window, FRHITexture* BackBuffer);
    FTextureRHIRef RenderXeSSHud(SWindow& Window, FRHITexture* BackBuffer);
    FTextureRHIRef RenderStreamlineHud(SWindow& Window, FRHITexture* BackBuffer);
    bool IsScRGB(EDisplayOutputFormat Format);
}
