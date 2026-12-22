#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "order.hpp"
#include "order_book.hpp"

namespace tee {

/**
 * MatchingEngine<MaxOrders>
 *
 * Price-time-priority continuous matching. When an order is submitted it is
 * matched against the opposite side of the book until it is fully filled or no
 * more price levels cross; any remainder rests in the book.
 *
 * A trade always executes at the resting order's price: the order already in
 * the book set the price, the incoming order accepts it.
 *
 * The engine holds a reference to a book and does not own it. It works with
 * either book: OrderBook (v1, sorted arrays) or LevelBook (v2, price levels).
 */
template<class Book>
class BasicMatchingEngine {
    Book&              book_;
    std::vector<Trade> trades_;

public:
    explicit BasicMatchingEngine(Book& book, std::size_t reserve_trades = 1 << 20)
        : book_(book) {
        trades_.reserve(reserve_trades);   // no reallocation while matching
    }

    /** Submit an order for matching. */
    void submit(Order* incoming) {
        if (incoming->side == Side::Buy) match_buy(incoming);
        else                             match_sell(incoming);
    }

    std::size_t  trade_count() const           { return trades_.size(); }
    const Trade& trade(std::size_t i) const     { return trades_[i]; }
    void         clear_trades()                 { trades_.clear(); }

private:
    void match_buy(Order* incoming) {
        while (incoming->filled < incoming->quantity) {
            Order* ask = book_.best_ask();
            if (ask == nullptr || ask->price > incoming->price) break; // no cross

            const uint32_t buy_rem = incoming->quantity - incoming->filled;
            const uint32_t ask_rem = ask->quantity - ask->filled;
            const uint32_t qty      = std::min(buy_rem, ask_rem);

            trades_.push_back(Trade{
                incoming->order_id, ask->order_id, ask->price, qty
            });

            incoming->filled += qty;
            ask->filled      += qty;

            if (ask->filled == ask->quantity) {
                ask->status = Status::Filled;
                book_.remove_best_ask();
            } else {
                ask->status = Status::PartiallyFilled;
                if constexpr (requires { book_.on_partial_fill(ask, qty); })
                    book_.on_partial_fill(ask, qty);
            }
        }
        rest_or_finish(incoming);
    }

    void match_sell(Order* incoming) {
        while (incoming->filled < incoming->quantity) {
            Order* bid = book_.best_bid();
            if (bid == nullptr || bid->price < incoming->price) break; // no cross

            const uint32_t sell_rem = incoming->quantity - incoming->filled;
            const uint32_t bid_rem  = bid->quantity - bid->filled;
            const uint32_t qty       = std::min(sell_rem, bid_rem);

            trades_.push_back(Trade{
                bid->order_id, incoming->order_id, bid->price, qty
            });

            incoming->filled += qty;
            bid->filled      += qty;

            if (bid->filled == bid->quantity) {
                bid->status = Status::Filled;
                book_.remove_best_bid();
            } else {
                bid->status = Status::PartiallyFilled;
                if constexpr (requires { book_.on_partial_fill(bid, qty); })
                    book_.on_partial_fill(bid, qty);
            }
        }
        rest_or_finish(incoming);
    }

    void rest_or_finish(Order* incoming) {
        if (incoming->filled < incoming->quantity) {
            incoming->status = (incoming->filled > 0)
                             ? Status::PartiallyFilled : Status::New;
            book_.add(incoming);
        } else {
            incoming->status = Status::Filled;
        }
    }
};

/** v1 name kept so existing code compiles unchanged. */
template<std::size_t MaxOrders>
using MatchingEngine = BasicMatchingEngine<OrderBook<MaxOrders>>;

} // namespace tee
