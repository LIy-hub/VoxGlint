#pragma once
#include "MinecraftWeatherSubsystem.h"
#include "BridgeWire.h"

namespace BridgeWeatherQuery
{
inline FMinecraftWeatherSnapshot Classify(const BridgeWire::FEnvironmentState& State,
    FMinecraftWeatherSnapshot Snapshot)
{
    Snapshot.Dimension = static_cast<EMinecraftWeatherDimension>(State.Dimension);
    Snapshot.GlobalPrecipitation = State.GlobalRain;
    Snapshot.Thunder = State.Thunder;
    Snapshot.SkyFlash = State.SkyFlash;
    Snapshot.ReportedCameraRain = State.LocalRain;
    Snapshot.ReportedCameraSnow = State.LocalSnow;
    Snapshot.GameTimeSeconds = State.GameTimeSec;
    if ((State.Flags & BridgeWire::WeatherCapabilityKnown) != 0)
    {
        Snapshot.Capability = (State.Flags & BridgeWire::WeatherCapabilityAllowed) != 0
            ? EMinecraftWeatherCapability::Supported : EMinecraftWeatherCapability::Disabled;
        Snapshot.bIsRaining = (State.Flags & BridgeWire::WeatherRaining) != 0;
        Snapshot.bIsThundering = (State.Flags & BridgeWire::WeatherThundering) != 0;
        if (Snapshot.Capability == EMinecraftWeatherCapability::Disabled)
        {
            Snapshot.Condition = EMinecraftWeatherCondition::Clear;
        }
        else
        {
            Snapshot.Condition = Snapshot.bIsThundering ? EMinecraftWeatherCondition::Thunderstorm :
                Snapshot.bIsRaining ? EMinecraftWeatherCondition::Rain : EMinecraftWeatherCondition::Clear;
        }
        return Snapshot;
    }

    const bool bLegacyWeather = State.Dimension != BridgeWire::EDimension::Nether &&
        State.Dimension != BridgeWire::EDimension::End;
    Snapshot.bIsRaining = bLegacyWeather && State.GlobalRain > 0.2f;
    Snapshot.bIsThundering = bLegacyWeather && State.Thunder > 0.9f;
    if (!Snapshot.bIsRaining)
    {
        Snapshot.Condition = EMinecraftWeatherCondition::Clear;
    }
    else if (State.Dimension == BridgeWire::EDimension::Overworld)
    {
        Snapshot.Condition = Snapshot.bIsThundering ? EMinecraftWeatherCondition::Thunderstorm : EMinecraftWeatherCondition::Rain;
    }
    return Snapshot;
}
}
