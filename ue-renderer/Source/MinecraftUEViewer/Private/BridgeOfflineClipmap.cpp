#include "BridgeViewer.h"
#include "BridgeQuality.h"

#if PLATFORM_WINDOWS
#include "AnvilClipmapSource.h"
#include "Async/Async.h"
#include "Camera/CameraActor.h"
#include "Engine/Engine.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "SceneInterface.h"
#include "VoxelClipmapActor.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Algo/AllOf.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "UnrealClient.h"
#endif

namespace
{
TAutoConsoleVariable<int32> CVarClipmapEnabled(TEXT("mcue.Clipmap.Enabled"), 1,
    TEXT("Enable offline distant terrain in a live bridge scene."));
TAutoConsoleVariable<int32> CVarClipmapAutoLoad(TEXT("mcue.Clipmap.AutoLoad"), 1,
    TEXT("Automatically load the integrated server's Overworld save."));
TAutoConsoleVariable<int32> CVarClipmapRadius(TEXT("mcue.Clipmap.Radius"), MinecraftVoxelClipmap::RadiusChunks,
    TEXT("Distant terrain radius in chunks, 32 through 512 in steps of 16."));
TAutoConsoleVariable<int32> CVarClipmapLoadBudget(TEXT("mcue.Clipmap.LoadBudget"), 1,
    TEXT("Anvil parsing and GPU upload budget: 0 Low, 1 Balanced, 2 Fast."));
TAutoConsoleVariable<int32> CVarClipmapQuality(TEXT("mcue.Clipmap.Quality"), 1,
    TEXT("Distant terrain quality: 0 Performance, 1 Balanced, 2 High, 3 Ultra, 4 Custom."));
TAutoConsoleVariable<int32> CVarClipmapCustomDensity(TEXT("mcue.Clipmap.CustomDensityPercent"), 100,
    TEXT("Custom distant terrain detail scale in percent, 50 through 200."));
TAutoConsoleVariable<int32> CVarClipmapCustomMaxVoxel(TEXT("mcue.Clipmap.CustomMaxVoxelSize"), 16,
    TEXT("Largest voxel in Custom quality: 4, 8 or 16 blocks."));

struct FOfflineSettings
{
    int32 Enabled = 1, AutoLoad = 1, Radius = MinecraftVoxelClipmap::RadiusChunks;
    int32 LoadBudget = 1, Quality = 1, CustomDensity = 100, CustomMaxVoxel = 16;

    bool operator==(const FOfflineSettings&) const = default;

    void Normalize()
    {
        Enabled = Enabled != 0;
        AutoLoad = AutoLoad != 0;
        Radius = MinecraftVoxelClipmap::NormalizeRadius(Radius);
        LoadBudget = FMath::Clamp(LoadBudget, 0, 2);
        Quality = FMath::Clamp(Quality, 0, 4);
        CustomDensity = FMath::Clamp(CustomDensity, 50, 200);
        CustomMaxVoxel = CustomMaxVoxel == 4 || CustomMaxVoxel == 8 ? CustomMaxVoxel : 16;
    }

    static FOfflineSettings ReadCVars()
    {
        FOfflineSettings Settings{CVarClipmapEnabled.GetValueOnGameThread(), CVarClipmapAutoLoad.GetValueOnGameThread(),
            CVarClipmapRadius.GetValueOnGameThread(), CVarClipmapLoadBudget.GetValueOnGameThread(),
            CVarClipmapQuality.GetValueOnGameThread(), CVarClipmapCustomDensity.GetValueOnGameThread(),
            CVarClipmapCustomMaxVoxel.GetValueOnGameThread()};
        Settings.Normalize();
        return Settings;
    }

    void SetCVars(EConsoleVariableFlags Priority) const
    {
        CVarClipmapEnabled->Set(Enabled, Priority);
        CVarClipmapAutoLoad->Set(AutoLoad, Priority);
        CVarClipmapRadius->Set(Radius, Priority);
        CVarClipmapLoadBudget->Set(LoadBudget, Priority);
        CVarClipmapQuality->Set(Quality, Priority);
        CVarClipmapCustomDensity->Set(CustomDensity, Priority);
        CVarClipmapCustomMaxVoxel->Set(CustomMaxVoxel, Priority);
    }

    static TOptional<FOfflineSettings> Load(const FString& Path)
    {
        FString Content;
        if (!FFileHelper::LoadFileToString(Content, *Path)) return {};
        FOfflineSettings Settings;
        FParse::Value(*Content, TEXT("Enabled="), Settings.Enabled);
        FParse::Value(*Content, TEXT("AutoLoad="), Settings.AutoLoad);
        FParse::Value(*Content, TEXT("Radius="), Settings.Radius);
        FParse::Value(*Content, TEXT("LoadBudget="), Settings.LoadBudget);
        FParse::Value(*Content, TEXT("Quality="), Settings.Quality);
        FParse::Value(*Content, TEXT("CustomDensityPercent="), Settings.CustomDensity);
        FParse::Value(*Content, TEXT("CustomMaxVoxelSize="), Settings.CustomMaxVoxel);
        Settings.Normalize();
        return Settings;
    }

    bool Save(const FString& Path) const
    {
        const FString Temp = Path + TEXT(".") + FGuid::NewGuid().ToString() + TEXT(".tmp");
        IFileManager& Files = IFileManager::Get();
        Files.MakeDirectory(*FPaths::GetPath(Path), true);
        const FString Content = FString::Printf(TEXT("[Clipmap]\nEnabled=%d\nAutoLoad=%d\nRadius=%d\n")
            TEXT("LoadBudget=%d\nQuality=%d\nCustomDensityPercent=%d\nCustomMaxVoxelSize=%d\n"),
            Enabled, AutoLoad, Radius, LoadBudget, Quality, CustomDensity, CustomMaxVoxel);
        if (FFileHelper::SaveStringToFile(Content, *Temp, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)
            && Files.Move(*Path, *Temp, true, false, false, true))
        {
            return true;
        }
        Files.Delete(*Temp, false, true);
        return false;
    }

    MinecraftVoxelClipmap::FStreamingSettings Streaming(int32 EffectiveRadius) const
    {
        using namespace MinecraftVoxelClipmap;
        constexpr int32 Workers[] = {1, 2, 4};
        constexpr int32 Tiles[] = {2, 6, 8};
        constexpr int32 UploadKiB[] = {256, 768, 1536};
        constexpr int32 Density[] = {75, 100, 150, 200};
        constexpr int32 Voxel[] = {16, 16, 8, 4};
        FStreamingSettings Stream;
        Stream.Build.Radius = EffectiveRadius;
        Stream.Build.DensityPercent = Quality == 4 ? CustomDensity : Density[Quality];
        Stream.Build.MaxVoxelSize = Quality == 4 ? CustomMaxVoxel : Voxel[Quality];
        Stream.Build.ParseWorkers = Workers[LoadBudget];
        Stream.Build.bQueueWhenBusy = true;
        Stream.Build.bLimitLayoutMemory = true;
        Stream.TilesPerFrame = Tiles[LoadBudget];
        Stream.UploadKiBPerFrame = UploadKiB[LoadBudget];
        return Stream;
    }
};

class FOfflineSettingsRuntime
{
public:
    FOfflineSettingsRuntime()
        : Path(FPaths::GeneratedConfigDir() / TEXT("VoxGlintClipmap.ini"))
        , Restore(Async(EAsyncExecution::ThreadPool, [File = Path] { return FOfflineSettings::Load(File); }))
    {
    }

    void SetFromBridge(const FOfflineSettings& Settings, bool bInitial)
    {
        Settings.SetCVars(ECVF_SetByConsole);
        bHasBridgeSettings = true;
        if (bInitial)
        {
            Effective = Candidate = FOfflineSettings::ReadCVars();
            bReady = bLogPending = true;
        }
    }

    const FOfflineSettings* Tick(uint32 Scene, const TOptional<int32>& RadiusOverride)
    {
        const double Now = FPlatformTime::Seconds();
        if (Restore.IsValid() && Restore.IsReady())
        {
            Saved = Restore.Consume();
            if (!bHasBridgeSettings)
            {
                if (Saved) Saved->SetCVars(ECVF_SetByGameOverride);
                Effective = Candidate = FOfflineSettings::ReadCVars();
                bReady = bLogPending = true;
            }
        }
        if (!bReady) return nullptr;
        const FOfflineSettings Current = FOfflineSettings::ReadCVars();
        if (Current != Candidate)
        {
            Candidate = Current;
            ApplyAt = Now + 0.275;
        }
        if (Now >= ApplyAt && Candidate != Effective)
        {
            Effective = Candidate;
            bLogPending = true;
        }
        if (bLogPending)
        {
            const int32 Radius = RadiusOverride.Get(Effective.Radius);
            const auto Stream = Effective.Streaming(Radius);
            UE_LOG(LogTemp, Display, TEXT("Clipmap settings: scene=%u enabled=%d auto=%d radius=%d quality=%d ")
                TEXT("density=%d max_voxel=%d budget=%d parser_workers=%d upload_tiles=%d upload_kib=%d%s"),
                Scene, Effective.Enabled, Effective.AutoLoad, Radius, Effective.Quality, Stream.Build.DensityPercent,
                Stream.Build.MaxVoxelSize, Effective.LoadBudget, Stream.Build.ParseWorkers, Stream.TilesPerFrame,
                Stream.UploadKiBPerFrame, RadiusOverride ? TEXT(" (command-line radius)") : TEXT(""));
            bLogPending = false;
        }
        if (Saving.IsValid() && Saving.IsReady())
        {
            if (Saving.Consume()) Saved = SavingValue;
            else NextSave = Now + 5.0;
        }
        if (!Restore.IsValid() && !Saving.IsValid() && Now >= NextSave && (!Saved || *Saved != Effective))
        {
            SavingValue = Effective;
            Saving = Async(EAsyncExecution::ThreadPool, [File = Path, Value = SavingValue]
            {
                return Value.Save(File);
            });
        }
        return &Effective;
    }

private:
    FString Path;
    TFuture<TOptional<FOfflineSettings>> Restore;
    TFuture<bool> Saving;
    TOptional<FOfflineSettings> Saved;
    FOfflineSettings Candidate, Effective, SavingValue;
    double ApplyAt = 0, NextSave = 0;
    bool bReady = false, bHasBridgeSettings = false, bLogPending = false;
};

FOfflineSettingsRuntime& RuntimeSettings()
{
    static FOfflineSettingsRuntime Runtime;
    return Runtime;
}

struct FOfflineOptions
{
    FString ManualSave;
    FString ManualDimension;
    FString Cache;
    TOptional<int32> RadiusOverride;
    bool bDiscoverLocalSave = false;
    bool bDisabled = false;

    FOfflineOptions()
    {
        const TCHAR* CommandLine = FCommandLine::Get();
        FParse::Value(CommandLine, TEXT("ClipmapSave="), ManualSave);
        FParse::Value(CommandLine, TEXT("ClipmapDimension="), ManualDimension);
        FParse::Value(CommandLine, TEXT("ClipmapCache="), Cache);
        int32 Radius;
        if (FParse::Value(CommandLine, TEXT("ClipmapRadius="), Radius))
        {
            RadiusOverride = MinecraftVoxelClipmap::NormalizeRadius(Radius);
        }
        bDiscoverLocalSave = FParse::Param(CommandLine, TEXT("ClipmapAutoSave"));
        bDisabled = FParse::Param(CommandLine, TEXT("BridgeNoClipmap"));
    }
};

FString GetDimension(BridgeWire::EDimension Dimension)
{
    switch (Dimension)
    {
    case BridgeWire::EDimension::Overworld: return TEXT("minecraft:overworld");
    case BridgeWire::EDimension::Nether: return TEXT("minecraft:the_nether");
    case BridgeWire::EDimension::End: return TEXT("minecraft:the_end");
    default: return {};
    }
}

#if WITH_DEV_AUTOMATION_TESTS
class FClipmapLiveCapture
{
public:
    explicit FClipmapLiveCapture(FString InDirectory)
        : Root(MoveTemp(InDirectory)), Directory(Root)
        , bAerialBatches(FParse::Param(FCommandLine::Get(), TEXT("ClipmapAerialBatches")))
    {
        if (bAerialBatches) ViewIndex = 2;
    }

    bool IsTerrainHidden() const { return bRunning && (Phase == 1 || Phase == 2); }

    void Tick(AVoxelClipmapActor& Actor, APlayerController& Player, bool bTerrainReady)
    {
        if (Root.IsEmpty() || ViewIndex == UE_ARRAY_COUNT(Views)) { return; }
        if (!bRunning)
        {
            if (!bTerrainReady || FPlatformTime::Seconds() < NextPoll) { return; }
            NextPoll = FPlatformTime::Seconds() + 0.2;
            const auto Status = Actor.GetStreamingStatus();
            if (!Status.VisibleTiles || Status.bBuilding || Status.StagedTiles || Status.RetiringTiles
                || !Status.MaskedChunks) { return; }
            FString Request;
            const TCHAR* RequestFile = bAerialBatches ? TEXT("clipmap-batch.txt") : TEXT("clipmap-view.txt");
            if (!FFileHelper::LoadFileToString(Request, *(Root / RequestFile))) { return; }
            Request.TrimStartAndEndInline();
            if (bAerialBatches)
            {
                if (Request.IsEmpty() || Request.Len() > 64 || Request == LastBatch || !Algo::AllOf(Request,
                    [](TCHAR Character) { return FChar::IsAlnum(Character) || Character == TEXT('-'); })) { return; }
                Directory = Root / Request;
                if (!IFileManager::Get().MakeDirectory(*(Directory / TEXT("Validation")), true)) { return; }
                LastBatch = MoveTemp(Request);
            }
            else if (Request != Views[ViewIndex]) { return; }
            if (bAerialBatches || ViewIndex == 0)
            {
                FCsvProfiler::Get()->BeginCapture(-1, Directory, TEXT("gpu"));
            }
            LiveMaskStart = Status.MaskedChunks;
            bRunning = true;
            Frame = Phase = 0;
            Player.ConsoleCommand(TEXT("mcue.Clipmap.Stats"), true);
            const auto Geometry = Actor.GetGeometryStatus();
            UE_LOG(LogTemp, Display, TEXT("Clipmap integrated capture %s: center=(%d,%d) live=%d tiles=%d "
                "triangles=%lld geometry_bytes=%lld parse_ms=%.2f parsed=%d cached=%d missing=%d skipped=%d"),
                Views[ViewIndex], Status.CenterChunk.X, Status.CenterChunk.Y, Status.MaskedChunks, Status.VisibleTiles,
                Geometry.ActiveTriangles, Geometry.ActiveBufferBytes, Geometry.Source.ParseMs,
                Geometry.Source.ParsedChunks, Geometry.Source.CachedChunks, Geometry.Source.MissingChunks, Geometry.Source.SkippedChunks);
        }
        const bool bVisible = Phase == 0 || Phase == 3;
        if (Frame >= WarmFrames && Frame < WarmFrames + SampleFrames)
        {
            CSV_CUSTOM_STAT_GLOBAL(ClipmapQualityView, ViewIndex + 1, ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT_GLOBAL(ClipmapQualityTerrain, int32(bVisible), ECsvCustomStatOp::Set);
            CSV_CUSTOM_STAT_GLOBAL(ClipmapQualityPhase, ViewIndex * 4 + Phase + 1, ECsvCustomStatOp::Set);
        }
        ++Frame;
        if (Frame == WarmFrames + SampleFrames && Phase == 2)
        {
            FScreenshotRequest::RequestScreenshot(Directory / TEXT("Validation") /
                (FString(Views[ViewIndex]) + TEXT("-live-only.png")), false, false);
        }
        if (Frame == WarmFrames + SampleFrames && Phase == 3)
        {
            FScreenshotRequest::RequestScreenshot(Directory / ImageNames[ViewIndex], false, false);
        }
        if (Phase == 3 && Frame == WarmFrames + SampleFrames + 8)
        {
            FScreenshotRequest::RequestScreenshot(Directory / TEXT("Validation") /
                (FString(Views[ViewIndex]) + TEXT("-repeat.png")), false, false);
        }
        if (Phase == 3 && Frame == WarmFrames + SampleFrames + 16)
        {
            Player.ConsoleCommand(TEXT("stat gpu"), true);
            Player.ConsoleCommand(TEXT("ProfileGPU"), true);
        }
        if (Phase == 3 && Frame == WarmFrames + SampleFrames + 30)
        {
            const auto Status = Actor.GetStreamingStatus();
            const auto Geometry = Actor.GetGeometryStatus();
            constexpr double MiB = 1024.0 * 1024.0;
            StatsMessage = FString::Printf(TEXT("mcue.Clipmap.Stats   Tiles %d   Triangles %lld   Geometry %.2f MiB\n")
                TEXT("Loaded chunk mask %d   MCA %.2f ms   Parsed %d   Cached %d   Missing %d   Skipped %d"),
                Status.VisibleTiles, Geometry.ActiveTriangles, Geometry.ActiveBufferBytes / MiB, Status.MaskedChunks,
                Geometry.Source.ParseMs, Geometry.Source.ParsedChunks, Geometry.Source.CachedChunks,
                Geometry.Source.MissingChunks, Geometry.Source.SkippedChunks);
            GEngine->AddOnScreenDebugMessage(StatsKey, 3.0f, FColor::White, StatsMessage);
            FScreenshotRequest::RequestScreenshot(Directory / StatNames[ViewIndex], true, false);
        }
        if (Frame < WarmFrames + SampleFrames + 40) { return; }
        Frame = 0;
        ++Phase;
        if (Phase < 4)
        {
            return;
        }
        GEngine->RemoveOnScreenDebugMessage(StatsKey);
        Player.ConsoleCommand(TEXT("stat gpu"), true);
        bRunning = false;
        const FString Done = FString::Printf(TEXT("%s\nmask_start=%d mask_end=%d\n%s\n"), Views[ViewIndex], LiveMaskStart,
            Actor.GetStreamingStatus().MaskedChunks, *StatsMessage);
        FFileHelper::SaveStringToFile(Done, *(Directory / (FString(Views[ViewIndex]) + TEXT(".done"))));
        if (bAerialBatches || ++ViewIndex == UE_ARRAY_COUNT(Views))
        {
            FCsvProfiler::Get()->EndCapture();
        }
    }

private:
    static constexpr int32 WarmFrames = 60, SampleFrames = 120;
    static constexpr uint64 StatsKey = 0x434C4950;
    static constexpr const TCHAR* Views[] = {TEXT("day"), TEXT("sunset"), TEXT("aerial")};
    static constexpr const TCHAR* ImageNames[] = {
        TEXT("ground_seam.png"), TEXT("sunset_waterfront.png"), TEXT("aerial_city.png")};
    static constexpr const TCHAR* StatNames[] = {
        TEXT("Validation/day-stat.png"), TEXT("Validation/sunset-stat.png"), TEXT("aerial_stat.png")};
    FString Root, Directory, LastBatch;
    FString StatsMessage;
    int32 ViewIndex = 0, Frame = 0, Phase = 0, LiveMaskStart = 0;
    double NextPoll = 0;
    bool bAerialBatches;
    bool bRunning = false;
};
#endif
}
#endif

void ABridgeViewer::TickOfflineClipmap()
{
#if PLATFORM_WINDOWS
    static const FOfflineOptions Options;
    const FOfflineSettings* Settings = RuntimeSettings().Tick(SceneSerial, Options.RadiusOverride);
    if (!Settings || Options.bDisabled || Height == 0 || OfflineWorldEpoch != SceneSerial || !Camera || CameraFrames == 0
        || !GetWorld()->Scene || GetWorld()->Scene->GetShaderPlatform() != SP_PCD3D_SM6) return;
    const bool bManual = !Options.ManualSave.IsEmpty() || Options.bDiscoverLocalSave;
    const bool bHasBridgeSave = !OfflineSaveDirectory.IsEmpty() && !FPaths::IsRelative(OfflineSaveDirectory);
    const bool bAutoLoad = Settings->AutoLoad && bHasBridgeSave && OfflineDimension == TEXT("minecraft:overworld");
    if (!Settings->Enabled || (!bAutoLoad && !bManual))
    {
        UnloadOfflineClipmap();
        return;
    }
    const int32 Radius = Options.RadiusOverride.Get(Settings->Radius);
    const auto Streaming = Settings->Streaming(Radius);
    AVoxelClipmapActor* Actor = OfflineClipmap.Get();
    if (!Actor)
    {
        if (bAutoLoad && !bManual)
        {
            const double Now = FPlatformTime::Seconds();
            if (Now < NextOfflineSaveProbe) return;
            NextOfflineSaveProbe = Now + 1.0;
            // A newly opened world may be visible before Minecraft has created its region directory.
            if (!IFileManager::Get().DirectoryExists(*(OfflineSaveDirectory / TEXT("dimensions/minecraft/overworld/region"))) &&
                !IFileManager::Get().DirectoryExists(*(OfflineSaveDirectory / TEXT("region"))))
            {
                return;
            }
        }
        const FString Save = bHasBridgeSave ? OfflineSaveDirectory : Options.ManualSave;
        FString Dimension = bManual && !Options.ManualDimension.IsEmpty() ? Options.ManualDimension : OfflineDimension;
        if (Dimension.IsEmpty() && Environment)
        {
            Dimension = GetDimension(Environment->Dimension);
        }
        if (Dimension.IsEmpty()) return;

        Actor = GetWorld()->SpawnActor<AVoxelClipmapActor>();
        if (!Actor) return;
        OfflineClipmap = Actor;
        Actor->CameraTarget = Camera;
        Actor->AddTickPrerequisiteActor(this);
        Actor->EnableLoadedChunkMask();
        Actor->SetStreamingSettings(Streaming);
        Actor->SetVoxelSource(MinecraftVoxelClipmap::MakeAnvilClipmapSource({Save, Dimension, Options.Cache}, true));
        bOfflineMaskDirty = true;
        UE_LOG(LogTemp, Display, TEXT("Clipmap live save: scene=%u dimension=%s radius=%d"),
            OfflineWorldEpoch, *Dimension, Radius);
    }
    else
    {
        Actor->SetStreamingSettings(Streaming);
    }
    if (bOfflineMaskDirty)
    {
        Actor->SetLoadedChunks(OfflineLoadedChunks);
        bOfflineMaskDirty = false;
    }
    bool bHide = bSpaceTerrainHidden;
#if WITH_DEV_AUTOMATION_TESTS
    static FClipmapLiveCapture Capture([]
    {
        FString Directory;
        if (FParse::Value(FCommandLine::Get(), TEXT("ClipmapIntegratedEvidence="), Directory))
        {
            Directory = FPaths::ConvertRelativePathToFull(Directory);
            IFileManager::Get().MakeDirectory(*(Directory / TEXT("Validation")), true);
        }
        return Directory;
    }());
    if (APlayerController* Player = GetWorld()->GetFirstPlayerController())
    {
        Capture.Tick(*Actor, *Player, ReadyScene == SceneSerial && LoadedSections > 0
            && GetPendingSectionCount() == 0 && DecodeJobs.IsEmpty());
    }
    bHide |= Capture.IsTerrainHidden();
#endif
    if (Actor->IsHidden() != bHide)
    {
        Actor->SetActorHiddenInGame(bHide);
    }
#endif
}

void ABridgeViewer::ReportSceneStatus()
{
    const double Now = FPlatformTime::Seconds();
    if (Now < NextSceneStatusAt) return;
    NextSceneStatusAt = Now + 1.0;

    BridgeQuality::FSceneStatus Status;
    Status.Dimension = Environment ? int32(Environment->Dimension) : -1;
    Status.EndFlashBursts = EndSky ? EndSky->GetBurstCount() : 0;
    Status.bClipmapSettingsReceived = bReceivedClipmapSettings;
#if PLATFORM_WINDOWS
    if (const AVoxelClipmapActor* Actor = OfflineClipmap.Get(); Actor && !Actor->IsHidden())
    {
        const auto Geometry = Actor->GetGeometryStatus();
        Status.ClipmapVisibleTiles = Actor->GetStreamingStatus().VisibleTiles;
        Status.ClipmapParsedChunks = Geometry.Source.ParsedChunks;
        Status.ClipmapCachedChunks = Geometry.Source.CachedChunks;
        Status.ClipmapResidentBytes = Geometry.ResidentBufferBytes;
    }
#endif
    BridgeQuality::SetSceneStatus(Status);
}

bool ABridgeViewer::ApplyClipmapSettings(BridgeWire::FReader Reader, int32 Size)
{
    if (Size != BridgeWire::ClipmapSettingsBytes) return false;
#if PLATFORM_WINDOWS
    const uint8 Flags = Reader.Byte();
    FOfflineSettings Settings{Flags & 1, (Flags >> 1) & 1, Reader.U16(), Reader.Byte(), Reader.Byte(),
        Reader.U16(), Reader.Byte()};
    FOfflineSettings Validated = Settings;
    Validated.Normalize();
    if ((Flags & ~3u) != 0 || Validated != Settings) return false;
    RuntimeSettings().SetFromBridge(Validated, !bReceivedClipmapSettings);
    bReceivedClipmapSettings = true;
#endif
    return true;
}

void ABridgeViewer::UnloadOfflineClipmap()
{
#if PLATFORM_WINDOWS
    if (AVoxelClipmapActor* Actor = OfflineClipmap.Get())
    {
        Actor->SetVoxelSource(nullptr);
        Actor->Destroy();
        UE_LOG(LogTemp, Display, TEXT("Clipmap unloaded: scene=%u"), OfflineWorldEpoch);
    }
    OfflineClipmap.Reset();
#endif
}

void ABridgeViewer::ResetOfflineClipmap()
{
    UnloadOfflineClipmap();
    OfflineWorldEpoch = 0;
    OfflineSaveDirectory.Reset();
    NextOfflineSaveProbe = 0;
    OfflineDimension.Reset();
    OfflineLoadedChunks.Reset();
    bOfflineMaskDirty = false;
    bTrackOfflineChunks = false;
}

void ABridgeViewer::RefreshOfflineClipmapColumn(FIntPoint Column)
{
    bool bDrawn = false;
    for (int32 Y = MinY / 16; Y < (MinY + Height) / 16 && !bDrawn; ++Y)
    {
        bDrawn = HasTerrainSection(FIntVector(Column.X, Y, Column.Y));
    }
    if (bDrawn == OfflineLoadedChunks.Contains(Column)) return;
    if (bDrawn) OfflineLoadedChunks.Add(Column);
    else OfflineLoadedChunks.Remove(Column);
    bOfflineMaskDirty = true;
}

bool ABridgeViewer::HasOfflineEndTerrain() const
{
#if PLATFORM_WINDOWS
    if (const AVoxelClipmapActor* Actor = OfflineClipmap.Get(); Actor && !Actor->IsHidden())
    {
        const auto Status = Actor->GetStreamingStatus();
        return Status.VisibleTiles || Status.StagedTiles || Status.PendingUploads;
    }
#endif
    return false;
}
