#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "Templates/Function.h"
#include "BridgeAtlasCache.h"
#include "BridgeAtlasReadTicket.h"

// Owns local atlas-file reads and their native handle results on the GT.
// The worker captures only self-owned path, key, reference and cancel flag;
// it never borrows this owner, the Viewer, or a render resource.
class FBridgeAtlasReadOwner final
{
public:
    enum class EPollResult : uint8
    {
        NoChange,
        Restarted,
        Rejected,
    };

    bool BeginOffer(uint32 Scene, FString Root, FString Key, TArray<uint8> Reference);

    // The caller supplies the existing scene and current binding eligibility;
    // Notify is synchronous and must not reenter this owner. It preserves the
    // existing reply-before-local-result-destruction order on restart.
    // No asynchronous worker sees either a Viewer pointer or a UObject.
    EPollResult Poll(uint32 CurrentScene, TFunctionRef<bool()> CanStartPendingOffer,
        TFunctionRef<void(EPollResult)> Notify);

    // Stop acceptance and clear pending/prepared results immediately. Retain
    // the active future until its eventual ordinary poll: no new wait or
    // concurrent replacement of the active read.
    void Invalidate();

    // A synchronous GT borrow, valid until ClosePrepared/Invalidate/Poll
    // with a new result. The caller retains no native handle or owning alias.
    const FBridgeAtlasFile* GetPrepared(uint32 CurrentScene) const
    {
        return Tickets.IsCurrent(PreparedTicket, CurrentScene) ? Prepared.Get() : nullptr;
    }
    void ClosePrepared() { Prepared.Reset(); PreparedTicket = {}; }

private:
    struct FOffer
    {
        BridgeAtlasCache::FReadTicket Ticket;
        FString Root;
        FString Key;
        TArray<uint8> Reference;
    };

    void StartRead(FOffer Offer);

    // Receipt remains GT-only. Active completion cannot inherit a newer offer.
    BridgeAtlasCache::FReadTickets Tickets;
    BridgeAtlasCache::FReadTicket ActiveTicket;
    BridgeAtlasCache::FReadTicket PreparedTicket;
    // Keep original resource destruction order: pending, prepared, future, flag.
    TSharedPtr<FThreadSafeBool, ESPMode::ThreadSafe> Cancelled;
    TFuture<TUniquePtr<FBridgeAtlasFile>> ActiveRead;
    TUniquePtr<FBridgeAtlasFile> Prepared;
    TOptional<FOffer> Pending;
};
