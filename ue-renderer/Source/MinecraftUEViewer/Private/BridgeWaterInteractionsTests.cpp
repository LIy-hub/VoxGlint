#include "BridgeWaterInteractions.h"
#include "BridgeShmProtocol.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterInteractionsOwnerTest,
    "MinecraftUEViewer.SceneLifecycle.WaterInteractions.Owner",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterInteractionsOwnerTest::RunTest(const FString& Parameters)
{
    FBridgeWaterInteractions Owner;
    constexpr uint32 Scene = 7;
    constexpr uint64 Cap = BridgeShm::CapWaterBodies;
    TArray<uint8> Packet;
    Packet.SetNumZeroed(6 + 37 * 2);
    BridgeWire::WriteBigEndian(Packet.GetData(), Scene);
    Packet[5] = 1;
    const auto WriteBody = [&](int32 Index, uint32 Id)
    {
        uint8* Data = Packet.GetData() + 6 + 37 * Index;
        BridgeWire::WriteBigEndian(Data, Id);
        // Contact is (0,0,0), encoded by the zeroed packet.
        BridgeWire::WriteFloat(Data + 28, 0.5f);
        BridgeWire::WriteFloat(Data + 32, 1.25f);
        Data[36] = 2;
    };
    const auto Receive = [&](int32 Bytes, uint64 Caps = BridgeShm::CapWaterBodies, uint32 ActiveScene = 7)
    {
        return Owner.ReceiveBodies({Packet.GetData()}, Bytes, Caps, ActiveScene);
    };
    WriteBody(0, 19);
    WriteBody(1, 19);
    Owner.EntityWaterMovers.FindOrAdd(41);
    TestFalse(TEXT("Requires capability"), Receive(43, 0));
    TestFalse(TEXT("Short header rejected"), Receive(5));
    TestTrue(TEXT("Stale scene ignored"), Receive(43, Cap, Scene + 1));
    TestFalse(TEXT("Stale scene cannot establish authoritative stream"), Owner.WaterBodies.IsSet());
    TestTrue(TEXT("Valid body accepted"), Receive(43));
    TestTrue(TEXT("First authoritative stream resets inferred movers"), Owner.EntityWaterMovers.IsEmpty());
    TestEqual(TEXT("Stored body"), (*Owner.WaterBodies)[0].Id, 19u);
    Owner.EntityWaterMovers.FindOrAdd(19);
    Packet[5] = 2;
    TestFalse(TEXT("Duplicate body IDs rejected"), Receive(80));
    TestEqual(TEXT("Invalid packet is atomic"), Owner.WaterBodies->Num(), 1);
    TestEqual(TEXT("Invalid packet preserves movers"), Owner.EntityWaterMovers.Num(), 1);
    Packet[5] = 0;
    TestTrue(TEXT("Explicit empty stream accepted"), Receive(6));
    TestTrue(TEXT("Empty stream differs from inferred fallback"), Owner.WaterBodies.IsSet() && Owner.WaterBodies->IsEmpty());
    TestEqual(TEXT("Subsequent snapshots preserve movers until frame pruning"), Owner.EntityWaterMovers.Num(), 1);

    const FIntVector Section(-2, 3, 5);
    TArray<McTerrain::FWaterfallContact> Contacts;
    Contacts.Add({FVector(1.0, 2.0, 3.0), 4.0f, true});
    Owner.WaterfallScanIn = 0.15f;
    Owner.ReplaceWaterfalls(Section, MoveTemp(Contacts));
    TestEqual(TEXT("New waterfall invalidates scan"), Owner.WaterfallScanIn, 0.0f);
    TestEqual(TEXT("Waterfall retained"), Owner.WaterfallSections.Num(), 1);
    Owner.WaterfallScanIn = 0.15f;
    Owner.DropWaterfalls(FIntVector::ZeroValue);
    TestEqual(TEXT("Missing removal doesn't invalidate scan"), Owner.WaterfallScanIn, 0.15f);
    Owner.ReplaceWaterfalls(Section, {});
    TestEqual(TEXT("Empty replacement removes existing entry"), Owner.WaterfallSections.Num(), 0);
    TestEqual(TEXT("Removal invalidates scan"), Owner.WaterfallScanIn, 0.0f);
    Owner.NearbyWaterfalls.Add({FVector::ZeroVector, 2.f, true});
    Owner.RainRippleCarry = Owner.RainCrownCarry = Owner.RippleActivity = 4.f;
    Owner.RippleRainRandom.FRand();
    Owner.RainCrownRandom.FRand();
    Owner.RippleLayers = 2;
    Owner.LastRippleEyeY = -8;
    Owner.Reset();
    TestEqual(TEXT("Reset returns to one ripple layer"), Owner.RippleLayers, 1);
    TestEqual(TEXT("Reset invalidates vertical domain"), Owner.LastRippleEyeY, int32(INT32_MIN));
    TestFalse(TEXT("Scene reset restores inferred fallback"), Owner.WaterBodies.IsSet());
    TestTrue(TEXT("Scene reset clears movers"), Owner.EntityWaterMovers.IsEmpty());
    TestFalse(TEXT("Scene reset clears mist inputs"), Owner.HasNearbyWaterfalls());
    TestEqual(TEXT("Scene reset clears rain carry"), Owner.RainRippleCarry, 0.f);
    TestEqual(TEXT("Scene reset clears crown carry"), Owner.RainCrownCarry, 0.f);
    TestEqual(TEXT("Scene reset clears active history"), Owner.RippleActivity, 0.f);
    TestEqual(TEXT("Scene reset restores ripple seed"), Owner.RippleRainRandom.GetCurrentSeed(), 172693);
    TestEqual(TEXT("Scene reset restores crown seed"), Owner.RainCrownRandom.GetCurrentSeed(), 76291);
    return true;
}
#endif
