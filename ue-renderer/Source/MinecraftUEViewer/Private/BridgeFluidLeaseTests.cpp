#include "BridgeFluidLease.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "BridgeWaterSim.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeFluidLeaseTest,
    "MinecraftUEViewer.SceneLifecycle.WaterGrid.FluidLease",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeFluidLeaseTest::RunTest(const FString&)
{
    using namespace BridgeFluid::Lease;
    FPolicy Policy;
    FRequest Request;
    Request.bConsumer = true;
    Request.Seconds = .05f;
    Request.Group = 1;
    for (int Tier = 0; Tier <= 4; ++Tier)
    {
        ++Request.Scene;
        const auto Domain = FBridgeRippleDomain::Around(FVector::ZeroVector, Tier);
        Request.Shape = {Domain.Size, 1, true, true, true};
        Request.bImpulse = false;
        TestFalse(TEXT("quiet pool starts cold"), Policy.Step(Request, 0).Owns());
        Request.bImpulse = true;
        const auto First = Policy.Step(Request, 0);
        TestTrue(TEXT("first pulse submitted on new history"), First.Runs() && First.bReset);
        Request.Shape.Layers = 2;
        const auto Growth = Policy.Step(Request, 0);
        TestTrue(TEXT("growth fits and retains the active page"), Growth.bGrow && !Growth.bReset &&
            Growth.WorkingSet() <= FPolicy::MaxBytes);
        Request.bImpulse = false;
        const auto Drain = Policy.Step(Request, 0);
        TestTrue(TEXT("drain is still running"), Drain.Runs());
        TestTrue(TEXT("ignore readback before growth"), Policy.Step(Request, First.Epoch).Runs());
        TestFalse(TEXT("quiet ticket stops GPU work"), Policy.Step(Request, Drain.Epoch).Runs());
        Request.bImpulse = true;
        const auto Wake = Policy.Step(Request, Drain.Epoch);
        TestTrue(TEXT("wake beats a late quiet ticket"), Wake.Runs() && Wake.bReset);
        Request.bConsumer = false;
        TestFalse(TEXT("no lease without consumer"), Policy.Step(Request, 0).Owns());
        Request.bConsumer = true;
    }
    return true;
}
#endif
