/**
 * benchmark.cpp — latency benchmarks for add and match operations.
 *
 * Reports p50 / p99 / p99.9 / min / max in nanoseconds. Percentiles, not the
 * mean, are the metric that matters for an execution engine: the tail is what
 * hurts during bursts of order flow.
 *
 * Build:
 *   g++ -std=c++20 -O2 -Iinclude benchmarks/benchmark.cpp -o run_bench
 * Run:
 *   ./run_bench
 */

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <vector>

#include "tee/order.hpp"
#include "tee/order_pool.hpp"
#include "tee/order_book.hpp"
#include "tee/matching_engine.hpp"

using namespace tee;

static void report(const char* name, std::vector<uint64_t>& lat) {
    std::sort(lat.begin(), lat.end());
    const std::size_t n = lat.size();
    std::cout << name << ":\n";
    std::cout << "  p50:   " << lat[n * 50  / 100 ] << " ns\n";
    std::cout << "  p99:   " << lat[n * 99  / 100 ] << " ns\n";
    std::cout << "  p99.9: " << lat[n * 999 / 1000] << " ns\n";
    std::cout << "  min:   " << lat[0]              << " ns\n";
    std::cout << "  max:   " << lat[n - 1]          << " ns\n\n";
}

static void bench_add() {
    static OrderPool<200000> pool;
    static OrderBook<200000> book;
    std::vector<uint64_t> lat;
    lat.reserve(100000);

    // Real order books are shallow — orders match and leave. Hold the book at
    // a realistic depth so we measure insertion at that depth, not at an
    // unrealistic 50k-deep book.
    constexpr std::size_t kTargetDepth = 500;

    for (std::size_t i = 0; i < kTargetDepth; ++i) {
        Order* o = pool.acquire();
        o->price = 15000 + (i % 200);
        o->quantity = 100;
        o->side = (i % 2) ? Side::Buy : Side::Sell;
        book.add(o);
    }

    for (int i = 0; i < 100000; ++i) {
        Order* o = pool.acquire();
        o->price = 15000 + (i % 200);
        o->quantity = 100;
        o->side = (i % 2) ? Side::Buy : Side::Sell;

        auto t1 = std::chrono::high_resolution_clock::now();
        book.add(o);
        auto t2 = std::chrono::high_resolution_clock::now();
        lat.push_back(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t2 - t1).count());

        if (book.bid_count() + book.ask_count() > kTargetDepth * 2) {
            if (o->side == Side::Buy) book.remove_best_bid();
            else                      book.remove_best_ask();
        }
    }
    report("ADD ORDER (book depth ~500)", lat);
}

static void bench_match() {
    static OrderPool<400000> pool;
    static OrderBook<400000> book;
    static MatchingEngine<400000> engine(book);
    std::vector<uint64_t> lat;
    lat.reserve(100000);

    // Pre-fill with resting asks.
    for (int i = 0; i < 100000; ++i) {
        Order* o = pool.acquire();
        o->price = 15000 + (i % 100);
        o->quantity = 100;
        o->side = Side::Sell;
        engine.submit(o);
    }

    // Submit crossing buys, timing each match.
    for (int i = 0; i < 100000; ++i) {
        Order* o = pool.acquire();
        o->price = 15100;   // crosses the top of book
        o->quantity = 50;
        o->side = Side::Buy;

        auto t1 = std::chrono::high_resolution_clock::now();
        engine.submit(o);
        auto t2 = std::chrono::high_resolution_clock::now();
        lat.push_back(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t2 - t1).count());
    }
    report("MATCH ORDER", lat);
}

int main() {
    std::cout << "sizeof(Order) = " << sizeof(Order) << " bytes\n\n";
    bench_add();
    bench_match();
    return 0;
}
