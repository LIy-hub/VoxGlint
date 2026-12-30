#include "BridgeAtmosphereBus.h"
#include "BridgeRegionalWeather.h"
#include "BridgeScenePresentation.h"

void FBridgeAtmosphereBus::Advance(float Dt, const UMinecraftWeatherSubsystem* Weather, float Wind,
                                   const TOptional<FVector>& Strike, bool bAllowSheet, bool bTwoCloudLayers, float RegionalDeckTopKm)
{
    const FMinecraftWeatherSample Sample = Weather ? Weather->SampleWeatherAt(CameraLocation) : FMinecraftWeatherSample();
    const auto Target = Weather ? Weather->SampleClimateWeightsAt(CameraLocation) : FMinecraftClimateWeights();
    const float T = bInitialized ? 1.f - FMath::Exp(-Dt * 1.8f) : 1.f;
    bInitialized = true;
    Climate.Temperate = FMath::Lerp(Climate.Temperate, Target.Temperate, T);
    Climate.Dry = FMath::Lerp(Climate.Dry, Target.Dry, T);
    Climate.Cold = FMath::Lerp(Climate.Cold, Target.Cold, T);
    Climate.Humid = FMath::Lerp(Climate.Humid, Target.Humid, T);
    Climate.Unknown = FMath::Lerp(Climate.Unknown, Target.Unknown, T);
    const float Dry = Climate.Dry, Cold = Climate.Cold, Humid = Climate.Humid;
    LiquidWeather = 1.f - FMath::Clamp(Dry + FMath::Max(Cold, Snow), 0.f, 1.f);
    DryingScale = 1.f + .60f * Dry - .60f * Cold - .45f * Humid;
    const float Sun = SunDirection.Z;
    GoldenHour = FMath::Exp(-FMath::Square(Sun - .1f) * 32.f);
    auto Blend = [&](float Clear, float Gold, float Wet, float Storm)
    {
        return FMath::Lerp(FMath::Lerp(FMath::Lerp(Clear, Gold, GoldenHour), Wet, Overcast), Storm, Thunder);
    };
    const bool bRegionalDeck = RegionalDeckTopKm > MainCloud.BottomKm();
    if (bRegionalDeck)
    {
        LayerBottomKm = MainCloud.BottomKm();
        LayerHeightKm = RegionalDeckTopKm - LayerBottomKm;
    }
    else
    {
        LayerBottomKm = bTwoCloudLayers ? Blend(1.45f, 1.45f, 1.30f, 1.00f) : Blend(1.6f, 1.5f, 1.3f, 1.1f);
        LayerHeightKm = bTwoCloudLayers ? Blend(4.85f, 5.0f, 5.4f, 6.6f) : Blend(2.2f, 2.4f, 3.4f, 5.2f);
    }
    // Keep full precipitation on hills. Use the shallow transition for the
    // compressed study, and a 110 metre transition in the normal atmosphere.
    BelowCloud = bHasOverworldSky ? BridgeScene::BelowCloudFade(HeightKm, LayerBottomKm,
        bRegionalDeck && !MainCloud.Physical ? .018f : .11f) : 1.f;
    AtmoWeatherFade = bHasOverworldSky ? BridgeScene::AtmosphereWeatherFade(true, HeightKm, LayerBottomKm, LayerHeightKm) : 1.f;
    bExposed = bOpenAir && OutdoorScattering > .6f &&
        Sample.Source != EMinecraftWeatherColumnSource::Unknown && !Sample.bCovered;
    const float Exposure = bExposed ? WeatherFade * BelowCloud : 0.f;
    PreviousWind = FLinearColor(WindDir2D.X, WindDir2D.Y, WindStrength, GustFactor);
    PreviousWindTravelCm = WindTravelCm;
    PreviousFlutterPhase = FlutterPhase;
    const float Angle = .3976f + .43f * FMath::Sin(.019f * Clock) + .11f * FMath::Sin(.081f * Clock);
    FMath::SinCos(&WindDir2D.Y, &WindDir2D.X, Angle);
    GustFactor = 1.f + (.10f + .17f * Thunder) *
        (.63f * FMath::Sin(1.57f * Clock) + .37f * FMath::Sin(3.71f * Clock));
    WindStrength = FMath::Clamp(Wind * GustFactor, 0.f, 1.f);
    if (CycloneWeight > 0.f)
    {
        const FVector2f Regional = FMath::Lerp(WindDir2D * (WindStrength * 14.f), CycloneWind, CycloneWeight);
        if (!Regional.IsNearlyZero()) WindDir2D = Regional.GetSafeNormal();
        WindStrength = FMath::Lerp(WindStrength, FMath::Clamp(CycloneWind.Size() / 44.f, 0.f, 1.f), CycloneWeight);
    }
    WindTravelCm += FVector2D(WindDir2D) * (Dt * FMath::Lerp(92.f, 424.f + 420.f * Thunder, WindStrength));
    FlutterPhase = FMath::Fmod(FlutterPhase + Dt * FMath::Lerp(7.5f, 14.f, WindStrength), UE_TWO_PI);
    MieColor = FLinearColor(1.f - .18f * Cold - .10f * Humid, .90f - .16f * Dry, .62f - .21f * Dry + .38f * Cold + .27f * Humid);
    const float WetAir = (1.f - (1.f - .66f * Overcast) * (1.f - Thunder)) * LiquidWeather;
    const float StormAir = (1.f - (1.f - .22f * Overcast) * (1.f - Thunder)) * LiquidWeather;
    MieColor = FMath::Lerp(MieColor, FLinearColor(.58f, .70f, .86f), StormAir);
    FogColor = FMath::Lerp(FLinearColor(.76f, .85f, 1.f), FLinearColor(1.f, .67f, .35f), Dry);
    FogColor = FMath::Lerp(FogColor, FLinearColor(1.f, .79f, .58f), GoldenHour * (1.f - Overcast) * .42f);
    FogColor = FMath::Lerp(FogColor, FLinearColor(.42f, .54f, .68f), WetAir);

    // Rain history follows outdoor climate even when the viewer ducks under a roof.
    const float Liquid = Overcast * (1.f - Dry - Cold) * PrecipitationWeight;
    if (Liquid > .025f)
    {
        RecentRainEnergy += (1.f - RecentRainEnergy) * (1.f - FMath::Exp(-Dt * Liquid * .22f));
        TimeSinceRainStop = 0.f;
    }
    else
    {
        RecentRainEnergy *= FMath::Exp(-Dt / FMath::Lerp(180.f, 120.f, FMath::Clamp(DryingScale / 1.6f, 0.f, 1.f)));
        TimeSinceRainStop += Dt;
    }
    SnowCover = FMath::Clamp(SnowCover + Dt * (.025f * Snow - .006f * (1.f - Cold) * (1.f - Snow)), 0.f, 1.f);
    Dust = Exposure * FMath::SmoothStep(.25f, .8f, Dry) * FMath::Max(FMath::SmoothStep(.15f, .95f, Overcast),
           FMath::SmoothStep(.55f, .95f, WindStrength));
    Debris = Exposure * FMath::Max(0.f, 1.f - Dry - Cold) * FMath::SmoothStep(.42f, .93f, WindStrength);
    Rainbow = Exposure * FMath::SmoothStep(.35f, .8f, RecentRainEnergy) * (1.f - FMath::SmoothStep(.14f, .48f, Overcast)) *
        FMath::SmoothStep(.04f, .14f, Sun) * (1.f - FMath::SmoothStep(.42f, .58f, Sun)) *
        (1.f - FMath::SmoothStep(45.f, 90.f, TimeSinceRainStop)) * (1.f - Dry);
    // Keep a thin layer near the ground after rain. Strong gusts break up fair-weather mist.
    const float ResidualMist = (.14f * GoldenHour + .38f * Humid * (.3f + GoldenHour) +
        .54f * RecentRainEnergy) * (1.f - Overcast) * (1.f - Dry) * (1.f - .58f * WindStrength);
    Fog = Exposure * FMath::Clamp(ResidualMist + (.44f * Overcast + .27f * Thunder) *
        (.24f + .76f * PrecipitationWeight), 0.f, 1.f);

    constexpr float FlashDuration = .29f;
    PulseSeconds = FMath::Max(0.f, PulseSeconds - Dt);
    if (Strike.IsSet())
    {
        bSheetLightning = false;
        LightningLocation = *Strike;
        PulseSeconds = FlashDuration;
        SheetDelay = Sequence.FRandRange(2.f, 5.5f) / FMath::Max(Thunder, .3f);
    }
    else if (bAllowSheet && Thunder > .3f && Exposure > 0.f && Dt > 0.f)
    {
        SheetDelay -= Dt;
        if (SheetDelay <= 0.f)
        {
            bSheetLightning = true;
            const double Bearing = Sequence.FRandRange(-PI, PI);
            LightningLocation = CameraLocation + FVector(FMath::Cos(Bearing), FMath::Sin(Bearing), 0.) *
                                Sequence.FRandRange(85000.f, 290000.f);
            PulseSeconds = FlashDuration;
            SheetDelay = Sequence.FRandRange(2.f, 5.5f) / Thunder;
        }
    }
    else if (!bAllowSheet || Thunder <= .3f)
    {
        SheetDelay = 2.5f;
        if (bSheetLightning) PulseSeconds = 0.f;
    }
    LightningLocation.Z = CameraLocation.Z + (LayerBottomKm - HeightKm) * 100000.;
    const float Age = FlashDuration - PulseSeconds;
    const float Core = 1.f - FMath::SmoothStep(.018f, .115f, Age);
    const float Reflash = .70f * FMath::SmoothStep(.128f, .156f, Age) *
        (1.f - FMath::SmoothStep(.17f, FlashDuration, Age));
    LightningIntensity = (Core + Reflash) * (bSheetLightning ? .72f : 1.f) * WeatherFade;
    if (PulseSeconds <= 0.f) bSheetLightning = false;
    SkyFlash = FMath::Max(SkyFlash * WeatherFade, LightningIntensity);
}
