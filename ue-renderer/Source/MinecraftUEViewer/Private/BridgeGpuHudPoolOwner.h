#pragma once
#include "CoreMinimal.h"

// Game-thread current-pool ownership. A retired pool is no longer visible to
// new draw selection, but render/RHI commands can retain shared references.
// Enqueue is synchronous and may not reenter or retain the owner.
template<typename TPool>
class TBridgeGpuHudPoolOwner
{
public:
    const TSharedPtr<TPool>& Current() const { return Pool; }
    void Install(TSharedPtr<TPool>&& NewPool)
    {
        checkSlow(!Pool && NewPool);
        Pool = MoveTemp(NewPool);
    }
    template<typename TMark, typename TEnqueue>
    void Retire(TMark Mark, TEnqueue Enqueue)
    {
        if (!Pool) return;
        Mark(*Pool);
        Enqueue(MoveTemp(Pool));
    }
private:
    TSharedPtr<TPool> Pool;
};
