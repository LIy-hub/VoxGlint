#include "BridgeViewer.h"

#include "BridgeFrameGeneration.h"
#include "BridgeGlassCapture.h"
#include "BridgeLodContract.h"
#include "BridgeShotCapture.h"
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

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftBridge, Log, All);

extern ENGINE_API float GAverageMS;

namespace
{
    using namespace BridgeWire;

    TAutoConsoleVariable<int32> HybridLava(TEXT("mcue.Lava.Hybrid"), 1,
        TEXT("Use separate lava surfaces and hybrid lighting. Applies on next bridge connection."));
    TAutoConsoleVariable<int32> CVarNearBridgeOptimizedPipeline(TEXT("r.VoxGlint.NearBridge.OptimizedPipeline"), 1,
        TEXT("Near bridge pipeline: 0 = baseline; 1 = optimized. Applied when a world connects."));

    bool InRange(int32 Value, int32 Limit)
    {
        return Value >= -Limit && Value <= Limit;
    }

    void CloseSocket(FSocket*& Socket)
    {
        if (Socket)
        {
            Socket->Close();
            ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(Socket);
            Socket = nullptr;
        }
    }

    FSocket* ListenOnLoopback(int32 LocalPort, const TCHAR* Description)
    {
        ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
        const TSharedRef<FInternetAddr> Address = Sockets->CreateInternetAddr();
        bool bValid = false;
        Address->SetIp(TEXT("127.0.0.1"), bValid);
        Address->SetPort(LocalPort);
        FSocket* Socket = Sockets->CreateSocket(NAME_Stream, Description, FNetworkProtocolTypes::IPv4);
        if (!bValid || !Socket || !Socket->SetNonBlocking(true) || !Socket->Bind(*Address) || !Socket->Listen(2))
        {
            UE_LOG(LogMinecraftBridge, Error, TEXT("Could not listen on 127.0.0.1:%d (socket error %d)."),
                LocalPort, int32(Sockets->GetLastErrorCode()));
            CloseSocket(Socket);
        }
        return Socket;
    }

    double Percentile(const TArray<double>& Sorted, double Fraction)
    {
        return Sorted.IsEmpty() ? 0.0 : Sorted[FMath::CeilToInt(Sorted.Num() * Fraction) - 1];
    }
}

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
#if PLATFORM_WINDOWS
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
        Weather->Bridge = this;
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
    RasterSharedState = MakeShared<BridgeRaster::FSharedRenderState>();
    RasterFloodfill = MakeUnique<FBridgeRasterFloodfill>(GetWorld(), RasterSharedState.ToSharedRef());
    RasterIndirect = MakeUnique<FBridgeRasterIndirect>(GetWorld(), RasterSharedState.ToSharedRef());
    RasterVolumetrics = MakeUnique<FBridgeRasterVolumetrics>(GetWorld(), RasterSharedState.ToSharedRef());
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
        CameraIntervals.Reserve(256);
        LookRoundTrips.Reserve(256);
    }
#if PLATFORM_WINDOWS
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
    PerfCapture.CancelIfRunning();
    if (bSingleWindow && Client)
    {
        DrainCloseOnShutdown();
    }
    Disconnect();
#if PLATFORM_WINDOWS
    FWorldDelegates::OnWorldPostActorTick.Remove(LodPostActorTickHandle);
    if (LodContract) LodContract->EndCapture(false, TEXT("RendererStopped"));
    LodContract.Reset();
#endif
    if (UMinecraftWeatherSubsystem* Weather = GetWorld()->GetSubsystem<UMinecraftWeatherSubsystem>();
        Weather && Weather->Bridge.Get() == this)
    {
        Weather->Bridge.Reset();
    }
    CloseSocket(Listener);
    WaterParticles.Reset();
    WaterOptics.Reset();
    RasterVolumetrics.Reset();
    RasterIndirect.Reset();
    RasterFloodfill.Reset();
    RasterSharedState.Reset();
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
    const double FrameStart = FPlatformTime::Seconds();
    Super::Tick(DeltaSeconds);
    if (bInputWriteFailed)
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
    if (AuxOutbound.Offset > 0 && !FlushAuxOutbound())
    {
        Disconnect();
        return;
    }
    if (AuxOutbound.Offset == 0 && !bCloseSent && !FlushInput(true))
    {
        Disconnect();
        return;
    }
    // Photo mode defers the terrain inbox. Only time during which terrain can advance counts toward its deadlines.
    const double TerrainTickAt = FPlatformTime::Seconds();
    if (LastTerrainEditTickAt > 0.0 && !bTerrainEditClockPaused)
    {
        TerrainEditClock += TerrainTickAt - LastTerrainEditTickAt;
    }
    LastTerrainEditTickAt = TerrainTickAt;
    const UBridgeViewportClient* TerrainViewport = InputViewport.Get();
    bTerrainEditClockPaused = TerrainViewport && TerrainViewport->IsRenderingPhoto();
    PollConnection();
    if (const UBridgeViewportClient* Viewport = InputViewport.Get(); Viewport && Viewport->IsRenderingPhoto())
    {
        // Keep the HUD fences and input heartbeat live while the scene is held still.
        UploadUi();
        PollGpuUi();
        if (AuxOutbound.Offset > 0 && !FlushAuxOutbound())
        {
            Disconnect();
            return;
        }
        if (AuxOutbound.Offset == 0 && !bCloseSent)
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
    if (!PollAtlasCache())
    {
        Disconnect();
        return;
    }
    if (!ShotCapture)
    {
        UpdateFrameRateLimit();
    }
    UploadUi();
    PollGpuUi();
    // A small edit dispatched by this frame's inbox may still be decoding. Give
    // the worker the camera/environment interval, without blocking or running
    // a second harvest. Never defer older work, removals or an atomic group.
    const bool bLateHarvest = DecodeJobs.Num() == 1 && DecodeJobs[0].bUrgent
        && DecodeJobs[0].ReceivedAt >= FrameStart && !DecodeJobs[0].Result.IsReady()
        && PendingSections.IsEmpty() && PendingRemoval.IsEmpty() && TerrainEditBatches.IsEmpty();
    double NearMs = 0.0;
    const auto UploadNear = [&]()
    {
        const double NearStart = FPlatformTime::Seconds();
        const bool bSucceeded = UploadPendingSections(FrameStart);
        NearMs = (FPlatformTime::Seconds() - NearStart) * 1000.0;
        return bSucceeded;
    };
    if (!bLateHarvest && !UploadNear())
    {
        Disconnect();
        return;
    }
    if (ShotCapture)
    {
        ShotCapture->PreFrameTick(*this);
    }
    PresentCamera(DeltaSeconds);
    const double EnvironmentStart = FPlatformTime::Seconds();
    TickEnvironmentEffects(DeltaSeconds);
    const double EnvironmentMs = (FPlatformTime::Seconds() - EnvironmentStart) * 1000.0;
    TickOfflineClipmap();
    ReportSceneStatus();
    UpdateHeldLight();
#if !UE_BUILD_SHIPPING
    if (const UMinecraftWeatherSubsystem* Weather = GetWorld()->GetSubsystem<UMinecraftWeatherSubsystem>())
    {
        PollBridgeWeatherProbe(*Weather, *this);
    }
#endif
    PresentDynamicMeshes();
    PresentApiLights(DeltaSeconds);
    PresentBeaconBeams();
    if (bLateHarvest && !UploadNear())
    {
        Disconnect();
        return;
    }
    if (LightingLod) LightingLod->BeginFrame(*this, DeltaSeconds);
    UpdatePointLights();
    TickPointLightFades(DeltaSeconds);
    if (LightingLod) LightingLod->FinishFrame(*this, DeltaSeconds);
    UpdateGlassLighting();
    UpdateRasterPipeline();
    if (GlassCapture)
    {
        GlassCapture->Tick(Environment.IsSet() && CameraFrames > 0 && LoadedSections > 0 &&
            GetPendingSectionCount() == 0 && DecodeJobs.IsEmpty(), GlassLighting);
    }
    if (AuxOutbound.Offset > 0 && !FlushAuxOutbound())
    {
        Disconnect();
        return;
    }
    if (AuxOutbound.Offset == 0 && !bCloseSent)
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
        PerfCapture.FrameEnd(SceneSerial, LastCameraSequence, (FPlatformTime::Seconds() - FrameStart) * 1000.0,
            NearMs, EnvironmentMs);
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
    Listener = ListenOnLoopback(WorldPort, TEXT("Minecraft Bridge"));
    if (!Listener)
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
        Listener->GetAddress(*Address);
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
    bool bPending = false;
    if (Listener && !Client && Listener->HasPendingConnection(bPending) && bPending)
    {
        Client.Socket = Listener->Accept(TEXT("Minecraft Bridge Client"));
        if (Client)
        {
            if (!Client.Socket->SetNonBlocking(true))
            {
                Disconnect();
                return;
            }
            Client.Socket->SetNoDelay(true);
            ConnectionStartedAt = FPlatformTime::Seconds();
            UE_LOG(LogMinecraftBridge, Display, TEXT("Minecraft bridge connected."));
        }
    }
    if (Client && !(bProtocolRejected && bSessionReplyPending) && !ReadFrames())
    {
        Disconnect();
    }
    if (Client && !bReady && FPlatformTime::Seconds() - ConnectionStartedAt > 5.0)
    {
        UE_CLOG(!bProtocolRejected, LogMinecraftBridge, Warning, TEXT("Minecraft session handshake timed out."));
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
    constexpr int32 BufferSize = 64 * 1024;
    constexpr int32 MaxDeferredPhotoBytes = 16 * 1024 * 1024;
    uint8 Scratch[BufferSize];
    // Keep draining the control/UI/terrain socket so terrain backlog cannot stall UI or input availability.
    for (int32 Read = 0; Read < 64 &&
        Client.Socket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::Zero()); ++Read)
    {
        int32 Received = 0;
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_ReceiveSocketBytes);
            if (!Client.Socket->Recv(Scratch, sizeof(Scratch), Received) || Received <= 0)
            {
                return false;
            }
        }
        if (bProtocolRejected)
        {
            // Wait only for the peer to read the rejection and close its side.
            continue;
        }
        ReceiveBuffer.Append(Scratch, Received);
        while (ReceiveBuffer.Num() - ReadOffset >= 5)
        {
            const uint8* Frame = ReceiveBuffer.GetData() + ReadOffset;
            const uint32 Size = BridgeWire::ReadBigEndian(Frame);
            if (Size == 0 || Size > BridgeWire::MaxFrame)
            {
                UE_LOG(LogMinecraftBridge, Warning, TEXT("Rejected invalid bridge frame length %u."), Size);
                return false;
            }
            if (ReceiveBuffer.Num() - ReadOffset - 4 < int32(Size))
            {
                break;
            }
            if (Viewport && Viewport->IsRenderingPhoto())
            {
                const EMessage Type = static_cast<EMessage>(Frame[4]);
                if (Type != EMessage::Ui && Type != EMessage::GpuUi && Type != EMessage::InputAvailability &&
                    Type != EMessage::PerfCaptureControl)
                {
                    // Atlas reloads and world changes expect immediate replies or change the scene identity.
                    if (Type == EMessage::World || Type == EMessage::Close || Type == EMessage::RuntimePresentation ||
                        Type == EMessage::AtlasSpriteBounds || Type == EMessage::AtlasReference ||
                        Type == EMessage::AtlasUse || Type == EMessage::AtlasRows || Type == EMessage::ClipmapBlockTextures ||
                        DeferredPhotoFrames.Num() + 4 + int32(Size) > MaxDeferredPhotoBytes)
                    {
                        Viewport->CancelPhoto(TEXT("Minecraft scene changed"));
                        if (!ReplayPhotoFrames())
                        {
                            return false;
                        }
                    }
                    else
                    {
                        DeferredPhotoFrames.Append(Frame, 4 + int32(Size));
                        ReadOffset += 4 + int32(Size);
                        continue;
                    }
                }
            }
            if (!ApplyFrame(Frame + 4, int32(Size)))
            {
                UE_LOG(LogMinecraftBridge, Warning, TEXT("Rejected bridge message type %u."), uint32(Frame[4]));
                return false;
            }
            if (bProtocolRejected)
            {
                ReceiveBuffer.Reset();
                ReadOffset = 0;
                return true;
            }
            ReadOffset += 4 + int32(Size);
        }
        if (ReadOffset == ReceiveBuffer.Num())
        {
            ReceiveBuffer.Reset();
            ReadOffset = 0;
        }
        else if (ReadOffset >= BufferSize)
        {
            ReceiveBuffer.RemoveAt(0, ReadOffset, EAllowShrinking::No);
            ReadOffset = 0;
        }
    }
    return true;
}

bool ABridgeViewer::ReplayPhotoFrames()
{
    for (int32 Offset = 0; Offset < DeferredPhotoFrames.Num();)
    {
        const uint8* Frame = DeferredPhotoFrames.GetData() + Offset;
        const int32 Size = int32(BridgeWire::ReadBigEndian(Frame));
        if (!ApplyFrame(Frame + 4, Size))
        {
            UE_LOG(LogMinecraftBridge, Warning, TEXT("Rejected deferred bridge message type %u."), uint32(Frame[4]));
            return false;
        }
        Offset += 4 + Size;
    }
    DeferredPhotoFrames.Empty();
    return true;
}

bool ABridgeViewer::ApplyFrame(const uint8* Data, int32 Size)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_ApplyWireFrame);
    const auto Type = static_cast<BridgeWire::EMessage>(Data[0]);
    BridgeWire::FReader Reader{Data + 1};
    --Size;
    if (!bReady)
    {
        return bSessionResetReceived
            ? Type == BridgeWire::EMessage::ControlShm && ApplyControlShm(Reader, Size)
            : Type == BridgeWire::EMessage::Reset && ApplyReset(Reader, Size);
    }
    switch (Type)
    {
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
        case BridgeWire::EMessage::WaterBodies: return ApplyWaterBodies(Reader, Size);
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
            if (const auto Reply = PerfCapture.Handle(Control, Viewport && Viewport->IsRenderingPhoto(), SessionNonce);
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
            if (bSingleWindow) RequestEngineExit(TEXT("Minecraft quit"));
            return true;
        default: return false;
    }
}

bool ABridgeViewer::ApplyReset(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != ResetPayloadBytes || Reader.U32() != Magic)
    {
        return false;
    }
    const uint32 PeerVersion = Reader.U32();
    const uint64 High = Reader.U32();
    SessionNonce = (High << 32) | Reader.U32();
    if (PeerVersion != Version)
    {
        UE_LOG(LogMinecraftBridge, Error, TEXT("Minecraft bridge protocol mismatch: Fabric=%u, renderer=%u."),
            PeerVersion, Version);
        bProtocolRejected = true;
        EncodeSessionReply();
        return true;
    }
    bSessionResetReceived = true;
    return true;
}

void ABridgeViewer::EncodeSessionReply()
{
    using namespace BridgeWire;
    WriteBigEndian(SessionReply, 1 + ResetPayloadBytes);
    SessionReply[4] = uint8(EMessage::Reset);
    WriteBigEndian(SessionReply + 5, Magic);
    WriteBigEndian(SessionReply + 9, Version);
    WriteBigEndian(SessionReply + 13, uint32(SessionNonce >> 32));
    WriteBigEndian(SessionReply + 17, uint32(SessionNonce));
    SessionReplyOffset = 0;
    bSessionReplyPending = true;
}

bool ABridgeViewer::FlushSessionReply()
{
    if (!bSessionReplyPending)
    {
        return true;
    }
    int32 Sent = 0;
    if (!Client->Send(SessionReply + SessionReplyOffset, int32(sizeof(SessionReply)) - SessionReplyOffset, Sent))
    {
        return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode() == SE_EWOULDBLOCK;
    }
    SessionReplyOffset += Sent;
    bSessionReplyPending = SessionReplyOffset < int32(sizeof(SessionReply));
    // An immediate close with an unread ControlShm frame can reset the socket and lose the diagnostic.
    return !bProtocolRejected || bSessionReplyPending || Client.Socket->Shutdown(ESocketShutdownMode::Write);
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
    bInputDirty = true;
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
        bInputDirty = true;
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
    int64 WorldSeed = 0;
    if (Size >= 21)
    {
        const uint8 HasSeedByte = Reader.Byte();
        if (HasSeedByte > 1) return false;
        bHasWorldSeed = HasSeedByte != 0;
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
    SceneSerial = Serial;
    ReadyScene = 0;
    DebugStats = {};
    DebugPanelBottom = 0;
    NextDebugSample = 0;
    InputLook = FVector2f::ZeroVector;
    InputEvents.Reset();
    FileDropBytes.Reset();
    FileDropOffset = 0;
    bInputDirty = true;
    bLocalLookSynced = false;
    bLocalLookDirty = false;
    LastAckOverrideEpoch = 0;
    LastTeleportEpoch = 0;
    EyeMotion = {};
    ResetVisualEffectsState();
    RequestCameraCut();
    bHadLocalCamera = bHasAuthoritativeCamera = false;
    PublishLocalLook(0, false);
    MinY = NewMinY;
    Height = NewHeight;
    ClearTerrain();
    bOptimizeNearBridge = CVarNearBridgeOptimizedPipeline.GetValueOnGameThread() != 0;
    UE_LOG(LogMinecraftBridge, Display, TEXT("NearBridge OptimizedPipeline=%d scene=%u."), int32(bOptimizeNearBridge), SceneSerial);
    OfflineSaveDirectory = MoveTemp(SaveDirectory);
    OfflineDimension = MoveTemp(Dimension);
    TArray<FString> AdditionalOrbitDimensions;
    if (GConfig)
    {
        GConfig->GetArray(TEXT("VoxGlint.Space"), TEXT("AdditionalDimensions"), AdditionalOrbitDimensions, GEngineIni);
    }
    bDimensionAllowsOrbit = Height > 0 && BridgeScene::AllowsOrbit(OfflineDimension, AdditionalOrbitDimensions);
    OfflineWorldEpoch = Height > 0 ? Serial : 0;
    bTrackOfflineChunks = Height > 0;
    if (EndShellLod)
    {
        EndShellLod->SetWorldSeed(WorldSeed, bHasWorldSeed);
    }
    if (PendingEnvironment && PendingEnvironment->Scene <= SceneSerial)
    {
        if (PendingEnvironment->Scene == SceneSerial && Height != 0)
        {
            PresentEnvironment(*PendingEnvironment);
        }
        PendingEnvironment.Reset();
    }
    ResetCameraTrace();
    CameraFrames = SectionFrames = DropFrames = SectionRebuilds = 0;
    CameraPositionMC = CameraForwardMC = FVector::ZeroVector;
    UE_LOG(LogMinecraftBridge, Display, TEXT("World %u: minY=%d height=%d hasSeed=%d seed=%lld."),
        SceneSerial, MinY, Height, bHasWorldSeed ? 1 : 0, WorldSeed);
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
    if (!ControlShm.Map(ControlId, SessionNonce) || !TerrainShm.Map(TerrainId, SessionNonce))
    {
        UE_LOG(LogMinecraftBridge, Error, TEXT("Could not map Minecraft control and terrain shared memory (protocol %u)."),
            BridgeWire::Version);
        return false;
    }
    DynamicCapabilities = BridgeShm::CapApiLights | BridgeShm::CapExtendedDynamicLimits | BridgeShm::CapWaterBodies;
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
    ControlShm.AdvertiseCapabilities(DynamicCapabilities | BridgeShm::CapWaterBubbles | BridgeShm::CapCoveredFaceLights |
        BridgeShm::CapVegetationShading | BridgeShm::CapMaterialLights | BridgeShm::CapTextureEmission |
        BridgeShm::CapGlassLighting | BridgeShm::CapMineralGlow | BridgeShm::CapBeaconBeams |
        (HybridLava.GetValueOnGameThread() ? (BridgeShm::CapLava | BridgeShm::CapLavaFlow) : 0) |
        BridgeShm::CapSmallEmitterFaces | BridgeShm::CapInnerFoliageFaces | BridgeShm::CapDynamicRenderStates |
        BridgeShm::CapDynamicSpecialMaterials | BridgeShm::CapTerrainEditBatch | BridgeShm::CapWorldSave |
        BridgeShm::CapClipmapSettings | BridgeShm::CapNetherAtmosphere | BridgeShm::CapLodContract | BridgeShm::CapDirtyChunks |
        BridgeShm::CapVisualEffectsShm | BridgeShm::CapCameraBobRigid | BridgeShm::CapScreenEffectsV1 |
        BridgeShm::CapExtendedAtlas | BridgeShm::CapRuntimePresentation | BridgeShm::CapClipmapMaterialLookup |
        BridgeShm::CapPerfCaptureControl | BridgeShm::CapAtlasSpriteBounds | LodCapabilities |
        (ControlShm.HasSelectionOutline() ? BridgeShm::CapSelectionOutline : 0));
    EncodeSessionReply();
    bReady = true;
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
    if (!VisualEffectsShm.Map(VisualId, SessionNonce, MappingBytes))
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
    VisualEffectClock = 0.0f;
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
    if (Next.WorldSerial != SceneSerial || Height == 0)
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
    constexpr double MinTeleportDistanceBlocks = 10.0;
    if (ExposureSim.PreviousEyeMC &&
        FVector::DistSquared(*ExposureSim.PreviousEyeMC, EyeMC) > FMath::Square(MinTeleportDistanceBlocks))
    {
        ExposureSim.bResetExposureSmoothing = true;
    }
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
    if (McState.WorldSerial != SceneSerial || Height == 0)
    {
        bLocalLookSynced = false;
        bLocalLookDirty = false;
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
    if (!bLocalLookSynced || McState.OverrideEpoch > LastAckOverrideEpoch)
    {
        const bool bCorrection = PerfCapture.IsCapturing() && bLocalLookSynced;
        const float PreviousYaw = LocalYawDeg;
        const float PreviousPitch = LocalPitchDeg;
        LocalYawDeg = FMath::IsFinite(McState.ForcedYaw) ? McState.ForcedYaw : 0.0f;
        LocalPitchDeg = FMath::IsFinite(McState.ForcedPitch) ? FMath::Clamp(McState.ForcedPitch, -90.0f, 90.0f) : 0.0f;
        if (bCorrection)
        {
            const double YawDelta = FMath::FindDeltaAngleDegrees(PreviousYaw, LocalYawDeg);
            const double PitchDelta = double(LocalPitchDeg) - PreviousPitch;
            PerfCapture.Mark(FBridgePerfCommand::EStage::LookCameraCorrection, SceneSerial, McState.OverrideEpoch,
                InputCapture, 0, FMath::Sqrt(YawDelta * YawDelta + PitchDelta * PitchDelta));
        }
        PerfCapture.ResolveLocalLook(false);
        LastAckOverrideEpoch = McState.OverrideEpoch;
        bLocalLookSynced = true;
        bLocalLookDirty = true;
        if (InputCapture != 0 && bGameplayLook)
        {
            PublishLocalLook(0, true);
        }
    }
    else if (!bGameplayLook)
    {
        if (FMath::IsFinite(McState.ForcedYaw))
        {
            LocalYawDeg = McState.ForcedYaw;
        }
        if (FMath::IsFinite(McState.ForcedPitch))
        {
            LocalPitchDeg = FMath::Clamp(McState.ForcedPitch, -90.0f, 90.0f);
        }
    }
}

bool ABridgeViewer::IsZeroLatencyLookReady() const
{
    return ControlShm.IsMapped() && bHasMcState && McState.WorldSerial == SceneSerial && Height != 0 &&
        InputCapture != 0 && bLocalLookSynced && (McState.Flags & BridgeShm::FlagGameplayLook) != 0 &&
        !bForceAuthoritativeCamera && McState.MouseFactor > 0.0 && FMath::IsFinite(McState.MouseFactor);
}

void ABridgeViewer::PublishLocalLook(uint32 LookSerial, bool bActive)
{
    if (!ControlShm.IsMapped())
    {
        return;
    }
    BridgeShm::FUeToMcLook Look{};
    Look.AckOverrideEpoch = LastAckOverrideEpoch;
    Look.TimestampNs = uint64(FPlatformTime::Seconds() * 1e9);
    Look.WorldSerial = SceneSerial;
    Look.CaptureId = InputCapture;
    Look.LookSerial = LookSerial;
    Look.Yaw = LocalYawDeg;
    Look.Pitch = LocalPitchDeg;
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
    uint64 Sequence = LastCameraSequence;
    if (ControlShm.PollCamera(NextPose, Sequence))
    {
        const uint32 Serial = ReadBigEndian(NextPose.Bytes);
        if (Serial == SceneSerial && Height != 0)
        {
            if (!ApplyCamera(NextPose, !bZeroLatency))
            {
                UE_LOG(LogMinecraftBridge, Warning, TEXT("Rejected invalid shared camera pose."));
                Disconnect();
                return;
            }
            if (bTrace && bHasAuthoritativeCamera)
            {
                CameraCoalescedPoses += uint32((Sequence - LastCameraSequence) / 2 - 1);
            }
            LastAuthoritativeCamera = NextPose;
            bHasAuthoritativeCamera = true;
            bNewPose = !bZeroLatency || LocalPlayerView == ELocalPlayerView::World;
        }
        // A pose may arrive before its reliable World message. Leave it available for the next frame.
        if (int32(Serial - SceneSerial) <= 0)
        {
            LastCameraSequence = Sequence;
        }
    }
    bZeroLatency = bZeroLatency && LocalPlayerView != ELocalPlayerView::World;
    if (!bZeroLatency && bHadLocalCamera && !bNewPose && bHasAuthoritativeCamera)
    {
        ApplyCamera(LastAuthoritativeCamera, true, false);
        bNewPose = true;
    }
    bHadLocalCamera = bZeroLatency;
    const bool bHasCamDelta = bHasVisualEffects && VisualEffects.WorldSerial == SceneSerial &&
        (VisualEffects.Flags & BridgeShm::VfxFlagCamDeltaValid) != 0;
    if (bZeroLatency)
    {
        const double Now = FPlatformTime::Seconds();
        const bool bShmEye = (McState.Flags & BridgeShm::FlagHasEyePose) != 0 &&
            FMath::IsFinite(McState.EyeX) && FMath::IsFinite(McState.EyeY) && FMath::IsFinite(McState.EyeZ);
        const FVector PreviousPositionMC = CameraPositionMC;
        if (EyeMotion.HasPose())
        {
            CameraPositionMC = EyeMotion.Sample(Now);
            if (bHasCamDelta)
            {
                CameraPositionMC += FVector(VisualEffects.CamPosDeltaX, VisualEffects.CamPosDeltaY, VisualEffects.CamPosDeltaZ);
            }
        }
        else if (bShmEye)
        {
            CameraPositionMC = FVector(McState.EyeX, McState.EyeY, McState.EyeZ);
        }
        if (CameraFrames > 0 || EyeMotion.HasPose() || bShmEye)
        {
            FVector ForwardMC, ForwardUE, UpUE;
            BridgeShm::ComputeCameraVectors(LocalYawDeg, LocalPitchDeg, ForwardMC, ForwardUE, UpUE);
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
            CameraForwardMC = ForwardMC;
            CameraBasePosUE = BridgeWire::ToUnreal(CameraPositionMC.X, CameraPositionMC.Y, CameraPositionMC.Z) * BridgeWire::BlockSize;
            CameraBaseQuatUE = BaseQuatUE;
            bHasCameraBasePose = true;
            UCameraComponent* CameraComponent = Camera->GetCameraComponent();
            const float Aspect = bSingleWindow ? CameraComponent->AspectRatio : McState.AspectRatio;
            if (McState.VerticalFov > 0.1f && McState.VerticalFov < 179.0f &&
                (bSingleWindow ? Aspect > 0.0f && FMath::IsFinite(Aspect) : Aspect >= 0.1f && Aspect <= 10.0f))
            {
                const double HalfHorizontalFov = FMath::Atan(
                    FMath::Tan(FMath::DegreesToRadians(McState.VerticalFov * 0.5)) * Aspect);
                CameraComponent->SetFieldOfView(FMath::RadiansToDegrees(2.0 * HalfHorizontalFov));
                if (!bSingleWindow)
                {
                    CameraComponent->SetAspectRatio(Aspect);
                }
            }
            if (CameraFrames == 0 && (EyeMotion.HasPose() || bShmEye))
            {
                ++CameraFrames;
            }
            if (bLocalLookDirty || !CameraPositionMC.Equals(PreviousPositionMC, 1e-6))
            {
                bNewPose = true;
                bLocalLookDirty = false;
            }
        }
    }
    if (Camera && bHasCameraBasePose)
    {
        FVector BobPosUE = FVector::ZeroVector;
        FQuat BobQuatUE = FQuat::Identity;
        const bool bUseBob = bHasVisualEffects && VisualEffects.WorldSerial == SceneSerial &&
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
        const FVector EffPos = CameraBasePosUE + CameraBaseQuatUE.RotateVector(InvBobPos);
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
        const FVector Feet = bZeroLatency ? CameraPositionMC + PlayerEyeOffsetMC : PlayerFeetMC;
        LocalPlayerRoot->SetRelativeLocation(ToUnreal(Feet.X, Feet.Y, Feet.Z) * BlockSize);
    }
    if (bTrace && CameraFrames > 0)
    {
        ++CameraRenderFrames;
        CameraReuseFrames += !bNewPose;
        const double Now = FPlatformTime::Seconds();
        if (LastLookInputAt > 0 && Now - LastLookInputAt <= 0.1)
        {
            ++CameraDuringLookFrames;
            CameraDuringLookReuseFrames += !bNewPose;
        }
    }
    if (ShotCapture && ShotCapture->ApplyCameraOverride(*this))
    {
        bNewPose = true;
    }
    TickBlockEffects();
}

void ABridgeViewer::UpdateHandPresentation()
{
    if (!Camera)
    {
        return;
    }
    if (bHasVisualEffects && VisualEffects.WorldSerial == SceneSerial)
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
        for (const auto& Draw : DynamicSpaces[BridgeWire::DynamicHand].Presented)
        {
            if (UProceduralMeshComponent* Component = DynamicComponents.FindRef(Draw.Key))
            {
                Component->SetVisibility(bShowHand);
            }
        }
    }
}

bool ABridgeViewer::ShouldRender3dCrosshair() const
{
    return bHasVisualEffects && VisualEffects.WorldSerial == SceneSerial && Height > 0 && Camera &&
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
        ShotCapture->CaptureViewportFrame(*this, InViewport);
    }
}

bool ABridgeViewer::ApplyCamera(const BridgeShm::FCameraSample& Sample, bool bApplyTransform, bool bNewSample)
{
    using namespace BridgeWire;
    FReader Reader{Sample.Bytes};
    if (Reader.U32() != SceneSerial || Height == 0)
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
    const bool bValidAspect = bSingleWindow ? Aspect > 0.0f && FMath::IsFinite(Aspect) : Aspect >= 0.1f && Aspect <= 10.0f;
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
    if (bUseAspect && (bApplyTransform || LocalPlayerView == ELocalPlayerView::World || bSingleWindow))
    {
        UE_CLOG(bTrace && CameraAspectGeneration != Generation, LogMinecraftBridge, Display,
            TEXT("Minecraft camera viewport generation=%u aspect=%.6f."), Generation, Aspect);
        CameraAspectGeneration = Generation;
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
        CameraPositionMC = EyeMC;
        CameraForwardMC = FVector(ForwardX, ForwardY, ForwardZ);
        CameraBasePosUE = ToUnreal(X, Y, Z) * BlockSize;
        CameraBaseQuatUE = FRotationMatrix::MakeFromXZ(Forward, Up).ToQuat();
        bHasCameraBasePose = true;
        Camera->SetActorLocationAndRotation(CameraBasePosUE, CameraBaseQuatUE);
        const double HalfHorizontalFov = FMath::Atan(
            FMath::Tan(FMath::DegreesToRadians(VerticalFov * 0.5)) * CameraComponent->AspectRatio);
        CameraComponent->SetFieldOfView(FMath::RadiansToDegrees(2.0 * HalfHorizontalFov));
    }
    else if (CameraFrames == 0 && !EyeMotion.HasPose())
    {
        CameraPositionMC = FVector(X, Y, Z);
    }
    CameraFrames += bNewSample;
    if ((bTrace || PerfCapture.IsCapturing()) && bNewSample)
    {
        const double Now = FPlatformTime::Seconds();
        if (bTrace && LastCameraAppliedAt > 0)
        {
            CameraIntervals.Add((Now - LastCameraAppliedAt) * 1000.0);
        }
        LastCameraAppliedAt = Now;
        if (LookSerial != 0 && LookCapture == InputCapture && LookSerial != LastCameraLookSerial)
        {
            const FLookStamp& Stamp = LookStamps[LookSerial % UE_ARRAY_COUNT(LookStamps)];
            if (Stamp.Serial == LookSerial)
            {
                const double DurationMs = (Now - Stamp.At) * 1000.0;
                if (bTrace) LookRoundTrips.Add(DurationMs);
                if (PerfCapture.IsCapturing()) PerfCapture.LookAck(SceneSerial, LookSerial, DurationMs, LookCapture);
            }
            LastCameraLookSerial = LookSerial;
        }
    }
    return true;
}

void ABridgeViewer::Disconnect()
{
    if (ExternalLod) ExternalLod->Stop();
    ExternalLod.Reset();
    ExternalLodMappingId.Invalidate();
    bExternalLodVoxyModels = false;
    PerfCapture.CancelIfRunning();
    PendingPerfResult.Reset();
    const bool bExpected = bPresentationDetaching;
    if (UBridgeViewportClient* Viewport = InputViewport.Get())
    {
        Viewport->CancelPhoto(TEXT("Minecraft disconnected"));
        Viewport->ReleaseControl(TEXT("connection closed"));
        Viewport->ResetMinecraftPresentation();
        if (bRuntimePresentation)
        {
            Viewport->HoldMinecraftWorld(true);
        }
    }
    UE_CLOG(Client && bExpected, LogMinecraftBridge, Display, TEXT("VoxGlint presentation session retired."));
    UE_CLOG(Client && !bExpected, LogMinecraftBridge, Display, TEXT("Minecraft bridge disconnected."));
    CloseSocket(Client.Socket);
    ResetAuxOutbound();
    bReady = bSessionResetReceived = bSessionReplyPending = bProtocolRejected = false;
    bReceivedClipmapSettings = false;
    SessionNonce = LastCameraSequence = LastTerrainToken = 0;
    ConnectionStartedAt = 0;
    SessionReplyOffset = 0;
    TerrainShm.Unmap();
    bHadLocalCamera = bHasAuthoritativeCamera = false;
    bWindowReceived = bSingleWindow = false;
    bCloseSent = false;
    bRuntimePresentation = bPresentationGranted = bPresentationDetaching = false;
    PresentationTransition = 0;
    EncodedCandidateTransition = 0;
    bCandidateEncoded = bCandidateSent = false;
    PresentationReplyOffset = sizeof(PresentationReply);
    MinY = Height = 0;
    ObservedViewportSize = FIntPoint::ZeroValue;
    ReportedViewport = SceneSerial = ReadyScene = 0;
    PresentingWindow = 0;
    ReleasedUiSlots = 0;
    PendingUiSlot = INDEX_NONE;
    PendingUiGeneration = UiTextureGeneration = CameraAspectGeneration = 0;
    PendingCpuHudCounter = UploadedCpuHudCounter = 0;
    ResetGpuUi();
    PublishLocalLook(0, false);
    ControlShm.Unmap();
    DynamicCapabilities = 0;
    VisualEffectsShm.Unmap();
    ResetVisualEffectsState();
    McState = {};
    bHasMcState = bLocalLookSynced = bLocalLookDirty = false;
    LastAckOverrideEpoch = 0;
    LastTeleportEpoch = 0;
    EyeMotion = {};
    LocalYawDeg = LocalPitchDeg = 0.0f;
    if (UiMemory)
    {
        FPlatformMemory::UnmapNamedSharedMemoryRegion(UiMemory);
        UiMemory = nullptr;
    }
    UiMemoryId.Invalidate();
    LastTraceUiFrames = 0;
    LastTraceAt = UiReadbackMs = UiUploadMs = 0;
    InputMode = BridgeWire::EInputMode::Unavailable;
    InputCapture = 0;
    InputLook = FVector2f::ZeroVector;
    InputEvents.Reset();
    bInputDirty = bInputPending = bInputWriteFailed = false;
    InputOffset = 0;
    NextLookSerial = EncodedLookSerial = 0;
    NextInputHeartbeat = 0;
    DebugStats = {};
    DebugPanelBottom = 0;
    NextDebugSample = 0;
    ReceiveBuffer.Reset();
    DeferredPhotoFrames.Empty();
    ReadOffset = 0;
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
    PendingEnvironment.Reset();
    ClearTerrain();
    TerrainReleases.Reset();
    EncodedTerrainReleaseCount = 0;
    ResetCameraTrace();
    UiTexture = nullptr;
    SectionFrames = DropFrames = CameraFrames = UiFrames = SectionRebuilds = 0;
    CameraPositionMC = CameraForwardMC = FVector::ZeroVector;
}

void ABridgeViewer::ClearTerrain()
{
    TerrainWeatherBinding.Invalidate();
    bDimensionAllowsOrbit = false;
    ResetOfflineClipmap();
    ResetAtlasOffer();
    ResetBlockEffects();
    GlassLighting.Reset();
    if (RasterFloodfill) RasterFloodfill->Reset();
    if (RasterIndirect) RasterIndirect->Reset();
    if (RasterVolumetrics) RasterVolumetrics->Reset();
    if (EndShellLod) EndShellLod->ResetWorld();
    if (WaterOptics) WaterOptics->Reset();
    if (WaterParticles) WaterParticles->Reset();
    ResetEnvironment();
    ResetDynamicMeshes();
    ApiLights.Reset();
    ResetBeaconBeams();
    for (const auto& Pair : TerrainRegions)
    {
        Pair.Value->DestroyComponent();
    }
    TerrainRegions.Reset();
    bSpaceTerrainHidden = false;
    LoadedSections = 0;
    TerrainColumns.Reset();
    ClearPendingSections();
    PendingRemoval.Reset();
    DecodingSections.Reset();
    PreviousNearPriorityEye.Reset();
    for (FBridgeTerrainAtlasUpload& Atlas : TerrainAtlases)
    {
        Atlas = {};
    }
    AtlasPatchFrames = BlockAtlasPatchRegions = DynamicAtlasPatchRegions = BlockAtlasPatchMips = 0;
    AtlasPatchPixelBytes = 0;
    bSceneMeshesReceived = false;
    TerrainMaterials.Reset();
    // The optional bounds belong to this scene, even when the GPU atlases can be reused.
    AtlasBoundsTexture = nullptr;
    AtlasSpriteBounds.Empty();
    BridgeQuality::SetTerrainAtlasStatus(TEXT("inactive"), 0, 0, 0);
    AtlasBoundsSize = FIntPoint::ZeroValue;
    AtlasBoundsMips = 0;
}

void ABridgeViewer::SetNearTerrainHiddenForSpace(bool bHideNearTerrain)
{
    if (bSpaceTerrainHidden == bHideNearTerrain)
        return;

    bSpaceTerrainHidden = bHideNearTerrain;
    for (const auto& Pair : TerrainRegions)
    {
        Pair.Value->SetVisibility(!bHideNearTerrain);
    }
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
    ControlShm.WriteOutputFps(BridgeQuality::ShowUeFps() ? SceneSerial : 0, PresentedFPS.Get(RenderedFPS));
    DebugStats.LoadedSections = LoadedSections;
    DebugStats.LoadedRegions = TerrainRegions.Num();
    DebugStats.PendingSections = GetPendingSectionCount();
    DebugStats.ReceivedColumns = uint16(TerrainColumns.Num());
    McTerrain::TraceRayTracingRegions(Now, SceneSerial, TerrainRegions.Num(), LoadedSections,
        DebugStats.PendingSections, SectionRebuilds, DropFrames);
    bInputDirty = true;
}

void ABridgeViewer::SetDebugPanelBottom(uint16 Bottom)
{
    if (DebugPanelBottom != Bottom)
    {
        DebugPanelBottom = Bottom;
        bInputDirty = true;
    }
}

void ABridgeViewer::ResetCameraTrace()
{
    PerfCapture.ResetSceneTiming();
    CameraIntervals.Reset();
    LookRoundTrips.Reset();
    CameraRenderFrames = CameraReuseFrames = CameraCoalescedPoses = 0;
    CameraDuringLookFrames = CameraDuringLookReuseFrames = 0;
    LastCameraAppliedAt = LastLookInputAt = PendingLookInputAt = EncodedLookInputAt = 0;
    PerfCapture.ResolveLocalLook(false);
    PendingRemoteLookCounter = 0;
    LastCameraLookSerial = 0;
    for (FLookStamp& Stamp : LookStamps)
    {
        Stamp = {};
    }
}

void ABridgeViewer::Trace()
{
    const double Now = FPlatformTime::Seconds();
    if (!bTrace || !bReady || Now < NextTraceAt)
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
                SceneSerial, AtlasPatchFrames, BlockAtlasPatchRegions, DynamicAtlasPatchRegions, BlockAtlasPatchMips,
                AtlasPatchPixelBytes);
        }
        const auto& World = DynamicSpaces[BridgeWire::DynamicWorld];
        const auto& Hand = DynamicSpaces[BridgeWire::DynamicHand];
        const auto& Player = DynamicSpaces[BridgeWire::DynamicLocalPlayer];
        UE_LOG(LogMinecraftBridge, Display,
            TEXT("DynamicMeshes scene=%u worldBatches=%u worldInstances=%d worldMeshes=%u handBatches=%u handInstances=%d handMeshes=%u playerBatches=%u playerInstances=%d playerMeshes=%u playerView=%u textures=%d draws=%d"),
            SceneSerial, World.BatchFrames, World.LastInstances, World.MeshFrames,
            Hand.BatchFrames, Hand.LastInstances, Hand.MeshFrames, Player.BatchFrames, Player.LastInstances, Player.MeshFrames,
            uint8(LocalPlayerView), DynamicTextures.Num(), DynamicComponents.Num());
    }
    TraceGpuUi(Now);
    const double UiFps = LastTraceAt == 0 ? 0 : (UiFrames - LastTraceUiFrames) / (Now - LastTraceAt);
    LastTraceUiFrames = UiFrames;
    LastTraceAt = Now;
    UE_LOG(LogMinecraftBridge, Display,
        TEXT("Live chunks=%d sections=%d drops=%d cameras=%d ui=%d uiFps=%.1f uiSize=%dx%d readbackMs=%.2f uploadPrepMs=%.2f meshes=%d regions=%d uploads=%d pending=%d pos=(%.3f,%.3f,%.3f) forward=(%.3f,%.3f,%.3f) ueFps=%.1f ueFrameMs=%.2f"),
        TerrainColumns.Num(), SectionFrames, DropFrames, CameraFrames, UiFrames, UiFps,
        UiTexture ? UiTexture->GetSizeX() : 0, UiTexture ? UiTexture->GetSizeY() : 0, UiReadbackMs, UiUploadMs,
        LoadedSections, TerrainRegions.Num(), SectionRebuilds, GetPendingSectionCount(), CameraPositionMC.X, CameraPositionMC.Y, CameraPositionMC.Z,
        CameraForwardMC.X, CameraForwardMC.Y, CameraForwardMC.Z,
        DebugStats.FrameMs > 0 ? 1000.0 / DebugStats.FrameMs : 0, DebugStats.FrameMs);
    TraceEnvironment();
    if (CameraRenderFrames > 0)
    {
        CameraIntervals.Sort();
        LookRoundTrips.Sort();
        UE_LOG(LogMinecraftBridge, Display,
            TEXT("CameraTiming scene=%u frames=%u reused=%u lookFrames=%u lookReused=%u coalesced=%u poseSamples=%d poseP95Ms=%.2f poseMaxMs=%.2f lookSamples=%d lookP50Ms=%.2f lookP95Ms=%.2f lookMaxMs=%.2f lastLookSerial=%u"),
            SceneSerial, CameraRenderFrames, CameraReuseFrames, CameraDuringLookFrames, CameraDuringLookReuseFrames,
            CameraCoalescedPoses, CameraIntervals.Num(), Percentile(CameraIntervals, 0.95),
            CameraIntervals.IsEmpty() ? 0.0 : CameraIntervals.Last(), LookRoundTrips.Num(),
            Percentile(LookRoundTrips, 0.50), Percentile(LookRoundTrips, 0.95),
            LookRoundTrips.IsEmpty() ? 0.0 : LookRoundTrips.Last(), LastCameraLookSerial);
        CameraIntervals.Reset();
        LookRoundTrips.Reset();
        CameraRenderFrames = CameraReuseFrames = CameraCoalescedPoses = 0;
        CameraDuringLookFrames = CameraDuringLookReuseFrames = 0;
    }
}
