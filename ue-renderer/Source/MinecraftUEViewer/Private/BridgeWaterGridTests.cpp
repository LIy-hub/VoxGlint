#include "BridgeWaterGrid.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterGridShiftTest,
    "MinecraftUEViewer.SceneLifecycle.WaterGrid.ShiftMatchesRebuild",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterGridShiftTest::RunTest(const FString& Parameters)
{
    constexpr uint32 Known = 1u << 26;
    constexpr uint32 Water = Known | (1u << 27) | (1u << 28) | (4u << 17) | 64u;
    TMap<FIntPoint, TArray<uint32>> Chunks;
    for (int32 Z = -12; Z <= 12; ++Z)
    {
        for (int32 X = -12; X <= 12; ++X)
        {
            TArray<uint32>& Cells = Chunks.Add(FIntPoint(X, Z));
            Cells.Init(Water, 256);
            const int32 Offset = (X * 31 + Z * 17) & 255;
            Cells[Offset] = Known;
            Cells[(Offset + 5) & 255] |= 1u << 29; // Ice
            Cells[(Offset + 25) & 255] |= 1u << 30; // Obstacle
            Cells[(Offset + 26) & 255] = Water - 1; // Raised lip
        }
    }

    BridgeWaterGrid::FCache Cache;
    FIntRect Old(-128, -128, 128, 128);
    BridgeWaterGrid::MoveWindow(Chunks, Cache, Old, Old, {});
    Swap(Cache.Current, Cache.Next);
    const uint32* OriginalCells = Cache.Work.Cells.GetData();
    const uint8* OriginalClearance = Cache.Work.Clearance.GetData();
    const auto Verify = [&](const FIntRect& Window, TOptional<FIntRect> Dirty)
    {
        BridgeWaterGrid::MoveWindow(Chunks, Cache, Old, Window, Dirty);
        BridgeWaterGrid::FCache Fresh;
        BridgeWaterGrid::MoveWindow(Chunks, Fresh, Window, Window, {});
        TestTrue(TEXT("Shifted raw cells match a full rebuild"), Cache.Next.Raw == Fresh.Next.Raw);
        TestTrue(TEXT("Shore, fetch, clearance and ice match a full rebuild"), Cache.Next.Field == Fresh.Next.Field);
        TestTrue(TEXT("Filtered water surface matches a full rebuild"), Cache.Next.Surface == Fresh.Next.Surface);
        TestTrue(TEXT("Smaller patches retain the full-grid workspace"),
            OriginalCells == Cache.Work.Cells.GetData() && OriginalClearance == Cache.Work.Clearance.GetData());
        Swap(Cache.Current, Cache.Next);
        Old = Window;
    };
    Verify(FIntRect(-112, -128, 144, 128), {});
    Chunks.Remove(FIntPoint(-2, -1));
    Verify(FIntRect(-128, -144, 128, 112), FIntRect(-32, -16, -16, 0));
    Chunks.Remove(FIntPoint(9, 0));
    Verify(FIntRect(-112, -128, 144, 128), FIntRect(144, 0, 160, 16));
    Verify(FIntRect(640, 640, 896, 896), {});
    TestTrue(TEXT("Teleporting outside loaded water clears old cells"),
        !Cache.Current.Raw.ContainsByPredicate([](FColor Color) { return Color != FColor(0, 0, 0, 0); }));
    Cache.Reset();
    Verify(FIntRect(-128, -128, 128, 128), {});
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterGridUploadTest,
    "MinecraftUEViewer.SceneLifecycle.WaterGrid.TextureSpaceUploads",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterGridUploadTest::RunTest(const FString& Parameters)
{
    const FIntPoint Size(256, 256);
    TArray<FColor> Before;
    Before.Init(FColor(0, 0, 0, 0), Size.X * Size.Y);
    TArray<FColor> After = Before;
    TestEqual(TEXT("First publication uploads the full image"),
        BridgeWaterGrid::ChangedBounds({}, After, Size).Area(), Size.X * Size.Y);
    TestEqual(TEXT("An identical shifted image needs no transfer"),
        BridgeWaterGrid::ChangedBounds(Before, After, Size).Area(), 0);
    Before[120 * 256 + 128] = FColor::White;
    After[120 * 256 + 112] = FColor::White;
    TestTrue(TEXT("The upload erases the old location and writes the new one"),
        BridgeWaterGrid::ChangedBounds(Before, After, Size) == FIntRect(112, 120, 129, 121));
    After[104 * 256 + 120] = FColor::Blue;
    After[127 * 256 + 117] = FColor::Green;
    TestTrue(TEXT("Right and left limits accumulate across rows"),
        BridgeWaterGrid::ChangedBounds(Before, After, Size) == FIntRect(112, 104, 129, 128));
    After[0] = FColor::Red;
    After.Last() = FColor::White;
    TestEqual(TEXT("Opposite corner changes correctly force a full upload"),
        BridgeWaterGrid::ChangedBounds(Before, After, Size).Area(), Size.X * Size.Y);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterShadowGridPatchTest,
    "MinecraftUEViewer.SceneLifecycle.WaterGrid.ShadowLayerInvalidation",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterShadowGridPatchTest::RunTest(const FString& Parameters)
{
    const FIntPoint Size(4, 4);
    const FIntRect Rect(1, 2, 3, 4);
    const FColor Dry(0, 0, 0, 4);
    const FColor Wet(32, 0, 8, 12);
    TArray<FColor> Image;
    Image.Init(Dry, Size.X * Size.Y);
    Image[13] = Wet;
    TArray<FColor> Patch{Dry, Dry, Wet, Dry};
    const auto Changed = [&] { return BridgeWaterGrid::ShadowLayerPatchChanged(Image, Size, Patch, Rect); };
    TestFalse(TEXT("A matching patch compares against its offset in the full texture"), Changed());
    TestTrue(TEXT("No prior image forces a refresh"),
        BridgeWaterGrid::ShadowLayerPatchChanged({}, Size, Patch, Rect));
    Patch[0].A = 0;
    Patch[2].A |= 16 | 32 | 64;
    TestFalse(TEXT("Unknown dry columns and wet sky, ice and obstacle flags do not change the shadow layer"), Changed());
    const FColor WithFlags = Patch[2];
    Patch[2].B |= 192; // Optical biome class.
    TestFalse(TEXT("Optical biome classification does not change the shadow layer"), Changed());
    for (const FColor ChangedCell : {Dry, FColor(33, 0, 8, 12), FColor(32, 8, 8, 12),
        FColor(32, 0, 9, 12), FColor(32, 0, 10, 12), FColor(32, 0, 8, 140)})
    {
        Patch[2] = ChangedCell;
        TestTrue(TEXT("Presence, integer and fractional height, depth and deep change shadow coverage"), Changed());
    }
    Patch[2] = WithFlags;
    Patch[3] = Wet;
    TestTrue(TEXT("Newly wet columns invalidate the shadow"), Changed());
    return !HasAnyErrors();
}

#endif
