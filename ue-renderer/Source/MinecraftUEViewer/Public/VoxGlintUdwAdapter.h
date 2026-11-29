#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "MinecraftWeatherSubsystem.h"
#include "VoxGlintUdwAdapter.generated.h"

USTRUCT(BlueprintType)
struct MINECRAFTUEVIEWER_API FVoxGlintUdwFrame
{
    GENERATED_BODY()

    UPROPERTY(BlueprintReadOnly, Category="VoxGlint|Weather")
    FMinecraftWeatherSnapshot Weather;

    /** Weather at the camera for local effects such as audio. Use the grid to place particles across columns. */
    UPROPERTY(BlueprintReadOnly, Category="VoxGlint|Weather")
    FMinecraftWeatherSample CameraWeather;

    /** Minecraft biome and roof data for the area around the camera. */
    UPROPERTY(BlueprintReadOnly, Category="VoxGlint|Weather")
    FMinecraftPrecipitationGrid PrecipitationGrid;

    UPROPERTY(BlueprintReadOnly, Category="VoxGlint|Weather")
    FTransform CameraTransform = FTransform::Identity;

    UPROPERTY(BlueprintReadOnly, Category="VoxGlint|Weather")
    float Overcast = 0.0f;

    UPROPERTY(BlueprintReadOnly, Category="VoxGlint|Weather")
    float Thunder = 0.0f;

    /** Smoothed camera biome intensity. Use CameraWeather to determine roof cover. */
    UPROPERTY(BlueprintReadOnly, Category="VoxGlint|Weather")
    float LocalRain = 0.0f;

    /** Smoothed camera biome intensity. Use CameraWeather to determine roof cover. */
    UPROPERTY(BlueprintReadOnly, Category="VoxGlint|Weather")
    float LocalSnow = 0.0f;

    UPROPERTY(BlueprintReadOnly, Category="VoxGlint|Weather")
    float WindStrength = 0.0f;

    /** Player's precipitation density multiplier. A value of zero disables rain and snow particles. */
    UPROPERTY(BlueprintReadOnly, Category="VoxGlint|Weather")
    float PrecipitationScale = 0.0f;

    UPROPERTY(BlueprintReadOnly, Category="VoxGlint|Weather")
    bool bClockPaused = false;
};

/** Implement in a local Blueprint that supplies Ultra Dynamic Weather effects. */
UCLASS(Abstract, Blueprintable)
class MINECRAFTUEVIEWER_API AVoxGlintUdwAdapter : public AActor
{
    GENERATED_BODY()

public:
    /** Return true once the local UDW dependencies are ready and weather is under manual control. */
    UFUNCTION(BlueprintNativeEvent, Category="VoxGlint|Weather")
    bool InitializeMinecraftWeather(UMinecraftWeatherSubsystem* Weather, AActor* ViewCamera);
    virtual bool InitializeMinecraftWeather_Implementation(UMinecraftWeatherSubsystem* Weather, AActor* ViewCamera);

    /** Return true when the adapter handles both rain and snow particles using the Minecraft grid for biome and roof data. */
    UFUNCTION(BlueprintNativeEvent, Category="VoxGlint|Weather")
    bool ApplyMinecraftWeather(const FVoxGlintUdwFrame& Frame);
    virtual bool ApplyMinecraftWeather_Implementation(const FVoxGlintUdwFrame& Frame);

    /** Return true if the adapter rendered the bolt and local flash. VoxGlint still updates the sky flash. */
    UFUNCTION(BlueprintNativeEvent, Category="VoxGlint|Weather")
    bool RenderMinecraftLightning(const FMinecraftLightningEvent& Event);
    virtual bool RenderMinecraftLightning_Implementation(const FMinecraftLightningEvent& Event);
};
