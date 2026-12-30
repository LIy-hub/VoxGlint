#pragma once

#include "BridgeWire.h"

namespace BridgeScene
{
    // Dimension describes the skybox. Weather is a separate capability. Legacy
    // packets never opted a skyless mod dimension into precipitation.
    inline bool AllowsWeather(const BridgeWire::FEnvironmentState& State)
    {
        using namespace BridgeWire;
        if (State.Dimension != EDimension::Overworld && State.Dimension != EDimension::Other) return false;
        return (State.Flags & WeatherCapabilityKnown) != 0
            ? (State.Flags & WeatherCapabilityAllowed) != 0
            : State.Dimension == EDimension::Overworld;
    }

    inline float SurfaceRain(const BridgeWire::FEnvironmentState& State)
    {
        using namespace BridgeWire;
        const bool bRaining = (State.Flags & WeatherCapabilityKnown) != 0
            ? (State.Flags & WeatherRaining) != 0 : State.GlobalRain > 0.2f;
        return AllowsWeather(State) && bRaining ? State.GlobalRain : 0.f;
    }

    inline bool AllowsOrbit(const FString& DimensionId, const TArray<FString>& AdditionalDimensions)
    {
        // World packets before the dimension field used the skybox alone.
        if (DimensionId.IsEmpty() || DimensionId.Equals(TEXT("minecraft:overworld"), ESearchCase::CaseSensitive)) return true;
        return AdditionalDimensions.ContainsByPredicate([&DimensionId](const FString& Candidate)
        {
            return DimensionId.Equals(Candidate, ESearchCase::CaseSensitive);
        });
    }

    inline float WeatherFade(bool bAllowed, bool bOpenAir, bool bHasOverworldSky,
        float OutdoorScattering, float FogFade, float HeightKm)
    {
        if (!bAllowed || !bOpenAir) return 0.f;
        // A skyless dimension has no Overworld cloud deck or orbital cutoff.
        return bHasOverworldSky ? OutdoorScattering * FogFade * (1.f - FMath::SmoothStep(1.f, 2.f, HeightKm)) : 1.f;
    }

    inline float BelowCloudFade(float HeightKm, float LayerBottomKm, float TransitionKm = 0.11f)
    {
        return FMath::SmoothStep(0.f, FMath::Max(0.001f, TransitionKm), LayerBottomKm - HeightKm);
    }

    inline float AtmosphereWeatherFade(bool bHasOverworldSky, float HeightKm, float LayerBottomKm, float LayerHeightKm)
    {
        if (!bHasOverworldSky) return 0.f;
        const float CloudTopKm = LayerBottomKm + FMath::Max(0.001f, LayerHeightKm);
        return 1.f - FMath::SmoothStep(LayerBottomKm, CloudTopKm, HeightKm);
    }

    struct FWeatherTextures
    {
        bool bSnowNormal = false;
        bool bGlassDroplets = false;
    };

    // Each new set of material instances needs its own bindings, even when a
    // scene reuses the same cached atlas and weather adapter. Failed optional
    // textures remain distinguishable from successful binds without reloading
    // the same missing assets every frame.
    struct FTerrainWeatherBinding
    {
        void Invalidate()
        {
            bReady = false;
            AppliedGeneration = 0;
            Textures = {};
            bFab = false;
        }

        void PublishMaterials()
        {
            Invalidate();
            ++MaterialGeneration;
            bReady = true;
        }

        template <typename BindType>
        void Reconcile(bool bUseFab, BindType&& Bind)
        {
            if (!bReady || (AppliedGeneration == MaterialGeneration && bFab == bUseFab)) return;
            Textures = Bind(bUseFab);
            bFab = bUseFab;
            AppliedGeneration = MaterialGeneration;
        }

        uint64 MaterialGeneration = 0;
        uint64 AppliedGeneration = 0;
        FWeatherTextures Textures;
        bool bReady = false;
        bool bFab = false;
    };
}
