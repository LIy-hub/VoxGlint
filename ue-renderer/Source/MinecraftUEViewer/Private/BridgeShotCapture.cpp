#include "BridgeShotCapture.h"

#include "BridgeLodContract.h"
#include "BridgeQuality.h"
#include "BridgeShmProtocol.h"
#include "BridgeViewer.h"
#include "BridgeViewportClient.h"
#include "BridgeWaterSim.h"
#include "BridgeWire.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Engine/Engine.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformFileManager.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "UnrealClient.h"
#if PLATFORM_WINDOWS
#include "VoxelClipmapActor.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif
#endif

DEFINE_LOG_CATEGORY_STATIC(LogBridgeShotCapture, Log, All);
CSV_DEFINE_CATEGORY(McShot, true);

namespace
{
    void SetCVarFloat(const TCHAR* Name, float Value)
    {
        if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(Name))
        {
            Var->Set(Value, ECVF_SetByConsole);
        }
    }

    void SetCVarInt(const TCHAR* Name, int32 Value)
    {
        if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(Name))
        {
            Var->Set(Value, ECVF_SetByConsole);
        }
    }

#if PLATFORM_WINDOWS
    MinecraftVoxelClipmap::ELodFallbackFlags GetConclusivePreflightFlags(const FLodContractSnapshot& Snapshot)
    {
        using namespace MinecraftVoxelClipmap;
        // Native source negotiation and asynchronous reads can still fill missing source data before capture.
        ELodFallbackFlags Flags = Snapshot.FallbackFlags;
        if (!Snapshot.External.bStreamError) Flags &= ~ELodFallbackFlags::SourceDataMissing;
        // The integrated server may report its startup radius before applying the requested view.
        if (!Snapshot.bNearViewStable) Flags &= ~ELodFallbackFlags::ClientViewMismatch;
        return Flags;
    }
#endif
}

TUniquePtr<FBridgeShotCapture> FBridgeShotCapture::CreateFromCommandLine()
{
    FString ConfigPath;
    if (!FParse::Value(FCommandLine::Get(), TEXT("BridgeShotConfig="), ConfigPath) || ConfigPath.IsEmpty())
    {
        return nullptr;
    }
    ConfigPath = FPaths::ConvertRelativePathToFull(ConfigPath.TrimQuotes());
    TUniquePtr<FBridgeShotCapture> Capture(new FBridgeShotCapture());
    if (!Capture->LoadConfig(ConfigPath))
    {
        UE_LOG(LogBridgeShotCapture, Error, TEXT("Failed to load shot capture config: %s"), *ConfigPath);
        return nullptr;
    }
    return Capture;
}

FBridgeShotCapture::~FBridgeShotCapture()
{
    RawFile.Reset();
    if (bEnabled)
    {
        FApp::SetUseFixedTimeStep(false);
    }
}

bool FBridgeShotCapture::LoadConfig(const FString& ConfigPath)
{
    FString Content;
    if (!FFileHelper::LoadFileToString(Content, *ConfigPath))
    {
        return false;
    }

    FString TrajectoryPath;
    FString PassesStr = TEXT("hud,clean");
    double LodPreflightTimeout = 180.0;
    TArray<FString> Lines;
    Content.ParseIntoArrayLines(Lines, true);
    for (FString Line : Lines)
    {
        Line.TrimStartAndEndInline();
        if (Line.IsEmpty() || Line.StartsWith(TEXT("#")) || Line.StartsWith(TEXT(";")))
        {
            continue;
        }
        FString Key, Val;
        if (!Line.Split(TEXT("="), &Key, &Val))
        {
            continue;
        }
        Key.TrimStartAndEndInline();
        Val.TrimStartAndEndInline();
        if (Key.Equals(TEXT("Trajectory"), ESearchCase::IgnoreCase)) TrajectoryPath = Val;
        else if (Key.Equals(TEXT("OutputDir"), ESearchCase::IgnoreCase)) OutputDir = Val;
        else if (Key.Equals(TEXT("WarmupFrames"), ESearchCase::IgnoreCase)) WarmupFrames = FMath::Max(1, FCString::Atoi(*Val));
        else if (Key.Equals(TEXT("ReadySeconds"), ESearchCase::IgnoreCase)) ReadySeconds = FMath::Max(0., FCString::Atod(*Val));
        else if (Key.Equals(TEXT("ProfileGpu"), ESearchCase::IgnoreCase)) bProfileGpu = FCString::Atoi(*Val) != 0;
        else if (Key.Equals(TEXT("FixedFps"), ESearchCase::IgnoreCase)) FixedFps = FMath::Clamp(FCString::Atod(*Val), 1.0, 240.0);
        else if (Key.Equals(TEXT("BaseClock"), ESearchCase::IgnoreCase)) BaseClock = FCString::Atof(*Val);
        else if (Key.Equals(TEXT("Passes"), ESearchCase::IgnoreCase)) PassesStr = Val;
        else if (Key.Equals(TEXT("VoxelModes"), ESearchCase::IgnoreCase)) Val.ParseIntoArray(VoxelModes, TEXT(","), true);
        else if (Key.Equals(TEXT("RequireClipmap"), ESearchCase::IgnoreCase)) bRequireClipmap = FCString::Atoi(*Val) != 0;
        else if (Key.Equals(TEXT("LodPreflightTimeoutSeconds"), ESearchCase::IgnoreCase)) LodPreflightTimeout = FMath::Clamp(FCString::Atod(*Val), 1.0, 3600.0);
        else if (Key.Equals(TEXT("WriteRaw"), ESearchCase::IgnoreCase)) bWriteRaw = FCString::Atoi(*Val) != 0;
        else if (Key.Equals(TEXT("WritePng"), ESearchCase::IgnoreCase)) bWritePng = FCString::Atoi(*Val) != 0;
        else if (Key.Equals(TEXT("EarthScrollX"), ESearchCase::IgnoreCase)) EarthScrollX = FCString::Atod(*Val);
        else if (Key.Equals(TEXT("EarthScrollY"), ESearchCase::IgnoreCase)) EarthScrollY = FCString::Atod(*Val);
    }

    if (TrajectoryPath.IsEmpty() || OutputDir.IsEmpty())
    {
        UE_LOG(LogBridgeShotCapture, Error, TEXT("Config missing Trajectory or OutputDir."));
        return false;
    }

    if (!LoadTrajectory(TrajectoryPath))
    {
        return false;
    }

    TArray<FString> PassTokens;
    PassesStr.ParseIntoArray(PassTokens, TEXT(","), true);
    for (FString Token : PassTokens)
    {
        Token.TrimStartAndEndInline();
        if (Token.IsEmpty()) continue;
        FPassSpec Spec;
        Spec.Name = Token;
        const bool bClean = Token.Contains(TEXT("clean"), ESearchCase::IgnoreCase);
        const bool bNoHud = Token.Contains(TEXT("nohud"), ESearchCase::IgnoreCase);
        const bool bNoHand = Token.Contains(TEXT("nohand"), ESearchCase::IgnoreCase);
        Spec.bHideHud = bClean || bNoHud;
        Spec.bHideHand = bClean || bNoHand;
        Passes.Add(MoveTemp(Spec));
    }
    if (Passes.IsEmpty())
    {
        Passes.Add({TEXT("hud"), false, false});
        Passes.Add({TEXT("clean"), true, true});
    }

    if (!VoxelModes.IsEmpty() && VoxelModes.Num() != Passes.Num())
    {
        UE_LOG(LogBridgeShotCapture, Error, TEXT("VoxelModes needs one method per pass."));
        return false;
    }
    for (FString& Mode : VoxelModes)
    {
        Mode.TrimStartAndEndInline();
        if (Mode != TEXT("lumen") && Mode != TEXT("native") && Mode != TEXT("uncached") && Mode != TEXT("raw")
            && Mode != TEXT("temporal") && Mode != TEXT("reference") && Mode != TEXT("single") && Mode != TEXT("fixed")
            && Mode != TEXT("fullclouds") && Mode != TEXT("wide") && Mode != TEXT("double")
            && Mode != TEXT("unmasked")
            && Mode != TEXT("spatial") && Mode != TEXT("perhit") && Mode != TEXT("perhit8")
            && Mode != TEXT("nobounceview") && Mode != TEXT("diffuseview") && Mode != TEXT("glossy16")
            && Mode != TEXT("cloud192") && Mode != TEXT("cloud144") && Mode != TEXT("cloudstep2")
            && Mode != TEXT("cloudstep3") && Mode != TEXT("cloud192step2"))
        {
            UE_LOG(LogBridgeShotCapture, Error, TEXT("Unknown voxel profiling mode %s"), *Mode);
            return false;
        }
    }

    IFileManager::Get().MakeDirectory(*OutputDir, true);
    bEnabled = true;
    State = EState::WaitingForScene;
    WaitStartTime = FPlatformTime::Seconds();
    LodPreflightDeadline = WaitStartTime + LodPreflightTimeout;
    UE_LOG(LogBridgeShotCapture, Display,
        TEXT("Loaded shot config: rows=%d passes=%d fps=%.2f warmup=%d raw=%d png=%d clipmap=%d out=%s"),
        Rows.Num(), Passes.Num(), FixedFps, WarmupFrames, int32(bWriteRaw), int32(bWritePng),
        int32(bRequireClipmap), *OutputDir);
    return true;
}

bool FBridgeShotCapture::LoadTrajectory(const FString& TrajectoryPath)
{
    FString Content;
    if (!FFileHelper::LoadFileToString(Content, *TrajectoryPath))
    {
        UE_LOG(LogBridgeShotCapture, Error, TEXT("Cannot read trajectory CSV: %s"), *TrajectoryPath);
        return false;
    }
    TArray<FString> Lines;
    Content.ParseIntoArrayLines(Lines, true);
    Rows.Reserve(Lines.Num());
    for (FString Line : Lines)
    {
        Line.TrimStartAndEndInline();
        if (Line.IsEmpty() || Line.StartsWith(TEXT("#")) || Line.StartsWith(TEXT("frame")))
        {
            continue;
        }
        TArray<FString> Cols;
        Line.ParseIntoArray(Cols, TEXT(","), false);
        if (Cols.Num() < 21)
        {
            continue;
        }
        FShotRow Row;
        Row.Frame = FCString::Atoi(*Cols[0]);
        Row.TimeSec = FCString::Atod(*Cols[1]);
        Row.PosMC = FVector(FCString::Atod(*Cols[2]), FCString::Atod(*Cols[3]), FCString::Atod(*Cols[4]));
        Row.YawDeg = FCString::Atod(*Cols[5]);
        Row.PitchDeg = FCString::Atod(*Cols[6]);
        Row.VerticalFov = FCString::Atof(*Cols[7]);
        const FVector Sun(FCString::Atod(*Cols[8]), FCString::Atod(*Cols[9]), FCString::Atod(*Cols[10]));
        if (Sun.SizeSquared() > 1e-6)
        {
            Row.SunDir = Sun.GetSafeNormal();
            Row.bSunOverride = true;
        }
        Row.CloudCoverage = FCString::Atof(*Cols[11]);
        Row.CloudMid = FCString::Atof(*Cols[12]);
        Row.CloudCirrus = FCString::Atof(*Cols[13]);
        Row.HideTerrainY = FCString::Atof(*Cols[14]);
        Row.FullPlanetY = FCString::Atof(*Cols[15]);
        Row.TargetOrbitKm = FCString::Atof(*Cols[16]);
        Row.CoronaIntensity = FCString::Atof(*Cols[17]);
        Row.CoronaScale = FCString::Atof(*Cols[18]);
        Row.SunDiskScale = FCString::Atof(*Cols[19]);
        Row.bCapture = FCString::Atoi(*Cols[20]) != 0;
        ExpectedFrameCount += Row.bCapture;
        Rows.Add(Row);
    }
    if (Rows.IsEmpty())
    {
        UE_LOG(LogBridgeShotCapture, Error, TEXT("Trajectory CSV had 0 valid rows: %s"), *TrajectoryPath);
        return false;
    }
    return true;
}

bool FBridgeShotCapture::ShouldHideHud() const
{
    if (!bEnabled) return false;
    if (PassIndex >= 0 && PassIndex < Passes.Num())
    {
        return Passes[PassIndex].bHideHud;
    }
    return false;
}

bool FBridgeShotCapture::ShouldHideHand() const
{
    if (!bEnabled) return false;
    if (PassIndex >= 0 && PassIndex < Passes.Num())
    {
        return Passes[PassIndex].bHideHand;
    }
    return false;
}

void FBridgeShotCapture::ApplyRowCVars(const FShotRow& Row)
{
    SetCVarFloat(TEXT("mcue.Clouds.Coverage"), Row.CloudCoverage);
    SetCVarFloat(TEXT("mcue.Clouds.MidLayer"), Row.CloudMid);
    SetCVarFloat(TEXT("mcue.Clouds.Cirrus"), Row.CloudCirrus);
    SetCVarFloat(TEXT("mcue.Space.HideTerrainY"), Row.HideTerrainY);
    SetCVarFloat(TEXT("mcue.Space.FullPlanetY"), Row.FullPlanetY);
    SetCVarFloat(TEXT("mcue.Space.TargetOrbitKm"), Row.TargetOrbitKm);
    SetCVarFloat(TEXT("mcue.Space.SunCoronaIntensity"), Row.CoronaIntensity);
    SetCVarFloat(TEXT("mcue.Space.SunCoronaScale"), Row.CoronaScale);
    SetCVarFloat(TEXT("mcue.Sun.DiskLuminanceScale"), Row.SunDiskScale);
}

bool FBridgeShotCapture::StartPass(ABridgeViewer& Viewer, int32 NextPassIndex)
{
#if PLATFORM_WINDOWS
    if (bStrictLod && (!Viewer.LodContract || !Viewer.LodContract->BeginCapture(Passes[NextPassIndex].Name)))
    {
        Abort(Viewer, TEXT("Strict LOD pre-flight could not hold the ready layout"));
        return false;
    }
#endif
    PassIndex = NextPassIndex;
    WarmupCounter = 0;
    RowIndex = 0;
    SavedFrameCount = 0;
    CapturedWidth = 0;
    CapturedHeight = 0;
    bCaptureThisDraw = false;
    PendingCaptureFrameId = -1;
    PassStartTime = FPlatformTime::Seconds();

    const FPassSpec& Spec = Passes[PassIndex];
    if (!VoxelModes.IsEmpty())
    {
        // Keep camera, terrain, time and renderer identical for paired GPU and visual comparisons.
        const FString& Mode = VoxelModes[PassIndex];
        const bool bReference = Mode == TEXT("reference") || Mode == TEXT("perhit8") || Mode == TEXT("glossy16");
        if (VoxelModes.Contains(TEXT("glossy16")))
            SetCVarInt(TEXT("mcue.VoxelGI.GlossyReference"), Mode == TEXT("glossy16"));
        const bool bPerHit = Mode == TEXT("perhit") || Mode == TEXT("perhit8");
        const bool bRaw = Mode == TEXT("raw");
        if (VoxelModes.Contains(TEXT("unmasked")))
            SetCVarInt(TEXT("mcue.Water.VoxelSkyOcclusion"), Mode != TEXT("unmasked"));
        if (VoxelModes.Contains(TEXT("diffuseview")) || VoxelModes.Contains(TEXT("nobounceview")))
            SetCVarInt(TEXT("mcue.VoxelGI.Debug"), Mode == TEXT("diffuseview") ? 5 : Mode == TEXT("nobounceview") ? 6 : 0);
        if (VoxelModes.Contains(TEXT("fixed")))
            SetCVarFloat(TEXT("mcue.Lumen.TravelTargetMs"), Mode == TEXT("fixed") ? 0.f : 33.33f);
        if (VoxelModes.Contains(TEXT("fullclouds")))
            SetCVarInt(TEXT("mcue.Lumen.TravelClouds"), Mode != TEXT("fullclouds"));
        if (VoxelModes.ContainsByPredicate([](const FString& Value) { return Value.StartsWith(TEXT("cloud")); }))
        {
            // Controlled High-only cloud test. Leave resolution, layers, fog and shadows on.
            const int32 ViewSamples = Mode == TEXT("cloud144") ? 144 : Mode.StartsWith(TEXT("cloud192")) ? 192 : 256;
            const int32 EmptyStep = Mode.EndsWith(TEXT("step2")) ? 2 : Mode.EndsWith(TEXT("step3")) ? 3 : 1;
            SetCVarFloat(TEXT("r.VolumetricCloud.ViewRaySampleMaxCount"), float(ViewSamples));
            SetCVarFloat(TEXT("r.VolumetricCloud.Shadow.ViewRaySampleMaxCount"), ViewSamples == 144 ? 12.f : ViewSamples == 192 ? 14.f : 16.f);
            SetCVarInt(TEXT("r.VolumetricCloud.StepSizeOnZeroConservativeDensity"), EmptyStep);
        }
        SetCVarInt(TEXT("mcue.VoxelGI"), Mode != TEXT("lumen"));
        SetCVarInt(TEXT("mcue.VoxelGI.Cache"), bPerHit ? 2 : (Mode == TEXT("uncached") ? 0 : 1));
        SetCVarInt(TEXT("mcue.VoxelGI.Temporal"), !bRaw && Mode != TEXT("spatial"));
        const int32 Spatial = bRaw || Mode == TEXT("temporal") ? 0 : Mode == TEXT("single") ? 1 :
            Mode == TEXT("double") ? 2 : Mode == TEXT("wide") ? 3 : -1;
        SetCVarInt(TEXT("mcue.VoxelGI.Spatial"), Spatial);
        SetCVarInt(TEXT("mcue.VoxelGI.Rays"), bReference ? 8 : 0);
        SetCVarInt(TEXT("mcue.VoxelGI.Downsample"), bReference ? 1 : 0);
        UE_LOG(LogBridgeShotCapture, Display, TEXT("Voxel profiling mode %s"), *Mode);
    }
    if (bWriteRaw)
    {
        const FString RawPath = OutputDir / FString::Printf(TEXT("pass_%s.bgra"), *Spec.Name);
        RawFile.Reset(FPlatformFileManager::Get().GetPlatformFile().OpenWrite(*RawPath));
        if (!RawFile)
        {
            Abort(Viewer, FString::Printf(TEXT("Failed to open raw output file: %s"), *RawPath));
            return false;
        }
    }
    if (bWritePng)
    {
        IFileManager::Get().MakeDirectory(*(OutputDir / Spec.Name), true);
    }

    // Deterministic reset for identical waves, clouds, granulation and exposure across passes.
    CurrentClock = BaseClock - float(WarmupFrames) / float(FixedFps);
    Viewer.WeatherSim.Clock = CurrentClock;
    Viewer.ExposureSim.bResetExposureSmoothing = true;
    if (Viewer.WaterSim)
    {
        Viewer.WaterSim->Reset();
    }
    if (Viewer.Aurora)
    {
        Viewer.Aurora->Reset();
    }

    State = EState::Warmup;
    UE_LOG(LogBridgeShotCapture, Display,
        TEXT("Starting pass %d/%d '%s' (hideHud=%d hideHand=%d warmup=%d rows=%d)"),
        PassIndex + 1, Passes.Num(), *Spec.Name, int32(Spec.bHideHud), int32(Spec.bHideHand),
        WarmupFrames, Rows.Num());
    return true;
}

bool FBridgeShotCapture::FinishPass(ABridgeViewer& Viewer)
{
    if ((bStrictLod && ExpectedFrameCount == 0) || SavedFrameCount != ExpectedFrameCount)
    {
        Abort(Viewer, FString::Printf(TEXT("Capture produced %d/%d frames"), SavedFrameCount, ExpectedFrameCount));
        return false;
    }
    const FPassSpec& Spec = Passes[PassIndex];
    if (RawFile)
    {
        if (!RawFile->Flush(true))
        {
            Abort(Viewer, TEXT("Failed to flush raw capture"));
            return false;
        }
        RawFile.Reset();
    }
    const double Elapsed = FPlatformTime::Seconds() - PassStartTime;
    const FString MetaPath = OutputDir / FString::Printf(TEXT("pass_%s.meta.txt"), *Spec.Name);
    FString Meta = FString::Printf(
        TEXT("pass=%s\nwidth=%d\nheight=%d\nfps=%.6f\nframes=%d\nelapsed_sec=%.2f\n"),
        *Spec.Name, CapturedWidth, CapturedHeight, FixedFps, SavedFrameCount, Elapsed);
#if PLATFORM_WINDOWS
    if (bStrictLod && Viewer.LodContract)
    {
        Meta += FString::Printf(TEXT("lod_telemetry_dir=%s\n"), *Viewer.LodContract->GetDirectory());
    }
#endif
    if (!FFileHelper::SaveStringToFile(Meta, *MetaPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
    {
        Abort(Viewer, TEXT("Failed to write pass metadata"));
        return false;
    }
#if PLATFORM_WINDOWS
    if (bStrictLod && Viewer.LodContract) Viewer.LodContract->EndCapture(true);
#endif
    UE_LOG(LogBridgeShotCapture, Display,
        TEXT("Finished pass '%s': %d frames (%dx%d) in %.1fs"),
        *Spec.Name, SavedFrameCount, CapturedWidth, CapturedHeight, Elapsed);
    return true;
}

void FBridgeShotCapture::Abort(ABridgeViewer& Viewer, const FString& Reason)
{
    State = EState::Finished;
    bCaptureThisDraw = false;
    RawFile.Reset();
    FApp::SetUseFixedTimeStep(false);
#if PLATFORM_WINDOWS
    if (Viewer.LodContract && bStrictLod)
    {
        Viewer.LodContract->EndCapture(false, Reason);
        Viewer.LodContract->Flush();
    }
#endif
    FFileHelper::SaveStringToFile(TEXT("INVALID\n") + Reason + TEXT("\n"), *(OutputDir / TEXT("INVALID.txt")),
        FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
    UE_LOG(LogBridgeShotCapture, Error, TEXT("Shot INVALID: %s"), *Reason);
    FPlatformMisc::RequestExitWithStatus(false, 1, TEXT("BridgeShotCaptureInvalid"));
}

void FBridgeShotCapture::PreFrameTick(ABridgeViewer& Viewer)
{
    if (!bEnabled || State == EState::Finished)
    {
        return;
    }

    if (State == EState::WaitingForScene)
    {
        const double Now = FPlatformTime::Seconds();
        const bool bTerrainReady = Viewer.Height > 0 && Viewer.Environment.IsSet() && Viewer.CameraFrames > 0
            && !Viewer.bUiOpaque && Viewer.ReadyScene == Viewer.SceneSerial && Viewer.LoadedSections > 0
            && Viewer.GetPendingSectionCount() == 0 && Viewer.DecodeJobs.IsEmpty();
        if (!bTerrainReady)
        {
            WaitStartTime = Now;
        }
        const double Waited = Now - WaitStartTime;
        const bool bHudRequired = Passes.ContainsByPredicate([](const FPassSpec& Pass) { return !Pass.bHideHud; });
        const bool bHudReady = !bHudRequired || Viewer.HasGpuUi() || (Viewer.UiTexture && Viewer.UiTexture->GetResource() != nullptr);
        const bool bHandRequired = Passes.ContainsByPredicate([](const FPassSpec& Pass) { return !Pass.bHideHand; });
        const bool bHandReady = !bHandRequired || Viewer.DynamicSpaces[BridgeWire::DynamicHand].LastInstances > 0
            || (bTerrainReady && Waited > 25.0);

        bStrictLod = bRequireClipmap;
        bool bClipmapReady = !bStrictLod;
        FString LodReason;
        bool bConclusiveFailure = false;
#if PLATFORM_WINDOWS
        if (const FBridgeLodContract* Contract = Viewer.LodContract.Get())
        {
            using namespace MinecraftVoxelClipmap;
            const FLodContractSnapshot& Snapshot = Contract->GetSnapshot();
            bStrictLod |= Snapshot.Policy == ELodExecutionPolicy::StrictCaptureMode;
            if (bStrictLod)
            {
                bClipmapReady = Snapshot.Policy == ELodExecutionPolicy::StrictCaptureMode && Snapshot.bContractSatisfied;
                LodReason = Contract->GetFailureReason();
                if (Snapshot.WorldEpoch != 0 && Snapshot.Policy != ELodExecutionPolicy::StrictCaptureMode)
                {
                    LodReason = TEXT("StrictCaptureModeRequired");
                    bConclusiveFailure = true;
                }
                bConclusiveFailure |= GetConclusivePreflightFlags(Snapshot) != ELodFallbackFlags::None
                    || LodReason == TEXT("InvalidCaptureOptions") || LodReason == TEXT("ClipmapDisabled")
                    || LodReason == TEXT("ExternalLodVoxyAtlasFailed")
                    || LodReason == TEXT("ExplicitNearRequestRequired") || LodReason == TEXT("TelemetryWriteFailed");
            }
        }
#endif
        if (bStrictLod && (bConclusiveFailure || Now >= LodPreflightDeadline))
        {
            if (LodReason.IsEmpty()) LodReason = TEXT("Scene, HUD or hand unavailable before deadline");
            Abort(Viewer, TEXT("LOD pre-flight: ") + LodReason);
            return;
        }

        if (Now >= NextWaitLog)
        {
            NextWaitLog = Now + 3.0;
            int32 ClipVis = 0, ClipStaged = 0, ClipPend = 0;
#if PLATFORM_WINDOWS
            if (const AVoxelClipmapActor* Actor = Viewer.OfflineClipmap.Get())
            {
                const auto Status = Actor->GetStreamingStatus();
                ClipVis = Status.VisibleTiles;
                ClipStaged = Status.StagedTiles;
                ClipPend = Status.PendingUploads;
            }
#endif
            UE_LOG(LogBridgeShotCapture, Display,
                TEXT("WaitingForScene (%.1fs): terrain=%d(sec=%u pend=%d) hud=%d hand=%d clipmap=%d(vis=%d stg=%d pnd=%d) %s"),
                Waited, int32(bTerrainReady), Viewer.LoadedSections, Viewer.GetPendingSectionCount(),
                int32(bHudReady), int32(bHandReady), int32(bClipmapReady), ClipVis, ClipStaged, ClipPend, *LodReason);
        }

        if (bTerrainReady && bHudReady && bHandReady && bClipmapReady && Waited >= ReadySeconds)
        {
            if (bProfileGpu)
            {
#if CSV_PROFILER
                FCsvProfiler* Profiler = FCsvProfiler::Get();
                if (Profiler->IsCapturing() || Profiler->IsWritingFile())
                {
                    Abort(Viewer, TEXT("Cannot start shot profiler during another CSV capture"));
                    return;
                }
                SetCVarInt(TEXT("r.GPUCsvStatsEnabled"), 1);
                Profiler->BeginCapture(-1, OutputDir, TEXT("frames.csv"));
#else
                Abort(Viewer, TEXT("ProfileGpu requires CSV_PROFILER"));
                return;
#endif
            }
            SetCVarInt(TEXT("r.VSync"), 0);
            if (GEngine)
            {
                GEngine->SetMaxFPS(0.0f);
                GEngine->ClearOnScreenDebugMessages();
                GAreScreenMessagesEnabled = false;
            }
            FApp::SetUseFixedTimeStep(true);
            FApp::SetFixedDeltaTime(1.0 / FixedFps);
            StartPass(Viewer, 0);
        }
        return;
    }

#if PLATFORM_WINDOWS
    if (bStrictLod && Viewer.LodContract && Viewer.LodContract->HasCaptureFailure())
    {
        Abort(Viewer, Viewer.LodContract->GetFailureReason());
        return;
    }
#endif
    if (State == EState::Warmup)
    {
        const FShotRow& First = Rows[0];
        CurrentClock = BaseClock - float(WarmupFrames - WarmupCounter) / float(FixedFps);
        CurrentSunDir = First.SunDir;
        bCurrentSunOverride = First.bSunOverride;
        ApplyRowCVars(First);
        bCaptureThisDraw = false;

        ++WarmupCounter;
        if (WarmupCounter >= WarmupFrames)
        {
            if (!VoxelModes.IsEmpty() && (VoxelModes[PassIndex] == TEXT("lumen") ?
                !BridgeQuality::LumenGiEnabled() : !BridgeQuality::VoxelGiEnabled()))
            {
                Abort(Viewer, TEXT("Requested GI path did not become active"));
                return;
            }
            State = EState::Capturing;
            RowIndex = 0;
        }
        return;
    }

    if (State == EState::Capturing)
    {
        if (RowIndex >= Rows.Num())
        {
#if CSV_PROFILER
            // Let the profiler flush on a subsequent tick. Blocking here would deadlock
            // the end-of-frame callback and leave apparently successful, truncated CSVs.
            if (bProfileGpu && PassIndex + 1 == Passes.Num())
            {
                if (!ProfileWrite.IsValid()) ProfileWrite = FCsvProfiler::Get()->EndCapture();
                if (!ProfileWrite.IsReady()) return;
                if (IFileManager::Get().FileSize(*ProfileWrite.Get()) <= 0)
                {
                    Abort(Viewer, TEXT("Missing GPU profiling output"));
                    return;
                }
            }
#endif
            if (!FinishPass(Viewer)) return;
            if (PassIndex + 1 < Passes.Num())
            {
                StartPass(Viewer, PassIndex + 1);
            }
            else
            {
                State = EState::Finished;
                bCaptureThisDraw = false;
                FApp::SetUseFixedTimeStep(false);
#if PLATFORM_WINDOWS
                if (bStrictLod && Viewer.LodContract && !Viewer.LodContract->Flush())
                {
                    Abort(Viewer, TEXT("TelemetryWriteFailed"));
                    return;
                }
#endif
                if (!FFileHelper::SaveStringToFile(TEXT("OK\n"), *(OutputDir / TEXT("DONE.txt")),
                    FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
                {
                    Abort(Viewer, TEXT("Failed to write capture completion marker"));
                    return;
                }
                UE_LOG(LogBridgeShotCapture, Display, TEXT("All capture passes complete. Exiting UE cleanly."));
                FPlatformMisc::RequestExit(false, TEXT("BridgeShotCaptureComplete"));
            }
            return;
        }

        const FShotRow& Row = Rows[RowIndex];
        if (bProfileGpu)
        {
            CSV_CUSTOM_STAT(McShot, Index, RowIndex + 1, ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, Pass, PassIndex + 1, ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, Sections, int32(Viewer.LoadedSections), ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, Pending, Viewer.GetPendingSectionCount(), ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, VoxelGI, int32(BridgeQuality::VoxelGiEnabled()), ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, LumenGI, int32(BridgeQuality::LumenGiEnabled()), ECsvCustomStatOp::Set);
            static auto* WaterSky = IConsoleManager::Get().FindConsoleVariable(TEXT("mcue.Water.VoxelSkyOcclusion"));
            CSV_CUSTOM_STAT(McShot, WaterSky, WaterSky ? WaterSky->GetInt() : -1, ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, PureRaster, int32(BridgeQuality::IsPureRasterMode()), ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, VisualEffects, int32(Viewer.bHasVisualEffects), ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, VisualSequence, int32(Viewer.LastVisualEffectsSequence & 0xFFFFFF), ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, WorldTimed, int32(Viewer.DynamicSpaces[BridgeWire::DynamicWorld].Playback.bTimed), ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, Travel, int32(BridgeQuality::TravelLimited()), ECsvCustomStatOp::Set);
            static IConsoleVariable* CloudView = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VolumetricCloud.ViewRaySampleMaxCount"));
            static IConsoleVariable* CloudShadow = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VolumetricCloud.Shadow.ViewRaySampleMaxCount"));
            static IConsoleVariable* CloudStep = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VolumetricCloud.StepSizeOnZeroConservativeDensity"));
            CSV_CUSTOM_STAT(McShot, CloudView, CloudView ? CloudView->GetInt() : 0, ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, CloudShadow, CloudShadow ? CloudShadow->GetInt() : 0, ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, CloudStep, CloudStep ? CloudStep->GetInt() : 0, ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, Readback, int32(Row.bCapture), ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, Indoor, Viewer.ExposureSim.IndoorMetering, ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, MinEV, Viewer.ExposureSim.AutoBoundsEV.X, ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT(McShot, MaxEV, Viewer.ExposureSim.AutoBoundsEV.Y, ECsvCustomStatOp::Set);
        }
        CurrentClock = BaseClock + float(Row.TimeSec);
        CurrentSunDir = Row.SunDir;
        bCurrentSunOverride = Row.bSunOverride;
        ApplyRowCVars(Row);
        bCaptureThisDraw = Row.bCapture;
        PendingCaptureFrameId = Row.Frame;
        ++RowIndex;

        if (RowIndex % 120 == 0 || RowIndex == Rows.Num())
        {
            UE_LOG(LogBridgeShotCapture, Display, TEXT("Pass '%s' progress: row %d / %d (saved=%d, Y=%.1f, FOV=%.2f)"),
                *Passes[PassIndex].Name, RowIndex, Rows.Num(), SavedFrameCount, Row.PosMC.Y, Row.VerticalFov);
        }
    }
}

bool FBridgeShotCapture::ApplyCameraOverride(ABridgeViewer& Viewer)
{
    if (!HasCameraOverride() || !Viewer.Camera)
    {
        return false;
    }
    const int32 ActiveIdx = (State == EState::Warmup) ? 0 : FMath::Clamp(RowIndex - 1, 0, Rows.Num() - 1);
    const FShotRow& Row = Rows[ActiveIdx];

    FVector ForwardMC, ForwardUE, UpUE;
    BridgeShm::ComputeCameraVectors(float(Row.YawDeg), float(Row.PitchDeg), ForwardMC, ForwardUE, UpUE);
    if (Viewer.ExposureSim.PreviousEyeMC &&
        FVector::DistSquared(*Viewer.ExposureSim.PreviousEyeMC, Row.PosMC) > FMath::Square(10.0))
    {
        Viewer.RequestCameraCut();
        Viewer.CheckExposureTeleport(Row.PosMC);
    }
    Viewer.CameraPositionMC = Row.PosMC;
    Viewer.CameraForwardMC = ForwardMC;
    Viewer.Camera->SetActorLocationAndRotation(
        BridgeWire::ToUnreal(Row.PosMC.X, Row.PosMC.Y, Row.PosMC.Z) * BridgeWire::BlockSize,
        FRotationMatrix::MakeFromXZ(ForwardUE, UpUE).Rotator());

    UCameraComponent* CameraComponent = Viewer.Camera->GetCameraComponent();
    double Aspect = 16.0 / 9.0;
    if (const UBridgeViewportClient* Viewport = Viewer.InputViewport.Get())
    {
        const FIntPoint Size = Viewport->GetBridgeViewportSize();
        if (Size.X > 0 && Size.Y > 0)
        {
            Aspect = double(Size.X) / double(Size.Y);
        }
    }
    CameraComponent->SetAspectRatio(float(Aspect));
    const double HalfHorizontalFov = FMath::Atan(FMath::Tan(FMath::DegreesToRadians(Row.VerticalFov * 0.5)) * Aspect);
    CameraComponent->SetFieldOfView(FMath::RadiansToDegrees(2.0 * HalfHorizontalFov));

    if (Viewer.LocalPlayerView != BridgeWire::ELocalPlayerView::None && Viewer.LocalPlayerRoot)
    {
        const FVector Feet = Row.PosMC + Viewer.PlayerEyeOffsetMC;
        Viewer.LocalPlayerRoot->SetRelativeLocation(
            BridgeWire::ToUnreal(Feet.X, Feet.Y, Feet.Z) * BridgeWire::BlockSize);
    }
    if (Viewer.CameraFrames == 0)
    {
        ++Viewer.CameraFrames;
    }
    return true;
}

void FBridgeShotCapture::CaptureViewportFrame(ABridgeViewer& Viewer, FViewport* InViewport)
{
    if (!bEnabled || !bCaptureThisDraw || !InViewport)
    {
        return;
    }
    bCaptureThisDraw = false;

#if PLATFORM_WINDOWS
    if (bStrictLod && Viewer.LodContract && Viewer.LodContract->HasCaptureFailure())
    {
        Abort(Viewer, Viewer.LodContract->GetFailureReason());
        return;
    }
#endif

    const FIntPoint Size = InViewport->GetSizeXY();
    if (Size.X <= 0 || Size.Y <= 0)
    {
        return;
    }
    PixelBuffer.Reset();
    if (!InViewport->ReadPixels(PixelBuffer))
    {
        UE_LOG(LogBridgeShotCapture, Warning, TEXT("ReadPixels failed on frame %d"), PendingCaptureFrameId);
        return;
    }
    if (PixelBuffer.Num() != Size.X * Size.Y)
    {
        UE_LOG(LogBridgeShotCapture, Warning, TEXT("ReadPixels pixel count mismatch: %d vs %dx%d"),
            PixelBuffer.Num(), Size.X, Size.Y);
        return;
    }
    for (FColor& Px : PixelBuffer)
    {
        Px.A = 255;
    }

    CapturedWidth = Size.X;
    CapturedHeight = Size.Y;

    if (bWriteRaw && !RawFile->Write(reinterpret_cast<const uint8*>(PixelBuffer.GetData()),
        int64(PixelBuffer.Num()) * int64(sizeof(FColor))))
    {
        Abort(Viewer, TEXT("Failed to write raw frame"));
        return;
    }
    if (bWritePng && PassIndex >= 0 && PassIndex < Passes.Num())
    {
        const FString PngPath = OutputDir / Passes[PassIndex].Name
            / FString::Printf(TEXT("frame_%05d.png"), PendingCaptureFrameId);
        FImageView View(PixelBuffer.GetData(), Size.X, Size.Y, ERawImageFormat::BGRA8);
        if (!FImageUtils::SaveImageByExtension(*PngPath, View))
        {
            Abort(Viewer, TEXT("Failed to write PNG frame"));
            return;
        }
    }
#if PLATFORM_WINDOWS
    if (bStrictLod && (!Viewer.LodContract || !Viewer.LodContract->RecordCapturedFrame(PendingCaptureFrameId)))
    {
        Abort(Viewer, Viewer.LodContract ? Viewer.LodContract->GetFailureReason() : TEXT("Missing LOD telemetry"));
        return;
    }
#endif
    ++SavedFrameCount;
}

#if PLATFORM_WINDOWS && WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeShotPreflightFlagsTest, "MinecraftUEViewer.Clipmap.ShotPreflightFlags",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeShotPreflightFlagsTest::RunTest(const FString& Parameters)
{
    using namespace MinecraftVoxelClipmap;
    FLodContractSnapshot Snapshot;
    Snapshot.FallbackFlags = ELodFallbackFlags::SourceDataMissing | ELodFallbackFlags::ClientViewMismatch;
    TestTrue(TEXT("Wait for source and near view during startup"), GetConclusivePreflightFlags(Snapshot) == ELodFallbackFlags::None);
    Snapshot.bNearViewStable = true;
    TestTrue(TEXT("Conclude a stable near view mismatch"), GetConclusivePreflightFlags(Snapshot) == ELodFallbackFlags::ClientViewMismatch);
    Snapshot.FallbackFlags = ELodFallbackFlags::SourceDataMissing;
    TestTrue(TEXT("Allow source updates until the preflight deadline"), GetConclusivePreflightFlags(Snapshot) == ELodFallbackFlags::None);
    Snapshot.External.bStreamError = true;
    TestTrue(TEXT("Conclude a fatal native stream error"), GetConclusivePreflightFlags(Snapshot) == ELodFallbackFlags::SourceDataMissing);
    Snapshot.External.bStreamError = false;
    Snapshot.FallbackFlags |= ELodFallbackFlags::WorldEpochMismatch;
    TestTrue(TEXT("Conclude an epoch mismatch even while source data is pending"),
        GetConclusivePreflightFlags(Snapshot) == ELodFallbackFlags::WorldEpochMismatch);
    return true;
}
#endif
