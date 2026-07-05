#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "order.hpp"

namespace tee {

/**
 * OrderPool<N>
 *
 * A pre-allocated pool of N orders. All memory is allocated once, when the
 * pool is constructed. acquire() and release() are O(1) and never call
 * new/delete, so there is zero heap allocation on the order path.
 *
 * Free slots are tracked with a stack of indices (free_list_). acquire() pops
 * an index, release() pushes one back. Each acquired order is given a unique,
 * monotonically increasing id.
 */
template<std::size_t N>
class OrderPool {
    std::array<Order, N>         storage_;
    std::array<uint32_t, N>      free_list_;
    uint32_t                     free_count_;
    uint64_t                     next_id_;

public:
    OrderPool() : free_count_(N), next_id_(1) {
        // Zero all slots so unused slots have order_id 0, which never matches a
        // real id (real ids start at 1). Without this, a scan over the pool
        // could match uninitialised garbage.
        storage_.fill(Order{});
        for (uint32_t i = 0; i < N; ++i) free_list_[i] = i;
    }

    /** Acquire a free order slot, or nullptr if the pool is exhausted. O(1). */
    Order* acquire() {
        if (free_count_ == 0) return nullptr;
        const uint32_t slot = free_list_[--free_count_];
        Order* o = &storage_[slot];
        o->order_id = next_id_++;
        o->filled   = 0;
        o->status   = Status::New;
        return o;
    }

    /** Return an order slot to the pool. O(1). */
    void release(Order* o) {
        const uint32_t slot =
            static_cast<uint32_t>(o - storage_.data());
        free_list_[free_count_++] = slot;
    }

    uint32_t available() const { return free_count_; }
    static constexpr std::size_t capacity() { return N; }
};

} // namespace tee
