#pragma once
#include <cstdint>
#include <array>

// Actual managed window handoff state, candidate receipt and Released reply
// cursor. No Viewer, HWND, UWorld, socket or rendering authority is retained.
// OS window acquisition/release and engine exit remain host side effects.
namespace BridgePresentation
{
    struct FCandidate
    {
        std::uint32_t Transition=0,Scene=0,ReadyScene=0,Viewport=0;
    };
    template<std::uint8_t RuntimeMessage,std::uint8_t ReleasedCommand>
    class TPresentationOwner
    {
    public:
        static constexpr std::int32_t ReplyBytes=10; // length(4)+message(1)+command(1)+transition(4)
        bool HasWindow() const noexcept { return bWindowReceived; }
        bool IsSingleWindow() const noexcept { return bSingleWindow; }
        bool IsRuntime() const noexcept { return bRuntime; }
        bool IsGranted() const noexcept { return bGranted; }
        bool IsDetaching() const noexcept { return bDetaching; }
        std::uint64_t GetPresentingWindow() const noexcept { return PresentingWindow; }
        std::uint32_t GetTransition() const noexcept { return Transition; }
        FCandidate GetEncodedCandidate() const noexcept { return Candidate; }
        bool IsReplyPending() const noexcept { return ReplyOffset<ReplyBytes; }
        const std::uint8_t* GetReplyData() const noexcept { return Reply.data(); }
        std::int32_t GetReplyOffset() const noexcept { return ReplyOffset; }
        std::int32_t GetReplyRemaining() const noexcept { return ReplyBytes-ReplyOffset; }
        const std::uint8_t* GetReplyCurrentData() const noexcept { return Reply.data()+ReplyOffset; }

        // Caller has already validated wire dimensions/flags.
        bool AcceptWindow(bool Single) noexcept
        {
            if (bWindowReceived) return false;
            bSingleWindow=Single;bWindowReceived=true;return true;
        }
        bool CanPollWindow() const noexcept
        {
            return bSingleWindow && !PresentingWindow && (!bRuntime||bGranted) && !bDetaching;
        }
        // Synchronous host OS adapter; owner does not itself acquire any window.
        template<class Poll>
        bool PollPresentingWindow(Poll&& Acquire)
        {
            if (!CanPollWindow()) return false;
            PresentingWindow=Acquire();
            return PresentingWindow!=0;
        }
        bool Prepare(std::uint32_t Id) noexcept
        {
            if (!Id||bRuntime||bWindowReceived) return false;
            bRuntime=true;Transition=Id;bCandidateEncoded=bCandidateSent=false;Candidate.Transition=0;return true;
        }
        bool Grant(std::uint32_t Id) noexcept
        {
            if (!Id||!bRuntime||bDetaching||Id!=Transition) return false;
            bGranted=true;return true;
        }
        bool Detach(std::uint32_t Id) noexcept
        {
            if (!Id||!bRuntime||bDetaching||Id==Transition) return false;
            bDetaching=true;Transition=Id;return true;
        }
        bool CanExit(std::uint32_t Id) const noexcept { return Id!=0&&bDetaching&&Id==Transition; }

        // Host invokes after original release/input/GPU effects. Preparing
        // the frame does not acknowledge or release any OS resource itself.
        void EncodeReleasedReply(std::uint32_t Id) noexcept
        {
            Reply[3]=6;Reply[4]=RuntimeMessage;Reply[5]=ReleasedCommand;
            Reply[6]=std::uint8_t(Id>>24);Reply[7]=std::uint8_t(Id>>16);
            Reply[8]=std::uint8_t(Id>>8);Reply[9]=std::uint8_t(Id);
            ReplyOffset=0;
        }
        bool AdvanceReply(std::int32_t Sent) noexcept
        {
            ReplyOffset+=Sent;return ReplyOffset==ReplyBytes;
        }
        // Every encoded input candidate snapshot is current, but log the first
        // encoded receipt only. Actual sent receipt occurs only on whole write.
        bool OnInputEncoded(std::uint32_t Scene,std::uint32_t ReadyScene,std::uint32_t Viewport) noexcept
        {
            Candidate.Transition=0;
            if (bRuntime&&bGranted&&!bDetaching&&PresentingWindow&&!bCandidateSent)
            {
                Candidate={Transition,Scene,ReadyScene,Viewport};
                if (!bCandidateEncoded){bCandidateEncoded=true;return true;}
            }
            return false;
        }
        bool OnInputSent() noexcept
        {
            if (!Candidate.Transition||bCandidateSent) return false;
            bCandidateSent=true;return true;
        }
        void ResetWindowFlags() noexcept { bWindowReceived=bSingleWindow=false; }
        void ResetHandoff() noexcept
        {
            bRuntime=bGranted=bDetaching=false;Transition=0;Candidate.Transition=0;
            bCandidateEncoded=bCandidateSent=false;ReplyOffset=ReplyBytes;
        }
        void ResetPresentingWindow() noexcept { PresentingWindow=0; }
    private:
        bool bWindowReceived=false,bSingleWindow=false,bRuntime=false,bGranted=false,bDetaching=false;
        std::uint64_t PresentingWindow=0;
        std::uint32_t Transition=0;
        FCandidate Candidate{};
        bool bCandidateEncoded=false,bCandidateSent=false;
        std::array<std::uint8_t,ReplyBytes> Reply{};
        std::int32_t ReplyOffset=ReplyBytes;
    };
}
