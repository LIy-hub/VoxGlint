#include "BridgeClimateSimulation.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeClimateClockTest, "MinecraftUEViewer.Environment.ClimateClock",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeClimateClockTest::RunTest(const FString& Parameters)
{
    BridgeClimate::FSimulation Climate;
    TestFalse(TEXT("default state uninitialized"), Climate.IsInitialized());
    TestEqual(TEXT("default wind"), Climate.WindStrength(), 0.16f);
    TestEqual(TEXT("default clock"), Climate.Clock(), 0.0f);
    Climate.Initialize({0.7f, 0.2f, 0.3f, 0.0f, 0.05f, 20.0f}, true);
    TestTrue(TEXT("initial sample initializes"), Climate.IsInitialized());
    TestEqual(TEXT("clock uses initial sample"), Climate.Clock(), 20.0f);
    Climate.AdvanceClock(0.0f, true, 100.f);
    Climate.AdvanceClock(0.0625f, false, 100.f);
    TestEqual(TEXT("zero dt does not accept clock or pause"), Climate.Clock(), 100.0625f);
    Climate.AdvanceClock(0.0625f, true, 200.f);
    TestEqual(TEXT("pause freezes established clock"), Climate.Clock(), 100.0625f);
    Climate.AdvanceClock(0.0625f, false, 200.f);
    TestEqual(TEXT("unchanged first resumed sample advances"), Climate.Clock(), 100.125f);
    Climate.AdvanceClock(0.0625f, false, 500.f);
    TestEqual(TEXT("first changed resumed sample does not jump"), Climate.Clock(), 100.1875f);
    Climate.AdvanceClock(0.0625f, false, 503.f);
    TestEqual(TEXT("exact three-second game jump does not resync"), Climate.Clock(), 100.25f);
    Climate.AdvanceClock(0.0625f, false, 600.f);
    TestEqual(TEXT("later large jump resyncs"), Climate.Clock(), 600.0625f);
    Climate.OverrideClock(10.f);
    Climate.AdvanceClock(0.0625f, false, 600.f);
    TestEqual(TEXT("capture override preserves sample history"), Climate.Clock(), 10.0625f);
    Climate = {};
    TestFalse(TEXT("scene reset clears initialization"), Climate.IsInitialized());
    TestEqual(TEXT("scene reset clears clock"), Climate.Clock(), 0.f);
    for (const int32 Rate : {6, 30, 60, 90, 120, 144})
    {
        Climate.Initialize({0.f, 0.f, 0.f, 0.f, 0.f, 79000.f}, true);
        for (int32 Frame = 0; Frame < 60 * Rate; ++Frame)
            Climate.AdvanceClock(1.f / Rate, false, 79000.f + float(Frame) / Rate);
        TestEqual(FString::Printf(TEXT("one late-day minute at %d Hz"), Rate), Climate.Clock(), 79060.f);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeClimateWeatherTest, "MinecraftUEViewer.Environment.ClimateWeather",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeClimateWeatherTest::RunTest(const FString& Parameters)
{
    BridgeClimate::FSimulation Climate;
    const BridgeClimate::FSample Initial{0.6f, 0.7f, 0.3f, 0.1f, 0.2f, 20.f};
    Climate.Initialize(Initial, true);
    TestEqual(TEXT("initial global weather"), Climate.Overcast(), 0.6f);
    TestEqual(TEXT("initial wind includes thunder"), Climate.WindStrength(),
        FMath::Lerp(0.16f, 0.85f, 0.7f));
    Climate.ObserveSkyFlash(0.1f);
    TestEqual(TEXT("small flash does not replace held flash"), Climate.SkyFlash(), 0.2f);
    Climate.ApplyLightningFlash();
    TestEqual(TEXT("initial lightning flash floor"), Climate.SkyFlash(), 0.95f);
    Climate.AdvanceClimate({0.f, 0.f, 0.f, 0.8f, 0.f, 20.f}, true, 0.f);
    TestEqual(TEXT("weather paused"), Climate.Overcast(), 0.6f);
    TestEqual(TEXT("flash paused"), Climate.SkyFlash(), 0.95f);
    const BridgeClimate::FSample Next{0.1f, 0.9f, 0.f, 1.f, 0.01f, 20.f};
    Climate.AdvanceClimate(Next, true, 0.0625f);
    const float NewOvercast = FMath::FInterpTo(Initial.GlobalRain, Next.GlobalRain, 0.0625f, 0.55f);
    const float NewThunder = FMath::FInterpTo(Initial.Thunder, Next.Thunder, 0.0625f, 0.55f);
    const float TargetWind = FMath::Lerp(0.16f, 0.78f, NewOvercast) + NewThunder * 0.22f;
    TestEqual(TEXT("overcast interpolation"), Climate.Overcast(), NewOvercast);
    TestEqual(TEXT("thunder interpolation"), Climate.Thunder(), NewThunder);
    TestEqual(TEXT("local rain interpolation"), Climate.LocalRain(), FMath::FInterpTo(0.3f, 0.f, 0.0625f, 1.35f));
    TestEqual(TEXT("local snow interpolation"), Climate.LocalSnow(), FMath::FInterpTo(0.1f, 1.f, 0.0625f, 1.35f));
    TestEqual(TEXT("wind uses already smoothed weather"), Climate.WindStrength(),
        FMath::FInterpTo(FMath::Lerp(0.16f, 0.85f, 0.7f),
            FMath::Clamp(TargetWind, 0.f, 1.f), 0.0625f, 0.6f));
    TestEqual(TEXT("sky flash decay"), Climate.SkyFlash(), 0.95f - 0.0625f * 4.5f);
    Climate.SuppressSkyFlash();
    TestEqual(TEXT("End flash disabled"), Climate.SkyFlash(), 0.f);
    Climate.Initialize(Initial, false);
    TestEqual(TEXT("disallowed weather initialized dry"), Climate.Overcast(), 0.f);
    TestEqual(TEXT("disallowed weather initial wind"), Climate.WindStrength(), 0.16f);
    TestEqual(TEXT("disallowed weather preserves initial flash"), Climate.SkyFlash(), Initial.SkyFlash);
    Climate.AdvanceClimate(Next, false, 0.0625f);
    TestEqual(TEXT("disallowed weather remains dry"), Climate.LocalSnow(), 0.f);
    return true;
}

#endif
