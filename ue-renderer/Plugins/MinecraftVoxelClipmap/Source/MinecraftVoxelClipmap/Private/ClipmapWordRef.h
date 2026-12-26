#pragma once
#include "CoreMinimal.h"
#include <atomic>

#if PLATFORM_MAC
// Xcode 16 libc++ lacks atomic_ref. Preserve the shared memory layout.
class FClipmapWordRef
{
    uint64* Address;
public:
    explicit FClipmapWordRef(uint64& Word) : Address(&Word) {}
    static constexpr bool is_always_lock_free = __atomic_always_lock_free(sizeof(uint64), nullptr);
    uint64 load(std::memory_order Order = std::memory_order_seq_cst) const
    {
        return __atomic_load_n(Address, Order == std::memory_order_acquire ? __ATOMIC_ACQUIRE : __ATOMIC_SEQ_CST);
    }
    void store(uint64 Value, std::memory_order Order = std::memory_order_seq_cst) const
    {
        __atomic_store_n(Address, Value, Order == std::memory_order_release ? __ATOMIC_RELEASE : __ATOMIC_SEQ_CST);
    }
};
#else
using FClipmapWordRef = std::atomic_ref<uint64>;
#endif
