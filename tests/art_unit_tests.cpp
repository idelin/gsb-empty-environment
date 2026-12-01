#include "art/adaptive_radix_tree.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::cerr << "CHECK failed: " << expression << " at " << file << ':'
                  << line << '\n';
        ++g_failures;
    }
}

#define CHECK(condition) \
    check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

std::string bytes(std::initializer_list<int> values) {
    std::string key;
    key.reserve(values.size());
    for (int value : values) {
        key.push_back(static_cast<char>(static_cast<unsigned char>(value)));
    }
    return key;
}

int byte_compare(std::string_view left, std::string_view right) {
    const std::size_t common = std::min(left.size(), right.size());
    if (common != 0) {
        const int result = std::memcmp(left.data(), right.data(), common);
        if (result != 0) {
            return result;
        }
    }
    if (left.size() < right.size()) {
        return -1;
    }
    if (left.size() > right.size()) {
        return 1;
    }
    return 0;
}

struct ByteLess {
    bool operator()(const std::string& left, const std::string& right) const {
        return byte_compare(left, right) < 0;
    }
};

void expect_ordered_keys(const art::AdaptiveRadixTree& tree,
                         const std::vector<std::string>& expected) {
    std::vector<std::string> sorted = expected;
    std::sort(sorted.begin(), sorted.end(), ByteLess{});
    std::vector<art::Entry> actual = tree.all();
    CHECK(actual.size() == sorted.size());
    const std::size_t count = std::min(actual.size(), sorted.size());
    for (std::size_t i = 0; i < count; ++i) {
        CHECK(byte_compare(actual[i].key, sorted[i]) == 0);
        if (byte_compare(actual[i].key, sorted[i]) != 0) {
            std::cerr << "  order mismatch at " << i << ": expected "
                      << sorted[i].size() << " bytes, got "
                      << actual[i].key.size() << " bytes\n";
        }
    }
}

void test_basic_crud() {
    art::AdaptiveRadixTree tree;
    std::uint64_t value = 999;
    CHECK(tree.empty());
    CHECK(!tree.get("missing", value));
    CHECK(value == 999);

    CHECK(tree.insert("alpha", 1));
    CHECK(!tree.insert("alpha", 2));
    CHECK(tree.size() == 1);
    CHECK(tree.get("alpha", value));
    CHECK(value == 1);

    CHECK(tree.upsert("alpha", 2));
    CHECK(tree.get("alpha", value));
    CHECK(value == 2);

    CHECK(tree.insert("beta", 3));
    CHECK(tree.get("beta", value));
    CHECK(value == 3);
    CHECK(tree.size() == 2);

    CHECK(tree.erase("alpha"));
    CHECK(!tree.get("alpha", value));
    CHECK(tree.get("beta", value));
    CHECK(value == 3);
    CHECK(!tree.erase("alpha"));
    CHECK(tree.erase("beta"));
    CHECK(tree.empty());
    CHECK(tree.debug_stats().entries == 0);
}

void test_prefix_and_binary_keys() {
    art::AdaptiveRadixTree tree;
    const std::string empty;
    const std::string a = "a";
    const std::string ab = "ab";
    const std::string abc = "abc";
    const std::string abcd = "abcd";
    const std::string b = "b";
    const std::string nul = bytes({0});
    const std::string nul_a = bytes({0, 'a'});
    const std::string a_nul_b = bytes({'a', 0, 'b'});
    const std::string long_common(24, 'x');
    const std::string long_a = long_common + "a";
    const std::string long_b = long_common + "b";
    const std::string long_diverge =
        std::string(18, 'x') + bytes({'y'});

    const std::vector<std::string> keys = {
        empty, a, ab, abc, abcd, b, nul, nul_a, a_nul_b,
        long_common, long_a, long_b, long_diverge};

    for (std::uint64_t i = 0; i < keys.size(); ++i) {
        CHECK(tree.insert(keys[i], i + 1));
    }
    CHECK(tree.size() == keys.size());

    for (std::uint64_t i = 0; i < keys.size(); ++i) {
        std::uint64_t value = 0;
        CHECK(tree.get(keys[i], value));
        CHECK(value == i + 1);
    }

    std::uint64_t missing_value = 0;
    CHECK(!tree.get("abx", missing_value));
    CHECK(!tree.get(std::string("ab\0", 3), missing_value));

    const std::vector<art::Entry> ab_prefix = tree.prefix_scan("ab");
    CHECK(ab_prefix.size() == 3);
    if (ab_prefix.size() == 3) {
        CHECK(ab_prefix[0].key == "ab");
        CHECK(ab_prefix[1].key == "abc");
        CHECK(ab_prefix[2].key == "abcd");
        CHECK(ab_prefix[0].value == 3);
        CHECK(ab_prefix[1].value == 4);
        CHECK(ab_prefix[2].value == 5);
    }

    const std::vector<art::Entry> a_prefix = tree.prefix_scan("a");
    std::vector<std::string> expected_a = {a, a_nul_b, ab, abc, abcd};
    CHECK(a_prefix.size() == expected_a.size());
    for (std::size_t i = 0; i < std::min(a_prefix.size(), expected_a.size()); ++i) {
        CHECK(a_prefix[i].key == expected_a[i]);
    }

    const std::vector<art::Entry> nul_prefix = tree.prefix_scan(nul);
    CHECK(nul_prefix.size() == 2);
    if (nul_prefix.size() == 2) {
        CHECK(nul_prefix[0].key == nul);
        CHECK(nul_prefix[1].key == nul_a);
    }

    const std::vector<art::Entry> long_prefix = tree.prefix_scan(long_common);
    CHECK(long_prefix.size() == 3);
    if (long_prefix.size() == 3) {
        CHECK(long_prefix[0].key == long_common);
        CHECK(long_prefix[1].key == long_a);
        CHECK(long_prefix[2].key == long_b);
    }

    expect_ordered_keys(tree, keys);

    const std::vector<art::Entry> range =
        tree.range_scan(std::string("aa"), std::string("b"));
    for (const art::Entry& entry : range) {
        CHECK(byte_compare(entry.key, "aa") >= 0);
        CHECK(byte_compare(entry.key, "b") < 0);
    }
    CHECK(!range.empty());

    for (const std::string& key : keys) {
        CHECK(tree.erase(key));
    }
    CHECK(tree.empty());
    CHECK(tree.all().empty());
}

void test_full_node_gradient() {
    art::AdaptiveRadixTree tree;
    std::vector<std::string> one_byte_keys;
    one_byte_keys.reserve(256);
    for (int byte = 0; byte < 256; ++byte) {
        one_byte_keys.push_back(bytes({byte}));
    }

    CHECK(tree.insert(one_byte_keys[0], 1000));
    CHECK(tree.debug_stats().leaves == 1);

    for (int byte = 1; byte < 256; ++byte) {
        CHECK(tree.insert(one_byte_keys[byte], static_cast<std::uint64_t>(byte + 1)));
    }
    CHECK(tree.size() == 256);

    art::DebugStats stats = tree.debug_stats();
    CHECK(stats.node4 == 0);
    CHECK(stats.node16 == 0);
    CHECK(stats.node48 == 0);
    CHECK(stats.node256 == 1);
    CHECK(stats.leaves == 256);

    for (int byte = 0; byte < 256; ++byte) {
        std::uint64_t value = 0;
        CHECK(tree.get(one_byte_keys[byte], value));
        const std::uint64_t expected =
            byte == 0 ? 1000ULL : static_cast<std::uint64_t>(byte + 1);
        CHECK(value == expected);
    }

    const std::vector<art::Entry> ordered = tree.all();
    CHECK(ordered.size() == 256);
    for (int byte = 0; byte < 256; ++byte) {
        CHECK(ordered[static_cast<std::size_t>(byte)].key == one_byte_keys[byte]);
    }

    const std::vector<art::Entry> range_10_20 =
        tree.range_scan(bytes({10}), bytes({20}));
    CHECK(range_10_20.size() == 10);
    for (std::size_t i = 0; i < range_10_20.size(); ++i) {
        CHECK(range_10_20[i].key == bytes({10 + static_cast<int>(i)}));
    }

    for (int byte = 255; byte >= 48; --byte) {
        CHECK(tree.erase(one_byte_keys[byte]));
    }
    stats = tree.debug_stats();
    CHECK(tree.size() == 48);
    CHECK(stats.node256 == 0);
    CHECK(stats.node48 == 1);
    CHECK(stats.node16 == 0);
    CHECK(stats.node4 == 0);

    for (int byte = 47; byte >= 16; --byte) {
        CHECK(tree.erase(one_byte_keys[byte]));
    }
    stats = tree.debug_stats();
    CHECK(tree.size() == 16);
    CHECK(stats.node48 == 0);
    CHECK(stats.node16 == 1);
    CHECK(stats.node4 == 0);

    for (int byte = 15; byte >= 3; --byte) {
        CHECK(tree.erase(one_byte_keys[byte]));
    }
    stats = tree.debug_stats();
    CHECK(tree.size() == 3);
    CHECK(stats.node16 == 0);
    CHECK(stats.node4 == 1);

    for (int byte = 2; byte >= 1; --byte) {
        CHECK(tree.erase(one_byte_keys[byte]));
    }
    stats = tree.debug_stats();
    CHECK(tree.size() == 1);
    CHECK(stats.node4 == 0);
    CHECK(stats.node16 == 0);
    CHECK(stats.node48 == 0);
    CHECK(stats.node256 == 0);
    CHECK(stats.leaves == 1);

    CHECK(tree.erase(one_byte_keys[0]));
    CHECK(tree.empty());
    stats = tree.debug_stats();
    CHECK(stats.leaves == 0);
    CHECK(stats.node4 == 0);
    CHECK(stats.node16 == 0);
    CHECK(stats.node48 == 0);
    CHECK(stats.node256 == 0);
}

void test_random_differential() {
    art::AdaptiveRadixTree tree;
    std::map<std::string, std::uint64_t, ByteLess> oracle;
    std::mt19937_64 rng(0xA71234ULL);

    constexpr std::size_t key_count = 3000;
    std::vector<std::string> keys;
    keys.reserve(key_count);
    for (std::size_t i = 0; i < key_count; ++i) {
        const std::size_t length = 1 + rng() % 9;
        std::string key;
        key.resize(length);
        for (char& byte : key) {
            byte = static_cast<char>(rng() % 9);
        }
        keys.push_back(key);
        const std::uint64_t value = static_cast<std::uint64_t>(i + 1);
        oracle[key] = value;
        CHECK(tree.upsert(key, value));
    }

    expect_ordered_keys(tree, [&] {
        std::vector<std::string> result;
        result.reserve(oracle.size());
        for (const auto& [key, value] : oracle) {
            (void)value;
            result.push_back(key);
        }
        return result;
    }());

    for (const auto& [key, value] : oracle) {
        std::uint64_t actual = 0;
        CHECK(tree.get(key, actual));
        CHECK(actual == value);
    }

    std::uniform_int_distribution<std::size_t> pick(0, keys.size() - 1);
    for (std::size_t round = 0; round < 1800; ++round) {
        const std::string& key = keys[pick(rng)];
        if ((rng() & 1U) != 0 && oracle.find(key) != oracle.end()) {
            oracle.erase(key);
            CHECK(tree.erase(key));
        } else {
            const std::uint64_t value = static_cast<std::uint64_t>(rng());
            oracle[key] = value;
            CHECK(tree.upsert(key, value));
        }
    }

    std::vector<std::string> remaining;
    remaining.reserve(oracle.size());
    for (const auto& [key, value] : oracle) {
        remaining.push_back(key);
        std::uint64_t actual = 0;
        CHECK(tree.get(key, actual));
        CHECK(actual == value);
    }
    expect_ordered_keys(tree, remaining);

    const std::vector<art::Entry> scanned = tree.prefix_scan("");
    CHECK(scanned.size() == oracle.size());
    for (const art::Entry& entry : scanned) {
        auto it = oracle.find(entry.key);
        CHECK(it != oracle.end());
        if (it != oracle.end()) {
            CHECK(it->second == entry.value);
        }
    }
}

void test_long_running_ebr_and_clear() {
    art::AdaptiveRadixTree tree;
    for (int round = 0; round < 200; ++round) {
        const std::string prefix = "round-" + std::to_string(round) + "-";
        for (int i = 0; i < 100; ++i) {
            CHECK(tree.insert(prefix + std::to_string(i),
                              static_cast<std::uint64_t>(round * 1000 + i)));
        }
        for (int i = 0; i < 100; i += 2) {
            CHECK(tree.erase(prefix + std::to_string(i)));
        }
    }
    CHECK(tree.size() == 10000);
    const art::DebugStats stats = tree.debug_stats();
    CHECK(stats.node4 + stats.node16 + stats.node48 + stats.node256 > 0);
    tree.clear();
    CHECK(tree.empty());
    CHECK(tree.debug_stats().entries == 0);
}

} // namespace

int main() {
    test_basic_crud();
    test_prefix_and_binary_keys();
    test_full_node_gradient();
    test_random_differential();
    test_long_running_ebr_and_clear();

    if (g_failures == 0) {
        std::cout << "art_unit_tests: all tests passed\n";
        return 0;
    }
    std::cerr << "art_unit_tests: " << g_failures << " check(s) failed\n";
    return 1;
}
