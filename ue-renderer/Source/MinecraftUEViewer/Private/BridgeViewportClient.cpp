#include "BridgeViewportClient.h"
#include "BridgeSessionPerf.h"

#include "BridgeDisplayColor.h"
#include "BridgeFrameGeneration.h"
#include "BridgeFrameGenerationHud.h"
#include "BridgePerformanceHud.h"
#include "BridgePhotoCapture.h"
#include "BridgeQuality.h"
#include "BridgeViewer.h"
#include "BridgeWindowsInput.h"
#include "CanvasItem.h"
#include "Engine/Canvas.h"
#include "Engine/Console.h"
#include "Engine/Engine.h"
#include "Engine/LocalPlayer.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "Input/DragAndDrop.h"
#include "Framework/Application/IInputProcessor.h"
#include "GameFramework/PlayerController.h"
#include "InputCoreTypes.h"
#include "InputKeyEventArgs.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "SceneView.h"
#include "Slate/SceneViewport.h"
#include "TextureResource.h"
#include "UnrealClient.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SWindow.h"
#if PLATFORM_MAC
#include "Mac/MacPlatformMisc.h"
#include "Mac/MacSystemIncludes.h"
#endif
#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

namespace
{
#if !UE_BUILD_SHIPPING
    FAutoConsoleCommandWithWorld PhotoCommand(
        TEXT("mcue.Photo.Capture"),
        TEXT("Render a path-traced still and save PNG and EXR."),
        FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
        {
            if (UBridgeViewportClient* Client = World ? Cast<UBridgeViewportClient>(World->GetGameViewport()) : nullptr)
            {
                Client->RequestPhoto();
            }
        }));
#endif

    class SBridgeFileDrop final : public SCompoundWidget
    {
    public:
        SLATE_BEGIN_ARGS(SBridgeFileDrop) {}
            SLATE_ARGUMENT(TWeakObjectPtr<UBridgeViewportClient>, Owner)
        SLATE_END_ARGS()

        void Construct(const FArguments& Args) { Owner = Args._Owner; }

        FReply OnDragOver(const FGeometry&, const FDragDropEvent& Event) override
        {
            return GetFiles(Event) ? FReply::Handled() : FReply::Unhandled();
        }

        FReply OnDrop(const FGeometry&, const FDragDropEvent& Event) override
        {
            const TSharedPtr<FExternalDragOperation> Files = GetFiles(Event);
            return Files && Owner->ForwardDroppedFiles(Files->GetFiles()) ? FReply::Handled() : FReply::Unhandled();
        }

    private:
        TSharedPtr<FExternalDragOperation> GetFiles(const FDragDropEvent& Event) const
        {
            const UBridgeViewportClient* Client = Owner.Get();
            const TSharedPtr<FExternalDragOperation> Operation = Event.GetOperationAs<FExternalDragOperation>();
            return Client && Operation && Operation->HasFiles() && Client->CanDropFilesAt(Event.GetScreenSpacePosition())
                ? Operation : nullptr;
        }

        TWeakObjectPtr<UBridgeViewportClient> Owner;
    };

    FIntRect WindowBounds(const SWindow& Window)
    {
        const FVector2D Position = Window.GetPositionInScreen();
        const FVector2D Size = Window.GetClientSizeInScreen();
        const FIntPoint Min(FMath::RoundToInt(Position.X), FMath::RoundToInt(Position.Y));
        return FIntRect(Min, Min + FIntPoint(FMath::RoundToInt(Size.X), FMath::RoundToInt(Size.Y)));
    }

    int32 MouseButton(const FKey& Key)
    {
        if (Key == EKeys::LeftMouseButton) return 0;
        if (Key == EKeys::RightMouseButton) return 1;
        if (Key == EKeys::MiddleMouseButton) return 2;
        if (Key == EKeys::ThumbMouseButton) return 3;
        if (Key == EKeys::ThumbMouseButton2) return 4;
        return INDEX_NONE;
    }

    uint8 PointerModifiers()
    {
#if PLATFORM_WINDOWS
        return FBridgeWindowsInput::Modifiers();
#elif PLATFORM_MAC
        const auto Mods = FSlateApplication::Get().GetModifierKeys();
        return (Mods.IsShiftDown() ? 1 : 0) | (Mods.IsControlDown() ? 2 : 0) |
            (Mods.IsAltDown() ? 4 : 0) | (Mods.IsCommandDown() ? 8 : 0);
#else
        return 0;
#endif
    }
#if PLATFORM_MAC
    class FMacBridgeKeyboard final : public IInputProcessor
    {
    public:
        explicit FMacBridgeKeyboard(UBridgeViewportClient* Client) : Owner(Client) {}
        void Tick(float, FSlateApplication&, TSharedRef<ICursor>) override {}
        bool HandleKeyDownEvent(FSlateApplication&, const FKeyEvent& Key) override
        {
            return Send(Key, Key.IsRepeat() ? BridgeWire::EInputAction::Repeat : BridgeWire::EInputAction::Press);
        }
        bool HandleKeyUpEvent(FSlateApplication&, const FKeyEvent& Key) override
        {
            return Send(Key, BridgeWire::EInputAction::Release);
        }
    private:
        TWeakObjectPtr<UBridgeViewportClient> Owner;
        bool Send(const FKeyEvent& Key, BridgeWire::EInputAction Action)
        {
            uint32 Scan = Key.GetKeyCode();
            // UE assigns synthetic codes to modifier changes. GLFW expects the Cocoa keycode.
            switch (Scan)
            {
                case MMK_RightCommand: Scan = kVK_RightCommand; break;
                case MMK_LeftCommand: Scan = kVK_Command; break;
                case MMK_LeftShift: Scan = kVK_Shift; break;
                case MMK_RightShift: Scan = kVK_RightShift; break;
                case MMK_LeftControl: Scan = kVK_Control; break;
                case MMK_RightControl: Scan = kVK_RightControl; break;
                case MMK_LeftAlt: Scan = kVK_Option; break;
                case MMK_RightAlt: Scan = kVK_RightOption; break;
                case MMK_CapsLock: Scan = kVK_CapsLock; break;
                default: break;
            }
            return Owner.IsValid() && !Key.GetKey().IsGamepadKey() && Scan < 128 &&
                Owner->ForwardKeyboard({Action, Scan, PointerModifiers()});
        }
    };
#endif
}

void UBridgeViewportClient::Init(FWorldContext& WorldContext, UGameInstance* OwningGameInstance, bool bCreateNewAudioDevice)
{
    BridgeFrameGeneration::PrepareGameViewport();
    Super::Init(WorldContext, OwningGameInstance, bCreateNewAudioDevice);
    bDisableWorldRendering = FParse::Param(FCommandLine::Get(), TEXT("BridgeRuntimePresentation"));
    PerformanceHud = FSceneViewExtensions::NewExtension<FBridgePerformanceHud>();
    PerformanceHud->BindBeforeEnginePostInit();
#if !UE_BUILD_SHIPPING
    bDebugPanelVisible = !FParse::Param(FCommandLine::Get(), TEXT("BridgeHideDebugPanel"));
    AppliedDebugOverlayRevision = BridgeQuality::DebugOverlayRevision();
#endif
    AppliedPhotoTrigger = BridgeQuality::PhotoTriggerCounter();
    AppliedWindowResizeRequest = BridgeQuality::WindowResizeRequestValue();
#if PLATFORM_WINDOWS
    if (FSlateApplication::IsInitialized() && !FSlateApplication::Get().IsRenderingOffScreen())
    {
        const TSharedPtr<GenericApplication> App = FSlateApplication::Get().GetPlatformApplication();
        if (App)
        {
            WindowsInput = FBridgeWindowsInput::ForViewport(StaticCastSharedRef<FWindowsApplication>(App.ToSharedRef()), this);
        }
    }
#elif PLATFORM_MAC
    if (FSlateApplication::IsInitialized() && !FSlateApplication::Get().IsRenderingOffScreen())
    {
        MacKeyboard = MakeShared<FMacBridgeKeyboard>(this);
        FSlateApplication::Get().RegisterInputPreProcessor(MacKeyboard);
    }
#endif
}

void UBridgeViewportClient::SetViewer(ABridgeViewer* InViewer)
{
    CancelPhoto(TEXT("viewer changed"));
    ReleaseControl(TEXT("viewer changed"));
    Viewer = InViewer;
    if (!FileDropLayer)
    {
        FileDropLayer = SNew(SBridgeFileDrop).Owner(this);
        AddViewportWidgetContent(FileDropLayer.ToSharedRef());
    }
    if (!bInitialWindowHandled && !InitialWindowBounds)
    {
        if (const TSharedPtr<SWindow> GameWindow = GetWindow())
        {
            InitialWindowBounds = WindowBounds(*GameWindow);
        }
    }
    SetMouseCaptureMode(EMouseCaptureMode::CaptureDuringMouseDown);
    SetHideCursorDuringCapture(false);
}

void UBridgeViewportClient::SetGameplayMouse(bool bGameplay)
{
    bGameplayMouse = bGameplay;
    PendingMouseX = 0.0f;
    bHasPendingMouseX = false;
    LastPointer.Reset();
    if (APlayerController* Player = GetWorld()->GetFirstPlayerController())
    {
        Player->bShowMouseCursor = !bGameplay;
        if (bGameplay)
        {
            Player->SetInputMode(FInputModeGameOnly().SetConsumeCaptureMouseDown(false));
        }
        else
        {
            Player->SetInputMode(FInputModeGameAndUI().SetHideCursorDuringCapture(false));
        }
    }
    FSlateApplication::Get().QueryCursor();
}

bool UBridgeViewportClient::HasUiRect(FViewport* InViewport) const
{
    return InViewport && InViewport->GetSizeXY() == UiViewportSize && !UiRect.IsEmpty();
}

FIntPoint UBridgeViewportClient::PointerPosition(FViewport* InViewport) const
{
    FIntPoint Cursor;
    InViewport->GetMousePos(Cursor);
    return Cursor;
}

void UBridgeViewportClient::SendPointer(FIntPoint Cursor)
{
    using namespace BridgeWire;
    const auto Encode = [](double Normalized)
    {
        return uint16(FMath::RoundToInt(FMath::Clamp(Normalized * PointerScale, -32768.0, 32767.0)));
    };
    const uint32 X = Encode((Cursor.X - UiRect.Min.X + 0.5) / UiRect.Width());
    const uint32 Y = Encode((Cursor.Y - UiRect.Min.Y + 0.5) / UiRect.Height());
    const uint32 Position = (X << 16) | Y;
    if (!LastPointer || *LastPointer != Position)
    {
        Viewer->AddControlEvent({EInputAction::PointerMove, Position, 0});
        LastPointer = Position;
    }
}

bool UBridgeViewportClient::TryStartControl()
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    ABridgeViewer* Target = Viewer.Get();
#if PLATFORM_WINDOWS
    const TSharedPtr<SWindow> GameWindow = GetWindow();
    const TSharedPtr<FGenericWindow> Native = GameWindow ? GameWindow->GetNativeWindow() : nullptr;
    const HWND Handle = Native ? static_cast<HWND>(Native->GetOSWindowHandle()) : nullptr;
    if (bCaptured || IsConsoleActive() || IsRenderingPhoto() || !Target || !WindowsInput || !Handle)
    {
        return false;
    }
    WindowsInput->SetWindow(Native);
    if (!WindowsInput->HasForeground() || !Target->StartControl())
    {
        return false;
    }
#else
    if (bCaptured || !Viewport || !Viewport->HasFocus() || IsConsoleActive() || IsRenderingPhoto() ||
        !Target || !Target->StartControl())
    {
        return false;
    }
#endif
    bCaptured = true;
    bAutoCaptureOnFocus = false;
    SetGameplayMouse(Target->IsGameplayInput());
    return true;
#else
    return false;
#endif
}

bool UBridgeViewportClient::SendWheel(float Amount, bool bHorizontal, FIntPoint Position)
{
    using namespace BridgeWire;
    ABridgeViewer* Target = Viewer.Get();
    if (!Target || (!bCaptured && (!Target->IsSingleWindow() ||
        !(Target->IsScreenInput() || Target->IsGameplayInput()) || !TryStartControl())))
    {
        return false;
    }
    if (ReleaseIfRequested() || !FMath::IsFinite(Amount) || Amount == 0)
    {
        return true;
    }
    const bool bScreen = Target->IsScreenInput();
    if (bScreen)
    {
        if (!HasUiRect(Viewport) || !UiRect.Contains(Position))
        {
            return true;
        }
        SendPointer(Position);
    }
    else if (!Target->IsGameplayInput())
    {
        return true;
    }
    const float Delta = FMath::Clamp(Amount, -MaxWheelDelta, MaxWheelDelta);
    uint32 Bits;
    FMemory::Memcpy(&Bits, &Delta, sizeof(Bits));
    return Target->AddControlEvent({EInputAction::Scroll, Bits,
        uint8((bHorizontal ? ScrollHorizontal : 0) | (bScreen ? ScrollScreen : 0))});
}

bool UBridgeViewportClient::ForwardHorizontalWheel(float Amount, FIntPoint ScreenPosition)
{
    if (!Viewport || Viewport->GetSizeXY() == FIntPoint::ZeroValue)
    {
        return false;
    }
    const FVector2D Local = Viewport->VirtualDesktopPixelToViewport(ScreenPosition) * FVector2D(Viewport->GetSizeXY());
    return SendWheel(Amount, true, Local.IntPoint());
}

bool UBridgeViewportClient::CanDropFilesAt(FVector2D ScreenPosition) const
{
    const ABridgeViewer* Target = Viewer.Get();
    return Target && Target->IsScreenInput() && HasUiRect(Viewport) &&
        UiRect.Contains((Viewport->VirtualDesktopPixelToViewport(ScreenPosition.IntPoint()) *
            FVector2D(Viewport->GetSizeXY())).IntPoint());
}

bool UBridgeViewportClient::ForwardDroppedFiles(const TArray<FString>& Files)
{
    ABridgeViewer* Target = Viewer.Get();
    return Target && Target->AddDroppedFiles(Files);
}

bool UBridgeViewportClient::ForwardKeyboard(const BridgeWire::FInputEvent& Event)
{
    ABridgeViewer* Target = Viewer.Get();
    return bCaptured && Target && PendingRelease.IsEmpty() && Target->AddControlEvent(Event);
}

bool UBridgeViewportClient::CaptureFromKeyboard()
{
    const ABridgeViewer* Target = Viewer.Get();
    return bAutoCaptureOnFocus && Target && Target->IsSingleWindow() && TryStartControl();
}

bool UBridgeViewportClient::IsConsoleActive() const
{
    return ViewportConsole && ViewportConsole->ConsoleActive();
}

bool UBridgeViewportClient::ToggleBridgeConsole()
{
#if UE_BUILD_SHIPPING
    return false;
#else
    if (!ViewportConsole)
    {
        return false;
    }

    ReleaseControl(TEXT("UE console shortcut"));
    bAutoCaptureOnFocus = true;
    ViewportConsole->FakeGotoState(IsConsoleActive() ? NAME_None : FName(TEXT("Typing")));
    return true;
#endif
}

void UBridgeViewportClient::RequestPhoto()
{
    bPhotoRequested = true;
}

void UBridgeViewportClient::StartRequestedPhoto()
{
    bPhotoRequested = false;
    ABridgeViewer* Target = Viewer.Get();
    UWorld* GameWorld = GetWorld();
    APlayerController* Player = GameWorld ? GameWorld->GetFirstPlayerController() : nullptr;
    ULocalPlayer* LocalPlayer = Player ? Player->GetLocalPlayer() : nullptr;
    if (Target && LocalPlayer && Viewport)
    {
        if (!Photo)
        {
            Photo = MakeShared<FBridgePhotoCapture>();
        }
        if (Photo->Start(*Target, *LocalPlayer, *Viewport,
            [Target]() { return Target->GetWorld(); },
            [Target]() { return Target->IsPhotoReady(); },
            [Target](FPostProcessSettings& Settings) { Target->StripPhotoWeather(Settings); }))
        {
            bResumeControlAfterPhoto = bCaptured;
            ReleaseControl(TEXT("path-traced photo"));
        }
    }
    else
    {
        UE_LOG(LogTemp, Warning, TEXT("Photo shortcut received without an active Minecraft viewport."));
    }
}

bool UBridgeViewportClient::IsRenderingPhoto() const
{
    return Photo && Photo->IsRendering();
}

void UBridgeViewportClient::CancelPhoto(const TCHAR* Reason)
{
    bPhotoRequested = false;
    bResumeControlAfterPhoto = false;
    if (Photo)
    {
        Photo->Cancel(Reason);
    }
}

void UBridgeViewportClient::RequestControlRelease(const TCHAR* Reason)
{
    if (bCaptured)
    {
        PendingRelease = Reason;
    }
}

bool UBridgeViewportClient::ReleaseIfRequested()
{
    if (PendingRelease.IsEmpty())
    {
        return false;
    }
    const FString Reason = MoveTemp(PendingRelease);
    PendingRelease.Reset();
    ReleaseControl(*Reason);
    return true;
}

void UBridgeViewportClient::ToggleDebugPanel()
{
#if !UE_BUILD_SHIPPING
    bDebugPanelVisible = !bDebugPanelVisible;
#endif
}

bool UBridgeViewportClient::InputKey(const FInputKeyEventArgs& EventArgs)
{
    if (IsConsoleActive())
    {
        return Super::InputKey(EventArgs);
    }
    using namespace BridgeWire;
    ABridgeViewer* Target = Viewer.Get();
    const bool bPressed = EventArgs.Event == IE_Pressed || EventArgs.Event == IE_DoubleClick;
#if !UE_BUILD_SHIPPING
    if (Target && EventArgs.Key == EKeys::F8)
    {
        if (EventArgs.Event == IE_Pressed)
        {
            ToggleDebugPanel();
        }
        return true;
    }
#endif
    const int32 Button = MouseButton(EventArgs.Key);
    if (!bCaptured && Target && EventArgs.Viewport && Button != INDEX_NONE && bPressed && !EventArgs.bIsTouchEvent)
    {
        const bool bScreen = Target->IsScreenInput();
        const bool bCanStart = bScreen ? HasUiRect(EventArgs.Viewport) && UiRect.Contains(PointerPosition(EventArgs.Viewport))
                                      : Target->IsGameplayInput();
        if (bCanStart)
        {
            TryStartControl();
        }
    }
    if (bCaptured)
    {
        if (ReleaseIfRequested())
        {
            return true;
        }
        if (Target && Button != INDEX_NONE && !EventArgs.bIsTouchEvent)
        {
            if (Target->IsScreenInput() && HasUiRect(EventArgs.Viewport))
            {
                const FIntPoint Position = PointerPosition(EventArgs.Viewport);
                if ((bPressed && UiRect.Contains(Position)) || EventArgs.Event == IE_Released)
                {
                    SendPointer(Position);
                    Target->AddControlEvent({bPressed ? EInputAction::PointerDown : EInputAction::PointerUp,
                        uint32(Button), PointerModifiers()});
                }
            }
            else if (Target->IsScreenInput() && EventArgs.Event == IE_Released)
            {
                Target->AddControlEvent({EInputAction::PointerUp, uint32(Button), PointerModifiers()});
            }
            else if (Target->IsGameplayInput() && (bPressed || EventArgs.Event == IE_Released))
            {
                Target->AddControlEvent({bPressed ? EInputAction::GameplayDown : EInputAction::GameplayUp,
                    uint32(Button), PointerModifiers()});
            }
            return true;
        }
        if (!EventArgs.Key.IsMouseButton() && !EventArgs.Key.IsGamepadKey())
        {
            return true;
        }
    }
    if (Target && Target->IsSingleWindow() && (EventArgs.Key == EKeys::F11 ||
        (EventArgs.Key == EKeys::Enter && FSlateApplication::Get().GetModifierKeys().IsAltDown())))
    {
        // The engine's shortcuts otherwise change the window mode independently of Minecraft.
        return true;
    }
    return Super::InputKey(EventArgs);
}

void UBridgeViewportClient::FlushPendingMouseLook()
{
    if (!bHasPendingMouseX)
    {
        return;
    }
    const float DX = PendingMouseX;
    PendingMouseX = 0.0f;
    bHasPendingMouseX = false;
    if (bGameplayMouse && DX != 0.0f)
    {
        if (ABridgeViewer* Target = Viewer.Get())
        {
            Target->AddControlLook(DX, 0.0f);
        }
    }
}

#if PLATFORM_MAC
bool UBridgeViewportClient::InputChar(FViewport* InViewport, int32 ControllerId, TCHAR Character)
{
    if (Character >= 32 && Viewer.IsValid() && Viewer->IsTextInput() &&
        ForwardKeyboard({BridgeWire::EInputAction::Character, uint32(Character), 0}))
    {
        return true;
    }
    return Super::InputChar(InViewport, ControllerId, Character);
}
#endif

bool UBridgeViewportClient::InputAxis(const FInputKeyEventArgs& EventArgs)
{
    if (EventArgs.Key == EKeys::MouseWheelAxis && EventArgs.Viewport &&
        SendWheel(EventArgs.AmountDepressed, false, PointerPosition(EventArgs.Viewport)))
    {
        return true;
    }
    if (bGameplayMouse)
    {
        if (ABridgeViewer* Target = Viewer.Get())
        {
            if (EventArgs.Key == EKeys::MouseX)
            {
                // Combine the paired MouseX/MouseY axes emitted by FSceneViewport into one atomic look update.
                PendingMouseX += EventArgs.AmountDepressed;
                bHasPendingMouseX = true;
                return true;
            }
            if (EventArgs.Key == EKeys::MouseY)
            {
                const float DX = bHasPendingMouseX ? PendingMouseX : 0.0f;
                PendingMouseX = 0.0f;
                bHasPendingMouseX = false;
                // UE's mouse axis is positive up. Minecraft's cursor delta is positive down.
                Target->AddControlLook(DX, -EventArgs.AmountDepressed);
                return true;
            }
        }
    }
    return Super::InputAxis(EventArgs);
}

bool UBridgeViewportClient::InputTouch(FViewport* InViewport, FTouchId TouchId, ETouchType::Type Type,
    const FVector2D& TouchLocation, float Force, uint64 Timestamp)
{
    using BridgeWire::EInputAction;
    ABridgeViewer* Target = Viewer.Get();
    if (!Target || ReleaseIfRequested())
    {
        return false;
    }
    if (Type == ETouchType::Began && !ActiveTouch)
    {
        const bool bScreen = Target->IsScreenInput();
        const FIntPoint Position = TouchLocation.IntPoint();
        if (bScreen ? !HasUiRect(InViewport) || !UiRect.Contains(Position) : !Target->IsGameplayInput())
        {
            return false;
        }
        if (!bCaptured && !TryStartControl())
        {
            return false;
        }
        ActiveTouch.Emplace(FActiveTouch{TouchId, TouchLocation, bScreen});
        if (bScreen)
        {
            SendPointer(Position);
        }
        Target->AddControlEvent({bScreen ? EInputAction::PointerDown : EInputAction::GameplayDown, 0, PointerModifiers()});
    }
    else if (ActiveTouch && ActiveTouch->Id == TouchId)
    {
        const bool bScreen = ActiveTouch->bScreen;
        if (bScreen && Target->IsScreenInput() && HasUiRect(InViewport))
        {
            SendPointer(TouchLocation.IntPoint());
        }
        if (!bScreen && Target->IsGameplayInput() && Type == ETouchType::Moved)
        {
            const FVector2D Delta = TouchLocation - ActiveTouch->Position;
            Target->AddControlLook(Delta.X, Delta.Y);
        }
        ActiveTouch->Position = TouchLocation;
        if (Type == ETouchType::Ended)
        {
            Target->AddControlEvent({bScreen ? EInputAction::PointerUp : EInputAction::GameplayUp, 0, PointerModifiers()});
            ActiveTouch.Reset();
            return true;
        }
    }
    return ActiveTouch.IsSet() || Super::InputTouch(InViewport, TouchId, Type, TouchLocation, Force, Timestamp);
}

EMouseCursor::Type UBridgeViewportClient::GetCursor(FViewport* InViewport, int32 X, int32 Y)
{
    return bGameplayMouse ? EMouseCursor::None : EMouseCursor::Default;
}

void UBridgeViewportClient::MouseMove(FViewport* InViewport, int32 X, int32 Y)
{
    ABridgeViewer* Target = Viewer.Get();
    if (bCaptured && !ActiveTouch && Target && Target->IsScreenInput() && HasUiRect(InViewport))
    {
        SendPointer(FIntPoint(X, Y));
    }
    Super::MouseMove(InViewport, X, Y);
}

void UBridgeViewportClient::CapturedMouseMove(FViewport* InViewport, int32 X, int32 Y)
{
    MouseMove(InViewport, X, Y);
}

void UBridgeViewportClient::LostFocus(FViewport* InViewport)
{
    bResumeControlAfterPhoto = false;
    bAutoCaptureOnFocus = true;
    ReleaseControl(TEXT("viewport lost focus"));
    Super::LostFocus(InViewport);
}

void UBridgeViewportClient::Tick(float DeltaTime)
{
    Super::Tick(DeltaTime);
#if !UE_BUILD_SHIPPING
    const uint32 OverlayRev = BridgeQuality::DebugOverlayRevision();
    if (OverlayRev != AppliedDebugOverlayRevision)
    {
        AppliedDebugOverlayRevision = OverlayRev;
        const int32 Override = BridgeQuality::DebugOverlayOverride();
        bDebugPanelVisible = Override != INDEX_NONE ? Override != 0 :
            !FParse::Param(FCommandLine::Get(), TEXT("BridgeHideDebugPanel"));
    }
#endif
    const int32 PhotoTrig = BridgeQuality::PhotoTriggerCounter();
    if (PhotoTrig > AppliedPhotoTrigger)
    {
        AppliedPhotoTrigger = PhotoTrig;
        ScheduledPhotoAt = FPlatformTime::Seconds() + 0.35;
    }
    const int32 ResizeReq = BridgeQuality::WindowResizeRequestValue();
    if (ResizeReq > AppliedWindowResizeRequest)
    {
        AppliedWindowResizeRequest = ResizeReq;
        const FIntPoint TargetSize = BridgeQuality::WindowPresetSize(ResizeReq % 10);
        if (TargetSize.X > 0 && TargetSize.Y > 0)
        {
            ResizeMinecraftWindow(TargetSize);
        }
    }
    if (ScheduledPhotoAt > 0.0 && FPlatformTime::Seconds() >= ScheduledPhotoAt)
    {
        ScheduledPhotoAt = 0.0;
        RequestPhoto();
    }
#if PLATFORM_WINDOWS
    if (WindowsInput)
    {
        WindowsInput->PollPhotoShortcut();
    }
#endif
    if (bPhotoRequested)
    {
        StartRequestedPhoto();
    }
    if (Photo)
    {
        Photo->Tick();
        if (bResumeControlAfterPhoto && !Photo->IsRendering())
        {
            bResumeControlAfterPhoto = false;
            if (const ABridgeViewer* Target = Viewer.Get(); Target && Target->IsGameplayInput())
            {
                TryStartControl();
            }
        }
    }
    if (IsConsoleActive())
    {
        return;
    }
    FlushPendingMouseLook();
    if (ReleaseIfRequested())
    {
        return;
    }
    ABridgeViewer* Target = Viewer.Get();
    if (!Target || !Viewport || !Viewport->HasFocus())
    {
        ReleaseControl(TEXT("viewport focus lost"));
        return;
    }
#if PLATFORM_WINDOWS
    if (WindowsInput && bCaptured && !WindowsInput->HasForeground())
    {
        bAutoCaptureOnFocus = true;
        ReleaseControl(TEXT("native window lost focus"));
        return;
    }
#endif
    if (!bCaptured && (!Target->IsScreenInput() || !CaptureFromKeyboard()))
    {
        return;
    }
    if (Target->IsGameplayInput() != bGameplayMouse)
    {
        SetGameplayMouse(Target->IsGameplayInput());
    }
#if PLATFORM_WINDOWS
    if (WindowsInput)
    {
        WindowsInput->SetTextInputEnabled(Target->IsTextInput());
    }
#endif
    if (Target->IsScreenInput() && !ActiveTouch && HasUiRect(Viewport))
    {
        // Slate stops reporting moves after the cursor leaves an uncaptured viewport.
        const FIntPoint Screen = FSlateApplication::Get().GetCursorPos().IntPoint();
        const FVector2D Local = Viewport->VirtualDesktopPixelToViewport(Screen) * FVector2D(Viewport->GetSizeXY());
        SendPointer(Local.IntPoint());
    }
}

void UBridgeViewportClient::ReleaseControl(const TCHAR* Reason, bool bRearmAutoCapture)
{
    if (!bCaptured)
    {
        return;
    }
    if (bRearmAutoCapture) bAutoCaptureOnFocus = true;
    bCaptured = false;
    bGameplayMouse = false;
    PendingMouseX = 0.0f;
    bHasPendingMouseX = false;
    LastPointer.Reset();
    ActiveTouch.Reset();
    PendingRelease.Reset();
#if PLATFORM_WINDOWS
    if (WindowsInput)
    {
        WindowsInput->Reset();
    }
#endif
    if (ABridgeViewer* Target = Viewer.Get())
    {
        Target->StopControl(Reason);
    }
    SetMouseCaptureMode(EMouseCaptureMode::CaptureDuringMouseDown);
    SetMouseLockMode(EMouseLockMode::DoNotLock);
    if (UWorld* GameWorld = GetWorld())
    {
        if (APlayerController* Player = GameWorld->GetFirstPlayerController())
        {
            Player->bShowMouseCursor = true;
            if (ULocalPlayer* Local = Player->GetLocalPlayer())
            {
                Local->GetSlateOperations() = FReply::Handled().ReleaseMouseCapture().ReleaseMouseLock();
            }
        }
    }
}

void UBridgeViewportClient::Draw(FViewport* InViewport, FCanvas* SceneCanvas)
{
    if (ABridgeViewer* Target = Viewer.Get())
    {
        Target->RefreshGpuUiForDraw();
    }
#if PLATFORM_MAC
    // Keep the HUD, bridge and simulation ticking, but do not submit a 3D
    // scene behind Minecraft's opaque loading screen or before the first pose.
    const ABridgeViewer* WorldViewer = Viewer.Get();
    const bool bSkipWorld = !bDisableWorldRendering && WorldViewer && !WorldViewer->IsShotActive() &&
        !WorldViewer->IsDrawingTerrain() && !IsRenderingPhoto();
    if (bSkipWorld) bDisableWorldRendering = true;
#endif
    BridgeSessionPerf::Mark(TEXT("draw"));
    BridgeSessionPerf::Submit(true);
    Super::Draw(InViewport, SceneCanvas);
    BridgeSessionPerf::Submit(false);
    BridgeSessionPerf::Mark(nullptr);
#if PLATFORM_MAC
    if (bSkipWorld) bDisableWorldRendering = false;
#endif
    if (ABridgeViewer* Target = Viewer.Get())
    {
        Target->CaptureShotViewportFrame(InViewport);
    }
}

void UBridgeViewportClient::DrawMinecraftUi(UCanvas* Canvas)
{
    const bool bFrameGeneration = BridgeFrameGeneration::UsesIsolatedHud();
    FRenderTarget* SceneTarget = Canvas && Canvas->Canvas ? Canvas->Canvas->GetRenderTarget() : nullptr;
    const bool bHDR = SceneTarget && SceneTarget->GetSceneHDREnabled() &&
        BridgeDisplayColor::Encoding(SceneTarget->GetDisplayOutputFormat()) != BridgeDisplayColor::EEncoding::SDR;
    if (!bFrameGeneration && !bHDR)
    {
        IsolatedHudTarget = nullptr;
        DrawMinecraftUiOverlay(Canvas, false);
        return;
    }

    const TSharedPtr<SWindow> GameWindow = GetWindow();
    if (!SceneTarget || !Canvas->SceneView || (bFrameGeneration && (!GameWindow || !Viewport)) ||
        SceneTarget->GetSizeXY().GetMin() <= 0)
    {
        return;
    }

    // AHUD is drawn directly onto the tone-mapped scene, before Slate composites
    // its own UI. Keep our SDR inputs linear until the display encoding is known.
    const FIntPoint Size = SceneTarget->GetSizeXY();
    FCanvas& SceneCanvas = *Canvas->Canvas;
    const float Gamma = bHDR ? 1.0f : SceneTarget->GetDisplayGamma();
    if (!IsolatedHudTarget || IsolatedHudTarget->SizeX != Size.X ||
        IsolatedHudTarget->SizeY != Size.Y || IsolatedHudTarget->TargetGamma != Gamma)
    {
        const FName Name = MakeUniqueObjectName(this, UTextureRenderTarget2D::StaticClass(), TEXT("MinecraftIsolatedHud"));
        IsolatedHudTarget = NewObject<UTextureRenderTarget2D>(this, Name, RF_Transient);
        IsolatedHudTarget->ClearColor = FLinearColor::Transparent;
        IsolatedHudTarget->TargetGamma = Gamma;
        IsolatedHudTarget->InitCustomFormat(Size.X, Size.Y, PF_FloatRGBA, true);
    }

    FTextureRenderTargetResource* HudTarget = IsolatedHudTarget->GameThread_GetRenderTargetResource();
    if (!ensure(HudTarget))
    {
        return;
    }
    FCanvas HudCanvas(HudTarget, nullptr, SceneCanvas.GetTime(), Canvas->SceneView->GetFeatureLevel(), SceneCanvas.GetDPIScale());
    HudCanvas.CopyTransformStack(SceneCanvas);
    HudCanvas.SetWriteDestinationAlpha(true);
    HudCanvas.Clear(FLinearColor::Transparent);
    bool bHasHud;
    {
        TGuardValue<FCanvas*> RestoreSceneCanvas(Canvas->Canvas, &HudCanvas);
        bHasHud = DrawMinecraftUiOverlay(Canvas, true);
    }
    if (bFrameGeneration)
    {
        // Publish even an empty frame so the vendor never reuses the previous UI.
        HudCanvas.Flush_GameThread();
        BridgeFrameGeneration::QueueHud(*HudTarget, GameWindow.ToSharedRef(), *Viewport);
    }
    else if (bHasHud)
    {
        SceneCanvas.Flush_GameThread();
        HudCanvas.Flush_GameThread();
        BridgeFrameGeneration::CompositeHdrHud(*HudTarget, *SceneTarget);
    }
}

bool UBridgeViewportClient::DrawMinecraftUiOverlay(UCanvas* Canvas, bool bIsolated)
{
    bool bHasHud = false;
    UiRect = FIntRect(0, 0, 0, 0);
    ABridgeViewer* Target = Viewer.Get();
    const bool bShotActive = Target && Target->IsShotActive();
    if (PerformanceHud)
    {
        static const bool bTraceStages = FParse::Param(FCommandLine::Get(), TEXT("BridgeTraceGpuStages"));
        PerformanceHud->Update(BridgeSessionPerf::Enabled() || ((bTraceStages || (!bShotActive && bDebugPanelVisible)) && Target && Target->IsDrawingTerrain()));
    }
    const UTexture2D* Ui = Target ? Target->GetUiTexture() : nullptr;
    const bool bGpuUi = Target && Target->HasGpuUi();
    if (Target && !Target->IsShotHideHud() && Target->CanDrawHud() && (bGpuUi || (Ui && Ui->GetResource())) &&
        Viewport && Canvas && Canvas->SceneView && Canvas->SizeX > 0 && Canvas->SizeY > 0)
    {
        // UE has already set the origin and dimensions to the letterboxed player view.
        UiViewportSize = Viewport->GetSizeXY();
        const FIntPoint Origin = Canvas->SceneView->UnscaledViewRect.Min;
        UiRect = FIntRect(Origin, Origin + FIntPoint(Canvas->SizeX, Canvas->SizeY));
        if (bGpuUi)
        {
            Target->DrawGpuUi(Canvas, bIsolated);
        }
        else
        {
            Target->DrawCpuUi(Canvas, *Ui, bIsolated);
        }
        bDrewMinecraftUi = true;
        bHasHud = true;
    }
    if (Target && Target->ShouldRender3dCrosshair() && Canvas && Canvas->SizeX > 0 && Canvas->SizeY > 0)
    {
        bHasHud = true;
        const FVector2D Center(Canvas->SizeX * 0.5, Canvas->SizeY * 0.5);
        const double AxisLen = FMath::Clamp(FMath::Min(Canvas->SizeX, Canvas->SizeY) * 0.022, 10.0, 28.0);
        const FQuat CamQuat = Target->GetCameraOrientationUE();
        // MC world axes (+X East -> UE -Y, +Y Up -> UE +Z, +Z South -> UE +X).
        const FVector AxesUE[3] = {FVector(0.0, -1.0, 0.0), FVector(0.0, 0.0, 1.0), FVector(1.0, 0.0, 0.0)};
        const FLinearColor Colors[3] = {
            FLinearColor(1.0f, 0.25f, 0.25f, 1.0f),
            FLinearColor(0.25f, 1.0f, 0.25f, 1.0f),
            FLinearColor(0.35f, 0.55f, 1.0f, 1.0f)
        };
        for (int32 I = 0; I < 3; ++I)
        {
            const FVector Local = CamQuat.UnrotateVector(AxesUE[I]);
            const FVector2D End = Center + FVector2D(Local.Y * AxisLen, -Local.Z * AxisLen);
            FCanvasLineItem Outline(Center, End);
            Outline.SetColor(FLinearColor::Black);
            Outline.LineThickness = 3.0f;
            Canvas->DrawItem(Outline);
            FCanvasLineItem Line(Center, End);
            Line.SetColor(Colors[I]);
            Line.LineThickness = 1.5f;
            Canvas->DrawItem(Line);
        }
    }
    if (Target)
    {
        const uint16 Bottom = bShotActive ? 0 : DrawDebugPanel(Canvas, *Target);
        Target->SetDebugPanelBottom(Bottom);
        bHasHud |= Bottom != 0;
    }
    if (Canvas && Canvas->SceneView && Photo)
    {
        const FString PhotoStatus = Photo->GetStatus();
        if (!PhotoStatus.IsEmpty())
        {
            FCanvasTextItem Text(FVector2D(10.0, 10.0), FText::AsCultureInvariant(PhotoStatus),
                UEngine::GetSmallFont(), FLinearColor::White);
            Text.EnableShadow(FLinearColor::Black);
            Canvas->DrawItem(Text);
            bHasHud = true;
        }
    }
    return bHasHud;
}

uint16 UBridgeViewportClient::DrawDebugPanel(UCanvas* Canvas, const ABridgeViewer& Target) const
{
    if (!bDebugPanelVisible || !Target.IsDrawingTerrain() || !Canvas || !Canvas->SceneView ||
        Canvas->SizeX <= 0 || Canvas->SizeY <= 0)
    {
        return 0;
    }
    const UFont* Font = UEngine::GetSmallFont();
    if (!Font)
    {
        return 0;
    }

    const ABridgeViewer::FDebugStats& Stats = Target.GetDebugStats();
    TArray<FString, TInlineAllocator<12>> Lines;
    Lines.Add(Stats.FrameMs > 0 ? FString::Printf(TEXT("UE %.0f FPS  |  %.1f ms"), 1000.0 / Stats.FrameMs, Stats.FrameMs)
                               : TEXT("UE -- FPS  |  -- ms"));
    if (Stats.PresentedFPS > 0.0f)
    {
        Lines.Add(FString::Printf(TEXT("Output %.0f FPS (incl. FG)"), Stats.PresentedFPS));
    }
    if (PerformanceHud)
    {
        constexpr double BytesPerGiB = 1024.0 * 1024.0 * 1024.0;
        const FBridgePerformanceHud::FSample& Perf = PerformanceHud->GetSample();
        if (Stats.PresentedFPS > 0 && BridgeFrameGeneration::IsFsrActive() && Perf.GpuStages && Perf.GpuStages->Fsr)
        {
            const FBridgePerformanceHud::FFsrStages& Fsr = Perf.GpuStages->Fsr.GetValue();
            Lines.Add(FString::Printf(TEXT("FG prep  GPU %.2f | Render CPU %.2f ms"), Fsr.GpuPrepareMs, Fsr.RenderSetupMs));
        }
        Lines.Add(FString::Printf(TEXT("CPU  Game %.1f | Render %.1f | RHI %.1f ms"),
            Perf.GameMs, Perf.RenderMs, Perf.RhiMs));
        Lines.Add(FString::Printf(TEXT("CPU (UE) %.0f%% | RAM %.1f GiB | Present %.1f ms"),
            Perf.ProcessCpuPercent, Perf.ProcessWorkingSet / BytesPerGiB, Perf.PresentMs));
        Lines.Add(Perf.VramBudget > 0
            ? FString::Printf(TEXT("GPU %.1f ms | VRAM %.1f / %.1f GiB budget"), Perf.GpuMs,
                Perf.VramUsed / BytesPerGiB, Perf.VramBudget / BytesPerGiB)
            : FString::Printf(TEXT("GPU %.1f ms"), Perf.GpuMs));
        if (const auto& GpuStages = Perf.GpuStages)
        {
            Lines.Add(FString::Printf(TEXT("GPU  Setup %.1f | Base %.1f | Post %.1f ms"),
                GpuStages->SetupMs, GpuStages->BaseMs, GpuStages->PostMs));
            if (const auto& Fx = GpuStages->Lighting)
            {
                // Round cumulative boundaries so the displayed tenths also add up.
                const int32 Shadow = FMath::RoundToInt(10 * Fx->ShadowMs);
                const int32 LumenEnd = FMath::RoundToInt(10 * (Fx->ShadowMs + Fx->LumenMs));
                const int32 MegaLightsEnd = FMath::RoundToInt(10 * (Fx->ShadowMs + Fx->LumenMs + Fx->MegaLightsMs));
                const int32 CloudEnd = FMath::RoundToInt(10 * (Fx->ShadowMs + Fx->LumenMs + Fx->MegaLightsMs + Fx->CloudFogMs));
                const int32 WaterEnd = FMath::RoundToInt(10 * (GpuStages->LightingMs - Fx->SkyMs - Fx->OtherMs));
                const int32 SkyEnd = FMath::RoundToInt(10 * (GpuStages->LightingMs - Fx->OtherMs));
                const int32 Total = FMath::RoundToInt(10 * GpuStages->LightingMs);
                Lines.Add(FString::Printf(TEXT("FX %.1f | Shadow %.1f | Lumen %.1f | ML %.1f ms"),
                    Total * 0.1, Shadow * 0.1, (LumenEnd - Shadow) * 0.1, (MegaLightsEnd - LumenEnd) * 0.1));
                Lines.Add(FString::Printf(TEXT("Cloud/Fog %.1f | Water %.1f | Sky %.1f | Other %.1f"),
                    (CloudEnd - MegaLightsEnd) * 0.1, (WaterEnd - CloudEnd) * 0.1, (SkyEnd - WaterEnd) * 0.1, (Total - SkyEnd) * 0.1));
            }
            else
            {
                Lines.Add(FString::Printf(TEXT("FX %.1f ms | breakdown unavailable"), GpuStages->LightingMs));
            }
        }
        Lines.Add(FString::Printf(TEXT("Draws %d | Primitives %d"), Perf.Draws, Perf.Primitives));
    }
    Lines.Add(FString::Printf(TEXT("Sections: %u loaded, %u queued | Regions: %u"),
        Stats.LoadedSections, Stats.PendingSections, Stats.LoadedRegions));
    Lines.Add(FString::Printf(TEXT("View: %u chunks  |  %u columns"),
        uint32(Target.GetViewDistance()), uint32(Stats.ReceivedColumns)));
    constexpr double Margin = 6.0;
    constexpr double Padding = 5.0;
    double TextWidth = 0;
    double LineHeight = 0;
    for (const FString& Line : Lines)
    {
        double Width, Height;
        Canvas->StrLen(Font, Line, Width, Height);
        TextWidth = FMath::Max(TextWidth, Width);
        LineHeight = FMath::Max(LineHeight, Height + 2);
    }
    const double Width = TextWidth + 2 * Padding;
    const double Height = Lines.Num() * LineHeight + 2 * Padding;
    const double MaxScale = FMath::Min(Canvas->SizeX / (Width + 2 * Margin), Canvas->SizeY / (Height + 2 * Margin));
    const double Scale = FMath::Min(FMath::Clamp(Canvas->SizeY / 540.0, 1.0, 2.5), MaxScale);
    const FVector2D Origin(Canvas->SizeX - (Width + Margin) * Scale, Margin * Scale);
    FCanvasTileItem Background(Origin, FVector2D(Width, Height) * Scale, FLinearColor(0.055f, 0.055f, 0.055f, 0.62f));
    Background.BlendMode = Canvas->Canvas->IsWriteDestinationAlphaSet() ? SE_BLEND_AlphaBlend : SE_BLEND_Translucent;
    Canvas->DrawItem(Background);

    FVector2D Position = Origin + FVector2D(Padding, Padding) * Scale;
    for (const FString& Line : Lines)
    {
        FCanvasTextItem Text(Position, FText::AsCultureInvariant(Line), Font, FLinearColor(0.88f, 0.88f, 0.88f));
        Text.Scale = FVector2D(Scale, Scale);
        Canvas->DrawItem(Text);
        Position.Y += LineHeight * Scale;
    }
    // The Minecraft UI texture fills this same view. Report the fraction used by the panel plus spacing.
    const double Bottom = (Height + 2 * Margin) * Scale / Canvas->SizeY;
    return uint16(FMath::CeilToInt(FMath::Min(Bottom, 1.0) * MAX_uint16));
}

FIntPoint UBridgeViewportClient::GetBridgeViewportSize() const
{
    return Viewport ? Viewport->GetSizeXY() : FIntPoint::ZeroValue;
}

void UBridgeViewportClient::ApplyInitialMinecraftWindow(FIntPoint Position, FIntPoint Size)
{
    if (Viewer.IsValid() && Viewer->IsShotActive())
    {
        bInitialWindowHandled = true;
        return;
    }
    FSceneViewport* SceneViewport = GetGameViewport();
    const TSharedPtr<SWindow> GameWindow = GetWindow();
    if (bInitialWindowHandled || !SceneViewport || !GameWindow)
    {
        return;
    }
    bInitialWindowHandled = true;
    if (GameWindow->IsWindowMaximized() || (InitialWindowBounds && WindowBounds(*GameWindow) != *InitialWindowBounds))
    {
        return;
    }
    SceneViewport->ResizeFrame(Size.X, Size.Y, EWindowMode::Windowed);
    GameWindow->MoveWindowTo(FVector2D(Position));
}

void UBridgeViewportClient::ResizeMinecraftWindow(FIntPoint Size)
{
    if (Viewer.IsValid() && Viewer->IsShotActive())
    {
        return;
    }
    FSceneViewport* SceneViewport = GetGameViewport();
    const TSharedPtr<SWindow> GameWindow = GetWindow();
    if (!SceneViewport || !GameWindow || Size.X <= 0 || Size.Y <= 0)
    {
        return;
    }
    if (GameWindow->GetWindowMode() != EWindowMode::Windowed)
    {
        return;
    }
    if (GameWindow->IsWindowMaximized())
    {
        GameWindow->Restore();
    }
    FIntPoint Target = Size;
    if (FSlateApplication::IsInitialized() && !FSlateApplication::Get().IsRenderingOffScreen())
    {
        const FSlateRect WorkArea = FSlateApplication::Get().GetWorkArea(GameWindow->GetRectInScreen());
        const int32 WorkW = FMath::FloorToInt(WorkArea.Right - WorkArea.Left);
        const int32 WorkH = FMath::FloorToInt(WorkArea.Bottom - WorkArea.Top);
        if (WorkW >= 640 && WorkH >= 360)
        {
            Target.X = FMath::Min(Target.X, WorkW);
            Target.Y = FMath::Min(Target.Y, WorkH);
        }
    }
    SceneViewport->ResizeFrame(Target.X, Target.Y, EWindowMode::Windowed);
    LastPointer.Reset();
    UE_LOG(LogTemp, Display, TEXT("Minecraft window resized to %dx%d."), Target.X, Target.Y);
}

void UBridgeViewportClient::SetMinecraftFullscreen(bool bFullscreen)
{
    if (Viewer.IsValid() && Viewer->IsShotActive())
    {
        return;
    }
    if (const TSharedPtr<SWindow> GameWindow = GetWindow())
    {
        const EWindowMode::Type Mode = bFullscreen ? EWindowMode::WindowedFullscreen : EWindowMode::Windowed;
        if (GameWindow->GetWindowMode() != Mode)
        {
            GameWindow->SetWindowMode(Mode);
            LastPointer.Reset();
            UE_LOG(LogTemp, Display, TEXT("Minecraft window mode: %s."), bFullscreen ? TEXT("Borderless fullscreen") : TEXT("Windowed"));
        }
    }
}

uint64 UBridgeViewportClient::PollMinecraftPresentation()
{
#if PLATFORM_WINDOWS
    const TSharedPtr<SWindow> GameWindow = GetWindow();
    const TSharedPtr<FGenericWindow> Native = GameWindow ? GameWindow->GetNativeWindow() : nullptr;
    if (!bDrewMinecraftUi || !WindowsInput || !Native || !Native->GetOSWindowHandle())
    {
        return 0;
    }
    if (!bHandoffFenceStarted)
    {
        WindowsInput->SetWindow(Native);
        // The previous frame queued the Minecraft HUD draw and window present.
        HandoffFence.BeginFence(FRenderCommandFence::ESyncDepth::RHIThread);
        bHandoffFenceStarted = true;
        UE_LOG(LogTemp, Display, TEXT("VoxGlint presentation first UI submitted, waiting for RHI fence."));
    }
    if (!HandoffFence.IsFenceComplete())
    {
        return 0;
    }
    if (!bHandoffFenceReported)
    {
        bHandoffFenceReported = true;
        UE_LOG(LogTemp, Display, TEXT("VoxGlint presentation RHI fence complete, revealing candidate window."));
    }
    if (WindowsInput->RevealWindow())
    {
        UE_LOG(LogTemp, Display, TEXT("Minecraft UI presented; UE window ready for handoff."));
        return reinterpret_cast<UPTRINT>(Native->GetOSWindowHandle());
    }
#elif PLATFORM_MAC
    const TSharedPtr<SWindow> GameWindow = GetWindow();
    if (bDrewMinecraftUi && GameWindow)
    {
        if (!bHandoffFenceStarted)
        {
            HandoffFence.BeginFence(FRenderCommandFence::ESyncDepth::RHIThread);
            bHandoffFenceStarted = true;
        }
        if (HandoffFence.IsFenceComplete())
        {
            GameWindow->BringToFront(true);
            return 1; // macOS peers use a readiness flag, without sharing a Cocoa pointer.
        }
    }
#endif
    return 0;
}

void UBridgeViewportClient::ResetMinecraftPresentation()
{
    bDrewMinecraftUi = false;
    bHandoffFenceStarted = false;
    bHandoffFenceReported = false;
    bAutoCaptureOnFocus = true;
}

void UBridgeViewportClient::HoldMinecraftWorld(bool bHeld)
{
    bDisableWorldRendering = bHeld;
}

void UBridgeViewportClient::ReleaseMinecraftPresentation()
{
    HoldMinecraftWorld(true);
    CancelPhoto(TEXT("VoxGlint mode switch"));
    ReleaseControl(TEXT("VoxGlint mode switch"));
    bAutoCaptureOnFocus = false;
#if PLATFORM_WINDOWS
    if (WindowsInput)
    {
        WindowsInput->Reset();
        WindowsInput->RetireWindow();
    }
    uint32 ParentPid = 0;
    if (LexTryParseString(ParentPid, *FPlatformMisc::GetEnvironmentVariable(TEXT("MCUE_PARENT_PID"))) && ParentPid != 0)
    {
        ::AllowSetForegroundWindow(ParentPid);
    }
#endif
}

void UBridgeViewportClient::BeginDestroy()
{
    if (IsolatedHudTarget)
    {
        BridgeFrameGeneration::ReleaseHudOutput();
        IsolatedHudTarget = nullptr;
    }
    PerformanceHud.Reset();
    Photo.Reset();
#if PLATFORM_MAC
    if (MacKeyboard && FSlateApplication::IsInitialized())
    {
        FSlateApplication::Get().UnregisterInputPreProcessor(MacKeyboard);
        MacKeyboard.Reset();
    }
#endif
    WindowsInput.Reset();
    if (FileDropLayer)
    {
        RemoveViewportWidgetContent(FileDropLayer.ToSharedRef());
        FileDropLayer.Reset();
    }
    Super::BeginDestroy();
}

bool UBridgeViewportClient::WindowCloseRequested()
{
    if (!Super::WindowCloseRequested())
    {
        return false;
    }
    if (ABridgeViewer* Target = Viewer.Get())
    {
        Target->CloseMinecraft();
    }
    return true;
}
