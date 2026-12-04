#pragma once

#include "gist/gist_core.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gist {

template <std::size_t Bits>
struct FixedBitmap {
  static constexpr std::size_t kBits = Bits;
  static constexpr std::size_t kWords = (Bits + 63U) / 64U;

  std::array<std::uint64_t, kWords> words{};

  bool operator==(const FixedBitmap& other) const {
    return words == other.words;
  }

  bool operator!=(const FixedBitmap& other) const {
    return !(*this == other);
  }

  bool operator<(const FixedBitmap& other) const {
    for (std::size_t word = 0; word < kWords; ++word) {
      const std::size_t reverse_index = kWords - 1 - word;
      if (words[reverse_index] != other.words[reverse_index]) {
        return words[reverse_index] < other.words[reverse_index];
      }
    }
    return false;
  }

  FixedBitmap operator|(const FixedBitmap& other) const {
    FixedBitmap result;
    for (std::size_t i = 0; i < kWords; ++i) {
      result.words[i] = words[i] | other.words[i];
    }
    return result;
  }

  FixedBitmap operator&(const FixedBitmap& other) const {
    FixedBitmap result;
    for (std::size_t i = 0; i < kWords; ++i) {
      result.words[i] = words[i] & other.words[i];
    }
    return result;
  }

  bool any() const {
    for (std::uint64_t word : words) {
      if (word != 0) return true;
    }
    return false;
  }

  bool covers(const FixedBitmap& required) const {
    return (*this & required) == required;
  }

  int popcount() const {
    int total = 0;
    for (std::uint64_t word : words) {
      total += __builtin_popcountll(static_cast<unsigned long long>(word));
    }
    return total;
  }

  int hamming_distance(const FixedBitmap& other) const {
    int total = 0;
    for (std::size_t i = 0; i < kWords; ++i) {
      const std::uint64_t difference = words[i] ^ other.words[i];
      total += __builtin_popcountll(
          static_cast<unsigned long long>(difference));
    }
    return total;
  }

  int missing_bits(const FixedBitmap& required) const {
    int total = 0;
    for (std::size_t i = 0; i < kWords; ++i) {
      const std::uint64_t missing = required.words[i] & ~words[i];
      total += __builtin_popcountll(static_cast<unsigned long long>(missing));
    }
    return total;
  }
};

enum class RdQueryKind : std::uint8_t {
  Superset = 0,
  Intersects = 1,
  Knn = 2
};

template <std::size_t Bits>
struct RdQuery {
  RdQueryKind kind = RdQueryKind::Superset;
  FixedBitmap<Bits> signature{};

  static RdQuery superset(FixedBitmap<Bits> value) {
    return {RdQueryKind::Superset, value};
  }

  static RdQuery intersects(FixedBitmap<Bits> value) {
    return {RdQueryKind::Intersects, value};
  }

  static RdQuery nearest(FixedBitmap<Bits> target) {
    return {RdQueryKind::Knn, target};
  }

  static RdQuery key_lookup(const FixedBitmap<Bits>& key) {
    return {RdQueryKind::Superset, key};
  }
};

template <std::size_t Bits = 128>
class RdTreeOpClass {
 public:
  using Key = FixedBitmap<Bits>;
  using Predicate = FixedBitmap<Bits>;
  using Query = RdQuery<Bits>;
  using PenaltyValue = std::int64_t;
  using DistanceValue = std::int64_t;

  static Predicate Compress(const Key& key) {
    return key;
  }

  static Key Decompress(const Predicate& predicate) {
    return predicate;
  }

  static bool Consistent(const Predicate& entry_predicate,
                         const Query& query,
                         SearchStrategy strategy) {
    if (strategy == SearchStrategy::Knn ||
        query.kind == RdQueryKind::Knn) {
      return true;
    }
    if (query.kind == RdQueryKind::Superset) {
      return entry_predicate.covers(query.signature);
    }
    if (query.kind == RdQueryKind::Intersects) {
      return (entry_predicate & query.signature).any();
    }
    return false;
  }

  static bool ContainsKey(const Predicate& predicate, const Key& key) {
    return predicate.covers(key);
  }

  static Predicate Union(const std::vector<Predicate>& predicates) {
    Predicate result{};
    for (const Predicate& predicate : predicates) {
      result = result | predicate;
    }
    return result;
  }

  static PenaltyValue Penalty(const Predicate& existing,
                              const Predicate& added) {
    const Predicate joined = existing | added;
    return static_cast<PenaltyValue>(joined.hamming_distance(existing));
  }

  static DistanceValue Distance(const Predicate& entry_predicate,
                                const Query& query) {
    return static_cast<DistanceValue>(
        entry_predicate.missing_bits(query.signature));
  }

  static SplitPlan<Predicate> PickSplit(
      const std::vector<Entry<Key, Predicate>>& entries) {
    const std::size_t count = entries.size();
    SplitPlan<Predicate> plan;
    if (count == 0) return plan;
    if (count == 1) {
      plan.left_indices.push_back(0);
      plan.left_predicate = entries[0].predicate;
      return plan;
    }

    std::size_t left_seed = 0;
    std::size_t right_seed = 1;
    int best_distance = -1;
    for (std::size_t i = 0; i < count; ++i) {
      for (std::size_t j = i + 1; j < count; ++j) {
        const int distance =
            entries[i].predicate.hamming_distance(entries[j].predicate);
        if (distance > best_distance) {
          best_distance = distance;
          left_seed = i;
          right_seed = j;
        }
      }
    }

    std::vector<bool> assigned(count, false);
    std::vector<std::size_t> left_indices;
    std::vector<std::size_t> right_indices;
    left_indices.push_back(left_seed);
    right_indices.push_back(right_seed);
    assigned[left_seed] = true;
    assigned[right_seed] = true;

    Predicate left_union = entries[left_seed].predicate;
    Predicate right_union = entries[right_seed].predicate;

    const std::size_t left_target = count / 2;
    const std::size_t right_target = count - left_target;
    std::vector<std::size_t> remaining;
    remaining.reserve(count - 2U);
    for (std::size_t i = 0; i < count; ++i) {
      if (!assigned[i]) remaining.push_back(i);
    }

    auto split_gap = [&](std::size_t index) -> PenaltyValue {
      const PenaltyValue left_cost =
          Penalty(left_union, entries[index].predicate);
      const PenaltyValue right_cost =
          Penalty(right_union, entries[index].predicate);
      return left_cost >= right_cost ? left_cost - right_cost
                                     : right_cost - left_cost;
    };

    std::sort(remaining.begin(), remaining.end(),
              [&](std::size_t lhs, std::size_t rhs) {
                const PenaltyValue lhs_gap = split_gap(lhs);
                const PenaltyValue rhs_gap = split_gap(rhs);
                if (lhs_gap != rhs_gap) return lhs_gap > rhs_gap;
                return lhs < rhs;
              });

    for (std::size_t index : remaining) {
      const Predicate& added = entries[index].predicate;
      const PenaltyValue left_cost = Penalty(left_union, added);
      const PenaltyValue right_cost = Penalty(right_union, added);
      bool add_to_left = left_cost <= right_cost;

      if (left_indices.size() >= left_target) {
        add_to_left = false;
      } else if (right_indices.size() >= right_target) {
        add_to_left = true;
      }

      if (add_to_left) {
        left_indices.push_back(index);
        left_union = left_union | added;
      } else {
        right_indices.push_back(index);
        right_union = right_union | added;
      }
    }

    plan.left_indices = std::move(left_indices);
    plan.right_indices = std::move(right_indices);

    std::vector<Predicate> left_predicates;
    std::vector<Predicate> right_predicates;
    left_predicates.reserve(plan.left_indices.size());
    right_predicates.reserve(plan.right_indices.size());
    for (std::size_t index : plan.left_indices) {
      left_predicates.push_back(entries[index].predicate);
    }
    for (std::size_t index : plan.right_indices) {
      right_predicates.push_back(entries[index].predicate);
    }
    plan.left_predicate = Union(left_predicates);
    plan.right_predicate = Union(right_predicates);
    return plan;
  }
};

using RdTreeOpClass64 = RdTreeOpClass<64>;
using RdTreeOpClass128 = RdTreeOpClass<128>;

}  // namespace gist
