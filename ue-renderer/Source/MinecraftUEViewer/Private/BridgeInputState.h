#pragma once
#include <cstdint>
#include <array>

// Actual input capture, pending event queue, look accumulation, encoded wire
// frame and logical cursor. The host retains viewport/UI and SHM side effects.
// Codec, Math and event storage are narrow policies: production uses existing
// BridgeWire, FMath and TArray storage (no additional buffering).
namespace BridgeSession
{
    struct FCaptureContext
    {
        bool bClient=false,bReady=false,bDetaching=false,bSingleWindow=false,bPresenting=false;
        bool bCameraFrames=false,bWorldActive=false,bUiTexture=false;
    };
    template<class Codec,class Events,class Math>
    class TInputState
    {
    public:
        using FEvent=typename Codec::FEvent;
        using EMode=typename Codec::EMode;
        EMode GetMode() const noexcept { return Mode; }
        bool IsGameplay() const noexcept { return Mode==EMode::Gameplay; }
        bool IsText() const noexcept { return Mode==EMode::Text; }
        bool IsScreen() const noexcept { return Mode==EMode::Screen||IsText(); }
        void SetMode(EMode Value) noexcept { Mode=Value; }
        std::uint32_t GetCapture() const noexcept { return Capture; }
        bool CanCapture(const FCaptureContext& C) const noexcept
        {
            return C.bClient && C.bReady && !C.bDetaching && (!C.bSingleWindow||C.bPresenting) &&
                Mode!=EMode::Unavailable && (IsGameplay()?C.bCameraFrames||!C.bWorldActive:C.bUiTexture);
        }
        bool BeginCapture(const FCaptureContext& C) noexcept
        {
            if (!CanCapture(C)) return false;
            if (++CaptureSerial==0) ++CaptureSerial;
            Capture=CaptureSerial; return true;
        }
        void ReleaseCapture() noexcept { Capture=0; }
        bool CanAcceptLook(float DX,float DY) const noexcept
        {
            return Capture && IsGameplay() && (DX||DY) && Math::IsFinite(DX) && Math::IsFinite(DY);
        }
        void AccumulateLook(float DX,float DY) noexcept
        {
            LookX=Math::Clamp(LookX+DX,-Codec::MaxMouseDelta,Codec::MaxMouseDelta);
            LookY=Math::Clamp(LookY+DY,-Codec::MaxMouseDelta,Codec::MaxMouseDelta);
            bDirty=true;
        }
        void ClearLook() noexcept { LookX=LookY=0; }
        float GetLookX() const noexcept { return LookX; }
        float GetLookY() const noexcept { return LookY; }
        bool IsEventQueueFull() const noexcept { return Queue.Num()>=Codec::MaxPendingInputEvents; }
        bool Enqueue(const FEvent& Event)
        {
            if (!Capture||IsEventQueueFull()) return false;
            Queue.Add(Event);bDirty=true;return true;
        }
        void ClearEvents(){ Queue.Reset(); }
        std::int32_t GetFrameEventCount() const noexcept
        {
            return Queue.Num()<Codec::MaxInputEventsPerFrame?Queue.Num():Codec::MaxInputEventsPerFrame;
        }

        void MarkDirty() noexcept { bDirty=true; }
        void MarkDirtyIf(bool Value) noexcept { bDirty|=Value; }
        bool IsPending() const noexcept { return bPending; }
        bool HasFailed() const noexcept { return bWriteFailed; }
        void SetWriteFailed(bool Value) noexcept { bWriteFailed=Value; }
        std::int32_t GetOffset() const noexcept { return Offset; }
        std::int32_t GetSize() const noexcept { return Size; }
        std::int32_t GetRemaining() const noexcept { return Size-Offset; }
        const std::uint8_t* GetData() const noexcept { return Bytes.data(); }
        const std::uint8_t* GetCurrentData() const noexcept { return Bytes.data()+Offset; }
        bool IsCurrentData(const std::uint8_t* Data) const noexcept { return Data==GetCurrentData(); }
        template<class HasRelease>
        bool NeedsFrame(HasRelease&& ReleasePending,double Now) const
        {
            return bDirty || ReleasePending() || (Capture && !(Now<NextHeartbeat));
        }
        bool CanAbandonUnsent() const noexcept { return bPending&&Offset==0; }
        std::uint8_t GetEncodedReleaseMask() const noexcept { return Bytes[Codec::ReleasedUiSlotsOffset]; }
        void AbandonUnsent() noexcept { bPending=false; }
        bool Advance(std::int32_t Sent) noexcept { Offset+=Sent;return Offset>=Size; }
        void ResetOffset() noexcept { Offset=0; }
        void ClearPending() noexcept { bPending=false; }
        void CompleteFrame() noexcept { bPending=false;Offset=0; }
        void ResetTransportFlags() noexcept { bDirty=bPending=bWriteFailed=false; }
        void ResetHeartbeat() noexcept { NextHeartbeat=0; }

        // A bounded frame builder writes the existing wire layout. Callback is
        // synchronous and runs after the fixed prefix but before event/token
        // serialization, allowing original look perf and handoff bookkeeping.
        template<class EncodePrefix,class EncodeTokens>
        void Encode(std::int32_t EventCount,std::int32_t TerrainReleaseCount,EncodePrefix&& Prefix,EncodeTokens&& Tokens)
        {
            const std::int32_t Payload=Codec::InputBaseSize+Codec::InputEventSize*EventCount+8*TerrainReleaseCount;
            Size=4+Payload;
            Codec::Write(Bytes.data(),std::uint32_t(Payload));
            Bytes[4]=Codec::InputMessage;
            Prefix(Bytes.data());
            std::uint8_t* Cursor=Bytes.data()+4+Codec::InputBaseSize;
            for (std::int32_t I=0;I<EventCount;++I)
            {
                const FEvent& Event=Queue[I];
                Cursor[0]=std::uint8_t(Event.Action);
                Codec::Write(Cursor+1,Event.Value);
                Cursor[5]=Event.Flags;
                Cursor+=Codec::InputEventSize;
            }
            Tokens(Cursor);
            if (EventCount>0) Queue.RemovePrefix(EventCount);
        }
        void FinishEncoded(double Now) noexcept
        {
            bDirty=!Queue.IsEmpty();bPending=true;NextHeartbeat=Now+0.1;
        }
    private:
        EMode Mode=EMode::Unavailable;
        std::uint32_t Capture=0,CaptureSerial=0;
        float LookX=0,LookY=0;
        Events Queue;
        double NextHeartbeat=0;
        bool bDirty=false,bPending=false,bWriteFailed=false;
        std::int32_t Offset=0,Size=0;
        std::array<std::uint8_t,Codec::MaxInputFrameBytes> Bytes{};
    };
}
