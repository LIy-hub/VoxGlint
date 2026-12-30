#include "BridgeFluidFalls.h"
#include "BridgeFluidFallsOptics.h"

#include "BridgeFluidTopology.h"
#include "BridgeVoxelData.h"
#include "BridgeWaterParticles.h"

namespace BridgeFluidFalls
{
    void Capture(FSection& Out, const FVector3f (&Positions)[4], const FVector3f& Normal,
        const uint8* WaterRecord)
    {
        const int32 Role = WaterRecord[0] & 3;
        // MC offsets the side by 0.001 blocks *into* its source cell. Its
        // reverse winding has the opposite normal, so never nudge along it.
        if ((Role != 1 && Role != 2) || FMath::Abs(Normal.Z) > 0.02f) return;
        const FVector3f Centre = (Positions[0]+Positions[1]+Positions[2]+Positions[3]) *
            (0.25f / float(BridgeWire::BlockSize));
        const float X = -Centre.Y, Z = Centre.X;
        const float Plane = FMath::Abs(Normal.X) > 0.98f ? Z : X;
        const float Inset = FMath::Abs(Plane - FMath::RoundToFloat(Plane));
        // A flush or clipped side cannot unambiguously identify its owner.
        if (Inset < 1.e-5f || Inset > 0.003f) return;
        FSegment S;
        if (!Water::Decode(FMath::FloorToInt(X), FMath::FloorToInt(Centre.Z), FMath::FloorToInt(Z),
            WaterRecord, S)) return;

        // Nearby faces normally belong to this same interval. Limit work on
        // unsorted/adversarial sections; remaining duplicates collapse in Join.
        for (int32 I = Out.Num()-1; I >= FMath::Max(0, Out.Num()-8); --I)
        {
            FSegment& Other = Out[I];
            if (S.Group != Other.Group || S.Column != Other.Column || S.Low != Other.Low || S.High != Other.High) continue;
            if (S.ToeMask != 255)
                Other.ToeMask = Other.ToeMask == 255 ? S.ToeMask : uint8(Other.ToeMask | S.ToeMask);
            return;
        }
        Out.Add(S);
    }

    namespace
    {
        constexpr double Radius = 48.0;
        constexpr int32 MaxParts = 16384;
        constexpr int32 MaxSources = 1024;
        const FIntPoint Steps[4] = {{-1,0},{1,0},{0,-1},{0,1}};

        struct FPart
        {
            FIntPoint Column;
            FInterval Span;
        };

        struct FMatched
        {
            FSurfaceSample Data{};
            BridgeFluid::FSurface Surface;
            const BridgeFluid::FFlowFace* Face = nullptr;
            uint8 Layer = 0;

            float Depth() const
            {
                return float(Data.Depth - 1) + float(Data.Height64 - 64*Data.Y) / 64.f;
            }
        };

        // A top face alone is not proof of identity or freshness. Get checks
        // the scene's committed section token and drop/overflow state. The
        // grid uses the 0--3 triangle diagonal at the centre, not a quad mean.
        bool MatchWaterSurface(const BridgeFluid::FFrame& Frame, FIntPoint P, int32 Y, FMatched& Out)
        {
            const BridgeFluid::FTopology& Grid = *Frame.Topology;
            for (int32 Layer = 0; Layer < 2; ++Layer)
            {
                const BridgeFluid::FSurface S = Grid.Get(P, Layer);
                const int32 H = S.Height64() + Frame.MinY * 64;
                if (S.Group != Water::Group || ((H - 1) >> 6) != Y) continue;
                const auto* Faces = Grid.Faces.Find(FIntVector(P.X >> 4, Y >> 4, P.Y >> 4));
                if (!Faces) return false;
                const int32 Local = (P.X & 15) | ((P.Y & 15) << 4) | ((Y & 15) << 8);
                for (const BridgeFluid::FFlowFace& Face : *Faces)
                {
                    if (Face.Local != Local) continue;
                    const auto& C = Face.Corners;
                    if (FMath::Abs(64 * Y + (C[0]+C[3]+1)/2 - H) > 1) continue;
                    Out.Data = {Y, H, S.Group, int32((S.Cell >> 17) & 31), Face.Blocked,
                        {C[0], C[1], C[2], C[3]}, (S.Cell >> 31) != 0};
                    Out.Surface = S;
                    Out.Face = &Face;
                    Out.Layer = uint8(Layer);
                    return true;
                }
            }
            return false;
        }

        struct FJet
        {
            FIntVector Lip;
            FIntVector Receiver;
            BridgeFluid::FContact Contact;
            int32 Direction;
            int32 FootY;
            int32 Width = 1;
            uint16 LipHistory = 0, PoolHistory = 0;
        };

        BridgeFluid::FContact Touch(const BridgeFluid::FFrame& Frame, FIntPoint P, const FMatched& Pool, BridgeFluid::EContact Kind)
        {
            BridgeFluid::FContact C;
            C.Kind = Kind;
            C.Position = FVector(P.X + 0.5, Pool.Data.Height64 / 64.0, P.Y + 0.5);
            C.Depth = Pool.Depth();
            C.Group = Pool.Surface.Group;
            C.Layer = Pool.Layer;
            C.bContinuous = true;
            C.Revision = Frame.Revision;
            return C;
        }

        bool ResolveWaterJet(const BridgeFluid::FFrame& Frame, const FPart& Part, FJet& Jet, FStats& Stats)
        {
            const FInterval& Span = Part.Span;
            if (!Span.Complete()) { ++Stats.MissingEnds; return false; }
            if (FMath::Abs(Frame.Eye.Y - Span.Low) > Radius + 2) return false;
            ++Stats.Stitched;
            const FIntPoint P = Part.Column;
            FMatched Lip;
            if (!MatchWaterSurface(Frame,P,Span.High+1,Lip) || !Water::ValidLip(Span,Lip.Data,Lip.Face->Drop))
            {
                ++Stats.MissingLip;
#if !UE_BUILD_SHIPPING
                static const bool bAudit = FParse::Param(FCommandLine::Get(),TEXT("BridgeFallsAudit"));
                if (bAudit && Stats.MissingLip <= 4)
                {
                    const auto& Grid = *Frame.Topology;
                    const int32 Y = Span.High + 1;
                    const FIntVector Key(P.X >> 4,Y >> 4,P.Y >> 4);
                    const auto* Chunk = Grid.Chunks.Find(FIntPoint(Key.X,Key.Z));
                    const auto* Faces = Grid.Faces.Find(Key);
                    const int32 TokenIndex = Key.Y - Grid.FirstSection;
                    const int32 Cell = (P.X & 15) | ((P.Y & 15) << 4);
                    const auto* Face = Faces ? Faces->FindByPredicate([Cell,Y](const auto& F)
                    {
                        return F.Local == (Cell | ((Y & 15) << 8));
                    }) : nullptr;
                    const auto Raw = Chunk && Chunk->Top.IsValidIndex(Cell) ?
                        Chunk->Top[Cell] : BridgeFluid::FSurface{};
                    const uint64 Token = Chunk && Chunk->Tokens.IsValidIndex(TokenIndex) ?
                        Chunk->Tokens[TokenIndex] : 0;
                    UE_LOG(LogTemp,Display,TEXT("FluidLipMiss column=%d,%d lip=%d low=%d topLow=%d chunks=%d chunk=%d token=%llu committed=%llu group=%d grid64=%d depth=%d batches=%d faces=%d face64=%d drop=%d matched=%d"),
                        P.X,P.Y,Y,Span.Low,Span.TopLow,Grid.Chunks.Num(),int32(Chunk != nullptr),Token,
                        Grid.Committed.FindRef(Key),int32(Raw.Group),Raw.Height64()+Frame.MinY*64,
                        int32((Raw.Cell>>17)&31),Grid.Faces.Num(),Faces ? Faces->Num() : 0,
                        Face ? Y*64+(Face->Corners[0]+Face->Corners[3]+1)/2 : -1,Face ? int32(Face->Drop) : -1,
                        int32(Lip.Face != nullptr));
                }
#endif
                return false;
            }
            const FVector At(P.X + 0.5, Lip.Data.Height64 / 64.0, P.Y + 0.5);
            FVector2D Flow;
            if (!Frame.Velocity || !Frame.Velocity(At,Lip.Surface.Group,Flow))
            {
                // Outside F4.4's active tiles only the captured direction is
                // available. A stationary source has no horizontal launch.
                Flow = FVector2D(Lip.Face->DX,Lip.Face->DZ) *
                    ((0.12 + 0.73 * Lip.Face->Strength / 255.0) / 127.0);
            }
            double Best = -1.e9;
            int32 Direction = -1;
            FMatched Pool;
            // First confirmed wet height wins. Break ties by incident flow and
            // contact evidence, never by distance to the camera.
            for (int32 Y = Span.Low; Y >= Span.Low-1 && Direction < 0; --Y)
            for (int32 D = 0; D < 4; ++D)
            {
                FMatched Other;
                if (!MatchWaterSurface(Frame,P+Steps[D],Y,Other) || !Water::Receives(Span,Lip.Data,D,Other.Data)) continue;
                const double Score = Steps[D].X * Flow.X + Steps[D].Y * Flow.Y +
                    0.5 * Other.Face->Impact / 255.0 + 0.05 * FMath::Min(Other.Depth(),2.f);
                if (Score <= Best) continue;
                Best = Score;
                Pool = Other;
                Direction = D;
            }
            if (Direction < 0) { ++Stats.MissingPool; return false; }
            const FIntPoint Target = P + Steps[Direction];
            Jet.Lip = FIntVector(P.X,Lip.Data.Y,P.Y);
            Jet.Receiver = FIntVector(Target.X,Pool.Data.Y,Target.Y);
            Jet.Direction = Direction;
            Jet.FootY = Span.Low;
            Jet.LipHistory = Lip.Surface.History;
            Jet.PoolHistory = Pool.Surface.History;
            BridgeFluid::FContact& C = Jet.Contact;
            C = Touch(Frame,Target,Pool,BridgeFluid::EContact::Waterfall);
            C.SourcePosition = At;
            C.SourceGroup = Lip.Surface.Group;
            C.SourceLayer = Lip.Layer;
            // Both endpoints were independently checked against their own
            // section tokens by Get. The resulting snapshot has one revision.
            C.SourceRevision = Frame.Revision;
            // Stay inside the proven target texel, immediately beside the
            // buried interface rather than at the far half of the pool.
            C.Position.X -= 0.25 * Steps[Direction].X;
            C.Position.Z -= 0.25 * Steps[Direction].Y;
            C.HalfSpan = FVector2f(-.5f * Steps[Direction].Y, .5f * Steps[Direction].X);
            const float Supply = FMath::Clamp(float(At.Y - Lip.Data.Y) / 0.875f, 0.20f, 1.f);
            const Water::FImpact Hit = Water::Impact(float(At.Y - C.Position.Y), Supply, C.Depth);
            C.Velocity = FVector(Flow.X, -Hit.Speed, Flow.Y);
            C.Strength = Hit.Strength;
            C.Radius = Hit.Radius;
            return FVector::DistSquared(Frame.Eye,C.Position) <= Radius * Radius;
        }
    }

    void FState::Reset()
    {
        Active.Empty();
        LastLimit = -1;
        Stats = {};
        // Do not recycle source IDs at the same coordinates after a reset.
    }

    void FState::Gather(const BridgeFluid::FFrame& Frame, const FBridgeWaterParticles* Particles,
        int32 Limit, TArray<BridgeFluid::FContact>& Out)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_FluidFalls);
        if (!Frame.Topology || !Frame.Topology->bLinked || Limit <= 0)
        {
            Reset();
            return;
        }
        if (Frame.bReset || Scene != Frame.Scene) Reset();
        const FIntVector Block(FMath::FloorToInt32(Frame.Eye.X), FMath::FloorToInt32(Frame.Eye.Y),
            FMath::FloorToInt32(Frame.Eye.Z));
        const bool bHasVelocity = bool(Frame.Velocity);
        if (LastLimit == Limit && Revision == Frame.Revision && Block == EyeBlock && bUsedVelocity == bHasVelocity)
        {
            for (const auto& Source : Active) Out.Add(Source.Contact);
#if !UE_BUILD_SHIPPING
            Audit(Frame,false);
#endif
            return;
        }
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_FluidFallsRebuild);
        Scene = Frame.Scene;
        Revision = Frame.Revision;
        EyeBlock = Block;
        LastLimit = Limit;
        bUsedVelocity = bHasVelocity;
        Stats = {};
        const auto& Grid = *Frame.Topology;
        TArray<FPart> Parts;
        TArray<FJet> Jets;
        const int32 MinX = (Block.X - 50) >> 4, MaxX = (Block.X + 50) >> 4;
        const int32 MinZ = (Block.Z - 50) >> 4, MaxZ = (Block.Z + 50) >> 4;
        // Never crop the upper part by camera Y. A 50m fall can start out
        // of sight and still have a nearby impact.
        for (const auto& Pair : Grid.Falls)
        {
            const FIntVector Section = Pair.Key;
            if (Section.X < MinX || Section.X > MaxX || Section.Z < MinZ || Section.Z > MaxZ ||
                Section.Y * 16 + 15 < Block.Y - 50 || !Grid.Committed.FindRef(Section)) continue;
            for (const FSegment& S : Pair.Value)
            {
                if (Parts.Num() == MaxParts) { ++Stats.Culled; break; }
                const FIntPoint P(Section.X * 16 + (S.Column & 15), Section.Z * 16 + (S.Column >> 4));
                Parts.Add({P,FInterval(Section.Y * 16,S)});
            }
        }
        Stats.Segments = Parts.Num();
        Parts.Sort([](const FPart& A, const FPart& B)
        {
            if (A.Column.X != B.Column.X) return A.Column.X < B.Column.X;
            if (A.Column.Y != B.Column.Y) return A.Column.Y < B.Column.Y;
            return A.Span.First < B.Span.First;
        });
        for (int32 I=0; I<Parts.Num();)
        {
            FPart Part = Parts[I++];
            while (I < Parts.Num() && Parts[I].Column == Part.Column &&
                Part.Span.Join(Parts[I].Span)) ++I;
            if (Jets.Num() == MaxSources) { ++Stats.Culled; break; }
            FJet Jet;
            if (ResolveWaterJet(Frame,Part,Jet,Stats)) Jets.Add(Jet);
        }

        // Each source owns one metre of incident width. Never multiply its
        // force by the number of faces or by the number of lanes in its sheet.
        // Sorted X/Z means a previous lane, if present, has already been seen.
        TMap<FIntVector,int32> Lanes;
        TMap<FIntVector,int32> Receivers;
        TArray<FSource> Next;
        for (int32 I=0; I<Jets.Num(); ++I)
        {
            FJet& J = Jets[I];
            const int32 D = J.Direction < 2 ? 2 : 0;
            const FIntVector Across(Steps[D].X,0,Steps[D].Y);
            const int32* Index = Lanes.Find(J.Lip + Across);
            if (Index && Jets[*Index].Direction == J.Direction &&
                Jets[*Index].Receiver == J.Receiver + Across &&
                FMath::Abs(Jets[*Index].Contact.Position.Y-J.Contact.Position.Y) <= 35.0/64.0)
            {
                const auto Connected = [&Grid,D](FIntVector A)
                {
                    const FIntPoint P(A.X,A.Z);
                    for (int32 Layer=0; Layer<2; ++Layer)
                    {
                        const auto S = Grid.Get(P,Layer);
                        if (S.Group == Water::Group && ((S.Height64()-1)>>6) + Grid.FirstSection*16 == A.Y)
                            return (Grid.Edges(P,S) & (3 << (D*2))) != 0;
                    }
                    return false;
                };
                if (Connected(J.Lip) && Connected(J.Receiver)) J.Width = Jets[*Index].Width + 1;
            }
            Lanes.Add(J.Lip,I);
            Stats.Sheets += J.Width == 1;
            Stats.Widest = FMath::Max(Stats.Widest,J.Width);
            if (const int32* At = Receivers.Find(J.Receiver))
            {
                // Keep a real source as the representative. Weighted averaging
                // the lip would invent a source in a neighbouring column.
                auto& C = Next[*At].Contact;
                const float Weight = J.Contact.Strength / (C.Strength + J.Contact.Strength);
                C.Position += (J.Contact.Position-C.Position) * Weight;
                C.Velocity += (J.Contact.Velocity-C.Velocity) * Weight;
                C.Strength = FMath::Min(1.65f,C.Strength+J.Contact.Strength);
                C.Radius = FMath::Max(C.Radius,J.Contact.Radius);
                C.HalfSpan = FVector2f::ZeroVector;
                ++Stats.Merged;
                continue;
            }
            Receivers.Add(J.Receiver, Next.Num());
            Next.Add({J.Lip,J.Receiver,J.Contact,J.FootY,J.LipHistory,J.PoolHistory});
        }

        // The existing particle owner remains the only owner of the submerged
        // bubble runs. Produce a surface disturbance only at a verified open
        // top. Neither direction launches an airborne fountain.
        if (Particles)
        {
            const auto& Columns = Particles->GetColumns();
            for (int32 X=MinX; X<=MaxX; ++X)
            for (int32 Z=MinZ; Z<=MaxZ; ++Z)
            {
                const auto* Runs = Columns.Find(FIntPoint(X,Z));
                if (!Runs) continue;
                for (const auto& Run : *Runs)
                {
                    if (Next.Num() == MaxSources) { ++Stats.Culled; break; }
                    const FIntVector P = Run.Bottom + FIntVector(0,Run.Height-1,0);
                    if (FVector::DistSquared(Frame.Eye,FVector(P.X,P.Y,P.Z)) > FMath::Square(Radius+2.0)) continue;
                    FMatched Pool;
                    const FIntPoint Column(P.X,P.Z);
                    Water::FBubblePulse Pulse;
                    const bool bSealed = Frame.Voxels &&
                        Frame.Voxels->Contains(FIntVector(P.X>>4,(P.Y+1)>>4,P.Z>>4)) &&
                        !Frame.Voxels->SampleLight(FVector(P.X+0.5,P.Y+1.05,P.Z+0.5)).IsSet();
                    if (!MatchWaterSurface(Frame,Column,P.Y,Pool) ||
                        !Water::BubblePulse(Pool.Data,Run.Bottom.Y,Run.Height,Run.bDown,bSealed,Pulse))
                    {
                        ++Stats.UnknownBubbles;
                        continue;
                    }
                    auto C = Touch(Frame,Column,Pool,BridgeFluid::EContact::Bubble);
                    if (FVector::DistSquared(Frame.Eye,C.Position) > Radius * Radius) continue;
                    C.SourcePosition = FVector(Run.Bottom.X+0.5,Run.Bottom.Y+0.5,Run.Bottom.Z+0.5);
                    C.SourceLayer = Pool.Layer;
                    C.SourceGroup = Pool.Surface.Group;
                    C.SourceRevision = Frame.Revision;
                    C.Velocity.Y = Pulse.VelocityY;
                    C.Radius = Pulse.Radius;
                    C.Strength = Pulse.Strength;
                    Next.Add({Run.Bottom,P,C,0,Pool.Surface.History,Pool.Surface.History});
                    ++Stats.Bubbles;
                }
            }
        }
        Next.Sort([&Frame](const FSource& A, const FSource& B)
        {
            if (A.Contact.Kind != B.Contact.Kind) return A.Contact.Kind == BridgeFluid::EContact::Waterfall;
            const double DA = FVector::DistSquared(Frame.Eye,A.Contact.Position);
            const double DB = FVector::DistSquared(Frame.Eye,B.Contact.Position);
            if (DA != DB) return DA < DB;
            if (A.Receiver.X != B.Receiver.X) return A.Receiver.X < B.Receiver.X;
            if (A.Receiver.Z != B.Receiver.Z) return A.Receiver.Z < B.Receiver.Z;
            return A.Receiver.Y < B.Receiver.Y;
        });
        Stats.ScratchBytes = Parts.GetAllocatedSize()+Jets.GetAllocatedSize()+Lanes.GetAllocatedSize()+
            Receivers.GetAllocatedSize()+Next.GetAllocatedSize();
        if (Next.Num() > Limit)
        {
            Stats.Culled += Next.Num()-Limit;
            Next.SetNum(Limit,EAllowShrinking::Yes);
        }
        for (auto& Source : Next)
        {
            const FSource* Previous = Active.FindByPredicate([&Source](const FSource& Old)
            {
                return Source.Lip == Old.Lip && Source.Receiver == Old.Receiver &&
                    Source.Contact.Kind == Old.Contact.Kind &&
                    Source.Contact.Group == Old.Contact.Group &&
                    Source.Contact.SourceGroup == Old.Contact.SourceGroup &&
                    // F4.5 changes History on wet/dry or group replacement,
                    // but preserves it when the same surface changes pages.
                    Source.LipHistory == Old.LipHistory && Source.PoolHistory == Old.PoolHistory &&
                    (Source.LipHistory || Source.Contact.SourceLayer == Old.Contact.SourceLayer) &&
                    (Source.PoolHistory || Source.Contact.Layer == Old.Contact.Layer) &&
                    (Source.Contact.Velocity.Y < 0) == (Old.Contact.Velocity.Y < 0);
            });
            Source.Contact.Id = Previous ? Previous->Contact.Id : (0x4600000000000000ull | ++NextId);
            Out.Add(Source.Contact);
        }
        Active = MoveTemp(Next);
#if !UE_BUILD_SHIPPING
        Audit(Frame,true);
#endif
    }

#if !UE_BUILD_SHIPPING
    void FState::Audit(const BridgeFluid::FFrame& Frame, bool bRebuilt)
    {
        static const bool bAudit = FParse::Param(FCommandLine::Get(),TEXT("BridgeFallsAudit"));
        if (!bAudit) return;
        // A periodic snapshot also proves that the empty state is current.
        // A missing event row alone cannot establish that a source stopped.
        const double Now = FPlatformTime::Seconds();
        if (!bRebuilt && Now < NextAudit) return;
        NextAudit = Now + 0.5;
        ++Snapshot;
        Optics::Record(Frame,Snapshot);
        UE_LOG(LogTemp,Display,TEXT("FluidFalls snap=%llu scene=%u rev=%llu time=%.4f rebuilt=%d eye=%.3f,%.3f,%.3f segments=%d stitched=%d unknown=%d lipMiss=%d poolMiss=%d sheets=%d width=%d merged=%d bubbles=%d sealed=%d culled=%d active=%d scratch=%lld"),
            Snapshot,Frame.Scene,Frame.Revision,Frame.Time,int32(bRebuilt),Frame.Eye.X,Frame.Eye.Y,Frame.Eye.Z,
            Stats.Segments,Stats.Stitched,Stats.MissingEnds,Stats.MissingLip,Stats.MissingPool,Stats.Sheets,
            Stats.Widest,Stats.Merged,Stats.Bubbles,Stats.UnknownBubbles,Stats.Culled,Active.Num(),Stats.ScratchBytes);
        for (const auto& S : Active)
        {
            const auto& C = S.Contact;
            const bool bFall = C.Kind == BridgeFluid::EContact::Waterfall;
            const int32 Count = bFall ? S.Lip.Y - S.FootY : 0;
            const int32 Sections = bFall ? ((S.Lip.Y-1) >> 4) - (S.FootY >> 4) + 1 : 0;
            UE_LOG(LogTemp,Display,TEXT("FluidFall snap=%llu id=%llu kind=%s lip=%.4f,%.4f,%.4f fromLayer=%d fromGroup=%d fromRev=%llu target=%.4f,%.4f,%.4f layer=%d group=%d rev=%llu speed=%.4f depth=%.4f force=%.6f radius=%.4f blocks=%d sections=%d"),
                Snapshot,C.Id,C.Kind == BridgeFluid::EContact::Bubble ? TEXT("bubble") : TEXT("fall"),
                C.SourcePosition.X,C.SourcePosition.Y,C.SourcePosition.Z,int32(C.SourceLayer),int32(C.SourceGroup),
                C.SourceRevision,C.Position.X,C.Position.Y,C.Position.Z,int32(C.Layer),int32(C.Group),
                C.Revision,C.Velocity.Y,C.Depth,C.Strength,C.Radius,Count,Sections);
        }
        UE_LOG(LogTemp,Display,TEXT("FluidFallsEnd snap=%llu"),Snapshot);
    }
#endif
}
