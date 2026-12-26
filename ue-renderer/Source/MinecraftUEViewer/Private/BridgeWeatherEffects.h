#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"

struct FBridgeAtmosphereBus;
struct FPostProcessSettings;
class UCameraComponent;
class UMaterialInstanceDynamic;
class UMaterialParameterCollectionInstance;
class UMinecraftWeatherSubsystem;
class UStaticMeshComponent;

// The viewer owns the effects and restores any pre-existing per-world MPC overrides.
class FBridgeWeatherEffects
{
public:
    void Update(AActor& Owner, UCameraComponent& Camera, const UMinecraftWeatherSubsystem* Weather,
                const FBridgeAtmosphereBus& Bus, float Dt, float Wetness, float Puddles,
                bool bClouds, bool bWeather, bool bVolumetric);
    void StripLens(FPostProcessSettings& Settings) const;
    void Reset();

private:
    enum EEffect { Drops, Frost, WindFog, Mist, Count };
    void Bind(AActor& Owner);
    void ReleaseWeather();
    void Publish(const FBridgeAtmosphereBus& Bus, float Wetness, float Puddles);
    void SetWeight(EEffect Effect, float Weight);
    TStrongObjectPtr<UMaterialInstanceDynamic> Materials[Count];
    TWeakObjectPtr<UStaticMeshComponent> Volume;
    TWeakObjectPtr<UCameraComponent> Target;
    TWeakObjectPtr<UMaterialParameterCollectionInstance> Collection;
    TMap<FName, float> PreviousScalars;
    TMap<FName, FLinearColor> PreviousVectors;
    bool bTriedCollection = false;
    float LensRain = 0, LensFrost = 0, LastWind = 0;
    double NextTrace = 0;
};
