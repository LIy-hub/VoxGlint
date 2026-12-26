#pragma once

#include "CoreMinimal.h"

namespace BridgeUpscaling
{
    enum class EMethod : uint8 { TSR, DLSS, FSR, XeSS, Pending, MetalFXSpatial, TemporalAA };

    struct FSettings
    {
        EMethod Requested = EMethod::TSR;
        EMethod Active = EMethod::TSR;
        int32 Quality = 0;
        float RenderPercentage = 0.0f;
        bool bCustomScale = false;
    };

    FSettings Resolve(int32 Requested, int32 Quality, int32 TargetHeight = 0, int32 ViewportHeight = 0);
    void Apply(const FSettings& Settings, bool bForceFsrQualityRefresh = false);
    EMethod ObservedMethod();
    uint64 ObservedDimensions();
    const TCHAR* Name(EMethod Method);
}
