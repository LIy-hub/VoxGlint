#include "BridgeFluidLeaseMonitor.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "ShaderParameterStruct.h"

namespace BridgeFluid::Lease
{
    static TAutoConsoleVariable<int32> CVarLeases(TEXT("mc.Fluid.Leases"), 0,
        TEXT("Enable asynchronous local ripple sleep and release. 0 preserves the fixed activity window."));

    bool Enabled() { return CVarLeases.GetValueOnGameThread() != 0; }

    bool Audit()
    {
#if !UE_BUILD_SHIPPING
        static const bool bAudit = FParse::Param(FCommandLine::Get(), TEXT("BridgeFluidLeaseAudit"));
        return bAudit;
#else
        return false;
#endif
    }

    void LogPlan(const FPlan& Plan, uint32 Scene, int32 Impulses, bool bContinuous)
    {
        if (!Plan.bChange) return;
        UE_CLOG(Plan.Phase == EPhase::Denied, LogTemp, Warning,
            TEXT("FluidLease denied scene=%u epoch=%llu"), Scene, Plan.Epoch);
        if (!Audit()) return;
        static const TCHAR* const Names[] = {
            TEXT("free"), TEXT("live"), TEXT("drain"), TEXT("sleep"), TEXT("denied")};
        UE_LOG(LogTemp, Display, TEXT("FluidLeaseGT epoch=%llu scene=%u state=%s size=%d layers=%d age=%d ")
            TEXT("flow=%d pulse=%d continuous=%d reset=%d grow=%d trim=%d history=%llu working=%llu us=%llu"),
            Plan.Epoch, Scene, Names[int32(Plan.Phase)], Plan.Shape.Size, Plan.Shape.Layers,
            Plan.Shape.bAge, Plan.Shape.bFlow, Impulses, bContinuous, Plan.bReset, Plan.bGrow,
            Plan.bTrimmed, uint64(Plan.Resident()), uint64(Plan.WorkingSet()), uint64(FPlatformTime::Seconds()*1000000.));
    }

    class FFluidLeaseActivityCS : public FGlobalShader
    {
        DECLARE_GLOBAL_SHADER(FFluidLeaseActivityCS);
        SHADER_USE_PARAMETER_STRUCT(FFluidLeaseActivityCS, FGlobalShader);
        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float2>, LeaseState)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, LeaseSurface)
            SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, OutLeaseActivity)
        END_SHADER_PARAMETER_STRUCT()
        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
        {
            return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM5);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FFluidLeaseActivityCS,
        "/MinecraftUEViewer/Private/McFluidLeaseActivity.usf", "FluidLeaseActivityCS", SF_Compute);

    void FMonitor::Release()
    {
        Readback.Reset();
        Pending = 0;
        Quiet.store(0, std::memory_order_release);
        Window = {};
        UE_CLOG(Audit(), LogTemp, Display, TEXT("FluidLeaseReadback owned=%d pending=%llu dispatch=%llu"),
            int32(Readback.IsValid()), Pending, Dispatches);
    }

    void FMonitor::Observe(FRDGBuilder& Graph, FGlobalShaderMap* Shaders, const FPlan& Plan,
        float Seconds, int32 Steps, FRDGTextureRef State, FRDGTextureRef Resolved)
    {
        ++Dispatches;
        if (Audit() && (Plan.Epoch != LastLogged || Dispatches % 24 == 0))
        {
            UE_LOG(LogTemp, Display, TEXT("FluidLeaseRT epoch=%llu dispatch=%llu steps=%d size=%d layers=%d us=%llu"),
                Plan.Epoch, Dispatches, Steps, Plan.Shape.Size, Plan.Shape.Layers,
                uint64(FPlatformTime::Seconds()*1000000.));
            LastLogged = Plan.Epoch;
        }
        if (Plan.Phase != EPhase::Draining) return;
        if (Pending)
        {
            if (!Readback->IsReady()) return;
            uint32 Activity = 8;
            if (const uint32* Result = static_cast<const uint32*>(Readback->Lock(sizeof(uint32))))
            {
                Activity = *Result;
                Readback->Unlock();
            }
            if (Pending == Plan.Epoch && Window.Complete(Pending, Activity))
                Quiet.store(Pending, std::memory_order_release);
            UE_CLOG(Audit(), LogTemp, Display,
                TEXT("FluidLeaseEnergy epoch=%llu flags=%u consecutive=%d"), Pending, Activity, Window.Consecutive);
            Pending = 0;
        }
        if (QuietEpoch() == Plan.Epoch || !Window.Due(Plan.Epoch, Seconds)) return;
        // One 32-bit reduction, never one readback per tile or per frame.
        if (!Readback)
            Readback = MakeShared<FRHIGPUBufferReadback, ESPMode::ThreadSafe>(TEXT("MinecraftWater.LeaseReadback"));
        auto* Flags = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), 1),
            TEXT("MinecraftWater.LeaseActivity"));
        auto* Params = Graph.AllocParameters<FFluidLeaseActivityCS::FParameters>();
        Params->LeaseState = State;
        Params->LeaseSurface = Resolved;
        Params->OutLeaseActivity = Graph.CreateUAV(Flags);
        AddClearUAVPass(Graph, Params->OutLeaseActivity, 0u);
        const FIntPoint Extent = State->Desc.Extent;
        check(Extent == FIntPoint(Plan.Shape.Size, Plan.Shape.Size * Plan.Shape.Layers));
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("WaterLeaseActivity"),
            TShaderMapRef<FFluidLeaseActivityCS>(Shaders), Params, FIntVector(Extent.X / 8, Extent.Y / 8, 1));
        Pending = Plan.Epoch;
        AddEnqueueCopyPass(Graph, Readback.Get(), Flags, sizeof(uint32));
        Graph.AddPostExecuteCallback([KeepAlive = Readback]() { (void)KeepAlive; });
    }
}
