#include "BridgeViewer.h"
#include "Components/PointLightComponent.h"
#include "BridgeSessionPerf.h"
#include "Misc/ScopeExit.h"
#include "BridgeWeatherWriter.h"

#include "BridgeFrameGeneration.h"
#include "BridgeGlassCapture.h"
#include "BridgeGlassMotion.h"
#include "BridgeLodContract.h"
#include "BridgeShotCapture.h"
#include "BridgeShotLodPreflight.h"
#include "BridgeQuality.h"
#include "BridgeViewportClient.h"
#include "BridgeWeatherProbe.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "IPAddress.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreMisc.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "MinecraftWeatherSubsystem.h"
#include "ProceduralMeshComponent.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SocketSubsystem.h"
#include "Sockets.h"
#include "TimerManager.h"
#include "Widgets/SWindow.h"
#if PLATFORM_WINDOWS || PLATFORM_MAC
#include "VoxelClipmapActor.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftBridge, Log, All);

extern ENGINE_API float GAverageMS;

namespace
{
    using namespace BridgeWire;

    TAutoConsoleVariable<int32> HybridLava(TEXT("mcue.Lava.Hybrid"), 1,
        TEXT("Use separate lava surfaces and hybrid lighting. Applies on next bridge connection."));
    TAutoConsoleVariable<int32> CVarNearBridgeOptimizedPipeline(TEXT("r.VoxGlint.NearBridge.OptimizedPipeline"), 1,
        TEXT("Near bridge pipeline: 0 = baseline; 1 = optimized. Applied when a world connects."));


    BridgeSceneTransition::EDimension TransitionDimension(const FString& Dimension)
    {
        using EDimension = BridgeSceneTransition::EDimension;
        if (Dimension.IsEmpty()) return EDimension::Unknown;
        if (Dimension == TEXT("minecraft:overworld")) return EDimension::Overworld;
        if (Dimension == TEXT("minecraft:the_nether")) return EDimension::Nether;
        if (Dimension == TEXT("minecraft:the_end")) return EDimension::End;
        return EDimension::Custom;
    }

    BridgeSceneTransition::ERelation TransitionRelation(const FString& Old, const FString& New)
    {
        using ERelation = BridgeSceneTransition::ERelation;
        if (Old.IsEmpty() || New.IsEmpty()) return ERelation::Unknown;
        // Exact spelling, not filesystem/case identity; never log either value.
        return Old.Equals(New, ESearchCase::CaseSensitive) ? ERelation::Same : ERelation::Different;
    }

#if !UE_BUILD_SHIPPING
    void ObserveSceneTransition(const BridgeSceneTransition::FRecord& Record, bool bCompleted, uint32 ActorId)
    {
        static const bool bEnabled = FParse::Param(FCommandLine::Get(), TEXT("VoxArchSceneTransition"));
        if (bEnabled)
        {
            UE_LOG(LogMinecraftBridge, Display, TEXT("VoxArchSceneTransition actor=%u cause=%u ordinal=%llu connection=%llu oldGeneration=%llu newGeneration=%llu identityKnown=%d completed=%d client=%d payloadBytes=%d oldWorldReceived=%d oldScene=%u oldMinY=%d oldHeight=%d oldDimension=%u oldSaveKnown=%d newWorldReceived=%d newScene=%u newMinY=%d newHeight=%d newDimension=%u newSaveKnown=%d actorScene=%u actorMinY=%d actorHeight=%d actorDimension=%u actorSaveKnown=%d dimensionRelation=%u saveRelation=%u"),
                ActorId, uint32(Record.Cause), static_cast<unsigned long long>(Record.Ordinal), static_cast<unsigned long long>(Record.Connection),
                static_cast<unsigned long long>(Record.OldGeneration), static_cast<unsigned long long>(Record.NewGeneration),
                int32(Record.bIdentityKnown), int32(bCompleted), int32(Record.bClientPresent), Record.WorldPayloadBytes,
                int32(Record.OldLogical.bWorldReceived), Record.OldLogical.Serial, Record.OldLogical.MinY, Record.OldLogical.Height, uint32(Record.OldLogical.Dimension), int32(Record.OldLogical.bSaveKnown),
                int32(Record.NewLogical.bWorldReceived), Record.NewLogical.Serial, Record.NewLogical.MinY, Record.NewLogical.Height, uint32(Record.NewLogical.Dimension), int32(Record.NewLogical.bSaveKnown),
                Record.OldActor.Serial, Record.OldActor.MinY, Record.OldActor.Height, uint32(Record.OldActor.Dimension), int32(Record.OldActor.bSaveKnown), uint32(Record.DimensionRelation), uint32(Record.SaveRelation));
        }
    }
#endif

    bool InRange(int32 Value, int32 Limit)
    {
        return Value >= -Limit && Value <= Limit;
    }


}

// Private host adapter: frame-local; no persistent callbacks, state or raw field views.
class ABridgeViewer::FShotHost final : public IBridgeShotHost
{
public:
    explicit FShotHost(ABridgeViewer& InOwner) : Owner(InOwner) {}

    bool IsTerrainReady() const override
    {
        return Owner.Height > 0 && Owner.Environment.IsSet() && Owner.CameraPose.Frames() > 0
            && !Owner.HudState.IsOpaque() && Owner.SceneState.Ready() == Owner.SceneState.Serial() && Owner.RegionOwner.SectionCount() > 0
            && Owner.GetPendingSectionCount() == 0 && !Owner.NearTerrainQueue.HasJobs();
    }
    bool IsHudReady() const override
    {
        return Owner.HasGpuUi() || (Owner.UiTexture && Owner.UiTexture->GetResource() != nullptr);
    }
    bool HasHand() const override { return Owner.DynamicAssets.ReadSpace(BridgeWire::DynamicHand).LastInstances > 0; }
    bool HasCamera() const override { return Owner.Camera != nullptr; }
    int32 LoadedSectionCount() const override { return Owner.RegionOwner.SectionCount(); }
    int32 PendingSectionCount() const override { return Owner.GetPendingSectionCount(); }
    bool HasVisualEffects() const override { return Owner.bHasVisualEffects; }
    uint64 VisualSequence() const override { return Owner.LastVisualEffectsSequence; }
    bool IsWorldTimed() const override { return Owner.DynamicAssets.ReadSpace(BridgeWire::DynamicWorld).Playback.bTimed; }
    float IndoorMetering() const override { return Owner.ExposureSim.GetIndoorMetering(); }
    FVector2f AutoExposureBounds() const override { return Owner.ExposureSim.GetAutoBoundsEV(); }

    void ResetEnvironmentForPass(float Clock) override
    {
        Owner.RegionalEnvelope = {};
        Owner.LocalClouds.Reset();
        Owner.Cyclone.Reset();
        BridgePresentation::ResetShotEnvironment(Clock, Owner.WeatherSim.Climate, Owner.ExposureSim,
            [this] { if (Owner.WaterSim) Owner.WaterSim->Reset(); },
            [this] { if (Owner.Aurora) Owner.Aurora->Reset(); });
    }

    bool ApplyCamera(const FCameraCommand& Row) override
    {
        FVector ForwardMC, ForwardUE, UpUE;
        BridgeShm::ComputeCameraVectors(float(Row.YawDeg), float(Row.PitchDeg), ForwardMC, ForwardUE, UpUE);
        Owner.CameraPose.ApplyShot(Row.PosMC, ForwardMC,
            [this, &Row]
            {
                if (Owner.ExposureSim.IsTeleport(Row.PosMC))
                {
                    Owner.RequestCameraCut();
                    Owner.CheckExposureTeleport(Row.PosMC);
                }
            },
            [this, &Row, &ForwardUE, &UpUE]
            {
                Owner.Camera->SetActorLocationAndRotation(
                    BridgeWire::ToUnreal(Row.PosMC.X, Row.PosMC.Y, Row.PosMC.Z) * BridgeWire::BlockSize,
                    FRotationMatrix::MakeFromXZ(ForwardUE, UpUE).Rotator());
                UCameraComponent* CameraComponent = Owner.Camera->GetCameraComponent();
                double Aspect = 16.0 / 9.0;
                if (const UBridgeViewportClient* Viewport = Owner.InputViewport.Get())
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
                if (Owner.LocalPlayerView != BridgeWire::ELocalPlayerView::None && Owner.LocalPlayerRoot)
                {
                    const FVector Feet = Row.PosMC + Owner.PlayerEyeOffsetMC;
                    Owner.LocalPlayerRoot->SetRelativeLocation(
                        BridgeWire::ToUnreal(Feet.X, Feet.Y, Feet.Z) * BridgeWire::BlockSize);
                }
            });
        return true;
    }

#if PLATFORM_WINDOWS || PLATFORM_MAC
    FLodPreflight ReadLodPreflight(bool bStrictRequested) const override
    {
        using namespace MinecraftVoxelClipmap;
        if (!Owner.LodContract) return {};
        const FLodContractSnapshot& Snapshot = Owner.LodContract->GetSnapshot();
        FLodPreflight Out;
        Out.bContractExists = true;
        Out.bStrictMode = Snapshot.Policy == ELodExecutionPolicy::StrictCaptureMode;
        Out.bSatisfied = Snapshot.bContractSatisfied;
        Out.WorldEpoch = Snapshot.WorldEpoch;
        if (bStrictRequested || Out.bStrictMode)
        {
            Out.Reason = Owner.LodContract->GetFailureReason();
            Out.bConclusiveFailure = BridgeShotLod::GetConclusivePreflightFlags(Snapshot) != ELodFallbackFlags::None;
        }
        return Out;
    }
    FClipmapStats ReadClipmapStats() const override
    {
        if (const AVoxelClipmapActor* Actor = Owner.OfflineTerrain.Actor())
        {
            const auto Status = Actor->GetStreamingStatus();
            return {Status.VisibleTiles, Status.StagedTiles, Status.PendingUploads};
        }
        return {};
    }
    bool BeginLodCapture(const FString& Name) override { return Owner.LodContract && Owner.LodContract->BeginCapture(Name); }
    TOptional<FString> LodDirectory() const override
    {
        return Owner.LodContract ? TOptional<FString>(Owner.LodContract->GetDirectory()) : TOptional<FString>();
    }
    void EndLodCapture(bool bSucceeded, const FString& Reason) override
    {
        if (Owner.LodContract) Owner.LodContract->EndCapture(bSucceeded, Reason);
    }
    TOptional<FString> LodCaptureFailure() const override
    {
        if (Owner.LodContract && Owner.LodContract->HasCaptureFailure()) return Owner.LodContract->GetFailureReason();
        return {};
    }
    bool FlushLodCapture() override { return !Owner.LodContract || Owner.LodContract->Flush(); }
    TOptional<FString> RecordLodFrameFailure(int32 Frame) override
    {
        if (!Owner.LodContract) return FString(TEXT("Missing LOD telemetry"));
        if (!Owner.LodContract->RecordCapturedFrame(Frame)) return Owner.LodContract->GetFailureReason();
        return {};
    }
#endif
private:
    ABridgeViewer& Owner;
};

ABridgeViewer::ABridgeViewer()
{
    PrimaryActorTick.bCanEverTick = true;
    PrimaryActorTick.TickGroup = TG_PrePhysics;
    RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("TerrainRoot"));
    RootComponent->SetMobility(EComponentMobility::Movable);
    LocalPlayerRoot = CreateDefaultSubobject<USceneComponent>(TEXT("LocalPlayerRoot"));
    LocalPlayerRoot->SetupAttachment(RootComponent);
    LocalPlayerRoot->SetMobility(EComponentMobility::Movable);
    CreateEnvironmentComponents();
}

void ABridgeViewer::BeginPlay()
{
    Super::BeginPlay();
#if PLATFORM_WINDOWS || PLATFORM_MAC
    if (FApp::CanEverRender()) Ring0Pool.Initialize();
#endif
    int32 NearPipeline = 1;
    if (FParse::Value(FCommandLine::Get(), TEXT("NearBridgeOptimizedPipeline="), NearPipeline) &&
        (NearPipeline == 0 || NearPipeline == 1))
    {
        CVarNearBridgeOptimizedPipeline->Set(NearPipeline, ECVF_SetByCommandline);
    }
    if (UMinecraftWeatherSubsystem* Weather = GetWorld()->GetSubsystem<UMinecraftWeatherSubsystem>())
    {
        FBridgeWeatherWriter::Bind(*Weather, *this);
    }
    TerrainMaterialBases.SetNum(McTerrain::LayerCount);
    TerrainMaterialBases[McTerrain::Solid] = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McSolid.M_McSolid"));
    TerrainMaterialBases[McTerrain::Lava] = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McLava.M_McLava"));
    TerrainMaterialBases[McTerrain::Cutout] = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McCutout.M_McCutout"));
    TerrainMaterialBases[McTerrain::CutoutNoShadow] = TerrainMaterialBases[McTerrain::Cutout];
    TerrainMaterialBases[McTerrain::SmallEmitter] = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McSmallEmitter.M_McSmallEmitter"));
    TerrainMaterialBases[McTerrain::Foliage] = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McFoliage.M_McFoliage"));
    TerrainMaterialBases[McTerrain::FoliageInner] = TerrainMaterialBases[McTerrain::Foliage];
    TerrainMaterialBases[McTerrain::Water] = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McWater.M_McWater"));
    TerrainMaterialBases[McTerrain::Translucent] = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McTranslucent.M_McTranslucent"));
    TerrainMaterialBases[McTerrain::Vegetation] = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McVegetation.M_McVegetation"));
    if (TerrainMaterialBases.Contains(nullptr))
    {
        UE_LOG(LogMinecraftBridge, Error, TEXT("Could not load the terrain atlas materials."));
        return;
    }
    const bool bLogMaterials = FParse::Param(FCommandLine::Get(), TEXT("BridgeTrace"));
    for (UMaterialInterface* Material : TerrainMaterialBases)
    {
        UE_CLOG(bLogMaterials, LogMinecraftBridge, Display, TEXT("Preparing terrain shader %s."), *Material->GetName());
        Material->EnsureIsComplete();
    }
    Camera = GetWorld()->SpawnActor<ACameraActor>();
    Camera->GetCameraComponent()->SetConstraintAspectRatio(true);
    Camera->GetCameraComponent()->SetEnableFirstPersonFieldOfView(true);
    Camera->GetCameraComponent()->SetEnableFirstPersonScale(true);
    Camera->GetCameraComponent()->SetFirstPersonScale(0.4f);
    HandRoot = NewObject<USceneComponent>(Camera, TEXT("HandRoot"));
    HandRoot->SetMobility(EComponentMobility::Movable);
    HandRoot->SetupAttachment(Camera->GetCameraComponent());
    HandRoot->RegisterComponent();
    WaterSim = MakeUnique<FBridgeWaterSim>(GetWorld());
    WaterOptics = MakeUnique<FBridgeWaterOptics>(GetWorld());
    LightingLod = MakeUnique<FBridgeLightingLod>();
    RasterGroup.Initialize(GetWorld());
    LavaLighting = MakeUnique<FBridgeLavaLighting>(this);
    LumenTerrain = MakeUnique<FBridgeLumenTerrain>(this);
    if (FBridgeVoxelLighting::Supported()) VoxelLighting = MakeUnique<FBridgeVoxelLighting>(GetWorld()->Scene);
    WaterParticles = MakeUnique<FBridgeWaterParticles>(GetWorld());
    GlassCapture = FBridgeGlassCapture::Create(GetWorld());
    ShotCapture = FBridgeShotCapture::CreateFromCommandLine();
    CaveGlow = MakeUnique<FBridgeCaveGlow>(GetWorld());
    LoadDynamicMaterials();
    ConfigureEnvironment();
    EndShellLod.Emplace(*this);
    InputViewport = Cast<UBridgeViewportClient>(GetWorld()->GetGameViewport());
    if (UBridgeViewportClient* Viewport = InputViewport.Get())
    {
        Viewport->SetViewer(this);
    }
    bTrace = FParse::Param(FCommandLine::Get(), TEXT("BridgeTrace"));
    bTerrainNoAF = FParse::Param(FCommandLine::Get(), TEXT("BridgeTerrainNoAF"));
    bTerrainMip0 = FParse::Param(FCommandLine::Get(), TEXT("BridgeTerrainMip0"));
    if (bTrace)
    {
        CameraTiming.ReserveTraceBuffers();
    }
#if PLATFORM_WINDOWS || PLATFORM_MAC
    LodContract = MakeUnique<FBridgeLodContract>();
    LodPostActorTickHandle = FWorldDelegates::OnWorldPostActorTick.AddWeakLambda(this,
        [this](UWorld* World, ELevelTick, float)
        {
            if (World == GetWorld()) TickLodContract();
        });
#endif
    // BeginPlay can precede the first world tick by many seconds during a cold start.
    // A client connecting then times out and retires its mappings before we can poll.
    // Announce the port once the world is ticking, for managed and replay clients alike.
    GetWorldTimerManager().SetTimerForNextTick(this, &ABridgeViewer::OpenListener);
    FString ProjectVersion;
    if (GConfig)
    {
        GConfig->GetString(TEXT("/Script/EngineSettings.GeneralProjectSettings"), TEXT("ProjectVersion"),
            ProjectVersion, GGameIni);
    }
    UE_LOG(LogMinecraftBridge, Display, TEXT("VoxGlint %s. Minecraft UE bridge protocol %u initialized."),
        *ProjectVersion, BridgeWire::Version);
}

void ABridgeViewer::EndPlay(const EEndPlayReason::Type Reason)
{
    LocalClouds.Reset();
    Cyclone.Reset();
    PerfCapture.CancelIfRunning();
    if (WindowHandoff.IsSingleWindow() && SessionSockets.HasClient())
    {
        DrainCloseOnShutdown();
    }
    Disconnect();
#if PLATFORM_WINDOWS || PLATFORM_MAC
    FWorldDelegates::OnWorldPostActorTick.Remove(LodPostActorTickHandle);
    if (LodContract) LodContract->EndCapture(false, TEXT("RendererStopped"));
    LodContract.Reset();
#endif
    if (UMinecraftWeatherSubsystem* Weather = GetWorld()->GetSubsystem<UMinecraftWeatherSubsystem>();
        Weather)
    {
        FBridgeWeatherWriter::Unbind(*Weather, *this);
    }
    SessionSockets.CloseListener();
    WaterParticles.Reset();
    WaterOptics.Reset();
    RasterGroup.Shutdown();
    LightingLod.Reset();
    LavaLighting.Reset();
    LumenTerrain.Reset();
    VoxelLighting.Reset();
    WaterSim.Reset();
    Aurora.Reset();
    UdsCloud.Reset();
    GlassCapture.Reset();
    ShotCapture.Reset();
    CaveGlow.Reset();
    NetherAtmosphere.Reset();
    EndShellLod.Reset();
    if (Camera)
    {
        Camera->Destroy();
    }
    Super::EndPlay(Reason);
}

void ABridgeViewer::Tick(float DeltaSeconds)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridgeTick);
    ON_SCOPE_EXIT { BridgeSessionPerf::Mark(nullptr); };
    const double FrameStart = FPlatformTime::Seconds();
    BridgeSessionPerf::Mark(TEXT("control"));
    Super::Tick(DeltaSeconds);
    if (InputState.HasFailed())
    {
        Disconnect();
        return;
    }
    if (PendingPerfResult.IsSet() && EnqueueAuxFrame(BridgeWire::EncodePerfCaptureResult(*PendingPerfResult)))
    {
        PendingPerfResult.Reset();
    }
    if (!PendingPerfResult.IsSet())
    {
#if PLATFORM_WINDOWS
        if (PerfCapture.IsCapturing()) PerfCapture.SetExternalLodFrame(GetExternalClipmapStatus());
#endif
        PendingPerfResult = PerfCapture.Tick();
        if (PendingPerfResult.IsSet() && EnqueueAuxFrame(BridgeWire::EncodePerfCaptureResult(*PendingPerfResult)))
        {
            PendingPerfResult.Reset();
        }
    }
    if (APlayerController* Player = GetWorld()->GetFirstPlayerController())
    {
        if (Camera && Player->GetViewTarget() != Camera)
        {
            Player->SetViewTarget(Camera);
        }
    }
    // Slate has already submitted both mouse axes. Flush any unpaired axis and get this batch on the wire before terrain.
    if (UBridgeViewportClient* Viewport = InputViewport.Get())
    {
        Viewport->FlushPendingMouseLook();
    }
    UpdateReportedViewport();
    if (AuxOutbound.HasPartialFrame() && !FlushAuxOutbound())
    {
        Disconnect();
        return;
    }
    if (!AuxOutbound.HasPartialFrame() && !OutboundTail.IsCloseSent() && !FlushInput(true))
    {
        Disconnect();
        return;
    }
    // Photo mode defers the terrain inbox. Only time during which terrain can advance counts toward its deadlines.
    const double TerrainTickAt = FPlatformTime::Seconds();
    NearTerrainQueue.AdvanceEditClock(TerrainTickAt);
    const UBridgeViewportClient* TerrainViewport = InputViewport.Get();
    NearTerrainQueue.SetEditClockPaused(TerrainViewport && TerrainViewport->IsRenderingPhoto());
    BridgeSessionPerf::Mark(TEXT("receive"));
    PollConnection();
    if (const UBridgeViewportClient* Viewport = InputViewport.Get(); Viewport && Viewport->IsRenderingPhoto())
    {
        // Keep the HUD fences and input heartbeat live while the scene is held still.
        BridgeSessionPerf::Mark(TEXT("ui"));
        UploadUi();
        PollGpuUi();
        if (AuxOutbound.HasPartialFrame() && !FlushAuxOutbound())
        {
            Disconnect();
            return;
        }
        if (!AuxOutbound.HasPartialFrame() && !OutboundTail.IsCloseSent())
        {
            if (!FlushInput())
            {
                Disconnect();
                return;
            }
            if (CanStartAuxOutbound() && !FlushAuxOutbound())
            {
                Disconnect();
                return;
            }
        }
        return;
    }
    BridgeSessionPerf::Mark(TEXT("atlas"));
    if (!PollAtlasCache())
    {
        Disconnect();
        return;
    }
    if (!ShotCapture)
    {
        BridgeSessionPerf::Mark(TEXT("limit"));
        UpdateFrameRateLimit();
    }
    BridgeSessionPerf::Mark(TEXT("ui"));
    UploadUi();
    PollGpuUi();
    // A small edit dispatched by this frame's inbox may still be decoding. Give
    // the worker the camera/environment interval, without blocking or running
    // a second harvest. Never defer older work, removals or an atomic group.
    BridgeSessionPerf::Mark(TEXT("nearPlan"));
    const bool bLateHarvest = NearTerrainQueue.ShouldLateHarvest(FrameStart);
    double NearMs = 0.0;
    const auto UploadNear = [&]()
    {
        BridgeSessionPerf::Mark(TEXT("nearUpload"));
        const double NearStart = FPlatformTime::Seconds();
        const bool bSucceeded = UploadPendingSections(FrameStart);
        NearMs = (FPlatformTime::Seconds() - NearStart) * 1000.0;
        BridgeSessionPerf::Mark(TEXT("nearFinish"));
        return bSucceeded;
    };
    if (!bLateHarvest && !UploadNear())
    {
        Disconnect();
        return;
    }
    if (ShotCapture)
    {
        FShotHost Host(*this);
        ShotCapture->PreFrameTick(Host);
    }
    BridgeSessionPerf::Mark(TEXT("camera"));
    PresentCamera(DeltaSeconds);
    const double EnvironmentStart = FPlatformTime::Seconds();
    BridgeSessionPerf::Mark(TEXT("environment"));
    TickEnvironmentEffects(DeltaSeconds);
    const double EnvironmentMs = (FPlatformTime::Seconds() - EnvironmentStart) * 1000.0;
    BridgeSessionPerf::Mark(TEXT("clipmap"));
    TickOfflineClipmap();
    BridgeSessionPerf::Mark(TEXT("status"));
    ReportSceneStatus();
    UpdateHeldLight();
#if !UE_BUILD_SHIPPING
    if (const UMinecraftWeatherSubsystem* Weather = GetWorld()->GetSubsystem<UMinecraftWeatherSubsystem>())
    {
        PollBridgeWeatherProbe(*Weather, {Wetness, TerrainWeatherBinding,
            [this] { return bPlayerGroundedForFootsteps; },
            [this] { return LastTeleportEpoch; },
            [this] { return PlayerFeetMC; },
            [this] { return CameraPose.Position(); },
            [this](const FVector& Position) { return SampleTerrainMoisture(Position); }});
    }
#endif
    BridgeSessionPerf::Mark(TEXT("entities"));
    PresentDynamicMeshes();
    ControlShm.WriteAutomaticLights(Height ? SceneState.Serial() : 0, BridgeQuality::AutomaticLightsEnabled());
    BridgeSessionPerf::Mark(TEXT("emitters"));
    PresentApiLights(DeltaSeconds);
    PresentBeaconBeams();
    if (bLateHarvest && !UploadNear())
    {
        Disconnect();
        return;
    }
    if (LightingLod && LightingLod->BeginFrame(Environment.IsSet(), CameraPose.Frames() > 0, DeltaSeconds))
    {
        NearLighting.RequestReselection();
    }
    BridgeSessionPerf::Mark(TEXT("light"));
    UpdatePointLights();
    TickPointLightFades(DeltaSeconds);
    if (LightingLod) FinishLightingLodFrame(DeltaSeconds);
    bool bWindowVisible = false;
    if (Camera && BridgeQuality::HardwareLighting() && GlassLighting.HasWindowSurfaces())
    {
        const UCameraComponent* View = Camera->GetCameraComponent();
        FTransform Absolute = View->GetComponentTransform();
        Absolute.AddToTranslation(FVector(GetWorld()->OriginLocation));
        bWindowVisible = GlassLighting.WindowInView(Absolute, View->FieldOfView, View->AspectRatio);
    }
    const bool bTraceHits = BridgeQuality::HardwareReflectionsEnabled();
    BridgeQuality::SetReflectionHitLighting(bWindowVisible,
        bTraceHits && (DynamicAssets.HasReflectedEmitters() || NearLighting.HasNearbyFixture()),
        bTraceHits && WaterOptics && WaterOptics->HasWaterGeometry() && UsesWaterUnderside());
    BridgeSessionPerf::Mark(TEXT("glass"));
    UpdateGlassLighting();
    BridgeSessionPerf::Mark(TEXT("raster"));
    UpdateRasterPipeline();
    BridgeSessionPerf::Mark(TEXT("outbound"));
    if (GlassCapture)
    {
        GlassCapture->Tick(Environment.IsSet() && CameraPose.Frames() > 0 && RegionOwner.SectionCount() > 0 &&
            GetPendingSectionCount() == 0 && !NearTerrainQueue.HasJobs(), GlassLighting);
    }
    if (AuxOutbound.HasPartialFrame() && !FlushAuxOutbound())
    {
        Disconnect();
        return;
    }
    if (!AuxOutbound.HasPartialFrame() && !OutboundTail.IsCloseSent())
    {
        if (!FlushInput())
        {
            Disconnect();
            return;
        }
        if (CanStartAuxOutbound() && !FlushAuxOutbound())
        {
            Disconnect();
            return;
        }
    }
    if (PerfCapture.IsCapturing())
    {
        PerfCapture.FrameEnd(SceneState.Serial(), AuthoritativeCamera.GetSequence(), (FPlatformTime::Seconds() - FrameStart) * 1000.0,
            NearMs, EnvironmentMs);
    }
    if (BridgeSessionPerf::Enabled())
    {
        BridgeSessionPerf::LightCounts(NearLighting.ActiveCount(), NearLighting.MergedLavaCount(),
            LightingLod ? LightingLod->ActiveClusterCount() : 0, ApiLights.ActiveCount(),
            int32(HeldLight && HeldLight->IsVisible()), int32(LightningLight && LightningLight->IsVisible()),
            GlassLighting.PlanarGridCount());
        BridgeSessionPerf::State(SceneState.Serial(), IsDrawingTerrain(), IsGameplayInput(), CameraPose.Position(),
            RegionOwner.SectionCount(), GetPendingSectionCount(), AuthoritativeCamera.GetSequence());
    }
    Trace();
}

void ABridgeViewer::OpenListener()
{
    const FString ReadyFile = FPlatformMisc::GetEnvironmentVariable(TEXT("MCUE_READY_FILE"));
    const bool bManaged = !ReadyFile.IsEmpty();
    int32 WorldPort = BridgeWire::Port;
    FParse::Value(FCommandLine::Get(), TEXT("BridgePort="), WorldPort);
    if (!bManaged && (WorldPort < 1 || WorldPort > 65535))
    {
        UE_LOG(LogMinecraftBridge, Error, TEXT("BridgePort must be in the range 1 to 65535."));
        return;
    }
    WorldPort = bManaged ? 0 : WorldPort;
    const bool bListening = SessionSockets.OpenLoopback(WorldPort, TEXT("Minecraft Bridge"), [WorldPort](int32 SocketError)
    {
        UE_LOG(LogMinecraftBridge, Error, TEXT("Could not listen on 127.0.0.1:%d (socket error %d)."),
            WorldPort, SocketError);
    });
    if (!bListening)
    {
        if (bManaged)
        {
            FPlatformMisc::RequestExit(false, TEXT("MinecraftUEViewer.ListenerOpenFailed"));
        }
        return;
    }
    if (bManaged)
    {
        const TSharedRef<FInternetAddr> Address = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->CreateInternetAddr();
        SessionSockets.GetListenerAddress(*Address);
        WorldPort = Address->GetPort();
        const FString Ready = FString::Printf(TEXT("%u %u %d\n"), FPlatformProcess::GetCurrentProcessId(),
            BridgeWire::Version, WorldPort);
        const FString Pending = ReadyFile + TEXT(".tmp");
        if (!FFileHelper::SaveStringToFile(Ready, *Pending, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)
            || !IFileManager::Get().Move(*ReadyFile, *Pending, false, false, false, true))
        {
            FPlatformMisc::RequestExit(false, TEXT("MinecraftUEViewer.ReadyFileWriteFailed"));
            return;
        }
    }
    UE_LOG(LogMinecraftBridge, Display, TEXT("Waiting for Minecraft on 127.0.0.1:%d (one bidirectional TCP channel)."), WorldPort);
}

void ABridgeViewer::PollConnection()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_PollConnection);
    if (SessionSockets.TryAccept())
    {
        SceneTransitionLedger.StartConnection();
        if (!SessionSockets.SetNonBlocking())
        {
            Disconnect();
            return;
        }
        SessionSockets.SetNoDelay();
        Session.ConnectedAt(FPlatformTime::Seconds());
        UE_LOG(LogMinecraftBridge, Display, TEXT("Minecraft bridge connected."));
    }
    if (SessionSockets.HasClient() && Session.CanReadSocket() && !ReadFrames())
    {
        Disconnect();
    }
    if (SessionSockets.HasClient() && !Session.IsReady() && Session.HandshakeTimedOut(FPlatformTime::Seconds()))
    {
        UE_CLOG(!Session.IsRejected(), LogMinecraftBridge, Warning, TEXT("Minecraft session handshake timed out."));
        Disconnect();
    }
}

bool ABridgeViewer::ReadFrames()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftReceiveFrames);
    using BridgeWire::EMessage;
    UBridgeViewportClient* Viewport = InputViewport.Get();
    if ((!Viewport || !Viewport->IsRenderingPhoto()) && !ReplayPhotoFrames())
    {
        return false;
    }
    uint8 Scratch[BridgeSession::FSessionState::ReadChunkBytes];
    // Keep draining the control/UI/terrain socket so terrain backlog cannot stall UI or input availability.
    for (int32 Read = 0; Read < BridgeSession::FSessionState::MaxReadCalls &&
        SessionSockets.Wait(ESocketWaitConditions::WaitForRead, FTimespan::Zero()); ++Read)
    {
        int32 Received = 0;
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_ReceiveSocketBytes);
            if (!SessionSockets.Recv(Scratch, sizeof(Scratch), Received) || Received <= 0)
            {
                return false;
            }
        }
        if (Session.IsRejected()) continue;
        if (!Session.Append(Scratch, Received,
            [Viewport](uint8 Message, bool bDeferredWouldOverflow)
            {
                using BridgeSession::EPhotoAction;
                if (Viewport && Viewport->IsRenderingPhoto())
                {
                    const EMessage Type = static_cast<EMessage>(Message);
                    if (Type != EMessage::Ui && Type != EMessage::GpuUi && Type != EMessage::InputAvailability &&
                        Type != EMessage::PerfCaptureControl)
                    {
                        // Atlas reloads and world changes expect immediate replies or change the scene identity.
                        if (Type == EMessage::World || Type == EMessage::Close || Type == EMessage::RuntimePresentation ||
                            Type == EMessage::AtlasSpriteBounds || Type == EMessage::AtlasReference ||
                            Type == EMessage::AtlasUse || Type == EMessage::AtlasRows || Type == EMessage::ClipmapBlockTextures ||
                            bDeferredWouldOverflow)
                        {
                            return EPhotoAction::CancelAndReplay;
                        }
                        return EPhotoAction::Defer;
                    }
                }
                return EPhotoAction::Apply;
            },
            [this, Viewport]()
            {
                Viewport->CancelPhoto(TEXT("Minecraft scene changed"));
                return ReplayPhotoFrames();
            },
            [this](const uint8* Data, int32 Size) { return ApplyFrame(Data, Size); },
            [](uint32 Size) { UE_LOG(LogMinecraftBridge, Warning, TEXT("Rejected invalid bridge frame length %u."), Size); },
            [](uint8 Type) { UE_LOG(LogMinecraftBridge, Warning, TEXT("Rejected bridge message type %u."), uint32(Type)); }))
        {
            return false;
        }
        // Original loop returns after applying a version rejection but remains
        // in drain mode on subsequent calls until peer close.
        if (Session.IsRejected()) return true;
    }
    return true;
}

bool ABridgeViewer::ReplayPhotoFrames()
{
    return Session.Replay(
        [this](const uint8* Data, int32 Size) { return ApplyFrame(Data, Size); },
        [](uint8 Type) { UE_LOG(LogMinecraftBridge, Warning, TEXT("Rejected deferred bridge message type %u."), uint32(Type)); });
}

bool ABridgeViewer::ApplyFrame(const uint8* Data, int32 Size)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_ApplyWireFrame);
    const auto Type = static_cast<BridgeWire::EMessage>(Data[0]);
    BridgeWire::FReader Reader{Data + 1};
    --Size;
    if (!Session.IsReady())
    {
        return Session.IsResetReceived()
            ? Type == BridgeWire::EMessage::ControlShm && ApplyControlShm(Reader, Size)
            : Type == BridgeWire::EMessage::Reset && ApplyReset(Reader, Size);
    }
    static_assert(uint8(BridgeWire::EMessage::TerrainHeightBegin) == McPomHeight::BeginKind &&
        uint8(BridgeWire::EMessage::TerrainHeightRows) == McPomHeight::RowsKind &&
        uint8(BridgeWire::EMessage::TerrainHeightCommit) == McPomHeight::CommitKind &&
        uint8(BridgeWire::EMessage::TerrainHeightAbort) == McPomHeight::AbortKind);
    switch (Type)
    {
        case BridgeWire::EMessage::TerrainHeightBegin:
        case BridgeWire::EMessage::TerrainHeightRows:
        case BridgeWire::EMessage::TerrainHeightCommit:
        case BridgeWire::EMessage::TerrainHeightAbort:
            TerrainPom.Receive(Data[0], Data + 1, Size, SceneState.Serial());
            return true;
        case BridgeWire::EMessage::TerrainShm: return ApplyTerrainShm(Reader, Size);
        case BridgeWire::EMessage::TerrainEditBatch: return ApplyTerrainEditBatch(Reader, Size);
        case BridgeWire::EMessage::DropChunk: return ApplyDrop(Reader, Size);
        case BridgeWire::EMessage::AtlasRows: return ApplyAtlasRows(BridgeWire::ETerrainAtlas::Albedo, Reader, Size);
        case BridgeWire::EMessage::NormalAtlasRows: return ApplyAtlasRows(BridgeWire::ETerrainAtlas::Normal, Reader, Size);
        case BridgeWire::EMessage::PbrAtlasRows: return ApplyAtlasRows(BridgeWire::ETerrainAtlas::Pbr, Reader, Size);
        case BridgeWire::EMessage::AtlasSpriteBounds: return ApplyAtlasSpriteBounds(Reader, Size);
        case BridgeWire::EMessage::AtlasReference: return ApplyAtlasReference(Reader, Size);
        case BridgeWire::EMessage::AtlasUse: return ApplyAtlasUse(Reader, Size);
        case BridgeWire::EMessage::AtlasPatch: return ApplyAtlasPatch(Reader, Size);
        case BridgeWire::EMessage::EnvironmentState: return ApplyEnvironmentState(Reader, Size);
        case BridgeWire::EMessage::ChunkWaterGrid: return ApplyChunkWaterGrid(Reader, Size);
        case BridgeWire::EMessage::ChunkWaterHabitat: return ApplyChunkWaterHabitat(Reader, Size);
        case BridgeWire::EMessage::WaterBodies: return WaterInteractions.ReceiveBodies(Reader, Size, DynamicCapabilities, SceneState.Serial());
        case BridgeWire::EMessage::ChunkWaterBubbles: return ApplyChunkWaterBubbles(Reader, Size);
        case BridgeWire::EMessage::SectionGlass: return ApplySectionGlass(Reader, Size);
        case BridgeWire::EMessage::ChunkPrecipitation: return ApplyChunkPrecipitation(Reader, Size);
        case BridgeWire::EMessage::LightningStrike: return ApplyLightningStrike(Reader, Size);
        case BridgeWire::EMessage::InputAvailability: return ApplyInputAvailability(Reader, Size);
        case BridgeWire::EMessage::Ui: return ApplyUi(Reader, Size);
        case BridgeWire::EMessage::GpuUi: return ApplyGpuUi(Reader, Size);
        case BridgeWire::EMessage::World: return ApplyWorld(Reader, Size);
        case BridgeWire::EMessage::SceneReady: return ApplySceneReady(Reader, Size);
        case BridgeWire::EMessage::Window: return ApplyWindow(Reader, Size);
        case BridgeWire::EMessage::WindowMode: return ApplyWindowMode(Reader, Size);
        case BridgeWire::EMessage::RuntimePresentation: return ApplyRuntimePresentation(Reader, Size);
        case BridgeWire::EMessage::VideoSettings: return ApplyVideoSettings(Reader, Size);
        case BridgeWire::EMessage::ClipmapSettings: return ApplyClipmapSettings(Reader, Size);
        case BridgeWire::EMessage::ClipmapBlockTextures: return ApplyClipmapBlockTextures(Reader, Size);
        case BridgeWire::EMessage::LodContractRequest: return ApplyLodContractRequest(Reader, Size);
        case BridgeWire::EMessage::LodClientNearState: return ApplyLodClientNearState(Reader, Size);
        case BridgeWire::EMessage::DirtyChunkBatch: return ApplyDirtyChunkBatch(Reader, Size);
        case BridgeWire::EMessage::ClipmapMaterialReply: return ApplyClipmapMaterialReply(Reader, Size);
        case BridgeWire::EMessage::ApiLights: return ApplyApiLights(Reader, Size);
        case BridgeWire::EMessage::PerfCaptureControl:
        {
            BridgeWire::FPerfCaptureControl Control;
            if (!BridgeWire::DecodePerfCaptureControl(Reader, Size, Control)) return false;
            const UBridgeViewportClient* Viewport = InputViewport.Get();
            if (const auto Reply = PerfCapture.Handle(Control, Viewport && Viewport->IsRenderingPhoto(), Session.GetNonce());
                Reply.IsSet() && !EnqueueAuxFrame(BridgeWire::EncodePerfCaptureResult(*Reply)))
            {
                if (!PendingPerfResult.IsSet()) PendingPerfResult = *Reply;
            }
            return true;
        }
        case BridgeWire::EMessage::VisualEffectsShm: return ApplyVisualEffectsShm(Reader, Size);
        case BridgeWire::EMessage::ExternalLodShm: return ApplyExternalLodShm(Reader, Size);
        case BridgeWire::EMessage::CrackAtlas: return ApplyCrackAtlas(Reader, Size);
        case BridgeWire::EMessage::CrackUpdate: return ApplyCrackUpdate(Reader, Size);
        case BridgeWire::EMessage::DynamicTextureRows: return ApplyDynamicTextureRows(Reader, Size);
        case BridgeWire::EMessage::DynamicTextureEvict: return ApplyDynamicTextureEvict(Reader, Size);
        case BridgeWire::EMessage::DynamicMesh: return ApplyDynamicMesh(Reader, Size);
        case BridgeWire::EMessage::InstanceBatch: return ApplyInstanceBatch(Reader, Size);
        case BridgeWire::EMessage::BeaconBeam: return ApplyBeaconBeam(Reader, Size);
        case BridgeWire::EMessage::Close:
            if (Size != 0) return false;
            if (WindowHandoff.IsSingleWindow()) RequestEngineExit(TEXT("Minecraft quit"));
            return true;
        default: return false;
    }
}

bool ABridgeViewer::ApplyReset(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    uint32 PeerVersion = 0;
    const auto Result = Session.ApplyReset(Size, [&Reader]() { return Reader.U32(); }, PeerVersion);
    if (Result == BridgeSession::EResetResult::Invalid) return false;
    if (Result == BridgeSession::EResetResult::VersionMismatch)
    {
        UE_LOG(LogMinecraftBridge, Error, TEXT("Minecraft bridge protocol mismatch: Fabric=%u, renderer=%u."),
            PeerVersion, Version);
        EncodeSessionReply();
    }
    return true;
}

void ABridgeViewer::EncodeSessionReply()
{
    Session.EncodeReply();
}

bool ABridgeViewer::FlushSessionReply()
{
    return Session.FlushReply([this](const uint8* Bytes, int32 Size)
    {
        int32 Sent = 0;
        const bool bSuccess = SendClient(Bytes, Size, Sent);
        return BridgeSession::FSendResult{bSuccess, Sent,
            !bSuccess && ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode() == SE_EWOULDBLOCK};
    }, [this]() { return SessionSockets.ShutdownWrite(); });
}

bool ABridgeViewer::ApplyVideoSettings(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != 6)
    {
        return false;
    }
    const uint8 Distance = Reader.Byte();
    const uint16 Limit = Reader.U16();
    const uint8 Flags = Reader.Byte();
    const auto Filtering = static_cast<ETerrainFiltering>(Reader.Byte());
    const uint8 Anisotropy = Reader.Byte();
    if (Distance < 2 || Distance > MaxViewDistance ||
        (Limit != 0 && (Limit < 10 || Limit > 250)) || (Flags & ~3) != 0 ||
        Filtering > ETerrainFiltering::Anisotropic || Anisotropy < 1 || Anisotropy > 8 ||
        (Filtering != ETerrainFiltering::Anisotropic && Anisotropy != 1))
    {
        return false;
    }

    IConsoleVariable* VSyncCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VSync"));
    if (!PreviousDisplaySettings)
    {
        PreviousDisplaySettings = FDisplaySettings{GEngine->GetMaxFPS(), VSyncCVar->GetInt()};
        DisplaySettingsStartedAt = FPlatformTime::Seconds();
    }
    VSyncCVar->SetWithCurrentPriority(int32(Flags & 1));
    ViewDistance = Distance;
    RequestedFpsLimit = Limit;
    bThrottleWhenAfk = (Flags & 2) != 0;
    bVSync = VSyncCVar->GetInt() != 0;
    InputState.MarkDirty();
    if (TerrainFiltering != Filtering || RequestedAnisotropy != Anisotropy)
    {
        TerrainFiltering = Filtering;
        RequestedAnisotropy = Anisotropy;
        UpdateTerrainFiltering();
    }
    UE_LOG(LogMinecraftBridge, Display, TEXT("Minecraft video settings: view=%u chunks, fpsLimit=%u (0=unlimited), vsync=%s, reduceFps=%s."),
        uint32(ViewDistance), uint32(RequestedFpsLimit), bVSync ? TEXT("on") : TEXT("off"),
        bThrottleWhenAfk ? TEXT("afk") : TEXT("minimized"));
    return true;
}

void ABridgeViewer::UpdateFrameRateLimit()
{
    if (!PreviousDisplaySettings)
    {
        return;
    }
    const UBridgeViewportClient* Viewport = InputViewport.Get();
    const TSharedPtr<SWindow> Window = Viewport ? Viewport->GetWindow() : nullptr;
    int32 Throttle = 0;
    if (Window && Window->IsWindowMinimized())
    {
        Throttle = 10;
    }
    else if (bThrottleWhenAfk && FSlateApplication::IsInitialized())
    {
        const FSlateApplication& Slate = FSlateApplication::Get();
        const double LastInput = FMath::Max(DisplaySettingsStartedAt, Slate.GetLastUserInteractionTime());
        const double IdleSeconds = FPlatformTime::Seconds() - LastInput;
        Throttle = IdleSeconds > 600.0 ? 10 : IdleSeconds > 60.0 ? 30 : 0;
    }

    const uint16 Limit = Throttle != 0 && (RequestedFpsLimit == 0 || Throttle < RequestedFpsLimit)
        ? uint16(Throttle) : RequestedFpsLimit;
    if (GEngine->GetMaxFPS() != Limit)
    {
        GEngine->SetMaxFPS(Limit);
    }
    if (FpsLimit != Limit)
    {
        FpsLimit = Limit;
        InputState.MarkDirty();
        UE_LOG(LogMinecraftBridge, Display, TEXT("UE effective frame limit: %u (0=unlimited)."), uint32(FpsLimit));
    }
}

bool ABridgeViewer::ApplyWorld(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != 12 && Size != 21 && (Size < 25 || Size > 25 + 4096 + 256)) return false;
    const uint32 Serial = Reader.U32();
    const int32 NewMinY = Reader.I32();
    const int32 NewHeight = Reader.I32();
    bool bHasWorldSeed = false;
    uint8 NewFluidMaterials = 0;
    bool bNewTopology = false, bLinked = false, bHabitat = false;
    int64 WorldSeed = 0;
    if (Size >= 21)
    {
        const uint8 Flags = Reader.Byte();
        bNewTopology = (Flags & 8) != 0;
        bLinked = (Flags & 16) != 0;
        bHabitat = (Flags & 32) != 0;
        if (Flags > 63 || (bHabitat && (!bLinked || !(DynamicCapabilities & BridgeShm::CapFluidHabitat))) ||
            (bLinked && (!bNewTopology || !(DynamicCapabilities & BridgeShm::CapFluidRevisions))) || (bNewTopology && !(DynamicCapabilities & BridgeShm::CapFluidTopology)) || ((Flags & 6) && !(DynamicCapabilities & BridgeShm::CapFluidAppearance))) return false;
        NewFluidMaterials = Flags & 6;
        bHasWorldSeed = (Flags & 1) != 0;
        WorldSeed = Reader.I64();
    }
    FString SaveDirectory, Dimension;
    if (Size >= 25)
    {
        const int32 PathBytes = Reader.U16(), DimensionBytes = Reader.U16();
        if (PathBytes > 4096 || DimensionBytes < 1 || DimensionBytes > 256
            || Size != 25 + PathBytes + DimensionBytes) return false;
        const uint8* Text = Reader.Data;
        for (int32 Index = 0; Index < PathBytes + DimensionBytes; ++Index)
        {
            if (Text[Index] == 0) return false;
        }
        if (PathBytes)
        {
            const FUTF8ToTCHAR PathText(reinterpret_cast<const ANSICHAR*>(Text), PathBytes);
            SaveDirectory = FString(PathText.Length(), PathText.Get());
        }
        const FUTF8ToTCHAR DimensionText(reinterpret_cast<const ANSICHAR*>(Text + PathBytes), DimensionBytes);
        Dimension = FString(DimensionText.Length(), DimensionText.Get());
    }
    if (!InRange(NewMinY, 32000) || NewMinY % 16 != 0 || NewHeight < 0 || NewHeight > MaxHeight || NewHeight % 16 != 0)
    {
        return false;
    }
    const BridgeSceneTransition::FRecord Transition = SceneTransitionLedger.BeginWorld(
        {SceneState.Serial(), MinY, Height, TransitionDimension(OfflineTerrain.DimensionId()), !OfflineTerrain.SaveDirectory().IsEmpty()},
        {Serial, NewMinY, NewHeight, TransitionDimension(Dimension), !SaveDirectory.IsEmpty(), true},
        Size, TransitionRelation(OfflineTerrain.DimensionId(), Dimension), TransitionRelation(OfflineTerrain.SaveDirectory(), SaveDirectory), bool(SessionSockets.HasClient()));
    SceneState.BeginWorld(Serial, NewFluidMaterials);
    RegionalEnvelope = {};
    LocalClouds.Reset();
    Cyclone.Reset();
    RegionalWorldSeed = bHasWorldSeed ? uint64(WorldSeed) : 0;
    DebugStats = {};
    DebugPanelBottom = 0;
    NextDebugSample = 0;
    InputState.ClearLook();
    InputState.ClearEvents();
    OutboundTail.OnWorldChange();
    InputState.MarkDirty();
    LocalLook.InvalidateSync();
    LocalLook.ResetAckEpoch();
    LastTeleportEpoch = 0;
    EyeMotion = {};
    ResetVisualEffectsState();
    RequestCameraCut();
    AuthoritativeCamera.ResetScene();
    PublishLocalLook(0, false);
    MinY = NewMinY;
    Height = NewHeight;
    ClearTerrain(Transition);
    WaterGrid.BeginScene(bNewTopology, bLinked, NewMinY / 16);
    bSceneFluidHabitat = bHabitat && Height > 0;
    bOptimizeNearBridge = CVarNearBridgeOptimizedPipeline.GetValueOnGameThread() != 0;
    UE_LOG(LogMinecraftBridge, Display, TEXT("NearBridge OptimizedPipeline=%d scene=%u."), int32(bOptimizeNearBridge), SceneState.Serial());
    OfflineTerrain.SetIdentity(MoveTemp(SaveDirectory), MoveTemp(Dimension));
    TArray<FString> AdditionalOrbitDimensions;
    if (GConfig)
    {
        GConfig->GetArray(TEXT("VoxGlint.Space"), TEXT("AdditionalDimensions"), AdditionalOrbitDimensions, GEngineIni);
    }
    bDimensionAllowsOrbit = Height > 0 && BridgeScene::AllowsOrbit(OfflineTerrain.DimensionId(), AdditionalOrbitDimensions);
    OfflineTerrain.SetTracking(Serial, Height > 0);
    if (EndShellLod)
    {
        EndShellLod->SetWorldSeed(WorldSeed, bHasWorldSeed);
    }
    SceneState.DrainEnvironment([this] { return Height != 0; },
        [this](const BridgeWire::FEnvironmentState& Pending) { PresentEnvironment(Pending); });
    ResetCameraTrace();
    SectionFrames = DropFrames = SectionRebuilds = 0;
    CameraPose.ResetFrames();
    CameraPose.ResetPose();
    UE_LOG(LogMinecraftBridge, Display, TEXT("World %u: minY=%d height=%d hasSeed=%d seed=%lld."),
        SceneState.Serial(), MinY, Height, bHasWorldSeed ? 1 : 0, WorldSeed);
    const bool bTransitionCompleted = SceneTransitionLedger.CompleteReset(Transition);
#if !UE_BUILD_SHIPPING
    ObserveSceneTransition(Transition, bTransitionCompleted, GetUniqueID());
#else
    (void)bTransitionCompleted;
#endif
    return true;
}

bool ABridgeViewer::ApplyControlShm(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != ControlShmBytes)
    {
        return false;
    }
    const FGuid ControlId{Reader.U32(), Reader.U32(), Reader.U32(), Reader.U32()};
    const FGuid TerrainId{Reader.U32(), Reader.U32(), Reader.U32(), Reader.U32()};
    if (!ControlShm.Map(ControlId, Session.GetNonce()) || !TerrainShm.Map(TerrainId, Session.GetNonce()))
    {
        UE_LOG(LogMinecraftBridge, Error, TEXT("Could not map Minecraft control and terrain shared memory (protocol %u)."),
            BridgeWire::Version);
        return false;
    }
    DynamicCapabilities = BridgeShm::CapApiLights | BridgeShm::CapExtendedDynamicLimits | BridgeShm::CapWaterBodies;
    if (!FParse::Param(FCommandLine::Get(), TEXT("BridgeDisableFluidProfiles")))
    {
        DynamicCapabilities |= BridgeShm::CapFluidProfiles | BridgeShm::CapFluidAppearance;
        if (!FParse::Param(FCommandLine::Get(), TEXT("BridgeDisableFluidTopology")))
        {
            DynamicCapabilities |= BridgeShm::CapFluidTopology;
            if (!FParse::Param(FCommandLine::Get(), TEXT("BridgeDisableFluidRevisions")))
            {
                DynamicCapabilities |= BridgeShm::CapFluidRevisions | BridgeShm::CapWaterParticleKinds;
                if (FBridgeFluidHabitat::Requested()) DynamicCapabilities |= BridgeShm::CapFluidHabitat;
            }
        }
    }
    if (VoxelLighting) DynamicCapabilities |= BridgeShm::CapVoxelLighting;
#if PLATFORM_WINDOWS || PLATFORM_MAC
    DynamicCapabilities |= BridgeShm::CapFrameTiming;
#endif
    uint64 LodCapabilities = 0;
#if PLATFORM_WINDOWS
    if (GetWorld()->Scene && GetWorld()->Scene->GetShaderPlatform() == SP_PCD3D_SM6)
    {
        LodCapabilities = BridgeShm::CapExternalLodShm | BridgeShm::CapExternalLodFluidCorners;
        bExternalLodVoxyModels = !FParse::Param(FCommandLine::Get(), TEXT("NoClipmapVoxyModels"))
            && GetMax2DTextureDimension() >= 16'384;
        if (bExternalLodVoxyModels) LodCapabilities |= BridgeShm::CapExternalLodVoxyModels;
    }
#endif
    float PomDefault = 0.0f;
    const bool bPomGraph = TerrainMaterialBases.IsValidIndex(McTerrain::Solid) &&
        IsValid(TerrainMaterialBases[McTerrain::Solid]) &&
        TerrainMaterialBases[McTerrain::Solid]->GetScalarParameterValue(TEXT("TerrainPomEnabled"), PomDefault);
    ControlShm.AdvertiseCapabilities((bPomGraph ? McPomHeight::Capability : 0) | BridgeShm::CapAnimatedPbr |
        DynamicCapabilities | BridgeShm::CapWaterBubbles | BridgeShm::CapCoveredFaceLights |
        BridgeShm::CapVegetationShading | BridgeShm::CapMaterialLights | BridgeShm::CapTextureEmission |
        BridgeShm::CapGlassLighting | BridgeShm::CapGlassFaces | BridgeShm::CapMineralGlow | BridgeShm::CapBeaconBeams |
        (HybridLava.GetValueOnGameThread() ? (BridgeShm::CapLava | BridgeShm::CapLavaFlow) : 0) |
        BridgeShm::CapSmallEmitterFaces | BridgeShm::CapInnerFoliageFaces | BridgeShm::CapDynamicRenderStates |
        BridgeShm::CapDynamicSpecialMaterials | BridgeShm::CapTerrainEditBatch | BridgeShm::CapWorldSave |
        BridgeShm::CapClipmapSettings | BridgeShm::CapNetherAtmosphere | BridgeShm::CapLodContract | BridgeShm::CapDirtyChunks |
        BridgeShm::CapVisualEffectsShm | BridgeShm::CapCameraBobRigid | BridgeShm::CapScreenEffectsV1 |
        BridgeShm::CapExtendedAtlas | BridgeShm::CapRuntimePresentation | BridgeShm::CapClipmapMaterialLookup |
        BridgeShm::CapPerfCaptureControl | BridgeShm::CapAtlasSpriteBounds | LodCapabilities |
        (ControlShm.HasSelectionOutline() ? BridgeShm::CapSelectionOutline : 0));
    EncodeSessionReply();
    Session.MarkReady();
    UE_LOG(LogMinecraftBridge, Display, TEXT("Minecraft session ready: protocol=%u, control/camera and terrain mappings attached."), Version);
    return true;
}

bool ABridgeViewer::ApplyVisualEffectsShm(BridgeWire::FReader Reader, int32 Size)
{
    if (Size != BridgeWire::VisualEffectsShmBytes)
    {
        return false;
    }
    const FGuid VisualId{Reader.U32(), Reader.U32(), Reader.U32(), Reader.U32()};
    const uint64 MappingBytes = Reader.U64();
    if (!VisualEffectsShm.Map(VisualId, Session.GetNonce(), MappingBytes))
    {
        UE_LOG(LogMinecraftBridge, Warning, TEXT("Could not map Minecraft visual effects shared memory (%llu bytes)."), MappingBytes);
        return true; // Non-fatal: gracefully degrade to legacy camera/HUD path.
    }
    LastVisualEffectsSequence = 0;
    UE_LOG(LogMinecraftBridge, Display, TEXT("Minecraft visual effects shared memory attached (%llu bytes)."), MappingBytes);
    return true;
}

void ABridgeViewer::ResetVisualEffectsState()
{
    VisualEffects = {};
    LastVisualEffectsSequence = 0;
    LastCameraEntityEpoch = 0;
    LastCutPlayerView = BridgeWire::ELocalPlayerView::None;
    bHasVisualEffects = false;
    bForceAuthoritativeCamera = false;
    bAllowFirstPersonLocalPlayer = false;
    bVisualHandsVisible = true;
    bVisualItemActivationActive = false;
    CameraPostEffects.ResetVisualClock();
    CameraBasePosUE = FVector::ZeroVector;
    CameraBaseQuatUE = FQuat::Identity;
    bHasCameraBasePose = false;
    if (HandRoot)
    {
        HandRoot->SetRelativeLocationAndRotation(FVector::ZeroVector, FQuat::Identity);
    }
}

void ABridgeViewer::RequestCameraCut()
{
    if (WaterOptics)
    {
        WaterOptics->RequestCameraCut();
    }
}

void ABridgeViewer::PollVisualEffectsShm()
{
    if (!VisualEffectsShm.IsMapped())
    {
        return;
    }
    BridgeShm::FVisualEffectsState Next{};
    if (!VisualEffectsShm.PollState(Next, LastVisualEffectsSequence))
    {
        return;
    }
    if (Next.WorldSerial != SceneState.Serial() || Height == 0)
    {
        bHasVisualEffects = false;
        bForceAuthoritativeCamera = false;
        bAllowFirstPersonLocalPlayer = false;
        bVisualHandsVisible = true;
        bVisualItemActivationActive = false;
        return;
    }
    auto SanitizeFinite = [](float Value, float Fallback) -> float
    {
        return FMath::IsFinite(Value) ? Value : Fallback;
    };
    auto SanitizeDouble = [](double Value, double Fallback) -> double
    {
        return FMath::IsFinite(Value) ? Value : Fallback;
    };
    Next.CamPosDeltaX = FMath::Clamp(SanitizeDouble(Next.CamPosDeltaX, 0.0), -16.0, 16.0);
    Next.CamPosDeltaY = FMath::Clamp(SanitizeDouble(Next.CamPosDeltaY, 0.0), -16.0, 16.0);
    Next.CamPosDeltaZ = FMath::Clamp(SanitizeDouble(Next.CamPosDeltaZ, 0.0), -16.0, 16.0);
    Next.EffectiveMouseFactor = SanitizeDouble(Next.EffectiveMouseFactor, 0.0);
    Next.CamRotDeltaQx = SanitizeFinite(Next.CamRotDeltaQx, 0.0f);
    Next.CamRotDeltaQy = SanitizeFinite(Next.CamRotDeltaQy, 0.0f);
    Next.CamRotDeltaQz = SanitizeFinite(Next.CamRotDeltaQz, 0.0f);
    Next.CamRotDeltaQw = SanitizeFinite(Next.CamRotDeltaQw, 1.0f);
    Next.BobTransX = FMath::Clamp(SanitizeFinite(Next.BobTransX, 0.0f), -4.0f, 4.0f);
    Next.BobTransY = FMath::Clamp(SanitizeFinite(Next.BobTransY, 0.0f), -4.0f, 4.0f);
    Next.BobTransZ = FMath::Clamp(SanitizeFinite(Next.BobTransZ, 0.0f), -4.0f, 4.0f);
    Next.BobRotQx = SanitizeFinite(Next.BobRotQx, 0.0f);
    Next.BobRotQy = SanitizeFinite(Next.BobRotQy, 0.0f);
    Next.BobRotQz = SanitizeFinite(Next.BobRotQz, 0.0f);
    Next.BobRotQw = SanitizeFinite(Next.BobRotQw, 1.0f);
    Next.HandVerticalFov = SanitizeFinite(Next.HandVerticalFov, 0.0f);
    Next.VignetteDarkness = FMath::Clamp(SanitizeFinite(Next.VignetteDarkness, 0.0f), 0.0f, 1.0f);
    Next.WorldBorderWarning = FMath::Clamp(SanitizeFinite(Next.WorldBorderWarning, 0.0f), 0.0f, 1.0f);
    Next.PortalIntensity = FMath::Clamp(SanitizeFinite(Next.PortalIntensity, 0.0f), 0.0f, 1.0f);
    Next.NauseaIntensity = FMath::Clamp(SanitizeFinite(Next.NauseaIntensity, 0.0f), 0.0f, 1.0f);
    Next.ScreenEffectScale = FMath::Clamp(SanitizeFinite(Next.ScreenEffectScale, 1.0f), 0.0f, 1.0f);
    Next.SpinningPhaseRad = SanitizeFinite(Next.SpinningPhaseRad, 0.0f);
    Next.MenuBlurRadius = FMath::Clamp(SanitizeFinite(Next.MenuBlurRadius, 0.0f), 0.0f, 10.0f);
    Next.HurtFlash = FMath::Clamp(SanitizeFinite(Next.HurtFlash, 0.0f), 0.0f, 1.0f);
    Next.FireOpacity = FMath::Clamp(SanitizeFinite(Next.FireOpacity, 0.0f), 0.0f, 1.0f);
    Next.FireU0 = SanitizeFinite(Next.FireU0, 0.0f);
    Next.FireV0 = SanitizeFinite(Next.FireV0, 0.0f);
    Next.FireU1 = SanitizeFinite(Next.FireU1, 0.0f);
    Next.FireV1 = SanitizeFinite(Next.FireV1, 0.0f);
    Next.SuffocateU0 = SanitizeFinite(Next.SuffocateU0, 0.0f);
    Next.SuffocateV0 = SanitizeFinite(Next.SuffocateV0, 0.0f);
    Next.SuffocateU1 = SanitizeFinite(Next.SuffocateU1, 0.0f);
    Next.SuffocateV1 = SanitizeFinite(Next.SuffocateV1, 0.0f);
    Next.DarknessFrame = SanitizeFinite(Next.DarknessFrame, -1.0f);
    Next.NightVisionFrame = SanitizeFinite(Next.NightVisionFrame, -1.0f);
    Next.BlindnessFrame = SanitizeFinite(Next.BlindnessFrame, -1.0f);
    Next.BossFogFrame = SanitizeFinite(Next.BossFogFrame, -1.0f);
    Next.BobScaleX = SanitizeFinite(Next.BobScaleX, 1.0f);

    if (bHasVisualEffects && Next.CameraEntityEpoch != LastCameraEntityEpoch)
    {
        RequestCameraCut();
    }
    LastCameraEntityEpoch = Next.CameraEntityEpoch;
    VisualEffects = Next;
    bHasVisualEffects = true;
    bForceAuthoritativeCamera = (Next.Flags & BridgeShm::VfxFlagForceAuthoritative) != 0;
    bAllowFirstPersonLocalPlayer = (Next.Flags & BridgeShm::VfxFlagShowLocalPlayerFp) != 0;
    bVisualHandsVisible = (Next.Flags & BridgeShm::VfxFlagHandsVisible) != 0;
    bVisualItemActivationActive = (Next.Flags & BridgeShm::VfxFlagItemActivationActive) != 0;
}

void ABridgeViewer::CheckExposureTeleport(const FVector& EyeMC)
{
    ExposureSim.CheckTeleport(EyeMC);
}

void ABridgeViewer::PollControlShm()
{
    if (!ControlShm.IsMapped())
    {
        return;
    }
    BridgeShm::FMcToUeState NextState{};
    if (!ControlShm.PollState(NextState))
    {
        return;
    }
    const double Now = FPlatformTime::Seconds();
    McState = NextState;
    bHasMcState = true;
    if (McState.WorldSerial != SceneState.Serial() || Height == 0)
    {
        LocalLook.InvalidateSync();
        EyeMotion = {};
        return;
    }

    const bool bFiniteTickPose =
        (McState.Flags & BridgeShm::FlagInWorld) != 0 &&
        FMath::IsFinite(McState.PrevX) && FMath::IsFinite(McState.PrevY) && FMath::IsFinite(McState.PrevZ) &&
        FMath::IsFinite(McState.CurrX) && FMath::IsFinite(McState.CurrY) && FMath::IsFinite(McState.CurrZ) &&
        FMath::IsFinite(McState.PrevEyeHeight) && FMath::IsFinite(McState.CurrEyeHeight);
    const FVector NextPrevEye = bFiniteTickPose
        ? FVector(McState.PrevX, McState.PrevY + double(McState.PrevEyeHeight), McState.PrevZ)
        : FVector::ZeroVector;
    const FVector NextCurrEye = bFiniteTickPose
        ? FVector(McState.CurrX, McState.CurrY + double(McState.CurrEyeHeight), McState.CurrZ)
        : FVector::ZeroVector;

    const bool bTeleported = McState.TeleportEpoch != LastTeleportEpoch;
    const bool bLargeJump = bFiniteTickPose && EyeMotion.IsNewTick(McState.TickId) &&
        FVector::DistSquared(NextPrevEye, NextCurrEye) > 100.0;
    if (bTeleported || bLargeJump)
    {
        LastTeleportEpoch = McState.TeleportEpoch;
        if (WaterOptics) WaterOptics->ResetCamera();
        RequestCameraCut();
        if (bFiniteTickPose) CheckExposureTeleport(NextCurrEye);
    }
    if (bFiniteTickPose)
    {
        EyeMotion.Observe(McState.TickId, McState.TickTimeNs, Now, NextPrevEye, NextCurrEye,
            (McState.Flags & BridgeShm::FlagIsPaused) != 0, bTeleported || bLargeJump);
    }
    else
    {
        EyeMotion = {};
    }

    const bool bGameplayLook = (McState.Flags & BridgeShm::FlagGameplayLook) != 0;
    if (LocalLook.NeedsOverride(McState.OverrideEpoch))
    {
        const bool bCorrection = PerfCapture.IsCapturing() && LocalLook.IsSynced();
        const float PreviousYaw = LocalLook.GetYaw();
        const float PreviousPitch = LocalLook.GetPitch();
        LocalLook.ApplyForcedOverride(McState.ForcedYaw, McState.ForcedPitch);
        if (bCorrection)
        {
            const double YawDelta = FMath::FindDeltaAngleDegrees(PreviousYaw, LocalLook.GetYaw());
            const double PitchDelta = double(LocalLook.GetPitch()) - PreviousPitch;
            PerfCapture.Mark(FBridgePerfCommand::EStage::LookCameraCorrection, SceneState.Serial(), McState.OverrideEpoch,
                InputState.GetCapture(), 0, FMath::Sqrt(YawDelta * YawDelta + PitchDelta * PitchDelta));
        }
        PerfCapture.ResolveLocalLook(false);
        LocalLook.CompleteOverride(McState.OverrideEpoch);
        if (InputState.GetCapture() != 0 && bGameplayLook)
        {
            PublishLocalLook(0, true);
        }
    }
    else if (!bGameplayLook)
    {
        LocalLook.ObserveNonGameplayAngles(McState.ForcedYaw, McState.ForcedPitch);
    }
}

bool ABridgeViewer::IsZeroLatencyLookReady() const
{
    return ControlShm.IsMapped() && bHasMcState && McState.WorldSerial == SceneState.Serial() && Height != 0 &&
        InputState.GetCapture() != 0 && LocalLook.IsSynced() && (McState.Flags & BridgeShm::FlagGameplayLook) != 0 &&
        !bForceAuthoritativeCamera && McState.MouseFactor > 0.0 && FMath::IsFinite(McState.MouseFactor);
}

void ABridgeViewer::PublishLocalLook(uint32 LookSerial, bool bActive)
{
    if (!ControlShm.IsMapped())
    {
        return;
    }
    BridgeShm::FUeToMcLook Look{};
    Look.AckOverrideEpoch = LocalLook.GetAckEpoch();
    Look.TimestampNs = uint64(FPlatformTime::Seconds() * 1e9);
    Look.WorldSerial = SceneState.Serial();
    Look.CaptureId = InputState.GetCapture();
    Look.LookSerial = LookSerial;
    Look.Yaw = LocalLook.GetYaw();
    Look.Pitch = LocalLook.GetPitch();
    Look.Flags = bActive ? BridgeShm::LookFlagActive : 0u;
    ControlShm.WriteLook(Look);
}

void ABridgeViewer::PresentCamera(float DeltaSeconds)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_PresentCamera);
    using namespace BridgeWire;
    PollControlShm();
    PollVisualEffectsShm();
    bool bZeroLatency = Camera && IsZeroLatencyLookReady();
    bool bNewPose = false;
    BridgeShm::FCameraSample NextPose{};
    uint64 Sequence = AuthoritativeCamera.GetSequence();
    const auto ApplyPose = [this](const BridgeShm::FCameraSample& Pose, bool bApplyTransform, bool bNewSample)
    {
        return ApplyCamera(Pose, bApplyTransform, bNewSample);
    };
    if (ControlShm.PollCamera(NextPose, Sequence))
    {
        const uint32 Serial = ReadBigEndian(NextPose.Bytes);
        if (!AuthoritativeCamera.ObserveSample(NextPose, Sequence, Serial, SceneState.Serial(), Height, bZeroLatency, bTrace,
            bNewPose, ApplyPose,
            [this](uint64 Next, uint64 Previous) { CameraTiming.RecordCoalesced(Next, Previous); },
            [this]() { return LocalPlayerView == ELocalPlayerView::World; }))
        {
            UE_LOG(LogMinecraftBridge, Warning, TEXT("Rejected invalid shared camera pose."));
            Disconnect();
            return;
        }
    }
    bZeroLatency = bZeroLatency && LocalPlayerView != ELocalPlayerView::World;
    AuthoritativeCamera.FinishSelection(bZeroLatency, bNewPose, ApplyPose);
    const bool bHasCamDelta = bHasVisualEffects && VisualEffects.WorldSerial == SceneState.Serial() &&
        (VisualEffects.Flags & BridgeShm::VfxFlagCamDeltaValid) != 0;
    if (bZeroLatency)
    {
        const double Now = FPlatformTime::Seconds();
        const bool bShmEye = (McState.Flags & BridgeShm::FlagHasEyePose) != 0 &&
            FMath::IsFinite(McState.EyeX) && FMath::IsFinite(McState.EyeY) && FMath::IsFinite(McState.EyeZ);
        const FVector PreviousPositionMC = CameraPose.Position();
        if (EyeMotion.HasPose())
        {
            CameraPose.SetPosition(EyeMotion.Sample(Now));
            if (bHasCamDelta)
            {
                CameraPose.AddPosition(FVector(VisualEffects.CamPosDeltaX, VisualEffects.CamPosDeltaY, VisualEffects.CamPosDeltaZ));
            }
        }
        else if (bShmEye)
        {
            CameraPose.SetPosition(FVector(McState.EyeX, McState.EyeY, McState.EyeZ));
        }
        if (CameraPose.Frames() > 0 || EyeMotion.HasPose() || bShmEye)
        {
            FVector ForwardMC, ForwardUE, UpUE;
            BridgeShm::ComputeCameraVectors(LocalLook.GetYaw(), LocalLook.GetPitch(), ForwardMC, ForwardUE, UpUE);
            FQuat BaseQuatUE = FRotationMatrix::MakeFromXZ(ForwardUE, UpUE).ToQuat();
            if (bHasCamDelta)
            {
                const float DeltaLenSq = VisualEffects.CamRotDeltaQx * VisualEffects.CamRotDeltaQx +
                    VisualEffects.CamRotDeltaQy * VisualEffects.CamRotDeltaQy +
                    VisualEffects.CamRotDeltaQz * VisualEffects.CamRotDeltaQz +
                    VisualEffects.CamRotDeltaQw * VisualEffects.CamRotDeltaQw;
                if (DeltaLenSq > 0.9f && DeltaLenSq < 1.1f)
                {
                    const FQuat CamDeltaUE = BridgeShm::McCameraQuatToUnreal(
                        VisualEffects.CamRotDeltaQx, VisualEffects.CamRotDeltaQy,
                        VisualEffects.CamRotDeltaQz, VisualEffects.CamRotDeltaQw);
                    BaseQuatUE = (BaseQuatUE * CamDeltaUE).GetNormalized();
                }
            }
            CameraPose.SetForward(ForwardMC);
            CameraBasePosUE = BridgeWire::ToUnreal(CameraPose.Position().X, CameraPose.Position().Y, CameraPose.Position().Z) * BridgeWire::BlockSize;
            CameraBaseQuatUE = BaseQuatUE;
            bHasCameraBasePose = true;
            UCameraComponent* CameraComponent = Camera->GetCameraComponent();
            const float Aspect = WindowHandoff.IsSingleWindow() ? CameraComponent->AspectRatio : McState.AspectRatio;
            if (McState.VerticalFov > 0.1f && McState.VerticalFov < 179.0f &&
                (WindowHandoff.IsSingleWindow() ? Aspect > 0.0f && FMath::IsFinite(Aspect) : Aspect >= 0.1f && Aspect <= 10.0f))
            {
                const double HalfHorizontalFov = FMath::Atan(
                    FMath::Tan(FMath::DegreesToRadians(McState.VerticalFov * 0.5)) * Aspect);
                CameraComponent->SetFieldOfView(FMath::RadiansToDegrees(2.0 * HalfHorizontalFov));
                if (!WindowHandoff.IsSingleWindow())
                {
                    CameraComponent->SetAspectRatio(Aspect);
                }
            }
            if (CameraPose.Frames() == 0 && (EyeMotion.HasPose() || bShmEye))
            {
                CameraPose.EnsureFirstFrame();
            }
            if (LocalLook.IsDirty() || !CameraPose.Position().Equals(PreviousPositionMC, 1e-6))
            {
                bNewPose = true;
                LocalLook.ClearDirty();
            }
        }
    }
    if (Camera && bHasCameraBasePose)
    {
        FVector BobPosUE = FVector::ZeroVector;
        FQuat BobQuatUE = FQuat::Identity;
        const bool bUseBob = bHasVisualEffects && VisualEffects.WorldSerial == SceneState.Serial() &&
            (VisualEffects.Flags & BridgeShm::VfxFlagBobValid) != 0;
        if (bUseBob)
        {
            const float BobLenSq = VisualEffects.BobRotQx * VisualEffects.BobRotQx +
                VisualEffects.BobRotQy * VisualEffects.BobRotQy +
                VisualEffects.BobRotQz * VisualEffects.BobRotQz +
                VisualEffects.BobRotQw * VisualEffects.BobRotQw;
            if (BobLenSq > 0.9f && BobLenSq < 1.1f)
            {
                BobPosUE = BridgeShm::McCameraPosToUnreal(
                    VisualEffects.BobTransX, VisualEffects.BobTransY, VisualEffects.BobTransZ);
                BobQuatUE = BridgeShm::McCameraQuatToUnreal(
                    VisualEffects.BobRotQx, VisualEffects.BobRotQy, VisualEffects.BobRotQz, VisualEffects.BobRotQw);
            }
        }
        // World view receives M_bob => camera world transform receives T_bob^-1.
        // HandRoot is a child of Camera and receives T_bob => exact same-frame lock with zero double application.
        const FQuat InvBobQuat = BobQuatUE.Inverse();
        const FVector InvBobPos = InvBobQuat.RotateVector(-BobPosUE);
        const FQuat EffQuat = (CameraBaseQuatUE * InvBobQuat).GetNormalized();
        FVector EffPos = CameraBasePosUE + CameraBaseQuatUE.RotateVector(InvBobPos);
#if !UE_BUILD_SHIPPING
        if (BridgeGlassMotion::Mode() != BridgeGlassMotion::EMode::Off)
        {
            // Derive each pose from the unmodified input, including ticks where
            // no new camera packet was received. Keep the renderer and LOD eye in sync.
            const double DX = BridgeGlassMotion::Mode() == BridgeGlassMotion::EMode::Camera ? BridgeGlassMotion::OffsetX() : 0.;
            EffPos += BridgeWire::ToUnreal(DX, 0., 0.) * BridgeWire::BlockSize;
            const FVector Base = CameraBasePosUE / BridgeWire::BlockSize;
            CameraPose.SetPosition(FVector(-Base.Y + DX, Base.Z, Base.X));
        }
#endif
        Camera->SetActorLocationAndRotation(EffPos, EffQuat);
        PerfCapture.ResolveLocalLook(bZeroLatency);
        if (HandRoot)
        {
            if (bVisualItemActivationActive && !bVisualHandsVisible)
            {
                HandRoot->SetRelativeLocationAndRotation(FVector::ZeroVector, FQuat::Identity);
            }
            else
            {
                HandRoot->SetRelativeLocationAndRotation(BobPosUE, BobQuatUE);
            }
        }
    }
    UpdateHandPresentation();
    if (LocalPlayerView != ELocalPlayerView::None)
    {
        // The camera and body use the same translation, including the locally interpolated first-person eye.
        const FVector Feet = bZeroLatency ? CameraPose.Position() + PlayerEyeOffsetMC : PlayerFeetMC;
        LocalPlayerRoot->SetRelativeLocation(ToUnreal(Feet.X, Feet.Y, Feet.Z) * BlockSize);
    }
    if (bTrace && CameraPose.Frames() > 0)
    {
        CameraTiming.RecordFrame(bNewPose, []() { return FPlatformTime::Seconds(); });
    }
    if (ShotCapture)
    {
        FShotHost Host(*this);
        if (ShotCapture->ApplyCameraOverride(Host)) bNewPose = true;
    }
    TickBlockEffects();
}

void ABridgeViewer::UpdateHandPresentation()
{
    if (!Camera)
    {
        return;
    }
    if (bHasVisualEffects && VisualEffects.WorldSerial == SceneState.Serial())
    {
        if (VisualEffects.HandVerticalFov > 0.1f && VisualEffects.HandVerticalFov < 179.0f)
        {
            HandVerticalFov = VisualEffects.HandVerticalFov;
            UCameraComponent* CameraComponent = Camera->GetCameraComponent();
            const double TanHalfFov = FMath::Tan(FMath::DegreesToRadians(HandVerticalFov * 0.5));
            const double HalfHorizontal = FMath::Atan(TanHalfFov * CameraComponent->AspectRatio);
            CameraComponent->SetFirstPersonFieldOfView(FMath::RadiansToDegrees(2.0 * HalfHorizontal));
        }
        const bool bFirstPerson = LocalPlayerView == BridgeWire::ELocalPlayerView::FirstPerson;
        const bool bShowHand = ((bFirstPerson && bVisualHandsVisible) || bVisualItemActivationActive) && !IsShotHideHand();
        for (const auto& Draw : DynamicAssets.ReadSpace(BridgeWire::DynamicHand).Presented)
        {
            if (UProceduralMeshComponent* Component = DynamicAssets.FindDraw(Draw.Key))
            {
                Component->SetVisibility(bShowHand);
            }
        }
    }
}

bool ABridgeViewer::ShouldRender3dCrosshair() const
{
    return bHasVisualEffects && VisualEffects.WorldSerial == SceneState.Serial() && Height > 0 && Camera &&
        (VisualEffects.Flags & BridgeShm::VfxFlagRender3dCrosshair) != 0 && !IsShotHideHud();
}

FQuat ABridgeViewer::GetCameraOrientationUE() const
{
    return Camera ? Camera->GetActorQuat() : FQuat::Identity;
}

bool ABridgeViewer::IsShotActive() const { return ShotCapture && ShotCapture->IsActive(); }
bool ABridgeViewer::IsShotHideHud() const { return ShotCapture && ShotCapture->ShouldHideHud(); }
bool ABridgeViewer::IsShotHideHand() const { return ShotCapture && ShotCapture->ShouldHideHand(); }
void ABridgeViewer::CaptureShotViewportFrame(FViewport* InViewport)
{
    if (ShotCapture)
    {
        FShotHost Host(*this);
        ShotCapture->CaptureViewportFrame(Host, InViewport);
    }
}

bool ABridgeViewer::ApplyCamera(const BridgeShm::FCameraSample& Sample, bool bApplyTransform, bool bNewSample)
{
    using namespace BridgeWire;
    FReader Reader{Sample.Bytes};
    if (Reader.U32() != SceneState.Serial() || Height == 0)
    {
        return true;
    }
    const double X = Reader.Double();
    const double Y = Reader.Double();
    const double Z = Reader.Double();
    const float ForwardX = Reader.Float();
    const float ForwardY = Reader.Float();
    const float ForwardZ = Reader.Float();
    const float UpX = Reader.Float();
    const float UpY = Reader.Float();
    const float UpZ = Reader.Float();
    const float VerticalFov = Reader.Float();
    const float Aspect = Reader.Float();
    const uint32 LookSerial = Reader.U32();
    const uint8 PlayerView = Reader.Byte();
    const double FeetX = Reader.Double();
    const double FeetY = Reader.Double();
    const double FeetZ = Reader.Double();
    const uint32 LookCapture = Reader.U32();
    const uint8 MovementFlags = Reader.Byte();
    const uint32 Generation = FReader{Sample.Bytes + BridgeShm::CameraViewportGenerationOffset}.U32();
    const bool bUseAspect = MatchesViewportGeneration(Generation);
    const bool bValidAspect = WindowHandoff.IsSingleWindow() ? Aspect > 0.0f && FMath::IsFinite(Aspect) : Aspect >= 0.1f && Aspect <= 10.0f;
    if (!FMath::IsFinite(X) || !FMath::IsFinite(Y) || !FMath::IsFinite(Z) ||
        !FMath::IsFinite(ForwardX) || !FMath::IsFinite(ForwardY) || !FMath::IsFinite(ForwardZ) ||
        !FMath::IsFinite(UpX) || !FMath::IsFinite(UpY) || !FMath::IsFinite(UpZ) ||
        !(VerticalFov > 0.1f && VerticalFov < 179.0f) || (bUseAspect && !bValidAspect) ||
        PlayerView > uint8(ELocalPlayerView::World) ||
        !(FMath::Abs(FeetX) <= MaxBlockCoordinate && FMath::Abs(FeetY) <= MaxBlockCoordinate &&
            FMath::Abs(FeetZ) <= MaxBlockCoordinate))
    {
        return false;
    }
    const FVector Forward = ToUnreal(ForwardX, ForwardY, ForwardZ);
    const FVector Up = ToUnreal(UpX, UpY, UpZ);
    if (!FMath::IsNearlyEqual(Forward.SizeSquared(), 1.0, 0.01) ||
        !FMath::IsNearlyEqual(Up.SizeSquared(), 1.0, 0.01) ||
        !FMath::IsNearlyZero(FVector::DotProduct(Forward, Up), 0.01))
    {
        return false;
    }
    const BridgeWire::ELocalPlayerView NextPlayerView = static_cast<ELocalPlayerView>(PlayerView);
    if (bNewSample && LastCutPlayerView != ELocalPlayerView::None && NextPlayerView != LastCutPlayerView)
    {
        RequestCameraCut();
    }
    LastCutPlayerView = NextPlayerView;
    LocalPlayerView = NextPlayerView;
    constexpr uint8 Grounded = BridgeShm::CameraMovementKnown | BridgeShm::CameraGroundedOnFoot;
    bPlayerGroundedForFootsteps = (MovementFlags & Grounded) == Grounded;
    PlayerFeetMC = FVector(FeetX, FeetY, FeetZ);
    PlayerEyeOffsetMC = PlayerFeetMC - FVector(X, Y, Z);
    UCameraComponent* CameraComponent = Camera->GetCameraComponent();
    if (bUseAspect && (bApplyTransform || LocalPlayerView == ELocalPlayerView::World || WindowHandoff.IsSingleWindow()))
    {
        UE_CLOG(bTrace && ViewportState.GetCameraAspectGeneration() != Generation, LogMinecraftBridge, Display,
            TEXT("Minecraft camera viewport generation=%u aspect=%.6f."), Generation, Aspect);
        ViewportState.RecordAspect(Generation);
        CameraComponent->SetAspectRatio(Aspect);
    }
    if (bApplyTransform || LocalPlayerView == ELocalPlayerView::World)
    {
        const FVector EyeMC(X, Y, Z);
        if (bNewSample && !EyeMotion.HasPose() && LocalPlayerView != ELocalPlayerView::World)
        {
            // Raw authoritative poses also support pose-only replay and scene reloads.
            CheckExposureTeleport(EyeMC);
        }
        CameraPose.SetPose(EyeMC, FVector(ForwardX, ForwardY, ForwardZ));
        CameraBasePosUE = ToUnreal(X, Y, Z) * BlockSize;
        CameraBaseQuatUE = FRotationMatrix::MakeFromXZ(Forward, Up).ToQuat();
        bHasCameraBasePose = true;
        Camera->SetActorLocationAndRotation(CameraBasePosUE, CameraBaseQuatUE);
        const double HalfHorizontalFov = FMath::Atan(
            FMath::Tan(FMath::DegreesToRadians(VerticalFov * 0.5)) * CameraComponent->AspectRatio);
        CameraComponent->SetFieldOfView(FMath::RadiansToDegrees(2.0 * HalfHorizontalFov));
    }
    else if (CameraPose.Frames() == 0 && !EyeMotion.HasPose())
    {
        CameraPose.SetPosition(FVector(X, Y, Z));
    }
    CameraPose.RecordSample(bNewSample);
    if ((bTrace || PerfCapture.IsCapturing()) && bNewSample)
    {
        const double Now = FPlatformTime::Seconds();
        CameraTiming.RecordCameraSample(bTrace, Now, LookSerial, LookCapture, InputState.GetCapture(),
            [this, LookSerial, LookCapture](double DurationMs)
            {
                if (PerfCapture.IsCapturing()) PerfCapture.LookAck(SceneState.Serial(), LookSerial, DurationMs, LookCapture);
            });
    }
    return true;
}

void ABridgeViewer::Disconnect()
{
    const BridgeSceneTransition::FRecord Transition = SceneTransitionLedger.BeginCleanup(
        {SceneState.Serial(), MinY, Height, TransitionDimension(OfflineTerrain.DimensionId()), !OfflineTerrain.SaveDirectory().IsEmpty()}, bool(SessionSockets.HasClient()));
    if (ExternalLod) ExternalLod->Stop();
    ExternalLod.Reset();
    ExternalLodMappingId.Invalidate();
    bExternalLodVoxyModels = false;
    PerfCapture.CancelIfRunning();
    PendingPerfResult.Reset();
    const bool bExpected = WindowHandoff.IsDetaching();
    if (UBridgeViewportClient* Viewport = InputViewport.Get())
    {
        Viewport->CancelPhoto(TEXT("Minecraft disconnected"));
        Viewport->ReleaseControl(TEXT("connection closed"));
        Viewport->ResetMinecraftPresentation();
        if (WindowHandoff.IsRuntime())
        {
            Viewport->HoldMinecraftWorld(true);
        }
    }
    UE_CLOG(SessionSockets.HasClient() && bExpected, LogMinecraftBridge, Display, TEXT("VoxGlint presentation session retired."));
    UE_CLOG(SessionSockets.HasClient() && !bExpected, LogMinecraftBridge, Display, TEXT("Minecraft bridge disconnected."));
    SessionSockets.CloseClient();
    ResetAuxOutbound();
    Session.ResetHandshakeFlags();
    bReceivedClipmapSettings = false;
    AuthoritativeCamera.ResetSequence();
    Session.ResetNonce();
    TerrainLeaseBook.ResetAdmission();
    Session.ResetReplyTiming();
    TerrainShm.Unmap();
    AuthoritativeCamera.ResetScene();
    WindowHandoff.ResetWindowFlags();
    OutboundTail.OnDisconnect();
    WindowHandoff.ResetHandoff();
    MinY = Height = 0;
    ViewportState.ResetObservation();
    SceneState.ResetIdentity();
    WindowHandoff.ResetPresentingWindow();
    HudState.ResetSlots();
    ViewportState.ResetAspect();
    HudState.ResetGenerations();
    HudState.ResetCounters();
    ResetGpuUi();
    PublishLocalLook(0, false);
    ControlShm.Unmap();
    DynamicCapabilities = 0;
    VisualEffectsShm.Unmap();
    ResetVisualEffectsState();
    McState = {};
    LocalLook.InvalidateSync();
    bHasMcState = false;
    LocalLook.ResetAckEpoch();
    LastTeleportEpoch = 0;
    EyeMotion = {};
    LocalLook.ResetAngles();
    CpuHudResources.ResetMapping();
    HudState.ResetMeasurements();
    LastTraceAt = 0;
    InputState.SetMode(BridgeWire::EInputMode::Unavailable);
    InputState.ReleaseCapture();
    InputState.ClearLook();
    InputState.ClearEvents();
    InputState.ResetTransportFlags();
    InputState.ResetOffset();
    NextLookSerial = EncodedLookSerial = 0;
    InputState.ResetHeartbeat();
    DebugStats = {};
    DebugPanelBottom = 0;
    NextDebugSample = 0;
    Session.ResetInbox();
    if (PreviousDisplaySettings)
    {
        GEngine->SetMaxFPS(PreviousDisplaySettings->FpsLimit);
        IConsoleManager::Get().FindConsoleVariable(TEXT("r.VSync"))->SetWithCurrentPriority(PreviousDisplaySettings->VSync);
        PreviousDisplaySettings.Reset();
    }
    ViewDistance = 0;
    RequestedFpsLimit = FpsLimit = 0;
    bVSync = bThrottleWhenAfk = false;
    TerrainFiltering = BridgeWire::ETerrainFiltering::Anisotropic;
    RequestedAnisotropy = 8;
    SceneState.DropPendingEnvironment();
    ClearTerrain(Transition);
    TerrainLeaseBook.DiscardPendingReleases();
    ResetCameraTrace();
    UiTexture = nullptr;
    SectionRebuilds = 0;
    HudState.ResetFrames();
    CameraPose.ResetFrames();
    SectionFrames = DropFrames = 0;
    CameraPose.ResetPose();
    const bool bTransitionCompleted = SceneTransitionLedger.CompleteReset(Transition);
#if !UE_BUILD_SHIPPING
    ObserveSceneTransition(Transition, bTransitionCompleted, GetUniqueID());
#else
    (void)bTransitionCompleted;
#endif
}

void ABridgeViewer::ClearTerrain(const BridgeSceneTransition::FRecord& Transition)
{
    SceneTransitionLedger.ObserveReset(Transition, BridgeSceneTransition::EResetStage::ClearEntered);
    TerrainWeatherBinding.Invalidate();
    bDimensionAllowsOrbit = false;
    ResetOfflineClipmap();
    ResetAtlasOffer();
    ResetBlockEffects();
    GlassLighting.Reset();
    BridgeQuality::SetReflectionHitLighting(false, false, false);
    RasterGroup.Reset();
    SceneTransitionLedger.ObserveReset(Transition, BridgeSceneTransition::EResetStage::RasterBeforeEnvironment);
    if (EndShellLod) EndShellLod->ResetWorld();
    if (WaterOptics) WaterOptics->Reset();
    if (WaterParticles) WaterParticles->Reset();
    ResetEnvironment(Transition);
    ResetDynamicMeshes();
    ApiLights.Reset();
    ResetBeaconBeams();
    RegionOwner.Reset();
    TerrainColumns.Reset();
    ClearPendingSections();
    NearTerrainQueue.ClearActiveAndRemovals();
    PreviousNearPriorityEye.Reset();
    AtlasAssets.ClearCurrent();
    AnimatedPatchRegions = 0;
    AtlasPatchFrames = BlockAtlasPatchRegions = DynamicAtlasPatchRegions = BlockAtlasPatchMips = 0;
    AtlasPatchPixelBytes = 0;
    SceneState.ClearMeshes();
    TerrainMaterials.Reset();
    // The optional bounds belong to this scene, even when the GPU atlases can be reused.
    AtlasAssets.ClearBoundsTextureAndSprites();
    BridgeQuality::SetTerrainAtlasStatus(TEXT("inactive"), 0, 0, 0);
    AtlasAssets.ClearBoundsDimensions();
    SceneTransitionLedger.ObserveReset(Transition, BridgeSceneTransition::EResetStage::ClearExited);
}

void ABridgeViewer::SetNearTerrainHiddenForSpace(bool bHideNearTerrain)
{
    RegionOwner.SetHiddenForSpace(bHideNearTerrain);
}

void ABridgeViewer::SampleDebugStats(double Now)
{
    if (Height == 0 || Now < NextDebugSample)
    {
        return;
    }
    NextDebugSample = Now + 0.25;
    DebugStats.FrameMs = FMath::IsFinite(GAverageMS) && GAverageMS > 0 ? GAverageMS : 0;
    const TOptional<float> PresentedFPS = BridgeFrameGeneration::GetPresentedFPS();
    DebugStats.PresentedFPS = PresentedFPS.Get(0.0f);
    const float RenderedFPS = DebugStats.FrameMs > 0 ? 1000.0f / DebugStats.FrameMs : 0.0f;
    ControlShm.WriteOutputFps(BridgeQuality::ShowUeFps() ? SceneState.Serial() : 0, PresentedFPS.Get(RenderedFPS));
    DebugStats.LoadedSections = RegionOwner.SectionCount();
    DebugStats.LoadedRegions = RegionOwner.RegionCount();
    DebugStats.PendingSections = GetPendingSectionCount();
    DebugStats.ReceivedColumns = uint16(TerrainColumns.Num());
    McTerrain::TraceRayTracingRegions(Now, SceneState.Serial(), RegionOwner.RegionCount(), RegionOwner.SectionCount(),
        DebugStats.PendingSections, SectionRebuilds, DropFrames);
    InputState.MarkDirty();
}

void ABridgeViewer::SetDebugPanelBottom(uint16 Bottom)
{
    if (DebugPanelBottom != Bottom)
    {
        DebugPanelBottom = Bottom;
        InputState.MarkDirty();
    }
}

void ABridgeViewer::ResetCameraTrace()
{
    PerfCapture.ResetSceneTiming();
    CameraTiming.ResetSceneBeforeResolve();
    PerfCapture.ResolveLocalLook(false);
    CameraTiming.ResetSceneAfterResolve();
}

void ABridgeViewer::Trace()
{
    const double Now = FPlatformTime::Seconds();
    if (!bTrace || !Session.IsReady() || Now < NextTraceAt)
    {
        return;
    }
    NextTraceAt = Now + 1.0;
    if (Height > 0)
    {
        if (AtlasPatchFrames > 0)
        {
            UE_LOG(LogMinecraftBridge, Display,
                TEXT("AtlasPatch scene=%u packets=%u blockRegions=%u dynamicRegions=%u blockMips=0x%x pixelBytes=%llu"),
                SceneState.Serial(), AtlasPatchFrames, BlockAtlasPatchRegions, DynamicAtlasPatchRegions, BlockAtlasPatchMips,
                AtlasPatchPixelBytes);
        }
        const auto& World = DynamicAssets.ReadSpace(BridgeWire::DynamicWorld);
        const auto& Hand = DynamicAssets.ReadSpace(BridgeWire::DynamicHand);
        const auto& Player = DynamicAssets.ReadSpace(BridgeWire::DynamicLocalPlayer);
        UE_LOG(LogMinecraftBridge, Display,
            TEXT("DynamicMeshes scene=%u worldBatches=%u worldInstances=%d worldMeshes=%u handBatches=%u handInstances=%d handMeshes=%u playerBatches=%u playerInstances=%d playerMeshes=%u playerView=%u textures=%d draws=%d"),
            SceneState.Serial(), World.BatchFrames, World.LastInstances, World.MeshFrames,
            Hand.BatchFrames, Hand.LastInstances, Hand.MeshFrames, Player.BatchFrames, Player.LastInstances, Player.MeshFrames,
            uint8(LocalPlayerView), DynamicAssets.TextureCount(), DynamicAssets.DrawCount());
    }
    TraceGpuUi(Now);
    const double UiFps = HudState.SampleTraceFps(LastTraceAt, Now);
    LastTraceAt = Now;
    UE_LOG(LogMinecraftBridge, Display,
        TEXT("Live chunks=%d sections=%d drops=%d cameras=%d ui=%d uiFps=%.1f uiSize=%dx%d readbackMs=%.2f uploadPrepMs=%.2f meshes=%d regions=%d uploads=%d pending=%d pos=(%.3f,%.3f,%.3f) forward=(%.3f,%.3f,%.3f) ueFps=%.1f ueFrameMs=%.2f"),
        TerrainColumns.Num(), SectionFrames, DropFrames, CameraPose.Frames(), HudState.GetFrames(), UiFps,
        UiTexture ? UiTexture->GetSizeX() : 0, UiTexture ? UiTexture->GetSizeY() : 0, HudState.GetReadbackMs(), HudState.GetUploadMs(),
        RegionOwner.SectionCount(), RegionOwner.RegionCount(), SectionRebuilds, GetPendingSectionCount(), CameraPose.Position().X, CameraPose.Position().Y, CameraPose.Position().Z,
        CameraPose.Forward().X, CameraPose.Forward().Y, CameraPose.Forward().Z,
        DebugStats.FrameMs > 0 ? 1000.0 / DebugStats.FrameMs : 0, DebugStats.FrameMs);
    TraceEnvironment();
    if (CameraTiming.HasFrames())
    {
        const auto Timing = CameraTiming.PrepareReport();
        UE_LOG(LogMinecraftBridge, Display,
            TEXT("CameraTiming scene=%u frames=%u reused=%u lookFrames=%u lookReused=%u coalesced=%u poseSamples=%d poseP95Ms=%.2f poseMaxMs=%.2f lookSamples=%d lookP50Ms=%.2f lookP95Ms=%.2f lookMaxMs=%.2f lastLookSerial=%u"),
            SceneState.Serial(), Timing.Frames, Timing.Reused, Timing.LookFrames, Timing.LookReused,
            Timing.Coalesced, Timing.PoseSamples, Timing.PoseP95Ms, Timing.PoseMaxMs, Timing.LookSamples,
            Timing.LookP50Ms, Timing.LookP95Ms, Timing.LookMaxMs, Timing.LastLookSerial);
        CameraTiming.ResetReport();
    }
}
