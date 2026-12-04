#pragma once

#include <map>
#include <utility>
#include <vector>

#include "dd/types.h"

namespace dd {

template <class Key, class Value>
void ZSetAdd(ZSet<Key, Value>& set, const Key& key, const Value& value,
             Diff diff) {
    if (diff == 0) {
        return;
    }
    const auto position = set.find(std::make_pair(key, value));
    const Diff old = position == set.end() ? 0 : position->second;
    const Diff total = AddDiff(old, diff);
    if (total == 0) {
        if (position != set.end()) {
            set.erase(position);
        }
        return;
    }
    if (position == set.end()) {
        set.emplace(std::make_pair(key, value), total);
    } else {
        position->second = total;
    }
}

template <class Key, class Value>
Diff ZSetWeight(const ZSet<Key, Value>& set, const Key& key,
                const Value& value) {
    const auto position = set.find(std::make_pair(key, value));
    return position == set.end() ? 0 : position->second;
}

template <class Key, class Value>
std::vector<Update<Key, Value>> ZSetEntries(const ZSet<Key, Value>& set,
                                            Timestamp time = Timestamp{}) {
    std::vector<Update<Key, Value>> entries;
    entries.reserve(set.size());
    for (const auto& item : set) {
        entries.push_back(
            Update<Key, Value>{item.first.first, item.first.second, time,
                               item.second});
    }
    return entries;
}

template <class Key, class LeftValue, class RightValue>
ZSet<Key, std::pair<LeftValue, RightValue>> ZSetJoin(
    const ZSet<Key, LeftValue>& left, const ZSet<Key, RightValue>& right) {
    ZSet<Key, std::pair<LeftValue, RightValue>> result;
    for (const auto& left_item : left) {
        for (const auto& right_item : right) {
            if (left_item.first.first == right_item.first.first) {
                ZSetAdd(result, left_item.first.first,
                        std::make_pair(left_item.first.second,
                                       right_item.first.second),
                        MultiplyDiff(left_item.second, right_item.second));
            }
        }
    }
    return result;
}

template <class Key, class Value>
ZSet<Key, Value> ZSetDistinct(const ZSet<Key, Value>& input) {
    ZSet<Key, Value> result;
    for (const auto& item : input) {
        if (item.second > 0) {
            ZSetAdd(result, item.first.first, item.first.second, 1);
        }
    }
    return result;
}

}  // namespace dd
