#pragma once

#include "VoxGlintUdwAdapter.h"
#include "VoxGlintFabWeatherAdapter.generated.h"

class UCameraComponent;
class UBridgeDisplayEffect;
class UMaterialInstanceDynamic;
class UNiagaraComponent;
class UNiagaraSystem;
class UTexture2D;

/** Drives the local Fab V10 systems from Minecraft's atmosphere and roof data. */
UCLASS(NotBlueprintable)
class AVoxGlintFabWeatherAdapter final : public AVoxGlintUdwAdapter
{
    GENERATED_BODY()

public:
    AVoxGlintFabWeatherAdapter();
    virtual bool InitializeMinecraftWeather_Implementation(UMinecraftWeatherSubsystem* Weather, AActor* ViewCamera) override;
    virtual bool ApplyMinecraftWeather_Implementation(const FVoxGlintUdwFrame& Frame) override;
    virtual bool RenderMinecraftLightning_Implementation(const FMinecraftLightningEvent& Event) override;
    virtual bool ProvidesLocalLightningFlash() const override { return false; }

protected:
    virtual void EndPlay(const EEndPlayReason::Type Reason) override;

private:
    void UpdateSurfaceEffects(const FVoxGlintUdwFrame& Frame, bool bCameraJump, float BelowCloud);
    void UpdateSheetLightning(const FVoxGlintUdwFrame& Frame, bool bCameraJump);
    bool SetRainbow(const FVector3f& SunDirection, float Weight);
    void ClearSurfaceEffects();
    bool SpawnSplash(const FVector& Location, float Strength);
    bool SpawnDrip(const FVector& Location, const FVector& Span, float FloorCm, float Strength);

    UPROPERTY(Transient)
    TObjectPtr<UNiagaraComponent> Rain;
    UPROPERTY(Transient)
    TObjectPtr<UNiagaraComponent> Snow;
    UPROPERTY(Transient)
    TObjectPtr<UNiagaraComponent> Dust;
    UPROPERTY(Transient)
    TObjectPtr<UNiagaraComponent> Debris;
    UPROPERTY(Transient)
    TObjectPtr<UNiagaraComponent> SheetLightning;
    UPROPERTY(Transient)
    TObjectPtr<UNiagaraSystem> Lightning;
    UPROPERTY(Transient)
    TObjectPtr<UNiagaraSystem> SplashSystem;
    UPROPERTY(Transient)
    TObjectPtr<UNiagaraSystem> DripSystem;
    UPROPERTY(Transient)
    TObjectPtr<UBridgeDisplayEffect> RainbowMaterial;
    UPROPERTY(Transient)
    TArray<TObjectPtr<UMaterialInstanceDynamic>> GridMaterials;
    UPROPERTY(Transient)
    FVoxGlintUdwFrame LastFrame;

    TWeakObjectPtr<UMinecraftWeatherSubsystem> WeatherSource;
    TWeakObjectPtr<UCameraComponent> TargetCamera;
    TWeakObjectPtr<UTexture2D> BoundGridTexture;
    TArray<TWeakObjectPtr<UNiagaraComponent>> ActiveBolts;

    struct FTimedSurfaceEffect
    {
        TWeakObjectPtr<UNiagaraComponent> Effect;
        float Remaining = 0.0f;
    };
    TArray<FTimedSurfaceEffect> ActiveSplashes;
    TArray<FTimedSurfaceEffect> ActiveDrips;
    FRandomStream SurfaceRandom{465879};
    FVector LastCameraLocation = FVector::ZeroVector;
    FVector LastSheetLocation = FVector::ZeroVector;
    FIntPoint BoundGridOrigin = FIntPoint::ZeroValue;
    int32 BoundGridSize = 0;
    float SheetTimeLeft = 0.0f;
    float SplashCarry = 0.0f;
    float DripAttemptIn = 0.0f;
    bool bHasCameraLocation = false;
    bool bHasSheetLocation = false;
    bool bSheetWasPresented = false;
    bool bRainColumns = false;
    bool bSnowColumns = false;
    float SearchColumnsIn = 0.0f;
#if !UE_BUILD_SHIPPING
    double NextDiagnostic = 0.0;
    int32 SplashSpawns = 0;
    int32 WaterSkips = 0;
    int32 RoofSkips = 0;
    int32 DripSpawns = 0;
#endif
};
