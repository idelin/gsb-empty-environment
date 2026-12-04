#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gist {

enum class SearchStrategy : std::uint8_t {
  InternalFilter = 0,
  LeafFilter = 1,
  Knn = 2
};

template <typename Key, typename Predicate>
struct Entry {
  Key key{};
  Predicate predicate{};
  int child = -1;
};

template <typename Predicate>
struct SplitPlan {
  std::vector<std::size_t> left_indices;
  std::vector<std::size_t> right_indices;
  Predicate left_predicate{};
  Predicate right_predicate{};
};

template <typename Key, typename DistanceValue>
struct KnnResult {
  Key key{};
  DistanceValue distance{};
};

}  // namespace gist
