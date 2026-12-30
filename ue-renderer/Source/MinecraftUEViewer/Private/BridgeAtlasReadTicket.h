#pragma once
#include <cstdint>
#include <limits>

// Game-thread acceptance authority for a local atlas cache read. The worker
// still gets only self-owned input/cancellation; a future's receipt remains
// in its owner and is never reused by a replacement offer. Invalidation
// shares the original World/Disconnect ResetAtlasOffer boundary.
namespace BridgeAtlasCache
{
    struct FReadTicket
    {
        std::uint64_t Offer=0;
        std::uint32_t Scene=0;
    };
    class FReadTickets
    {
    public:
        FReadTickets() noexcept = default;
        FReadTickets(const FReadTickets&) = delete;
        FReadTickets& operator=(const FReadTickets&) = delete;
        FReadTicket BeginOffer(std::uint32_t Scene) noexcept
        {
            if (LastOffer==(std::numeric_limits<std::uint64_t>::max)())
            {
                Current={};
                return {};
            }
            Current={++LastOffer,Scene};
            return Current;
        }
        void Invalidate() noexcept { Current={}; }
        bool IsCurrent(FReadTicket Ticket,std::uint32_t Scene) const noexcept
        {
            return Ticket.Offer!=0 && Ticket.Offer==Current.Offer &&
                Ticket.Scene==Current.Scene && Ticket.Scene==Scene;
        }
    private:
        std::uint64_t LastOffer=0;
        FReadTicket Current{};
    };
}
