#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "BridgeSessionCore.h"

namespace BridgeSession
{
    struct FWireCodec
    {
        static constexpr int32 ResetPayloadBytes = BridgeWire::ResetPayloadBytes;
        static constexpr uint32 MaxFrame = BridgeWire::MaxFrame;
        static constexpr uint32 Magic = BridgeWire::Magic;
        static constexpr uint32 Version = BridgeWire::Version;
        static constexpr uint8 ResetMessage = uint8(BridgeWire::EMessage::Reset);
        static uint32 Read(const uint8* Bytes) { return BridgeWire::ReadBigEndian(Bytes); }
        static void Write(uint8* Bytes, uint32 Word) { BridgeWire::WriteBigEndian(Bytes, Word); }
    };
    class FReceiveBytes
    {
    public:
        int32 Num() const { return Bytes.Num(); }
        const uint8* GetData() const { return Bytes.GetData(); }
        void Append(const uint8* Data, int32 Count) { Bytes.Append(Data, Count); }
        void Reset() { Bytes.Reset(); }
        void Empty() { Bytes.Empty(); }
        void RemovePrefix(int32 Count) { Bytes.RemoveAt(0, Count, EAllowShrinking::No); }
    private:
        TArray<uint8> Bytes;
    };
    using FSessionState = TSessionCore<FReceiveBytes, FWireCodec>;
}
