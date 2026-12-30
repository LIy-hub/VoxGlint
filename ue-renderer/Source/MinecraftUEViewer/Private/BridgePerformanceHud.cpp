#include "BridgePerformanceHud.h"
#include "BridgeSessionPerf.h"

#include "BridgeFrameGeneration.h"
#include "DynamicRHI.h"
#include "Engine/Engine.h"
#include "GPUProfiler.h"
#include "HAL/PlatformMemory.h"
#include "Misc/CommandLine.h"
#include "Misc/ScopeLock.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "RenderGraphBuilder.h"
#include "RenderTimer.h"
#include "RHICommandList.h"
#include "RHIStats.h"
#include "SceneView.h"

#if STATS && HAS_GPU_STATS && RDG_EVENTS
#include "Stats/StatsData.h"
#include "Tasks/Pipe.h"
extern CORE_API UE::Tasks::FPipe GStatsPipe;
DECLARE_DWORD_COUNTER_STAT(TEXT("Bridge HUD sample"), STAT_BridgeHudSample, STATGROUP_RHI);
#endif

namespace
{
    constexpr double SampleInterval = 0.25;

#if STATS && HAS_GPU_STATS && RDG_EVENTS
    using namespace UE::RHI::GPUProfiler;
    using FGpuStages = FBridgePerformanceHud::FGpuStages;

    // UE 5.8 emits the graphics queue counters together in one end-of-pipe packet.
    // Tag the packet rather than pairing a delayed timestamp with the most recent frame.
    struct FSampleTag final : FGPUStat
    {
        const int64 Id;
        explicit FSampleTag(int64 InId) : FGPUStat(TEXT("BridgeHudSample"), TEXT("BridgeHudSample"), nullptr), Id(InId)
        {
            bEmitToEngineStats = false;
        }

        EOnTimingResultsAction OnTimingResults(FQueue Queue, double, double, double) override
        {
            if (Queue == FQueue(FQueue::EType::Graphics, 0, 0))
            {
                FEndOfPipeStats::Get()->AddMessage(GET_STATFNAME(STAT_BridgeHudSample), EStatOperation::Set, Id);
            }
            return EOnTimingResultsAction::Delete;
        }
    };

    using FLighting = FGpuStages::FLighting;
    struct FCounter
    {
        const TCHAR* DisplayName;
        float FLighting::* Bucket;
    };
    constexpr FCounter Counters[] = {
        {TEXT("Shadow Depths"), &FLighting::ShadowMs},
        {TEXT("Shadow Projection"), &FLighting::ShadowMs},
        {TEXT("LumenScreenProbeGather"), &FLighting::LumenMs},
        {TEXT("LumenReflections"), &FLighting::LumenMs},
        {TEXT("MegaLights"), &FLighting::MegaLightsMs},
        {TEXT("MegaLightsFrontLayerTranslucency"), &FLighting::MegaLightsMs},
        {TEXT("VolumetricCloud"), &FLighting::CloudFogMs},
        {TEXT("VolumetricFog"), &FLighting::CloudFogMs},
        {TEXT("VolCloudReconstruction"), &FLighting::CloudFogMs},
        {TEXT("VolCloudComposeOverScene"), &FLighting::CloudFogMs},
        {TEXT("SingleLayerWater"), &FLighting::WaterTransMs},
        {TEXT("Translucency"), &FLighting::WaterTransMs},
        {TEXT("FrontLayerTranslucencyGBuffer"), &FLighting::WaterTransMs},
        {TEXT("SkyAtmosphere"), &FLighting::SkyMs},
        {TEXT("BridgeLightShafts"), &FLighting::SkyMs},
        {TEXT("BridgeWaterLumen"), nullptr},
    };
    static_assert(UE_ARRAY_COUNT(Counters) <= 32);

    // The 5.8 counters aggregate a whole queue frame. Exclude any name also used
    // outside our two markers. Such work stays in the timestamp residual.
    struct FHudScopes : FRDGScopeState
    {
        static FRHIBreadcrumbList& GetList(FRDGBuilder& Graph)
        {
            return Graph.*(&FHudScopes::LocalBreadcrumbList);
        }

        static uint32 SelectCounters(FRDGBuilder& Graph, uint32 Begin, uint32 End)
        {
            static FGPUStat WaterReflections(TEXT("BridgeWaterLumen"), TEXT("BridgeWaterLumen"), nullptr);
            static FGPUStat LightShafts(TEXT("BridgeLightShafts"), TEXT("BridgeLightShafts"), nullptr);
            FRHIBreadcrumbList& List = GetList(Graph);
            uint32 Inside = 0;
            uint32 Outside = 0;
            bool bInRange = false;
            // The deferred graph is still being built on the render thread. Preserve
            // the order and identity of every node for AttachBreadcrumbSubTree.
            for (FRHIBreadcrumbNode* Node : List.IterateAndUnlink())
            {
                List.Append(Node);
                if (Node->ID == End)
                {
                    bInRange = false;
                }
                // SingleLayerWater includes LumenReflections. Time the existing wrapper
                // to count the nested work only under Lumen, without a new render query.
                if (bInRange && !Node->GPUStat)
                {
                    const TCHAR* Name = Node->GetTCHARNoFormat();
                    if (FCString::Strcmp(Name, TEXT("SLW::LumenReflections")) == 0)
                    {
                        Node->GPUStat = &WaterReflections;
                    }
                    else if (FCString::Strcmp(Name, TEXT("LightShafts (Occlusion)")) == 0)
                    {
                        Node->GPUStat = &LightShafts;
                    }
                }
                if (Node->GPUStat)
                {
                    for (uint32 Index = 0; Index < UE_ARRAY_COUNT(Counters); ++Index)
                    {
                        if (FCString::Strcmp(Node->GPUStat->DisplayName, Counters[Index].DisplayName) == 0)
                        {
                            (bInRange ? Inside : Outside) |= 1u << Index;
                            break;
                        }
                    }
                }
                if (Node->ID == Begin)
                {
                    bInRange = true;
                }
            }
            return bInRange ? 0 : Inside & ~Outside;
        }
    };

    const FStatPacket* FindSample(int64 Id)
    {
        const FStatsThreadState& State = FStatsThreadState::GetLocalState();
        const FName Tag(TEXT("STAT_BridgeHudSample"));
        for (const auto& Frame : State.History)
        {
            for (const FStatPacket* Packet : Frame.Value.Packets)
            {
                if (Packet->ThreadType != EThreadType::EndOfPipe)
                {
                    continue;
                }
                for (const FStatMessage& Msg : Packet->StatMessages)
                {
                    if (Msg.NameAndInfo.GetField<EStatDataType>() == EStatDataType::ST_int64 &&
                        Msg.GetValue_int64() == Id && Msg.NameAndInfo.GetShortName() == Tag)
                    {
                        return Packet;
                    }
                }
            }
        }
        return nullptr;
    }

    void ReadLighting(FGpuStages& Stages, int64 Id, uint32 Mask)
    {
        const FStatPacket* Packet = FindSample(Id);
        if (!Packet)
        {
            return;
        }
        // Read only graphics-queue busy times. Async compute may overlap; wait
        // time, bubbles and uncategorized passes are already in LightingMs.
        static const auto Names = []
        {
            TStaticArray<FName, UE_ARRAY_COUNT(Counters)> Result;
            for (uint32 Index = 0; Index < UE_ARRAY_COUNT(Counters); ++Index)
            {
                Result[Index] = FName(*FString::Printf(TEXT("STAT_GPU0_Graphics0_%s"), Counters[Index].DisplayName));
            }
            return Result;
        }();
        FLighting Result;
        float WaterLumen = 0;
        bool bMatched = false;
        const bool bCollectPasses = BridgeSessionPerf::Enabled();
        FString PassLine;
        for (const FStatMessage& Msg : Packet->StatMessages)
        {
            if (Msg.NameAndInfo.GetField<EStatDataType>() != EStatDataType::ST_double)
            {
                continue;
            }
            const int32 StatKind = Msg.NameAndInfo.GetRawName().GetNumber();
            const bool bBusy = StatKind == int32(FGPUStat::EType::Busy);
            const bool bWait = StatKind == int32(FGPUStat::EType::Wait);
            if (!bBusy && !bWait)
            {
                continue;
            }
            const FName Name = Msg.NameAndInfo.GetShortName();
            const double Val = Msg.GetValue_double();
            if (bCollectPasses && Val >= 0.02)
            {
                const FString S = Name.ToString();
                if (S.StartsWith(TEXT("STAT_GPU0_")))
                {
                    // STAT_GPU0_Graphics0_<Pass> / STAT_GPU0_Compute0_<Pass> / STAT_GPU0_Copy0_<Pass>
                    FString Rest = S.Mid(10).Replace(TEXT("\t"), TEXT(" ")).Replace(TEXT(";"), TEXT(" "));
                    if (!PassLine.IsEmpty()) PassLine += TEXT(";");
                    PassLine.Appendf(TEXT("%c:%s=%.4f"), bWait ? TEXT('W') : TEXT('B'), *Rest, Val);
                }
            }
            if (!bBusy) continue;
            for (uint32 Index = 0; Index < UE_ARRAY_COUNT(Counters); ++Index)
            {
                if ((Mask & (1u << Index)) && Names[Index] == Name)
                {
                    const auto Bucket = Counters[Index].Bucket;
                    (Bucket ? Result.*Bucket : WaterLumen) += float(Val);
                    bMatched = true;
                    break;
                }
            }
        }
        if (bCollectPasses && !PassLine.IsEmpty())
        {
            BridgeSessionPerf::GpuPasses(Stages.SessionFrame, MoveTemp(PassLine));
        }
        if (Result.LumenMs > 0 && Result.WaterTransMs > 0)
        {
            Result.WaterTransMs -= WaterLumen;
        }
        Result.OtherMs = Stages.LightingMs - Result.ShadowMs - Result.LumenMs - Result.MegaLightsMs
            - Result.CloudFogMs - Result.WaterTransMs - Result.SkyMs;
        if (bMatched && Result.WaterTransMs >= 0 && Result.OtherMs >= 0)
        {
            Stages.Lighting = Result;
        }
    }
#endif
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
    bEnabled.Store(bVisible || BridgeSessionPerf::Enabled());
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
    if (!ViewFamily.bIsMainViewFamily || !bEnabled.Load())
    {
        return;
    }
    const double Now = FPlatformTime::Seconds();
    if (BridgeSessionPerf::Enabled() && ViewFamily.Views.Num() == 1)
    {
        RtFamily = &ViewFamily;
        RtGraph = &GraphBuilder;
        RtFrame = ViewFamily.FrameCounter;
        RtPreView = Now;
        RtPreBase = RtPostBase = RtPrePost = 0;
    }
    if (!GSupportsTimestampRenderQueries)
    {
        return;
    }
    ReadGpuQueries(Now);
    if (GpuFence.IsValid() || Now < NextGpuSampleAt || ViewFamily.Views.Num() != 1 || ViewFamily.EngineShowFlags.PathTracing)
    {
        return;
    }
    NextGpuSampleAt = Now + (BridgeSessionPerf::Enabled() ? 0.0 : SampleInterval);
    SourceFrame = ViewFamily.FrameCounter;
    MeasuredFamily = &ViewFamily;
    MeasuredGraph = &GraphBuilder;
    RecordedMarkers = 0;
    BaseEndScope = 0;
    LightingSample = 0;
    LightingCounters = 0;
    bMeasuringFsr = bFsrEnabled.Load();
    FsrSetupStartCycles = 0;
    FsrRenderSetupMs = 0;
    Mark(GraphBuilder, EMarker::Begin);
}

void FBridgePerformanceHud::PreRenderBasePass_RenderThread(FRDGBuilder& GraphBuilder, bool)
{
    if (&GraphBuilder == RtGraph && RtPreBase == 0)
    {
        RtPreBase = FPlatformTime::Seconds();
    }
    if (&GraphBuilder == MeasuredGraph)
    {
        Mark(GraphBuilder, EMarker::BaseBegin);
    }
}

void FBridgePerformanceHud::PostRenderBasePassDeferred_RenderThread(FRDGBuilder& GraphBuilder, FSceneView& View,
    const FRenderTargetBindingSlots&, TRDGUniformBufferRef<FSceneTextureUniformParameters>)
{
    if (View.Family == RtFamily && RtPostBase == 0)
    {
        RtPostBase = FPlatformTime::Seconds();
    }
    if (View.Family == MeasuredFamily)
    {
        Mark(GraphBuilder, EMarker::BaseEnd);
#if STATS && HAS_GPU_STATS && RDG_EVENTS
        if (const auto* Last = FHudScopes::GetList(GraphBuilder).Last; Last && !BaseEndScope)
        {
            BaseEndScope = Last->ID;
        }
#endif
    }
}

void FBridgePerformanceHud::PrePostProcessPass_RenderThread(FRDGBuilder& GraphBuilder, const FSceneView& View,
    const FPostProcessingInputs&)
{
    if (View.Family == RtFamily && RtPrePost == 0)
    {
        RtPrePost = FPlatformTime::Seconds();
    }
    if (View.Family == MeasuredFamily)
    {
#if STATS && HAS_GPU_STATS && RDG_EVENTS
        FRHIBreadcrumbNode* Parent = GraphBuilder.CurrentBreadcrumbRef;
        RDG_EVENT_SCOPE_CONDITIONAL(GraphBuilder, BaseEndScope && !LightingSample, "BridgeHudSample");
#endif
        Mark(GraphBuilder, EMarker::PostBegin);
#if STATS && HAS_GPU_STATS && RDG_EVENTS
        if (GraphBuilder.CurrentBreadcrumbRef != Parent && (RecordedMarkers & (1u << uint32(EMarker::PostBegin))))
        {
            LightingSample = GraphBuilder.CurrentBreadcrumbRef->ID;
            GraphBuilder.CurrentBreadcrumbRef->GPUStat = new FSampleTag(LightingSample);
        }
#endif
    }
}

void FBridgePerformanceHud::PostRenderViewFamily_RenderThread(FRDGBuilder& GraphBuilder, FSceneViewFamily& ViewFamily)
{
    if (&ViewFamily == RtFamily)
    {
        BridgeSessionPerf::RtStages(RtFrame, RtPreView, RtPreBase, RtPostBase, RtPrePost, FPlatformTime::Seconds());
        RtFamily = nullptr;
        RtGraph = nullptr;
    }
    if (&ViewFamily != MeasuredFamily)
    {
        return;
    }
    Mark(GraphBuilder, EMarker::End);
#if STATS && HAS_GPU_STATS && RDG_EVENTS
    if (LightingSample)
    {
        LightingCounters = FHudScopes::SelectCounters(GraphBuilder, BaseEndScope, LightingSample);
    }
#endif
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

    constexpr uint32 RealMarkerCount = uint32(EMarker::End) + 1;
    constexpr uint32 RealMarkers = (1u << RealMarkerCount) - 1u;
    uint64 Timestamps[RealMarkerCount];
    bool bValid = (RecordedMarkers & RealMarkers) == RealMarkers;
    for (uint32 Index = 0; bValid && Index < RealMarkerCount; ++Index)
    {
        // Metal can signal its shared event before the submission thread resolves queries.
        // Keep the same batch for a later frame without blocking the render thread.
        if (!RHIGetRenderQueryResult(GpuQueries[Index], Timestamps[Index], false))
        {
            if (Now > NextGpuSampleAt + 1.0) GpuFence.SafeRelease();
            return;
        }
        bValid = Index == 0 || Timestamps[Index] >= Timestamps[Index - 1];
    }
    GpuFence.SafeRelease();
    if (bValid)
    {
        // RQT_AbsoluteTime returns microseconds. The stamps describe the graphics queue timeline.
        BridgeSessionPerf::GPU(SourceFrame, Timestamps);
        FGpuStages Stages{
            (Timestamps[1] - Timestamps[0]) * 0.001f,
            (Timestamps[2] - Timestamps[1]) * 0.001f,
            (Timestamps[3] - Timestamps[2]) * 0.001f,
            (Timestamps[4] - Timestamps[3]) * 0.001f
        };
        Stages.SessionFrame = SourceFrame;
        const uint32 FsrIndex = uint32(EMarker::FsrEnd);
        if ((RecordedMarkers & (1u << FsrIndex)) != 0)
        {
            uint64 GpuEnd;
            if (RHIGetRenderQueryResult(GpuQueries[FsrIndex], GpuEnd, false) && GpuEnd >= Timestamps[4])
            {
                Stages.Fsr = FFsrStages{(GpuEnd - Timestamps[4]) * 0.001f, FsrRenderSetupMs};
            }
        }
#if STATS && HAS_GPU_STATS && RDG_EVENTS
        if (LightingCounters || (LightingSample && BridgeSessionPerf::Enabled()))
        {
            GStatsPipe.Launch(UE_SOURCE_LOCATION,
                [Hud = StaticCastSharedRef<FBridgePerformanceHud>(AsShared()), Stages, Now, Id = LightingSample, Mask = LightingCounters]() mutable
                {
                    ReadLighting(Stages, Id, Mask);
                    Hud->Publish(Stages, Now);
                });
            return;
        }
#endif
        Publish(Stages, Now);
    }
}

void FBridgePerformanceHud::Publish(FGpuStages Stages, double Now)
{
    if (BridgeSessionPerf::Enabled() && Stages.Lighting)
    {
        const auto& Fx = Stages.Lighting.GetValue();
        BridgeSessionPerf::Lighting(Stages.SessionFrame, FString::Printf(TEXT("%.6f\t%.6f\t%.6f\t%.6f\t%.6f\t%.6f\t%.6f"),
            Fx.ShadowMs, Fx.LumenMs, Fx.MegaLightsMs, Fx.CloudFogMs, Fx.WaterTransMs, Fx.SkyMs, Fx.OtherMs));
    }
    static const bool bTraceStages = FParse::Param(FCommandLine::Get(), TEXT("BridgeTraceGpuStages"));
    if (bTraceStages)
    {
        UE_LOG(LogTemp, Display, TEXT("HUD GPU Setup %.3f Base %.3f Light/FX %.3f Post %.3f ms"),
            Stages.SetupMs, Stages.BaseMs, Stages.LightingMs, Stages.PostMs);
    }
    static const bool bTrace = FParse::Param(FCommandLine::Get(), TEXT("BridgeHudTrace"));
    if (bTrace)
    {
        if (const auto& Fx = Stages.Lighting)
        {
            UE_LOG(LogTemp, Display, TEXT("BridgeHUD FX=%.6f Shadow=%.6f Lumen=%.6f ML=%.6f Cloud/Fog=%.6f Water/Trans=%.6f Sky=%.6f Other=%.6f"),
                Stages.LightingMs, Fx->ShadowMs, Fx->LumenMs, Fx->MegaLightsMs, Fx->CloudFogMs, Fx->WaterTransMs, Fx->SkyMs, Fx->OtherMs);
        }
        else
        {
            UE_LOG(LogTemp, Display, TEXT("BridgeHUD FX=%.6f unavailable"), Stages.LightingMs);
        }
    }
    FScopeLock Lock(&StageLock);
    PublishedStages = Stages;
    StagesPublishedAt = Now;
}
