#include "BridgeFluidTopology.h"
#include "BridgeFluidTable.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "BridgeFlowModels.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "BridgeWaterSim.h"
#include "Engine/Engine.h"
#include "RenderingThread.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeFluidVelocityTest,
    "MinecraftUEViewer.SceneLifecycle.WaterGrid.FlowPacking",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeFluidVelocityTest::RunTest(const FString& Parameters)
{
    using namespace BridgeFluid;
    // X=-1 -> 0 crosses a section. The eastern column has a roof pool,
    // so its matching surface is on page 1 while the source is on page 0.
    FTopology Grid;
    Grid.bLinked = true;
    auto Add = [&](int32 X, int32 Z, bool Lower)
    {
        const FIntVector Key(X>>4,0,Z>>4);
        auto& Chunk = Grid.Chunks.FindOrAdd(FIntPoint(Key.X,Key.Z));
        Chunk.Tokens.Init(101,1);
        Grid.Committed.Add(Key,101);
        if (Chunk.Top.IsEmpty()) Chunk.Top.SetNumZeroed(256);
        const uint16 Local = uint16((X&15) | ((Z&15)<<4));
        Chunk.Top[Local] = {uint32(Lower ? 9 : 3) | (48u<<11),1,15};
        if (Lower)
        {
            Chunk.Lower.SetNumZeroed(256);
            Chunk.Lower[Local] = {3u | (48u<<11),1,15};
        }
        Grid.Faces.FindOrAdd(Key).Add(FFlowFace{uint16(Local | (3<<8)),4,255,0,0,{48,48,48,48},0});
    };
    const FIntPoint FlowOrigin(-136,-136);
    TestFalse(TEXT("no resident water input"),Grid.HasWaterInput(FlowOrigin));
    Add(-1,0,false);
    TestTrue(TEXT("valid face at negative X"),Grid.HasWaterInput(FlowOrigin));
    TestFalse(TEXT("outside velocity window"),Grid.HasWaterInput({0,0}));
    const FIntVector LeaseKey(-1,0,0);
    Grid.Committed[LeaseKey]=202;
    TestFalse(TEXT("late water endpoint does not acquire"),Grid.HasWaterInput(FlowOrigin));
    Grid.Committed[LeaseKey]=101;
    auto& Fixture=Grid.Chunks.FindChecked(FIntPoint(-1,0));
    const auto WetSurface=Fixture.Top[15];
    Fixture.Top[15].Cell+=3u<<11;
    TestFalse(TEXT("height mismatch does not acquire"),Grid.HasWaterInput(FlowOrigin));
    Fixture.Top[15]=WetSurface;
    Fixture.Top[15].Group=7;
    Fixture.Top[15].WavePreset=1;
    TestFalse(TEXT("profile waves do not rent water flow"),Grid.HasWaterInput(FlowOrigin));
    Fixture.Lower.SetNumZeroed(256);
    Fixture.Lower[15]=WetSurface;
    TestTrue(TEXT("valid second page can request velocity"),Grid.HasWaterInput(FlowOrigin));
    Fixture.Lower.Reset();
    Fixture.Top[15]=WetSurface;
    Add(-2,0,false);
    Add(0,0,true);
    Add(-1,-1,false);
    Add(-1,1,false);
    constexpr int32 Mid=48*96+47, East=Mid+1+96*96;
    TArray<FVector4f> Pixels;
    auto Run = [&]() { Grid.ReconstructFlow(FIntPoint(-136,-136),Pixels); };
    auto Edge = [&](int32 I,int32 D)
    {
        const uint32 Bits = uint32(D<2 ? Pixels[I].Y : Pixels[I].Z);
        return int32((Bits>>(6*D))&63u)-31;
    };
    for (int32 X=-1; X<=1; ++X)
    for (int32 Z=-1; Z<=1; ++Z)
    {
        if (!X && !Z) continue;
        for (auto& Pair : Grid.Faces)
        for (auto& Face : Pair.Value)
        {
            Face.DX=int8(X*(Z ? 90 : 127));
            Face.DZ=int8(Z*(X ? 90 : 127));
        }
        Run();
        if (!TestEqual(TEXT("two texture pages"), Pixels.Num(),96*96*2)) return false;
        TestEqual(TEXT("unmatched roof untouched"),Pixels[Mid+1].X,0.f);
        TestEqual(TEXT("matched lower height"),Pixels[East].X,240.f);
        TestEqual(TEXT("shared edge identical"),Edge(Mid,1),Edge(East,0));
        for (int32 D=0;D<4;++D)
        {
            TestEqual(TEXT("MC velocity sign"),int32(FMath::Sign(Edge(Mid,D))),D<2 ? X : Z);
        }
    }
    auto Publish = [&](){Grid.ReconstructFlow(FIntPoint(-136,-136),Grid.Flow.Packed,&Grid.Flow);};
    Publish();
    FVector2D V;
    FVelocitySample Receiver;
    TestTrue(TEXT("sample matched lower page"),Grid.Flow.Sample(FIntPoint(0,0),1,240,FVector2D(.5,.5),Receiver));
    TestEqual(TEXT("west target is upper"),int32(Receiver.Targets&3),1);
    TestTrue(TEXT("same-domain query"),Grid.Velocity(FVector(.5,3.75,.5),1,V));
    TestFalse(TEXT("no cross-family lookup"),Grid.Velocity(FVector(.5,3.75,.5),2,V));
    TestTrue(TEXT("motion in MC axes"),V.X>0);
    Grid.Committed.Add(FIntVector(0,0,0),102);
    TestFalse(TEXT("revoke velocity before rebuild"),Grid.Velocity(FVector(.5,3.75,.5),1,V));
    Run();
    TestEqual(TEXT("stale lower page discarded"),Pixels[East].X,0.f);
    TestEqual(TEXT("stale edge sealed"),Edge(Mid,1),0);
    Grid.Committed.Add(FIntVector(0,0,0),101);
    Grid.Faces.FindChecked(FIntVector(0,0,0))[0].Corners[2]=44;
    Run();
    TestEqual(TEXT("seam mismatch sealed"),Edge(Mid,1),0);
    for (auto& Pair : Grid.Faces)
    for (auto& Face : Pair.Value) Face.Flags=0;
    Run();
    TestEqual(TEXT("still data cleared on rebuild"),Pixels[Mid].X,0.f);
    Publish();
    TestTrue(TEXT("valid still sample"),Grid.Velocity(FVector(-.5,3.75,.5),1,V));
    TestTrue(TEXT("still vector"),V.IsZero());
    TestFalse(TEXT("stationary query rejects wrong height"),
        Grid.Flow.Sample(FIntPoint(-1,0),0,239,FVector2D(.5,.5),Receiver));
    TestFalse(TEXT("reject extrapolation beyond cell"),
        Grid.Flow.Sample(FIntPoint(-1,0),0,240,FVector2D(.5,1.1),Receiver));
    auto& Ch=Grid.Chunks.FindChecked(FIntPoint(-1,0));
    Ch.Top[15].Group=2;
    Publish();
    TestFalse(TEXT("same height replacement"),Grid.Velocity(FVector(-.5,3.75,.5),1,V));
    TestFalse(TEXT("water response unavailable to foreign surface"),Grid.Velocity(FVector(-.5,3.75,.5),2,V));
    TestTrue(TEXT("wave preset is opt-in by registry ID and family"),
        BridgeFluid::FProfile::ResolveWaves("create:honey",2,120)==1 &&
        BridgeFluid::FProfile::ResolveWaves("create:flowing_honey",2,120)==1 &&
        !BridgeFluid::FProfile::ResolveWaves("other:honey",2,120) &&
        !BridgeFluid::FProfile::ResolveWaves("create:honey",1,120) &&
        !BridgeFluid::FProfile::ResolveWaves("create:honey",2,0) &&
        !BridgeFluid::FProfile::ResolveWaves("minecraft:lava",3,255));
    const FIntPoint HoneyPos(-1,0);
    const FIntVector HoneySection(-1,0,0);
    Grid.ProfileMode=1;
    Grid.ProfileArea=FIntRect(-10,-10,10,10);
    Grid.MatchProfiles(HoneyPos);
    TestFalse(TEXT("unknown group not eligible"),Grid.AcceptsWaves(Grid.Get(HoneyPos,0)));
    Grid.Faces.FindChecked(HoneySection)[0].WavePreset=1;
    Grid.MatchProfiles(HoneyPos);
    TestTrue(TEXT("matched profile gets wave response"),Grid.AcceptsWaves(Grid.Get(HoneyPos,0)));
    TestFalse(TEXT("profile does not inherit water velocity"),Grid.Velocity(FVector(-.5,3.75,.5),2,V));
    Grid.Committed.Add(HoneySection,102);
    Grid.MatchProfiles(HoneyPos);
    TestFalse(TEXT("unmatched identity revoked"),Grid.AcceptsWaves(Grid.Get(HoneyPos,0)));
    Grid.Committed.Add(HoneySection,101);
    Grid.MatchProfiles(HoneyPos);
    Grid.ProfileMode=0;
    TestFalse(TEXT("per-feature disable"),Grid.AcceptsWaves(Grid.Get(HoneyPos,0)));
    Ch.Top[15].Group=1;
    Ch.Tokens[0]=103;
    Publish();
    TestFalse(TEXT("water returned before mesh"),Grid.Velocity(FVector(-.5,3.75,.5),1,V));
    Grid.Committed.Add(FIntVector(-1,0,0),103);
    Publish();
    TestTrue(TEXT("matched return"),Grid.Velocity(FVector(-.5,3.75,.5),1,V));
    Grid.Flow.Reset();
    TestFalse(TEXT("no consumer retains field"),Grid.Velocity(FVector(-.5,3.75,.5),1,V));
    FChunk Wet;
    Wet.Top.Add({3u|(48u<<11),1,15});
    Wet.MatchHistory(nullptr,7);
    FChunk Overhead;
    Overhead.Top.Add({9u|(48u<<11),1,15});
    Overhead.Lower=Wet.Top;
    Overhead.MatchHistory(&Wet,8);
    TestEqual(TEXT("same physical layer migrated"),Overhead.Lower[0].History,uint16(7));
    TestEqual(TEXT("upper layer did not inherit history"),Overhead.Top[0].History,uint16(8));
    FChunk Replaced=Wet;
    Replaced.Top[0].Group=2;
    Replaced.MatchHistory(&Overhead,9);
    FChunk Returned=Wet;
    Returned.MatchHistory(&Replaced,10);
    TestEqual(TEXT("same-frame change of fluid and return"),Returned.Top[0].History,uint16(10));
    Returned.MatchHistory(nullptr,11);
    TestEqual(TEXT("same-position chunk reentry"),Returned.Top[0].History,uint16(11));
    TestTrue(TEXT("local stamp excluded from wire equality"),Returned==Wet);
    {
        FTopology Stamps;
        TSet<FIntPoint> Dirty;
        Stamps.Chunks.Add(FIntPoint(0,1),Wet);
        Stamps.Chunks.Add(FIntPoint(2,3),Overhead);
        Stamps.HistorySerial=65534;
        Stamps.AdvanceHistory(Dirty);
        TestTrue(TEXT("no full refresh before wrap"),Dirty.IsEmpty() && !Stamps.bClearHistory);
        Stamps.AdvanceHistory(Dirty);
        const auto& Both=Stamps.Chunks.FindChecked(FIntPoint(2,3));
        TestTrue(TEXT("wrap invalidates cached GPU stamps, both layers"),
            Stamps.bClearHistory && Stamps.HistorySerial==1 && Dirty.Num()==2 &&
            Dirty.Contains(FIntPoint(0,1)) && Dirty.Contains(FIntPoint(2,3)) &&
            Both.Top[0].History==0 && Both.Lower[0].History==0);
        FChunk Fresh=Overhead;
        Fresh.MatchHistory(nullptr,Stamps.HistorySerial);
        TestTrue(TEXT("first new domain distinct after wrap"),Fresh.Top[0].History!=Both.Top[0].History);
    }
    FlowModels::Solve Hydraulic;
    Hydraulic.C.emplace_back().Evidence=FlowModels::Cell::DepthSource::Truncated;
    Hydraulic.Init();
    Hydraulic.Project(16);
    TestFalse(TEXT("no projection on unknown depth"),Hydraulic.Feasible);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeFluidTopologyTest,
    "MinecraftUEViewer.SceneLifecycle.WaterGrid.FluidTopology",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeFluidTopologyTest::RunTest(const FString& Parameters)
{
    using namespace BridgeFluid;
    constexpr uint32 A = 0x0c05c080, B = 0x0c05c078;
    TArray<uint32> Cells;
    Cells.Init(1u << 26, 256);
    Cells[0] = Cells[1] = Cells[255] = A;
    TArray<uint8> Tail{
        0,1,0,3, 0,18,0,1, 12,5,192,120,0,1,2,0,
        1,17,0,1, 12,5,192,120,0,1,1,0, 255,0,0,2};
    FString Input;
    if (FParse::Value(FCommandLine::Get(), TEXT("FluidGridFixture="), Input))
    {
        TArray<uint8> Frame;
        if (!TestTrue(TEXT("read Fabric grid37"), FFileHelper::LoadFileToArray(Frame, *Input)) ||
            !TestEqual(TEXT("wire length"), Frame.Num(), 5 + BridgeWire::ChunkWaterGridBytes + Tail.Num())) return false;
        BridgeWire::FReader Reader{Frame.GetData()};
        TestEqual(TEXT("size prefix"), Reader.I32(), Frame.Num()-4);
        TestEqual(TEXT("message type"), int32(Reader.Byte()), 37);
        TestEqual(TEXT("scene"), Reader.I32(), 7);
        TestEqual(TEXT("negative x"), Reader.I32(), -2);
        TestEqual(TEXT("z"), Reader.I32(), 3);
        for (uint32 C : Cells) if (!TestEqual(TEXT("base cell"), Reader.U32(), C)) return false;
        TestTrue(TEXT("Java encoded topology"), FMemory::Memcmp(Reader.Data, Tail.GetData(), Tail.Num()) == 0);
        FMemory::Memcpy(Tail.GetData(), Reader.Data, Tail.Num());
    }
    // Delay either producer. Same height and XZ alone must not authorize
    // contact after a water/honey swap, including the ABA case.
    TArray<uint8> Linked = Tail;
    Linked[1] = 2;
    Linked.Append({0,0,0,0,0,0,1,128, 0,0,0,0,0,0,0,107, 0,0,0,0,0,0,0,108});
    if (FParse::Value(FCommandLine::Get(), TEXT("FluidLinkedFixture="), Input))
    {
        TArray<uint8> Raw;
        if (!TestTrue(TEXT("load linked grid"), FFileHelper::LoadFileToArray(Raw,*Input)) ||
            !TestEqual(TEXT("linked frame bytes"),Raw.Num(),1041+Linked.Num()) ||
            !TestTrue(TEXT("linked Java token table"), FMemory::Memcmp(Raw.GetData()+1041,Linked.GetData(),Linked.Num())==0)) return false;
    }
    for (int32 N=0; N<Linked.Num(); ++N)
        TestFalse(TEXT("no truncated lease"), FChunk{}.Decode({Linked.GetData()},N,Cells,384,true));
    FTopology Sync;
    Sync.bLinked = true;
    Sync.FirstSection = -4;
    auto& Snapshot = Sync.Chunks.Add(FIntPoint(-2,3));
    if (!TestTrue(TEXT("decode linked"), Snapshot.Decode({Linked.GetData()},Linked.Num(),Cells,384,true))) return false;
    const FIntVector Key(-2,4,3);
    const FIntPoint Here(-32,48);
    const auto Access = [&](){ return Sync.Edges(Here,Sync.Get(Here,0)) & 12; };
    TestEqual(TEXT("mesh late"),Access(),0);
    Sync.Committed.Add(Key,108);
    TestEqual(TEXT("synchronized"),Access(),4);
    Sync.Committed.Add(Key,109);
    TestEqual(TEXT("column late"),Access(),0);
    Snapshot.Tokens[8]=109;
    Snapshot.Top[1].Group=2;
    TestEqual(TEXT("honey closed"),Access(),0);
    TestTrue(TEXT("known boundary"),Sync.Get(Here,0).Group!=0);
    Snapshot.Tokens[8]=110;
    Snapshot.Top[1].Group=1;
    TestEqual(TEXT("stale commit"),Access(),0);
    TestTrue(TEXT("unresolved boundary"),Sync.Get(Here,0).Group==0);
    Sync.Committed.Add(Key,110);
    TestEqual(TEXT("restored"),Access(),4);
    Snapshot.Tokens[8]=0;
    TestEqual(TEXT("invalidated"),Access(),0);
    Sync.Committed.Reset();
    Snapshot.Tokens[8]=110;
    TestEqual(TEXT("reload"),Access(),0);
    auto Valid = [&Cells](const TArray<uint8>& Data, int32 Bytes)
    {
        return FChunk{}.Decode({Data.GetData()}, Bytes, Cells, 384);
    };
    for (int32 I = 0; I < Tail.Num(); ++I)
        TestFalse(TEXT("reject truncated wet snapshot"), Valid(Tail, I));
    for (int32 I : {0,1,2,3,4,5,11,14,15,16,28})
    {
        auto Bad = Tail;
        Bad[I] = 255;
        // Last column already has index 255: duplicate column 1 instead.
        if (I == 28) Bad[I] = 1;
        TestFalse(TEXT("reject malformed topology"), Valid(Bad, Bad.Num()));
    }
    auto Overflow = Tail;
    Overflow[5] = 48;
    Overflow[14] = 0;
    FChunk Ambiguous;
    TestTrue(TEXT("overflow marker"), Ambiguous.Decode({Overflow.GetData()}, Overflow.Num(), Cells, 384));
    if (Ambiguous.Lower.Num() != 256) return false;
    TestTrue(TEXT("overflow disables both slots"), !Ambiguous.Top[0].Group && !Ambiguous.Lower[0].Group);
    FTopology Topology;
    FChunk& Chunk = Topology.Chunks.Add(FIntPoint(-2,3));
    if (!TestTrue(TEXT("decode"), Chunk.Decode({Tail.GetData()}, Tail.Num(), Cells, 384))) return false;
    const FIntPoint P(-32,48);
    auto East = [&Topology,P](int32 Layer) { return int32(Topology.Edges(P, Topology.Get(P, Layer)) >> 2) & 3; };
    TestEqual(TEXT("top to top"), East(0), 1);
    TestEqual(TEXT("bottom to bottom"), East(1), 2);
    Chunk.Top[1] = {B, 1, 1};
    Chunk.Lower[1] = {};
    TestEqual(TEXT("no vertical leak"), East(0), 0);
    TestEqual(TEXT("lower to uncovered"), East(1), 1);
    Chunk.Top[1].Group = 2;
    TestEqual(TEXT("honey boundary"), East(1), 0);
    Chunk.Top[1] = {B,1,0};
    TestEqual(TEXT("one-sided wall"), East(1), 0);
    Chunk.Top[1].Open = 1;
    TestEqual(TEXT("gate reopened"), East(1), 1);
    // Relative heights 63/64 and 1+1/64 are close, but in different cells.
    Chunk.Top[0] = {0x0c020080u | (63u << 11),1,2};
    Chunk.Top[1] = {0x0c020081u | (1u << 11),1,1};
    TestEqual(TEXT("no uphill leak through a close step"), East(0), 0);
    Chunk.Top[0] = {A,1,2};
    Chunk.Top[0].Open |= 1;
    const auto West = [&Topology,P]() { return int32(Topology.Edges(P, Topology.Get(P, 0))) & 3; };
    TestEqual(TEXT("missing chunk"), West(), 0);
    auto& Neighbor = Topology.Chunks.Add(FIntPoint(-3,3));
    Neighbor.Top.SetNumZeroed(256);
    Neighbor.Top[15] = {A,1,2};
    TestEqual(TEXT("loaded neighbor"), West(), 1);
    Topology.Chunks.Remove(FIntPoint(-3,3));
    TestEqual(TEXT("unloaded neighbor"), West(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterDemandTest,
    "MinecraftUEViewer.Water.FarOnlyDemand",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterDemandTest::RunTest(const FString&)
{
    if (GUsingNullRHI || !GEngine || GEngine->GetWorldContexts().IsEmpty())
    {
        AddError(TEXT("A render device and a world are required"));
        return false;
    }
    FBridgeWaterSim Sim(GEngine->GetWorldContexts()[0].World());
    float Clock = 0;
    auto Step = [&](FBridgeWaterDemand Demand)
    {
        Clock += 0.04f;
        Sim.Update(nullptr, Clock, 0.04f, FVector2f(1,0), 0.6f, 0, FVector3f(0,0,1), 1, Demand);
        FlushRenderingCommands();
    };
    Step({});
    TestTrue(TEXT("idle starts without an FFT allocation"), !Sim.IsReady() && !Sim.GetDerivativesTexture());
    Step({false, true, false});
    TestTrue(TEXT("far slopes without near material"), Sim.IsReady() && Sim.GetDerivativesTexture() &&
        Sim.GetSlopeMomentsTexture() && !Sim.GetCausticTexture() && !Sim.GetRippleTexture());
    UTexture* Shared = Sim.GetDerivativesTexture();
    Step({true, true, true});
    TestTrue(TEXT("near and far share FFT"), Sim.GetDerivativesTexture() == Shared && Sim.GetCausticTexture());
    Step({false, true, false});
    TestTrue(TEXT("near exit preserves far slopes"), Sim.IsReady() && !Sim.GetCausticTexture() &&
        Shared == Sim.GetDerivativesTexture());
    Step({});
    TestFalse(TEXT("no demand"), Sim.IsReady());
    Sim.Reset();
    FlushRenderingCommands();
    return true;
}
#endif
