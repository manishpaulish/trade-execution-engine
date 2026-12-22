/**
 * differential.cpp: randomized test of v1 (OrderBook) and v2 (LevelBook)
 * against a slow reference model that is easy to check by eye.
 *
 * The reference keeps each side as std::map<price, std::deque<order>>, the
 * textbook price-time priority book. The same random stream of adds, cancels
 * and crossing orders goes into all three; the full trade sequences
 * (buyer id, seller id, price, quantity) must match exactly.
 *
 * Build:
 *   g++ -std=c++20 -O2 -Iinclude tests/differential.cpp -o run_diff
 */

#include <cstdint>
#include <deque>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <vector>

#include "tee/level_book.hpp"
#include "tee/matching_engine.hpp"
#include "tee/order_book.hpp"
#include "tee/order_pool.hpp"

using namespace tee;

struct RefOrder { uint64_t id; int64_t price; uint32_t left; Side side; };

class Reference {
    std::map<int64_t, std::deque<RefOrder>, std::greater<>> bids_;  // best first
    std::map<int64_t, std::deque<RefOrder>>                 asks_;  // best first
public:
    std::vector<Trade> trades;

    void submit(RefOrder o) {
        if (o.side == Side::Buy) {
            while (o.left && !asks_.empty() && asks_.begin()->first <= o.price) {
                auto& q = asks_.begin()->second;
                RefOrder& r = q.front();
                uint32_t x = std::min(o.left, r.left);
                trades.push_back({o.id, r.id, r.price, x});
                o.left -= x; r.left -= x;
                if (!r.left) { q.pop_front(); if (q.empty()) asks_.erase(asks_.begin()); }
            }
            if (o.left) bids_[o.price].push_back(o);
        } else {
            while (o.left && !bids_.empty() && bids_.begin()->first >= o.price) {
                auto& q = bids_.begin()->second;
                RefOrder& r = q.front();
                uint32_t x = std::min(o.left, r.left);
                trades.push_back({r.id, o.id, r.price, x});
                o.left -= x; r.left -= x;
                if (!r.left) { q.pop_front(); if (q.empty()) bids_.erase(bids_.begin()); }
            }
            if (o.left) asks_[o.price].push_back(o);
        }
    }
    bool cancel(uint64_t id) {
        auto scan = [&](auto& side) {
            for (auto it = side.begin(); it != side.end(); ++it)
                for (auto q = it->second.begin(); q != it->second.end(); ++q)
                    if (q->id == id) {
                        it->second.erase(q);
                        if (it->second.empty()) side.erase(it);
                        return true;
                    }
            return false;
        };
        return scan(bids_) || scan(asks_);
    }
};

static bool same(const std::vector<Trade>& a, const std::vector<Trade>& b,
                 std::size_t na, const char* name) {
    if (a.size() != na) {
        std::cout << "FAIL " << name << ": trade count " << na
                  << " vs reference " << a.size() << "\n";
        return false;
    }
    for (std::size_t i = 0; i < na; ++i)
        if (a[i].buy_id != b[i].buy_id || a[i].sell_id != b[i].sell_id ||
            a[i].price != b[i].price || a[i].quantity != b[i].quantity) {
            std::cout << "FAIL " << name << " at trade " << i << "\n";
            return false;
        }
    return true;
}

int main() {
    constexpr std::size_t N = 1 << 18;
    constexpr int64_t kMin = 10000;
    constexpr std::size_t kTicks = 512;
    bool ok = true;

    for (unsigned seed = 1; seed <= 5; ++seed) {
        auto pool1 = std::make_unique<OrderPool<N>>();
        auto pool2 = std::make_unique<OrderPool<N>>();
        auto book1 = std::make_unique<OrderBook<N>>();
        auto book2 = std::make_unique<LevelBook<kTicks>>(kMin);
        MatchingEngine<N>                 e1(*book1);
        BasicMatchingEngine<LevelBook<kTicks>> e2(*book2);
        Reference ref;

        std::mt19937_64 rng(seed);
        std::vector<uint64_t> live;   // ids that may still be resting
        int adds = 0, cancels = 0, cancel_hits = 0;

        for (int step = 0; step < 40000; ++step) {
            const int r = int(rng() % 100);
            if (r < 30 && !live.empty()) {             // cancel a random earlier order
                const std::size_t k = rng() % live.size();
                const uint64_t id = live[k];
                live[k] = live.back(); live.pop_back();
                const bool h0 = ref.cancel(id);
                const bool h1 = book1->cancel(id);
                const bool h2 = book2->cancel(id);
                if (h0 != h1 || h0 != h2) {
                    std::cout << "FAIL cancel result differs (seed " << seed
                              << ", step " << step << ")\n";
                    ok = false;
                }
                ++cancels; cancel_hits += h0;
                continue;
            }
            // new order: prices cluster around the middle so many cross
            const Side side = (rng() & 1) ? Side::Buy : Side::Sell;
            const int64_t price = kMin + 236 + int64_t(rng() % 40);
            const uint32_t qty = 1 + uint32_t(rng() % 200);

            Order* o1 = pool1->acquire();
            Order* o2 = pool2->acquire();
            for (Order* o : {o1, o2}) { o->price = price; o->quantity = qty; o->side = side; }
            ref.submit({o1->order_id, price, qty, side});
            e1.submit(o1);
            e2.submit(o2);
            live.push_back(o1->order_id);
            ++adds;
        }

        std::vector<Trade> t1, t2;
        for (std::size_t i = 0; i < e1.trade_count(); ++i) t1.push_back(e1.trade(i));
        for (std::size_t i = 0; i < e2.trade_count(); ++i) t2.push_back(e2.trade(i));
        ok &= same(ref.trades, t1, t1.size(), "v1 OrderBook");
        ok &= same(ref.trades, t2, t2.size(), "v2 LevelBook");
        std::cout << "seed " << seed << ": " << adds << " orders, " << cancels
                  << " cancels (" << cancel_hits << " hit a resting order), "
                  << ref.trades.size() << " trades, all three engines agree: "
                  << (ok ? "yes" : "NO") << "\n";
    }
    std::cout << (ok ? "Differential test passed.\n" : "Differential test FAILED.\n");
    return ok ? 0 : 1;
}
