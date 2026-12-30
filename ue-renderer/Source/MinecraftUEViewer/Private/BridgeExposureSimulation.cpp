#include "BridgeExposureSimulation.h"

namespace
{
    constexpr float ExposureTimeConstant = 0.55f;
    constexpr float ExposureBoundsSpeed = 1.75f; // EV100 per second.
}

bool FBridgeExposureSimulation::IsTeleport(const FVector& EyeMC) const
{
    constexpr double MinTeleportDistanceBlocks = 10.0;
    return PreviousEyeMC &&
        FVector::DistSquared(*PreviousEyeMC, EyeMC) > FMath::Square(MinTeleportDistanceBlocks);
}

void FBridgeExposureSimulation::CheckTeleport(const FVector& EyeMC)
{
    if (IsTeleport(EyeMC))
    {
        bResetExposureSmoothing = true;
    }
}

void FBridgeExposureSimulation::ObserveDimension(BridgeWire::EDimension Next)
{
    bResetExposureSmoothing |= (!Dimension || *Dimension != Next);
}

void FBridgeExposureSimulation::RecordExposureFrame(BridgeWire::EDimension Next, const FVector& EyeMC)
{
    bResetExposureSmoothing = false;
    Dimension = Next;
    PreviousEyeMC = EyeMC;
}

float FBridgeExposureSimulation::SmoothRoofAndFixedEV(bool bReset, float DeltaSeconds, float EnvBaseEV,
    bool bOverworldAir, float WaterWeight)
{
    const float TargetRoof = bOverworldAir ? FMath::Lerp(RoofTarget, 1.0f, WaterWeight) : 1.0f;
    const float Alpha = 1.0f - FMath::Exp(-DeltaSeconds / ExposureTimeConstant);
    UnderRoofBlend = bReset ? TargetRoof : FMath::Lerp(UnderRoofBlend, TargetRoof, Alpha);
    SmoothedFixedEV = bReset ? EnvBaseEV : FMath::Lerp(SmoothedFixedEV, EnvBaseEV, Alpha);
    return Alpha;
}

FVector2f FBridgeExposureSimulation::SmoothBounds(bool bReset, float DeltaSeconds, float MinEV, float MaxEV, float Alpha)
{
    FVector2f& Bounds = AutoBoundsEV;
    const float MaxStep = ExposureBoundsSpeed * DeltaSeconds;
    Bounds = bReset ? FVector2f(MinEV, MaxEV) : Bounds + FVector2f(
        FMath::Clamp((MinEV - Bounds.X) * Alpha, -MaxStep, MaxStep),
        FMath::Clamp((MaxEV - Bounds.Y) * Alpha, -MaxStep, MaxStep));
    return Bounds;
}

TOptional<FBridgeExposureSimulation::FRoofSample> FBridgeExposureSimulation::SampleRoofCoverage(
    const FVector& EyeMC, bool bColumnsReady,
    TFunctionRef<bool(int32, int32, int32&, uint8&)> SamplePrecipColumn)
{
    if (!bColumnsReady)
    {
        return {};
    }

    // The tent reaches zero exactly where columns enter and leave the 4x4 footprint.
    const FVector2d Eye(EyeMC.X - 0.5, EyeMC.Z - 0.5);
    const FIntPoint Cell(FMath::FloorToInt32(Eye.X), FMath::FloorToInt32(Eye.Y));
    FRoofSample Roof;
    float WeightSum = 0.0f;
    for (int32 Dz = -1; Dz <= 2; ++Dz)
    {
        for (int32 Dx = -1; Dx <= 2; ++Dx)
        {
            const FIntPoint Column = Cell + FIntPoint(Dx, Dz);
            int32 TopY;
            uint8 BiomeType;
            if (!SamplePrecipColumn(Column.X, Column.Y, TopY, BiomeType))
            {
                continue;
            }
            const float Weight = (2.0f - float(FMath::Abs(Eye.X - Column.X))) *
                (2.0f - float(FMath::Abs(Eye.Y - Column.Y)));
            const float Overhead = float(TopY - EyeMC.Y);
            WeightSum += Weight;
            Roof.Cover += Weight * FMath::SmoothStep(0.8f, 2.4f, Overhead);
            Roof.Depth += Weight * FMath::SmoothStep(4.0f, 20.0f, Overhead);
        }
    }
    // The complete filter weighs 16. Keep the prior target until the footprint is available.
    if (WeightSum < 16.0f - UE_KINDA_SMALL_NUMBER)
    {
        return {};
    }
    return FRoofSample{Roof.Cover / WeightSum, Roof.Depth / WeightSum};
}

float FBridgeExposureSimulation::UpdateCaveOutdoorLighting(float DeltaSeconds, bool bHasCameraFrames,
    bool bOverworldAir, const TOptional<FRoofSample>& Roof,
    TFunctionRef<uint8()> ReadEnvironmentFlags,
    TFunctionRef<TOptional<uint8>()> SampleShotLight,
    TFunctionRef<bool()> CanProbeDaylight,
    TFunctionRef<bool()> ProbeDaylight)
{
    float& OutdoorLighting = CaveOutdoorLighting;
    if (DeltaSeconds <= 0.0f || !bHasCameraFrames)
    {
        return OutdoorLighting;
    }
    if (!bOverworldAir)
    {
        IndoorMetering = 0.0f;
        DaylightProbeDelay = DaylightHold = 0.0f;
        OutdoorLighting = 1.0f;
        return OutdoorLighting;
    }

    const uint8 Flags = ReadEnvironmentFlags();
    // A shot can move independently of the Fabric player. Use its own Minecraft sky sample
    // on both GI backends so an outdoor player cannot lock an indoor capture to daylight EV.
    const TOptional<uint8> ShotLight = SampleShotLight();
    const float Alpha = 1.0f - FMath::Exp(-8.0f * DeltaSeconds);
    if (Roof && (ShotLight || (Flags & BridgeWire::CameraSkyLightKnown) != 0))
    {
        const uint8 SkyBand = Flags >> BridgeWire::CameraSkyLightBandShift;
        const bool bHasSkyLight = (Flags & BridgeWire::CameraSkyLightZero) == 0;
        const float SkyVisibility = ShotLight ? FMath::SmoothStep(0.0f, 4.0f, float(*ShotLight & 15)) :
            (SkyBand != 0 ? FMath::SmoothStep(0.0f, 4.0f, float(SkyBand)) : float(bHasSkyLight));
        CaveOutdoorTarget = FMath::Lerp(1.0f, SkyVisibility, Roof->Depth);
        // A shallow roof can completely block skylight without making the entire scene
        // a cave. Let metering adapt to the interior without fading the sun or the sky.
        const float Indoor = FMath::SmoothStep(.45f, .95f, Roof->Cover) * (1.f - SkyVisibility);
        IndoorMetering = bResetExposureSmoothing ? Indoor :
            FMath::Lerp(IndoorMetering, Indoor, Alpha);
    }
    // An eye with zero sky light can still see outdoors through a long tunnel.
    // Keep the sky, directional lights and exposure on the same smoothed transition.
    float Target = CaveOutdoorTarget;
    if (Target < 0.10f && CanProbeDaylight())
    {
        if (bResetExposureSmoothing)
        {
            DaylightProbeDelay = DaylightHold = 0.0f;
        }
        DaylightProbeDelay -= DeltaSeconds;
        DaylightHold -= DeltaSeconds;
        if (DaylightProbeDelay <= 0.0f)
        {
            DaylightProbeDelay = 0.10f;
            if (ProbeDaylight())
            {
                // Bridge a missed sample near an aperture edge without latching on a closed door.
                DaylightHold = 0.25f;
            }
        }
        if (DaylightHold > 0.0f) Target = 1.0f;
    }
    else
    {
        DaylightProbeDelay = DaylightHold = 0.0f;
    }
    OutdoorLighting = bResetExposureSmoothing ? Target : FMath::Lerp(OutdoorLighting, Target, Alpha);
    if (FMath::IsNearlyEqual(OutdoorLighting, Target, 1.0f / 4096.0f))
    {
        OutdoorLighting = Target;
    }
    return OutdoorLighting;
}
