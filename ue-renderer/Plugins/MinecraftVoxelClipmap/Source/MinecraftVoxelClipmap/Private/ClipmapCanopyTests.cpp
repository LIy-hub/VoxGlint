#include "ClipmapBuild.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ClipmapHeightMorph.h"
#include "MinecraftAnvil.h"
#include "Misc/AutomationTest.h"
#include "VoxelPyramidStore.h"

namespace MinecraftVoxelClipmap
{
static bool BuildCanopyFixture(const FPyramidBrick& Brick, uint8 Lod, FBuildResult& Result,
    TArray<int32>* Cuts = nullptr)
{
    const int32 Span = TileEdge << Lod;
    FLayout Layout;
    Layout.NumBands = 0;
    Layout.MinY = 0;
    Layout.Height = Span;
    Layout.bHasSky = true;
    FWorkingTile& Tile = Layout.Tiles.AddDefaulted_GetRef();
    Tile.Key = {FIntVector(-1, 0, -1), Lod};
    Tile.Origin = {-Span, 0, -Span};
    DecodePyramidBrick(Brick, Tile, FIntRect(-Span, -Span, 0, 0), true, true, Result.Stats);
    Result.Settings.Backend = EClipmapBackend::PackedArena;
    FBuildMemoryTracker Memory{Result};
    Memory.Bytes.TileMaterialBytes = Tile.Cells.GetAllocatedSize();
    FMeshScratch Scratch;
    if (!MeshTile(Layout, Tile, Scratch, Memory) || Result.Tiles.Num() != 1 || !Result.Tiles[0].Packed.IsValid()) return false;
    if (Cuts)
    {
        for (int32 I = 0; I < TileCells; ++I)
            if ((GetPyramidLeafCoverage(Brick.At(I)) || GetPyramidLogShape(Brick.At(I)))
                && Scratch.Shading[I].TrimOctants) Cuts->Add(I);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapCanopyEdgesTest, "MinecraftVoxelClipmap.Geometry.CanopyEdges",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapCanopyEdgesTest::RunTest(const FString&)
{
    const int32 OakId = MinecraftAnvil::FindCanonicalBlockVisualIndex("minecraft:oak_leaves");
    const int32 CherryId = MinecraftAnvil::FindCanonicalBlockVisualIndex("minecraft:cherry_leaves");
    const int32 RoofId = MinecraftAnvil::FindCanonicalBlockVisualIndex("minecraft:oak_planks");
    if (!TestTrue(TEXT("All canopy fixtures have canonical visuals"),
        OakId >= 0 && CherryId >= 0 && RoofId >= 0)) return false;
    const FPyramidCell Oak{MakePyramidCanonicalMaterial(uint16(OakId), 0x486, 15, false, true), PyramidDryLeafMask};
    const FPyramidCell Cherry{MakePyramidCanonicalMaterial(uint16(CherryId), 0xfff, 14, false, true), PyramidDryLeafMask};
    const FPyramidCell Roof{MakePyramidCanonicalMaterial(uint16(RoofId), 0xfff, 0, true, true), 0};
    const auto Trimmed = [&](uint8 Missing, int32 ChildSize = 1)
    {
        FPyramidCell Children[8]{};
        for (int32 I = 0; I < 8; ++I)
            if (!(Missing & (1 << I))) Children[I] = Oak;
        return ReducePyramidCell(Children, ChildSize);
    };
    FPyramidBrick Brick;
    Brick.Cells.SetNumZeroed(TileCells);
    // Construct the expected occupied half-cells independently of any
    // face masks used to mesh them. Test all twelve edges and both species.
    TMap<FIntVector, uint32> Occupancy;
    const auto Place = [&](FIntVector P, FPyramidCell Cell, uint8 Expected)
    {
        Brick.Cells[CellIndex(P)] = Cell;
        for (int32 I = 0; I < 8; ++I)
        {
            if (!(Expected & (1 << I))) continue;
            Occupancy.Add(P * 2 + FIntVector(I & 1, I >> 2, (I >> 1) & 1), SelectPyramidMaterial(Cell) & 0xffffff);
        }
    };
    constexpr uint8 Missing[] = {0x03, 0x0c, 0x30, 0xc0, 0x11, 0x22, 0x44, 0x88, 0x05, 0x0a, 0x50, 0xa0};
    for (int32 I = 0; I < 12; ++I)
    {
        FIntVector P(3 + (I % 4) * 6, 8, 3 + (I / 4) * 6);
        Place(P, Trimmed(Missing[I]), uint8(~Missing[I]));
        P[I / 4] += (I & 1) ? -1 : 1;
        Place(P, Cherry, 0xff);
    }
    Place({0, 8, 24}, Trimmed(3), 0xff); // Page perimeter.
    Place({6, 8, 24}, Trimmed(3), 0xff); // Roof touching the cut.
    Place({7, 8, 24}, Roof, 0xff);
    Place({14, 8, 24}, Trimmed(3), 0xfc); // Opposing empty end caps.
    Place({15, 8, 24}, Trimmed(3), 0xfc);
    // Check the six single-sided slabs and all twelve thin rods. Two
    // touching cells can have wholly different outlines and colors.
    constexpr uint8 Slabs[] = {0xaa, 0x55, 0x0f, 0xf0, 0xcc, 0x33};
    for (int32 I = 0; I < 6; ++I)
        Place({3 + 4 * I, 12, 28}, Trimmed(uint8(~Slabs[I])), Slabs[I]);
    for (int32 I = 0; I < 12; ++I)
        Place({2 + I * 2, 12, 20}, Trimmed(uint8(~Missing[I]), 2), Missing[I]);
    Place({25, 12, 3}, Trimmed(0xf0), 0x0f);
    Place({26, 12, 3}, Trimmed(0x0f), 0xf0);
    Place({25, 12, 7}, Trimmed(0xaa), 0x55);
    Place({26, 12, 7}, Trimmed(0x55), 0xaa); // A two-half-cell gap across the former solid interface.
    Place({25, 12, 11}, Trimmed(0xfe, 2), 0x01);
    Place({24, 12, 11}, Cherry, 0xff); // The single cluster is face-connected.
    Place({29, 12, 20}, Trimmed(0xfe, 2), 0xff); // No measured support, retain the coarse volume.
    Place({25, 12, 15}, Trimmed(0x0f), 0xff);
    Place({25, 11, 15}, Roof, 0xff); // A low contact must not detach.
    Place({27, 12, 15}, Trimmed(0xf0), 0x0f);
    Place({27, 11, 15}, Roof, 0xff); // The top can lower while the bottom remains sealed.
    Place({31, 12, 8}, Trimmed(0xf0), 0xff);
    Place({28, 0, 8}, Trimmed(0xf0), 0xff);
    Place({28, 31, 12}, Trimmed(0xf0), 0xff);
    Place({28, 12, 0}, Trimmed(0xf0), 0xff);
    Place({28, 12, 31}, Trimmed(0xf0), 0xff);

    const auto FaceKey = [](FIntVector P, int32 Face) { return ((P.Y * 64 + P.Z) * 64 + P.X) * 6 + Face; };
    const auto CheckSurface = [&](const FBuildResult& Result, uint8 Lod)
    {
        TMap<int32, uint32> Remaining;
        for (const auto& It : Occupancy)
        for (int32 Face = 0; Face < 6; ++Face)
        {
            FIntVector Across = It.Key;
            Across[Face / 2] += (Face & 1) ? -1 : 1;
            if (!Occupancy.Contains(Across)) Remaining.Add(FaceKey(It.Key, Face), It.Value);
        }
        const FTileMesh& Mesh = Result.Tiles[0];
        const int32 Half = 1 << (Lod - 1);
        for (const FPackedClipmapBrick& Part : Mesh.Packed->Bricks)
        {
            const int32 Scale = Part.Gpu.SignedVoxelSize / Half;
            if (!TestTrue(TEXT("Half or full-grid solid brick"), (Scale == 1 || Scale == 2)
                && Part.Channel == EChannel::Solid && !Part.bWaterReceiver && Part.LightWordOffset == INDEX_NONE)) return false;
            for (int32 I = 0; I < Part.QuadCount; ++I)
            {
                const auto& Quad = Mesh.Packed->Quads[Part.FirstQuad + I];
                const int32 Face = int32(Quad.GetFace()), Axis = Face / 2;
                FIntVector Base = (Part.Gpu.BrickWorldOrigin - Mesh.Origin) / Half + Quad.GetPosition() * Scale;
                if (!(Face & 1)) Base[Axis] += Scale - 1;
                for (int32 V = 0; V < Quad.GetSpanV() * Scale; ++V)
                for (int32 U = 0; U < Quad.GetSpanU() * Scale; ++U)
                {
                    FIntVector P = Base;
                    P[(Axis + 1) % 3] += U;
                    P[(Axis + 2) % 3] += V;
                    uint32 Word = 0;
                    if (!Remaining.RemoveAndCopyValue(FaceKey(P, Face), Word) || Word != (Quad.Word1 & 0xffffff))
                    {
                        AddError(FString::Printf(TEXT("Duplicate, hidden or miscolored LOD %d face %d at %s"), Lod, Face, *P.ToString()));
                        return false;
                    }
                }
            }
        }
        return TestEqual(TEXT("The entire exterior is closed"), Remaining.Num(), 0);
    };
    for (uint8 Lod = 1; Lod <= 4; ++Lod)
    {
        FBuildResult Result;
        if (!TestTrue(TEXT("Built packed canopy"), BuildCanopyFixture(Brick, Lod, Result)) || !CheckSurface(Result, Lod)) return false;
    }

    // A 2x2 trunk straddles a coarse boundary. Retain both halves of
    // the shared contact and check each revealed end cap independently.
    const int32 LogId = MinecraftAnvil::FindCanonicalBlockVisualIndex("minecraft:oak_log");
    if (!TestTrue(TEXT("The trunk fixture is a canonical vertical log"), LogId >= 0)) return false;
    const FPyramidCell Log{MakePyramidCanonicalMaterial(uint16(LogId), 0xa98, 0, true, true), 0};
    const auto LogShape = [&](uint8 Bits, bool bMixed = false)
    {
        FPyramidCell Children[8]{};
        for (int32 J = 0; J < 8; ++J) if (Bits & (1 << J)) Children[J] = Log;
        if (bMixed) Children[Bits & 1 ? 2 : 0] = Oak;
        return ReducePyramidCell(Children);
    };
    Brick.Cells.Init(FPyramidCell{}, TileCells);
    Occupancy.Reset();
    for (int32 Z : {15, 16})
    {
        const uint8 Bits = Z == 15 ? 0xcc : 0x33;
        Place({10, 6, Z}, LogShape(Bits, true), 0xff);
        for (int32 Y = 7; Y <= 9; ++Y) Place({10, Y, Z}, LogShape(Bits), Bits);
        Place({10, 10, Z}, Trimmed(0xf0), 0x0f);
    }
    {
        FBuildResult Result;
        if (!TestTrue(TEXT("Split trunk, mixed foot and shaped leaves"), BuildCanopyFixture(Brick, 1, Result))
            || !CheckSurface(Result, 1)) return false;
    }
    // Build an isolated post, then change one condition at a time.
    const auto BuildPost = [&](int32 X, int32 Z)
    {
        Brick.Cells[CellIndex({X, 6, Z})] = LogShape(0x11, true);
        Brick.Cells[CellIndex({X, 7, Z})] = Brick.Cells[CellIndex({X, 8, Z})] = LogShape(0x11);
        Brick.Cells[CellIndex({X, 9, Z})] = Trimmed(0xf0);
        Brick.Cells[CellIndex({X + 1, 10, Z})] = Oak;
    };
    const auto CountLogs = [&]() -> int32
    {
        FBuildResult Result;
        TArray<int32> Cuts;
        if (!BuildCanopyFixture(Brick, 1, Result, &Cuts)) return INDEX_NONE;
        int32 N = 0;
        for (int32 I : Cuts) N += GetPyramidLogShape(Brick.At(I)) != 0;
        return N;
    };
    Brick.Cells.Init(FPyramidCell{}, TileCells);
    BuildPost(5, 5);
    TestEqual(TEXT("Single strip with a measured contact at both ends"), CountLogs(), 2);
    Brick.Cells[CellIndex({5, 6, 5})] = LogShape(0x88);
    TestEqual(TEXT("Reject a disjoint supporting log"), CountLogs(), 0);
    BuildPost(5, 5);
    Brick.Cells[CellIndex({5, 7, 5})] = LogShape(0x11, true);
    TestEqual(TEXT("Mixed wood is evidence only"), CountLogs(), 0);
    BuildPost(5, 5);
    Brick.Cells[CellIndex({5, 9, 5})] = Trimmed(0x0f);
    TestEqual(TEXT("A floating leaf cannot attach the post"), CountLogs(), 0);
    BuildPost(5, 5);
    Brick.Cells[CellIndex({6, 10, 5})] = {};
    TestEqual(TEXT("A lone leaf does not certify an isolated building post"), CountLogs(), 0);
    BuildPost(5, 5);
    const int32 Guard = CellIndex({6, 8, 6});
    Brick.Cells[Guard] = Roof;
    TestEqual(TEXT("Keep a built corner intact"), CountLogs(), 0);
    Brick.Cells[Guard] = {PyramidKnownAirBlock, 12};
    TestEqual(TEXT("Light at a corner blocks refinement"), CountLogs(), 0);
    Brick.Cells[Guard] = {0, MakePyramidMaterial(MaterialWater | 0x00be3f18, 15, false, true)};
    TestEqual(TEXT("A wet corner blocks refinement"), CountLogs(), 0);
    Brick.Cells[Guard] = {};
    Brick.Cells[CellIndex({6, 7, 5})] = Oak;
    TestEqual(TEXT("Cannot drop one side of an unsupported lateral contact"), CountLogs(), 0);
    Brick.Cells.Init(FPyramidCell{}, TileCells);
    BuildPost(0, 5);
    TestEqual(TEXT("Keep the page boundary intact"), CountLogs(), 0);
    Brick.Cells.Init(FPyramidCell{}, TileCells);
    for (int32 X = 2; X < 30; X += 4)
    for (int32 Z = 2; Z < 30; Z += 4)
        BuildPost(X, Z);
    TestEqual(TEXT("49 posts cannot exceed the 32-cell budget"), CountLogs(), 32);

    // Two isolated crowns per group. Without the bound both would
    // contribute ten quads. A full cube contributes six.
    Brick.Cells.Init(FPyramidCell{}, TileCells);
    const FPyramidCell Partial = Trimmed(0xc0);
    for (int32 X = 1; X < 31; X += 2)
    for (int32 Z = 1; Z < 31; Z += 2)
    for (int32 Y : {8, 20}) Brick.Cells[CellIndex({X, Y, Z})] = Partial;
    FBuildResult Dense;
    if (!TestTrue(TEXT("Built the over-subscribed page"), BuildCanopyFixture(Brick, 1, Dense))) return false;
    TestEqual(TEXT("Each group receives just one cut"), Dense.Stats.PackedQuads, int64(225 * (6 + 10)));
    TestTrue(TEXT("Bounded GPU payload includes all sub-bricks"), Dense.Stats.BufferBytes <= 225 * 16 * 8 + 9 * 16);
    AddInfo(FString::Printf(TEXT("450 isolated crowns, %lld quads, %d bricks, %lld GPU bytes"),
        Dense.Stats.PackedQuads, Dense.Stats.PackedSubBricks, Dense.Stats.BufferBytes));

    // Four candidates in one group, two sharing a column. Even with
    // spare capacity, select the two highest *distinct* columns only.
    Brick.Cells.Init(FPyramidCell{}, TileCells);
    for (const FIntVector P : {FIntVector(1, 6, 1), FIntVector(1, 12, 2), FIntVector(2, 18, 2), FIntVector(2, 24, 2)})
        Brick.Cells[CellIndex(P)] = Partial;
    FBuildResult Sparse;
    TArray<int32> Chosen;
    if (!TestTrue(TEXT("Built spare capacity fixture"), BuildCanopyFixture(Brick, 1, Sparse, &Chosen))) return false;
    TestTrue(TEXT("A spare slot reaches a second column without trimming the first twice"),
        Chosen.Num() == 2 && Chosen.Contains(CellIndex({1, 12, 2})) && Chosen.Contains(CellIndex({2, 24, 2})));

    // 150 primaries leave 75 places among 150 equally ranked runners.
    // Check spatial distribution and repeatability as well as total cost.
    Brick.Cells.Init(FPyramidCell{}, TileCells);
    for (int32 Z = 1; Z < 21; Z += 2)
    for (int32 X = 1; X < 31; X += 2)
    {
        Brick.Cells[CellIndex({X, 20, Z})] = Partial;
        Brick.Cells[CellIndex({X + 1, 8, Z + 1})] = Partial;
    }
    FBuildResult Shared, Repeat;
    Chosen.Reset();
    TArray<int32> Again;
    if (!TestTrue(TEXT("Built identical shared-budget fixtures"), BuildCanopyFixture(Brick, 1, Shared, &Chosen)
        && BuildCanopyFixture(Brick, 1, Repeat, &Again))) return false;
    TestTrue(TEXT("Repeated selection is deterministic"), Again == Chosen);
    TestEqual(TEXT("Spare edges cannot exceed the original cap"), Chosen.Num(), 225);
    TestEqual(TEXT("Shared budget bounds the packed output"), Shared.Stats.PackedQuads, int64(300 * 6 + 225 * 4));
    for (int32 Z = 1; Z < 21; Z += 2)
    {
        int32 Primary = 0, Secondary = 0;
        for (int32 X = 1; X < 31; X += 2)
        {
            Primary += Chosen.Contains(CellIndex({X, 20, Z}));
            Secondary += Chosen.Contains(CellIndex({X + 1, 8, Z + 1}));
        }
        TestEqual(TEXT("Every occupied group retains its primary"), Primary, 15);
        TestTrue(TEXT("Equal contenders share spare capacity across rows"), Secondary == 7 || Secondary == 8);
    }

    // A continuous single-layer forest above a filled plane. In the
    // interior only the top sees air. Check the actual packed exterior
    // after breaking a large greedy rectangle across all four sub-bricks.
    Brick.Cells.Init(FPyramidCell{}, TileCells);
    for (int32 X = 0; X < TileEdge; ++X)
    for (int32 Z = 0; Z < TileEdge; ++Z)
    {
        Brick.Cells[CellIndex({X, 7, Z})] = Roof;
        Brick.Cells[CellIndex({X, 8, Z})] = Oak;
    }
    FBuildResult Whole, Forest;
    if (!TestTrue(TEXT("Built the uncut control"), BuildCanopyFixture(Brick, 1, Whole))) return false;
    const FPyramidCell Low = Trimmed(0xf0);
    for (int32 X = 1; X < TileEdge - 1; ++X)
    for (int32 Z = 1; Z < TileEdge - 1; ++Z)
        Brick.Cells[CellIndex({X, 8, Z})] = Low;
    Chosen.Reset();
    if (!TestTrue(TEXT("Built the continuous forest"), BuildCanopyFixture(Brick, 1, Forest, &Chosen))) return false;
    TestEqual(TEXT("Each group lowers one exposed crown to the exact child height"), Chosen.Num(), 225);
    TestTrue(TEXT("Includes indirect splits, the inset top and at most four exposed neighbor strips"),
        Forest.Stats.PackedQuads <= Whole.Stats.PackedQuads + 8 * Chosen.Num());
    Occupancy.Reset();
    for (int32 X = 0; X < TileEdge; ++X)
    for (int32 Z = 0; Z < TileEdge; ++Z)
    {
        Place({X, 7, Z}, Roof, 0xff);
        Place({X, 8, Z}, Oak, Chosen.Contains(CellIndex({X, 8, Z})) ? 0x0f : 0xff);
    }
    if (!CheckSurface(Forest, 1)) return false;
    AddInfo(FString::Printf(TEXT("Continuous forest: %d exact heights, %lld -> %lld quads, %lld bytes"),
        Chosen.Num(), Whole.Stats.PackedQuads, Forest.Stats.PackedQuads, Forest.Stats.BufferBytes));

    // Water and light keep their original words and interfaces. A
    // buried pocket cannot be made visible from the open opposite side.
    Brick.Cells.Init(FPyramidCell{}, TileCells);
    FPyramidCell Lit = Low;
    SetPyramidLight(Lit, 0x00f0021);
    Brick.Cells[CellIndex({5, 8, 5})] = Lit;
    Brick.Cells[CellIndex({10, 8, 5})] = Low;
    Brick.Cells[CellIndex({10, 9, 5})].Water = MakePyramidMaterial(0x00be3f18 | MaterialWater, 15, false, true);
    Brick.Cells[CellIndex({15, 8, 5})] = Low;
    Brick.Cells[CellIndex({15, 9, 5})].Solid = MakePyramidMaterial(0xffffff | MaterialEmissive, 15, false, true);
    Brick.Cells[CellIndex({20, 8, 5})] = Trimmed(0x0f);
    for (const FIntVector P : {FIntVector(20, 7, 5), FIntVector(19, 8, 5), FIntVector(21, 8, 5),
        FIntVector(20, 8, 4), FIntVector(20, 8, 6)}) Brick.Cells[CellIndex(P)] = Oak;
    FBuildResult Protected;
    Chosen.Reset();
    if (!TestTrue(TEXT("Built water, lighting, emissive and occlusion guards"), BuildCanopyFixture(Brick, 1, Protected, &Chosen))) return false;
    TestEqual(TEXT("No protected contact was cut"), Chosen.Num(), 0);

    // A newly exposed cherry face retains light on -X. The opposite
    // recessed oak face belongs to a dark, shaped octant.
    Brick.Cells.Init(FPyramidCell{}, TileCells);
    Lit = Cherry;
    SetPyramidLight(Lit, 15u << 8);
    Brick.Cells[CellIndex({5, 8, 5})] = Trimmed(0xaa);
    Brick.Cells[CellIndex({6, 8, 5})] = Lit;
    FBuildResult Paired;
    if (!TestTrue(TEXT("Built a lit contact"), BuildCanopyFixture(Brick, 1, Paired))) return false;
    const auto& Packed = *Paired.Tiles[0].Packed;
    int32 InsetCount = 0, CapCount = 0;
    for (const auto& Part : Packed.Bricks)
    for (int32 I = 0; I < Part.QuadCount; ++I)
    {
        const auto& Q = Packed.Quads[Part.FirstQuad + I];
        const int32 Byte = (Part.FirstQuad & 3) + I;
        const uint8 Light = Part.LightWordOffset == INDEX_NONE ? 0
            : uint8(Packed.BlockLightWords[Part.LightWordOffset + Byte / 4] >> (8 * (Byte & 3)));
        if (Q.GetFace() == EFace::PositiveX && (Q.Word1 & 0xffffff) == (Oak.Solid & 0xffffff))
        {
            ++InsetCount;
            TestEqual(TEXT("A neighboring retained light cannot leak into the inset"), Light, uint8(0));
        }
        if (Q.GetFace() == EFace::NegativeX && (Q.Word1 & 0xffffff) == (Cherry.Solid & 0xffffff))
        {
            ++CapCount;
            TestEqual(TEXT("The exposed neighbor retains its own face light"), Light, uint8(15));
        }
    }
    TestEqual(TEXT("One dark inset"), InsetCount, 1);
    TestEqual(TEXT("One opposite lit cap"), CapCount, 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapCanopyMorphTest, "MinecraftVoxelClipmap.Geometry.CanopyMorph",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapCanopyMorphTest::RunTest(const FString&)
{
    FTileMesh Mesh;
    Mesh.Key = {FIntVector(-1, 0, 0), 1};
    Mesh.Origin = {-64, 0, 0};
    Mesh.Packed = MakeUnique<FPackedTileMesh>();
    auto& Base = Mesh.Packed->Bricks.AddDefaulted_GetRef();
    Base.Gpu = {Mesh.Origin, 2};
    Base.FirstQuad = 0;
    Base.QuadCount = 2;
    Base.Channel = EChannel::Solid;
    Mesh.Packed->Quads.Add(FPackedClipmapQuad::Pack({18, 2, 5}, 1, 1, EFace::PositiveY, 15, 1, 0, 255));
    Mesh.Packed->Quads.Add(FPackedClipmapQuad::Pack({19, 2, 5}, 1, 1, EFace::PositiveY, 15, 1, 0, 255));
    auto& Detail = Mesh.Packed->Bricks.AddDefaulted_GetRef();
    Detail.Gpu = {Mesh.Origin + FIntVector(32, 0, 0), 1};
    Detail.FirstQuad = 2;
    Detail.QuadCount = 1;
    Detail.Channel = EChannel::Solid;
    Mesh.Packed->Quads.Add(FPackedClipmapQuad::Pack({3, 5, 10}, 1, 1, EFace::PositiveY, 15, 1, 0, 255));
    const auto Mask = FClipmapHeightMask::Build(Mesh);
    if (!TestTrue(TEXT("Other interior edges remain free to morph"), Mask.IsValid())) return false;
    TestEqual(TEXT("A half-edge pins both endpoints and leaves the next face untouched"), Mask->Words[0], 0xfcu);

    // Probe the whole swept interval and the X offset of a second
    // sub-brick. The two full faces have their top at local height 3.
    const auto SetCeiling = [&](FIntVector HalfCell, int32 Span = 1)
    {
        Mesh.Packed->Quads[2] = FPackedClipmapQuad::Pack(HalfCell, Span, Span, EFace::NegativeY, 15, 1, 0, 255);
        const auto Changed = FClipmapHeightMask::Build(Mesh);
        return Changed ? Changed->Words[0] : 0u;
    };
    TestEqual(TEXT("Half a cell above a T-junction pins both edge endpoints"), SetCeiling({3, 7, 10}), 0xfcu);
    TestEqual(TEXT("A diagonal neighbor pins just the shared corner"), SetCeiling({3, 7, 9}), 0xfeu);
    TestEqual(TEXT("An entire cell above the top is out of reach"), SetCeiling({3, 8, 10}), 0xffu);
    TestEqual(TEXT("A lower detail does not immobilize the top above"), SetCeiling({3, 5, 10}), 0xffu);
    TestEqual(TEXT("The interior of a wide canopy blocks the sweep too"), SetCeiling({1, 7, 6}, 8), 0u);
    Detail.Gpu.BrickWorldOrigin.Y += 32;
    Mesh.Packed->Quads[0] = FPackedClipmapQuad::Pack({18, 30, 5}, 1, 1, EFace::PositiveY, 15, 1, 0, 255);
    TestEqual(TEXT("Height 31.5 pins bit 31 and leaves lower levels free"), SetCeiling({3, 31, 10}), 0xfcu);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapCanopyClearanceTest, "MinecraftVoxelClipmap.Geometry.CanopyClearance",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapCanopyClearanceTest::RunTest(const FString&)
{
    const int32 OakId = MinecraftAnvil::FindCanonicalBlockVisualIndex("minecraft:oak_leaves");
    if (!TestTrue(TEXT("Oak fixture available"), OakId >= 0)) return false;
    const FPyramidCell Oak{MakePyramidCanonicalMaterial(uint16(OakId), 0x486, 15, false, true), PyramidDryLeafMask};
    FPyramidCell Children[8]{};
    for (int32 I = 4; I < 8; ++I) Children[I] = Oak;
    FPyramidBrick Brick;
    Brick.Cells.SetNumZeroed(TileCells);
    Brick.Cells[CellIndex({5, 8, 5})] = Oak;
    Brick.Cells[CellIndex({5, 9, 5})] = ReducePyramidCell(Children);
    Brick.Cells[CellIndex({12, 8, 12})] = Oak;
    for (uint8 Lod = 1; Lod < LevelCount - 1; ++Lod)
    {
        FBuildResult Result;
        if (!TestTrue(TEXT("Built a real split crown and a free control"), BuildCanopyFixture(Brick, Lod, Result))) return false;
        const FTileMesh& Mesh = Result.Tiles[0];
        const auto Mask = FClipmapHeightMask::Build(Mesh);
        if (!TestTrue(TEXT("The isolated control must still morph"), Mask.IsValid())) return false;
        const auto& Packed = *Mesh.Packed;
        const int32 Step = Mesh.Key.GetVoxelSize();
        int32 Cap = INDEX_NONE, Free = INDEX_NONE, Walls = 0;
        float Ceiling = 0;
        const auto Bits = [&](int32 At) { return (Mask->Words[At / 8] >> (4 * (At & 7))) & 15u; };
        for (const auto& Part : Packed.Bricks)
        for (int32 I = 0; I < Part.QuadCount; ++I)
        {
            const int32 At = Part.FirstQuad + I;
            const auto& Q = Packed.Quads[At];
            if (Part.Gpu.SignedVoxelSize == Step)
            {
                if (Q.GetPosition() == FIntVector(5, 8, 5))
                {
                    if (Q.GetFace() == EFace::PositiveY) Cap = At;
                    else if (Q.GetFace() != EFace::NegativeY)
                    {
                        ++Walls;
                        TestEqual(TEXT("Incident walls remain welded to the lower cap"), Bits(At), 0u);
                    }
                }
                if (Q.GetPosition() == FIntVector(12, 8, 12) && Q.GetFace() == EFace::PositiveY) Free = At;
            }
            else if (Q.GetFace() == EFace::NegativeY)
            {
                const FIntVector P = (Part.Gpu.BrickWorldOrigin - Mesh.Origin) / (Step / 2) + Q.GetPosition();
                if (P.X == 10 && P.Z == 10 && Q.GetSpanU() == 2 && Q.GetSpanV() == 2) Ceiling = P.Y * 0.5f;
            }
        }
        if (!TestTrue(TEXT("The generated half-cell gap is bounded by a full cap and a stationary inset"),
            Cap != INDEX_NONE && Free != INDEX_NONE && Walls == 4 && Ceiling == 9.5f)) return false;
        TestEqual(TEXT("All four cap corners are stationary"), Bits(Cap), 0u);
        TestEqual(TEXT("The isolated full-grid top retains all four moving corners"), Bits(Free), 15u);
        FClipmapHeightMorph Morph;
        const auto ClearDuring = [&](uint64 Start)
        {
            for (uint64 Frame = Start; Frame <= Start + FClipmapHeightMorph::Frames; ++Frame)
            for (int32 I = 0; I < 4; ++I)
            {
                const float Lift = Morph.Lift(Frame) * float((Bits(Cap) >> I) & 1u);
                if (9.0f + Lift >= Ceiling) return false;
            }
            return true;
        };
        Morph.Begin(100, true);
        TestTrue(TEXT("Clear while coarsening"), ClearDuring(100));
        Morph.Begin(200, false, true);
        TestTrue(TEXT("Clear while refining"), ClearDuring(200));
        Morph.Begin(300, true);
        const float Before = Morph.Lift(307);
        Morph.Begin(307, false);
        TestTrue(TEXT("A reversal beyond half a cell stays continuous without closing the gap"),
            Before > 0.5f && Before == Morph.Lift(307) && ClearDuring(307));
    }
    return true;
}
}
#endif
