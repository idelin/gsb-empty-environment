#pragma once

#include "gist/gist_core.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace gist {

struct Interval {
  std::int64_t low = 0;
  std::int64_t high = 0;

  bool operator==(const Interval& other) const {
    return low == other.low && high == other.high;
  }

  bool operator!=(const Interval& other) const {
    return !(*this == other);
  }

  bool operator<(const Interval& other) const {
    if (low != other.low) return low < other.low;
    return high < other.high;
  }

  static Interval point(std::int64_t value) {
    return {value, value + 1};
  }

  std::int64_t length() const {
    return high - low;
  }
};

enum class IntervalOperator : std::uint8_t {
  Overlap = 0,
  Contains = 1,
  ContainedBy = 2,
  LeftOf = 3,
  Knn = 4
};

struct IntervalQuery {
  IntervalOperator op = IntervalOperator::Overlap;
  Interval range{};

  static IntervalQuery overlap(Interval value) {
    return {IntervalOperator::Overlap, value};
  }

  static IntervalQuery contains(Interval value) {
    return {IntervalOperator::Contains, value};
  }

  static IntervalQuery contained_by(Interval value) {
    return {IntervalOperator::ContainedBy, value};
  }

  static IntervalQuery left_of(Interval value) {
    return {IntervalOperator::LeftOf, value};
  }

  static IntervalQuery nearest(Interval target) {
    return {IntervalOperator::Knn, target};
  }

  static IntervalQuery key_lookup(const Interval& key) {
    return {IntervalOperator::Contains, key};
  }
};

struct IntervalPenaltyDetail {
  std::int64_t expansion = 0;
  std::int64_t resulting_length = 0;
};

class IntervalOpClass {
 public:
  using Key = Interval;
  using Predicate = Interval;
  using Query = IntervalQuery;
  using PenaltyValue = std::int64_t;
  using DistanceValue = std::int64_t;

  static Interval Compress(const Interval& key) {
    return key;
  }

  static Interval Decompress(const Interval& predicate) {
    return predicate;
  }

  static bool Consistent(const Interval& entry_predicate,
                         const IntervalQuery& query,
                         SearchStrategy strategy) {
    if (strategy == SearchStrategy::Knn || query.op == IntervalOperator::Knn) {
      return true;
    }
    if (strategy == SearchStrategy::LeafFilter) {
      return ExactConsistent(entry_predicate, query);
    }
    return BoundConsistent(entry_predicate, query);
  }

  static bool ExactConsistent(const Interval& entry_predicate,
                              const IntervalQuery& query) {

    const Interval& q = query.range;
    switch (query.op) {
      case IntervalOperator::Overlap:
        return std::max(entry_predicate.low, q.low) <
               std::min(entry_predicate.high, q.high);
      case IntervalOperator::Contains:
        return entry_predicate.low <= q.low && q.high <= entry_predicate.high;
      case IntervalOperator::ContainedBy:
        return q.low <= entry_predicate.low &&
               entry_predicate.high <= q.high;
      case IntervalOperator::LeftOf:
        return entry_predicate.high <= q.low;
      case IntervalOperator::Knn:
        return true;
    }
    return false;
  }

  static bool BoundConsistent(const Interval& entry_predicate,
                              const IntervalQuery& query) {
    const Interval& q = query.range;
    switch (query.op) {
      case IntervalOperator::Overlap:
        return std::max(entry_predicate.low, q.low) <
               std::min(entry_predicate.high, q.high);
      case IntervalOperator::Contains:
        return entry_predicate.low <= q.low && q.high <= entry_predicate.high;
      case IntervalOperator::ContainedBy:
        return std::max(entry_predicate.low, q.low) <
               std::min(entry_predicate.high, q.high);
      case IntervalOperator::LeftOf:
        return entry_predicate.low < q.low;
      case IntervalOperator::Knn:
        return true;
    }
    return false;
  }

  static bool ContainsKey(const Interval& predicate, const Interval& key) {
    return predicate.low <= key.low && key.high <= predicate.high;
  }

  static Interval Union(const std::vector<Interval>& predicates) {
    Interval result{};
    bool first = true;
    for (const Interval& predicate : predicates) {
      if (first) {
        result = predicate;
        first = false;
      } else {
        result.low = std::min(result.low, predicate.low);
        result.high = std::max(result.high, predicate.high);
      }
    }
    return result;
  }

  static Interval UnionTwo(const Interval& left, const Interval& right) {
    return {std::min(left.low, right.low), std::max(left.high, right.high)};
  }

  static IntervalPenaltyDetail PenaltyDetail(const Interval& existing,
                                             const Interval& added) {
    const Interval joined = UnionTwo(existing, added);
    return {joined.length() - existing.length(), joined.length()};
  }

  static PenaltyValue Penalty(const Interval& existing,
                              const Interval& added) {
    return PenaltyDetail(existing, added).expansion;
  }

  static DistanceValue Distance(const Interval& entry_predicate,
                               const IntervalQuery& query) {
    return IntervalDistance(entry_predicate, query.range);
  }

  static DistanceValue IntervalDistance(const Interval& left,
                                        const Interval& right) {
    if (std::max(left.low, right.low) < std::min(left.high, right.high)) {
      return 0;
    }
    if (left.high <= right.low) {
      return right.low - left.high + 1;
    }
    return left.low - right.high + 1;
  }

  static SplitPlan<Interval> PickSplit(
      const std::vector<Entry<Interval, Interval>>& entries) {
    const std::size_t count = entries.size();
    std::vector<std::size_t> order(count);
    for (std::size_t i = 0; i < count; ++i) order[i] = i;

    std::sort(order.begin(), order.end(), [&](std::size_t lhs, std::size_t rhs) {
      const Interval& a = entries[lhs].predicate;
      const Interval& b = entries[rhs].predicate;
      if (a.low != b.low) return a.low < b.low;
      if (a.high != b.high) return a.high < b.high;
      return lhs < rhs;
    });

    const std::size_t left_count = count / 2;
    SplitPlan<Interval> plan;
    plan.left_indices.reserve(left_count);
    plan.right_indices.reserve(count - left_count);

    std::vector<Interval> left_predicates;
    std::vector<Interval> right_predicates;
    left_predicates.reserve(left_count);
    right_predicates.reserve(count - left_count);

    for (std::size_t position = 0; position < count; ++position) {
      const std::size_t index = order[position];
      if (position < left_count) {
        plan.left_indices.push_back(index);
        left_predicates.push_back(entries[index].predicate);
      } else {
        plan.right_indices.push_back(index);
        right_predicates.push_back(entries[index].predicate);
      }
    }

    plan.left_predicate = Union(left_predicates);
    plan.right_predicate = Union(right_predicates);
    return plan;
  }
};

}  // namespace gist
