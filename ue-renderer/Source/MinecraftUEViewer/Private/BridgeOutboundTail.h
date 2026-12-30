#pragma once

// GT-only trailing reliable file-drop frame and close receipt.
namespace BridgeSession
{
    template<class Bytes>
    class TOutboundTail
    {
    public:
        bool IsCloseSent() const { return bCloseSent; }
        bool HasAuxClose() const { return bAuxClosePending; }
        void MarkAuxClose() { bAuxClosePending = true; }
        void ClearAuxClose() { bAuxClosePending = false; }
        void SetCloseSent(bool bValue) { bCloseSent = bValue; }

        const Bytes& FileFrame() const { return Frame; }
        int FileOffset() const { return Offset; }
        bool HasFileFrame() const { return !Frame.IsEmpty(); }
        void QueueFile(Bytes&& NewFrame) { Frame = static_cast<Bytes&&>(NewFrame); }
        void OnWorldChange()
        {
            // Once any bytes are on the stream, the next frame cannot start
            // until this one is complete. Fabric filters drops by scene.
            if (Offset == 0) Frame.Reset();
        }
        void OnDisconnect()
        {
            Frame.Reset();
            Offset = 0;
            bCloseSent = false;
            bAuxClosePending = false;
        }

        // Send returns the same cumulative physical write result as the host
        // previously observed; blocked status is sampled only on failure.
        template<class Send, class WouldBlock>
        bool FlushFile(Send&& Write, WouldBlock&& IsBlocked)
        {
            if (!HasFileFrame()) return true;
            int Sent = 0;
            if (!Write(Frame.GetData() + Offset, Frame.Num() - Offset, Sent)) return IsBlocked();
            Offset += Sent;
            if (Offset == Frame.Num())
            {
                Offset = 0;
                Frame.Reset();
            }
            return true;
        }
    private:
        Bytes Frame;
        int Offset = 0;
        bool bCloseSent = false;
        bool bAuxClosePending = false;
    };
}
