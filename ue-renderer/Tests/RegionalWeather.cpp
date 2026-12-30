// Standalone C++17 tests for the renderer's control and weather policy.
#include "../Source/MinecraftUEViewer/Private/BridgeRegionalWeather.h"
#include "../Source/MinecraftUEViewer/Private/BridgeCloudBudget.h"
#include "../Source/MinecraftUEViewer/Private/BridgeLocalCloudField.h"
#include <cassert>

using namespace BridgeRegionalWeather;

static void CheckLocalMoisture()
{
    using namespace BridgeLocalCloud;
    const FSurface Flat{63, 0, 0, 0, true}, River{63, 1, .86f, 0, true}, Ridge{96, 0, .74f, 0, true};
    const auto Dry = Measure(Flat, Flat, Flat, Flat, Flat);
    const auto Damp = Measure(River, Ridge, River, River, River);
    const auto Lost = Measure(River, {}, {}, {}, {});
    assert(Dry.Confidence == 1 && Damp.EastSlope > 0 && Damp.SouthSlope == 0);
    assert(Lost.Confidence == .2f && Lost.Height == 63 && Lost.EastSlope == 0);
    assert(Measure({}, {}, {}, {}, {}).Confidence == 0);
    int active = 0;
    float up = 0, down = 0, dry = 0, cold = 0;
    for (int X = -24; X < 24; ++X)
    {
        for (int Z = -24; Z < 24; ++Z)
        {
            const auto key = Hash(X, Z, 8589934611ULL);
            assert(key == Hash(X, Z, 8589934611ULL));
            assert(Form(Dry, key, 0, 0, 0, 4, 0, 1).Amount == 0);
            const auto windward = Form(Damp, key, .4f, .7f, .9f, 4, 0, 1);
            const auto wrapped = Form(Damp, key, .4f, .7f, .9f, 4, 0, 1 + 6.2831853f);
            assert(std::abs(windward.Amount - wrapped.Amount) < .00001f);
            assert(std::abs(windward.CentreY - wrapped.CentreY) < .001f);
            assert(windward.HalfHeight > 0 && windward.Radius > windward.HalfHeight);
            assert(windward.Amount >= 0 && windward.Amount <= 1);
            up += windward.Amount;
            down += Form(Damp, key, .4f, .7f, .9f, -4, 0, 1).Amount;
            dry += Form(Dry, key, .4f, .7f, .9f, 4, 0, 1).Amount;
            auto snow = Damp;
            snow.Cold = 1;
            cold += Form(snow, key, .4f, .7f, .9f, 4, 0, 1).Amount;
            if (windward.Amount > .5f && windward.CentreY > 200 && windward.CentreY < 300) ++active;
        }
    }
    assert(active > 0 && up > down && down > dry && up > cold);
}

static void CheckCloudBudget()
{
    using namespace BridgeCloudBudget;
    static_assert(SupportsLateFog(0) && SupportsLateFog(2));
    static_assert(!SupportsLateFog(1) && !SupportsLateFog(3) && !SupportsLateFog(-1));
    static_assert(Maps(0, true).ShadowMax == 512 && Maps(4, true).ShadowMax == 1024);
    static_assert(Maps(2, true).ShadowMax == 384 && Maps(2, true).SkyAOMax == 192);
    static_assert(Maps(2, false).ShadowMax == 512 && Maps(3, false).SkyAOMax == 2048);
    for (int tier = 0; tier < 5; ++tier)
    {
        assert(Automatic(tier, true, false, false, true) == (tier >= 1 && tier <= 3));
        assert(!Automatic(tier, false, false, false, true));
        assert(!Automatic(tier, true, false, true, true));
        assert(!Automatic(tier, true, true, false, true));
        assert(!Automatic(tier, true, false, false, false));
        assert(Automatic(tier, true, true, true, 2) == (tier >= 1 && tier <= 3));
        assert(!Automatic(tier, false, true, true, 2));
        assert(!Automatic(tier, true, false, false, -1));
        assert(CachedLighting(-1, false, true, true, tier, 2) == (tier >= 1 && tier <= 3));
        assert(!CachedLighting(-1, false, false, true, tier, 2));
        assert(!CachedLighting(-1, false, true, false, tier, 2));
        assert(!CachedLighting(-1, false, true, true, tier, 1));
        assert(!CachedLighting(-1, false, true, true, tier, -1));
        assert(CachedLighting(1, false, false, true, tier, 1));
        assert(!CachedLighting(0, true, true, true, tier, 2));
        assert(CachedLighting(-1, true, false, false, tier, 0));
        for (int mode : {0, 1})
        {
            assert(ShortNearTrace(false, true, tier, mode) == (tier >= 1 && tier <= 3));
            assert(!ShortNearTrace(false, false, tier, mode));
        }
        assert(!ShortNearTrace(false, true, tier, -1));
        assert(!ShortNearTrace(false, true, tier, 2));
        assert(ShortNearTrace(true, false, tier, 2));
    }
    for (int tier = 1; tier <= 3; ++tier)
    {
        assert(Maps(tier, true).ShadowMax < Maps(tier, false).ShadowMax);
        assert(Maps(tier, true).ShadowMax % 32 == 0 && Maps(tier, true).SkyAOMax % 16 == 0);
        for (int level = 0; level < 3; ++level)
        {
            int previous = 0;
            for (int band = 0; band <= 4; ++band)
            {
                const auto trace = Trace(tier, level, band);
                assert(trace.View >= previous && trace.View <= 432);
                assert(trace.Shadow >= 4 && trace.Shadow <= 16);
                assert(trace.DistanceTenthsKm >= 9);
                // Rays through an unobstructed vertical shell must resolve
                // thin decks even under pressure. The near field gets more.
                assert(7.875f * trace.View / trace.DistanceTenthsKm >= (band == 4 ? 80.f : 40.f));
                const auto full = Trace(tier, level, band, true);
                assert(full.View == trace.View && full.Shadow == trace.Shadow);
                assert(23.5f * full.View / full.DistanceTenthsKm >= 40.f);
                if (level > 0) assert(trace.View > Trace(tier, level - 1, band).View);
                const auto deep = Trace(tier, level, band, true, true);
                const auto compact = Trace(tier, level, band, false, true);
                assert(deep.View == full.View && deep.Shadow <= full.Shadow && deep.Shadow >= 3);
                assert(deep.DistanceTenthsKm == 8 * compact.DistanceTenthsKm);
                assert(deep.View * 162 / deep.DistanceTenthsKm >= 40);
                previous = trace.View;
            }
        }
    }
    assert(Proximity(0, 123) == 0 && Proximity(0, 0) == 4 && Proximity(4, 123) == 0);
    assert(Proximity(0, 103, true) == 3 && Proximity(4, 187, true) == 3);
    for (int band = 0; band < 4; ++band)
    {
        const float edge = float(4 - band) * 96.f;
        assert(Proximity(band, edge, true) == band);
        assert(Proximity(band, edge - .1f, true) == band + 1);
        assert(Proximity(band + 1, edge + 32.f, true) == band + 1);
        assert(Proximity(band + 1, edge + 32.1f, true) == band);
    }
    for (int n = 0; n < 4; ++n)
    {
        const float threshold = 96.f - 24.f * n;
        assert(Proximity(n, threshold + 1) == n);
        assert(Proximity(n + 1, threshold + 1) == n + 1);
    }
    FController budget;
    assert(!budget.Sample(200, 16.66) && !budget.Sample(0, 16.66) && !budget.Sample(300, 16.66));
    for (int i = 0; i < 100; ++i) assert(!budget.Sample(i % 2 ? 18 : 15, 16.66));
    budget.ClearWindow();
    for (int i = 0; i < 6; ++i) assert(!budget.Sample(50, 16.66));
    assert(budget.Sample(50, 16.66) && budget.Level == 0);
    for (int i = 0; i < 200; ++i) assert(!budget.Sample(40, 16.66));
    budget.ClearWindow();
    for (int i = 0; i < 159; ++i) assert(!budget.Sample(10, 16.66));
    assert(budget.Sample(10, 16.66) && budget.Level == 1);
    for (int i = 0; i < 200; ++i) budget.Sample(10, 16.66);
    assert(budget.Level == 2);
    for (int i = 0; i < 500; ++i) assert(!budget.Sample(16, 16.66));
    for (int i = 0; i < 150; ++i) budget.Sample(32, 16.66);
    assert(budget.Level == 0);
    budget = {};
    for (int i = 0; i < 60; ++i) budget.Sample(i % 6 ? 22 : 15, 16.66);
    assert(budget.Level == 0);
    budget = {};
    for (int i = 0; i < 500; ++i) assert(!budget.Sample(i % 9 ? 16 : 140, 16.66));
    budget = {};
    for (int i = 0; i < 10; ++i) assert(!budget.Sample(25, 16.66));
    budget.ClearWindow();
    for (int i = 0; i < 10; ++i) assert(!budget.Sample(25, 16.66));
}

static void CheckTowerProximity()
{
    const auto Towers = Resolve(ECloud::Cumulonimbus, 3, true, 0, 0);
    const auto Mixed = Resolve(ECloud::Auto, 3, true, 1, 1);
    const auto Cyclone = Resolve(ECloud::Auto, 3, true, 1, 1, true, true);
    const auto Old = Resolve(ECloud::Cumulonimbus, 3, true, 0, 0, false);
    auto Distance = [](const FPlan& Plan, int Seed, double X, float Y, double Z, double Seconds)
    {
        const float Eye = (Y - GroundY) * .001f;
        const double Day = Phase(Seconds);
        const float Gap = TowerGapKm(Plan, Eye, Seed, X, Z, Day, Wind(Day, 9.37f, Plan.Geometry.Physical));
        return OutsideMetres(Plan.WetTopProfileKm > 0 ? ECloud::Auto : ECloud::Cumulonimbus, Plan, Eye, 1, 1, Gap);
    };
    // The two regular-weather views are at similar altitudes. Only the
    // second has a nearby cloud. Preserve its near sampling budget.
    const float Between = Distance(Towers, 11, -800, 4150, 550, 120);
    const float Rim = Distance(Towers, 87, 1801, 4300, 243, 120);
    assert(Between >= 480.f && Rim <= 0.f);
    assert(TraceRange(Towers.Geometry, Between, 14, 14) == 50);
    assert(TraceRange(Towers.Geometry, Rim, 14, 50) == 14);
    assert(BridgeCloudBudget::Proximity(4, Between, true) == 0);
    assert(BridgeCloudBudget::Proximity(0, Rim, true) == 4);
    assert(Distance(Mixed, 11, -800, 4150, 550, 120) > 100.f);
    assert(Distance(Mixed, 11, -800, 3450, 550, 120) <= 0.f);
    assert(Distance(Cyclone, 11, -800, 4150, 550, 120) <= 0.f);
    assert(Distance(Old, 11, -800, Old.Geometry.EyeY(4.087f), 550, 120) <= 0.f);
    assert(std::abs(Distance(Towers, 11, -800 - 256000, 4150, 550 + 256000, 86520) - Between) < .05f);
    // Continuous across the node neighbourhood and midnight, including
    // negative coordinates. Ignoring inactive nodes must not pop a band.
    for (int Seed : {0, 11, 87, 65535})
    {
        float Last = Distance(Towers, Seed, -12000, 4150, 6, 120);
        for (int X = -11999; X <= 12000; ++X)
        {
            const float D = Distance(Towers, Seed, X, 4150, 6, 120);
            assert(std::abs(D - Last) < 1.10f);
            if (X % 257 == 0)
            {
                const float Before = Distance(Towers, Seed, X, 4150, 6, -.02);
                const float After = Distance(Towers, Seed, X, 4150, 6, .02);
                assert(std::abs(After - Before) < 2.5f);
            }
            Last = D;
        }
    }
}

int main()
{
    CheckCloudBudget();
    CheckLocalMoisture();
    CheckTowerProximity();
    FControls Controls;
    assert(Controls.Cloud == ECloud::Auto && Controls.Weather == EWeather::Live);
    int Index = -1;
    for (const char* Type : CloudNames)
    {
        assert(SetControl(Controls, "cloud", Type));
        assert(int(Controls.Cloud) == Index++);
        const auto Plan = Resolve(Controls.Cloud, 1, true, 0.f, 0.f);
        assert(Plan.bRegional == (Controls.Cloud != ECloud::Legacy));
        assert(Plan.bVolume == (Controls.Cloud < ECloud::Cirrus));
        assert(Plan.bCirrus == (Controls.Cloud == ECloud::Cirrus));
        assert(!Plan.bPlane);
    }
    assert(!SetControl(Controls, "cloud", "cirrrus") && Controls.Cloud == ECloud::Clear);
    assert(SetControl(Controls, "seed", "65535"));
    for (const char* Bad : {"-1", "65536", "", "42.4", "99999999999999999", "rain"})
        assert(!SetControl(Controls, "seed", Bad) && Controls.Seed == 65535);
    assert(!SetControl(Controls, "temperature", "rain"));
    assert(!SetControl(Controls, "weather", "unexpected"));
    assert(SetControl(Controls, "weather", "storm"));
    const FTarget Live{.27f, 0.f, 0.f, .15f, .27f};
    assert(ResolveTarget(Controls.Weather, true, Live).Snow == 1.f);
    assert(ResolveTarget(Controls.Weather, false, Live).Snow == Live.Snow);
    assert(ResolveTarget(EWeather::Live, true, Live).Surface == Live.Surface);
    assert(ResolveTarget(EWeather::Clear, true, Live).GlobalRain == 0.f);
    assert(ResolveTarget(EWeather::Rain, true, {}).Rain == .80f);
    assert(ResolveTarget(EWeather::Storm, true, {}).Thunder == 1.f);
    assert(Resolve(ECloud::Auto, 1, false, 0.f, 0.f).bPlane);
    assert(!Resolve(ECloud::Clear, 3, false, 0.f, 0.f).bPlane);
    assert(!Resolve(ECloud::Cumulonimbus, 3, false, 1.f, 1.f).bVolume);
    for (int Layers = 1; Layers <= 3; ++Layers)
    {
        for (float Storm : {0.f, .119f, .12f, .121f, .35f, 1.f})
        {
            const auto P = Resolve(ECloud::Auto, Layers, true, Storm, Storm);
            assert(P.bRegional && !P.bPlane && P.bVolume && P.bCirrus == (Layers == 3));
            assert(P.TopKm >= P.Geometry.AltitudeKm(3.9f) && P.TopKm <= P.Geometry.BottomKm() + P.Geometry.HeightKm + .0001f);
            assert(P.Geometry.HeightKm >= (Storm > 0 ? 6.299f : 2.299f));
        }
    }
    auto EyeY = [](float Km) { return GroundY + 1000.f * Km; };
    const auto flight = Resolve(ECloud::Auto, 3, true, 0, 0, false);
    const auto full = Resolve(ECloud::Auto, 3, true, 0, 0, true);
    assert(std::abs(EyeY(flight.Geometry.BottomKm()) - 192.f) < .01f && flight.Geometry.TraceKm == 6.25f);
    assert(std::abs(EyeY(full.Geometry.BottomKm()) - 1663.f) < .01f && full.Geometry.TraceKm == 50.f);
    for (float z : {1.6f, 1.65f, 1.70f, 2.5f, 2.6f, 3.2f, 3.95f, 7.9f, 9.f, 17.8f})
    {
        assert(std::abs(full.Geometry.EyeY(z) - (SeaY + z * 1000.f)) < .01f);
        assert(std::abs(flight.Geometry.Profile(flight.Geometry.AltitudeKm(z)) - z) < .0001f);
        assert(std::abs(full.Geometry.Profile(full.Geometry.AltitudeKm(z)) - z) < .0001f);
    }
    assert(std::abs(EyeY(Resolve(ECloud::Humilis, 3, true, 0, 0, false).TopKm) - 317.f) < 0.01f);
    assert(std::abs(EyeY(Resolve(ECloud::Cumulonimbus, 3, true, 0, 0, false).TopKm) - 979.5f) < .01f);
    assert(std::abs(EyeY(Resolve(ECloud::Cumulonimbus, 3, true, 0, 0).TopKm) - 7963.f) < .01f);
    assert(std::abs(EyeY(Resolve(ECloud::Cirrus, 3, true, 0.f, 0.f).TopKm) - 9063.f) < .01f);
    assert(OutsideMetres(ECloud::Auto, full, SeaKm + 1.f, 1.f, 1.f) > 500.f);
    assert(OutsideMetres(ECloud::Auto, full, SeaKm + 2.f, 0.f, 1.f) > 1000.f);
    assert(OutsideMetres(ECloud::Auto, full, SeaKm + 2.f, 1.f, 1.f) <= 0.f);
    assert(Precipitation(.1f) == 0.f && Precipitation(.95f) == 1.f);
    assert(std::abs(Precipitation(.525f) - .5f) < 1.e-6f);
    for (bool metres : {false, true})
    {
        auto wet = Resolve(ECloud::Auto, 2, true, .28f, 0.f, metres);
        auto onset = Resolve(ECloud::Auto, 2, true, 0.f, .0001f, metres);
        auto clear = Resolve(ECloud::Auto, 2, true, 0.f, 0.f, metres);
        clear.Geometry.HeightKm = onset.Geometry.HeightKm; // shell still contracting
        assert(wet.WetTopProfileKm == 3.8f);
        assert(OutsideMetres(ECloud::Auto, wet, wet.Geometry.AltitudeKm(2.1f), 0.f, 0.f) <= 0.f);
        const float AboveHaze = onset.Geometry.AltitudeKm(6.f);
        assert(AboveHaze > onset.TopKm && OutsideMetres(ECloud::Auto, onset, AboveHaze, 0.f, 0.f) <= 0.f);
        assert(OutsideMetres(ECloud::Auto, clear, AboveHaze, 1.f, 1.f) > 0.f);
    }
    assert(OrbitInputY(7963, true) <= 1000 && OrbitInputY(7963, false) == 7963);
    FEnvelope shell;
    assert(shell.Advance(2.35f, 0.f) == 2.35f && shell.Advance(6.3f, .016f) == 6.3f);
    for (int frame = 0; frame < 25; ++frame) assert(shell.Advance(2.35f, .1f) == 6.3f);
    assert(shell.Advance(2.35f, 0.f) == 6.3f);
    for (int frame = 0; frame < 80; ++frame) shell.Advance(2.35f, .1f);
    assert(shell.Height == 2.35f);
    shell = {};
    for (bool metres : {false, true})
    {
        const auto deep = Resolve(ECloud::Auto, 3, true, 1.f, 1.f, metres, true);
        const auto& g = deep.Geometry;
        assert(std::abs(g.Profile(g.BottomKm() + g.HeightKm) - 17.8f) < .0001f);
        assert(g.TraceKm == 330.f * g.Scale());
        assert(shell.Advance(g.HeightKm, .03f, metres, true) == g.HeightKm);
        const auto dry = Resolve(ECloud::Auto, 3, true, 0, 0, metres).Geometry;
        assert(shell.Advance(dry.HeightKm, .03f, metres, false) == dry.HeightKm);
        assert(TraceRange(dry, -1.f, 14.f, 0.f) == 14.f * dry.Scale());
        assert(TraceRange(dry, 240.f * dry.Scale(), 14.f, 0.f) == 32.f * dry.Scale());
        assert(TraceRange(dry, 480.f * dry.Scale(), 14.f, 0.f) == 50.f * dry.Scale());
        assert(TraceRange(dry, 0.f, 50.f, 0.f) == 50.f * dry.Scale());
        assert(TraceRange(dry, 640.f, 14.f, 350.f, SeaKm + 8.5f) == 50.f * dry.Scale());
        assert(TraceRange(dry, 0.f, 14.f, 50.f, SeaKm + 7.8f) == 14.f * dry.Scale());
        float range = 50.f * dry.Scale();
        for (int y = 8500; y < 50000; y += 5)
        {
            const float next = TraceRange(dry, 640.f, 14.f, range, SeaKm + y * .001f);
            assert(next >= range && next - range <= 1.f && next <= 360.f);
            if (y == 40000 && metres) assert(next >= 333.f && next <= 334.f);
            range = next;
        }
        assert(range == (metres ? 360.f : 6.25f));
    }
    assert(shell.Advance(flight.Geometry.HeightKm, .03f, false) == flight.Geometry.HeightKm);
    for (float speed : {0.f, 2.f, 9.37f, 32.f, 60.f})
    {
        auto start = Wind(0, speed, true), end = Wind(1, speed, true);
        assert(std::abs(std::remainder(end.XKm - start.XKm, 256.)) < 1.e-7);
        assert(std::abs(std::remainder(end.YKm - start.YKm, 256.)) < 1.e-7);
        assert(std::abs(std::hypot(start.XMps, start.YMps) - speed) < .001f);
        assert(std::abs(end.XMps - start.XMps) < .001f);
    }
    assert(Resolve(ECloud::Legacy, 3, true, 0.f, 0.f).TopKm == 3.1f);
    assert(FairSky(0).Seed == 63 && FairSky(11).Seed == 11 && FairSky(87).Seed == 87);
    assert(FairSky(42).Seed == 42 && FairSky(42).MiddleGain == 1.f);
    for (int Tier = 0; Tier <= 4; ++Tier)
    {
        assert(LodDistanceScale(Tier, 0) == 0.f);
        assert(LodDistanceScale(Tier, 1) > 0.f);
        assert(LodDistanceScale(Tier, 1) < LodDistanceScale(Tier, 2));
        if (Tier) assert(LodDistanceScale(Tier, 1) <= LodDistanceScale(Tier - 1, 1));
    }
    assert(Phase(86400.) == Phase(0.));
    assert(Phase(-1.) == Phase(86399.));
    assert(std::abs(Phase(12.5) - Phase(86412.5)) < 1e-12);
}
