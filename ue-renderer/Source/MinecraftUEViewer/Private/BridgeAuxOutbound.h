#pragma once

#include "CoreMinimal.h"

class FBridgeAuxOutbound
{
public:
    static constexpr int32 MaxQueuedFrames = 16;

    bool Enqueue(TArray<uint8>&& FramedBytes);
    bool Flush(TFunctionRef<int32(TConstArrayView<uint8>)> Send);
    bool DrainAndClose(bool bClosePending, TFunctionRef<int32(TConstArrayView<uint8>)> Send,
        TFunctionRef<bool()> DrainOther, TFunctionRef<bool()> HasTime, TFunctionRef<void()> Wait);
    void Reset();

    bool HasPartialFrame() const { return Offset > 0; }
    bool HasQueuedFrames() const { return !Queue.IsEmpty(); }
    int32 GetOffset() const { return Offset; }
    // Existing window-close callback has already sent part of the fixed Close frame.
    // Preserve its remainder ahead of untouched auxiliary frames.
    bool AdoptPartialClose(int32 Sent);

private:
    TArray<TArray<uint8>> Queue;
    int32 Offset = 0;
};
