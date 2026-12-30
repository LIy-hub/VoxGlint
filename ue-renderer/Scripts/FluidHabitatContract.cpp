#include "../Source/MinecraftUEViewer/Private/BridgeFluidHabitatModel.h"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <vector>

using namespace BridgeHabitat;
static FSite Wet(Word Data, int Level = 4, int Layers = 1)
{
    return {{Data | Valid | Free,1,FWaterAdapter::Group},Level*64+56,Layers-.125f,2,15,{56,56,56,56}};
}
static void Wire(const char* Path)
{
    std::ifstream File(Path,std::ios::binary);
    std::vector<std::uint8_t> Data((std::istreambuf_iterator<char>(File)), {});
    assert(Data.size() >= 5 && Data[4] == 63);
    auto P = Data.data()+5;
    const int Size = int(Data.size())-5;
    FTile Tile;
    int Bytes = 0;
    for (int I = 0; I < Size; ++I) assert(!Tile.Decode(P,I,Bytes));
    assert(Tile.Decode(P,Size,Bytes));
    for (int I=0; I < 512; ++I)
        assert(Tile.Data[I] == (I > 0 && I < 240 ? (Free|Valid|Sand) : I == 320 ? (Cover|Valid) : 0));
    auto* R = P+6+Bytes;
    for (const int I : {0,2,4,8})
    {
        auto Saved = R[I];
        R[I] = I == 8 ? 0 : 255;
        assert(!Tile.Decode(P,Size,Bytes));
        R[I] = Saved;
    }
    auto Saved = R[11];
    R[11] = 0;
    assert(!Tile.Decode(P,Size,Bytes)); // zero-length range
    R[11] = Saved;
    std::printf("wire bytes=%d truncated_rejected=%d invalid_ranges=5\n",Size,Size);
}
int main(int Argc, char** Argv)
{
    assert(Argc == 2);
    Wire(Argv[1]);
    auto Holder = std::make_unique<FModel>();
    auto& M = *Holder;
    FWeather W;
    W.WX = 1;
    bool Wall = true;
    auto Channel = [&](int X, int Z, int L)
    {
        if (Z != 0 || X < -6 || X > 10) return FSite{};
        if (L == 0 && X < 0) return Wet(Sky|Cold,8);
        if (L == 1 && X >= 0) return FSite{};
        if (X == -2) return Wet(Sky|Sand|8u);
        auto C = Wet(Sky|Sand);
        if (Wall && X == 2) C.Open &= ~1;
        return C;
    };
    M.Rebuild(7,-20,-20,Channel);
    auto At = [&](int X) {return M.Find(X,0,4);};
    auto Cell = [&](int X)->FCell& {return M.Grid[At(X)];};
    assert(Cell(-2).Ice == 1 && Cell(0).Ice == .75f && Cell(2).Ice == 0 && Cell(1).To[1] == -1);
    assert(M.Grid[M.Find(-2,0,8)].Ice == 0);
    M.UpdateWind(1,0);
    const float West=Cell(1).Fetch;
    M.UpdateWind(-1,0);
    const float East=Cell(1).Fetch;
    M.UpdateWind(0,0);
    const float CalmFetch=Cell(1).Fetch;
    assert(West>CalmFetch && CalmFetch>East && std::abs(East-1.f/12)<.00001f);
    std::printf("E01 west=%.4f east=%.4f calm=%.4f\n",West,East,CalmFetch);
    assert(!M.Fits(At(1),1.95,.5,.09f));
    FFloat F;
    F.At = At(-1); F.X = -.2; F.Z = .5; F.Radius = .11f; F.Life = 20; F.Kind = EKind::Ice;
    M.Floats[M.FloatCount++] = F;
    for (int X = -6; X <= 10; ++X) Cell(X).VX = 4;
    M.Hulls[0] = {-.2,.4,At(-1),.7f,1,0};
    M.HullCount = 1;
    for (int I=0; I < 120; ++I) M.Advance(1.f/60,W,0,0);
    assert(M.Floats[0].At == At(1) && M.Floats[0].X < 1.89 && M.Counts.Pushed > 0 && M.Counts.Blocked > 0);
    std::printf("E01 ice=%.3f blocked=%d hull=%d endX=%.4f\n",Cell(0).Ice,M.Counts.Blocked,M.Counts.Pushed,M.Floats[0].X);
    W.bDebris = false;
    Cell(0).Source = Valid|Free|Rock;
    assert(!M.Inject(At(0),1.2f,1));
    Cell(0).Source = Valid|Free|Sand;
    Cell(0).Depth = 4;
    assert(!M.Inject(At(0),5,1));
    Cell(0).Depth = .875f;
    assert(!M.Inject(At(0),.4f,1) && M.Inject(At(0),1,1));
    for (int I=0; I < 30; ++I) M.Advance(1.f/60,W,0,0);
    assert(Cell(1).Silt > 0 && Cell(2).Silt == 0 && M.Grid[M.Find(-1,0,8)].Silt == 0);
    std::printf("E02 sand=%.6f downstream=%.6f wall=%.6f\n",Cell(0).Silt,Cell(1).Silt,Cell(2).Silt);
    Wall = false;
    M.Rebuild(7,-24,-24,Channel);
    assert(Cell(1).Silt > 0 && Cell(1).To[1] == At(2));
    M.Advance(.1f,W,0,0);
    assert(Cell(2).Silt > 0);
    for (int I=0; I < 300; ++I) M.Advance(.1f,W,0,0);
    assert(!M.bHasSilt);

    M.Rebuild(9,-16,-16,[](int X,int Z,int L)
    {
        if (L || Z || X<0 || X>5) return FSite{};
        constexpr Word Beds[6]={Sand,Rock,Coral,Mud,Gravel,Sand};
        return Wet(Sky | Beds[X],4,X==5 ? 8 : 1);
    });
    assert(Cell(0).Optic < 0 && Cell(1).Optic == 0 && Cell(2).Optic < 0 && Cell(3).Optic > 0);
    assert(Cell(4).Optic==0 && Cell(5).Optic==0);
    assert(!M.Inject(At(4),1,1) && M.Inject(At(3),1,1));
    W.bSilt=false;
    M.Advance(0,W,0,0);
    assert(!M.bHasSilt && Cell(3).Silt==0);
    W.bSilt=true;
    std::printf("E02 sand_optic=%.4f mud_optic=%.4f deep_sand=%.4f\n",Cell(0).Optic,Cell(3).Optic,Cell(5).Optic);
    {
        FWeather Still;
        FFloat Left;
        Left.At=Left.FlowAt=At(3);
        Left.X=3.3; Left.Z=.5; Left.FlowX=-.5f; Left.Radius=.02f;
        FFloat Right=Left;
        Right.X=3.7; Right.FlowX=.75f;
        Cell(3).VX=.25f;
        M.Drift(Right,Still,.02f);
        M.Drift(Left,Still,.02f);
        assert(Left.VX<0 && Right.VX>0 && Cell(3).VX==.25f);
        Left.FlowAt=At(2);
        Left.VX=0;
        M.Drift(Left,Still,.02f);
        assert(Left.VX>0);
    }
    auto Bend = [](int X,int Z,int L)
    {
        bool inside = (X>=-4 && X<=0 && Z==0) || (X==0 && Z>=0 && Z<=2) || (Z==2 && X>=0 && X<6);
        return inside && !L ? Wet(Sand) : FSite{};
    };
    auto Follow = [&](int Hz)
    {
        M.Rebuild(11,-20,-20,Bend);
        for (int N=0; N<M.WetCount; ++N)
        {
            int I=M.Wet[N];
            bool Turn=M.X(I)==0 && M.Z(I)<2;
            M.Grid[I].VX=Turn ? 0 : 1.f;
            M.Grid[I].VZ=Turn ? 1.f : 0;
        }
        FFloat Marker;
        Marker.X=-3.5; Marker.Z=.5; Marker.At=At(-4);
        Marker.Kind=EKind::Leaf; Marker.Radius=.047f; Marker.Life=19.f;
        M.FloatCount=1;
        M.Floats[0]=Marker;
        FWeather Calm;
        for (int I=0; I<9*Hz; ++I)
        {
            M.Advance(1.f/Hz,Calm,0,0);
            const auto& P=M.Floats[0];
            assert(M.FloatCount==1 && M.Fits(P.At,P.X,P.Z,P.Radius) && M.Grid[P.At].Active());
        }
        const auto& P=M.Floats[0];
        assert(P.X>3 && P.Z>2 && P.Z<3);
        return P.X;
    };
    double X30=Follow(30), X120=Follow(120);
    assert(std::abs(X30-X120)<.12);
    std::printf("E03 bend_30hz=%.5f bend_120hz=%.5f\n",X30,X120);

    auto Forest = [](int X, int Z, int L)
    {
        if (L || Z < 0 || Z > 2 || X < -8 || X >= 8 || (X == 0 && Z == 1)) return FSite{};
        return Wet(Sky | (2u<<11));
    };
    M.Rebuild(8,-24,-24,Forest);
    W.bDebris = true; W.Precipitation = .8f;
    for (int I=0; I < 300; ++I) M.Advance(.02f,W,0,0);
    assert(M.FloatCount > 0 && M.Floats[0].Kind == EKind::Petal);
    auto Petal = M.Floats[0];
    assert(!M.Fits(At(-1),-.04,.97,.10f));
    M.Rebuild(8,-16,-16,Forest);
    M.Advance(0.f,W,1,0);
    assert(M.Floats[0].Seed == Petal.Seed && M.Floats[0].Age == Petal.Age && M.Floats[0].X == Petal.X);
    int Born = M.Counts.Born;
    M.Rebuild(8,-16,-16,[](int,int,int L){return L ? FSite{} : Wet(Cold);});
    for (int I=0; I < 200; ++I) M.Advance(.1f,W,0,0);
    assert(M.FloatCount == 0 && M.Counts.Born == Born);
    std::printf("E03 petal=%u age=%.3f roof_new=0\n",Petal.Seed,Petal.Age);
    M.Rebuild(9,-16,-16,[](int X,int,int L)
    {
        if (L) return Wet(Mud,2);
        return X == 0 ? FSite{{Cover|Valid,1,FWaterAdapter::Group}} : Wet(Cold|Sky);
    });
    assert(M.Find(0,0,4) < 0 && M.SourceCount == 0 && M.Grid[M.Find(1,0,2)].Optic > 0 && Cell(1).Ice == 0);
    std::printf("E04 covered=inactive cold_sources=%d\n",M.SourceCount);
    M.Rebuild(10,-16,-16,[](int,int,int L){return L ? FSite{} : Wet(Sky | Snow);});
    W.Precipitation = 1;
    for (int I = 0; I < 100; ++I) M.Advance(.1f,W,0,0);
    assert(M.FloatCount > 0 && M.FloatCount <= W.Limit && M.Floats[0].Kind == EKind::Snowflake);
    std::printf("E05 snow_count=%d\n",M.FloatCount);
    W.bDebris = false;
    M.Advance(0,W,0,0);
    assert(!M.FloatCount);
    W.bDebris = true;
    for (int I = 0; I < 10; ++I) M.Advance(.1f,W,0,0);
    assert(M.FloatCount);
    W.Precipitation = 0;
    for (int I = 0; I < 10; ++I) M.Advance(.1f,W,0,0);
    assert(M.FloatCount == 0);
    for (int I = 0; I < 20; ++I)
    {
        M.Rebuild(Word(11 + I),-16,-16,Forest);
        for (int N=0; N<20; ++N) M.Advance(.1f,W,0,0);
        M.Rebuild(Word(11 + I),-16,-16,[](int,int,int){return FSite{};});
        assert(M.FloatCount == 0 && M.WetCount == 0 && !M.bHasSilt);
    }
    FSite Domain = Wet(Sky|Sand);
    auto Patch = [&](int X,int Z,int Layer)
    {
        return X==0 && Z==0 && !Layer ? Domain : FSite{};
    };
    M.Rebuild(31,-16,-16,Patch);
    assert(Domain.Current(1) && !Domain.Current(2) && M.Inject(At(0),1,1));
    F.At=At(0); F.X=.5; F.Z=.5;
    M.Floats[M.FloatCount++]=F;
    Domain.Group=8;
    M.Rebuild(31,-16,-16,Patch);
    assert(M.WetCount == 0 && M.FloatCount == 0 && !M.bHasSilt && !M.Inject(At(0),1,1));
    Domain.Group=FWaterAdapter::Group;
    Domain.Token=0;
    M.Rebuild(31,-16,-16,Patch);
    assert(M.WetCount == 0 && !Domain.Current(0));
    Domain.Token=2;
    M.Rebuild(31,-16,-16,Patch);
    assert(M.WetCount==1 && M.FloatCount==0 && !M.bHasSilt);
    M.Floats[M.FloatCount++]=F;
    assert(M.Inject(At(0),1,1));
    // Both transitions happen between ticks: same group, height, bed and
    // section token on either side, but the intervening water lease expired.
    M.Rebuild(31,-16,-16,Patch);
    assert(M.FloatCount==1 && M.bHasSilt);
    ++Domain.History;
    M.Rebuild(31,-16,-16,Patch);
    assert(M.WetCount==1 && M.FloatCount==0 && !M.bHasSilt);
    M.Floats[M.FloatCount++]=F;
    assert(M.Inject(At(0),1,1));
    ++Domain.Token;
    M.Rebuild(31,-16,-16,Patch);
    assert(M.WetCount==1 && M.FloatCount==0 && !M.bHasSilt);
    assert(FWaterAdapter::CurrentContact(7,1,0,7,0,0,0)); // player
    assert(FWaterAdapter::CurrentContact(7,1,1,7,1,0,7)); // fall to a lower surface
    assert(!FWaterAdapter::CurrentContact(7,1,1,7,2,0,7)); // another medium at the same spot
    assert(!FWaterAdapter::CurrentContact(7,1,1,7,1,0,6));
    assert(!FWaterAdapter::CurrentContact(7,1,1,6,1,0,7));
    assert(!FWaterAdapter::CurrentContact(0,1,0,0,1,0,0));
    assert(!FWaterAdapter::CurrentContact(7,1,0,7,1,2,7));
    assert(!FWaterAdapter::Requested(true,2,0,false,false,false,false));
    assert(!FWaterAdapter::Requested(false,4,1,true,true,true,true));
    assert(!FWaterAdapter::Requested(true,0,1,true,true,true,true));
    assert(!FWaterAdapter::Requested(true,1,0,false,false,true,true));
    assert(FWaterAdapter::Requested(true,2,0,false,false,true,false));
    std::printf("domain same_xy_group_swap=pass stale_revision=pass no_consumer_gate=pass\n");
    std::printf("E06 reset_cycles=20 cpu_model_bytes=%zu pass\n",sizeof(FModel));
}
