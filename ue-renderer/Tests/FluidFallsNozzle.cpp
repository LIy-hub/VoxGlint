#include "../Source/MinecraftUEViewer/Private/BridgeFluidFallsNozzle.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>

using namespace BridgeFluidFalls::Nozzle;

struct FChannel
{
    double Roof;
    FTarget Pool{2, 0, 0, 1, 0, 7};

    FHit operator()(FPoint A, FPoint B, double Radius) const
    {
        if (A.Y + Radius >= Roof) return {EHit::Solid,0,{}};
        if (B.Y + Radius >= Roof)
            return {EHit::Solid,(Roof-Radius-A.Y)/(B.Y-A.Y),{}};
        const double Level = Pool.Height64 / 64.0;
        if (A.Y-Radius <= Level) return {EHit::Water,0,Pool};
        if (B.Y-Radius <= Level) return {EHit::Water,(A.Y-Radius-Level)/(A.Y-B.Y),Pool};
        return {EHit::Clear,1,{}};
    }
};

int main()
{
    FPacket Packet{1,2,5,1,{0,1,0},{1,9.81,0},0.05,1,3,true,true};
    assert(Validate(Packet,1,4,1) == EStatus::Ready);
    const FParcel First{Packet,1};
    assert(std::abs(First.At(1).Y - (1+9.81*9.81/(2*Gravity))) < 1.e-12);
    const auto Pool = FirstHit(First,1,0,4,FChannel{10.0});
    const double Expected = 1.0 + std::sqrt(1.0 + 2.0*(1.0-0.05)/Gravity);
    assert(Pool.Kind == EHit::Water && std::abs(Pool.Age-Expected) < 0.0001);
    const auto Ceiling = FirstHit(First,1,0,4,FChannel{3.0});
    assert(Ceiling.Kind == EHit::Solid && Ceiling.Age < 1);
    const auto Foreign = FirstHit(First,1,0,4,FChannel{10.0,{2,0,0,2,0,7}});
    assert(Foreign.Kind == EHit::Foreign);
    const auto Overflow = FirstHit(First,1,0,4,FChannel{10.0,{2,0,0,1,2,7}});
    assert(Overflow.Kind == EHit::Unknown);
    assert(FirstHit(First,2,0,4,FChannel{3.0}).Kind == EHit::Unknown);
    assert(FirstHit(First,1,0,4,[](FPoint,FPoint,double){ return FHit{EHit::Unknown,0,{}}; }).Kind
        == EHit::Unknown);
    assert(FirstHit(First,1,0,16,[](FPoint,FPoint,double){ return FHit{EHit::Clear,1,{}}; }).Kind
        == EHit::Budget);
    ++Packet.Sequence;
    Packet.Origin.X = 4.2;
    Packet.Velocity.X = -1;
    const FParcel Second{Packet,1.01};
    assert(First.At(1).X == 1.0 && Second.At(1).X == 3.2);
    const auto Opposite = FirstHit(Second,1,0,4,FChannel{10.0});
    assert(Opposite.Kind == EHit::Water && std::abs(Opposite.Age-Pool.Age) < 1.e-12);
    FBatch Merged{1,Pool.Target,First.Birth+Pool.Age,0};
    assert(Merged.Add(1,Pool,First.Birth,1));
    assert(Merged.Add(1,Opposite,Second.Birth,1));
    assert(Merged.Strength == 1.65);
    assert(!Merged.Add(2,Opposite,Second.Birth,1));
    assert(!Merged.Add(1,Opposite,Second.Birth+0.05,1));
    FHit Other = Pool;
    ++Other.Target.Layer;
    assert(!Merged.Add(1,Other,First.Birth,1));
    Other = Pool;
    ++Other.Target.Revision;
    assert(!Merged.Add(1,Other,First.Birth,1));
    Packet.Origin.Y += 2;
    const auto High = FirstHit(FParcel{Packet,1.1},1,0,4,FChannel{10.0});
    assert(High.Kind == EHit::Water && High.Age > Pool.Age);
    assert(Validate(Packet,2,5,1.1) == EStatus::WrongScene);
    assert(Validate(Packet,1,6,1.1) == EStatus::Stale);
    assert(Validate(Packet,1,5,3.0) == EStatus::Stale);
    Packet.bRunning = false;
    assert(Validate(Packet,1,5,1.1) == EStatus::Inactive);
    Packet.bRunning = true;
    Packet.bOwnsJet = false;
    assert(Validate(Packet,1,5,1.1) == EStatus::DuplicateRenderer);
    Packet.bOwnsJet = true;
    Packet.Group = 0;
    assert(Validate(Packet,1,5,1.1) == EStatus::Invalid);
    Packet.Group = 1;
    Packet.Radius = std::numeric_limits<double>::quiet_NaN();
    assert(Validate(Packet,1,5,1.1) == EStatus::Invalid);
    std::printf("apex_y,arrival_s,analytic_s,ceiling_s,high_s,merged_strength\n");
    std::printf("%.6f,%.6f,%.6f,%.6f,%.6f,%.3f\n", First.At(1).Y,Pool.Age,Expected,
        Ceiling.Age,High.Age,Merged.Strength);
}
