#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"

class ABridgeViewer;
class FViewport;
class IFileHandle;

class FBridgeShotCapture final
{
public:
    static TUniquePtr<FBridgeShotCapture> CreateFromCommandLine();
    ~FBridgeShotCapture();

    bool IsActive() const { return bEnabled; }
    bool WantsStrictClipmap() const { return bEnabled && bRequireClipmap; }
    bool IsCapturingOrWarming() const { return State == EState::Warmup || State == EState::Capturing; }
    bool ShouldHideHud() const;
    bool ShouldHideHand() const;
    bool HasCameraOverride() const { return State == EState::Warmup || State == EState::Capturing; }
    bool HasClockOverride() const { return State == EState::Warmup || State == EState::Capturing; }
    float GetClock() const { return CurrentClock; }
    bool HasSunOverride() const { return HasCameraOverride() && bCurrentSunOverride; }
    FVector GetSunDirection() const { return CurrentSunDir; }
    double GetEarthScrollX() const { return EarthScrollX; }
    double GetEarthScrollY() const { return EarthScrollY; }

    void PreFrameTick(ABridgeViewer& Viewer);
    bool ApplyCameraOverride(ABridgeViewer& Viewer);
    void CaptureViewportFrame(ABridgeViewer& Viewer, FViewport* InViewport);

private:
    struct FShotRow
    {
        int32 Frame = 0;
        double TimeSec = 0.0;
        FVector PosMC = FVector::ZeroVector;
        double YawDeg = 0.0;
        double PitchDeg = 0.0;
        float VerticalFov = 70.0f;
        FVector SunDir = FVector::ZeroVector;
        bool bSunOverride = false;
        float CloudCoverage = 0.56f;
        float CloudMid = 1.2f;
        float CloudCirrus = 1.4f;
        float HideTerrainY = 2200.0f;
        float FullPlanetY = 8000.0f;
        float TargetOrbitKm = 9500.0f;
        float CoronaIntensity = 1.0f;
        float CoronaScale = 1.0f;
        float SunDiskScale = 1.0f;
        bool bCapture = true;
    };

    struct FPassSpec
    {
        FString Name;
        bool bHideHud = false;
        bool bHideHand = false;
    };

    enum class EState : uint8
    {
        WaitingForScene,
        Warmup,
        Capturing,
        Finished
    };

    bool LoadConfig(const FString& ConfigPath);
    bool LoadTrajectory(const FString& TrajectoryPath);
    bool StartPass(ABridgeViewer& Viewer, int32 NextPassIndex);
    bool FinishPass(ABridgeViewer& Viewer);
    void Abort(ABridgeViewer& Viewer, const FString& Reason);
    void ApplyRowCVars(const FShotRow& Row);

    bool bEnabled = false;
    EState State = EState::WaitingForScene;
    FString OutputDir;
    int32 WarmupFrames = 90;
    double ReadySeconds = 0;
    bool bProfileGpu = false;
    TSharedFuture<FString> ProfileWrite;
    double FixedFps = 60.0;
    float BaseClock = 100.0f;
    bool bRequireClipmap = true;
    bool bStrictLod = false;
    bool bWriteRaw = true;
    bool bWritePng = false;
    double EarthScrollX = 0.0;
    double EarthScrollY = 0.0;

    TArray<FShotRow> Rows;
    TArray<FPassSpec> Passes;
    TArray<FString> VoxelModes;

    int32 PassIndex = -1;
    int32 WarmupCounter = 0;
    int32 RowIndex = 0;
    int32 SavedFrameCount = 0;
    int32 ExpectedFrameCount = 0;
    double WaitStartTime = 0.0;
    double LodPreflightDeadline = 0.0;
    double NextWaitLog = 0.0;
    double PassStartTime = 0.0;

    float CurrentClock = 100.0f;
    FVector CurrentSunDir = FVector(0.0, 1.0, 0.2);
    bool bCurrentSunOverride = false;
    bool bCaptureThisDraw = false;
    int32 PendingCaptureFrameId = -1;
    int32 CapturedWidth = 0;
    int32 CapturedHeight = 0;

    TUniquePtr<IFileHandle> RawFile;
    TArray<FColor> PixelBuffer;
};
