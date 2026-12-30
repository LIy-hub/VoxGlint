#pragma once

#include <cstdint>
#include <limits>

// Authoritative sample/sequence and predicted local look are independent of
// sockets, shared memory, Actor, UE transforms and rendering side effects.
// The caller provides short-lived synchronous adapters at the original frame phase.
namespace BridgePresentation
{
    template<class Sample>
    class TAuthoritativeCamera
    {
    public:
        std::uint64_t GetSequence() const noexcept { return Sequence; }
        void ResetSequence() noexcept { Sequence = 0; }
        // Scene replacement invalidates pose reuse but deliberately preserves
        // the SHM sequence cursor (same mapping). Disconnect resets both.
        void ResetScene() noexcept { bHadLocal = false; bHasPose = false; }

        template<class ApplyPose, class CountCoalesced, class IsWorldView>
        bool ObserveSample(const Sample& Next, std::uint64_t NextSequence, std::uint32_t Serial,
            std::uint32_t Scene, std::int32_t Height, bool bZeroLatency, bool bTrace,
            bool& bNewPose, ApplyPose&& Apply, CountCoalesced&& Coalesced, IsWorldView&& WorldView)
        {
            if (Serial == Scene && Height != 0)
            {
                if (!Apply(Next, !bZeroLatency, true)) return false;
                if (bTrace && bHasPose) Coalesced(NextSequence, Sequence);
                LastPose = Next;
                bHasPose = true;
                bNewPose = !bZeroLatency || WorldView();
            }
            // Exact two's-complement equivalent of int32(Serial - Scene) <= 0,
            // without implementation-defined unsigned-to-signed conversion.
            const std::uint32_t Delta = Serial - Scene;
            if (Delta == 0 || Delta > std::uint32_t((std::numeric_limits<std::int32_t>::max)()))
            {
                Sequence = NextSequence;
            }
            return true;
        }

        template<class ApplyPose>
        void FinishSelection(bool bZeroLatency, bool& bNewPose, ApplyPose&& Apply)
        {
            if (!bZeroLatency && bHadLocal && !bNewPose && bHasPose)
            {
                // Baseline intentionally ignores the return for a cached,
                // previously validated pose; preserve that behavior.
                Apply(LastPose, true, false);
                bNewPose = true;
            }
            bHadLocal = bZeroLatency;
        }
    private:
        std::uint64_t Sequence = 0;
        Sample LastPose{};
        bool bHadLocal = false;
        bool bHasPose = false;
    };

    template<class Math>
    class TLocalLook
    {
    public:
        bool IsSynced() const noexcept { return bSynced; }
        bool IsDirty() const noexcept { return bDirty; }
        float GetYaw() const noexcept { return Yaw; }
        float GetPitch() const noexcept { return Pitch; }
        std::uint64_t GetAckEpoch() const noexcept { return AckEpoch; }

        // Start/stop input, or stale Mc state, invalidates flags only.
        void InvalidateSync() noexcept { bSynced = false; bDirty = false; }
        void ResetAckEpoch() noexcept { AckEpoch = 0; }
        void ResetAngles() noexcept { Yaw = Pitch = 0.0f; }
        void ClearDirty() noexcept { bDirty = false; }

        bool NeedsOverride(std::uint64_t OverrideEpoch) const noexcept
        {
            return !bSynced || OverrideEpoch > AckEpoch;
        }
        // Adapter may calculate correction/perf effects against old values after
        // applying angles but before acknowledging, exactly as in baseline.
        void ApplyForcedOverride(float ForcedYaw, float ForcedPitch) noexcept
        {
            Yaw = Math::IsFinite(ForcedYaw) ? ForcedYaw : 0.0f;
            Pitch = Math::IsFinite(ForcedPitch) ? Math::Clamp(ForcedPitch, -90.0f, 90.0f) : 0.0f;
        }
        void CompleteOverride(std::uint64_t OverrideEpoch) noexcept
        {
            AckEpoch = OverrideEpoch;
            bSynced = true;
            bDirty = true;
        }
        void ObserveNonGameplayAngles(float ForcedYaw, float ForcedPitch) noexcept
        {
            if (Math::IsFinite(ForcedYaw)) Yaw = ForcedYaw;
            if (Math::IsFinite(ForcedPitch)) Pitch = Math::Clamp(ForcedPitch, -90.0f, 90.0f);
        }
        void AddDelta(double DeltaX, double DeltaY) noexcept
        {
            Yaw += float(DeltaX) * 0.15f;
            Pitch = Math::Clamp(Pitch + float(DeltaY) * 0.15f, -90.0f, 90.0f);
            bDirty = true;
        }
    private:
        std::uint64_t AckEpoch = 0;
        float Yaw = 0.0f, Pitch = 0.0f;
        bool bSynced = false, bDirty = false;
    };
}
