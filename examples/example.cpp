/**
 * example.cpp — a short demonstration of the engine.
 *
 * Build:
 *   g++ -std=c++20 -O2 -Iinclude examples/example.cpp -o run_example
 * Run:
 *   ./run_example
 */

#include <iostream>

#include "tee/order.hpp"
#include "tee/order_pool.hpp"
#include "tee/order_book.hpp"
#include "tee/matching_engine.hpp"

using namespace tee;

int main() {
    OrderPool<1000>      pool;
    OrderBook<1000>      book;
    MatchingEngine<1000> engine(book);

    auto submit = [&](int64_t price, uint32_t qty, Side side) {
        Order* o = pool.acquire();
        o->price = price;
        o->quantity = qty;
        o->side = side;
        engine.submit(o);
    };

    // Build a resting sell side.
    submit(15008, 100, Side::Sell);
    submit(15006, 250, Side::Sell);
    submit(15007, 175, Side::Sell);

    std::cout << "Resting book:\n";
    book.print();

    // A buy that crosses the best ask.
    std::cout << "\nSubmitting BUY 15006 x 100\n\n";
    submit(15006, 100, Side::Buy);

    book.print();

    std::cout << "\nTrades:\n";
    for (std::size_t i = 0; i < engine.trade_count(); ++i) {
        const Trade& t = engine.trade(i);
        std::cout << "  buy_id=" << t.buy_id
                  << " sell_id=" << t.sell_id
                  << " price="  << t.price
                  << " qty="    << t.quantity << "\n";
    }

    return 0;
}
