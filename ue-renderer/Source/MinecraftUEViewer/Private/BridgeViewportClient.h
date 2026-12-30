#pragma once

#include "Engine/GameViewportClient.h"
#include "BridgeWire.h"
#include "RenderCommandFence.h"
#include "BridgeViewportClient.generated.h"

class ABridgeViewer;
class FBridgePerformanceHud;
class FBridgePhotoCapture;
class FBridgeWindowsInput;
class UTextureRenderTarget2D;

UCLASS()
class UBridgeViewportClient : public UGameViewportClient
{
    GENERATED_BODY()

public:
    void SetViewer(ABridgeViewer* InViewer);
    void ReleaseControl(const TCHAR* Reason, bool bRearmAutoCapture = false);
    void RequestControlRelease(const TCHAR* Reason);
    bool ForwardKeyboard(const BridgeWire::FInputEvent& Event);
    bool CaptureFromKeyboard();
    bool IsConsoleActive() const;
    bool ToggleBridgeConsole();
    void ToggleDebugPanel();
    void RequestPhoto();
    bool IsRenderingPhoto() const;
    void CancelPhoto(const TCHAR* Reason);
    bool ForwardHorizontalWheel(float Amount, FIntPoint ScreenPosition);
    bool CanDropFilesAt(FVector2D ScreenPosition) const;
    bool ForwardDroppedFiles(const TArray<FString>& Files);
    void DrawMinecraftUi(UCanvas* Canvas);
    void ApplyInitialMinecraftWindow(FIntPoint Position, FIntPoint Size);
    void ResizeMinecraftWindow(FIntPoint Size);
    void SetMinecraftFullscreen(bool bFullscreen);
    FIntPoint GetBridgeViewportSize() const;
    uint64 PollMinecraftPresentation();
    void ResetMinecraftPresentation();
    void HoldMinecraftWorld(bool bHeld);
    void ReleaseMinecraftPresentation();

    virtual void Init(FWorldContext& WorldContext, UGameInstance* OwningGameInstance, bool bCreateNewAudioDevice = true) override;
    virtual bool InputKey(const FInputKeyEventArgs& EventArgs) override;
#if PLATFORM_MAC
    virtual bool InputChar(FViewport* InViewport, int32 ControllerId, TCHAR Character) override;
#endif
    virtual bool InputAxis(const FInputKeyEventArgs& EventArgs) override;
    virtual bool InputTouch(FViewport* InViewport, FTouchId TouchId, ETouchType::Type Type,
        const FVector2D& TouchLocation, float Force, uint64 Timestamp) override;
    virtual EMouseCursor::Type GetCursor(FViewport* InViewport, int32 X, int32 Y) override;
    virtual void MouseMove(FViewport* InViewport, int32 X, int32 Y) override;
    virtual void CapturedMouseMove(FViewport* InViewport, int32 X, int32 Y) override;
    virtual void LostFocus(FViewport* InViewport) override;
    virtual void Tick(float DeltaTime) override;
    virtual void Draw(FViewport* InViewport, FCanvas* SceneCanvas) override;
    virtual bool ProcessScreenShots(FViewport* InViewport) override;
    virtual bool WindowCloseRequested() override;
    virtual void BeginDestroy() override;
    bool IsControlCaptured() const { return bCaptured; }
    void FlushPendingMouseLook();

private:
    bool TryStartControl();
    void StartRequestedPhoto();
    bool ReleaseIfRequested();
    void SetGameplayMouse(bool bGameplay);
    bool SendWheel(float Amount, bool bHorizontal, FIntPoint Position);
    bool HasUiRect(FViewport* InViewport) const;
    void SendPointer(FIntPoint Cursor);
    FIntPoint PointerPosition(FViewport* InViewport) const;
    bool DrawMinecraftUiOverlay(UCanvas* Canvas, bool bIsolated);
    uint16 DrawDebugPanel(UCanvas* Canvas, const ABridgeViewer& Target) const;
    struct FActiveTouch
    {
        FTouchId Id;
        FVector2D Position;
        bool bScreen;
    };
    TWeakObjectPtr<ABridgeViewer> Viewer;
    TSharedPtr<FBridgePerformanceHud, ESPMode::ThreadSafe> PerformanceHud;
    TSharedPtr<FBridgePhotoCapture> Photo;
#if PLATFORM_MAC
    TSharedPtr<class IInputProcessor> MacKeyboard;
#endif
    TSharedPtr<FBridgeWindowsInput> WindowsInput;
    TSharedPtr<SWidget> FileDropLayer;
    UPROPERTY(Transient)
    TObjectPtr<UTextureRenderTarget2D> IsolatedHudTarget;
    FString PendingRelease;
    FIntRect UiRect{0, 0, 0, 0};
    FIntPoint UiViewportSize = FIntPoint::ZeroValue;
    TOptional<uint32> LastPointer;
    TOptional<FActiveTouch> ActiveTouch;
    TOptional<FIntRect> InitialWindowBounds;
    FRenderCommandFence HandoffFence;
    bool bDrewMinecraftUi = false;
    bool bHandoffFenceStarted = false;
    bool bHandoffFenceReported = false;
    bool bAutoCaptureOnFocus = true;
    bool bInitialWindowHandled = false;
    bool bCaptured = false;
    bool bGameplayMouse = false;
    bool bPhotoRequested = false;
    bool bResumeControlAfterPhoto = false;
    bool bDebugPanelVisible = false;
#if !UE_BUILD_SHIPPING
    uint32 AppliedDebugOverlayRevision = 0;
#endif
    int32 AppliedPhotoTrigger = 0;
    int32 AppliedWindowResizeRequest = 0;
    double ScheduledPhotoAt = 0.0;
    float PendingMouseX = 0.0f;
    bool bHasPendingMouseX = false;
};
