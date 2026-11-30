#include "xfs_ag_allocator.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

using xfs_ag::Allocator;
using xfs_ag::Extent;
using xfs_ag::Status;

int g_failures = 0;

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            std::cerr << __FILE__ << ':' << __LINE__                         \
                      << ": CHECK failed: " #condition << '\n';              \
            ++g_failures;                                                    \
        }                                                                    \
    } while (false)

void check_audit(const Allocator& allocator, const std::string& context) {
    std::string error;
    if (!allocator.audit(&error)) {
        std::cerr << context << ": audit failed: " << error << '\n';
        ++g_failures;
    }
}

void test_initial_state() {
    Allocator allocator(1U << 20U, 5U, 6U);
    CHECK(allocator.total_blocks() == (1U << 20U));
    CHECK(allocator.free_block_count() + allocator.agfl_block_count() ==
          (1U << 20U));
    CHECK(allocator.allocated_block_count() == 0U);
    CHECK(allocator.metadata_block_count() == 0U);
    CHECK(allocator.agfl_size() >= allocator.agfl_min());
    CHECK(allocator.agfl_size() <= allocator.agfl_high());
    CHECK(allocator.bno_height() == 1U);
    CHECK(allocator.cnt_height() == 1U);
    CHECK(allocator.trees_mirrored());
    CHECK(allocator.no_adjacent_free_extents());
    check_audit(allocator, "initial state");
}

void test_exact_and_coalescing() {
    Allocator allocator(4096U, 4U, 4U);
    const auto middle = allocator.allocate_exact(1000U, 100U);
    CHECK(middle.has_value());
    CHECK(middle == std::optional<Extent>(Extent{1000U, 100U}));
    CHECK(allocator.allocated_block_count() == 100U);
    CHECK(allocator.bno_extents().size() == 2U);

    CHECK(allocator.free_extent(1000U, 40U));
    CHECK(allocator.free_extent(1040U, 60U));
    CHECK(allocator.bno_extents().size() == 1U);
    CHECK(allocator.bno_extents().front().start == 0U);
    CHECK(allocator.bno_extents().front().length ==
          allocator.free_block_count());
    CHECK(allocator.no_adjacent_free_extents());
    check_audit(allocator, "exact allocation and coalescing");

    CHECK(!allocator.free_extent(1000U, 10U));
    CHECK(allocator.status() == Status::duplicate_free);
    CHECK(!allocator.free_extent(5000U, 10U));
    CHECK(allocator.status() == Status::out_of_bounds);
    CHECK(!allocator.allocate_exact(4090U, 10U).has_value());
    CHECK(allocator.status() == Status::out_of_bounds);
    CHECK(!allocator.allocate_exact(1000U, 0U).has_value());
    CHECK(allocator.status() == Status::invalid_argument);
    CHECK(!allocator.allocate_exact(
                    std::numeric_limits<std::uint64_t>::max(), 2U)
               .has_value());
    CHECK(allocator.status() == Status::out_of_bounds);
    CHECK(!allocator.free_extent(
        std::numeric_limits<std::uint64_t>::max(), 2U));
    CHECK(allocator.status() == Status::out_of_bounds);
}

void test_near_alignment() {
    Allocator allocator(8192U, 4U, 4U);
    const auto first = allocator.allocate_exact(0U, 300U);
    CHECK(first.has_value());
    const auto near = allocator.allocate_near(4096U, 32U, 128U, 64U);
    CHECK(near.has_value());
    if (near.has_value()) {
        CHECK(near->start % 64U == 0U);
        CHECK(near->length >= 32U);
        CHECK(near->length <= 128U);
        CHECK(near->start >= 300U);
    }
    CHECK(allocator.allocate_exact(near->start, near->length).has_value() ==
          false);
    CHECK(allocator.free_extent(*near));
    check_audit(allocator, "near alignment");
}

void test_size_alignment_and_trim() {
    Allocator allocator(16384U, 4U, 4U);
    const auto allocation =
        allocator.allocate_size_aligned(64U, 200U, 8U, 32U);
    CHECK(allocation.has_value());
    if (allocation.has_value()) {
        CHECK(allocation->start % 8U == 0U);
        CHECK(allocation->length % 32U == 0U);
        CHECK(allocation->length >= 64U);
        CHECK(allocation->length <= 200U);
        CHECK(allocation->start + allocation->length <= 16384U);
    }
    CHECK(allocator.bno_extents().size() == 1U);
    CHECK(allocator.cnt_extents().size() == 1U);
    const Extent free_before = allocator.bno_extents().front();
    CHECK(free_before.start == allocation->end());
    CHECK(free_before.start + free_before.length + allocator.agfl_size() ==
          16384U);
    CHECK(allocator.free_extent(*allocation));
    CHECK(allocator.bno_extents().size() == 1U);
    CHECK(allocator.bno_extents().front().start == 0U);
    CHECK(allocator.bno_extents().front().length ==
          allocator.free_block_count());
    check_audit(allocator, "size alignment and trim");

    const auto left = allocator.allocate_exact(0U, 3U);
    CHECK(left.has_value());
    const auto aligned =
        allocator.allocate_size_aligned(32U, 96U, 8U, 32U);
    CHECK(aligned.has_value());
    if (aligned.has_value()) {
        CHECK(aligned->start == 8U);
        CHECK(aligned->length == 32U);
        CHECK(aligned->start % 8U == 0U);
        CHECK(aligned->length % 32U == 0U);
    }
    CHECK(allocator.free_extent(*aligned));
    CHECK(allocator.free_extent(*left));
    CHECK(allocator.bno_extents().size() == 1U);
    check_audit(allocator, "both-side trim");
}

void test_partial_free_and_adjacent_allocations() {
    Allocator allocator(2048U, 4U, 5U);
    const auto first = allocator.allocate_exact(100U, 20U);
    const auto second = allocator.allocate_exact(120U, 20U);
    CHECK(first.has_value());
    CHECK(second.has_value());
    CHECK(allocator.free_extent(100U, 10U));
    CHECK(!allocator.free_extent(100U, 10U));
    CHECK(allocator.status() == Status::duplicate_free);
    CHECK(!allocator.free_extent(105U, 20U));
    CHECK(allocator.status() == Status::duplicate_free ||
          allocator.status() == Status::not_allocated);
    CHECK(allocator.free_extent(110U, 10U));
    CHECK(allocator.free_extent(120U, 20U));
    CHECK(allocator.bno_extents().size() == 1U);
    CHECK(allocator.no_adjacent_free_extents());
    check_audit(allocator, "partial and adjacent free");
}

void test_agfl_self_balance() {
    Allocator allocator(1U << 18U, 4U, 3U);
    std::vector<Extent> live;
    for (std::uint64_t i = 0U; i < 400U; ++i) {
        const auto allocation =
            allocator.allocate_exact(i * 32U, 16U);
        if (allocation.has_value()) {
            live.push_back(*allocation);
        }
    }
    CHECK(allocator.bno_height() >= 2U);
    CHECK(allocator.metadata_block_count() > 0U);
    CHECK(allocator.rebalance_agfl());
    CHECK(allocator.agfl_size() >= allocator.agfl_min());
    CHECK(allocator.agfl_size() <= allocator.agfl_high());
    check_audit(allocator, "AGFL after heavy split traffic");

    for (std::size_t i = 0U; i < live.size(); i += 2U) {
        CHECK(allocator.free_extent(live[i]));
    }
    CHECK(allocator.rebalance_agfl());
    CHECK(allocator.agfl_size() >= allocator.agfl_min());
    CHECK(allocator.agfl_size() <= allocator.agfl_high());
    check_audit(allocator, "AGFL after partial release");

    for (std::size_t i = 1U; i < live.size(); i += 2U) {
        CHECK(allocator.free_extent(live[i]));
    }
    CHECK(allocator.rebalance_agfl());
    CHECK(allocator.agfl_size() >= allocator.agfl_min());
    CHECK(allocator.agfl_size() <= allocator.agfl_high());
    CHECK(allocator.bno_merge_count() > 0U);
    CHECK(allocator.cnt_merge_count() > 0U);
    check_audit(allocator, "AGFL after heavy merge traffic");
}

std::uint64_t next_random(std::uint64_t& state) {
    state ^= state << 7U;
    state ^= state >> 9U;
    state ^= state << 8U;
    return state;
}

void test_randomized_stress() {
    constexpr std::uint64_t kBlocks = 1U << 20U;
    Allocator allocator(kBlocks, 4U, 8U);
    std::vector<Extent> live;
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;

    for (std::uint32_t step = 0U; step < 100000U; ++step) {
        const std::uint64_t choice = next_random(state) % 100U;
        if (choice < 55U || live.size() < 32U) {
            std::optional<Extent> allocation;
            if (choice < 15U) {
                const std::uint64_t start = next_random(state) % kBlocks;
                const std::uint64_t length =
                    1U + next_random(state) % 96U;
                allocation = allocator.allocate_exact(start, length);
            } else if (choice < 35U) {
                const std::uint64_t target = next_random(state) % kBlocks;
                const std::uint64_t min_len =
                    1U + next_random(state) % 24U;
                const std::uint64_t max_len =
                    min_len + next_random(state) % 120U;
                const std::uint64_t align =
                    static_cast<std::uint64_t>(1U) <<
                    (next_random(state) % 7U);
                allocation = allocator.allocate_near(
                    target, min_len, max_len, align);
            } else {
                const std::uint64_t min_len =
                    1U + next_random(state) % 40U;
                const std::uint64_t max_len =
                    min_len + next_random(state) % 180U;
                const std::uint64_t sunit =
                    static_cast<std::uint64_t>(1U) <<
                    (next_random(state) % 6U);
                const std::uint64_t swidth =
                    sunit * (1U + next_random(state) % 4U);
                allocation = allocator.allocate_size_aligned(
                    min_len, max_len, sunit, swidth);
            }
            if (allocation.has_value()) {
                live.push_back(*allocation);
            }
        } else {
            const std::size_t index = static_cast<std::size_t>(
                next_random(state) % static_cast<std::uint64_t>(live.size()));
            const Extent allocation = live[index];
            CHECK(allocator.free_extent(allocation));
            live[index] = live.back();
            live.pop_back();
        }

        if ((step % 97U) == 0U) {
            CHECK(allocator.rebalance_agfl());
            check_audit(allocator, "randomized stress");
            CHECK(allocator.trees_mirrored());
            CHECK(allocator.no_adjacent_free_extents());
            CHECK(allocator.agfl_size() >= allocator.agfl_min());
        }
    }

    CHECK(live.size() > 100U);
    CHECK(allocator.bno_height() >= 3U);
    CHECK(allocator.cnt_height() >= 3U);
    CHECK(allocator.bno_split_count() > 20U);
    CHECK(allocator.cnt_split_count() > 20U);
    CHECK(allocator.metadata_block_count() > 0U);

    while (!live.empty()) {
        const std::size_t index = static_cast<std::size_t>(
            next_random(state) %
            static_cast<std::uint64_t>(live.size()));
        CHECK(allocator.free_extent(live[index]));
        live[index] = live.back();
        live.pop_back();
    }
    CHECK(allocator.rebalance_agfl());
    CHECK(allocator.agfl_size() >= allocator.agfl_min());
    CHECK(allocator.agfl_size() <= allocator.agfl_high());
    CHECK(allocator.bno_merge_count() > 20U);
    CHECK(allocator.cnt_merge_count() > 20U);
    CHECK(allocator.allocated_block_count() == 0U);
    check_audit(allocator, "final random release");
}

void test_order_three_and_random_edge_cases() {
    Allocator allocator(1U << 15U, 3U, 0U);
    std::vector<Extent> live;
    std::uint64_t state = 0xfeedfacecafebeefULL;
    for (std::uint32_t step = 0U; step < 30000U; ++step) {
        if (live.size() < 24U || next_random(state) % 100U < 58U) {
            const std::uint64_t length =
                1U + next_random(state) % 31U;
            const std::uint64_t target =
                next_random(state) % (1U << 15U);
            const std::uint64_t align =
                static_cast<std::uint64_t>(1U)
                << (next_random(state) % 5U);
            const auto allocation =
                allocator.allocate_near(target, length, length + 20U,
                                        align);
            if (allocation.has_value()) {
                live.push_back(*allocation);
            }
        } else {
            const std::size_t index = static_cast<std::size_t>(
                next_random(state) %
                static_cast<std::uint64_t>(live.size()));
            CHECK(allocator.free_extent(live[index]));
            live[index] = live.back();
            live.pop_back();
        }
        if ((step % 211U) == 0U) {
            CHECK(allocator.rebalance_agfl());
            CHECK(allocator.agfl_size() >= allocator.agfl_min());
            CHECK(allocator.agfl_size() <= allocator.agfl_high());
            check_audit(allocator, "order three stress");
        }
    }
    while (!live.empty()) {
        CHECK(allocator.free_extent(live.back()));
        live.pop_back();
    }
    CHECK(allocator.rebalance_agfl());
    CHECK(allocator.bno_merge_count() > 20U);
    check_audit(allocator, "order three final");
}

void test_alignment_overflow_inputs() {
    Allocator allocator(1024U, 4U, 4U);
    CHECK(!allocator.allocate_size_aligned(
                    1U, 10U, std::numeric_limits<std::uint64_t>::max(),
                    3U)
               .has_value());
    CHECK(allocator.status() == Status::invalid_argument ||
          allocator.status() == Status::no_space);
    const auto extreme_near = allocator.allocate_near(
        std::numeric_limits<std::uint64_t>::max(), 1U, 2U,
        std::numeric_limits<std::uint64_t>::max());
    if (extreme_near.has_value()) {
        CHECK(allocator.free_extent(*extreme_near));
    }
    check_audit(allocator, "alignment overflow");
}

void test_conservation_under_pressure() {
    constexpr std::uint64_t kBlocks = 1U << 16U;
    Allocator allocator(kBlocks, 4U, 5U);
    std::vector<Extent> live;
    std::uint64_t state = 0x123456789abcdef0ULL;
    bool exhausted = false;
    for (std::uint32_t step = 0U; step < 8000U; ++step) {
        if (live.empty() || next_random(state) % 100U < 65U) {
            const std::uint64_t length = 1U + next_random(state) % 48U;
            const std::uint64_t target = next_random(state) % kBlocks;
            const auto allocation =
                allocator.allocate_near(target, length, length + 32U, 8U);
            if (!allocation.has_value()) {
                exhausted = true;
            } else {
                live.push_back(*allocation);
            }
        } else {
            const std::size_t index = static_cast<std::size_t>(
                next_random(state) % static_cast<std::uint64_t>(live.size()));
            CHECK(allocator.free_extent(live[index]));
            live[index] = live.back();
            live.pop_back();
        }
        CHECK(allocator.free_block_count() +
                  allocator.agfl_block_count() +
                  allocator.allocated_block_count() +
                  allocator.metadata_block_count() ==
              kBlocks);
    }
    check_audit(allocator, "pressure conservation");
    (void)exhausted;
}

}  // namespace

int main() {
    test_initial_state();
    test_exact_and_coalescing();
    test_near_alignment();
    test_size_alignment_and_trim();
    test_partial_free_and_adjacent_allocations();
    test_agfl_self_balance();
    test_randomized_stress();
    test_order_three_and_random_edge_cases();
    test_alignment_overflow_inputs();
    test_conservation_under_pressure();

    if (g_failures != 0) {
        std::cerr << g_failures << " test check(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all allocator tests passed\n";
    return EXIT_SUCCESS;
}
