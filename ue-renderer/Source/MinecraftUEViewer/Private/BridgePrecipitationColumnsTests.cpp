#include "BridgePrecipitationColumns.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

namespace
{
    constexpr uint16 Column(uint8 Type, uint16 RelativeY, uint16 ClimateBits = 0)
    {
        return uint16(BridgeWire::PrecipValidBit | (uint16(Type) << 12) | RelativeY | ClimateBits);
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgePrecipitationColumnsValueTest,
    "MinecraftUEViewer.SceneLifecycle.PrecipitationColumns.Values",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgePrecipitationColumnsValueTest::RunTest(const FString& Parameters)
{
    FBridgePrecipitationColumns Data;
    TestTrue(TEXT("New scene empty"), Data.IsEmpty());
    int32 Top = 77;
    uint8 Type = 55;
    TestFalse(TEXT("Missing column"), Data.SampleColumn(-1, -1, -64, Top, Type));
    TestEqual(TEXT("Missing column leaves top output"), Top, 77);
    TestEqual(TEXT("Missing column leaves type output"), Type, uint8(55));

    TArray<uint16> Wire;
    Wire.Init(Column(1, 4), 256);
    Wire[0] = 19;                                // no validity bit
    Wire[1] = Column(3, 2);                     // unknown/reserved type
    Wire[2] = Column(2, 321);                   // above world height
    Wire[3] = Column(0, 320);                   // valid dry, exactly top boundary
    Wire[255] = Column(2, 0, 0x8800);           // climate bits preserved
    int32 Index = 0;
    const TConstArrayView<uint16> Cells = Data.ReplaceChunk(FIntPoint(-1, -1), 320,
        [&]() { return Wire[Index++]; });
    TestEqual(TEXT("Exactly 256 reads"), Index, 256);
    TestEqual(TEXT("Fixed cell count"), Cells.Num(), 256);
    TestEqual(TEXT("Invalid validity normalized"), Cells[0], uint16(0));
    TestEqual(TEXT("Invalid type normalized"), Cells[1], uint16(0));
    TestEqual(TEXT("Invalid height normalized"), Cells[2], uint16(0));
    TestTrue(TEXT("Valid dry sample"), Data.SampleColumn(-13, -16, -64, Top, Type));
    TestEqual(TEXT("Top boundary"), Top, 256);
    TestEqual(TEXT("Dry type"), Type, uint8(0));
    TestEqual(TEXT("Negative chunk final corner and climate bits"), Data.GetColumnCode(-1, -1), Wire[255]);
    TestTrue(TEXT("Final corner sample"), Data.SampleColumn(-1, -1, -64, Top, Type));
    TestEqual(TEXT("Negative minimum"), Top, -64);
    TestEqual(TEXT("Snow type"), Type, uint8(2));
    TestEqual(TEXT("Adjacent absent chunk"), Data.GetColumnCode(0, -1), uint16(0));

    Index = 0;
    Data.ReplaceChunk(FIntPoint(-1, -1), 320, [&]() { ++Index; return Column(0, 1); });
    TestEqual(TEXT("Replace exactly one chunk"), Data.Num(), 1);
    TestEqual(TEXT("Replacement updates final cell"), Data.GetColumnCode(-1, -1), Column(0, 1));
    TestEqual(TEXT("Replacement updates first cell"), Data.GetColumnCode(-16, -16), Column(0, 1));
    TestFalse(TEXT("Missing removal"), Data.DropChunk(FIntPoint(0, 0)));
    TestTrue(TEXT("Present removal"), Data.DropChunk(FIntPoint(-1, -1)));
    TestFalse(TEXT("Duplicate removal"), Data.DropChunk(FIntPoint(-1, -1)));
    TestTrue(TEXT("Last chunk removed"), Data.IsEmpty());
    TestEqual(TEXT("Missing grid borrow"), Data.FindChunk(FIntPoint(-1, -1)).Num(), 0);
    Data.ReplaceChunk(FIntPoint(5, 5), 320, [] { return Column(1, 1); });
    Data.Reset();
    Data.Reset();
    TestTrue(TEXT("Reset idempotent"), Data.IsEmpty());
    TestEqual(TEXT("Old scene has no cells"), Data.GetColumnCode(80, 80), uint16(0));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgePrecipitationColumnsNearbyTest,
    "MinecraftUEViewer.SceneLifecycle.PrecipitationColumns.NearbyMask",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgePrecipitationColumnsNearbyTest::RunTest(const FString& Parameters)
{
    FBridgePrecipitationColumns Data;
    for (int32 Z = -3; Z <= 3; ++Z)
    {
        for (int32 X = -3; X <= 3; ++X)
        {
            int32 I = 0;
            Data.ReplaceChunk(FIntPoint(X, Z), 320, [&]()
            {
                const int32 N = I++;
                if ((N + X * 9 + Z * 7) % 17 == 0) return Column(1, 128);
                if ((N + X * 3 - Z * 13) % 23 == 0) return Column(2, 10);
                return uint16(0);
            });
        }
    }
    // Independent block-by-block oracle over the inclusive square (not another chunk-loop).
    for (int32 Z = -19; Z <= 19; Z += 7)
    {
        for (int32 X = -19; X <= 19; X += 5)
        {
            for (const int32 Radius : {-9, 0, 1, 15, 16, 31, 128, 145})
            {
                const int32 R = FMath::Clamp(Radius, 0, 128);
                uint8 Expected = 0;
                for (int32 Dz = -R; Dz <= R; ++Dz)
                {
                    for (int32 Dx = -R; Dx <= R; ++Dx)
                    {
                        Expected |= BridgeWire::PrecipType(Data.GetColumnCode(X + Dx, Z + Dz));
                    }
                }
                TestEqual(TEXT("Nearby mask agrees with block oracle"),
                    Data.GetNearbyMask(FIntPoint(X, Z), Radius), Expected);
            }
        }
    }
    Data.Reset();
    TestEqual(TEXT("Empty world mask"), Data.GetNearbyMask(FIntPoint(0, 0), 128), uint8(0));
    return true;
}
#endif
