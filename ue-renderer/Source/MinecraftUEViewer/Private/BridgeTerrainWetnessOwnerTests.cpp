#include "BridgeTerrainWetnessOwner.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeTerrainWetnessOwnerTest,
    "MinecraftUEViewer.SceneLifecycle.TerrainWetness.Owner",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeTerrainWetnessOwnerTest::RunTest(const FString& Parameters)
{
    FBridgeTerrainWetnessOwner Owner;
    Owner.SetSurfaceRain(0.5f);
    TestEqual(TEXT("Rain retained"), Owner.RainRate(), 0.5f);
    Owner.MarkProjectionChanged(true);
    Owner.MarkProjectionChanged(false);
    TestTrue(TEXT("Projection dirtiness accumulated"), Owner.bTerrainWetHistoryDirty);
    Owner.InvalidateTerrainWetHistory();
    TestFalse(TEXT("Invalidation clears ready"), Owner.IsReady());
    TestFalse(TEXT("Invalidation clears dirty"), Owner.bTerrainWetHistoryDirty);

    const FIntPoint Origin(0, 0);
    FVector Feet(0.f, 1.f, 0.f);
    int32 Queries = 0;
    const auto Sample = [&](int32 X, int32 Z, int32& TopY, uint8& Type)
    {
        ++Queries;
        TopY = 1;
        Type = 1;
        return true;
    };
    const FBridgeTerrainWetnessOwner::FGridInput Grid{true, Origin, nullptr, -64, Sample};
    FBridgeTerrainWetnessOwner::FPoseInput Pose{1, BridgeWire::ELocalPlayerView::World, 0, Feet, true};
    Owner.UpdateTerrainPuddleFootsteps(0.125f, true, Grid, Pose);
    TestTrue(TEXT("First grounded pose seeds stride"), Owner.TerrainFootstepMotion.bTracked);
    TestEqual(TEXT("First pose does not sample contacts"), Queries, 0);
    Feet.X = 0.125;
    Pose.CameraFrames = 2;
    Owner.UpdateTerrainPuddleFootsteps(0.125f, true, Grid, Pose);
    TestEqual(TEXT("Short stride retained"), Owner.TerrainFootstepMotion.SinceStep, 0.125);
    Pose.LastTeleportEpoch = 1;
    Owner.UpdateTerrainPuddleFootsteps(0.125f, true, Grid, Pose);
    TestFalse(TEXT("Teleport without new pose invalidates stride"), Owner.TerrainFootstepMotion.bTracked);
    TestEqual(TEXT("Teleport resets stride"), Owner.TerrainFootstepMotion.SinceStep, 0.0);
    Owner.UpdateTerrainPuddleFootsteps(0.125f, false, Grid, Pose);
    TestEqual(TEXT("Clock advances while disabled"), Owner.Clock(), 0.5);
    TestEqual(TEXT("No texture cannot present steps"), Owner.EligibleFootsteps(true, Origin), 0);
    Owner.ResetTerrainPuddleFootsteps();
    TestEqual(TEXT("Reset clears clock"), Owner.Clock(), 0.0);
    TestEqual(TEXT("Reset clears steps"), Owner.StepCount(), uint64(0));
    TestEqual(TEXT("Reset clears impacts"), Owner.ImpactCount(), 0);
    TestEqual(TEXT("Footstep reset preserves rain rate"), Owner.RainRate(), 0.5f);
    return true;
}
#endif
