#include "VoxGlintUdwAdapter.h"

bool AVoxGlintUdwAdapter::InitializeMinecraftWeather_Implementation(UMinecraftWeatherSubsystem*, AActor*)
{
    return false;
}

bool AVoxGlintUdwAdapter::ApplyMinecraftWeather_Implementation(const FVoxGlintUdwFrame&)
{
    return false;
}

bool AVoxGlintUdwAdapter::RenderMinecraftLightning_Implementation(const FMinecraftLightningEvent&)
{
    return false;
}
