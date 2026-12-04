#include <gist/gist.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <numeric>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_check_count = 0;
int g_failure_count = 0;

#define GIST_CHECK(condition)                                                    \
  do {                                                                           \
    ++g_check_count;                                                             \
    if (!(condition)) {                                                          \
      std::cerr << "CHECK failed: " << __FILE__ << ':' << __LINE__              \
                << " in " << __func__ << " [" #condition "]\n";                 \
      ++g_failure_count;                                                        \
    }                                                                            \
  } while (0)

using IntervalTree = gist::Gist<gist::IntervalOpClass>;
using Bitmap64 = gist::FixedBitmap<64>;
using BitmapTree = gist::Gist<gist::RdTreeOpClass64>;

std::mt19937_64 make_rng(std::uint64_t seed) {
  return std::mt19937_64(seed);
}

gist::Interval random_interval(std::mt19937_64& rng,
                               std::int64_t minimum_low = -120,
                               std::int64_t maximum_low = 120,
                               std::int64_t maximum_length = 24) {
  std::uniform_int_distribution<std::int64_t> low_distribution(
      minimum_low, maximum_low);
  std::uniform_int_distribution<std::int64_t> length_distribution(
      1, maximum_length);
  const std::int64_t low = low_distribution(rng);
  const std::int64_t length = length_distribution(rng);
  return {low, low + length};
}

Bitmap64 random_bitmap(std::mt19937_64& rng, int maximum_ones = 18) {
  std::vector<int> positions(64);
  std::iota(positions.begin(), positions.end(), 0);
  std::shuffle(positions.begin(), positions.end(), rng);
  std::uniform_int_distribution<int> count_distribution(0, maximum_ones);
  const int count = count_distribution(rng);
  Bitmap64 result;
  for (int i = 0; i < count; ++i) {
    result.words[0] |= UINT64_C(1) << positions[static_cast<std::size_t>(i)];
  }
  return result;
}

Bitmap64 single_bit_bitmap(int bit) {
  Bitmap64 result;
  result.words[0] = UINT64_C(1) << static_cast<unsigned>(bit);
  return result;
}

bool brute_interval_overlap(const gist::Interval& entry,
                            const gist::Interval& query) {
  return std::max(entry.low, query.low) <
         std::min(entry.high, query.high);
}

bool brute_interval_contains(const gist::Interval& entry,
                             const gist::Interval& query) {
  return entry.low <= query.low && query.high <= entry.high;
}

bool brute_interval_contained_by(const gist::Interval& entry,
                                const gist::Interval& query) {
  return query.low <= entry.low && entry.high <= query.high;
}

bool brute_interval_left_of(const gist::Interval& entry,
                            const gist::Interval& query) {
  return entry.high <= query.low;
}

std::int64_t brute_interval_distance(const gist::Interval& entry,
                                     const gist::Interval& query) {
  if (brute_interval_overlap(entry, query)) return 0;
  if (entry.high <= query.low) {
    return query.low - entry.high + 1;
  }
  return entry.low - query.high + 1;
}

bool brute_bitmap_superset(const Bitmap64& entry, const Bitmap64& query) {
  return (entry.words[0] & query.words[0]) == query.words[0];
}

bool brute_bitmap_intersects(const Bitmap64& entry,
                             const Bitmap64& query) {
  return (entry.words[0] & query.words[0]) != 0;
}

int brute_bitmap_missing(const Bitmap64& entry, const Bitmap64& query) {
  return __builtin_popcountll(
      static_cast<unsigned long long>(query.words[0] & ~entry.words[0]));
}

gist::IntervalQuery random_interval_query(std::mt19937_64& rng) {
  const int operator_choice = static_cast<int>(rng() % 4U);
  const gist::Interval range = random_interval(rng, -160, 160, 32);
  switch (operator_choice) {
    case 0:
      return gist::IntervalQuery::overlap(range);
    case 1:
      return gist::IntervalQuery::contains(range);
    case 2:
      return gist::IntervalQuery::contained_by(range);
    default:
      return gist::IntervalQuery::left_of(range);
  }
}

void check_interval_query_once(
    IntervalTree& tree,
    const std::multiset<gist::Interval>& oracle,
    const gist::IntervalQuery& query) {
  std::vector<gist::Interval> actual = tree.search(query);
  std::sort(actual.begin(), actual.end());

  std::vector<gist::Interval> expected;
  expected.reserve(oracle.size());
  for (const gist::Interval& key : oracle) {
    bool matches = false;
    switch (query.op) {
      case gist::IntervalOperator::Overlap:
        matches = brute_interval_overlap(key, query.range);
        break;
      case gist::IntervalOperator::Contains:
        matches = brute_interval_contains(key, query.range);
        break;
      case gist::IntervalOperator::ContainedBy:
        matches = brute_interval_contained_by(key, query.range);
        break;
      case gist::IntervalOperator::LeftOf:
        matches = brute_interval_left_of(key, query.range);
        break;
      case gist::IntervalOperator::Knn:
        matches = true;
        break;
    }
    if (matches) expected.push_back(key);
  }

  GIST_CHECK(actual.size() == expected.size());
  if (actual.size() == expected.size()) {
    GIST_CHECK(actual == expected);
  }
}

void check_interval_knn(IntervalTree& tree,
                        const std::multiset<gist::Interval>& oracle,
                        const gist::Interval& target,
                        std::size_t k) {
  const std::size_t available = oracle.size();
  const std::size_t wanted = std::min(k, available);
  const auto actual =
      tree.nearest(gist::IntervalQuery::nearest(target), k);
  GIST_CHECK(actual.size() == wanted);
  if (actual.size() != wanted) return;

  std::vector<std::pair<std::int64_t, gist::Interval>> truth;
  truth.reserve(available);
  for (const gist::Interval& key : oracle) {
    truth.emplace_back(brute_interval_distance(key, target), key);
  }
  std::sort(truth.begin(), truth.end(),
            [](const auto& left, const auto& right) {
              if (left.first != right.first) return left.first < right.first;
              return left.second < right.second;
            });

  for (std::size_t i = 0; i < wanted; ++i) {
    GIST_CHECK(actual[i].distance == truth[i].first);
    GIST_CHECK(brute_interval_distance(actual[i].key, target) ==
               actual[i].distance);
  }

  if (k >= available) {
    std::vector<std::pair<std::int64_t, gist::Interval>> actual_pairs;
    actual_pairs.reserve(actual.size());
    for (const auto& result : actual) {
      actual_pairs.emplace_back(result.distance, result.key);
    }
    std::sort(actual_pairs.begin(), actual_pairs.end(),
              [](const auto& left, const auto& right) {
                if (left.first != right.first) return left.first < right.first;
                return left.second < right.second;
              });
    GIST_CHECK(actual_pairs.size() == truth.size());
    GIST_CHECK(actual_pairs == truth);
  }
}

void check_interval_suite(IntervalTree& tree,
                         const std::multiset<gist::Interval>& oracle,
                         std::mt19937_64& rng,
                         int query_count) {
  for (int i = 0; i < query_count; ++i) {
    check_interval_query_once(tree, oracle, random_interval_query(rng));
  }

  for (int i = 0; i < 10; ++i) {
    const gist::Interval target =
        (rng() & 1U) != 0
            ? gist::Interval::point(
                  std::uniform_int_distribution<std::int64_t>(-100, 100)(rng))
            : random_interval(rng, -100, 100, 20);
    std::size_t k = 1;
    if (!oracle.empty()) {
      k = std::uniform_int_distribution<std::size_t>(
          1, std::min<std::size_t>(oracle.size(), 20U))(rng);
    }
    check_interval_knn(tree, oracle, target, k);
  }
}

void check_bitmap_query_once(BitmapTree& tree,
                             const std::multiset<Bitmap64>& oracle,
                             const gist::RdQuery<64>& query) {
  std::vector<Bitmap64> actual = tree.search(query);
  std::sort(actual.begin(), actual.end());

  std::vector<Bitmap64> expected;
  expected.reserve(oracle.size());
  for (const Bitmap64& key : oracle) {
    bool matches = false;
    if (query.kind == gist::RdQueryKind::Superset) {
      matches = brute_bitmap_superset(key, query.signature);
    } else if (query.kind == gist::RdQueryKind::Intersects) {
      matches = brute_bitmap_intersects(key, query.signature);
    } else {
      matches = true;
    }
    if (matches) expected.push_back(key);
  }

  GIST_CHECK(actual.size() == expected.size());
  if (actual.size() == expected.size()) GIST_CHECK(actual == expected);
}

void check_bitmap_knn(BitmapTree& tree,
                     const std::multiset<Bitmap64>& oracle,
                     const Bitmap64& target,
                     std::size_t k) {
  const std::size_t available = oracle.size();
  const std::size_t wanted = std::min(k, available);
  const auto actual =
      tree.nearest(gist::RdQuery<64>::nearest(target), k);
  GIST_CHECK(actual.size() == wanted);
  if (actual.size() != wanted) return;

  std::vector<std::pair<int, Bitmap64>> truth;
  truth.reserve(available);
  for (const Bitmap64& key : oracle) {
    truth.emplace_back(brute_bitmap_missing(key, target), key);
  }
  std::sort(truth.begin(), truth.end(),
            [](const auto& left, const auto& right) {
              if (left.first != right.first) return left.first < right.first;
              return left.second < right.second;
            });

  for (std::size_t i = 0; i < wanted; ++i) {
    GIST_CHECK(static_cast<int>(actual[i].distance) == truth[i].first);
    GIST_CHECK(brute_bitmap_missing(actual[i].key, target) ==
               static_cast<int>(actual[i].distance));
  }

  if (k >= available) {
    std::vector<std::pair<int, Bitmap64>> actual_pairs;
    actual_pairs.reserve(actual.size());
    for (const auto& result : actual) {
      actual_pairs.emplace_back(static_cast<int>(result.distance), result.key);
    }
    std::sort(actual_pairs.begin(), actual_pairs.end(),
              [](const auto& left, const auto& right) {
                if (left.first != right.first) return left.first < right.first;
                return left.second < right.second;
              });
    GIST_CHECK(actual_pairs.size() == truth.size());
    GIST_CHECK(actual_pairs == truth);
  }
}

void check_bitmap_suite(BitmapTree& tree,
                        const std::multiset<Bitmap64>& oracle,
                        std::mt19937_64& rng,
                        int query_count) {
  for (int i = 0; i < query_count; ++i) {
    const Bitmap64 query_bits = random_bitmap(rng, 10);
    if ((rng() & 1U) != 0) {
      check_bitmap_query_once(tree, oracle,
                              gist::RdQuery<64>::superset(query_bits));
    } else {
      check_bitmap_query_once(tree, oracle,
                              gist::RdQuery<64>::intersects(query_bits));
    }
  }

  for (int i = 0; i < 10; ++i) {
    const Bitmap64 target = random_bitmap(rng, 16);
    std::size_t k = 1;
    if (!oracle.empty()) {
      k = std::uniform_int_distribution<std::size_t>(
          1, std::min<std::size_t>(oracle.size(), 20U))(rng);
    }
    check_bitmap_knn(tree, oracle, target, k);
  }
}

void test_interval_operator_semantics() {
  IntervalTree tree(2);
  const std::vector<gist::Interval> rows = {
      {0, 3}, {3, 6}, {5, 8}, {10, 12}};
  for (const gist::Interval& row : rows) tree.insert(row);
  GIST_CHECK(tree.validate().ok);

  auto overlap = tree.search(gist::IntervalQuery::overlap({2, 4}));
  std::sort(overlap.begin(), overlap.end());
  const std::vector<gist::Interval> overlap_expected = {
      {0, 3}, {3, 6}};
  GIST_CHECK(overlap == overlap_expected);

  auto contains = tree.search(gist::IntervalQuery::contains({1, 2}));
  const std::vector<gist::Interval> contains_expected = {{0, 3}};
  GIST_CHECK(contains == contains_expected);

  auto contained = tree.search(gist::IntervalQuery::contained_by({0, 8}));
  std::sort(contained.begin(), contained.end());
  const std::vector<gist::Interval> contained_expected = {
      {0, 3}, {3, 6}, {5, 8}};
  GIST_CHECK(contained == contained_expected);

  auto left = tree.search(gist::IntervalQuery::left_of({3, 6}));
  const std::vector<gist::Interval> left_expected = {{0, 3}};
  GIST_CHECK(left == left_expected);

  const auto knn = tree.nearest(
      gist::IntervalQuery::nearest(gist::Interval::point(4)), 4);
  GIST_CHECK(knn.size() == 4);
  const std::vector<std::int64_t> distances = {
      knn[0].distance, knn[1].distance, knn[2].distance, knn[3].distance};
  const std::vector<std::int64_t> distance_expected = {0, 1, 2, 6};
  GIST_CHECK(distances == distance_expected);
}

void test_bitmap_operator_semantics() {
  BitmapTree tree(2);
  const Bitmap64 first = single_bit_bitmap(0) | single_bit_bitmap(1);
  const Bitmap64 second = single_bit_bitmap(2) | single_bit_bitmap(3);
  const Bitmap64 third =
      single_bit_bitmap(0) | single_bit_bitmap(2) | single_bit_bitmap(4);
  tree.insert(first);
  tree.insert(second);
  tree.insert(third);
  GIST_CHECK(tree.validate().ok);

  const Bitmap64 required =
      single_bit_bitmap(0) | single_bit_bitmap(2);
  auto supersets = tree.search(gist::RdQuery<64>::superset(required));
  GIST_CHECK(supersets.size() == 1);
  GIST_CHECK(supersets.front() == third);

  auto bit_one = tree.search(
      gist::RdQuery<64>::intersects(single_bit_bitmap(1)));
  GIST_CHECK(bit_one.size() == 1);
  GIST_CHECK(bit_one.front() == first);

  auto bits_three_four = tree.search(gist::RdQuery<64>::intersects(
      single_bit_bitmap(3) | single_bit_bitmap(4)));
  std::sort(bits_three_four.begin(), bits_three_four.end());
  const std::vector<Bitmap64> bits_expected = {second, third};
  GIST_CHECK(bits_three_four == bits_expected);

  const auto knn = tree.nearest(gist::RdQuery<64>::nearest(required), 3);
  GIST_CHECK(knn.size() == 3);
  GIST_CHECK(knn[0].distance == 0);
  GIST_CHECK(knn[1].distance == 1);
  GIST_CHECK(knn[2].distance == 1);
}

void test_interval_split_boundary() {
  IntervalTree tree(4);
  std::vector<gist::Interval> keys;
  keys.reserve(9);
  for (int i = 0; i < 9; ++i) {
    keys.push_back({static_cast<std::int64_t>(i) * 10,
                    static_cast<std::int64_t>(i) * 10 + 5});
    tree.insert(keys.back());
  }

  const auto report = tree.validate();
  if (!report.ok) {
    for (const std::string& error : report.errors) {
      std::cerr << "interval split validation: " << error << '\n';
    }
  }
  GIST_CHECK(report.ok);

  const auto nodes = tree.debug_nodes();
  const int root_id = tree.root_id();
  std::vector<std::size_t> leaf_sizes;
  std::size_t root_entries = 0;
  for (const auto& node : nodes) {
    if (node.id == root_id) root_entries = node.entry_count;
    if (node.leaf && node.alive) leaf_sizes.push_back(node.entry_count);
    GIST_CHECK(node.entry_count <= tree.page_capacity());
  }
  std::sort(leaf_sizes.begin(), leaf_sizes.end());
  GIST_CHECK(root_entries == 4U);
  const std::vector<std::size_t> interval_leaf_size_expected = {
      2, 2, 2, 3};
  GIST_CHECK(leaf_sizes == interval_leaf_size_expected);

  auto all = tree.search(gist::IntervalQuery::overlap({-100000, 100000}));
  std::sort(all.begin(), all.end());
  std::sort(keys.begin(), keys.end());
  GIST_CHECK(all == keys);
}

void test_bitmap_split_boundary() {
  BitmapTree tree(4);
  std::vector<Bitmap64> keys;
  keys.reserve(9);
  for (int i = 0; i < 9; ++i) {
    keys.push_back(single_bit_bitmap(i));
    tree.insert(keys.back());
  }

  const auto report = tree.validate();
  if (!report.ok) {
    for (const std::string& error : report.errors) {
      std::cerr << "bitmap split validation: " << error << '\n';
    }
  }
  GIST_CHECK(report.ok);

  std::vector<std::size_t> leaf_sizes;
  for (const auto& node : tree.debug_nodes()) {
    GIST_CHECK(node.entry_count <= tree.page_capacity());
    if (node.leaf && node.alive) leaf_sizes.push_back(node.entry_count);
  }
  std::sort(leaf_sizes.begin(), leaf_sizes.end());
  std::size_t bitmap_leaf_total = 0;
  for (const std::size_t size : leaf_sizes) {
    GIST_CHECK(size > 0U && size <= tree.page_capacity());
    bitmap_leaf_total += size;
  }
  GIST_CHECK(bitmap_leaf_total == keys.size());
  const std::vector<std::size_t> bitmap_leaf_size_expected = {2, 3, 4};
  GIST_CHECK(leaf_sizes == bitmap_leaf_size_expected);

  Bitmap64 all_bits;
  all_bits.words[0] = ~UINT64_C(0);
  auto all = tree.search(gist::RdQuery<64>::intersects(all_bits));
  std::sort(all.begin(), all.end());
  std::sort(keys.begin(), keys.end());
  GIST_CHECK(all == keys);
}

void test_interval_deletion_reorganization() {
  IntervalTree tree(3);
  std::vector<gist::Interval> keys;
  std::set<gist::Interval> active;
  keys.reserve(12);
  for (int i = 0; i < 12; ++i) {
    const gist::Interval key{static_cast<std::int64_t>(i) * 7,
                             static_cast<std::int64_t>(i) * 7 + 3};
    keys.push_back(key);
    active.insert(key);
    tree.insert(key);
  }
  GIST_CHECK(tree.validate().ok);

  for (int i = static_cast<int>(keys.size()) - 1; i >= 0; --i) {
    GIST_CHECK(tree.erase(keys[static_cast<std::size_t>(i)]));
    active.erase(keys[static_cast<std::size_t>(i)]);

    const auto report = tree.validate();
    if (!report.ok) {
      for (const std::string& error : report.errors) {
        std::cerr << "interval deletion validation: " << error << '\n';
      }
    }
    GIST_CHECK(report.ok);

    auto actual =
        tree.search(gist::IntervalQuery::overlap({-1000000, 1000000}));
    std::sort(actual.begin(), actual.end());
    std::vector<gist::Interval> expected(active.begin(), active.end());
    GIST_CHECK(actual == expected);
  }

  GIST_CHECK(tree.size() == 0U);
  GIST_CHECK(tree.search(gist::IntervalQuery::overlap({0, 1})).empty());
  tree.insert(gist::Interval{100, 101});
  GIST_CHECK(tree.validate().ok);
  GIST_CHECK(tree.search(gist::IntervalQuery::overlap({0, 200})).size() == 1);
}

void test_bitmap_deletion_reorganization() {
  BitmapTree tree(3);
  std::vector<Bitmap64> keys;
  std::set<Bitmap64> active;
  keys.reserve(12);
  for (int i = 0; i < 12; ++i) {
    const Bitmap64 key = single_bit_bitmap(i);
    keys.push_back(key);
    active.insert(key);
    tree.insert(key);
  }
  GIST_CHECK(tree.validate().ok);

  for (int i = static_cast<int>(keys.size()) - 1; i >= 0; --i) {
    GIST_CHECK(tree.erase(keys[static_cast<std::size_t>(i)]));
    active.erase(keys[static_cast<std::size_t>(i)]);

    const auto report = tree.validate();
    if (!report.ok) {
      for (const std::string& error : report.errors) {
        std::cerr << "bitmap deletion validation: " << error << '\n';
      }
    }
    GIST_CHECK(report.ok);

    Bitmap64 all_bits;
    all_bits.words[0] = ~UINT64_C(0);
    auto actual = tree.search(gist::RdQuery<64>::intersects(all_bits));
    std::sort(actual.begin(), actual.end());
    std::vector<Bitmap64> expected(active.begin(), active.end());
    GIST_CHECK(actual == expected);
  }

  GIST_CHECK(tree.size() == 0U);
  tree.insert(single_bit_bitmap(63));
  GIST_CHECK(tree.validate().ok);
  Bitmap64 all_bits;
  all_bits.words[0] = ~UINT64_C(0);
  GIST_CHECK(tree.search(gist::RdQuery<64>::intersects(all_bits)).size() == 1);
}

void test_bitmap128_template_smoke() {
  using Bitmap128 = gist::FixedBitmap<128>;
  using RdOp128 = gist::RdTreeOpClass<128>;

  gist::Gist<RdOp128> tree(3);
  Bitmap128 low_bit;
  low_bit.words[0] = UINT64_C(1) << 63;
  Bitmap128 high_bit;
  high_bit.words[1] = UINT64_C(1) << 63;
  const Bitmap128 both_bits = low_bit | high_bit;
  tree.insert(low_bit);
  tree.insert(high_bit);
  tree.insert(both_bits);
  GIST_CHECK(tree.validate().ok);
  GIST_CHECK(RdOp128::Compress(high_bit) == high_bit);
  GIST_CHECK(RdOp128::Decompress(high_bit) == high_bit);

  const auto supersets =
      tree.search(gist::RdQuery<128>::superset(high_bit));
  std::vector<Bitmap128> sorted_supersets = supersets;
  std::sort(sorted_supersets.begin(), sorted_supersets.end());
  const std::vector<Bitmap128> expected_supersets = {high_bit, both_bits};
  GIST_CHECK(sorted_supersets == expected_supersets);

  const auto knn = tree.nearest(gist::RdQuery<128>::nearest(high_bit), 3);
  GIST_CHECK(knn.size() == 3);
  GIST_CHECK(knn[0].distance == 0);
  GIST_CHECK(knn[1].distance == 0);
  GIST_CHECK(knn[2].distance == 1);

  gist::Gist<RdOp128> split_tree(2);
  for (int bit = 0; bit < 5; ++bit) {
    Bitmap128 signature;
    const std::size_t word = static_cast<std::size_t>(bit) / 64U;
    const unsigned shift = static_cast<unsigned>(bit % 64);
    signature.words[word] |= UINT64_C(1) << shift;
    split_tree.insert(signature);
  }
  GIST_CHECK(split_tree.validate().ok);
}

void run_interval_random_scenario(std::uint64_t seed,
                                  std::size_t capacity,
                                  int operations) {
  std::mt19937_64 rng = make_rng(seed);
  IntervalTree tree(capacity);
  std::multiset<gist::Interval> oracle;

  for (int step = 0; step < operations; ++step) {
    const std::uint64_t choice = rng() % 100U;
    if (oracle.empty() || choice < 58U) {
      const gist::Interval key = random_interval(rng);
      tree.insert(key);
      oracle.insert(key);
    } else if (choice < 82U) {
      auto iterator = oracle.begin();
      const std::size_t offset =
          std::uniform_int_distribution<std::size_t>(0, oracle.size() - 1U)(
              rng);
      std::advance(iterator, static_cast<std::ptrdiff_t>(offset));
      const gist::Interval key = *iterator;
      GIST_CHECK(tree.erase(key));
      oracle.erase(iterator);
    } else {
      check_interval_query_once(tree, oracle, random_interval_query(rng));
    }

    if ((step + 1) % 25 == 0) {
      const auto report = tree.validate();
      if (!report.ok) {
        for (const std::string& error : report.errors) {
          std::cerr << "random interval seed=" << seed
                    << " cap=" << capacity << " step=" << step
                    << ": " << error << '\n';
        }
      }
      GIST_CHECK(report.ok);
      check_interval_suite(tree, oracle, rng, 24);
    }
  }

  const auto report = tree.validate();
  if (!report.ok) {
    for (const std::string& error : report.errors) {
      std::cerr << "final interval seed=" << seed
                << " cap=" << capacity << ": " << error << '\n';
    }
  }
  GIST_CHECK(report.ok);
  check_interval_suite(tree, oracle, rng, 120);

  for (int i = 0; i < 24; ++i) {
    const gist::Interval target = random_interval(rng, -120, 120, 24);
    check_interval_knn(tree, oracle, target, oracle.size());
  }

  std::cout << "interval scenario seed=" << seed << " capacity=" << capacity
            << " operations=" << operations << " final_rows=" << oracle.size()
            << " OK\n";
}

void run_bitmap_random_scenario(std::uint64_t seed,
                                std::size_t capacity,
                                int operations) {
  std::mt19937_64 rng = make_rng(seed);
  BitmapTree tree(capacity);
  std::multiset<Bitmap64> oracle;

  for (int step = 0; step < operations; ++step) {
    const std::uint64_t choice = rng() % 100U;
    if (oracle.empty() || choice < 58U) {
      const Bitmap64 key = random_bitmap(rng, 18);
      tree.insert(key);
      oracle.insert(key);
    } else if (choice < 82U) {
      auto iterator = oracle.begin();
      const std::size_t offset =
          std::uniform_int_distribution<std::size_t>(0, oracle.size() - 1U)(
              rng);
      std::advance(iterator, static_cast<std::ptrdiff_t>(offset));
      const Bitmap64 key = *iterator;
      GIST_CHECK(tree.erase(key));
      oracle.erase(iterator);
    } else {
      const Bitmap64 query_bits = random_bitmap(rng, 10);
      if ((rng() & 1U) != 0) {
        check_bitmap_query_once(tree, oracle,
                                gist::RdQuery<64>::superset(query_bits));
      } else {
        check_bitmap_query_once(tree, oracle,
                                gist::RdQuery<64>::intersects(query_bits));
      }
    }

    if ((step + 1) % 25 == 0) {
      const auto report = tree.validate();
      if (!report.ok) {
        for (const std::string& error : report.errors) {
          std::cerr << "random bitmap seed=" << seed
                    << " cap=" << capacity << " step=" << step
                    << ": " << error << '\n';
        }
      }
      GIST_CHECK(report.ok);
      check_bitmap_suite(tree, oracle, rng, 20);
    }
  }

  const auto report = tree.validate();
  if (!report.ok) {
    for (const std::string& error : report.errors) {
      std::cerr << "final bitmap seed=" << seed
                << " cap=" << capacity << ": " << error << '\n';
    }
  }
  GIST_CHECK(report.ok);
  check_bitmap_suite(tree, oracle, rng, 100);

  for (int i = 0; i < 24; ++i) {
    const Bitmap64 target = random_bitmap(rng, 16);
    check_bitmap_knn(tree, oracle, target, oracle.size());
  }

  std::cout << "bitmap scenario seed=" << seed << " capacity=" << capacity
            << " operations=" << operations << " final_rows=" << oracle.size()
            << " OK\n";
}

}  // namespace

int main() {
  test_interval_operator_semantics();
  test_bitmap_operator_semantics();
  test_interval_split_boundary();
  test_bitmap_split_boundary();
  test_interval_deletion_reorganization();
  test_bitmap_deletion_reorganization();
  test_bitmap128_template_smoke();

  run_interval_random_scenario(0x12345678U, 2, 1400);
  run_interval_random_scenario(0x23456789U, 3, 1400);
  run_interval_random_scenario(0x3456789AU, 4, 1600);
  run_interval_random_scenario(0x456789ABU, 5, 1600);
  run_interval_random_scenario(0x56789ABCU, 8, 1800);
  run_interval_random_scenario(0x6789ABCDU, 16, 1800);

  run_bitmap_random_scenario(0x76543210U, 2, 1200);
  run_bitmap_random_scenario(0x87654321U, 3, 1400);
  run_bitmap_random_scenario(0x98765432U, 4, 1600);
  run_bitmap_random_scenario(0xA9876543U, 6, 1600);
  run_bitmap_random_scenario(0xBAA98765U, 8, 1800);

  std::cout << "Differential checks completed: " << g_check_count
            << " checks, " << g_failure_count << " failures\n";
  return g_failure_count == 0 ? 0 : 1;
}
