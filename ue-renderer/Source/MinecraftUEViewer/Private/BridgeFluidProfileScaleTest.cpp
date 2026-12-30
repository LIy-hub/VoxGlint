#include "BridgeFluidTopology.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "BridgeFluidTable.h"
#include "BridgeVelocityDomain.h"
#include "Misc/AutomationTest.h"
#include <string>

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeFluidProfileScaleTest,
    "MinecraftUEViewer.SceneLifecycle.WaterGrid.FluidProfileScale",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

namespace BridgeProfileScale
{
    using namespace BridgeFluid;

    constexpr int32 Quads = 100;
    constexpr int32 Layer = 4;
    constexpr uint8 NativeLayer = 5;
    constexpr uint32 Wet = (3u << 26) | (1u << 17) | (56u << 11);
    const FIntVector Section(0,0,0);
    const FIntPoint Chunk(0,0);
    const FIntPoint Origin(-128,-128);
    const FIntRect Area(-40,-40,56,56);

    struct FBytes : TArray<uint8>
    {
        void Put16(uint32 V) { Add(uint8(V >> 8)); Add(uint8(V)); }
        void Put32(uint32 V) { Put16(V >> 16); Put16(V); }
        void Put64(uint64 V) { Put32(uint32(V >> 32)); Put32(uint32(V)); }
    };

    // Source identity is independent of both the temporary directory ordinal
    // and the compatibility group provided by the column stream.
    struct FCase
    {
        int32 Visible;
        int32 Planes;
        int32 Rotation = 0;
        bool bMixed = false;
        bool bCaptured = false;
        bool bForeign = false;

        int32 Id(int32 Q) const
        {
            if (bMixed) return Q%10 < 5 ? Q%10 : INDEX_NONE;
            return Q%Visible;
        }
        int32 Slot(int32 Idx) const { return (Idx+Rotation)%Visible; }
        bool Captured(int32 Q) const { return bCaptured && Id(Q)==0; }
        bool Proxy(int32 Q) const { return bMixed && Id(Q)==4; }
        int32 Plane(int32 Q) const { return Q/(Quads/Planes); }
        int32 Height(int32 Q) const { return Plane(Q) ? 4 : 12; }
        FIntPoint Position(int32 Q) const { return {Q%10,(Q%(Quads/Planes))/10}; }
        uint16 Group(int32 Q) const
        {
            if (!bMixed) return bForeign ? uint16(2+Plane(Q)) : FTopology::WaterGroup;
            if (Captured(Q) || Proxy(Q)) return 0;
            if (Id(Q)==INDEX_NONE) return FTopology::WaterGroup;
            return Id(Q)==3 ? 3 : 2;
        }
        uint8 Preset(int32 Q) const
        {
            return bMixed && !Captured(Q) && (Id(Q)==0 || Id(Q)==1) ? 1 : 0;
        }
        std::string Name(int32 Idx) const
        {
            static const char* Names[] = {"create:honey","create:flowing_honey","lab:unknown",
                                          "other:honey","modern_industrialization:crude_oil"};
            if (bMixed) return Names[Idx];
            return "lab:alias_"+std::to_string(Idx);
        }

        // Deliberately supply reciprocal apertures even at identity boundaries.
        // The decoder/domain must still seal incompatible edges.
        uint8 Links(int32 Q, bool bEnabled) const
        {
            if (!Group(Q)) return 0;
            const FIntPoint P=Position(Q);
            const int32 Step[]={-1,1,-10,10};
            const bool Inside[]={P.X>0,P.X<9,P.Y>0,P.Y+1<10/Planes};
            uint8 Bits=0;
            for (int32 D=0; D<4; ++D)
            {
                const int32 N=Q+Step[D];
                if (Inside[D] && Group(Q)==Group(N) && (!bEnabled || Preset(Q)==Preset(N)))
                    Bits |= uint8((Plane(Q)+1) << (D*2));
            }
            return Bits;
        }
    };

    struct FPacket
    {
        FBytes Counts, Tail;
        int32 RecordsAt;

        explicit FPacket(const FCase& C)
        {
            for (int32 L=0; L<6; ++L) Counts.Put32(L==Layer ? 4*Quads : 0);
            for (int32 I=0; I<C.Visible; ++I)
            {
                const int32 Id=(I+C.Visible-C.Rotation)%C.Visible;
                const std::string Name=C.Name(Id);
                Tail.Add(uint8(Name.size()));
                Tail.Append(reinterpret_cast<const uint8*>(Name.data()),int32(Name.size()));
                if (C.bCaptured && Id==0)
                {
                    // enhanced=false in FluidProfileConfig: captured, neutral, no custom settings.
                    Tail.Put32(0x01ffffffu);
                    Tail.Add(255);
                }
                else
                {
                    Tail.Put32(0x82ac7020u);
                    Tail.Add(128);
                    Tail.Put16(0x5010);
                }
            }
            RecordsAt=Tail.Num();
            const bool bDense=C.Visible>1;
            if (bDense)
            {
                for (int32 Q=0; Q<Quads; ++Q)
                {
                    const int32 Id=C.Id(Q);
                    Tail.Put16(Id==INDEX_NONE ? 0 : ((C.Slot(Id)+1)<<3) | NativeLayer);
                }
            }
            else
            {
                Tail.Add(Layer);
                Tail.Add(NativeLayer);
                Tail.Put16(0);
                Tail.Put32(0);
                Tail.Put32(Quads);
            }
            Tail.Put16(2);
            Tail.Put16(C.Visible);
            Tail.Put32(bDense ? Marker|Quads : 1u);
            Tail.Put32(0);
            Tail.Put32(Tail.Num()+4);
        }
        bool Parse(FTable& Table, bool bBuild, bool bAppearance=true, uint8 Materials=2) const
        {
            return Table.Parse(Tail.GetData(),Tail.Num(),Counts.GetData(),bBuild,bAppearance,Materials);
        }
    };

    bool DecodeColumns(const FCase& C, uint64 Token, FChunk& Out)
    {
        const int32 Columns=Quads/C.Planes;
        TArray<uint32> Cells;
        Cells.Init(1u<<26,256);
        FBytes Body;
        int32 Count=0;
        for (int32 Q=0; Q<Columns; ++Q) Count+=C.Group(Q)!=0;
        Body.Put16(2);
        Body.Put16(Count);
        for (int32 Q=0; Q<Columns; ++Q)
        {
            if (!C.Group(Q)) continue;
            const FIntPoint P=C.Position(Q);
            const int32 I=P.X+16*P.Y;
            Cells[I]=Wet|C.Height(Q);
            Body.Add(uint8(I));
            Body.Add(C.Planes==2 ? 31 : 15);
            Body.Put16(C.Group(Q));
            if (C.Planes==2)
            {
                Body.Put32(Wet|C.Height(Q+Columns));
                Body.Put16(C.Group(Q+Columns));
                Body.Add(15);
                Body.Add(0);
            }
        }
        Body.Put64(1);
        Body.Put64(Token);
        return Out.Decode({Body.GetData()},Body.Num(),Cells,16,true);
    }

    struct FMeasure
    {
        int32 Entries=0, Responses=0, WaterSlots=0, Links=0, Rejected=0;
        uint64 TableCapacity=0, SnapshotBytes=0, FaceBytes=0, DomainBytes=0, FieldBytes=0;
    };

    // DecodeSection and RefreshFlowFaces are private to the viewer. Supply
    // already quantized face geometry at their output boundary. Only use
    // the production parser's classification to choose the response.
    bool DecodeFaces(const FCase& C, const FPacket& Packet, TArray<FFlowFace>& Batch, FMeasure& M)
    {
        FTable Gate, Table;
        if (!Packet.Parse(Gate,false) || !Gate.Profiles.empty() || !Packet.Parse(Table,true)) return false;
        M.Entries=int32(Table.Profiles.size());
        M.TableCapacity=Table.Profiles.capacity()*sizeof(FProfile);
        if (M.Entries!=C.Visible || Table.Dense!=(C.Visible>1)) return false;
        for (int32 Q=0; Q<Quads; ++Q)
        {
            uint8 Native=Layer;
            const auto* P=Table.Find(Layer,Q,Native);
            const int32 Id=C.Id(Q);
            if (Id==INDEX_NONE)
            {
                if (P || Native!=Layer) return false;
            }
            else
            {
                if (P!=&Table.Profiles[C.Slot(Id)] || Native!=NativeLayer || P->WavePreset!=C.Preset(Q)) return false;
                if (C.Captured(Q))
                {
                    if (P->Family!=1 || P->Custom || P->Motion!=255 || P->Settings ||
                        P->R!=255 || P->G!=255 || P->B!=255) return false;
                    continue;
                }
                if (P->Family!=2 || !P->Custom || P->Motion!=128 || P->Settings!=0x5010 ||
                    P->R!=0xac || P->G!=0x70 || P->B!=0x20) return false;
            }
            const FIntPoint At=C.Position(Q);
            FFlowFace Face{};
            Face.Local=uint16(At.X | (At.Y<<4) | (C.Height(Q)<<8));
            Face.WavePreset=P ? P->WavePreset : 0;
            for (auto& Corner:Face.Corners) Corner=C.Proxy(Q) ? 64 : 56;
            if (!C.Proxy(Q))
            {
                Face.Flags=4;
                Face.DX=127;
                Face.Strength=P ? 120 : 240;
            }
            Batch.Add(Face);
        }
        return true;
    }

    bool CheckSurfaces(const FCase& C, const FTopology& Grid, bool bEnabled)
    {
        for (int32 Q=0; Q<Quads; ++Q)
        {
            const FIntPoint P=C.Position(Q);
            const FSurface S=Grid.Get(P,C.Plane(Q));
            if (S.Group!=C.Group(Q) || S.WavePreset!=(bEnabled ? C.Preset(Q) : 0) ||
                Grid.AcceptsWaves(S)!=(C.Group(Q)==FTopology::WaterGroup || (bEnabled && C.Preset(Q))) ||
                Grid.Edges(P,S)!=C.Links(Q,bEnabled)) return false;
            if (S.Group && S.Height64()!=C.Height(Q)*64+56) return false;
        }
        return true;
    }

    bool CheckFlow(const FCase& C, FTopology& Grid, FMeasure& M)
    {
        FVelocityDomain Domain;
        auto& Field=Grid.Flow;
        Grid.BuildDomain(Origin,Domain,Field);
        M.WaterSlots=Domain.Slots.Num();
        M.Rejected=Domain.Rejected;
        const int32 Water=C.bMixed ? 50 : (C.bForeign ? 0 : Quads);
        if (M.WaterSlots!=Water || int32(Domain.Solver.C.size())!=Water ||
            M.Rejected!=Grid.Faces.FindChecked(Section).Num()-Water) return false;
        M.DomainBytes=Domain.Solver.C.capacity()*sizeof(FlowModels::Cell)+Domain.Slots.GetAllocatedSize()+
            Domain.Levels.GetAllocatedSize()+Domain.Slopes.GetAllocatedSize()+Domain.Revisions.GetAllocatedSize();
        Domain.Solver.Init();
        Domain.Solver.Baseline();
        Domain.Pack(Field);
        if (Field.Packed.Num()!=2*96*96 || Field.Connectivity.Num()!=2*96*96 ||
            Field.Active.Num()!=Water) return false;
        M.FieldBytes=Field.Packed.GetAllocatedSize()+Field.Connectivity.GetAllocatedSize()+Field.Active.GetAllocatedSize();
        for (int32 Q=0; Q<Quads; ++Q)
        {
            const FIntPoint P=C.Position(Q);
            const auto S=Grid.Get(P,C.Plane(Q));
            M.Responses+=S.WavePreset!=0;
            const bool bWater=C.Group(Q)==FTopology::WaterGroup;
            FVelocitySample Sample;
            const int32 H=C.Height(Q)*64+(C.Proxy(Q) ? 64 : 56);
            const FIntPoint Local=P-Field.Origin;
            const int32 Slot=Local.X+Local.Y*FVelocityField::Width+C.Plane(Q)*FVelocityField::Page;
            if (!Field.Connectivity.IsValidIndex(Slot) || (!bWater && Field.Connectivity[Slot]!=0)) return false;
            if (Field.Sample(P,C.Plane(Q),H,FVector2D(.5,.5),Sample)!=bWater) return false;
            if (bWater)
            {
                if (Sample.Targets!=C.Links(Q,true) || !(Sample.Velocity.X>0)) return false;
                for (int32 D=0; D<4; ++D) M.Links+=((Sample.Targets>>(2*D))&3)!=0;
            }
            FVector2D V;
            const FVector At(P.X+.5,H/64.,P.Y+.5);
            if (Grid.Velocity(At,FTopology::WaterGroup,V)!=bWater || Grid.Velocity(At,2,V) || Grid.Velocity(At,3,V)) return false;
        }
        return M.Links==(C.bMixed ? 170 : C.bForeign ? 0 : C.Planes==1 ? 360 : 340);
    }

    bool Publish(FAutomationTestBase& Test, const FString& Label, const FCase& C,
                 FTopology& Grid, uint16 Serial, FMeasure& M)
    {
        auto Require=[&](bool Result,const TCHAR* Reason)
        {
            return Test.TestTrue(Label+TEXT(" ")+Reason,Result);
        };
        const uint64 Token=0x1234000000000000ull+Serial;
        FChunk Snapshot;
        TArray<FFlowFace> Batch;
        if (!Require(DecodeFaces(C,FPacket(C),Batch,M),TEXT("table identity, family and response")) ||
            !Require(DecodeColumns(C,Token,Snapshot),TEXT("linked columns"))) return false;
        // The packet and its FTable have been destroyed before publication.
        Grid.bLinked=true;
        Grid.ProfileMode=1;
        Grid.ProfileArea=Area;
        const FChunk* Old=Grid.Chunks.Find(Chunk);
        Snapshot.MatchHistory(Old,Serial);
        if (C.bMixed && Old)
        {
            if (!Require(Snapshot.Top.Num()==256 && Old->Top.Num()==256,TEXT("reload column count"))) return false;
            if (!Require(Snapshot.Top[1].History==Old->Top[1].History &&
                         Snapshot.Top[5].History==Old->Top[5].History &&
                         Snapshot.Top[0].History==(C.bCaptured ? 0 : (Old->Top[0].Group ? Old->Top[0].History : Serial)),
                         TEXT("per-ID history at the same coordinate"))) return false;
        }
        Grid.Chunks.Add(Chunk,MoveTemp(Snapshot));
        if (C.bMixed && Serial>1)
        {
            Grid.MatchProfiles(Chunk);
            FVector2D V;
            if (!Require(!Grid.Get({1,0},0).Group && !Grid.Get({5,0},0).Group &&
                         !Grid.Velocity(FVector(5.5,12.875,.5),FTopology::WaterGroup,V),
                         TEXT("previous mesh and velocity unavailable during token skew"))) return false;
        }
        Grid.Faces.Add(Section,MoveTemp(Batch));
        Grid.Committed.Add(Section,Token);
        Grid.MatchProfiles(Chunk);
        if (!Require(CheckSurfaces(C,Grid,true),TEXT("groups, heights, wave selection and reciprocal links")) ||
            !Require(CheckFlow(C,Grid,M),TEXT("water-only solver, page allocation, links and samples"))) return false;
        const auto& Committed=Grid.Chunks.FindChecked(Chunk);
        M.SnapshotBytes=Committed.Top.GetAllocatedSize()+Committed.Lower.GetAllocatedSize()+Committed.Tokens.GetAllocatedSize();
        M.FaceBytes=Grid.Faces.FindChecked(Section).GetAllocatedSize();
        if (!Require(Committed.Top.Num()==256 && Committed.Lower.Num()==(C.Planes-1)*256 &&
                     M.Responses==(C.bMixed ? (C.bCaptured ? 10 : 20) : 0),TEXT("plane and response counts"))) return false;
        if (C.bMixed)
        {
            // A window move or feature switch must invalidate even cached annotations.
            Grid.ProfileArea=FIntRect(32,32,128,128);
            if (!Require(CheckSurfaces(C,Grid,false),TEXT("outside profile window"))) return false;
            Grid.ProfileArea=Area;
            Grid.ProfileMode=0;
            if (!Require(CheckSurfaces(C,Grid,false),TEXT("profile waves disabled"))) return false;
            Grid.ProfileMode=1;
        }
        Test.AddInfo(FString::Printf(
            TEXT("ProfileScale %s entries=%d tableCapacityB=%llu snapshotB=%llu faceB=%llu domainB=%llu fieldB=%llu ")
            TEXT("top=%d lower=%d presets=%d waterSlots=%d directedLinks=%d rejected=%d packed=%d connectivity=%d active=%d"),
            *Label,M.Entries,M.TableCapacity,M.SnapshotBytes,M.FaceBytes,M.DomainBytes,M.FieldBytes,
            Committed.Top.Num(),Committed.Lower.Num(),M.Responses,M.WaterSlots,M.Links,M.Rejected,
            Grid.Flow.Packed.Num(),Grid.Flow.Connectivity.Num(),Grid.Flow.Active.Num()));
        return true;
    }

    bool SameField(const FVelocityField& A,const FVelocityField& B)
    {
        return A.Origin==B.Origin && A.Active==B.Active && A.Connectivity==B.Connectivity &&
            A.Packed.Num()==B.Packed.Num() &&
            FMemory::Memcmp(A.Packed.GetData(),B.Packed.GetData(),A.Packed.Num()*sizeof(FVector4f))==0;
    }

    bool Run(FAutomationTestBase& Test)
    {
        for (int32 N:{1,100})
        {
            FPacket Packet(FCase{N,1});
            for (bool bBuild:{false,true})
            {
                FTable Gate,Materials;
                if (!Test.TestFalse(TEXT("v2 without appearance negotiation"),Packet.Parse(Gate,bBuild,false)) ||
                    !Test.TestFalse(TEXT("dielectric material unavailable"),Packet.Parse(Materials,bBuild,true,4))) return false;
                FPacket Bad=Packet;
                // Sparse ordinal == entries; dense ordinal == entries+1.
                const int32 At=Bad.RecordsAt+(N==1 ? 2 : 0);
                const int32 Invalid=N==1 ? 1 : ((N+1)<<3)|NativeLayer;
                Bad.Tail[At]=uint8(Invalid>>8);
                Bad.Tail[At+1]=uint8(Invalid);
                FTable Bounds;
                if (!Test.TestFalse(TEXT("out-of-directory reference"),Bad.Parse(Bounds,bBuild))) return false;
                Bad=Packet;
                Bad.Tail[1]='X'; // invalid namespace, unlike a valid but unknown registry ID
                FTable Name;
                if (!Test.TestFalse(TEXT("invalid registry syntax"),Bad.Parse(Name,bBuild))) return false;
            }
        }
        for (bool bForeign:{false,true})
        for (int32 Planes:{1,2})
        {
            FVelocityField Reference;
            FMeasure First;
            struct FInput { int32 Registered, Visible; };
            const FInput Cases[]={{1,1},{10,1},{10,10},{100,1},{100,100}};
            for (const auto& [Registered,Visible]:Cases)
            {
                const FString Label=FString::Printf(TEXT("inputRegistered=%d visible=%d planes=%d foreign=%d"),
                    Registered,Visible,Planes,int32(bForeign));
                FTopology Grid;
                FMeasure M;
                if (!Publish(Test,Label,{Visible,Planes,0,false,false,bForeign},Grid,1,M)) return false;
                if (Registered==1)
                {
                    First=M;
                    Reference=MoveTemp(Grid.Flow);
                    continue;
                }
                if (!Test.TestTrue(Label+TEXT(" unchanged fixed-domain buffers"),
                    M.SnapshotBytes==First.SnapshotBytes && M.FaceBytes==First.FaceBytes &&
                    M.DomainBytes==First.DomainBytes && M.FieldBytes==First.FieldBytes &&
                    (Visible!=1 || M.TableCapacity==First.TableCapacity) &&
                    SameField(Reference,Grid.Flow))) return false;
            }
        }

        FTopology Grid;
        FVelocityField Native;
        FMeasure Base;
        for (uint16 I=0; I<=20; ++I)
        {
            const bool bOff=(I%4)==2;
            const FString Label=FString::Printf(TEXT("reload=%d rotation=%d captured=%d"),int32(I),I%5,int32(bOff));
            FMeasure M;
            if (!Publish(Test,Label,{5,1,I%5,true,bOff},Grid,I+1,M)) return false;
            if (!I)
            {
                Native=Grid.Flow;
                Base=M;
            }
            else if (!Test.TestTrue(Label+TEXT(" native water and resident arrays stable"),
                SameField(Native,Grid.Flow) && M.SnapshotBytes==Base.SnapshotBytes && M.FieldBytes==Base.FieldBytes &&
                M.DomainBytes==Base.DomainBytes && M.TableCapacity==Base.TableCapacity &&
                (bOff || M.FaceBytes==Base.FaceBytes))) return false;
        }
        // A dry cleanup message carries no linked extension or profile directory.
        TArray<uint32> Dry;
        Dry.Init(1u<<26,256);
        FChunk Empty;
        if (!Test.TestTrue(TEXT("dry cleanup carries no retained planes"),
                           Empty.Decode({nullptr},0,Dry,16,true) && Empty.Top.IsEmpty() &&
                           Empty.Lower.IsEmpty() && Empty.Tokens.IsEmpty())) return false;
        Grid.Chunks.Remove(Chunk);
        Grid.Faces.Remove(Section);
        Grid.Flow.Reset();
        FVector2D V;
        return Test.TestTrue(TEXT("explicit consumer release revoked both wave and flow lookups"),
            !Grid.AcceptsWaves(Grid.Get({1,0},0)) && !Grid.Velocity(FVector(5.5,12.875,.5),1,V) &&
            !Grid.Flow.Packed.GetAllocatedSize() && !Grid.Flow.Active.GetAllocatedSize() &&
            !Grid.Flow.Connectivity.GetAllocatedSize());
    }
}

bool FBridgeFluidProfileScaleTest::RunTest(const FString&)
{
    return BridgeProfileScale::Run(*this);
}

#endif // WITH_DEV_AUTOMATION_TESTS
