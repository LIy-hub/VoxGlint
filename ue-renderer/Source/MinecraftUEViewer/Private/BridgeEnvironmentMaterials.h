#pragma once
#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "BridgeWire.h"

class UMaterialInstanceDynamic;
class UTexture2D;
class UVolumeTexture;
class UExponentialHeightFogComponent;
class ACameraActor;
class FBridgeWaterOptics;
class FBridgeWaterSim;
class FBridgeUdwWeather;
class FBridgeEndSky;
class FBridgeAurora;
class FBridgeExposureSimulation;
class UDirectionalLightComponent;
class USkyAtmosphereComponent;
class UVolumetricCloudComponent;
struct FBridgeWaterGridOwner;
struct FBridgeAtmosphereBus;
struct FBridgeTerrainWetnessOwner;
class FBridgeWeatherPresentation;
namespace BridgeClimate { class FSimulation; }

namespace BridgeEnvironmentMaterials
{
    void BindLightingLodVolume(const TArray<TObjectPtr<UMaterialInstanceDynamic>>& TerrainMaterials, UVolumeTexture& Volume);
    void WriteRegionalCloud(UMaterialInstanceDynamic& Cloud, int32 Mode, int32 Seed, float Coverage,
        float MidAmount, int32 Layers, int32 VisualTier, int32 Lod, const FBridgeAtmosphereBus& Bus, float BeerDetail);
    // Synchronous final-write ports: no retained MID/component pointers, no Viewer dependency.
    // Lazy cvar reads preserve the conditional reads and ordering of the host.
    void WriteCloud(UMaterialInstanceDynamic* ActiveCloud, UMaterialInstanceDynamic* CloudMaterial,
        UMaterialInstanceDynamic* SpaceWeatherCloudMaterial, UMaterialInstanceDynamic* StockCloudMaterial,
        UMaterialInstanceDynamic* SpaceStockCloudMaterial, const BridgeClimate::FSimulation& Climate,
        const FBridgeAtmosphereBus& AtmosphereBus, const FBridgeWeatherPresentation& WeatherPresentation,
        float QualityTier, float CloudFlashScale, const FLinearColor& WindVec,
        TFunctionRef<float()> ReadCoverage, TFunctionRef<float()> ReadMidCloud, TFunctionRef<float()> ReadCirrus);
    void WriteSurface(UMaterialInstanceDynamic& Material, int32 Layer, const FBridgeTerrainWetnessOwner& Wetness,
        const TOptional<BridgeWire::FEnvironmentState>& Environment, const FBridgeAtmosphereBus& AtmosphereBus,
        const FVector2f& WindDirection, float QualityTier, bool bWeatherAllowed, bool bPuddleMotion,
        bool bPuddleWindWaves, const FIntPoint& PrecipGridOriginChunk);
    void WriteTerrainCommon(UMaterialInstanceDynamic& Material, const BridgeClimate::FSimulation& Climate,
        float PrecipitationWeight, float MaterialClock, float GridValid, const FLinearColor& GridOriginParam, UTexture2D* PrecipGridTexture,
        TFunctionRef<int32()> ReadWaterP1, TFunctionRef<int32()> ReadWaterDebug);
    struct FWaterInput
    {
        const TOptional<BridgeWire::FEnvironmentState>& Environment;
        const BridgeClimate::FSimulation& Climate;
        const FBridgeAtmosphereBus& AtmosphereBus;
        const FBridgeWeatherPresentation& WeatherPresentation;
        const FBridgeWaterGridOwner& WaterGrid;
        const FBridgeWaterOptics* WaterOptics;
        bool bHasWaterSim;
        const FBridgeUdwWeather* UdwWeather;
        const FBridgeEndSky* EndSky;
        const ACameraActor* Camera;
        const UExponentialHeightFogComponent* TerrainFog;
        UMaterialInstanceDynamic* ActiveSky;
        const UMaterialInstanceDynamic* Water;
        const FBridgeAurora* Aurora;
        bool bWeatherAllowed, bWaterEye, bP3Overworld, bOccludeSky, bWaterFallback;
        float QualityTier, MoonPhase, EnvMiddleGrey;
        const FLinearColor& SunDirParam;
        const FLinearColor& MoonDirParam;
        const FLinearColor& WaterGridParam;
    };
    struct FWaterControls
    {
        TFunctionRef<int32()> ReadFoam, ReadFlatInterface, ReadP3, ReadWpo;
        TFunctionRef<float()> ReadMoonReflection;
        float DefaultWaterMoonReflectionScale;
    };
    // The shared near/far wave update precedes the material loop.
    void WriteWater(UMaterialInstanceDynamic& Material, const FWaterInput& In, const FWaterControls& Controls,
        TFunctionRef<void(bool)> UpdateInteractions);
    struct FSkyInput
    {
        UMaterialInstanceDynamic* ActiveSky;
        const TOptional<BridgeWire::FEnvironmentState>& Environment;
        const BridgeClimate::FSimulation& Climate;
        FBridgeAtmosphereBus& AtmosphereBus;
        const FBridgeExposureSimulation& ExposureSim;
        FBridgeAurora* Aurora;
        UMaterialInstanceDynamic* Water;
        const UDirectionalLightComponent* TerrainMoon;
        const USkyAtmosphereComponent* TerrainAtmosphere;
        UVolumetricCloudComponent* TerrainClouds;
        UMaterialInstanceDynamic* CirrusSkyMaterial;
        UMaterialInstanceDynamic* SpaceCirrusSkyMaterial;
        UMaterialInstanceDynamic* StockCloudMaterial;
        UMaterialInstanceDynamic* SpaceStockCloudMaterial;
        bool bDrawCloudPlane;
        float QualityTier, MoonPhase, NightWeight, DeltaSeconds, OrbitNightUnlock, CloudFallbackLum, SkyFlashLum;
        float MoonlessCloudSHScale;
        const FLinearColor& SunDirParam;
        const FLinearColor& MoonDirParam;
        const FLinearColor& WindVec;
        const FVector3f& SunDirection;
        const FVector3f& MoonDirection;
    };
    struct FSkyControls
    {
        TFunctionRef<float()> ReadSunDisk, ReadNightCloudSH, ReadNightCirrusSH, ReadCloudCeiling;
        TFunctionRef<float(float, float)> WeatherSunDiskVisibility;
        TFunctionRef<float(float)> MoonIlluminatedFraction;
        TFunctionRef<void(UMaterialInstanceDynamic&, int32, double, float)> UpdateNightSkyParameters;
    };
    void WriteSky(const FSkyInput& In, const FSkyControls& Controls);
}
