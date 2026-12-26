#include "BridgeWire.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDirtyChunkWireContract, "MinecraftUEViewer.Pyramid.DirtyChunkWire",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FDirtyChunkWireContract::RunTest(const FString&)
{
    constexpr uint8 Bytes[] = {
        0, 0, 0, 21, 1, 0, 19, 0, 2,
        'm', 'i', 'n', 'e', 'c', 'r', 'a', 'f', 't', ':', 'o', 'v', 'e', 'r', 'w', 'o', 'r', 'l', 'd',
        0, 0, 0, 12, 255, 255, 255, 246,
        255, 255, 255, 194, 0, 0, 0, 4,
    };
    BridgeWire::FDirtyChunkBatch Batch;
    TestTrue(TEXT("Accept valid message 48"), BridgeWire::DecodeDirtyChunkBatch({Bytes}, sizeof(Bytes), Batch));
    TestTrue(TEXT("Accept current world and dimension"), Batch.Matches(21, TEXT("minecraft:overworld")));
    TestFalse(TEXT("Discard a previous epoch"), Batch.Matches(22, TEXT("minecraft:overworld")));
    TestFalse(TEXT("Discard a different dimension"), Batch.Matches(21, TEXT("minecraft:the_nether")));
    TestEqual(TEXT("First signed coordinate"), Batch.Chunks[0], FIntPoint(12, -10));
    TestEqual(TEXT("Second signed coordinate"), Batch.Chunks[1], FIntPoint(-62, 4));
    TestFalse(TEXT("Reject truncated body"), BridgeWire::DecodeDirtyChunkBatch({Bytes}, sizeof(Bytes) - 1, Batch));
    TArray<uint8> Corrupt(Bytes, UE_ARRAY_COUNT(Bytes));
    Corrupt[4] = 0;
    TestFalse(TEXT("Reject undeclared reason"), BridgeWire::DecodeDirtyChunkBatch({Corrupt.GetData()}, Corrupt.Num(), Batch));
    Corrupt[4] = 1;
    Corrupt[28] = 10;
    TestFalse(TEXT("Reject coordinate outside the Minecraft world"), BridgeWire::DecodeDirtyChunkBatch({Corrupt.GetData()}, Corrupt.Num(), Batch));
    FMemory::Memcpy(Corrupt.GetData() + 28, Bytes + 36, 8);
    TestFalse(TEXT("Reject duplicate coordinate"), BridgeWire::DecodeDirtyChunkBatch({Corrupt.GetData()}, Corrupt.Num(), Batch));
    AddInfo(TEXT("DirtyChunkBatch v30 reason=1 two signed columns, epoch and dimension mismatch, truncation, reason, range and duplicates"));
    return true;
}
#endif
