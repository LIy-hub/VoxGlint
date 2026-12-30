#pragma once

#include "CoreMinimal.h"
#include "PixelFormat.h"

class FViewport;
class FRenderTarget;
class FRHIGPUTextureReadback;
struct FImage;

namespace BridgeDisplayCapture
{
    // Applies only to an already tonemapped display image. Never pass scene-linear
    // irradiance from the photo EXR or glass probe into this function.
    void ScRGBToSdr(TConstArrayView<FLinearColor> Source, float PaperWhiteNits, TArray<FColor>& Output);
    bool ReadSdrFrame(FViewport& Viewport, TArray<FColor>& Output);

#if !UE_BUILD_SHIPPING
    // Capture the display metadata with the frame, not when the asynchronous
    // readback completes (the window may have changed monitors in the meantime).
    struct FDiagnosticFrame
    {
        EDisplayOutputFormat Encoding = EDisplayOutputFormat::SDR_sRGB;
        float PaperWhiteNits = 0.0f;
        EPixelFormat Format = PF_Unknown;
        FIntPoint Size = FIntPoint::ZeroValue;
        TArray<uint8> Raw;

        void SetDisplay(const FRenderTarget& Target);
        bool Copy(FRHIGPUTextureReadback& Readback, EPixelFormat SourceFormat, FIntPoint Extent);
        void ToSdr(FImage& Image) const;
    };
#endif
}
