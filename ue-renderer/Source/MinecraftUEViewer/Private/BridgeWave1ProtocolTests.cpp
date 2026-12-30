#include "BridgeAuxOutbound.h"
#include "BridgeWire.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Misc/Parse.h"

namespace
{
TArray<uint8> FromHex(FStringView Hex)
{
    TArray<uint8> Bytes;
    Bytes.Reserve(Hex.Len() / 2);
    for (int32 I = 0; I < Hex.Len(); I += 2)
    {
        Bytes.Add(uint8((FParse::HexDigit(Hex[I]) << 4) | FParse::HexDigit(Hex[I + 1])));
    }
    return Bytes;
}

template <typename T>
void CheckFixture(FAutomationTestBase& Test, BridgeWire::EMessage Type, const TArray<uint8>& Frame,
    bool (*Decode)(BridgeWire::FReader, int32, T&), TArray<uint8> (*Encode)(const T&))
{
    const FString Label = FString::Printf(TEXT("Msg %d"), int32(Type));
    Test.TestEqual(Label + TEXT(" type"), Frame[4], uint8(Type));
    Test.TestEqual(Label + TEXT(" length prefix"), BridgeWire::ReadBigEndian(Frame.GetData()), uint32(Frame.Num() - 4));
    T Decoded;
    if (Test.TestTrue(Label + TEXT(" golden bytes decode"), Decode({Frame.GetData() + 5}, Frame.Num() - 5, Decoded)))
    {
        Test.TestTrue(Label + TEXT(" re-encodes identical wire bytes"), Encode(Decoded) == Frame);
    }
    Test.TestFalse(Label + TEXT(" rejects truncation"), Decode({Frame.GetData() + 5}, Frame.Num() - 6, Decoded));
    TArray<uint8> Extra = Frame;
    Extra.Add(0);
    Test.TestFalse(Label + TEXT(" rejects trailing byte"), Decode({Extra.GetData() + 5}, Extra.Num() - 5, Decoded));
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWave1WireTest, "MinecraftUEViewer.Wave1.Wire",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWave1WireTest::RunTest(const FString&)
{
    using namespace BridgeWire;
    auto Query = FromHex(TEXT("0000002e3381234567fedcba980101000f6d696e6563726166743a73746f6e6500106d696e6563726166743a706c61696e73"));
    auto Reply = FromHex(TEXT("000000443481234567fedcba9800010001000f6d696e6563726166743a73746f6e6501112233445566070800")
        TEXT("00106d696e6563726166743a706c61696e7302102030405060708090"));
    auto Lights = FromHex(TEXT("0000003b35812345670001deadbeef02811234560e3ff8000000000000c0020000000000004009000000000000")
        TEXT("42020000408800003f40000081007f2dabcd"));
    const auto Control = FromHex(TEXT("0000000936fedcba9802801234"));
    auto Result = FromHex(TEXT("0000002737fedcba98020312343fc00000401000003f400000001063617074757265732fe5b8a72e637376"));
    CheckFixture(*this, EMessage::ClipmapMaterialQuery, Query, DecodeClipmapMaterialQuery, EncodeClipmapMaterialQuery);
    CheckFixture(*this, EMessage::ClipmapMaterialReply, Reply, DecodeClipmapMaterialReply, EncodeClipmapMaterialReply);
    CheckFixture(*this, EMessage::ApiLights, Lights, DecodeApiLights, EncodeApiLights);
    CheckFixture(*this, EMessage::PerfCaptureControl, Control, DecodePerfCaptureControl, EncodePerfCaptureControl);
    CheckFixture(*this, EMessage::PerfCaptureResult, Result, DecodePerfCaptureResult, EncodePerfCaptureResult);

    FClipmapMaterialQuery DecodedQuery;
    Query[13] = 129;
    TestFalse(TEXT("Query rejects too many blocks"), DecodeClipmapMaterialQuery({Query.GetData() + 5}, Query.Num() - 5, DecodedQuery));
    Query[13] = 1;
    Query[15] = 1;
    TestFalse(TEXT("Query rejects keys over 256 bytes"), DecodeClipmapMaterialQuery({Query.GetData() + 5}, Query.Num() - 5, DecodedQuery));
    Query[15] = 0;
    Query[17] = 0xc0;
    TestFalse(TEXT("Query rejects malformed UTF-8"), DecodeClipmapMaterialQuery({Query.GetData() + 5}, Query.Num() - 5, DecodedQuery));
    DecodedQuery.Blocks.Init(FString::ChrN(MaxClipmapKeyBytes, TEXT('x')), MaxClipmapQueryBlocks);
    TestTrue(TEXT("Query encoder enforces the total payload budget"), EncodeClipmapMaterialQuery(DecodedQuery).IsEmpty());

    FClipmapMaterialReply DecodedReply;
    Reply[17 + 2 + 15 + 9] = 1;
    TestFalse(TEXT("Reply rejects nonzero reserved byte"), DecodeClipmapMaterialReply({Reply.GetData() + 5}, Reply.Num() - 5, DecodedReply));
    Reply[13] = 2;
    TestFalse(TEXT("Reply rejects too many blocks"), DecodeClipmapMaterialReply({Reply.GetData() + 5}, Reply.Num() - 5, DecodedReply));

    FApiLights DecodedLights;
    WriteBigEndian(Lights.GetData() + 21, 0x7ff80000);
    TestFalse(TEXT("Lights reject non-finite coordinates"), DecodeApiLights({Lights.GetData() + 5}, Lights.Num() - 5, DecodedLights));
    Lights[9] = 1;
    TestFalse(TEXT("Lights reject count 257"), DecodeApiLights({Lights.GetData() + 5}, Lights.Num() - 5, DecodedLights));

    FPerfCaptureResult DecodedResult;
    Result[25] = 0x11;
    TestFalse(TEXT("Result rejects paths above 4096 bytes"), DecodePerfCaptureResult({Result.GetData() + 5}, Result.Num() - 5, DecodedResult));
    DecodedResult.Path = FString::ChrN(4096, TEXT('x'));
    auto MaxPath = EncodePerfCaptureResult(DecodedResult);
    TestEqual(TEXT("Result allows a 4096-byte path"), MaxPath.Num(), 5 + MaxPerfCaptureResultBytes);
    DecodedResult.Path.AppendChar(TEXT('x'));
    TestTrue(TEXT("Result encoder rejects oversize paths"), EncodePerfCaptureResult(DecodedResult).IsEmpty());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWave1AuxChannelTest, "MinecraftUEViewer.Wave1.AuxChannel",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWave1AuxChannelTest::RunTest(const FString&)
{
    using namespace BridgeWire;
    FBridgeAuxOutbound Outbound;
    const auto Query = EncodeClipmapMaterialQuery({5, 12, {TEXT("minecraft:stone")}, {}});
    FPerfCaptureResult Capture;
    Capture.RequestId = 13;
    const auto Result = EncodePerfCaptureResult(Capture);
    TestTrue(TEXT("Enqueue material query"), Outbound.Enqueue(TArray<uint8>(Query)));
    TestTrue(TEXT("Enqueue result behind query"), Outbound.Enqueue(TArray<uint8>(Result)));

    TArray<uint8> Stream;
    auto Write = [&Stream](TConstArrayView<uint8> Data, int32 Limit)
    {
        const int32 Sent = FMath::Min(Data.Num(), Limit);
        Stream.Append(Data.GetData(), Sent);
        return Sent;
    };
    const auto WouldBlock = [](TConstArrayView<uint8>) { return 0; };
    TestTrue(TEXT("Would-block before the first byte"), Outbound.Flush(WouldBlock));
    TestEqual(TEXT("Untouched frame does not own the socket"), Outbound.GetOffset(), 0);
    TestTrue(TEXT("Partial header send"), Outbound.Flush([&Write](auto Data) { return Write(Data, 3); }));
    TestEqual(TEXT("Partial header owns the socket"), Outbound.GetOffset(), 3);
    TestTrue(TEXT("Would-block on that partial header"), Outbound.Flush(WouldBlock));
    TestEqual(TEXT("Retry retains the cursor"), Outbound.GetOffset(), 3);
    TestEqual(TEXT("Only first three bytes reached the stream"), Stream.Num(), 3);
    const auto SendRest = [&Write](auto Data) { return Write(Data, MAX_int32); };
    TestTrue(TEXT("Finish only the first frame before yielding to legacy input"), Outbound.Flush(SendRest));
    TestEqual(TEXT("Release socket between two complete frames"), Outbound.GetOffset(), 0);
    TestTrue(TEXT("First frame matches FIFO"), Stream == Query);

    // A legacy frame can be inserted here, at the packet boundary.
    const auto Legacy = FromHex(TEXT("000000010d"));
    Stream.Append(Legacy);
    TestTrue(TEXT("Send second frame"), Outbound.Flush(SendRest));
    TArray<uint8> Expected = Query;
    Expected.Append(Legacy);
    Expected.Append(Result);
    TestTrue(TEXT("Legacy and auxiliary frames stay intact and FIFO"), Stream == Expected);
    auto Invalid = Result;
    Invalid[3] = 0;
    TestFalse(TEXT("Reject mismatched length prefix"), Outbound.Enqueue(MoveTemp(Invalid)));
    for (int32 I = 0; I < FBridgeAuxOutbound::MaxQueuedFrames; ++I)
    {
        TestTrue(TEXT("Queue accepts frames up to its cap"), Outbound.Enqueue(TArray<uint8>(Query)));
    }
    TestFalse(TEXT("Full queue reports backpressure"), Outbound.Enqueue(TArray<uint8>(Result)));
    TestFalse(TEXT("Fatal send error propagates"), Outbound.Flush([](TConstArrayView<uint8>) { return INDEX_NONE; }));
    Outbound.Reset();
    TestTrue(TEXT("Disconnect discards queued data and the write cursor"), !Outbound.HasQueuedFrames() && Outbound.GetOffset() == 0);

    const TArray<uint8> Close{0, 0, 0, 1, uint8(EMessage::Close)};
    Stream.Reset();
    Outbound.Enqueue(TArray<uint8>(Query));
    Outbound.Enqueue(TArray<uint8>(Result));
    Outbound.Flush([&Write](auto Data) { return Write(Data, 3); });
    int32 Waits = 0;
    const auto Wait = [&Waits] { ++Waits; };
    const auto HasTime = [] { return true; };
    TestTrue(TEXT("Complete a partial auxiliary frame, then a partial Close"),
        Outbound.DrainAndClose(false, [&](TConstArrayView<uint8> Data)
        {
            return Waits == 0 ? 0 : Write(Data, 2);
        }, HasTime, HasTime, Wait));
    Expected = Query;
    Expected.Append(Close);
    TestTrue(TEXT("Close follows the intact frame and skips untouched messages"), Stream == Expected && Waits > 1);

    Stream.Reset();
    Outbound.Enqueue(TArray<uint8>(Result));
    Stream.Add(Close[0]); // already written by the window-close callback
    TestTrue(TEXT("Adopt the already sent Close byte"), Outbound.AdoptPartialClose(1));
    TestTrue(TEXT("Previously started Close finishes exactly once"),
        Outbound.DrainAndClose(true, SendRest, [] { return false; }, HasTime, Wait) && Stream == Close);

    Stream.Reset();
    Outbound.Enqueue(TArray<uint8>(Query));
    Outbound.Flush([&Write](auto Data) { return Write(Data, 3); });
    Waits = 0;
    TestFalse(TEXT("Shutdown timeout forbids inserting Close into an unfinished frame"),
        Outbound.DrainAndClose(false, WouldBlock, HasTime, [&] { return Waits < 2; }, Wait));
    TestEqual(TEXT("Timed-out frame retains only the bytes actually sent"), Stream.Num(), 3);
    return true;
}
#endif
