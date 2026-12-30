#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "BridgeFluidFrame.h"
#include "BridgeRippleProbe.h"
#include "McTerrainRegionComponent.h"

class FBridgeWaterParticles;
class FBridgeWaterSim;
class UMaterialInstanceDynamic;
struct FBridgeWaterGridOwner;
namespace BridgeDynamic { struct FSpace; }
namespace BridgeClimate { class FSimulation; }

class UWorld;
class FBridgeFluidHabitat;
namespace BridgeFluidFalls { class FState; }

// Borrowed for a single game-thread call. Construct a snapshot only if a
// consumer is active, after the water domain has decided whether to reset.
struct FBridgeWaterInteractionInputs
{
    uint32 Scene;
    int32 QualityTier;
    FVector CameraForwardMC;
    bool bClockPaused;
    bool bFallsRequested;
    bool bHabitatRequested;
    bool bSceneFluidHabitat;
    BridgeFluidFalls::FState& FluidFalls;
    FBridgeFluidHabitat& FluidHabitat;
    UWorld* World;
    TFunctionRef<BridgeFluid::FFrame(float, int32, float, bool)> FluidFrame;
};

// GT-only scene-local history; typed borrowed inputs live only through Update.
class FBridgeWaterInteractions
{
public:
    void ReplaceWaterfalls(const FIntVector& Section, TArray<McTerrain::FWaterfallContact>&& Contacts);
    void DropWaterfalls(const FIntVector& Section);
    bool HasNearbyWaterfalls() const { return !NearbyWaterfalls.IsEmpty(); }
    void Reset();
    bool ReceiveBodies(BridgeWire::FReader Reader, int32 Size, uint64 DynamicCapabilities, uint32 SceneSerial);

    void Update(UMaterialInstanceDynamic& Material, float DeltaSeconds, int32 Tier, float StormRain,
        int32 CameraFrames, bool bHasCamera, const FVector& CameraPositionMC, int32 MinY,
        FBridgeWaterGridOwner& WaterGrid, FBridgeWaterSim& WaterSim, FBridgeWaterParticles* WaterParticles,
        const BridgeWire::ELocalPlayerView& LocalPlayerView, const FVector& PlayerEyeOffsetMC,
        TFunctionRef<const BridgeDynamic::FSpace&()> ReadWorld, const BridgeClimate::FSimulation& Climate,
        const bool& bPrecipGridReady, TFunctionRef<bool(int32, int32, int32&, uint8&)> SamplePrecipColumn,
        const FBridgeWaterInteractionInputs& Inputs);

private:
#if WITH_DEV_AUTOMATION_TESTS
    friend class FBridgeWaterInteractionsOwnerTest;
#endif
    void FindWaterfallImpacts(const FVector& EyeMC, int32 Limit, const FBridgeWaterGridOwner& WaterGrid, int32 MinY);
    TMap<FIntVector, TArray<McTerrain::FWaterfallContact>> WaterfallSections;
    TArray<McTerrain::FWaterfallContact> NearbyWaterfalls;
    float WaterfallScanIn = 0.0f;
    uint64 LastWaterfallGridRevision = 0;
    uint64 LastRippleGridRevision = 0;
    FIntPoint LastRippleCameraBlock{INT32_MIN, INT32_MIN};
    int32 LastRippleTier = 0;
    int32 LastRippleEyeY = INT32_MIN;
    int32 RippleLayers = 1;
    FBridgeRippleProbe RippleProbe;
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
        uint64 WakeId = 0;
        bool bConfigured = false;
        bool bWet = false;
        bool bValid = false;
    };
    uint64 NextFluidEvent = 0;
    FWaterMover PlayerWaterMover;
    TMap<uint32, FWaterMover> EntityWaterMovers;
    FRandomStream RippleRainRandom{172693};
    float RainRippleCarry = 0.0f;
    float RainCrownCarry = 0.0f;
    FRandomStream RainCrownRandom{76291};
    float RippleActivity = 0.0f;
};
