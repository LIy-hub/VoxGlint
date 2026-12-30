#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "BridgeClimateSimulation.h"
#include "MinecraftWeatherSubsystem.h"
#include "Templates/Function.h"

class ACameraActor;
class UProceduralMeshComponent;
class UMaterialInstanceDynamic;
class UPointLightComponent;
class FBridgeUdwWeather;
struct FBridgeAtmosphereBus;

// Native precipitation and lightning presentation state. Component lifetimes
// remain with the actor's reflected properties; borrowed typed handles below
// exist only during the synchronous game-thread update.
class FBridgeWeatherPresentation
{
public:
    void SeedParticles();
    void QueueUdwLightning(const FMinecraftLightningEvent& Event);
    TOptional<FVector> LatestPendingLocation() const;
    void ClearPending() { PendingUdwLightning.Reset(); }
    void ClearUdwMarks();
    void DispatchPending(FBridgeUdwWeather& Weather);
    bool AddOrRefreshStrike(uint32 EntityId, const FVector& PositionMC, uint32 Seed, float Remaining);
    bool HasLightning() const { return !ActiveLightningStrikes.IsEmpty(); }
    int32 LightningCount() const { return ActiveLightningStrikes.Num(); }
    TOptional<float> PresentedStrikeAge(int64 EntityId, int64 Seed) const;
    FVector4f LightningPosIntensity() const { return Flash; }
    void ResetLightning();

    struct FPrecipitationInput
    {
        const TOptional<BridgeWire::FEnvironmentState>& Environment;
        const BridgeClimate::FSimulation& Climate;
        const FBridgeAtmosphereBus& AtmosphereBus;
        const ACameraActor* Camera;
        int32 CameraFrames;
        int32 MinY;
        bool bUdwPrecipitation;
        TFunctionRef<bool()> HasGrid;
        TFunctionRef<bool(int32, int32, int32&, uint8&)> SamplePrecipColumn;
        UProceduralMeshComponent* RainMesh;
        UProceduralMeshComponent* SnowMesh;
        UMaterialInstanceDynamic* RainMaterial;
        UMaterialInstanceDynamic* SnowMaterial;
    };
    void TickPrecipitation(float DeltaSeconds, const FPrecipitationInput& Input);

    struct FLightningInput
    {
        const TOptional<BridgeWire::FEnvironmentState>& Environment;
        const FBridgeAtmosphereBus& AtmosphereBus;
        const ACameraActor* Camera;
        const FBridgeUdwWeather* UdwWeather;
        float EnvBaseEV;
        UProceduralMeshComponent* LightningMesh;
        UPointLightComponent* LightningLight;
        UMaterialInstanceDynamic* LightningMaterial;
    };
    void TickLightning(float DeltaSeconds, const FLightningInput& Input);

private:
#if WITH_DEV_AUTOMATION_TESTS
    friend class FBridgeWeatherPresentationTest;
#endif
    FVector4f Flash = FVector4f(0.0f, 0.0f, 0.0f, 0.0f);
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

};
