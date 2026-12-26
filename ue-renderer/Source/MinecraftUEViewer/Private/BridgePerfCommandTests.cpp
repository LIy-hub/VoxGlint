#include "BridgePerfCommand.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING && UE_TRACE_ENABLED
#include "ProfilingDebugging/TraceAuxiliary.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgePerfControlTest, "MinecraftUEViewer.PerfCapture.Control",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgePerfControlTest::RunTest(const FString& Parameters)
{
    using FPerf = FBridgePerfCommand;
    const FString Root = FPaths::ProjectIntermediateDir() / TEXT("CodexTemp/PerfTests") / FGuid::NewGuid().ToString();
    FPerf Perf(Root, false);
    TestEqual(TEXT("zero means 240 frames"), FPerf::FrameLimit(0), 240);
    TestEqual(TEXT("minimum 60"), FPerf::FrameLimit(1), 60);
    TestEqual(TEXT("maximum 600"), FPerf::FrameLimit(65535), 600);
    TestEqual(TEXT("valid count retained"), FPerf::FrameLimit(181), 181);
    TestEqual(TEXT("idle query"), Perf.Handle({9, 3, 0, 0}, false)->Status, uint8(FPerf::Idle));
    TestEqual(TEXT("zero request ID"), Perf.Handle({0, 1, 0, 0}, false)->Status, uint8(FPerf::Invalid));
    TestEqual(TEXT("unknown command"), Perf.Handle({9, 4, 0, 0}, false)->Status, uint8(FPerf::Invalid));
    TestEqual(TEXT("unknown flag"), Perf.Handle({9, 1, 4, 0}, false)->Status, uint8(FPerf::Invalid));
    TestEqual(TEXT("photo mode busy"), Perf.Handle({9, 1, 0, 0}, true)->Status, uint8(FPerf::Busy));
    TestFalse(TEXT("accepted capture waits for frames"), Perf.Handle({9, 1, 0, 60}, false).IsSet());
    TestEqual(TEXT("parallel start busy"), Perf.Handle({11, 1, 0, 0}, false)->Status, uint8(FPerf::Busy));
    TestEqual(TEXT("stale cancellation leaves capture active"), Perf.Handle({11, 2, 0, 0}, false)->Status, uint8(FPerf::Busy));
    TestEqual(TEXT("active query"), Perf.Handle({11, 3, 0, 0}, false)->Status, uint8(FPerf::Running));
    TestEqual(TEXT("cancel active ID"), Perf.Handle({9, 2, 0, 0}, false)->Status, uint8(FPerf::Cancelled));
    TestFalse(TEXT("start zero-sample capture"), Perf.Handle({10, 1, 0, 600}, false).IsSet());
    TestEqual(TEXT("graceful stop without samples cancels"),
        Perf.Handle({10, 2, FPerf::FlagFinishGracefully, 0}, false)->Status, uint8(FPerf::Cancelled));
    Perf.CancelIfRunning();
    TestEqual(TEXT("disconnect resets old status"), Perf.Handle({9, 3, 0, 0}, false)->Status, uint8(FPerf::Idle));
    IFileManager::Get().DeleteDirectory(*Root, false, true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgePerfOutputTest, "MinecraftUEViewer.PerfCapture.OutputAndWire",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgePerfOutputTest::RunTest(const FString& Parameters)
{
    using FPerf = FBridgePerfCommand;
    const FString Root = FPaths::ProjectIntermediateDir() / TEXT("CodexTemp/PerfTests") / FGuid::NewGuid().ToString();
    FPerf Perf(Root, false);
    TestFalse(TEXT("start lightweight capture"), Perf.Handle({123, 1, 1, 60}, false, 987654321).IsSet());
    uint8 Wire[FPerf::StampBytes] = {};
    const uint64 Counter = FPlatformTime::Cycles64();
    const uint64 Frequency = uint64(0.5 + 1.0 / FPlatformTime::GetSecondsPerCycle64());
    BridgeWire::WriteBigEndian(Wire, 123);
    BridgeWire::WriteBigEndian(Wire + 4, uint32(Counter >> 32));
    BridgeWire::WriteBigEndian(Wire + 8, uint32(Counter));
    TestEqual(TEXT("zero frequency rejected"), Perf.ReadStamp({Wire}).Counter, uint64(0));
    BridgeWire::WriteBigEndian(Wire + 12, uint32(Frequency >> 32));
    BridgeWire::WriteBigEndian(Wire + 16, uint32(Frequency));
    const auto Sample = Perf.ReadStamp({Wire});
    TestEqual(TEXT("same QPC domain"), Sample.Counter, Counter);
    FPerf::FStamp Latest;
    // Simulate more replacements than the former independent token table held.
    for (int32 Index = 0; Index < 4100; ++Index) Latest = Perf.ReadStamp({Wire});
    BridgeWire::WriteBigEndian(Wire, 124);
    TestEqual(TEXT("foreign request ignored"), Perf.ReadStamp({Wire}).Counter, uint64(0));
    Perf.CommitEdit(2, 92, Latest);
    TestEqual(TEXT("commit consumes its timing record"), Latest.Counter, uint64(0));
    Perf.CommitEdit(2, 92, Latest);
    Perf.LookAck(2, 17, 5.0, 10);
    Perf.Mark(FPerf::EStage::LookInputLocal, 2, 14, 10);
    Perf.ResolveLocalLook(false);
    Perf.Mark(FPerf::EStage::LookInputLocal, 2, 15, 10);
    Perf.Mark(FPerf::EStage::LookInputLocal, 2, 16, 10);
    Perf.ResolveLocalLook(true);
    Perf.Mark(FPerf::EStage::EditDescriptor, 2, 92, 0, Counter);
    const auto RenderTiming = Perf.GetRenderTiming();
    const FPerf::FRenderMarker RenderMarker{92, 8};
    FPerf::MarkTerrainRender(RenderTiming, 2, 234, MakeArrayView(&RenderMarker, 1));
    Perf.PresentWorld(2, 12, Sample);
    Perf.FrameEnd(2, 20, 4.5, 1.1, 2.2);
    Perf.ResetSceneTiming();
    auto Late = Sample;
    Perf.CommitEdit(3, 93, Late);
    Perf.PresentWorld(3, 13, Sample);
    Perf.FrameEnd(3, 2, 2.0, 0.3, 0.6);
    for (int32 Index = 0; Index < 59; ++Index)
        TestFalse(TEXT("capture has not finished"), Perf.Tick().IsSet());
    const auto Result = Perf.Tick();
    if (TestTrue(TEXT("60th frame completed"), Result.IsSet()))
    {
        TestEqual(TEXT("captured frame count"), Result->CapturedFrames, uint16(60));
        TestEqual(TEXT("capture succeeded"), Result->Status, uint8(FPerf::Complete));
        TestEqual(TEXT("lightweight mode"), Result->Mode, uint8(FPerf::Lightweight));
        TestFalse(TEXT("absolute path"), FPaths::IsRelative(Result->Path));
        for (const TCHAR* Name : {TEXT("frames.csv"), TEXT("settings.txt"), TEXT("summary.json"), TEXT("status.txt"), TEXT("bridge-clock.json")})
            TestTrue(Name, IFileManager::Get().FileSize(*(Result->Path / Name)) > 0);
        FString Rows;
        FFileHelper::LoadFileToString(Rows, *(Result->Path / TEXT("frames.csv")));
        TArray<FString> Lines;
        Rows.ParseIntoArrayLines(Lines);
        TestEqual(TEXT("one header and 60 samples"), Lines.Num(), 61);
        FString Timing;
        TestTrue(TEXT("QPC metadata shares the reset nonce"), FFileHelper::LoadFileToString(Timing, *(Result->Path / TEXT("bridge-clock.json")))
            && Timing.Contains(TEXT("\"session\":\"987654321\"")) && Timing.Contains(FString::Printf(TEXT("\"frequency\":%llu"), Frequency)));
        TestTrue(TEXT("render queue and descriptor events use the same token"), FFileHelper::LoadFileToString(Timing, *(Result->Path / TEXT("bridge-timing.csv")))
            && Timing.Contains(TEXT("234,2,editRenderApplied,92,0.000000,"))
            && Timing.Contains(FString::Printf(TEXT(",2,editDescriptor,92,0.000000,%llu,0"), Counter)));
        TestTrue(TEXT("one camera transform consumes both mouse inputs after the cancellation boundary"),
            Timing.Contains(TEXT(",2,lookLocalAdopt,15,")) && Timing.Contains(TEXT(",2,lookLocalAdopt,16,"))
                && Timing.Contains(TEXT(",2,lookLocalCancelled,14,")) && !Timing.Contains(TEXT(",2,lookLocalAdopt,14,")));
        TestTrue(TEXT("stage timing summary"), FFileHelper::LoadFileToString(Timing, *(Result->Path / TEXT("bridge-percentiles.csv"))));
        TestTrue(TEXT("ack latency and no duplicate edits"), Timing.Contains(TEXT("lookAck,1,5.000000"))
            && Timing.Contains(TEXT("editSubmit,1,")));
        TestTrue(TEXT("world timing retires with scene"), Timing.Contains(TEXT("worldBatchAge,1,"))
            && Timing.Contains(TEXT("worldBatchAdopt,1,"))
            && Timing.Contains(TEXT("bridgeTick,2,2.000000,4.500000")));
        TestTrue(TEXT("frame timing summary"), FFileHelper::LoadFileToString(Timing, *(Result->Path / TEXT("summary.json")))
            && Timing.Contains(TEXT("\"p99FrameMs\"")) && Timing.Contains(TEXT("\"invalidClocks\":1"))
            && Timing.Contains(TEXT("\"timingDropped\":0")));
        const TArray<uint8> Encoded = BridgeWire::EncodePerfCaptureResult(*Result);
        BridgeWire::FPerfCaptureResult Decoded;
        if (TestTrue(TEXT("valid result frame"), Encoded.Num() >= 5) &&
            TestTrue(TEXT("round-trip result"), BridgeWire::DecodePerfCaptureResult(
                {Encoded.GetData() + 5}, Encoded.Num() - 5, Decoded)))
        {
            TestEqual(TEXT("request ID"), Decoded.RequestId, uint32(123));
            TestEqual(TEXT("path"), Decoded.Path, Result->Path);
            TestEqual(TEXT("p95"), Decoded.P95FrameMs, Result->P95FrameMs);
        }
    }
    IFileManager::Get().DeleteDirectory(*Root, false, true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgePerfGracefulFinishTest, "MinecraftUEViewer.PerfCapture.GracefulFinish",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgePerfGracefulFinishTest::RunTest(const FString&)
{
    using FPerf = FBridgePerfCommand;
    const FString Root = FPaths::ProjectIntermediateDir() / TEXT("CodexTemp/PerfTests") / FGuid::NewGuid().ToString();
    FPerf Perf(Root, false);
    TestFalse(TEXT("start with 600-frame cap"), Perf.Handle({15, 1, 1, 600}, false).IsSet());
    for (int32 Frame = 0; Frame < 15; ++Frame)
        TestFalse(TEXT("sample before duration elapses"), Perf.Tick().IsSet());
    TestFalse(TEXT("graceful finish waits for Tick"), Perf.Handle({15, 2, FPerf::FlagFinishGracefully, 0}, false).IsSet());
    const auto Result = Perf.Tick();
    if (TestTrue(TEXT("gracefully stopped capture completed"), Result.IsSet()))
    {
        TestEqual(TEXT("duration stop reports Complete"), Result->Status, uint8(FPerf::Complete));
        TestEqual(TEXT("finish excludes the flush tick"), Result->CapturedFrames, uint16(15));
        for (const TCHAR* Name : {TEXT("frames.csv"), TEXT("settings.txt"), TEXT("summary.json"), TEXT("status.txt")})
            TestTrue(Name, IFileManager::Get().FileSize(*(Result->Path / Name)) > 0);
        FString Summary;
        TestTrue(TEXT("summary records exactly 15 samples"),
            FFileHelper::LoadFileToString(Summary, *(Result->Path / TEXT("summary.json")))
            && Summary.Contains(TEXT("\"capturedFrames\":15,")));
        const auto Retried = Perf.Handle({15, 2, FPerf::FlagFinishGracefully, 0}, false);
        TestTrue(TEXT("late finish safely returns existing result"), Retried.IsSet() && Retried->Status == FPerf::Complete);
    }
    IFileManager::Get().DeleteDirectory(*Root, false, true);
    return true;
}

#if !UE_BUILD_SHIPPING && CSV_PROFILER && UE_TRACE_ENABLED
namespace
{
    class FWaitForEnginePerfCapture : public IAutomationLatentCommand
    {
    public:
        explicit FWaitForEnginePerfCapture(FAutomationTestBase& InTest, int32 InGracefulFrames = 0)
            : Test(InTest), Root(FPaths::ProjectIntermediateDir() / TEXT("CodexTemp/PerfTests") / FGuid::NewGuid().ToString()),
              Capture(Root), GracefulFrames(InGracefulFrames)
        {
            TStringBuilder<512> Channels;
            FTraceAuxiliary::GetActiveChannelsString(Channels);
            PreviousChannels = FString(Channels.ToView());
            bHadTrace = FTraceAuxiliary::IsConnected();
            Started = FPlatformTime::Seconds();
            bStarted = !Capture.Handle({321, 1, 1, 60}, false).IsSet();
        }

        bool Update() override
        {
            if (!Test.TestTrue(TEXT("engine profiler accepted start"), bStarted)) return true;
            if (GracefulFrames > 0 && Samples++ == GracefulFrames)
            {
                Test.TestFalse(TEXT("graceful engine stop waits for CSV"),
                    Capture.Handle({321, 2, FBridgePerfCommand::FlagFinishGracefully, 0}, false).IsSet());
            }
            const auto Result = Capture.Tick();
            if (!Result.IsSet())
            {
                if (FPlatformTime::Seconds() - Started < 15.0) return false;
                Test.AddError(TEXT("Engine CSV capture did not complete within 15 seconds"));
                Capture.CancelIfRunning();
                return true;
            }
            Test.TestEqual(TEXT("engine capture completed"), Result->Status, uint8(FBridgePerfCommand::Complete));
            Test.TestEqual(TEXT("CSV profiler mode"), Result->Mode, uint8(FBridgePerfCommand::CsvProfiler));
            Test.TestEqual(TEXT("engine sampled frames"), Result->CapturedFrames, uint16(GracefulFrames > 0 ? GracefulFrames : 60));
            for (const TCHAR* Name : {TEXT("frames.csv"), TEXT("settings.txt"), TEXT("summary.json"), TEXT("status.txt")})
                Test.TestTrue(Name, IFileManager::Get().FileSize(*(Result->Path / Name)) > 0);
            if (!bHadTrace)
            {
                Test.TestTrue(TEXT("engine trace file"), IFileManager::Get().FileSize(*(Result->Path / TEXT("timing.utrace"))) > 0);
            }
            TStringBuilder<512> Channels;
            FTraceAuxiliary::GetActiveChannelsString(Channels);
            TArray<FString> Before, After;
            PreviousChannels.ParseIntoArray(Before, TEXT(","), true);
            FString(Channels.ToView()).ParseIntoArray(After, TEXT(","), true);
            Before.Sort();
            After.Sort();
            Test.TestTrue(TEXT("original trace channels restored"), Before == After);
            Test.TestEqual(TEXT("original trace connection state"), FTraceAuxiliary::IsConnected(), bHadTrace);
            IFileManager::Get().DeleteDirectory(*Root, false, true);
            return true;
        }

    private:
        FAutomationTestBase& Test;
        FString Root;
        FBridgePerfCommand Capture;
        int32 GracefulFrames;
        int32 Samples = 0;
        FString PreviousChannels;
        double Started;
        bool bHadTrace, bStarted;
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgePerfEngineTest, "MinecraftUEViewer.PerfCapture.EngineProfilers",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgePerfEngineTest::RunTest(const FString& Parameters)
{
    ADD_LATENT_AUTOMATION_COMMAND(FWaitForEnginePerfCapture(*this));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgePerfEngineGracefulTest, "MinecraftUEViewer.PerfCapture.EngineGracefulFinish",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgePerfEngineGracefulTest::RunTest(const FString&)
{
    ADD_LATENT_AUTOMATION_COMMAND(FWaitForEnginePerfCapture(*this, 15));
    return true;
}
#endif

#endif
