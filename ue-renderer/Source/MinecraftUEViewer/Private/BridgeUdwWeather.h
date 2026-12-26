#pragma once

#include "CoreMinimal.h"

class AActor;
class AVoxGlintUdwAdapter;
class UMinecraftWeatherSubsystem;
struct FMinecraftLightningEvent;
struct FVoxGlintUdwFrame;

class FBridgeUdwWeather
{
public:
    static bool IsRequested();

    FBridgeUdwWeather(AActor& Owner, AActor& Camera, UMinecraftWeatherSubsystem& Weather);
    ~FBridgeUdwWeather();

    bool IsReady() const;
    bool IsFab() const;
    bool ProvidesLocalLightningFlash() const;
    bool Apply(const FVoxGlintUdwFrame& Frame);
    bool RenderLightning(const FMinecraftLightningEvent& Event);

private:
    TWeakObjectPtr<AVoxGlintUdwAdapter> Adapter;
#if !UE_BUILD_SHIPPING
    double NextFrameTrace = 0.0;
#endif
};
