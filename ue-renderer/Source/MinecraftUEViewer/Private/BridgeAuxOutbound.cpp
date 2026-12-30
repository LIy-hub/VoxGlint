#include "BridgeAuxOutbound.h"
#include "BridgeWire.h"

namespace
{
    constexpr uint8 AuxOwnerCloseFrame[] = {0, 0, 0, 1, uint8(BridgeWire::EMessage::Close)};

    bool AuxOwnerDrainUntil(TFunctionRef<bool()> Pending, TFunctionRef<bool()> Flush,
        TFunctionRef<bool()> HasTime, TFunctionRef<void()> Wait)
    {
        while (Pending())
        {
            if (!HasTime() || !Flush()) return false;
            if (Pending()) Wait();
        }
        return true;
    }

}

bool FBridgeAuxOutbound::Enqueue(TArray<uint8>&& FramedBytes)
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

bool FBridgeAuxOutbound::Flush(TFunctionRef<int32(TConstArrayView<uint8>)> Send)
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

void FBridgeAuxOutbound::Reset()
{
    Queue.Reset();
    Offset = 0;
}

bool FBridgeAuxOutbound::DrainAndClose(bool bClosePending, TFunctionRef<int32(TConstArrayView<uint8>)> Send,
    TFunctionRef<bool()> DrainOther, TFunctionRef<bool()> HasTime, TFunctionRef<void()> Wait)
{
    if (!AuxOwnerDrainUntil([this] { return Offset > 0; }, [this, &Send] { return Flush(Send); }, HasTime, Wait))
    {
        return false;
    }
    // Only frames already on the wire precede Close. Untouched requests cannot receive a reply during shutdown.
    Reset();
    if (bClosePending) return true;
    if (!DrainOther()) return false;
    Queue.AddDefaulted_GetRef().Append(AuxOwnerCloseFrame, UE_ARRAY_COUNT(AuxOwnerCloseFrame));
    return AuxOwnerDrainUntil([this] { return !Queue.IsEmpty(); }, [this, &Send] { return Flush(Send); }, HasTime, Wait);
}

bool FBridgeAuxOutbound::AdoptPartialClose(int32 Sent)
{
    if (HasPartialFrame() || Sent <= 0 || Sent >= int32(UE_ARRAY_COUNT(AuxOwnerCloseFrame))) return false;
    auto& Frame = Queue.InsertDefaulted_GetRef(0);
    Frame.Append(AuxOwnerCloseFrame, UE_ARRAY_COUNT(AuxOwnerCloseFrame));
    Offset = Sent;
    return true;
}
