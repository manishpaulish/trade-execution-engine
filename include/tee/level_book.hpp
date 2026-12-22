#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "order.hpp"

namespace tee {

/**
 * LevelBook<NumTicks, IdTableBits>  (v2)
 *
 * The v1 OrderBook keeps one sorted array per side, so inserting deep in the
 * book and cancelling both cost O(N). LevelBook removes both costs:
 *
 *  - Price levels are an array indexed directly by price tick:
 *        level index = price - min_price
 *    so finding an order's level is one subtraction, no search.
 *  - Each level is a FIFO queue (intrusive doubly linked list through the
 *    orders' prev/next fields). New orders join the tail, matching takes the
 *    head, so time priority holds by construction. Unlinking any order is
 *    O(1) because it knows its neighbours.
 *  - A two-level bitmap marks which levels are non-empty. When the best level
 *    empties, the next best is found with one or two count-leading/trailing-
 *    zero instructions instead of a scan over thousands of empty ticks.
 *  - Cancel by id goes through a power-of-two table indexed by the low bits
 *    of the id. The stored order's id is checked, so a stale slot can never
 *    cancel the wrong order.
 *
 * Trade-off: the book only covers a fixed price band [min_price,
 * min_price + NumTicks). Real exchanges have price bands too; orders outside
 * the band are rejected by add().
 */
template<std::size_t NumTicks, unsigned IdTableBits = 20>
class LevelBook {
    static_assert(NumTicks % 64 == 0, "NumTicks must be a multiple of 64");
    static constexpr std::size_t kWords = NumTicks / 64;
    static_assert(kWords <= 64, "two-level bitmap supports up to 4096 ticks");
    static constexpr std::size_t kIdSlots = std::size_t{1} << IdTableBits;

    struct Level {
        Order*   head = nullptr;   // oldest order, trades first
        Order*   tail = nullptr;   // newest order
        uint64_t qty  = 0;         // total resting quantity (unfilled)
        uint32_t count = 0;        // number of orders
    };

    struct Side_ {
        Level    levels[NumTicks];
        uint64_t words[kWords] = {};   // bit i of word w: level w*64+i is non-empty
        uint64_t summary = 0;          // bit w: words[w] != 0
    };

    int64_t             min_price_;
    Side_               bids_;
    Side_               asks_;
    int64_t             best_bid_ = -1;   // level index, -1 if empty
    int64_t             best_ask_ = -1;
    std::vector<Order*> by_id_;           // allocated once, in the constructor

    static void mark(Side_& s, std::size_t i) {
        s.words[i >> 6] |= uint64_t{1} << (i & 63);
        s.summary |= uint64_t{1} << (i >> 6);
    }
    static void unmark(Side_& s, std::size_t i) {
        s.words[i >> 6] &= ~(uint64_t{1} << (i & 63));
        if (s.words[i >> 6] == 0) s.summary &= ~(uint64_t{1} << (i >> 6));
    }
    static int64_t highest(const Side_& s) {
        if (s.summary == 0) return -1;
        const unsigned w = 63 - std::countl_zero(s.summary);
        return int64_t(w) * 64 + (63 - std::countl_zero(s.words[w]));
    }
    static int64_t lowest(const Side_& s) {
        if (s.summary == 0) return -1;
        const unsigned w = std::countr_zero(s.summary);
        return int64_t(w) * 64 + std::countr_zero(s.words[w]);
    }

    void unlink(Side_& s, Level& L, std::size_t idx, Order* o) {
        if (o->prev) o->prev->next = o->next; else L.head = o->next;
        if (o->next) o->next->prev = o->prev; else L.tail = o->prev;
        o->prev = o->next = nullptr;
        L.qty -= (o->quantity - o->filled);
        if (--L.count == 0) {
            unmark(s, idx);
            if (&s == &bids_ && int64_t(idx) == best_bid_) best_bid_ = highest(bids_);
            if (&s == &asks_ && int64_t(idx) == best_ask_) best_ask_ = lowest(asks_);
        }
    }

public:
    explicit LevelBook(int64_t min_price)
        : min_price_(min_price), by_id_(kIdSlots, nullptr) {}

    static constexpr std::size_t num_ticks() { return NumTicks; }
    int64_t min_price() const { return min_price_; }

    /** Add a resting order at the tail of its level. O(1). */
    bool add(Order* o) {
        const int64_t i = o->price - min_price_;
        if (i < 0 || i >= int64_t(NumTicks)) return false;   // outside the band
        Side_& s = (o->side == Side::Buy) ? bids_ : asks_;
        Level& L = s.levels[i];
        o->prev = L.tail;
        o->next = nullptr;
        if (L.tail) L.tail->next = o; else L.head = o;
        L.tail = o;
        L.qty += (o->quantity - o->filled);
        if (L.count++ == 0) mark(s, std::size_t(i));
        if (o->side == Side::Buy) { if (i > best_bid_) best_bid_ = i; }
        else if (best_ask_ < 0 || i < best_ask_) best_ask_ = i;
        by_id_[o->order_id & (kIdSlots - 1)] = o;
        return true;
    }

    /** Cancel by id. O(1): table lookup, then unlink from the level's list. */
    bool cancel(uint64_t order_id) {
        Order*& slot = by_id_[order_id & (kIdSlots - 1)];
        Order* o = slot;
        if (o == nullptr || o->order_id != order_id) return false;
        if (o->status == Status::Filled || o->status == Status::Cancelled) return false;
        const std::size_t i = std::size_t(o->price - min_price_);
        Side_& s = (o->side == Side::Buy) ? bids_ : asks_;
        unlink(s, s.levels[i], i, o);
        o->status = Status::Cancelled;
        slot = nullptr;
        return true;
    }

    Order* best_bid() { return best_bid_ < 0 ? nullptr : bids_.levels[best_bid_].head; }
    Order* best_ask() { return best_ask_ < 0 ? nullptr : asks_.levels[best_ask_].head; }

    /** Remove the head of the best level after it fully fills. O(1). */
    void remove_best_bid() {
        if (best_bid_ < 0) return;
        Order* o = bids_.levels[best_bid_].head;
        by_id_[o->order_id & (kIdSlots - 1)] = nullptr;
        unlink(bids_, bids_.levels[best_bid_], std::size_t(best_bid_), o);
    }
    void remove_best_ask() {
        if (best_ask_ < 0) return;
        Order* o = asks_.levels[best_ask_].head;
        by_id_[o->order_id & (kIdSlots - 1)] = nullptr;
        unlink(asks_, asks_.levels[best_ask_], std::size_t(best_ask_), o);
    }

    /** Keep the level's quantity total right after a partial fill. */
    void on_partial_fill(Order* o, uint32_t qty) {
        Side_& s = (o->side == Side::Buy) ? bids_ : asks_;
        s.levels[o->price - min_price_].qty -= qty;
    }

    uint64_t bid_qty_at(int64_t price) const { return bids_.levels[price - min_price_].qty; }
    uint64_t ask_qty_at(int64_t price) const { return asks_.levels[price - min_price_].qty; }
};

} // namespace tee
