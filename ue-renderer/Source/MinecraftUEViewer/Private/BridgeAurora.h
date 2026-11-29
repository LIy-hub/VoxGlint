#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"

class FBridgeAuroraView;
class UMaterialInstanceDynamic;
class UTexture2D;
class UTextureRenderTarget2D;
class UWorld;

struct FBridgeAuroraCloudLight
{
    // Constant, world X, Y and Z. Basis normalization and A_l / pi are already applied.
    FVector3f Bands[4]{};
    bool bValid = false;
};

class FBridgeAurora final
{
public:
    explicit FBridgeAurora(UWorld* World);
    ~FBridgeAurora();

    void Update(UMaterialInstanceDynamic& Sky, float Clock, float NightWeight, const FVector3f& SunDirection,
                const FVector3f& MoonDirection, float MoonPhase, float Overcast,
                int32 Tier, float PlanetRadiusKm, float AtmosphereHeightKm, UMaterialInstanceDynamic* Water);
    void Reset();
    const FBridgeAuroraCloudLight& UpdateCloudLight(float DeltaSeconds);

    // The current signed L2 radiance coefficients become readable on the next frame.
    UTextureRenderTarget2D* GetLightField() const { return LightField.Get(); }

private:
    TStrongObjectPtr<UTextureRenderTarget2D> LightField;
    TStrongObjectPtr<UTextureRenderTarget2D> WaterNightProjection;
    TStrongObjectPtr<UTexture2D> GalaxyMap;
    TStrongObjectPtr<UTexture2D> AuroraField;
    TSharedPtr<FBridgeAuroraView, ESPMode::ThreadSafe> View;
    FBridgeAuroraCloudLight CloudLight;
};
