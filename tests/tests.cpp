/**
 * tests.cpp: correctness tests for the trade execution engine.
 *
 * Build:
 *   g++ -std=c++20 -O2 -Iinclude tests/tests.cpp -o run_tests
 * Run:
 *   ./run_tests
 */

#include <iostream>

#include "tee/order.hpp"
#include "tee/order_pool.hpp"
#include "tee/order_book.hpp"
#include "tee/matching_engine.hpp"

using namespace tee;

static int g_failures = 0;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::cout << "FAIL: " << #cond                             \
                      << " (line " << __LINE__ << ")\n";               \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

static Order* make(OrderPool<10000>& pool, int64_t price,
                   uint32_t qty, Side side) {
    Order* o = pool.acquire();
    o->price = price;
    o->quantity = qty;
    o->side = side;
    return o;
}

void test_layout() {
    CHECK(sizeof(Order) == 64);
    CHECK(alignof(Order) == 64);
}

void test_pool_acquire_release() {
    OrderPool<10> pool;
    CHECK(pool.available() == 10);
    Order* a = pool.acquire();
    Order* b = pool.acquire();
    CHECK(a->order_id == 1);
    CHECK(b->order_id == 2);
    CHECK(pool.available() == 8);
    pool.release(b);
    CHECK(pool.available() == 9);
}

void test_book_sorting() {
    OrderPool<10000> pool;
    OrderBook<10000> book;

    book.add(make(pool, 15001, 100, Side::Buy));
    book.add(make(pool, 15005, 100, Side::Buy));
    book.add(make(pool, 15003, 100, Side::Buy));
    CHECK(book.best_bid()->price == 15005);   // highest bid

    book.add(make(pool, 15008, 100, Side::Sell));
    book.add(make(pool, 15006, 100, Side::Sell));
    book.add(make(pool, 15007, 100, Side::Sell));
    CHECK(book.best_ask()->price == 15006);   // lowest ask
}

void test_cancel() {
    OrderPool<10000> pool;
    OrderBook<10000> book;

    Order* a = make(pool, 15005, 100, Side::Buy);
    book.add(a);
    book.add(make(pool, 15003, 100, Side::Buy));
    CHECK(book.best_bid()->price == 15005);

    CHECK(book.cancel(a->order_id));
    CHECK(book.best_bid()->price == 15003);   // best bid dropped
    CHECK(!book.cancel(999999));              // unknown id
}

void test_full_fill() {
    OrderPool<10000> pool;
    OrderBook<10000> book;
    MatchingEngine<10000> engine(book);

    // Resting sell 15006 x 100
    engine.submit(make(pool, 15006, 100, Side::Sell));

    // Incoming buy 15006 x 100 fully crosses
    Order* buy = make(pool, 15006, 100, Side::Buy);
    engine.submit(buy);

    CHECK(engine.trade_count() == 1);
    CHECK(engine.trade(0).price == 15006);
    CHECK(engine.trade(0).quantity == 100);
    CHECK(buy->status == Status::Filled);
    CHECK(book.ask_count() == 0);             // ask fully consumed
    CHECK(book.bid_count() == 0);             // buy fully filled, did not rest
}

void test_partial_fill_rests() {
    OrderPool<10000> pool;
    OrderBook<10000> book;
    MatchingEngine<10000> engine(book);

    // Resting sell 15006 x 50
    engine.submit(make(pool, 15006, 50, Side::Sell));

    // Incoming buy 15006 x 100: fills 50, rests 50 as a bid
    Order* buy = make(pool, 15006, 100, Side::Buy);
    engine.submit(buy);

    CHECK(engine.trade_count() == 1);
    CHECK(engine.trade(0).quantity == 50);
    CHECK(buy->status == Status::PartiallyFilled);
    CHECK(book.ask_count() == 0);             // ask consumed
    CHECK(book.bid_count() == 1);             // remainder rests
    CHECK(book.best_bid()->quantity - book.best_bid()->filled == 50);
}

void test_no_cross() {
    OrderPool<10000> pool;
    OrderBook<10000> book;
    MatchingEngine<10000> engine(book);

    engine.submit(make(pool, 15008, 100, Side::Sell));  // ask 15008
    engine.submit(make(pool, 15005, 100, Side::Buy));   // bid 15005: no cross

    CHECK(engine.trade_count() == 0);
    CHECK(book.ask_count() == 1);
    CHECK(book.bid_count() == 1);
}

void test_multi_level_sweep() {
    OrderPool<10000> pool;
    OrderBook<10000> book;
    MatchingEngine<10000> engine(book);

    // Three resting asks
    engine.submit(make(pool, 15006, 50, Side::Sell));
    engine.submit(make(pool, 15007, 50, Side::Sell));
    engine.submit(make(pool, 15008, 50, Side::Sell));

    // Big buy sweeps through all three levels: 150 shares total
    Order* buy = make(pool, 15008, 150, Side::Buy);
    engine.submit(buy);

    CHECK(engine.trade_count() == 3);
    CHECK(buy->status == Status::Filled);
    CHECK(book.ask_count() == 0);             // all asks consumed
}


void test_time_priority() {
    // Two bids at the same price: the one that arrived first must trade first.
    OrderPool<10000> pool;
    OrderBook<10000> book;
    MatchingEngine<10000> engine(book);

    Order* first  = make(pool, 15005, 100, Side::Buy);
    Order* second = make(pool, 15005, 100, Side::Buy);
    engine.submit(first);
    engine.submit(second);

    engine.submit(make(pool, 15005, 100, Side::Sell));  // fills exactly one bid
    CHECK(engine.trade_count() == 1);
    CHECK(engine.trade(0).buy_id == first->order_id);  // oldest first

    // Same on the ask side.
    Order* a1 = make(pool, 15010, 100, Side::Sell);
    Order* a2 = make(pool, 15010, 100, Side::Sell);
    engine.submit(a1);
    engine.submit(a2);
    engine.submit(make(pool, 15010, 100, Side::Buy));
    CHECK(engine.trade_count() == 2);
    CHECK(engine.trade(1).sell_id == a1->order_id);
}

int main() {
    test_layout();
    test_pool_acquire_release();
    test_book_sorting();
    test_cancel();
    test_full_fill();
    test_partial_fill_rests();
    test_no_cross();
    test_multi_level_sweep();
    test_time_priority();

    if (g_failures == 0) {
        std::cout << "All tests passed.\n";
        return 0;
    }
    std::cout << g_failures << " test(s) failed.\n";
    return 1;
}
