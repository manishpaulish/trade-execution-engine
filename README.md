# trade-execution-engine

A low-latency limit order book and matching engine in modern C++20. Header-only, zero heap allocation on the order path, and benchmarked at **~41 ns median** for both add and match operations.

This is a from-scratch implementation of the core data structures every exchange and trading firm runs: an order book that keeps bids and asks sorted by price, a matching engine that executes trades under price-time priority, and a pre-allocated object pool so no `malloc` ever runs while orders are being processed.

---

## Results

Measured on Apple Silicon, `-O2`, 100,000 iterations per benchmark:

| Operation | p50 | p99 | p99.9 | max |
|---|---|---|---|---|
| Add order (book depth ~500) | 42 ns | 542 ns | 833 ns | 40 µs |
| Match order | 41 ns | 42 ns | 1,417 ns | 5.6 µs |

Percentiles, not the mean, are reported on purpose: for an execution engine the tail is what matters. An average hides the one-in-a-thousand operation that stalls during a burst of order flow, and that stall is exactly what costs money.

Run them yourself:

```bash
g++ -std=c++20 -O2 -Iinclude benchmarks/benchmark.cpp -o run_bench && ./run_bench
```

---

## Design decisions

Every choice here is deliberate. This section doubles as the rationale.

### Integer price ticks, never `double`

Prices are stored as `int64_t` tick counts. Floating point cannot represent decimal prices exactly — `0.1 + 0.2 != 0.3` — so comparisons and arithmetic accumulate error. Every real exchange stores prices as integers. With a $0.01 tick, `$150.05` is `15005`. Integer math is exact and faster, and equality comparisons (which matching relies on) are safe.

### 64-byte cache-line-aligned order

```cpp
struct alignas(64) Order {
    int64_t  price;      int64_t  timestamp;   uint64_t order_id;
    uint32_t quantity;   uint32_t filled;      char     symbol[8];
    Side     side;       Status   status;
};
```

Fields are ordered largest-alignment-first so there are no internal padding gaps, and `alignas(64)` pads the struct to exactly one cache line. Reading any order is then a single cache-line load, and no order ever straddles two lines (which would cost a second load). Fixed-width types give an identical layout on every platform.

### Pre-allocated order pool — no heap on the order path

`new`/`delete` have unbounded tail latency: the allocator may walk a free list, take a lock, or fall into the kernel for more pages. Measured spikes of tens of microseconds are normal. So all order storage is allocated once at startup in an `OrderPool`, and `acquire()`/`release()` are O(1) index operations over a free-list stack. No allocation happens while trading.

### Best price at the end of a sorted array — O(1) top of book

Bids are kept sorted ascending and asks descending, so the best price is always the last element. `best_bid()`, `best_ask()`, and removing the best (when it fully fills) are all O(1) with no shifting. This is the operation the matcher hits on every incoming order, so it is the one that must be cheap.

### Templates over virtual functions — zero-overhead abstraction

Sizes (`OrderPool<N>`, `OrderBook<N>`) are compile-time template parameters, and there are no virtual functions anywhere on the hot path. The matching path is fully inlinable — no vtable indirection, no missed-branch penalty from indirect calls.

### Price-time priority matching

An incoming order matches against the opposite side until it is filled or no price crosses; any remainder rests in the book. Trades execute at the **resting** order's price — the order already in the book set the price, the incoming order accepts it. Partial fills are tracked with a `filled` counter so an order can trade across multiple price levels.

---

## Known limitations and the upgrade path

These are deliberate v1 simplifications with clear fixes. Being explicit about them is part of the point.

**Insertion is O(N) at depth.** The sorted array uses insertion sort. At realistic book depth (a few hundred levels) this is effectively O(1), which is why the benchmark holds the book shallow. At an artificial 50k-deep book, add latency rose to ~15 µs p50 — a clean demonstration of the O(N) cost. The production fix is a **price-level array** indexed directly by price tick, giving O(1) insertion regardless of depth.

**Cancel is O(N).** `cancel()` scans for the id then shifts the array. The fix is an `order_id -> location` hash map for O(1) lookup, with intrusive linked lists at each price level so removal needs no shift.

**Single instrument, single thread.** One book, no threading. The multi-threaded design would put a lock-free SPSC queue between the feed handler and the matcher (see my [ring-buffer](https://github.com/manishpaulish/ring-buffer) repo for that queue).

---

## Building

Header-only — just add `include/` to your include path.

```bash
# tests
g++ -std=c++20 -O2 -Iinclude tests/tests.cpp -o run_tests && ./run_tests

# example
g++ -std=c++20 -O2 -Iinclude examples/example.cpp -o run_example && ./run_example

# benchmark
g++ -std=c++20 -O2 -Iinclude benchmarks/benchmark.cpp -o run_bench && ./run_bench
```

Requires a C++20 compiler. No external dependencies.

---

## Project structure

```
trade-execution-engine/
├── include/tee/
│   ├── order.hpp            — Order struct, Side/Status enums, Trade record
│   ├── order_pool.hpp       — pre-allocated O(1) order pool
│   ├── order_book.hpp       — sorted bids/asks, add/cancel, O(1) top of book
│   └── matching_engine.hpp  — price-time priority matching with partial fills
├── tests/
│   └── tests.cpp            — correctness tests (layout, sorting, fills, sweeps)
├── benchmarks/
│   └── benchmark.cpp        — add / match latency percentiles
├── examples/
│   └── example.cpp          — short runnable demonstration
└── README.md
```

---

## Quick example

```cpp
#include "tee/order_pool.hpp"
#include "tee/order_book.hpp"
#include "tee/matching_engine.hpp"
using namespace tee;

OrderPool<1000>      pool;
OrderBook<1000>      book;
MatchingEngine<1000> engine(book);

Order* sell = pool.acquire();
sell->price = 15006; sell->quantity = 250; sell->side = Side::Sell;
engine.submit(sell);            // rests in the book

Order* buy = pool.acquire();
buy->price = 15006; buy->quantity = 100; buy->side = Side::Buy;
engine.submit(buy);            // crosses -> trade at 15006 for 100

// engine.trade(0) == { buy_id, sell_id, price=15006, quantity=100 }
```
