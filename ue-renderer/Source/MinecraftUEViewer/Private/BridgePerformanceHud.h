#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"
#include "SceneViewExtension.h"

class FBridgePerformanceHud final : public FSceneViewExtensionBase
{
public:
    struct FFsrStages
    {
        float GpuPrepareMs = 0;
        float RenderSetupMs = 0;
    };

    struct FGpuStages
    {
        struct FLighting
        {
            float ShadowMs = 0;
            float LumenMs = 0;
            float MegaLightsMs = 0;
            float CloudFogMs = 0;
            float WaterTransMs = 0;
            float SkyMs = 0;
            float OtherMs = 0;
        };
        float SetupMs = 0;
        float BaseMs = 0;
        float LightingMs = 0;
        float PostMs = 0;
        TOptional<FFsrStages> Fsr;
        TOptional<FLighting> Lighting;
        uint64 SessionFrame = 0;
    };

    struct FSample
    {
        float GameMs = 0;
        float RenderMs = 0;
        float RhiMs = 0;
        float GpuMs = 0;
        float PresentMs = 0;
        float ProcessCpuPercent = 0;
        uint64 ProcessWorkingSet = 0;
        uint64 VramUsed = 0;
        uint64 VramBudget = 0;
        int32 Draws = 0;
        int32 Primitives = 0;
        TOptional<FGpuStages> GpuStages;
    };

    explicit FBridgePerformanceHud(const FAutoRegister& AutoRegister);

    void BindBeforeEnginePostInit();
    void Update(bool bVisible);
    const FSample& GetSample() const { return Sample; }
    void PreRenderViewFamily_RenderThread(FRDGBuilder& GraphBuilder, FSceneViewFamily& ViewFamily) override;
    void PreRenderBasePass_RenderThread(FRDGBuilder& GraphBuilder, bool bDepthBufferIsPopulated) override;
    void PostRenderBasePassDeferred_RenderThread(FRDGBuilder& GraphBuilder, FSceneView& View,
        const FRenderTargetBindingSlots& RenderTargets, TRDGUniformBufferRef<FSceneTextureUniformParameters> SceneTextures) override;
    void PrePostProcessPass_RenderThread(FRDGBuilder& GraphBuilder, const FSceneView& View,
        const FPostProcessingInputs& Inputs) override;
    void PostRenderViewFamily_RenderThread(FRDGBuilder& GraphBuilder, FSceneViewFamily& ViewFamily) override;

private:
    enum class EMarker : uint8 { Begin, BaseBegin, BaseEnd, PostBegin, End, FsrEnd, Count };
    static constexpr uint32 MarkerCount = uint32(EMarker::Count);
    void BeforePostRenderDelegates(FRDGBuilder& GraphBuilder);
    void AfterPostRenderDelegates(FRDGBuilder& GraphBuilder);
    void Mark(FRDGBuilder& GraphBuilder, EMarker Marker);
    void ReadGpuQueries(double Now);
    void Publish(FGpuStages Stages, double Now);

    FSample Sample;
    double NextSampleAt = 0;
    bool bQueuedPostRenderProbe = false;
    TAtomic<bool> bEnabled{false};
    TAtomic<bool> bFsrEnabled{false};

    // Only the published values are shared with the game thread.
    FCriticalSection StageLock;
    FGpuStages PublishedStages;
    double StagesPublishedAt = 0;

    FRenderQueryRHIRef GpuQueries[MarkerCount];
    FGPUFenceRHIRef GpuFence;
    const FSceneViewFamily* MeasuredFamily = nullptr;
    const FRDGBuilder* MeasuredGraph = nullptr;
    uint32 RecordedMarkers = 0;
    uint32 BaseEndScope = 0;
    uint32 LightingSample = 0;
    uint32 LightingCounters = 0;
    uint64 SourceFrame = 0;
    const FSceneViewFamily* RtFamily = nullptr;
    const FRDGBuilder* RtGraph = nullptr;
    uint64 RtFrame = 0;
    double RtPreView = 0, RtPreBase = 0, RtPostBase = 0, RtPrePost = 0;
    double NextGpuSampleAt = 0;
    bool bMeasuringFsr = false;
    uint64 FsrSetupStartCycles = 0;
    float FsrRenderSetupMs = 0;
};
