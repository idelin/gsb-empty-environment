// hft_core.hpp — High-performance single-core order-book replay core.
//
// Pure C++17, no Python dependency. The engine consumes columnar event
// arrays through the thin C ABI in hft_abi.cpp and writes one feature row
// per sample point.
//
// Semantic contract (mirrored by hftbook/reference.py):
//   * Events are processed strictly in array order (array index = sequence).
//   * Each price level is a FIFO queue of orders: price priority across
//     levels, time priority (insertion order) inside a level.
//   * Cancels reduce the target order by the requested volume but never below
//     zero (overflow protection); unknown order ids are ignored.
//   * Aggressive trades and crossing limit orders walk the opposite book in
//     price-time priority; consumed volume is clamped to available liquidity.
//   * Price levels that become empty are removed; snapshots only contain live
//     levels; all division boundaries guard against zero denominators.

#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <tuple>
#include <vector>

namespace hft {

constexpr int TOP_N = 10;
constexpr int N_COLS = 46;

// Feature column indices in the output matrix (row-major, N_COLS doubles).
enum FeatureCol {
    BID_PX0 = 0,    // BID_PX0 + i : bid price rank i+1 (price units)
    BID_SZ0 = 10,   // BID_SZ0 + i : aggregated bid size at rank i+1
    ASK_PX0 = 20,   // ASK_PX0 + i : ask price rank i+1
    ASK_SZ0 = 30,   // ASK_SZ0 + i : aggregated ask size at rank i+1
    IMB_TOP10 = 40, // (sum bid sizes 1..10 - sum ask sizes 1..10) / sum
    MICROPRICE = 41,// (Pb*Qa + Pa*Qb) / (Qb + Qa) at best level
    MID_PRICE = 42, // (best bid + best ask) / 2, with one-sided fallback
    SPREAD = 43,    // best ask - best bid (0 when a side is empty)
    IMB_BEST = 44,  // (best bid size - best ask size) / (sum)
    VWAP = 45       // cumulative trade-weighted price up to the sample
};

// Internal event codes. The Python layer maps its public type/side labels to
// these compact bytes.
enum EventCode : uint8_t {
    ADD_BID = 1,
    ADD_ASK = 2,
    CANCEL_PARTIAL = 3,
    CANCEL_FULL = 4,
    TRADE_BUY = 5,    // aggressor buys -> consumes ask book
    TRADE_SELL = 6,   // aggressor sells -> consumes bid book
    MODIFY_BID = 7,   // cancel-replace, new order on bid side
    MODIFY_ASK = 8
};

enum EngineFlags : int32_t {
    // A limit add/modify whose price crosses the best opposite level is
    // matched immediately instead of being inserted into a crossed book.
    FLAG_ADD_CROSS_MATCH = 1 << 0
};

template <class T>
inline uint64_t splitmix64(T value) {
    uint64_t x;
    if constexpr (std::is_integral<T>::value) {
        x = static_cast<uint64_t>(value);
    } else {
        uint64_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        x = bits;
    }
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

// Open-addressing hash table with linear probing and backward-shift deletion
// (no tombstones, so occupancy tracks live entries).
template <class K, class V>
class FlatMap {
public:
    FlatMap() = default;

    void init(size_t initial_capacity = 1024) {
        size_t cap = 1;
        while (cap < initial_capacity) cap <<= 1;
        keys_.assign(cap, EmptyKey::value());
        vals_.assign(cap, static_cast<V>(-1));
        mask_ = cap - 1;
        size_ = 0;
    }

    size_t size() const { return size_; }
    size_t capacity() const { return keys_.size(); }

    // Internal invariant check for debugging the open-addressing table.
    bool validate(char *err, size_t err_len) const {
        if (keys_.empty()) return true;
        size_t occupied = 0;
        for (size_t i = 0; i < keys_.size(); ++i) {
            if (EmptyKey::is_empty(keys_[i])) continue;
            ++occupied;
            const K &key = keys_[i];
            size_t p = splitmix64(key) & mask_;
            bool reached = false;
            for (size_t step = 0; step < keys_.size(); ++step) {
                if (EmptyKey::is_empty(keys_[p])) break;
                if (keys_[p] == key) {
                    if (p != i) {
                        std::snprintf(err, err_len,
                                      "key at slot %zu reachable at slot %zu",
                                      i, p);
                        return false;
                    }
                    reached = true;
                    break;
                }
                p = (p + 1) & mask_;
            }
            if (!reached) {
                std::snprintf(err, err_len,
                              "key %llu at slot %zu unreachable",
                              static_cast<unsigned long long>(key), i);
                return false;
            }
        }
        if (occupied != size_) {
            std::snprintf(err, err_len, "size mismatch counted=%zu size_=%zu",
                          occupied, size_);
            return false;
        }
        return true;
    }

    V *find(const K &key) {
        if (keys_.empty()) return nullptr;
        size_t i = splitmix64(key) & mask_;
        while (!EmptyKey::is_empty(keys_[i])) {
            if (keys_[i] == key) return &vals_[i];
            i = (i + 1) & mask_;
        }
        return nullptr;
    }

    const V *find(const K &key) const {
        return const_cast<FlatMap *>(this)->find(key);
    }

    void put(const K &key, V value) {
        if ((size_ + 1) * 10 >= keys_.size() * 7) rehash(keys_.size() * 2);
        size_t i = splitmix64(key) & mask_;
        while (!EmptyKey::is_empty(keys_[i]) && keys_[i] != key) {
            i = (i + 1) & mask_;
        }
        if (EmptyKey::is_empty(keys_[i])) {
            keys_[i] = key;
            vals_[i] = value;
            ++size_;
        } else {
            vals_[i] = value;
        }
    }

    void erase(const K &key) {
        if (keys_.empty()) return;
        size_t i = splitmix64(key) & mask_;
        while (!EmptyKey::is_empty(keys_[i])) {
            if (keys_[i] == key) break;
            i = (i + 1) & mask_;
        }
        if (EmptyKey::is_empty(keys_[i]) || keys_[i] != key) return;

        keys_[i] = EmptyKey::value();
        vals_[i] = static_cast<V>(-1);
        --size_;

        // Backward-shift deletion for linear probing.
        const size_t cap = keys_.size();
        size_t hole = i;
        size_t j = hole;
        auto cyclic_distance = [&](size_t from, size_t to) -> size_t {
            return (to + cap - from) & mask_;
        };
        while (true) {
            j = (j + 1) & mask_;
            if (EmptyKey::is_empty(keys_[j])) break;
            size_t home = splitmix64(keys_[j]) & mask_;
            // Relocate entry j into the current hole `hole` when the hole lies
            // on its forward probe arc [home, j]: cyclic distance home->hole
            // is no larger than home->j. This also covers home == hole.
            if (cyclic_distance(home, hole) <= cyclic_distance(home, j)) {
                keys_[hole] = keys_[j];
                vals_[hole] = vals_[j];
                keys_[j] = EmptyKey::value();
                vals_[j] = static_cast<V>(-1);
                hole = j;
            }
        }
    }

private:
    struct EmptyKey {
        static K value() {
            if constexpr (std::is_floating_point<K>::value) {
                return std::numeric_limits<K>::quiet_NaN();
            } else {
                return std::numeric_limits<K>::min();
            }
        }
        static bool is_empty(const K &k) {
            if constexpr (std::is_floating_point<K>::value) {
                return std::isnan(k);
            } else {
                return k == std::numeric_limits<K>::min();
            }
        }
    };

    void rehash(size_t new_cap) {
        std::vector<K> old_keys;
        std::vector<V> old_vals;
        old_keys.swap(keys_);
        old_vals.swap(vals_);
        keys_.assign(new_cap, EmptyKey::value());
        vals_.assign(new_cap, static_cast<V>(-1));
        mask_ = new_cap - 1;
        size_ = 0;
        for (size_t i = 0; i < old_keys.size(); ++i) {
            if (!EmptyKey::is_empty(old_keys[i])) put_raw(old_keys[i], old_vals[i]);
        }
    }

    void put_raw(const K &key, V value) {
        size_t i = splitmix64(key) & mask_;
        while (!EmptyKey::is_empty(keys_[i]) && keys_[i] != key) {
            i = (i + 1) & mask_;
        }
        if (EmptyKey::is_empty(keys_[i])) {
            keys_[i] = key;
            vals_[i] = value;
            ++size_;
        } else {
            vals_[i] = value;
        }
    }

    std::vector<K> keys_;
    std::vector<V> vals_;
    size_t mask_ = 0;
    size_t size_ = 0;
};

struct Order {
    int64_t remaining; // remaining quantity
    int32_t level;     // level slot index in Engine::levels[side]
    int32_t next;      // FIFO link (order slot, -1 = end)
    int32_t prev;      // FIFO link
    int32_t side;      // 0 = bid, 1 = ask
};

template <class PriceT>
struct Level {
    int64_t size = 0;     // aggregated remaining quantity
    PriceT price{};       // limit price (integer ticks or raw double)
    int32_t head = -1;    // FIFO queue head order slot
    int32_t tail = -1;    // FIFO queue tail order slot
    int32_t left = -1;    // treap child
    int32_t right = -1;  // treap child
    uint32_t priority = 0;
};

struct EventView {
    uint8_t code;
    uint64_t order_id;
    int64_t price;   // integer-tick path
    double fprice;   // raw double-price path
    int64_t qty;
    int64_t qty2;
    bool float_price;
};

struct TopBook {
    double bid_px[TOP_N];
    double bid_sz[TOP_N];
    double ask_px[TOP_N];
    double ask_sz[TOP_N];
    int num_bid = 0;
    int num_ask = 0;
};

// Write the 40 level columns plus the shared derived features. VWAP is filled
// separately by the engine because it depends on cumulative trade state.
inline void write_level_features(const TopBook &book, double *row) {
    for (int i = 0; i < TOP_N; ++i) {
        row[BID_PX0 + i] = i < book.num_bid ? book.bid_px[i] : 0.0;
        row[BID_SZ0 + i] = i < book.num_bid ? book.bid_sz[i] : 0.0;
        row[ASK_PX0 + i] = i < book.num_ask ? book.ask_px[i] : 0.0;
        row[ASK_SZ0 + i] = i < book.num_ask ? book.ask_sz[i] : 0.0;
    }

    double bid_sum = 0.0;
    double ask_sum = 0.0;
    for (int i = 0; i < book.num_bid; ++i) bid_sum += book.bid_sz[i];
    for (int i = 0; i < book.num_ask; ++i) ask_sum += book.ask_sz[i];

    const double top_den = bid_sum + ask_sum;
    row[IMB_TOP10] = top_den > 0.0 ? (bid_sum - ask_sum) / top_den : 0.0;

    const bool has_bid = book.num_bid > 0;
    const bool has_ask = book.num_ask > 0;
    const double bp = has_bid ? book.bid_px[0] : 0.0;
    const double ap = has_ask ? book.ask_px[0] : 0.0;
    const double bq = has_bid ? book.bid_sz[0] : 0.0;
    const double aq = has_ask ? book.ask_sz[0] : 0.0;

    const double micro_den = bq + aq;
    if (has_bid && has_ask) {
        row[MICROPRICE] = (bp * aq + ap * bq) / micro_den;
    } else {
        row[MICROPRICE] = has_bid ? bp : (has_ask ? ap : 0.0);
    }

    if (has_bid && has_ask) {
        row[MID_PRICE] = (bp + ap) * 0.5;
        row[SPREAD] = ap - bp;
    } else {
        row[MID_PRICE] = has_bid ? bp : (has_ask ? ap : 0.0);
        row[SPREAD] = 0.0;
    }

    const double best_den = bq + aq;
    row[IMB_BEST] = best_den > 0.0 ? (bq - aq) / best_den : 0.0;
}

template <class PriceT>
class BookEngine {
public:
    BookEngine(double tick_scale, int32_t flags)
        : tick_scale_(tick_scale > 0.0 ? tick_scale : 1.0), flags_(flags) {
        oid_map_.init(1 << 16);
        for (int side = 0; side < 2; ++side) {
            levels_[side].reserve(256);
        }
    }

    size_t order_slots() const { return orders_.size(); }
    size_t level_slots(int side) const { return levels_[side].size(); }
    size_t oid_map_size() const { return oid_map_.size(); }
    size_t oid_map_capacity() const { return oid_map_.capacity(); }
    uint64_t rng_state_for_test() const { return rng_state_; }

    // Diagnostic: canonical full-book dump as (side, price_ticks, size,
    // queue order ids in FIFO order), sorted by (side, price).
    void debug_dump(
        std::vector<std::tuple<int, int64_t, int64_t, std::vector<uint64_t>>>
            &out) const {
        out.clear();
        for (int side = 0; side < 2; ++side) {
            std::vector<int32_t> stack;
            int32_t cur = roots_[side];
            const auto &levels = levels_[side];
            while (cur != -1 || !stack.empty()) {
                while (cur != -1) {
                    stack.push_back(cur);
                    cur = levels[cur].left;
                }
                cur = stack.back();
                stack.pop_back();
                const Level<PriceT> &level = levels[cur];
                std::vector<uint64_t> qids;
                for (int32_t o = level.head; o != -1; o = orders_[o].next) {
                    qids.push_back(order_ids_[o]);
                }
                out.emplace_back(side, static_cast<int64_t>(level.price),
                                 level.size, std::move(qids));
                cur = level.right;
            }
        }
    }

    bool debug_validate_oid_map(char *err, size_t len) const {
        return oid_map_.validate(err, len);
    }

    int32_t debug_oid_slot(uint64_t oid) const {
        const int32_t *slot = oid_map_.find(oid);
        return slot ? *slot : -1;
    }

    void handle(const EventView &ev) {
        switch (ev.code) {
        case ADD_BID:
            submit_limit(/*side=*/0, ev);
            break;
        case ADD_ASK:
            submit_limit(/*side=*/1, ev);
            break;
        case CANCEL_PARTIAL:
            cancel_order(ev.order_id, ev.qty2, /*full=*/false);
            break;
        case CANCEL_FULL:
            cancel_order(ev.order_id, 0, /*full=*/true);
            break;
        case TRADE_BUY:
            // Aggressive buy consumes the ask book (side index 1).
            apply_aggressive(/*target_side=*/1, ev);
            break;
        case TRADE_SELL:
            // Aggressive sell consumes the bid book (side index 0).
            apply_aggressive(/*target_side=*/0, ev);
            break;
        case MODIFY_BID:
            modify_order(/*new_side=*/0, ev);
            break;
        case MODIFY_ASK:
            modify_order(/*new_side=*/1, ev);
            break;
        default:
            break; // unknown code: ignore
        }
    }

    void snapshot(double *row) {
        TopBook book;
        collect_top(0, /*descending=*/true, book.bid_px, book.bid_sz,
                    &book.num_bid);
        collect_top(1, /*descending=*/false, book.ask_px, book.ask_sz,
                    &book.num_ask);
        write_level_features(book, row);
        if constexpr (std::is_same<PriceT, double>::value) {
            row[VWAP] = trade_volume_d_ > 0 ? trade_notional_d_ / trade_volume_d_
                                            : 0.0;
        } else {
            row[VWAP] = trade_volume_i128_ != 0
                            ? static_cast<double>(trade_notional_i128_) /
                                  static_cast<double>(trade_volume_i128_) /
                                  tick_scale_
                            : 0.0;
        }
    }

private:
    // ---- price conversion -------------------------------------------------
    double price_to_double(PriceT price) const {
        if constexpr (std::is_same<PriceT, double>::value) {
            return price;
        } else {
            return static_cast<double>(static_cast<int64_t>(price)) / tick_scale_;
        }
    }

    PriceT event_price(const EventView &ev) const {
        if constexpr (std::is_same<PriceT, double>::value) {
            return ev.fprice;
        } else {
            return static_cast<PriceT>(ev.price);
        }
    }

    // Cross condition for an aggressive order with limit `limit` hitting the
    // book on `target_side` (0=bid, 1=ask).
    static bool level_crosses(int target_side, PriceT level_price,
                               PriceT limit_price) {
        if (target_side == 1) {
            // Consuming asks with a buy limit: ask <= limit.
            return level_price <= limit_price;
        }
        // Consuming bids with a sell limit: bid >= limit.
        return level_price >= limit_price;
    }

    // ---- slot allocation --------------------------------------------------
    int32_t alloc_order() {
        if (!order_free_.empty()) {
            int32_t slot = order_free_.back();
            order_free_.pop_back();
            orders_[slot] = Order{};
            order_ids_[slot] = 0;
            return slot;
        }
        orders_.push_back(Order{});
        order_ids_.push_back(0);
        return static_cast<int32_t>(orders_.size()) - 1;
    }

    int32_t alloc_level(int side, PriceT price) {
        auto &free_list = level_free_[side];
        if (!free_list.empty()) {
            int32_t slot = free_list.back();
            free_list.pop_back();
            levels_[side][slot] = Level<PriceT>{};
            levels_[side][slot].price = price;
            levels_[side][slot].priority = next_priority();
            return slot;
        }
        Level<PriceT> level;
        level.price = price;
        level.priority = next_priority();
        levels_[side].push_back(level);
        return static_cast<int32_t>(levels_[side].size()) - 1;
    }

    uint32_t next_priority() {
        uint64_t x = rng_state_;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        rng_state_ = x;
        return static_cast<uint32_t>(x) ^ static_cast<uint32_t>(x >> 32);
    }

    // ---- treap over live price levels ------------------------------------
    int32_t rotate_right(std::vector<Level<PriceT>> &levels, int32_t root) {
        int32_t child = levels[root].left;
        levels[root].left = levels[child].right;
        levels[child].right = root;
        return child;
    }

    int32_t rotate_left(std::vector<Level<PriceT>> &levels, int32_t root) {
        int32_t child = levels[root].right;
        levels[root].right = levels[child].left;
        levels[child].left = root;
        return child;
    }

    int32_t treap_insert(std::vector<Level<PriceT>> &levels, int32_t root,
                        int32_t node) {
        if (root == -1) return node;
        if (levels[node].price < levels[root].price) {
            levels[root].left = treap_insert(levels, levels[root].left, node);
            if (levels[levels[root].left].priority > levels[root].priority) {
                root = rotate_right(levels, root);
            }
        } else {
            levels[root].right = treap_insert(levels, levels[root].right, node);
            if (levels[levels[root].right].priority > levels[root].priority) {
                root = rotate_left(levels, root);
            }
        }
        return root;
    }

    int32_t treap_erase(std::vector<Level<PriceT>> &levels, int32_t root,
                        PriceT key) {
        if (root == -1) return -1;
        if (key < levels[root].price) {
            levels[root].left = treap_erase(levels, levels[root].left, key);
        } else if (key > levels[root].price) {
            levels[root].right = treap_erase(levels, levels[root].right, key);
        } else {
            int32_t left = levels[root].left;
            int32_t right = levels[root].right;
            if (left == -1) return right;
            if (right == -1) return left;
            if (levels[left].priority > levels[right].priority) {
                root = rotate_right(levels, root);
                levels[root].right =
                    treap_erase(levels, levels[root].right, key);
            } else {
                root = rotate_left(levels, root);
                levels[root].left =
                    treap_erase(levels, levels[root].left, key);
            }
        }
        return root;
    }

    int32_t treap_find(std::vector<Level<PriceT>> &levels, int32_t root,
                       PriceT key) const {
        int32_t cur = root;
        while (cur != -1) {
            if (key == levels[cur].price) return cur;
            cur = key < levels[cur].price ? levels[cur].left
                                          : levels[cur].right;
        }
        return -1;
    }

    int32_t treap_extreme(int side) const {
        int32_t cur = roots_[side];
        if (cur == -1) return -1;
        const auto &levels = levels_[side];
        if (side == 0) {
            // Bid: highest price = rightmost.
            while (levels[cur].right != -1) cur = levels[cur].right;
        } else {
            // Ask: lowest price = leftmost.
            while (levels[cur].left != -1) cur = levels[cur].left;
        }
        return cur;
    }

    void collect_top(int side, bool descending, double *prices, double *sizes,
                     int *count) {
        *count = 0;
        walk_stack_.clear();
        int32_t cur = roots_[side];
        const auto &levels = levels_[side];
        while ((cur != -1 || !walk_stack_.empty()) && *count < TOP_N) {
            while (cur != -1) {
                walk_stack_.push_back(cur);
                // Descending (bids): visit right subtree first.
                cur = descending ? levels[cur].right : levels[cur].left;
            }
            cur = walk_stack_.back();
            walk_stack_.pop_back();
            const Level<PriceT> &level = levels[cur];
            prices[*count] = price_to_double(level.price);
            sizes[*count] = static_cast<double>(level.size);
            ++(*count);
            cur = descending ? levels[cur].left : levels[cur].right;
        }
    }

    // ---- queue helpers ----------------------------------------------------
    void queue_append(int side, int32_t level_slot, int32_t order_slot) {
        Level<PriceT> &level = levels_[side][level_slot];
        Order &order = orders_[order_slot];
        order.level = level_slot;
        order.side = side;
        order.next = -1;
        order.prev = level.tail;
        if (level.tail != -1) orders_[level.tail].next = order_slot;
        else level.head = order_slot;
        level.tail = order_slot;
    }

    void queue_unlink(int side, int32_t level_slot, int32_t order_slot) {
        Level<PriceT> &level = levels_[side][level_slot];
        Order &order = orders_[order_slot];
        if (order.prev != -1) orders_[order.prev].next = order.next;
        else level.head = order.next;
        if (order.next != -1) orders_[order.next].prev = order.prev;
        else level.tail = order.prev;
    }

    void free_order_slot(int32_t slot) {
        order_ids_[slot] = 0;
        order_free_.push_back(slot);
    }

    // Remove an order completely and tear down its level if empty.
    void destroy_order(int32_t slot) {
        const Order &order = orders_[slot];
        const int side = order.side;
        const int32_t level_slot = order.level;
        Level<PriceT> &level = levels_[side][level_slot];
        queue_unlink(side, level_slot, slot);
        level.size -= orders_[slot].remaining;
        const uint64_t oid = order_ids_[slot];
        oid_map_.erase(oid);
        free_order_slot(slot);
        if (level.size == 0) destroy_level(side, level_slot);
    }

    void destroy_level(int side, int32_t level_slot) {
        PriceT price = levels_[side][level_slot].price;
        roots_[side] = treap_erase(levels_[side], roots_[side], price);
        level_free_[side].push_back(level_slot);
        if (best_slot_[side] == level_slot) {
            best_slot_[side] = treap_extreme(side);
        }
    }

    void note_level_inserted(int side, int32_t level_slot, PriceT price) {
        const int32_t current = best_slot_[side];
        if (current == -1) {
            best_slot_[side] = level_slot;
            return;
        }
        const PriceT current_price = levels_[side][current].price;
        const bool better =
            side == 0 ? price > current_price : price < current_price;
        if (better) best_slot_[side] = level_slot;
    }

    void record_fill(PriceT price, int64_t filled) {
        if (filled <= 0) return;
        if constexpr (std::is_same<PriceT, double>::value) {
            trade_notional_d_ += price * static_cast<double>(filled);
            trade_volume_d_ += filled;
        } else {
            trade_notional_i128_ +=
                static_cast<__int128>(static_cast<int64_t>(price)) * filled;
            trade_volume_i128_ += filled;
        }
    }

    // Match `qty` against the opposite book starting at the best level.
    // Returns the unfilled remainder.
    int64_t match_book(int target_side, PriceT limit_price, int64_t qty) {
        while (qty > 0) {
            int32_t level_slot = best_slot_[target_side];
            if (level_slot == -1) break;
            Level<PriceT> &level = levels_[target_side][level_slot];
            if (!level_crosses(target_side, level.price, limit_price)) break;

            int64_t level_available = level.size;
            int64_t take = qty < level_available ? qty : level_available;
            int64_t remaining_to_take = take;
            int32_t order_slot = level.head;
            while (remaining_to_take > 0 && order_slot != -1) {
                Order &order = orders_[order_slot];
                const int32_t next_slot = order.next;
                int64_t fill = order.remaining < remaining_to_take
                                   ? order.remaining
                                   : remaining_to_take;
                order.remaining -= fill;
                level.size -= fill;
                remaining_to_take -= fill;
                qty -= fill;
                record_fill(level.price, fill);
                if (order.remaining == 0) {
                    // Head-of-queue exhaustion: advance the level head.
                    level.head = next_slot;
                    if (next_slot != -1) orders_[next_slot].prev = -1;
                    else level.tail = -1;
                    const uint64_t oid = order_ids_[order_slot];
                    oid_map_.erase(oid);
                    free_order_slot(order_slot);
                }
                order_slot = next_slot;
            }
            if (level.size == 0) destroy_level(target_side, level_slot);
        }
        return qty;
    }

    // Insert a resting order; optionally match any crossing remainder first.
    void submit_limit(int side, const EventView &ev) {
        int64_t qty = ev.qty;
        if (qty <= 0) return; // invalid volume: overflow guard
        PriceT price = event_price(ev);

        // A duplicate live order id is replaced deterministically.
        if (int32_t *existing = oid_map_.find(ev.order_id)) {
            destroy_order(*existing);
        }

        if (flags_ & FLAG_ADD_CROSS_MATCH) {
            const int opposite = side ^ 1;
            int32_t best = best_slot_[opposite];
            if (best != -1 &&
                level_crosses(opposite, levels_[opposite][best].price, price)) {
                qty = match_book(opposite, price, qty);
            }
        }
        if (qty <= 0) return;

        insert_resting(side, ev.order_id, price, qty);
    }

    void insert_resting(int side, uint64_t oid, PriceT price, int64_t qty) {
        int32_t level_slot = treap_find(levels_[side], roots_[side], price);
        if (level_slot == -1) {
            level_slot = alloc_level(side, price);
            roots_[side] =
                treap_insert(levels_[side], roots_[side], level_slot);
            note_level_inserted(side, level_slot, price);
        }
        int32_t order_slot = alloc_order();
        orders_[order_slot].remaining = qty;
        order_ids_[order_slot] = oid;
        oid_map_.put(oid, order_slot);
        levels_[side][level_slot].size += qty;
        queue_append(side, level_slot, order_slot);
    }

    void apply_aggressive(int target_side, const EventView &ev) {
        if (ev.qty <= 0) return;
        PriceT limit = event_price(ev);
        match_book(target_side, limit, ev.qty);
        // Any leftover volume is discarded: a trade event is an execution
        // report, not a resting order. Overflow protection clamps consumption.
    }

    void cancel_order(uint64_t oid, int64_t cancel_qty, bool full) {
        int32_t *slot_ptr = oid_map_.find(oid);
        if (slot_ptr == nullptr) return; // unknown order id: ignore
        int32_t slot = *slot_ptr;
        Order &order = orders_[slot];
        int64_t remove_qty;
        if (full || cancel_qty >= order.remaining) {
            remove_qty = order.remaining;
        } else {
            remove_qty = cancel_qty > 0 ? cancel_qty : 0;
        }
        if (remove_qty <= 0) return;

        order.remaining -= remove_qty;
        Level<PriceT> &level = levels_[order.side][order.level];
        level.size -= remove_qty;

        if (order.remaining == 0) {
            const int side = order.side;
            const int32_t level_slot = order.level;
            queue_unlink(side, level_slot, slot);
            oid_map_.erase(oid);
            free_order_slot(slot);
            if (level.size == 0) destroy_level(side, level_slot);
        }
    }

    void modify_order(int new_side, const EventView &ev) {
        // Cancel-replace: an amendment must reference a live order. Unknown
        // order ids (stale/duplicate modify events) are ignored, matching the
        // unknown-cancel boundary rule.
        int32_t *existing = oid_map_.find(ev.order_id);
        if (existing == nullptr) return;
        destroy_order(*existing);
        if (ev.qty <= 0) return;
        submit_limit(new_side, ev);
    }

    double tick_scale_;
    int32_t flags_;
    FlatMap<uint64_t, int32_t> oid_map_;
    std::vector<Order> orders_;
    std::vector<uint64_t> order_ids_;
    std::vector<int32_t> order_free_;
    std::vector<Level<PriceT>> levels_[2];
    std::vector<int32_t> level_free_[2];
    int32_t roots_[2] = {-1, -1};
    int32_t best_slot_[2] = {-1, -1};
    std::vector<int32_t> walk_stack_;
    uint64_t rng_state_ = 0x123456789abcdef0ULL;
    __int128 trade_notional_i128_ = 0;
    __int128 trade_volume_i128_ = 0;
    double trade_notional_d_ = 0.0;
    int64_t trade_volume_d_ = 0;
};

} // namespace hft
