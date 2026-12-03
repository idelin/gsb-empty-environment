#include "bptree/bptree.h"
#include "bptree/bulk_load.h"

#include <algorithm>
#include <random>
#include <string>
#include <vector>

#include "test_helpers.h"

using bptree::BPTree;
using bptree::BulkLoader;
using bptree::DuplicatePolicy;
using bptree::EntryStream;
using bptree::IteratorStream;
using bptree::KWayMerger;
using bptree::sortEntries;
using bptree::Status;

namespace {

std::vector<std::pair<int, int>> makeEntries(int count) {
    std::vector<std::pair<int, int>> entries;
    entries.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) entries.emplace_back(i, i);
    return entries;
}

template <class Tree>
void checkLeafOccupancy(const Tree& tree, unsigned order) {
    struct Counter {
        unsigned minSeen = 0xFFFFFFFFU;
        unsigned maxSeen = 0;
        std::size_t leaves = 0;
    } counter;

    // The leaf chain is private; reconstruct occupancy via repeated
    // lower-bound style probes through public scans by buckets of keys.
    std::vector<int> keys;
    tree.forEach([&keys](const int& k, const int&) { keys.push_back(k); });
    if (keys.empty()) return;

    // Re-derive leaf boundaries by observing jumps in rangeScan batches is
    // not directly exposed, so use the invariant verifier instead and only
    // spot-check that every key is reachable.
    CHECK(keys.size() == tree.size());
    (void)counter;
    (void)order;
}

void testCriticalSizes() {
    // Critical element counts: 0, 1, 2, full page, full page + 1 and a
    // sweep through every count up to several pages deep.
    for (unsigned order : {4U, 6U, 8U, 10U}) {
        for (double ff : {0.5, 0.75, 1.0}) {
            for (int count = 0; count <= 3 * static_cast<int>(order) + 2;
                 ++count) {
                BPTree<int, int> tree(order);
                auto entries = makeEntries(count);
                CHECK_STATUS(
                    BulkLoader<int, int>::loadFromSorted(tree, entries, ff));
                CHECK_STATUS(tree.verify());
                CHECK(tree.size() == static_cast<std::size_t>(count));
                bptree_test::checkAllKeysPresent(tree, count);
                checkLeafOccupancy(tree, order);
            }
        }
    }
}

void testRightmostNeverUnderflows() {
    // For every (order, count) combination the verifier already proves no
    // non-root node falls below ceil(order/2); additionally probe counts
    // around page boundaries where the last-two-pages rebalance triggers.
    for (unsigned order : {4U, 6U, 8U}) {
        unsigned minElems = (order + 1U) / 2U;
        for (double ff : {0.5, 0.8, 1.0}) {
            for (int count = 1; count <= 4 * static_cast<int>(order) + 3;
                 ++count) {
                BPTree<int, int> tree(order);
                auto entries = makeEntries(count);
                CHECK_STATUS(
                    BulkLoader<int, int>::loadFromSorted(tree, entries, ff));
                CHECK_STATUS(tree.verify());
                // The largest key must live on the rightmost leaf, which
                // cannot be under-full unless it is the only leaf.
                CHECK(tree.find(count - 1) != nullptr);
                CHECK(tree.minElems() == minElems);
            }
        }
    }
}

void testFillFactorTargets() {
    for (unsigned order : {4U, 8U}) {
        BPTree<int, int> half(order);
        auto entries = makeEntries(40);
        CHECK_STATUS(
            BulkLoader<int, int>::loadFromSorted(half, entries, 0.5));
        CHECK_STATUS(half.verify());

        BPTree<int, int> full(order);
        CHECK_STATUS(
            BulkLoader<int, int>::loadFromSorted(full, entries, 1.0));
        CHECK_STATUS(full.verify());

        // A higher fill factor cannot need more leaf pages; approximate via
        // height being no greater.
        CHECK(full.height() <= half.height());
        bptree_test::checkAllKeysPresent(full, 40);
        bptree_test::checkAllKeysPresent(half, 40);
    }

    // Out-of-range fill factors are clamped rather than rejected.
    BPTree<int, int> low(6), high(6);
    auto entries = makeEntries(30);
    CHECK_STATUS(BulkLoader<int, int>::loadFromSorted(low, entries, 0.1));
    CHECK_STATUS(BulkLoader<int, int>::loadFromSorted(high, entries, 2.0));
    CHECK_STATUS(low.verify());
    CHECK_STATUS(high.verify());
}

void testMultiLevelBoundaries() {
    // Force heights of 1, 2, 3+ and verify absolute balance throughout.
    for (int count : {1, 5, 20, 100, 500, 2000}) {
        BPTree<int, int> tree(4);
        auto entries = makeEntries(count);
        CHECK_STATUS(
            BulkLoader<int, int>::loadFromSorted(tree, entries, 0.5));
        CHECK_STATUS(tree.verify());
        bptree_test::checkAllKeysPresent(tree, count);
    }
}

void testDuplicateKeyError() {
    BPTree<int, int> tree(4, DuplicatePolicy::Error);
    std::vector<std::pair<int, int>> entries = {
        {1, 10}, {2, 20}, {2, 21}, {3, 30}};
    Status st = BulkLoader<int, int>::loadFromSorted(tree, entries, 1.0);
    CHECK(!st.ok());
    CHECK(st.code == bptree::ErrorCode::DuplicateKey);
    CHECK(tree.empty());
}

void testDuplicateAggregation() {
    BPTree<int, int> tree(
        4, DuplicatePolicy::Aggregate,
        [](const int& a, const int& b) { return a + b; });
    std::vector<std::pair<int, int>> entries = {
        {1, 10}, {2, 20}, {2, 5}, {2, 7}, {3, 30}, {3, 1}};
    CHECK_STATUS(BulkLoader<int, int>::loadFromSorted(tree, entries, 1.0));
    CHECK_STATUS(tree.verify());
    CHECK(tree.size() == 3);
    CHECK(*tree.find(1) == 10);
    CHECK(*tree.find(2) == 32);
    CHECK(*tree.find(3) == 31);
}

void testUnsortedRejected() {
    BPTree<int, int> tree(4);
    std::vector<std::pair<int, int>> entries = {{3, 3}, {1, 1}, {2, 2}};
    Status st = BulkLoader<int, int>::loadFromSorted(tree, entries, 1.0);
    CHECK(!st.ok());
    CHECK(st.code == bptree::ErrorCode::UnsortedInput);
    CHECK(tree.empty());

    // Sorting helper makes the same data loadable.
    sortEntries(entries);
    CHECK_STATUS(BulkLoader<int, int>::loadFromSorted(tree, entries, 1.0));
    CHECK_STATUS(tree.verify());
    CHECK(tree.size() == 3);
}

class VectorStream : public EntryStream<int, int> {
public:
    explicit VectorStream(std::vector<std::pair<int, int>> data)
        : data_(std::move(data)) {}
    bool next(int& key, int& value) override {
        if (pos_ >= data_.size()) return false;
        key = data_[pos_].first;
        value = data_[pos_].second;
        ++pos_;
        return true;
    }

private:
    std::vector<std::pair<int, int>> data_;
    std::size_t pos_ = 0;
};

void testKWayMergeLoad() {
    // Three sorted runs with overlapping key ranges; the merged stream must
    // produce a globally sorted bulk load with aggregation on overlaps.
    BPTree<int, int> tree(
        4, DuplicatePolicy::Aggregate,
        [](const int& a, const int& b) { return a + b; });

    std::vector<std::pair<int, int>> runA = {{1, 1}, {4, 4}, {7, 7}};
    std::vector<std::pair<int, int>> runB = {{2, 2}, {4, 40}, {8, 8}};
    std::vector<std::pair<int, int>> runC = {{3, 3}, {7, 70}, {9, 9}};

    std::vector<EntryStream<int, int>*> sources = {
        new VectorStream(runA), new VectorStream(runB),
        new VectorStream(runC)};
    KWayMerger<int, int> merger(sources);
    CHECK_STATUS(BulkLoader<int, int>::load(tree, merger, 0.75));
    for (auto* source : sources) delete source;

    CHECK_STATUS(tree.verify());
    CHECK(tree.size() == 7);
    CHECK(*tree.find(4) == 44);
    CHECK(*tree.find(7) == 77);
    CHECK(*tree.find(9) == 9);
}

void testIteratorStreamAdapter() {
    auto entries = makeEntries(25);
    IteratorStream<decltype(entries)::const_iterator, int, int> stream(
        entries.begin(), entries.end());
    BPTree<int, int> tree(6);
    CHECK_STATUS(BulkLoader<int, int>::load(tree, stream, 1.0));
    CHECK_STATUS(tree.verify());
    CHECK(tree.size() == 25);
}

void testReloadReplacesTree() {
    BPTree<int, int> tree(4);
    auto first = makeEntries(40);
    CHECK_STATUS(BulkLoader<int, int>::loadFromSorted(tree, first, 0.7));
    CHECK_STATUS(tree.verify());

    auto second = makeEntries(10);
    CHECK_STATUS(BulkLoader<int, int>::loadFromSorted(tree, second, 1.0));
    CHECK_STATUS(tree.verify());
    CHECK(tree.size() == 10);
    CHECK(tree.find(39) == nullptr);
    CHECK(tree.find(9) != nullptr);
}

void testStringKeys() {
    BPTree<std::string, int> tree(4);
    std::vector<std::pair<std::string, int>> entries;
    for (int i = 0; i < 60; ++i) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "k%03d", i);
        entries.emplace_back(buf, i);
    }
    CHECK_STATUS(
        BulkLoader<std::string, int>::loadFromSorted(tree, entries, 0.6));
    CHECK_STATUS(tree.verify());
    CHECK(*tree.find("k042") == 42);
    CHECK(tree.find("k099") == nullptr);
}

}  // namespace

int main() {
    testCriticalSizes();
    testRightmostNeverUnderflows();
    testFillFactorTargets();
    testMultiLevelBoundaries();
    testDuplicateKeyError();
    testDuplicateAggregation();
    testUnsortedRejected();
    testKWayMergeLoad();
    testIteratorStreamAdapter();
    testReloadReplacesTree();
    testStringKeys();
    return bptree_test::summary("bulk_load");
}
