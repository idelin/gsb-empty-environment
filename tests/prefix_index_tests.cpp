#include "prefix_index.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace pi = prefix_index;
using pi::BinaryPrefixIndex;
using Key = std::vector<std::uint8_t>;

std::span<const std::uint8_t> span_of(const Key& key) {
    return {key.data(), key.size()};
}

std::span<const std::uint8_t> span_of(std::string_view key) {
    return pi::as_key(key);
}

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::abort();
    }
}

BinaryPrefixIndex::Match reference_lpm(const std::map<std::string, std::uint32_t>& reference,
                                       const Key& query) {
    BinaryPrefixIndex::Match result;
    const std::string_view q(reinterpret_cast<const char*>(query.data()), query.size());
    for (std::size_t len = query.size() + 1; len-- > 0;) {
        const auto it = reference.find(std::string(q.substr(0, len)));
        if (it != reference.end()) {
            result.found = true;
            result.value = it->second;
            result.length = static_cast<std::uint32_t>(len);
            break;
        }
    }
    return result;
}

void check_exact(const BinaryPrefixIndex& index,
                 const std::map<std::string, std::uint32_t>& reference,
                 const Key& key) {
    std::uint32_t value = 0;
    const std::string k(reinterpret_cast<const char*>(key.data()), key.size());
    const bool expected = reference.find(k) != reference.end();
    const bool actual = index.find(span_of(key), value);
    require(expected == actual, "exact presence mismatch");
    if (expected) {
        require(value == reference.at(k), "exact value mismatch");
    }
}

void check_lpm(const BinaryPrefixIndex& index,
               const std::map<std::string, std::uint32_t>& reference,
               const Key& query) {
    const auto expected = reference_lpm(reference, query);
    const auto actual = index.longest_prefix(span_of(query));
    require(actual.found == expected.found, "lpm presence mismatch");
    if (expected.found) {
        require(actual.value == expected.value, "lpm value mismatch");
        require(actual.length == expected.length, "lpm length mismatch");
    }
}

void basic_binary_and_prefix_tests() {
    BinaryPrefixIndex index;
    require(index.insert("", 7), "insert empty key");
    require(index.insert(std::string_view("a\0b", 3), 11), "insert embedded NUL");
    require(index.insert(std::string_view("a\0", 2), 12), "insert true prefix");
    require(index.insert(std::string_view("a\0bc", 4), 13), "insert extension");
    require(!index.insert(std::string_view("a\0b", 3), 21), "duplicate updates");
    require(index.size() == 4, "size after inserts");

    std::uint32_t value = 0;
    require(index.find("", value) && value == 7, "find empty");
    require(index.find(std::string_view("a\0b", 3), value) && value == 21, "find binary");
    require(index.find(std::string_view("a\0", 2), value) && value == 12, "find prefix key");
    require(index.find(std::string_view("a\0bc", 4), value) && value == 13, "find extension");
    require(!index.find(std::string_view("a", 1), value), "missing intermediate");

    auto m = index.longest_prefix(std::string_view("a\0xyz", 5));
    require(m.found && m.value == 12 && m.length == 2, "lpm binary prefix");
    m = index.longest_prefix(std::string_view("a\0bX", 4));
    require(m.found && m.value == 21 && m.length == 3, "lpm longest");
    m = index.route(std::string_view("zzz", 3));
    require(m.found && m.value == 7 && m.length == 0, "empty key is global fallback");

    require(index.erase(std::string_view("a\0b", 3)), "erase binary");
    require(!index.contains(std::string_view("a\0b", 3)), "erased binary absent");
    m = index.longest_prefix(std::string_view("a\0bX", 4));
    require(m.found && m.value == 12 && m.length == 2, "lpm after erase");
    require(index.erase(""), "erase empty key");
    m = index.longest_prefix(std::string_view("a\0bX", 4));
    require(m.found && m.value == 12 && m.length == 2, "lpm after empty erase");
}

void randomized_reference_test() {
    std::mt19937_64 rng(0x9e3779b97f4a7c15ull);
    BinaryPrefixIndex index;
    std::map<std::string, std::uint32_t> reference;
    std::vector<Key> history;
    history.reserve(40000);
    std::uint32_t next_value = 1;

    auto make_random_key = [&]() {
        const std::size_t len = rng() % 46;
        Key key(len);
        for (auto& b : key) b = static_cast<std::uint8_t>(rng() % 7);
        return key;
    };

    for (int step = 0; step < 50000; ++step) {
        Key key;
        const int action = static_cast<int>(rng() % 100);
        if (action < 35 || history.empty()) {
            if (!history.empty() && (rng() % 3) == 0) {
                key = history[rng() % history.size()];
                if (!key.empty() && (rng() % 2) == 0) key.pop_back();
                if (!key.empty() && (rng() % 3) == 0) {
                    key[rng() % key.size()] = static_cast<std::uint8_t>(rng() % 7);
                }
                key.push_back(static_cast<std::uint8_t>(rng() % 7));
            } else {
                key = make_random_key();
            }
            history.push_back(key);
            const std::uint32_t value = next_value++;
            const std::string k(reinterpret_cast<const char*>(key.data()), key.size());
            const bool inserted = index.insert(span_of(key), value);
            require(inserted == (reference.find(k) == reference.end()),
                    "insert/update return mismatch");
            reference[k] = value;
        } else if (action < 55 && !history.empty()) {
            key = history[rng() % history.size()];
            const std::string k(reinterpret_cast<const char*>(key.data()), key.size());
            const bool erased = index.erase(span_of(key));
            require(erased == (reference.erase(k) != 0), "erase return mismatch");
        } else {
            key = make_random_key();
            if (!history.empty() && (rng() % 2)) {
                key = history[rng() % history.size()];
                if (!key.empty() && (rng() % 2)) key.resize(rng() % (key.size() + 1));
                if (!key.empty() && (rng() % 2)) key[rng() % key.size()] =
                    static_cast<std::uint8_t>(rng() % 7);
            }
        }

        check_exact(index, reference, key);
        check_lpm(index, reference, key);
        require(index.size() == reference.size(), "size mismatch");
    }

    require(index.size() == reference.size(), "final size mismatch");
    for (const auto& [key, value] : reference) {
        Key bytes(key.begin(), key.end());
        std::uint32_t actual = 0;
        require(index.find(span_of(bytes), actual) && actual == value,
                "reference survivor missing");
    }

    std::uint64_t visited = 0;
    std::string last_key;
    bool have_last = false;
    index.scan_all([&](pi::BinaryPrefixIndex::KeySpan key, std::uint32_t) {
        std::string s(reinterpret_cast<const char*>(key.data()), key.size());
        const auto it = reference.find(s);
        require(it != reference.end(), "scan_all unknown key");
        if (have_last) require(last_key < s, "scan order sanity");
        last_key = s;
        have_last = true;
        ++visited;
    });
    require(visited == reference.size(), "scan_all count");
}

void scan_prefix_test() {
    BinaryPrefixIndex index;
    std::map<std::string, std::uint32_t> reference;
    const std::vector<std::string> keys = {
        "", "a", "ab", "abc", "abd", "b", "ba", "a\0", "a\0b", "a\0bc", "zz"};
    std::uint32_t value = 1;
    for (const auto& key : keys) {
        index.insert(pi::as_key(key), value);
        reference[key] = value++;
    }

    const std::vector<std::string> prefixes = {
        "", "a", "ab", "abc", "b", "a\0", "a\0b", std::string("a\0c", 3), "z", "zzz"};
    for (const auto& prefix : prefixes) {
        std::vector<std::pair<std::string, std::uint32_t>> actual;
        index.scan_prefix(pi::as_key(prefix), [&](auto key, std::uint32_t v) {
            actual.emplace_back(std::string(reinterpret_cast<const char*>(key.data()),
                                            key.size()),
                                v);
        });
        std::vector<std::pair<std::string, std::uint32_t>> expected;
        for (const auto& [key, v] : reference) {
            if (key.size() >= prefix.size() &&
                std::string_view(key).substr(0, prefix.size()) == prefix) {
                expected.emplace_back(key, v);
            }
        }
        require(actual == expected, "scan_prefix mismatch");
    }
}

void batch_and_lifecycle_test() {
    BinaryPrefixIndex index;
    std::vector<std::uint8_t> storage;
    storage.reserve(300 * 64);
    std::vector<BinaryPrefixIndex::Entry> entries;
    for (std::uint32_t i = 0; i < 300; ++i) {
        const std::size_t start = storage.size();
        for (std::uint32_t j = 0; j < 64; ++j) {
            const std::uint32_t mixed = (i * 0x9e3779b9u) ^ (j * 0x85ebca6bu);
            storage.push_back(static_cast<std::uint8_t>(mixed & 0xffu));
        }
        storage[start] = static_cast<std::uint8_t>(i & 0xffu);
        storage[start + 1] = static_cast<std::uint8_t>((i >> 8) & 0xffu);
        storage[start + 2] = 0xa5u;
        storage[start + 3] = 0x5au;
        entries.push_back(BinaryPrefixIndex::Entry{
            {storage.data() + start, 64}, i + 1});
    }
    require(index.insert_batch(entries) == entries.size(), "batch insert created count");

    std::vector<BinaryPrefixIndex::KeySpan> queries;
    std::vector<BinaryPrefixIndex::Match> results;
    for (std::uint32_t i = 0; i < 300; ++i) {
        queries.push_back(entries[i].key);
        results.push_back({});
    }
    index.longest_prefix_batch(queries, results);
    for (std::uint32_t i = 0; i < 300; ++i) {
        require(results[i].found && results[i].value == i + 1, "batch lpm");
        require(results[i].length == 64, "batch lpm length");
    }

    std::vector<BinaryPrefixIndex::KeySpan> erase_keys;
    for (std::uint32_t i = 0; i < 300; i += 2) erase_keys.push_back(entries[i].key);
    require(index.erase_batch(erase_keys) == erase_keys.size(), "batch erase");
    require(index.size() == 150, "size after batch erase");

    erase_keys.clear();
    for (std::uint32_t i = 1; i < 300; i += 2) erase_keys.push_back(entries[i].key);
    require(index.erase_batch(erase_keys) == 150, "second batch erase");
    require(index.empty(), "empty after batch erase");

    const std::size_t baseline = index.memory_bytes();
    std::vector<BinaryPrefixIndex::KeySpan> single_erase;
    for (int cycle = 0; cycle < 40; ++cycle) {
        for (std::uint32_t i = 0; i < 300; ++i) {
            require(index.insert(entries[i].key, i + 1 + static_cast<std::uint32_t>(cycle)),
                    "lifecycle insert");
        }
        single_erase.clear();
        for (std::uint32_t i = 0; i < 300; ++i) single_erase.push_back(entries[i].key);
        require(index.erase_batch(single_erase) == 300, "lifecycle erase");
    }
    require(index.empty(), "lifecycle empty");
    require(index.memory_bytes() <= baseline + 8u * 1024u * 1024u,
            "lifecycle storage growth");
}

void long_key_test() {
    BinaryPrefixIndex index;
    std::string key(BinaryPrefixIndex::max_key_length, '\0');
    for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<char>(i * 37u);
    require(index.insert(key, 42), "max-length key insert");
    std::uint32_t value = 0;
    require(index.find(key, value) && value == 42, "max-length key find");
    const auto m = index.longest_prefix(key + "x");
    require(m.found && m.value == 42 && m.length == key.size(), "max-length prefix");
    require(index.erase(key), "max-length erase");
}

}  // namespace

int main() {
    basic_binary_and_prefix_tests();
    scan_prefix_test();
    randomized_reference_test();
    batch_and_lifecycle_test();
    long_key_test();
    std::puts("prefix_index_tests: all checks passed");
    return 0;
}
