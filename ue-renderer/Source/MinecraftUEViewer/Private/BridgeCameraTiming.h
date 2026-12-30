#pragma once

#include <cstdint>
#include <array>
#include <cmath>

// The buffer contract is the five operations already provided by TArray<double>.
// Production keeps exactly the existing allocations/reserve/reset/sort behavior.
// Standalone contract tests can provide a compatible non-UE buffer.
namespace BridgePresentation
{
    struct FLookAck
    {
        bool bMatched = false;
        double DurationMs = 0;
    };

    struct FCameraTimingSnapshot
    {
        std::uint32_t Frames = 0, Reused = 0, LookFrames = 0, LookReused = 0, Coalesced = 0;
        std::int32_t PoseSamples = 0;
        double PoseP95Ms = 0, PoseMaxMs = 0;
        std::int32_t LookSamples = 0;
        double LookP50Ms = 0, LookP95Ms = 0, LookMaxMs = 0;
        std::uint32_t LastLookSerial = 0;
    };

    template<class Samples>
    class TCameraTiming
    {
    public:
        void ReserveTraceBuffers() { CameraIntervals.Reserve(256); LookRoundTrips.Reserve(256); }
        void RecordCoalesced(std::uint64_t Sequence, std::uint64_t LastSequence) noexcept
        {
            // Preserve existing unsigned arithmetic and counter semantics.
            Coalesced += std::uint32_t((Sequence - LastSequence) / 2 - 1);
        }
        void RecordLookInput(double Now) noexcept
        {
            LastLookInputAt = Now;
            if (PendingLookInputAt == 0) PendingLookInputAt = Now;
        }
        void RecordLocalLook(std::uint32_t Serial, double Now) noexcept
        {
            Stamps[Serial % Stamps.size()] = {Serial, Now};
            PendingLookInputAt = 0;
        }
        void RememberRemoteCounter(std::uint64_t Counter) noexcept
        {
            if (PendingRemoteLookCounter == 0) PendingRemoteLookCounter = Counter;
        }
        std::uint64_t GetPendingRemoteCounter() const noexcept { return PendingRemoteLookCounter; }
        void EncodeLookTime() noexcept { EncodedLookInputAt = PendingLookInputAt; }
        bool RecordRemoteLookSent(std::uint32_t Serial) noexcept
        {
            if (Serial == 0 || EncodedLookInputAt <= 0) return false;
            Stamps[Serial % Stamps.size()] = {Serial, EncodedLookInputAt};
            return true;
        }
        void ClearPendingLook() noexcept { PendingLookInputAt = 0; PendingRemoteLookCounter = 0; }
        template<class Clock>
        void RecordFrame(bool bNewPose, Clock&& ReadTime)
        {
            ++Frames;
            Reused += !bNewPose;
            const double Now = ReadTime();
            if (LastLookInputAt > 0 && Now - LastLookInputAt <= 0.1)
            {
                ++LookFrames;
                LookReused += !bNewPose;
            }
        }
        template<class Callback>
        FLookAck RecordCameraSample(bool bTrace, double Now, std::uint32_t LookSerial,
            std::uint32_t LookCapture, std::uint32_t InputCapture, Callback&& OnMatched)
        {
            if (bTrace && LastCameraAppliedAt > 0) CameraIntervals.Add((Now - LastCameraAppliedAt) * 1000.0);
            LastCameraAppliedAt = Now;
            FLookAck Ack{};
            if (LookSerial != 0 && LookCapture == InputCapture && LookSerial != LastCameraLookSerial)
            {
                const FLookStamp& Stamp = Stamps[LookSerial % Stamps.size()];
                if (Stamp.Serial == LookSerial)
                {
                    Ack = {true, (Now - Stamp.At) * 1000.0};
                    if (bTrace) LookRoundTrips.Add(Ack.DurationMs);
                    OnMatched(Ack.DurationMs);
                }
                LastCameraLookSerial = LookSerial;
            }
            return Ack;
        }
        bool HasFrames() const noexcept { return Frames > 0; }
        FCameraTimingSnapshot PrepareReport()
        {
            CameraIntervals.Sort();
            LookRoundTrips.Sort();
            return {Frames, Reused, LookFrames, LookReused, Coalesced, CameraIntervals.Num(),
                Percentile(CameraIntervals, .95), CameraIntervals.IsEmpty() ? 0.0 : CameraIntervals.Last(),
                LookRoundTrips.Num(), Percentile(LookRoundTrips, .50), Percentile(LookRoundTrips, .95),
                LookRoundTrips.IsEmpty() ? 0.0 : LookRoundTrips.Last(), LastCameraLookSerial};
        }
        void ResetReport()
        {
            CameraIntervals.Reset(); LookRoundTrips.Reset(); Frames = Reused = Coalesced = 0;
            LookFrames = LookReused = 0;
        }
        // Scene reset split around the original PerfCapture.ResolveLocalLook
        // callback so domain side effects stay in their exact prior sequence.
        void ResetSceneBeforeResolve()
        {
            ResetReport();
            LastCameraAppliedAt = LastLookInputAt = PendingLookInputAt = EncodedLookInputAt = 0;
        }
        void ResetSceneAfterResolve() noexcept
        {
            PendingRemoteLookCounter = 0; LastCameraLookSerial = 0;
            for (FLookStamp& Stamp : Stamps) Stamp = {};
        }
    private:
        static double Percentile(const Samples& Sorted, double Fraction)
        {
            return Sorted.IsEmpty() ? 0.0 : Sorted[std::int32_t(std::ceil(Sorted.Num() * Fraction)) - 1];
        }
        struct FLookStamp { std::uint32_t Serial = 0; double At = 0; };
        std::array<FLookStamp,256> Stamps{};
        Samples CameraIntervals, LookRoundTrips;
        double LastCameraAppliedAt = 0, LastLookInputAt = 0, PendingLookInputAt = 0, EncodedLookInputAt = 0;
        std::uint64_t PendingRemoteLookCounter = 0;
        std::uint32_t Frames = 0, Reused = 0, Coalesced = 0, LookFrames = 0, LookReused = 0, LastCameraLookSerial = 0;
    };
}
