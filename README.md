# trade-execution-engine

A low-latency limit order book and matching engine in modern C++20. Header-only, zero heap allocation on the order path, with two book designs:

- **v1 `OrderBook`:** one sorted array per side, best price at the end. Simple and very fast when the book is shallow.
- **v2 `LevelBook`:** an array of price levels indexed by tick, a FIFO queue per level, and a two-level bitmap to find the next best level. Add, cancel and best-price lookup are O(1) at any depth.

Both run under the same `BasicMatchingEngine`, and both are checked against a slow reference model (see Correctness).

---

## Results (v2 benchmark)

`benchmarks/bench_v2.cpp`, Intel Xeon @ 2.8 GHz (2-core cloud VM), `-O2`. Per-operation latency is read from the CPU timestamp counter with the counter's own read cost (about 13 ns) subtracted; "loop mean" is total wall time over the whole run divided by operations, so it includes the benchmark's bookkeeping. Full output: `benchmarks/results_v2_xeon.txt`.

**Add and cancel at fixed depth** (one passive add plus one random cancel per step):

| Book depth | v1 add p50 | v2 add p50 | v1 cancel p50 | v2 cancel p50 | v1 cancel p99.9 | v2 cancel p99.9 |
|---|---|---|---|---|---|---|
| 500 | 85 ns | 9 ns | 203 ns | 23 ns | 0.7 µs | 0.26 µs |
| 5,000 | 927 ns | 6 ns | 2.7 µs | 22 ns | 43 µs | 0.52 µs |
| 50,000 | 33 µs | 6 ns | 80 µs | 112 ns | 691 µs | 0.74 µs |

v1's add and cancel grow linearly with depth (both shift the array); v2 stays flat apart from cache misses once the book no longer fits in cache. Medians under about 20 ns are close to the resolution of this method on a shared VM, so read them as "a few cycles", not as exact figures.

**Match** (an aggressive order taking one resting order), three runs:

| Book depth | v1 p50 | v2 p50 | v1 p99.9 | v2 p99.9 |
|---|---|---|---|---|
| 500 | 8.6 ns | 16.4 ns | 0.33 to 0.35 µs | 0.38 to 0.40 µs |
| 50,000 | 61 to 110 ns | 36 to 139 ns | 14 to 23 µs | 1.8 to 2.9 µs |

On a shallow book **v1 matches faster**: taking the last element of an array is about as cheap as an operation gets, while v2 walks a linked list and updates a bitmap. On a deep book the medians are within noise of each other on this machine, but v2's 1-in-1,000 tail is 5 to 10 times shorter.

**A note on the old numbers.** Earlier versions of this README reported "~41 ns median" for add and match. Those came from `std::chrono` on Apple Silicon, whose clock ticks every ~41.7 ns, so they only showed that the operation took less than one tick. The v2 benchmark replaces them.

Run them yourself:

```bash
g++ -std=c++20 -O2 -Iinclude benchmarks/bench_v2.cpp -o run_bench_v2 && ./run_bench_v2
```

---

## Correctness

```bash
g++ -std=c++20 -O2 -Iinclude tests/tests.cpp -o run_tests && ./run_tests
g++ -std=c++20 -O2 -Iinclude tests/differential.cpp -o run_diff && ./run_diff
```

- `tests.cpp`: unit tests, including **time priority** (two orders at the same price: the older one must trade first).
- `differential.cpp`: 5 seeds x 40,000 random adds, cancels and crossing orders go into v1, v2 and a textbook reference (`std::map` of `std::deque` per side). The full trade sequences must match exactly; they do, across about 110,000 trades. Reintroducing the old priority bug makes this test fail.

**Bug fixed in this version:** v1 used `>` / `<` when inserting, so a new order at an existing price was placed ahead of older ones and traded first. That breaks price-time priority. It is now `>=` / `<=`, and the time-priority test covers it.

---

## Design decisions

Every choice here is deliberate. This section doubles as the rationale.

### Integer price ticks, never `double`

Prices are stored as `int64_t` tick counts. Floating point cannot represent decimal prices exactly (`0.1 + 0.2 != 0.3`), so comparisons and arithmetic accumulate error. Every real exchange stores prices as integers. With a $0.01 tick, `$150.05` is `15005`. Integer math is exact and faster, and equality comparisons (which matching relies on) are safe.

### 64-byte cache-line-aligned order

```cpp
struct alignas(64) Order {
    int64_t  price;      int64_t  timestamp;   uint64_t order_id;
    uint32_t quantity;   uint32_t filled;      char     symbol[8];
    Side     side;       Status   status;
};
```

Fields are ordered largest-alignment-first so there are no internal padding gaps, and `alignas(64)` pads the struct to exactly one cache line. Reading any order is then a single cache-line load, and no order ever straddles two lines (which would cost a second load). Fixed-width types give an identical layout on every platform.

### Pre-allocated order pool: no heap on the order path

`new`/`delete` have unbounded tail latency: the allocator may walk a free list, take a lock, or fall into the kernel for more pages. Measured spikes of tens of microseconds are normal. So all order storage is allocated once at startup in an `OrderPool`, and `acquire()`/`release()` are O(1) index operations over a free-list stack. No allocation happens while trading.

### Best price at the end of a sorted array: O(1) top of book

Bids are kept sorted ascending and asks descending, so the best price is always the last element. `best_bid()`, `best_ask()`, and removing the best (when it fully fills) are all O(1) with no shifting. This is the operation the matcher hits on every incoming order, so it is the one that must be cheap.

### Templates over virtual functions: zero-overhead abstraction

Sizes (`OrderPool<N>`, `OrderBook<N>`) are compile-time template parameters, and there are no virtual functions anywhere on the hot path. The matching path is fully inlinable: no vtable indirection, no missed-branch penalty from indirect calls.

### Price-time priority matching

An incoming order matches against the opposite side until it is filled or no price crosses; any remainder rests in the book. Trades execute at the **resting** order's price: the order already in the book set the price, the incoming order accepts it. Partial fills are tracked with a `filled` counter so an order can trade across multiple price levels.

---

## Known limitations and the upgrade path

These are deliberate v1 simplifications with clear fixes. Being explicit about them is part of the point.

These apply to v1; v2 (`LevelBook`) addresses the first two.

**Insertion is O(N) at depth.** The sorted array uses insertion sort. At realistic book depth (a few hundred levels) this is effectively O(1), which is why the benchmark holds the book shallow. At an artificial 50k-deep book, add latency rose to ~15 µs p50: a clean demonstration of the O(N) cost. The fix is a **price-level array** indexed directly by price tick, giving O(1) insertion regardless of depth: that is v2.

**Cancel is O(N).** `cancel()` scans for the id then shifts the array. The fix is an `order_id -> location` table for O(1) lookup, with intrusive linked lists at each price level so removal needs no shift: also v2. v2's own limit is a fixed price band (4,096 ticks in the benchmark); orders outside it are rejected.

**Single instrument, single thread.** One book, no threading. The multi-threaded design would put a lock-free SPSC queue between the feed handler and the matcher (see my [ring-buffer](https://github.com/manishpaulish/ring-buffer) repo for that queue).

---

## Building

Header-only: just add `include/` to your include path.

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
│   ├── order.hpp           : Order struct, Side/Status enums, Trade record
│   ├── order_pool.hpp      : pre-allocated O(1) order pool
│   ├── order_book.hpp      : sorted bids/asks, add/cancel, O(1) top of book
│   ├── matching_engine.hpp : price-time priority matching with partial fills (works with either book)
│   └── level_book.hpp      : v2 price-level book, O(1) add, cancel and best price
├── tests/
│   ├── tests.cpp           : unit tests (layout, sorting, fills, sweeps, time priority)
│   └── differential.cpp    : v1 and v2 against a reference model on random order streams
├── benchmarks/
│   ├── benchmark.cpp       : original v1 benchmark (std::chrono; see the note on resolution)
│   ├── bench_v2.cpp        : v1 vs v2 with a cycle counter, plus results_v2_xeon.txt
├── examples/
│   └── example.cpp         : short runnable demonstration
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
