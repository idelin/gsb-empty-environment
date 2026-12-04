#pragma once

#include <cstddef>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "dd/frontier.h"
#include "dd/types.h"
#include "dd/zset.h"

namespace dd {

// Sorted, consolidated trace of (key, value, time, diff) updates.
//
// The nested maps make the canonical (key, value, time) cell unique.  Adding
// to a cell either updates its weight or removes the cell when the sum reaches
// zero.  Prefix queries compute the cumulative Z-set at a logical time.
template <class Key, class Value>
class Trace {
public:
    using Update = dd::Update<Key, Value>;
    using TimeMap = std::map<Timestamp, Diff>;
    using ValueMap = std::map<Value, TimeMap>;
    using KeyMap = std::map<Key, ValueMap>;

    void Add(const Key& key, const Value& value, const Timestamp& time,
             Diff diff) {
        if (diff == 0) {
            return;
        }

        auto key_position = data_.find(key);
        if (key_position == data_.end()) {
            key_position =
                data_.emplace(key, ValueMap{}).first;
        }

        auto value_position = key_position->second.find(value);
        if (value_position == key_position->second.end()) {
            value_position =
                key_position->second.emplace(value, TimeMap{}).first;
        }

        auto time_position = value_position->second.find(time);
        const Diff old = time_position == value_position->second.end()
                             ? 0
                             : time_position->second;
        const Diff total = AddDiff(old, diff);

        if (total == 0) {
            if (time_position != value_position->second.end()) {
                value_position->second.erase(time_position);
            }
            if (value_position->second.empty()) {
                key_position->second.erase(value_position);
            }
            if (key_position->second.empty()) {
                data_.erase(key_position);
            }
            return;
        }

        if (time_position == value_position->second.end()) {
            value_position->second.emplace(time, total);
        } else {
            time_position->second = total;
        }
    }

    bool Empty() const noexcept { return data_.empty(); }

    std::size_t EntryCount() const noexcept {
        std::size_t count = 0;
        for (const auto& key_item : data_) {
            for (const auto& value_item : key_item.second) {
                count += value_item.second.size();
            }
        }
        return count;
    }

    Diff Weight(const Key& key, const Value& value,
                const Timestamp& time) const {
        const auto key_position = data_.find(key);
        if (key_position == data_.end()) {
            return 0;
        }
        const auto value_position = key_position->second.find(value);
        if (value_position == key_position->second.end()) {
            return 0;
        }
        const auto time_position = value_position->second.find(time);
        return time_position == value_position->second.end()
                   ? 0
                   : time_position->second;
    }

    const ValueMap* Group(const Key& key) const {
        const auto position = data_.find(key);
        return position == data_.end() ? nullptr : &position->second;
    }

    std::vector<Update> Entries() const {
        std::vector<Update> result;
        result.reserve(EntryCount());
        for (const auto& key_item : data_) {
            for (const auto& value_item : key_item.second) {
                for (const auto& time_item : value_item.second) {
                    result.push_back(Update{key_item.first, value_item.first,
                                            time_item.first, time_item.second});
                }
            }
        }
        return result;
    }

    std::set<Timestamp> KeyTimes(const Key& key) const {
        std::set<Timestamp> times;
        const auto key_position = data_.find(key);
        if (key_position == data_.end()) {
            return times;
        }
        for (const auto& value_item : key_position->second) {
            for (const auto& time_item : value_item.second) {
                times.insert(time_item.first);
            }
        }
        return times;
    }

    // Cumulative Z-set of one key at time.
    std::map<Value, Diff> PrefixByKey(const Key& key,
                                      const Timestamp& time) const {
        std::map<Value, Diff> result;
        const auto key_position = data_.find(key);
        if (key_position == data_.end()) {
            return result;
        }
        for (const auto& value_item : key_position->second) {
            for (const auto& time_item : value_item.second) {
                if (PartialLessEqual(time_item.first, time)) {
                    auto position = result.find(value_item.first);
                    const Diff old = position == result.end() ? 0
                                                              : position->second;
                    const Diff total =
                        AddDiff(old, time_item.second);
                    if (total == 0) {
                        if (position != result.end()) {
                            result.erase(position);
                        }
                    } else if (position == result.end()) {
                        result.emplace(value_item.first, total);
                    } else {
                        position->second = total;
                    }
                }
            }
        }
        return result;
    }

    // Cumulative Z-set over all keys at time.
    ZSet<Key, Value> Prefix(const Timestamp& time) const {
        ZSet<Key, Value> result;
        for (const auto& key_item : data_) {
            for (const auto& value_item : key_item.second) {
                for (const auto& time_item : value_item.second) {
                    if (PartialLessEqual(time_item.first, time)) {
                        ZSetAdd(result, key_item.first, value_item.first,
                                time_item.second);
                    }
                }
            }
        }
        return result;
    }

    ZSet<Key, Value> Query(const Timestamp& time) const {
        return Prefix(time);
    }

    // Compact historical times to the frontier's component-wise minimum.
    //
    // For a frontier F and anchor a = meet(F), every old time t is moved to
    // t join a.  Since a <= f for every f in F, this mapping is below every
    // query time that is in advance of F, so all such prefix queries are
    // preserved exactly.  Cells that collapse onto (key, value, time) are
    // consolidated; zero cells disappear.
    std::size_t AdvanceFrontier(const Frontier& frontier) {
        frontier_ = frontier;
        if (frontier.Empty()) {
            return 0;
        }
        const Timestamp anchor = frontier.Minimum();

        Trace compacted;
        std::size_t moved = 0;
        for (const auto& key_item : data_) {
            for (const auto& value_item : key_item.second) {
                for (const auto& time_item : value_item.second) {
                    const Timestamp new_time = Join(time_item.first, anchor);
                    if (!(new_time == time_item.first)) {
                        ++moved;
                    }
                    compacted.Add(key_item.first, value_item.first, new_time,
                                  time_item.second);
                }
            }
        }
        data_.swap(compacted.data_);
        return moved;
    }

    std::size_t AdvanceFrontier(const Timestamp& time) {
        return AdvanceFrontier(Frontier(std::vector<Timestamp>{time}));
    }

    const Frontier& CurrentFrontier() const noexcept { return frontier_; }

private:
    KeyMap data_;
    Frontier frontier_;
};

template <class Key, class Value>
std::vector<Update<Key, Value>> ConsolidateUpdates(
    std::vector<Update<Key, Value>> updates) {
    Trace<Key, Value> trace;
    for (const auto& update : updates) {
        trace.Add(update.key, update.value, update.time, update.diff);
    }
    return trace.Entries();
}

}  // namespace dd
