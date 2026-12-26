#include "BridgeDynamic.h"
#include "BridgeEyeMotion.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr double Delays[] = {0.002, 0.018, 0.005, 0.009, 0.003, 0.021, 0.007, 0.004};

    double Arrival(int32 Index, double Rate)
    {
        return 1.0 + Index / Rate + Delays[Index % UE_ARRAY_COUNT(Delays)];
    }

    // RMS of per-frame travel error relative to uniform motion, excluding startup.
    struct FTravel
    {
        double Last = 0;
        double Squared = 0;
        int32 Frames = 0;
        bool bReversed = false;

        void Add(double X, double Time, double Step)
        {
            if (Time > 2.0)
            {
                bReversed |= X < Last - 1.e-6;
                Squared += FMath::Square((X - Last) / Step - 1.0);
                ++Frames;
            }
            Last = X;
        }

        double Error() const { return FMath::Sqrt(Squared / Frames); }
    };

    BridgeDynamic::FInstance Part(double X, uint32 Mesh = 1)
    {
        return {Mesh, BridgeDynamic::BakedPoseFlag | 7u, FVector(X, 0, 0), FQuat::Identity, 1.0f};
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeMotionEyeTest, "MinecraftUEViewer.Motion.Eye",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeMotionEyeTest::RunTest(const FString& Parameters)
{
    for (const int32 Fps : {60, 90, 120, 144})
    {
        FBridgeEyeMotion Eye;
        FTravel Travel, Baseline;
        int32 Tick = 0;
        double Received = 0;
        double Interval = 0.05;
        for (int32 Frame = 1; Frame <= Fps * 6; ++Frame)
        {
            const double Now = 1.0 + double(Frame) / Fps;
            if (Now >= Arrival(Tick, 20))
            {
                const double Source = Arrival(Tick, 20);
                if (Tick > 0) Interval = FMath::Lerp(Interval, Source - Arrival(Tick - 1, 20), 0.15);
                Received = Now;
                Eye.Observe(Tick + 1, uint64(Source * 1.e9), Now, FVector(Tick, 0, 0),
                    FVector(Tick + 1, 0, 0), false, false);
                ++Tick;
            }
            const double X = Eye.Sample(Now).X;
            if (X > Tick + 1.e-6 || X < Tick - 1.6)
            {
                AddError(FString::Printf(TEXT("Eye %d Hz frame %d tick %d out of range: %.6f"), Fps, Frame, Tick, X));
                return false;
            }
            Travel.Add(X, Now, 20.0 / Fps);
            Baseline.Add(Tick - 1 + FMath::Clamp((Now - Received) / Interval, 0.0, 1.0), Now, 20.0 / Fps);
        }
        AddInfo(FString::Printf(TEXT("Eye %d Hz RMS step error arrival=%.3f playback=%.3f"), Fps, Baseline.Error(), Travel.Error()));
        TestFalse(TEXT("uniform eye motion stays monotonic"), Travel.bReversed);
        TestTrue(TEXT("reduce frame-to-frame eye speed error"), Travel.Error() < 0.6 * Baseline.Error());
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeMotionBoundaryTest, "MinecraftUEViewer.Motion.Boundaries",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeMotionBoundaryTest::RunTest(const FString& Parameters)
{
    FBridgeEyeMotion Eye;
    const FVector A(0, 2, 3), B(1, 2, 3), C(2, 2, 3);
    Eye.Observe(1, 100, 1, A, B, false, false);
    Eye.Observe(1, 100, 1.02, A, B, true, false);
    const FVector Frozen = Eye.Sample(1.02);
    TestTrue(TEXT("pause holds exact sub-tick"), Frozen.Equals(FVector(0.4, 2, 3)) && Eye.Sample(8).Equals(Frozen));
    Eye.Observe(1, 100, 8, A, B, false, false);
    TestTrue(TEXT("resume preserves phase"), Eye.Sample(8).Equals(Frozen));
    Eye.Observe(2, 200, 8.02, B, C, false, false);
    TestTrue(TEXT("early update retains unfinished segment"), Eye.Sample(8.02).Equals(FVector(0.8, 2, 3)));
    TestTrue(TEXT("no extrapolation on stall"), Eye.Sample(20).Equals(C));
    Eye.Observe(7, 400, 20, A, C, false, false);
    TestTrue(TEXT("lost ticks use fresh pair"), Eye.Sample(20).Equals(A));
    Eye.Observe(7, 400, 20.01, A, B, false, true);
    TestTrue(TEXT("same tick teleport snaps"), Eye.Sample(20.01).Equals(B));
    Eye.Observe(1, 10, 21, C, A, false, false);
    TestTrue(TEXT("restart discards history"), Eye.Sample(21).Equals(C));
    Eye = {};
    TestFalse(TEXT("scene reset clears pose"), Eye.HasPose());
    Eye.Observe(1, 50, 1, A, A, false, false);
    Eye.Observe(2, 100, 1.04, A, B, false, false);
    TestTrue(TEXT("first moving tick starts immediately"), Eye.Sample(1.041).X > 0);
    Eye.Observe(3, 150, 1.09, B, B, false, false);
    TestTrue(TEXT("no drift after stop"), Eye.Sample(1.2).Equals(B));
    Eye = {};
    Eye.Observe(1, 100, 1, A, B, false, false);
    const FVector D(3, 2, 3);
    Eye.Observe(3, 200, 1.12, C, D, false, false);
    TestTrue(TEXT("coalesced walk continues from the last shown position"),
        Eye.Sample(1.12).Equals(B) && Eye.Sample(1.14).X > B.X && Eye.Sample(1.14).X < C.X);
    TestTrue(TEXT("catch-up reaches the confirmed endpoint"), Eye.Sample(1.23).Equals(D));
    Eye.Observe(5, 300, 1.24, C, B, false, false);
    TestTrue(TEXT("a direction change invalidates the missing step"), Eye.Sample(1.24).Equals(C));

    // Live trace: the latest tick jumped from 229 to 232 in 116 ms while UE
    // continued to present frames. A single-frame correction was 0.432 blocks.
    Eye = {};
    const FVector Walk(0, 0, 0.215859);
    Eye.Observe(229, 1000000000, 1, A, A + Walk, false, false);
    Eye.Observe(232, 1116000000, 1.116, A + Walk * 3, A + Walk * 4, false, false);
    TestTrue(TEXT("two skipped steps do not jump"), Eye.Sample(1.116).Equals(A + Walk));
    TestTrue(TEXT("two missed steps fit one tick of catch-up"), Eye.Sample(1.166).Equals(A + Walk * 3));
    TestTrue(TEXT("recovery holds at last confirmed step"), Eye.Sample(1.24).Equals(A + Walk * 4));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeMotionWorldTest, "MinecraftUEViewer.Motion.World",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeMotionWorldTest::RunTest(const FString& Parameters)
{
    using namespace BridgeDynamic;
    for (const int32 Fps : {60, 90, 120, 144})
    {
        FWorldPlayback Clock;
        FRigidMotion Motion;
        FTravel Travel, Baseline;
        int32 Batch = 0;
        double Received = 0, Duration = 0, From = 0, To = 0;
        const auto OldSample = [&](double Now)
        {
            return Duration > 0 ? FMath::Lerp(From, To, FMath::Clamp((Now - Received) / Duration, 0.0, 1.0)) : To;
        };
        for (int32 Frame = 1; Frame <= Fps * 6; ++Frame)
        {
            const double Now = 1.0 + double(Frame) / Fps;
            if (Now >= Arrival(Batch, 30))
            {
                const bool bContinue = Clock.Advance(1.0 + Batch / 30.0, Now, Now);
                Motion.Push(Part(Batch, Batch + 1), Clock, bContinue);
                From = OldSample(Now);
                Duration = Batch ? FMath::Clamp(Now - Received, 1.0 / 120.0, 1.0 / 15.0) : 0.0;
                Received = Now;
                To = Batch++;
            }
            if (!Batch) continue;
            const FInstance Pose = Motion.Sample(Now);
            Clock.LastPresentedAt = Now;
            if (Pose.Mesh != uint32(Batch) || Pose.Position.X > To + 1.e-6)
            {
                AddError(FString::Printf(TEXT("World %d Hz frame %d batch %d mesh %u out of range: %.6f"),
                    Fps, Frame, Batch, Pose.Mesh, Pose.Position.X));
                return false;
            }
            Travel.Add(Pose.Position.X, Now, 30.0 / Fps);
            Baseline.Add(OldSample(Now), Now, 30.0 / Fps);
        }
        AddInfo(FString::Printf(TEXT("World %d Hz RMS step error arrival=%.3f playback=%.3f delay=%.1fms"),
            Fps, Baseline.Error(), Travel.Error(), Clock.Delay * 1000.0));
        TestFalse(TEXT("uniform world motion stays monotonic"), Travel.bReversed);
        TestTrue(TEXT("reduce world step error"), Travel.Error() < 0.6 * Baseline.Error());
        TestTrue(TEXT("bounded clock"), Clock.Delay >= 0.045 && Clock.Delay <= 0.075);
    }
    FWorldPlayback Clock;
    TestFalse(TEXT("first legacy sample"), Clock.Advance(0, 1, 1));
    TestTrue(TEXT("legacy receive timeline"), Clock.Advance(0, 1.03, 1.03));
    TestFalse(TEXT("domain change"), Clock.Advance(1.05, 1.06, 1.06));
    TestFalse(TEXT("backward clock"), Clock.Advance(1.04, 1.07, 1.07));
    TestFalse(TEXT("stall discards history"), Clock.Advance(1.4, 1.41, 1.41));
    FRigidMotion Motion;
    Clock = {};
    Clock.Deadline = 1.0;
    Motion.Push(Part(0), Clock, false);
    auto Rotated = Part(2, 2);
    Rotated.Rotation = FQuat(FVector::UpVector, UE_DOUBLE_PI * 0.5);
    Rotated.Scale = 2;
    Clock.Deadline = 1.04;
    Motion.Push(Rotated, Clock, true);
    const FInstance Mid = Motion.Sample(1.02);
    TestTrue(TEXT("root interpolates position, rotation and scale on newest mesh"),
        Mid.Mesh == 2 && FMath::IsNearlyEqual(Mid.Position.X, 1.0) && FMath::IsNearlyEqual(Mid.Scale, 1.5f) &&
        Mid.Rotation.Equals(FQuat(FVector::UpVector, UE_DOUBLE_PI * 0.25), 1.e-6));
    Clock.Deadline = 1.06;
    Motion.Push(Part(800), Clock, false);
    TestTrue(TEXT("snap discards historical transforms"), Motion.Sample(1.02).Position.X == 800 && !Motion.Count);

    // Reproduce a 151 ms packet gap with UE still presenting every 15 ms.
    Clock = {};
    Clock.Advance(1, 1.01, 1.01);
    Motion.Push(Part(0), Clock, false);
    Clock.LastPresentedAt = 1.146;
    const bool bResume = Clock.Advance(1.151, 1.161, 1.161);
    Motion.Push(Part(15.17), Clock, bResume);
    const double FirstStep = Motion.Sample(1.161).Position.X;
    TestTrue(TEXT("held time does not cause a recovery jump"), bResume && FirstStep > 0 && FirstStep < 3.1);
    TestTrue(TEXT("recovery respects the maximum playout delay"), Clock.Delay <= 0.075 &&
        FMath::IsNearlyEqual(Motion.Sample(1.227).Position.X, 15.17));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeMotionStampTest, "MinecraftUEViewer.Motion.Clock",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeMotionStampTest::RunTest(const FString& Parameters)
{
    FBridgePerfCommand Perf;
    uint8 Wire[FBridgePerfCommand::StampBytes] = {};
    const uint64 Counter = FPlatformTime::Cycles64();
    const uint64 Hz = uint64(0.5 + 1.0 / FPlatformTime::GetSecondsPerCycle64());
    BridgeWire::WriteBigEndian(Wire + 4, uint32(Counter >> 32));
    BridgeWire::WriteBigEndian(Wire + 8, uint32(Counter));
    double At = 42;
    Perf.ReadStamp({Wire}, &At);
    TestEqual(TEXT("invalid frequency has no motion clock"), At, 0.0);
    BridgeWire::WriteBigEndian(Wire + 12, uint32(Hz >> 32));
    BridgeWire::WriteBigEndian(Wire + 16, uint32(Hz));
    TestEqual(TEXT("zero request excluded from profiling"), Perf.ReadStamp({Wire}, &At).Counter, uint64(0));
    TestTrue(TEXT("motion clock outside performance capture"), At > 0 && FPlatformTime::Seconds() - At < 0.1);
    BridgeWire::WriteBigEndian(Wire + 4, MAX_uint32);
    Perf.ReadStamp({Wire}, &At);
    TestEqual(TEXT("future counter rejected"), At, 0.0);
    return true;
}
#endif
