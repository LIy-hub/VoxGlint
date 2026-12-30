#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "Templates/Function.h"

// Scene-local exposure history. Synchronous callbacks are borrowed only for the
// duration of an update; no Viewer, UObject, render resource or asynchronous work.
class FBridgeExposureSimulation
{
public:
    struct FRoofSample
    {
        float Cover = 0.0f;
        float Depth = 0.0f;
    };
    static TOptional<FRoofSample> SampleRoofCoverage(const FVector& EyeMC, bool bColumnsReady,
        TFunctionRef<bool(int32, int32, int32&, uint8&)> SamplePrecipColumn);

    void Reset() { *this = FBridgeExposureSimulation{}; }
    void RequestSeed() { bResetExposureSmoothing = true; }
    bool NeedsSeed() const { return bResetExposureSmoothing; }
    bool IsTeleport(const FVector& EyeMC) const;
    void CheckTeleport(const FVector& EyeMC);
    void ObserveDimension(BridgeWire::EDimension Next);
    void ObserveRoof(float Cover) { RoofTarget = Cover; }
    void RecordExposureFrame(BridgeWire::EDimension Next, const FVector& EyeMC);
    float SmoothRoofAndFixedEV(bool bReset, float DeltaSeconds, float EnvBaseEV, bool bOverworldAir, float WaterWeight);
    FVector2f SmoothBounds(bool bReset, float DeltaSeconds, float MinEV, float MaxEV, float Alpha);

    float UpdateCaveOutdoorLighting(float DeltaSeconds, bool bHasCameraFrames, bool bOverworldAir,
        const TOptional<FRoofSample>& Roof,
        TFunctionRef<uint8()> ReadEnvironmentFlags,
        TFunctionRef<TOptional<uint8>()> SampleShotLight,
        TFunctionRef<bool()> CanProbeDaylight,
        TFunctionRef<bool()> ProbeDaylight);

    void SetCaveSkyRadiance(float Radiance) { CaveSkyRadiance = Radiance; }
    float GetCaveSkyRadiance() const { return CaveSkyRadiance; }
    float GetCaveOutdoorLighting() const { return CaveOutdoorLighting; }
    float GetIndoorMetering() const { return IndoorMetering; }
    float GetRoofTarget() const { return RoofTarget; }
    float GetUnderRoofBlend() const { return UnderRoofBlend; }
    float GetSmoothedFixedEV() const { return SmoothedFixedEV; }
    FVector2f GetAutoBoundsEV() const { return AutoBoundsEV; }

private:
    bool bResetExposureSmoothing = true;
    TOptional<BridgeWire::EDimension> Dimension;
    TOptional<FVector> PreviousEyeMC;
    float RoofTarget = 0.0f;
    float UnderRoofBlend = 0.0f;
    float CaveOutdoorTarget = 1.0f;
    float CaveOutdoorLighting = 1.0f;
    float DaylightProbeDelay = 0.0f;
    float DaylightHold = 0.0f;
    float IndoorMetering = 0.0f;
    float CaveSkyRadiance = 1.0f;
    float SmoothedFixedEV = 10.5f;
    FVector2f AutoBoundsEV{2.0f, 12.6f};
};
