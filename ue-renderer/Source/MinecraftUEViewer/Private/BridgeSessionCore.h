#pragma once

#include <cstdint>
#include <array>

// Transport state and framing independent of UE Viewer, sockets and rendering.
// The production adapter supplies existing TArray operations and protocol values.
namespace BridgeSession
{
    enum class EPhotoAction { Apply, CancelAndReplay, Defer };
    enum class EResetResult { Invalid, Accepted, VersionMismatch };
    struct FSendResult { bool bSuccess; std::int32_t Sent; bool bWouldBlock; };

    template<class Buffer, class Codec>
    class TSessionCore
    {
    public:
        static constexpr std::int32_t ReadChunkBytes = 64 * 1024;
        static constexpr std::int32_t MaxReadCalls = 64;
        static constexpr std::int32_t MaxDeferredPhotoBytes = 16 * 1024 * 1024;
        static constexpr std::int32_t ReplyBytes = 5 + Codec::ResetPayloadBytes;
        bool IsReady() const noexcept { return bReady; }
        bool IsResetReceived() const noexcept { return bResetReceived; }
        bool IsRejected() const noexcept { return bRejected; }
        bool IsReplyPending() const noexcept { return bReplyPending; }
        bool CanReadSocket() const noexcept { return !(bRejected && bReplyPending); }
        std::uint64_t GetNonce() const noexcept { return Nonce; }
        std::int32_t GetReplyOffset() const noexcept { return ReplyOffset; }
        const std::uint8_t* GetReplyData() const noexcept { return Reply.data(); }
        void MarkReady() noexcept { bReady = true; }
        void ConnectedAt(double Now) noexcept { StartedAt = Now; }
        bool HandshakeTimedOut(double Now) const noexcept { return !bReady && Now - StartedAt > 5.0; }
        void ResetHandshakeFlags() noexcept { bReady = bResetReceived = bReplyPending = bRejected = false; }
        void ResetNonce() noexcept { Nonce = 0; }
        void ResetReplyTiming() noexcept
        {
            StartedAt = 0;
            ReplyOffset = 0;
            // Baseline retained encoded bytes; they are not valid without offset/pending.
        }
        void ResetHandshake() noexcept { ResetHandshakeFlags(); ResetNonce(); ResetReplyTiming(); }
        void ResetInbox()
        {
            Inbox.Reset(); Deferred.Empty(); Offset = 0;
        }

        // Validate length/magic before reading nonce, preserving baseline's reply-on-version-mismatch.
        template<class ReadWord>
        EResetResult ApplyReset(std::int32_t Size, ReadWord&& Read, std::uint32_t& PeerVersion)
        {
            if (Size != Codec::ResetPayloadBytes || Read() != Codec::Magic) return EResetResult::Invalid;
            PeerVersion = Read();
            const std::uint64_t High = Read();
            Nonce = (High << 32) | Read();
            if (PeerVersion != Codec::Version)
            {
                // Keep encode separately after the host's original mismatch diagnostic.
                bRejected = true;
                return EResetResult::VersionMismatch;
            }
            bResetReceived = true;
            return EResetResult::Accepted;
        }
        void EncodeReply() noexcept
        {
            Codec::Write(Reply.data(), 1 + Codec::ResetPayloadBytes);
            Reply[4] = Codec::ResetMessage;
            Codec::Write(Reply.data()+5, Codec::Magic);
            Codec::Write(Reply.data()+9, Codec::Version);
            Codec::Write(Reply.data()+13, std::uint32_t(Nonce >> 32));
            Codec::Write(Reply.data()+17, std::uint32_t(Nonce));
            ReplyOffset = 0;
            bReplyPending = true;
        }
        template<class Send, class ShutdownWrite>
        bool FlushReply(Send&& SendBytes, ShutdownWrite&& Shutdown)
        {
            if (!bReplyPending) return true;
            const auto Result = SendBytes(Reply.data()+ReplyOffset, ReplyBytes-ReplyOffset);
            if (!Result.bSuccess) return Result.bWouldBlock;
            // Socket adapter promises a valid sent count, as in baseline.
            ReplyOffset += Result.Sent;
            bReplyPending = ReplyOffset < ReplyBytes;
            return !bRejected || bReplyPending || Shutdown();
        }
        // Frame bytes are borrowed only synchronously; host dispatch must never
        // retain them or recursively reset/read this inbox.
        template<class Dispatch, class RejectMessage>
        bool Replay(Dispatch&& Apply, RejectMessage&& Reject)
        {
            for (std::int32_t At = 0; At < Deferred.Num();)
            {
                const std::uint8_t* Frame = Deferred.GetData()+At;
                const auto Size = std::int32_t(Codec::Read(Frame));
                if (!Apply(Frame+4, Size)) { Reject(Frame[4]); return false; }
                At += 4+Size;
            }
            Deferred.Empty();
            return true;
        }
        template<class SelectPhotoAction, class CancelAndReplay, class Dispatch, class RejectLength, class RejectMessage>
        bool Append(const std::uint8_t* Bytes, std::int32_t Count, SelectPhotoAction&& Select,
            CancelAndReplay&& Cancel, Dispatch&& Apply, RejectLength&& BadLength, RejectMessage&& BadMessage)
        {
            if (bRejected) return true;
            Inbox.Append(Bytes, Count);
            while (Inbox.Num()-Offset >= 5)
            {
                const std::uint8_t* Frame = Inbox.GetData()+Offset;
                const std::uint32_t Size = Codec::Read(Frame);
                if (Size == 0 || Size > Codec::MaxFrame) { BadLength(Size); return false; }
                if (Inbox.Num()-Offset-4 < std::int32_t(Size)) break;
                const EPhotoAction Photo = Select(Frame[4], Deferred.Num() + 4 + std::int32_t(Size) > MaxDeferredPhotoBytes);
                if (Photo == EPhotoAction::CancelAndReplay)
                {
                    if (!Cancel()) return false;
                }
                else if (Photo == EPhotoAction::Defer)
                {
                    Deferred.Append(Frame,4+std::int32_t(Size));
                    Offset += 4+std::int32_t(Size);
                    continue;
                }
                if (!Apply(Frame+4,std::int32_t(Size))) { BadMessage(Frame[4]); return false; }
                if (bRejected) { Inbox.Reset(); Offset=0; return true; }
                Offset += 4+std::int32_t(Size);
            }
            if (Offset==Inbox.Num()) { Inbox.Reset(); Offset=0; }
            else if (Offset>=ReadChunkBytes) { Inbox.RemovePrefix(Offset); Offset=0; }
            return true;
        }
    private:
        // All state formerly split across ABridgeViewer remains bounded by the
        // existing wire max frame, receive chunk cap and photo limit.
        Buffer Inbox, Deferred;
        std::int32_t Offset = 0;
        std::uint64_t Nonce = 0;
        bool bReady=false, bResetReceived=false, bRejected=false, bReplyPending=false;
        double StartedAt=0;
        std::int32_t ReplyOffset=0;
        std::array<std::uint8_t,ReplyBytes> Reply{};
    };
}
