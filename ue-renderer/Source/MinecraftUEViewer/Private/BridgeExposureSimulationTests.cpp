#include "BridgeExposureSimulation.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeExposureSimulationTest,
    "MinecraftUEViewer.Architecture.ExposureSimulation",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeExposureSimulationTest::RunTest(const FString& Parameters)
{
    using BridgeWire::EDimension;
    using FRoof = FBridgeExposureSimulation::FRoofSample;
    FBridgeExposureSimulation State;
    TestTrue(TEXT("Initially needs seed"), State.NeedsSeed());
    TestFalse(TEXT("No previous eye"), State.IsTeleport(FVector(100, 0, 0)));
    TestEqual(TEXT("Initial outdoor exposure"), State.GetCaveOutdoorLighting(), 1.0f);
    TestEqual(TEXT("Initial bounds"), State.GetAutoBoundsEV().Y, 12.6f);

    int32 SampleCount = 0;
    int32 MissingX = MAX_int32;
    const auto Columns = [&](int32 X, int32 Z, int32& Top, uint8& Biome)
    {
        ++SampleCount;
        Top = 90;
        Biome = 0;
        return X != MissingX;
    };
    const FVector Eye(-16.25, 64.0, -0.75);
    TestFalse(TEXT("Unready precipitation no samples"),
        FBridgeExposureSimulation::SampleRoofCoverage(Eye, false, Columns).IsSet());
    TestEqual(TEXT("Unready does not call sampler"), SampleCount, 0);
    const auto Roof = FBridgeExposureSimulation::SampleRoofCoverage(Eye, true, Columns);
    TestTrue(TEXT("Complete footprint at negative chunk boundary"), Roof.IsSet());
    TestEqual(TEXT("Exactly 16 columns"), SampleCount, 16);
    if (Roof)
    {
        TestEqual(TEXT("Deep roof coverage"), Roof->Cover, 1.0f);
        TestEqual(TEXT("Deep roof depth"), Roof->Depth, 1.0f);
    }
    MissingX = -17;
    TestFalse(TEXT("Missing weighted columns preserve previous target"),
        FBridgeExposureSimulation::SampleRoofCoverage(Eye, true, Columns).IsSet());

    int32 FlagReads = 0, ShotReads = 0, ProbeEligibilityReads = 0, ProbeReads = 0;
    bool bProbeEligible = true, bOpen = false;
    uint8 Flags = BridgeWire::CameraSkyLightKnown | BridgeWire::CameraSkyLightZero;
    TOptional<uint8> ShotLight;
    const auto Tick = [&](float Dt, bool HasCamera, bool Air, const TOptional<FRoof>& Sample)
    {
        return State.UpdateCaveOutdoorLighting(Dt, HasCamera, Air, Sample,
            [&]() { ++FlagReads; return Flags; },
            [&]() { ++ShotReads; return ShotLight; },
            [&]() { ++ProbeEligibilityReads; return bProbeEligible; },
            [&]() { ++ProbeReads; return bOpen; });
    };
    const TOptional<FRoof> Deep = FRoof{1.0f, 1.0f};
    TestEqual(TEXT("Zero time no state change"), Tick(0.0f, true, true, Deep), 1.0f);
    TestEqual(TEXT("No frame no state change"), Tick(.01f, false, true, Deep), 1.0f);
    TestEqual(TEXT("Non-overworld no sample"), Tick(.01f, true, false, Deep), 1.0f);
    TestEqual(TEXT("No flag read before gates"), FlagReads, 0);
    TestEqual(TEXT("No shot read before gates"), ShotReads, 0);
    TestEqual(TEXT("No probe access before gates"), ProbeEligibilityReads, 0);
    TestEqual(TEXT("No actual probes before gates"), ProbeReads, 0);

    TestEqual(TEXT("Closed cave seeds dark"), Tick(.02f, true, true, Deep), 0.0f);
    TestEqual(TEXT("Seed metering inside"), State.GetIndoorMetering(), 1.0f);
    TestEqual(TEXT("Seed requests immediate probe"), ProbeReads, 1);
    State.RecordExposureFrame(EDimension::Overworld, Eye);
    bOpen = true;
    for (int32 I = 0; I < 4; ++I) Tick(.02f, true, true, Deep);
    TestEqual(TEXT("Probe not called until delay expires"), ProbeReads, 1);
    Tick(.03f, true, true, Deep);
    TestEqual(TEXT("Probe refreshes once after expiry"), ProbeReads, 2);
    TestTrue(TEXT("Visible cave aperture lifts outdoor lighting"), State.GetCaveOutdoorLighting() > 0.0f);
    bOpen = false;
    const float BeforeHold = State.GetCaveOutdoorLighting();
    Tick(.1f, true, true, Deep);
    TestTrue(TEXT("Probe hold bridges a missed aperture sample"), State.GetCaveOutdoorLighting() > BeforeHold);
    const float WhileHeld = State.GetCaveOutdoorLighting();
    Tick(.3f, true, true, Deep);
    TestTrue(TEXT("An aperture closing cannot latch daylight"), State.GetCaveOutdoorLighting() < WhileHeld);
    Tick(.01f, true, false, Deep);
    TestEqual(TEXT("Non-air restores outdoor"), State.GetCaveOutdoorLighting(), 1.0f);
    TestEqual(TEXT("Non-air resets indoor"), State.GetIndoorMetering(), 0.0f);
    State.RequestSeed();
    Flags = 0; // no sky sample; prior cave target survives non-air
    bProbeEligible = false;
    TestEqual(TEXT("Unknown roof/sky retains target"), Tick(.02f, true, true, {}), 0.0f);

    ShotLight = uint8(15);
    TestEqual(TEXT("Shot camera sky sample overrides missing player sky"), Tick(.02f, true, true, Deep), 1.0f);
    TestEqual(TEXT("Outdoor shot meters no indoor"), State.GetIndoorMetering(), 0.0f);
    ShotLight = uint8(0);
    Flags = BridgeWire::CameraSkyLightKnown | (3 << BridgeWire::CameraSkyLightBandShift);
    TestEqual(TEXT("Dark shot overrides bright player sky"), Tick(.02f, true, true, Deep), 0.0f);

    State.ObserveRoof(.8f);
    State.SmoothRoofAndFixedEV(true,.1f,7.0f,true,0.0f);
    TestEqual(TEXT("Seed copies roof"), State.GetUnderRoofBlend(), .8f);
    TestEqual(TEXT("Seed copies fixed EV"), State.GetSmoothedFixedEV(), 7.0f);
    State.SmoothBounds(true,.1f,2.0f,5.0f,1.0f);
    const FVector2f Bounds = State.SmoothBounds(false,.1f,7.0f,9.0f,1.0f);
    TestTrue(TEXT("EV bound step is limited"), FMath::IsNearlyEqual(Bounds.X,2.175f) && FMath::IsNearlyEqual(Bounds.Y,5.175f));

    State.RecordExposureFrame(EDimension::Overworld, Eye);
    TestFalse(TEXT("Exactly 10 blocks is not teleport"), State.IsTeleport(Eye+FVector(10,0,0)));
    State.CheckTeleport(Eye+FVector(10.1,0,0));
    TestTrue(TEXT("Teleport requests seed"), State.NeedsSeed());
    State.RecordExposureFrame(EDimension::Overworld, Eye);
    State.ObserveDimension(EDimension::Overworld);
    TestFalse(TEXT("Same dimension preserves seed state"), State.NeedsSeed());
    State.ObserveDimension(EDimension::Nether);
    TestTrue(TEXT("Dimension change requests seed"), State.NeedsSeed());
    State.Reset();
    TestTrue(TEXT("Scene reset erases eye history"), !State.IsTeleport(FVector(100,0,0)) && State.NeedsSeed());
    TestEqual(TEXT("Scene reset restores calibrated bounds"), State.GetAutoBoundsEV().Y, 12.6f);
    return !HasAnyErrors();
}
#endif
