/**
 * bench_v2.cpp: v1 (sorted arrays) vs v2 (price levels), measured honestly.
 *
 * Why a new benchmark: the v1 benchmark timed single operations with
 * std::chrono, whose clock on Apple Silicon ticks every ~41.7 ns. Medians of
 * 41-42 ns therefore only meant "under one clock tick". Here:
 *
 *  1. Per-operation latency uses the CPU timestamp counter (rdtsc on x86,
 *     cntvct on ARM), with the cost of reading the counter itself measured
 *     and subtracted, and cycles converted to ns by calibrating against
 *     steady_clock.
 *  2. Throughput is measured over whole batches (millions of operations
 *     between two clock reads), which needs no fine-grained clock at all and
 *     cross-checks the per-op numbers.
 *
 * Build (x86-64 or ARM64):
 *   g++ -std=c++20 -O2 -Iinclude benchmarks/bench_v2.cpp -o run_bench_v2
 */

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <vector>

#if defined(__x86_64__)
#include <x86intrin.h>
static inline uint64_t ticks() { unsigned aux; return __rdtscp(&aux); }
#elif defined(__aarch64__)
static inline uint64_t ticks() { uint64_t v; asm volatile("isb; mrs %0, cntvct_el0" : "=r"(v)); return v; }
#endif

#include "tee/level_book.hpp"
#include "tee/matching_engine.hpp"
#include "tee/order_book.hpp"
#include "tee/order_pool.hpp"

using namespace tee;
using Clock = std::chrono::steady_clock;

static double g_ns_per_tick = 0;
static uint64_t g_overhead = 0;

static void calibrate() {
    const auto c0 = Clock::now(); const uint64_t t0 = ticks();
    while (Clock::now() - c0 < std::chrono::milliseconds(300)) {}
    const auto c1 = Clock::now(); const uint64_t t1 = ticks();
    g_ns_per_tick = double(std::chrono::duration_cast<std::chrono::nanoseconds>(c1 - c0).count()) / double(t1 - t0);
    std::vector<uint64_t> d(100000);
    for (auto& x : d) { const uint64_t a = ticks(); const uint64_t b = ticks(); x = b - a; }
    std::sort(d.begin(), d.end());
    g_overhead = d[d.size() / 2];
    std::printf("timer: %.3f ns per tick, read overhead %llu ticks (%.1f ns) subtracted\n\n",
                g_ns_per_tick, (unsigned long long)g_overhead, g_overhead * g_ns_per_tick);
}

struct Stats { double p50, p99, p999, mean_batch; };

static Stats summarise(std::vector<uint64_t>& d, double batch_ns_per_op) {
    std::sort(d.begin(), d.end());
    auto at = [&](double q) {
        const uint64_t t = d[std::size_t(q * double(d.size() - 1))];
        return (t > g_overhead ? double(t - g_overhead) : 0.0) * g_ns_per_tick;
    };
    return {at(0.50), at(0.99), at(0.999), batch_ns_per_op};
}

static void row(const char* name, const Stats& s) {
    std::printf("  %-28s p50 %7.1f ns   p99 %8.1f ns   p99.9 %9.1f ns   loop mean %7.1f ns/op\n",
                name, s.p50, s.p99, s.p999, s.mean_batch);
}

constexpr std::size_t kPool = 1 << 20;
constexpr int64_t kMin = 100000;
constexpr std::size_t kTicks = 4096;

/** Fill a book to `depth` resting orders spread over `levels` price levels per side. */
template<class Book>
static void prefill(Book& book, OrderPool<kPool>& pool, std::size_t depth, int levels,
                    std::vector<Order*>& resting, std::mt19937_64& rng) {
    for (std::size_t i = 0; i < depth; ++i) {
        Order* o = pool.acquire();
        const bool buy = i & 1;
        o->side = buy ? Side::Buy : Side::Sell;
        // bids below 102000, asks above: no crossing during prefill
        o->price = buy ? 102000 - 1 - int64_t(rng() % levels) : 102000 + int64_t(rng() % levels);
        o->quantity = 100;
        book.add(o);
        resting.push_back(o);
    }
}

/** Steady state at fixed depth: add one passive order, cancel one random resting order. */
template<class Book>
static void bench_add_cancel(const char* label, Book& book, std::size_t depth, int levels) {
    auto pool = std::make_unique<OrderPool<kPool>>();
    std::mt19937_64 rng(7);
    std::vector<Order*> resting; resting.reserve(depth + 10);
    prefill(book, *pool, depth, levels, resting, rng);

    // v1 cancel is O(depth), so deep books get fewer operations to keep the run short
    const int kOps = depth >= 50000 ? 20000 : 200000;
    std::vector<uint64_t> add_t(kOps), cancel_t(kOps);
    // pre-generate everything so the timed region is only the book call
    std::vector<int64_t> prices(kOps); std::vector<uint32_t> victims(kOps);
    for (int i = 0; i < kOps; ++i) {
        const bool buy = i & 1;
        prices[i] = buy ? 102000 - 1 - int64_t(rng() % levels) : 102000 + int64_t(rng() % levels);
        victims[i] = uint32_t(rng());
    }
    const auto c0 = Clock::now();
    for (int i = 0; i < kOps; ++i) {
        Order* o = pool->acquire();
        o->side = (i & 1) ? Side::Buy : Side::Sell;
        o->price = prices[i]; o->quantity = 100;
        uint64_t a = ticks(); book.add(o); uint64_t b = ticks();
        add_t[i] = b - a;
        resting.push_back(o);

        const std::size_t k = victims[i] % resting.size();
        Order* v = resting[k];
        resting[k] = resting.back(); resting.pop_back();
        a = ticks(); book.cancel(v->order_id); b = ticks();
        cancel_t[i] = b - a;
        pool->release(v);
    }
    const double batch = double(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - c0).count()) / (2.0 * kOps);
    std::printf("%s, depth %zu over %d levels per side\n", label, depth, levels);
    row("add (passive)", summarise(add_t, batch));
    row("cancel (random order)", summarise(cancel_t, batch));
}

/** Aggressive order that takes the top level: match path. */
template<class Book>
static void bench_match(const char* label, Book& book, std::size_t depth, int levels) {
    auto pool = std::make_unique<OrderPool<kPool>>();
    std::mt19937_64 rng(11);
    std::vector<Order*> resting; resting.reserve(depth + 10);
    prefill(book, *pool, depth, levels, resting, rng);
    BasicMatchingEngine<Book> eng(book, 1 << 21);

    const int kOps = depth >= 50000 ? 20000 : 200000;
    std::vector<uint64_t> t(kOps);
    const auto c0 = Clock::now();
    for (int i = 0; i < kOps; ++i) {
        const bool buy = i & 1;
        // replenish one passive order on the side this aggressor will take
        // from, so depth stays constant
        {
            Order* p = pool->acquire();
            p->side = buy ? Side::Sell : Side::Buy; p->quantity = 100;
            p->price = buy ? 102000 + int64_t(rng() % levels) : 102000 - 1 - int64_t(rng() % levels);
            book.add(p);
        }
        Order* o = pool->acquire();
        o->side = buy ? Side::Buy : Side::Sell;
        o->price = buy ? 102000 + levels : 102000 - 1 - levels;   // crosses
        o->quantity = 100;                                       // takes one resting order
        const uint64_t a = ticks(); eng.submit(o); const uint64_t b = ticks();
        t[i] = b - a;
        if (i % 4096 == 0) eng.clear_trades();
    }
    const double batch = double(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - c0).count()) / kOps;
    std::printf("%s, depth %zu over %d levels per side\n", label, depth, levels);
    row("match (take one order)", summarise(t, batch));
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    calibrate();
    for (std::size_t depth : {500u, 5000u, 50000u}) {
        if (std::getenv("MATCH_ONLY")) break;
        {
            auto b1 = std::make_unique<OrderBook<kPool>>();
            bench_add_cancel("v1 OrderBook", *b1, depth, 200);
        }
        {
            auto b2 = std::make_unique<LevelBook<kTicks, 21>>(kMin);
            bench_add_cancel("v2 LevelBook", *b2, depth, 200);
        }
        std::printf("\n");
    }
    for (std::size_t depth : {500u, 50000u}) {
        { auto b1 = std::make_unique<OrderBook<kPool>>(); bench_match("v1 OrderBook", *b1, depth, 200); }
        { auto b2 = std::make_unique<LevelBook<kTicks, 21>>(kMin); bench_match("v2 LevelBook", *b2, depth, 200); }
        std::printf("\n");
    }
}
