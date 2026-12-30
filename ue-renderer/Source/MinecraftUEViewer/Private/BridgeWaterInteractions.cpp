#include "BridgeWaterInteractions.h"
#include "BridgeViewer.h"
#include "BridgeImpactSequence.h"
#include "BridgeFluidFalls.h"
#include "BridgeFluidFallsModel.h"
#include "BridgeFluidHabitat.h"
#include "BridgeQuality.h"
#include "BridgeVoxelLighting.h"
#include "BridgeWaterGridOwner.h"
#include "BridgeWaterSim.h"
#include "BridgeWaterParticles.h"
#include "BridgeDynamic.h"
#include "BridgeClimateSimulation.h"
#include "BridgeShmProtocol.h"
#include "HAL/PlatformTime.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"

namespace
{
    TAutoConsoleVariable<int32> CVarFluidFalls(TEXT("mc.Fluid.Falls"),0,
        TEXT("Stitch validated vertical water runs and drive their landing contacts."));
    constexpr uint32 SurfaceFlags = 3u << 26;
    constexpr uint32 OpenSky = 1u << 28;
    constexpr int32 MaxImpulses = 128;

    FIntPoint WaterBlock(const FVector& PositionMC)
    {
        return FIntPoint(FMath::FloorToInt32(PositionMC.X), FMath::FloorToInt32(PositionMC.Z));
    }

    float SurfaceY(uint32 Cell, int32 MinY)
    {
        return float(MinY + int32(Cell & 2047u)) + float((Cell >> 11) & 63u) / 64.0f;
    }

    FVector ToMinecraft(const FVector& PositionUE)
    {
        return FVector(-PositionUE.Y, PositionUE.Z, PositionUE.X) / BridgeWire::BlockSize;
    }

    FVector ToUnreal(const FVector& PositionMC)
    {
        return BridgeWire::ToUnreal(PositionMC.X, PositionMC.Y, PositionMC.Z) * BridgeWire::BlockSize;
    }
}

void FBridgeWaterInteractions::ReplaceWaterfalls(const FIntVector& Section, TArray<McTerrain::FWaterfallContact>&& Contacts)
{
    if (!Contacts.IsEmpty())
    {
        WaterfallSections.Add(Section, MoveTemp(Contacts));
        WaterfallScanIn = 0.0f;
    }
    else
    {
        DropWaterfalls(Section);
    }
}

void FBridgeWaterInteractions::DropWaterfalls(const FIntVector& Section)
{
    if (WaterfallSections.Remove(Section)) WaterfallScanIn = 0.0f;
}

void FBridgeWaterInteractions::FindWaterfallImpacts(const FVector& EyeMC, int32 Limit,
    const FBridgeWaterGridOwner& WaterGrid, int32 MinY)
{
    TArray<McTerrain::FWaterfallContact, TInlineAllocator<64>> Candidates;
    const auto SectionAt = [](const FVector& P)
    {
        return FIntVector(FMath::FloorToInt32(P.X / 16.0), FMath::FloorToInt32(P.Y / 16.0), FMath::FloorToInt32(P.Z / 16.0));
    };
    const FIntVector Min = SectionAt(EyeMC - FVector(48.0));
    const FIntVector Max = SectionAt(EyeMC + FVector(48.0));
    for (int32 Z = Min.Z; Z <= Max.Z; ++Z)
    {
        for (int32 X = Min.X; X <= Max.X; ++X)
        {
            for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
            {
                const auto* Section = WaterfallSections.Find(FIntVector(X, Y, Z));
                if (!Section) continue;
                for (const McTerrain::FWaterfallContact& Contact : *Section)
                {
                    if (FVector::DistSquared(EyeMC, Contact.PositionMC) > FMath::Square(48.0)) continue;
                    if (Contact.bPoolSurface)
                    {
                        Candidates.Add(Contact);
                        continue;
                    }
                    const FIntPoint Column = WaterBlock(Contact.PositionMC);
                    double Closest = 3.25;
                    TOptional<FVector> Pool;
                    for (int32 DZ = -1; DZ <= 1; ++DZ)
                    {
                        for (int32 DX = -1; DX <= 1; ++DX)
                        {
                            const FIntPoint Sample = Column + FIntPoint(DX, DZ);
                            const uint32 Cell = WaterGrid.RippleColumn(Sample, Contact.PositionMC.Y, MinY);
                            if ((Cell & SurfaceFlags) != SurfaceFlags) continue;
                            const double HeightDelta = SurfaceY(Cell, MinY) - Contact.PositionMC.Y;
                            if (HeightDelta < -1.85 || HeightDelta > 0.62) continue;
                            const FVector At(Sample.X + 0.5, SurfaceY(Cell, MinY), Sample.Y + 0.5);
                            const double Distance = FVector::DistSquared(Contact.PositionMC, At);
                            if (Distance >= Closest || FVector::DistSquared(EyeMC, At) > FMath::Square(48.0)) continue;
                            Pool = At;
                            Closest = Distance;
                        }
                    }
                    if (Pool.IsSet()) Candidates.Add({Pool.GetValue(), Contact.Drop, false});
                }
            }
        }
    }

    Candidates.Sort([&EyeMC](const auto& A, const auto& B)
    {
        return FVector::DistSquared(A.PositionMC, EyeMC) - (A.bPoolSurface ? 2.0 : 0.0) <
            FVector::DistSquared(B.PositionMC, EyeMC) - (B.bPoolSurface ? 2.0 : 0.0);
    });
    NearbyWaterfalls.Reset(Limit);
    for (const auto& Candidate : Candidates)
    {
        if (NearbyWaterfalls.ContainsByPredicate([&Candidate](const auto& Existing)
        {
            return FVector::DistSquared(Candidate.PositionMC, Existing.PositionMC) < FMath::Square(1.65);
        })) continue;
        NearbyWaterfalls.Add(Candidate);
        if (NearbyWaterfalls.Num() == Limit) break;
    }
}

bool ABridgeViewer::WantsFluidFalls() const
{
    static const auto* P3=IConsoleManager::Get().FindConsoleVariable(TEXT("mc.Water.P3"));
    return WaterGrid.HasLinkedFlow() && CVarFluidFalls.GetValueOnGameThread()!=0 &&
        P3 && P3->GetInt()!=0 && BridgeQuality::WaterP3Enabled(BridgeQuality::PresetTier());
}

BridgeFluid::FFrame ABridgeViewer::FluidFrame(float Dt,int32 Tier,float Rain,bool bReset)
{
    if (LastFluidInputs!=FluidInputs || LastFluidGridRevision!=WaterGrid.Revision() || bReset)
    {
        LastFluidInputs=FluidInputs;
        LastFluidGridRevision=WaterGrid.Revision();
        ++FluidRevision;
    }
    BridgeFluid::FFrame F;
    F.Topology=&WaterGrid.Topology();
    F.Voxels=VoxelLighting ? &VoxelLighting->Window : nullptr;
    F.Eye=CameraPose.Position();
    F.Wind=FVector2D(-AtmosphereBus.WindDir2D.Y,AtmosphereBus.WindDir2D.X)*AtmosphereBus.WindStrength;
    F.Scene=SceneState.Serial();
    F.Revision=FluidRevision;
    F.MinY=MinY;
    F.Tier=Tier;
    F.Time=WeatherSim.Climate.Clock();
    F.Dt=IsEnvironmentClockPaused(SceneState.Serial()) ? 0.f : Dt;
    F.Rain=Rain;
    F.Sun=FMath::Max(0.f,WeatherSim.SunDirection.Z)*(1.f-.92f*WeatherSim.Climate.Overcast());
    F.bWet=Environment && Environment->Medium==BridgeWire::ECameraMedium::Underwater;
    F.bReset=bReset;
    if (WaterGrid.HasFlowTexture() && WaterGrid.IsReady())
        F.Velocity=[this](const FVector& P,uint16 Group,FVector2D& Out){return WaterGrid.Topology().Velocity(P,Group,Out);};
    return F;
}

void FBridgeWaterInteractions::Reset()
{
    WaterfallSections.Reset();
    NearbyWaterfalls.Reset();
    WaterfallScanIn = 0.0f;
    LastWaterfallGridRevision = LastRippleGridRevision = 0;
    LastRippleCameraBlock = FIntPoint(INT32_MIN, INT32_MIN);
    LastRippleTier = 0;
    LastRippleEyeY = INT32_MIN;
    RippleLayers = 1;
    RippleProbe = {};
    bRippleHasWater = false;
    PlayerWaterMover = {};
    WaterBodies.Reset();
    EntityWaterMovers.Reset();
    RippleRainRandom.Reset();
    RainCrownRandom.Reset();
    RainRippleCarry = RainCrownCarry = RippleActivity = 0.0f;
}

bool FBridgeWaterInteractions::ReceiveBodies(BridgeWire::FReader Reader, int32 Size, uint64 DynamicCapabilities, uint32 SceneSerial)
{
    constexpr int32 HeaderBytes = 6;
    constexpr int32 BodyBytes = 37;
    if (!(DynamicCapabilities & BridgeShm::CapWaterBodies) || Size < HeaderBytes) return false;
    if (Reader.U32() != SceneSerial) return true;
    const uint16 Count = Reader.U16();
    if (Count > 128 || Size != HeaderBytes + Count * BodyBytes) return false;
    TArray<FWaterBody> Next;
    Next.Reserve(Count);
    TSet<uint32> Ids;
    for (uint16 Index = 0; Index < Count; ++Index)
    {
        FWaterBody& Body = Next.AddDefaulted_GetRef();
        Body.Id = Reader.U32();
        Body.Contact.X = Reader.Double();
        Body.Contact.Y = Reader.Double();
        Body.Contact.Z = Reader.Double();
        Body.Radius = Reader.Float();
        Body.Height = Reader.Float();
        Body.Kind = EWaterBodyKind(Reader.Byte());
        if (!FMath::IsFinite(Body.Contact.X) || !FMath::IsFinite(Body.Contact.Y) || !FMath::IsFinite(Body.Contact.Z) ||
            Body.Contact.GetAbsMax() > BridgeWire::MaxBlockCoordinate ||
            !(Body.Radius >= 0.08f && Body.Radius <= 2.0f && Body.Height > 0.0f && Body.Height <= 32.0f) ||
            Body.Kind > EWaterBodyKind::Hull || Ids.Contains(Body.Id)) return false;
        Ids.Add(Body.Id);
    }
    if (!WaterBodies.IsSet()) EntityWaterMovers.Reset();
    WaterBodies.Emplace(MoveTemp(Next));
    return true;
}

void FBridgeWaterInteractions::Update(UMaterialInstanceDynamic& Material, float DeltaSeconds, int32 Tier, float StormRain,
    int32 CameraFrames, bool bHasCamera, const FVector& CameraPositionMC, int32 MinY,
    FBridgeWaterGridOwner& WaterGrid, FBridgeWaterSim& WaterSim, FBridgeWaterParticles* WaterParticles,
    const BridgeWire::ELocalPlayerView& LocalPlayerView, const FVector& PlayerEyeOffsetMC,
    TFunctionRef<const BridgeDynamic::FSpace&()> ReadWorld, const BridgeClimate::FSimulation& Climate,
    const bool& bPrecipGridReady, TFunctionRef<bool(int32, int32, int32&, uint8&)> SamplePrecipColumn,
    const FBridgeWaterInteractionInputs& Inputs)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftShallowWaterSources);
    FBridgeRippleFrame Frame;
    const auto& FluidTopology = WaterGrid.Topology();
    const bool bEnabled = Tier >= 0 && CameraFrames > 0 && bHasCamera;
    Material.SetScalarParameterValue(TEXT("WaterFluidFalls"),bEnabled && Inputs.bFallsRequested ? 1.f : 0.f);
    const bool bImpacts=bEnabled && FluidTopology.bLinked && WaterParticles && WaterParticles->UseFluidImpacts();
    Material.SetScalarParameterValue(TEXT("WaterFluidImpacts"),bImpacts ? 1.f : 0.f);
    if (!bEnabled)
    {
        Inputs.FluidFalls.Reset();
        PlayerWaterMover = {};
        EntityWaterMovers.Reset();
        RippleActivity = RainRippleCarry = RainCrownCarry = 0.0f;
        if (WaterParticles) WaterParticles->TickSurfaceEffects(DeltaSeconds, false, {});
        WaterSim.UpdateRipples(Material, MoveTemp(Frame));
        if (Inputs.bSceneFluidHabitat && Inputs.World)
        {
            auto SurfaceView=Inputs.FluidFrame(FMath::Clamp(DeltaSeconds,0.f,.05f),Inputs.QualityTier,StormRain,CameraFrames==0);
            Inputs.FluidHabitat.Tick(*Inputs.World,SurfaceView,{});
            Inputs.FluidHabitat.Bind(Material);
        }
        return;
    }

    const float Dt = Inputs.bClockPaused ? 0.f : FMath::Clamp(DeltaSeconds, 0.0f, 0.05f);
    const FVector Eye = CameraPositionMC;
    const FIntPoint CameraBlock = WaterBlock(Eye);
    const bool bCut = FMath::Abs(Eye.Y - LastRippleEyeY) > 8.0 || FMath::Abs(int64(CameraBlock.X) - LastRippleCameraBlock.X) > 8 ||
        FMath::Abs(int64(CameraBlock.Y) - LastRippleCameraBlock.Y) > 8;
    if (bCut)
    {
        PlayerWaterMover = {};
        EntityWaterMovers.Reset();
        WaterfallScanIn = RippleActivity = RainCrownCarry = 0.0f;
    }
    Frame.Domain = FBridgeRippleDomain::Around(Eye, Tier);
    Frame.LeaseScene = Inputs.Scene;
    Frame.DeltaSeconds = Dt;
    Frame.bResetHistory = bCut;
    WaterGrid.BindRippleGrid(Frame);
#if !UE_BUILD_SHIPPING
    static const bool bAuditWater = FParse::Param(FCommandLine::Get(), TEXT("BridgeWaterAudit"));
    if (bAuditWater && GFrameCounter % 60 == 0)
    {
        UE_LOG(LogTemp, Display, TEXT("WaterBindings linked=%d velocity=%d transport=%d falls=%d impacts=%d habitat=%d eye=%.3f,%.3f,%.3f"),
            int32(FluidTopology.bLinked), int32(Frame.Flow != nullptr), int32(Frame.Transport),
            int32(Inputs.bFallsRequested), int32(bImpacts), int32(Inputs.bSceneFluidHabitat), Eye.X, Eye.Y, Eye.Z);
    }
#endif
    const FVector2d Origin = Frame.Domain.GetOriginMeters();
    const float Width = Frame.Domain.GetWidthMeters();
    const int32 EyeY = FMath::FloorToInt32(Eye.Y);
    if (LastRippleGridRevision != WaterGrid.Revision() || LastRippleCameraBlock != CameraBlock ||
        LastRippleTier != Tier || LastRippleEyeY != EyeY)
    {
        bRippleHasWater = false;
        RippleLayers = 1;
        if (WaterGrid.IsReady())
        {
            // Cover the full block of sub-texel camera motion before reusing this decision.
            const int32 Radius = FMath::CeilToInt32(Width * 0.5) + 1;
            for (int32 Z = CameraBlock.Y - Radius; Z <= CameraBlock.Y + Radius; ++Z)
            {
                for (int32 X = CameraBlock.X - Radius; X <= CameraBlock.X + Radius; ++X)
                {
                    const FIntPoint P(X,Z);
                    if (WaterGrid.HasTopology() && RippleLayers == 1)
                    {
                        // Use the same vertical reach as contact injection plus
                        // a block for the cached eye altitude. Deep aquifers
                        // outside the simulation must not force a second page.
                        const auto Lower = WaterGrid.LowerSurface(P);
                        if (FluidTopology.AcceptsWaves(Lower) && FMath::Abs(SurfaceY(Lower.Cell, MinY) - Eye.Y) <= 25.0)
                        {
                            RippleLayers = 2;
                            bRippleHasWater = true;
#if !UE_BUILD_SHIPPING
                            static const bool bTraceLayer = FParse::Param(FCommandLine::Get(), TEXT("BridgeFlowAudit"));
                            if (bTraceLayer)
                                UE_LOG(LogTemp, Display, TEXT("FlowLayer %.2f %d %d %.3f"), Eye.X, X, Z, SurfaceY(Lower.Cell,MinY));
#endif
                        }
                    }
                    if (!bRippleHasWater)
                    {
                        // Occupancy spans both layers. Contacts select the nearest physical surface.
                        const uint32 Cell = WaterGrid.TopWaterColumn(P);
                        if ((Cell & SurfaceFlags) == SurfaceFlags && FMath::Abs(SurfaceY(Cell, MinY) - Eye.Y) <= 25.0)
                            bRippleHasWater = true;
                    }
                    if (bRippleHasWater && (!WaterGrid.HasTopology() || RippleLayers == 2)) break;
                }
                if (bRippleHasWater && (!WaterGrid.HasTopology() || RippleLayers == 2)) break;
            }
        }
        LastRippleGridRevision = WaterGrid.Revision();
        LastRippleCameraBlock = CameraBlock;
        LastRippleTier = Tier;
        LastRippleEyeY = EyeY;
    }
    // Keep a second page through the current wave train. Drop it only on
    // the next cold start. The first expansion migrates the live top page.
    const UTexture* Prior = WaterSim.GetRippleTexture();
    const bool bKeepLower = Frame.Topology && !bCut && RippleActivity > 0.0f && Prior &&
        Prior->GetSurfaceWidth() == Frame.Domain.Size && Prior->GetSurfaceHeight() == 2 * Frame.Domain.Size;
    Frame.Layers = bKeepLower ? 2 : RippleLayers;
#if !UE_BUILD_SHIPPING
    static const bool bFlowAudit = FParse::Param(FCommandLine::Get(), TEXT("BridgeFlowAudit"));
    if (bFlowAudit && RippleActivity > 0.0f)
        UE_LOG(LogTemp, Display, TEXT("FlowFrame %.4f %d %d %.4f"), Eye.X, RippleLayers, Frame.Layers, DeltaSeconds * 1000.0f);
#endif

    BridgeFluid::FFrame View;
    TArray<BridgeFluid::FContact> Contacts;
    TArray<FBridgeWaterArrival, TInlineAllocator<4>> Approaches;
    const bool bEvents=bImpacts || Inputs.bHabitatRequested;
    if (Inputs.bFallsRequested || bEvents || Inputs.bSceneFluidHabitat) View=Inputs.FluidFrame(Dt,Tier,StormRain,Frame.bResetHistory);
    auto NewEvent=[this](){return (1ull<<63) | (++NextFluidEvent);};
    // One action can have several P3 lobes. Emit once, before subdividing
    // the pressure footprint. No consumer may generate a duplicate event.
    const auto ContactEvent=[&](BridgeFluid::EContact Kind,const FVector& At,const FVector& Motion,
        float Radius,float Strength,bool bPlayer,bool bHull,uint64 Ongoing=0,float EntryAge=0.f)
    {
        if (!bEvents || View.Dt<=0 || Contacts.Num()>=240 || !Frame.Topology) return;
        for (int32 Layer=0;Layer<Frame.Layers;++Layer)
        {
            const auto S=FluidTopology.Get(WaterBlock(At),Layer);
            if (S.Group!=BridgeFluid::FTopology::WaterGroup) continue;
            const double Y=MinY+S.Height64()/64.;
            if (FMath::Abs(Y-At.Y)>.016) continue;
            auto& C=Contacts.AddDefaulted_GetRef();
            C.Id=Ongoing ? Ongoing : NewEvent();
            C.Kind=Kind;
            C.Position=FVector(At.X,Y,At.Z);
            C.Velocity=Motion;
            FVector2D Stream;
            if (View.Velocity && View.Velocity(C.Position,S.Group,Stream))
                C.Velocity-=FVector(Stream.X,0,Stream.Y);
            C.Group=S.Group;
            C.Layer=uint8(Layer);
            C.Revision=View.Revision;
            C.bContinuous=Ongoing!=0;
            C.EntryAge=EntryAge;
            C.bPlayer=bPlayer;
            C.bHull=bHull;
            C.Radius=Radius;
            C.Strength=Strength;
            const uint32 Count=(S.Cell>>17)&31u;
            C.Depth=Count ? float(Count-1)+float(((S.Height64()-1)&63)+1)/64.f : 0.f;
            return;
        }
    };

    const auto AddImpulse = [&](const FVector& P, float Radius, float Velocity, float Foam, const FVector2f& Heading, bool bConfigured=false)
    {
        const FVector2f Local(FVector2d(P.X, P.Z) - Origin);
        if (Frame.Impulses.Num() >= MaxImpulses || Local.X < -Radius || Local.Y < -Radius || Local.X > Width + Radius ||
            Local.Y > Width + Radius || FMath::Abs(P.Y - Eye.Y) > 24.0) return;
        float SourceY = float(P.Y - MinY);
        if (Frame.Topology)
        {
            const uint32 Cell = WaterGrid.RippleColumn(WaterBlock(P), P.Y, MinY, bConfigured);
            if (bConfigured && WaterGrid.RippleColumn(WaterBlock(P), P.Y, MinY)) return;
            if (!Cell || FMath::Abs(SurfaceY(Cell, MinY) - P.Y) > 0.54) return;
            SourceY = SurfaceY(Cell, 0);
        }
        Frame.Impulses.Add({Local, Heading, FVector4f(Radius, Velocity, Foam, SourceY)});
    };

    const bool bTraceP3 = FParse::Param(FCommandLine::Get(), TEXT("BridgeWaterP3Trace"));
    const auto MoveThroughWater = [&](FWaterMover& Mover, const FVector& Contact, float Radius, bool bPlayer,
        bool bHull, const FWaterBody* Body = nullptr)
    {
        const FWaterMover Previous = Mover;
        Mover.Position = Contact;
        Mover.bValid = true;
        Mover.bWet = false;
        Mover.bConfigured=false;
        Mover.EntryCooldown = FMath::Max(0.0f, Previous.EntryCooldown - Dt);
        const FVector Travel = Contact - Previous.Position;
        const bool bContinuous = Previous.bValid && Dt > UE_SMALL_NUMBER && Travel.SizeSquared() <= (Body ? 64.0 : 9.0);
        const bool bMoved = bContinuous && Travel.SizeSquared() > 1e-10;
        const float SampleDt = DeltaSeconds + (Body ? Previous.SecondsSinceMove : 0.0f);
        Mover.SecondsSinceMove = bMoved || !bContinuous ? 0.0f : FMath::Min(0.12f, SampleDt);
        const FVector Instant = bMoved ? (Travel / FMath::Max(0.001f, SampleDt)).GetClampedToMaxSize(18.0)
                                       : FVector::ZeroVector;
        if (!bContinuous)
        {
            Mover.Velocity = FVector::ZeroVector;
            Mover.PeakFallSpeed = 0.0f;
        }
        else if (bMoved)
        {
            Mover.Velocity = FMath::Lerp(Previous.Velocity, Instant, FMath::Min(1.0f, 25.0f * SampleDt));
            Mover.PeakFallSpeed = Instant.Y < -0.25
                ? FMath::Max(Previous.PeakFallSpeed, float(-Instant.Y))
                : FMath::Max(0.0f, Previous.PeakFallSpeed - 14.0f * Dt);
        }
        else
        {
            // Keep recent velocity across frames rendered between Minecraft camera updates.
            Mover.Velocity = Previous.Velocity * FMath::Exp(-8.0f * Dt);
            Mover.PeakFallSpeed = FMath::Max(0.0f, Previous.PeakFallSpeed - 10.0f * Dt);
        }
        const double SurfaceMargin = bPlayer ? 0.02 : bHull ? 0.14 : 0.05;
        const double SurfaceReach = Body && !bHull ? double(Body->Height) + 0.12 : bPlayer ? 2.1 : bHull ? 0.75 : 0.85;
        const auto ContactSurface = [&](const FVector& P) -> TOptional<FVector>
        {
            const uint32 Cell = WaterGrid.RippleColumn(WaterBlock(P), P.Y, MinY, true);
            if ((Cell & SurfaceFlags) != SurfaceFlags) return {};
            const float Top = SurfaceY(Cell, MinY);
            const float Bottom = FMath::CeilToFloat(Top) - float((Cell >> 17) & 31u);
            return P.Y <= Top + SurfaceMargin && P.Y >= Top - SurfaceReach && P.Y >= Bottom - 0.26
                ? TOptional<FVector>(FVector(P.X, Top, P.Z)) : TOptional<FVector>();
        };
        TOptional<FVector> Surface = ContactSurface(Contact);
        if (!Surface.IsSet() && Body && Radius > 0.18f)
        {
            const float Reach = Radius * 0.8f;
            for (const FVector& Offset : {FVector(Reach, 0, 0), FVector(-Reach, 0, 0),
                 FVector(0, 0, Reach), FVector(0, 0, -Reach)})
            {
                Surface = ContactSurface(Contact + Offset);
                if (Surface.IsSet()) break;
            }
        }
        Mover.bWet = Surface.IsSet();
        if (Mover.bWet)
        {
            Mover.Surface=Surface->Y;
            Mover.bConfigured=FluidTopology.ProfileMode && !WaterGrid.RippleColumn(WaterBlock(*Surface), Surface->Y, MinY);
            if (Previous.bWet && Mover.bConfigured!=Previous.bConfigured) Mover.WakeId=0;
        }
        if (!bContinuous) return;

        const FVector2f Lateral(float(Mover.Velocity.X), float(Mover.Velocity.Z));
        const float Speed = Lateral.Size();
        const float DownSpeed = FMath::Max3(float(-Instant.Y), float(-Previous.Velocity.Y), Previous.PeakFallSpeed);
        const float LateralSpeed = FMath::Max(Speed, float(FVector2f(float(Instant.X), float(Instant.Z)).Size()));
        TOptional<FVector> Entry;
        if (Mover.EntryCooldown <= 0.0f)
        {
            // Sweep fast downward motion even when the next sample is fully submerged.
            if (Body && !Previous.bWet && Travel.Y < -0.001 && DownSpeed > 0.45f)
            {
                const int32 Steps = FMath::Clamp(FMath::CeilToInt32(Travel.Size() / 0.35), 1, 24);
                for (int32 Step = 0; Step <= Steps; ++Step)
                {
                    const FVector P = FMath::Lerp(Previous.Position, Contact, double(Step) / Steps);
                    const uint32 Cell = WaterGrid.RippleColumn(WaterBlock(P), P.Y, MinY, true);
                    if ((Cell & SurfaceFlags) != SurfaceFlags) continue;
                    const float Top = SurfaceY(Cell, MinY);
                    if (Previous.Position.Y <= Top + SurfaceMargin || Contact.Y > Top + SurfaceMargin) continue;
                    FVector At = FMath::Lerp(Previous.Position, Contact,
                        FMath::Clamp((Top - Previous.Position.Y) / Travel.Y, 0.0, 1.0));
                    const uint32 AtCell = WaterGrid.RippleColumn(WaterBlock(At), Top, MinY, true);
                    if ((AtCell & SurfaceFlags) != SurfaceFlags || FMath::Abs(SurfaceY(AtCell, MinY) - Top) > 0.03) continue;
                    At.Y = SurfaceY(AtCell, MinY);
                    Entry = At;
                    break;
                }
            }
            if (!Entry.IsSet() && Surface.IsSet() &&
                (!Previous.bWet || FMath::Abs(Previous.Surface - Surface->Y) > 0.52f) &&
                ((Previous.Position.Y > Surface->Y + (bPlayer ? 0.01 : SurfaceMargin) && DownSpeed > 0.45f) ||
                 LateralSpeed > (bPlayer ? 1.8f : Body ? 0.45f : TNumericLimits<float>::Max())))
            {
                Entry = Surface;
            }
        }
        // A vanilla tick can publish both kinds of spray before the body
        // reaches the surface in its interpolated pose. Only open a window
        // for fast entries at verified water, up to one physics tick ahead
        // and through the first contact sample. Never predict an impact.
        constexpr double GameTick = 0.05;
        if (bImpacts && Frame.Topology && !View.bWet && View.Tier >= 2 && View.Dt > 0.f &&
            (Body || bPlayer) && !bHull && Radius >= .20f && !Previous.bWet &&
            Mover.EntryCooldown <= 0.f && Mover.SecondsSinceMove <= GameTick &&
            DownSpeed > 3.f && Mover.Velocity.Y < -.5 && (!Mover.bWet || Entry.IsSet()))
        {
            const FVector Test = Entry.IsSet() ? Entry.GetValue() : Contact;
            const uint32 Cell = WaterGrid.RippleColumn(WaterBlock(Test), Test.Y, MinY);
            if ((Cell & SurfaceFlags) == SurfaceFlags)
            {
                const double Level = SurfaceY(Cell, MinY);
                const double Gap = Contact.Y - Level;
                const double Depth = Level - FMath::CeilToDouble(Level) + double((Cell >> 17) & 31u);
                if (Depth > .20 && (Entry.IsSet() || (Gap > SurfaceMargin && Gap <= DownSpeed * GameTick + SurfaceMargin)))
                {
                    // Vanilla spreads each component of a birth burst over
                    // the full body width. Keep the spatial gate local.
                    Approaches.Add({ToUnreal(FVector(Test.X, Level, Test.Z)),
                        (FMath::Min(2.0 * Radius, 1.0) + .04) * BridgeWire::BlockSize});
                }
            }
        }
        if (Entry.IsSet())
        {
            const float Impact = bPlayer
                ? FMath::Clamp(DownSpeed * 0.65f + LateralSpeed * 0.24f, 1.25f, 6.2f)
                : FMath::Clamp(DownSpeed * 0.42f + LateralSpeed * 0.15f, 0.35f, 4.2f);
            const FVector At = Entry.GetValue();
            Mover.WakeId=0;
            if (FluidTopology.ProfileMode && !WaterGrid.RippleColumn(WaterBlock(At), At.Y, MinY))
            {
                // A configured liquid receives pressure only. It cannot own
                // a water crown, crest, bubbles or airborne water particles.
                AddImpulse(At,FMath::Max(.27f,Radius*1.95f),-Impact,0.f,FVector2f::ZeroVector,true);
                Mover.PeakFallSpeed=0.f;
                Mover.EntryCooldown=bPlayer ? .22f : .15f;
                return;
            }
            FVector Approach=Mover.Velocity;
            Approach.Y=-DownSpeed;
#if !UE_BUILD_SHIPPING
            if (Body) McImpactSequence::Entry(Body->Id, At, Approach);
#endif
            // The render samples can straddle the waterline by most of a
            // game tick. Start the sheet when the swept body met the surface.
            const float Age = bMoved && Travel.Y < -.001 && Previous.Position.Y >= At.Y
                ? FMath::Min(.05f, SampleDt * float(FMath::Clamp((Contact.Y - At.Y) / Travel.Y, 0., 1.))) : 0.f;
            ContactEvent(bPlayer || bHull || Radius>=.20f ? BridgeFluid::EContact::Entry : BridgeFluid::EContact::Drop,
                At,Approach,Radius,Impact,bPlayer,bHull,0,Age);
            if (bPlayer)
            {
                const float T = FMath::Clamp((Impact - 1.25f) / 4.75f, 0.0f, 1.0f);
                const float BroadRadius = Radius * FMath::Lerp(2.65f, 3.35f, T);
                const float InnerRadius = Radius * FMath::Lerp(1.55f, 1.85f, T);
                const float EntryFoam = FMath::Clamp(0.45f + Impact * 0.18f, 0.45f, 1.0f);
                AddImpulse(At, BroadRadius, -Impact * 0.78f, Frame.Transport ? 0.0f : EntryFoam * 0.55f, FVector2f::ZeroVector);
                AddImpulse(At, InnerRadius, -Impact * 0.52f, EntryFoam, FVector2f::ZeroVector);
            }
            else
            {
                AddImpulse(At, FMath::Max(0.27f, Radius * 1.95f), -Impact,
                    FMath::Clamp(Impact * (0.28f + Radius * 0.30f), 0.15f, 0.95f), FVector2f::ZeroVector);
            }
            if (!bImpacts && WaterParticles && (Impact > 0.4f || bPlayer))
            {
                const float SplashScale = bPlayer
                    ? FMath::Clamp(0.85f + Impact * 0.20f, 0.90f, 2.05f)
                    : FMath::Clamp(0.65f + Impact * Radius * 0.55f, 0.65f, 1.65f);
                WaterParticles->SpawnSurfaceSplash(ToUnreal(At) + FVector(0, 0, bPlayer ? 4.0 : 2.0), false, SplashScale);
            }
            Mover.PeakFallSpeed = 0.0f;
            Mover.EntryCooldown = bPlayer ? 0.22f : 0.15f;
            UE_CLOG(bTraceP3, LogTemp, Display, TEXT("WaterP3 %s entry impulse=%.2f radius=%.2f"),
                bPlayer ? TEXT("player") : TEXT("entity"), Impact, Radius);
            UE_CLOG(bTraceP3 && Body, LogTemp, Display, TEXT("WaterP3 body id=%u kind=%u impact=%.2f submerged=%d"),
                Body->Id, uint32(Body->Kind), Impact, !Mover.bWet);
            return;
        }
        if (!Surface.IsSet())
        {
            if (bEvents && Previous.bWet && !Previous.bConfigured && bContinuous && Mover.Velocity.Y>.05)
                ContactEvent(BridgeFluid::EContact::Exit,FVector(Previous.Position.X,Previous.Surface,Previous.Position.Z),
                    Mover.Velocity,Radius,FMath::Min(1.f,float(Mover.Velocity.Y)),bPlayer,bHull);
            Mover.WakeId=0;
            return;
        }
        const float Top = Surface->Y;
        const double Depth = Top - Contact.Y;
        Mover.PeakFallSpeed = 0.0f;
        const float VerticalStir = (bPlayer || Body) && Depth < 1.35 ? FMath::Abs(float(Mover.Velocity.Y)) * 0.75f : 0.0f;
        const float StirSpeed = FMath::Max(Speed, VerticalStir);
        if (StirSpeed < (bHull ? 0.65f : 0.22f)) { Mover.WakeId=0; return; }
        if (Mover.bConfigured)
        {
            AddImpulse(*Surface,FMath::Max(.25f,Radius*1.25f),-5.f*Dt*FMath::Min(2.f,StirSpeed),
                0.f,FVector2f::ZeroVector,true);
            Mover.WakeId=0;
            return;
        }
        if (bEvents && !Mover.WakeId) Mover.WakeId=NewEvent();
        if (bHull)
        {
            const float Wake = FMath::Clamp((Speed - 0.6f) / 4.2f, 0.10f, 1.45f);
            ContactEvent(BridgeFluid::EContact::Wake,*Surface,Mover.Velocity,Radius,Wake,bPlayer,bHull,Mover.WakeId);
            AddImpulse(*Surface, FMath::Clamp(Radius * 4.6f, 2.7f, 4.2f),
                -16.5f * Dt * Wake, 6.2f * Dt * Wake, Lateral.GetSafeNormal());
        }
        else if (bPlayer || Body || Radius > 0.23f)
        {
            const float Strength = bPlayer
                ? FMath::Clamp(StirSpeed / 2.6f, 0.14f, 2.1f)
                : FMath::Clamp(StirSpeed / 3.1f, 0.10f, 1.7f) * FMath::Min(1.0f, Radius / 0.3f);
            ContactEvent(BridgeFluid::EContact::Wake,*Surface,Mover.Velocity,Radius,Strength,bPlayer,bHull,Mover.WakeId);
            const float MoveRadius = bPlayer ? Radius * 1.42f : FMath::Max(0.23f, Radius * 1.15f);
            const float MoveGain = bPlayer ? -15.5f : -9.5f;
            const float FoamGain = bPlayer ? 2.1f : 1.1f;
            const int32 Segments = FMath::Clamp(FMath::CeilToInt32(Travel.Size() / 0.32), 1, 4);
            for (int32 I = 1; I <= Segments; ++I)
            {
                const FVector Point = FMath::Lerp(Previous.Position, Contact, double(I) / Segments);
                const uint32 AtCell = WaterGrid.RippleColumn(WaterBlock(Point), Top, MinY);
                const FVector At = (AtCell & SurfaceFlags) == SurfaceFlags && FMath::Abs(SurfaceY(AtCell, MinY) - Top) <= 0.52f
                    ? FVector(Point.X, SurfaceY(AtCell, MinY), Point.Z) : *Surface;
                AddImpulse(At, MoveRadius,
                    MoveGain * Dt * Strength / Segments, FoamGain * Dt * FMath::Square(Strength) / Segments, FVector2f::ZeroVector);
            }
        }
    };

    int32 Hulls = 0;
    if (bRippleHasWater)
    {
        const FVector Feet = LocalPlayerView != BridgeWire::ELocalPlayerView::None
            ? Eye + PlayerEyeOffsetMC : Eye - FVector(0.0, 1.62, 0.0);
        MoveThroughWater(PlayerWaterMover, Feet, 0.52f, true, false);

        const auto& World = ReadWorld();
        const double Now = FPlatformTime::Seconds();
        struct FBody
        {
            FBox3f Bounds{ForceInit};
            uint32 Part = MAX_uint32;
            float Scale = 1.0f;
        };
        TMap<FVector, FBody> Bodies;
        TSet<uint32> PresentBodies;
        if (WaterBodies.IsSet())
        {
            for (const FWaterBody& Body : *WaterBodies)
            {
                const FVector2d Local = FVector2d(Body.Contact.X, Body.Contact.Z) - Origin;
                if (Local.X < -Body.Radius || Local.Y < -Body.Radius || Local.X > Width + Body.Radius ||
                    Local.Y > Width + Body.Radius || FMath::Abs(Body.Contact.Y - Eye.Y) > 18.0) continue;
                const bool bHull = Body.Kind == EWaterBodyKind::Hull;
                FWaterMover& Mover = EntityWaterMovers.FindOrAdd(Body.Id);
                MoveThroughWater(Mover, Body.Contact, Body.Radius, false, bHull, &Body);
                Hulls += bHull && Mover.bWet && Mover.Velocity.SizeSquared() > 0.5;
                PresentBodies.Add(Body.Id);
            }
        }
        else if (Now - World.LastBatchAt < 0.6)
        {
            for (const auto& Pair : World.Rigid)
            {
                const BridgeDynamic::FInstance Pose = Pair.Value.Sample(Now);
                const FVector MC = ToMinecraft(Pose.Position);
                if (FMath::Abs(MC.Y - Eye.Y) > 14.0 || FMath::Abs(MC.X - Eye.X) > Width * 0.55 ||
                    FMath::Abs(MC.Z - Eye.Z) > Width * 0.55) continue;
                const BridgeDynamic::FMesh* Mesh = World.Meshes.Find(Pose.Mesh);
                if (!Mesh || !Mesh->Bounds.IsValid) continue;
                FBody& Body = Bodies.FindOrAdd(MC);
                Body.Part = FMath::Min(Body.Part, Pair.Key);
                Body.Scale = Pose.Scale;
                Body.Bounds += Mesh->Bounds;
            }
        }
        for (const auto& Pair : Bodies)
        {
            const FBody& Body = Pair.Value;
            const FVector3f Size = Body.Bounds.GetSize() * Body.Scale * 0.01f;
            // The stream provides shape, transforms and stable part IDs. Classify floating
            // hulls by their wide, shallow bounds and require contact with the free surface.
            const float Long = FMath::Max(Size.X, Size.Y);
            const float Wide = FMath::Min(Size.X, Size.Y);
            const bool bHull = Long >= 1.22f && Long <= 3.35f && Wide >= 0.82f && Size.Z >= 0.22f && Size.Z <= 1.24f;
            const float Radius = FMath::Clamp(FMath::Sqrt(Size.X * Size.Y) * 0.54f, 0.23f, 0.97f);
            const float Bottom = bHull ? 0.0f : FMath::Clamp(Body.Bounds.Min.Z * Body.Scale * 0.01f, -0.58f, 0.65f);
            // Rigid item poses use the render-time bob as part of their position.
            const float ItemBias = (Body.Part & BridgeDynamic::BakedPoseFlag) == 0 ? 0.23f : 0.0f;
            FWaterMover& Mover = EntityWaterMovers.FindOrAdd(Body.Part);
            MoveThroughWater(Mover, Pair.Key + FVector(0.0, Bottom - ItemBias, 0.0), Radius, false, bHull);
            Hulls += bHull && Mover.bWet && Mover.Velocity.SizeSquared() > 0.5;
            PresentBodies.Add(Body.Part);
        }
        for (auto It = EntityWaterMovers.CreateIterator(); It; ++It)
        {
            if (!PresentBodies.Contains(It.Key())) It.RemoveCurrent();
        }
    }
    else
    {
        PlayerWaterMover = {};
        EntityWaterMovers.Reset();
    }

    const int32 BodyImpulses = Frame.Impulses.Num();
    TArray<FBridgeWaterfallFX, TInlineAllocator<16>> ImpactFX;
    if (Inputs.bFallsRequested)
    {
        // Legacy candidates are no longer maintained while reconstructed falls own the route.
        NearbyWaterfalls.Reset();
        WaterfallScanIn = 0.f;
        const int32 Limit=Tier>=4 ? 16 : Tier>=2 ? 12 : 8;
        Inputs.FluidFalls.Gather(View,WaterParticles,Limit,Contacts);
        // Evaluate the same continuous disturbance for overlapping segments,
        // even after a grid shift. Reduce each phase before narrowing to float.
        const auto PhaseX = BridgeFluidFalls::Water::PlungePhase(Origin.X, View.Time);
        const auto PhaseZ = BridgeFluidFalls::Water::PlungePhase(Origin.Y, View.Time);
        Frame.PlungePhase = FVector4f(float(PhaseX.A), float(PhaseZ.A), float(PhaseX.B), float(PhaseZ.B));
        for (const auto& C:Contacts)
        {
            const bool bBubble=C.Kind==BridgeFluid::EContact::Bubble;
            if (!bBubble && C.Kind!=BridgeFluid::EContact::Waterfall && C.Kind!=BridgeFluid::EContact::Fountain) continue;
            if (!bBubble) ImpactFX.Add({ToUnreal(C.Position),C.Strength});
            if (View.Dt<=0) continue;
            // Wrapping the fundamental first puts a step into the non-integer harmonic.
            const double Phase=C.Position.X*7.51-C.Position.Z*3.58+View.Time*22.;
            const float Pulse=float(FMath::Cos(Phase)+.62*FMath::Sin(1.83*Phase));
            const bool bLine = !C.HalfSpan.IsZero();
            const float Pressure = bBubble ? float(FMath::Sign(C.Velocity.Y)) * (2.7f + 1.5f * Pulse)
                : (bLine ? 1.f : Pulse) * FMath::Clamp(float(-C.Velocity.Y) * 2.4f, 8.f, 20.f);
            // Integrate the width on the GPU. Keep one impulse and one
            // momentum budget per verified metre, including at section edges.
            // The plunge has a narrow pressure core and a longer sheet of
            // return flow. The bound covers both without duplicating impulses.
            const float Radius = bLine ? 1.38f + .72f * C.Radius : C.Radius;
            AddImpulse(C.Position,Radius,Pressure*View.Dt*C.Strength,
                (bBubble ? .16f : bLine ? 2.35f : 3.1f)*C.Strength*View.Dt,C.HalfSpan);
        }
    }
    else
    {
        if ((WaterfallScanIn -= Dt) <= 0.0f || LastWaterfallGridRevision != WaterGrid.Revision())
        {
            FindWaterfallImpacts(Eye, Tier >= 4 ? 16 : (Tier >= 2 ? 12 : 8), WaterGrid, MinY);
            LastWaterfallGridRevision = WaterGrid.Revision();
            WaterfallScanIn = 0.17f;
        }
        for (const auto& Fall : NearbyWaterfalls)
        {
            const FVector& P = Fall.PositionMC;
            if (FVector::DistSquared(Eye, P) > FMath::Square(48.0)) continue;
            const float Force = FMath::Clamp(FMath::Sqrt(FMath::Max(3.0f, Fall.Drop)) * 0.34f, 0.62f, 1.75f);
            ImpactFX.Add({ToUnreal(P), Force});
            const uint32 Cell = WaterGrid.RippleColumn(WaterBlock(P), P.Y, MinY);
            if ((Cell & SurfaceFlags) != SurfaceFlags || FMath::Abs(SurfaceY(Cell, MinY) - P.Y) > 0.54) continue;
            const float Phase = Climate.Clock() * 22.0f + float(FMath::Fmod(P.X * 7.51 + P.Z * -3.58, double(UE_TWO_PI)));
            const FVector At = P + FVector(FMath::Sin(Phase) * 0.23f, 0.0, FMath::Cos(Phase * 1.21f) * 0.23f);
            const float Pressure = (FMath::Cos(Phase) + 0.62f * FMath::Sin(Phase * 1.83f)) * 17.5f;
            AddImpulse(At, 0.78f * Force, Pressure * Dt * Force, Dt * 3.1f * Force, FVector2f::ZeroVector);
        }
    }
    if (WaterParticles) WaterParticles->TickSurfaceEffects(Dt, true, ImpactFX);

    const int32 FallImpulses = Frame.Impulses.Num() - BodyImpulses;
    const float Rain = FMath::SmoothStep(0.61f, 0.92f, StormRain);
    int32 CrownsSpawned = 0;
    if (Rain > 0.0f && bRippleHasWater && bPrecipGridReady)
    {
        const auto OpenRainWater = [&](FVector& At)
        {
            const FIntPoint Block = WaterBlock(At);
            const auto Surface=FluidTopology.Get(Block,0);
            if (WaterGrid.HasTopology() && Surface.Group!=BridgeFluid::FTopology::WaterGroup) return false;
            const uint32 Cell=WaterGrid.HasTopology() ? Surface.Cell : WaterGrid.Column(Block);
            if ((Cell & (SurfaceFlags | OpenSky)) != (SurfaceFlags | OpenSky)) return false;
            At.Y = SurfaceY(Cell, MinY);
            int32 PrecipTop = 0;
            uint8 PrecipType = 0;
            return SamplePrecipColumn(Block.X, Block.Y, PrecipTop, PrecipType) && PrecipType == 1 &&
                PrecipTop <= FMath::CeilToInt32(At.Y);
        };
        RainRippleCarry += 0.80f * Rain * Width * Width * Dt;
        const int32 Count = FMath::Min(84, FMath::FloorToInt32(RainRippleCarry));
        RainRippleCarry -= Count;
        for (int32 I = 0; I < Count; ++I)
        {
            FVector At(Origin.X + RippleRainRandom.FRand() * Width, 0.0, Origin.Y + RippleRainRandom.FRand() * Width);
            if (!OpenRainWater(At)) continue;
            const float Size = RippleRainRandom.FRandRange(0.22f, 0.34f);
            const float RainPower=RippleRainRandom.FRandRange(.27f,.64f);
            AddImpulse(At, Size, -RainPower, 0.0f, FVector2f::ZeroVector);
            ContactEvent(BridgeFluid::EContact::Rain,At,FVector(0.,-10.,0.),Size,RainPower,false,false);
        }

        if (!bImpacts && WaterParticles && WaterParticles->CanSpawnRainCrown())
        {
            constexpr float CrownsPerSecond[] = {18.0f, 24.0f, 112.0f, 136.0f, 164.0f};
            RainCrownCarry += CrownsPerSecond[FMath::Min(Tier, 4)] * Rain * FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
            const int32 Requested = FMath::FloorToInt32(RainCrownCarry);
            RainCrownCarry -= Requested;
            // Keep sprite crowns inside the nearby precipitation columns while ripple
            // impulses cover the entire simulated water domain.
            for (int32 Attempt = 0; Attempt < 5 * Requested && CrownsSpawned < Requested &&
                 WaterParticles->CanSpawnRainCrown(); ++Attempt)
            {
                const double Radius = 18.0 * FMath::Sqrt(double(RainCrownRandom.FRand()));
                const double Bearing = UE_TWO_PI * RainCrownRandom.FRand();
                FVector At = Eye + Radius * FVector(FMath::Cos(Bearing), 0.0, FMath::Sin(Bearing));
                if (!OpenRainWater(At) || FVector::DistSquared(Eye, At) > FMath::Square(18.0)) continue;
                WaterParticles->SpawnSurfaceSplash(ToUnreal(At) + FVector(0, 0, 1.5), true, RainCrownRandom.FRandRange(0.72f, 1.23f));
                ++CrownsSpawned;
            }
        }
    }
    else
    {
        RainRippleCarry = RainCrownCarry = 0.0f;
    }
    if (WaterParticles)
        WaterParticles->TickImpacts(View,Contacts,Approaches,[&](const BridgeFluid::FContact& C)
        {
            // A secondary drop can only displace the verified receiver. It
            // never goes through ContactEvent or becomes another primary.
            if (C.Group==BridgeFluid::FTopology::WaterGroup && C.Revision==View.Revision)
                AddImpulse(C.Position,C.Radius,-C.Strength,0.f,FVector2f::ZeroVector);
        });
#if !UE_BUILD_SHIPPING
    McImpactSequence::Tick(Climate.Clock(), Eye, Inputs.CameraForwardMC, bImpacts, Frame.Transport);
#endif
    Material.SetScalarParameterValue(TEXT("WaterRippleRain"), Rain);
    if (!Frame.Impulses.IsEmpty()) RippleActivity = 5.5f;
    else RippleActivity -= Dt;
    Frame.bHasConsumer = bRippleHasWater && WaterGrid.IsReady();
    Frame.bContinuous = Frame.Transport && WaterGrid.HasFlow(CameraBlock,FMath::CeilToInt(Width*.5),Eye.Y);
    if (Frame.bContinuous) RippleActivity = 5.5f;
    Frame.bActive = bRippleHasWater && RippleActivity > 0.0f;
#if !UE_BUILD_SHIPPING
    RippleProbe.Tick(Frame, WaterSim, WaterGrid.ProbeTopology(), MinY);
    if (!Frame.Impulses.IsEmpty()) RippleActivity = 5.5f;
#endif
    if (bTraceP3 && FMath::FloorToInt32(Climate.Clock() * 2.0f) != FMath::FloorToInt32((Climate.Clock() - Dt) * 2.0f))
    {
        UE_LOG(LogTemp, Display, TEXT("WaterP3 %dx%d domain=%.1fm active=%d bodies=%d hulls=%d falls=%d fallImpulses=%d rain=%d crowns=%d"),
            Frame.Domain.Size, Frame.Domain.Size, Width, Frame.bActive, BodyImpulses, Hulls, ImpactFX.Num(), FallImpulses,
            Frame.Impulses.Num() - BodyImpulses - FallImpulses, CrownsSpawned);
    }
    WaterSim.UpdateRipples(Material, MoveTemp(Frame));
#if !UE_BUILD_SHIPPING
    // Probe.Tick reads the previous submitted domain, not the legacy activity timer.
    if (const auto* Plan = WaterSim.GetLeasePlan())
    {
        RippleProbe.bActive = Plan->Runs();
        if (Plan->Runs()) RippleProbe.Layers = Plan->Shape.Layers;
    }
#endif
    if (Inputs.bSceneFluidHabitat && Inputs.World)
    {
        Inputs.FluidHabitat.Tick(*Inputs.World,View,Contacts,!ImpactFX.IsEmpty());
        Inputs.FluidHabitat.Bind(Material);
    }
}
