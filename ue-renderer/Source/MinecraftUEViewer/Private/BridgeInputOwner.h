#pragma once
#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "BridgeInputState.h"
namespace BridgeSession
{
    struct FInputCodec
    {
        using FEvent=BridgeWire::FInputEvent;
        using EMode=BridgeWire::EInputMode;
        static constexpr int32 MaxPendingInputEvents=BridgeWire::MaxPendingInputEvents;
        static constexpr int32 MaxInputEventsPerFrame=BridgeWire::MaxInputEventsPerFrame;
        static constexpr int32 InputBaseSize=BridgeWire::InputBaseSize;
        static constexpr int32 InputEventSize=BridgeWire::InputEventSize;
        static constexpr int32 MaxInputFrameBytes=BridgeWire::MaxInputFrameBytes;
        static constexpr int32 ReleasedUiSlotsOffset=BridgeWire::ReleasedUiSlotsOffset;
        static constexpr float MaxMouseDelta=BridgeWire::MaxMouseDelta;
        static constexpr uint8 InputMessage=uint8(BridgeWire::EMessage::Input);
        static void Write(uint8* Data,uint32 Value){BridgeWire::WriteBigEndian(Data,Value);}
    };
    class FInputEvents
    {
    public:
        int32 Num() const{return Events.Num();}
        bool IsEmpty() const{return Events.IsEmpty();}
        void Add(const BridgeWire::FInputEvent& Event){Events.Add(Event);}
        void Reset(){Events.Reset();}
        void RemovePrefix(int32 Count){Events.RemoveAt(0,Count,EAllowShrinking::No);}
        const BridgeWire::FInputEvent& operator[](int32 Index) const{return Events[Index];}
    private:
        TArray<BridgeWire::FInputEvent> Events;
    };
    using FInputState=TInputState<FInputCodec,FInputEvents,FMath>;
}
