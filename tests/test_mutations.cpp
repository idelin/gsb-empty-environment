#include "bptree/bptree.h"
#include "bptree/bulk_load.h"

#include <algorithm>
#include <random>
#include <set>
#include <vector>

#include "test_helpers.h"

using bptree::BPTree;
using bptree::BulkLoader;
using bptree::DuplicatePolicy;
using bptree::Status;

namespace {

std::vector<std::pair<int, int>> entriesUpTo(int count) {
    std::vector<std::pair<int, int>> entries;
    entries.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) entries.emplace_back(i, i);
    return entries;
}

void testEmptyTreeOps() {
    BPTree<int, int> tree(4);
    CHECK(tree.empty());
    CHECK(tree.find(1) == nullptr);
    CHECK_STATUS(tree.erase(1));
    int visited = 0;
    tree.forEach([&visited](const int&, const int&) { ++visited; });
    CHECK(visited == 0);
    CHECK_STATUS(tree.verify());
}

void testInsertFromEmpty() {
    for (unsigned order : {4U, 6U, 8U}) {
        BPTree<int, int> tree(order);
        for (int i = 0; i < 200; ++i) {
            CHECK_STATUS(tree.insert(i, i * 2));
            if (i % 17 == 0) CHECK_STATUS(tree.verify());
        }
        CHECK_STATUS(tree.verify());
        CHECK(tree.size() == 200);
        for (int i = 0; i < 200; ++i) {
            CHECK(*tree.find(i) == i * 2);
        }
    }
}

void testInsertReverseAndShuffled() {
    BPTree<int, int> reverse(4);
    for (int i = 100; i >= 0; --i) {
        CHECK_STATUS(reverse.insert(i, i));
    }
    CHECK_STATUS(reverse.verify());
    CHECK(reverse.size() == 101);

    std::mt19937 rng(20261203U);
    std::vector<int> keys;
    for (int i = 0; i < 300; ++i) keys.push_back(i);
    std::shuffle(keys.begin(), keys.end(), rng);
    BPTree<int, int> shuffled(6);
    for (int key : keys) {
        CHECK_STATUS(shuffled.insert(key, key));
    }
    CHECK_STATUS(shuffled.verify());
    for (int key : keys) CHECK(shuffled.contains(key));
}

void testDuplicatePoliciesOnInsert() {
    BPTree<int, int> strict(4);
    CHECK_STATUS(strict.insert(1, 10));
    Status dup = strict.insert(1, 20);
    CHECK(!dup.ok());
    CHECK(dup.code == bptree::ErrorCode::DuplicateKey);
    CHECK(*strict.find(1) == 10);

    BPTree<int, int> agg(
        4, DuplicatePolicy::Aggregate,
        [](const int& a, const int& b) { return a + b; });
    CHECK_STATUS(agg.insert(1, 10));
    CHECK_STATUS(agg.insert(1, 20));
    CHECK_STATUS(agg.insert(1, 12));
    CHECK(*agg.find(1) == 42);
}

void testEraseShrinksAndMerges() {
    for (unsigned order : {4U, 8U}) {
        BPTree<int, int> tree(order);
        auto entries = entriesUpTo(120);
        CHECK_STATUS(
            BulkLoader<int, int>::loadFromSorted(tree, entries, 0.6));
        CHECK_STATUS(tree.verify());

        // Delete every other key, stressing borrow/merge paths repeatedly.
        for (int key = 0; key < 120; key += 2) {
            CHECK_STATUS(tree.erase(key));
        }
        CHECK_STATUS(tree.verify());
        CHECK(tree.size() == 60);
        for (int key = 0; key < 120; ++key) {
            if (key % 2 == 0) CHECK(!tree.contains(key));
            else CHECK(tree.contains(key));
        }

        // Remove the remaining keys and expect full collapse to empty.
        for (int key = 1; key < 120; key += 2) {
            CHECK_STATUS(tree.erase(key));
        }
        CHECK_STATUS(tree.verify());
        CHECK(tree.empty());
        CHECK(tree.height() == 0);
    }
}

void testEraseInRandomOrder() {
    std::mt19937 rng(777U);
    for (unsigned order : {4U, 6U}) {
        BPTree<int, int> tree(order);
        const int count = 150;
        auto entries = entriesUpTo(count);
        CHECK_STATUS(
            BulkLoader<int, int>::loadFromSorted(tree, entries, 1.0));

        std::vector<int> keys;
        for (int i = 0; i < count; ++i) keys.push_back(i);
        std::shuffle(keys.begin(), keys.end(), rng);
        for (int key : keys) {
            CHECK_STATUS(tree.erase(key));
            Status verifyStatus = tree.verify();
            if (!verifyStatus.ok()) {
                CHECK(false);
                break;
            }
        }
        CHECK(tree.empty());
    }
}

void testMixedWorkloadAgainstSet() {
    std::mt19937 rng(4242U);
    BPTree<int, int> tree(4);
    std::set<int> reference;

    for (int round = 0; round < 4000; ++round) {
        int key = std::uniform_int_distribution<int>(0, 199)(rng);
        if (reference.count(key) == 0) {
            CHECK_STATUS(tree.insert(key, key));
            reference.insert(key);
        } else {
            CHECK_STATUS(tree.erase(key));
            reference.erase(key);
        }
        if (round % 250 == 0) {
            CHECK_STATUS(tree.verify());
            CHECK(tree.size() == reference.size());
        }
    }
    CHECK_STATUS(tree.verify());
    CHECK(tree.size() == reference.size());
    for (int key : reference) CHECK(tree.contains(key));

    std::vector<int> scan;
    tree.rangeScan(50, 99,
                   [&scan](const int& k, const int&) { scan.push_back(k); });
    std::vector<int> expected;
    for (int key : reference) {
        if (key >= 50 && key <= 99) expected.push_back(key);
    }
    CHECK(scan == expected);
}

void testRangeScans() {
    BPTree<int, int> tree(4);
    auto entries = entriesUpTo(100);
    CHECK_STATUS(
        BulkLoader<int, int>::loadFromSorted(tree, entries, 0.7));

    std::vector<int> full;
    tree.rangeScan(0, 99,
                   [&full](const int& k, const int&) { full.push_back(k); });
    CHECK(full.size() == 100);
    CHECK(full.front() == 0);
    CHECK(full.back() == 99);

    std::vector<int> middle;
    tree.rangeScan(25, 30,
                   [&middle](const int& k, const int&) {
                       middle.push_back(k);
                   });
    CHECK(middle == std::vector<int>({25, 26, 27, 28, 29, 30}));

    std::vector<int> tail;
    tree.rangeScanFrom(95, [&tail](const int& k, const int&) {
        tail.push_back(k);
    });
    CHECK(tail == std::vector<int>({95, 96, 97, 98, 99}));

    std::vector<int> none;
    tree.rangeScan(50, 10,
                   [&none](const int&, const int&) { none.push_back(0); });
    CHECK(none.empty());

    std::vector<int> single;
    tree.rangeScan(42, 42,
                   [&single](const int& k, const int&) {
                       single.push_back(k);
                   });
    CHECK(single == std::vector<int>({42}));

    std::vector<int> ordered;
    tree.forEach([&ordered](const int& k, const int&) {
        ordered.push_back(k);
    });
    CHECK(std::is_sorted(ordered.begin(), ordered.end()));
    CHECK(ordered.size() == 100);
}

void testBulkThenIncrementalOverflow() {
    // Build at 50% fill, then fill every page via inserts so splits happen
    // on top of the bulk-loaded structure.
    BPTree<int, int> tree(6);
    std::vector<std::pair<int, int>> seed;
    for (int i = 0; i < 100; i += 2) seed.emplace_back(i, i);
    CHECK_STATUS(BulkLoader<int, int>::loadFromSorted(tree, seed, 0.5));
    CHECK_STATUS(tree.verify());

    for (int i = 1; i < 100; i += 2) {
        CHECK_STATUS(tree.insert(i, i));
    }
    CHECK_STATUS(tree.verify());
    CHECK(tree.size() == 100);
    for (int i = 0; i < 100; ++i) CHECK(tree.contains(i));
}

void testInvalidOrderRejected() {
    bool threw = false;
    try {
        BPTree<int, int> bad(5);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    threw = false;
    try {
        BPTree<int, int> bad(2);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

}  // namespace

int main() {
    testEmptyTreeOps();
    testInsertFromEmpty();
    testInsertReverseAndShuffled();
    testDuplicatePoliciesOnInsert();
    testEraseShrinksAndMerges();
    testEraseInRandomOrder();
    testMixedWorkloadAgainstSet();
    testRangeScans();
    testBulkThenIncrementalOverflow();
    testInvalidOrderRejected();
    return bptree_test::summary("mutations");
}
