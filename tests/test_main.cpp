#include "dd/dd.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

int failures = 0;
int checks = 0;

void Expect(bool condition, const std::string& message) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

template <class Map>
void ExpectMapEqual(const Map& actual, const Map& expected,
                    const std::string& message) {
    Expect(actual == expected, message);
    if (actual != expected) {
        std::cerr << "  actual size=" << actual.size()
                  << " expected size=" << expected.size() << '\n';
    }
}

std::uint64_t RandomTime(std::mt19937& rng, std::uint64_t maximum) {
    std::uniform_int_distribution<std::uint64_t> distribution(0, maximum);
    return distribution(rng);
}

int RandomInt(std::mt19937& rng, int minimum, int maximum) {
    std::uniform_int_distribution<int> distribution(minimum, maximum);
    return distribution(rng);
}

template <class Key, class Value>
struct Record {
    Key key;
    Value value;
    dd::Timestamp time;
    dd::Diff diff;
};

template <class Key, class Value>
using RecordZSet = std::map<std::pair<Key, Value>, dd::Diff>;

template <class Key, class Value>
RecordZSet<Key, Value> RecordsPrefix(
    const std::vector<Record<Key, Value>>& records,
    const dd::Timestamp& time) {
    RecordZSet<Key, Value> result;
    for (const auto& record : records) {
        if (dd::PartialLessEqual(record.time, time)) {
            dd::ZSetAdd(result, record.key, record.value, record.diff);
        }
    }
    return result;
}

template <class Key, class LeftValue, class RightValue>
dd::ZSet<Key, std::pair<LeftValue, RightValue>> BatchJoin(
    const std::vector<Record<Key, LeftValue>>& left,
    const std::vector<Record<Key, RightValue>>& right,
    const dd::Timestamp& time) {
    dd::ZSet<Key, std::pair<LeftValue, RightValue>> result;
    const RecordZSet<Key, LeftValue> left_prefix =
        RecordsPrefix(left, time);
    const RecordZSet<Key, RightValue> right_prefix =
        RecordsPrefix(right, time);
    for (const auto& left_item : left_prefix) {
        for (const auto& right_item : right_prefix) {
            if (left_item.first.first == right_item.first.first) {
                dd::ZSetAdd(result, left_item.first.first,
                            std::make_pair(left_item.first.second,
                                           right_item.first.second),
                            dd::MultiplyDiff(left_item.second,
                                             right_item.second));
            }
        }
    }
    return result;
}

dd::Timestamp Time(std::uint64_t epoch, std::uint64_t iter) {
    return dd::Timestamp{epoch, iter};
}

void TestZSetConsolidation() {
    dd::Trace<int, int> trace;
    trace.Add(1, 10, Time(0, 0), 2);
    trace.Add(1, 10, Time(0, 0), 3);
    Expect(trace.EntryCount() == 1, "same cell consolidates");
    Expect(trace.Weight(1, 10, Time(0, 0)) == 5, "consolidated weight");

    trace.Add(1, 10, Time(0, 0), -5);
    Expect(trace.EntryCount() == 0, "zero weight is removed");
    Expect(trace.Weight(1, 10, Time(0, 0)) == 0, "zero cell weight");

    trace.Add(1, 10, Time(1, 2), 4);
    trace.Add(1, 10, Time(1, 2), -1);
    Expect(trace.Weight(1, 10, Time(1, 2)) == 3, "merge keeps residual");

    trace.Add(2, 11, Time(0, 0), 1);
    const auto entries = trace.Entries();
    Expect(entries.size() == 2, "entry list size");
    Expect(entries[0].key == 1 && entries[0].value == 10,
           "entries are sorted");
}

void TestFrontierAntichainAndCompaction() {
    dd::Frontier frontier;
    frontier.Insert(Time(2, 5));
    frontier.Insert(Time(5, 2));
    frontier.Insert(Time(8, 8));
    Expect(frontier.Elements().size() == 2, "dominated frontier removed");
    Expect(frontier.Contains(Time(2, 5)), "frontier element present");
    Expect(frontier.Contains(Time(5, 2)), "incomparable frontier preserved");
    Expect(!frontier.Contains(Time(8, 8)), "dominated insertion ignored");
    const dd::Timestamp minimum = frontier.Minimum();
    Expect(minimum == Time(2, 2), "frontier minimum is meet");
    Expect(frontier.InAdvance(Time(2, 5)), "frontier time in advance");
    Expect(!frontier.InAdvance(Time(1, 1)), "below frontier not in advance");

    std::mt19937 rng(123456u);
    std::vector<Record<int, int>> records;
    dd::Trace<int, int> trace;
    for (int i = 0; i < 120; ++i) {
        const int key = RandomInt(rng, 0, 3);
        const int value = RandomInt(rng, 0, 2);
        const dd::Timestamp time =
            Time(RandomTime(rng, 7), RandomTime(rng, 7));
        const dd::Diff diff = RandomInt(rng, 0, 1) == 0 ? -1 : 1;
        records.push_back(Record<int, int>{key, value, time, diff});
        trace.Add(key, value, time, diff);
    }

    dd::Frontier first;
    first.Insert(Time(2, 5));
    first.Insert(Time(5, 2));
    trace.AdvanceFrontier(first);

    for (std::uint64_t epoch = 0; epoch <= 8; ++epoch) {
        for (std::uint64_t iter = 0; iter <= 8; ++iter) {
            const dd::Timestamp query = Time(epoch, iter);
            if (!first.InAdvance(query)) {
                continue;
            }
            ExpectMapEqual(trace.Prefix(query),
                           RecordsPrefix(records, query),
                           "compaction preserves in-advance prefix");
        }
    }
    for (const auto& entry : trace.Entries()) {
        Expect(dd::PartialLessEqual(first.Minimum(), entry.time) ||
                   first.InAdvance(entry.time),
               "compacted time advanced to frontier minimum");
    }

    dd::Frontier second;
    second.Insert(Time(4, 6));
    second.Insert(Time(6, 4));
    trace.AdvanceFrontier(second);
    for (std::uint64_t epoch = 0; epoch <= 8; ++epoch) {
        for (std::uint64_t iter = 0; iter <= 8; ++iter) {
            const dd::Timestamp query = Time(epoch, iter);
            if (!second.InAdvance(query)) {
                continue;
            }
            ExpectMapEqual(trace.Prefix(query),
                           RecordsPrefix(records, query),
                           "repeated compaction preserves prefix");
        }
    }

    for (int i = 0; i < 20; ++i) {
        const int key = RandomInt(rng, 0, 3);
        const int value = RandomInt(rng, 0, 2);
        const dd::Timestamp time =
            Time(6 + RandomTime(rng, 3), 6 + RandomTime(rng, 3));
        const dd::Diff diff = RandomInt(rng, 0, 1) == 0 ? -1 : 1;
        records.push_back(Record<int, int>{key, value, time, diff});
        trace.Add(key, value, time, diff);
    }
    for (std::uint64_t epoch = 0; epoch <= 10; ++epoch) {
        for (std::uint64_t iter = 0; iter <= 10; ++iter) {
            const dd::Timestamp query = Time(epoch, iter);
            if (!second.InAdvance(query)) {
                continue;
            }
            ExpectMapEqual(trace.Prefix(query),
                           RecordsPrefix(records, query),
                           "post-compaction inserts preserve prefix");
        }
    }
}

void TestJoinBilateralAndOutOfOrder() {
    std::mt19937 rng(98765u);
    dd::DifferentialJoin<int, int, int> join;
    std::vector<Record<int, int>> left_records;
    std::vector<Record<int, int>> right_records;

    for (int batch = 0; batch < 60; ++batch) {
        std::vector<dd::DifferentialJoin<int, int, int>::LeftUpdate> left_updates;
        std::vector<dd::DifferentialJoin<int, int, int>::RightUpdate>
            right_updates;
        const int left_count = RandomInt(rng, 0, 3);
        const int right_count = RandomInt(rng, 0, 3);
        for (int i = 0; i < left_count; ++i) {
            const int key = RandomInt(rng, 0, 2);
            const int value = RandomInt(rng, 0, 3);
            const dd::Timestamp time =
                Time(RandomTime(rng, 4), RandomTime(rng, 4));
            const dd::Diff diff = RandomInt(rng, 0, 1) == 0 ? -1 : 1;
            left_updates.push_back(
                dd::Update<int, int>{key, value, time, diff});
            left_records.push_back(Record<int, int>{key, value, time, diff});
        }
        for (int i = 0; i < right_count; ++i) {
            const int key = RandomInt(rng, 0, 2);
            const int value = RandomInt(rng, 0, 3);
            const dd::Timestamp time =
                Time(RandomTime(rng, 4), RandomTime(rng, 4));
            const dd::Diff diff = RandomInt(rng, 0, 1) == 0 ? -1 : 1;
            right_updates.push_back(
                dd::Update<int, int>{key, value, time, diff});
            right_records.push_back(Record<int, int>{key, value, time, diff});
        }
        join.AddBatch(left_updates, right_updates);

        for (std::uint64_t epoch = 0; epoch <= 5; ++epoch) {
            for (std::uint64_t iter = 0; iter <= 5; ++iter) {
                const dd::Timestamp query = Time(epoch, iter);
                ExpectMapEqual(join.OutputTrace().Prefix(query),
                               BatchJoin(left_records, right_records, query),
                               "join matches batch oracle");
            }
        }
    }
}

void TestJoinSameTimeCorrection() {
    dd::DifferentialJoin<int, int, int> join;
    std::vector<Record<int, int>> left_records;
    std::vector<Record<int, int>> right_records;
    const dd::Timestamp time = Time(3, 4);

    join.AddRight(1, 20, time, 1);
    right_records.push_back(Record<int, int>{1, 20, time, 1});
    join.AddBatch({dd::Update<int, int>{1, 10, time, 1}},
                  {dd::Update<int, int>{1, 20, time, -1}});
    left_records.push_back(Record<int, int>{1, 10, time, 1});
    right_records.push_back(Record<int, int>{1, 20, time, -1});

    const auto query = Time(3, 4);
    ExpectMapEqual(join.OutputTrace().Prefix(query),
                   BatchJoin(left_records, right_records, query),
                   "same-time bilateral update counted exactly once");

    join.AddBatch({dd::Update<int, int>{1, 11, time, 1}},
                  {dd::Update<int, int>{1, 20, time, 1}});
    left_records.push_back(Record<int, int>{1, 11, time, 1});
    right_records.push_back(Record<int, int>{1, 20, time, 1});
    ExpectMapEqual(join.OutputTrace().Prefix(query),
                   BatchJoin(left_records, right_records, query),
                   "same-time add/add correction");

    join.AdvanceFrontier(dd::Frontier({Time(3, 4)}));
    ExpectMapEqual(join.OutputTrace().Prefix(query),
                   BatchJoin(left_records, right_records, query),
                   "join output compaction preserves query");
}

void TestJoinLubTimestamp() {
    dd::DifferentialJoin<int, int, int> join;
    std::vector<Record<int, int>> left_records;
    std::vector<Record<int, int>> right_records;
    const dd::Diff left_diff = 2;
    const dd::Diff right_diff = -3;
    join.AddLeft(1, 10, Time(3, 0), left_diff);
    left_records.push_back(Record<int, int>{1, 10, Time(3, 0), left_diff});
    join.AddRight(1, 20, Time(0, 4), right_diff);
    right_records.push_back(Record<int, int>{1, 20, Time(0, 4), right_diff});

    const dd::Timestamp below = Time(3, 3);
    Expect(join.OutputTrace().Prefix(below).empty(),
           "join waits for the least upper bound");
    const dd::Timestamp at_lub = Time(3, 4);
    dd::ZSet<int, std::pair<int, int>> expected;
    dd::ZSetAdd(expected, 1, std::make_pair(10, 20),
                dd::MultiplyDiff(left_diff, right_diff));
    ExpectMapEqual(join.OutputTrace().Prefix(at_lub), expected,
                   "join output time is lub");
}

void TestReduceDistinctAndLubInterest() {
    dd::DifferentialReduce<int, int, int> reduce(
        [](const std::map<int, dd::Diff>& state) {
            return dd::DistinctReducer(state);
        });
    std::vector<Record<int, int>> records;
    std::mt19937 rng(24680u);

    for (int i = 0; i < 80; ++i) {
        const int key = RandomInt(rng, 0, 2);
        const int value = RandomInt(rng, 0, 3);
        const dd::Timestamp time =
            Time(RandomTime(rng, 4), RandomTime(rng, 4));
        const dd::Diff diff = RandomInt(rng, 0, 1) == 0 ? -1 : 1;
        reduce.Add(key, value, time, diff);
        records.push_back(Record<int, int>{key, value, time, diff});

        for (std::uint64_t epoch = 0; epoch <= 5; ++epoch) {
            for (std::uint64_t iter = 0; iter <= 5; ++iter) {
                const dd::Timestamp query = Time(epoch, iter);
                dd::ZSet<int, int> expected;
                const RecordZSet<int, int> state =
                    RecordsPrefix(records, query);
                for (const auto& item : state) {
                    if (item.second > 0) {
                        dd::ZSetAdd(expected, item.first.first,
                                    item.first.second, 1);
                    }
                }
                ExpectMapEqual(reduce.OutputTrace().Prefix(query), expected,
                               "distinct reduce matches batch state");
            }
        }
    }

    dd::DifferentialReduce<int, int, dd::Diff> count_reduce(
        [](const std::map<int, dd::Diff>& state) {
            return dd::CountReducer(state);
        });
    std::vector<Record<int, int>> count_records;
    for (int i = 0; i < 40; ++i) {
        const int key = RandomInt(rng, 0, 1);
        const int value = RandomInt(rng, 0, 2);
        const dd::Timestamp time =
            Time(RandomTime(rng, 3), RandomTime(rng, 3));
        const dd::Diff diff = RandomInt(rng, 0, 1) == 0 ? -1 : 1;
        count_reduce.Add(key, value, time, diff);
        count_records.push_back(Record<int, int>{key, value, time, diff});
    }
    for (std::uint64_t epoch = 0; epoch <= 4; ++epoch) {
        for (std::uint64_t iter = 0; iter <= 4; ++iter) {
            const dd::Timestamp query = Time(epoch, iter);
            dd::ZSet<int, dd::Diff> expected;
            dd::ZSet<int, int> partial;
            for (const auto& record : count_records) {
                if (dd::PartialLessEqual(record.time, query)) {
                    dd::ZSetAdd(partial, record.key, record.value,
                                record.diff);
                }
            }
            std::map<int, dd::Diff> totals;
            for (const auto& item : partial) {
                const auto position = totals.find(item.first.first);
                const dd::Diff old =
                    position == totals.end() ? 0 : position->second;
                totals[item.first.first] = dd::AddDiff(old, item.second);
            }
            for (const auto& item : totals) {
                if (item.second != 0) {
                    dd::ZSetAdd(expected, item.first, item.second, 1);
                }
            }
            ExpectMapEqual(count_reduce.OutputTrace().Prefix(query), expected,
                           "count reduce matches batch state");
        }
    }

    dd::DifferentialReduce<int, int, int> lub_reduce(
        [](const std::map<int, dd::Diff>& state) {
            return dd::DistinctReducer(state);
        });
    lub_reduce.Add(1, 7, Time(1, 0), 1);
    lub_reduce.Add(1, 7, Time(0, 1), 1);
    ExpectMapEqual(lub_reduce.OutputTrace().Prefix(Time(1, 0)),
                   dd::ZSet<int, int>({{std::make_pair(1, 7), 1}}),
                   "distinct before second timestamp");
    ExpectMapEqual(lub_reduce.OutputTrace().Prefix(Time(1, 1)),
                   dd::ZSet<int, int>({{std::make_pair(1, 7), 1}}),
                   "distinct after lub deduplicates");

    dd::DifferentialReduce<int, int, int> triple_reduce(
        [](const std::map<int, dd::Diff>& state) {
            return dd::DistinctReducer(state);
        });
    triple_reduce.Add(2, 9, Time(0, 0), 1);
    triple_reduce.Add(2, 9, Time(1, 0), 1);
    triple_reduce.Add(2, 9, Time(0, 1), 1);
    triple_reduce.Add(2, 9, Time(1, 1), 1);
    ExpectMapEqual(triple_reduce.OutputTrace().Prefix(Time(1, 1)),
                   dd::ZSet<int, int>({{std::make_pair(2, 9), 1}}),
                   "triple overlap and join closure");

    dd::DifferentialReduce<int, int, int> cancel_reduce(
        [](const std::map<int, dd::Diff>& state) {
            return dd::DistinctReducer(state);
        });
    cancel_reduce.Add(3, 4, Time(2, 2), 1);
    ExpectMapEqual(cancel_reduce.OutputTrace().Prefix(Time(4, 4)),
                   dd::ZSet<int, int>({{std::make_pair(3, 4), 1}}),
                   "reduce inserted value");
    cancel_reduce.Add(3, 4, Time(2, 2), -1);
    Expect(cancel_reduce.OutputTrace().Prefix(Time(4, 4)).empty(),
           "reduce retracts after exact cancellation");
}

std::set<int> BatchReachable(
    const std::set<int>& roots,
    const std::map<std::pair<int, int>, dd::Diff>& edges) {
    std::map<int, std::set<int>> adjacency;
    for (const auto& edge : edges) {
        if (edge.second > 0) {
            adjacency[edge.first.first].insert(edge.first.second);
        }
    }
    std::set<int> reached = roots;
    std::set<int> frontier = roots;
    while (!frontier.empty()) {
        std::set<int> next;
        for (const int node : frontier) {
            const auto position = adjacency.find(node);
            if (position == adjacency.end()) {
                continue;
            }
            for (const int successor : position->second) {
                if (reached.find(successor) == reached.end()) {
                    next.insert(successor);
                }
            }
        }
        for (const int node : next) {
            reached.insert(node);
        }
        frontier = std::move(next);
    }
    return reached;
}

void TestReachabilityDynamicCyclicGraph() {
    dd::ReachabilityEngine engine({0});
    std::map<std::pair<int, int>, dd::Diff> edges;
    std::mt19937 rng(13579u);

    for (std::uint64_t epoch = 1; epoch <= 20; ++epoch) {
        std::vector<dd::EdgeDelta> deltas;
        const int count = RandomInt(rng, 1, 3);
        for (int i = 0; i < count; ++i) {
            int from = RandomInt(rng, 0, 5);
            int to = RandomInt(rng, 0, 5);
            if (epoch == 1 && i == 0) {
                from = 0;
                to = 1;
            }
            if (epoch == 1 && i == 1) {
                from = 1;
                to = 2;
            }
            if (epoch == 1 && i == 2) {
                from = 2;
                to = 0;
            }
            const auto key = std::make_pair(from, to);
            const auto position = edges.find(key);
            const dd::Diff current =
                position == edges.end() ? 0 : position->second;
            dd::Diff delta = 1;
            if (current > 0 && RandomInt(rng, 0, 1) == 0) {
                delta = -1;
            }
            dd::ZSetAdd(edges, from, to, delta);
            deltas.push_back(dd::EdgeDelta{from, to, delta});
        }
        engine.ApplyEdgeBatch(epoch, deltas);

        const std::set<int> expected = BatchReachable({0}, edges);
        Expect(engine.CurrentReachable() == expected,
               "incremental reachable equals batch BFS");
        Expect(engine.ReachableAt(epoch, dd::ReachabilityEngine::StableIter()) ==
                   expected,
               "reachability trace final query equals batch BFS");
    }

    dd::ReachabilityEngine layered({0});
    layered.ApplyEdgeBatch(
        7, {dd::EdgeDelta{0, 1, 1}, dd::EdgeDelta{1, 2, 1},
            dd::EdgeDelta{2, 3, 1}});
    Expect(layered.ReachableAt(7, 0) == std::set<int>({0}),
           "iteration zero contains roots");
    Expect(layered.ReachableAt(7, 1) == std::set<int>({0, 1}),
           "iteration one contains first layer");
    Expect(layered.ReachableAt(7, 2) == std::set<int>({0, 1, 2}),
           "iteration two contains second layer");
    Expect(layered.ReachableAt(7, 3) == std::set<int>({0, 1, 2, 3}),
           "iteration three contains final layer");
    layered.ApplyEdgeBatch(8, {dd::EdgeDelta{1, 2, -1}});
    Expect(layered.CurrentReachable() == std::set<int>({0, 1}),
           "edge deletion retracts downstream reachability");
    Expect(layered.ReachableAt(8, dd::ReachabilityEngine::StableIter()) ==
               std::set<int>({0, 1}),
           "deletion correction visible at stable iteration");
}

void TestJoinCompactionBatchEquivalence() {
    std::mt19937 rng(424242u);
    dd::DifferentialJoin<int, int, int> join;
    std::vector<Record<int, int>> left_records;
    std::vector<Record<int, int>> right_records;

    for (int i = 0; i < 50; ++i) {
        const int key = RandomInt(rng, 0, 2);
        const dd::Timestamp time =
            Time(RandomTime(rng, 4), RandomTime(rng, 4));
        const dd::Diff diff = RandomInt(rng, 0, 1) == 0 ? -1 : 1;
        if (i % 2 == 0) {
            const int value = RandomInt(rng, 0, 2);
            join.AddLeft(key, value, time, diff);
            left_records.push_back(Record<int, int>{key, value, time, diff});
        } else {
            const int value = RandomInt(rng, 0, 2);
            join.AddRight(key, value, time, diff);
            right_records.push_back(Record<int, int>{key, value, time, diff});
        }
    }

    join.AdvanceFrontier(dd::Frontier({Time(3, 3)}));
    for (std::uint64_t epoch = 3; epoch <= 5; ++epoch) {
        for (std::uint64_t iter = 3; iter <= 5; ++iter) {
            const dd::Timestamp query = Time(epoch, iter);
            ExpectMapEqual(join.OutputTrace().Prefix(query),
                           BatchJoin(left_records, right_records, query),
                           "join compaction preserves in-advance query");
        }
    }

    join.AddLeft(1, 5, Time(4, 4), 1);
    left_records.push_back(Record<int, int>{1, 5, Time(4, 4), 1});
    join.AddRight(1, 6, Time(5, 5), 1);
    right_records.push_back(Record<int, int>{1, 6, Time(5, 5), 1});
    for (std::uint64_t epoch = 3; epoch <= 6; ++epoch) {
        for (std::uint64_t iter = 3; iter <= 6; ++iter) {
            const dd::Timestamp query = Time(epoch, iter);
            ExpectMapEqual(join.OutputTrace().Prefix(query),
                           BatchJoin(left_records, right_records, query),
                           "post-compaction join matches batch oracle");
        }
    }
}

}  // namespace

int main() {
    try {
        TestZSetConsolidation();
        TestFrontierAntichainAndCompaction();
        TestJoinBilateralAndOutOfOrder();
        TestJoinSameTimeCorrection();
        TestJoinLubTimestamp();
        TestReduceDistinctAndLubInterest();
        TestReachabilityDynamicCyclicGraph();
        TestJoinCompactionBatchEquivalence();
    } catch (const std::exception& error) {
        std::cerr << "EXCEPTION: " << error.what() << '\n';
        return 2;
    }

    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
