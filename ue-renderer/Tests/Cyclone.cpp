// Run with clang++ -std=c++17 -O2 Cyclone.cpp -o /tmp/vox-test.
#include "../Source/MinecraftUEViewer/Private/BridgeCycloneField.h"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace BridgeCyclone;

int main()
{
    static_assert(RequestedKnot(-1, 1., false) == 0);
    static_assert(RequestedKnot(1, 22., false) == -1);
    static_assert(RequestedKnot(1, 38., false) == 2);
    static_assert(RequestedKnot(1, 72., false) == 3);
    static_assert(RequestedKnot(4, 25., true) == 1);
    static_assert(RequestedKnot(59, 1199., false) == -1);
    static_assert(RequestedKnot(DaySteps - 1, 86399., true) == 0);
    static_assert(NextKnot(DaySteps - 1, true) == 0);
    FInputs Inputs;
    Inputs.Seconds = 120.;
    Inputs.Request = EStage::Mature;
    assert(!Candidate(Inputs).Active());
    Inputs.Allowed = true;
    const auto S = Candidate(Inputs);
    assert(S.Active() && S.East == 0 && S.North == 0 && S.Rm == 32000.);
    const auto Axis = Gradient(S, 0.);
    assert(Axis.Pressure == S.CentrePa && Axis.Speed == 0.);
    assert(Gradient(S, 1.e-300).Speed == 0.);
    double Previous = Axis.Pressure;
    for (int R = 1; R < 300000; R += 25)
    {
        const auto G = Gradient(S, R);
        assert(G.Pressure >= Previous && G.Pressure <= S.EnvironmentPa);
        assert(G.Speed >= 0. && G.Speed < 90.);
        Previous = G.Pressure;
    }
    FEvent Equator = S;
    Equator.Latitude = 0;
    const auto Peak = Gradient(Equator, S.Rm);
    assert(std::abs(Peak.Speed * Peak.Speed - S.B * (S.EnvironmentPa - S.CentrePa) / (std::exp(1.) * AirDensity)) < 1.e-8);
    FEvent South = S;
    South.Latitude *= -1;
    const auto Right = Flow(S, S.Rm, 0., 0.), Left = Flow(S, -S.Rm, 0., 0.);
    const auto Eye = Flow(S, 0., 0., 0.);
    assert(Right.North > 30 && Left.North < -30 && Flow(South, S.Rm, 0., 0.).North < -30);
    assert(Eye.East == 0. && Eye.North == 0. && Eye.Pressure < Right.Pressure);
    assert(Flow(S, 0, 0, 8250.).Up < 0.);
    assert(Flow(S, S.Rm, 0, 8250.).Up > 0.);
    assert(Right.Radial < 0 && Flow(S, S.Rm, 0, 15000.).Radial > 0.);
    assert(Flow(S, OuterM, 0, 0).East == 0.);
    assert(Influence(S, 0, 0) == 1 && Influence(S, S.Rm * 2, -S.Rm) == 1);
    assert(Influence(S, 0, -OuterM) == 0 && Influence(S, OuterM, 1) == 0);
    assert(std::abs(Influence(S, 208000, 0) - Influence(S, 0, 208000)) > .01f);
    for (int k = 115; k < 276; ++k)
    {
        const float value = Influence(S, k * 1000., 0.);
        assert(value >= 0 && value <= 1);
        assert(std::abs(value - Influence(S, k * 1000. + 1., 0.)) < .001f);
    }
    assert(Right.GradientSpeed > Flow(S, S.Rm * 2., 0., 0.).GradientSpeed);
    for (int R = -280000; R <= 280000; R += 125)
    {
        const auto V = Flow(S, R, 0, 800.);
        assert(std::hypot(V.East,V.North) <= 92.0001 && std::isfinite(V.Up));
    }
    // A saturated chance still requires thunder. No retries on pause,
    // cross-region return, camera movement, reconnect, or time within a slot.
    Inputs.Request = EStage::Auto;
    Inputs.Probability = 1.f;
    assert(!Candidate(Inputs).Active());
    Inputs.Thunder = true;
    Inputs.Seconds = 600.;
    for (Inputs.Seed = 0; Inputs.Seed < 1000 && !Candidate(Inputs).Active(); ++Inputs.Seed) {}
    const auto A = Candidate(Inputs);
    assert(A.Active() && !A.Forced && A.Stage == EStage::Mature);
    Inputs.East = 12000.;
    assert(Candidate(Inputs).East == A.East);
    Inputs.East = RegionM;
    assert(Candidate(Inputs).Id != A.Id);
    Inputs.East = 0;
    Inputs.Seconds = 1000.;
    const auto B = Candidate(Inputs);
    assert(B.Id == A.Id && B.Stage == EStage::Decay && B.Strength < A.Strength);
    assert(std::abs(B.East - A.East - 400. * A.MoveEast) < 1.e-6);
    Inputs.Seconds = 1350.;
    assert(!Candidate(Inputs).Active());
    Inputs.Seconds = 600.;
    assert(Candidate(Inputs).Id == A.Id);
    Inputs.Probability = 0.f;
    assert(!Candidate(Inputs).Active());

    const auto Grid = Integrate(S, 120.);
    const auto Replay = Integrate(S, 120.);
    assert(Grid.Columns.size() == FieldSize);
    assert(!std::memcmp(Grid.Columns.data(), Replay.Columns.data(), FieldSize * sizeof(FColumn)));
    for (auto C : Grid.Columns)
        for (float V : {C.Density, C.Ice, C.Rain, C.Top})
            assert(V >= 0.f && V <= 1.f);
    assert(Grid.ExchangeError / (FieldSize * 16) < 1.e-6);
    const int Centre = FieldSize / 2 + FieldSide / 2;
    const int Wall = int(S.Rm / CellM);
    const auto Central = Grid.Columns[Centre], East = Grid.Columns[Centre + Wall], West = Grid.Columns[Centre - Wall];
    assert(Central.Rain < .05f && Central.Top < .1f && East.Top > .5f && West.Top > .5f);
    assert(East.Rain > .25f && West.Rain > .25f);
    const auto Later = Integrate(S, 140.);
    assert(std::memcmp(Grid.Columns.data(), Later.Columns.data(), FieldSize * sizeof(FColumn)));
    // Enqueuing the same knot from opposite sides of a time boundary
    // must not encode a different age, wind speed, or storm pressure.
    auto L = B, R = B;
    SetAge(L, 998.37);
    SetAge(R, 1008.2);
    const auto LeftKnot = Integrate(L, 1000.);
    const auto RightKnot = Integrate(R, 1000.);
    assert(!std::memcmp(LeftKnot.Columns.data(), RightKnot.Columns.data(), FieldSize * sizeof(FColumn)));
    SetAge(R, 1200.);
    assert(!R.Active() && R.CentrePa == R.EnvironmentPa);
    const auto Early = Integrate(S, 0.);
    const auto Midnight = Integrate(S, 86400.);
    for (int I = 0; I < FieldSize; ++I)
    {
        assert(std::abs(Early.Columns[I].Density - Midnight.Columns[I].Density) < .00001f);
        assert(std::abs(Early.Columns[I].Top - Midnight.Columns[I].Top) < .00001f);
    }
    std::printf("Holland peak %.2f m/s, wall/eye/wall rain %.3f %.3f %.3f, mean exchange error %.3g, "
                "net transport drift %.4g/cell, source %.4g, sink %.4g\n",
        Peak.Speed, West.Rain, Central.Rain, East.Rain, Grid.ExchangeError / (FieldSize * 16),
        Grid.TransportDrift / FieldSize, Grid.SurfaceSource / FieldSize, Grid.Fallout / FieldSize);
}
