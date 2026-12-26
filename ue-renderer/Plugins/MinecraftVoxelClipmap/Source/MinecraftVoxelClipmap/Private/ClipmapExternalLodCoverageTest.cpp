#include "ClipmapExternalLodCoverage.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ClipmapExternalLodCoverageRuntime.h"
#include "Misc/AutomationTest.h"

namespace MinecraftVoxelClipmap
{
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalLodNativeCoverageRadiusTest, "MinecraftVoxelClipmap.ExternalLod.Coverage.NativeRadius",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FExternalLodNativeCoverageRadiusTest::RunTest(const FString&)
{
    FExternalLodCoverageQuery Query{FIntPoint(-1, -1), 256 * 16, 512 * 16, -64, 384, 4};
    constexpr int64 CircleColumns = 158'121'496;
    constexpr int64 SquareColumns = 201'342'976;
    const auto Empty = MeasureExternalLodCoverage(Query, {}, {});
    TestEqual(TEXT("Exact count of integer block centers in the 256–512 circle"), Empty.RequiredColumns, CircleColumns);
    TestEqual(TEXT("An entirely absent ring has zero native volume"), Empty.NativeVolume, int64(0));
    TestTrue(TEXT("An entirely absent ring reports a missing position"), Empty.FirstMissing.IsSet());

    TArray<FExternalLodCoveragePage> Pages;
    constexpr int32 DhPageBlocks = 8 << 8;
    for (int32 Z = -5; Z <= 3; ++Z) for (int32 X = -5; X <= 3; ++X)
    {
        Pages.Add({FIntVector(X * DhPageBlocks, -64, Z * DhPageBlocks), 384, 8, 8, {}});
    }
    const uint64 ExplicitlyKnown[] = {MAX_uint64};
    FExternalLodCoveragePage Duplicate = Pages.Last();
    Duplicate.KnownColumns = ExplicitlyKnown;
    Pages.Add(Duplicate);
    const auto Circle = MeasureExternalLodCoverage(Query, Pages, {});
    TestTrue(TEXT("Matching duplicate observations are valid"), Circle.Error == EExternalLodCoverageError::None);
    TestEqual(TEXT("Full-height DH source covers the required native ring"), Circle.NativeFullHeightColumns, CircleColumns);
    TestEqual(TEXT("An explicit duplicate cannot inflate volume"), Circle.KnownVolume, CircleColumns * 384);
    TestEqual(TEXT("Detail 8 cannot satisfy a detail 4 requirement"), Circle.FullHeightColumnsAtDetail, int64(0));
    TestTrue(TEXT("The ring is available but has an exact coarse-only position"), !Circle.FirstMissing && Circle.FirstTooCoarse.IsSet());

    Query.Footprint = EExternalLodCoverageFootprint::Square;
    Query.MaxDetail = 8;
    const auto Square = MeasureExternalLodCoverage(Query, Pages, {});
    TestEqual(TEXT("The same native snapshot can check the requested square domain"), Square.RequiredColumns, SquareColumns);
    TestEqual(TEXT("Every position is known at the allowed detail"), Square.FullHeightColumnsAtDetail, SquareColumns);
    TestTrue(TEXT("The square is coherent with no missing or coarse-only volume"), !Square.FirstMissing && !Square.FirstTooCoarse);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalLodNativeCoverageLayersTest, "MinecraftVoxelClipmap.ExternalLod.Coverage.NativeLayers",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FExternalLodNativeCoverageLayersTest::RunTest(const FString&)
{
    FExternalLodCoverageQuery Query{FIntPoint(-9, -9), 0, 3, -32, 64, 0, EExternalLodCoverageFootprint::Square};
    const uint64 FineKnownEmpty[] = {MAX_uint64 ^ 1};
    const FExternalLodCoveragePage Pages[] = {
        {FIntVector(-16, -32, -16), 64, 1, 8, {}},
        {FIntVector(-8, -32, -8), 32, 0, 8, FineKnownEmpty},
        {FIntVector(-8, 0, -8), 32, 0, 8, {}},
    };
    const auto Overlap = MeasureExternalLodCoverage(Query, Pages, {});
    TestEqual(TEXT("Overlapping details own the same 49 native columns only once"), Overlap.NativeFullHeightColumns, int64(49));
    TestEqual(TEXT("A known empty finer rectangle counts at its own detail"), Overlap.FullHeightColumnsAtDetail, int64(8));
    TestEqual(TEXT("The finer column missing in the lower layer falls back to coarse"),
        Overlap.KnownVolumeAtDetail, int64(8 * 64 + 32));
    TestEqual(TEXT("Fine-empty and coarse overlap do not inflate total volume"), Overlap.KnownVolume, int64(49 * 64));

    Query.CenterBlock = FIntPoint(-4, -4);
    Query.OuterRadius = 2;
    const FExternalLodCoveragePage VoxyLower[] = {{FIntVector(-32, -32, -32), 32, 0, 32, {}}};
    const auto Voxy = MeasureExternalLodCoverage(Query, VoxyLower, {});
    TestEqual(TEXT("One native Voxy slab covers half the full-height volume"), Voxy.NativeVolume, int64(25 * 32));
    TestEqual(TEXT("No horizontal column is complete when an entire Y slab never arrived"), Voxy.NativeFullHeightColumns, int64(0));
    TestTrue(TEXT("The missing slab starts exactly above the known air"), Voxy.FirstMissing.IsSet() && Voxy.FirstMissing->Y == 0);

    const uint64 Unknown[] = {0};
    const FExternalLodCoveragePage Conflicting[] = {Pages[1], {Pages[1].Origin, 32, 0, 8, Unknown}};
    const auto Conflict = MeasureExternalLodCoverage(Query, Conflicting, {});
    TestTrue(TEXT("Conflicting observations of the same current key cannot create a proof"),
        Conflict.Error == EExternalLodCoverageError::ConflictingPage && Conflict.KnownVolume == 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalLodNativeCoverageNearTest, "MinecraftVoxelClipmap.ExternalLod.Coverage.ActualNearMask",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FExternalLodNativeCoverageNearTest::RunTest(const FString&)
{
    const FExternalLodCoverageQuery Query{FIntPoint(-4, -4), 0, 2, -32, 64, 0, EExternalLodCoverageFootprint::Square};
    const FExternalLodCoveragePage Lower[] = {{FIntVector(-32, -32, -32), 32, 0, 32, {}}};
    TMap<FIntPoint, uint32> NearSections{{FIntPoint(-1, -1), 0u}, {FIntPoint(0, -1), MAX_uint32}};
    const auto Uncommitted = MeasureExternalLodCoverage(Query, Lower, NearSections);
    TestEqual(TEXT("A nominal near footprint and a neighboring full mask cannot fill this chunk"),
        Uncommitted.FullHeightColumns, int64(0));
    NearSections[FIntPoint(-1, -1)] = 0xA;
    const auto Partial = MeasureExternalLodCoverage(Query, Lower, NearSections);
    TestEqual(TEXT("Discontinuous near section bits retain the gap"), Partial.KnownVolume, int64(25 * 48));
    TestTrue(TEXT("Near coverage holes are reported in world Y"), Partial.FirstMissing.IsSet() && Partial.FirstMissing->Y == 0);
    NearSections[FIntPoint(-1, -1)] = 0xC;
    const auto Full = MeasureExternalLodCoverage(Query, Lower, NearSections);
    TestEqual(TEXT("The real two-section near mask fills precisely the missing upper slab"),
        Full.FullHeightColumnsAtDetail, int64(25));
    TestEqual(TEXT("Near meshes cannot masquerade as native provider data"), Full.NativeFullHeightColumns, int64(0));
    TestTrue(TEXT("No remaining miss with the complete published near mask"), !Full.FirstMissing);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalLodLargeCoverageSnapshotTest, "MinecraftVoxelClipmap.ExternalLod.Coverage.LargeSnapshot",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FExternalLodLargeCoverageSnapshotTest::RunTest(const FString&)
{
    constexpr int32 Inner = 256 * 16, Outer = 512 * 16;
    constexpr int32 Bottom = -64, Height = 384;
    constexpr int32 EdgeInSamples = 8, Detail = 3, PageBlocks = EdgeInSamples << Detail;
    constexpr int32 SquarePages = 257 * 257;
    constexpr int64 SquareColumns = int64(2 * Outer + 1) * (2 * Outer + 1);
    constexpr int64 OuterColumns = 158'121'496;
    const FIntPoint Center(128, 0);
    const FIntRect Square(Center - FIntPoint(Outer), Center + FIntPoint(Outer + 1));
    const FIntRect NearMaskBounds(FIntPoint(0, -600), FIntPoint(600, 600));
    const TMap<FIntPoint, uint32> NearSections{{FIntPoint(8, 0), 0xFFFFFFu}, {FIntPoint(-1, 0), 0xFFFFFFu},
        {FIntPoint(521, 0), 0xFFFFFFu}, {FIntPoint(9, 0), 0u}};

    TMap<FExternalLodKey, FExternalLodCoveragePagePtr> Ledger;
    Ledger.Reserve(FExternalLodCoverageSnapshot::PageLimit + 3);
    const auto AddPage = [&Ledger](FExternalLodKey Key)
    {
        auto Page = MakeShared<FExternalLodCoveragePageSnapshot, ESPMode::ThreadSafe>();
        Page->Key = Key;
        Page->Height = Height;
        Page->Edge = EdgeInSamples;
        Ledger.Add(Key, MoveTemp(Page));
    };
    for (int32 Z = Square.Min.Y; Z < Square.Max.Y; Z += PageBlocks)
        for (int32 X = Square.Min.X; X < Square.Max.X; X += PageBlocks)
            AddPage({FIntVector(X, Bottom, Z), Detail});
    AddPage({FIntVector(Square.Min.X - PageBlocks, Bottom, Square.Min.Y), Detail});
    AddPage({FIntVector(Square.Max.X - 1 + PageBlocks, Bottom, 0), Detail});

    FExternalLodCoverageSnapshot Snapshot;
    TArray<FExternalLodCoveragePage> Views;
    const auto Capture = [&]()
    {
        Views.Reset();
        if (!Snapshot.Capture(Ledger, Square, NearMaskBounds, NearSections)) return false;
        Views.Reserve(Snapshot.Pages.Num());
        for (const auto& Page : Snapshot.Pages) Views.Add(Page->View());
        return true;
    };
    if (!TestTrue(TEXT("More than 65,536 in-bounds pages can be measured"), Capture())) return false;
    TestEqual(TEXT("Pages outside or merely touching the square are not captured"), Snapshot.Pages.Num(), SquarePages);
    TestTrue(TEXT("Only a known near column inside the published mask and query is captured"),
        Snapshot.Near.Num() == 1 && Snapshot.Near.Contains(FIntPoint(8, 0)));

    FExternalLodCoverageQuery Query{Center, 0, Outer, Bottom, Height, 4, EExternalLodCoverageFootprint::Square};
    const auto Complete = MeasureExternalLodCoverage(Query, Views, Snapshot.Near);
    TestTrue(TEXT("The large native dataset fits the quadtree budget"), Complete.Error == EExternalLodCoverageError::None);
    TestEqual(TEXT("The full-height fine pages include the positive boundary"), Complete.FullHeightColumnsAtDetail, SquareColumns);
    TestEqual(TEXT("Complete native coverage retains the full vertical volume"), Complete.NativeVolume, SquareColumns * Height);

    const FIntVector Rim(Square.Max.X - 1, Bottom, 0);
    TestEqual(TEXT("Remove the fine page covering the easternmost circle column"), Ledger.Remove({Rim, Detail}), 1);
    AddPage({FIntVector(8192, Bottom, 0), 5});
    if (!TestTrue(TEXT("The mixed-detail snapshot remains measurable"), Capture())) return false;
    Query.Footprint = EExternalLodCoverageFootprint::Circle;
    Query.InnerRadius = Inner;
    const auto Mixed = MeasureExternalLodCoverage(Query, Views, Snapshot.Near);
    TestEqual(TEXT("The outer circle retains its inclusive boundary"), Mixed.RequiredColumns, OuterColumns);
    TestEqual(TEXT("A coarse page restores native coverage at the rim"), Mixed.NativeFullHeightColumns, OuterColumns);
    TestEqual(TEXT("The coarse page cannot satisfy the strict detail target"), Mixed.FullHeightColumnsAtDetail, OuterColumns - 1);
    TestEqual(TEXT("The uncovered fine volume is exactly one full-height rim column"),
        Mixed.KnownVolumeAtDetail, (OuterColumns - 1) * Height);
    TestTrue(TEXT("The strict failure identifies the rim at the world floor"), Mixed.FirstTooCoarse && *Mixed.FirstTooCoarse == Rim);

    const int32 PageLimit = FExternalLodCoverageSnapshot::PageLimit;
    for (int32 Index = 0; Index <= PageLimit - SquarePages; ++Index)
    {
        if (Index == PageLimit - SquarePages)
        {
            TestTrue(TEXT("The snapshot accepts exactly its in-domain page budget"),
                Snapshot.Capture(Ledger, Square, NearMaskBounds, NearSections));
            TestEqual(TEXT("The admitted snapshot contains every in-domain page up to the limit"), Snapshot.Pages.Num(), PageLimit);
        }
        AddPage({FIntVector(Square.Min.X + (Index % 256) * 8, Bottom, Square.Min.Y + (Index / 256) * 8), 0});
    }
    TestFalse(TEXT("A snapshot beyond its budget reports capacity failure"),
        Snapshot.Capture(Ledger, Square, NearMaskBounds, NearSections));
    return true;
}
}
#endif
