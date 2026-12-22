#pragma once

#include <cstdint>

namespace tee {

/** Side of an order. Stored in 1 byte. */
enum class Side : uint8_t {
    Buy  = 0,
    Sell = 1
};

/** Lifecycle state of an order. Stored in 1 byte. */
enum class Status : uint8_t {
    New             = 0,
    PartiallyFilled = 1,
    Filled          = 2,
    Cancelled       = 3
};

/**
 * A single order.
 *
 * Design notes:
 *  - price is an integer tick count, never a double. Floating point cannot
 *    represent decimal prices exactly (0.1 + 0.2 != 0.3), so every exchange
 *    stores prices as integers. $150.05 with a $0.01 tick is 15005.
 *  - fields are fixed-width (int64_t, uint32_t) for a predictable layout that
 *    is identical on every platform.
 *  - fields are ordered largest-alignment first so the struct has no internal
 *    padding gaps.
 *  - prev/next let LevelBook keep a FIFO queue per price level without any
 *    extra allocation (an "intrusive" list: the links live in the order).
 *  - alignas(64) pads the struct to exactly one cache line so that reading any
 *    order is a single cache-line load and no order straddles two lines.
 */
struct alignas(64) Order {
    int64_t  price;        // price in integer ticks
    int64_t  timestamp;    // arrival time (for time priority)
    uint64_t order_id;     // unique id, assigned by the pool
    uint32_t quantity;     // total shares
    uint32_t filled;       // shares filled so far
    char     symbol[8];    // instrument symbol
    Order*   prev;         // intrusive FIFO links, used by LevelBook (v2)
    Order*   next;
    Side     side;         // buy or sell
    Status   status;       // current lifecycle state
};
static_assert(sizeof(Order) == 64, "Order must stay one cache line");

/** A record of one executed trade. */
struct Trade {
    uint64_t buy_id;       // id of the buy order
    uint64_t sell_id;      // id of the sell order
    int64_t  price;        // execution price in ticks (the resting order's price)
    uint32_t quantity;     // shares traded
};

} // namespace tee
