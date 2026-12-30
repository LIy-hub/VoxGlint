// Regional visual weather only. SI units, with +east = MC X and +north = -MC Z.
// No dependency on the renderer, actor lifetime or the frame rate.
#pragma once

#include "BridgeLocalCloudField.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace BridgeCyclone
{
    constexpr double Pi = 3.14159265358979323846;
    constexpr double AirDensity = 1.15;        // kg / m^3
    constexpr double Omega = 7.292115e-5;     // rad / s
    constexpr double RegionM = 640000.;
    constexpr double OuterM = 275000.;
    constexpr double PeriodS = 1800.;
    constexpr double DurationS = 1200.;       // cooldown in the remaining 600 s
    constexpr double ColumnM = 16500.;
    using BridgeLocalCloud::Fade;
    using BridgeLocalCloud::Saturate;
    using BridgeLocalCloud::Hash;
    using BridgeLocalCloud::Unit;
    enum class EStage : int { Auto = -1, Off, Depression, Typhoon, Mature, Decay };
    struct FEvent
    {
        uint32_t Id = 0;
        EStage Stage = EStage::Off;
        double Epoch = 0, Age = 0;
        double East = 0, North = 0;
        double MoveEast = 0, MoveNorth = 0;
        double Latitude = 18, B = 1.48, Rm = 32000;
        double EnvironmentPa = 101000, CentrePa = 101000;
        float Moisture = 0, Shear = 0, Strength = 0;
        bool Forced = false;
        int Spin() const { return Latitude < 0. ? -1 : 1; }
        bool Active() const { return Stage > EStage::Off && Strength > 0.f; }
    };

    struct FInputs
    {
        uint64_t Seed = 0;
        double East = 0, North = 0, Seconds = 0;
        bool Allowed = false, Thunder = false;
        EStage Request = EStage::Auto;
        float Probability = .003f;
        float Latitude = 18.f;
    };

    // Reconstruct a knot of the water simulation from absolute event age.
    // A job may start on any frame between two knots. Its enqueue time must
    // not change the pressure, winds, or the shared end of adjacent intervals.
    inline void SetAge(FEvent& S, double Age)
    {
        S.Age = Age;
        if (S.Forced)
        {
            S.Strength = S.Stage == EStage::Mature ? 1.f : S.Stage == EStage::Typhoon ? .74f :
                S.Stage == EStage::Depression ? .31f : .48f;
        }
        else
        {
            S.Strength = Fade(0, 390, float(Age)) * (1.f - Fade(840, 1200, float(Age)));
            S.Stage = Age < 180 ? EStage::Depression : Age < 390 ? EStage::Typhoon :
                Age < 840 ? EStage::Mature : EStage::Decay;
        }
        S.CentrePa = S.EnvironmentPa - 7200. * S.Strength * S.Strength;
    }

    // The centre is tied to a world cell, never the camera. Only one time
    // window in each cell can be active. The outer fade finishes before the
    // boundary even after drift. Marine evidence is checked by the caller.
    inline FEvent Candidate(const FInputs& I)
    {
        if (!I.Allowed || I.Request == EStage::Off || (I.Request == EStage::Auto && !I.Thunder)) return {};
        const bool Forced = I.Request > EStage::Off;
        const int X = Forced ? 0 : int(std::floor(I.East / RegionM + .5));
        const int Y = Forced ? 0 : int(std::floor(I.North / RegionM + .5));
        const double Clock = I.Seconds - 86400. * std::floor(I.Seconds / 86400.);
        const int Slot = Forced ? 0 : int(Clock / PeriodS);
        const double Age = Forced ? Clock : Clock - Slot * PeriodS;
        const uint32_t Key = Hash(X, Y, I.Seed ^ 0xb156ce93u ^ (uint64_t(Slot) * 0x632be59bu));
        if (!Forced && (Age >= DurationS || double(Key) / 4294967296. >= I.Probability)) return {};
        const uint32_t Shape = Hash(int(Key & 0x7fffffffu), Slot, 0x21d3714fu);
        FEvent S;
        S.Id = Shape | 1u;
        S.Forced = Forced;
        S.Epoch = Clock - Age;
        S.Moisture = .62f + .38f * Unit(Shape, 0);
        S.Shear = 2.f + 16.f * Unit(Shape, 8);
        if (!Forced && (S.Moisture < .72f || S.Shear > 12.f)) return {};
        S.Rm = Forced ? 32000. : 29000. + 7000. * Unit(Shape, 16);
        S.Latitude = Forced ? I.Latitude : (Unit(Shape, 24) < .5f ? -1. : 1.) * (11. + 18. * Unit(Key, 12));
        S.MoveEast = -4. - 2. * Unit(Shape, 5);
        S.MoveNorth = S.Spin() * (1. + 1.5 * Unit(Shape, 13));
        // Fixed test point at the default preview epoch. No jump at midnight.
        const double T = Forced ? std::sin((Age - 120.) * 2. * Pi / 86400.) * 86400. / (2. * Pi) : Age;
        S.East = (Forced ? 0. : X * RegionM + 36000. * (Unit(Key, 0) - .5)) + T * S.MoveEast;
        S.North = (Forced ? 0. : Y * RegionM + 36000. * (Unit(Key, 8) - .5)) + T * S.MoveNorth;
        if (!Forced && std::hypot(I.East - S.East, I.North - S.North) >= OuterM) return {};
        S.Stage = I.Request;
        SetAge(S, Age);
        return S;
    }

    // Same storm-relative front as McRegionalCloud. The core is untouched.
    // Perturb only the transition to the ambient thunder cells so rain, wind
    // and cloud opacity meet along a broken front instead of a circular wall.
    inline float Influence(const FEvent& S, double EastM, double NorthM)
    {
        const float RadiusKm = float(std::hypot(EastM, NorthM) * .001);
        const float Weight = Fade(0.f, .8f, S.Strength);
        if (RadiusKm <= 115.f) return Weight;
        if (RadiusKm >= 275.f) return 0.f;
        const float E = float(EastM * .001), N = float(NorthM * .001);
        const float T = Fade(115.f, 275.f, RadiusKm);
        const float Front = .76f * std::sin(.033f * E + .061f * N) + .53f * std::sin(.077f * E - .046f * N + 2.3f)
            + .36f * std::sin(.142f * E + .127f * N + .72f) + .22f * std::sin(.225f * E - .28f * N + 4.01f);
        return Weight * (1.f - Fade(.28f, 1.f, T + T * (1.f - T) * Front));
    }

    // Holland (1980). Radius in m, pressure in Pa, gradient wind in m/s.
    struct FGradient { double Pressure, Speed; };
    inline FGradient Gradient(const FEvent& S, double Radius)
    {
        if (!(Radius > 0.)) return {S.CentrePa, 0.};
        const double X = std::pow(S.Rm / Radius, S.B);
        if (X > 700.) return {S.CentrePa, 0.}; // avoid infinity * 0 near the axis
        const double PressureRise = (S.EnvironmentPa - S.CentrePa) * std::exp(-X);
        const double Coriolis = std::abs(Omega * std::sin(S.Latitude * Pi / 180.)) * Radius;
        const double Speed2 = S.B * PressureRise * X / AirDensity;
        return {S.CentrePa + PressureRise, std::sqrt(Speed2 + Coriolis * Coriolis) - Coriolis};
    }

    struct FFlow
    {
        double East = 0, North = 0, Up = 0;
        double Pressure = 0, GradientSpeed = 0, Radial = 0;
    };
    // Secondary circulation from psi/rho = H U r g(r) sin(pi*z/H) / pi.
    // g = O(r) gives a finite axis and zero flux through top and bottom.
    inline FFlow Flow(const FEvent& S, double East, double North, double Altitude)
    {
        const double R = std::hypot(East, North);
        const double D = std::max(R, 1.e-7);
        const auto G = Gradient(S, R);
        const double A = std::clamp(Altitude / ColumnM, 0., 1.);
        const double X = R / S.Rm;
        const double Outer = 1. - Fade(194000, float(OuterM), float(R));
        const double X0 = std::clamp((X - .56) / .77, 0., 1.);
        const double Core = .074 * std::exp(-2. * X * X);
        const double Gate = X0 * X0 * (3. - 2. * X0) - Core;
        const double GatePrime = 6. * X0 * (1. - X0) / .77 + 4. * X * Core;
        const double Q = std::exp(1. - X);
        const double U = 12. * S.Strength;
        const double Ur = -U * X * Q * Gate * std::cos(Pi * A);
        const double W = ColumnM * U * Q / (Pi * S.Rm) * ((2. - X) * Gate + X * GatePrime) * std::sin(Pi * A);
        // Friction in the surface layer. The upper outflow carries less spin.
        const double V = G.Speed * S.Spin() * (.78 + .22 * Fade(0, 950, float(Altitude))) *
            (1. - .75 * Fade(.68f, 1.f, float(A)));
        const double Transport = S.Strength * Fade(0.f, .65f, float(X));
        double Ve = (Ur * East - V * North) / D + Transport * (.57 * S.MoveEast + S.Shear * A);
        double Vn = (Ur * North + V * East) / D + Transport * (.57 * S.MoveNorth);
        // Two small, finite-core vortices travel along the inner wall. The
        // large-scale velocity and the angular rate of the bands stay radial.
        if (X > .4 && X < 1.75)
        {
            const double Taper = Fade(.4f, .75f, float(X)) * (1. - Fade(1.1f, 1.75f, float(X)));
            const double Angle = S.Spin() * (S.Age * 20. * 2. * Pi / 86400. + Unit(S.Id, 0) * 2. * Pi);
            for (double Sign : {-1., 1.})
            {
                const double E = East - Sign * S.Rm * .90 * std::cos(Angle);
                const double N = North - Sign * S.Rm * .90 * std::sin(Angle);
                const double Den = E * E + N * N + 16000000.;
                const double K = S.Spin() * 34000. * Taper * S.Strength * (1. - A) / Den;
                Ve -= K * N;
                Vn += K * E;
            }
        }
        const double Limit = Outer * std::min(1., 92. / std::max(1., std::hypot(Ve, Vn)));
        return {Ve * Limit, Vn * Limit, W * Outer, G.Pressure, G.Speed, Ur * Outer};
    }
}
