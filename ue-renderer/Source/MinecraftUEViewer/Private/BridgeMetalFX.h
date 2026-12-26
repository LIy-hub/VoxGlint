#pragma once

#if PLATFORM_MAC
class FSceneViewFamily;
namespace BridgeMetalFX
{
    bool Requested();
    void Attach(FSceneViewFamily& Family);
    bool ConsumeEncoded();
}
#endif
