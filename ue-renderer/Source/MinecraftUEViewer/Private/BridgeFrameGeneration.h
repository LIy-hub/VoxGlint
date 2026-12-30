#pragma once

#include "CoreMinimal.h"

namespace BridgeFrameGeneration
{
    struct FStatus
    {
        int32 Backend = 0;
        int32 SupportedModes = 0;
        int32 Multiplier = 0;
        bool bRestartRequired = false;

        bool operator==(const FStatus&) const = default;
    };

    void ConfigureStartup(int32 Backend);
    void PrepareGameViewport();
    // Borrowed native swap chain. Query on the game thread, never retain across a resize.
    void* GetGameSwapchain();
    // Suspend immediately while the viewport and the native swap chain change formats.
    // The next Update after resuming re-evaluates support without losing the user's preference.
    void SetDisplayTransition(bool bTransitioning);
    FStatus Update(int32 RequestedBackend, int32 RequestedMultiplier);
    // Unset when frame generation is off; zero when output timing is unavailable.
    TOptional<float> GetPresentedFPS();
    bool IsFsrActive();
    FString TraceStatus();
    bool UsesIsolatedHud();
    const TCHAR* Name(int32 Backend);
}
