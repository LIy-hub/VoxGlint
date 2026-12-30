#pragma once

// Pure game-thread policy. The CPU regression uses exactly this implementation.
// A lease covers the existing P3 window, not a world-space water body. Per-cell
// ownership and page remapping remain the responsibility of the topology shader.
#include <cstdint>

namespace BridgeFluid::Lease
{
    enum class EPhase : uint8_t { Free, Live, Draining, Sleeping, Denied };

    struct FShape
    {
        int Size = 0;
        int Layers = 1;
        bool bTopology = false;
        bool bAge = false;
        bool bFlow = false;
        bool operator==(const FShape&) const = default;

        bool Valid() const
        {
            return (Size == 256 || Size == 512 || Size == 1024) &&
                (Layers == 1 || (Layers == 2 && bTopology)) &&
                (!bAge || bFlow) && (!bFlow || bTopology);
        }

        // Logical bytes. Excludes allocator alignment, other views, FFT, materials,
        // driver residency, and external resources counted by their own owners.
        uint64_t Pixels() const { return uint64_t(Size) * Size * Layers; }
        uint64_t History() const // RG16F A, RGBA16F surface, optional R16F age + topology snapshot
        {
            return Pixels() * (12u + 2u * bAge) + (bTopology ? 256u * 512u * 16u : 0u);
        }
        uint64_t Borrowed() const // topology + packed flow. Never charge the parent twice.
        {
            return (bTopology ? 256u * 512u * 16u : 0u) + (bFlow ? 96u * 192u * 16u : 0u);
        }
        uint64_t Scratch() const // B, forcing, resolve, age next, optional reduction
        {
            return Pixels() * (4u + 4u + 8u + 2u * bAge) + 4u;
        }
    };

    struct FRequest
    {
        FShape Shape;
        uint32_t Scene = 0;
        uint16_t Group = 0;
        float Seconds = 0;
        bool bConsumer = false;
        bool bImpulse = false;
        bool bContinuous = false;
        bool bCut = false;
    };

    struct FPlan
    {
        EPhase Phase = EPhase::Free;
        uint64_t Epoch = 0;
        FShape Shape;
        bool bReset = false;
        bool bGrow = false;
        bool bChange = false;
        bool bTrimmed = false;
        bool Runs() const { return Phase == EPhase::Live || Phase == EPhase::Draining; }
        bool Owns() const { return Runs() || Phase == EPhase::Sleeping; }
        uint64_t Resident() const { return Runs() ? Shape.History() : Owns() ? Shape.Pixels() * 12u : 0; }
        uint64_t WorkingSet() const
        {
            if (!Runs()) return Resident();
            const uint64_t Migration = bGrow ? Shape.Pixels() / 2 * (12u + 2u * Shape.bAge) : 0;
            return Resident() + Shape.Borrowed() + Shape.Scratch() + Migration;
        }
    };

    class FPolicy
    {
        FPlan Last;
        uint32_t Scene = 0;
        uint16_t Group = 0;
        float Remaining = 0;
        uint64_t Serial = 0;
    public:
        // Hard per-view footprint in logical texture bytes, not a VRAM claim.
        // 2 x 1024^2 + expansion needs < 83 MiB even with age enabled.
        static constexpr uint64_t MaxBytes = 84ull << 20;
        static constexpr float HoldSeconds = .75f;

        const FPlan& Current() const { return Last; }
        void Reset()
        {
            Last = {};
            Last.Epoch = ++Serial; // never recycle a readback stamp across Reset()
            Remaining = 0;
        }

        FPlan Step(const FRequest& R, uint64_t QuietEpoch, uint64_t Budget = MaxBytes)
        {
            FPlan P;
            P.Shape = R.Shape;
            const bool bBoundary = R.bCut || R.Scene != Scene || R.Group != Group ||
                R.Shape.Size != Last.Shape.Size || R.Shape.bTopology != Last.Shape.bTopology;
            const bool bHistory = !bBoundary && Last.Runs();
            const bool bWake = R.bImpulse || R.bContinuous;
            if (R.bConsumer && R.Shape.Valid() && (!R.Shape.bTopology || R.Group != 0))
            {
                if (!bBoundary && Last.Owns() && Last.Shape.Layers == 2) P.Shape.Layers = 2;
                if (bWake) P.Phase = EPhase::Live;
                else if (bHistory)
                {
                    if (Last.Phase == EPhase::Draining && P.Shape == Last.Shape && QuietEpoch == Last.Epoch)
                    {
                        P.Phase = EPhase::Sleeping;
                        Remaining = HoldSeconds;
                    }
                    else P.Phase = EPhase::Draining;
                }
                else if (!bBoundary && Last.Phase == EPhase::Sleeping && P.Shape == Last.Shape)
                {
                    Remaining -= R.Seconds > 0 ? (R.Seconds < .05f ? R.Seconds : .05f) : 0;
                    if (Remaining > 0) P.Phase = EPhase::Sleeping;
                }
                P.bGrow = bHistory && P.Runs() && Last.Shape.Layers == 1 && P.Shape.Layers == 2;
                P.bReset = P.Runs() && !bHistory;
                if (P.WorkingSet() > Budget && P.Shape.bAge)
                {
                    P.bTrimmed = true;
                    P.Shape.bAge = false;
                }
                if (P.WorkingSet() > Budget) P.Phase = EPhase::Denied;
            }
            else if (R.bConsumer) P.Phase = EPhase::Denied;
            if (!P.Owns())
            {
                P.Shape = {};
                P.bReset = P.bGrow = false;
            }
            P.bChange = P.Phase != Last.Phase || (P.Owns() && (bBoundary || !(P.Shape == Last.Shape)));
            P.Epoch = P.bChange ? ++Serial : Last.Epoch;
            Scene = R.Scene;
            Group = R.Group;
            Last = P;
            return P;
        }
    };

    // Render-thread samples are spaced in simulated seconds. Paused frames
    // neither age a quiet window nor initiate another GPU reduction.
    struct FQuietWindow
    {
        uint64_t Epoch = 0;
        float Elapsed = 0;
        int Consecutive = 0;
        bool Due(uint64_t Stamp, float Seconds)
        {
            if (Stamp != Epoch) { Epoch = Stamp; Elapsed = 0; Consecutive = 0; }
            if (!(Seconds > 0)) return false;
            Elapsed += Seconds < .05f ? Seconds : .05f;
            if (Elapsed < .25f) return false;
            Elapsed = 0;
            return true;
        }
        bool Complete(uint64_t Stamp, uint32_t Activity)
        {
            if (Stamp != Epoch || !Stamp) return false;
            Consecutive = Activity == 0 ? Consecutive + 1 : 0;
            return Consecutive >= 3;
        }
    };
}
