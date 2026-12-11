#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "math_util.h"

namespace cnested::detail {

// A curve entry belonging to one placed part.
struct CurveEntry {
    BBox box;
    std::uint32_t part_id;  // index of the placed part
    std::uint32_t curve_id;  // global curve index
};

// Uniform grid spatial hash. Querying returns candidate curve pairs whose
// inflated bounding boxes overlap, so exact tests run only on local pairs.
class SpatialHash {
public:
    SpatialHash() = default;

    void reset(real cell) {
        cell_ = std::max(cell, real(1.0e-9));
        inv_ = 1.0L / cell_;
        map_.clear();
        entries_.clear();
    }

    void insert(const CurveEntry& e) {
        std::uint32_t id = static_cast<std::uint32_t>(entries_.size());
        entries_.push_back(e);
        long x0 = cx(e.box.minx), x1 = cx(e.box.maxx);
        long y0 = cy(e.box.miny), y1 = cy(e.box.maxy);
        for (long x = x0; x <= x1; ++x)
            for (long y = y0; y <= y1; ++y)
                map_[key(x, y)].push_back(id);
    }

    // Visit every stored entry whose bbox overlaps `q` inflated by margin.
    // The callback receives (entry). Same-part entries are skipped by caller.
    template <class F>
    void query(const BBox& q, real margin, F&& fn) const {
        BBox inflated{q.minx - margin, q.miny - margin,
                      q.maxx + margin, q.maxy + margin, true};
        long x0 = cx(inflated.minx), x1 = cx(inflated.maxx);
        long y0 = cy(inflated.miny), y1 = cy(inflated.maxy);
        for (long x = x0; x <= x1; ++x) {
            for (long y = y0; y <= y1; ++y) {
                auto it = map_.find(key(x, y));
                if (it == map_.end()) continue;
                for (std::uint32_t id : it->second) {
                    const CurveEntry& e = entries_[id];
                    if (overlap(e.box, inflated)) fn(e);
                }
            }
        }
    }

    const CurveEntry& entry(std::uint32_t id) const { return entries_[id]; }
    std::size_t size() const { return entries_.size(); }

private:
    static bool overlap(const BBox& a, const BBox& b) noexcept {
        return !(a.maxx < b.minx || a.minx > b.maxx ||
                 a.maxy < b.miny || a.miny > b.maxy);
    }
    long cx(real v) const noexcept { return long(std::floor(v * inv_)); }
    long cy(real v) const noexcept { return long(std::floor(v * inv_)); }
    static std::int64_t key(long x, long y) noexcept {
        return (static_cast<std::int64_t>(x) << 32) ^
               static_cast<std::int64_t>(static_cast<std::uint32_t>(y));
    }

    real cell_ = 1, inv_ = 1;
    std::vector<CurveEntry> entries_;
    std::unordered_map<std::int64_t, std::vector<std::uint32_t>> map_;
};

}  // namespace cnested::detail
