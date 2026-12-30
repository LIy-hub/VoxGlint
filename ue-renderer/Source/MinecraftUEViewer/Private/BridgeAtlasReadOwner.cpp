#include "BridgeAtlasReadOwner.h"

#include "Async/Async.h"

void FBridgeAtlasReadOwner::StartRead(FOffer Offer)
{
    checkSlow(!ActiveRead.IsValid() && !Cancelled);
    ActiveTicket = Offer.Ticket;
    Cancelled = MakeShared<FThreadSafeBool, ESPMode::ThreadSafe>(false);
    ActiveRead = Async(EAsyncExecution::ThreadPool,
        [Root = MoveTemp(Offer.Root), Key = MoveTemp(Offer.Key),
            Reference = MoveTemp(Offer.Reference), Cancellation = Cancelled]()
        {
            return BridgeAtlasCache::LoadAtlasFile(Root, Key, Reference, *Cancellation);
        });
}

bool FBridgeAtlasReadOwner::BeginOffer(uint32 Scene, FString Root, FString Key, TArray<uint8> Reference)
{
    const auto Ticket = Tickets.BeginOffer(Scene);
    if (!Ticket.Offer)
    {
        // Exhaustion cannot wrap into an earlier receipt. Use the existing
        // ordinary wire rows fallback rather than remaining Preparing.
        Invalidate();
        return false;
    }
    FOffer Offer{Ticket, MoveTemp(Root), MoveTemp(Key), MoveTemp(Reference)};
    if (ActiveRead.IsValid())
    {
        Pending = MoveTemp(Offer);
        return true;
    }
    StartRead(MoveTemp(Offer));
    return true;
}

FBridgeAtlasReadOwner::EPollResult FBridgeAtlasReadOwner::Poll(uint32 CurrentScene, TFunctionRef<bool()> CanStartPendingOffer,
    TFunctionRef<void(EPollResult)> Notify)
{
    if (Prepared && !Tickets.IsCurrent(PreparedTicket, CurrentScene))
    {
        ClosePrepared();
    }
    if (ActiveRead.IsValid() && ActiveRead.IsReady())
    {
        TUniquePtr<FBridgeAtlasFile> Result = ActiveRead.Consume();
        ActiveRead = {};
        const auto CompletedTicket = ActiveTicket;
        ActiveTicket = {};
        const bool bCancelled = Cancelled ? bool(*Cancelled) : true;
        Cancelled.Reset();
        if (Pending)
        {
            FOffer Offer = MoveTemp(*Pending);
            Pending.Reset();
            if (Tickets.IsCurrent(Offer.Ticket, CurrentScene) && CanStartPendingOffer())
            {
                StartRead(MoveTemp(Offer));
                Notify(EPollResult::Restarted);
                return EPollResult::Restarted;
            }
        }
        if (!bCancelled && Tickets.IsCurrent(CompletedTicket, CurrentScene))
        {
            Prepared = MoveTemp(Result);
            PreparedTicket = Prepared ? CompletedTicket : BridgeAtlasCache::FReadTicket{};
            if (!Prepared)
            {
                Notify(EPollResult::Rejected);
                return EPollResult::Rejected;
            }
        }
    }
    return EPollResult::NoChange;
}

void FBridgeAtlasReadOwner::Invalidate()
{
    Tickets.Invalidate();
    if (Cancelled)
    {
        *Cancelled = true;
    }
    Pending.Reset();
    ClosePrepared();
}
