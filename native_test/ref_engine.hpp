// Independent, deliberately simple reference matcher used as the oracle in
// the C++ differential harness. It uses std::map + std::deque + unordered_map
// and implements the same semantic contract as hft::BookEngine.
#pragma once

#include "../hftbook/native/hft_core.hpp"
#include "gen.hpp"

#include <deque>
#include <map>
#include <unordered_map>

namespace hfttest {

struct RefOrder {
    uint64_t oid = 0;
    int side = 0;
    int64_t price = 0;
    int64_t remaining = 0;
};

struct RefLevel {
    int64_t size = 0;
    std::deque<uint32_t> queue; // indices into RefEngine::orders
};

class RefEngine {
public:
    RefEngine(double tick_scale, int32_t flags)
        : tick_scale_(tick_scale), flags_(flags) {}

    void process(const EventColumns &ev, int64_t i) {
        uint8_t code = ev.code[static_cast<size_t>(i)];
        uint64_t oid = ev.oid[static_cast<size_t>(i)];
        int64_t px = ev.price[static_cast<size_t>(i)];
        int64_t qty = ev.qty[static_cast<size_t>(i)];
        int64_t q2 = ev.qty2[static_cast<size_t>(i)];

        switch (code) {
        case hft::ADD_BID: submit(0, oid, px, qty); break;
        case hft::ADD_ASK: submit(1, oid, px, qty); break;
        case hft::CANCEL_PARTIAL: cancel(oid, q2, false); break;
        case hft::CANCEL_FULL: cancel(oid, 0, true); break;
        case hft::TRADE_BUY: aggressive(1, px, qty); break;
        case hft::TRADE_SELL: aggressive(0, px, qty); break;
        case hft::MODIFY_BID: modify(0, oid, px, qty); break;
        case hft::MODIFY_ASK: modify(1, oid, px, qty); break;
        default: break;
        }
    }

    void aggressive(int target_side, int64_t limit_px, int64_t qty) {
        if (qty > 0) match(target_side, limit_px, qty);
    }

    void snapshot(double *row) {
        hft::TopBook book{};
        // Bids descending.
        int count = 0;
        for (auto it = bids_.rbegin(); it != bids_.rend() && count < hft::TOP_N;
             ++it) {
            book.bid_px[count] = static_cast<double>(it->first) / tick_scale_;
            book.bid_sz[count] = static_cast<double>(it->second.size);
            ++count;
        }
        book.num_bid = count;
        // Asks ascending.
        count = 0;
        for (auto it = asks_.begin(); it != asks_.end() && count < hft::TOP_N;
             ++it) {
            book.ask_px[count] = static_cast<double>(it->first) / tick_scale_;
            book.ask_sz[count] = static_cast<double>(it->second.size);
            ++count;
        }
        book.num_ask = count;
        hft::write_level_features(book, row);
        row[hft::VWAP] = vol_i128_ != 0
                             ? static_cast<double>(notional_i128_) /
                                   static_cast<double>(vol_i128_) / tick_scale_
                             : 0.0;
    }

    void debug_dump(
        std::vector<std::tuple<int, int64_t, int64_t, std::vector<uint64_t>>>
            &out) const {
        out.clear();
        for (int side = 0; side < 2; ++side) {
            const LevelMap &bm = book_map(side);
            for (const auto &[px, level] : bm) {
                std::vector<uint64_t> qids;
                qids.reserve(level.queue.size());
                for (uint32_t idx : level.queue) qids.push_back(orders_[idx].oid);
                out.emplace_back(side, px, level.size, std::move(qids));
            }
        }
    }

private:
    using LevelMap = std::map<int64_t, RefLevel>;

    LevelMap &book_map(int side) { return side == 0 ? bids_ : asks_; }
    const LevelMap &book_map(int side) const {
        return side == 0 ? bids_ : asks_;
    }

    static bool crosses(int target_side, int64_t level_px, int64_t limit_px) {
        return target_side == 1 ? level_px <= limit_px
                                : level_px >= limit_px;
    }

    uint32_t new_order_slot(const RefOrder &order) {
        orders_.push_back(order);
        return static_cast<uint32_t>(orders_.size() - 1);
    }

    void erase_order_index(uint32_t idx) {
        const RefOrder &o = orders_[idx];
        oid_index_.erase(o.oid);
    }

    void destroy(uint32_t idx) {
        RefOrder &o = orders_[idx];
        LevelMap &bm = book_map(o.side);
        auto level_it = bm.find(o.price);
        if (level_it != bm.end()) {
            RefLevel &level = level_it->second;
            level.size -= o.remaining;
            auto &q = level.queue;
            for (auto it = q.begin(); it != q.end(); ++it) {
                if (*it == idx) {
                    q.erase(it);
                    break;
                }
            }
            if (level.size == 0) bm.erase(level_it);
        }
        oid_index_.erase(o.oid);
        o.remaining = 0;
    }

    void submit(int side, uint64_t oid, int64_t px, int64_t qty) {
        if (qty <= 0) return;
        if (auto it = oid_index_.find(oid); it != oid_index_.end()) {
            destroy(it->second);
        }
        if (flags_ & hft::FLAG_ADD_CROSS_MATCH) {
            int opp = side ^ 1;
            const LevelMap &obm = book_map(opp);
            if (!obm.empty()) {
                const auto &best = opp == 0 ? *obm.rbegin() : *obm.begin();
                if (crosses(opp, best.first, px)) {
                    qty = match(opp, px, qty);
                }
            }
        }
        if (qty <= 0) return;
        RefOrder order;
        order.oid = oid;
        order.side = side;
        order.price = px;
        order.remaining = qty;
        uint32_t idx = new_order_slot(order);
        oid_index_[oid] = idx;
        RefLevel &level = book_map(side)[px];
        level.size += qty;
        level.queue.push_back(idx);
    }

    int64_t match(int target_side, int64_t limit_px, int64_t qty) {
        LevelMap &bm = book_map(target_side);
        while (qty > 0 && !bm.empty()) {
            auto it = target_side == 0 ? std::prev(bm.end()) : bm.begin();
            int64_t level_px = it->first;
            RefLevel &level = it->second;
            if (!crosses(target_side, level_px, limit_px)) break;
            int64_t take = std::min(qty, level.size);
            int64_t need = take;
            while (need > 0 && !level.queue.empty()) {
                uint32_t idx = level.queue.front();
                RefOrder &o = orders_[idx];
                int64_t fill = std::min(o.remaining, need);
                o.remaining -= fill;
                level.size -= fill;
                need -= fill;
                qty -= fill;
                notional_i128_ += static_cast<__int128>(level_px) * fill;
                vol_i128_ += fill;
                if (o.remaining == 0) {
                    level.queue.pop_front();
                    oid_index_.erase(o.oid);
                }
            }
            if (level.size == 0) bm.erase(it);
        }
        return qty;
    }

    void cancel(uint64_t oid, int64_t cancel_qty, bool full) {
        auto it = oid_index_.find(oid);
        if (it == oid_index_.end()) return;
        uint32_t idx = it->second;
        RefOrder &o = orders_[idx];
        int64_t remove_qty;
        if (full || cancel_qty >= o.remaining) remove_qty = o.remaining;
        else remove_qty = cancel_qty > 0 ? cancel_qty : 0;
        if (remove_qty <= 0) return;
        o.remaining -= remove_qty;
        RefLevel &level = book_map(o.side).find(o.price)->second;
        level.size -= remove_qty;
        if (o.remaining == 0) destroy(idx);
    }

    void modify(int new_side, uint64_t oid, int64_t px, int64_t qty) {
        auto it = oid_index_.find(oid);
        if (it == oid_index_.end()) return; // unknown modify: ignore
        destroy(it->second);
        submit(new_side, oid, px, qty);
    }

    double tick_scale_;
    int32_t flags_;
    LevelMap bids_;
    LevelMap asks_;
    std::vector<RefOrder> orders_;
    std::unordered_map<uint64_t, uint32_t> oid_index_;
    __int128 notional_i128_ = 0;
    __int128 vol_i128_ = 0;
};

} // namespace hfttest
