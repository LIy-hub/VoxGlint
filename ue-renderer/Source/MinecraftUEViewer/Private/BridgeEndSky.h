#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"

class UMaterialInstanceDynamic;
class UMaterialInterface;
class UMaterialParameterCollection;
class UTextureRenderTarget2D;
class UCameraComponent;
class UWorld;
namespace BridgeEndSkyContract { struct FShellFrame; }

struct FBridgeEndSupernovaState
{
    bool bActive = false;
    float BurstAge = 0.0f;
    float DurationSec = 3.5f;
    float BurstSeed = 0.0f;

    float Ignition = 0.0f;
    float PeakFlash = 0.0f;
    float ShockwaveProgress = 0.0f;
    float ShockwaveVisibility = 0.0f;
    float Afterglow = 0.0f;

    float JetStrength = 0.0f;
    float JetReach = 0.0f;
    float MasterIntensity = 0.0f;
    float ShellSweepIntensity = 0.0f;
    float ShellArrivalPulse = 0.0f;
    float FlowPhase = 0.0f;
};

struct FBridgeEndSkyOptics
{
    FVector WorldPosition = FVector::ZeroVector;        // Physical anchor in presented UE cm.
    FVector BrightLimbDirection = FVector::UpVector;    // From the observer towards the approaching wing.
    FVector WorldDiskNormal = FVector::UpVector;        // Presented UE world-space accretion disk normal.
    float EffectiveRsBlocks = 52.0f;                    // Schwarzschild radius in Minecraft blocks.
    FLinearColor DiskKeyColor = FLinearColor::White;    // Scene-linear RGB of the disk key, before light intensity.
    float PulseStrength = 1.0f;                         // Unitless modulation (1.0 steady-state, >1 during supernova).
};

class FBridgeEndSky final
{
public:
    explicit FBridgeEndSky(UObject* Outer);
    ~FBridgeEndSky();

    static bool IsEnabled();
    static bool IsFlashEnabled();
    static void DiscardPendingManualTriggerIfNotInEnd();
    void Update(UCameraComponent& Camera, float ClockSeconds, float AnimationDt, float EndFlashSignal,
        const BridgeEndSkyContract::FShellFrame& Frame, double LiveRadiusCm);
    UMaterialInstanceDynamic* GetMaterial() const { return Material.Get(); }

    // Anchor is physical UE world space. Both directions point from the observer toward the source.
    const FBridgeEndSkyOptics& GetOptics() const { return Optics; }
    const FBridgeEndSupernovaState& GetSupernova() const { return Supernova; }
    uint32 GetBurstCount() const { return BurstCounter; }
    const FVector& GetWorldAnchorCm() const { return Optics.WorldPosition; }
    const FVector& GetBlackHoleDirection() const { return BlackHoleDirection; }
    const FVector& GetKeyLightDirection() const { return Optics.BrightLimbDirection; }

private:
    void UnbindLens();
    void StartSupernovaBurst(const TCHAR* Source, float DurationSec);
    void UpdateSupernova(float AnimationDt, float EndFlashSignal);
    void UpdateShellParameters(UCameraComponent& Camera, const BridgeEndSkyContract::FShellFrame& Frame,
        double LiveRadiusCm);
    void SyncOrbitTable(float ObserverRadius, int32 StepBudget);
    TStrongObjectPtr<UMaterialInstanceDynamic> Material;
    TStrongObjectPtr<UMaterialInterface> Lens;
    bool bLensLoadAttempted = false;
    TStrongObjectPtr<UMaterialParameterCollection> ShellParameters;
    TWeakObjectPtr<UWorld> LastParameterWorld;
    TWeakObjectPtr<UCameraComponent> LensCamera;
    TOptional<FVector> PreviousCenterCm;
    FLinearColor PreviousShape;
    FLinearColor PreviousSupernovaEnvelope = FLinearColor(0.0f, 0.0f, 0.0f, 0.0f);
    FLinearColor PreviousSupernovaDynamics = FLinearColor(0.0f, 0.0f, 0.0f, 0.0f);
    FLinearColor PreviousSupernovaScale = FLinearColor(0.0f, 0.0f, 0.0f, 0.0f);
    bool bHasSupernovaMpcState = false;
    TStrongObjectPtr<UTextureRenderTarget2D> OrbitTable;
    float LastOrbitRadius = -1.0f;
    int32 LastOrbitBudget = 0;
    FBridgeEndSkyOptics Optics;
    FBridgeEndSupernovaState Supernova;
    bool bFlashArmed = true;
    bool bHasFlashSample = false;
    float AutoRetriggerCooldown = 0.0f;
    float AccumulatedSupernovaFlow = 0.0f;
    uint32 BurstCounter = 0;
    int32 LastLoggedPhase = 0;
    FVector BlackHoleDirection = FVector::UpVector;
};
