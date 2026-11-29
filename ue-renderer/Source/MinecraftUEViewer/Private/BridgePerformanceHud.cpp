#include "BridgePerformanceHud.h"

#include "BridgeFrameGeneration.h"
#include "DynamicRHI.h"
#include "Engine/Engine.h"
#include "HAL/PlatformMemory.h"
#include "Misc/ScopeLock.h"
#include "RenderGraphBuilder.h"
#include "RenderTimer.h"
#include "RHICommandList.h"
#include "RHIStats.h"
#include "SceneView.h"

namespace
{
    constexpr double SampleInterval = 0.25;
}

FBridgePerformanceHud::FBridgePerformanceHud(const FAutoRegister& AutoRegister)
    : FSceneViewExtensionBase(AutoRegister)
{
}

void FBridgePerformanceHud::BindBeforeEnginePostInit()
{
    // UE 5.8 broadcasts its post-render delegates in reverse registration order.
    // FSR binds during PostEngineInit, between this probe and the one attached in Update.
    GEngine->GetPostRenderDelegateEx().AddSP(
        StaticCastSharedRef<FBridgePerformanceHud>(AsShared()), &FBridgePerformanceHud::AfterPostRenderDelegates);
}

void FBridgePerformanceHud::Update(bool bVisible)
{
    bEnabled.Store(bVisible);
    if (!bVisible)
    {
        NextSampleAt = 0;
        return;
    }
    bFsrEnabled.Store(BridgeFrameGeneration::IsFsrActive());
    if (!bQueuedPostRenderProbe)
    {
        bQueuedPostRenderProbe = true;
        ENQUEUE_RENDER_COMMAND(BindBridgePostRenderTiming)(
            [Hud = StaticCastSharedRef<FBridgePerformanceHud>(AsShared())](FRHICommandListImmediate&)
            {
                GEngine->GetPostRenderDelegateEx().AddSP(Hud, &FBridgePerformanceHud::BeforePostRenderDelegates);
            });
    }
    const double Now = FPlatformTime::Seconds();
    if (Now < NextSampleAt)
    {
        return;
    }
    NextSampleAt = Now + SampleInterval;

    Sample.GameMs = FPlatformTime::ToMilliseconds(GGameThreadTime);
    Sample.RenderMs = FPlatformTime::ToMilliseconds(GRenderThreadTime);
    Sample.RhiMs = FPlatformTime::ToMilliseconds(GRHIThreadTime);
    Sample.GpuMs = FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles());
    Sample.PresentMs = FPlatformTime::ToMilliseconds(GSwapBufferTime);
    Sample.ProcessCpuPercent = FPlatformTime::GetCPUTime().CPUTimePct;
    Sample.ProcessWorkingSet = FPlatformMemory::GetStats().UsedPhysical;
    FRHIMemoryStats Memory;
    if (GDynamicRHI)
    {
        RHIGetMemoryStats(Memory);
    }
    Sample.VramUsed = Memory.UsedLocal;
    Sample.VramBudget = Memory.BudgetLocal;
    Sample.Draws = GNumDrawCallsRHI[0];
    Sample.Primitives = GNumPrimitivesDrawnRHI[0];

    FScopeLock Lock(&StageLock);
    if (StagesPublishedAt > 0 && Now - StagesPublishedAt < 4 * SampleInterval)
    {
        Sample.GpuStages = PublishedStages;
    }
    else
    {
        Sample.GpuStages.Reset();
    }
}

void FBridgePerformanceHud::PreRenderViewFamily_RenderThread(FRDGBuilder& GraphBuilder, FSceneViewFamily& ViewFamily)
{
    if (!ViewFamily.bIsMainViewFamily || !bEnabled.Load() || !GSupportsTimestampRenderQueries)
    {
        return;
    }
    const double Now = FPlatformTime::Seconds();
    ReadGpuQueries(Now);
    if (GpuFence.IsValid() || Now < NextGpuSampleAt || ViewFamily.Views.Num() != 1 || ViewFamily.EngineShowFlags.PathTracing)
    {
        return;
    }
    NextGpuSampleAt = Now + SampleInterval;
    MeasuredFamily = &ViewFamily;
    MeasuredGraph = &GraphBuilder;
    RecordedMarkers = 0;
    bMeasuringFsr = bFsrEnabled.Load();
    FsrSetupStartCycles = 0;
    FsrRenderSetupMs = 0;
    Mark(GraphBuilder, EMarker::Begin);
}

void FBridgePerformanceHud::PreRenderBasePass_RenderThread(FRDGBuilder& GraphBuilder, bool)
{
    if (&GraphBuilder == MeasuredGraph)
    {
        Mark(GraphBuilder, EMarker::BaseBegin);
    }
}

void FBridgePerformanceHud::PostRenderBasePassDeferred_RenderThread(FRDGBuilder& GraphBuilder, FSceneView& View,
    const FRenderTargetBindingSlots&, TRDGUniformBufferRef<FSceneTextureUniformParameters>)
{
    if (View.Family == MeasuredFamily)
    {
        Mark(GraphBuilder, EMarker::BaseEnd);
    }
}

void FBridgePerformanceHud::PrePostProcessPass_RenderThread(FRDGBuilder& GraphBuilder, const FSceneView& View,
    const FPostProcessingInputs&)
{
    if (View.Family == MeasuredFamily)
    {
        Mark(GraphBuilder, EMarker::PostBegin);
    }
}

void FBridgePerformanceHud::PostRenderViewFamily_RenderThread(FRDGBuilder& GraphBuilder, FSceneViewFamily& ViewFamily)
{
    if (&ViewFamily != MeasuredFamily)
    {
        return;
    }
    Mark(GraphBuilder, EMarker::End);
    MeasuredFamily = nullptr;
    MeasuredGraph = nullptr;
    GpuFence = RHICreateGPUFence(TEXT("BridgePerformanceHud"));
    GraphBuilder.AddPass(RDG_EVENT_NAME("BridgePerformanceFence"), ERDGPassFlags::None,
        [Fence = GpuFence](FRHICommandList& CmdList)
        {
            CmdList.WriteGPUFence(Fence);
        });
}

void FBridgePerformanceHud::BeforePostRenderDelegates(FRDGBuilder& GraphBuilder)
{
    if (&GraphBuilder == MeasuredGraph)
    {
        Mark(GraphBuilder, EMarker::End);
        if (bMeasuringFsr)
        {
            FsrSetupStartCycles = FPlatformTime::Cycles64();
        }
    }
}

void FBridgePerformanceHud::AfterPostRenderDelegates(FRDGBuilder& GraphBuilder)
{
    if (&GraphBuilder == MeasuredGraph && FsrSetupStartCycles != 0)
    {
        FsrRenderSetupMs = FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - FsrSetupStartCycles);
        Mark(GraphBuilder, EMarker::FsrEnd);
    }
}

void FBridgePerformanceHud::Mark(FRDGBuilder& GraphBuilder, EMarker Marker)
{
    const uint32 Index = uint32(Marker);
    if ((RecordedMarkers & (1u << Index)) != 0)
    {
        return;
    }
    FRenderQueryRHIRef& Query = GpuQueries[Index];
    Query = RHICreateRenderQuery(RQT_AbsoluteTime);
    if (Query.IsValid())
    {
        RecordedMarkers |= 1u << Index;
        GraphBuilder.AddPass(RDG_EVENT_NAME("BridgePerformanceTimestamp"), ERDGPassFlags::None,
            [Query](FRHICommandList& CmdList)
            {
                CmdList.EndRenderQuery(Query);
            });
    }
}

void FBridgePerformanceHud::ReadGpuQueries(double Now)
{
    if (!GpuFence.IsValid() || !GpuFence->Poll())
    {
        return;
    }
    GpuFence.SafeRelease();

    constexpr uint32 RealMarkerCount = uint32(EMarker::End) + 1;
    constexpr uint32 RealMarkers = (1u << RealMarkerCount) - 1u;
    uint64 Timestamps[RealMarkerCount];
    bool bValid = (RecordedMarkers & RealMarkers) == RealMarkers;
    for (uint32 Index = 0; bValid && Index < RealMarkerCount; ++Index)
    {
        bValid = RHIGetRenderQueryResult(GpuQueries[Index], Timestamps[Index], false) &&
            (Index == 0 || Timestamps[Index] >= Timestamps[Index - 1]);
    }
    if (bValid)
    {
        // RQT_AbsoluteTime returns microseconds. The stamps describe the graphics queue timeline.
        FGpuStages Stages{
            (Timestamps[1] - Timestamps[0]) * 0.001f,
            (Timestamps[2] - Timestamps[1]) * 0.001f,
            (Timestamps[3] - Timestamps[2]) * 0.001f,
            (Timestamps[4] - Timestamps[3]) * 0.001f
        };
        const uint32 FsrIndex = uint32(EMarker::FsrEnd);
        if ((RecordedMarkers & (1u << FsrIndex)) != 0)
        {
            uint64 GpuEnd;
            if (RHIGetRenderQueryResult(GpuQueries[FsrIndex], GpuEnd, false) && GpuEnd >= Timestamps[4])
            {
                Stages.Fsr = FFsrStages{(GpuEnd - Timestamps[4]) * 0.001f, FsrRenderSetupMs};
            }
        }
        FScopeLock Lock(&StageLock);
        PublishedStages = Stages;
        StagesPublishedAt = Now;
    }
}
