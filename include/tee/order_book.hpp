#pragma once

#include <cstddef>
#include <cstdint>
#include <iostream>

#include "order.hpp"

namespace tee {

/**
 * OrderBook<MaxOrders>
 *
 * Holds resting bids and asks as two arrays of Order pointers (the orders
 * themselves live in an OrderPool). Both sides are kept sorted so the best
 * price is always the last element:
 *
 *   bids sorted ascending  -> best (highest) bid  is bids_[bid_count_ - 1]
 *   asks sorted descending -> best (lowest)  ask  is asks_[ask_count_ - 1]
 *
 * Keeping the best at the end makes best_bid()/best_ask() and removing the
 * best O(1).
 *
 * Insertion uses insertion sort: O(1) at realistic book depth (the common
 * case is a new order near the top of book), O(N) worst case for a deep book.
 * See the README for the price-level-array upgrade that makes insertion O(1)
 * regardless of depth.
 */
template<std::size_t MaxOrders>
class OrderBook {
    Order*      bids_[MaxOrders];
    Order*      asks_[MaxOrders];
    std::size_t bid_count_ = 0;
    std::size_t ask_count_ = 0;

public:
    /** Insert an order on its side, keeping the side sorted. */
    bool add(Order* o) {
        // Equal prices: the new order goes BELOW existing ones (>= / <=), so
        // older orders sit nearer the end and trade first. Using > / < here
        // would give the newest order priority, which breaks time priority.
        if (o->side == Side::Buy) {
            if (bid_count_ >= MaxOrders) return false;
            std::size_t pos = bid_count_;
            while (pos > 0 && bids_[pos - 1]->price >= o->price) {
                bids_[pos] = bids_[pos - 1];
                --pos;
            }
            bids_[pos] = o;
            ++bid_count_;
        } else {
            if (ask_count_ >= MaxOrders) return false;
            std::size_t pos = ask_count_;
            while (pos > 0 && asks_[pos - 1]->price <= o->price) {
                asks_[pos] = asks_[pos - 1];
                --pos;
            }
            asks_[pos] = o;
            ++ask_count_;
        }
        return true;
    }

    /** Remove an order by id. O(N) search + O(N) shift. */
    bool cancel(uint64_t order_id) {
        for (std::size_t i = 0; i < bid_count_; ++i) {
            if (bids_[i]->order_id == order_id) {
                bids_[i]->status = Status::Cancelled;
                for (std::size_t j = i; j + 1 < bid_count_; ++j)
                    bids_[j] = bids_[j + 1];
                --bid_count_;
                return true;
            }
        }
        for (std::size_t i = 0; i < ask_count_; ++i) {
            if (asks_[i]->order_id == order_id) {
                asks_[i]->status = Status::Cancelled;
                for (std::size_t j = i; j + 1 < ask_count_; ++j)
                    asks_[j] = asks_[j + 1];
                --ask_count_;
                return true;
            }
        }
        return false;
    }

    Order* best_bid() { return bid_count_ > 0 ? bids_[bid_count_ - 1] : nullptr; }
    Order* best_ask() { return ask_count_ > 0 ? asks_[ask_count_ - 1] : nullptr; }

    /** Remove the best order (last element). O(1): no shifting. */
    void remove_best_bid() { if (bid_count_ > 0) --bid_count_; }
    void remove_best_ask() { if (ask_count_ > 0) --ask_count_; }

    std::size_t bid_count() const { return bid_count_; }
    std::size_t ask_count() const { return ask_count_; }

    void print() const {
        std::cout << "--- Order Book ---\n";
        std::cout << "ASKS (best last):\n";
        for (std::size_t i = 0; i < ask_count_; ++i)
            std::cout << "  " << asks_[i]->price << " x "
                      << (asks_[i]->quantity - asks_[i]->filled) << "\n";
        std::cout << "BIDS (best last):\n";
        for (std::size_t i = 0; i < bid_count_; ++i)
            std::cout << "  " << bids_[i]->price << " x "
                      << (bids_[i]->quantity - bids_[i]->filled) << "\n";
        std::cout << "------------------\n";
    }
};

} // namespace tee
