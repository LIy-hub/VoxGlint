#include "BridgeWaterCurves.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "McTerrainRegionComponent.h"
#include "Misc/AutomationTest.h"

namespace WaterCurveTests
{
    using namespace McTerrain;

    const FIntVector Section(-7, 4, 9);
    const FVector3f Offset(1600, -3200, 9600);

    // Work in section-local MC centimetres. The decode stream reflects MC X.
    FVector3f Local(const FVector3f& P)
    {
        const FVector3f D = P - Offset;
        return {-D.Y, D.Z, D.X};
    }

    void AddPair(FSectionData& Data, const FFaceData& Face, const FVector3f& A, const FVector3f& B,
        const FVector3f& C, const FVector3f& D)
    {
        FLayerData& L = Data.Layers[Water];
        const FVector3f Corners[] = {A, B, C, D};
        for (int32 Side = 0; Side < 2; ++Side)
        {
            const int32 Start = L.Positions.Num();
            L.WetFaces.Add({Start / 4, Face});
            for (int32 I = 0; I < 4; ++I)
            {
                const int32 K = Side ? 3 - I : I;
                const FVector3f& P = Corners[K];
                const FVector3f Q = Offset + FVector3f(P.Z, -P.X, P.Y);
                L.Positions.Add(Q);
                Data.Bounds += FVector(Q);
                L.UVs.Add({uint16(K == 1 || K == 2 ? 24000 : 22000), uint16(K >= 2 ? 16000 : 14000), 128, 65535});
                const uint8 Mode = uint8(Face.Words[0]);
                L.Colors.Add(FColor(64, 118, 228, uint8(Mode | (Mode == 16 ? 64 : 0) | (Face.Words[4] ? 128 : 0))));
            }
            const FVector3f T = (L.Positions[Start + 1] - L.Positions[Start]).GetSafeNormal();
            const FVector3f N = FVector3f::CrossProduct(L.Positions[Start + 3] - L.Positions[Start], T).GetSafeNormal();
            const FTangents Basis{FPackedNormal(T), FPackedNormal(FVector4f(N.X, N.Y, N.Z, Side ? 1.f : -1.f))};
            for (int32 I = 0; I < 4; ++I) L.Tangents.Add(Basis);
        }
    }

    void Channel(FSectionData& Data, bool bStill = false, bool bProfile = false)
    {
        constexpr int32 Heights[] = {80, 70, 45, 35};
        for (int32 I = 0; I < 3; ++I)
        {
            const float X = 400.f + I * 100.f;
            const float A = bStill ? 80.f : float(Heights[I]);
            const float B = bStill ? 80.f : float(Heights[I + 1]);
            const uint32 Left = FMath::RoundToInt(A * .64f), Right = FMath::RoundToInt(B * .64f);
            FFaceData F{};
            F.Words[0] = bStill ? 0x0810u : (4u | (uint32(7 - I) << 8) | (127u << 16));
            F.Words[1] = bStill ? 0x10000u : 0x119c0u;
            F.Words[2] = Left | (Right << 8) | (Left << 16) | (Right << 24);
            F.Words[4] = bProfile ? 1u : 0u;
            AddPair(Data, F, {X, 400+A, 600}, {X, 400+A, 700}, {X+100, 400+B, 700}, {X+100, 400+B, 600});
            F.Words[0] |= 1u;
            AddPair(Data, F, {X, 400+A, 600.1f}, {X+100, 400+B, 600.1f}, {X+100, 400, 600.1f}, {X, 400, 600.1f});
            AddPair(Data, F, {X+100, 400+B, 699.9f}, {X, 400+A, 699.9f}, {X, 400, 699.9f}, {X+100, 400, 699.9f});
        }
    }

    void Column(FSectionData& Data, bool bGlass = false, uint32 Start=0, uint32 End=6, float LipHeight=1000.f)
    {
        for (uint32 FromLip = Start; FromLip < End; ++FromLip)
        {
            const float H = LipHeight - float(FromLip) * 100.f;
            FFaceData F{};
            F.Words[0] = (bGlass ? 42u : 41u) | (8u << 8);
            F.Words[1] = 0x120ffu;
            F.Words[2] = 0x40404040u;
            F.Words[3] = 6u | (FromLip << 16) | ((5u - FromLip) << 24);
            AddPair(Data, F, {600,H,600.1f}, {700,H,600.1f}, {700,H-100,600.1f}, {600,H-100,600.1f});
            AddPair(Data, F, {699.9f,H,600}, {699.9f,H,700}, {699.9f,H-100,700}, {699.9f,H-100,600});
            AddPair(Data, F, {700,H,699.9f}, {600,H,699.9f}, {600,H-100,699.9f}, {700,H-100,699.9f});
            AddPair(Data, F, {600.1f,H,700}, {600.1f,H,600}, {600.1f,H-100,600}, {600.1f,H-100,700});
        }
    }

    template<typename T>
    bool Identical(const TArray<T>& A, const TArray<T>& B)
    {
        return A.Num() == B.Num() && (A.IsEmpty() || !FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * sizeof(T)));
    }

    bool SameSource(const FLayerData& A, const FLayerData& B)
    {
        return A.Positions == B.Positions && A.Colors == B.Colors && Identical(A.WetFaces, B.WetFaces);
    }

    bool CheckSurface(FAutomationTestBase& Test, const FLayerData& Original, const FLayerData& L, bool bColumn)
    {
        const int32 Count = L.Positions.Num();
        if (!Test.TestTrue(TEXT("All streams address the same nonempty set of quads"),
            Count > 0 && Count == L.WetFaces.Num() * 4 && Count == L.Colors.Num() &&
            Count == L.UVs.Num() && Count == L.Tangents.Num())) return false;

        struct FEdge { FVector3f A, B; };
        TArray<FEdge> Interior;
        bool bDeformed = false;
        int32 FrontCount = 0;
        for (int32 Q = 0; Q < L.WetFaces.Num(); ++Q)
        {
            const auto& Record = L.WetFaces[Q];
            const FVector3f* V = L.Positions.GetData() + Q * 4;
            const FVector3f Center = Local((V[0] + V[1] + V[2] + V[3]) * .25f);
            const uint32 Role = Record.Data.Words[0] & 3u;
            const int32 Cell = bColumn ? FMath::FloorToInt((1000.f - Center.Y) / 100.f)
                : FMath::FloorToInt((Center.X - 400.f) / 100.f);
            const int32 Source = bColumn ? 8 * Cell : 6 * Cell + (Role ? 2 : 0);
            if (Record.Quad != Q || !Original.WetFaces.IsValidIndex(Source) ||
                FMemory::Memcmp(&Record.Data, &Original.WetFaces[Source].Data, sizeof(FFaceData)))
            {
                Test.AddError(FString::Printf(TEXT("Quad %d lost its original cell, role or metadata"), Q));
                return false;
            }
            const FVector3f N = FVector3f::CrossProduct(V[2] - V[0], V[1] - V[0]);
            const FVector3f Out = Role == 0 ? FVector3f::UpVector :
                FVector3f(Center.Z - 650.f, bColumn ? 650.f - Center.X : 0.f, 0.f);
            for (int32 I = 0; I < 4; ++I)
            {
                const int32 Index = Q * 4 + I;
                if (L.Colors[Index] != Original.Colors[Source * 4] || L.UVs[Index].BlockLight != 128 ||
                    L.UVs[Index].SkyLight != 65535 || V[I].ContainsNaN())
                {
                    Test.AddError(FString::Printf(TEXT("Invalid position, tint, flags or lighting on vertex %d"), Index));
                    return false;
                }
            }
            if (FVector3f::DotProduct(N, Out) <= 0.f) continue;
            ++FrontCount;
            const bool bReverse = L.WetFaces.ContainsByPredicate([&](const FIndexedFaceData& Other)
            {
                if (!L.WetFaces.IsValidIndex(Other.Quad) || Other.Quad == Q ||
                    FMemory::Memcmp(&Record.Data, &Other.Data, sizeof(FFaceData))) return false;
                const FVector3f* R = L.Positions.GetData() + 4 * Other.Quad;
                for (int32 K = 0; K < 4; ++K)
                    if (V[0].Equals(R[K], .001f) && V[1].Equals(R[(K+3)%4], .001f) &&
                        V[2].Equals(R[(K+2)%4], .001f) && V[3].Equals(R[(K+1)%4], .001f)) return true;
                return false;
            });
            if (!Test.TestTrue(TEXT("Every front quad has a matching reverse winding"), bReverse)) return false;
            for (int32 I = 0; I < 4; ++I)
            {
                const FVector3f P = Local(V[I]), B = Local(V[(I+1)%4]);
                if (bColumn)
                {
                    bDeformed |= FMath::Max(FMath::Abs(P.X-650.f), FMath::Abs(P.Z-650.f)) < 49.8f;
                }
                else if (!Role)
                {
                    constexpr float H[] = {480, 470, 445, 435};
                    const float T = (P.X - 400.f - 100.f * Cell) / 100.f;
                    bDeformed |= FMath::Abs(P.Y - FMath::Lerp(H[Cell], H[Cell+1], T)) > .01f;
                }
                const auto On = [](float A, float D, float Plane)
                {
                    return FMath::IsNearlyEqual(A, Plane, .15f) && FMath::IsNearlyEqual(D, Plane, .15f);
                };
                if (On(P.Y,B.Y,400) || (bColumn ? On(P.Y,B.Y,1000) : (On(P.X,B.X,400) || On(P.X,B.X,700)))) continue;
                // Cancel only oppositely directed pairs. A T-junction leaves unmatched edges.
                const int32 Match = Interior.IndexOfByPredicate([&](const FEdge& E)
                {
                    return E.A.Equals(B, .15f) && E.B.Equals(P, .15f);
                });
                if (Match == INDEX_NONE) Interior.Add({P, B});
                else Interior.RemoveAtSwap(Match);
            }
        }
        Test.TestEqual(TEXT("One front and one underside per surface patch"), 2 * FrontCount, L.WetFaces.Num());
        Test.TestTrue(bColumn ? TEXT("The descending column narrows") : TEXT("The slope bends beyond linear subdivision"), bDeformed);
        Test.TestEqual(TEXT("No unmatched internal, top/side or corner seams"), Interior.Num(), 0);
        for (const FVector3f& P : Original.Positions)
        {
            if (bColumn && Local(P).Y != 400.f && Local(P).Y != 1000.f) continue;
            if (!Test.TestTrue(TEXT("Source corners, lip and toe stay fixed"), L.Positions.ContainsByPredicate(
                [&](const FVector3f& Q) { return P.Equals(Q, .15f); }))) return false;
        }
        return !Test.HasAnyErrors();
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterCurvesTest, "MinecraftUEViewer.Water.Curves",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterCurvesTest::RunTest(const FString&)
{
    using namespace WaterCurveTests;
    for (bool bColumn : {false, true})
    {
        FSectionData Data;
        if (bColumn) Column(Data);
        else Channel(Data);
        const FLayerData Before = Data.Layers[Water];
        if (!TestTrue(TEXT("Eligible water is rebuilt"), BridgeWaterCurves::Rebuild(Data, Offset, Section))) return false;
        TestTrue(TEXT("The original water survives intact for resident queries"),
            Data.WaterSource && SameSource(Before, *Data.WaterSource));
        if (!CheckSurface(*this, Before, Data.Layers[Water], bColumn)) return false;
    }
    {
        // A free jet straddles the section boundary two cells below its lip.
        // Decode the sections separately, without a shared mesh or cache.
        FSectionData Upper, Lower;
        Column(Upper,false,0,2,200.f);
        Column(Lower,false,2,6,1800.f);
        if (!TestTrue(TEXT("Both halves of a split falling column are rebuilt"),
            BridgeWaterCurves::Rebuild(Upper,Offset,Section+FIntVector(0,1,0)) &&
            BridgeWaterCurves::Rebuild(Lower,Offset,Section))) return false;
        TArray<FVector3f> Boundary;
        for (const FVector3f& Vertex : Lower.Layers[Water].Positions)
        {
            const FVector3f P = Local(Vertex);
            if (P.Y==1600.f) Boundary.Add(P-FVector3f(0,1600,0));
        }
        if (!TestTrue(TEXT("The lower section reaches the seam"), !Boundary.IsEmpty())) return false;
        for (const FVector3f& Vertex : Upper.Layers[Water].Positions)
        {
            const FVector3f P = Local(Vertex);
            if (P.Y!=0.f) continue;
            if (!TestTrue(TEXT("No rebound to full block width at the section seam"),
                FMath::Max(FMath::Abs(P.X-650.f),FMath::Abs(P.Z-650.f))<48.f)) return false;
            const int32 Match = Boundary.IndexOfByPredicate([&](const FVector3f& B){ return B.Equals(P,.002f); });
            if (!TestTrue(TEXT("The upper and lower contours coincide"), Match!=INDEX_NONE)) return false;
            Boundary.RemoveAtSwap(Match);
        }
        TestTrue(TEXT("All seam vertices have a partner"), Boundary.IsEmpty());
    }
    {
        // Water flowing in MC +X with a 25 cm drop to an exposed rim.
        FSectionData Data;
        FFaceData F{};
        F.Words[0] = 4u | (4u<<8) | (127u<<16);
        F.Words[2] = 0x10201020u;
        F.Words[3] = 6;
        AddPair(Data,F,{600,450,600},{600,450,700},{700,425,700},{700,425,600});
        F.Words[0] |= 1u;
        AddPair(Data,F,{600,450,600.1f},{700,425,600.1f},{700,400,600.1f},{600,400,600.1f});
        AddPair(Data,F,{700,425,699.9f},{600,450,699.9f},{600,400,699.9f},{700,400,699.9f});
        AddPair(Data,F,{699.9f,425,600},{699.9f,425,700},{699.9f,400,700},{699.9f,400,600});
        if (!TestTrue(TEXT("Open lip is refined"), BridgeWaterCurves::Rebuild(Data,Offset,Section))) return false;
        const FLayerData& L = Data.Layers[Water];
        bool bTurn = false, bEnd = false;
        for (int32 Index=0; Index<L.Positions.Num(); ++Index)
        {
            if (L.WetFaces[Index/4].Data.Words[0]&3u) continue;
            const FVector3f P = Local(L.Positions[Index]);
            if (P.X>695.f && P.X<700.f && P.Y>430.f)
            {
                bTurn = true;
                if (P.Z==600.f || P.Z==700.f)
                    TestTrue(TEXT("The exposed side follows the turned top"), L.Positions.ContainsByPredicate(
                        [&](const FVector3f& V){ const FVector3f B=Local(V); return B.Equals(P,.15f) && B.Z!=P.Z; }));
            }
            if (P.X==700.f)
            {
                bEnd = true;
                TestEqual(TEXT("The waterline stays at the original corner"),P.Y,425.f);
                TestTrue(TEXT("The final tangent turns into the vertical face"),
                    FMath::Abs(L.Tangents[Index].Z.ToFVector3f().Y)>.99f);
            }
        }
        TestTrue(TEXT("The slope turns vertically before its fixed endpoint"),bTurn && bEnd);
    }
    for (const int32 Count : {6, 13})
    {
        FSectionData Data;
        FLayerData& L = Data.Layers[Water];
        for (int32 I=0; I<Count; ++I)
        {
            const int32 Start = L.Positions.Num();
            Column(Data);
            const FVector3f Shift(300.f*(I%4)-400.f,400.f-300.f*(I/4),0.f);
            for (int32 J=Start; J<L.Positions.Num(); ++J) L.Positions[J] += Shift;
        }
        const FLayerData Original = L;
        const bool bRebuilt = BridgeWaterCurves::Rebuild(Data, Offset, Section);
        if (Count == 6)
        {
            TestTrue(TEXT("Dense sheets retain curvature within the budget"), bRebuilt);
            TestEqual(TEXT("All six columns share the 2 x 4 subdivision"), L.WetFaces.Num(), 6*48*8);
        }
        else
        {
            TestFalse(TEXT("Excessive sheets reject the whole section"), bRebuilt);
            TestTrue(TEXT("No partial subdivision survives budget rejection"), !Data.WaterSource && SameSource(Original,L));
        }
    }
    for (int32 Case = 0; Case < 3; ++Case)
    {
        FSectionData Data;
        if (Case == 0) Column(Data, true);
        else Channel(Data, Case == 1, Case == 2);
        const FLayerData& L = Data.Layers[Water];
        const FLayerData Before = L;
        TestFalse(TEXT("Glass, still water and profile-owned surfaces stay at G1"),
            BridgeWaterCurves::Rebuild(Data, Offset, Section));
        TestTrue(TEXT("Rejected geometry leaves every stream unchanged and retains no extra copy"),
            !Data.WaterSource && SameSource(Before, L) && Identical(Before.UVs, L.UVs) && Identical(Before.Tangents, L.Tangents));
    }
    return !HasAnyErrors();
}
#endif
