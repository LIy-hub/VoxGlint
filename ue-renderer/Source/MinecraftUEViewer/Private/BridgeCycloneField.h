// A moving, storm-relative column grid. Instances are built only for an
// admitted event. Plain value types keep worker jobs independent of UObjects.
#pragma once

#include "BridgeCyclone.h"
#include <vector>

namespace BridgeCyclone
{
    constexpr int FieldSide = 256;
    constexpr int FieldSize = FieldSide * FieldSide;
    constexpr double FieldM = 560000.;
    constexpr double CellM = FieldM / FieldSide;
    constexpr double StepS = 20.;
    constexpr int DaySteps = int(86400. / StepS);
    constexpr int NextKnot(int Step, bool Forced)
    {
        return Forced && Step + 1 == DaySteps ? 0 : Step + 1;
    }
    // Reuse the end of the current interval and build the next endpoint
    // ahead of the boundary. On a seek start from the absolute event epoch.
    constexpr int RequestedKnot(int Current, double Age, bool Forced)
    {
        const int Step = int(Age / StepS);
        if (Step != Current) return Step;
        if ((Step + 1) * StepS - Age > 2. || (!Forced && (Step + 1) * StepS >= DurationS)) return -1;
        return NextKnot(Step, Forced);
    }
    struct FWater
    {
        float Vapour, Liquid, Ice, Rain;
        double Total() const { return double(Vapour) + Liquid + Ice + Rain; }
    };
    struct FColumn
    {
        float Density, Ice, Rain, Top;
    };
    struct FAtlas
    {
        std::vector<FColumn> Columns;
        // Domain sums in equivalent grid-cell units. Semi-Lagrangian
        // interpolation can change integrated mass, so track it separately.
        double ExchangeError = 0, TransportDrift = 0, SurfaceSource = 0, Fallout = 0;
    };
    inline FWater Mix(const FWater& A, const FWater& B, float T)
    {
        return {A.Vapour + (B.Vapour - A.Vapour) * T, A.Liquid + (B.Liquid - A.Liquid) * T,
            A.Ice + (B.Ice - A.Ice) * T, A.Rain + (B.Rain - A.Rain) * T};
    }
    struct FSample
    {
        int Index;
        float Tx, Ty;
        FWater Read(const std::vector<FWater>& Data) const
        {
            const FWater* Row = &Data[Index];
            return Mix(Mix(Row[0], Row[1], Tx), Mix(Row[FieldSide], Row[FieldSide + 1], Tx), Ty);
        }
        float Ice(const std::vector<FWater>& Data) const
        {
            const auto* Row = &Data[Index];
            const float A = Row[0].Ice + Tx * (Row[1].Ice - Row[0].Ice);
            const float B = Row[FieldSide].Ice + Tx * (Row[FieldSide+1].Ice - Row[FieldSide].Ice);
            return A + Ty * (B - A);
        }
    };
    inline FSample Lookup(double X, double Y)
    {
        X = std::clamp(X, 0., double(FieldSide - 1));
        Y = std::clamp(Y, 0., double(FieldSide - 1));
        const int I = std::min(int(X), FieldSide - 2), J = std::min(int(Y), FieldSide - 2);
        return {I + J * FieldSide, float(X - I), float(Y - J)};
    }
    inline FSample Backtrace(const FEvent& S, const FFlow& V, double X, double Y, double Altitude)
    {
        // Midpoint RK2 in the moving reference frame. A step is < 1 cell at
        // the speed limit. Do not advect the eye a second time.
        const double E = S.MoveEast * S.Strength * .57;
        const double N = S.MoveNorth * S.Strength * .57;
        const auto Mid = Flow(S, X - .5 * StepS * (V.East - E), Y - .5 * StepS * (V.North - N), Altitude);
        return Lookup((X - StepS * (Mid.East - E)) / CellM + .5 * (FieldSide - 1),
                      (Y - StepS * (Mid.North - N)) / CellM + .5 * (FieldSide - 1));
    }

    // Transfer only available water. Amounts are dimensionless presentation
    // proxies. Both the ocean source and precipitation loss are accounted for.
    inline FWater Exchange(FWater W, float Feed, float Lift, FAtlas& A)
    {
        const double Before = W.Total();
        const float Source = std::max(0.f, Feed - W.Vapour) * .066f;
        W.Vapour += Source;
        const float Equilibrium = .63f - .30f * Lift;
        const float Condense = .23f * std::max(0.f, W.Vapour - Equilibrium);
        const float Evaporate = std::min(W.Liquid, .16f * std::max(0.f, Equilibrium - W.Vapour));
        W.Vapour += Evaporate - Condense;
        W.Liquid += Condense - Evaporate;
        const float Freeze = W.Liquid * .063f * Lift;
        const float Melt = W.Ice * (.025f + .06f * (1.f - Lift));
        W.Ice += Freeze - Melt;
        W.Liquid += Melt - Freeze;
        const float Precipitate = std::max(0.f, W.Liquid - .125f) * .112f;
        W.Rain += Precipitate;
        W.Liquid -= Precipitate;
        const float Loss = W.Rain * .13f;
        W.Rain -= Loss;
        A.SurfaceSource += Source;
        A.Fallout += Loss;
        A.ExchangeError += std::abs(W.Total() - Before - Source + Loss);
        return W;
    }

    struct FCell { FSample Low, High; float Feed, Lift, Storm, Wall; };

    // Storm-relative humidity perturbations. The spiral organizes the
    // convection, while the fluctuating moisture field breaks up its edges.
    inline float Variation(double X, double Y, uint32_t Seed)
    {
        const int I = int(std::floor(X)), J = int(std::floor(Y));
        const float Tx = Fade(0.f, 1.f, float(X - I)), Ty = Fade(0.f, 1.f, float(Y - J));
        auto Noise = [Seed](int A, int B) { return Unit(Hash(A, B, Seed), 16) * 2.f - 1.f; };
        const float A = Noise(I, J) * (1.f - Tx) + Noise(I + 1, J) * Tx;
        const float B = Noise(I, J + 1) * (1.f - Tx) + Noise(I + 1, J + 1) * Tx;
        return A + (B - A) * Ty;
    }
    // Reconstruct a fixed window from the simulation epoch. Late joins, seeks,
    // pauses and different render rates yield the same samples. Seed bands
    // supply the initial condition, then local wind and convergence carry it.
    inline FAtlas Integrate(const FEvent& Event, double Epoch)
    {
        FEvent S = Event;
        SetAge(S, Epoch);
        FAtlas Result;
        Result.Columns.resize(FieldSize);
        std::vector<FWater> Current(FieldSize), Next(FieldSize);
        std::vector<FCell> Cells(FieldSize);
        const double ClockPhase = Epoch * 2. * Pi / 86400.;
        const double SeedPhase = Unit(S.Id, 13) * 2. * Pi;
        const int Steps = S.Forced ? 16 : std::min(24, int(std::max(0., Epoch) / StepS));
        for (int Y = 0; Y < FieldSide; ++Y)
        for (int X = 0; X < FieldSide; ++X)
        {
            const int I = Y * FieldSide + X;
            const double E = (X - .5 * (FieldSide - 1)) * CellM;
            const double N = (Y - .5 * (FieldSide - 1)) * CellM;
            const double R = std::hypot(E, N);
            const auto Wind = Flow(S, E, N, 1800.);
            const double Radius = R / S.Rm;
            const double Angle = S.Spin() * std::atan2(N, E) - SeedPhase;
            // Different angular speeds at the wall and in the distant bands.
            const double E0 = E - 23000. * std::sin(8. * ClockPhase) * Wind.East / 65.;
            const double N0 = N - 23000. * std::sin(8. * ClockPhase) * Wind.North / 65.;
            const float Wet = Variation(E0 / 33200., N0 / 33200., S.Id);
            const float CellNoise = Variation(E0 / 11200., N0 / 11200., S.Id ^ 0x4a386271u);
            const float Fine = Variation(E0 / 5300., N0 / 5300., S.Id ^ 0x77142e31u);
            const double Theta = Angle - 2. * ClockPhase + 3.68 * std::log(std::max(.44, Radius))
                - .81 * std::sin(7. * ClockPhase) / (1. + Radius * Radius)
                + .34 * Wet + .14 * CellNoise + .25 * std::sin(2. * Angle + .000031 * R);
            const double CellsPhase = 6. * Angle - 30. * ClockPhase + .000092 * R;
            const float Broken = Saturate(float(.46 + .16 * std::cos(CellsPhase) + .10 * std::sin(9. * Theta + 3. * Angle))
                + .19f * Wet + .41f * CellNoise + .25f * Fine);
            // The principal bands split and rejoin. Different pitches and
            // widths avoid a repeated pattern of equally spaced bright rings.
            const double Winding = 3. * Theta + .83 * std::sin(2. * Theta + .000045 * N);
            const float Arms = float(.5 + .5 * std::cos(Winding + .58 * Wet));
            const float Filament = float(.5 + .5 * std::cos(2. * Winding + .000037 * R + .95 * Wet));
            const float Width = Fade(.27f, .86f, Arms + .21f * CellNoise + .14f * Fine);
            const float Branch = Fade(.59f, .96f, Filament + .12f * Fine);
            const float Band = (.77f * Width + .28f * Branch) * (.23f + .77f * Broken);
            const float Sea = 1.f - Fade(145000.f, 270000.f, float(R));
            const float Disturbed = float(Radius + .087 * std::cos(3. * Angle + .43 * Wet) + .089 * CellNoise);
            const float Wall = std::exp(-.5f * std::pow((Disturbed - 1.10f) / .25f, 2.f));
            const float Eye = Fade(.46f, .9f, S.Strength) * (1.f - Fade(.57f, .94f, Disturbed));
            const float Plume = 1.f - Fade(1.15f, 3.85f, float(Radius));
            const float Storm = Saturate(std::max(Wall * (.61f + .45f * Broken),
                Band * .88f + Plume * (.19f + .46f * Broken) + .10f * Fine)) * Sea * (1.f - Eye);
            const float Up = Saturate(float(Wind.Up * .39) + .69f * Storm) * Sea;
            const float Feed = (.28f + S.Moisture * (.19f + .65f * Storm)) * Sea;
            // The spreading ice canopy samples the high outflow, not the
            // converging boundary-layer velocity used for liquid water.
            Cells[I] = {Backtrace(S, Wind, E, N, 1800.), Backtrace(S, Flow(S, E, N, 13600.), E, N, 13600.),
                Feed, Up, Storm, Wall};
            Current[I] = {Feed, .31f * Storm + .025f * Eye, .22f * Plume * Storm, .24f * Storm};
        }
        for (int Step = 0; Step < Steps; ++Step)
        {
            for (int I = 0; I < FieldSize; ++I)
            {
                const auto& Cell = Cells[I];
                FWater W = Cell.Low.Read(Current);
                W.Ice = Cell.High.Ice(Current);
                Result.TransportDrift += W.Total() - Current[I].Total();
                Next[I] = Exchange(W, Cell.Feed, Cell.Lift, Result);
            }
            Current.swap(Next);
        }
        for (int I = 0; I < FieldSize; ++I)
        {
            const auto& Cell = Cells[I];
            const auto& W = Current[I];
            const float Deep = S.Strength * std::max(Cell.Storm, Cell.Lift * .90f);
            // Optical proxy for anvil spreading. Sample ice upstream in
            // the 13.6 km outflow over a longer interval than the liquid
            // column. Never feed this reconstruction back into water mass.
            const int X = I % FieldSide, Y = I / FieldSide;
            const float Dx = Cell.High.Index % FieldSide + Cell.High.Tx - X;
            const float Dy = Cell.High.Index / FieldSide + Cell.High.Ty - Y;
            const float Anvil = .53f * Lookup(X + 7 * Dx, Y + 7 * Dy).Ice(Current) +
                .32f * Lookup(X + 16 * Dx, Y + 16 * Dy).Ice(Current) +
                .15f * Lookup(X + 28 * Dx, Y + 28 * Dy).Ice(Current);
            Result.Columns[I] = {Saturate(.18f * Cell.Storm + 1.85f * W.Liquid),
                Saturate(1.67f * W.Ice + 1.25f * Anvil + .13f * Deep), Saturate(2.3f * W.Rain),
                Saturate(.20f * Cell.Storm + .68f * Deep + .13f * Cell.Wall * S.Strength + .046f * W.Ice)};
        }
        return Result;
    }
}
