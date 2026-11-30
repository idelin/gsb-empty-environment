#include <cstdint>
#include <vector>

#include "rdma_sim/interval_tree.hpp"
#include "test_framework.hpp"

using namespace rdma_sim;

namespace {

struct BruteTree {
    struct Entry {
        std::uint64_t start;
        std::uint64_t end;
        std::uint32_t count;
    };
    std::vector<Entry> ranges;

    void add(std::uint64_t s, std::uint64_t e) {
        for (Entry& r : ranges) {
            if (r.start == s && r.end == e) {
                ++r.count;
                return;
            }
        }
        ranges.push_back(Entry{s, e, 1U});
    }

    void remove(std::uint64_t s, std::uint64_t e) {
        for (auto it = ranges.begin(); it != ranges.end(); ++it) {
            if (it->start == s && it->end == e) {
                --it->count;
                if (it->count == 0U) {
                    ranges.erase(it);
                }
                return;
            }
        }
    }

    bool overlaps(std::uint64_t s, std::uint64_t e) const {
        for (const Entry& r : ranges) {
            if (r.start < e && s < r.end) {
                return true;
            }
        }
        return false;
    }

    std::uint32_t active_count(std::uint64_t s, std::uint64_t e) const {
        std::uint32_t count = 0;
        for (const Entry& r : ranges) {
            if (r.start < e && s < r.end) {
                count += r.count;
            }
        }
        return count;
    }
};

struct Rng {
    std::uint64_t state{0xdeadbeefcafe1234ULL};
    std::uint64_t next() {
        state ^= state << 13U;
        state ^= state >> 7U;
        state ^= state << 17U;
        return state;
    }
};

}  // namespace

TEST_CASE(interval_tree_matches_brute_force) {
    IntervalTree tree;
    BruteTree brute;
    Rng rng;
    constexpr std::uint64_t kSpan = 64U;

    for (unsigned round = 0; round < 5000U; ++round) {
        std::uint64_t s = (rng.next() % kSpan) * 2U;
        std::uint64_t len = 1U + (rng.next() % 8U);
        std::uint64_t e = s + (len * 2U);
        if ((rng.next() & 3U) == 0U && !brute.ranges.empty()) {
            const auto& pick =
                brute.ranges[rng.next() % brute.ranges.size()];
            tree.remove(pick.start, pick.end);
            brute.remove(pick.start, pick.end);
        } else {
            tree.add(s, e);
            brute.add(s, e);
        }

        for (unsigned q = 0; q < 8U; ++q) {
            std::uint64_t qs = rng.next() % (kSpan * 2U);
            std::uint64_t qe = qs + 1U + (rng.next() % 10U);
            CHECK_EQ(tree.overlaps_any(qs, qe), brute.overlaps(qs, qe));
            CHECK_EQ(tree.active_count(qs, qe),
                     brute.active_count(qs, qe));
        }
    }
    CHECK(!tree.empty());
    tree.clear();
    CHECK(tree.empty());
}

TEST_CASE(interval_tree_nested_reference_counts) {
    IntervalTree tree;
    tree.add(10U, 20U);
    tree.add(10U, 20U);
    tree.add(15U, 30U);
    CHECK(tree.overlaps_any(19U, 21U));
    CHECK(!tree.overlaps_any(30U, 40U));
    CHECK_EQ(tree.active_count(10U, 20U), 3U);
    tree.remove(10U, 20U);
    CHECK(tree.overlaps_any(10U, 11U));
    CHECK_EQ(tree.active_count(10U, 20U), 2U);
    tree.remove(10U, 20U);
    CHECK(!tree.overlaps_any(0U, 15U));
    CHECK(tree.overlaps_any(15U, 16U));
    tree.remove(15U, 30U);
    CHECK(tree.empty());
}
