#include "ClipmapExternalLodData.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

namespace MinecraftVoxelClipmap
{
namespace VoxyFoliageTests
{
constexpr uint32 LeafTint = 0xff619961u;

static FExternalLodDictionary MakeDictionary()
{
    FExternalLodDictionary Result;
    for (uint32 Id : {1u, 2u, 3u})
    {
        auto Model = MakeShared<FExternalLodVoxyModel, ESPMode::ThreadSafe>();
        Model->Id = Model->GpuSlot = uint16(Id);
        // Biome-tinted cutout leaf, opaque trunk, then a translucent neighbor.
        Model->FlagsA = Id == 1 ? 11 : Id == 2 ? 8 : 4;
        Model->Metadata = Id == 1 ? (1ull << 53) | (1ull << 48) | 0x040404040404ull
            : Id == 2 ? (1ull << 54) | 0x050505050505ull : (1ull << 49);
        for (auto& Face : Model->Faces) Face = 0xf0f0u | (Id == 1 ? 1u << 22 : 0u);
        Result.Voxy.Models.Add(Id, Model);
        Result.Voxy.Bindings.Add(Id, Id);
    }
    Result.Blocks.Add(1, TEXT("minecraft:oak_leaves[distance=2]"));
    Result.Voxy.Tints.Add(FExternalLodVoxyModelCatalog::TintKey(1, 1), LeafTint);
    return Result;
}

static FExternalLodPage MakePage(uint8 Detail)
{
    FExternalLodPage Page;
    Page.Key = {{-128, -128, -128}, Detail};
    Page.Width = Page.Depth = 32;
    Page.Height = 32 << Detail;
    Page.Columns.Init({0, ExternalLodMissingColumn}, 1024);
    return Page;
}

// Compare each oriented unit of the surviving parent's surface against a
// separate voxel-occupancy oracle. No child or water mesh can hide a missing face.
static bool CheckCut(const FExternalLodDictionary& Dict, uint8 Detail, uint8 FineDetail, int32 Mask, int32 Kind)
{
    FExternalLodConfig Config{{TEXT("minecraft:overworld"), 15, -256, 512}, 3, EExternalLodSource::Voxy, 256};
    Config.bVoxyModels = true;
    auto Parent = MakePage(Detail);
    auto Child = MakePage(FineDetail);
    const int32 Edge = Parent.Step();
    Parent.Columns[0] = {0, 1};
    Parent.Covered = 1;
    Parent.Spans.Add({0, uint16(Edge), 1, 1, 0x1f, 1, 0});
    const auto Inside = [Edge](int32 X, int32 Z) { return X >= 0 && Z >= 0 && X < Edge && Z < Edge; };
    const auto Cut = [&](int32 X, int32 Z)
    {
        const int32 Sample = ((X >> FineDetail) & 1) + 2 * ((Z >> FineDetail) & 1);
        return Inside(X, Z) && (Mask & (1 << Sample));
    };
    for (int32 Z = 0; Z < Edge; Z += Child.Step())
        for (int32 X = 0; X < Edge; X += Child.Step())
        {
            if (!Cut(X, Z)) continue;
            const int32 Index = (Z >> FineDetail) * 32 + (X >> FineDetail);
            Child.Columns[Index] = {Child.Spans.Num(), uint16(Kind != 0)};
            ++Child.Covered;
            if (Kind == 0) continue; // known air
            const bool bWater = Kind == 4;
            Child.Spans.Add({0, uint16(Edge), bWater ? 0u : uint32(Kind), 1, 0x53, uint8(bWater ? 2 : 1), uint16(bWater ? 2048 : 0)});
        }
    const FExternalLodPage* Pages[] = {&Child, &Parent};
    const auto Mesh = BuildExternalLodPage(Config, Parent, Pages, Dict, nullptr);
    if (Mesh.UnresolvedVoxyModels || Mesh.WaterFaces) return false;
    uint16 Actual[6][4][4][4]{};
    for (const auto& Piece : Mesh.Pieces)
        for (int32 I = 0; I < Piece.Quads.Num(); I += ExternalLodQuadStride)
        {
            const auto* Q = Piece.Quads.GetData() + I;
            const uint32 Flags = Q[3].Word0;
            if (!(Flags & ExternalLodQuadVoxyLeaf) || Q[1].Word1 != LeafTint || !(Q[2].Word0 & (1u << 22))) return false;
            FVector Lo, Hi;
            DecodeExternalLodVoxyBounds(Q, Lo, Hi);
            const int32 Face = Q[3].Word1 & 7u;
            if (Face >= 6 || Lo.GetMin() < 0 || Hi.GetMax() > Edge) return false;
            const int32 N = Face / 2, U = (N + 1) % 3, V = (N + 2) % 3;
            FIntVector At(0);
            At[N] = int32(Lo[N]) - int32((Face & 1) == 0);
            if (At[N] < 0 || At[N] >= Edge) return false;
            for (At[U] = int32(Lo[U]); At[U] < int32(Hi[U]); ++At[U])
                for (At[V] = int32(Lo[V]); At[V] < int32(Hi[V]); ++At[V])
                {
                    uint16& Sample = Actual[Face][At.X][At.Y][At.Z];
                    if (Sample) return false;
                    Sample = uint16(0x100 | ((Q[3].Word1 >> 3) & 255u) | ((Flags & ExternalLodModelWaterContact) ? 0x200 : 0));
                }
        }
    for (int32 Z = 0; Z < Edge; ++Z)
        for (int32 Y = 0; Y < Edge; ++Y)
            for (int32 X = 0; X < Edge; ++X)
                for (int32 Face = 0; Face < 6; ++Face)
                {
                    FIntVector Adjacent(X, Y, Z);
                    Adjacent[Face / 2] += (Face & 1) ? -1 : 1;
                    uint16 Expected = 0;
                    if (!Cut(X, Z))
                    {
                        if (!Inside(Adjacent.X, Adjacent.Z) || Adjacent.Y < 0 || Adjacent.Y >= Edge) Expected = 0x100;
                        else if (Cut(Adjacent.X, Adjacent.Z) && Kind != 1 && Kind != 2)
                            Expected = uint16(0x100 | (Kind ? 0x53 : 0) | (Kind == 4 && Y < Edge - 1 ? 0x200 : 0));
                    }
                    if (Actual[Face][X][Y][Z] != Expected) return false;
                }
    return true;
}

// The lower face of each of two vertically separated leaf clusters touches a
// different layer. Only the bottom cluster inherits the finer samples.
static bool CheckCaps(const FExternalLodDictionary& Dict, uint8 Detail)
{
    FExternalLodConfig Config{{TEXT("minecraft:overworld"), 15, -256, 512}, 3, EExternalLodSource::Voxy, 256};
    Config.bVoxyModels = true;
    auto Parent = MakePage(Detail);
    Parent.Key.Origin = {-512, 0, -512};
    auto Fine = MakePage(0);
    Fine.Key.Origin = Parent.Key.Origin;
    const int32 Step = Parent.Step();
    Parent.Columns[0] = {0, 2};
    Parent.Covered = 1;
    Parent.Spans.Add({0, uint16(32 + 2 * Step), 1, 1, 0x1f, 1, 0});
    Parent.Spans.Add({uint16(32 + 3 * Step), uint16(32 + 4 * Step), 1, 1, 0x1f, 1, 0});
    Fine.Covered = Fine.NumColumns();
    for (int32 I = 0; I < Fine.NumColumns(); ++I)
    {
        Fine.Columns[I] = {I, 1};
        const bool bTrunk = I % 5 == 0;
        Fine.Spans.Add({31, 32, bTrunk ? 2u : 0u, 1, uint8(I), uint8(bTrunk), 0});
    }
    const FExternalLodPage* Pages[] = {&Fine, &Parent};
    const auto Mesh = BuildExternalLodPage(Config, Parent, Pages, Dict, nullptr);
    int32 Lower[16][16]{}, UpperArea = 0;
    for (const auto& Piece : Mesh.Pieces)
        for (int32 I = 0; I < Piece.Quads.Num(); I += ExternalLodQuadStride)
        {
            const auto* Q = Piece.Quads.GetData() + I;
            if ((Q[3].Word1 & 7u) != uint32(EFace::NegativeY)) continue;
            FVector Lo, Hi;
            DecodeExternalLodVoxyBounds(Q, Lo, Hi);
            const int32 Light = (Q[3].Word1 >> 3) & 255;
            if (Lo.Y == 32 + 3 * Step && Light == 0) UpperArea += int32((Hi.X - Lo.X) * (Hi.Z - Lo.Z));
            else if (Lo.Y == 32 && Lo.X >= 0 && Lo.Z >= 0 && Hi.X <= Step && Hi.Z <= Step)
            {
                for (int32 Z = int32(Lo.Z); Z < Hi.Z; ++Z)
                    for (int32 X = int32(Lo.X); X < Hi.X; ++X)
                    {
                        if (Lower[Z][X]) return false;
                        Lower[Z][X] = Light + 1;
                    }
            }
            else return false;
        }
    for (int32 Z = 0; Z < Step; ++Z)
        for (int32 X = 0; X < Step; ++X)
        {
            const int32 Index = 32 * Z + X;
            if (Lower[Z][X] != (Index % 5 ? uint8(Index) + 1 : 0)) return false;
        }
    return UpperArea == Step * Step;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalVoxyFoliageTest, "MinecraftVoxelClipmap.ExternalLod.VoxyModels.Foliage",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalVoxyFoliageTest::RunTest(const FString&)
{
    const auto Dict = VoxyFoliageTests::MakeDictionary();
    for (uint8 Detail : {1, 2})
        for (uint8 Fine = 0; Fine < Detail; ++Fine)
            for (int32 Mask = 0; Mask < 16; ++Mask)
                for (int32 Kind = 0; Kind < 5; ++Kind)
                    if (!VoxyFoliageTests::CheckCut(Dict, Detail, Fine, Mask, Kind))
                    {
                        AddError(FString::Printf(TEXT("Native leaf boundary mismatch d%u/d%u mask=%d neighbor=%d"),
                            uint32(Detail), uint32(Fine), Mask, Kind));
                        return false;
                    }
    for (uint8 Detail : {1, 2, 3, 4})
        TestTrue(TEXT("Fine light and trunk coverage stop at the first leaf cluster"), VoxyFoliageTests::CheckCaps(Dict, Detail));
    return !HasAnyErrors();
}
}
#endif
