#include "ClipmapVoxyWaterEdge.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ClipmapExternalLodData.h"
#include "Misc/AutomationTest.h"

namespace MinecraftVoxelClipmap
{
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxyWaterSurfaceTest, "MinecraftVoxelClipmap.ExternalLod.VoxyWaterEdge.Ownership",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FVoxyWaterSurfaceTest::RunTest(const FString&)
{
    FExternalLodConfig Config{{TEXT("minecraft:overworld"), 1, -64, 384}, 2, EExternalLodSource::Voxy, 48, false, true};
    FExternalLodDictionary Dictionary;
    Dictionary.Blocks.Add(1, TEXT("minecraft:water[level=0]"));
    Dictionary.Blocks.Add(2, TEXT("minecraft:sand"));
    auto Sand = MakeShared<FExternalLodVoxyModel, ESPMode::ThreadSafe>();
    Sand->Id = 2;
    Sand->Metadata = (1ull << 54) | 0x070707070707ull;
    for (uint32& Face : Sand->Faces) Face = 0xf0f0u;
    Dictionary.Voxy.Models.Add(2, Sand);
    Dictionary.Voxy.Bindings.Add(2, 2);

    FExternalLodPage Parent;
    Parent.Key = {FIntVector(-64, 0, -64), 1};
    Parent.Width = Parent.Depth = 32;
    Parent.Height = 64;
    Parent.Columns.Init({0, ExternalLodMissingColumn}, 1024);
    Parent.Columns[0] = {0, 1};
    Parent.Columns[31] = {1, 1};
    Parent.Columns[1023] = {2, 1};
    Parent.Covered = 3;
    Parent.Spans.Add({8, 10, 1, 0, 15, 2, 3584});
    Parent.Spans.Add({8, 10, 1, 0, 15, 2, 3584});
    Parent.Spans.Add({8, 10, 2, 0, 15, 1, 0});
    FExternalLodPage Child;
    Child.Key = {Parent.Key.Origin, 0};
    Child.Width = Child.Depth = Child.Height = 32;
    Child.Columns.Init({0, 0}, 1024);
    Child.Covered = Child.Empty = 1024;

    const FExternalLodPage* Nearby[] = {&Child, &Parent};
    const auto Empty = BuildExternalLodPage(Config, Child, Nearby, Dictionary, nullptr);
    TestFalse(TEXT("Fully known air never creates a surface"), Empty.VoxySurface.IsValid());
    const auto Covered = BuildExternalLodPage(Config, Parent, Nearby, Dictionary, nullptr);
    if (!TestTrue(TEXT("The unmasked parent still has a top"), Covered.VoxySurface.IsValid())) return false;
    TestEqual(TEXT("Negative origins are in chunks"), Covered.VoxySurface->OriginChunk, FIntPoint(-4, -4));
    TestEqual(TEXT("Fine air owns one patch, water without a bed owns another"), Covered.VoxySurface->Rows[0], 8u);
    TestEqual(TEXT("The dry bank contributes its Q6 model footprint"), Covered.VoxySurface->Rows[3], 8u);
    TestEqual(TEXT("Empty rows between actual faces remain open"), Covered.VoxySurface->Rows[2], 0u);
    TMap<FIntPoint, uint32> Loaded;
    for (int32 Z = -5; Z <= 0; ++Z)
        for (int32 X = -5; X <= 0; ++X) Loaded.Add(FIntPoint(X, Z), MAX_uint32);
    TestFalse(TEXT("The near mask retains drawing ownership"), HasExternalLodDrawableFace(Covered,
        FIntRect(-48, -48, 48, 48), Loaded, Config.World.MinY));
    const auto Restored = BuildExternalLodPage(Config, Parent, MakeArrayView(Nearby).Right(1), Dictionary, nullptr);
    TestTrue(TEXT("Removing the child restores the parent surface"),
        Restored.VoxySurface && Restored.VoxySurface->Rows[0] == 9u);
    Config.World.Dimension = TEXT("minecraft:the_nether");
    const auto Nether = BuildExternalLodPage(Config, Parent, Nearby, Dictionary, nullptr);
    TestFalse(TEXT("No overworld water field in another dimension"), Nether.VoxySurface.IsValid());
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxyWaterDistanceTest, "MinecraftVoxelClipmap.ExternalLod.VoxyWaterEdge.Distance",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FVoxyWaterDistanceTest::RunTest(const FString&)
{
    // QA camera in chunk (-16,0), last saved ocean chunk X=19, then missing
    // columns from block X=320 onwards. One enclosed missing column is interior.
    TArray<FClipmapVoxySurfaceTile::FPtr> Tiles;
    for (int32 Z = -64; Z < 48; Z += 32)
    for (int32 X = -64; X < 32; X += 32)
    {
        auto Tile = MakeShared<FClipmapVoxySurfaceTile, ESPMode::ThreadSafe>();
        Tile->OriginChunk = FIntPoint(X, Z);
        Tile->AddTop<1>(FIntVector::ZeroValue, FIntVector(X < 0 ? 512 : 320, 0, 512));
        if (X == 0 && Z == 0) Tile->Rows[20] &= ~(1u << 8);
        Tiles.Add(Tile);
    }
    Tiles.Add(FClipmapVoxySurfaceTile::FPtr(Tiles[0]));
    const FIntPoint Center(-16, 0);
    const auto Field = FClipmapVoxyWaterField::Build(Tiles, Center, 48);
    if (!TestEqual(TEXT("One G8 pixel per chunk"), Field->Pixels.Num(), 96 * 96)) return false;
    const auto Sample = [](const FClipmapVoxyWaterField& Grid, int32 X, int32 Z)
    {
        const FIntPoint Local = FIntPoint(X, Z) - Grid.Center + FIntPoint(Grid.Radius);
        return int32(Grid.Pixels[Local.Y * (Grid.Radius * 2) + Local.X]);
    };
    TestEqual(TEXT("Known interior stays opaque"), Sample(*Field, 12, 25), 255);
    TestEqual(TEXT("Enclosed hole does not seed the outside flood"), Sample(*Field, 8, 20), 255);
    TestEqual(TEXT("Four chunks before the boundary"), Sample(*Field, 16, 25), 128);
    TestEqual(TEXT("Last saved texel"), Sample(*Field, 19, 25), 32);
    TestEqual(TEXT("First missing texel"), Sample(*Field, 20, 25), 0);
    TestEqual(TEXT("Guaranteed bilinear interior in chunks"), Field->InnerChunks, 28);
    const auto Moved = Field->Recenter(Center + FIntPoint(4, -4));
    if (!TestTrue(TEXT("A normal move retains overlap"), Moved.IsValid())) return false;
    TestEqual(TEXT("World texel after a recenter"), Sample(*Moved, 19, 25), 32);
    TestEqual(TEXT("New strip uses only the ordinary layout fade"), Sample(*Moved, 34, 25), 255);
    TestEqual(TEXT("Recentered interior is conservative"), Moved->InnerChunks, 24);
    TestFalse(TEXT("Teleport discards unrelated pixels"), Moved->Recenter(FIntPoint(150, 0)).IsValid());
    for (int32 Z = -64; Z < 48; Z += 32)
    {
        auto Tile = MakeShared<FClipmapVoxySurfaceTile, ESPMode::ThreadSafe>();
        Tile->OriginChunk = FIntPoint(0, Z);
        Tile->AddTop<1>(FIntVector(320, 0, 0), FIntVector(512, 0, 512));
        Tiles.Add(Tile);
    }
    const auto Full = FClipmapVoxyWaterField::Build(Tiles, Center, 48);
    TestTrue(TEXT("Streaming the outer ocean restores ordinary range fade"), Full->Pixels.IsEmpty());
    return !HasAnyErrors();
}
}
#endif
