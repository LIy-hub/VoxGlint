#pragma once

#include "CoreMinimal.h"

// GameThread-only bookkeeping for the received SHM token stream and the
// outgoing Input frame's release prefix. It owns no mapping or payload.
// A completely sent Input frame removes its prefix; only the Fabric producer
// can establish that a lease was actually returned. Keep those distinct.
class FBridgeTerrainLeaseBook final
{
public:
    bool IsNewToken(uint64 Token) const
    {
        return Token > LastAcceptedToken;
    }

    // Called only after all existing descriptor/content checks. The caller
    // still owns these validation checks and decides when admission commits.
    void RecordAcceptedToken(uint64 Token)
    {
        checkSlow(IsNewToken(Token));
        LastAcceptedToken = Token;
    }

    void QueueRelease(uint64 Token)
    {
        PendingReleases.Add(Token);
    }

    bool HasPendingReleases() const
    {
        return !PendingReleases.IsEmpty();
    }

    // The caller snapshots only when no Input frame is pending.
    // PendingReleases is append-only until the entire encoded frame is sent.
    int32 StartEncodedPrefix(int32 Limit)
    {
        if (Limit < 0 || bEncodedPrefixActive) return -1;
        bEncodedPrefixActive = true;
        EncodedCount = FMath::Min(Limit, PendingReleases.Num());
        return EncodedCount;
    }

    uint64 EncodedToken(int32 Index) const
    {
        checkSlow(Index >= 0 && Index < EncodedCount);
        return PendingReleases[Index];
    }

    // Bind the exact size of the immutable encoded Input frame before any
    // socket write. Only a full physical write may retire its release prefix.
    bool BindEncodedFrame(int32 FrameBytes)
    {
        if (!bEncodedPrefixActive || EncodedFrameBytes != 0 || FrameBytes <= 0) return false;
        EncodedFrameBytes = FrameBytes;
        return true;
    }

    bool FinishEncodedPrefix(int32 WrittenBytes, int32 FrameBytes)
    {
        if (!bEncodedPrefixActive || EncodedFrameBytes <= 0 ||
            FrameBytes != EncodedFrameBytes || WrittenBytes != FrameBytes) return false;
        bEncodedPrefixActive = false;
        EncodedFrameBytes = 0;
        if (EncodedCount > 0)
        {
            PendingReleases.RemoveAt(0, EncodedCount, EAllowShrinking::No);
            EncodedCount = 0;
        }
        return true;
    }

    // The existing sender may discard an unsent Input frame on control
    // release, or end it along the legacy CloseMinecraft path. Neither
    // path consumed PendingReleases in A; the next encode can resnapshot.
    void AbandonEncodedPrefix()
    {
        EncodedCount = 0;
        EncodedFrameBytes = 0;
        bEncodedPrefixActive = false;
    }

    // Disconnect resets admission before mapping teardown, then discards
    // unsent old-session releases after the existing scene cleanup path.
    // Keep these separate to preserve the original cleanup order.
    void ResetAdmission()
    {
        LastAcceptedToken = 0;
    }

    void DiscardPendingReleases()
    {
        PendingReleases.Reset();
        AbandonEncodedPrefix();
    }

private:
    uint64 LastAcceptedToken = 0;
    TArray<uint64> PendingReleases;
    int32 EncodedCount = 0;
    int32 EncodedFrameBytes = 0;
    bool bEncodedPrefixActive = false;
};
