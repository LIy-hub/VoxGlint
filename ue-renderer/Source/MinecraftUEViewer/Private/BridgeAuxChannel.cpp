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

    int32 SendNonBlocking(FSocket& Socket, TConstArrayView<uint8> Data)
    {
        int32 Sent = 0;
        if (Socket.Send(Data.GetData(), Data.Num(), Sent)) return Sent;
        return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode() == SE_EWOULDBLOCK ? 0 : INDEX_NONE;
    }
}

bool ABridgeViewer::FAuxOutbound::Enqueue(TArray<uint8>&& FramedBytes)
{
    using namespace BridgeWire;
    if (Queue.Num() >= MaxQueuedFrames || FramedBytes.Num() < 5
        || ReadBigEndian(FramedBytes.GetData()) != uint32(FramedBytes.Num() - 4)) return false;
    const int32 Payload = FramedBytes.Num() - 5;
    switch (EMessage(FramedBytes[4]))
    {
        case EMessage::ClipmapMaterialQuery:
            if (Payload < ClipmapMaterialQueryHeaderBytes || Payload > MaxClipmapMaterialQueryBytes) return false;
            break;
        case EMessage::PerfCaptureResult:
            if (Payload < PerfCaptureResultHeaderBytes || Payload > MaxPerfCaptureResultBytes) return false;
            break;
        default: return false;
    }
    Queue.Add(MoveTemp(FramedBytes));
    return true;
}

bool ABridgeViewer::FAuxOutbound::Flush(TFunctionRef<int32(TConstArrayView<uint8>)> Send)
{
    if (Queue.IsEmpty()) return true;
    const TArray<uint8>& Frame = Queue[0];
    const int32 Remaining = Frame.Num() - Offset;
    const int32 Sent = Send(MakeArrayView(Frame.GetData() + Offset, Remaining));
    if (Sent < 0 || Sent > Remaining) return false;
    Offset += Sent;
    if (Offset == Frame.Num())
    {
        Queue.RemoveAt(0, EAllowShrinking::No);
        Offset = 0;
    }
    return true;
}

void ABridgeViewer::FAuxOutbound::Reset()
{
    Queue.Reset();
    Offset = 0;
}

bool ABridgeViewer::FAuxOutbound::DrainAndClose(bool bClosePending, TFunctionRef<int32(TConstArrayView<uint8>)> Send,
    TFunctionRef<bool()> DrainOther, TFunctionRef<bool()> HasTime, TFunctionRef<void()> Wait)
{
    if (!DrainUntil([this] { return Offset > 0; }, [this, &Send] { return Flush(Send); }, HasTime, Wait))
    {
        return false;
    }
    // Only frames already on the wire precede Close. Untouched requests cannot receive a reply during shutdown.
    Reset();
    if (bClosePending) return true;
    if (!DrainOther()) return false;
    Queue.AddDefaulted_GetRef().Append(CloseFrame, UE_ARRAY_COUNT(CloseFrame));
    return DrainUntil([this] { return !Queue.IsEmpty(); }, [this, &Send] { return Flush(Send); }, HasTime, Wait);
}

bool ABridgeViewer::FClientWriter::Send(const uint8* Data, int32 Size, int32& Sent)
{
    Sent = 0;
    // In particular, CloseMinecraft must not insert Close into the middle of an auxiliary frame.
    if (Owner->AuxOutbound.Offset > 0) return false;
    const bool bInput = Data == Owner->InputBytes + Owner->InputOffset;
    if (bInput && Owner->InputOffset == 0) InputWireOffset = 0;
    const int32 AlreadySent = bInput ? InputWireOffset - Owner->InputOffset : 0;
    const bool bClose = Size == int32(UE_ARRAY_COUNT(CloseFrame)) && FMemory::Memcmp(Data, CloseFrame, Size) == 0;
    if (bClose && (Owner->bSessionReplyPending || Owner->PresentationReplyOffset < int32(sizeof(Owner->PresentationReply))))
    {
        return false;
    }
    if (AlreadySent < Size && !Socket->Send(Data + AlreadySent, Size - AlreadySent, Sent))
    {
        if (AlreadySent == 0 || ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode() != SE_EWOULDBLOCK)
        {
            return false;
        }
        Sent = 0;
    }
    Sent += AlreadySent;
    // The window-close callback retries an in-flight input frame without advancing InputOffset on a short write.
    if (bInput) InputWireOffset = Owner->InputOffset + Sent;
    if (!Owner->bSessionReplyPending && !Owner->bPresentationDetaching && Owner->InputOffset == 0
        && Owner->FileDropOffset == 0 && bClose && Sent > 0 && Sent < Size)
    {
        // CloseMinecraft has no write cursor for Close. Preserve the remainder and retire the queue on completion.
        auto& Frame = Owner->AuxOutbound.Queue.InsertDefaulted_GetRef(0);
        Frame.Append(Data, Size);
        Owner->AuxOutbound.Offset = Sent;
        Owner->bAuxClosePending = true;
    }
    return true;
}

bool ABridgeViewer::EnqueueAuxFrame(TArray<uint8>&& FramedBytes)
{
    check(IsInGameThread());
    return Client && bReady && !bCloseSent && !bAuxClosePending && !bPresentationDetaching
        && AuxOutbound.Enqueue(MoveTemp(FramedBytes));
}

bool ABridgeViewer::CanStartOutboundFrame() const
{
    return Client && AuxOutbound.Offset == 0 && !bSessionReplyPending && bReady
        && !bInputPending && InputOffset == 0 && FileDropOffset == 0
        && PresentationReplyOffset >= int32(sizeof(PresentationReply)) && !bPresentationDetaching && !bCloseSent;
}

bool ABridgeViewer::CanStartAuxOutbound() const
{
    return !AuxOutbound.Queue.IsEmpty() && CanStartOutboundFrame();
}

bool ABridgeViewer::FlushAuxOutbound()
{
    check(IsInGameThread());
    if (!Client) return false;
    const bool bOk = AuxOutbound.Flush([this](TConstArrayView<uint8> Data)
    {
        return SendNonBlocking(*Client.Socket, Data);
    });
    if (bOk && bAuxClosePending && AuxOutbound.Offset == 0)
    {
        bCloseSent = true;
        ResetAuxOutbound();
    }
    return bOk;
}

void ABridgeViewer::DrainCloseOnShutdown()
{
    check(IsInGameThread());
    if (!Client || bCloseSent || bPresentationDetaching) return;

    const double Deadline = FPlatformTime::Seconds() + 0.150;
    const auto HasTime = [Deadline] { return FPlatformTime::Seconds() < Deadline; };
    const auto Wait = [this, Deadline]
    {
        const double Remaining = Deadline - FPlatformTime::Seconds();
        if (Remaining > 0)
        {
            Client.Socket->Wait(ESocketWaitConditions::WaitForWrite, FTimespan::FromSeconds(FMath::Min(0.010, Remaining)));
        }
    };
    const auto Send = [this](TConstArrayView<uint8> Data) { return SendNonBlocking(*Client.Socket, Data); };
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
        return FinishFrame(MakeArrayView(SessionReply), SessionReplyOffset)
            && FinishFrame(MakeArrayView(InputBytes, InputSize), InputOffset > 0 ? Client.InputWireOffset : 0)
            && FinishFrame(FileDropBytes, FileDropOffset)
            && FinishFrame(MakeArrayView(PresentationReply), PresentationReplyOffset);
    };
    bCloseSent = AuxOutbound.DrainAndClose(bAuxClosePending, Send, DrainOther, HasTime, Wait);
    if (bCloseSent) bAuxClosePending = false;
}

void ABridgeViewer::ResetAuxOutbound()
{
    AuxOutbound.Reset();
    bAuxClosePending = false;
}
