#include "BridgeViewer.h"

#include "HAL/PlatformTime.h"
#include "Misc/Timespan.h"
#include "SocketSubsystem.h"
#include "Sockets.h"

namespace
{
    constexpr uint8 CloseFrame[] = {0, 0, 0, 1, uint8(BridgeWire::EMessage::Close)};

    bool DrainUntil(TFunctionRef<bool()> Pending, TFunctionRef<bool()> Flush,
        TFunctionRef<bool()> HasTime, TFunctionRef<void()> Wait)
    {
        while (Pending())
        {
            if (!HasTime() || !Flush()) return false;
            if (Pending()) Wait();
        }
        return true;
    }

    int32 SendNonBlocking(FBridgeSessionSockets& Sockets, TConstArrayView<uint8> Data)
    {
        int32 Sent = 0;
        if (Sockets.Send(Data.GetData(), Data.Num(), Sent)) return Sent;
        return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode() == SE_EWOULDBLOCK ? 0 : INDEX_NONE;
    }
}

bool ABridgeViewer::SendClient(const uint8* Data, int32 Size, int32& Sent)
{
    const BridgeSession::FOutboundContext Context{
        AuxOutbound.HasPartialFrame(), InputState.IsCurrentData(Data),
        Size == int32(UE_ARRAY_COUNT(CloseFrame)) && FMemory::Memcmp(Data, CloseFrame, Size) == 0,
        Session.IsReplyPending(), WindowHandoff.IsReplyPending(),
        WindowHandoff.IsDetaching(), InputState.GetOffset(), OutboundTail.FileOffset()};
    return OutboundWriter.SendFrame(Data, Size, Sent, Context,
        [this](const uint8* Bytes, int32 Count, int32& Written) { return SessionSockets.Send(Bytes, Count, Written); },
        []() { return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode() == SE_EWOULDBLOCK; },
        [this](int32 Partial)
        {
            if (!AuxOutbound.AdoptPartialClose(Partial)) return false;
            OutboundTail.MarkAuxClose();
            return true;
        });
}

bool ABridgeViewer::EnqueueAuxFrame(TArray<uint8>&& FramedBytes)
{
    check(IsInGameThread());
    return SessionSockets.HasClient() && Session.IsReady() && !OutboundTail.IsCloseSent() && !OutboundTail.HasAuxClose() && !WindowHandoff.IsDetaching()
        && AuxOutbound.Enqueue(MoveTemp(FramedBytes));
}

bool ABridgeViewer::CanStartOutboundFrame() const
{
    return BridgeSession::FOutboundWriter::CanStart({SessionSockets.HasClient(), AuxOutbound.HasPartialFrame(),
        Session.IsReplyPending(), Session.IsReady(), InputState.IsPending(),
        WindowHandoff.IsReplyPending(), WindowHandoff.IsDetaching(), OutboundTail.IsCloseSent(),
        InputState.GetOffset(), OutboundTail.FileOffset()});
}

bool ABridgeViewer::CanStartAuxOutbound() const
{
    return AuxOutbound.HasQueuedFrames() && CanStartOutboundFrame();
}

bool ABridgeViewer::FlushAuxOutbound()
{
    check(IsInGameThread());
    if (!SessionSockets.HasClient()) return false;
    const bool bOk = AuxOutbound.Flush([this](TConstArrayView<uint8> Data)
    {
        return SendNonBlocking(SessionSockets, Data);
    });
    if (bOk && OutboundTail.HasAuxClose() && !AuxOutbound.HasPartialFrame())
    {
        OutboundTail.SetCloseSent(true);
        ResetAuxOutbound();
    }
    return bOk;
}

void ABridgeViewer::DrainCloseOnShutdown()
{
    check(IsInGameThread());
    if (!SessionSockets.HasClient() || OutboundTail.IsCloseSent() || WindowHandoff.IsDetaching()) return;

    const double Deadline = FPlatformTime::Seconds() + 0.150;
    const auto HasTime = [Deadline] { return FPlatformTime::Seconds() < Deadline; };
    const auto Wait = [this, Deadline]
    {
        const double Remaining = Deadline - FPlatformTime::Seconds();
        if (Remaining > 0)
        {
            SessionSockets.Wait(ESocketWaitConditions::WaitForWrite, FTimespan::FromSeconds(FMath::Min(0.010, Remaining)));
        }
    };
    const auto Send = [this](TConstArrayView<uint8> Data) { return SendNonBlocking(SessionSockets, Data); };
    const auto DrainOther = [&]
    {
        const auto FinishFrame = [&](TConstArrayView<uint8> Data, int32 Offset)
        {
            return Offset == 0 || DrainUntil([&] { return Offset < Data.Num(); }, [&]
            {
                const int32 Sent = Send(Data.RightChop(Offset));
                if (Sent < 0 || Sent > Data.Num() - Offset) return false;
                Offset += Sent;
                return true;
            }, HasTime, Wait);
        };
        return FinishFrame(MakeArrayView(Session.GetReplyData(), BridgeSession::FSessionState::ReplyBytes), Session.GetReplyOffset())
            && FinishFrame(MakeArrayView(InputState.GetData(), InputState.GetSize()), InputState.GetOffset() > 0 ? OutboundWriter.GetInputWireOffset() : 0)
            && FinishFrame(OutboundTail.FileFrame(), OutboundTail.FileOffset())
            && FinishFrame(MakeArrayView(WindowHandoff.GetReplyData(), BridgePresentation::FWindowHandoff::ReplyBytes), WindowHandoff.GetReplyOffset());
    };
    OutboundTail.SetCloseSent(AuxOutbound.DrainAndClose(OutboundTail.HasAuxClose(), Send, DrainOther, HasTime, Wait));
    if (OutboundTail.IsCloseSent()) OutboundTail.ClearAuxClose();
}

void ABridgeViewer::ResetAuxOutbound()
{
    AuxOutbound.Reset();
    OutboundTail.ClearAuxClose();
}
