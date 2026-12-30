#include "BridgeViewer.h"
#include "BridgeSessionPerf.h"
#include "BridgeQuality.h"
#include "BridgeWaterOptics.h"
#include "McTerrainRegionComponent.h"

#if PLATFORM_WINDOWS || PLATFORM_MAC
#include "AnvilDynamicMaterials.h"
#include "AnvilClipmapSource.h"
#include "ClipmapShaderPlatform.h"
#include "BridgeEndShellLod.h"
#include "BridgeLodContract.h"
#include "MinecraftAnvil.h"
#include "Async/Async.h"
#include "Camera/CameraActor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SceneInterface.h"
#include "TextureResource.h"
#include "VoxelClipmapActor.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Algo/AllOf.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "UnrealClient.h"
#endif

namespace
{
using MinecraftVoxelClipmap::ELodExecutionPolicy;
using MinecraftVoxelClipmap::ELodFallbackFlags;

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
TAutoConsoleVariable<int32> CVarClipmapAllLodTextures(TEXT("mcue.Clipmap.AllLodTextures"), 0,
    TEXT("Use vanilla block textures across all distant LOD rings (0 = Ring 0 only, 1 = All LODs)."));

struct FOfflineSettings
{
    int32 Enabled = 1, AutoLoad = 1, Radius = MinecraftVoxelClipmap::RadiusChunks;
    int32 LoadBudget = 1, Quality = 1, CustomDensity = 100, CustomMaxVoxel = 16, AllLodTextures = 0;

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
        AllLodTextures = AllLodTextures != 0;
    }

    static FOfflineSettings ReadCVars()
    {
        FOfflineSettings Settings{CVarClipmapEnabled.GetValueOnGameThread(), CVarClipmapAutoLoad.GetValueOnGameThread(),
            CVarClipmapRadius.GetValueOnGameThread(), CVarClipmapLoadBudget.GetValueOnGameThread(),
            CVarClipmapQuality.GetValueOnGameThread(), CVarClipmapCustomDensity.GetValueOnGameThread(),
            CVarClipmapCustomMaxVoxel.GetValueOnGameThread(), CVarClipmapAllLodTextures.GetValueOnGameThread()};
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
        CVarClipmapAllLodTextures->Set(AllLodTextures, Priority);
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
        FParse::Value(*Content, TEXT("AllLodTextures="), Settings.AllLodTextures);
        Settings.Normalize();
        return Settings;
    }

    bool Save(const FString& Path) const
    {
        const FString Temp = Path + TEXT(".") + FGuid::NewGuid().ToString() + TEXT(".tmp");
        IFileManager& Files = IFileManager::Get();
        Files.MakeDirectory(*FPaths::GetPath(Path), true);
        const FString Content = FString::Printf(TEXT("[Clipmap]\nEnabled=%d\nAutoLoad=%d\nRadius=%d\n")
            TEXT("LoadBudget=%d\nQuality=%d\nCustomDensityPercent=%d\nCustomMaxVoxelSize=%d\nAllLodTextures=%d\n"),
            Enabled, AutoLoad, Radius, LoadBudget, Quality, CustomDensity, CustomMaxVoxel, AllLodTextures);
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
            ++Revision;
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
            ++Revision;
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

    const FOfflineSettings* Get() const { return bReady ? &Effective : nullptr; }
    bool HasPendingChange() const { return Candidate != Effective; }
    uint64 GetRevision() const { return Revision; }

private:
    FString Path;
    TFuture<TOptional<FOfflineSettings>> Restore;
    TFuture<bool> Saving;
    TOptional<FOfflineSettings> Saved;
    FOfflineSettings Candidate, Effective, SavingValue;
    double ApplyAt = 0, NextSave = 0;
    uint64 Revision = 0;
    bool bReady = false, bHasBridgeSettings = false, bLogPending = false;
};

FOfflineSettingsRuntime& RuntimeSettings()
{
    static FOfflineSettingsRuntime Runtime;
    return Runtime;
}

#if PLATFORM_MAC
constexpr double NearBurstLimitSeconds = 90.0;
#endif

struct FOfflineOptions
{
    FString ManualSave;
    FString ManualDimension;
    FString Cache;
    FString PyramidDirectory;
    TOptional<int32> RadiusOverride;
    TOptional<int32> NearOverride, DensityOverride, MaxVoxelOverride;
    TOptional<ELodExecutionPolicy> PolicyOverride;
    int64 MemoryBudgetBytes = MinecraftVoxelClipmap::LayoutBufferLimitBytes;
    int32 CandidateTileLimit = MinecraftVoxelClipmap::LayoutCandidateTileLimit;
    bool bDiscoverLocalSave = false;
    bool bDisabled = false;
    bool bInvalidContractOptions = false;
    bool bRadiusNormalized = false;

    FOfflineOptions()
    {
        const TCHAR* CommandLine = FCommandLine::Get();
        FParse::Value(CommandLine, TEXT("ClipmapSave="), ManualSave);
        FParse::Value(CommandLine, TEXT("ClipmapDimension="), ManualDimension);
        FParse::Value(CommandLine, TEXT("ClipmapCache="), Cache);
        FParse::Value(CommandLine, TEXT("ClipmapPyramidDir="), PyramidDirectory);
        int32 Radius;
        if (FParse::Value(CommandLine, TEXT("ClipmapRadius="), Radius))
        {
            RadiusOverride = MinecraftVoxelClipmap::NormalizeRadius(Radius);
            bRadiusNormalized = *RadiusOverride != Radius;
        }
        const auto ReadInt = [this, CommandLine](const TCHAR* Key, int32 Min, int32 Max) -> TOptional<int32>
        {
            FString Text;
            if (!FParse::Value(CommandLine, Key, Text)) return {};
            int32 Value = 0;
            if (LexTryParseString(Value, *Text) && Value >= Min && Value <= Max) return Value;
            bInvalidContractOptions = true;
            UE_LOG(LogTemp, Error, TEXT("Invalid LOD contract option %s%s"), Key, *Text);
            return {};
        };
        NearOverride = ReadInt(TEXT("ClipmapRequestedNearRd="), 2, BridgeWire::MaxViewDistance);
        DensityOverride = ReadInt(TEXT("ClipmapRequestedDensity="), 50, 200);
        MaxVoxelOverride = ReadInt(TEXT("ClipmapRequestedMaxVoxel="), 4, 16);
        if (MaxVoxelOverride && *MaxVoxelOverride != 4 && *MaxVoxelOverride != 8 && *MaxVoxelOverride != 16)
        {
            bInvalidContractOptions = true;
            MaxVoxelOverride.Reset();
            UE_LOG(LogTemp, Error, TEXT("ClipmapRequestedMaxVoxel must be 4, 8 or 16."));
        }
        TOptional<int32> MemoryMiB = ReadInt(TEXT("ClipmapMemoryBudgetMiB="), 1, 16384);
        if (!MemoryMiB) MemoryMiB = ReadInt(TEXT("ClipmapBufferLimitMiB="), 1, 16384);
        if (MemoryMiB) MemoryBudgetBytes = int64(*MemoryMiB) * 1024 * 1024;
        constexpr int32 ExplicitCandidateTileLimitMax = 65536;
        CandidateTileLimit = ReadInt(TEXT("ClipmapTileCap="), 1, ExplicitCandidateTileLimitMax).Get(CandidateTileLimit);
        FString Policy;
        if (FParse::Value(CommandLine, TEXT("ClipmapPolicy="), Policy))
        {
            if (Policy.Equals(TEXT("StrictCapture"), ESearchCase::IgnoreCase)
                || Policy.Equals(TEXT("StrictCaptureMode"), ESearchCase::IgnoreCase))
            {
                PolicyOverride = ELodExecutionPolicy::StrictCaptureMode;
            }
            else if (Policy.Equals(TEXT("GameMode"), ESearchCase::IgnoreCase) || Policy.Equals(TEXT("Game"), ESearchCase::IgnoreCase))
            {
                PolicyOverride = ELodExecutionPolicy::GameMode;
            }
            else
            {
                bInvalidContractOptions = true;
                UE_LOG(LogTemp, Error, TEXT("Invalid ClipmapPolicy=%s"), *Policy);
            }
        }
        bDiscoverLocalSave = FParse::Param(CommandLine, TEXT("ClipmapAutoSave"));
        bDisabled = FParse::Param(CommandLine, TEXT("BridgeNoClipmap"));
    }

    bool IsManual() const { return !ManualSave.IsEmpty() || bDiscoverLocalSave; }

    void ApplyQualityOverrides(FLodQuality& Quality) const
    {
        Quality.Radius = RadiusOverride.Get(Quality.Radius);
        Quality.Density = DensityOverride.Get(Quality.Density);
        Quality.MaxVoxel = MaxVoxelOverride.Get(Quality.MaxVoxel);
    }
};

const FOfflineOptions& GetOfflineOptions()
{
    static const FOfflineOptions Options;
    return Options;
}

const TCHAR* ClientConfigSource(uint8 Source)
{
    constexpr const TCHAR* Names[] = {TEXT("MinecraftOptionsOrDefault"), TEXT("FabricJson"), TEXT("FabricCli")};
    return Names[Source];
}

bool HasExplicitNearRequest(const FOfflineOptions& Options, const FLodContractRequest& Request)
{
    return Options.NearOverride.IsSet() || (Request.Sources & 3) != 0;
}

ELodExecutionPolicy ResolvePolicy(const FOfflineOptions& Options, const TOptional<FLodContractRequest>& Request, bool bShot)
{
    if (Options.PolicyOverride) return *Options.PolicyOverride;
    if (bShot) return ELodExecutionPolicy::StrictCaptureMode;
    return Request ? Request->Policy : ELodExecutionPolicy::GameMode;
}

MinecraftVoxelClipmap::FStreamingSettings ResolveStreaming(const FOfflineSettings& Settings,
    const FOfflineOptions& Options, ELodExecutionPolicy Policy)
{
    auto Streaming = Settings.Streaming(Settings.Radius);
    FLodQuality Quality = FLodQuality::FromBuild(Streaming.Build);
    Options.ApplyQualityOverrides(Quality);
    Streaming.Build.Radius = Quality.Radius;
    Streaming.Build.DensityPercent = Quality.Density;
    Streaming.Build.MaxVoxelSize = Quality.MaxVoxel;
    Streaming.Build.Policy = Policy;
    Streaming.Build.MemoryBudgetBytes = Options.MemoryBudgetBytes;
    Streaming.Build.CandidateTileLimit = Options.CandidateTileLimit;
    return Streaming;
}

// Match Minecraft 26.2 ChunkTrackingView.isInViewDistance (without the packet prefetch border).
bool InNearFootprint(FIntPoint Offset, int32 Radius)
{
    const int64 X = FMath::Max<int64>(0, FMath::Abs(int64(Offset.X)) - 1);
    const int64 Z = FMath::Max<int64>(0, FMath::Abs(int64(Offset.Y)) - 1);
    return X * X + Z * Z < int64(Radius) * Radius;
}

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

bool ABridgeViewer::ApplyExternalLodShm(BridgeWire::FReader Reader, int32 Size)
{
    if (Size != 24) return false;
#if PLATFORM_WINDOWS
    const FGuid Id{Reader.U32(), Reader.U32(), Reader.U32(), Reader.U32()};
    const uint64 Bytes = Reader.U64();
    if (!Id.IsValid() || Bytes != MinecraftVoxelClipmap::ExternalLodMappingBytes) return false;
    if (!GetWorld()->Scene || GetWorld()->Scene->GetShaderPlatform() != SP_PCD3D_SM6) return true;
    if (ExternalLod) return ExternalLodMappingId == Id;
    ExternalLodMappingId = Id;
    ExternalLod = MakeShared<MinecraftVoxelClipmap::FExternalLodStream, ESPMode::ThreadSafe>(Id, Session.GetNonce(), bExternalLodVoxyModels);
#endif
    return true;
}

void ABridgeViewer::ResetExternalClipmap()
{
#if PLATFORM_WINDOWS
    if (AVoxelClipmapActor* Actor = ExternalClipmap.Get()) Actor->Destroy();
#endif
    ExternalClipmap.Reset();
    ExternalMaterialDirty.Reset();
    bShowExternalClipmap = bExternalClipmapRing0Pushed = false;
}

MinecraftVoxelClipmap::FExternalLodStatus ABridgeViewer::GetExternalClipmapStatus() const
{
#if PLATFORM_WINDOWS
    if (const AVoxelClipmapActor* Actor = ExternalClipmap.Get()) return Actor->GetExternalLodStatus();
    if (ExternalLod) return ExternalLod->GetStatus();
#endif
    return {};
}

void ABridgeViewer::TickExternalClipmap(bool bEnabled, bool bBuiltinAvailable)
{
#if PLATFORM_WINDOWS
    using namespace MinecraftVoxelClipmap;
    if (!ExternalLod) return;
    const FExternalLodWorld World{OfflineTerrain.DimensionId(), SceneState.Serial(), MinY, Height};
    if (bEnabled && Height > 0 && !DynamicClipmapMaterials)
    {
        DynamicClipmapMaterials = MakeShared<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe>();
        DynamicClipmapMaterials->BeginScene();
        for (const auto& Entry : InitialClipmapBiomes) DynamicClipmapMaterials->ApplyBiome(Entry.Key, Entry.Value);
        InitialClipmapBiomes.Reset();
        MinecraftAnvil::FDynamicMaterialRegistry::SetActive(DynamicClipmapMaterials);
    }
    ExternalLod->Pump(World, CameraPose.Position(), Camera ? Camera->GetActorQuat() : FQuat::Identity,
        DynamicClipmapMaterials, ExternalMaterialDirty);
    ExternalMaterialDirty.Reset();
    const FExternalLodConfig Config = ExternalLod->GetConfig();
    auto* Actor = ExternalClipmap.Get();
    const bool bCurrentWorld = Config.World == World && Height > 0;
    if (!bEnabled || !bCurrentWorld || !Camera || !CameraPose.Frames())
    {
        if (!bEnabled || !bCurrentWorld || Height == 0) ResetExternalClipmap();
        if (!bEnabled || !bCurrentWorld || Height == 0) ExternalLod->TakeReady();
        ExternalLod->PublishCommit(SceneState.Serial(), 0, EExternalLodSource::Builtin);
        return;
    }

    if (Config.Source == EExternalLodSource::Builtin)
    {
        const auto* Builtin = OfflineTerrain.Actor();
        const FIntPoint CameraChunk(FMath::FloorToInt32(CameraPose.Position().X / 16.0), FMath::FloorToInt32(CameraPose.Position().Z / 16.0));
        const auto BuiltinStatus = Builtin ? Builtin->GetStreamingStatus() : FStreamingStatus{};
        const FIntPoint Drift = BuiltinStatus.CenterChunk - CameraChunk;
        const bool bBuiltinReady = Builtin && BuiltinStatus.CommittedLayouts > 0
            && FMath::Max(FMath::Abs(Drift.X), FMath::Abs(Drift.Y)) < 8;
        if (bBuiltinReady || !bBuiltinAvailable) ResetExternalClipmap();
        if (!ExternalClipmap.IsValid())
        {
            ExternalLod->TakeReady();
            ExternalLod->PublishCommit(SceneState.Serial(), 0, EExternalLodSource::Builtin);
            return;
        }
    }

    const bool bNewActor = !Actor;
    if (!Actor)
    {
        Actor = GetWorld()->SpawnActor<AVoxelClipmapActor>();
        if (!Actor) return;
        ExternalClipmap = Actor;
        Actor->CameraTarget = Camera;
        Actor->AddTickPrerequisiteActor(this);
        Actor->EnableLoadedChunkMask();
        Actor->SetExternalLodStream(ExternalLod, GetOfflineOptions().MemoryBudgetBytes);
    }
    if (Actor->IsHidden() != RegionOwner.IsHiddenForSpace()) Actor->SetActorHiddenInGame(RegionOwner.IsHiddenForSpace());
    if (bNewActor) Actor->SetLoadedChunkSections(OfflineTerrain.SectionMasks());
    else if (OfflineTerrain.IsMaskDirty()) Actor->ApplyLoadedChunkSectionChanges(OfflineTerrain.SectionDelta());
    const FOfflineSettings* CoverageSettings = RuntimeSettings().Get();
    int32 CoverageMaxVoxel = CoverageSettings ? CoverageSettings->Streaming(CoverageSettings->Radius).Build.MaxVoxelSize : 16;
    if (LodContract && LodContract->GetRequest()) CoverageMaxVoxel = LodContract->GetRequest()->Quality.MaxVoxel;
    Actor->SetExternalLodCoverageMaxVoxel(GetOfflineOptions().MaxVoxelOverride.Get(CoverageMaxVoxel));
    Actor->SetLayoutLocked(LodContract && LodContract->WantsLayoutLock() && bShowExternalClipmap);
    if (!OfflineTerrain.HasActor())
    {
        OfflineTerrain.ClearMaskDelta();
    }
    PushClipmapRuntimeState(bNewActor, Actor);
    const auto Status = Actor->GetExternalLodStatus();
    if (Status.CommittedEpoch && Status.DrawablePublicationEpoch == Status.CommittedEpoch)
    {
        bShowExternalClipmap = true;
        ExternalLod->PublishCommit(SceneState.Serial(), Status.CommittedEpoch, Status.CommittedSource);
    }
#endif
}

void ABridgeViewer::TickClipmapMaterialQueries()
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    if (!DynamicClipmapMaterials) return;
    UpdateClipmapMaterialTextures();
    const auto Columns = DynamicClipmapMaterials->TakeAffectedColumns();
    const auto Regions = DynamicClipmapMaterials->TakeAffectedRegions();
    for (const FIntPoint Column : Columns) OfflineTerrain.RecordSaved(Column);
    for (const FIntPoint Region : Regions) OfflineTerrain.RecordMaterialRegion(Region);
    if (ExternalLod)
    {
        using MinecraftAnvil::EMaterialDependencySource;
        ExternalMaterialDirty.Append(DynamicClipmapMaterials->TakeAffectedColumns(EMaterialDependencySource::ExternalLod));
        for (const FIntPoint Region : DynamicClipmapMaterials->TakeAffectedRegions(EMaterialDependencySource::ExternalLod))
        {
            const FIntPoint Origin = Region * 32;
            for (int32 Z = 0; Z < 32; ++Z)
                for (int32 X = 0; X < 32; ++X) ExternalMaterialDirty.Add(Origin + FIntPoint(X, Z));
        }
    }
    if (!bReceivedClipmapMaterialPush || ClipmapMaterialInFlight.Num() >= 8) return;
    auto Pending = DynamicClipmapMaterials->TakePendingQueries(BridgeWire::MaxClipmapQueryBlocks,
        BridgeWire::MaxClipmapQueryBiomes, BridgeWire::MaxClipmapMaterialQueryBytes - BridgeWire::ClipmapMaterialQueryHeaderBytes);
    if (Pending.IsEmpty()) return;
    if (++NextClipmapMaterialRequest == 0) ++NextClipmapMaterialRequest;
    auto Frame = BridgeWire::EncodeClipmapMaterialQuery({SceneState.Serial(), NextClipmapMaterialRequest, Pending.Blocks, Pending.Biomes});
    if (!Frame.IsEmpty() && EnqueueAuxFrame(MoveTemp(Frame))) ClipmapMaterialInFlight.Add(NextClipmapMaterialRequest, MoveTemp(Pending));
    else DynamicClipmapMaterials->RetryQueries(Pending);
#endif
}

void ABridgeViewer::TickOfflineClipmap()
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    BridgeSessionPerf::Mark(TEXT("clipPersist"));
    if (DynamicClipmapMaterials) DynamicClipmapMaterials->TickPersistence(FPlatformTime::Seconds());
    const FOfflineOptions& Options = GetOfflineOptions();
    const FOfflineSettings* Settings = RuntimeSettings().Tick(SceneState.Serial(), Options.RadiusOverride);
    const bool bManual = Options.IsManual();
    const bool bHasBridgeSave = !OfflineTerrain.SaveDirectory().IsEmpty() && !FPaths::IsRelative(OfflineTerrain.SaveDirectory());
    const bool bAutoLoad = Settings && Settings->AutoLoad && bHasBridgeSave && OfflineTerrain.DimensionId() == TEXT("minecraft:overworld");
    BridgeSessionPerf::Mark(TEXT("clipMaterial"));
    TickClipmapMaterialQueries();
    BridgeSessionPerf::Mark(TEXT("clipExternal"));
    TickExternalClipmap(Settings && Settings->Enabled && !Options.bDisabled, bAutoLoad || bManual);
    BridgeSessionPerf::Mark(TEXT("clipAtlas"));
    RebuildClipmapRing0AtlasIfReady();
    BridgeSessionPerf::Mark(TEXT("clipStream"));
    if (!LodContract || !Settings || Options.bDisabled || Height == 0 || OfflineTerrain.Epoch() != SceneState.Serial() || !Camera || CameraPose.Frames() == 0
        || !GetWorld()->Scene || !MinecraftVoxelClipmap::SupportsBuiltinClipmap(GetWorld()->Scene->GetShaderPlatform())) return;
    if (!Settings->Enabled || (!bAutoLoad && !bManual))
    {
        UnloadOfflineClipmap();
        return;
    }
    if (bShowExternalClipmap && ExternalLod && ExternalLod->GetConfig().Source != MinecraftVoxelClipmap::EExternalLodSource::Builtin)
    {
        if (auto* Builtin = OfflineTerrain.Actor())
        {
            Builtin->SetActorHiddenInGame(true);
            Builtin->SetActorTickEnabled(false);
        }
        OfflineTerrain.ClearMaskDelta();
        return;
    }
    const auto& Request = LodContract->GetRequest();
    const auto& Near = LodContract->GetNearState();
    const ELodExecutionPolicy Policy = ResolvePolicy(Options, Request, ShotCapture && ShotCapture->WantsStrictClipmap());
    if (Policy == ELodExecutionPolicy::StrictCaptureMode
        && (!Request || !Near || !HasExplicitNearRequest(Options, *Request)
            || Near->EffectiveRd < Options.NearOverride.Get(Request->NearRd))) return;
    auto Streaming = ResolveStreaming(*Settings, Options, Policy);
    const int32 ActiveNearRd = Near ? Near->EffectiveRd : int32(ViewDistance);
    Streaming.Build.MinRing0Chunks = FMath::Max(16, ActiveNearRd + 6);
    AVoxelClipmapActor* Actor = OfflineTerrain.Actor();
    const bool bInitialMask = !Actor || !Actor->IsActorTickEnabled();
    if (!Actor)
    {
#if PLATFORM_MAC
        // Don't reserve the far arena or parse the save while the first near
        // meshes and atlas are still arriving. A ready empty scene also qualifies.
        if (!bManual && Policy == ELodExecutionPolicy::GameMode)
        {
            if (SceneState.Ready() != SceneState.Serial() || HudState.IsOpaque()) return;
            if (!OfflineTerrain.NearSettled(GetPendingSectionCount(),
                LodContract->GetSnapshot().ResidentNearColumns, FPlatformTime::Seconds())) return;
        }
#endif
        FString Region;
        if (bAutoLoad && !bManual)
        {
            const double Now = FPlatformTime::Seconds();
            if (!OfflineTerrain.TrySaveProbe(Now)) return;
            // A newly opened world may be visible before Minecraft has created its region directory.
            Region = MinecraftAnvil::FindRegionDirectory(OfflineTerrain.SaveDirectory(), OfflineTerrain.DimensionId());
            if (Region.IsEmpty())
            {
                return;
            }
        }
        const FString Save = bHasBridgeSave ? OfflineTerrain.SaveDirectory() : Options.ManualSave;
        FString Dimension = bManual && !Options.ManualDimension.IsEmpty() ? Options.ManualDimension : OfflineTerrain.DimensionId();
        if (Dimension.IsEmpty() && Environment)
        {
            Dimension = GetDimension(Environment->Dimension);
        }
        if (Dimension.IsEmpty()) return;

        const bool bSceneDimension = Dimension == OfflineTerrain.DimensionId();
        const MinecraftVoxelClipmap::FAnvilSourceSettings Source{
            Save, Dimension, Options.Cache, Options.PyramidDirectory, MinY, bSceneDimension ? Height : 0};
        if (bHasBridgeSave && bSceneDimension && !DynamicClipmapMaterials)
        {
            if (Region.IsEmpty()) Region = MinecraftAnvil::FindRegionDirectory(Save, Dimension);
            if (!Region.IsEmpty())
            {
                DynamicClipmapMaterials = MinecraftAnvil::FDynamicMaterialRegistry::Open(
                    MinecraftVoxelClipmap::GetPyramidCacheDirectory(Source, Region));
                DynamicClipmapMaterials->BeginScene();
                for (const auto& Biome : InitialClipmapBiomes)
                    DynamicClipmapMaterials->ApplyBiome(Biome.Key, Biome.Value);
                InitialClipmapBiomes.Reset();
                MinecraftAnvil::FDynamicMaterialRegistry::SetActive(DynamicClipmapMaterials);
            }
        }

        Actor = GetWorld()->SpawnActor<AVoxelClipmapActor>();
        if (!Actor) return;
        OfflineTerrain.SetActor(Actor);
        bClipmapRing0Pushed = false;
        bExternalClipmapRing0Pushed = false;
        Actor->CameraTarget = Camera;
        Actor->AddTickPrerequisiteActor(this);
        Actor->EnableLoadedChunkMask();
        Actor->SetStreamingSettings(Streaming);
        Actor->SetVoxelSource(MinecraftVoxelClipmap::MakeAnvilClipmapSource(Source, true), OfflineTerrain.Epoch());
        OfflineTerrain.MarkMaskDirty();
        UE_LOG(LogTemp, Display, TEXT("Clipmap live save: scene=%u dimension=%s path=%s radius=%d min_ring0=%d"),
            OfflineTerrain.Epoch(), *Dimension, Save.IsEmpty() ? TEXT("(auto)") : *Save, Streaming.Build.Radius, Streaming.Build.MinRing0Chunks);
    }
    else
    {
        if (bInitialMask)
        {
            Actor->SetActorTickEnabled(true);
            OfflineTerrain.MarkMaskDirty();
        }
        Actor->SetStreamingSettings(Streaming);
    }
    if (DynamicClipmapMaterials)
    {
        const uint32 Revision = DynamicClipmapMaterials->GetVisualRevision();
        if (bInitialMask || PushedClipmapMaterialRevision != Revision)
        {
            Actor->RefreshMaterialLut(DynamicClipmapMaterials->GetVisualProps());
            PushedClipmapMaterialRevision = Revision;
        }
    }
    PushClipmapRuntimeState(bInitialMask);
    Actor->SetLayoutLocked(LodContract->WantsLayoutLock() && Actor->GetStreamingStatus().CommittedLayouts > 0);
    OfflineTerrain.FlushSavedColumns([Actor](const TArray<FIntPoint>& Columns)
    {
        Actor->QueueSavedColumns(Columns);
    });
    if (OfflineTerrain.IsMaskDirty())
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_QueueNearMaskAfterTerrain);
        if (bInitialMask) Actor->SetLoadedChunkSections(OfflineTerrain.SectionMasks());
        else Actor->ApplyLoadedChunkSectionChanges(OfflineTerrain.SectionDelta());
        OfflineTerrain.ClearMaskDelta();
    }
    bool bHide = RegionOwner.IsHiddenForSpace() || bShowExternalClipmap;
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
        Capture.Tick(*Actor, *Player, SceneState.Ready() == SceneState.Serial() && RegionOwner.SectionCount() > 0
            && GetPendingSectionCount() == 0 && !NearTerrainQueue.HasJobs());
    }
    bHide |= Capture.IsTerrainHidden();
#endif
    if (Actor->IsHidden() != bHide)
    {
        Actor->SetActorHiddenInGame(bHide);
    }
#endif
}

bool ABridgeViewer::ShouldBurstNearPreflight() const
{
#if PLATFORM_MAC
    // Drain the initial backlog with the existing preflight budget. Do not
    // extend the larger upload slice to normal edits or flight after startup.
    if (LodContract && !OfflineTerrain.HasActor() && GetPendingSectionCount() > 32 &&
        LodContract->SecondsSinceWorld(FPlatformTime::Seconds()) < NearBurstLimitSeconds)
    {
        const auto& Snapshot = LodContract->GetSnapshot();
        if (Snapshot.Policy == ELodExecutionPolicy::GameMode && Snapshot.WorldEpoch == SceneState.Serial() &&
            Snapshot.ResidentNearColumns < Snapshot.RequiredNearColumns) return true;
    }
#endif
#if PLATFORM_WINDOWS || PLATFORM_MAC
    return LodContract && !LodContract->WantsLayoutLock() && !LodContract->GetSnapshot().bContractSatisfied &&
        ResolvePolicy(GetOfflineOptions(), LodContract->GetRequest(), ShotCapture && ShotCapture->WantsStrictClipmap())
            == ELodExecutionPolicy::StrictCaptureMode;
#else
    return false;
#endif
}

void ABridgeViewer::TickLodContract()
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    if (!LodContract) return;
    const double Now = FPlatformTime::Seconds();
    const FOfflineOptions& Options = GetOfflineOptions();
    const FOfflineSettingsRuntime& Runtime = RuntimeSettings();
    const FOfflineSettings* Settings = Runtime.Get();
    const auto& Request = LodContract->GetRequest();
    const auto& Near = LodContract->GetNearState();
    const bool bShot = ShotCapture && ShotCapture->WantsStrictClipmap();
    const bool bPlatform = GetWorld()->Scene && MinecraftVoxelClipmap::SupportsBuiltinClipmap(GetWorld()->Scene->GetShaderPlatform());
    const bool bAutoSave = !OfflineTerrain.SaveDirectory().IsEmpty() && !FPaths::IsRelative(OfflineTerrain.SaveDirectory())
        && OfflineTerrain.DimensionId() == TEXT("minecraft:overworld");
    FLodContractSnapshot S;
    S.External = GetExternalClipmapStatus();
    const bool bExternalRequested = S.External.Source != MinecraftVoxelClipmap::EExternalLodSource::Builtin;
    const bool bExternalVisible = bShowExternalClipmap && S.External.CommittedEpoch != 0;
    S.WorldEpoch = OfflineTerrain.Epoch();
    S.SettingsRevision = Runtime.GetRevision();
    S.Policy = ResolvePolicy(Options, Request, bShot);
    S.PolicySource = Options.PolicyOverride ? TEXT("UnrealCli") : bShot ? TEXT("BridgeShotConfig")
        : Request ? ClientConfigSource((Request->Sources >> 2) & 3) : TEXT("Default");
    S.MemoryBudgetBytes = Options.MemoryBudgetBytes;
    S.CandidateTileLimit = Options.CandidateTileLimit;
    const bool bStrict = S.Policy == ELodExecutionPolicy::StrictCaptureMode;

    if (Settings) S.Effective = FLodQuality::FromBuild(ResolveStreaming(*Settings, Options, S.Policy).Build);
    S.Requested = Request ? Request->Quality : S.Effective;
    Options.ApplyQualityOverrides(S.Requested);
    S.RequestedFarSource = Options.RadiusOverride || Options.DensityOverride || Options.MaxVoxelOverride
        ? TEXT("UnrealCliOverride") : Request ? TEXT("FabricClipmapSettings") : TEXT("LegacyRuntimeSettings");
    S.ClientNearSource = Request ? ClientConfigSource(Request->Sources & 3) : TEXT("Unreported");
    S.ClientPolicySource = Request ? ClientConfigSource((Request->Sources >> 2) & 3) : TEXT("Unreported");
    S.RequestedNearSource = Options.NearOverride ? TEXT("UnrealCli") : Request ? S.ClientNearSource : TEXT("LegacyVideoSettings");
    S.RequestedNearRd = Options.NearOverride.Get(Request ? Request->NearRd : ViewDistance);
    S.EffectiveNearRd = Near ? Near->EffectiveRd : ViewDistance;
    S.bNearViewStable = LodContract->IsNearViewStable(Now);
    if (LodContract->HasEpochMismatch()) S.FallbackFlags |= ELodFallbackFlags::WorldEpochMismatch;
    if (Height > 0 && (!bPlatform || (!Options.IsManual() && !bAutoSave && !bExternalRequested && !bExternalVisible)))
        S.FallbackFlags |= ELodFallbackFlags::PlatformUnsupported;
    if (Height > 0 && S.EffectiveNearRd > 0 && S.EffectiveNearRd < S.RequestedNearRd)
    {
        S.FallbackFlags |= ELodFallbackFlags::ClientViewMismatch;
    }

    const bool bValidCameraChunk = FMath::IsFinite(CameraPose.Position().X) && FMath::IsFinite(CameraPose.Position().Z)
        && FMath::Abs(CameraPose.Position().X) <= 32000000.0 && FMath::Abs(CameraPose.Position().Z) <= 32000000.0;
    const FIntPoint CameraChunk = bValidCameraChunk
        ? FIntPoint(FMath::FloorToInt32(CameraPose.Position().X / 16.0), FMath::FloorToInt32(CameraPose.Position().Z / 16.0))
        : FIntPoint::ZeroValue;
    S.NearCenter = Near ? Near->Center : CameraChunk;
    if (Near)
    {
        S.ClientOptionRd = Near->ClientOptionRd;
        S.ServerNearRd = Near->ServerRd;
        S.NearLimitReasons = Near->Reasons;
        S.ClientSyncedNearColumns = Near->SyncedColumns;
        if (Near->ClientOptionRd < S.RequestedNearRd) S.NearLimitReasons |= 1;
        if (Near->ServerRd > 0 && Near->ServerRd < S.RequestedNearRd) S.NearLimitReasons |= 2;
    }
    if (LodCoverageRadius != S.RequestedNearRd || LodCoverageCenter != S.NearCenter || LodCoverageRevision != OfflineTerrain.Revision())
    {
        LodCoverageRevision = OfflineTerrain.Revision();
        LodCoverageRadius = S.RequestedNearRd;
        LodCoverageCenter = S.NearCenter;
        LodCoverageRequired = LodCoverageRendered = 0;
        for (int32 Z = -LodCoverageRadius; Z <= LodCoverageRadius; ++Z)
        {
            for (int32 X = -LodCoverageRadius; X <= LodCoverageRadius; ++X)
            {
                const FIntPoint Offset(X, Z);
                if (InNearFootprint(Offset, LodCoverageRadius))
                {
                    ++LodCoverageRequired;
                    LodCoverageRendered += OfflineTerrain.HasDrawnColumn(LodCoverageCenter + Offset);
                }
            }
        }
    }
    S.SetNearCoverage(LodCoverageRequired, LodCoverageRendered, RegionOwner.IsHiddenForSpace());

    const AVoxelClipmapActor* Actor = OfflineTerrain.Actor();
    if (TerrainMaterials.IsValidIndex(McTerrain::Water) && TerrainMaterials[McTerrain::Water])
    {
        // The clipmap actors upload the mask during their ticks. Bind that same published texture after both ticks.
        const AVoxelClipmapActor* WaterClipmap = bExternalVisible ? ExternalClipmap.Get() : Actor;
        FLinearColor MaskInfo = FLinearColor::Transparent;
        UTexture* Mask = WaterClipmap ? WaterClipmap->GetWaterHandoffMask(MaskInfo) : nullptr;
        UMaterialInstanceDynamic& NearWater = *TerrainMaterials[McTerrain::Water];
        NearWater.SetVectorParameterValue(TEXT("WaterHandoffInfo"), MaskInfo);
        WaterGrid.BindHandoff(NearWater, Mask);
    }
    const auto Streaming = Actor ? Actor->GetStreamingStatus() : MinecraftVoxelClipmap::FStreamingStatus{};
    S.LayoutEpoch = LodContract->ObserveLayout(bExternalVisible ? (S.External.CommittedEpoch | 0x80000000u) : Streaming.CommittedLayouts, Now);
    if (bExternalVisible)
    {
        S.RequestedFarSource = MinecraftVoxelClipmap::ExternalLodSourceName(S.External.Source);
        S.Committed.Radius = ExternalLod ? ExternalLod->GetConfig().Radius : 0;
        S.LayoutCenter = S.External.Coverage.Epoch ? S.External.Coverage.CenterBlock / MinecraftVoxelClipmap::ChunkEdge : CameraChunk;
        if (const AVoxelClipmapActor* ExternalActor = ExternalClipmap.Get()) S.bLayoutLocked = ExternalActor->IsLayoutLocked();
        S.VisibleTileCount = RegionOwner.IsHiddenForSpace() ? 0 : FMath::Max(0, S.External.ResidentPages - S.External.MaskedPages);
        S.MaskedNearColumns = OfflineTerrain.SectionMasks().Num();
        S.GpuMemoryBytes = S.External.ArenaBytes + S.External.VoxyAtlasBytes;
        S.StagingMemoryCurrentBytes = S.External.MeshStagingBytes;
        S.ClipmapBackend = MinecraftVoxelClipmap::EClipmapBackend::PackedArena;
        S.bPyramidCache = false;
        S.bIncrementalStreaming = true;
        S.StreamUploadedBytes = S.External.UploadBytes;
        S.PendingUploadTasks = S.External.PendingPages;
        if (S.External.bMemoryPressure) S.FallbackFlags |= ELodFallbackFlags::MemoryBudgetExceeded;
        if (S.External.bStreamError || (!bStrict && S.External.MissingSamples > 0)) S.FallbackFlags |= ELodFallbackFlags::SourceDataMissing;
        LodContract->ObserveFirstCommit(Now);
    }
    else if (Actor)
    {
        const auto Layout = Actor->GetLodLayoutStatus();
        S.Effective = FLodQuality::FromBuild(Layout.EffectiveBuild);
        if (Streaming.CommittedLayouts) S.Committed = FLodQuality::FromBuild(Layout.CommittedBuild);
        S.LayoutCenter = Streaming.CenterChunk;
        S.VisibleTileCount = Actor->IsHidden() ? 0 : FMath::Max(0, Streaming.VisibleTiles - Actor->GetFullyMaskedTileCount());
        S.MaskedNearColumns = Streaming.MaskedChunks;
        S.CommittedOuterVoxel = Layout.CommittedOuterVoxel;
        S.FallbackFlags |= Layout.FallbackFlags;
        S.bLayoutLocked = Layout.bLayoutLocked;
        S.GpuMemoryBytes = Layout.GpuMemoryBytes;
        S.StagingMemoryBytes = Layout.StagingMemoryBytes;
        S.bIncrementalStreaming = Layout.bIncrementalStreaming;
        S.bIncrementalFinalReady = Layout.bIncrementalFinalReady;
        LodContract->ObserveFirstCommit(Layout.FirstCommitAt);
        S.CoarseCompleteSeconds = LodContract->SecondsSinceWorld(Layout.CoarseCompleteAt);
        S.CoverageT95Seconds = Layout.bIncrementalStreaming ? LodContract->SecondsSinceWorld(Layout.CoverageT95At)
            : Streaming.CommittedLayouts ? LodContract->GetFirstCommitSeconds() : 0.0;
        S.FullCoverageSeconds = Layout.bIncrementalStreaming ? LodContract->SecondsSinceWorld(Layout.FullCoverageAt)
            : S.CoverageT95Seconds;
        S.TileReuseRate = Layout.TileReuseRate;
        S.StagingMemoryCurrentBytes = Layout.StagingMemoryCurrentBytes;
        S.CpuStagingPeakBytes = Layout.CpuStagingPeakBytes;
        S.CancelledTaskCount = Layout.CancelledTaskCount;
        S.ArenaEvictionCount = Layout.ArenaEvictionCount;
        S.MeshCacheHits = Layout.MeshCacheHits;
        S.MeshedPages = Layout.MeshedPages;
        S.StreamUploadedTiles = Layout.StreamUploadedTiles;
        S.StreamUploadedBytes = Layout.StreamUploadedBytes;
        S.StreamSlotPlan = Layout.StreamSlotPlan;
        S.StreamSlotIssued = Layout.StreamSlotIssued;
        S.StreamSlotApplied = Layout.StreamSlotApplied;
        S.StreamSlotRenderFrame = Layout.StreamSlotRenderFrame;
        S.StreamDisplayedCoarseTiles = Layout.StreamDisplayedCoarseTiles;
        S.PendingIoTasks = Layout.PendingIoTasks;
        S.PendingMeshTasks = Layout.PendingMeshTasks;
        S.PendingUploadTasks = Layout.PendingUploadTasks;
        S.CoarsePages = Layout.CoarsePages;
        S.ReadyCoarsePages = Layout.ReadyCoarsePages;
        S.FinalPages = Layout.FinalPages;
        S.ReadyFinalPages = Layout.ReadyFinalPages;
        S.ClipmapBackend = Streaming.CommittedLayouts ? Layout.CommittedBuild.Backend : Layout.EffectiveBuild.Backend;
        S.Packed = Layout.Packed;
        if (Actor->IsHidden())
        {
            S.Packed.ViewVisibleSubBricks = 0;
            S.Packed.ViewVisibleQuads = 0;
            S.Packed.HzbCulledTiles = 0;
        }
        S.MissingSourceColumns = Layout.Source.MissingChunks;
        S.SkippedSourceColumns = Layout.Source.SkippedChunks;
        S.bPyramidCache = Streaming.CommittedLayouts ? Layout.CommittedBuild.bPyramidCache : Layout.EffectiveBuild.bPyramidCache;
        S.bPackedLayoutCacheHit = Layout.bLayoutCacheHit;
        if (S.bPyramidCache) S.PyramidSource = Layout.Source;
        S.McaDecompressions = Layout.Source.McaDecompressions;
        S.bSavedTerrainPending = Streaming.bSavedTerrainPending;
        S.CommittedRefreshes = Streaming.CommittedRefreshes;
        S.LastRefreshMaskedColumns = Streaming.LastRefreshMaskedColumns;
        S.LastRefreshTiles = Layout.LastRefreshTiles;
        S.LastRefreshUploadBytes = Layout.LastRefreshUploadBytes;
        S.PeakScheduleMs = Layout.PeakScheduleMs;
        S.ScheduleOverruns = Layout.ScheduleOverruns;
        S.LastRefreshSource = Layout.LastRefreshSource;
        const int32 SourceReads = Layout.Source.CachedChunks + Layout.Source.ParsedChunks;
        S.CacheHitRate = SourceReads ? double(Layout.Source.CachedChunks) / SourceReads : 0.0;
    }

    S.FirstCommitSeconds = LodContract->GetFirstCommitSeconds();
    if (S.FallbackFlags != ELodFallbackFlags::None) S.BlockReason = TEXT("FallbackActive");
    else if (Options.bInvalidContractOptions || (bStrict && Options.bRadiusNormalized)) S.BlockReason = TEXT("InvalidCaptureOptions");
    else if (Height <= 0) S.BlockReason = TEXT("AwaitingWorld");
    else if (bStrict && !Request) S.BlockReason = TEXT("AwaitingContractRequest");
    else if (bStrict && !HasExplicitNearRequest(Options, *Request)) S.BlockReason = TEXT("ExplicitNearRequestRequired");
    else if (bStrict && !Near) S.BlockReason = TEXT("AwaitingClientNearState");
    else if (Near && !LodContract->IsNearStateFresh(Now)) S.BlockReason = TEXT("ClientNearStateStale");
    else if (bStrict && !S.bNearViewStable) S.BlockReason = TEXT("NearViewSettling");
    else if (!Settings) S.BlockReason = TEXT("AwaitingSettings");
    else if (Options.bDisabled || !Settings->Enabled || (!Options.IsManual() && !Settings->AutoLoad && !bExternalRequested)) S.BlockReason = TEXT("ClipmapDisabled");
    else if (CameraPose.Frames() <= 0 || SceneState.Ready() != SceneState.Serial() || HudState.IsOpaque()) S.BlockReason = TEXT("AwaitingScenePresentation");
    else if (Runtime.HasPendingChange()) S.BlockReason = TEXT("LodSettingsPending");
    else if (S.External.bVoxyAtlasError) S.BlockReason = TEXT("ExternalLodVoxyAtlasFailed");
    else if (S.External.UnavailableVoxyModelPages > 0) S.BlockReason = TEXT("ExternalLodVoxyModelUnavailable");
    else if (bExternalRequested && !bExternalVisible) S.BlockReason = TEXT("ExternalLodAwaitingGpuCommit");
    else if (bExternalVisible && (S.External.Epoch != S.External.CommittedEpoch ||
        (!S.bLayoutLocked && (S.External.PendingPages > 0 || S.External.WaitingMaterialPages > 0 ||
            S.External.WaitingVoxyModelPages > 0 || S.External.UploadFencesPending > 0)))) S.BlockReason = TEXT("ExternalLodStreaming");
    else if (bExternalVisible && S.External.UnavailableMaterialPages > 0) S.BlockReason = TEXT("ExternalLodMaterialUnavailable");
    else if (bStrict && S.bSavedTerrainPending) S.BlockReason = TEXT("SavedTerrainPending");
    else if (!bExternalVisible && S.Effective != S.Requested) S.BlockReason = TEXT("FarQualityMismatch");
    else if (const TCHAR* NearBlock = S.NearCoverageBlock()) S.BlockReason = NearBlock;
    else if (!bExternalVisible && (Streaming.bBuilding || Streaming.StagedTiles || Streaming.PendingUploads)) S.BlockReason = TEXT("FarLayoutBuilding");
    else if (!S.LayoutEpoch || !S.VisibleTileCount) S.BlockReason = TEXT("FarLayoutUnavailable");
    else if (!bExternalVisible && S.Committed != S.Requested) S.BlockReason = TEXT("FarQualityMismatch");
    else if (bStrict && (!bValidCameraChunk || !InNearFootprint(CameraChunk - S.NearCenter, S.RequestedNearRd))) S.BlockReason = TEXT("CameraOutsideNearCoverage");
    else if (bStrict && !FIntRect(S.LayoutCenter - FIntPoint(S.Committed.Radius),
        S.LayoutCenter + FIntPoint(S.Committed.Radius)).Contains(CameraChunk)) S.BlockReason = TEXT("CameraOutsideLayout");
    else if (bExternalVisible && bStrict) S.BlockReason = ExternalLodCaptureCoverageBlock(S);
    LodContract->Observe(MoveTemp(S), Now);
#endif
}

bool ABridgeViewer::ApplyLodContractRequest(BridgeWire::FReader Reader, int32 Size)
{
    if (Size != BridgeWire::LodContractRequestBytes) return false;
#if PLATFORM_WINDOWS || PLATFORM_MAC
    FLodContractRequest Request;
    Request.WorldEpoch = Reader.U32();
    Request.Policy = static_cast<ELodExecutionPolicy>(Reader.Byte());
    Request.NearRd = Reader.Byte();
    Request.Quality = {Reader.U16(), Reader.U16(), Reader.Byte()};
    Request.Sources = Reader.Byte();
    const auto& Quality = Request.Quality;
    if (!Request.WorldEpoch || Request.Policy > ELodExecutionPolicy::StrictCaptureMode || Request.NearRd < 2
        || Request.NearRd > BridgeWire::MaxViewDistance || Quality.Radius != MinecraftVoxelClipmap::NormalizeRadius(Quality.Radius)
        || Quality.Density < 50 || Quality.Density > 200 || (Quality.MaxVoxel != 4 && Quality.MaxVoxel != 8 && Quality.MaxVoxel != 16)
        || (Request.Sources & ~15u) || (Request.Sources & 3) == 3 || ((Request.Sources >> 2) & 3) == 3) return false;
    if (LodContract) LodContract->SetRequest(Request, OfflineTerrain.Epoch());
#endif
    return true;
}

bool ABridgeViewer::ApplyLodClientNearState(BridgeWire::FReader Reader, int32 Size)
{
    if (Size != BridgeWire::LodClientNearStateBytes) return false;
#if PLATFORM_WINDOWS || PLATFORM_MAC
    FLodClientNearState State;
    State.WorldEpoch = Reader.U32();
    State.EffectiveRd = Reader.Byte();
    State.ClientOptionRd = Reader.Byte();
    State.ServerRd = Reader.Byte();
    State.Reasons = Reader.Byte();
    State.SyncedColumns = Reader.U16();
    State.Center.X = Reader.I32();
    State.Center.Y = Reader.I32();
    constexpr int32 MaxNearEdge = 2 * BridgeWire::MaxViewDistance + 1;
    constexpr int32 MaxNearColumns = MaxNearEdge * MaxNearEdge;
    if (!State.WorldEpoch || State.EffectiveRd < 2 || State.EffectiveRd > BridgeWire::MaxViewDistance
        || State.ClientOptionRd < 2 || (State.Reasons & ~15u) || State.SyncedColumns > MaxNearColumns
        || FMath::Abs(int64(State.Center.X)) > 2000000 || FMath::Abs(int64(State.Center.Y)) > 2000000) return false;
    if (LodContract) LodContract->SetNearState(State, OfflineTerrain.Epoch());
#endif
    return true;
}

bool ABridgeViewer::ApplyClipmapBlockTextures(BridgeWire::FReader Reader, int32 Size)
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    if (!ClipmapTextures.ParsePacket(Reader, Size)) return false;
    bClipmapRing0Pushed = false;
    bExternalClipmapRing0Pushed = false;
    UE_LOG(LogTemp, Display, TEXT("Received Clipmap block texture map: entries=%d atlas=%dx%d rev=%u"),
        ClipmapTextures.GetEntryCount(), ClipmapTextures.GetAtlasWidth(), ClipmapTextures.GetAtlasHeight(),
        ClipmapTextures.GetRevision());
    return true;
#else
    return true;
#endif
}

bool ABridgeViewer::ApplyClipmapMaterialReply(BridgeWire::FReader Reader, int32 Size)
{
    BridgeWire::FClipmapMaterialReply Reply;
    if (!BridgeWire::DecodeClipmapMaterialReply(Reader, Size, Reply)) return false;
#if PLATFORM_WINDOWS || PLATFORM_MAC
    using namespace MinecraftAnvil;
    if (Reply.WorldSerial != SceneState.Serial() || OfflineTerrain.Epoch() != SceneState.Serial() || Height == 0) return true;
    if (Reply.RequestId == 0)
    {
        if (!Reply.Blocks.IsEmpty() || Reply.Biomes.IsEmpty()) return false;
        for (const auto& Biome : Reply.Biomes)
            if (Biome.Status != 1) return false;
        bReceivedClipmapMaterialPush = true;
    }
    else
    {
        const auto* Sent = ClipmapMaterialInFlight.Find(Reply.RequestId);
        if (!Sent || !DynamicClipmapMaterials) return true;
        const auto Matches = [](const TArray<FString>& Keys, const auto& Entries)
        {
            if (Keys.Num() != Entries.Num()) return false;
            TSet<FString> Remaining(Keys);
            for (const auto& Entry : Entries)
                if (Remaining.Remove(Entry.Key) != 1 || Entry.Status > 1) return false;
            return true;
        };
        if (!Matches(Sent->Blocks, Reply.Blocks) || !Matches(Sent->Biomes, Reply.Biomes)) return false;
        for (const auto& Block : Reply.Blocks)
            if (Block.TintKind > uint8(ETint::Water) || (Block.Flags & ~31u)) return false;
        ClipmapMaterialInFlight.Remove(Reply.RequestId);
    }

    TArray<FDynamicMaterialRegistry::FBlockUpdate> Blocks;
    TArray<FDynamicMaterialRegistry::FBiomeUpdate> Biomes;
    Blocks.Reserve(Reply.Blocks.Num());
    Biomes.Reserve(Reply.Biomes.Num());
    for (auto& Block : Reply.Blocks)
    {
        if (Block.Status == 0)
        {
            Blocks.Add({MoveTemp(Block.Key), {}});
            continue;
        }
        constexpr float Unit = 1.0f / 255.0f;
        FBlockMaterial Material;
        Material.LinearRGBA = FLinearColor(Block.Color.R * Unit, Block.Color.G * Unit, Block.Color.B * Unit, Block.Color.A * Unit);
        Material.Roughness = Block.Roughness * Unit;
        Material.Emissive = Block.Emissive * Unit;
        Material.Tint = ETint(Block.TintKind);
        Material.bIsWater = (Block.Flags & 1) != 0;
        Material.bIsOpaque = (Block.Flags & 2) != 0;
        Material.bIsAir = (Block.Flags & 4) != 0;
        Material.bIsFineDetail = (Block.Flags & 8) != 0;
        Material.bVegetation = (Block.Flags & 16) != 0;
        Blocks.Add({MoveTemp(Block.Key), Material});
    }
    for (auto& Biome : Reply.Biomes)
    {
        if (Biome.Status == 0)
        {
            Biomes.Add({MoveTemp(Biome.Key), {}});
            continue;
        }
        const FBiomeColors Colors{FLinearColor::FromSRGBColor(Biome.Grass),
            FLinearColor::FromSRGBColor(Biome.Foliage), FLinearColor::FromSRGBColor(Biome.Water)};
        if (DynamicClipmapMaterials) Biomes.Add({MoveTemp(Biome.Key), Colors});
        else InitialClipmapBiomes.Add(Biome.Key, Colors);
    }
    if (DynamicClipmapMaterials) DynamicClipmapMaterials->ApplyReply(Blocks, Biomes);
#endif
    return true;
}

void ABridgeViewer::UpdateClipmapMaterialTextures()
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    if (!ClipmapTextures.HasEntries() || !AtlasAssets.Read(0).IsComplete()) return;
    UTexture2D* Atlas = AtlasAssets.Texture(0);
    if (!Atlas || (SampledClipmapTextureAtlas.Get() == Atlas && SampledClipmapTextureRevision == ClipmapTextures.GetRevision())) return;
    const FTexturePlatformData* Data = Atlas->GetPlatformData();
    if (!Data || Data->PixelFormat != PF_B8G8R8A8 || Data->Mips.IsEmpty()) return;
    const FTexture2DMipMap& Mip = Data->Mips[0];
    if (Mip.SizeX != ClipmapTextures.GetAtlasWidth() || Mip.SizeY != ClipmapTextures.GetAtlasHeight()
        || Mip.BulkData.GetBulkDataSize() < int64(Mip.SizeX) * Mip.SizeY * int64(sizeof(FColor))) return;
    const auto* Pixels = static_cast<const FColor*>(Mip.BulkData.LockReadOnly());
    if (!Pixels) return;

    TSet<FString> Keys;
    TMap<FString, FLinearColor> UntintedTopColors;
    for (const auto& Entry : ClipmapTextures.GetEntries())
    {
        const FAnsiStringView KeyView = ClipmapTextures.GetEntryKey(Entry);
        if (!Entry.Top.IsValid() || !Entry.Side.IsValid() || !Entry.Bottom.IsValid()
            || MinecraftAnvil::FindCanonicalBlockVisualIndex(KeyView) != INDEX_NONE) continue;
        FString Key(KeyView.Len(), KeyView.GetData());
        if ((Entry.TintFaceMask & FBridgeClipmapTextureRegistry::LutTintTop) != 0)
        {
            FLinearColor Sum(0, 0, 0, 0);
            for (int32 Y = Entry.Top.Y; Y < Entry.Top.Y + Entry.Top.H; ++Y)
                for (int32 X = Entry.Top.X; X < Entry.Top.X + Entry.Top.W; ++X)
                {
                    const FLinearColor Texel = FLinearColor::FromSRGBColor(Pixels[int64(Y) * Mip.SizeX + X]);
                    Sum += FLinearColor(Texel.R * Texel.A, Texel.G * Texel.A, Texel.B * Texel.A, Texel.A);
                }
            if (Sum.A > 0.0f) UntintedTopColors.Add(Key, Sum / Sum.A);
        }
        Keys.Add(MoveTemp(Key));
    }
    Mip.BulkData.Unlock();
    DynamicClipmapMaterials->SetTextureKeys(MoveTemp(Keys), MoveTemp(UntintedTopColors));
    SampledClipmapTextureAtlas = Atlas;
    SampledClipmapTextureRevision = ClipmapTextures.GetRevision();
#endif
}

void ABridgeViewer::RebuildClipmapRing0AtlasIfReady()
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    if (!ClipmapTextures.HasEntries() || !AtlasAssets.Read(0).IsComplete() || !AtlasAssets.Texture(0)) return;
    UTexture2D* VoxelAtlas = AtlasAssets.Texture(0);
    const uint32 MaterialRevision = DynamicClipmapMaterials ? DynamicClipmapMaterials->GetVisualRevision() : 0;
    if (BuiltClipmapTextureRevision == ClipmapTextures.GetRevision() && BuiltClipmapTextureAtlas.Get() == VoxelAtlas
        && BuiltClipmapMaterialRevision == MaterialRevision
        && ClipmapRing0AtlasArray.IsValid())
    {
        return;
    }
    TStrongObjectPtr<UTexture2DArray> Array;
    TArray<FClipmapRing0FaceLutEntry> Entries;

    const bool bBuilt = ClipmapTextures.BuildAtlasArray(
        VoxelAtlas,
        [this](FAnsiStringView Key)
        {
            const int32 Index = MinecraftAnvil::FindCanonicalBlockVisualIndex(Key);
            return Index != INDEX_NONE || !DynamicClipmapMaterials ? Index
                : DynamicClipmapMaterials->FindVisualIndex(FString(Key.Len(), Key.GetData()));
        },
        MinecraftAnvil::MaxCanonicalBlockVisuals,
        Ring0Pool,
        Array,
        Entries);
    if (bBuilt && Array.IsValid())
    {
        ClipmapRing0AtlasArray = MoveTemp(Array);
        ClipmapRing0FaceLut = MoveTemp(Entries);
        BuiltClipmapTextureRevision = ClipmapTextures.GetRevision();
        BuiltClipmapMaterialRevision = MaterialRevision;
        BuiltClipmapTextureAtlas = VoxelAtlas;
        bClipmapRing0Pushed = false;
        bExternalClipmapRing0Pushed = false;
        // Existing external draws can have been pushed earlier this tick. Never expose new
        // slice contents through the previous face table, even when the offline path returns early.
        PushRing0Atlas(ExternalClipmap.Get(), bExternalClipmapRing0Pushed);
        PushRing0Atlas(OfflineTerrain.Actor(), bClipmapRing0Pushed);
    }
#endif
}

void ABridgeViewer::PushRing0Atlas(AVoxelClipmapActor* Actor, bool& bPushed)
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    if (!Actor || !ClipmapRing0AtlasArray || ClipmapRing0FaceLut.IsEmpty()) return;
    TArray<MinecraftVoxelClipmap::FClipmapRing0FaceLutGpu> GpuLut;
    GpuLut.SetNumUninitialized(ClipmapRing0FaceLut.Num());
    for (int32 I = 0; I < ClipmapRing0FaceLut.Num(); ++I)
    {
        const FClipmapRing0FaceLutEntry& Src = ClipmapRing0FaceLut[I];
        GpuLut[I] = {
            uint32(Src.TopSlice) | (uint32(Src.SideSlice) << 16u),
            uint32(Src.BottomSlice) | (uint32(Src.OverlaySlice) << 16u),
            Src.TintAndFlags,
            Src.FallbackLinearRGB8
        };
    }
    Actor->SetRing0TextureAtlas(ClipmapRing0AtlasArray.Get(), GpuLut, Ring0Pool.SourceRects.Get());
    bPushed = true;
#endif
}

void ABridgeViewer::PushClipmapRuntimeState(bool bForceRing0Push, AVoxelClipmapActor* ExternalActor)
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    AVoxelClipmapActor* Actor = ExternalActor ? ExternalActor : OfflineTerrain.Actor();
    if (!Actor) return;
    Actor->SetWaterbedLighting(TerrainMaterials.IsValidIndex(McTerrain::Solid) ? TerrainMaterials[McTerrain::Solid].Get() : nullptr);
    const IConsoleManager& CVars = IConsoleManager::Get();
    static const auto* LightingEnabled = CVars.FindTConsoleVariableDataInt(TEXT("mcue.LightingLod.Enabled"));
    static const auto* LightingFill = CVars.FindTConsoleVariableDataInt(TEXT("mcue.LightingLod.Fill"));
    static const auto* LightingEnergy = CVars.FindTConsoleVariableDataFloat(TEXT("mcue.LightingLod.Energy"));
    // Read the same inputs as BindTerrainMaterials. TickOfflineClipmap runs
    // before LightingLod::BeginFrame, so the previous frame's flag can be stale here.
    const float BlockLightEnergy = Environment && LightingLod && LightingEnabled && LightingFill && LightingEnergy
        && LightingEnabled->GetValueOnGameThread() != 0 && LightingFill->GetValueOnGameThread() != 0
        ? FMath::Max(0.0f, LightingEnergy->GetValueOnGameThread()) * BridgeQuality::BlockLightScale() : 0.0f;
    Actor->SetNightLighting(BlockLightEnergy,
        Environment ? ClipmapMoonIlluminance : FLinearColor(0, 0, 0, 0),
        Environment ? ClipmapMoonDirection : FLinearColor(0, 0, 1, 0));
    const FOfflineOptions& Options = GetOfflineOptions();
    const FString& LayoutDimension = !ExternalActor && Options.IsManual() && !Options.ManualDimension.IsEmpty()
        ? Options.ManualDimension : OfflineTerrain.DimensionId();
    if (Environment && Environment->Dimension == BridgeWire::EDimension::End && EndKeyLight && EndKeyLight->IsVisible()
        && (LayoutDimension.IsEmpty() || LayoutDimension == TEXT("minecraft:the_end")))
    {
        const auto EndKey = FBridgeEndShellLod::ReadKeyLighting(*EndKeyLight);
        Actor->SetEndKeyLighting(EndKey.DirectionAndIlluminance, EndKey.Color);
    }
    else
    {
        Actor->SetEndKeyLighting(FLinearColor(0, 0, 1, 0), FLinearColor::Black);
    }
    if (WaterSim)
    {
        const float Ready = WaterSim->IsReady() ? 1.0f : 0.0f;
        const float Wind = AtmosphereBus.WindStrength;
        const float P2 = FBridgeWaterOptics::IsEnabled() ? 1.0f : 0.0f;
        const float ReflectionHaze = TerrainFog && TerrainFog->IsVisible()
            ? FMath::Min(1.0f, BridgeQuality::FogDensityScale()) : 0.0f;
        FBridgeWaterBoundaryTint* BoundaryTint = WaterOptics ? &WaterOptics->GetBoundaryTint() : nullptr;
        if (BoundaryTint && CameraPose.Frames() > 0)
        {
            const FIntPoint Origin((FMath::FloorToInt32(CameraPose.Position().X) >> 4) * 16,
                (FMath::FloorToInt32(CameraPose.Position().Z) >> 4) * 16);
            BoundaryTint->Update(OfflineTerrain.SectionMasks(), OfflineTerrain.Revision(), Origin, MinY);
        }
        Actor->SetWaterSimulationTextures(
            WaterSim->GetDerivativesTexture(), WaterSim->GetSlopeMomentsTexture(),
            Ready, Wind, P2, ReflectionHaze, WeatherSim.Climate.LocalRain() * AtmosphereBus.PrecipitationWeight, BridgeQuality::WaterOpticalScale(),
            TerrainMaterials.IsValidIndex(McTerrain::Water) ? TerrainMaterials[McTerrain::Water].Get() : nullptr,
            BoundaryTint ? BoundaryTint->GetTexture() : nullptr,
            BoundaryTint ? BoundaryTint->GetInfo() : FLinearColor::Transparent,
            BoundaryTint ? BoundaryTint->GetBounds() : FLinearColor::Transparent);
    }
    bool& bAtlasPushed = ExternalActor ? bExternalClipmapRing0Pushed : bClipmapRing0Pushed;
    if (bForceRing0Push || !bAtlasPushed) PushRing0Atlas(Actor, bAtlasPushed);
    Actor->SetAllLodTextures(CVarClipmapAllLodTextures.GetValueOnGameThread() != 0);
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
#if PLATFORM_WINDOWS || PLATFORM_MAC
    if (const AVoxelClipmapActor* Actor = OfflineTerrain.Actor(); Actor && !Actor->IsHidden())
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
#if PLATFORM_WINDOWS || PLATFORM_MAC
    const uint8 Flags = Reader.Byte();
    FOfflineSettings Settings{Flags & 1, (Flags >> 1) & 1, Reader.U16(), Reader.Byte(), Reader.Byte(),
        Reader.U16(), Reader.Byte(), (Flags >> 2) & 1};
    FOfflineSettings Validated = Settings;
    Validated.Normalize();
    if ((Flags & ~7u) != 0 || Validated != Settings) return false;
    RuntimeSettings().SetFromBridge(Validated, !bReceivedClipmapSettings);
    bReceivedClipmapSettings = true;
#endif
    return true;
}

bool ABridgeViewer::ApplyDirtyChunkBatch(BridgeWire::FReader Reader, int32 Size)
{
    BridgeWire::FDirtyChunkBatch Batch;
    if (!BridgeWire::DecodeDirtyChunkBatch(Reader, Size, Batch)) return false;
#if PLATFORM_WINDOWS || PLATFORM_MAC
    const FOfflineOptions& Options = GetOfflineOptions();
    if (!Batch.Matches(OfflineTerrain.Epoch(), OfflineTerrain.DimensionId()) || OfflineTerrain.SaveDirectory().IsEmpty()
        || (!Options.ManualDimension.IsEmpty() && Options.ManualDimension != OfflineTerrain.DimensionId()))
    {
        UE_LOG(LogTemp, Display, TEXT("DirtyChunkBatch discarded: epoch=%u dimension=%s active_epoch=%u active_dimension=%s"),
            Batch.WorldEpoch, *Batch.DimensionId, OfflineTerrain.Epoch(), *OfflineTerrain.DimensionId());
        return true;
    }
    UE_LOG(LogTemp, Display, TEXT("DirtyChunkBatch received: epoch=%u dimension=%s columns=%d first=(%d,%d)"),
        Batch.WorldEpoch, *Batch.DimensionId, Batch.Chunks.Num(), Batch.Chunks[0].X, Batch.Chunks[0].Y);
    if (AVoxelClipmapActor* Actor = OfflineTerrain.Actor())
    {
        Actor->QueueSavedColumns(Batch.Chunks);
    }
    else
    {
        for (const FIntPoint Chunk : Batch.Chunks) OfflineTerrain.RecordSaved(Chunk);
    }
#endif
    return true;
}

void ABridgeViewer::UnloadOfflineClipmap()
{
    OfflineTerrain.Unload();
}

void ABridgeViewer::ResetOfflineClipmap()
{
    ResetExternalClipmap();
    UnloadOfflineClipmap();
#if PLATFORM_WINDOWS || PLATFORM_MAC
    if (LodContract) LodContract->ResetWorld();
    if (DynamicClipmapMaterials)
    {
        DynamicClipmapMaterials->FlushPersistence();
        MinecraftAnvil::FDynamicMaterialRegistry::SetActive(nullptr);
        DynamicClipmapMaterials.Reset();
    }
    ClipmapMaterialInFlight.Reset();
    InitialClipmapBiomes.Reset();
    SampledClipmapTextureAtlas.Reset();
    ClipmapTextures.Reset();
    ClipmapRing0AtlasArray.Reset();
    ClipmapRing0FaceLut.Reset();
    BuiltClipmapTextureAtlas.Reset();
    bReceivedClipmapMaterialPush = false;
#endif
    OfflineTerrain.ClearWorldData();
#if PLATFORM_WINDOWS || PLATFORM_MAC
    bClipmapRing0Pushed = false;
#endif
    OfflineTerrain.FinishWorldReset();
}

void ABridgeViewer::RefreshOfflineClipmapColumn(FIntPoint Column)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_EvaluateNearColumn);
    const int32 RegionWidth = BridgeQuality::TerrainRegionEdge();
    const FIntVector Base(Column.X, MinY / 16, Column.Y);
    const UMcTerrainRegionComponent* Region = RegionOwner.FindRegion(McTerrain::RegionOf(Base, RegionWidth));
    int32 ReadySlot = INDEX_NONE;
    uint32 SectionMask = 0u;
    if (Region && Region->IsRegistered() && Region->IsVisible() && Region->GetSceneProxy())
    {
        const int32 SectionCount = FMath::Min(Height / 16, 32);
        bool bHasPendingInColumn = false;
        for (int32 LocalY = 0; LocalY < SectionCount; ++LocalY)
        {
            const FIntVector SectionKey(Column.X, Base.Y + LocalY, Column.Y);
            const int32 Slot = McTerrain::SlotOf(SectionKey, Base.Y, RegionWidth);
            if (Region->HasSection(Slot))
            {
                SectionMask |= 1u << LocalY;
                if (ReadySlot == INDEX_NONE) ReadySlot = Slot;
            }
            else if (NearTerrainQueue.HasPending(SectionKey) || NearTerrainQueue.HasDecoding(SectionKey))
            {
                bHasPendingInColumn = true;
            }
        }
        // Once all non-empty sections of a loaded column are committed (none pending/decoding),
        // mask all 32 vertical sections so all-air sections above trees/terrain never leak coarse
        // or Ring-0 LOD geometry over real Minecraft terrain.
        if (SectionMask != 0u && !bHasPendingInColumn && TerrainColumns.Contains(Column))
        {
            SectionMask = 0xFFFFFFFFu;
        }
    }
    OfflineTerrain.SetSectionMask(Column, SectionMask, [Region, ReadySlot, Column]()
    {
        static const bool bTraceMask = FParse::Param(FCommandLine::Get(), TEXT("ClipmapNearMaskTrace"));
        if (bTraceMask) Region->QueueClipmapMaskReadinessAudit(ReadySlot, Column, GFrameCounter);
    });
}

bool ABridgeViewer::HasOfflineEndTerrain() const
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    if (bShowExternalClipmap && GetExternalClipmapStatus().ResidentPages) return true;
    if (const AVoxelClipmapActor* Actor = OfflineTerrain.Actor(); Actor && !Actor->IsHidden())
    {
        const auto Status = Actor->GetStreamingStatus();
        return Status.VisibleTiles || Status.StagedTiles || Status.PendingUploads;
    }
#endif
    return false;
}
