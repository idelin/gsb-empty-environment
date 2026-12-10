// Deterministic compact event generator used by the C++ validation harness.
// Mirrors the column layout of hftbook/synthetic.py (narrow canonical ABI).
#pragma once

#include <cstdint>
#include <vector>
#include <unordered_map>
#include <algorithm>

namespace hfttest {

struct EventColumns {
    std::vector<uint8_t> code;
    std::vector<uint32_t> oid;
    std::vector<int32_t> price;
    std::vector<int32_t> qty;
    std::vector<int32_t> qty2;
    std::vector<int64_t> samples;

    int64_t n() const { return static_cast<int64_t>(code.size()); }

    void push(uint8_t c, uint32_t id, int32_t px, int32_t q, int32_t q2v) {
        code.push_back(c);
        oid.push_back(id);
        price.push_back(px);
        qty.push_back(q);
        qty2.push_back(q2v);
    }
};

struct GenOrder {
    int side;       // 0 bid, 1 ask
    int32_t price;
    int32_t remaining;
    int32_t live_pos = -1;
};

// xorshift64* deterministic RNG.
class Rng {
public:
    explicit Rng(uint64_t seed = 0x9e3779b97f4a7c15ULL) : state_(seed ? seed : 1) {}
    uint64_t next_u64() {
        uint64_t x = state_;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        state_ = x;
        return x;
    }
    uint32_t below(uint32_t bound) { return static_cast<uint32_t>(next_u64() % bound); }
    int32_t range(int32_t lo, int32_t hi) { // inclusive
        if (hi <= lo) return lo;
        return lo + static_cast<int32_t>(next_u64() % static_cast<uint64_t>(hi - lo + 1));
    }

private:
    uint64_t state_;
};

// Generate a realistic 10M-event day with churn, edge injections and a fixed
// set of sample positions.
inline EventColumns generate_day(int64_t n_events, int64_t n_samples,
                                 uint64_t seed = 0x5eed1234abcdef01ULL,
                                 bool inject_edges = true) {
    EventColumns ev;
    ev.code.reserve(static_cast<size_t>(n_events));
    ev.oid.reserve(static_cast<size_t>(n_events));
    ev.price.reserve(static_cast<size_t>(n_events));
    ev.qty.reserve(static_cast<size_t>(n_events));
    ev.qty2.reserve(static_cast<size_t>(n_events));

    Rng rng(seed);
    const int32_t mid0 = 1'000'000; // ticks; scale 1e4 -> 100.0000
    int32_t mid = mid0;
    uint32_t next_id = 1;

    std::vector<uint32_t> live_ids;
    std::unordered_map<uint32_t, GenOrder> live;
    live.reserve(1 << 20);
    live_ids.reserve(1 << 20);

    auto add_live = [&](uint32_t id, int side, int32_t px, int32_t q) {
        int32_t pos = static_cast<int32_t>(live_ids.size());
        live.emplace(id, GenOrder{side, px, q, pos});
        live_ids.push_back(id);
    };
    auto remove_live = [&](uint32_t id) {
        auto it = live.find(id);
        if (it != live.end()) {
            int32_t pos = it->second.live_pos;
            uint32_t last_id = live_ids.back();
            live_ids[static_cast<size_t>(pos)] = last_id;
            live_ids.pop_back();
            if (auto last_it = live.find(last_id); last_it != live.end()) {
                last_it->second.live_pos = pos;
            }
            live.erase(it);
        }
    };
    auto random_live_id = [&](Rng &r) -> uint32_t {
        if (live_ids.empty()) return 0;
        return live_ids[r.below(static_cast<uint32_t>(live_ids.size()))];
    };

    // Deterministic edge scenario injected at the very beginning.
    int64_t edge_count = 0;
    if (inject_edges) {
        ev.push(hft::ADD_BID, next_id++, mid - 10, 100, 0);
        add_live(ev.oid.back(), 0, mid - 10, 100);
        ev.push(hft::ADD_BID, next_id++, mid - 10, 200, 0);
        add_live(ev.oid.back(), 0, mid - 10, 200);
        ev.push(hft::ADD_ASK, next_id++, mid + 10, 150, 0);
        add_live(ev.oid.back(), 1, mid + 10, 150);
        ev.push(hft::ADD_ASK, next_id++, mid + 10, 50, 0);
        add_live(ev.oid.back(), 1, mid + 10, 50);
        ev.push(hft::CANCEL_PARTIAL, 1, 0, 0, 40); // partial id1
        if (auto it = live.find(1); it != live.end()) {
            it->second.remaining -= 40;
            if (it->second.remaining <= 0) remove_live(1);
        }
        ev.push(hft::CANCEL_PARTIAL, 2, 0, 0, 99999); // overflow cancel
        remove_live(2);
        ev.push(hft::CANCEL_FULL, 999999, 0, 0, 0); // unknown id
        ev.push(hft::CANCEL_FULL, 3, 0, 0, 0);       // full cancel id3
        remove_live(3);
        ev.push(hft::TRADE_BUY, 0, mid + 10, 120, 0); // sweep ask id4 (50)
        if (auto it = live.find(4); it != live.end()) {
            it->second.remaining -= 50;
            if (it->second.remaining <= 0) remove_live(4);
        }
        ev.push(hft::ADD_BID, next_id++, mid + 20, 300, 0); // crossing bid
        add_live(ev.oid.back(), 0, mid + 20, 300);
        ev.push(hft::ADD_ASK, next_id++, mid + 15, 100, 0); // crosses bid
        // The ask matches 100 of the crossing bid (id5), leaving 200.
        if (auto it = live.find(5); it != live.end()) it->second.remaining -= 100;
        ev.push(hft::MODIFY_BID, 5, mid + 5, 80, 0); // modify id5
        if (auto it = live.find(5); it != live.end()) {
            it->second.price = mid + 5;
            it->second.remaining = 80;
        }
        ev.push(hft::CANCEL_FULL, 5, 0, 0, 0);
        remove_live(5);
        ev.push(hft::TRADE_SELL, 0, mid, 50, 0); // empty book trade
        ev.push(hft::MODIFY_BID, 888888, mid, 10, 0); // unknown modify
        edge_count = ev.n();
    }

    for (int64_t i = edge_count; i < n_events; ++i) {
        // Slow random walk of the reference mid.
        mid += rng.range(-3, 3);
        if (mid < mid0 - 600) mid = mid0 - 600;
        if (mid > mid0 + 600) mid = mid0 + 600;

        uint32_t roll = rng.below(100);
        if (roll < 42) {
            // New limit order.
            int side = rng.below(2);
            int32_t px = mid + rng.range(-350, 350);
            int32_t q = static_cast<int32_t>(100 * (1 + rng.below(60)));
            uint32_t id = next_id++;
            uint8_t code = side == 0 ? hft::ADD_BID : hft::ADD_ASK;
            // Rare explicit crossing anomaly.
            if (rng.below(100) < 3) {
                px = side == 0 ? mid + rng.range(1, 40) : mid - rng.range(1, 40);
            }
            ev.push(code, id, px, q, 0);
            add_live(id, side, px, q);
        } else if (roll < 62) {
            // Partial cancel of a live order (sometimes over-cancelling).
            uint32_t id = random_live_id(rng);
            if (id == 0) {
                ev.push(hft::CANCEL_PARTIAL, next_id++, 0, 0, 10);
                continue;
            }
            int32_t requested = static_cast<int32_t>(100 * (1 + rng.below(25)));
            if (rng.below(100) < 15) requested = 1'000'000; // overflow
            ev.push(hft::CANCEL_PARTIAL, id, 0, 0, requested);
            auto it = live.find(id);
            if (it != live.end()) {
                it->second.remaining -= std::min(requested, it->second.remaining);
                if (it->second.remaining <= 0) remove_live(id);
            }
        } else if (roll < 74) {
            // Full cancel; occasionally reference an unknown / already dead id.
            if (rng.below(100) < 12 || live_ids.empty()) {
                ev.push(hft::CANCEL_FULL, next_id + 1'000'000u + rng.below(100000),
                        0, 0, 0);
            } else {
                uint32_t id = random_live_id(rng);
                ev.push(hft::CANCEL_FULL, id, 0, 0, 0);
                remove_live(id);
            }
        } else if (roll < 90) {
            // Aggressive trade sweeping the opposite book.
            int buy = rng.below(2);
            int32_t px = mid + rng.range(-60, 60);
            int32_t q = static_cast<int32_t>(100 * (1 + rng.below(220)));
            if (rng.below(100) < 5) q = 50'000'000; // sweep / overflow
            ev.push(buy ? hft::TRADE_BUY : hft::TRADE_SELL, 0, px, q, 0);
            // Attribute consumption to a random opposite-side live order so
            // generator tracking stays roughly coherent.
            int target_side = buy ? 1 : 0;
            for (int tries = 0; tries < 8; ++tries) {
                uint32_t id = random_live_id(rng);
                auto it = live.find(id);
                if (it != live.end() && it->second.side == target_side) {
                    int32_t take = std::min(q, it->second.remaining);
                    it->second.remaining -= take;
                    if (it->second.remaining <= 0) remove_live(id);
                    break;
                }
            }
        } else {
            // Price modification (cancel-replace).
            uint32_t id = random_live_id(rng);
            if (id == 0) {
                ev.push(hft::MODIFY_BID, next_id++, mid, 100, 0);
                continue;
            }
            auto it = live.find(id);
            int side = it != live.end() ? it->second.side : 0;
            int32_t new_px = mid + rng.range(-120, 120);
            int32_t new_q = static_cast<int32_t>(100 * (1 + rng.below(45)));
            ev.push(side == 0 ? hft::MODIFY_BID : hft::MODIFY_ASK, id, new_px,
                    new_q, 0);
            if (it != live.end()) {
                it->second.price = new_px;
                it->second.remaining = new_q;
            }
        }
    }

    // Sample positions: spread across the day, always include index 0 and
    // the last event.
    ev.samples.reserve(static_cast<size_t>(n_samples));
    for (int64_t s = 0; s < n_samples; ++s) {
        int64_t idx = static_cast<int64_t>(
            (static_cast<uint64_t>(s) * static_cast<uint64_t>(n_events - 1)) /
            static_cast<uint64_t>(std::max<int64_t>(1, n_samples - 1)));
        ev.samples.push_back(idx);
    }
    return ev;
}

// Handcrafted dense scenario with a sample after every event.
inline EventColumns make_edge_scenario() {
    EventColumns ev;
    ev.push(hft::ADD_BID, 1, 1000000, 100, 0);
    ev.push(hft::ADD_BID, 2, 1000000, 200, 0);
    ev.push(hft::ADD_BID, 3, 999990, 50, 0);
    ev.push(hft::ADD_ASK, 4, 1000010, 150, 0);
    ev.push(hft::ADD_ASK, 5, 1000010, 50, 0);
    ev.push(hft::ADD_ASK, 6, 1000020, 70, 0);
    ev.push(hft::CANCEL_PARTIAL, 1, 0, 0, 40);
    ev.push(hft::CANCEL_PARTIAL, 2, 0, 0, 99999);
    ev.push(hft::CANCEL_FULL, 999999, 0, 0, 0);
    ev.push(hft::CANCEL_FULL, 4, 0, 0, 0);
    ev.push(hft::TRADE_BUY, 0, 1000010, 120, 0);
    ev.push(hft::ADD_BID, 7, 1000020, 300, 0);
    ev.push(hft::ADD_ASK, 8, 1000015, 100, 0);
    ev.push(hft::MODIFY_BID, 7, 1000005, 80, 0);
    ev.push(hft::CANCEL_FULL, 7, 0, 0, 0);
    ev.push(hft::TRADE_SELL, 0, 1000000, 50, 0);
    ev.push(hft::MODIFY_BID, 888888, 1000000, 10, 0);
    ev.push(hft::ADD_BID, 9, 1000000, 25, 0);
    ev.push(hft::ADD_BID, 10, 1000000, 35, 0);
    ev.push(hft::CANCEL_PARTIAL, 9, 0, 0, 25);
    // Clean up the remaining early orders to reach a fully empty book.
    ev.push(hft::CANCEL_FULL, 1, 0, 0, 0); // id1 rem 60 at 1000000
    ev.push(hft::CANCEL_FULL, 3, 0, 0, 0); // id3 @999990
    ev.push(hft::CANCEL_FULL, 10, 0, 0, 0); // id10 @1000000
    ev.push(hft::CANCEL_FULL, 424242, 0, 0, 0); // unknown cancel on empty
    ev.push(hft::TRADE_BUY, 0, 1000000, 999, 0); // trade on empty book
    ev.samples.resize(ev.n());
    for (int64_t i = 0; i < ev.n(); ++i) ev.samples[i] = i;
    return ev;
}

} // namespace hfttest
