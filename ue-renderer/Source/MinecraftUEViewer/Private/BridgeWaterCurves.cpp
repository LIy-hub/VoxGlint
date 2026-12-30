#include "BridgeWaterCurves.h"

#include "McTerrainRegionComponent.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace BridgeWaterCurves
{
namespace
{
    using namespace McTerrain;
    constexpr float Span = float(BridgeWire::BlockSize);
    static_assert(Span == 100.f);
    constexpr int32 Steps = 4;
    constexpr int32 MaxSourceQuads = 4096;
    constexpr int32 MaxExtraQuads = 4096;
    // Coordinates stay in UE centimetres. Sides are -X,+X,-Y,+Y; the
    // protocol stores MC west/east/north/south instead.
    constexpr uint8 EdgeBit[] = {4,8,2,1};
    const FIntVector Across[] = {{-1,0,0},{1,0,0},{0,-1,0},{0,1,0}};

    struct FFace
    {
        FIntVector Cell = FIntVector::ZeroValue;
        int32 Side = -1;
        int32 V[4]{}; // 00,10,01,11, independent of start vertex and winding
        bool bValid = false;
        bool bReverse = false;
    };

    struct FCell
    {
        int32 Top = INDEX_NONE;
        int32 Sides[4] = {INDEX_NONE,INDEX_NONE,INDEX_NONE,INDEX_NONE};
        uint8 Motion = 0, Drop = 0, From = 0, To = 0, Closed = 0;
        int8 Pour = -1;
        bool bBlocked = false;
        bool Lip() const { return Motion != 2 && Drop > 0; }
        bool Running() const { return Motion == 1 || Lip(); }
    };

    // Reject clipped, flush and ambiguous sides. The sign of the vanilla
    // 0.001-block inset, unlike the normal, survives a reversed underside.
    bool Decode(const FVector3f* Points, const FVector3f& Offset, int32 Role, FFace& Out)
    {
        FBox3f Box(ForceInit);
        for (int32 I=0; I<4; ++I) Box += Points[I]-Offset;
        const FVector3f Size = Box.GetSize(), C = Box.GetCenter();
        const bool bTop = Role == 0;
        const int32 U = !bTop && Size.X < .01f ? 1 : 0;
        const int32 V = bTop ? 1 : 2;
        if (FMath::Abs(Size[U]-Span) > .02f || Size.Z > Span+.02f ||
            (bTop ? FMath::Abs(Size.Y-Span) > .02f : Size[1-U] > .01f || Size.Z < .5f)) return false;
        Out.Cell = {FMath::FloorToInt(C.X/Span),FMath::FloorToInt(C.Y/Span),FMath::FloorToInt(C.Z/Span)};
        if (Out.Cell.X<0 || Out.Cell.X>15 || Out.Cell.Y<-16 || Out.Cell.Y>=0 ||
            Out.Cell.Z<0 || Out.Cell.Z>15) return false;
        if (!bTop)
        {
            const float Inset = C[1-U]-FMath::GridSnap(C[1-U],Span);
            if (FMath::Abs(Inset)<.01f || FMath::Abs(Inset)>.3f) return false;
            Out.Side = (1-U)*2 + (Inset<0 ? 1 : 0);
        }
        uint32 Seen = 0;
        int32 Slots[4];
        for (int32 I=0; I<4; ++I)
        {
            const FVector3f P = Points[I]-Offset;
            const int32 A = P[U]>C[U] ? 1 : 0;
            const int32 B = bTop ? (P.Y>C.Y ? 1 : 0) : (P.Z>Box.Min.Z+.2f ? 1 : 0);
            if (FMath::Abs(P[U]-(Out.Cell[U]+A)*Span)>.02f ||
                (bTop && FMath::Abs(P[V]-(Out.Cell[V]+B)*Span)>.02f) ||
                P.Z < Out.Cell.Z*Span-.02f || P.Z > (Out.Cell.Z+1)*Span+.02f) return false;
            Slots[I] = A+2*B;
            Seen |= 1u << Slots[I];
            Out.V[Slots[I]] = I;
        }
        if (Seen!=15 || (Slots[0]^Slots[2])!=3) return false;
        Out.bReverse = ((Out.V[0]+1)&3) != Out.V[1];
        Out.bValid = true;
        return true;
    }

    struct FEdge
    {
        // Cubic Hermite minus its chord. A and B are tangent residuals.
        float A = 0, B = 0;
        int8 Roll = 0;
        float At(float T) const { return T*(1-T)*((1-T)*A-T*B); }

        // At a falling rim compress the *horizontal* spacing of the last
        // samples. The new coordinate t + (1-t) smootherstep(t) is monotone,
        // has slope 1 at the inlet and 0 at the rim. Elevation keeps its
        // original parameter so the surface turns vertical at the fixed corner.
        float Bend(float T) const
        {
            if (!Roll) return 0.f;
            const float X = Roll>0 ? T : 1.f-T;
            return Roll*Span*(1.f-X)*X*X*X*(10.f+X*(6.f*X-15.f));
        }
    };

    float Slope(float Left, float Right)
    {
        return Left*Right > 0 ? 2*Left*Right/(Left+Right) : 0.f;
    }

    struct FShape
    {
        // Horizontal edges in canonical increasing coordinate order.
        FEdge Edges[4];
        FVector3f Shift[4] = {FVector3f::ZeroVector, FVector3f::ZeroVector,
            FVector3f::ZeroVector, FVector3f::ZeroVector};
        int32 Rows = 0;
        bool bFall = false;
    };

    struct FSurface
    {
        const FLayerData& Source;
        const FVector3f Offset;
        TArray<FFace> Faces;
        TMap<FIntVector,FCell> Cells;

        FSurface(const FLayerData& Layer, const FVector3f& Origin) : Source(Layer), Offset(Origin) {}

        const FVector3f& Point(int32 Q, int32 Slot) const
        {
            return Source.Positions[4*Q+Faces[Q].V[Slot]];
        }

        void Collect()
        {
            Faces.SetNum(Source.WetFaces.Num());
            for (int32 Q=0; Q<Faces.Num(); ++Q)
            {
                const uint32* W = Source.WetFaces[Q].Data.Words;
                const int32 Role = W[0]&3;
                FFace& Face = Faces[Q];
                if (Role==3 || !Decode(&Source.Positions[4*Q],Offset,Role,Face)) continue;
                FCell& C = Cells.FindOrAdd(Face.Cell);
                const uint8 Motion = (W[0]>>2)&3;
                const int32 D = Face.Side;
                C.bBlocked |= W[4]!=0 || Role==2 || (Motion==2 && (W[0]&32)==0);
                if (Motion==2 && uint8(W[3])!=int32(uint8(W[3]>>16))+uint8(W[3]>>24)+1)
                    C.bBlocked = true;
                C.Motion = Motion;
                C.Closed |= uint8(W[1]>>24);
                C.Drop = uint8(W[3]);
                C.From = uint8(W[3]>>16);
                C.To = uint8(W[3]>>24);
                if (C.Lip() && Motion==1)
                {
                    // UE horizontal axes are MC +Z, -X. Only bend along the
                    // dominant travel axis, never fold a corner along both.
                    const int32 X = int8(W[0]>>24), Y = -int8(W[0]>>16);
                    if (X || Y) C.Pour = int8(FMath::Abs(X)>FMath::Abs(Y) ? (X>0) : 2+(Y>0));
                }
                int32& Existing = D<0 ? C.Top : C.Sides[D];
                if (Existing!=INDEX_NONE)
                {
                    // Duplicate windings must describe exactly the same patch.
                    for (int32 I=0; I<4; ++I)
                        if (Point(Existing,I)!=Point(Q,I)) C.bBlocked = true;
                }
                else Existing = Q;
            }
        }

        // Visible non-water geometry cutting through a cell (slabs, fences,
        // plants, etc.) invalidates it. A solid face at a grid plane is not
        // interior. Never use the light volume as proof of free space.
        void LockContacts(const FSectionData& Data)
        {
            for (int32 Layer=0; Layer<LayerCount; ++Layer)
            {
                if (Layer==Water) continue;
                const auto& P = Data.Layers[Layer].Positions;
                for (int32 I=0; I+3<P.Num(); I+=4)
                {
                    const FBox3f Box(&P[I],4);
                    const FVector3f Lo = (Box.Min-Offset+FVector3f(.02f))/Span;
                    const FVector3f Hi = (Box.Max-Offset-FVector3f(.02f))/Span;
                    const FIntVector L(FMath::FloorToInt(Lo.X),FMath::FloorToInt(Lo.Y),FMath::FloorToInt(Lo.Z));
                    const FIntVector H(FMath::FloorToInt(Hi.X),FMath::FloorToInt(Hi.Y),FMath::FloorToInt(Hi.Z));
                    if (L.X>H.X || L.Y>H.Y || L.Z>H.Z) continue;
                    if (H.X-L.X>3 || H.Y-L.Y>3 || H.Z-L.Z>3)
                    {
                        // Unbounded overlay: don't run a volume scan.
                        Cells.Reset();
                        return;
                    }
                    for (int32 Z=L.Z; Z<=H.Z; ++Z)
                    for (int32 Y=L.Y; Y<=H.Y; ++Y)
                    for (int32 X=L.X; X<=H.X; ++X)
                        if (FCell* C=Cells.Find(FIntVector(X,Y,Z))) C->bBlocked = true;
                }
            }
        }

        // One canonical edge for both tops and the vertical rim. Require
        // evidence of either a matching moving neighbour or an exposed wall.
        FEdge Edge(const FIntVector& K, int32 D) const
        {
            const FCell* C = Cells.Find(K);
            if (!C || C->bBlocked || !C->Running() || C->Top<0 || (C->Closed&EdgeBit[D])) return {};
            const int32 Along = 1-D/2;
            const int32 Step = 1<<Along;
            const int32 Start = (D&1)<<(D/2);
            const float H0 = Point(C->Top,Start).Z, H1 = Point(C->Top,Start+Step).Z;
            const float Delta = H1-H0;
            if (FMath::Abs(Delta)<.05f || FMath::Abs(Delta)>55.f) return {};
            const FIntVector Adj = K + Across[D];
            const FCell* Other = Cells.Find(Adj);
            if (Other)
            {
                const int32 S = Start^(1<<(D/2));
                if (Other->bBlocked || !Other->Running() || Other->Top<0 || (Other->Closed&EdgeBit[D^1]) ||
                    Point(Other->Top,S).Z!=H0 || Point(Other->Top,S+Step).Z!=H1) return {};
            }
            else
            {
                const int32 Side = C->Sides[D];
                if (Side<0 || FMath::Abs(Point(Side,2).Z-H0)>.2f || FMath::Abs(Point(Side,3).Z-H1)>.2f) return {};
            }

            // Gather the same two possible continuations independent of the
            // incident face. Conflicting or absent samples leave a straight end.
            int8 Roll = 0;
            const auto Tangent = [&](int32 End)
            {
                const int32 Dir = 2*Along+End;
                float T = Delta;
                bool bFound = false;
                for (int32 I=0; I<=(Other ? 1 : 0); ++I)
                {
                    const FCell* Owner = I ? Other : C;
                    if (Owner->Closed&EdgeBit[Dir]) continue;
                    const FCell* N = Cells.Find((I ? Adj : K)+Across[Dir]);
                    if (!N || N->bBlocked || N->Top<0 || (N->Closed&EdgeBit[Dir^1]) || N->Motion==2) continue;
                    const int32 S = Start^(I<<(D/2));
                    const float A = Point(N->Top,S).Z, B = Point(N->Top,S+Step).Z;
                    if ((End ? A : B)!=(End ? H1 : H0) || FMath::Abs(B-A)>55.f) continue;
                    const float Next = Slope(Delta,B-A);
                    if (bFound && Next!=T) return Delta;
                    T = Next;
                    bFound = true;
                }
                // Roll a descending lip down into its own open falling face.
                // Both incident cells must have the same drop, a free rim and
                // no continuation. Keep every original corner fixed.
                const auto OpenLip = [&](const FCell& Cell)
                {
                    return Cell.Lip() && Cell.Sides[Dir]>=0 && !(Cell.Closed&EdgeBit[Dir]);
                };
                if (!bFound && (End ? Delta<0 : Delta>0) && OpenLip(*C) &&
                    (!Other || (OpenLip(*Other) && Other->Drop==C->Drop)))
                {
                    T += FMath::Clamp(Delta*1.4f,-25.f,25.f);
                    if (FMath::Abs(Delta)>=4.f && C->Pour==Dir && (!Other || Other->Pour==Dir))
                        Roll = End ? 1 : -1;
                }
                return T;
            };
            return {Tangent(0)-Delta,Tangent(1)-Delta,Roll};
        }

        // Two exposed edges must meet above and below a corner. Use the
        // physical grid node so both faces and their back sides move together.
        FVector3f Ring(FIntVector Node) const
        {
            if (Node.X<=0 || Node.X>=16 || Node.Y<=-16 || Node.Y>=0 || Node.Z<0 || Node.Z>16)
                return FVector3f::ZeroVector;
            FIntVector Inward = FIntVector::ZeroValue;
            int32 Count = 0, Distance = INDEX_NONE, Remaining = MAX_int32;
            for (int32 J=0; J<=1; ++J)
            for (int32 I=0; I<=1; ++I)
            {
                const FIntVector Key = Node-FIntVector(I,J,0);
                const FCell* Up = Cells.Find(Key);
                const FCell* Down = Cells.Find(Key-FIntVector(0,0,1));
                if (!Up && !Down) continue;
                for (const int32 D : {I,2+J})
                {
                    if ((!Up || Up->Sides[D]<0) && (!Down || Down->Sides[D]<0)) continue;
                    const int32 End = D<2 ? J : I;
                    if (Node.Z==0 || Node.Z==16)
                    {
                        // The mesh stops at the section plane, but the MC
                        // falling-column scan includes a 16-cell halo. Only
                        // continue a real open fall, never a lip or a toe.
                        // Saturate the two distances before that halo ends:
                        // both workers derive the same speed and toe fade.
                        const FCell* Here = Node.Z==0 ? Up : Down;
                        if (!Here || Here->Sides[D]<0 || Here->bBlocked || Here->Motion!=2 || (Here->Closed&EdgeBit[D]) ||
                            (Up ? !Here->To : !Here->From)) return FVector3f::ZeroVector;
                        if (FMath::Abs(Point(Here->Sides[D],(Up ? 0 : 2)+End).Z-Offset.Z-Node.Z*Span)>.2f)
                            return FVector3f::ZeroVector;
                        const int32 From = FMath::Min(14,int32(Here->From)+(Up ? 1 : 0));
                        if (Distance!=INDEX_NONE && Distance!=From) return FVector3f::ZeroVector;
                        Distance = From;
                        Remaining = FMath::Min(Remaining,int32(Here->To)+(Up ? 0 : 1));
                        Inward -= Across[D];
                        ++Count;
                        continue;
                    }
                    if (!Up || !Down || Up->bBlocked || Down->bBlocked ||
                        Up->Sides[D]<0 || Down->Sides[D]<0 || ((Up->Closed|Down->Closed)&EdgeBit[D]) ||
                        Down->Motion!=2 || (!Up->Lip() && Up->Motion!=2) ||
                        Down->Drop<1 || (Up->Lip() ? Down->From!=0 : Down->From!=Up->From+1)) return FVector3f::ZeroVector;
                    if (FMath::Abs(Point(Up->Sides[D],End).Z-Offset.Z-Node.Z*Span)>.2f ||
                        FMath::Abs(Point(Down->Sides[D],2+End).Z-Offset.Z-Node.Z*Span)>.2f)
                        return FVector3f::ZeroVector;
                    if (Distance!=INDEX_NONE && Distance!=Down->From) return FVector3f::ZeroVector;
                    Distance = Down->From;
                    Remaining = FMath::Min(Remaining,int32(Down->To)+1);
                    Inward -= Across[D];
                    ++Count;
                }
            }
            if (Count!=2 || Inward==FIntVector::ZeroValue) return FVector3f::ZeroVector;
            // A*v = const, with the same acceleration and speed cap as the
            // falls material. Clamp radius change to preserve the water core.
            const float Speed = FMath::Min(15.f,FMath::Sqrt(1.6f*1.6f+16.f*(Distance+.24f)));
            const float Pull = FMath::Min(6.5f,10.f*(1.f-FMath::Sqrt(1.6f/Speed))) *
                FMath::Min(1.f,Remaining*.7f);
            return FVector3f(FMath::Clamp(Inward.X,-1,1)*Pull,FMath::Clamp(Inward.Y,-1,1)*Pull,0.f);
        }

        FShape Shape(int32 Q) const
        {
            FShape S{};
            const FFace& F = Faces[Q];
            if (!F.bValid) return S;
            const FCell* C = Cells.Find(F.Cell);
            if (!C || C->bBlocked) return S;
            if (F.Side<0)
            {
                if (!C->Running()) return S;
                for (int32 D=0; D<4; ++D)
                {
                    S.Edges[D] = Edge(F.Cell,D);
                    if (S.Edges[D].A!=0 || S.Edges[D].B!=0) S.Rows=Steps;
                }
                const float Twist = Point(Q,0).Z+Point(Q,3).Z-Point(Q,1).Z-Point(Q,2).Z;
                if (FMath::Abs(Twist)>.5f && FMath::Abs(Twist)<32.f) S.Rows=Steps;
            }
            else if (!(C->Closed&EdgeBit[F.Side]))
            {
                S.Edges[3] = Edge(F.Cell,F.Side);
                if (S.Edges[3].A!=0 || S.Edges[3].B!=0) S.Rows=1;
                if (C->Motion==2 || C->Lip())
                {
                    S.bFall = true;
                    for (int32 I=0; I<4; ++I)
                    {
                        FIntVector N = F.Cell;
                        N[F.Side/2] += F.Side&1;
                        N[1-F.Side/2] += I&1;
                        N.Z += I>>1;
                        if (FMath::Abs(Point(Q,I).Z-Offset.Z-N.Z*Span)>.2f) continue;
                        S.Shift[I] = Ring(N);
                        if (!S.Shift[I].IsZero()) S.Rows=Steps;
                    }
                }
            }
            return S;
        }

        FVector3f Sample(int32 Q, const FShape& S, float U, float V, float& Peak) const
        {
            const auto Mix = [](FVector3f A, FVector3f B, float T) { return A*(1-T)+B*T; };
            const FVector3f A = Point(Q,0), B = Point(Q,1), C = Point(Q,2), D = Point(Q,3);
            const FVector3f Base = Mix(Mix(A,B,U),Mix(C,D,U),V);
            FVector3f P = Base;
            // The exposed side uses the same canonical top edge. Leave the
            // bottom of the wall in place to meet the next falling cell.
            if (Faces[Q].Side<0)
            {
                P.X += (1-V)*S.Edges[2].Bend(U)+V*S.Edges[3].Bend(U);
                P.Y += (1-U)*S.Edges[0].Bend(V)+U*S.Edges[1].Bend(V);
            }
            else P[1-Faces[Q].Side/2] += V*S.Edges[3].Bend(U);
            // Coons patch with monotonic height edges. Clamp the interior so
            // crossing edge slopes cannot create a dry lip.
            P.Z += (1-U)*S.Edges[0].At(V)+U*S.Edges[1].At(V)+
                   (1-V)*S.Edges[2].At(U)+V*S.Edges[3].At(U);
            P.Z = FMath::Clamp(P.Z,FMath::Min(FMath::Min(A.Z,B.Z),FMath::Min(C.Z,D.Z)),
                FMath::Max(FMath::Max(A.Z,B.Z),FMath::Max(C.Z,D.Z)));
            if (S.bFall)
            {
                const float T = V*V*(3-2*V);
                P += Mix(Mix(S.Shift[0],S.Shift[1],U),Mix(S.Shift[2],S.Shift[3],U),T);
            }
            // Compare to the original triangulation, including the height
            // difference between a twisted quad and its bilinear patch.
            const bool bMainDiagonal = (Faces[Q].V[0]&1)==0;
            const float OriginalZ = bMainDiagonal
                ? A.Z+(B.Z-A.Z)*U+(C.Z-A.Z)*V+(A.Z+D.Z-B.Z-C.Z)*FMath::Min(U,V)
                : A.Z+(B.Z-A.Z)*U+(C.Z-A.Z)*V+(A.Z+D.Z-B.Z-C.Z)*FMath::Max(U+V-1,0.f);
            Peak = FMath::Max(Peak,(P-FVector3f(Base.X,Base.Y,OriginalZ)).Size());
            return P;
        }
    };


    struct FVertex
    {
        FVector3f P;
        FTerrainUVs UV;
        FColor Color;
        FTangents Basis;
    };

    void Append(FLayerData& Out, const FFaceData& Metadata, const FVertex& A, const FVertex& B,
        const FVertex& C, const FVertex& D)
    {
        Out.WetFaces.Add({Out.Positions.Num()/4,Metadata});
        for (const FVertex* V : {&A,&B,&C,&D})
        {
            Out.Positions.Add(V->P);
            Out.UVs.Add(V->UV);
            Out.Colors.Add(V->Color);
            Out.Tangents.Add(V->Basis);
        }
    }

    // Atlas endpoints are already rounded inwards. Convex interpolation
    // of integer codes cannot bleed into the next sprite.
    void Interpolate(const FLayerData& Source, int32 Q, const FFace& F, float U, float V, FVertex& Out)
    {
        const int32 A=Q*4+F.V[0], B=Q*4+F.V[1], C=Q*4+F.V[2], D=Q*4+F.V[3];
        const auto Read = [&](auto Channel)
        {
            return FMath::RoundToInt((Channel(A)*(1-U)+Channel(B)*U)*(1-V)+
                (Channel(C)*(1-U)+Channel(D)*U)*V);
        };
        const auto& UV = Source.UVs;
        const auto& Col = Source.Colors;
        Out.UV = {uint16(Read([&](int32 I){return UV[I].U;})),uint16(Read([&](int32 I){return UV[I].V;})),
            uint16((UV[A].BlockLight&0xf000) | (Read([&](int32 I){return (UV[I].BlockLight>>7)&15;})<<7)),
            uint16(Read([&](int32 I){return UV[I].SkyLight;}))};
        Out.Color = FColor(uint8(Read([&](int32 I){return Col[I].R;})),
            uint8(Read([&](int32 I){return Col[I].G;})),uint8(Read([&](int32 I){return Col[I].B;})),
            uint8(Col[A].A & ~64));
    }

    FTangents Basis(const FVertex& L, const FVertex& R, const FVertex& B, const FVertex& T,
        bool bReverse, bool bVerticalX, bool bVerticalY)
    {
        FVector3f X=R.P-L.P, Y=T.P-B.P;
        // A one-sided secant at the last sample underestimates the turn,
        // especially at the 2-column budget. Use the analytic endpoint axis.
        if (bVerticalX && FMath::Abs(X.Z)>.01f) X.X=X.Y=0.f;
        if (bVerticalY && FMath::Abs(Y.Z)>.01f) Y.X=Y.Y=0.f;
        const FVector3f N = (bReverse ? X.Cross(Y) : Y.Cross(X)).GetSafeNormal();
        const float Du=R.UV.U-L.UV.U, Dv=R.UV.V-L.UV.V;
        const float Eu=T.UV.U-B.UV.U, Ev=T.UV.V-B.UV.V;
        const float Det = Du*Ev-Dv*Eu;
        FVector3f Tangent = X.GetSafeNormal();
        FVector3f Bitangent = Y;
        if (Det!=0)
        {
            Tangent = ((X*Ev-Y*Dv)/Det).GetSafeNormal();
            Bitangent = (Y*Du-X*Eu)/Det;
        }
        const float Sign = FVector3f::DotProduct(N.Cross(Tangent),Bitangent)<0 ? -1.f : 1.f;
        return {FPackedNormal(Tangent),FPackedNormal(FVector4f(N.X,N.Y,N.Z,Sign))};
    }

    void Refine(const FSurface& Mesh, int32 Q, const FShape& S, int32 Columns, FLayerData& Out, float& Peak)
    {
        const FFace& F = Mesh.Faces[Q];
        FVertex Grid[Steps+1][Steps+1];
        for (int32 J=0; J<=S.Rows; ++J)
        for (int32 I=0; I<=Columns; ++I)
        {
            const float U=float(I)/Columns, V=float(J)/S.Rows;
            auto& A = Grid[J][I];
            A.P = Mesh.Sample(Q,S,U,V,Peak);
            Interpolate(Mesh.Source,Q,F,U,V,A);
        }
        for (int32 J=0; J<=S.Rows; ++J)
        for (int32 I=0; I<=Columns; ++I)
        {
            const int32 EndX = I==0 ? -1 : I==Columns ? 1 : 0;
            const int32 EndY = J==0 ? -1 : J==S.Rows ? 1 : 0;
            const bool bVerticalX = F.Side<0 && EndX &&
                (J==S.Rows || S.Edges[2].Roll==EndX) && (J==0 || S.Edges[3].Roll==EndX);
            const bool bVerticalY = F.Side<0 && EndY &&
                (I==Columns || S.Edges[0].Roll==EndY) && (I==0 || S.Edges[1].Roll==EndY);
            Grid[J][I].Basis = Basis(Grid[J][FMath::Max(I-1,0)],Grid[J][FMath::Min(I+1,Columns)],
                Grid[FMath::Max(J-1,0)][I],Grid[FMath::Min(J+1,S.Rows)][I],F.bReverse,bVerticalX,bVerticalY);
        }
        const auto& Record = Mesh.Source.WetFaces[Q].Data;
        for (int32 J=0; J<S.Rows; ++J)
        for (int32 I=0; I<Columns; ++I)
        {
            const auto& A=Grid[J][I]; const auto& B=Grid[J][I+1];
            const auto& C=Grid[J+1][I]; const auto& D=Grid[J+1][I+1];
            if (F.bReverse) Append(Out,Record,A,C,D,B);
            else Append(Out,Record,A,B,D,C);
        }
    }
}

bool Rebuild(McTerrain::FSectionData& Data, const FVector3f& Offset, const FIntVector& Section)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftWaterCurves);
    auto& Input = Data.Layers[McTerrain::Water];
    const int32 Count = Input.WetFaces.Num();
    if (Data.WaterSource || !Count || Count>MaxSourceQuads || Input.Positions.Num()!=4*Count ||
        Input.Colors.Num()!=4*Count || Input.UVs.Num()!=4*Count || Input.Tangents.Num()!=4*Count) return false;
    bool bCandidate = false;
    for (int32 Q=0; Q<Count; ++Q)
    {
        const auto& R = Input.WetFaces[Q];
        if (R.Quad!=Q) return false;
        bCandidate |= !R.Data.Words[4] && ((R.Data.Words[0]&12)!=0 || uint8(R.Data.Words[3])>0);
    }
    if (!bCandidate) return false;
    FSurface Mesh(Input,Offset);
    Mesh.Collect();
    Mesh.LockContacts(Data);
    TArray<FShape> Shapes;
    Shapes.Reserve(Count);
    int32 Tops=0, Sides=0, Falls=0, Extra=0;
    for (int32 Q=0; Q<Count; ++Q)
    {
        const FShape& S = Shapes.Add_GetRef(Mesh.Shape(Q));
        if (!S.Rows) continue;
        if (Mesh.Faces[Q].Side<0) ++Tops;
        else if (S.bFall) ++Falls;
        else ++Sides;
        Extra += S.Rows*Steps-1;
    }
    if (!Extra) return false;
    // Reduce both horizontal axes together, including the rims of the
    // falling sheets. Keep all four samples along the vertical fall.
    int32 Columns = Steps;
    if (Extra > MaxExtraQuads)
    {
        Columns = Steps/2;
        Extra = 0;
        for (int32 Q=0; Q<Count; ++Q)
        {
            FShape& S = Shapes[Q];
            if (!S.Rows) continue;
            if (Mesh.Faces[Q].Side<0) S.Rows=Columns;
            Extra += S.Rows*Columns-1;
            if (Extra>MaxExtraQuads) return false;
        }
    }
    McTerrain::FLayerData Render;
    Render.Positions.Reserve((Count+Extra)*4);
    Render.UVs.Reserve((Count+Extra)*4);
    Render.Tangents.Reserve((Count+Extra)*4);
    Render.Colors.Reserve((Count+Extra)*4);
    Render.WetFaces.Reserve(Count+Extra);
    float Peak = 0;
    for (int32 Q=0; Q<Count; ++Q)
    {
        if (Shapes[Q].Rows)
        {
            Refine(Mesh,Q,Shapes[Q],Columns,Render,Peak);
            continue;
        }
        Render.WetFaces.Add({Render.Positions.Num()/4,Input.WetFaces[Q].Data});
        Render.Positions.Append(&Input.Positions[4*Q],4);
        Render.UVs.Append(&Input.UVs[4*Q],4);
        Render.Colors.Append(&Input.Colors[4*Q],4);
        Render.Tangents.Append(&Input.Tangents[4*Q],4);
    }
    // Preserve the original bounds including the displacement allowance
    // of untouched flat water. A contraction only moves into its own cell.
    auto Original = MakeShared<McTerrain::FLayerData,ESPMode::ThreadSafe>();
    Original->Positions = MoveTemp(Input.Positions);
    Original->WetFaces = MoveTemp(Input.WetFaces);
    Original->Colors = MoveTemp(Input.Colors);
    Data.WaterSource = MoveTemp(Original);
    Input = MoveTemp(Render);
#if !UE_BUILD_SHIPPING
    if (FParse::Param(FCommandLine::Get(),TEXT("BridgeFallsAudit")))
        UE_LOG(LogTemp,Display,TEXT("WaterCurves section=%d,%d,%d top=%d side=%d fall=%d extra=%d maxCm=%.3f columns=%d"),
            Section.X,Section.Y,Section.Z,Tops,Sides,Falls,Extra,Peak,Columns);
#endif
    return true;
}
}
