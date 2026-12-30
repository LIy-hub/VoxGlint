#include "BridgeFluidTopology.h"
#include "BridgeVelocityDomain.h"
#include "Engine/Texture2D.h"

namespace BridgeFluid
{
    namespace
    {
        constexpr int32 Width = FVelocityField::Width, Page = FVelocityField::Page;
        struct FNode
        {
            const FFlowFace* Face = nullptr;
            FSurface Surface;
            int32 SolverIndex = INDEX_NONE;
            uint64 Revision = 0;
        };

        // The 16-byte face belongs to the water adapter. Both the consumer
        // test and the solver require the exact same physical surface.
        bool MatchesWater(const FSurface& S, const FFlowFace& F, int32 Y)
        {
            const int32 H=Y*1024+(F.Local>>8)*64+(int32(F.Corners[0])+F.Corners[3]+1)/2;
            return S.Group==FTopology::WaterGroup && ((S.Height64()-1)>>10)==Y &&
                FMath::Abs(S.Height64()-H)<=1;
        }

        FlowModels::Cell WaterInput(const FNode& N)
        {
            FlowModels::Cell A;
            const FFlowFace& F=*N.Face;
            const uint32 Count=(N.Surface.Cell>>17)&31u;
            const int32 Height=N.Surface.Height64();
            A.H0=Count ? double(Count-1)+double(((Height-1)&63)+1)/64. : 0.;
            A.Bed=Height/64.-A.H0;
            using EDepth=FlowModels::Cell::DepthSource;
            A.Evidence=!Count ? EDepth::Unknown : (N.Surface.Cell&(1u<<31)) ? EDepth::Truncated : EDepth::SurfaceAndBed;
            A.Fixed=(F.Flags&16) || F.Drop;
            A.Moving=(F.Flags&12)!=0;
            // Schema 1 motion has already been applied in the mesher.
            const double Speed=(.12+.73*F.Strength/255.)/127.;
            A.V[0]=F.DX*Speed;
            A.V[1]=F.DZ*Speed;
            return A;
        }

        // Signed six-bit samples. Four lanes fit exactly in the 24-bit mantissa.
        uint32 Encode(float V) { return uint32(FMath::Clamp(FMath::RoundToInt(31.f*V),-31,31)+31); }
    }

    bool FTopology::HasWaterInput(FIntPoint Origin) const
    {
        if (!bLinked) return false;
        const FIntPoint Start=Origin+FIntPoint(88,88);
        const FIntRect Window(Start,Start+FIntPoint(Width,Width));
        for (const auto& Pair:Faces)
        {
            const FIntVector K=Pair.Key;
            const FIntPoint Base(K.X*16,K.Z*16);
            if (!Window.Intersect(FIntRect(Base,Base+FIntPoint(16,16)))) continue;
            const auto* Snapshot=Chunks.Find({K.X,K.Z});
            const int32 Y=K.Y-FirstSection;
            if (!Snapshot || !Snapshot->Tokens.IsValidIndex(Y) || !Snapshot->Tokens[Y] ||
                Committed.FindRef(K)!=Snapshot->Tokens[Y]) continue;
            for (const auto& F:Pair.Value)
            {
                if (!Window.Contains(Base+FIntPoint(F.Local&15,(F.Local>>4)&15))) continue;
                const int32 I=F.Local&255;
                if (Snapshot->Top.IsValidIndex(I) && MatchesWater(Snapshot->Top[I],F,Y)) return true;
                if (Snapshot->Lower.IsValidIndex(I) && MatchesWater(Snapshot->Lower[I],F,Y)) return true;
            }
        }
        return false;
    }

    void FTopology::BuildDomain(FIntPoint Origin,FVelocityDomain& Domain,FVelocityField& Field,
        const FIntRect* Clip,int32 BlockY) const
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_VelocityDomain);
        const FIntPoint StartBlock=Origin+FIntPoint(88,88);
        Domain=FVelocityDomain{};
        Field.Origin=StartBlock;
        Field.Connectivity.Reset();
        Field.Connectivity.SetNumZeroed(2*Page);
        Field.Active.Reset();
        TArray<FNode> Nodes;
        Nodes.SetNum(2*Page);
        TArray<int32>& Wet=Domain.Slots;
        TBitArray<> Moving(false,Page);
#if !UE_BUILD_SHIPPING
        static const bool bAuditFlow=FParse::Param(FCommandLine::Get(),TEXT("BridgeFlowAudit"));
#endif
        const int32 Delta[] = {-1,1,-Width,Width};
        int32& Rejected=Domain.Rejected;
        for (int32 Z=StartBlock.Y>>4; Z<=(StartBlock.Y+Width-1)>>4; ++Z)
        for (int32 X=StartBlock.X>>4; X<=(StartBlock.X+Width-1)>>4; ++X)
        {
            const FIntPoint Chunk(X,Z);
            const auto* Snapshot=Chunks.Find(Chunk);
            if (!Snapshot || Snapshot->Tokens.IsEmpty()) continue;
            for (int32 Y=0; Y<Snapshot->Tokens.Num(); ++Y)
            {
                if (!Snapshot->Tokens[Y]) continue;
                const FIntVector Key(Chunk.X,FirstSection+Y,Chunk.Y);
                const auto* Batch=Faces.Find(Key);
                if (!Batch || Committed.FindRef(Key)!=Snapshot->Tokens[Y]) continue;
                for (const FFlowFace& F : *Batch)
                {
                    const FIntPoint Pos(Chunk.X*16+(F.Local&15),Chunk.Y*16+((F.Local>>4)&15));
                    const FIntPoint Local=Pos-StartBlock;
                    if (Local.X<0 || Local.Y<0 || Local.X>=Width || Local.Y>=Width) continue;
                    if (Clip && (!Clip->Contains(Pos) || (FirstSection+Y)*16+(F.Local>>8)!=BlockY)) continue;
                    bool bFound=false;
                    for (int32 Layer=0; Layer<2; ++Layer)
                    {
                        // This section and its snapshot token were checked once above.
                        const auto& Plane=Layer ? Snapshot->Lower : Snapshot->Top;
                        if (Plane.IsEmpty()) continue;
                        const FSurface S=Plane[F.Local&255];
                        if (!MatchesWater(S,F,Y)) continue;
                        const int32 Index=Local.Y*Width+Local.X+Page*Layer;
                        FNode& N=Nodes[Index];
                        if (!N.Face)
                        {
                            Wet.Add(Index);
                            Field.Connectivity[Index]=uint32(S.Height64())<<8;
                            N.Revision=Snapshot->Tokens[Y];
                            N.Face=&F;
                            N.Surface=S;
                            if ((F.Flags&12) || F.Drop)
                            {
                                const int32 At=Index%Page;
                                Moving[At]=true;
                                if (Local.X>0) Moving[At-1]=true;
                                if (Local.X+1<Width) Moving[At+1]=true;
                                if (Local.Y>0) Moving[At-Width]=true;
                                if (Local.Y+1<Width) Moving[At+Width]=true;
                            }
                        }
                        bFound=true;
                        break;
                    }
                    Rejected+=!bFound;
                }
            }
        }
        // Keep one ring of still neighbours. With no moving endpoint the
        // original flux is identically zero, so it needs no relaxation.
        Wet.RemoveAllSwap([&](int32 I)
        {
#if !UE_BUILD_SHIPPING
            const FIntPoint Block=StartBlock+FIntPoint(I%Width,(I%Page)/Width);
            if (bAuditFlow && FMath::Abs(Block.X)<=12 && FMath::Abs(Block.Y)<=10 &&
                Nodes[I].Surface.Height64()/64+FirstSection*16>=148) return false;
#endif
            return !Clip && !Moving[I%Page];
        },EAllowShrinking::No);
        auto& Solver=Domain.Solver;
        Solver.C.reserve(Wet.Num());
        for (int32 I:Wet)
        {
            Nodes[I].SolverIndex=int32(Solver.C.size());
            auto A=WaterInput(Nodes[I]);
            A.X=StartBlock.X+I%Width;
            A.Z=StartBlock.Y+(I%Page)/Width;
            A.Page=I/Page;
            Solver.C.push_back(A);
            Domain.Levels.Add(Nodes[I].Surface.Height64());
            Domain.Revisions.Add(Nodes[I].Revision);
        }
        for (int32 I : Wet)
        {
            FNode& A=Nodes[I];
            const int32 X=I%Width, Z=(I%Page)/Width;
            const uint8 Links=Edges(StartBlock+FIntPoint(X,Z),A.Surface);
            for (int32 D : {1,3})
            {
                if ((D==1 ? X : Z)==Width-1) continue;
                const int32 Slot=((Links>>(2*D))&3)-1;
                if (Slot<0 || Slot>1) continue;
                const int32 J=I%Page+Delta[D]+Page*Slot;
                FNode& B=Nodes[J];
                if (B.SolverIndex==INDEX_NONE || (!Clip && (!Moving[J%Page] || !Moving[I%Page]))) continue;
                const int32 K=D>>1;
                const auto* L=A.Face->Corners;
                const auto* R=B.Face->Corners;
                if (FMath::Abs(int32(L[1+K])-R[0])>1 || FMath::Abs(int32(L[3])-R[2-K])>1) continue;
                Solver.C[A.SolverIndex].To[D]=B.SolverIndex;
                Solver.C[B.SolverIndex].To[D-1]=A.SolverIndex;
                Field.Connectivity[I]|=uint16((J/Page+1)<<(2*D));
                Field.Connectivity[J]|=uint16((I/Page+1)<<(2*(D-1)));
            }
        }
        for (int32 K=0;K<Wet.Num();++K)
        {
            uint32 Slope=0;
            for (int32 D=0;D<4;++D)
            {
                const int32 Adj=Solver.C[K].To[D];
                const float Grade=Adj<0 ? 0 : (D&1 ? 1.f : -1.f)*(Domain.Levels[K]-Domain.Levels[Adj])/64.f;
                Slope|=Encode(Grade)<<(6*D);
            }
            Domain.Slopes.Add(Slope);
        }
    }

    void FVelocityDomain::Pack(FVelocityField& Field) const
    {
        Field.Packed.Reset();
        Field.Packed.SetNumZeroed(Page*2);
        Field.Active.Reset();
        for (int32 K=0;K<Slots.Num();++K)
        {
            const auto& A=Solver.C[K];
            const int32 I=Slots[K];
            const uint32 VX=Solver.Pack(K,0), VZ=Solver.Pack(K,1);
            // M1 and M2 can create motion at cells at rest in the input.
            if (A.Moving || VX!=0x7df7df || VZ!=0x7df7df)
            {
                Field.Active.Add(I);
                Field.Packed[I]=FVector4f(float(Levels[K]),float(VX),float(VZ),float(Slopes[K]));
            }
        }
    }

    double FVelocityDomain::Migrate(const FVelocityDomain& Old)
    {
        TMap<FIntVector,int32> Previous;
        double Volume=0;
        for (int32 I=0;I<Old.Slots.Num();++I)
        {
            const auto& B=Old.Solver.C[I];
            Previous.Add(FIntVector(B.X,Old.Levels[I],B.Z),I);
            Volume-=B.H;
        }
        for (int32 I=0;I<Slots.Num();++I)
        {
            auto& A=Solver.C[I];
            const int32* J=Previous.Find(FIntVector(A.X,Levels[I],A.Z));
            if (J && Revisions[I]==Old.Revisions[*J])
            {
                const auto& B=Old.Solver.C[*J];
                bool Match=A.Source==B.Source && A.H0==B.H0 && A.Bed==B.Bed && A.Evidence==B.Evidence;
                for (int32 D=0;D<4 && Match;++D)
                {
                    const int32 N=A.To[D], P=B.To[D];
                    Match=(N<0 && P<0) || (N>=0 && P>=0 && Levels[N]==Old.Levels[P] && Revisions[N]==Old.Revisions[P]);
                }
                if (Match) { A.H=B.H; A.M[0]=B.M[0]; A.M[1]=B.M[1]; }
            }
            Volume+=A.H;
        }
        return Volume;
    }

    void FTopology::ReconstructFlow(FIntPoint Origin,TArray<FVector4f>& Pixels,FVelocityField* Out) const
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_WaterFlow);
#if !UE_BUILD_SHIPPING
        const double Start=FPlatformTime::Seconds();
        static const bool bAuditFlow=FParse::Param(FCommandLine::Get(),TEXT("BridgeFlowAudit"));
#endif
        FVelocityField Temp;
        FVelocityField& Field=Out ? *Out : Temp;
        FVelocityDomain Domain;
        BuildDomain(Origin,Domain,Field);
        auto& Solver=Domain.Solver;
        Solver.Init();
        Solver.Baseline();
        Domain.Pack(Field);
#if !UE_BUILD_SHIPPING
        if (bAuditFlow)
        {
            for (int32 K=0;K<Domain.Slots.Num();++K)
            {
                const auto& A=Solver.C[K];
                if (FMath::Abs(A.X)>12 || FMath::Abs(A.Z)>10 || Domain.Levels[K]/64+FirstSection*16<148) continue;
                const FIntPoint P(A.X,A.Z);
                const int32 BlockY=(Domain.Levels[K]-1)>>6;
                const auto* Batch=Faces.Find(FIntVector(A.X>>4,FirstSection+(BlockY>>4),A.Z>>4));
                if (!Batch) continue;
                const uint16 Local=uint16((A.X&15)|((A.Z&15)<<4)|((BlockY&15)<<8));
                const auto* F=Batch->FindByPredicate([Local](const FFlowFace& Face){return Face.Local==Local;});
                if (!F) continue;
                const auto Surface=Get(P,A.Page);
                UE_LOG(LogTemp,Display,TEXT("FlowCell %d %d %d %d %d %d %d %d %d %u %u %u %u"),
                    A.X,A.Z,A.Page,Domain.Levels[K]+FirstSection*1024,Surface.Group,F->DX,F->DZ,
                    F->Flags,F->Strength,Edges(P,Surface),Solver.Pack(K,0),Solver.Pack(K,1),Domain.Slopes[K]);
            }
            UE_LOG(LogTemp,Display,TEXT("FlowBuild wet=%d active=%d rejected=%d capped=%d cpuMs=%.3f upload=%d"),
                Domain.Slots.Num(),Field.Active.Num(),Domain.Rejected,Solver.Caps,(FPlatformTime::Seconds()-Start)*1000.,
                int32(Page*2*sizeof(FVector4f)));
        }
#endif
        if (!Out) Pixels=MoveTemp(Temp.Packed);
        else if (&Pixels!=&Field.Packed) Pixels=Field.Packed;
    }

    bool FTopology::HasFlow(FIntPoint Center, int32 Radius, double EyeY) const
    {
        const FIntPoint C=Center-Flow.Origin;
        for (int32 I:Flow.Active)
        {
            if (FMath::Abs(I%Width-C.X)>Radius || FMath::Abs((I%Page)/Width-C.Y)>Radius) continue;
            if (FMath::Abs(FirstSection*16 + Flow.Packed[I].X/64.-EyeY)<=25.) return true;
        }
        return false;
    }

    bool FVelocityField::Sample(FIntPoint Block, int32 Layer, int32 Height64, FVector2D UV, FVelocitySample& Out) const
    {
        const FIntPoint Local=Block-Origin;
        if (Local.X<0 || Local.Y<0 || Local.X>=Width || Local.Y>=Width || Layer<0 || Layer>1) return false;
        const int32 Index=Local.X+Width*Local.Y+Page*Layer;
        if (!Connectivity.IsValidIndex(Index) || Height64<=0 || int32(Connectivity[Index]>>8)!=Height64 ||
            !Packed.IsValidIndex(Index) || UV.ContainsNaN() || UV.GetMin()<0. || UV.GetMax()>1.) return false;
        Out={};
        Out.Layer=uint8(Layer);
        Out.Targets=uint8(Connectivity[Index]&255);
        const auto& V=Packed[Index];
        if (V.X==0) return true; // validated, stationary cell
        if (int32(V.X)!=Height64) return false;
        const double X=UV.X, Z=UV.Y;
        const double U=4*X*(1-X),W=4*Z*(1-Z);
        const auto Value=[&](uint32 Bits)
        {
            auto Lane=[Bits](int32 D){return int32((Bits>>(6*D))&63)-31;};
            return ((Lane(0)*(1-X)+Lane(1)*X)*W+(Lane(2)*(1-Z)+Lane(3)*Z)*U)/(31.*FMath::Max(.14,U+W));
        };
        Out.Velocity=FVector2D(Value(uint32(V.Y)),Value(uint32(V.Z)));
        return true;
    }

    bool FTopology::Velocity(const FVector& Position, uint16 Group, FVector2D& Out) const
    {
        if (Group!=WaterGroup) return false;
        const FIntPoint P(FMath::FloorToInt32(Position.X),FMath::FloorToInt32(Position.Z));
        for (int32 L=0;L<2;++L)
        {
            const auto S=Get(P,L);
            if (S.Group!=Group || FMath::Abs(FirstSection*16 + S.Height64()/64. - Position.Y)>.53) continue;
            FVelocitySample Sample;
            if (!Flow.Sample(P,L,S.Height64(),FVector2D(Position.X-P.X,Position.Z-P.Y),Sample)) continue;
            Out=Sample.Velocity;
            return true;
        }
        return false;
    }

    void FTopology::BuildFlow(UTexture2D& Texture, FIntPoint Origin)
    {
        ReconstructFlow(Origin, Flow.Packed, &Flow);
        Flow.Upload(Texture);
    }

    void FVelocityField::Upload(UTexture2D& Texture) const
    {
        auto* Pixels = new TArray<FVector4f>(Packed);
        // A positive height spans [1,65536]. One byte of proven transfer
        // targets fits beside it exactly in a 24-bit float significand.
        for (int32 I:Active)
            (*Pixels)[I].X+=float(Connectivity[I]&255)*65536.f;
        auto* Region=new FUpdateTextureRegion2D(0,0,0,0,Width,2*Width);
        Texture.UpdateTextureRegions(0,1,Region,Width*sizeof(FVector4f),sizeof(FVector4f),
            reinterpret_cast<uint8*>(Pixels->GetData()),
            [Pixels](uint8*,const FUpdateTextureRegion2D* R){delete Pixels;delete R;});
    }
}
