#pragma once
#include <cstdint>
#include <limits>

namespace BridgeWaterBoundary
{
    // GT-only authority for the single running boundary-atlas CPU build.
    // A reset revokes publication without cancelling, waiting, or releasing
    // the future. Same-scene content changes deliberately do NOT revoke the
    // running snapshot: the next scheduled build catches up as before.
    class FBuildTicket final
    {
    public:
        FBuildTicket() = default;
        FBuildTicket(const FBuildTicket&) = delete;
        FBuildTicket& operator=(const FBuildTicket&) = delete;
        std::uint64_t Begin() noexcept
        {
            if (Outstanding != 0 || Last == (std::numeric_limits<std::uint64_t>::max)()) return 0;
            Outstanding = ++Last;
            bCurrent = true;
            return Outstanding;
        }
        void Invalidate() noexcept { bCurrent = false; }
        // Consume the exact physical future's receipt once. The caller can
        // discard the stale payload after reset, then start a replacement.
        bool Complete(std::uint64_t Receipt) noexcept
        {
            if (Receipt == 0 || Receipt != Outstanding) return false;
            Outstanding = 0;
            const bool bAdmitted = bCurrent;
            bCurrent = false;
            return bAdmitted;
        }
    private:
        std::uint64_t Last = 0;
        std::uint64_t Outstanding = 0;
        bool bCurrent = false;
    };
}
