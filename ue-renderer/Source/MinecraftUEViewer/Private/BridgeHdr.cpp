#include "BridgeHdr.h"

#include "BridgeDisplayColor.h"
#include "BridgeFrameGeneration.h"
#include "DynamicRHI.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/GameUserSettings.h"
#include "HAL/IConsoleManager.h"
#include "HDRHelper.h"
#include "Misc/App.h"
#include "Misc/ConfigCacheIni.h"
#include "RenderingThread.h"
#include "Widgets/SWindow.h"

#if PLATFORM_WINDOWS
#include "Windows/IDXGISwapchainProvider.h"
#endif
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogBridgeHdr, Log, All);

namespace BridgeHdr
{
namespace
{
    using BridgeDisplayColor::EEncoding;

    enum class EReason { Off, Active, NoDisplay, NoHDR, NoPeak, Unsupported, Disabled, Switching, Failed };

    const TCHAR* ReasonName(EReason Reason)
    {
        switch (Reason)
        {
        case EReason::Off: return TEXT("Off");
        case EReason::Active: return TEXT("Active");
        case EReason::NoDisplay: return TEXT("NoDisplay");
        case EReason::NoHDR: return TEXT("NoHDR");
        case EReason::NoPeak: return TEXT("NoPeak");
        case EReason::Unsupported: return TEXT("Unsupported");
        case EReason::Disabled: return TEXT("Disabled");
        case EReason::Switching: return TEXT("Switching");
        default: return TEXT("Failed");
        }
    }

    struct FTarget
    {
        int32 Peak = 0;
        int32 Paper = 0;
        int32 Ui = 0;

        bool Enabled() const { return Peak != 0; }
        bool operator==(const FTarget&) const = default;
    };

    struct FOutput
    {
        int32 Mode = 0;
        EReason Reason = EReason::Off;
        EEncoding Format = EEncoding::SDR;
        FTarget Values;
        bool bCalibrating = false;

        bool operator==(const FOutput&) const = default;
    };

    struct FUserDefaults
    {
        int32 Peak;
        float Paper;
        float Ui;
        bool bSeparate;
        bool bCalibrated;

        explicit FUserDefaults(const UGameUserSettings& User)
            : Peak(User.GetMaximumHDRDisplayNits()), Paper(User.GetHDRPaperWhiteNits()),
              Ui(User.GetHDRUILuminanceNits()), bSeparate(User.IsHDRUILuminanceSeparate()),
              bCalibrated(User.IsHDRCalibrationUsed()) {}

        void Restore(UGameUserSettings& User) const
        {
            User.SetHDRCalibrationUsed(bCalibrated);
            User.SetHDRPaperWhiteNits(Paper);
            User.SetHDRUILuminanceNits(Ui);
            User.SetHDRUILuminanceSeparate(bSeparate);
            User.EnableHDRDisplayOutput(false, Peak);
        }
    };

    // Match UE's HDRGetMetaDataForWindow, including screens left of the primary.
    // An off-desktop window must never inherit display zero's HDR capability.
    int32 SelectDisplay(const FIntRect& Rect, const FDisplayInformationArray& Screens)
    {
        int32 Selected = INDEX_NONE;
        int64 Area = 0;
        for (int32 Index = 0; Index < Screens.Num(); ++Index)
        {
            FIntRect Intersection = Rect;
            Intersection.Clip(Screens[Index].DesktopCoordinates);
            const int64 Overlap = int64(Intersection.Width()) * Intersection.Height();
            if (Overlap > Area)
            {
                Area = Overlap;
                Selected = Index;
            }
        }
        return Selected;
    }

    FTarget Resolve(const FSettings& Settings, const FDisplayInformation& Screen, EReason& Reason)
    {
        if (Settings.Mode != 1 && Settings.Mode != 2)
        {
            Reason = EReason::Off;
            return {};
        }
        if (!Screen.bHDRSupported)
        {
            Reason = EReason::NoHDR;
            return {};
        }
        const float Peak = Screen.MaximumLuminanceInNits;
        const bool bValidPeak = FMath::IsFinite(Peak) && Peak >= 200.f && Peak <= 10000.f;
        const bool bManualPeak = Settings.PeakNits >= 200 && Settings.PeakNits <= 10000;
        if (!bValidPeak && !bManualPeak && Settings.Mode == 1)
        {
            Reason = EReason::NoPeak;
            return {};
        }
        const int32 Nits = bManualPeak ? Settings.PeakNits : bValidPeak ? FMath::RoundToInt(Peak) : 1000;
        Reason = EReason::Active;
        const int32 Limit = FMath::Min(Nits, 500);
        return {Nits, FMath::Clamp(Settings.PaperWhiteNits, 80, Limit), FMath::Clamp(Settings.UiNits, 80, Limit)};
    }

#if PLATFORM_WINDOWS
    // UE substitutes 1000 when DXGI has no luminance metadata. In Auto mode distinguish
    // that from a real 1000 nit display. Never retain an output across a monitor change.
    float ReportedPeak(IDXGISwapChain1& Chain, const FIntRect& Rect)
    {
        TRefCountPtr<IDXGIOutput> Parent;
        TRefCountPtr<IDXGIOutput6> Device;
        DXGI_OUTPUT_DESC1 Info{};
        if (SUCCEEDED(Chain.GetContainingOutput(Parent.GetInitReference())) &&
            SUCCEEDED(Parent->QueryInterface(IID_PPV_ARGS(Device.GetInitReference()))) &&
            SUCCEEDED(Device->GetDesc1(&Info)))
        {
            const RECT& Desktop = Info.DesktopCoordinates;
            if (FIntRect(Desktop.left, Desktop.top, Desktop.right, Desktop.bottom) == Rect)
            {
                return Info.MaxLuminance;
            }
        }
        return 0.f;
    }
#endif

    FTarget ChooseTarget(const FSettings& Settings, EReason& Reason, double Now)
    {
        if (!Settings.Mode)
        {
            Reason = EReason::Off;
            return {};
        }
#if PLATFORM_WINDOWS
        if (!IsHDRAllowed())
        {
            Reason = EReason::Disabled;
            return {};
        }
        if (GDynamicRHI && GDynamicRHI->GetInterfaceType() == ERHIInterfaceType::D3D12 && FApp::CanEverRender() &&
            FSlateApplication::IsInitialized() && !FSlateApplication::Get().IsRenderingOffScreen())
        {
            Reason = EReason::NoDisplay;
            const auto Window = GEngine->GameViewport->GetWindow();
            auto* Chain = static_cast<IDXGISwapChain1*>(BridgeFrameGeneration::GetGameSwapchain());
            if (!Window || !Window->GetNativeWindow() || !Chain) return {};
            const FVector2D Start = Window->GetPositionInScreen();
            const FVector2D End = Start + Window->GetSizeInScreen();
            FDisplayInformationArray Displays;
            RHIGetDisplaysInformation(Displays);
            const int32 Index = SelectDisplay(FIntRect(int32(Start.X), int32(Start.Y), int32(End.X), int32(End.Y)), Displays);
            if (Index == INDEX_NONE) return {};
            if (!GRHISupportsHDROutput)
            {
                Reason = EReason::NoHDR;
                return {};
            }
            auto& Screen = Displays[Index];
            if (Screen.bHDRSupported && Screen.MaximumLuminanceInNits == 1000.f &&
                Settings.Mode == 1 && !Settings.PeakNits)
            {
                static FIntRect LastRect;
                static double Expiry = 0.;
                static float LastPeak = 0.f;
                if (Now >= Expiry || LastRect != Screen.DesktopCoordinates)
                {
                    LastRect = Screen.DesktopCoordinates;
                    LastPeak = ReportedPeak(*Chain, LastRect);
                    Expiry = Now + 2.;
                }
                Screen.MaximumLuminanceInNits = LastPeak;
            }
            return Resolve(Settings, Screen, Reason);
        }
#endif
        Reason = EReason::Unsupported;
        return {};
    }

    // UE owns SetColorSpace1. Verify native format and DXGI presentation support.
    bool CheckSwapchain(EEncoding Format)
    {
#if PLATFORM_WINDOWS
        auto* Chain = static_cast<IDXGISwapChain1*>(BridgeFrameGeneration::GetGameSwapchain());
        DXGI_SWAP_CHAIN_DESC1 Desc{};
        if (!Chain || FAILED(Chain->GetDesc1(&Desc))) return false;
        const bool bLinear = Format == EEncoding::ScRGB;
        if (Desc.Format != (bLinear ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R10G10B10A2_UNORM)) return false;
        TRefCountPtr<IDXGISwapChain3> Chain3;
        if (FAILED(Chain->QueryInterface(IID_PPV_ARGS(Chain3.GetInitReference())))) return false;
        UINT Flags = 0;
        const DXGI_COLOR_SPACE_TYPE Space = bLinear ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 :
            DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        return SUCCEEDED(Chain3->CheckColorSpaceSupport(Space, &Flags)) &&
            (Flags & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) != 0;
#else
        return false;
#endif
    }

    FOutput Output;
    FCalibration RenderCalibration;
    TOptional<FUserDefaults> Defaults;
    FTarget Applied;
    FTarget Failed;
    bool bSuspended = false;
    double AppliedAt = 0;
    double NextCheck = 0;
    double Deadline = 0;
    int32 LastRequest = INDEX_NONE;

    void Apply(UGameUserSettings& User, const FTarget& Target)
    {
        if (!Defaults) Defaults.Emplace(User);
        // HDRConfigureCVars updates the global ACES curve read by the renderer.
        FlushRenderingCommands();
        if (Target.Enabled())
        {
            User.SetHDRCalibrationUsed(true);
            User.SetHDRPaperWhiteNits(float(Target.Paper));
            User.SetHDRUILuminanceSeparate(true);
            User.SetHDRUILuminanceNits(float(Target.Ui));
            User.EnableHDRDisplayOutput(true, Target.Peak);
        }
        else
        {
            Defaults->Restore(User);
        }
        IConsoleManager::Get().CallAllConsoleVariableSinks();
        Applied = Target;
    }

    bool Publish(const FOutput& Next)
    {
        if (Output == Next) return false;
        Output = Next;
        const FTarget& V = Output.Values;
        const FCalibration Copy{Output.bCalibrating, float(V.Peak), float(V.Paper), float(V.Ui)};
        ENQUEUE_RENDER_COMMAND(MinecraftHDRCalibration)([Copy](FRHICommandListImmediate&)
        {
            RenderCalibration = Copy;
        });
        UE_LOG(LogBridgeHdr, Display, TEXT("%s"), *Status().TrimEnd());
        return true;
    }
}

bool Update(const FSettings& Settings, double Now)
{
    check(IsInGameThread());
    if (!GEngine || !GEngine->GameViewport || !GEngine->GameViewport->Viewport) return false;
    UGameUserSettings* User = GEngine->GetGameUserSettings();
    if (!User) return false;
    const FViewport& View = *GEngine->GameViewport->Viewport;
    if (!Settings.Mode && !Output.Mode && !bSuspended && !User->IsHDREnabled() && !View.GetSceneHDREnabled())
    {
        LastRequest = Settings.CalibrationRequest;
        return false;
    }
    const auto Window = GEngine->GameViewport->GetWindow();
    if (Window && Window->IsWindowMinimized()) return false;

    FOutput Next;
    Next.Mode = Settings.Mode;
    FTarget Target = ChooseTarget(Settings, Next.Reason, Now);
    if (Target != Failed || Settings.Mode != Output.Mode) Failed = {};
    if (Failed.Enabled())
    {
        Target = {};
        Next.Reason = EReason::Failed;
    }

    const EEncoding Format = View.GetSceneHDREnabled() ?
        BridgeDisplayColor::Encoding(View.GetDisplayOutputFormat()) : EEncoding::SDR;
    Next.Format = Format;
    if (Format != EEncoding::SDR) Next.Values = Applied;
    if (Target != Applied || (!Target.Enabled() && User->IsHDREnabled()))
    {
        if (!bSuspended)
        {
            // One present with FG off releases the previous UI and swap-chain references.
            BridgeFrameGeneration::SetDisplayTransition(true);
            bSuspended = true;
        }
        else
        {
            Apply(*User, Target);
            AppliedAt = Now;
            NextCheck = 0;
        }
        Next.Reason = EReason::Switching;
    }
    else if (Target.Enabled())
    {
        const bool bReady = Format != EEncoding::SDR && IsHDREnabled() &&
            FMath::IsNearlyEqual(View.GetHDRPaperWhiteInNits(), float(Target.Paper)) &&
            ((!bSuspended && Format == Output.Format && Now < NextCheck) || CheckSwapchain(Format));
        if (bReady && (Now >= NextCheck || bSuspended)) NextCheck = Now + 2.;
        if (!bReady)
        {
            if (!bSuspended)
            {
                BridgeFrameGeneration::SetDisplayTransition(true);
                bSuspended = true;
                AppliedAt = Now;
            }
            Next.Reason = EReason::Switching;
            if (Now - AppliedAt > 2.)
            {
                UE_LOG(LogBridgeHdr, Warning, TEXT("HDR format negotiation failed. Restoring SDR until the display or preference changes."));
                Failed = Target;
                Apply(*User, {});
            }
        }
    }
    else if (Format != EEncoding::SDR)
    {
        Next.Reason = EReason::Switching;
    }

    if (bSuspended && Next.Reason != EReason::Switching)
    {
        bSuspended = false;
        BridgeFrameGeneration::SetDisplayTransition(false);
    }
    if (Next.Reason != EReason::Active && Next.Reason != EReason::Switching) Deadline = 0;
    if (Settings.CalibrationRequest != LastRequest)
    {
        Deadline = LastRequest != INDEX_NONE && (Settings.CalibrationRequest & 1) && Target.Enabled() && Format != EEncoding::SDR
            ? Now + 12. : 0.;
        LastRequest = Settings.CalibrationRequest;
    }
    Next.bCalibrating = Now < Deadline && Format != EEncoding::SDR && Applied.Enabled();
    if (Next.bCalibrating) Next.Values = Applied;
    return Publish(Next);
}

FString Status()
{
    const auto& V = Output.Values;
    return FString::Printf(TEXT("HdrOutput=%d HdrFormat=%s HdrReason=%s HdrPeakNits=%d HdrPaperWhiteNits=%d HdrUiNits=%d HdrCalibrationActive=%d\n"),
        Output.Mode, Output.Format == EEncoding::ScRGB ? TEXT("scRGB") : Output.Format == EEncoding::PQ ? TEXT("HDR10") : TEXT("SDR"),
        ReasonName(Output.Reason), V.Peak, V.Paper, V.Ui, Output.bCalibrating);
}

FCalibration GetCalibration()
{
    if (IsInRenderingThread()) return RenderCalibration;
    check(IsInGameThread());
    return {Output.bCalibrating, float(Output.Values.Peak), float(Output.Values.Paper), float(Output.Values.Ui)};
}

void RestoreUserSettings()
{
    // UGameEngine::PreExit saves before broadcasting OnEnginePreExit. Do not let one
    // instance's temporary HDR calibration become another instance's boot setting.
    if (Defaults && GEngine && GEngine->GetGameUserSettings())
    {
        UGameUserSettings* User = GEngine->GetGameUserSettings();
        Defaults->Restore(*User);
        User->SaveConfig(CPF_Config, *GGameUserSettingsIni);
    }
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHdrPolicyTest, "MinecraftUEViewer.HDR.DisplayPolicy",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FHdrPolicyTest::RunTest(const FString& Parameters)
{
    FDisplayInformationArray Screens;
    Screens.SetNum(2);
    Screens[0].DesktopCoordinates = FIntRect(0, 0, 1920, 1080);
    Screens[1].DesktopCoordinates = FIntRect(-1920, 0, 0, 1080);
    TestEqual(TEXT("Largest overlap wins"), SelectDisplay({-600, 0, 200, 700}, Screens), 1);
    TestEqual(TEXT("Tie follows UE order"), SelectDisplay({-200, 0, 200, 400}, Screens), 0);
    TestEqual(TEXT("Off the desktop"), SelectDisplay({2000, 0, 2300, 600}, Screens), INDEX_NONE);
    EReason Reason{};
    auto& Screen = Screens[1];
    Screen.bHDRSupported = true;
    Screen.MaximumLuminanceInNits = 400;
    TestFalse(TEXT("SDR default on HDR display"), Resolve({}, Screen, Reason).Enabled());
    TestTrue(TEXT("Native peak"), Resolve({1}, Screen, Reason) == FTarget{400, 203, 203});
    TestTrue(TEXT("Clamp both whites"), Resolve({2, 300, 500, 470}, Screen, Reason) == FTarget{300, 300, 300});
    Screen.MaximumLuminanceInNits = 0;
    TestFalse(TEXT("Missing peak in auto"), Resolve({1}, Screen, Reason).Enabled());
    TestTrue(TEXT("Manual calibration"), Resolve({1, 600, 145, 110}, Screen, Reason) == FTarget{600, 145, 110});
    TestEqual(TEXT("Missing peak, explicit on"), Resolve({2}, Screen, Reason).Peak, 1000);
    Screen.bHDRSupported = false;
    TestFalse(TEXT("Never force unsupported display"), Resolve({2, 1000}, Screen, Reason).Enabled());
    return true;
}
#endif
}
