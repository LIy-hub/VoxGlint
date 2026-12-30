#include "BridgeFluidFalls.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "BridgeFluidTopology.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeFluidFallsTest,
    "MinecraftUEViewer.SceneLifecycle.WaterGrid.FluidFalls",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeFluidFallsTest::RunTest(const FString&)
{
    BridgeFluid::FTopology Grid;
    Grid.FirstSection = -4;
    Grid.bLinked = true;
    BridgeFluid::FFrame Frame;
    Frame.Topology = &Grid;
    Frame.MinY = -64;
    Frame.Eye = FVector(0.5,1,0);
    Frame.Scene = 1;
    BridgeFluidFalls::FState State;
    TArray<BridgeFluid::FContact> Hits;
    auto Scan = [&]()
    {
        Hits.Reset();
        ++Frame.Revision;
        State.Gather(Frame,nullptr,8,Hits);
        return Hits.Num();
    };
    // Three lanes across X=0, each crossing Z=0 at its receiver and
    // three compiler sections in Y. Lip y=48, pool y=0 in the LOWER slot.
    for (int32 X = -1; X <= 1; ++X)
    {
        const uint8 Side = X < 0 ? 2 : (X == 0 ? 3 : 1);
        const uint8 Column = uint8((X & 15) | 240);
        for (int32 Y = 0; Y < 3; ++Y)
        {
            const FIntVector Key(X>>4,Y,-1);
            Grid.Committed.Add(Key,11);
            auto& Section = Grid.Falls.FindOrAdd(Key);
            uint8 Face[16]{};
            Face[0] = 41;
            Face[6] = 2;
            Face[14] = Y == 2 ? 15 : 31;
            Face[15] = Y == 0 ? 0 : 16;
            Face[12] = Face[14] + Face[15] + 1;
            const float A = -100.f * float(X & 15);
            const FVector3f Positions[4] = {{1500.1f,A,0},{1500.1f,A-100,0},
                {1500.1f,A-100,100},{1500.1f,A,100}};
            BridgeFluidFalls::Capture(Section,Positions,FVector3f(-1,0,0),Face);
            BridgeFluidFalls::Capture(Section,Positions,FVector3f(1,0,0),Face);
        }
        const FIntVector Lip(X>>4,3,-1), Pool(X>>4,0,0);
        Grid.Committed.Add(Lip,11);
        Grid.Committed.Add(Pool,11);
        Grid.Faces.FindOrAdd(Lip).Add({Column,16,0,0,0,{56,56,56,56},16,0,0});
        Grid.Faces.FindOrAdd(Pool).Add({uint16(X&15),16,0,0,0,{64,64,56,56},0,0,180});
        auto& A = Grid.Chunks.FindOrAdd(FIntPoint(X>>4,-1));
        A.Top.SetNumZeroed(256);
        A.Tokens.Init(11,8);
        A.Top[Column] = {0x8c000000u | 112u | (56u<<11) | (31u<<17),1,Side};
        auto& B = Grid.Chunks.FindOrAdd(FIntPoint(X>>4,0));
        B.Lower.SetNumZeroed(256);
        B.Top.SetNumZeroed(256);
        B.Tokens.Init(11,8);
        B.Top[X&15] = {0x0c000000u | 72u | (56u<<11) | (1u<<17),1,0};
        B.Lower[X&15] = {0x0c000000u | 64u | (60u<<11) | (4u<<17),1,Side};
    }
    if (!TestEqual(TEXT("one impact per lane"),Scan(),3)) return false;
    TestEqual(TEXT("sheet crosses X/Z boundaries"),State.Stats.Widest,3);
    TestEqual(TEXT("backfaces collapsed"),State.Stats.Segments,9);
    TestEqual(TEXT("source uses upper slot"),int32(Hits[0].SourceLayer),0);
    TestEqual(TEXT("no upper pool"),int32(Hits[0].Layer),1);
    TestEqual(TEXT("lip height"),Hits[0].SourcePosition.Y,48.875);
    TestEqual(TEXT("lip group"),int32(Hits[0].SourceGroup),1);
    TestEqual(TEXT("pool group"),int32(Hits[0].Group),1);
    TestEqual(TEXT("source snapshot"),Hits[0].SourceRevision,Frame.Revision);
    TestEqual(TEXT("receiver snapshot"),Hits[0].Revision,Frame.Revision);
    TestEqual(TEXT("exact receiver"),Hits[0].Position.Y,60.0/64.0);
    TestEqual(TEXT("terminal speed"),Hits[0].Velocity.Y,-15.);
    const uint64 Initial = Hits[0].Id;
    if (!TestEqual(TEXT("rerun"),Scan(),3)) return false;
    TestEqual(TEXT("revision alone is not a new source"),Hits[0].Id,Initial);
    const FIntVector Middle(0,1,-1);
    Grid.Committed.Remove(Middle);
    TestEqual(TEXT("missing section cannot be supplied by halos"),Scan(),1);
    Grid.Committed.Add(Middle,12);
    if (!TestEqual(TEXT("flow resumes"),Scan(),3)) return false;
    TestTrue(TEXT("a new opening is a new source"),Hits[0].Id != Initial);
    auto& Pool = Grid.Chunks.FindChecked(FIntPoint(0,0));
    Pool.Tokens[4] = 0;
    TestEqual(TEXT("stale target excluded"),Scan(),1);
    Pool.Tokens[4] = 11;
    Pool.Lower[0].Group = 2;
    TestEqual(TEXT("foreign medium excluded"),Scan(),2);
    Pool.Lower[0].Group = 1;
    Pool.Tokens[4] = 0;
    TestEqual(TEXT("restored pool with delayed revision"),Scan(),1);
    Pool.Tokens[4] = 11;
    if (!TestEqual(TEXT("restored water"),Scan(),3)) return false;
    const uint64 BeforeSwap = Hits[0].Id;
    auto& Source = Grid.Chunks.FindChecked(FIntPoint(0,-1));
    Source.Top[240].Group = 2;
    TestEqual(TEXT("same lip now a different group"),Scan(),2);
    Source.Top[240].Group = 1;
    Source.Tokens[7] = 0;
    TestEqual(TEXT("restored lip with delayed revision"),Scan(),1);
    Source.Tokens[7] = 11;
    if (!TestEqual(TEXT("lip revision published"),Scan(),3)) return false;
    TestTrue(TEXT("no stale identity after group swap"),Hits[0].Id != BeforeSwap);
    const uint64 BeforeSameFrame = Hits[0].Id;
    // A -> dry -> A can arrive before Gather runs, leaving no empty intermediate frame.
    Pool.Lower[0].History = 21;
    if (!TestEqual(TEXT("same-frame pool replacement"),Scan(),3)) return false;
    TestTrue(TEXT("pool history revoked"),Hits[0].Id != BeforeSameFrame);
    const uint64 Refilled = Hits[0].Id;
    Source.Top[240].History = 42;
    if (!TestEqual(TEXT("same-frame lip replacement"),Scan(),3)) return false;
    TestTrue(TEXT("lip history revoked"),Hits[0].Id != Refilled);
    const uint64 Reopened = Hits[0].Id;
    const auto Roof = Pool.Top[0];
    Pool.Top[0] = Pool.Lower[0];
    Pool.Lower[0] = {};
    if (!TestEqual(TEXT("roof pool drains"),Scan(),3)) return false;
    TestEqual(TEXT("same physical receiver"),Hits[0].Id,Reopened);
    TestEqual(TEXT("updated receiver page"),int32(Hits[0].Layer),0);
    Pool.Lower[0] = Pool.Top[0];
    Pool.Top[0] = Roof;
    if (!TestEqual(TEXT("roof pool returns"),Scan(),3)) return false;
    Frame.Velocity = [](const FVector&,uint16,FVector2D& V){V = FVector2D(.42,0); return true;};
    Hits.Reset();
    State.Gather(Frame,nullptr,8,Hits);
    if (!TestEqual(TEXT("flow enabled without edit"),Hits.Num(),3)) return false;
    TestEqual(TEXT("velocity supplier invalidates cache"),Hits[0].Velocity.X,.42);
    Frame.Velocity = nullptr;
    Hits.Reset();
    State.Gather(Frame,nullptr,8,Hits);
    if (!TestEqual(TEXT("flow disabled without edit"),Hits.Num(),3)) return false;
    TestEqual(TEXT("old velocity withdrawn"),Hits[0].Velocity.X,0.);
    const uint64 BeforeDisable = Hits[0].Id;
    Hits.Reset();
    State.Gather(Frame,nullptr,0,Hits);
    TestTrue(TEXT("disabled, no events or scan"),Hits.IsEmpty() && State.Stats.Segments == 0);
    if (!TestEqual(TEXT("enable again"),Scan(),3)) return false;
    TestTrue(TEXT("no stale identity after disable"),Hits[0].Id != BeforeDisable);
    Grid.bLinked = false;
    TestEqual(TEXT("no revision handshake"),Scan(),0);
    Grid.bLinked = true;
    Grid.Faces.FindChecked(FIntVector(0,0,0))[0].Blocked = 4;
    TestEqual(TEXT("blocked pool excluded"),Scan(),2);
    Grid.Faces.Empty();
    TestEqual(TEXT("no hanging source"),Scan(),0);

    // A source placed over the basin in fallsCurveColumn propagates past
    // Y=160. Its upper mesh stops rebuilding after observing Y=159.
    Grid.Falls.Empty();
    Grid.Chunks.Empty();
    Grid.Committed.Empty();
    const FIntVector BottomKey(-1,9,0), TopKey(-1,10,0);
    constexpr uint8 Lane = 10 | (4 << 4);
    Grid.Committed.Add(BottomKey,548);
    Grid.Committed.Add(TopKey,376);
    Grid.Falls.FindOrAdd(BottomKey).Add({Lane,8,17,0,1});
    Grid.Falls.FindOrAdd(TopKey).Add({Lane,-1,1,255,1});
    Grid.Faces.FindOrAdd(TopKey).Add({uint16(Lane | (2 << 8)),16,0,0,0,{56,56,56,56},3,0,0});
    Grid.Faces.FindOrAdd(BottomKey).Add({uint16((Lane+1) | (7 << 8)),16,0,0,0,{64,56,64,56},0,0,180});
    auto& Basin = Grid.Chunks.FindOrAdd(FIntPoint(-1,0));
    Basin.Top.SetNumZeroed(256);
    Basin.Tokens.Init(0,15);
    Basin.Tokens[13] = 548;
    Basin.Tokens[14] = 376;
    Basin.Top[Lane] = {0x0c000000u | 226u | (56u<<11) | (15u<<17),1,0};
    Basin.Top[Lane+1] = {0x0c000000u | 215u | (60u<<11) | (4u<<17),1,0};
    Frame.Eye = FVector(-2.5,156.72,9.5);
    if (!TestEqual(TEXT("propagating source enters the basin"),Scan(),1)) return false;
    TestEqual(TEXT("upper owner supplies the lip"),Hits[0].SourcePosition.Y,162.875);
    TestEqual(TEXT("lower owner supplies the foot"),Hits[0].Position.Y,151.9375);
    TestEqual(TEXT("impact lands on an actual pool cell"),Hits[0].Position.X,-4.75);
    Basin.Tokens[13] = 0;
    TestEqual(TEXT("a pending basin invalidates the hit"),Scan(),0);
    Basin.Tokens[13] = 548;
    Grid.Falls.FindChecked(BottomKey)[0].High = 14;
    TestEqual(TEXT("a solid break at 159 ends the jet"),Scan(),0);
    return true;
}
#endif
