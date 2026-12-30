#pragma once

#if !UE_BUILD_SHIPPING
#include "BridgeFluidFrame.h"
#include "BridgeFluidHabitatModel.h"
#include "BridgeFluidTopology.h"

// Read-only audit of the 1.20.1 motion fixture. No synthetic impulses or time overrides.
// This is opt-in under -BridgeHabitatAudit plus habitat-mode.txt = motion / motion-off.
namespace BridgeHabitat
{
struct FMotionProbe
{
    bool bEnabled = false;
    uint32 Sequence = 0;
    int32 PlayerKicks = 0, HullSamples = 0, Pushes = 0;
    double HullMin = 100, HullMax = -100;

    static bool Inside(double X, double Z) { return X >= -8 && X < 8 && Z >= -2 && Z < 5; }

    void ObserveHulls(const FModel& M, int32 PushDelta)
    {
        for (int32 N=0; N<M.HullCount; ++N)
        {
            const FHull& Hull=M.Hulls[N];
            if (!Inside(Hull.X,Hull.Z) || Hull.VX < .3f) continue;
            ++HullSamples;
            HullMin=FMath::Min(HullMin,Hull.X);
            HullMax=FMath::Max(HullMax,Hull.X);
            // Count actual side responses, not just the presence of a boat.
            if (M.HullCount==1) Pushes+=PushDelta;
        }
    }

    void Snapshot(const BridgeFluid::FFrame& Frame, const FModel* M, int32 Mode)
    {
        if (!bEnabled || !Frame.Topology) return;
        ++Sequence;
        const auto& T=*Frame.Topology;
        const auto West=T.Get({-1,1},0), East=T.Get({0,1},0);
        int32 Water=0, Other=0, Active=0, Canopy=0, RainSites=0, Moving=0, Sampled=0, Tracks=0;
        float Silt=0, Peak=0;
        double WestFlow=0, EastFlow=0;
        for (int32 Z=-2; Z<=4; ++Z)
        for (int32 X=-8; X<=7; ++X)
        {
            const auto Surface=T.Get({X,Z},0);
            const bool IsWater=FWaterAdapter::Accept(Surface.Group);
            Water+=IsWater;
            Other+=Surface.Group && !IsWater;
            const int32 I=M ? M->Address(X,Z,0) : -1;
            if (I<0 || !M->Grid[I].Active()) continue;
            const auto& C=M->Grid[I];
            ++Active;
            Canopy+=C.Plant()==2;
            RainSites+=(C.Source & Rain)!=0;
            Silt+=C.Silt;
            Peak=FMath::Max(Peak,C.Silt);
            FVector2D Velocity;
            if (Frame.Velocity && Frame.Velocity(FVector(X+.5,Frame.MinY+C.H64/64.,Z+.5),C.Group,Velocity))
            {
                ++Sampled;
                Moving+=Velocity.SizeSquared()>.0009;
                if (Z==1 && X==-1) WestFlow=Velocity.X;
                if (Z==1 && X==0) EastFlow=Velocity.X;
            }
        }
        if (M)
        for (int32 N=0; N<M->FloatCount; ++N)
        {
            const auto& F=M->Floats[N];
            if (!Inside(F.X,F.Z) || F.At>=Plane) continue;
            const auto& C=M->Grid[F.At];
            if (C.Level()+Frame.MinY!=151) continue;
            const int32 X=M->X(F.At), Z=M->Z(F.At);
            const auto Surface=T.Get({X,Z},0);
            const double Y=Frame.MinY+C.Height(float(F.X-X),float(F.Z-Z));
            FVector2D V=FVector2D::ZeroVector;
            const bool SampledHere=Frame.Velocity && Frame.Velocity(FVector(F.X,Y,F.Z),C.Group,V);
            UE_LOG(LogTemp,Display,TEXT("HabitatMotionPoint seq=%u seed=%u kind=%d pushes=%d group=%d history=%d token=%llu x=%.6f z=%.6f age=%.5f vx=%.5f vz=%.5f read=%d flowx=%.5f flowz=%.5f"),
                Sequence,F.Seed,int32(F.Kind),F.AuditPushes,int32(Surface.Group),int32(Surface.History),C.Token,F.X,F.Z,
                F.Age,F.VX,F.VZ,int32(SampledHere),V.X,V.Y);
            ++Tracks;
        }
        // The footer makes partial writes distinguishable from a complete empty frame.
        UE_LOG(LogTemp,Display,TEXT("HabitatMotion seq=%u scene=%u rev=%llu mode=%d time=%.5f eye=%.3f origin=%d west=%d east=%d water=%d other=%d active=%d canopy=%d rainy=%d sample=%d moving=%d westvx=%.5f eastvx=%.5f rain=%.5f wx=%.5f wz=%.5f silt=%.6f peak=%.6f kicks=%d hull=%d push=%d hullmin=%.3f hullmax=%.3f tracks=%d"),
            Sequence,Frame.Scene,Frame.Revision,Mode,Frame.Time,Frame.Eye.X,M ? M->X0 : 0,
            int32(West.History),int32(East.History),Water,Other,Active,Canopy,RainSites,Sampled,Moving,
            WestFlow,EastFlow,Frame.Rain,Frame.Wind.X,Frame.Wind.Y,Silt,Peak,PlayerKicks,HullSamples,Pushes,HullMin,HullMax,Tracks);
    }
};
}
#endif
