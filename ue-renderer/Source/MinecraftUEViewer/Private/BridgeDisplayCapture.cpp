#include "BridgeDisplayCapture.h"

#include "BridgeDisplayColor.h"
#include "BridgeViewportClient.h"
#include "HAL/IConsoleManager.h"
#include "HDRHelper.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Math/Float16Color.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "RHIGPUReadback.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

void BridgeDisplayCapture::ScRGBToSdr(TConstArrayView<FLinearColor> Source, float PaperWhiteNits, TArray<FColor>& Output)
{
    // scRGB 1.0 = 80 nits. Keep the lower half of the diffuse range linear.
    // The shoulder has unit slope at the knee, maps paper white to 0.75 and
    // preserves RGB ratios above white instead of clipping individual channels.
    const float Scale = 80.0f / FMath::Max(1.0f, PaperWhiteNits);
    Output.SetNumUninitialized(Source.Num());
    for (int32 I = 0; I < Source.Num(); ++I)
    {
        FLinearColor Color = Source[I] * Scale;
        const float Peak = FMath::Max3(Color.R, Color.G, Color.B);
        if (Peak > 0.5f)
        {
            Color *= (1.0f - 0.25f / Peak) / Peak;
        }
        Color.A = 1.0f;
        Output[I] = Color.ToFColorSRGB();
    }
}

bool BridgeDisplayCapture::ReadSdrFrame(FViewport& Viewport, TArray<FColor>& Output)
{
    if (!Viewport.GetSceneHDREnabled())
    {
        return Viewport.ReadPixels(Output);
    }

    const EDisplayOutputFormat Format = Viewport.GetDisplayOutputFormat();
    TArray<FLinearColor> Pixels;
    if (BridgeDisplayColor::Encoding(Format) == BridgeDisplayColor::EEncoding::SDR ||
        !GetViewportScreenShotHDR(&Viewport, Pixels))
    {
        return false;
    }
    ConvertPixelDataToSCRGB(Pixels, Format);
    ScRGBToSdr(Pixels, Viewport.GetHDRPaperWhiteInNits(), Output);
    return true;
}

#if !UE_BUILD_SHIPPING
void BridgeDisplayCapture::FDiagnosticFrame::SetDisplay(const FRenderTarget& Target)
{
    Encoding = Target.GetDisplayOutputFormat();
    PaperWhiteNits = Target.GetHDRPaperWhiteInNits();
}

bool BridgeDisplayCapture::FDiagnosticFrame::Copy(FRHIGPUTextureReadback& Readback, EPixelFormat SourceFormat, FIntPoint Extent)
{
    const auto ColorSpace = BridgeDisplayColor::Encoding(Encoding);
    const bool bFloat = SourceFormat == PF_FloatRGBA || SourceFormat == PF_A32B32G32R32F;
    const bool bTenBit = SourceFormat == PF_A2B10G10R10;
    const bool bEightBit = SourceFormat == PF_B8G8R8A8 || SourceFormat == PF_R8G8B8A8;
    if (Extent.GetMin() <= 0 ||
        (ColorSpace == BridgeDisplayColor::EEncoding::SDR && !bEightBit && !bTenBit) ||
        (ColorSpace == BridgeDisplayColor::EEncoding::PQ && !bTenBit && !bFloat) ||
        (ColorSpace == BridgeDisplayColor::EEncoding::ScRGB && !bFloat))
    {
        return false;
    }
    const int32 Bytes = GPixelFormats[SourceFormat].BlockBytes;
    if (int64(Extent.X) * Extent.Y * Bytes > MAX_int32) return false;
    int32 Pitch = 0;
    const auto* Data = static_cast<const uint8*>(Readback.Lock(Pitch));
    if (!Data || Pitch < Extent.X)
    {
        if (Data) Readback.Unlock();
        return false;
    }
    Format = SourceFormat;
    Size = Extent;
    Raw.SetNumUninitialized(Size.X * Size.Y * Bytes);
    for (int32 Y = 0; Y < Size.Y; ++Y)
        FMemory::Memcpy(Raw.GetData() + Y * Size.X * Bytes, Data + Y * Pitch * Bytes, Size.X * Bytes);
    Readback.Unlock();
    return true;
}

void BridgeDisplayCapture::FDiagnosticFrame::ToSdr(FImage& Image) const
{
    Image.Init(Size.X, Size.Y, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
    const auto* Packed = reinterpret_cast<const uint32*>(Raw.GetData());
    if (BridgeDisplayColor::Encoding(Encoding) == BridgeDisplayColor::EEncoding::SDR)
    {
        auto* Values = reinterpret_cast<uint32*>(Image.RawData.GetData());
        for (int32 I = 0; I < Size.X * Size.Y; ++I)
        {
            const uint32 V = Packed[I];
            const uint32 RGB = Format == PF_A2B10G10R10 ?
                (((V >> 2) & 255u) << 16) | (((V >> 12) & 255u) << 8) | ((V >> 22) & 255u) :
                Format == PF_R8G8B8A8 ? ((V & 255u) << 16) | (V & 65280u) | ((V >> 16) & 255u) : V;
            Values[I] = 0xff000000u | RGB;
        }
        return;
    }
    // Convert a scanline at a time so a burst never holds a second ring of
    // full-resolution float32 frames in CPU memory.
    TArray<FLinearColor> Row;
    TArray<FColor> Sdr;
    Row.SetNumUninitialized(Size.X);
    for (int32 Y = 0; Y < Size.Y; ++Y)
    {
        for (int32 X = 0; X < Size.X; ++X)
        {
            const int32 I = Y * Size.X + X;
            if (Format == PF_A2B10G10R10)
            {
                const uint32 V = Packed[I];
                Row[X] = FLinearColor(float(V & 1023u), float((V >> 10) & 1023u), float((V >> 20) & 1023u)) / 1023.f;
            }
            else if (Format == PF_FloatRGBA)
                Row[X] = reinterpret_cast<const FFloat16Color*>(Raw.GetData())[I].GetFloats();
            else
                Row[X] = reinterpret_cast<const FLinearColor*>(Raw.GetData())[I];
        }
        ConvertPixelDataToSCRGB(Row, Encoding);
        ScRGBToSdr(Row, PaperWhiteNits, Sdr);
        FMemory::Memcpy(Image.RawData.GetData() + Y * Size.X * sizeof(FColor), Sdr.GetData(), Size.X * sizeof(FColor));
    }
}
#endif

bool UBridgeViewportClient::ProcessScreenShots(FViewport* InViewport)
{
    // The engine gives the HDR delegate scRGB for both window and viewport
    // captures. Only own requests explicitly targeting PNG. Keep shot's native
    // EXR path, high-resolution masks and third-party capture delegates intact.
    if (!FScreenshotRequest::IsScreenshotRequested() || !InViewport || !InViewport->GetSceneHDREnabled() ||
        !FScreenshotRequest::GetFilename().EndsWith(TEXT(".png")) || GIsHighResScreenshot ||
        GIsDumpingMovie || OnHDRScreenshotCaptured().IsBound())
    {
        return Super::ProcessScreenShots(InViewport);
    }
    static const auto* Delegate = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ScreenshotDelegate"));
    if (Delegate && !Delegate->GetBool())
    {
        UE_LOG(LogTemp, Warning, TEXT("r.ScreenshotDelegate=0 disables HDR to SDR conversion for PNG captures."));
        return Super::ProcessScreenShots(InViewport);
    }
    bool bWritten = false;
    const float PaperWhite = InViewport->GetHDRPaperWhiteInNits();
    const FDelegateHandle Handle = OnHDRScreenshotCaptured().AddLambda(
        [PaperWhite, &bWritten](int32 Width, int32 Height, const TArray<FLinearColor>& Pixels)
        {
            TArray<FColor> Sdr;
            if (Width > 0 && Height > 0 && int64(Width) * Height == Pixels.Num())
            {
#if !UE_BUILD_SHIPPING
                // Save the same frame before the SDR shoulder. Write it first so
                // tools waiting on the PNG cannot race a partially written EXR.
                if (FParse::Param(FCommandLine::Get(), TEXT("BridgeHdrCaptureExr")))
                {
                    const FString ExrPath = FPaths::ChangeExtension(FScreenshotRequest::GetFilename(), TEXT("exr"));
                    if (!FImageUtils::SaveImageByExtension(*ExrPath, FImageView(Pixels.GetData(), Width, Height)))
                    {
                        UE_LOG(LogTemp, Error, TEXT("Failed to save scRGB display capture %s"), *ExrPath);
                        return;
                    }
                    UE_LOG(LogTemp, Display, TEXT("Saved scRGB display capture (80 nits per unit) %s"), *ExrPath);
                }
#endif
                BridgeDisplayCapture::ScRGBToSdr(Pixels, PaperWhite, Sdr);
                bWritten = FImageUtils::SaveImageByExtension(*FScreenshotRequest::GetFilename(),
                    FImageView(Sdr.GetData(), Width, Height, ERawImageFormat::BGRA8));
            }
            if (!bWritten)
            {
                UE_LOG(LogTemp, Error, TEXT("HDR screenshot could not be written to %s"), *FScreenshotRequest::GetFilename());
            }
        });
    const bool bEngineSaved = Super::ProcessScreenShots(InViewport);
    OnHDRScreenshotCaptured().Remove(Handle);
    return bWritten || bEngineSaved;
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeHdrDisplayCaptureTest, "MinecraftUEViewer.HDR.DisplayCapture",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeHdrDisplayCaptureTest::RunTest(const FString& Parameters)
{
    using namespace BridgeDisplayColor;
    TestTrue(TEXT("SDR is untouched"), Encoding(EDisplayOutputFormat::SDR_sRGB) == EEncoding::SDR);
    TestTrue(TEXT("HDR10 is PQ"), Encoding(EDisplayOutputFormat::HDR_ACES_1000nit_ST2084) == EEncoding::PQ);
    TestTrue(TEXT("HDR10 2000 is PQ"), Encoding(EDisplayOutputFormat::HDR_ACES_2000nit_ST2084) == EEncoding::PQ);
    TestTrue(TEXT("scRGB is linear"), Encoding(EDisplayOutputFormat::HDR_ACES_1000nit_ScRGB) == EEncoding::ScRGB);
    TestTrue(TEXT("scRGB 2000 is linear"), Encoding(EDisplayOutputFormat::HDR_ACES_2000nit_ScRGB) == EEncoding::ScRGB);
    TestTrue(TEXT("Scene capture is not a display"), Encoding(EDisplayOutputFormat::HDR_LinearEXR) == EEncoding::SDR);
    const FLinearColor Gray(0.18f, 0.18f, 0.18f);
    const FLinearColor Input[] = {FLinearColor::Black, Gray, FLinearColor::White, FLinearColor(2, 2, 2),
        FLinearColor(5, 5, 5), FLinearColor(2, 1, -0.1f, 0)};
    TArray<FColor> Output;
    BridgeDisplayCapture::ScRGBToSdr(Input, 80.f, Output);
    TestEqual(TEXT("Black stays black"), Output[0], FColor::Black);
    TestEqual(TEXT("Lower diffuse range is unchanged"), Output[1], Gray.ToFColorSRGB());
    TestTrue(TEXT("Paper white, 2x and 5x remain distinct"),
        Output[2].R < Output[3].R && Output[3].R < Output[4].R && Output[4].R < 255);
    TestEqual(TEXT("Out-of-gamut blue clipped only on SDR export"), Output[5].B, uint8(0));
    TestEqual(TEXT("Alpha forced opaque"), Output[5].A, uint8(255));
    const FLinearColor Scaled[] = {Gray * (203.f / 80.f)};
    BridgeDisplayCapture::ScRGBToSdr(Scaled, 203.f, Output);
    TestEqual(TEXT("Paper white normalization"), Output[0], Gray.ToFColorSRGB());
    return true;
}
#endif
