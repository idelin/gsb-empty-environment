#include "art/olc_art.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

void require(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

std::string bytes(std::initializer_list<int> values) {
  std::string result;
  result.reserve(values.size());
  for (int value : values) {
    result.push_back(static_cast<char>(static_cast<unsigned char>(value)));
  }
  return result;
}

int compare_bytes(const std::string& lhs, const std::string& rhs) {
  const std::size_t common = std::min(lhs.size(), rhs.size());
  for (std::size_t index = 0; index < common; ++index) {
    const auto left = static_cast<unsigned char>(lhs[index]);
    const auto right = static_cast<unsigned char>(rhs[index]);
    if (left != right) {
      return left < right ? -1 : 1;
    }
  }
  if (lhs.size() == rhs.size()) {
    return 0;
  }
  return lhs.size() < rhs.size() ? -1 : 1;
}

struct ByteLess {
  bool operator()(const std::string& lhs, const std::string& rhs) const {
    return compare_bytes(lhs, rhs) < 0;
  }
};

using Map = std::map<std::string, std::string, ByteLess>;
using Tree = art::AdaptiveRadixTree<std::string>;

void verify_equal(Tree& tree, const Map& expected) {
  require(tree.Validate(), "tree invariant check failed");
  require(tree.Size() == expected.size(), "size mismatch");
  const auto actual = tree.Scan();
  require(actual.size() == expected.size(), "scan size mismatch");
  auto expected_it = expected.begin();
  for (const auto& item : actual) {
    require(expected_it != expected.end(), "scan returned too many keys");
    require(item.first == expected_it->first, "scan key order mismatch");
    require(item.second == expected_it->second, "scan value mismatch");
    ++expected_it;
  }
  require(expected_it == expected.end(), "scan returned too few keys");
}

void test_binary_prefixes() {
  Tree tree;
  Map expected;
  const std::vector<std::pair<std::string, std::string>> entries = {
      {std::string(), "empty"},
      {bytes({0}), "nul"},
      {bytes({0, 0}), "nul-nul"},
      {bytes({0, 1}), "nul-one"},
      {bytes({0, 1, 0}), "nul-one-nul"},
      {"a", "a"},
      {std::string("a\0", 2U), "a-nul"},
      {std::string("a\0b", 3U), "a-nul-b"},
      {"ab", "ab"},
      {"abc", "abc"},
      {"app", "app"},
      {"apple", "apple"},
      {std::string("app\0le", 6U), "app-nul-le"},
      {bytes({0xFF}), "ff"},
      {bytes({0xFF, 0}), "ff-nul"},
      {bytes({0xFF, 0xFF, 0xFF}), "ffffff"},
  };

  for (const auto& entry : entries) {
    if (!tree.Insert(entry.first, entry.second)) {
      std::cerr << "duplicate during binary test, key size "
                << entry.first.size() << '\n';
      require(false, "new key was reported old");
    }
    expected[entry.first] = entry.second;
    verify_equal(tree, expected);
  }

  require(!tree.Insert("app", "new-app"), "duplicate insert reported new");
  expected["app"] = "new-app";
  verify_equal(tree, expected);

  require(tree.Update("apple", "updated-apple"), "update failed");
  expected["apple"] = "updated-apple";
  require(!tree.Update("missing", "x"), "missing update succeeded");
  verify_equal(tree, expected);

  for (const auto& entry : entries) {
    auto value = tree.Get(entry.first);
    require(value.has_value(), "binary key disappeared");
  }

  const auto prefixed = tree.ScanPrefix("app");
  require(prefixed.size() == 3U, "prefix scan count");
  require(prefixed[0].first == "app", "prefix scan order");

  const std::vector<std::string> remove_order = {
      "app", "apple", std::string("app\0le", 6U),
      std::string("a\0b", 3U), std::string("a\0", 2U), "a", "ab", "abc",
      bytes({0, 1, 0}), bytes({0, 1}), bytes({0, 0}), bytes({0}),
      bytes({0xFF, 0xFF, 0xFF}), bytes({0xFF, 0}), bytes({0xFF}),
      std::string()};
  for (const std::string& key : remove_order) {
    require(tree.Erase(key), "erase failed");
    expected.erase(key);
    verify_equal(tree, expected);
  }
  require(tree.Empty(), "tree not empty after removing all keys");
}

void test_node_resize_ladder() {
  Tree tree;
  Map expected;
  for (int byte = 0; byte <= 255; ++byte) {
    const std::string key = bytes({byte});
    require(tree.Insert(key, std::to_string(byte)), "ladder insert failed");
    expected[key] = std::to_string(byte);
    require(tree.Validate(), "ladder invariant after insert");
    if (byte == 3) {
      require(tree.RootKind() == art::detail::NodeKind::kNode4,
              "expected Node4");
    }
    if (byte == 4) {
      require(tree.RootKind() == art::detail::NodeKind::kNode16,
              "expected Node16");
    }
    if (byte == 16) {
      require(tree.RootKind() == art::detail::NodeKind::kNode48,
              "expected Node48");
    }
    if (byte == 48) {
      require(tree.RootKind() == art::detail::NodeKind::kNode256,
              "expected Node256");
    }
  }
  verify_equal(tree, expected);

  for (int byte = 255; byte >= 0; --byte) {
    const std::string key = bytes({byte});
    require(tree.Erase(key), "ladder erase failed");
    expected.erase(key);
    if (byte == 49) {
      require(tree.RootKind() == art::detail::NodeKind::kNode256,
              "Node256 shrank too early");
    }
    if (byte == 48) {
      require(tree.RootKind() == art::detail::NodeKind::kNode48,
              "expected Node48 after shrink");
    }
    if (byte == 16) {
      require(tree.RootKind() == art::detail::NodeKind::kNode16,
              "expected Node16 after shrink");
    }
    if (byte == 4) {
      require(tree.RootKind() == art::detail::NodeKind::kNode4,
              "expected Node4 after shrink");
    }
    if ((byte % 37) == 0) {
      verify_equal(tree, expected);
    }
  }
  verify_equal(tree, expected);
}

void test_long_prefix_split_and_merge() {
  Tree tree;
  Map expected;
  std::string shared(4096U, 'x');
  shared[11] = '\0';
  shared[2047] = static_cast<char>(0xFF);

  const std::vector<std::string> keys = {
      shared,
      shared + "a",
      shared + "ab",
      shared + "b",
      shared + bytes({0}),
      shared + bytes({0xFF}),
      shared.substr(0U, shared.size() - 1U),
      shared.substr(0U, 17U),
      "short",
      "shorter",
  };

  for (std::size_t index = 0; index < keys.size(); ++index) {
    require(tree.Insert(keys[index], std::to_string(index)),
            "long-prefix insert failed");
    expected[keys[index]] = std::to_string(index);
    require(tree.Validate(), "long-prefix invariant");
  }
  verify_equal(tree, expected);

  for (std::size_t index = 0; index < keys.size(); index += 2U) {
    require(tree.Erase(keys[index]), "long-prefix erase failed");
    expected.erase(keys[index]);
    require(tree.Validate(), "long-prefix merge invariant");
  }
  verify_equal(tree, expected);
}

std::string random_key(std::mt19937_64& random, std::size_t max_size) {
  std::uniform_int_distribution<std::size_t> length_distribution(0U, max_size);
  std::uniform_int_distribution<int> byte_distribution(0, 5);
  const std::size_t size = length_distribution(random);
  std::string key;
  key.reserve(size);
  for (std::size_t index = 0; index < size; ++index) {
    int value = byte_distribution(random);
    if (value == 5) {
      value = 255;
    }
    key.push_back(static_cast<char>(static_cast<unsigned char>(value)));
  }
  return key;
}

void test_randomized_against_map() {
  Tree tree;
  Map expected;
  std::mt19937_64 random(0xA11CE5EEDULL);

  for (std::size_t step = 0; step < 20000U; ++step) {
    const std::string key = random_key(random, 24U);
    const unsigned operation = static_cast<unsigned>(random() % 5U);
    if (operation <= 1U) {
      const std::string value =
          std::to_string(static_cast<unsigned long long>(random()));
      const bool inserted = tree.Insert(key, value);
      require(inserted == (expected.find(key) == expected.end()),
              "random insert return mismatch");
      expected[key] = value;
    } else if (operation == 2U) {
      const bool erased = tree.Erase(key);
      require(erased == (expected.erase(key) != 0U),
              "random erase return mismatch");
    } else if (operation == 3U) {
      auto actual = tree.Get(key);
      const auto found = expected.find(key);
      require(actual.has_value() == (found != expected.end()),
              "random get presence mismatch");
      if (actual.has_value()) {
        require(*actual == found->second, "random get value mismatch");
      }
    } else {
      const std::string value =
          std::to_string(static_cast<unsigned long long>(random()));
      const bool updated = tree.Update(key, value);
      const auto found = expected.find(key);
      require(updated == (found != expected.end()),
              "random update return mismatch");
      if (found != expected.end()) {
        found->second = value;
      }
    }

    if ((step % 211U) == 0U) {
      verify_equal(tree, expected);
    }
  }
  verify_equal(tree, expected);
}

void test_custom_value_and_callback_stop() {
  art::AdaptiveRadixTree<int> tree;
  for (int index = 0; index < 100; ++index) {
    require(tree.Insert(bytes({index}), index), "int insert");
  }
  require(tree.Validate(), "int tree invariant");
  std::vector<std::string> visited;
  const bool completed =
      tree.ForEach([&visited](const std::string& key, const int& value) {
        visited.push_back(key);
        return value < 7;
      });
  require(!completed, "callback stop was ignored");
  require(visited.size() == 8U, "callback stop count");
}

void test_ranges_and_clear() {
  Tree tree;
  const std::vector<std::string> keys = {
      std::string(), "a", "b", "c", "cc", "ccc", "d", bytes({0xFF}),
      bytes({0xFF, 0xFF})};
  for (std::size_t index = 0; index < keys.size(); ++index) {
    require(tree.Insert(keys[index], std::to_string(index)), "range insert");
  }

  const auto inclusive = tree.Scan("b", "cc");
  require(inclusive.size() == 3U, "inclusive range size");
  require(inclusive[0].first == "b" && inclusive[1].first == "c" &&
              inclusive[2].first == "cc",
          "inclusive range contents");

  const auto exclusive = tree.ScanExclusive("b", "cc");
  require(exclusive.size() == 2U, "exclusive range size");
  require(exclusive[0].first == "b" && exclusive[1].first == "c",
          "exclusive range contents");

  const auto prefixed = tree.ScanPrefix("c");
  require(prefixed.size() == 3U, "prefix range size");
  require(prefixed.front().first == "c" && prefixed.back().first == "ccc",
          "prefix range contents");

  const auto high_prefix = tree.ScanPrefix(bytes({0xFF}));
  require(high_prefix.size() == 2U, "0xff prefix range size");

  const auto everything = tree.Scan();
  require(everything.size() == keys.size(), "unbounded scan size");
  require(everything.front().first.empty(), "empty key must sort first");

  tree.Clear();
  require(tree.Empty(), "clear did not reset size");
  require(tree.Validate(), "clear invariant");
  require(tree.Scan().empty(), "clear left keys");
  require(tree.Insert("after-clear", "value"), "insert after clear");
  require(tree.Validate(), "tree reusable after clear");
}

void test_epoch_churn() {
  Tree tree;
  Map expected;
  for (int round = 0; round < 20; ++round) {
    for (int index = 0; index < 600; ++index) {
      const std::string key = bytes({round, index & 0xFF, (index >> 8) & 0xFF});
      require(tree.Insert(key, std::to_string(index)), "churn insert");
      expected[key] = std::to_string(index);
    }
    for (int index = 0; index < 600; ++index) {
      const std::string key = bytes({round, index & 0xFF, (index >> 8) & 0xFF});
      require(tree.Erase(key), "churn erase");
      expected.erase(key);
    }
  }
  verify_equal(tree, expected);
}

void test_concurrent_stress() {
  constexpr std::size_t kWriterThreads = 6U;
  constexpr std::size_t kReaders = 2U;
  constexpr std::size_t kKeysPerWriter = 2500U;

  Tree tree;
  for (int index = 0; index < 64; ++index) {
    require(tree.Insert(bytes({0xFE, index}), "stable"), "stable insert");
  }

  std::atomic<bool> start(false);
  std::atomic<bool> stop(false);
  std::atomic<std::size_t> failures(0U);

  std::vector<std::thread> readers;
  readers.reserve(kReaders);
  for (std::size_t reader = 0; reader < kReaders; ++reader) {
    readers.emplace_back([&, reader]() {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      std::mt19937_64 random(0x12345678ULL + reader);
      while (!stop.load(std::memory_order_acquire)) {
        for (int stable = 0; stable < 64; ++stable) {
          auto value = tree.Get(bytes({0xFE, stable}));
          if (!value.has_value() || *value != "stable") {
            failures.fetch_add(1U, std::memory_order_relaxed);
          }
        }
        const std::string lower = random_key(random, 3U);
        std::string upper = lower;
        upper.push_back(static_cast<char>(0xFF));
        std::string previous;
        bool have_previous = false;
        const bool scanned = tree.Scan(
            lower, upper,
            [&](const std::string& key, const std::string&) {
              if (compare_bytes(key, lower) < 0 ||
                  compare_bytes(key, upper) > 0) {
                failures.fetch_add(1U, std::memory_order_relaxed);
              }
              if (have_previous && compare_bytes(previous, key) >= 0) {
                failures.fetch_add(1U, std::memory_order_relaxed);
              }
              previous = key;
              have_previous = true;
              return true;
            });
        if (!scanned) {
          failures.fetch_add(1U, std::memory_order_relaxed);
        }
      }
    });
  }

  std::vector<std::thread> writers;
  writers.reserve(kWriterThreads);
  for (std::size_t writer = 0; writer < kWriterThreads; ++writer) {
    writers.emplace_back([&, writer]() {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      const auto writer_byte = static_cast<unsigned char>(writer + 1U);
      for (std::size_t index = 0; index < kKeysPerWriter; ++index) {
        std::string key;
        key.push_back(static_cast<char>(writer_byte));
        key.push_back(static_cast<char>(
            static_cast<unsigned char>((index >> 24U) & 0xFFU)));
        key.push_back(static_cast<char>(
            static_cast<unsigned char>((index >> 16U) & 0xFFU)));
        key.push_back(static_cast<char>(
            static_cast<unsigned char>((index >> 8U) & 0xFFU)));
        key.push_back(static_cast<char>(
            static_cast<unsigned char>(index & 0xFFU)));
        key.push_back('\0');
        const std::string value = std::to_string(index);
        require(tree.Insert(key, value), "concurrent insert duplicate");
        if ((index % 5U) == 0U) {
          require(tree.Update(key, value + "-u"), "concurrent update");
        }
        if ((index % 7U) == 0U) {
          require(tree.Erase(key), "concurrent erase");
        }
        if ((index % 11U) == 0U) {
          require(tree.Upsert(key, value + "-r"), "concurrent reinsert");
        }
        if ((index % 97U) == 0U) {
          static_cast<void>(tree.Get(bytes({0xFE, 17})));
        }
      }
    });
  }

  start.store(true, std::memory_order_release);
  for (auto& writer : writers) {
    writer.join();
  }
  stop.store(true, std::memory_order_release);
  for (auto& reader : readers) {
    reader.join();
  }
  require(failures.load(std::memory_order_acquire) == 0U,
          "concurrent reader observed corruption");

  Map expected;
  for (int index = 0; index < 64; ++index) {
    expected[bytes({0xFE, index})] = "stable";
  }
  for (std::size_t writer = 0; writer < kWriterThreads; ++writer) {
    const auto writer_byte = static_cast<unsigned char>(writer + 1U);
    for (std::size_t index = 0; index < kKeysPerWriter; ++index) {
      std::string key;
      key.push_back(static_cast<char>(writer_byte));
      key.push_back(static_cast<char>(
          static_cast<unsigned char>((index >> 24U) & 0xFFU)));
      key.push_back(static_cast<char>(
          static_cast<unsigned char>((index >> 16U) & 0xFFU)));
      key.push_back(static_cast<char>(
          static_cast<unsigned char>((index >> 8U) & 0xFFU)));
      key.push_back(static_cast<char>(
          static_cast<unsigned char>(index & 0xFFU)));
      key.push_back('\0');
      std::string value = std::to_string(index);
      if ((index % 7U) == 0U && (index % 11U) != 0U) {
        continue;
      }
      if ((index % 11U) == 0U) {
        value += "-r";
      } else if ((index % 5U) == 0U) {
        value += "-u";
      }
      expected[key] = value;
    }
  }
  verify_equal(tree, expected);
}

void test_concurrent_same_keys() {
  constexpr std::size_t kWriters = 4U;
  constexpr std::size_t kOperations = 25000U;
  Tree tree;
  std::atomic<bool> start(false);
  std::atomic<bool> stop(false);
  std::atomic<std::size_t> reader_failures(0U);

  std::thread reader([&]() {
    while (!start.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    while (!stop.load(std::memory_order_acquire)) {
      std::string previous;
      bool have_previous = false;
      tree.ForEach([&](const std::string& key, const std::string&) {
        if (have_previous && compare_bytes(previous, key) >= 0) {
          reader_failures.fetch_add(1U, std::memory_order_relaxed);
        }
        previous = key;
        have_previous = true;
        return true;
      });
    }
  });

  std::vector<std::thread> writers;
  writers.reserve(kWriters);
  for (std::size_t writer = 0; writer < kWriters; ++writer) {
    writers.emplace_back([&, writer]() {
      std::mt19937_64 random(0xC0FFEEULL + writer);
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (std::size_t operation = 0; operation < kOperations; ++operation) {
        if ((operation % 4096U) == 0U) {
          tree.Clear();
        }
        const unsigned key_index =
            static_cast<unsigned>(random() % 600U);
        std::string key;
        key.push_back(static_cast<char>(
            static_cast<unsigned char>((key_index >> 8U) & 0xFFU)));
        key.push_back(static_cast<char>(
            static_cast<unsigned char>(key_index & 0xFFU)));
        const std::string value =
            std::to_string(writer) + ":" + std::to_string(operation);
        const unsigned action = static_cast<unsigned>(random() % 6U);
        if (action <= 2U) {
          static_cast<void>(tree.Insert(key, value));
        } else if (action == 3U) {
          static_cast<void>(tree.Update(key, value));
        } else if (action == 4U) {
          static_cast<void>(tree.Erase(key));
        } else {
          static_cast<void>(tree.Get(key));
        }
      }
    });
  }

  start.store(true, std::memory_order_release);
  for (auto& writer : writers) {
    writer.join();
  }
  stop.store(true, std::memory_order_release);
  reader.join();

  require(reader_failures.load(std::memory_order_acquire) == 0U,
          "same-key reader saw duplicate or unsorted keys");
  require(tree.Validate(), "same-key stress invalid tree");
  const auto rows = tree.Scan();
  for (std::size_t index = 1; index < rows.size(); ++index) {
    require(compare_bytes(rows[index - 1U].first, rows[index].first) < 0,
            "same-key final scan order");
  }
}

}  // namespace

int main() {
  try {
    test_binary_prefixes();
    test_node_resize_ladder();
    test_long_prefix_split_and_merge();
    test_randomized_against_map();
    test_custom_value_and_callback_stop();
    test_ranges_and_clear();
    test_epoch_churn();
    test_concurrent_stress();
    test_concurrent_same_keys();
    std::cout << "all ART tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "ART test failure: " << error.what() << '\n';
    return 1;
  }
}
