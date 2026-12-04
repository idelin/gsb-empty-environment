#pragma once

#include <cstddef>
#include <utility>
#include <vector>

#include "dd/frontier.h"
#include "dd/trace.h"
#include "dd/types.h"

namespace dd {

// Bilinear equi-join of two differentially maintained collections.
//
// Each incoming delta is joined against the other side's current trace.  The
// output timestamp is lub(t_left, t_right).  Processing left updates before
// right updates in AddBatch makes a same-time bilateral update occur exactly
// once: left-new x right-old, left-old x right-new, and left-new x right-new.
template <class Key, class LeftValue, class RightValue>
class DifferentialJoin {
public:
    using OutValue = std::pair<LeftValue, RightValue>;
    using LeftUpdate = dd::Update<Key, LeftValue>;
    using RightUpdate = dd::Update<Key, RightValue>;
    using OutUpdate = dd::Update<Key, OutValue>;

    std::vector<OutUpdate> AddLeft(const Key& key, const LeftValue& value,
                                   const Timestamp& time, Diff diff) {
        std::vector<OutUpdate> raw;
        if (diff != 0) {
            const typename Trace<Key, RightValue>::ValueMap* right_group =
                right_.Group(key);
            if (right_group != nullptr) {
                for (const auto& right_value : *right_group) {
                    for (const auto& right_time : right_value.second) {
                        raw.push_back(OutUpdate{
                            key, OutValue{value, right_value.first},
                            Join(time, right_time.first),
                            MultiplyDiff(diff, right_time.second)});
                    }
                }
            }
        }
        for (const auto& update : raw) {
            output_.Add(update.key, update.value, update.time, update.diff);
        }
        left_.Add(key, value, time, diff);
        return ConsolidateUpdates(std::move(raw));
    }

    std::vector<OutUpdate> AddRight(const Key& key, const RightValue& value,
                                    const Timestamp& time, Diff diff) {
        std::vector<OutUpdate> raw;
        if (diff != 0) {
            const typename Trace<Key, LeftValue>::ValueMap* left_group =
                left_.Group(key);
            if (left_group != nullptr) {
                for (const auto& left_value : *left_group) {
                    for (const auto& left_time : left_value.second) {
                        raw.push_back(OutUpdate{
                            key, OutValue{left_value.first, value},
                            Join(left_time.first, time),
                            MultiplyDiff(left_time.second, diff)});
                    }
                }
            }
        }
        for (const auto& update : raw) {
            output_.Add(update.key, update.value, update.time, update.diff);
        }
        right_.Add(key, value, time, diff);
        return ConsolidateUpdates(std::move(raw));
    }

    // Left updates are applied first; right updates then see all same-batch
    // left deltas, which is the canonical correction needed to avoid double
    // counting bilateral updates at equal logical times.
    std::vector<OutUpdate> AddBatch(
        const std::vector<LeftUpdate>& left_updates,
        const std::vector<RightUpdate>& right_updates) {
        std::vector<OutUpdate> raw;
        for (const auto& update : left_updates) {
            auto produced =
                AddLeft(update.key, update.value, update.time, update.diff);
            raw.insert(raw.end(), produced.begin(), produced.end());
        }
        for (const auto& update : right_updates) {
            auto produced =
                AddRight(update.key, update.value, update.time, update.diff);
            raw.insert(raw.end(), produced.begin(), produced.end());
        }
        return ConsolidateUpdates(std::move(raw));
    }

    std::size_t AdvanceFrontier(const Frontier& frontier) {
        const std::size_t left_moved = left_.AdvanceFrontier(frontier);
        const std::size_t right_moved = right_.AdvanceFrontier(frontier);
        const std::size_t output_moved = output_.AdvanceFrontier(frontier);
        return left_moved + right_moved + output_moved;
    }

    std::size_t AdvanceFrontier(const Timestamp& time) {
        return AdvanceFrontier(Frontier(std::vector<Timestamp>{time}));
    }

    const Trace<Key, LeftValue>& LeftTrace() const noexcept { return left_; }
    const Trace<Key, RightValue>& RightTrace() const noexcept { return right_; }
    const Trace<Key, OutValue>& OutputTrace() const noexcept { return output_; }

private:
    Trace<Key, LeftValue> left_;
    Trace<Key, RightValue> right_;
    Trace<Key, OutValue> output_;
};

}  // namespace dd
