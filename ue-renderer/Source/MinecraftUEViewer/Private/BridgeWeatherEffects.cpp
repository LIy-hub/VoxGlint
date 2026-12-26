#include "BridgeWeatherEffects.h"

#include "BridgeAtmosphereBus.h"
#include "BridgeQuality.h"
#include "Camera/CameraComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Misc/CommandLine.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"

DEFINE_LOG_CATEGORY_STATIC(LogBridgeWeatherFX, Log, All);

namespace
{
    template<class T>
    T* LoadWeatherAsset(const TCHAR* Relative)
    {
        const FString Path = FString(TEXT("/Game/UltraDynamicSky/")) + Relative;
        T* Asset = FPackageName::DoesPackageExist(Path) ?
            LoadObject<T>(nullptr, *(Path + TEXT(".") + FPackageName::GetShortName(Path))) : nullptr;
        UE_CLOG(!Asset, LogBridgeWeatherFX, Warning, TEXT("Optional weather asset unavailable: %s. Run install_fab_uds_udw_suite.py."), *Path);
        return Asset;
    }

    FLinearColor Direction(const FVector3f& V)
    {
        return FLinearColor(V.X, V.Y, V.Z, 0.f);
    }
}

void FBridgeWeatherEffects::Bind(AActor& Owner)
{
    const TCHAR* Names[Count] = { TEXT("VoxGlint/M_VoxGlintScreenDroplets"), TEXT("VoxGlint/M_VoxGlintScreenFrost"),
        TEXT("VoxGlint/M_VoxGlintWindFog"), TEXT("VoxGlint/M_VoxGlintVolumetricFog") };
    for (int32 I = 0; I < Count; ++I)
    {
        if (UMaterialInterface* Source = LoadWeatherAsset<UMaterialInterface>(Names[I]))
        {
            Materials[I].Reset(UMaterialInstanceDynamic::Create(Source, &Owner));
        }
    }
    if (Materials[Frost])
    {
        UTexture2D* Scatter = LoadWeatherAsset<UTexture2D>(TEXT("Textures/Weather/Frost_Scatter"));
        UTexture2D* Normal = LoadWeatherAsset<UTexture2D>(TEXT("Textures/Weather/Snow_Normal"));
        if (Scatter && Normal)
        {
            Materials[Frost]->SetTextureParameterValue(TEXT("Scatter Tex"), Scatter);
            Materials[Frost]->SetTextureParameterValue(TEXT("Normal Tex"), Normal);
        }
        else Materials[Frost].Reset();
    }
    if (Materials[Mist])
    {
        UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
        if (!ensure(Cube)) return;
        UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(&Owner);
        Component->SetMobility(EComponentMobility::Movable);
        Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Component->SetGenerateOverlapEvents(false);
        Component->SetCanEverAffectNavigation(false);
        Component->SetCastShadow(false);
        Component->SetVisibleInRayTracing(false);
        Component->SetVisibility(false);
        Component->SetStaticMesh(Cube);
        Component->SetMaterial(0, Materials[Mist].Get());
        Component->SetWorldScale3D(FVector(240., 240., 94.));
        Component->RegisterComponentWithWorld(Owner.GetWorld());
        Volume = Component;
        Materials[Mist]->SetScalarParameterValue(TEXT("Ignore Water Level"), 1.f);
        Materials[Mist]->SetScalarParameterValue(TEXT("Weather Mask"), 0.f);
        Materials[Mist]->SetScalarParameterValue(TEXT("3D Noise Max Samples"), 3.f);
        Materials[Mist]->SetScalarParameterValue(TEXT("Global Extinction"), .012f);
        Materials[Mist]->SetScalarParameterValue(TEXT("Ground Fog Extinction"), 0.f);
    }
}

void FBridgeWeatherEffects::Publish(const FBridgeAtmosphereBus& Bus, float Wetness, float Puddles)
{
    auto* MPC = Collection.Get();
    if (!MPC || !MPC->IsCollectionValid()) return;
    auto Scalar = [this, MPC](FName Key, float Value)
    {
        float Old;
        if (!PreviousScalars.Contains(Key))
        {
            if (!ensure(MPC->GetScalarParameterValue(Key, Old))) return;
            PreviousScalars.Add(Key, Old);
        }
        MPC->SetScalarParameterValue(Key, Value);
    };
    auto Vector = [this, MPC](FName Key, FLinearColor Value)
    {
        FLinearColor Old;
        if (!PreviousVectors.Contains(Key))
        {
            if (!ensure(MPC->GetVectorParameterValue(Key, Old))) return;
            PreviousVectors.Add(Key, Old);
        }
        MPC->SetVectorParameterValue(Key, Value);
    };
    const float LocalFade = Bus.WeatherFade * Bus.BelowCloud;
    Scalar(TEXT("Raining"), Bus.Rain * LocalFade);
    Scalar(TEXT("Snowing"), Bus.Snow * LocalFade);
    Scalar(TEXT("Snowy"), Bus.SnowCover);
    Scalar(TEXT("Dusty"), Bus.Dust);
    Scalar(TEXT("Cloud Coverage"), Bus.Overcast * Bus.AtmoWeatherFade);
    Scalar(TEXT("Fog"), Bus.Fog);
    Scalar(TEXT("Last Frame Wind Intensity"), LastWind);
    Scalar(TEXT("Wind Intensity"), Bus.WindStrength);
    LastWind = Bus.WindStrength;
    Scalar(TEXT("Wind Angle"), FMath::RadiansToDegrees(FMath::Atan2(Bus.WindDir2D.Y, Bus.WindDir2D.X)));
    Scalar(TEXT("Puddle Coverage"), Puddles);
    Scalar(TEXT("Wet"), Wetness);
    Scalar(TEXT("DLWE_Base Wetness"), Wetness);
    Scalar(TEXT("Snow Depth"), Bus.SnowCover * 14.f);
    Scalar(TEXT("Cloud Main Layer Bottom Altitude"), float(Bus.CameraLocation.Z) + (Bus.LayerBottomKm - Bus.HeightKm) * 100000.f);
    // Biome proxy for the material only. Never use this to decide MC rain versus snow.
    Scalar(TEXT("Global Temperature (C)"), 12.f + 9.f * Bus.SunDirection.Z + 16.f * Bus.Climate.Dry -
        28.f * Bus.Climate.Cold + 5.f * Bus.Climate.Humid);
    Vector(TEXT("Sun Vector"), Direction(-Bus.SunDirection));
    Vector(TEXT("Moon Vector"), Direction(-Bus.MoonDirection));
    Vector(TEXT("Wind Force"), FLinearColor(Bus.WindDir2D.X * Bus.WindStrength, Bus.WindDir2D.Y * Bus.WindStrength, 0.f, 0.f));
    Vector(TEXT("Ambient Fog Color"), Bus.FogColor);
    Vector(TEXT("Lightning Color"), FLinearColor(.65f, .79f, 1.f) * Bus.SkyFlash);
}

void FBridgeWeatherEffects::SetWeight(EEffect Effect, float Weight)
{
    auto* Mat = Materials[Effect].Get();
    if (!Mat || !Target.IsValid()) return;
    auto& Entries = Target->PostProcessSettings.WeightedBlendables.Array;
    const int32 Index = Entries.IndexOfByPredicate([Mat](const FWeightedBlendable& E){ return E.Object == Mat; });
    if (Weight <= .001f)
    {
        if (Index != INDEX_NONE) Entries.RemoveAt(Index);
        return;
    }
    Mat->SetScalarParameterValue(TEXT("VoxWeatherWeight"), Weight);
    if (Index == INDEX_NONE) Entries.Emplace(1.f, Mat);
}

void FBridgeWeatherEffects::Update(AActor& Owner, UCameraComponent& Camera, const UMinecraftWeatherSubsystem* Weather,
    const FBridgeAtmosphereBus& B, float Dt, float Wetness, float Puddles, bool bClouds, bool bWeather, bool bVolumetric)
{
    if (!bClouds && !bWeather)
    {
        if (bTriedCollection || Target.IsValid()) Reset();
        return;
    }
    if (!bTriedCollection)
    {
        bTriedCollection = true;
        if (auto* MPC = LoadWeatherAsset<UMaterialParameterCollection>(TEXT("Materials/Weather/UltraDynamicWeather_Parameters")))
            Collection = Owner.GetWorld()->GetParameterCollectionInstance(MPC);
    }
    Publish(B, Wetness, Puddles);
    if (Target.Get() && (!bWeather || Target.Get() != &Camera)) ReleaseWeather();
    if (!bWeather || !Weather) return;
    if (!Target.IsValid())
    {
        Target = &Camera;
        Bind(Owner);
    }
    const int32 Mode = BridgeQuality::WeatherLensFx();
    const float LocalWeatherFade = B.WeatherFade * B.BelowCloud;
    const bool bLens = Mode > 0 && !B.bPhoto && LocalWeatherFade > .001f;
    const float Look = .60f + .40f * float(Camera.GetForwardVector().Z);
    const auto Sample = Weather->SampleWeatherAt(B.CameraLocation);
    const float Rain = B.bExposed && Sample.Precipitation == EMinecraftPrecipitation::Rain ? B.Rain * Look : 0.f;
    const float FrostAmount = B.bExposed && Sample.Precipitation == EMinecraftPrecipitation::Snow ? B.Snow * B.Climate.Cold : 0.f;
    LensRain = bLens ? FMath::FInterpConstantTo(LensRain, Rain, Dt, Rain > LensRain ? .68f : 1.f/3.5f) : 0.f;
    LensFrost = bLens ? FMath::FInterpConstantTo(LensFrost, FrostAmount, Dt, .23f) : 0.f;
    const float Distortion = BridgeQuality::FrameGenerationActive() ? .6f : 1.f;
    const float LensScale = (Mode == 2 ? .64f : .34f) * LocalWeatherFade;
    if (Materials[Drops] && LensRain > 0.f)
    {
        auto* Mat = Materials[Drops].Get();
        Mat->SetScalarParameterValue(TEXT("Drops Time"), B.Clock);
        Mat->SetScalarParameterValue(TEXT("Drips Intensity"), LensRain * .65f);
        Mat->SetScalarParameterValue(TEXT("Drops Intensity"), LensRain);
        Mat->SetScalarParameterValue(TEXT("Outer Strength"), .68f * Distortion);
        Mat->SetScalarParameterValue(TEXT("Inner Strength"), .10f * Distortion);
        Mat->SetScalarParameterValue(TEXT("Blur Amount"), .00055f * Distortion);
    }
    if (Materials[Frost] && LensFrost > 0.f)
    {
        Materials[Frost]->SetScalarParameterValue(TEXT("Distortion"), .06f * Distortion);
        Materials[Frost]->SetScalarParameterValue(TEXT("Strength"), .78f);
        Materials[Frost]->SetScalarParameterValue(TEXT("Falloff Center"), 0.f);
    }
    SetWeight(Drops, LensRain * LensScale);
    SetWeight(Frost, LensFrost * LensScale);
    const float Blizzard = B.bExposed ? LocalWeatherFade * FMath::SmoothStep(.35f,.85f,B.Climate.Cold) *
        FMath::SmoothStep(.35f,.90f,B.Snow) * FMath::SmoothStep(.45f,.8f,B.WindStrength) : 0.f;
    SetWeight(WindFog, .22f * Blizzard);
    const auto Grid = Weather->GetPrecipitationGrid();
    const bool bMist = bVolumetric && Grid.bValid && Grid.Texture && Grid.SizeInBlocks > 0 &&
        BridgeQuality::PresetTier() >= 2 && B.Fog > .03f && BridgeQuality::FogDensityScale() > .01f && Volume.IsValid();
    if (bMist)
    {
        auto* Mat = Materials[Mist].Get();
        const double X = double(Grid.OriginXZ.Y) * 100., Y = -double(Grid.OriginXZ.X) * 100.;
        Mat->SetVectorParameterValue(TEXT("VoxOriginHigh"), FLinearColor(float(X), float(Y), 1.f/Grid.SizeInBlocks, 0.f));
        Mat->SetVectorParameterValue(TEXT("VoxOriginLow"), FLinearColor(float(X-float(X)), float(Y-float(Y)), FMath::Lerp(.0034f, .00092f, B.Overcast), 0.f));
        Mat->SetTextureParameterValue(TEXT("VoxGrid"), Grid.Texture);
        Mat->SetScalarParameterValue(TEXT("VoxWeatherWeight"), B.Fog * BridgeQuality::FogDensityScale());
        Mat->SetScalarParameterValue(TEXT("Global Extinction"),
            FMath::Lerp(0.012f, FMath::Lerp(0.009f, 0.008f, B.Thunder), B.Overcast * B.LiquidWeather));
        Mat->SetVectorParameterValue(TEXT("Albedo"), B.FogColor);
        // World-anchored phase follows integrated travel across precipitation-grid recenters.
        constexpr double MistPeriodCm = 32768.;
        const double DriftX = FMath::Fmod(X - B.WindTravelCm.X * .62, MistPeriodCm);
        const double DriftY = FMath::Fmod(Y - B.WindTravelCm.Y * .62, MistPeriodCm);
        Mat->SetVectorParameterValue(TEXT("VoxMistTravel"), FLinearColor(float(DriftX), float(DriftY), B.WindStrength, 0.f));
        Mat->SetVectorParameterValue(TEXT("Move Speed"), FLinearColor::Black);
        Volume->SetWorldLocation(B.CameraLocation.GridSnap(1600.));
    }
    if (Volume.IsValid()) Volume->SetVisibility(bMist);
#if !UE_BUILD_SHIPPING
    static const bool bTrace = FParse::Param(FCommandLine::Get(), TEXT("BridgeTraceUDW"));
    if (bTrace && FPlatformTime::Seconds() >= NextTrace)
    {
        NextTrace = FPlatformTime::Seconds() + .25;
        UE_LOG(LogBridgeWeatherFX, Display, TEXT("Atmosphere exposed=%d wind=%.3f rainEnergy=%.3f dust=%.3f debris=%.3f rainbow=%.3f mist=%d blizzard=%.3f drops=%.3f frost=%.3f sheet=%d"),
            B.bExposed, B.WindStrength, B.RecentRainEnergy, B.Dust, B.Debris, B.Rainbow, bMist, Blizzard, LensRain, LensFrost, B.bSheetLightning);
    }
#endif
}

void FBridgeWeatherEffects::StripLens(FPostProcessSettings& Settings) const
{
    Settings.WeightedBlendables.Array.RemoveAll([this](const FWeightedBlendable& E)
    {
        return E.Object && (E.Object == Materials[Drops].Get() || E.Object == Materials[Frost].Get());
    });
}

void FBridgeWeatherEffects::ReleaseWeather()
{
    if (Volume.IsValid()) Volume->DestroyComponent();
    Volume.Reset();
    for (int32 I = 0; I < Count; ++I)
    {
        if (I != Mist) SetWeight(EEffect(I), 0.f);
        Materials[I].Reset();
    }
    LensRain = LensFrost = 0.f;
    Target.Reset();
}

void FBridgeWeatherEffects::Reset()
{
    ReleaseWeather();
    if (auto* MPC = Collection.Get(); MPC && MPC->IsCollectionValid())
    {
        for (const auto& Pair : PreviousScalars) MPC->SetScalarParameterValue(Pair.Key, Pair.Value);
        for (const auto& Pair : PreviousVectors) MPC->SetVectorParameterValue(Pair.Key, Pair.Value);
    }
    Collection.Reset();
    PreviousScalars.Reset();
    PreviousVectors.Reset();
    LastWind = 0.f;
    bTriedCollection = false;
}
