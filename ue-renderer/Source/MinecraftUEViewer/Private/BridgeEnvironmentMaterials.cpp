#include "BridgeEnvironmentMaterials.h"
#include "BridgeProxySpecular.h"
#include "BridgeAtmosphereBus.h"
#include "BridgeRegionalWeather.h"
#include "BridgeClimateSimulation.h"
#include "BridgeTerrainWetnessOwner.h"
#include "BridgeWeatherPresentation.h"
#include "BridgeQuality.h"
#include "McTerrainRegionComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Engine/Texture2D.h"
#include "Engine/VolumeTexture.h"
#include "Camera/CameraActor.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "BridgeWaterGridOwner.h"
#include "BridgeWaterOptics.h"
#include "BridgeWaterSim.h"
#include "BridgeUdwWeather.h"
#include "BridgeEndSky.h"
#include "BridgeAurora.h"
#include "BridgeExposureSimulation.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/VolumetricCloudComponent.h"

void BridgeEnvironmentMaterials::WriteRegionalCloud(UMaterialInstanceDynamic& Cloud, int32 Mode, int32 Seed,
    float Coverage, float MidAmount, int32 Layers, int32 VisualTier, int32 Lod, const FBridgeAtmosphereBus& Bus,
    float BeerDetail)
{
    const auto Look = BridgeRegionalWeather::FairSky(Seed);
    const float Fair = Mode == 0 ? 1.f - FMath::SmoothStep(0.08f, 0.65f, Bus.Overcast) : 0.f;
    const float Cover = FMath::Clamp(Coverage, 0.f, 1.f);
    Cloud.SetVectorParameterValue(TEXT("RegionalWeather"), FLinearColor(float(Mode),
        Cover + Fair * Look.CoverBias * (4.f * Cover * (1.f - Cover)),
        FMath::Clamp(MidAmount, 0.f, 2.f) * FMath::Lerp(1.f, Look.MiddleGain, Fair), float(Layers)));
    if (Mode < 0) return;
    // A biome boundary must not move the whole sky. The column grid retains
    // ownership of surface precipitation. Only the global storm admits towers.
    const float Precipitation = BridgeRegionalWeather::Precipitation(Bus.Overcast);
    Cloud.SetVectorParameterValue(TEXT("RegionalShape"),
        FLinearColor(Bus.Overcast, Precipitation, Bus.Thunder, float(VisualTier)));
    const double Day = BridgeRegionalWeather::Phase(Bus.Clock);
    const auto& Geometry = Bus.MainCloud;
    const float ProfileScale = 1.f / Geometry.Scale();
    const auto& Flow = Bus.CloudWind;
    Cloud.SetVectorParameterValue(TEXT("RegionalFlow"),
        FLinearColor(float(Flow.XKm + Bus.CloudOriginKm.X * ProfileScale),
            float(Flow.YKm + Bus.CloudOriginKm.Y * ProfileScale), float(86400.0 * Day), float(Look.Seed)));
    const float DistanceScale = BridgeRegionalWeather::LodDistanceScale(VisualTier, Lod) * (ProfileScale * .125f);
    float Sin, Cos;
    FMath::SinCos(&Sin, &Cos, float(2.0 * UE_DOUBLE_PI * FMath::Frac(72.0 * Day)));
    Cloud.SetVectorParameterValue(TEXT("RegionalDetail"),
        FLinearColor(ProfileScale, DistanceScale, Cos, Sin));
    const auto Sampling = BridgeQuality::CloudSampling();
    const float EyeKm = Bus.HeightKm - Geometry.BottomKm();
    const float Proximity = 1.f - FMath::SmoothStep(15.f, 105.f, Bus.CloudOutsideMetres * ProfileScale * .125f);
    const float Steps = FMath::Min(Sampling.ViewSteps,
        UVolumetricCloudComponent::BaseViewRaySampleCount * BridgeRegionalWeather::ViewSampleScale);
    Cloud.SetVectorParameterValue(TEXT("RegionalSampling"), FLinearColor(EyeKm,
        Sampling.DistanceToMaxKm, Steps, Proximity * Sampling.NearFilter));
    Cloud.SetVectorParameterValue(TEXT("RegionalGeometry"), FLinearColor(Geometry.HeightKm,
        Geometry.TraceKm, Sampling.MinSteps, BridgeRegionalWeather::BaseProfileKm));
    const auto& Sun = Bus.SunDirection;
    Cloud.SetVectorParameterValue(TEXT("RegionalLight"), FLinearColor(Sun.X, Sun.Y, Sun.Z,
        BeerDetail * FMath::SmoothStep(-.045f, .18f, float(Sun.Z))));
}

void BridgeEnvironmentMaterials::WriteCloud(UMaterialInstanceDynamic* ActiveCloud, UMaterialInstanceDynamic* CloudMaterial,
    UMaterialInstanceDynamic* SpaceWeatherCloudMaterial, UMaterialInstanceDynamic* StockCloudMaterial,
    UMaterialInstanceDynamic* SpaceStockCloudMaterial, const BridgeClimate::FSimulation& Climate,
    const FBridgeAtmosphereBus& AtmosphereBus, const FBridgeWeatherPresentation& WeatherPresentation,
    float QualityTier, float CloudFlashScale, const FLinearColor& WindVec,
    TFunctionRef<float()> ReadCoverage, TFunctionRef<float()> ReadMidCloud, TFunctionRef<float()> ReadCirrus)
{
    if (ActiveCloud && (ActiveCloud == CloudMaterial || ActiveCloud == SpaceWeatherCloudMaterial))
    {
        ActiveCloud->SetScalarParameterValue(TEXT("EnvClock"), Climate.Clock());
        ActiveCloud->SetScalarParameterValue(TEXT("CloudWeather"), Climate.Overcast());
        ActiveCloud->SetScalarParameterValue(TEXT("StormClouds"),
            FMath::Clamp(Climate.Overcast() * 0.35f + Climate.Thunder() * 0.65f, 0.0f, 1.0f));
        const int32 CloudLayers = BridgeQuality::CloudLayers();
        const float EffectiveCloudTier = CloudLayers <= 1 ? 0.0f : (CloudLayers == 2 ? 1.0f : FMath::Max(2.0f, QualityTier));
        ActiveCloud->SetScalarParameterValue(TEXT("CloudQualityTier"), EffectiveCloudTier);
        const float Flash = FMath::Clamp(FMath::Max(AtmosphereBus.SkyFlash, WeatherPresentation.LightningPosIntensity().W), 0.0f, 1.0f);
        ActiveCloud->SetVectorParameterValue(TEXT("Storm_LightningColor"),
            FLinearColor(2.0f, 1.8f, 2.0f, Flash * CloudFlashScale));
        ActiveCloud->SetScalarParameterValue(TEXT("CloudCoverage"),
            FMath::Clamp(ReadCoverage(), 0.0f, 1.0f));
        ActiveCloud->SetScalarParameterValue(TEXT("MidCloudAmount"),
            FMath::Clamp(ReadMidCloud(), 0.0f, 2.0f));
        ActiveCloud->SetScalarParameterValue(TEXT("CirrusAmount"),
            FMath::Clamp(ReadCirrus(), 0.0f, 4.0f));
        ActiveCloud->SetVectorParameterValue(TEXT("WindVector"), WindVec);
    }
    else if (ActiveCloud && (ActiveCloud == StockCloudMaterial || ActiveCloud == SpaceStockCloudMaterial))
    {
        ActiveCloud->SetScalarParameterValue(TEXT("EnvClock"), Climate.Clock());
    }
}

void BridgeEnvironmentMaterials::WriteSurface(UMaterialInstanceDynamic& Material, int32 Layer,
    const FBridgeTerrainWetnessOwner& Wetness, const TOptional<BridgeWire::FEnvironmentState>& Environment,
    const FBridgeAtmosphereBus& AtmosphereBus, const FVector2f& WindDirection, float QualityTier,
    bool bWeatherAllowed, bool bPuddleMotion, bool bPuddleWindWaves, const FIntPoint& PrecipGridOriginChunk)
{
    const int32 WetMode = BridgeQuality::RainWetnessMode();
    const auto Moisture = Wetness.GetLegacyMoisture();
    Material.SetScalarParameterValue(TEXT("SurfaceWetness"), WetMode >= 1 ? Moisture.Wetness : 0.0f);
    Material.SetScalarParameterValue(TEXT("PuddleLevel"), WetMode >= 2 ? Moisture.Puddles : 0.0f);
    const bool bSurface = Environment && Environment->Dimension == BridgeWire::EDimension::Overworld;
    const bool bFoliage = Layer == McTerrain::Foliage || Layer == McTerrain::FoliageInner || Layer == McTerrain::Vegetation;
    if (bFoliage || Layer == McTerrain::Solid || Layer == McTerrain::Translucent)
    {
        Material.SetVectorParameterValue(TEXT("TerrainWeatherWind"), FLinearColor(WindDirection.X, WindDirection.Y,
            AtmosphereBus.WindStrength, AtmosphereBus.GustFactor));
        Material.SetScalarParameterValue(TEXT("TerrainWeatherClock"), AtmosphereBus.Clock);
        if (bFoliage)
        {
            // All wind harmonics repeat over 327.68 m. Wrap before narrowing to floats.
            const auto WindPhase = [](const FVector2D& Travel, float Flutter)
            {
                constexpr double Period = 32768.;
                return FLinearColor(float(FMath::Fmod(Travel.X, Period)), float(FMath::Fmod(Travel.Y, Period)), Flutter, 0.f);
            };
            Material.SetVectorParameterValue(TEXT("TerrainWindPhase"), WindPhase(AtmosphereBus.WindTravelCm, AtmosphereBus.FlutterPhase));
            Material.SetVectorParameterValue(TEXT("TerrainPreviousWindPhase"), WindPhase(AtmosphereBus.PreviousWindTravelCm, AtmosphereBus.PreviousFlutterPhase));
            Material.SetVectorParameterValue(TEXT("TerrainPreviousWind"), AtmosphereBus.PreviousWind);
            const bool bWind = bSurface && BridgeQuality::FoliageWindEnabled();
            Material.SetScalarParameterValue(TEXT("TerrainFoliageWindEnabled"), bWind ? 1.f : 0.f);
            Material.SetScalarParameterValue(TEXT("TerrainFoliageShadowWind"), bWind && QualityTier >= 3 ? 1.f : 0.f);
        }
        else
        {
            Material.SetScalarParameterValue(TEXT("SurfaceRainRate"), Wetness.RainRate());
            Material.SetScalarParameterValue(TEXT("TerrainWetRainEnabled"), WetMode >= 1 ? 1.f : 0.f);
        }
    }
    if (Layer == McTerrain::Solid)
    {
        const bool bDynamicSnow = bWeatherAllowed && BridgeQuality::DynamicSnowEnabled();
        Material.SetScalarParameterValue(TEXT("TerrainDynamicSnowEnabled"), bDynamicSnow ? 1.f : 0.f);
        Material.SetScalarParameterValue(TEXT("TerrainWetHistoryValid"), (WetMode >= 1 || bDynamicSnow) && Wetness.IsReady() ? 1.0f : 0.0f);
        Material.SetScalarParameterValue(TEXT("TerrainWetPuddlesEnabled"), WetMode >= 2 ? 1.0f : 0.0f);
        Material.SetScalarParameterValue(TEXT("TerrainPuddleDepression"), BridgeQuality::PuddleDepressionsEnabled() ? 1.0f : 0.0f);
        Material.SetVectorParameterValue(TEXT("TerrainPuddleWind"), FLinearColor(WindDirection.X, WindDirection.Y,
            bPuddleWindWaves ? AtmosphereBus.WindStrength : 0.0f, 0.0f));
        Material.SetScalarParameterValue(TEXT("TerrainPuddleClock"), float(Wetness.Clock()));
        const int32 FootstepCount = Wetness.EligibleFootsteps(bPuddleMotion, PrecipGridOriginChunk);
        Material.SetScalarParameterValue(TEXT("TerrainPuddleFootstepCount"), float(FootstepCount));
        Material.SetScalarParameterValue(TEXT("TerrainPuddleFootstepsEnabled"), FootstepCount > 0 ? 1.0f : 0.0f);
        Wetness.BindTextures(Material);
    }
}

void BridgeEnvironmentMaterials::WriteTerrainCommon(UMaterialInstanceDynamic& Material,
    const BridgeClimate::FSimulation& Climate, float PrecipitationWeight, float MaterialClock, float GridValid, const FLinearColor& GridOriginParam,
    UTexture2D* PrecipGridTexture, TFunctionRef<int32()> ReadWaterP1, TFunctionRef<int32()> ReadWaterDebug)
{
    Material.SetScalarParameterValue(TEXT("EnvClock"), MaterialClock);
    Material.SetScalarParameterValue(TEXT("WaterP1"), ReadWaterP1() != 0 ? 1.0f : 0.0f);
    Material.SetScalarParameterValue(TEXT("WaterDebug"), float(ReadWaterDebug()));
    Material.SetScalarParameterValue(TEXT("LocalRain"), Climate.LocalRain() * PrecipitationWeight);
    Material.SetScalarParameterValue(TEXT("LocalSnow"), Climate.LocalSnow() * PrecipitationWeight);
    Material.SetScalarParameterValue(TEXT("PrecipGridValid"), GridValid);
    Material.SetVectorParameterValue(TEXT("PrecipGridOrigin"), GridOriginParam);
    if (PrecipGridTexture)
    {
        Material.SetTextureParameterValue(TEXT("PrecipGrid"), PrecipGridTexture);
    }
}

void BridgeEnvironmentMaterials::WriteWater(UMaterialInstanceDynamic& Material, const FWaterInput& In,
    const FWaterControls& Controls, TFunctionRef<void(bool)> UpdateInteractions)
{
    Material.SetScalarParameterValue(TEXT("WindStrength"), In.AtmosphereBus.WindStrength);
    Material.SetScalarParameterValue(TEXT("WaterFoamEnabled"), Controls.ReadFoam() != 0 ? 1.0f : 0.0f);
    Material.SetScalarParameterValue(TEXT("WaterEyeInWater"), In.bWaterEye ? 1.0f : 0.0f);
    Material.SetScalarParameterValue(TEXT("WaterP2FlatInterface"), Controls.ReadFlatInterface() != 0 ? 1.0f : 0.0f);
    Material.SetScalarParameterValue(TEXT("WaterP2"), FBridgeWaterOptics::IsEnabled() ? 1.0f : 0.0f);
    Material.SetScalarParameterValue(TEXT("UseSceneCaustics"), In.WaterOptics && In.WaterOptics->UseSceneCaustics() ? 1.0f : 0.0f);
    // A submerged eye uses the exposure of its layer. From the air each
    // receiver uses its own matching surface, independent of the camera roof.
    const FVector3f Ambient = In.WaterOptics ? In.WaterOptics->GetAmbientRadiance(In.bWaterEye) : FVector3f::ZeroVector;
    Material.SetVectorParameterValue(TEXT("WaterReturnLight"), FLinearColor(Ambient.X, Ambient.Y, Ambient.Z,
        In.bWaterEye && !BridgeQuality::HardwareReflectionsEnabled() ? 1.0f : 0.0f));
    Material.SetVectorParameterValue(TEXT("WaterGridInfo"), In.WaterGridParam);
    In.WaterGrid.BindFlow(Material);
    Material.SetScalarParameterValue(TEXT("GlobalWaterRain"), In.Climate.Overcast() * In.AtmosphereBus.PrecipitationWeight);
    const float Turbidity = In.bWeatherAllowed ?
        FMath::Clamp(0.75f * In.Climate.Overcast() + 0.25f * In.Climate.Thunder(), 0.0f, 1.0f) * In.AtmosphereBus.LiquidWeather : 0.0f;
    Material.SetScalarParameterValue(TEXT("StormWaterTurbidity"), Turbidity);
    const bool bP3 = BridgeQuality::WaterP3Enabled(int32(In.QualityTier)) && Controls.ReadP3() != 0;
    Material.SetScalarParameterValue(TEXT("WaterP3Enabled"), bP3 ? 1.0f : 0.0f);
    Material.SetScalarParameterValue(TEXT("WaterWpoEnabled"), bP3 && BridgeQuality::WaterWavesEnabled() && Controls.ReadWpo() != 0 ? 1.0f : 0.0f);
    // The clipmap copies this parameter from near water. Use the actual
    // weather/altitude-adjusted density relative to clear air at 12 chunks.
    Material.SetScalarParameterValue(TEXT("WaterReflectionHaze"), In.bP3Overworld && !In.bWaterEye && In.TerrainFog->IsVisible()
        ? In.TerrainFog->FogDensity / 0.00135f : 0.0f);
    Material.SetScalarParameterValue(TEXT("WaterSkyFallback"),
        In.bOccludeSky ? 2.0f : (In.bWaterFallback ? 1.0f : 0.0f));
    Material.SetScalarParameterValue(TEXT("WaterNightReflectionEnabled"), In.Water && In.ActiveSky && In.Aurora ? 1.0f : 0.0f);
    float MoonReflectionGain = 0.0f;
    if (In.ActiveSky && !In.bWaterEye && In.Environment->Dimension == BridgeWire::EDimension::Overworld &&
        In.MoonPhase != 4.0f && In.MoonDirParam.B > -0.05f && In.SunDirParam.B < 0.08f)
    {
        const float NightFade = 1.0f - FMath::SmoothStep(-0.14f, 0.08f, In.SunDirParam.B);
        const float UserScale = FMath::Clamp(Controls.ReadMoonReflection(), 0.0f, 0.25f) /
            Controls.DefaultWaterMoonReflectionScale;
        MoonReflectionGain = UserScale * NightFade * (1.0f - 0.85f * In.Climate.Overcast()) *
            In.ActiveSky->K2_GetScalarParameterValue(TEXT("MoonLuminance"));
        Material.SetVectorParameterValue(TEXT("WaterNightMoon"), FLinearColor(
            In.MoonDirParam.R, In.MoonDirParam.G, In.MoonDirParam.B, In.MoonPhase));
        Material.SetScalarParameterValue(TEXT("MoonAngularDiameterDegrees"),
            In.ActiveSky->K2_GetScalarParameterValue(TEXT("MoonAngularDiameterDegrees")));
    }
    Material.SetScalarParameterValue(TEXT("WaterNightMoonGlintScale"), MoonReflectionGain);
    const float WaterFlash = In.Environment && In.Environment->Dimension == BridgeWire::EDimension::End
        ? (In.EndSky && In.EndSky->GetSupernova().bActive
            ? FMath::Clamp(In.EndSky->GetSupernova().PeakFlash + 0.55f * In.EndSky->GetSupernova().ShellArrivalPulse, 0.0f, 1.0f)
            : 0.0f)
        : In.Climate.SkyFlash() * (In.Environment && In.Environment->Dimension == BridgeWire::EDimension::Overworld
            ? In.AtmosphereBus.AtmoWeatherFade : 1.0f);
    const float RainFlash = In.bWeatherAllowed
        ? In.AtmosphereBus.Thunder * In.AtmosphereBus.LiquidWeather : 0.0f;
    Material.SetVectorParameterValue(TEXT("WaterSkyFlash"), FLinearColor(
        WaterFlash * FMath::Lerp(1.0f, 0.18f, RainFlash),
        FMath::Clamp(In.EnvMiddleGrey * 1.6f, 1.0f, 320.0f), 0.0f, 0.0f));
    FVector Strike = FVector::ZeroVector;
    const bool bFabFlash = In.UdwWeather && In.UdwWeather->IsFab();
    // WaterSkyFlash carries the broad sky response independently of this artificial point glint.
    const float StrikePower = FBridgeProxySpecular::Read().WaterStrike(bFabFlash,
        FMath::Max(In.WeatherPresentation.LightningPosIntensity().W, In.AtmosphereBus.LightningIntensity));
    if (StrikePower > 0.0f && In.Camera)
    {
        const FVector Origin = In.AtmosphereBus.LightningIntensity > 0.f ? In.AtmosphereBus.LightningLocation
            : FVector(In.WeatherPresentation.LightningPosIntensity().X, In.WeatherPresentation.LightningPosIntensity().Y, In.WeatherPresentation.LightningPosIntensity().Z);
        Strike = (Origin - In.Camera->GetActorLocation()) * .01;
    }
    Material.SetVectorParameterValue(TEXT("WaterStrike"), FLinearColor(float(Strike.X), float(Strike.Y), float(Strike.Z), StrikePower));
    In.WaterGrid.BindMaterial(Material);
    if (In.bHasWaterSim) UpdateInteractions(bP3);
}

namespace
{
    void SetCloudLight(UMaterialInstanceDynamic& Material, const FBridgeAuroraCloudLight& Light, float Strength, TFunctionRef<float()> ReadCloudCeiling)
    {
        Material.SetScalarParameterValue(TEXT("CloudSHStrength"), Light.bValid ? Strength : 0.0f);
        if (!Light.bValid)
            return;

        static const FName Names[] = {TEXT("CloudSH0"), TEXT("CloudSHX"), TEXT("CloudSHY"), TEXT("CloudSHZ")};
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(Names); ++Index)
        {
            const FVector3f& Band = Light.Bands[Index];
            Material.SetVectorParameterValue(Names[Index], FLinearColor(Band.X, Band.Y, Band.Z));
        }
        Material.SetScalarParameterValue(TEXT("CloudSHCeiling"), FMath::Clamp(ReadCloudCeiling(), 0.01f, 8.0f));
    }
}

void BridgeEnvironmentMaterials::WriteSky(const FSkyInput& In, const FSkyControls& Controls)
{
    if (In.ActiveSky && In.Environment && In.Environment->Dimension == BridgeWire::EDimension::Overworld)
    {
        const float SkyRadiance = In.ExposureSim.GetCaveSkyRadiance();
        In.ActiveSky->SetScalarParameterValue(TEXT("EnvClock"), In.Climate.Clock());
        In.ActiveSky->SetScalarParameterValue(TEXT("CloudWeather"), In.Climate.Overcast());
        const float SolarDisk = FMath::Lerp(1.0f, Controls.WeatherSunDiskVisibility(In.Climate.Overcast(), In.Climate.Thunder()),
            In.AtmosphereBus.LiquidWeather * In.AtmosphereBus.AtmoWeatherFade * (1.0f - In.OrbitNightUnlock));
        In.ActiveSky->SetScalarParameterValue(TEXT("SunDiskLuminanceScale"),
            FMath::Clamp(Controls.ReadSunDisk(), 0.0f, 16.0f) * SkyRadiance * SolarDisk);
        In.ActiveSky->SetScalarParameterValue(TEXT("MoonPhase"), In.MoonPhase);
        In.ActiveSky->SetScalarParameterValue(TEXT("MoonLuminance"), SkyRadiance);
        In.ActiveSky->SetScalarParameterValue(TEXT("SkyFlash"), In.AtmosphereBus.SkyFlash);
        const float FallbackTier = In.bDrawCloudPlane ? 0.0f : FMath::Max(1.0f, In.QualityTier);
        In.ActiveSky->SetScalarParameterValue(TEXT("CloudQualityTier"), FallbackTier);
        Controls.UpdateNightSkyParameters(*In.ActiveSky, int32(In.QualityTier), In.Climate.Clock(), SkyRadiance);
        In.ActiveSky->SetScalarParameterValue(TEXT("CloudFallbackLum"), In.CloudFallbackLum * SkyRadiance);
        In.ActiveSky->SetScalarParameterValue(TEXT("SkyFlashLum"), In.SkyFlashLum * SkyRadiance);
        In.ActiveSky->SetVectorParameterValue(TEXT("SunDirection"), In.SunDirParam);
        In.ActiveSky->SetVectorParameterValue(TEXT("MoonDirection"), In.MoonDirParam);
        In.ActiveSky->SetScalarParameterValue(TEXT("NightMoonShaftSeed"), In.TerrainMoon->bEnableLightShaftBloom ? 1.0f : 0.0f);
        In.ActiveSky->SetVectorParameterValue(TEXT("WindVector"), In.WindVec);
        if (In.Aurora)
        {
            In.Aurora->Update(*In.ActiveSky, In.Climate.Clock(), In.NightWeight * SkyRadiance, In.SunDirection,
                In.MoonDirection, In.MoonPhase, In.Climate.Overcast() * In.AtmosphereBus.AtmoWeatherFade,
                int32(In.QualityTier), In.TerrainAtmosphere->BottomRadius, In.TerrainAtmosphere->AtmosphereHeight, In.Water);
            const FBridgeAuroraCloudLight& Light = In.Aurora->UpdateCloudLight(In.DeltaSeconds);
            const float CloudSH = In.NightWeight * FMath::Clamp(Controls.ReadNightCloudSH(), 0.0f, 2.0f);
            In.AtmosphereBus.AuroraLight = Light;
            SetCloudLight(*In.ActiveSky, Light, CloudSH * SkyRadiance, Controls.ReadCloudCeiling);
            if (In.ActiveSky == In.CirrusSkyMaterial || In.ActiveSky == In.SpaceCirrusSkyMaterial)
            {
                In.ActiveSky->SetScalarParameterValue(TEXT("NightCirrusSHStrength"), Light.bValid ?
                    In.NightWeight * FMath::Clamp(Controls.ReadNightCirrusSH(), 0.0f, 2.0f) * SkyRadiance : 0.0f);
            }
            if (auto* Volume = Cast<UMaterialInstanceDynamic>(In.TerrainClouds->GetMaterial()); Volume && In.TerrainClouds->IsVisible())
            {
                const FVector AnchorCm = In.TerrainAtmosphere->GetComponentLocation() + FVector(0.0, 0.0, 200000.0);
                Volume->SetVectorParameterValue(TEXT("CloudSHAnchor"), FLinearColor(AnchorCm.X, AnchorCm.Y, AnchorCm.Z));
                const float VolumeSHScale = (Volume == In.StockCloudMaterial || Volume == In.SpaceStockCloudMaterial) ? 1.0f :
                    FMath::Lerp(In.MoonlessCloudSHScale, 1.0f, Controls.MoonIlluminatedFraction(In.MoonPhase));
                SetCloudLight(*Volume, Light, CloudSH * VolumeSHScale, Controls.ReadCloudCeiling);
            }
        }
    }
    else if (In.Aurora)
    {
        In.Aurora->Reset();
    }
}

void BridgeEnvironmentMaterials::BindLightingLodVolume(const TArray<TObjectPtr<UMaterialInstanceDynamic>>& TerrainMaterials, UVolumeTexture& Volume)
{
    static const FName VolumeParameter(TEXT("LightingLodVolume"));
    for (int32 Layer = 0; Layer < TerrainMaterials.Num(); ++Layer)
    {
        if (Layer != McTerrain::Water) TerrainMaterials[Layer]->SetTextureParameterValue(VolumeParameter, &Volume);
    }
}
