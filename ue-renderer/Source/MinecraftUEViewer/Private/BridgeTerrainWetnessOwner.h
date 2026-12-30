#pragma once
#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "BridgeWire.h"
#include "BridgeSurfaceWetness.h"
#include "BridgeTerrainWetnessOwner.generated.h"

class UTexture2D;
class UMaterialInstanceDynamic;
namespace BridgeClimate { class FSimulation; }

// Scene-local wetness state and retained textures, GT only.
USTRUCT()
struct FBridgeTerrainWetnessOwner
{
    GENERATED_BODY()
public:
    using FSampleColumn = TFunctionRef<bool(int32, int32, int32&, uint8&)>;
    struct FGridInput
    {
        bool bPrecipGridReady;
        const FIntPoint& PrecipGridOriginChunk;
        UTexture2D* PrecipGridTexture;
        int32 MinY;
        FSampleColumn SamplePrecipColumn;
    };
    struct FPoseInput
    {
        int32 CameraFrames;
        BridgeWire::ELocalPlayerView LocalPlayerView;
        uint32 LastTeleportEpoch;
        const FVector& PlayerFeetMC;
        bool bPlayerGroundedForFootsteps;
    };
    void InitializeTerrainWetnessTextures(int32 GridSize);
    void UpdateTerrainWetHistory(float DeltaSeconds, float SunAltitude, bool bPrecipGridReady,
        const FIntPoint& PrecipGridOriginChunk, const BridgeClimate::FSimulation& Climate, float AtmosphereDryingScale);
    void InvalidateTerrainWetHistory();
    void UpdateTerrainPuddleFootsteps(float DeltaSeconds, bool bEnabled, const FGridInput& Grid, const FPoseInput& Pose);
    void ResetTerrainPuddleFootsteps();
    FBridgeSurfaceWetness::FMoisture SampleTerrainMoisture(const FVector& PositionMC, FSampleColumn SamplePrecipColumn) const;

    void ReplaceChunk(FIntPoint Chunk, TConstArrayView<uint16> Cells) { bTerrainWetHistoryDirty |= TerrainWetness.ReplaceChunk(Chunk, Cells); }
    void DropChunk(FIntPoint Chunk) { bTerrainWetHistoryDirty |= TerrainWetness.DropChunk(Chunk); }
    void MarkProjectionChanged(bool bChanged) { bTerrainWetHistoryDirty |= bChanged; }
    void ResetMoisture() { TerrainWetness.ResetMoisture(); }
    void Reset() { TerrainWetness.Reset(); }
    void SetSurfaceRain(float Rate) { SurfaceRainRate = Rate; }
    float RainRate() const { return SurfaceRainRate; }
    auto GetLegacyMoisture() const { return TerrainWetness.GetLegacyMoisture(); }
    bool IsReady() const { return bTerrainWetHistoryReady; }
    double Clock() const { return TerrainPuddleSeconds; }
    uint64 StepCount() const { return TerrainPuddleStepCount; }
    int32 ImpactCount() const { return TerrainPuddleImpacts.Num(); }
    int32 EligibleFootsteps(bool bMotion, FIntPoint Origin) const;
    void BindTextures(UMaterialInstanceDynamic& Material) const;
#if !UE_BUILD_SHIPPING
    UTexture2D* ReadHistoryTexture() const { return TerrainWetHistoryTexture.Get(); }
    uint64 UploadCount() const { return TerrainWetHistoryUploads; }
    void VisitImpacts(TFunctionRef<void(const FVector&, double)> Visit) const;
#endif
private:
#if WITH_DEV_AUTOMATION_TESTS
    friend class FBridgeTerrainWetnessOwnerTest;
#endif
    bool TrackTerrainPuddleFootsteps(const FGridInput& Grid, const FPoseInput& Pose);
    bool IsTerrainPuddleContact(const FVector& PositionMC, const FGridInput& Grid) const;
    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> TerrainWetHistoryTexture;

    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> TerrainPuddleFootstepTexture;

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

};
