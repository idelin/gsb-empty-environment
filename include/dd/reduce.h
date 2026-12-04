#pragma once

#include <functional>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "dd/diff.h"
#include "dd/trace.h"
#include "dd/types.h"

namespace dd {

// Incremental grouped reduce.  The reducer maps the cumulative per-key input
// Z-set at a logical time to an output Z-set.
//
// On every input change, the affected key's input times, previous output times,
// and the new update time form a base set.  That set is closed under pairwise
// lub.  Corrections are emitted at each resulting interest timestamp in
// topological order, comparing the desired output version with the currently
// stored prefix.  Pairwise lubs are essential: incomparable old timestamps
// would otherwise leave overlaps (for example duplicate distinct values)
// uncorrected.
template <class Key, class Value, class Output>
class DifferentialReduce {
public:
    using State = std::map<Value, Diff>;
    using Desired = std::map<Output, Diff>;
    using Reducer = std::function<Desired(const State&)>;
    using InUpdate = dd::Update<Key, Value>;
    using OutUpdate = dd::Update<Key, Output>;

    explicit DifferentialReduce(Reducer reducer)
        : reducer_(std::move(reducer)) {}

    std::vector<OutUpdate> Add(const Key& key, const Value& value,
                               const Timestamp& time, Diff diff) {
        if (diff == 0) {
            return {};
        }
        input_.Add(key, value, time, diff);

        std::set<Timestamp> interest;
        for (const Timestamp& input_time : input_.KeyTimes(key)) {
            interest.insert(input_time);
        }
        for (const Timestamp& output_time : output_.KeyTimes(key)) {
            interest.insert(output_time);
        }
        interest.insert(time);
        CloseUnderJoin(interest);

        std::vector<OutUpdate> raw;
        for (const Timestamp& candidate : interest) {
            const State state = input_.PrefixByKey(key, candidate);
            Desired desired = reducer_(state);
            for (auto position = desired.begin(); position != desired.end();) {
                if (position->second == 0) {
                    position = desired.erase(position);
                } else {
                    ++position;
                }
            }

            const std::map<Output, Diff> current =
                output_.PrefixByKey(key, candidate);

            for (const auto& desired_item : desired) {
                const auto current_position = current.find(desired_item.first);
                const Diff current_diff =
                    current_position == current.end() ? 0
                                                      : current_position->second;
                const Diff correction =
                    SubDiff(desired_item.second, current_diff);
                if (correction != 0) {
                    output_.Add(key, desired_item.first, candidate, correction);
                    raw.push_back(OutUpdate{key, desired_item.first, candidate,
                                            correction});
                }
            }
            for (const auto& current_item : current) {
                if (desired.find(current_item.first) == desired.end()) {
                    const Diff correction = SubDiff(0, current_item.second);
                    if (correction != 0) {
                        output_.Add(key, current_item.first, candidate,
                                    correction);
                        raw.push_back(OutUpdate{key, current_item.first,
                                                candidate, correction});
                    }
                }
            }
        }
        return ConsolidateUpdates(std::move(raw));
    }

    const Trace<Key, Value>& InputTrace() const noexcept { return input_; }
    const Trace<Key, Output>& OutputTrace() const noexcept { return output_; }

private:
    static void CloseUnderJoin(std::set<Timestamp>& times) {
        bool inserted = true;
        while (inserted) {
            inserted = false;
            std::vector<Timestamp> current(times.begin(), times.end());
            for (std::size_t i = 0; i < current.size(); ++i) {
                for (std::size_t j = i + 1; j < current.size(); ++j) {
                    const Timestamp lub = Join(current[i], current[j]);
                    if (times.insert(lub).second) {
                        inserted = true;
                    }
                }
            }
        }
    }

    Trace<Key, Value> input_;
    Trace<Key, Output> output_;
    Reducer reducer_;
};

template <class Value>
std::map<Value, Diff> DistinctReducer(const std::map<Value, Diff>& state) {
    std::map<Value, Diff> result;
    for (const auto& item : state) {
        if (item.second > 0) {
            result.emplace(item.first, 1);
        }
    }
    return result;
}

template <class Value>
std::map<std::int64_t, Diff> CountReducer(
    const std::map<Value, Diff>& state) {
    Diff count = 0;
    for (const auto& item : state) {
        count = AddDiff(count, item.second);
    }
    std::map<std::int64_t, Diff> result;
    if (count != 0) {
        result.emplace(count, 1);
    }
    return result;
}

}  // namespace dd
