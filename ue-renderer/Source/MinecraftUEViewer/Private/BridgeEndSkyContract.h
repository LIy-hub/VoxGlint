#pragma once

#include "BridgeWire.h"

namespace BridgeEndSkyContract
{
    inline constexpr double BlockCm = BridgeWire::BlockSize;
    inline constexpr double MainIslandY = 60.0;
    inline constexpr double DefaultRadiusCm = 300000.0;
    inline constexpr double DefaultBendStartCm = 12000.0;
    inline constexpr double DefaultFullBendCm = 72000.0;
    inline constexpr double DefaultShellCoverage = 0.4;
    inline constexpr double DefaultFadeStartRatio = 0.72;
    inline constexpr int32 MaxSeedWindowRadiusBlocks = 4928;
    inline constexpr double SchwarzschildRadius = 52.0;
    inline constexpr double DiskTilt = 80.0;
    inline constexpr float BaseEV = 2.6f;
    inline const FVector GalacticCore(0.0, 0.0, 1.0);
    inline const FVector GalacticPole(0.42261826, 0.90630779, 0.0);

    inline FVector ToWorldCm(const FVector& PositionMC)
    {
        return BridgeWire::ToUnreal(PositionMC.X, PositionMC.Y, PositionMC.Z) * BlockCm;
    }

    struct FShellFrame
    {
        FVector PlayerCm = FVector::ZeroVector;
        double RadiusCm = DefaultRadiusCm;
        double BendStartCm = DefaultBendStartCm;
        double FullBendCm = DefaultFullBendCm;
        double MaxPolarAngle = FMath::Acos(1.0 - 2.0 * DefaultShellCoverage);

        FVector CenterCm() const { return PlayerCm + FVector(0.0, 0.0, RadiusCm); }
        double BendWidth() const { return FullBendCm - BendStartCm; }

        // Hermite arc length with (value, slope) = (0, 0) at the start
        // and (FullBendCm, 1) at the end. The linear far range retains its original distance.
        double ArcDistance(double Distance) const
        {
            if (Distance >= FullBendCm) return Distance;
            const double Width = BendWidth();
            const double T = FMath::Max(0.0, Distance - BendStartCm) / Width;
            return T * T * (3.0 * FullBendCm - Width + (Width - 2.0 * FullBendCm) * T);
        }

        double ArcSlope(double Distance) const
        {
            if (Distance >= FullBendCm) return 1.0;
            const double Width = BendWidth();
            const double T = FMath::Max(0.0, Distance - BendStartCm) / Width;
            return T * (2.0 * (3.0 * FullBendCm - Width) + 3.0 * (Width - 2.0 * FullBendCm) * T) / Width;
        }

        double MaxArcSlope() const
        {
            const double PeakT = (3.0 * FullBendCm - BendWidth()) / (3.0 * (2.0 * FullBendCm - BendWidth()));
            return ArcSlope(BendStartCm + PeakT * BendWidth());
        }

        double PolarAngle(double Distance) const { return FMath::Min(ArcDistance(Distance) / RadiusCm, MaxPolarAngle); }

        FVector Map(const FVector& Relative) const
        {
            const double Distance = Relative.Size2D();
            if (Distance <= 1.0) return FVector(0.0, 0.0, Relative.Z);
            double Sin, Cos;
            FMath::SinCos(&Sin, &Cos, PolarAngle(Distance));
            const double EffectiveRadius = RadiusCm - Relative.Z;
            return FVector(Relative.X * (EffectiveRadius * Sin / Distance),
                Relative.Y * (EffectiveRadius * Sin / Distance), RadiusCm - EffectiveRadius * Cos);
        }

        FQuat Rotation(const FVector& Relative, double Distance) const
        {
            if (Distance <= 1.0) return FQuat::Identity;
            return FQuat(FVector(Relative.Y / Distance, -Relative.X / Distance, 0.0),
                PolarAngle(Distance));
        }

    };
}
