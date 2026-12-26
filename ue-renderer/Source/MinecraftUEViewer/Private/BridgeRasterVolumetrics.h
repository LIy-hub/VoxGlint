#pragma once

#include "CoreMinimal.h"
#include "BridgeRasterCommon.h"

class UWorld;

class FBridgeRasterVolumetrics final
{
public:
    explicit FBridgeRasterVolumetrics(UWorld* World, TSharedRef<BridgeRaster::FSharedRenderState> InSharedState);
    ~FBridgeRasterVolumetrics();

    FBridgeRasterVolumetrics(const FBridgeRasterVolumetrics&) = delete;
    FBridgeRasterVolumetrics& operator=(const FBridgeRasterVolumetrics&) = delete;

    void UpdateFrame(const BridgeRaster::FFrameContext& Frame);
    void Reset();

    // Pure math helpers shared between runtime logic and automation tests.
    static float HenyeyGreensteinPhase(float CosTheta, float G);
    static void ComputeLogStepInterval(int32 StepIndex, int32 StepCount, float MinDistM, float MaxDistM,
        float Jitter01, float& OutStartM, float& OutEndM, float& OutSampleM, float& OutDeltaM);

private:
    class FView;
    TSharedPtr<FView> ViewExtension;
};
