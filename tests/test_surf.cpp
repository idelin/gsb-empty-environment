#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <limits>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "surf/bit_vector.hpp"
#include "surf/surf.hpp"

namespace {

using surf::SuffixMode;

[[noreturn]] void Fail(const std::string& message) {
  throw std::runtime_error(message);
}

void Check(bool condition, const std::string& message) {
  if (!condition) {
    Fail(message);
  }
}

std::uint8_t ByteAt(const std::string& value, std::size_t index) {
  return static_cast<std::uint8_t>(
      static_cast<unsigned char>(value[index]));
}

char ToChar(std::uint8_t value) {
  return static_cast<char>(static_cast<unsigned char>(value));
}

int CompareBytes(const std::string& a, const std::string& b) {
  const std::size_t common = std::min(a.size(), b.size());
  for (std::size_t i = 0; i < common; ++i) {
    const std::uint8_t ca = ByteAt(a, i);
    const std::uint8_t cb = ByteAt(b, i);
    if (ca < cb) {
      return -1;
    }
    if (ca > cb) {
      return 1;
    }
  }
  if (a.size() < b.size()) {
    return -1;
  }
  if (a.size() > b.size()) {
    return 1;
  }
  return 0;
}

bool ByteLess(const std::string& a, const std::string& b) {
  return CompareBytes(a, b) < 0;
}

std::vector<std::string> MakeKeys(std::vector<std::string> keys) {
  std::sort(keys.begin(), keys.end(), ByteLess);
  keys.erase(std::unique(keys.begin(), keys.end(),
                         [](const std::string& a, const std::string& b) {
                           return CompareBytes(a, b) == 0;
                         }),
             keys.end());
  return keys;
}

std::string RandomKey(std::random_device& device, std::uint32_t length,
                      bool edge_heavy) {
  std::mt19937 engine(device());
  static const std::vector<std::uint8_t> edge_values = {
      0U, 1U, 2U, 0x7FU, 0x80U, 0xFEU, 0xFFU};
  std::uniform_int_distribution<std::uint32_t> byte_dist(0U, 255U);
  std::uniform_int_distribution<std::uint32_t> edge_dist(
      0U, static_cast<std::uint32_t>(edge_values.size() - 1U));
  std::uniform_int_distribution<std::uint32_t> coin(0U, 3U);
  std::string result;
  result.reserve(length);
  for (std::uint32_t i = 0U; i < length; ++i) {
    std::uint32_t value = byte_dist(engine);
    if (edge_heavy && coin(engine) == 0U) {
      value = edge_values[edge_dist(engine)];
    }
    result.push_back(ToChar(static_cast<std::uint8_t>(value)));
  }
  return result;
}

std::vector<std::string> RandomKeys(std::size_t count, bool edge_heavy) {
  std::random_device device;
  std::mt19937 engine(device());
  std::uniform_int_distribution<std::uint32_t> length_dist(1U, 9U);
  std::vector<std::string> keys;
  keys.reserve(count);
  while (keys.size() < count) {
    keys.push_back(RandomKey(device, length_dist(engine), edge_heavy));
  }
  return MakeKeys(std::move(keys));
}

bool RefExact(const std::vector<std::string>& keys, const std::string& key) {
  const auto it = std::lower_bound(
      keys.begin(), keys.end(), key,
      [](const std::string& item, const std::string& target) {
        return ByteLess(item, target);
      });
  return it != keys.end() && CompareBytes(*it, key) == 0;
}

bool RefInRange(const std::vector<std::string>& keys, const std::string& lo,
                bool lo_inclusive, const std::string& hi, bool hi_inclusive) {
  for (const std::string& key : keys) {
    const int lo_cmp = CompareBytes(key, lo);
    const int hi_cmp = CompareBytes(key, hi);
    if (lo_cmp < 0 || (lo_cmp == 0 && !lo_inclusive)) {
      continue;
    }
    if (hi_cmp > 0 || (hi_cmp == 0 && !hi_inclusive)) {
      continue;
    }
    return true;
  }
  return false;
}

std::size_t RefNextIndex(const std::vector<std::string>& keys,
                         const std::string& query, bool inclusive) {
  for (std::size_t i = 0; i < keys.size(); ++i) {
    const int cmp = CompareBytes(keys[i], query);
    if (cmp > 0 || (cmp == 0 && inclusive)) {
      return i;
    }
  }
  return keys.size();
}

void TestBitVector() {
  std::mt19937 engine(12345U);
  for (std::uint64_t size : {0ULL, 1ULL, 63ULL, 64ULL, 65ULL, 511ULL, 1000ULL}) {
    surf::BitVector bits(size);
    for (std::uint64_t i = 0; i < size; ++i) {
      if ((engine() & 1U) != 0U) {
        bits.set(i, true);
      }
    }
    bits.build();
    std::uint64_t ones = 0U;
    std::vector<std::uint64_t> one_positions;
    std::vector<std::uint64_t> zero_positions;
    for (std::uint64_t i = 0; i < size; ++i) {
      if (bits.get(i)) {
        ++ones;
        one_positions.push_back(i);
      } else {
        zero_positions.push_back(i);
      }
      Check(bits.rank1(i) == ones - (bits.get(i) ? 1U : 0U),
            "rank1 mismatch");
      Check(bits.rank0(i) == i - bits.rank1(i), "rank0 mismatch");
    }
    Check(bits.rank1(size) == ones, "rank1(size) mismatch");
    Check(bits.count1s() == ones, "count1s mismatch");
    for (std::uint64_t i = 0; i < one_positions.size(); ++i) {
      Check(bits.select1(i) == one_positions[i], "select1 mismatch");
    }
    for (std::uint64_t i = 0; i < zero_positions.size(); ++i) {
      Check(bits.select0(i) == zero_positions[i], "select0 mismatch");
    }
    Check(bits.select1(ones) == surf::BitVector::kNoPosition,
          "select1 out of range");
    Check(bits.select0(zero_positions.size()) == surf::BitVector::kNoPosition,
          "select0 out of range");
  }
}

void TestPrefixAndEdgeKeys() {
  std::vector<std::string> raw = {
      std::string(),
      std::string("a"),
      std::string("a") + ToChar(0x00U),
      std::string("a") + ToChar(0xFFU),
      std::string("ab"),
      std::string("abc"),
      std::string("b"),
      std::string(1, ToChar(0x00U)),
      std::string(1, ToChar(0xFFU)),
      std::string(2, ToChar(0xFFU)),
      std::string(2, ToChar(0x00U)),
      std::string(1, ToChar(0xFFU)) + std::string(1, ToChar(0x00U)),
      std::string(1, ToChar(0x01U)) + std::string(1, ToChar(0xFFU)),
      std::string(1, ToChar(0x01U)) + std::string(2, ToChar(0xFFU)),
      std::string(1, ToChar(0x02U)) + std::string(1, ToChar(0xFFU))};
  const std::vector<std::string> keys = MakeKeys(raw);
  const surf::Options modes[] = {
      surf::Options{SuffixMode::kNone, 8U, 2U, 8U},
      surf::Options{SuffixMode::kHash, 16U, 2U, 8U},
      surf::Options{SuffixMode::kReal, 8U, 4U, 8U}};
  for (const surf::Options& options : modes) {
    surf::SuRF filter(keys, options);
    for (const std::string& key : keys) {
      Check(filter.LookupKey(key), "existing prefix/edge key rejected");
    }
    Check(filter.LookupRange(keys.front(), true, keys.back(), true),
          "full range rejected");
    Check(filter.LookupRange(keys.front(), false, keys.back(), false),
          "full exclusive range false negative");
    Check(filter.ApproximateCount(keys.front(), keys.back()) == keys.size(),
          "full-range count mismatch");
    for (std::size_t left = 0U; left < keys.size(); ++left) {
      for (std::size_t right = left; right < keys.size(); ++right) {
        for (std::uint32_t mask = 0U; mask < 4U; ++mask) {
          const bool lo_inc = (mask & 1U) != 0U;
          const bool hi_inc = (mask & 2U) != 0U;
          const bool expected =
              RefInRange(keys, keys[left], lo_inc, keys[right], hi_inc);
          if (expected) {
            Check(filter.LookupRange(keys[left], lo_inc, keys[right], hi_inc),
                  "boundary exhaustive range false negative");
          }
        }
      }
    }
  }

  const std::vector<std::string> empty_only = {std::string()};
  for (const surf::Options& options : modes) {
    surf::SuRF filter(empty_only, options);
    Check(filter.LookupKey(std::string()), "empty-only key rejected");
    Check(filter.LookupRange(std::string(), true, std::string(), true),
          "empty-only range rejected");
    Check(filter.ApproximateCount(std::string(), std::string()) == 1U,
          "empty-only count mismatch");
  }

  const std::vector<std::string> single_key = {
      std::string("hello") + ToChar(0x00U) + ToChar(0xFFU)};
  for (const surf::Options& options : modes) {
    surf::SuRF filter(single_key, options);
    Check(filter.LookupKey(single_key.front()), "single key rejected");
    Check(filter.LookupRange(single_key.front(), true, single_key.front(), true),
          "single-key range rejected");
    Check(filter.ApproximateCount(single_key.front(), single_key.front()) == 1U,
          "single-key count mismatch");
  }
}

void TestZeroFalseNegatives(const std::vector<std::string>& keys,
                            const surf::Options& options,
                            const char* label) {
  surf::SuRF filter(keys, options);
  for (const std::string& key : keys) {
    if (!filter.LookupKey(key)) {
      Fail(std::string(label) + ": false negative for existing key");
    }
    Check(filter.LookupRange(key, true, key, true),
          std::string(label) + ": singleton range false negative");
    Check(!filter.LookupRange(key, true, key, false),
          std::string(label) + ": empty singleton range was accepted");
    Check(!filter.LookupRange(key, false, key, true),
          std::string(label) + ": empty singleton range was accepted");
  }

  std::mt19937 engine(98765U);
  std::uniform_int_distribution<std::uint32_t> byte_dist(0U, 255U);
  for (std::size_t i = 0; i < keys.size(); ++i) {
    if ((i & 7U) == 0U) {
      std::string query = keys[i];
      query.push_back(ToChar(static_cast<std::uint8_t>(byte_dist(engine))));
      Check(filter.LookupRange(query, true, keys.back(), true) ||
                CompareBytes(query, keys.back()) > 0,
            std::string(label) + ": lower-bound seek false negative");
    }
  }

  for (std::size_t iteration = 0; iteration < 30000U; ++iteration) {
    const std::size_t a = engine() % keys.size();
    const std::size_t b = engine() % keys.size();
    const std::size_t first = std::min(a, b);
    const std::size_t second = std::max(a, b);
    std::string lo = keys[first];
    std::string hi = keys[second];
    if ((engine() & 1U) != 0U) {
      lo.push_back(ToChar(static_cast<std::uint8_t>(byte_dist(engine))));
    }
    if ((engine() & 1U) != 0U) {
      hi.push_back(ToChar(static_cast<std::uint8_t>(byte_dist(engine))));
    }
    if (CompareBytes(lo, hi) > 0) {
      std::swap(lo, hi);
    }
    const bool lo_inc = (engine() & 1U) != 0U;
    const bool hi_inc = (engine() & 1U) != 0U;
    const bool expected = RefInRange(keys, lo, lo_inc, hi, hi_inc);
    const bool actual = filter.LookupRange(lo, lo_inc, hi, hi_inc);
    if (expected && !actual) {
      Fail(std::string(label) + ": range false negative");
    }
  }

  for (std::size_t iteration = 0; iteration < 1000U; ++iteration) {
    const std::size_t index = engine() % keys.size();
    const std::string& query = keys[index];
    std::string moved;
    Check(filter.MoveToKeyGreaterThan(query, true, &moved),
          std::string(label) + ": inclusive move false");
    const std::size_t next = RefNextIndex(keys, query, false);
    const bool has_next = next < keys.size();
    const bool moved_strict =
        filter.MoveToKeyGreaterThan(query, false, &moved);
    if (has_next) {
      Check(moved_strict,
            std::string(label) + ": strict move false negative");
      Check(CompareBytes(moved, keys[next]) <= 0,
            std::string(label) + ": move returned key beyond lower bound");
    }
  }

  for (std::size_t iteration = 0; iteration < 3000U; ++iteration) {
    const std::uint32_t lo_len = static_cast<std::uint32_t>(engine() % 7U);
    const std::uint32_t hi_len = static_cast<std::uint32_t>(engine() % 7U);
    std::string lo;
    std::string hi;
    for (std::uint32_t i = 0; i < lo_len; ++i) {
      lo.push_back(ToChar(static_cast<std::uint8_t>(byte_dist(engine))));
    }
    for (std::uint32_t i = 0; i < hi_len; ++i) {
      hi.push_back(ToChar(static_cast<std::uint8_t>(byte_dist(engine))));
    }
    if (CompareBytes(lo, hi) > 0) {
      std::swap(lo, hi);
    }
    const bool lo_inc = (engine() & 1U) != 0U;
    const bool hi_inc = (engine() & 1U) != 0U;
    if (RefInRange(keys, lo, lo_inc, hi, hi_inc)) {
      Check(filter.LookupRange(lo, lo_inc, hi, hi_inc),
            std::string(label) + ": arbitrary range false negative");
    }

    const std::size_t expected = RefNextIndex(keys, lo, lo_inc);
    if (expected < keys.size()) {
      std::string moved;
      Check(filter.MoveToKeyGreaterThan(lo, lo_inc, &moved),
            std::string(label) + ": arbitrary query move false negative");
      Check(CompareBytes(moved, keys[expected]) <= 0,
            std::string(label) + ": arbitrary move past lower bound");
    }
  }
}

surf::Options MakeOptions(surf::SuffixMode mode, std::uint32_t hash_bits,
                          std::uint32_t real_len,
                          std::uint32_t ratio) {
  surf::Options options;
  options.mode = mode;
  options.hash_suffix_bits = hash_bits;
  options.real_suffix_len = real_len;
  options.sparse_dense_ratio = ratio;
  return options;
}

void TestFalsePositiveRates() {
  const std::vector<std::string> keys = RandomKeys(3000U, true);
  surf::SuRF base(keys, MakeOptions(surf::SuffixMode::kNone, 8U, 2U, 32U));
  surf::SuRF hash(keys, MakeOptions(surf::SuffixMode::kHash, 8U, 2U, 32U));
  surf::SuRF real(keys, MakeOptions(surf::SuffixMode::kReal, 8U, 4U, 32U));

  std::mt19937 engine(24680U);
  std::uniform_int_distribution<std::uint32_t> byte_dist(0U, 255U);
  std::uniform_int_distribution<std::size_t> key_dist(0U, keys.size() - 1U);
  std::uint64_t base_fp = 0U;
  std::uint64_t hash_fp = 0U;
  std::uint64_t real_fp = 0U;
  std::uint64_t queries = 0U;
  for (std::size_t iteration = 0; iteration < 5000U; ++iteration) {
    const std::string& key = keys[key_dist(engine)];
    std::string query = key;
    if ((engine() & 1U) != 0U) {
      query.push_back(ToChar(static_cast<std::uint8_t>(byte_dist(engine))));
    } else {
      const std::size_t position = engine() % query.size();
      query[position] = ToChar(static_cast<std::uint8_t>(byte_dist(engine)));
    }
    if (RefExact(keys, query)) {
      continue;
    }
    ++queries;
    base_fp += base.LookupKey(query) ? 1U : 0U;
    hash_fp += hash.LookupKey(query) ? 1U : 0U;
    real_fp += real.LookupKey(query) ? 1U : 0U;
  }
  Check(queries > 1000U, "not enough absent point queries");
  Check(base_fp > hash_fp, "SuRF-Hash did not beat SuRF-Base");
  Check(base_fp > real_fp, "SuRF-Real did not beat SuRF-Base");
  Check(hash_fp < real_fp, "SuRF-Hash should beat SuRF-Real on point queries");
  const double base_rate =
      static_cast<double>(base_fp) / static_cast<double>(queries);
  const double hash_rate =
      static_cast<double>(hash_fp) / static_cast<double>(queries);
  const double real_rate =
      static_cast<double>(real_fp) / static_cast<double>(queries);
  std::cout << "point FPR: Base=" << base_rate << " Hash=" << hash_rate
            << " Real=" << real_rate << "\n";
}

void TestRangeFalsePositiveRates() {
  const std::vector<std::string> keys = RandomKeys(2500U, true);
  surf::SuRF base(keys, MakeOptions(surf::SuffixMode::kNone, 8U, 2U, 32U));
  surf::SuRF real(keys, MakeOptions(surf::SuffixMode::kReal, 8U, 4U, 32U));
  std::mt19937 engine(13579U);
  std::uniform_int_distribution<std::size_t> key_dist(0U, keys.size() - 2U);
  std::uniform_int_distribution<std::uint32_t> byte_dist(0U, 255U);

  std::uint64_t base_fp = 0U;
  std::uint64_t real_fp = 0U;
  std::uint64_t queries = 0U;
  for (std::size_t iteration = 0; iteration < 30000U; ++iteration) {
    const std::size_t index = key_dist(engine);
    std::string lo = keys[index];
    std::string hi = keys[index + 1U];
    if ((engine() & 1U) != 0U) {
      lo.push_back(ToChar(static_cast<std::uint8_t>(byte_dist(engine))));
    }
    if ((engine() & 1U) != 0U) {
      hi.push_back(ToChar(static_cast<std::uint8_t>(byte_dist(engine))));
    }
    if (CompareBytes(lo, hi) >= 0) {
      continue;
    }
    const bool lo_inc = (engine() & 1U) != 0U;
    const bool hi_inc = (engine() & 1U) != 0U;
    if (RefInRange(keys, lo, lo_inc, hi, hi_inc)) {
      continue;
    }
    ++queries;
    base_fp += base.LookupRange(lo, lo_inc, hi, hi_inc) ? 1U : 0U;
    real_fp += real.LookupRange(lo, lo_inc, hi, hi_inc) ? 1U : 0U;
  }
  Check(queries > 1000U, "not enough empty range queries");
  Check(base_fp > real_fp, "SuRF-Real did not improve narrow range FPR");
  const double base_rate =
      static_cast<double>(base_fp) / static_cast<double>(queries);
  const double real_rate =
      static_cast<double>(real_fp) / static_cast<double>(queries);
  std::cout << "range FPR: Base=" << base_rate << " Real=" << real_rate
            << "\n";
}

void TestCutoffConfiguration() {
  const std::vector<std::string> keys = RandomKeys(4000U, false);
  std::uint32_t previous = 0U;
  for (std::uint32_t ratio : {2U, 8U, 64U, 256U}) {
    surf::SuRF filter(keys, MakeOptions(surf::SuffixMode::kNone, 8U, 2U, ratio));
    Check(filter.sparseDenseRatio() == ratio, "ratio getter mismatch");
    Check(filter.cutoffLevel() >= 1U, "cutoff must be at least one");
    Check(filter.cutoffLevel() <= filter.maxDepth() || filter.maxDepth() == 0U,
          "cutoff exceeds max depth");
    std::cout << "ratio=" << ratio << " cutoff=" << filter.cutoffLevel()
              << " max_depth=" << filter.maxDepth() << "\n";
    if (previous != 0U) {
      Check(filter.cutoffLevel() <= previous,
            "cutoff should not grow as ratio grows");
    }
    previous = filter.cutoffLevel();
    for (const std::string& key : keys) {
      Check(filter.LookupKey(key), "cutoff test rejected existing key");
    }
  }
}

void TestMultiLevelDense() {
  std::vector<std::string> keys;
  keys.reserve(128U * 128U * 4U);
  for (std::uint32_t a = 0U; a < 128U; ++a) {
    for (std::uint32_t b = 0U; b < 128U; ++b) {
      for (std::uint32_t c = 0U; c < 4U; ++c) {
        std::string key;
        key.push_back(ToChar(static_cast<std::uint8_t>(a)));
        key.push_back(ToChar(static_cast<std::uint8_t>(b)));
        key.push_back(ToChar(static_cast<std::uint8_t>(c)));
        keys.push_back(std::move(key));
      }
    }
  }
  const std::vector<std::string> sorted = MakeKeys(std::move(keys));
  surf::SuRF filter(sorted,
                    MakeOptions(surf::SuffixMode::kReal, 8U, 2U, 1U));
  Check(filter.cutoffLevel() >= 2U,
        "structured dataset did not exercise multi-level dense encoding");
  surf::SuRF sparse_heavy(
      sorted, MakeOptions(surf::SuffixMode::kReal, 8U, 2U, 64U));
  Check(sparse_heavy.cutoffLevel() < filter.cutoffLevel(),
        "larger sparse_dense_ratio did not reduce dense levels");
  for (const std::string& key : sorted) {
    Check(filter.LookupKey(key), "multi-level dense rejected existing key");
  }
  std::mt19937 engine(424242U);
  std::uniform_int_distribution<std::size_t> key_dist(0U, sorted.size() - 2U);
  for (std::size_t i = 0; i < 2000U; ++i) {
    const std::size_t index = key_dist(engine);
    Check(filter.LookupRange(sorted[index], true, sorted[index + 1U], false),
          "multi-level dense range false negative");
    Check(filter.MoveToKeyGreaterThan(sorted[index], true, nullptr),
          "multi-level dense move false negative");
  }
  Check(filter.ApproximateCount(sorted.front(), sorted.back()) == sorted.size(),
        "multi-level dense count mismatch");
  std::cout << "multi-level dense: cutoff=" << filter.cutoffLevel()
            << " max_depth=" << filter.maxDepth()
            << " memory=" << filter.memoryUsage() << " bytes\n";

  std::vector<std::string> prefix_raw;
  prefix_raw.push_back(std::string("a"));
  for (std::uint32_t b = 0U; b < 256U; ++b) {
    for (std::uint32_t c = 0U; c < 4U; ++c) {
      std::string key("a");
      key.push_back(ToChar(static_cast<std::uint8_t>(b)));
      key.push_back(ToChar(static_cast<std::uint8_t>(c)));
      prefix_raw.push_back(std::move(key));
    }
  }
  const std::vector<std::string> prefix_keys = MakeKeys(std::move(prefix_raw));
  surf::SuRF prefix_filter(
      prefix_keys, MakeOptions(surf::SuffixMode::kNone, 8U, 2U, 1U));
  Check(prefix_filter.cutoffLevel() >= 2U,
        "dense prefix-key dataset did not use dense level 2");
  Check(prefix_filter.LookupKey("a"), "dense internal prefix key rejected");
  for (const std::string& key : prefix_keys) {
    Check(prefix_filter.LookupKey(key), "dense prefix dataset rejected key");
  }
  Check(prefix_filter.ApproximateCount(prefix_keys.front(), prefix_keys.back()) ==
            prefix_keys.size(),
        "dense prefix dataset count mismatch");
}

void TestPrefixChain() {
  std::vector<std::string> raw;
  for (std::uint32_t length = 0U; length <= 80U; ++length) {
    raw.push_back(std::string(length, 'p'));
  }
  for (std::uint32_t length = 0U; length <= 40U; ++length) {
    std::string key(length, 'p');
    key.push_back(ToChar(0x00U));
    raw.push_back(std::move(key));
  }
  for (std::uint32_t length = 0U; length <= 40U; ++length) {
    std::string key(length, 'p');
    key.push_back(ToChar(0xFFU));
    raw.push_back(std::move(key));
  }
  const std::vector<std::string> keys = MakeKeys(std::move(raw));
  const surf::Options modes[] = {
      MakeOptions(surf::SuffixMode::kNone, 8U, 2U, 8U),
      MakeOptions(surf::SuffixMode::kHash, 8U, 2U, 8U),
      MakeOptions(surf::SuffixMode::kReal, 8U, 4U, 8U)};
  for (const surf::Options& options : modes) {
    surf::SuRF filter(keys, options);
    for (const std::string& key : keys) {
      Check(filter.LookupKey(key), "prefix-chain key rejected");
      Check(filter.LookupRange(key, true, key, true),
            "prefix-chain singleton range rejected");
    }
    Check(filter.ApproximateCount(keys.front(), keys.back()) == keys.size(),
          "prefix-chain count mismatch");
  }
}

void TestRejectsBadInput() {
  std::vector<std::string> unsorted = {
      std::string("b"), std::string("a")};
  bool threw = false;
  try {
    surf::SuRF filter(unsorted);
    (void)filter;
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  Check(threw, "unsorted keys were not rejected");

  std::vector<std::string> duplicate = {
      std::string("a"), std::string("a")};
  threw = false;
  try {
    surf::SuRF filter(duplicate);
    (void)filter;
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  Check(threw, "duplicate keys were not rejected");
}

}  // namespace

int main() {
  try {
    TestBitVector();
    TestPrefixAndEdgeKeys();

    const std::vector<std::string> random_keys = RandomKeys(1200U, true);
    const surf::Options options[] = {
        MakeOptions(surf::SuffixMode::kNone, 8U, 2U, 4U),
        MakeOptions(surf::SuffixMode::kNone, 8U, 2U, 64U),
        MakeOptions(surf::SuffixMode::kHash, 8U, 2U, 16U),
        MakeOptions(surf::SuffixMode::kHash, 32U, 2U, 64U),
        MakeOptions(surf::SuffixMode::kReal, 8U, 1U, 16U),
        MakeOptions(surf::SuffixMode::kReal, 8U, 8U, 64U)};
    const char* labels[] = {
        "base-r4", "base-r64", "hash-8", "hash-32", "real-1", "real-8"};
    for (std::size_t i = 0U; i < sizeof(options) / sizeof(options[0]); ++i) {
      TestZeroFalseNegatives(random_keys, options[i], labels[i]);
    }

    TestFalsePositiveRates();
    TestRangeFalsePositiveRates();
    TestCutoffConfiguration();
    TestMultiLevelDense();
    TestPrefixChain();
    TestRejectsBadInput();
    std::cout << "all tests passed\n";
    return EXIT_SUCCESS;
  } catch (const std::exception& error) {
    std::cerr << "test failure: " << error.what() << "\n";
    return EXIT_FAILURE;
  }
}
