#pragma once
#include <cstdint>

// Outbound arbitration policy and physical Input byte cursor, separate from
// domain-owned logical Input offsets and the raw socket. No Viewer backpointer.
namespace BridgeSession
{
    struct FOutboundContext
    {
        bool bAuxPartial=false, bInput=false, bClose=false, bSessionReplyPending=false;
        bool bPresentationReplyPending=false, bPresentationDetaching=false;
        std::int32_t InputOffset=0, FileDropOffset=0;
    };
    struct FStartContext
    {
        bool bClient=false, bAuxPartial=false, bSessionReplyPending=false, bReady=false;
        bool bInputPending=false, bPresentationReplyPending=false, bPresentationDetaching=false, bCloseSent=false;
        std::int32_t InputOffset=0, FileDropOffset=0;
    };
    class FOutboundWriter
    {
    public:
        static bool CanStart(const FStartContext& C) noexcept
        {
            return C.bClient && !C.bAuxPartial && !C.bSessionReplyPending && C.bReady &&
                !C.bInputPending && C.InputOffset==0 && C.FileDropOffset==0 &&
                !C.bPresentationReplyPending && !C.bPresentationDetaching && !C.bCloseSent;
        }
        std::int32_t GetInputWireOffset() const noexcept { return InputWireOffset; }
        // Adapter's Send reports actual bytes and shares original socket error
        // query; AdoptPartialClose operates on bounded aux queue.
        template<class Send, class WouldBlock, class AdoptPartialClose>
        bool SendFrame(const std::uint8_t* Data, std::int32_t Size, std::int32_t& Sent,
            const FOutboundContext& C, Send&& SendBytes, WouldBlock&& IsWouldBlock, AdoptPartialClose&& Adopt)
        {
            Sent=0;
            if (C.bAuxPartial) return false;
            if (C.bInput && C.InputOffset==0) InputWireOffset=0;
            const std::int32_t AlreadySent=C.bInput ? InputWireOffset-C.InputOffset : 0;
            if (C.bClose && (C.bSessionReplyPending || C.bPresentationReplyPending)) return false;
            if (AlreadySent<Size && !SendBytes(Data+AlreadySent, Size-AlreadySent, Sent))
            {
                if (AlreadySent==0 || !IsWouldBlock()) return false;
                Sent=0;
            }
            Sent+=AlreadySent;
            if (C.bInput) InputWireOffset=C.InputOffset+Sent;
            if (!C.bSessionReplyPending && !C.bPresentationDetaching && C.InputOffset==0 &&
                C.FileDropOffset==0 && C.bClose && Sent>0 && Sent<Size)
            {
                if (!Adopt(Sent)) return false;
            }
            return true;
        }
    private:
        std::int32_t InputWireOffset=0;
    };
}
