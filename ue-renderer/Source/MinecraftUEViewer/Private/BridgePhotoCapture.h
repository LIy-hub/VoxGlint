#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "Async/Future.h"
#include "RenderCommandFence.h"
#include "UObject/StrongObjectPtr.h"

class UObject;
class UWorld;
struct FPostProcessSettings;
class FViewport;
class ULocalPlayer;
class USceneCaptureComponent2D;
class UTextureRenderTarget2D;

class FBridgePhotoCapture
{
public:
    FBridgePhotoCapture();
    ~FBridgePhotoCapture();

    bool Start(UObject& ComponentOuter, ULocalPlayer& Player, FViewport& Viewport,
        TFunctionRef<UWorld*()> GetWorld, TFunctionRef<bool()> IsSceneReady,
        TFunctionRef<void(FPostProcessSettings&)> StripWeather);
    void Tick();
    void Cancel(const TCHAR* Reason);
    bool IsRendering() const { return Capture.IsValid(); }
    FString GetStatus() const;

private:
    struct FReadbacks;
    class FViewExtension;

    void ReleaseScene();
    void SetStatus(FString Message, bool bError = false);

    TStrongObjectPtr<USceneCaptureComponent2D> Capture;
    TStrongObjectPtr<UTextureRenderTarget2D> ColorTarget;
    TSharedPtr<FViewExtension, ESPMode::ThreadSafe> ViewExtension;
    TSharedPtr<FReadbacks, ESPMode::ThreadSafe> Readbacks;
    FRenderCommandFence ReadbackFence;
    TFuture<bool> Save;
    FIntPoint Size = FIntPoint::ZeroValue;
    int32 Samples = 0;
    int32 Submitted = 0;
    bool bSaveExr = true;
    bool bDenoiser = true;
    double ReadbackDeadline = 0.0;
    double StatusUntil = 0.0;
    FString Basename;
    FString Status;
};
