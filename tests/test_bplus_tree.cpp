#include "btree/bplus_tree.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using btree::BPlusTree;
using btree::FilePageStore;
using btree::MemoryPageStore;
using btree::PageBuffer;
using btree::PageId;

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void requireTree(const BPlusTree& tree, const std::string& context) {
    std::string error;
    if (!tree.verify(&error)) {
        throw std::runtime_error(context + ": " + error);
    }
}

std::string variableKey(std::uint32_t index, std::size_t extra,
                        const std::string& tag) {
    std::string key = tag;
    key.push_back('\0');
    key += std::to_string(index);
    key.append(extra, static_cast<char>('a' + (index % 23U)));
    return key;
}

std::string variableValue(std::uint32_t index, std::size_t size) {
    std::string value;
    value.reserve(size);
    for (std::size_t i = 0; i < size; ++i) {
        value.push_back(static_cast<char>(
            (index * 131U + static_cast<std::uint32_t>(i) * 17U) % 251U));
    }
    return value;
}

std::uint16_t readLittleU16(const PageBuffer& page, std::size_t offset) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(page[offset]) |
        static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(page[offset + 1U]) << 8U));
}

void testBasicOperations() {
    MemoryPageStore store;
    BPlusTree tree(store);
    require(tree.empty(), "new tree must be empty");
    require(tree.height() == 1U, "new tree height");
    requireTree(tree, "new tree");

    require(tree.insert("alpha", "1"), "insert alpha");
    require(tree.insert("gamma", "333"), "insert gamma");
    require(tree.insert("beta", "22"), "insert beta");
    require(!tree.insert("beta", "duplicate"), "duplicate insert rejected");
    require(tree.size() == 3U, "size after inserts");
    require(tree.get("alpha") == std::optional<std::string>("1"),
            "get alpha");
    require(tree.get("missing") == std::nullopt, "missing key");
    require(tree.update("beta", "two"), "update beta");
    require(!tree.update("missing", "x"), "update missing");
    require(tree.contains("beta"), "contains beta");
    require(tree.upsert("delta", "4"), "upsert delta");
    require(tree.upsert("delta", "four"), "upsert existing delta");
    require(tree.get("delta") == std::optional<std::string>("four"),
            "updated delta value");

    std::vector<std::string> keys;
    for (const auto& item : tree) {
        keys.push_back(item.first);
    }
    require(keys == std::vector<std::string>({"alpha", "beta", "delta",
                                               "gamma"}),
            "forward iteration order");

    require(tree.erase("beta"), "erase beta");
    require(!tree.erase("beta"), "erase absent key");
    require(!tree.contains("beta"), "erased key absent");
    requireTree(tree, "after basic erase");
}

void testVariableLengthCompactionAndUpdates() {
    MemoryPageStore store;
    BPlusTree tree(store, 2048);
    std::map<std::string, std::string> expected;

    for (std::uint32_t i = 0; i < 240; ++i) {
        const std::string key = variableKey(i, i % 9U, "ck");
        const std::string value = variableValue(i, 6U + (i % 47U) * 9U);
        require(tree.insert(key, value), "variable insert");
        expected.emplace(key, value);
    }
    requireTree(tree, "after variable inserts");

    for (std::uint32_t i = 0; i < 240; i += 3U) {
        const std::string key = variableKey(i, i % 9U, "ck");
        require(tree.erase(key), "variable erase");
        expected.erase(key);
    }
    requireTree(tree, "after fragmentation deletes");

    for (std::uint32_t i = 0; i < 240; ++i) {
        const std::string key = variableKey(i, i % 9U, "ck");
        if ((i % 3U) == 0U) {
            const std::string replacement =
                variableValue(i + 7U, 300U + (i % 11U) * 31U);
            require(tree.insert(key, replacement), "fragment-filling insert");
            expected.emplace(key, replacement);
        } else if ((i % 5U) == 0U) {
            const std::string replacement =
                variableValue(i + 13U, 1U + (i % 17U));
            require(tree.update(key, replacement), "shrink update");
            expected[key] = replacement;
        } else if ((i % 7U) == 0U) {
            const std::string replacement =
                variableValue(i + 19U, 900U + (i % 5U) * 151U);
            require(tree.update(key, replacement), "grow update");
            expected[key] = replacement;
        }
    }
    require(tree.size() == expected.size(), "variable map size");
    for (const auto& item : expected) {
        const auto actual = tree.get(item.first);
        require(actual.has_value() && *actual == item.second,
                "variable value mismatch");
    }
    requireTree(tree, "after compaction and updates");
}

void testPageFragmentationAndCompaction() {
    MemoryPageStore store;
    BPlusTree tree(store);
    for (std::uint32_t i = 0; i < 12; ++i) {
        char key[8] = {};
        std::snprintf(key, sizeof(key), "k%02u", i);
        require(tree.insert(key, std::string(300, static_cast<char>('a' + i))),
                "fragmentation insert");
    }
    const PageId original_root = tree.rootPage();
    require(tree.height() == 1U, "fragmentation seed is one leaf");

    for (std::uint32_t i : {3U, 5U, 7U, 9U}) {
        char key[8] = {};
        std::snprintf(key, sizeof(key), "k%02u", i);
        require(tree.erase(key), "fragmentation middle erase");
    }
    PageBuffer page{};
    store.readPage(original_root, page);
    require(readLittleU16(page, 16U) > 0U,
            "middle deletes should leave fragmentation");
    requireTree(tree, "fragmented leaf");

    const std::string middle_key("k03a");
    require(tree.insert(middle_key, std::string(200, 'm')),
            "fragmented middle insert");
    require(tree.rootPage() == original_root,
            "middle insert should not split");
    store.readPage(original_root, page);
    require(readLittleU16(page, 16U) > 0U,
            "middle insert should reuse contiguous free without compacting");
    requireTree(tree, "after fragmented middle insert");

    require(tree.insert("k06a", std::string(600, 'n')),
            "large middle insert must compact");
    require(tree.rootPage() == original_root,
            "insert compaction should avoid a split");
    store.readPage(original_root, page);
    require(readLittleU16(page, 16U) == 0U,
            "insert compaction should reset fragmentation");
    requireTree(tree, "after insert compaction");

    require(tree.erase("k02"), "second fragmentation erase one");
    require(tree.erase("k08"), "second fragmentation erase two");
    store.readPage(original_root, page);
    require(readLittleU16(page, 16U) > 0U,
            "second deletion round creates fragmentation");
    require(tree.update("k01", std::string(1500, 'z')),
            "grow value into compacted page");
    require(tree.rootPage() == original_root,
            "compaction should avoid a split");
    store.readPage(original_root, page);
    require(readLittleU16(page, 16U) == 0U,
            "compaction should reset fragmentation to zero");
    requireTree(tree, "after compaction");
}

void testSplitsDeletesAndRootCollapse() {
    MemoryPageStore store;
    BPlusTree tree(store, 1536);
    std::mt19937 generator(0x5EED1234U);
    std::vector<std::string> keys;
    keys.reserve(2400);
    std::map<std::string, std::string> expected;

    for (std::uint32_t i = 0; i < 2400; ++i) {
        const std::string key = variableKey(i, i % 31U, "split");
        const std::string value =
            variableValue(i, 3U + (i * 37U) % 420U);
        keys.push_back(key);
        require(tree.insert(key, value), "bulk insert");
        expected.emplace(key, value);
    }
    std::shuffle(keys.begin(), keys.end(), generator);
    requireTree(tree, "after bulk splits");
    require(tree.height() > 2U, "bulk data should form multiple levels");
    require(tree.size() == keys.size(), "bulk size");

    for (std::size_t i = 0; i < keys.size() / 2U; ++i) {
        require(tree.erase(keys[i]), "random erase");
        expected.erase(keys[i]);
        if ((i % 97U) == 0U) {
            requireTree(tree, "during random erase");
        }
    }
    requireTree(tree, "after random half erase");
    require(tree.size() == expected.size(), "size after half erase");

    for (const auto& item : expected) {
        require(tree.get(item.first) ==
                    std::optional<std::string>(item.second),
                "value after erase");
    }

    PageId root_before = tree.rootPage();
    std::uint32_t height_before = tree.height();
    for (const auto& item : expected) {
        require(tree.erase(item.first), "erase remaining");
    }
    require(tree.empty(), "tree becomes empty");
    require(tree.size() == 0U, "empty size");
    require(tree.height() == 1U, "root collapse to leaf");
    require(tree.rootPage() != root_before ||
                height_before == 1U,
            "root page expected to change after collapse");
    requireTree(tree, "after full deletion and root collapse");
}

void testIteratorsAndRanges() {
    MemoryPageStore store;
    BPlusTree tree(store);
    std::map<std::string, std::string> expected;

    for (std::uint32_t i = 0; i < 500; ++i) {
        const std::string key = variableKey(i, i % 13U, "iter");
        const std::string value = variableValue(i, 20U + i % 120U);
        require(tree.insert(key, value), "iterator insert");
        expected.emplace(key, value);
    }
    requireTree(tree, "iterator tree");

    auto expected_it = expected.begin();
    for (auto it = tree.begin(); it != tree.end(); ++it, ++expected_it) {
        require(expected_it != expected.end(), "forward iteration overrun");
        require(it->first == expected_it->first &&
                    it->second == expected_it->second,
                "forward iterator content");
    }
    require(expected_it == expected.end(), "forward iteration underrun");

    auto reverse_expected = expected.rbegin();
    for (auto it = tree.rbegin(); it != tree.rend(); ++it, ++reverse_expected) {
        require(reverse_expected != expected.rend(),
                "reverse iteration overrun");
        require(it->first == reverse_expected->first &&
                    it->second == reverse_expected->second,
                "reverse iterator content");
    }
    require(reverse_expected == expected.rend(), "reverse iteration underrun");

    auto middle = expected.begin();
    std::advance(middle, static_cast<std::ptrdiff_t>(expected.size() / 2U));
    const std::string middle_key = middle->first;
    auto lower = tree.lowerBound(middle_key);
    require(lower != tree.end() && lower->first == middle_key,
            "lower bound equal");
    auto upper = tree.upperBound(middle_key);
    require(upper != tree.end() && upper->first > middle_key,
            "upper bound");
    require(tree.find(middle_key) != tree.end(), "find existing");
    require(tree.find("zzzz-not-present") == tree.end(), "find missing");
}

void testBinaryKeysAndPageEncoding() {
    MemoryPageStore store;
    BPlusTree tree(store);
    std::string key1("bin\0\x01", 5);
    std::string key2("bin\0\x02", 5);
    std::string value1("v\0alue", 6);
    require(tree.insert(key1, value1), "binary key insert");
    require(tree.insert(key2, "second"), "binary key second");
    require(tree.get(key1) == std::optional<std::string>(value1),
            "binary value roundtrip");

    PageBuffer page{};
    store.readPage(tree.rootPage(), page);
    require(page[0] == 0x42U && page[1] == 0x50U && page[2] == 0x54U &&
                page[3] == 0x31U,
            "page magic little endian bytes");
    require(page[4] == 0x01U && page[5] == 0x00U,
            "version little endian bytes");
    require(page[6] == 2U, "root leaf type");
    const std::uint16_t entry_count =
        static_cast<std::uint16_t>(page[8]) |
        static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(page[9]) << 8U);
    require(entry_count == 2U, "serialized entry count little endian");
    requireTree(tree, "binary key tree");
}

void testPersistenceRestart() {
    const std::string path = "page_btree_restart_test.db";
    std::remove(path.c_str());
    std::map<std::string, std::string> expected;

    {
        FilePageStore store(path, true);
        BPlusTree tree(store);
        for (std::uint32_t i = 0; i < 900; ++i) {
            const std::string key = variableKey(i, i % 21U, "disk");
            const std::string value =
                variableValue(i, 4U + (i * 29U) % 700U);
            require(tree.insert(key, value), "disk insert");
            expected.emplace(key, value);
        }
        for (std::uint32_t i = 0; i < 900; i += 4U) {
            const std::string key = variableKey(i, i % 21U, "disk");
            require(tree.erase(key), "disk erase");
            expected.erase(key);
        }
        requireTree(tree, "before persistence close");
        tree.sync();
    }

    {
        FilePageStore store(path, false);
        BPlusTree tree(store);
        require(tree.size() == expected.size(), "restart size");
        requireTree(tree, "after restart");
        for (const auto& item : expected) {
            const auto value = tree.get(item.first);
            require(value.has_value() && *value == item.second,
                    "restart value mismatch");
        }
        for (const auto& item : expected) {
            require(tree.erase(item.first), "restart erase");
        }
        require(tree.empty(), "restart full erase");
        requireTree(tree, "restart root collapse");
        tree.sync();
    }

    {
        FilePageStore store(path, false);
        BPlusTree tree(store);
        require(tree.empty(), "empty restart state");
        require(tree.insert("after-restart", "ok"),
                "insert after empty restart");
        require(tree.get("after-restart") ==
                    std::optional<std::string>("ok"),
                "value after empty restart");
        requireTree(tree, "reuse freed pages after restart");
    }
    std::remove(path.c_str());
}

void testRandomizedModel() {
    MemoryPageStore store;
    BPlusTree tree(store, 1700);
    std::mt19937_64 generator(0xC0FFEE123456789ULL);
    std::map<std::string, std::string> expected;
    constexpr std::uint32_t kKeySpace = 1800;

    for (std::uint32_t operation = 0; operation < 9000; ++operation) {
        const std::uint32_t index =
            static_cast<std::uint32_t>(generator() % kKeySpace);
        const std::string key = variableKey(
            index, static_cast<std::size_t>(generator() % 37U), "rnd");
        const std::uint32_t action =
            static_cast<std::uint32_t>(generator() % 7U);
        if (action <= 2U) {
            const std::string value = variableValue(
                index ^ operation,
                static_cast<std::size_t>(generator() % 1401U));
            if (action == 0U) {
                const bool inserted = tree.insert(key, value);
                const bool expected_inserted =
                    expected.emplace(key, value).second;
                require(inserted == expected_inserted,
                        "random insert result");
            } else if (action == 1U) {
                require(tree.upsert(key, value), "random upsert");
                expected[key] = value;
            } else {
                const bool updated = tree.update(key, value);
                const auto it = expected.find(key);
                require(updated == (it != expected.end()),
                        "random update result");
                if (it != expected.end()) {
                    it->second = value;
                }
            }
        } else if (action <= 4U) {
            const bool erased = tree.erase(key);
            const bool expected_erased = expected.erase(key) != 0U;
            require(erased == expected_erased, "random erase result");
        } else {
            const auto actual = tree.get(key);
            const auto it = expected.find(key);
            if (it == expected.end()) {
                require(!actual.has_value(), "random absent lookup");
            } else {
                require(actual.has_value() && *actual == it->second,
                        "random lookup value");
            }
        }

        if ((operation % 251U) == 0U) {
            require(tree.size() == expected.size(), "random model size");
            requireTree(tree, "random model invariants");
        }
    }

    require(tree.size() == expected.size(), "final random model size");
    auto it = tree.begin();
    for (const auto& item : expected) {
        require(it != tree.end(), "final random iteration overrun");
        require(it->first == item.first && it->second == item.second,
                "final random iteration content");
        ++it;
    }
    require(it == tree.end(), "final random iteration underrun");

    std::vector<std::string> remaining;
    for (const auto& item : expected) {
        remaining.push_back(item.first);
    }
    std::shuffle(remaining.begin(), remaining.end(), generator);
    for (const std::string& key : remaining) {
        require(tree.erase(key), "random cleanup erase");
    }
    require(tree.empty(), "random cleanup emptiness");
    require(tree.height() == 1U, "random cleanup root collapse");
    requireTree(tree, "random cleanup invariants");
}

void testLargeKeysValuesAndAncestorResize() {
    MemoryPageStore store;
    BPlusTree tree(store, 2048);
    std::map<std::string, std::string> expected;

    for (std::uint32_t i = 0; i < 700; ++i) {
        char prefix[16] = {};
        std::snprintf(prefix, sizeof(prefix), "%08u", i);
        const std::size_t key_extra =
            (i % 3U) == 0U ? 1015U : (i % 3U) == 1U ? 7U : 301U;
        std::string key(prefix);
        key.append(key_extra, static_cast<char>('k' + i % 5U));
        const std::string value = variableValue(i, 40U + i % 260U);
        require(key.size() <= 1024U, "large test key within limit");
        try {
            require(tree.insert(key, value), "large key insert");
        } catch (const std::exception& exception) {
            throw std::runtime_error("large key insert " +
                                     std::to_string(i) + ": " +
                                     exception.what());
        }
        expected.emplace(std::move(key), value);
    }
    requireTree(tree, "large key tree");

    for (std::uint32_t i = 0; i < 700; i += 2U) {
        char prefix[16] = {};
        std::snprintf(prefix, sizeof(prefix), "%08u", i);
        const std::size_t key_extra =
            (i % 3U) == 0U ? 1015U : (i % 3U) == 1U ? 7U : 301U;
        std::string key(prefix);
        key.append(key_extra, static_cast<char>('k' + i % 5U));
        try {
            require(tree.erase(key), "large key delete");
        } catch (const std::exception& exception) {
            throw std::runtime_error("large key delete " +
                                     std::to_string(i) + ": " +
                                     exception.what());
        }
        expected.erase(key);
        if ((i % 50U) == 0U) {
            requireTree(tree, "large key deletion invariants");
        }
    }
    requireTree(tree, "large key after half delete");

    const std::string huge_key = "huge";
    std::string huge_value(4000, 'V');
    require(tree.insert(huge_key, huge_value), "near-page entry insert");
    require(tree.get(huge_key) == std::optional<std::string>(huge_value),
            "near-page entry value");
    require(!tree.insert("oversized", std::string(4050, 'x')),
            "oversized value rejected");
    huge_value.assign(4018, 'W');
    require(tree.update(huge_key, huge_value), "near-page entry update");
    require(tree.get(huge_key) == std::optional<std::string>(huge_value),
            "near-page update value");
    require(tree.erase(huge_key), "near-page entry erase");

    for (std::uint32_t i = 1; i < 700; i += 2U) {
        char prefix[16] = {};
        std::snprintf(prefix, sizeof(prefix), "%08u", i);
        const std::size_t key_extra =
            (i % 3U) == 0U ? 1015U : (i % 3U) == 1U ? 7U : 301U;
        std::string key(prefix);
        key.append(key_extra, static_cast<char>('k' + i % 5U));
        require(tree.erase(key), "large key final delete");
    }
    require(tree.empty(), "large key tree empty");
    require(tree.height() == 1U, "large key root collapse");
    requireTree(tree, "large keys and values final");

    const std::string giant_a(1900, 'A');
    const std::string giant_b(1900, 'B');
    require(tree.insert(giant_a, std::string(100, 'a')),
            "giant key insert one");
    require(tree.insert(giant_b, std::string(100, 'b')),
            "giant key insert two");
    require(tree.height() >= 2U, "giant keys force a split");
    requireTree(tree, "giant key split");
    require(tree.erase(giant_a), "giant key erase one");
    require(tree.erase(giant_b), "giant key erase two");
    require(tree.empty(), "giant key cleanup");
    requireTree(tree, "giant key cleanup invariants");
}

void testVerifyDetectsCorruption() {
    MemoryPageStore store;
    BPlusTree tree(store);
    require(tree.insert("a", "1"), "corruption seed a");
    require(tree.insert("b", "2"), "corruption seed b");
    require(tree.insert("c", "3"), "corruption seed c");
    requireTree(tree, "corruption seed");

    PageBuffer page{};
    const PageId root = tree.rootPage();
    store.readPage(root, page);
    page[12] = 0U;
    page[13] = 65U;
    store.writePage(root, page);

    std::string error;
    require(!tree.verify(&error), "verify must reject bad slot bounds");
    require(!error.empty(), "verify must provide an error message");
}

}  // namespace

int main() {
    try {
        testBasicOperations();
        testVariableLengthCompactionAndUpdates();
        testPageFragmentationAndCompaction();
        testSplitsDeletesAndRootCollapse();
        testIteratorsAndRanges();
        testBinaryKeysAndPageEncoding();
        testPersistenceRestart();
        testRandomizedModel();
        testLargeKeysValuesAndAncestorResize();
        testVerifyDetectsCorruption();
        std::cout << "all page_btree tests passed\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& exception) {
        std::cerr << "test failure: " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
