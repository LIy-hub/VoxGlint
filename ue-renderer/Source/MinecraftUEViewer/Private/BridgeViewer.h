#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "GameFramework/Actor.h"
#include "AnvilDynamicMaterials.h"
#include "HAL/PlatformMemory.h"
#include "BridgeAtlasReadOwner.h"
#include "BridgeTerrainAtlasAssets.h"
#include "BridgeAtlasInstallState.h"
#include "BridgeAuxOutbound.h"
#include "BridgeApiLights.h"
#include "BridgeAurora.h"
#include "BridgeAtmosphereBus.h"
#include "BridgeLocalClouds.h"
#include "BridgeCycloneRegion.h"
#include "BridgeWeatherEffects.h"
#include "BridgeCameraPostEffects.h"
#include "BridgeWeatherPresentation.h"
#include "BridgeClimateSimulation.h"
#include "BridgePrecipitationColumns.h"
#include "BridgePrecipitationGrid.h"
#include "BridgeDynamicAssets.h"
#include "BridgeEyeMotion.h"
#include "BridgeEndShellLod.h"
#include "BridgeEndSky.h"
#include "BridgeNetherAtmosphere.h"
#include "BridgeGlassLighting.h"
#include "BridgeLavaLighting.h"
#include "BridgeLumenTerrain.h"
#include "BridgeVoxelLighting.h"
#include "BridgeShmProtocol.h"
#include "BridgeSceneEffects.h"
#include "BridgeOfflineTerrainState.h"
#include "BridgeTerrainLeaseBook.h"
#include "BridgeNearTerrainQueue.h"
#include "BridgeTerrainWetnessOwner.h"
#include "BridgeUdsCloud.h"
#include "BridgeUdwWeather.h"
#include "BridgeWaterGridOwner.h"
#include "BridgeWaterInteractions.h"
#include "BridgeFluidHabitat.h"
#include "BridgeWaterSim.h"
#include "BridgeClipmapTextures.h"
#include "BridgeWaterOptics.h"
#include "BridgeLightingLod.h"
#include "BridgeNearLighting.h"
#include "BridgeRasterGroup.h"
#include "BridgeLodContract.h"
#include "BridgePerfCommand.h"
#include "BridgeScenePresentation.h"
#include "BridgeViewportState.h"
#include "BridgeHudState.h"
#include "BridgeGpuHud.h"
#include "BridgeCpuHudResources.h"
#include "BridgeCameraTiming.h"
#include "BridgeCameraPresentationState.h"
#include "BridgeCameraPose.h"
#include "BridgeShotCapture.h"
#include "BridgeWaterParticles.h"
#include "BridgeWire.h"
#include "BridgeSessionState.h"
#include "BridgeSessionSockets.h"
#include "BridgeSessionWriter.h"
#include "BridgeInputOwner.h"
#include "BridgeOutboundTail.h"
#include "BridgeWindowHandoff.h"
#include "ClipmapExternalLod.h"
#include "McTerrainRegionComponent.h"
#include "BridgeTerrainRegions.h"
#include "MinecraftWeatherSubsystem.h"
#include "BridgeSceneTransition.h"
#include "BridgeSceneState.h"
#include "BridgeExposureSimulation.h"
#include "BridgeTerrainPom.h"
#include "BridgeViewer.generated.h"

namespace BridgeDynamic
{
    struct FLimits
    {
        int32 Vertices;
        int32 Instances;
        float Scale;
        bool AcceptsScale(float Value) const { return Value > 0 && Value <= Scale; }
    };
    FLimits Limits(int32 Space, uint64 Capabilities);
}

class ACameraActor;
class AVoxelClipmapActor;
class FBridgeGlassCapture;
class FBridgeShotCapture;
class FViewport;
class UBridgeViewportClient;
class UDirectionalLightComponent;
class UExponentialHeightFogComponent;
class ULocalLightComponent;
class UPointLightComponent;
class URectLightComponent;
class USkyAtmosphereComponent;
class USkyLightComponent;
class UStaticMeshComponent;
class UVolumetricCloudComponent;
class FSocket;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UProceduralMeshComponent;
class UCurveFloat;
class UMinecraftWeatherSubsystem;
class UTexture2D;
class UTextureLightProfile;
class UCanvas;

UCLASS()
class ABridgeViewer : public AActor
{
    GENERATED_BODY()

public:
    ABridgeViewer();
    virtual void BeginPlay() override;
    virtual void Tick(float DeltaSeconds) override;
    virtual void EndPlay(const EEndPlayReason::Type Reason) override;

    bool StartControl();
    void CloseMinecraft();
    void StopControl(const TCHAR* Reason);
    void AddControlLook(float DX, float DY);
    bool AddControlEvent(const BridgeWire::FInputEvent& Event);
    bool AddDroppedFiles(const TArray<FString>& Files);
    bool IsSingleWindow() const { return WindowHandoff.IsSingleWindow(); }
    bool IsGameplayInput() const { return InputState.IsGameplay(); }
    bool IsScreenInput() const { return InputState.IsScreen(); }
    bool IsTextInput() const { return InputState.IsText(); }
    const UTexture2D* GetUiTexture() const;
    bool HasGpuUi() const;
    void RefreshGpuUiForDraw();
    void DrawGpuUi(UCanvas* Canvas, bool bWriteAlpha);
    void DrawCpuUi(UCanvas* Canvas, const UTexture2D& Ui, bool bWriteAlpha);
    bool IsUiOpaque() const { return HudState.IsOpaque(); }
    bool CanDrawHud() const { return HudState.IsOpaque() || MatchesViewportGeneration(ViewportState.GetCameraAspectGeneration()); }

    struct FDebugStats
    {
        float FrameMs = 0;
        float PresentedFPS = 0;
        uint32 LoadedSections = 0;
        uint32 LoadedRegions = 0;
        uint32 PendingSections = 0;
        uint16 ReceivedColumns = 0;
    };
    const FDebugStats& GetDebugStats() const { return DebugStats; }
    uint8 GetViewDistance() const { return ViewDistance; }
    bool IsDrawingTerrain() const { return Height > 0 && CameraPose.Frames() > 0 && !HudState.IsOpaque(); }
    bool IsPhotoReady() const { return IsDrawingTerrain() && RegionOwner.SectionCount() > 0; }
    void StripPhotoWeather(FPostProcessSettings& Settings) const { WeatherEffects.StripLens(Settings); }
    void SetDebugPanelBottom(uint16 Bottom);
    const TOptional<BridgeWire::FEnvironmentState>& GetEnvironmentState() const { return Environment; }
    const FBridgeEndSky* GetEndSky() const { return EndSky && EndSky->GetMaterial() ? &EndSky.GetValue() : nullptr; }
    const TMap<FIntVector, TArray<BridgeWire::FSectionLight>>& GetSectionLights() const { return SectionLights; }
    bool IsShotActive() const;
    bool IsShotHideHud() const;
    bool IsShotHideHand() const;
    void CaptureShotViewportFrame(FViewport* InViewport);
    bool ShouldRender3dCrosshair() const;
    FQuat GetCameraOrientationUE() const;

    // Narrow, synchronous read contract for the world weather facade.
    struct FWeatherSceneRead
    {
        bool bHasWorld = false;
        uint32 Serial = 0;
        TOptional<BridgeWire::FEnvironmentState> State;
    };
    struct FWeatherColumnRead
    {
        uint16 Code = 0;
        int32 TopY = 0;
    };
    FWeatherSceneRead ReadWeatherScene() const;
    FWeatherColumnRead ReadWeatherColumn(int32 BlockX, int32 BlockZ) const;
    uint16 ReadWeatherColumnCode(int32 BlockX, int32 BlockZ) const;
    FMinecraftPrecipitationGrid ReadWeatherGrid() const;
    bool ReadWeatherSurface(FIntPoint Column, int32& TopY,
        EMinecraftPrecipitation& Type, bool& bOpenWater) const;
    uint8 ReadWeatherNearbyMask(FIntPoint Center, int32 RadiusInBlocks) const;

private:
    class FShotHost;

    void OpenListener();
    void PollConnection();
    void PresentCamera(float DeltaSeconds);
    void ResetCameraTrace();
    bool ReadFrames();
    bool ReplayPhotoFrames();
    bool ApplyFrame(const uint8* Data, int32 Size);
    void Disconnect();
    void ClearTerrain(const BridgeSceneTransition::FRecord& Transition);
    bool EnqueueAuxFrame(TArray<uint8>&& FramedBytes);
    bool FlushAuxOutbound();
    void DrainCloseOnShutdown();
    bool CanStartOutboundFrame() const;
    bool CanStartAuxOutbound() const;
    void ResetAuxOutbound();

    bool ApplyReset(BridgeWire::FReader Reader, int32 Size);
    bool ApplyWorld(BridgeWire::FReader Reader, int32 Size);
    bool ApplyWindow(BridgeWire::FReader Reader, int32 Size);
    bool ApplyWindowMode(BridgeWire::FReader Reader, int32 Size);
    bool ApplyRuntimePresentation(BridgeWire::FReader Reader, int32 Size);
    bool FlushPresentationReply();
    bool ApplyVideoSettings(BridgeWire::FReader Reader, int32 Size);
    void UpdateFrameRateLimit();
    bool ApplyAtlasRows(BridgeWire::ETerrainAtlas Kind, BridgeWire::FReader Reader, int32 Size);
    bool ApplyAtlasPatch(BridgeWire::FReader Reader, int32 Size);
    bool ApplyAtlasSpriteBounds(BridgeWire::FReader Reader, int32 Size);
    bool ApplyAtlasReference(BridgeWire::FReader Reader, int32 Size);
    bool ApplyAtlasUse(BridgeWire::FReader Reader, int32 Size);
    bool PollAtlasCache();
    void ResetAtlasOffer();
    void ReleaseReusableTerrainAtlases();
    void SetAtlasReply(BridgeWire::EAtlasCacheStatus Status);
    bool BuildTerrainMaterials();
    bool BuildAtlasBoundsTexture();
    bool FinishTerrainAtlases();
    void RefreshEnvironmentQuality();
    uint32 AppliedQualityRevision = MAX_uint32;
    void UpdateTerrainFiltering();
    bool ApplyTerrainShm(BridgeWire::FReader Reader, int32 Size);
    bool ApplyTerrainEditBatch(BridgeWire::FReader Reader, int32 Size);
    void ReleaseTerrainLease(uint64 Token);
    void CancelPendingSection(const FIntVector& Section, bool bDropped = false);
    void DropSectionEdit(const FIntVector& Section);
    void ClearPendingSections();
    bool IsSectionInWorld(const FIntVector& Section) const;
    static bool DecodeSectionLights(BridgeWire::FReader Reader, int32 Size, uint32 Scene,
        const FIntVector& Section, TArray<BridgeWire::FSectionLight>& OutLights);
    bool ApplySectionGlass(BridgeWire::FReader Reader, int32 Size);
    void UpdateGlassLighting();
    void UpdateRasterPipeline();
    bool ApplyEnvironmentState(BridgeWire::FReader Reader, int32 Size);
    void TickOfflineClipmap();
    bool ApplyExternalLodShm(BridgeWire::FReader Reader, int32 Size);
    void TickExternalClipmap(bool bEnabled, bool bBuiltinAvailable);
    void ResetExternalClipmap();
    void TickClipmapMaterialQueries();
    MinecraftVoxelClipmap::FExternalLodStatus GetExternalClipmapStatus() const;
    void ReportSceneStatus();
    void ResetOfflineClipmap();
    void UnloadOfflineClipmap();
    bool ApplyClipmapSettings(BridgeWire::FReader Reader, int32 Size);
    bool ApplyClipmapBlockTextures(BridgeWire::FReader Reader, int32 Size);
    bool ApplyClipmapMaterialReply(BridgeWire::FReader Reader, int32 Size);
    void UpdateClipmapMaterialTextures();
    bool ApplyLodContractRequest(BridgeWire::FReader Reader, int32 Size);
    bool ApplyLodClientNearState(BridgeWire::FReader Reader, int32 Size);
    bool ApplyDirtyChunkBatch(BridgeWire::FReader Reader, int32 Size);
    void TickLodContract();
    void RefreshOfflineClipmapColumn(FIntPoint Column);
    void RebuildClipmapRing0AtlasIfReady();
    void PushRing0Atlas(AVoxelClipmapActor* Actor, bool& bPushed);
    void PushClipmapRuntimeState(bool bForceRing0Push = false, AVoxelClipmapActor* ExternalActor = nullptr);
    bool HasOfflineEndTerrain() const;
    bool ApplyChunkPrecipitation(BridgeWire::FReader Reader, int32 Size);
    bool ApplyLightningStrike(BridgeWire::FReader Reader, int32 Size);
    void CreateEnvironmentComponents();
    void ConfigureEnvironment();
    void RequestCloudVolumes(bool bCapture);
    bool bCloudVolumesRequested = false;
    void CreateExposureAssets();
    using FRoofSample = FBridgeExposureSimulation::FRoofSample;
    TOptional<FRoofSample> SampleRoofCoverage() const;
    float UpdateCaveOutdoorLighting(float DeltaSeconds, bool bOverworldAir, const TOptional<FRoofSample>& Roof);
    void CheckExposureTeleport(const FVector& EyeMC);
    void UpdateCaveHitLighting(float OutdoorLighting, bool bEnd, bool bNether, const TOptional<FRoofSample>& Roof);
    float SampleWaterSkyExposure() const;
    bool UsesWaterUnderside() const;
    void UpdateExposureSettings(float DeltaSeconds, float EnvBaseEV, bool bOverworld, bool bAir,
        float WaterWeight, float DaylightFill);
    void PresentEnvironment(const BridgeWire::FEnvironmentState& State);
    bool IsEnvironmentClockPaused(uint32 Scene) const;
    void TickEnvironmentEffects(float DeltaSeconds);
    bool TickUdwWeather(bool bClockPaused);
    void UpdateHeldLight();
    FVector ClipHeldLightOffset(const FVector& Anchor, const FVector& Offset) const;
    void ResetEnvironment(const BridgeSceneTransition::FRecord& Transition);
    void SetNearTerrainHiddenForSpace(bool bHideNearTerrain);
    void UpdatePointLights();
    void FinishLightingLodFrame(float DeltaSeconds);
    void BindLightingLodVolume(UVolumeTexture& Volume);
    void TickPointLightFades(float DeltaSeconds);
    void UpdateTerrainLightingParameters();
    void DropPrecipitationChunk(FIntPoint Chunk);
    FBridgeSurfaceWetness::FMoisture SampleTerrainMoisture(const FVector& PositionMC) const;
    bool ApplyChunkWaterBubbles(BridgeWire::FReader Reader, int32 Size);
    uint16 GetPrecipColumnCode(int32 BlockX, int32 BlockZ) const;
    bool SamplePrecipColumn(int32 BlockX, int32 BlockZ, int32& OutTopY, uint8& OutType) const;
    uint8 GetNearbyPrecipitationMask(FIntPoint Center, int32 RadiusInBlocks) const;
    void TickPrecipitation(float DeltaSeconds, bool bUdwPrecipitation);
    void TickLightning(float DeltaSeconds);
    void PushEnvironmentMaterialParameters(float DeltaSeconds, float OrbitNightUnlock);
    void ApplyLightFallback(UMaterialInstanceDynamic& Material, bool bUsesPackedLighting = false) const;
    void TraceEnvironment() const;
    bool ApplyDrop(BridgeWire::FReader Reader, int32 Size);
    bool ApplySceneReady(BridgeWire::FReader Reader, int32 Size);
    bool ApplyCamera(const BridgeShm::FCameraSample& Sample, bool bApplyTransform, bool bNewSample = true);
    bool ApplyCrackAtlas(BridgeWire::FReader Reader, int32 Size);
    bool ApplyCrackUpdate(BridgeWire::FReader Reader, int32 Size);
    void LoadDynamicMaterials();
    bool ApplyDynamicTextureRows(BridgeWire::FReader Reader, int32 Size);
    bool ApplyDynamicTextureEvict(BridgeWire::FReader Reader, int32 Size);
    bool ApplyDynamicMesh(BridgeWire::FReader Reader, int32 Size);
    bool ApplyInstanceBatch(BridgeWire::FReader Reader, int32 Size);
    void PresentDynamicMeshes();
    bool ApplyApiLights(BridgeWire::FReader Reader, int32 Size);
    void PresentApiLights(float DeltaSeconds);
    void ResetDynamicMeshes();
    bool ApplyBeaconBeam(BridgeWire::FReader Reader, int32 Size);
    void PresentBeaconBeams();
    void ResetBeaconBeams();
    void UpdateDynamicLighting();
    bool ApplyInputAvailability(BridgeWire::FReader Reader, int32 Size);
    bool ApplyControlShm(BridgeWire::FReader Reader, int32 Size);
    bool ApplyVisualEffectsShm(BridgeWire::FReader Reader, int32 Size);
    void EncodeSessionReply();
    bool FlushSessionReply();
    void PollControlShm();
    void PollVisualEffectsShm();
    void ResetVisualEffectsState();
    void RequestCameraCut();
    void UpdateHandPresentation();
    void PublishLocalLook(uint32 LookSerial, bool bActive);
    bool IsZeroLatencyLookReady() const;
    bool ApplyUi(BridgeWire::FReader Reader, int32 Size);
    bool MatchesViewportGeneration(uint32 Generation) const;
    bool MatchesHudViewport(uint32 Generation, FIntPoint Dimensions) const;
    void UploadUi();
    bool ApplyGpuUi(BridgeWire::FReader Reader, int32 Size);
    void PollGpuUi();
    void ResetGpuUi();
    void TraceGpuUi(double Now);

    bool FlushInput(bool bControlOnly = false);
    void UpdateReportedViewport();
    bool FlushFileDrop();
    bool EncodeInput(double Now);
    void SampleDebugStats(double Now);

    bool UploadPendingSections(double FrameStart);
    bool DispatchTerrainDecode(FIntVector Section, int32 RegionWidth, bool bEarly);
    bool ShouldBurstNearPreflight() const;
    bool HasTerrainSection(const FIntVector& Section) const;
    int32 GetPendingSectionCount() const;
    void TickBlockEffects();
    void ResetBlockEffects();
    void DropBlockEffects(const FIntPoint& Column);
    void Trace();

    FBridgeSessionSockets SessionSockets;
    FBridgeAuxOutbound AuxOutbound;
    FBridgePerfCommand PerfCapture;
    TOptional<BridgeWire::FPerfCaptureResult> PendingPerfResult;

    // Narrow host adapter for outbound serialization (also used by the close callback).
    bool SendClient(const uint8* Data, int32 Size, int32& Sent);
    BridgeSession::FOutboundWriter OutboundWriter;
    BridgeSession::TOutboundTail<TArray<uint8>> OutboundTail;

    BridgeSession::FSessionState Session;
    BridgePresentation::TAuthoritativeCamera<BridgeShm::FCameraSample> AuthoritativeCamera;
    BridgePresentation::TCameraTiming<TArray<double>> CameraTiming;
    uint32 NextLookSerial = 0;
    uint32 EncodedLookSerial = 0;
    BridgeShm::FControlShmClient ControlShm;
    BridgeShm::FVisualEffectsShmClient VisualEffectsShm;
    BridgeShm::FMcToUeState McState{};
    BridgeShm::FVisualEffectsState VisualEffects{};
    uint64 LastVisualEffectsSequence = 0;
    uint32 LastCameraEntityEpoch = 0;
    BridgeWire::ELocalPlayerView LastCutPlayerView = BridgeWire::ELocalPlayerView::None;
    bool bHasVisualEffects = false;
    bool bForceAuthoritativeCamera = false;
    bool bAllowFirstPersonLocalPlayer = false;
    bool bVisualHandsVisible = true;
    bool bVisualItemActivationActive = false;
    FVector CameraBasePosUE = FVector::ZeroVector;
    FQuat CameraBaseQuatUE = FQuat::Identity;
    bool bHasCameraBasePose = false;
    bool bHasMcState = false;
    BridgePresentation::TLocalLook<FMath> LocalLook;
    uint32 LastTeleportEpoch = 0;
    FBridgeEyeMotion EyeMotion;
    BridgePresentation::FWindowHandoff WindowHandoff;
    void RecordCandidateSent();
    BridgePresentation::FCpuHudState HudState;
    BridgeSceneTransition::FLedger SceneTransitionLedger;
    BridgeSceneState::TSceneState<BridgeWire::FEnvironmentState, TOptional<BridgeWire::FEnvironmentState>> SceneState;
    BridgePresentation::FViewportState ViewportState;
    FBridgeCpuHudResources CpuHudResources;
    FBridgeGpuHud GpuHud;
    double LastTraceAt = 0;
    BridgeSession::FInputState InputState;
    TWeakObjectPtr<UBridgeViewportClient> InputViewport;
    FDebugStats DebugStats;
    struct FDisplaySettings
    {
        float FpsLimit;
        int32 VSync;
    };
    TOptional<FDisplaySettings> PreviousDisplaySettings;
    double DisplaySettingsStartedAt = 0;
    uint16 RequestedFpsLimit = 0;
    uint16 FpsLimit = 0;
    bool bVSync = false;
    bool bThrottleWhenAfk = false;
    uint8 ViewDistance = 0;
    uint16 DebugPanelBottom = 0;
    double NextDebugSample = 0;
    int32 MinY = 0;
    int32 Height = 0;
    TOptional<BridgeWire::FEnvironmentState> Environment;
    TUniquePtr<FBridgeLavaLighting> LavaLighting;
    TUniquePtr<FBridgeLumenTerrain> LumenTerrain;
    TUniquePtr<FBridgeVoxelLighting> VoxelLighting;
    TMap<FIntVector, TArray<BridgeWire::FSectionLight>> SectionLights;
    bool bHardwareSceneLighting = false;
    FBridgeGlassLighting GlassLighting;
    TSharedPtr<FBridgeGlassCapture, ESPMode::ThreadSafe> GlassCapture;
    TUniquePtr<FBridgeCaveGlow> CaveGlow;
    float FallbackBlockFill = 0;
    FLinearColor FallbackSkyFill = FLinearColor::Black;
    FLinearColor AmbientFloorColor = FLinearColor::Black;
    float EmissiveBaseLuminance = 48.0f;
    float EmissiveDayBoostLuminance = 0.0f;
    UPROPERTY()
    FBridgeDynamicAssets DynamicAssets;
    FBridgeApiLights ApiLights;
    uint64 DynamicCapabilities = 0;
    float HandVerticalFov = 70.0f;
    BridgeWire::ELocalPlayerView LocalPlayerView = BridgeWire::ELocalPlayerView::None;
    FVector PlayerFeetMC = FVector::ZeroVector;
    FVector PlayerEyeOffsetMC = FVector::ZeroVector;
    bool bPlayerGroundedForFootsteps = false;
    UPROPERTY()
    TObjectPtr<USceneComponent> LocalPlayerRoot;
    UPROPERTY()
    TObjectPtr<USceneComponent> HandRoot;
    UPROPERTY()
    FBridgeSceneEffects SceneEffects;
    TSet<FIntPoint> TerrainColumns;
    friend class FNearBridgeQueuedMaskTest;
    BridgeShm::FTerrainShmClient TerrainShm;
    FBridgeTerrainLeaseBook TerrainLeaseBook;
    BridgeNearTerrain::FQueue NearTerrainQueue;
    bool bOptimizeNearBridge = true;
    TOptional<FVector> PreviousNearPriorityEye;
    BridgeWire::ETerrainFiltering TerrainFiltering = BridgeWire::ETerrainFiltering::Anisotropic;
    uint8 RequestedAnisotropy = 8;
    bool bTerrainNoAF = false;
    bool bTerrainMip0 = false;

    UPROPERTY()
    FBridgeTerrainRegions RegionOwner;

    bool bDimensionAllowsOrbit = false;
    FBridgeOfflineTerrainState OfflineTerrain;
    TSharedPtr<MinecraftVoxelClipmap::FExternalLodStream, ESPMode::ThreadSafe> ExternalLod;
    FGuid ExternalLodMappingId;
    bool bExternalLodVoxyModels = false;
    TWeakObjectPtr<AVoxelClipmapActor> ExternalClipmap;
    TArray<FIntPoint> ExternalMaterialDirty;
    bool bShowExternalClipmap = false, bExternalClipmapRing0Pushed = false;
    bool bReceivedClipmapSettings = false;
    double NextSceneStatusAt = 0;
#if PLATFORM_WINDOWS || PLATFORM_MAC
    FBridgeClipmapTextureRegistry ClipmapTextures;
    TSharedPtr<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe> DynamicClipmapMaterials;
    TMap<FString, MinecraftAnvil::FBiomeColors> InitialClipmapBiomes;
    TMap<uint32, MinecraftAnvil::FDynamicMaterialQueries> ClipmapMaterialInFlight;
    uint32 SampledClipmapTextureRevision = 0;
    TWeakObjectPtr<UTexture2D> SampledClipmapTextureAtlas;
    uint32 NextClipmapMaterialRequest = 0;
    uint32 PushedClipmapMaterialRevision = 0;
    uint32 BuiltClipmapMaterialRevision = 0;
    bool bReceivedClipmapMaterialPush = false;
    TStrongObjectPtr<UTexture2DArray> ClipmapRing0AtlasArray;
    FBridgeRing0TexturePool Ring0Pool;
    TArray<FClipmapRing0FaceLutEntry> ClipmapRing0FaceLut;
    uint32 BuiltClipmapTextureRevision = 0;
    TWeakObjectPtr<UTexture2D> BuiltClipmapTextureAtlas;
    bool bClipmapRing0Pushed = false;
    TUniquePtr<FBridgeLodContract> LodContract;
    FDelegateHandle LodPostActorTickHandle;
    FIntPoint LodCoverageCenter = FIntPoint::ZeroValue;
    uint64 LodCoverageRevision = MAX_uint64;
    int32 LodCoverageRadius = 0, LodCoverageRequired = 0, LodCoverageRendered = 0;
#endif

    UPROPERTY()
    TObjectPtr<ACameraActor> Camera;

    UPROPERTY()
    TObjectPtr<UDirectionalLightComponent> TerrainSun;

    UPROPERTY()
    TObjectPtr<UDirectionalLightComponent> TerrainMoon;

    FLinearColor ClipmapMoonIlluminance{0, 0, 0, 0};
    FLinearColor ClipmapMoonDirection{0, 0, 1, 0};

    UPROPERTY()
    TObjectPtr<UDirectionalLightComponent> EndKeyLight;

    UPROPERTY()
    TObjectPtr<USkyAtmosphereComponent> TerrainAtmosphere;

    UPROPERTY()
    TObjectPtr<USkyLightComponent> TerrainSkyLight;

    UPROPERTY()
    TObjectPtr<UVolumetricCloudComponent> TerrainClouds;

    UPROPERTY()
    TObjectPtr<UExponentialHeightFogComponent> TerrainFog;

    UPROPERTY()
    TObjectPtr<UStaticMeshComponent> TerrainSkyDome;

    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> CloudMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> RealtimeCloudMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> ShadowMapCloudMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> StockCloudMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> SkyDomeMaterial;

    UPROPERTY(Transient)
    FBridgeCameraPostEffects CameraPostEffects;

    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> CirrusSkyMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> SpaceSkyDomeMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> SpaceCirrusSkyMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> OrbitSkyDomeMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> OrbitCirrusSkyMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> SpaceRealtimeCloudMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> SpaceWeatherCloudMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> SpaceStockCloudMaterial;

    FColor GroundAtmosphereAlbedo;
    bool bDrawCloudPlane = false;
    bool bHasRegionalCloud = false;
    BridgeRegionalWeather::FEnvelope RegionalEnvelope;
    FBridgeLocalClouds LocalClouds;
    FBridgeCycloneRegion Cyclone;
    uint64 RegionalWorldSeed = 0;
    int32 LastCloudRoute = INDEX_NONE;
    int32 LastCloudSeed = INDEX_NONE;
    TUniquePtr<FBridgeUdsCloud> UdsCloud;
    TUniquePtr<FBridgeUdwWeather> UdwWeather;

#if !UE_BUILD_SHIPPING
    TOptional<FVector> CloudSunOverride;
    double NextCloudSunFileRead = 0.0;
#endif

    UPROPERTY()
    FBridgePrecipitationGrid PrecipGrid;

    UPROPERTY(Transient)
    FBridgeTerrainWetnessOwner Wetness;

    UPROPERTY(Transient)
    FBridgeWaterGridOwner WaterGrid;

    UPROPERTY()
    TObjectPtr<UProceduralMeshComponent> RainMesh;

    UPROPERTY()
    TObjectPtr<UProceduralMeshComponent> SnowMesh;

    UPROPERTY()
    TObjectPtr<UProceduralMeshComponent> LightningMesh;

    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> RainMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> SnowMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> LightningMaterial;

    UPROPERTY()
    TObjectPtr<UPointLightComponent> LightningLight;

    UPROPERTY(Transient)
    TObjectPtr<UPointLightComponent> HeldLight;

    UPROPERTY()
    TObjectPtr<UCurveFloat> ExposureBiasCurve;

    UPROPERTY()
    TObjectPtr<UTexture2D> ExposureMeterMask;

    FBridgePrecipitationColumns PrecipitationColumns;
    FBridgeWaterInteractions WaterInteractions;
    FBridgeFluidHabitat FluidHabitat;
    BridgeFluidFalls::FState FluidFalls;
    bool bSceneFluidHabitat = false, bHabitatRequested = false, bFallsRequested = false;
    uint64 FluidInputs = 1, LastFluidInputs = 0, LastFluidGridRevision = 0, FluidRevision = 0;
    BridgeFluid::FFrame FluidFrame(float Dt, int32 Tier, float Rain, bool bReset);
    bool WantsFluidFalls() const;
    bool ApplyChunkWaterGrid(BridgeWire::FReader Reader, int32 Size);
    bool ApplyChunkWaterHabitat(BridgeWire::FReader Reader, int32 Size);
    struct FWeatherSimulation
    {
        BridgeClimate::FSimulation Climate;
        float EnvBaseEV = 10.5f;
        FVector3f SunDirection = FVector3f(0.0f, 0.0f, 1.0f);
        FVector3f MoonDirection = FVector3f(0.0f, 0.0f, -1.0f);
    };
    FWeatherSimulation WeatherSim;
    FBridgeAtmosphereBus AtmosphereBus;
    FBridgeWeatherEffects WeatherEffects;
    void UpdateTerrainFabWeatherTextures();
    BridgeScene::FTerrainWeatherBinding TerrainWeatherBinding;

    FBridgeExposureSimulation ExposureSim;
    TUniquePtr<FBridgeWaterSim> WaterSim;
    TUniquePtr<FBridgeWaterOptics> WaterOptics;
    TUniquePtr<FBridgeLightingLod> LightingLod;
    FBridgeRasterGroup RasterGroup;
    TUniquePtr<FBridgeAurora> Aurora;
    TOptional<FBridgeEndSky> EndSky;
    TOptional<FBridgeEndShellLod> EndShellLod;
    TUniquePtr<FBridgeNetherAtmosphere> NetherAtmosphere;
    TUniquePtr<FBridgeWaterParticles> WaterParticles;
    FBridgeWeatherPresentation WeatherPresentation;

    UPROPERTY()
    FBridgeNearLighting NearLighting;

    UPROPERTY()
    TArray<TObjectPtr<UMaterialInterface>> TerrainMaterialBases;

    UPROPERTY()
    TArray<TObjectPtr<UMaterialInstanceDynamic>> TerrainMaterials;

    UPROPERTY()
    FBridgeTerrainAtlasAssets AtlasAssets;
    FBridgeAtlasReply AtlasReply;
    FBridgeAtlasReadOwner AtlasReadOwner;
    FBridgeAtlasInstallCursor AtlasInstallCursor;
    FBridgeTerrainPom TerrainPom;
    uint32 AnimatedPatchRegions = 0;
    uint32 AtlasPatchFrames = 0;
    uint32 BlockAtlasPatchRegions = 0;
    uint32 DynamicAtlasPatchRegions = 0;
    uint32 BlockAtlasPatchMips = 0;
    uint64 AtlasPatchPixelBytes = 0;



    UPROPERTY()
    TObjectPtr<UTexture2D> UiTexture;

    BridgePresentation::TCameraPose<FVector> CameraPose;
    int32 SectionFrames = 0;
    int32 DropFrames = 0;
    int32 SectionRebuilds = 0;
    bool bTrace = false;
    double NextTraceAt = 0;
    TUniquePtr<FBridgeShotCapture> ShotCapture;
};
