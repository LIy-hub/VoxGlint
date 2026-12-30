#pragma once

#include <cstdint>

// Pure viewport presentation state. No Actor, window, HUD texture, socket or
// renderer dependency. The caller alone performs UI effects and wire encoding.
namespace BridgePresentation
{
    struct FViewportSize
    {
        std::int32_t X = 0;
        std::int32_t Y = 0;
        constexpr bool operator==(FViewportSize Other) const noexcept { return X == Other.X && Y == Other.Y; }
    };

    class FViewportState
    {
    public:
        explicit FViewportState(std::uint32_t InitialGeneration = 0) noexcept : Generation(InitialGeneration) {}

        // Store raw observations even when minimized/unsupported. Return true
        // exactly once per change; caller then clears opacity at the old site.
        bool Observe(FViewportSize Size) noexcept
        {
            if (Observed == Size) return false;
            Observed = Size;
            bUnpublishedObservation = true;
            return true;
        }

        // Caller passes the original BridgeWire::IsUiSize result. Unsupported
        // observation is consumed without changing the last valid wire request.
        // Ignoring duplicate calls prevents accidental generation increments.
        bool FinishObservation(FViewportSize ValidatedSize, bool bSupported) noexcept
        {
            if (!bUnpublishedObservation) return false;
            bUnpublishedObservation = false;
            // Refuse mismatched samples or values that cannot be encoded even
            // when a future adapter incorrectly says its size is supported.
            if (!bSupported || !(Observed == ValidatedSize) || Observed.X <= 0 || Observed.Y <= 0 ||
                Observed.X > 0xffff || Observed.Y > 0xffff) return false;
            Reported = (std::uint32_t(Observed.X) << 16) | std::uint32_t(Observed.Y);
            if (++Generation == 0) ++Generation; // original wire semantics (zero reserved)
            return true;
        }

        std::uint32_t GetReported() const noexcept { return Reported; }
        std::uint32_t GetGeneration() const noexcept { return Generation; }
        std::uint32_t GetWireGeneration() const noexcept { return Reported != 0 ? Generation : 0; }
        std::uint32_t GetCameraAspectGeneration() const noexcept { return CameraAspectGeneration; }

        // Preserve original call order: live size is only fetched after the
        // dual-window/bootstrap/generation/null-viewport checks. No allocation.
        template<class GetSize>
        bool Matches(std::uint32_t Candidate, bool bSingleWindow, bool bPresenting,
            bool bHasViewport, GetSize&& FetchLiveSize) const
        {
            if (!bSingleWindow) return true;
            if (!bPresenting) return Candidate == 0;
            if (Candidate == 0 || Candidate != Generation || !bHasViewport) return false;
            return Reported != 0 && ReportedSize() == FetchLiveSize();
        }

        // Use after Matches() succeeds; pre-handoff/dual-window bypass sizes.
        bool MatchesHudDimensions(FViewportSize Dimensions, bool bSingleWindow, bool bPresenting) const noexcept
        {
            return !bSingleWindow || !bPresenting || Dimensions == ReportedSize();
        }

        void RecordAspect(std::uint32_t Candidate) noexcept { CameraAspectGeneration = Candidate; }
        void ResetObservation() noexcept { Observed = {}; Reported = 0; bUnpublishedObservation = false; }
        void ResetAspect() noexcept { CameraAspectGeneration = 0; }
        // Generation intentionally survives Disconnect, just like original.
    private:
        FViewportSize ReportedSize() const noexcept
        {
            return {std::int32_t(Reported >> 16), std::int32_t(Reported & 0xffff)};
        }
        FViewportSize Observed{};
        std::uint32_t Reported = 0;
        std::uint32_t Generation = 0;
        std::uint32_t CameraAspectGeneration = 0;
        bool bUnpublishedObservation = false;
    };
}
