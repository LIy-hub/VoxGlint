#pragma once

#include "CoreMinimal.h"
#include "BridgeFluidLease.h"
#include "GlobalShader.h"
#include "RenderGraphFwd.h"
#include "RHIGPUReadback.h"
#include <atomic>

namespace BridgeFluid::Lease
{
    bool Enabled();
    bool Audit();
    void LogPlan(const FPlan& Plan, uint32 Scene, int32 Impulses, bool bContinuous);

    // All methods except QuietEpoch() are render-thread only. The GT receives
    // one monotonically stamped, completed result, never a buffer or fence.
    class FMonitor
    {
        std::atomic<uint64> Quiet{0};
        FQuietWindow Window;
        TSharedPtr<FRHIGPUBufferReadback, ESPMode::ThreadSafe> Readback;
        uint64 Pending = 0;
        uint64 LastLogged = 0;
        uint64 Dispatches = 0;
    public:
        uint64 QuietEpoch() const { return Quiet.load(std::memory_order_acquire); }
        void Release();
        void Observe(FRDGBuilder& Graph, FGlobalShaderMap* Shaders, const FPlan& Plan,
            float Seconds, int32 Steps, FRDGTextureRef State, FRDGTextureRef Resolved);
    };
}
