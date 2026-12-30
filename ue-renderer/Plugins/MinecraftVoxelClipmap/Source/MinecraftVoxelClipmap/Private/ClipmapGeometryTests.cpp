#include "ClipmapStreamScheduler.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

namespace MinecraftVoxelClipmap
{
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapAlignedBandsTest, "MinecraftVoxelClipmap.Geometry.AlignedBands",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapAlignedBandsTest::RunTest(const FString&)
{
    FBuildSettings Settings;
    Settings.Backend = EClipmapBackend::PackedArena;
    Settings.MinRing0Chunks = 18;
    TArray<int32, TInlineAllocator<MaxLevelCount>> Radii;
    GetClipmapBandRadii(Settings, true, true, Radii);
    FClipmapBandSelection Selection;
    const FIntPoint Initial(-7, -17);
    Selection.Update(Radii, Settings, 384, Initial, 0.5, true, 0, 0);
    FClipmapStreamPlan Plan;
    Plan.OuterLod = Radii.Num() - 1;
    Plan.Requested = Selection.Bands[Plan.OuterLod];
    for (int32 I = 0; I <= Plan.OuterLod; ++I) Plan.Bands[I] = Selection.Bands[I];
    int32 Seen = 0;
    for (int32 Z = Initial.Y * ChunkEdge; Z < Plan.Requested.Max.Y; ++Z)
    {
        const FIntVector World(Initial.X * ChunkEdge, 63, Z);
        const auto Key = Plan.Find(World);
        if (!Key || !Plan.Includes(*Key)) { AddError(TEXT("Missing or inconsistent page along +Z")); return false; }
        Seen |= 1 << Key->Lod;
    }
    TestEqual(TEXT("All five levels visible along +Z at the negative-coordinate regression site"), Seen, 31);
    FLayout Whole;
    TestTrue(TEXT("The complete layout accepts the same center"), Whole.Schedule(Initial, true, Settings, true));
    for (int32 I = 1; I < Whole.NumBands; ++I)
    {
        const FIntRect& Inner = Whole.Bands[I - 1].Bounds;
        const FIntRect& Outer = Whole.Bands[I].Bounds;
        TestTrue(TEXT("Whole layout honors 2:1 on all four sides"),
            (Inner.Min - Outer.Min).GetMin() >= (TileEdge << I) && (Outer.Max - Inner.Max).GetMin() >= (TileEdge << I));
    }

    int32 Cases = 0;
    for (const FIntPoint Quality : {FIntPoint(50, 16), FIntPoint(75, 16), FIntPoint(100, 16),
        FIntPoint(150, 8), FIntPoint(200, 4), FIntPoint(100, 1)})
    for (int32 Radius : {32, 48, 80, 128, 240, 512})
    for (int32 Rd : {4, 12, 16, 24, 32})
    for (double Hysteresis : {0.5, 1.5})
    {
        Settings.Radius = Radius;
        Settings.MinRing0Chunks = FMath::Max(16, Rd + 6);
        Settings.DensityPercent = Quality.X;
        Settings.MaxVoxelSize = Quality.Y;
        GetClipmapBandRadii(Settings, true, true, Radii);
        for (int32 Step = -64; Step <= 64; ++Step)
        {
            const FIntPoint Camera(Step, Step / 2 - 17);
            Selection.Update(Radii, Settings, 384, Camera, Hysteresis, Step == -64, 1280, 0);
            const FIntRect& Limit = Selection.Bands[Radii.Num() - 1];
            const int32 Margin = FMath::Min(Settings.MinRing0Chunks, Radius) * ChunkEdge;
            const FIntPoint Eye = Camera * ChunkEdge;
            const auto& First = Selection.Bands[0];
            const FIntPoint Drift = Camera - Selection.Centers[Radii.Num() - 1];
            const int32 DrawMargin = (Settings.Radius - FMath::Max(FMath::Abs(Drift.X), FMath::Abs(Drift.Y))) * ChunkEdge;
            if ((Eye - First.Min).GetMin() < Margin || (First.Max - Eye).GetMin() < Margin || DrawMargin < Margin
                || Selection.SelectedPages > Selection.BasePages + Selection.BasePages / 8)
            {
                AddError(TEXT("Lost the live join margin or exceeded the refinement budget"));
                return false;
            }
            for (int32 Lod = 0; Lod < Radii.Num(); ++Lod)
            {
                const int32 Span = TileEdge << Lod;
                const int32 Snap = Lod + 1 == Radii.Num() ? Span : 2 * Span;
                const auto& Band = Selection.Bands[Lod];
                const auto& Inner = Selection.Bands[FMath::Max(0, Lod - 1)];
                const int32 Capacity = FClipmapBandSelection::GridDimension(Radii, Lod);
                for (int32 Axis : {0, 1})
                {
                    if (Band.Min[Axis] % Snap || Band.Max[Axis] % Snap || Band.Size()[Axis] > Capacity * Span
                        || (Lod && Band.Min[Axis] > Limit.Min[Axis] && Inner.Min[Axis] - Band.Min[Axis] < Span)
                        || (Lod && Band.Max[Axis] < Limit.Max[Axis] && Band.Max[Axis] - Inner.Max[Axis] < Span))
                    {
                        AddError(FString::Printf(TEXT("Misaligned ring L%d at (%d,%d), rd=%d radius=%d density=%d"),
                            Lod, Camera.X, Camera.Y, Rd, Radius, Quality.X));
                        return false;
                    }
                }
            }
            ++Cases;
        }
    }
    AddInfo(FString::Printf(TEXT("Checked %d signed camera positions and preset combinations"), Cases));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapProjectionTest, "MinecraftVoxelClipmap.Geometry.ProjectionBudget",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapProjectionTest::RunTest(const FString&)
{
    FBuildSettings Settings;
    Settings.Backend = EClipmapBackend::PackedArena;
    Settings.MinRing0Chunks = 18;
    TArray<int32, TInlineAllocator<MaxLevelCount>> Radii;
    GetClipmapBandRadii(Settings, true, true, Radii);
    FClipmapBandSelection Selection;
    const auto Zoom = [&](double Focal, int64 Used = 0)
    {
        return Selection.Update(Radii, Settings, 384, FIntPoint(-7, -17), 0.5, !Selection.BasePages, Focal, Used);
    };
    const auto Focal = [](int32 W, int32 H, double Tan)
    {
        return FClipmapBandSelection::FocalPixels(FIntPoint(W, H), Tan, Tan * H / W);
    };
    Zoom(Focal(1920, 1080, 1.0));
    const int32 FullHd = Selection.SelectedPages;
    TestTrue(TEXT("1080p 90 degree view refines distant cells"), FullHd > Selection.BasePages);
    TestTrue(TEXT("1440p refines a further band"), Zoom(Focal(2560, 1440, 1.0)) && Selection.SelectedPages > FullHd);
    const int32 Qhd = Selection.SelectedPages;
    TestFalse(TEXT("Same focal length at narrower FOV retains the plan"), Zoom(Focal(1920, 1080, 0.75)));
    TestFalse(TEXT("Small FOV changes within hysteresis do not re-page"), Zoom(1140));
    TestTrue(TEXT("Zooming out returns to preset"), Zoom(500) && Selection.SelectedPages == Selection.BasePages);
    TestFalse(TEXT("No headroom prevents speculative pages"), Zoom(1800, Settings.MemoryBudgetBytes));
    Settings.CandidateTileLimit = Selection.BasePages;
    TestFalse(TEXT("Tight tile cap prevents speculative pages"), Zoom(1800));
    AddInfo(FString::Printf(TEXT("base=%d 1080p=%d 1440p=%d"), Selection.BasePages, FullHd, Qhd));
    Settings.MinRing0Chunks = 16;
    Settings.CandidateTileLimit = LayoutCandidateTileLimit;
    GetClipmapBandRadii(Settings, true, true, Radii);
    const double Tan = FMath::Tan(FMath::DegreesToRadians(77.0 * 0.5)) * 16.0 / 9.0;
    const double Standard = Focal(1600, 900, Tan);
    Selection.Update(Radii, Settings, 384, FIntPoint(1, 0), 0.5, true, Standard, 0);
    TestEqual(TEXT("900p 77 vertical FOV selects the preset"), Selection.Refined, 0u);
    for (int32 X : {0, 1, 0, 1})
        TestFalse(TEXT("One-chunk edge jitter retains the added side"),
            Selection.Update(Radii, Settings, 384, FIntPoint(X, 0), 0.5, false, Standard, 0));
    TestTrue(TEXT("Same camera and resolution, 2x zoom activates projection refinement"),
        Selection.Update(Radii, Settings, 384, FIntPoint(1, 0), 0.5, false, Standard * 2, 0) && Selection.Refined != 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapHeightMorphTest, "MinecraftVoxelClipmap.Geometry.HeightMorph",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapHeightMorphTest::RunTest(const FString&)
{
    FTileMesh Mesh;
    Mesh.Key = {FIntVector(-3, 1, -1), 1};
    const FTileKey Parent = ClipmapParentTile(Mesh.Key);
    TestTrue(TEXT("Signed coordinates map to containing parent"), Parent.Coordinate == FIntVector(-2, 0, -1) && Parent.Lod == 2);
    Mesh.Packed = MakeUnique<FPackedTileMesh>();
    auto& Brick = Mesh.Packed->Bricks.AddDefaulted_GetRef();
    Brick.Gpu = {FIntVector::ZeroValue, 2};
    Brick.Channel = EChannel::Solid;
    Brick.FirstQuad = 0;
    const auto Add = [&](int32 X, int32 Y, int32 Z, EFace Face, int32 Span = 1)
    {
        Mesh.Packed->Quads.Add(FPackedClipmapQuad::Pack({X, Y, Z}, Span, 1, Face, 15, 1, 0, 255));
        Brick.QuadCount = Mesh.Packed->Quads.Num();
    };
    Add(4, 2, 5, EFace::PositiveY);
    Add(4, 2, 5, EFace::PositiveX);
    Add(0, 2, 4, EFace::PositiveY);
    Add(8, 3, 8, EFace::PositiveY);
    Add(8, 2, 10, EFace::PositiveY, 4);
    Add(9, 2, 11, EFace::PositiveY);
    const auto Mask = FClipmapHeightMask::Build(Mesh);
    if (!TestTrue(TEXT("Dry, interior steps are morphable"), Mask.IsValid())) return false;
    const auto Bits = [&](int32 At) { return int32((Mask->Words[At / 8] >> (4 * (At & 7))) & 15u); };
    TestEqual(TEXT("All four top vertices move"), Bits(0), 15);
    TestEqual(TEXT("Only the matching two upper wall corners move"), Bits(1), 6);
    TestEqual(TEXT("Perimeter corners stay fixed"), Bits(2), 12);
    TestEqual(TEXT("Parent grid elevations stay fixed"), Bits(3), 0);
    TestEqual(TEXT("Long greedy edges stay straight"), Bits(4), 0);
    TestEqual(TEXT("T-junction on long edge stays welded"), Bits(5), 12);
    Brick.bWaterReceiver = true;
    TestFalse(TEXT("Wet receivers excluded"), FClipmapHeightMask::Build(Mesh).IsValid());
    Brick.bWaterReceiver = false;
    Brick.Channel = EChannel::Water;
    TestFalse(TEXT("Water excluded"), FClipmapHeightMask::Build(Mesh).IsValid());

    FClipmapHeightMorph Morph;
    Morph.Begin(100, true);
    TestEqual(TEXT("Coarsening starts at source"), Morph.Lift(100), 0.0f);
    const float Half = Morph.Lift(105);
    TestTrue(TEXT("One-step walls never collapse"), 0 < Half && Half < Morph.Lift(110) && Morph.Lift(110) < 1.0f);
    Morph.Begin(105, false);
    TestEqual(TEXT("Reversal continues from current height"), Morph.Lift(105), Half);
    TestEqual(TEXT("Reversal completes"), Morph.Lift(115), 0.0f);
    Morph.Begin(200, false, true);
    TestTrue(TEXT("Incoming fine geometry converges monotonically"),
        Morph.Lift(200) > Morph.Lift(205) && Morph.Lift(205) > 0 && Morph.Lift(210) == 0);
    return true;
}
}
#endif
