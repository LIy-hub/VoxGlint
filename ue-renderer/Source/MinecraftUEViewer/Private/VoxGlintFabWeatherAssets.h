#pragma once

#include "Kismet/BlueprintFunctionLibrary.h"
#include "VoxGlintFabWeatherAssets.generated.h"

class UMaterialInterface;

UCLASS()
class UVoxGlintFabWeatherAssets final : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintCallable, Category="VoxGlint|Editor")
    static bool BuildSurfaceSystems(UMaterialInterface* Drip, UMaterialInterface* Splash, UMaterialInterface* Droplet);

    UFUNCTION(BlueprintCallable, Category="VoxGlint|Editor")
    static bool BuildCloudLightRays();
};
