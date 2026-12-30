#include "BridgeNearPipeline.h"
#include "BridgeFrameSync.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "BridgeViewer.h"
#include "Engine/World.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeFrameSyncTest, "MinecraftUEViewer.NearBridge.FrameSync",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeFrameSyncTest::RunTest(const FString&)
{
    using namespace BridgeFrameSync;
    TestEqual(TEXT("Explicit strict sync"), Resolve(0, true, 2), Full);
    TestEqual(TEXT("Existing buffered setting"), Resolve(1, true, 0), OneFrame);
    TestEqual(TEXT("RHI fence"), Resolve(2, true, 1), OverlapRhi);
    TestEqual(TEXT("Swapchain or RHI fence"), Resolve(2, true, 2), OverlapRhi);
    TestEqual(TEXT("Separate threads required"), Resolve(2, false, 2), Full);
    TestEqual(TEXT("Prevent two queued RHI frames"), Resolve(2, true, 0), Full);
    TestEqual(TEXT("Prevent deeper overlap"), Resolve(2, true, -1), Full);
    TestEqual(TEXT("Unknown mode stays strict"), Resolve(3, true, 2), Full);
    TestEqual(TEXT("Forced off"), Effective(OverlapRhi, false), Full);
    TestEqual(TEXT("Forced on without fence"), Effective(Full, true), OneFrame);
    TestEqual(TEXT("Active RT fence"), Effective(OverlapRhi, true), OverlapRhi);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNearBridgeIsolatedDecodeTest, "MinecraftUEViewer.NearBridge.IsolatedDecode",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNearBridgeIsolatedDecodeTest::RunTest(const FString&)
{
    using BridgeNear::CanStartIsolatedDecode;
    TestTrue(TEXT("Owned idle edit"), CanStartIsolatedDecode(65536, 0, 0, 0, 0));
    TestFalse(TEXT("Lease still attached"), CanStartIsolatedDecode(0, 0, 0, 0, 0));
    TestFalse(TEXT("Large payload"), CanStartIsolatedDecode(65537, 0, 0, 0, 0));
    TestFalse(TEXT("Queued work"), CanStartIsolatedDecode(12, 1, 0, 0, 0));
    TestFalse(TEXT("Running work"), CanStartIsolatedDecode(12, 0, 1, 0, 0));
    TestFalse(TEXT("Atomic group"), CanStartIsolatedDecode(12, 0, 0, 1, 0));
    TestFalse(TEXT("Pending removal"), CanStartIsolatedDecode(12, 0, 0, 0, 1));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNearBridgeGenerationTest, "MinecraftUEViewer.NearBridge.LatestWinsAndUnload",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNearBridgeGenerationTest::RunTest(const FString& Parameters)
{
    const FIntVector Section(128, -2, -32);
    const FIntVector Neighbor(128, -1, -32);
    TMap<FIntVector, uint64> Running;
    Running.Add(Section, 7);
    Running.Add(Neighbor, 8);
    TestTrue(TEXT("First decode is current"), BridgeNear::IsCurrentGeneration(Running, Section, 7));
    Running.Add(Section, 9);
    TestFalse(TEXT("Superseded completion is stale"), BridgeNear::IsCurrentGeneration(Running, Section, 7));
    TestTrue(TEXT("The latest decode can commit"), BridgeNear::IsCurrentGeneration(Running, Section, 9));
    Running.Remove(Section);
    TestFalse(TEXT("An unloaded section cannot be revived by its worker"), BridgeNear::IsCurrentGeneration(Running, Section, 9));
    TestTrue(TEXT("A different section remains current"), BridgeNear::IsCurrentGeneration(Running, Neighbor, 8));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNearBridgeBudgetTest, "MinecraftUEViewer.NearBridge.FrameAdmissionBudget",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNearBridgeBudgetTest::RunTest(const FString& Parameters)
{
    BridgeNear::FCommitBudget Flight(1.0, false);
    TestTrue(TEXT("Ordinary section inside the slice"), Flight.CanRun(1.001, 1, 4096));
    Flight.Add(1, 4096);
    TestFalse(TEXT("A second upload would exceed the byte cap"), Flight.CanRun(1.001, 1, 2 * 1024 * 1024));
    Flight.Add(39, 0);
    TestFalse(TEXT("Removal and upload share the section cap"), Flight.CanRun(1.001, 1, 0));
    BridgeNear::FCommitBudget LateFrame(1.008, false, 1.0);
    TestTrue(TEXT("Overrun still admits a near edit"), LateFrame.CanRun(1.0085, 1, 32));
    TestFalse(TEXT("Delay bulk work after slow inbox"), LateFrame.CanRun(1.0095, 1, 32));
    TestTrue(TEXT("No tail lets decoded work use the full minimum slice"),
        FMath::IsNearlyEqual(LateFrame.GetHarvestDeadline(false), LateFrame.GetDeadline(), 1.e-9));
    const double HarvestStop = LateFrame.GetHarvestDeadline(true);
    TestTrue(TEXT("A late frame reserves 250 us to admit an already staged group or removal"),
        FMath::IsNearlyEqual(LateFrame.GetDeadline() - HarvestStop, 0.00025, 1.e-9));
    TestTrue(TEXT("A complete group can enter after harvest"), LateFrame.CanRun(HarvestStop + .0001, 3, 2048));
    LateFrame.Add(3, 2048);
    TestTrue(TEXT("Removals can follow the group"), LateFrame.CanRun(HarvestStop + .0002, 1, 0));
    TestTrue(TEXT("Ordinary frames retain their 1 ms decode slice"),
        FMath::IsNearlyEqual(Flight.GetHarvestDeadline(true), 1.001, 1.e-9));
    BridgeNear::FCommitBudget Startup(1.008, true, 1.0);
    TestTrue(TEXT("Strict preflight retains its own slice"), Startup.CanRun(1.014, 1, 32));
    TestTrue(TEXT("Strict preflight retains 3 ms of harvesting"),
        FMath::IsNearlyEqual(Startup.GetHarvestDeadline(true), 1.011, 1.e-9));
    BridgeNear::FCommitBudget NextFrame(1.0, false);
    TestFalse(TEXT("Even a first update is deferred after the deadline"), NextFrame.CanRun(1.0026, 1, 32));
    TestTrue(TEXT("A wire-valid oversize update can make progress alone"), NextFrame.CanRun(1.0005, 1, 4 * 1024 * 1024));
    NextFrame.Add(1, 4 * 1024 * 1024);
    TestFalse(TEXT("Oversize update has the frame to itself"), NextFrame.CanRun(1.001, 1, 32));
    BridgeNear::FCommitBudget Preflight(1.0, true);
    TestTrue(TEXT("Strict preflight admits additional terrain"), Preflight.CanRun(1.006, 1, 4096));
    TestFalse(TEXT("Preflight retains an admission deadline"), Preflight.CanRun(1.008, 1, 4096));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNearBridgeQueuedMaskTest, "MinecraftUEViewer.NearBridge.QueuedColumnKeepsFarCoverage",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNearBridgeQueuedMaskTest::RunTest(const FString& Parameters)
{
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
    ABridgeViewer* Viewer = World->SpawnActor<ABridgeViewer>();
    if (TestNotNull(TEXT("Viewer for the visibility test"), Viewer))
    {
        const FIntVector Section(128, 0, -32);
        const FIntPoint Column(Section.X, Section.Z);
        Viewer->MinY = -64;
        Viewer->Height = 384;
        Viewer->OfflineTerrain.SetTracking(Viewer->OfflineTerrain.Epoch(), true);
        Viewer->TerrainColumns.Add(Column);
        Viewer->NearTerrainQueue.AddPending(Section, {1, 0, 0, 0, false, 0.0, {}});
        Viewer->RefreshOfflineClipmapColumn(Column);
        TestEqual(TEXT("The queued section has not committed"), Viewer->GetPendingSectionCount(), 1);
        TestFalse(TEXT("Queueing keeps the far column eligible"), Viewer->OfflineTerrain.HasDrawnColumn(Column));
        TestFalse(TEXT("Queueing emits no mask delta"), Viewer->OfflineTerrain.HasMaskDelta(Column));
        Viewer->CancelPendingSection(Section);
        TestEqual(TEXT("Unload cancels the queue entry"), Viewer->GetPendingSectionCount(), 0);
    }
    World->DestroyWorld(false);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNearBridgeRegionBatchTest, "MinecraftUEViewer.NearBridge.RegionMicroBatch",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNearBridgeRegionBatchTest::RunTest(const FString& Parameters)
{
    const FVector Eye = FVector::ZeroVector;
    const FIntPoint Region(-4, 1);
    const FIntVector Edge(-32, 5, 12);
    const FIntVector Sibling(-31, 10, 13);
    TestFalse(TEXT("An ordinary outer upload or drop can wait for its region"), BridgeNear::IsOuterRegionBatchFrame(Edge, Region, Eye, 10, false));
    TestTrue(TEXT("All siblings in that region may commit on the next frame"),
        BridgeNear::IsOuterRegionBatchFrame(Edge, Region, Eye, 11, false) &&
        BridgeNear::IsOuterRegionBatchFrame(Sibling, Region, Eye, 11, false));
    TestTrue(TEXT("Urgent edits bypass cadence"), BridgeNear::IsOuterRegionBatchFrame(Edge, Region, Eye, 10, true));
    int32 Slots = 0;
    for (uint64 Frame = 10; Frame < 13; ++Frame)
    {
        const bool bOpen = BridgeNear::IsOuterRegionBatchFrame(Edge, Region, Eye, Frame, false, true);
        Slots += bOpen ? 1 : 0;
        TestEqual(TEXT("Far siblings share the same ray rebuild"),
            BridgeNear::IsOuterRegionBatchFrame(Sibling, Region, Eye, Frame, false, true), bOpen);
        TestTrue(TEXT("An immediate ray edit never waits"),
            BridgeNear::IsOuterRegionBatchFrame(Edge, Region, Eye, Frame, true, true));
        TestTrue(TEXT("Close ray geometry never waits"),
            BridgeNear::IsOuterRegionBatchFrame(FIntVector(0, 20, -2), FIntPoint(0, -1), Eye, Frame, false, true));
    }
    TestEqual(TEXT("One admission slot in any three frames"), Slots, 1);
    TestTrue(TEXT("Nearby geometry bypasses cadence at any height"),
        BridgeNear::IsOuterRegionBatchFrame(FIntVector(0, 20, -2), FIntPoint(0, -1), Eye, 10, false));
    const FIntVector Ring(0, 0, -4);
    const FIntPoint RingRegion(0, -1);
    TestFalse(TEXT("A streaming column outside near coverage waits for its region"),
        BridgeNear::IsOuterRegionBatchFrame(Ring, RingRegion, Eye, 10, false));
    TestTrue(TEXT("That column commits with its region on the next frame"),
        BridgeNear::IsOuterRegionBatchFrame(Ring, RingRegion, Eye, 11, false));
    return !HasAnyErrors();
}

#endif
