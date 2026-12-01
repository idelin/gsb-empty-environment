#include "loser_tree.hpp"
#include "test_util.hpp"

#include <algorithm>
#include <cstddef>
#include <random>
#include <string>
#include <vector>

using namespace extsort_test;

namespace {

struct Cmp {
    const std::vector<std::string>& keys;
    const std::vector<char>& dead;

    bool is_inf(std::size_t slot) const noexcept {
        return slot >= keys.size() || dead[slot] != 0;
    }
    bool less(std::size_t a, std::size_t b) const noexcept {
        return keys[a] < keys[b];
    }
};

} // namespace

// Exhaustively checks that the K-way selection tree always yields the
// globally smallest live key and produces fully sorted output, including
// when slots become infinite (exhausted) one by one.
TEST_CASE(selection_tree_matches_brute_force) {
    std::mt19937 rng(12345);
    for (int trial = 0; trial < 20000; ++trial) {
        const std::size_t n = 1 + (rng() % 12);
        std::vector<std::string> keys(n);
        for (auto& k : keys)
            k = std::string(1, static_cast<char>('a' + (rng() % 6)));
        std::vector<char> dead(n, 0);

        extsort::detail::LoserTree<Cmp> tree(n, Cmp{keys, dead});
        std::vector<std::string> expected = keys;
        std::sort(expected.begin(), expected.end());

        for (std::size_t step = 0; step < n; ++step) {
            const std::size_t w = tree.winner();
            CHECK(w < n);
            CHECK(dead[w] == 0);
            CHECK(keys[w] == expected[step]);
            dead[w] = 1;
            tree.adjust(w);
        }
        CHECK(tree.winner() == n);
    }
}

TEST_CASE(selection_tree_rebuild_after_status_change) {
    const std::size_t n = 5;
    std::vector<std::string> keys{"e", "a", "c", "b", "d"};
    std::vector<char> dead(n, 0);
    extsort::detail::LoserTree<Cmp> tree(n, Cmp{keys, dead});
    CHECK(keys[tree.winner()] == "a");

    // Freeze (mark infinite) the first three slots, then rebuild: the tree
    // must surface the minimum of the remaining live slots.
    dead[0] = 1;
    dead[1] = 1;
    dead[2] = 1;
    tree.rebuild();
    CHECK(keys[tree.winner()] == "b");
}
