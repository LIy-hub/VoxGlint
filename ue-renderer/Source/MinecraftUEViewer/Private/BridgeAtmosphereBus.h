#pragma once

#include "BridgeAurora.h"
#include "BridgeRegionalWeather.h"
#include "MinecraftWeatherSubsystem.h"

// A single presentation state per viewer. All positions are absolute UE cm unless marked otherwise.
struct FBridgeAtmosphereBus
{
    FMinecraftClimateWeights Climate;
    BridgeRegionalWeather::FGeometry MainCloud;
    BridgeRegionalWeather::FAdvection CloudWind{};
    FVector2D CloudOriginKm = FVector2D::ZeroVector;
    float CloudOutsideMetres = 0.f;
    FVector2f CycloneWind = FVector2f::ZeroVector;
    float CycloneWeight = 0.f;
    // Same absolute UE centre as the main cloud, signed radius in world km.
    FLinearColor CirrusStorm = FLinearColor::Transparent;
    // Local fraction of precipitation authorised by MC. Never add rain to a
    // dry column or change the global cloud envelope when moving into the eye.
    float PrecipitationWeight = 1.f;
    FBridgeAuroraCloudLight AuroraLight;
    FVector2f WindDir2D{0.92f, 0.39f};
    // Integrated motion, independent of world age. Previous samples feed the velocity pass.
    FVector2D WindTravelCm = FVector2D::ZeroVector, PreviousWindTravelCm = FVector2D::ZeroVector;
    FLinearColor PreviousWind = FLinearColor::Black;
    float FlutterPhase = 0.f, PreviousFlutterPhase = 0.f;
    FVector3f SunDirection{0, 0, 1}, MoonDirection{0, 0, -1};
    FVector CameraLocation = FVector::ZeroVector, LightningLocation = FVector::ZeroVector;
    float Clock = 0, WindStrength = 0, GustFactor = 1, DryingScale = 1;
    float RecentRainEnergy = 0, TimeSinceRainStop = 1000;
    float Overcast = 0, Thunder = 0, Rain = 0, Snow = 0, Dust = 0, Debris = 0, Rainbow = 0;
    float OutdoorScattering = 0, SkyRadiance = 0, WeatherFade = 0, BelowCloud = 0, AtmoWeatherFade = 0, EnvBaseEV = 10.5f;
    float GoldenHour = 0, MoonPhase = 0, HeightKm = 0, LayerBottomKm = 1.6f, LayerHeightKm = 2.2f;
    float CloudDeckView = 0;
    float SkyFlash = 0, LightningIntensity = 0, Fog = 0, SnowCover = 0;
    float LiquidWeather = 1;
    bool bOpenAir = false, bExposed = false, bPhoto = false, bSheetLightning = false, bHasOverworldSky = false;
    FLinearColor MieColor = FLinearColor::White, FogColor = FLinearColor::White;

    void Advance(float Dt, const UMinecraftWeatherSubsystem* Weather, float Wind,
                 const TOptional<FVector>& Strike, bool bAllowSheet, bool bTwoCloudLayers, float RegionalDeckTopKm);

private:
    float SheetDelay = 2.5f;
    float PulseSeconds = 0;
    bool bInitialized = false;
    FRandomStream Sequence{73109};
};
