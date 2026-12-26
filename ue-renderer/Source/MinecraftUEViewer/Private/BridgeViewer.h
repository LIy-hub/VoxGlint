#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "GameFramework/Actor.h"
#include "AnvilDynamicMaterials.h"
#include "HAL/PlatformMemory.h"
#include "BridgeAtlasCache.h"
#include "BridgeApiLights.h"
#include "BridgeAurora.h"
#include "BridgeAtmosphereBus.h"
#include "BridgeWeatherEffects.h"
#include "BridgeDynamic.h"
#include "BridgeEyeMotion.h"
#include "BridgeEndShellLod.h"
#include "BridgeEndSky.h"
#include "BridgeNetherAtmosphere.h"
#include "BridgeGlassLighting.h"
#include "BridgeLavaLighting.h"
#include "BridgeLumenTerrain.h"
#include "BridgeVoxelLighting.h"
#include "BridgeShmProtocol.h"
#include "BridgeSurfaceWetness.h"
#include "BridgeUdsCloud.h"
#include "BridgeUdwWeather.h"
#include "BridgeWaterGrid.h"
#include "BridgeWaterSim.h"
#include "BridgeClipmapTextures.h"
#include "BridgeWaterOptics.h"
#include "BridgeLightingLod.h"
#include "BridgeRasterCommon.h"
#include "BridgeRasterFloodfill.h"
#include "BridgeRasterIndirect.h"
#include "BridgeRasterVolumetrics.h"
#include "BridgeLodContract.h"
#include "BridgePerfCommand.h"
#include "BridgeScenePresentation.h"
#include "BridgeShotCapture.h"
#include "BridgeWaterParticles.h"
#include "BridgeWire.h"
#include "ClipmapExternalLod.h"
#include "McTerrainRegionComponent.h"
#include "MinecraftWeatherSubsystem.h"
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

USTRUCT()
struct FBridgeTerrainAtlasUpload
{
    GENERATED_BODY()

    UPROPERTY()
    TObjectPtr<UTexture2D> Texture;

    int32 MipCount = 0;
    int32 NextMip = 0;
    int32 NextRow = 0;

    bool IsComplete() const { return Texture && NextMip == MipCount; }
};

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
    bool IsSingleWindow() const { return bSingleWindow; }
    bool IsGameplayInput() const { return InputMode == BridgeWire::EInputMode::Gameplay; }
    bool IsScreenInput() const { return InputMode == BridgeWire::EInputMode::Screen || IsTextInput(); }
    bool IsTextInput() const { return InputMode == BridgeWire::EInputMode::Text; }
    const UTexture2D* GetUiTexture() const;
    bool HasGpuUi() const;
    void RefreshGpuUiForDraw();
    void DrawGpuUi(UCanvas* Canvas, bool bWriteAlpha);
    void DrawCpuUi(UCanvas* Canvas, const UTexture2D& Ui, bool bWriteAlpha);
    bool IsUiOpaque() const { return bUiOpaque; }
    bool CanDrawHud() const { return bUiOpaque || MatchesViewportGeneration(CameraAspectGeneration); }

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
    bool IsDrawingTerrain() const { return Height > 0 && CameraFrames > 0 && !bUiOpaque; }
    bool IsPhotoReady() const { return IsDrawingTerrain() && LoadedSections > 0; }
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

private:
    friend class UMinecraftWeatherSubsystem;
    friend class FBridgeLightingLod;
    friend class FBridgeShotCapture;
#if !UE_BUILD_SHIPPING
    friend void PollBridgeWeatherProbe(const UMinecraftWeatherSubsystem& Weather, const ABridgeViewer& Viewer);
#endif

    void OpenListener();
    void PollConnection();
    void PresentCamera(float DeltaSeconds);
    void ResetCameraTrace();
    bool ReadFrames();
    bool ReplayPhotoFrames();
    bool ApplyFrame(const uint8* Data, int32 Size);
    void Disconnect();
    void ClearTerrain();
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
    void StartTerrainTexture(FBridgeTerrainAtlasUpload& Atlas, int32 Width, int32 HeightPx,
        int32 MipCount, bool bAlbedo);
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
    void CreateExposureAssets();
    void CreateBlockLightProfiles();
    struct FRoofSample
    {
        float Cover = 0.0f;
        float Depth = 0.0f;
    };
    TOptional<FRoofSample> SampleRoofCoverage() const;
    float UpdateCaveOutdoorLighting(float DeltaSeconds, bool bOverworldAir, const TOptional<FRoofSample>& Roof);
    void CheckExposureTeleport(const FVector& EyeMC);
    void UpdateCaveHitLighting(float OutdoorLighting, bool bEnd, bool bNether, const TOptional<FRoofSample>& Roof);
    float SampleWaterSkyExposure() const;
    void UpdateExposureSettings(float DeltaSeconds, float EnvBaseEV, bool bOverworld, bool bAir, float WaterWeight);
    void PresentEnvironment(const BridgeWire::FEnvironmentState& State);
    bool IsEnvironmentClockPaused(uint32 Scene) const;
    void TickEnvironmentEffects(float DeltaSeconds);
    bool TickUdwWeather(bool bClockPaused);
    void UpdateHeldLight();
    FVector ClipHeldLightOffset(const FVector& Anchor, const FVector& Offset) const;
    void ResetEnvironment();
    void SetNearTerrainHiddenForSpace(bool bHideNearTerrain);
    void UpdatePointLights();
    void TickPointLightFades(float DeltaSeconds);
    void RecyclePointLight(int32 Slot);
    void UpdateTerrainLightingParameters();
    void UpdatePrecipGridTexture();
    void InitializeTerrainWetnessTextures(int32 GridSize);
    void DropPrecipitationChunk(FIntPoint Chunk);
    void UpdateTerrainWetHistory(float DeltaSeconds, float SunAltitude);
    void InvalidateTerrainWetHistory();
    void UpdateTerrainPuddleFootsteps(float DeltaSeconds, bool bEnabled);
    void ResetTerrainPuddleFootsteps();
    bool TrackTerrainPuddleFootsteps();
    bool IsTerrainPuddleContact(const FVector& PositionMC) const;
    FBridgeSurfaceWetness::FMoisture SampleTerrainMoisture(const FVector& PositionMC) const;
    void InitializeWaterGrid();
    void ResetWaterGrid();
    void UpdateWaterGrid();
    void UpdateWaterInteractions(UMaterialInstanceDynamic& Material, float DeltaSeconds, int32 Tier, float StormRain);
    void ResetWaterInteractions();
    bool ApplyWaterBodies(BridgeWire::FReader Reader, int32 Size);
    void FindWaterfallImpacts(const FVector& EyeMC, int32 Limit);
    bool ApplyChunkWaterGrid(BridgeWire::FReader Reader, int32 Size);
    bool ApplyChunkWaterBubbles(BridgeWire::FReader Reader, int32 Size);
    uint32 WaterColumn(FIntPoint Block) const;
    uint16 GetPrecipColumnCode(int32 BlockX, int32 BlockZ) const;
    bool SamplePrecipColumn(int32 BlockX, int32 BlockZ, int32& OutTopY, uint8& OutType) const;
    void InvalidatePrecipGrid();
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
    UMaterialInstanceDynamic* GetDynamicMaterial(uint64 Key);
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
    void EncodeInput(double Now);
    void SampleDebugStats(double Now);

    bool UploadPendingSections(double FrameStart);
    bool DispatchTerrainDecode(FIntVector Section, int32 RegionWidth, bool bEarly);
    bool ShouldBurstNearPreflight() const;
    bool HasTerrainSection(const FIntVector& Section) const;
    int32 GetPendingSectionCount() const;
    void TickBlockEffects();
    void DrawBlockSelectionOutline();
    void ResetBlockEffects();
    void DropBlockEffects(const FIntPoint& Column);
    void RemoveCrack(const FIntVector& Block);
    void Trace();

    FSocket* Listener = nullptr;
    struct FAuxOutbound
    {
        static constexpr int32 MaxQueuedFrames = 16;
        TArray<TArray<uint8>> Queue;
        int32 Offset = 0;

        bool Enqueue(TArray<uint8>&& FramedBytes);
        bool Flush(TFunctionRef<int32(TConstArrayView<uint8>)> Send);
        bool DrainAndClose(bool bClosePending, TFunctionRef<int32(TConstArrayView<uint8>)> Send,
            TFunctionRef<bool()> DrainOther, TFunctionRef<bool()> HasTime, TFunctionRef<void()> Wait);
        void Reset();
    };
    FAuxOutbound AuxOutbound;
    FBridgePerfCommand PerfCapture;
    TOptional<BridgeWire::FPerfCaptureResult> PendingPerfResult;

    // BridgeViewerInput.cpp also writes outside Tick when the user closes the window.
    struct FClientWriter
    {
        ABridgeViewer* Owner = nullptr;
        FSocket* Socket = nullptr;
        int32 InputWireOffset = 0;

        explicit operator bool() const { return Socket != nullptr; }
        FClientWriter* operator->() { return this; }
        bool Send(const uint8* Data, int32 Size, int32& Sent);
    };
    FClientWriter Client = {this};
    bool bAuxClosePending = false;

    friend class FBridgeWave1AuxChannelTest;
    uint64 SessionNonce = 0;
    bool bSessionResetReceived = false;
    bool bProtocolRejected = false;
    bool bSessionReplyPending = false;
    double ConnectionStartedAt = 0;
    int32 SessionReplyOffset = 0;
    uint8 SessionReply[5 + BridgeWire::ResetPayloadBytes]{};
    uint64 LastCameraSequence = 0;
    bool bHadLocalCamera = false;
    bool bHasAuthoritativeCamera = false;
    BridgeShm::FCameraSample LastAuthoritativeCamera{};
    double LastCameraAppliedAt = 0;
    TArray<double> CameraIntervals;
    uint32 CameraRenderFrames = 0;
    uint32 CameraReuseFrames = 0;
    uint32 CameraCoalescedPoses = 0;
    uint32 NextLookSerial = 0;
    uint32 EncodedLookSerial = 0;
    uint32 LastCameraLookSerial = 0;
    uint32 CameraDuringLookFrames = 0;
    uint32 CameraDuringLookReuseFrames = 0;
    double LastLookInputAt = 0;
    double PendingLookInputAt = 0;
    double EncodedLookInputAt = 0;
    uint64 PendingRemoteLookCounter = 0;
    struct FLookStamp { uint32 Serial = 0; double At = 0; };
    FLookStamp LookStamps[256]{};
    TArray<double> LookRoundTrips;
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
    float VisualEffectClock = 0.0f;
    FVector CameraBasePosUE = FVector::ZeroVector;
    FQuat CameraBaseQuatUE = FQuat::Identity;
    bool bHasCameraBasePose = false;
    BridgeShm::FSelectionOutline SelectionOutline{};
    uint64 SelectionOutlineSequence = 0;
    FIntVector LastSelectionOutlineBlock = FIntVector(INT32_MIN, INT32_MIN, INT32_MIN);
    uint32 LastSelectionOutlineRevision = MAX_uint32;
    int32 LastSelectionOutlineEdgeCount = -1;
    FVector LastSelectionOutlineEye = FVector(DBL_MAX, DBL_MAX, DBL_MAX);
    bool bHasMcState = false;
    bool bLocalLookSynced = false;
    bool bLocalLookDirty = false;
    uint64 LastAckOverrideEpoch = 0;
    uint32 LastTeleportEpoch = 0;
    FBridgeEyeMotion EyeMotion;
    float LocalYawDeg = 0.0f;
    float LocalPitchDeg = 0.0f;
    TArray<uint8> ReceiveBuffer;
    TArray<uint8> DeferredPhotoFrames;
    int32 ReadOffset = 0;
    bool bReady = false;
    bool bWindowReceived = false;
    bool bSingleWindow = false;
    bool bCloseSent = false;
    bool bRuntimePresentation = false;
    bool bPresentationGranted = false;
    bool bPresentationDetaching = false;
    uint32 PresentationTransition = 0;
    uint32 EncodedCandidateTransition = 0;
    uint32 EncodedCandidateScene = 0;
    uint32 EncodedCandidateReadyScene = 0;
    uint32 EncodedCandidateViewport = 0;
    bool bCandidateEncoded = false;
    bool bCandidateSent = false;
    void RecordCandidateSent();
    uint8 PresentationReply[5 + BridgeWire::RuntimePresentationBytes]{};
    int32 PresentationReplyOffset = sizeof(PresentationReply);
    bool bPendingUiOpaque = false;
    bool bUiOpaque = false;
    uint32 SceneSerial = 0;
    uint32 ReadyScene = 0;
    bool bSceneMeshesReceived = false;
    FIntPoint ObservedViewportSize = FIntPoint::ZeroValue;
    uint32 ReportedViewport = 0;
    uint32 ViewportGeneration = 0;
    uint32 CameraAspectGeneration = 0;
    uint64 PresentingWindow = 0;
    uint8 ReleasedUiSlots = 0;
    int32 PendingUiSlot = INDEX_NONE;
    FIntPoint PendingUiSize = FIntPoint::ZeroValue;
    uint32 PendingUiGeneration = 0;
    uint32 UiTextureGeneration = 0;
    uint64 PendingCpuHudKey = 0;
    uint64 PendingCpuHudDetail = 0;
    uint64 PendingCpuHudCounter = 0;
    uint64 UploadedCpuHudKey = 0;
    uint64 UploadedCpuHudDetail = 0;
    uint64 UploadedCpuHudCounter = 0;
    FPlatformMemory::FSharedMemoryRegion* UiMemory = nullptr;
    FGuid UiMemoryId;
    struct FUiUpload;
    TSharedPtr<FUiUpload> UiUploads[BridgeWire::UiSlots];
    struct FGpuUi;
    TSharedPtr<FGpuUi> GpuUi;
    int32 LastTraceUiFrames = 0;
    double LastTraceAt = 0;
    double UiReadbackMs = 0;
    double UiUploadMs = 0;
    BridgeWire::EInputMode InputMode = BridgeWire::EInputMode::Unavailable;
    TWeakObjectPtr<UBridgeViewportClient> InputViewport;
    uint32 InputCapture = 0;
    uint32 CaptureSerial = 0;
    FVector2f InputLook = FVector2f::ZeroVector;
    TArray<BridgeWire::FInputEvent> InputEvents;
    double NextInputHeartbeat = 0;
    bool bInputDirty = false;
    bool bInputPending = false;
    bool bInputWriteFailed = false;
    int32 InputOffset = 0;
    int32 InputSize = 0;
    uint8 InputBytes[BridgeWire::MaxInputFrameBytes]{};
    TArray<uint8> FileDropBytes;
    int32 FileDropOffset = 0;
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
    TOptional<BridgeWire::FEnvironmentState> PendingEnvironment;
    struct FMergedLightRect
    {
        FIntVector Anchor;
        FVector Center;
        FVector WidthAxis;
        int32 SourceIndex;
        int32 Count;
        uint8 GeometricFace;
        float Width;
        float Height;
    };

    struct FSectionLightRects
    {
        TArray<FMergedLightRect> Rects;
        TArray<int16> Membership;
    };

    void RebuildSectionLightRects(const FIntVector& Section, TConstArrayView<BridgeWire::FSectionLight> Lights, FSectionLightRects* LavaGroups = nullptr);
    TMap<FIntVector, FSectionLightRects> SectionLightRects;
    TUniquePtr<FBridgeLavaLighting> LavaLighting;
    TUniquePtr<FBridgeLumenTerrain> LumenTerrain;
    TUniquePtr<FBridgeVoxelLighting> VoxelLighting;
    int32 SectionLightRectMode = 1;
    TMap<FIntVector, TArray<BridgeWire::FSectionLight>> SectionLights;
    int32 ActiveMergedLavaLightCount = 0;
    bool bHardwareSceneLighting = false;
    FBridgeGlassLighting GlassLighting;
    TSharedPtr<FBridgeGlassCapture, ESPMode::ThreadSafe> GlassCapture;
    TUniquePtr<FBridgeCaveGlow> CaveGlow;
    float FallbackBlockFill = 0;
    FLinearColor FallbackSkyFill = FLinearColor::Black;
    FLinearColor AmbientFloorColor = FLinearColor::Black;
    float EmissiveBaseLuminance = 48.0f;
    float EmissiveDayBoostLuminance = 0.0f;
    BridgeDynamic::FSpace DynamicSpaces[BridgeWire::DynamicSpaceCount];
    FBridgeApiLights ApiLights;
    uint64 DynamicCapabilities = 0;
    BridgeDynamic::FTextureUpload DynamicTextureUpload;
    int64 DynamicTexturePixels = 0;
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
    TArray<TObjectPtr<UMaterialInterface>> DynamicMaterialBases;

    UPROPERTY()
    TArray<TObjectPtr<UMaterialInterface>> ParticleMaterialBases;
    UPROPERTY()
    TMap<uint32, TObjectPtr<UTexture2D>> DynamicTextures;

    UPROPERTY()
    TMap<uint32, TObjectPtr<UProceduralMeshComponent>> RigidDynamicComponents;
    UPROPERTY()
    TMap<uint64, TObjectPtr<UMaterialInstanceDynamic>> DynamicMaterials;
    UPROPERTY()
    TMap<uint64, TObjectPtr<UProceduralMeshComponent>> DynamicComponents;
    UPROPERTY()
    TMap<FIntVector, TObjectPtr<UProceduralMeshComponent>> BeaconBeams;
    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> BeaconBeamMaterial;
    TSet<FIntPoint> TerrainColumns;
    friend class FNearBridgeQueuedMaskTest;
    struct FPendingSection
    {
        uint64 Token;
        uint32 Offset;
        int32 MeshBytes;
        int32 LightBytes;
        bool bUrgent;
        double ReceivedAt;
        TArray<uint8> OwnedPayload;
        FBridgePerfCommand::FStamp CaptureStamp{};
    };

    BridgeShm::FTerrainShmClient TerrainShm;
    uint64 LastTerrainToken = 0;
    TArray<uint64> TerrainReleases;
    int32 EncodedTerrainReleaseCount = 0;
    TMap<FIntVector, FPendingSection> PendingSections;
    int64 OwnedTerrainBytes = 0;
    TSet<FIntVector> PendingRemoval;
    struct FDecodedTerrainSection
    {
        McTerrain::FSectionData Geometry;
        TArray<BridgeWire::FSectionLight> Lights;
        bool bLightsValid = true;
        uint64 DecodeStart = 0;
        uint64 DecodeEnd = 0;
    };
    struct FSectionDecodeJob
    {
        FIntVector Section;
        uint64 Revision;
        uint64 Token;
        int32 PayloadBytes;
        bool bUrgent;
        double ReceivedAt;
        FBridgePerfCommand::FStamp CaptureStamp;
        TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Cancelled;
        TFuture<FDecodedTerrainSection> Result;
    };
    TArray<FSectionDecodeJob> DecodeJobs;
    TMap<FIntVector, uint64> DecodingSections;
    struct FStagedTerrainSection
    {
        McTerrain::FSectionData Data;
        TArray<BridgeWire::FSectionLight> Lights;
        uint64 Token;
        double ReceivedAt;
        bool bUrgent;
        int32 PayloadBytes;
        FBridgePerfCommand::FStamp CaptureStamp;
    };
    struct FTerrainEditBatch
    {
        TSet<FIntVector> Members;
        TMap<FIntVector, FStagedTerrainSection> Staged;
        double StartedAt = 0.0;
        double LastProgressAt = 0.0;
    };
    struct FSectionEdit
    {
        uint64 ExpectedBatch; // Input version for this section, or zero after an unbatched replacement.
        uint64 CommitBatch; // The group it joins, or zero after a timeout.
    };
    TMap<uint64, FTerrainEditBatch> TerrainEditBatches;
    TMap<FIntVector, FSectionEdit> SectionEdits;
    uint64 LastTerrainEditBatch = 0;
    double TerrainEditClock = 0.0;
    double LastTerrainEditTickAt = 0.0;
    bool bTerrainEditClockPaused = false;
    bool bOptimizeNearBridge = true;
    TOptional<FVector> PreviousNearPriorityEye;
    uint64 NextDecodeRevision = 0;
    int32 ConsecutiveUrgentCommits = 0;
    int32 LoadedSections = 0;
    BridgeWire::ETerrainFiltering TerrainFiltering = BridgeWire::ETerrainFiltering::Anisotropic;
    uint8 RequestedAnisotropy = 8;
    bool bTerrainNoAF = false;
    bool bTerrainMip0 = false;

    UPROPERTY()
    TMap<FIntPoint, TObjectPtr<UMcTerrainRegionComponent>> TerrainRegions;

    bool bSpaceTerrainHidden = false;
    bool bDimensionAllowsOrbit = false;
    FString OfflineSaveDirectory;
    FString OfflineDimension;
    TSharedPtr<MinecraftVoxelClipmap::FExternalLodStream, ESPMode::ThreadSafe> ExternalLod;
    FGuid ExternalLodMappingId;
    bool bExternalLodVoxyModels = false;
    TWeakObjectPtr<AVoxelClipmapActor> ExternalClipmap;
    TArray<FIntPoint> ExternalMaterialDirty;
    bool bShowExternalClipmap = false, bExternalClipmapRing0Pushed = false;
    TSet<FIntPoint> OfflineSavedColumns;
    TSet<FIntPoint> OfflineMaterialRegions;
    uint32 OfflineWorldEpoch = 0;
    bool bReceivedClipmapSettings = false;
    double NextOfflineSaveProbe = 0;
    double NextSceneStatusAt = 0;
    TWeakObjectPtr<AVoxelClipmapActor> OfflineClipmap;
    TSet<FIntPoint> OfflineLoadedChunks;
    TMap<FIntPoint, bool> OfflineMaskDelta;
    TMap<FIntPoint, uint32> OfflineLoadedSectionMasks;
    TMap<FIntPoint, uint32> OfflineSectionMaskDelta;
    uint64 OfflineColumnsRevision = 0;
#if PLATFORM_WINDOWS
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
    bool bOfflineMaskDirty = false;
    bool bTrackOfflineChunks = false;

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
    TObjectPtr<UMaterialInstanceDynamic> StockCloudMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> SkyDomeMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> NightPostInstance;

    bool bNightPostBound = false;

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
    TUniquePtr<FBridgeUdsCloud> UdsCloud;
    TUniquePtr<FBridgeUdwWeather> UdwWeather;

#if !UE_BUILD_SHIPPING
    TOptional<FVector> CloudSunOverride;
    double NextCloudSunFileRead = 0.0;
#endif

    UPROPERTY()
    TObjectPtr<UTexture2D> PrecipGridTexture;

    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> TerrainWetHistoryTexture;

    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> TerrainPuddleFootstepTexture;

    UPROPERTY(Transient)
    TObjectPtr<UTextureLightProfile> SmallEmitterIesProfile;

    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> WaterGridTexture;

    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> WaterFieldTexture;

    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> WaterSurfaceTexture;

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

    TMap<FIntPoint, TArray<uint16>> ChunkPrecipData;
    TMap<FIntPoint, TArray<uint32>> ChunkWaterData;
    TSet<FIntPoint> DirtyWaterChunks;
    FIntPoint WaterGridOrigin = FIntPoint::ZeroValue;
    bool bWaterGridReady = false;
    uint64 WaterGridRevision = 0;
    uint64 WaterShadowGridRevision = 0;
    BridgeWaterGrid::FCache WaterGridCache;
    TMap<FIntVector, TArray<McTerrain::FWaterfallContact>> WaterfallSections;
    TArray<McTerrain::FWaterfallContact> NearbyWaterfalls;
    float WaterfallScanIn = 0.0f;
    uint64 LastWaterfallGridRevision = 0;
    uint64 LastRippleGridRevision = 0;
    FIntPoint LastRippleCameraBlock{INT32_MIN, INT32_MIN};
    int32 LastRippleTier = 0;
    bool bRippleHasWater = false;
    enum class EWaterBodyKind : uint8 { Body, Item, Hull };
    struct FWaterBody
    {
        uint32 Id = 0;
        FVector Contact;
        float Radius = 0.0f;
        float Height = 0.0f;
        EWaterBodyKind Kind = EWaterBodyKind::Body;
    };
    TOptional<TArray<FWaterBody>> WaterBodies;
    struct FWaterMover
    {
        FVector Position = FVector::ZeroVector;
        FVector Velocity = FVector::ZeroVector;
        float Surface = 0.0f;
        float PeakFallSpeed = 0.0f;
        float EntryCooldown = 0.0f;
        float SecondsSinceMove = 0.0f;
        bool bWet = false;
        bool bValid = false;
    };
    FWaterMover PlayerWaterMover;
    TMap<uint32, FWaterMover> EntityWaterMovers;
    FRandomStream RippleRainRandom{172693};
    float RainRippleCarry = 0.0f;
    float RainCrownCarry = 0.0f;
    FRandomStream RainCrownRandom{76291};
    float RippleActivity = 0.0f;
    FIntPoint PrecipGridOriginChunk = FIntPoint(INT32_MIN, INT32_MIN);
    bool bPrecipGridDirty = false;
    bool bPrecipGridReady = false;
    FBridgeSurfaceWetness TerrainWetness;
    float SurfaceRainRate = 0.0f;
    bool bTerrainWetHistoryDirty = false;
    bool bTerrainWetHistoryReady = false;
#if !UE_BUILD_SHIPPING
    uint64 TerrainWetHistoryUploads = 0;
#endif

    static constexpr int32 MaxTerrainFootsteps = 8;
    struct FTerrainPuddleImpact
    {
        FVector MinecraftPosition;
        double SpawnSeconds;
    };
    TArray<FTerrainPuddleImpact, TInlineAllocator<MaxTerrainFootsteps>> TerrainPuddleImpacts;
    struct FTerrainFootstepMotion
    {
        FVector LastFeet = FVector::ZeroVector;
        double LastSampleSeconds = 0.0;
        double SinceStep = 0.0;
        uint32 CameraFrame = 0;
        uint32 TeleportEpoch = 0;
        BridgeWire::ELocalPlayerView View = BridgeWire::ELocalPlayerView::None;
        bool bTracked = false;
        bool bLeftFoot = true;
    } TerrainFootstepMotion;
    FIntPoint TerrainFootstepOriginChunk{INT32_MIN, INT32_MIN};
    double TerrainPuddleSeconds = 0.0;
    uint64 TerrainPuddleStepCount = 0;

    struct FWeatherSimulation
    {
        bool bInitialized = false;
        bool bClockNeedsResumeSample = false;
        float Overcast = 0.0f;
        float Thunder = 0.0f;
        float LocalRain = 0.0f;
        float LocalSnow = 0.0f;
        float WindStrength = 0.16f;
        float SkyFlash = 0.0f;
        float Clock = 0.0f;
        float LastGameTimeSec = -1.0f;
        float EnvBaseEV = 10.5f;
        FVector3f SunDirection = FVector3f(0.0f, 0.0f, 1.0f);
        FVector3f MoonDirection = FVector3f(0.0f, 0.0f, -1.0f);
        FVector4f LightningPosIntensity = FVector4f(0.0f, 0.0f, 0.0f, 0.0f);
    };
    FWeatherSimulation WeatherSim;
    FBridgeAtmosphereBus AtmosphereBus;
    FBridgeWeatherEffects WeatherEffects;
    void UpdateTerrainFabWeatherTextures();
    BridgeScene::FTerrainWeatherBinding TerrainWeatherBinding;

    struct FExposureSimulation
    {
        bool bResetExposureSmoothing = true;
        TOptional<BridgeWire::EDimension> Dimension;
        TOptional<FVector> PreviousEyeMC;
        float RoofTarget = 0.0f;
        float UnderRoofBlend = 0.0f;
        float CaveOutdoorTarget = 1.0f;
        float CaveOutdoorLighting = 1.0f;
        float IndoorMetering = 0.0f;
        float CaveSkyRadiance = 1.0f;
        float SmoothedFixedEV = 10.5f;
        FVector2f AutoBoundsEV{2.0f, 12.6f};
    };
    FExposureSimulation ExposureSim;
    TUniquePtr<FBridgeWaterSim> WaterSim;
    TUniquePtr<FBridgeWaterOptics> WaterOptics;
    TUniquePtr<FBridgeLightingLod> LightingLod;
    TSharedPtr<BridgeRaster::FSharedRenderState> RasterSharedState;
    TUniquePtr<FBridgeRasterFloodfill> RasterFloodfill;
    TUniquePtr<FBridgeRasterIndirect> RasterIndirect;
    TUniquePtr<FBridgeRasterVolumetrics> RasterVolumetrics;
    uint32 RasterFrameCounter = 0;
    uint32 LastRasterMaterialParamHash = MAX_uint32;
    TUniquePtr<FBridgeAurora> Aurora;
    TOptional<FBridgeEndSky> EndSky;
    TOptional<FBridgeEndShellLod> EndShellLod;
    TUniquePtr<FBridgeNetherAtmosphere> NetherAtmosphere;
    TUniquePtr<FBridgeWaterParticles> WaterParticles;
    TArray<BridgeWire::FLightningStrike> ActiveLightningStrikes;
    TArray<FMinecraftLightningEvent, TInlineAllocator<8>> PendingUdwLightning;

    struct FPrecipParticle
    {
        FVector OffsetUE;
        float SpeedScale;
        float Phase;
    };
    TArray<FPrecipParticle> RainParticles;
    TArray<FPrecipParticle> SnowParticles;
    double LastWeatherApplyTime = 0.0;

    UPROPERTY()
    TArray<TObjectPtr<ULocalLightComponent>> PointLightPool;

    struct FActiveBlockLight
    {
        FIntVector Block = FIntVector::ZeroValue;
        FVector CenterMC = FVector::ZeroVector;
        int32 Slot = INDEX_NONE;
        int32 AlternateSlot = INDEX_NONE;
        float Admission = 0.0f;
        float BaseIntensity = 0.0f;
        float TargetIntensity = 0.0f;
        float ShadowMix = 0.0f;
        uint8 MergedWidthX = 0;
        uint8 MergedWidthZ = 0;
        bool bSelected = false;
        bool bFadeSelected = true;
        bool bFadePending = false;
        bool bShadowEligible = false;
        bool bKeepShadowBlend = false;
        bool bHandoffPriority = false;
        int32 MergedSourceCount = 1;
    };

    TMap<FIntVector, FActiveBlockLight> ActivePointLights;
    int32 ActiveShadowBlends = 0;
    int32 PointLightFadeStart = 0;
    FVector LastLightFadePosition = FVector::ZeroVector;
    FVector LastPointLightForwardMC = FVector::ZeroVector;
    float LastLightFadeNearDistance = 0.0f;
    TArray<int32> FreePointLights;
    TArray<int32> FreeProfiledLights;
    TArray<int32> FreeFaceLights;
    double NextPointLightUpdate = 0.0;
    double LastPointLightUpdate = 0.0;
    uint64 PointLightRevision = 0;

    UPROPERTY()
    TArray<TObjectPtr<UMaterialInterface>> TerrainMaterialBases;

    UPROPERTY()
    TArray<TObjectPtr<UMaterialInstanceDynamic>> TerrainMaterials;

    UPROPERTY()
    FBridgeTerrainAtlasUpload TerrainAtlases[3];
    UPROPERTY()
    FBridgeTerrainAtlasUpload ReusableTerrainAtlases[3];
    FIntPoint AtlasBoundsSize = FIntPoint::ZeroValue;
    int32 AtlasBoundsMips = 0;
    TArray<FIntRect> AtlasSpriteBounds;
    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> AtlasBoundsTexture;

    FString ReusableAtlasIdentity;
    FString AtlasOfferIdentity;
    uint32 AtlasReplyScene = 0;
    BridgeWire::EAtlasCacheStatus AtlasReplyStatus = BridgeWire::EAtlasCacheStatus::None;
    TSharedPtr<FThreadSafeBool, ESPMode::ThreadSafe> AtlasReadCancelled;
    TFuture<TUniquePtr<FBridgeAtlasFile>> AtlasRead;
    TUniquePtr<FBridgeAtlasFile> PreparedAtlasFile;
    struct FPendingAtlasOffer
    {
        uint32 Scene = 0;
        FString Root;
        FString Key;
        TArray<uint8> Reference;
    };
    TOptional<FPendingAtlasOffer> PendingAtlasOffer;
    int32 AtlasCacheIndex = 0;
    int32 AtlasCacheMip = 0;
    int32 AtlasCacheRow = 0;
    int64 AtlasCacheOffset = 0;
    bool bAtlasUseDisk = false;
    bool bAtlasStaging = false;
    uint32 AtlasPatchFrames = 0;
    uint32 BlockAtlasPatchRegions = 0;
    uint32 DynamicAtlasPatchRegions = 0;
    uint32 BlockAtlasPatchMips = 0;
    uint64 AtlasPatchPixelBytes = 0;

    UPROPERTY()
    TObjectPtr<UMaterialInterface> SelectionOutlineMaterial;

    UPROPERTY()
    TObjectPtr<UProceduralMeshComponent> SelectionOutlineMesh;

    UPROPERTY()
    TArray<TObjectPtr<UMaterialInstanceDynamic>> CrackMaterials;

    UPROPERTY()
    TMap<FIntVector, TObjectPtr<UProceduralMeshComponent>> CrackMeshes;

    struct FCrackState
    {
        int32 SourceId;
        uint8 Stage;
    };
    TMap<FIntVector, FCrackState> Cracks;

    UPROPERTY()
    TObjectPtr<UTexture2D> UiTexture;

    FVector CameraPositionMC = FVector::ZeroVector;
    FVector CameraForwardMC = FVector::ZeroVector;
    int32 SectionFrames = 0;
    int32 DropFrames = 0;
    int32 CameraFrames = 0;
    int32 UiFrames = 0;
    int32 SectionRebuilds = 0;
    bool bTrace = false;
    double NextTraceAt = 0;
    TUniquePtr<FBridgeShotCapture> ShotCapture;
};
