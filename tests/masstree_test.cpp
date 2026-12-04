#include "masstree/masstree.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

#define MT_CHECK(condition)                                                         \
    do {                                                                             \
        if (!(condition)) {                                                          \
            std::cerr << "MT_CHECK failed: " #condition << " at " << __FILE__ << ':' \
                      << __LINE__ << '\n';                                            \
            std::abort();                                                            \
        }                                                                            \
    } while (0)

class Rng {
public:
    explicit Rng(std::uint64_t seed) : state_(seed == 0U ? 1ULL : seed) {}

    std::uint32_t next_u32() {
        std::uint64_t x = state_;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        state_ = x;
        return static_cast<std::uint32_t>(x >> 32);
    }

    std::string random_bytes(std::size_t length) {
        std::string result;
        result.reserve(length);
        for (std::size_t i = 0; i < length; ++i) {
            result.push_back(static_cast<char>(next_u32() & 0xFFU));
        }
        return result;
    }

private:
    std::uint64_t state_;
};

using Tree = masstree::Masstree<int>;
using ExpectedMap = std::map<std::string, int>;
using ItemVector = std::vector<std::pair<std::string, int>>;

void expect_map(const Tree& tree, const ExpectedMap& expected) {
    const ItemVector actual = tree.scan_all();
    MT_CHECK(actual.size() == expected.size());
    MT_CHECK(tree.size() == expected.size());
    std::size_t index = 0;
    for (const auto& [key, value] : expected) {
        MT_CHECK(index < actual.size());
        MT_CHECK(actual[index].first == key);
        MT_CHECK(actual[index].second == value);
        ++index;
    }
}

void expect_range(const Tree& tree, const ExpectedMap& expected,
                  std::string_view lower, std::string_view upper) {
    const ItemVector actual = tree.scan_range(lower, upper);
    const std::string lower_key(lower);
    const std::string upper_key(upper);
    const auto first = expected.lower_bound(lower_key);
    const auto last = expected.lower_bound(upper_key);
    ItemVector wanted;
    wanted.reserve(static_cast<std::size_t>(std::distance(first, last)));
    for (auto it = first; it != last; ++it) {
        wanted.emplace_back(it->first, it->second);
    }
    MT_CHECK(actual == wanted);
}

void expect_prefix(const Tree& tree, const ExpectedMap& expected,
                   std::string_view prefix) {
    const ItemVector actual = tree.scan_prefix(prefix);
    ItemVector wanted;
    for (const auto& [key, value] : expected) {
        if (key.size() >= prefix.size() &&
            std::string_view(key).substr(0, prefix.size()) == prefix) {
            wanted.emplace_back(key, value);
        }
    }
    MT_CHECK(actual == wanted);
}

void test_basic_nodes_prefix_binary_and_erase() {
    Tree tree;
    ExpectedMap expected;

    const auto add = [&](const std::string& key, int value) {
        tree.put(key, value);
        expected[key] = value;
    };

    add("", 0);
    add("a", 1);
    add("abc", 2);
    add("abcdefgh", 3);
    add("abcdefgh123", 4);
    add("abcdefghijklmnop", 5);
    add(std::string("abcdefgh\0binary", 14), 6);
    add("url:https://example.com/a", 10);
    add("url:https://example.com/b", 11);
    add(std::string("a\0b", 3), 20);
    add(std::string("a\0c", 3), 21);
    add(std::string("\0\0\0", 3), 22);
    add(std::string("\xff\xfe\xfd", 3), 23);

    expect_map(tree, expected);
    MT_CHECK(tree.get("abc").value() == 2);
    MT_CHECK(tree.get("abcdefgh").value() == 3);
    MT_CHECK(tree.get("abcdefgh123").value() == 4);
    MT_CHECK(tree.get(std::string("abcdefgh\0binary", 14)).value() == 6);
    MT_CHECK(tree.get(std::string("a\0b", 3)).value() == 20);
    MT_CHECK(tree.get(std::string("\xff\xfe\xfd", 3)).value() == 23);
    MT_CHECK(!tree.get("missing-key").has_value());

    tree.put("abc", 202);
    expected["abc"] = 202;
    tree.put(std::string("a\0b", 3), 220);
    expected[std::string("a\0b", 3)] = 220;
    expect_map(tree, expected);

    expect_range(tree, expected, "", "a");
    expect_range(tree, expected, "a", "b");
    expect_range(tree, expected, "abc", "abcdefgh");
    expect_range(tree, expected, "abc", "abcdefgh\0");
    expect_range(tree, expected, "abcdefgh", "abcdefgh123");
    expect_range(tree, expected, "url:https://example.com/a",
                 "url:https://example.com/b");
    expect_prefix(tree, expected, "abcdefgh");
    expect_prefix(tree, expected, "url:https://example.com/");
    expect_prefix(tree, expected, std::string("a\0", 2));

    MT_CHECK(tree.erase("abcdefgh123"));
    expected.erase("abcdefgh123");
    MT_CHECK(!tree.erase("abcdefgh123"));

    MT_CHECK(tree.erase("abcdefgh"));
    expected.erase("abcdefgh");
    MT_CHECK(tree.get("abcdefgh") == std::nullopt);
    MT_CHECK(tree.get("abcdefghijklmnop").value() == 5);

    MT_CHECK(tree.erase(std::string("a\0b", 3)));
    expected.erase(std::string("a\0b", 3));
    MT_CHECK(tree.erase(""));
    expected.erase("");
    expect_map(tree, expected);
    expect_range(tree, expected, "", "z");
}

void test_deep_common_prefix_and_prefix_containment() {
    Tree tree;
    ExpectedMap expected;
    const std::string common(1024, 'P');

    for (int i = 0; i < 500; ++i) {
        const std::string key = common + std::to_string(i);
        const int value = 1000 + i;
        tree.put(key, value);
        expected[key] = value;
    }

    for (std::size_t length = 0; length <= common.size(); length += 8U) {
        const std::string prefix_key = common.substr(0, length);
        tree.put(prefix_key, static_cast<int>(length));
        expected[prefix_key] = static_cast<int>(length);
    }
    tree.put(common.substr(0, 7), 707);
    expected[common.substr(0, 7)] = 707;

    expect_map(tree, expected);
    for (int i = 0; i < 500; ++i) {
        const std::string key = common + std::to_string(i);
        MT_CHECK(tree.get(key).value() == 1000 + i);
    }
    for (std::size_t length = 0; length <= common.size(); length += 8U) {
        const std::string key = common.substr(0, length);
        MT_CHECK(tree.get(key).value() == static_cast<int>(length));
    }
    MT_CHECK(tree.get(common.substr(0, 7)).value() == 707);

    const ItemVector with_common_prefix = tree.scan_prefix(common);
    MT_CHECK(with_common_prefix.size() == 501U);
    expect_range(tree, expected, common, common + "~");
}

void test_random_binary_differential_and_erase() {
    Rng rng(0x9e3779b97f4a7c15ULL);
    Tree tree;
    ExpectedMap expected;
    std::vector<std::string> inserted_keys;
    inserted_keys.reserve(20000);

    for (int i = 0; i < 20000; ++i) {
        const std::size_t length = static_cast<std::size_t>(rng.next_u32() % 48U);
        std::string key = rng.random_bytes(length);
        tree.put(key, i);
        expected[key] = i;
        inserted_keys.push_back(key);
    }

    expect_map(tree, expected);

    for (int round = 0; round < 200; ++round) {
        std::string lower = rng.random_bytes(
            static_cast<std::size_t>(rng.next_u32() % 24U));
        std::string upper = rng.random_bytes(
            static_cast<std::size_t>(rng.next_u32() % 24U));
        if (lower > upper) {
            lower.swap(upper);
        }
        expect_range(tree, expected, lower, upper);
    }

    for (int round = 0; round < 80; ++round) {
        const std::string prefix = rng.random_bytes(
            static_cast<std::size_t>(rng.next_u32() % 18U));
        expect_prefix(tree, expected, prefix);
    }

    for (int i = 0; i < 2000; ++i) {
        const std::string& key =
            inserted_keys[static_cast<std::size_t>(rng.next_u32()) %
                          inserted_keys.size()];
        const int value = 100000 + i;
        tree.put(key, value);
        expected[key] = value;
    }
    expect_map(tree, expected);

    for (int i = 0; i < 4000; ++i) {
        const std::string& key =
            inserted_keys[static_cast<std::size_t>(rng.next_u32()) %
                          inserted_keys.size()];
        auto it = expected.find(key);
        if (it != expected.end()) {
            MT_CHECK(tree.erase(key));
            expected.erase(it);
        }
    }
    expect_map(tree, expected);

    for (int round = 0; round < 100; ++round) {
        std::string lower = rng.random_bytes(
            static_cast<std::size_t>(rng.next_u32() % 32U));
        std::string upper = rng.random_bytes(
            static_cast<std::size_t>(rng.next_u32() % 32U));
        if (lower > upper) {
            lower.swap(upper);
        }
        expect_range(tree, expected, lower, upper);
    }
}

std::string deep_key(int id) {
    return "concurrent-url-prefix-" + std::to_string(id);
}

std::string flat_key(int id) {
    return "split-key-" + std::to_string(id) + "-tail";
}

void test_concurrent_readers_writers_and_splits() {
    constexpr int kWriterThreads = 12;
    constexpr int kKeysPerThread = 4000;
    constexpr int kTotal = kWriterThreads * kKeysPerThread;
    constexpr int kReaderThreads = 6;
    constexpr int kScannerThreads = 2;

    Tree tree;
    std::atomic<bool> stop_readers{false};
    std::atomic<int> scanner_rounds{0};

    std::vector<std::thread> readers;
    readers.reserve(kReaderThreads);
    for (int reader = 0; reader < kReaderThreads; ++reader) {
        readers.emplace_back([&, reader]() {
            Rng rng(0x1234567ULL + static_cast<std::uint64_t>(reader) * 0x9e3779b97f4a7c15ULL);
            while (!stop_readers.load(std::memory_order_acquire)) {
                const int family = static_cast<int>(rng.next_u32() % 2U);
                const int id = static_cast<int>(rng.next_u32() %
                                                 static_cast<std::uint32_t>(kTotal));
                const std::string key = family == 0 ? deep_key(id) : flat_key(id);
                const auto value = tree.get(key);
                if (value.has_value()) {
                    if (*value != id) {
                        std::cerr << "READ MISMATCH family=" << family
                                  << " id=" << id << " key=" << key
                                  << " actual=" << *value
                                  << " expected=" << id << '\n';
                        std::abort();
                    }
                }
                if ((rng.next_u32() & 63U) == 0U) {
                    std::this_thread::yield();
                }
            }
        });
    }

    std::vector<std::thread> scanners;
    scanners.reserve(kScannerThreads);
    for (int scanner = 0; scanner < kScannerThreads; ++scanner) {
        scanners.emplace_back([&, scanner]() {
            for (int round = 0; round < 4; ++round) {
                const ItemVector items = tree.scan_all();
                for (std::size_t i = 1; i < items.size(); ++i) {
                    MT_CHECK(items[i - 1].first < items[i].first);
                }
                scanner_rounds.fetch_add(1, std::memory_order_release);
                if (scanner == 0) {
                    std::this_thread::yield();
                }
            }
        });
    }

    std::vector<std::thread> writers;
    writers.reserve(kWriterThreads);
    const auto start = std::chrono::steady_clock::now();
    for (int thread = 0; thread < kWriterThreads; ++thread) {
        writers.emplace_back([&, thread]() {
            for (int i = 0; i < kKeysPerThread; ++i) {
                const int id = thread * kKeysPerThread + i;
                tree.put(deep_key(id), id);
                tree.put(flat_key(id), id);
            }
        });
    }

    for (std::thread& writer : writers) {
        writer.join();
    }
    stop_readers.store(true, std::memory_order_release);
    for (std::thread& reader : readers) {
        reader.join();
    }
    for (std::thread& scanner : scanners) {
        scanner.join();
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    std::cout << "Concurrent insert elapsed: " << elapsed.count() << " ms; nodes="
              << tree.node_count() << "; scanner rounds="
              << scanner_rounds.load() << '\n';

    ExpectedMap expected;
    for (int id = 0; id < kTotal; ++id) {
        expected[deep_key(id)] = id;
        expected[flat_key(id)] = id;
    }
    std::cout << "concurrent: verifying full map...\n" << std::flush;
    expect_map(tree, expected);
    std::cout << " ok\n" << std::flush;
    MT_CHECK(tree.size() == static_cast<std::size_t>(2 * kTotal));

    Rng verify_rng(0xabcdef1234567890ULL);
    for (int round = 0; round < 200; ++round) {
        int first = static_cast<int>(verify_rng.next_u32() %
                                     static_cast<std::uint32_t>(kTotal));
        int second = static_cast<int>(verify_rng.next_u32() %
                                     static_cast<std::uint32_t>(kTotal));
        if (first > second) {
            std::swap(first, second);
        }
        std::string deep_lower = deep_key(first);
        std::string deep_upper = deep_key(second);
        std::string flat_lower = flat_key(first);
        std::string flat_upper = flat_key(second);
        if (deep_lower > deep_upper) {
            deep_lower.swap(deep_upper);
        }
        if (flat_lower > flat_upper) {
            flat_lower.swap(flat_upper);
        }
        expect_range(tree, expected, deep_lower, deep_upper);
        expect_range(tree, expected, flat_lower, flat_upper);
    }
    std::cout << "concurrent: ranges ok\n" << std::flush;
    expect_prefix(tree, expected, "concurrent-url-prefix-");
    expect_prefix(tree, expected, "split-key-");
    std::cout << "concurrent: prefixes ok\n" << std::flush;
}

} // namespace

int main() {
    std::cout << "[1/4] basic...\n" << std::endl;
    test_basic_nodes_prefix_binary_and_erase();
    std::cout << "[2/4] deep prefix...\n" << std::endl;
    test_deep_common_prefix_and_prefix_containment();
    std::cout << "[3/4] random differential...\n" << std::endl;
    test_random_binary_differential_and_erase();
    std::cout << "[4/4] concurrency...\n" << std::endl;
    test_concurrent_readers_writers_and_splits();
    std::cout << "All Masstree tests passed\n";
    return 0;
}
