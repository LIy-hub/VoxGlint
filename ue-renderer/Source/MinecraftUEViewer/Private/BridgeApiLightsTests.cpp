#include "BridgeApiLights.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "BridgeShmProtocol.h"
#include "BridgeViewer.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeApiLightsWireTest, "MinecraftUEViewer.ApiLights.Wire",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeApiLightsWireTest::RunTest(const FString&)
{
    using namespace BridgeWire;
    FApiLights Frame;
    Frame.WorldSerial = 42;
    auto& Point = Frame.Lights.AddDefaulted_GetRef();
    Point.LightId = 1;
    Point.Flags = 7;
    Point.Color = FColor(12, 134, 255);
    Point.PositionMC = FVector(1.5, -8.0, -63.0);
    Point.IntensityLumens = 800;
    Point.RadiusBlocks = 128;
    Point.SourceRadiusCm = 200;
    auto Spot = Point;
    Spot.LightId = 2;
    Spot.Kind = 1;
    Spot.InnerConeHalfDeg = 15;
    Spot.OuterConeHalfDeg = 89;
    Spot.DirZ = -127;
    Frame.Lights.Add(Spot);

    FApiLights Out;
    const auto Wire = EncodeApiLights(Frame);
    TestTrue(TEXT("Point and spot decode"), DecodeApiLights({Wire.GetData() + 5}, Wire.Num() - 5, Out));
    if (!TestTrue(TEXT("Decoded lights pass validation"), FBridgeApiLights::Validate(Out))
        || !TestEqual(TEXT("Light count"), Out.Lights.Num(), 2)) return false;
    TestEqual(TEXT("Scene serial"), Out.WorldSerial, Frame.WorldSerial);
    TestEqual(TEXT("Spot direction"), Out.Lights[1].DirZ, int8(-127));
    TestEqual(TEXT("Point RGB"), Out.Lights[0].Color, Frame.Lights[0].Color);
    Out.Lights[1].LightId = 1;
    TestFalse(TEXT("Duplicate ID"), FBridgeApiLights::Validate(Out));
    Out.Lights[1].LightId = 2;
    Out.Lights[1].Kind = 2;
    TestFalse(TEXT("Unknown kind"), FBridgeApiLights::Validate(Out));
    Out.Lights[1].Kind = 1;
    Out.Lights[1].OuterConeHalfDeg = 14;
    TestFalse(TEXT("Inverted cone"), FBridgeApiLights::Validate(Out));
    Out.Lights[1].OuterConeHalfDeg = 90;
    TestFalse(TEXT("Oversized cone"), FBridgeApiLights::Validate(Out));
    Out.Lights[1].OuterConeHalfDeg = 89;
    Out.Lights[0].RadiusBlocks = 0;
    TestFalse(TEXT("Zero radius"), FBridgeApiLights::Validate(Out));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeApiLightsBudgetTest, "MinecraftUEViewer.ApiLights.Budget",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeApiLightsBudgetTest::RunTest(const FString&)
{
    TArray<BridgeWire::FApiLightRecord> Lights;
    for (int32 I = 100; I > 0; --I)
    {
        auto& Light = Lights.AddDefaulted_GetRef();
        Light.LightId = I;
        Light.PositionMC = FVector(double(I), 0, 0);
        Light.Flags = I == 1 ? 0 : 1;
    }
    for (bool bMegaLights : {false, true})
    {
        const auto Selection = FBridgeApiLights::Select(Lights, FVector::ZeroVector, bMegaLights, true);
        int32 Count = bMegaLights ? 64 : 16;
        if (!TestEqual(TEXT("Active budget"), Selection.Num(), Count)) return false;
        int32 ShadowCount = 0;
        for (int32 I = 0; I < Count; ++I)
        {
            TestEqual(TEXT("Nearest first"), Selection[I].Id, uint32(I + 1));
            ShadowCount += Selection[I].bShadows ? 1 : 0;
        }
        TestEqual(TEXT("Shadow budget respects flags"), ShadowCount, bMegaLights ? 63 : 4);
    }
    const auto Moved = FBridgeApiLights::Select(Lights, FVector(80, 0, 0), false, false);
    TestEqual(TEXT("Camera position changes selection"), Moved[0].Id, 80u);
    TestEqual(TEXT("Ties break by ID"), Moved[1].Id, 79u);
    for (uint32 Id : {0x80000001u, 0xc0000000u})
    {
        auto& Auto = Lights.AddDefaulted_GetRef();
        Auto.LightId = Id;
        Auto.PositionMC = FVector::ZeroVector;
        Auto.Flags = 1;
    }
    for (bool bMega : {false, true})
    {
        const auto Full = FBridgeApiLights::Select(Lights, FVector::ZeroVector, bMega, true);
        const auto Reduced = FBridgeApiLights::Select(Lights, FVector::ZeroVector, bMega, false);
        TestTrue(TEXT("Ultra includes entity and particle tracks"), Full.Num() >= 2 &&
            Full[0].Id == 0x80000001u && Full[1].Id == 0xc0000000u);
        if (!TestEqual(TEXT("Lower tiers preserve explicit light budget"), Reduced.Num(), bMega ? 64 : 16)) return false;
        for (int32 I = 0; I < Reduced.Num(); ++I)
            TestEqual(TEXT("No automatic IDs after downgrade"), Reduced[I].Id, uint32(I + 1));
        TestTrue(TEXT("Automatic lamps no longer use a shadow slot"), Reduced[4].bShadows);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeExtendedDynamicBudgetTest, "MinecraftUEViewer.ApiLights.ExtendedDynamicBudget",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeExtendedDynamicBudgetTest::RunTest(const FString&)
{
    using namespace BridgeWire;
    const auto Legacy = BridgeDynamic::Limits(DynamicWorld, BridgeShm::CapApiLights);
    const auto Extended = BridgeDynamic::Limits(DynamicWorld, BridgeShm::CapExtendedDynamicLimits);
    TestEqual(TEXT("Legacy vertex limit"), Legacy.Vertices, 32768);
    TestEqual(TEXT("Legacy instance limit"), Legacy.Instances, 512);
    TestTrue(TEXT("Legacy scale boundary"), Legacy.AcceptsScale(16));
    TestFalse(TEXT("Legacy scale rejects overage"), Legacy.AcceptsScale(16.01f));
    TestEqual(TEXT("Extended vertex limit"), Extended.Vertices, 131072);
    TestEqual(TEXT("Extended instance limit"), Extended.Instances, 2048);
    TestTrue(TEXT("Extended scale boundary"), Extended.AcceptsScale(64));
    TestFalse(TEXT("Extended scale rejects overage"), Extended.AcceptsScale(64.01f));
    TestFalse(TEXT("Extended scale rejects zero"), Extended.AcceptsScale(0));
    TestFalse(TEXT("Extended limit applies only to DynamicWorld"),
        BridgeDynamic::Limits(DynamicLocalPlayer, BridgeShm::CapExtendedDynamicLimits).AcceptsScale(64));
    return true;
}
#endif
