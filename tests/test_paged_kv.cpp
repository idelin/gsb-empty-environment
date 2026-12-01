#include "paged_kv/paged_kv_cache.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace pkv = paged_kv;

namespace {

void check_true(bool condition, const char* expression, int line) {
    if (!condition) {
        std::cerr << "CHECK failed: " << expression << " at line " << line << '\n';
        std::abort();
    }
}

#define CHECK_TRUE(condition) check_true(static_cast<bool>(condition), #condition, __LINE__)

#define CHECK_STATUS(status)                                                     \
    do {                                                                         \
        const pkv::Status check_status_value = (status);                        \
        if (!check_status_value.ok()) {                                          \
            std::cerr << "Status check failed at line " << __LINE__ << ": "      \
                      << check_status_value.message << '\n';                     \
            std::abort();                                                        \
        }                                                                        \
    } while (false)

#define CHECK_EQ(actual, expected)                                               \
    do {                                                                         \
        const auto check_actual = (actual);                                     \
        const auto check_expected = (expected);                                  \
        if (!(check_actual == check_expected)) {                                \
            std::cerr << "CHECK_EQ failed at line " << __LINE__ << '\n';         \
            std::abort();                                                        \
        }                                                                        \
    } while (false)

#define CHECK_THROWS(expression)                                                 \
    do {                                                                         \
        bool check_threw = false;                                               \
        try {                                                                    \
            (void)(expression);                                                  \
        } catch (const std::exception&) {                                       \
            check_threw = true;                                                  \
        }                                                                        \
        CHECK_TRUE(check_threw);                                                 \
    } while (false)

std::vector<pkv::Token> tokens(std::initializer_list<pkv::Token> values) {
    return std::vector<pkv::Token>(values);
}

void check_balanced(const pkv::PagedKVCache& cache) {
    const pkv::AccountingReport report = cache.audit();
    if (!report.balanced) {
        std::cerr << "Accounting audit failed:\n";
        for (const std::string& error : report.errors) {
            std::cerr << "  - " << error << '\n';
        }
        std::abort();
    }
}

void test_basic_append_and_hash() {
    pkv::Config config;
    config.block_size = 4;
    config.num_blocks = 8;
    pkv::PagedKVCache cache(config);

    CHECK_STATUS(cache.create_sequence(1, 0));
    CHECK_STATUS(cache.append_tokens(1, tokens({10, 11, 12, 13, 14})));
    check_balanced(cache);

    const auto info = cache.sequence_info(1);
    CHECK_TRUE(info.has_value());
    CHECK_EQ(info->length, static_cast<std::int64_t>(5));
    CHECK_EQ(info->block_ids.size(), static_cast<std::size_t>(2));

    const auto first_block = cache.block_info(info->block_ids[0]);
    const auto tail_block = cache.block_info(info->block_ids[1]);
    CHECK_TRUE(first_block.has_value());
    CHECK_TRUE(tail_block.has_value());
    CHECK_TRUE(first_block->has_content_hash);
    CHECK_EQ(first_block->valid_tokens, static_cast<std::int32_t>(4));
    CHECK_EQ(first_block->tokens, tokens({10, 11, 12, 13}));
    CHECK_TRUE(!tail_block->has_content_hash);
    CHECK_EQ(tail_block->valid_tokens, static_cast<std::int32_t>(1));
    CHECK_EQ(tail_block->tokens, tokens({14}));

    CHECK_STATUS(cache.append_tokens(1, tokens({15, 16, 17})));
    check_balanced(cache);

    const auto completed_tail = cache.block_info(info->block_ids[1]);
    CHECK_TRUE(completed_tail.has_value());
    CHECK_TRUE(completed_tail->has_content_hash);
    CHECK_EQ(completed_tail->valid_tokens, static_cast<std::int32_t>(4));
    CHECK_EQ(completed_tail->tokens, tokens({14, 15, 16, 17}));
    CHECK_TRUE(completed_tail->content_hash != first_block->content_hash);
}

void test_prefix_dedup_and_sharing() {
    pkv::Config config;
    config.block_size = 4;
    config.num_blocks = 16;
    pkv::PagedKVCache cache(config);

    const std::vector<pkv::Token> prompt = tokens({1, 2, 3, 4, 5, 6, 7, 8, 9});
    CHECK_STATUS(cache.create_sequence(1, prompt, 0));
    CHECK_STATUS(cache.create_sequence(2, prompt, 0));
    CHECK_STATUS(cache.create_sequence(
        3, tokens({1, 2, 3, 4, 5, 6, 7, 8, 99}), 0));
    check_balanced(cache);

    const auto first = cache.sequence_info(1);
    const auto second = cache.sequence_info(2);
    const auto third = cache.sequence_info(3);
    CHECK_TRUE(first.has_value() && second.has_value() && third.has_value());

    CHECK_EQ(first->block_ids[0], second->block_ids[0]);
    CHECK_EQ(first->block_ids[1], second->block_ids[1]);
    CHECK_EQ(first->block_ids[0], third->block_ids[0]);
    CHECK_EQ(first->block_ids[1], third->block_ids[1]);
    CHECK_TRUE(first->block_ids[2] != second->block_ids[2]);
    CHECK_TRUE(first->block_ids[2] != third->block_ids[2]);
    CHECK_TRUE(second->block_ids[2] != third->block_ids[2]);

    CHECK_EQ(cache.block_info(first->block_ids[0])->ref_count,
             static_cast<std::int32_t>(3));
    CHECK_EQ(cache.block_info(first->block_ids[1])->ref_count,
             static_cast<std::int32_t>(3));

    const pkv::Stats stats = cache.stats();
    CHECK_EQ(stats.prefix_lookups, static_cast<std::uint64_t>(6));
    CHECK_EQ(stats.prefix_hits, static_cast<std::uint64_t>(4));
    CHECK_EQ(stats.prefix_misses, static_cast<std::uint64_t>(2));
}

void test_cow_fork_isolation() {
    pkv::Config config;
    config.block_size = 4;
    config.num_blocks = 16;
    pkv::PagedKVCache cache(config);

    CHECK_STATUS(cache.create_sequence(1, tokens({1, 2, 3, 4, 7}), 0));
    const auto parent_before = cache.sequence_info(1);
    CHECK_TRUE(parent_before.has_value());
    const pkv::BlockId full_block = parent_before->block_ids[0];
    const pkv::BlockId shared_tail = parent_before->block_ids[1];

    CHECK_STATUS(cache.fork_sequence(1, 2));
    CHECK_STATUS(cache.fork_sequence(1, 3));
    check_balanced(cache);

    CHECK_EQ(cache.block_info(full_block)->ref_count,
             static_cast<std::int32_t>(3));
    CHECK_EQ(cache.block_info(shared_tail)->ref_count,
             static_cast<std::int32_t>(3));
    CHECK_EQ(cache.sequence_info(2)->block_ids[1], shared_tail);
    CHECK_EQ(cache.sequence_info(3)->block_ids[1], shared_tail);

    CHECK_STATUS(cache.append_token(1, 8));
    const auto parent_after = cache.sequence_info(1);
    const pkv::BlockId parent_tail = parent_after->block_ids[1];
    CHECK_TRUE(parent_tail != shared_tail);
    CHECK_EQ(cache.block_info(shared_tail)->ref_count,
             static_cast<std::int32_t>(2));
    CHECK_EQ(cache.block_info(parent_tail)->ref_count,
             static_cast<std::int32_t>(1));

    CHECK_STATUS(cache.append_token(2, 9));
    const auto child_two = cache.sequence_info(2);
    const pkv::BlockId child_two_tail = child_two->block_ids[1];
    CHECK_TRUE(child_two_tail != shared_tail);
    CHECK_TRUE(child_two_tail != parent_tail);
    CHECK_EQ(cache.block_info(shared_tail)->ref_count,
             static_cast<std::int32_t>(1));

    CHECK_STATUS(cache.append_token(3, 10));
    const auto child_three = cache.sequence_info(3);
    CHECK_EQ(child_three->block_ids[1], shared_tail);

    CHECK_EQ(cache.block_info(full_block)->tokens, tokens({1, 2, 3, 4}));
    CHECK_EQ(cache.block_info(parent_tail)->tokens, tokens({7, 8}));
    CHECK_EQ(cache.block_info(child_two_tail)->tokens, tokens({7, 9}));
    CHECK_EQ(cache.block_info(shared_tail)->tokens, tokens({7, 10}));
    CHECK_EQ(cache.sequence_tokens(1), tokens({1, 2, 3, 4, 7, 8}));
    CHECK_EQ(cache.sequence_tokens(2), tokens({1, 2, 3, 4, 7, 9}));
    CHECK_EQ(cache.sequence_tokens(3), tokens({1, 2, 3, 4, 7, 10}));
    check_balanced(cache);
}

void test_lru_eviction() {
    pkv::Config config;
    config.block_size = 2;
    config.num_blocks = 4;
    pkv::PagedKVCache cache(config);

    CHECK_STATUS(cache.create_sequence(1, tokens({1, 2, 3, 4}), 0));
    const auto sequence_one = cache.sequence_info(1);
    const pkv::BlockId oldest = sequence_one->block_ids[0];
    const pkv::BlockId newest = sequence_one->block_ids[1];

    CHECK_STATUS(cache.abort_sequence(1));
    CHECK_EQ(cache.block_info(oldest)->state, pkv::BlockState::Cached);
    CHECK_EQ(cache.block_info(newest)->state, pkv::BlockState::Cached);
    CHECK_EQ(cache.evict_cached_blocks(1), static_cast<std::int32_t>(1));
    CHECK_EQ(cache.block_info(oldest)->state, pkv::BlockState::Free);
    CHECK_EQ(cache.evict_cached_blocks(-1), static_cast<std::int32_t>(1));
    CHECK_EQ(cache.block_info(newest)->state, pkv::BlockState::Free);
    check_balanced(cache);

    CHECK_STATUS(cache.create_sequence(2, tokens({9, 9, 8, 8}), 0));
    CHECK_STATUS(cache.abort_sequence(2));
    CHECK_STATUS(cache.create_sequence(3, 0));
    CHECK_STATUS(cache.append_tokens(3, tokens({7, 7, 6, 6})));
    check_balanced(cache);

    CHECK_STATUS(cache.create_sequence(4, 0));
    CHECK_STATUS(cache.append_token(4, 5));
    check_balanced(cache);
    CHECK_TRUE(cache.stats().cache_evictions >= static_cast<std::uint64_t>(3));
    const auto sequence_four = cache.sequence_info(4);
    CHECK_TRUE(sequence_four.has_value());
    CHECK_EQ(cache.block_info(sequence_four->block_ids[0])->state,
             pkv::BlockState::Active);
    const pkv::AccountingReport final_report = cache.audit();
    CHECK_EQ(final_report.cached_blocks + final_report.active_blocks +
                 final_report.free_blocks,
             static_cast<std::int32_t>(4));
}

void test_swap_out_in_and_priority_preemption() {
    pkv::Config config;
    config.block_size = 2;
    config.num_blocks = 8;
    config.preemption_strategy = pkv::PreemptionStrategy::SwapOut;
    pkv::PagedKVCache cache(config);

    const std::vector<pkv::Token> low_priority = tokens({1, 2, 3, 4, 5, 6});
    const std::vector<pkv::Token> high_priority = tokens({10, 11, 12, 13});
    CHECK_STATUS(cache.create_sequence(1, low_priority, 0));
    CHECK_STATUS(cache.create_sequence(2, high_priority, 10));
    check_balanced(cache);

    CHECK_STATUS(cache.preempt_sequence(1));
    CHECK_EQ(cache.running_sequence_ids(), std::vector<pkv::SequenceId>{2});
    CHECK_EQ(cache.suspended_sequence_ids(), std::vector<pkv::SequenceId>{1});
    pkv::AccountingReport report = cache.audit();
    CHECK_EQ(report.free_blocks, static_cast<std::int32_t>(3));
    CHECK_EQ(report.active_blocks, static_cast<std::int32_t>(2));
    CHECK_EQ(report.cached_blocks, static_cast<std::int32_t>(3));

    CHECK_STATUS(cache.swap_in_sequence(1));
    CHECK_EQ(cache.sequence_tokens(1), low_priority);
    check_balanced(cache);

    CHECK_STATUS(cache.preempt_sequence(1));
    CHECK_EQ(cache.evict_cached_blocks(-1), static_cast<std::int32_t>(3));
    CHECK_STATUS(cache.swap_in_sequence(1));
    CHECK_EQ(cache.sequence_tokens(1), low_priority);
    CHECK_EQ(cache.sequence_tokens(2), high_priority);
    check_balanced(cache);

    pkv::Config pressure_config;
    pressure_config.block_size = 2;
    pressure_config.num_blocks = 4;
    pressure_config.preemption_strategy = pkv::PreemptionStrategy::SwapOut;
    pkv::PagedKVCache pressure(pressure_config);

    CHECK_STATUS(pressure.create_sequence(1, tokens({1, 2, 3, 4}), 0));
    CHECK_STATUS(pressure.create_sequence(2, tokens({10, 11, 12, 13}), 10));
    CHECK_STATUS(pressure.create_sequence(3, 5));
    CHECK_STATUS(pressure.append_tokens(3, tokens({100, 101, 102, 103})));
    check_balanced(pressure);
    CHECK_EQ(pressure.sequence_info(1)->state, pkv::SequenceState::Suspended);
    CHECK_EQ(pressure.sequence_info(2)->state, pkv::SequenceState::Running);
    CHECK_EQ(pressure.sequence_info(3)->state, pkv::SequenceState::Running);
    CHECK_TRUE(pressure.stats().preemptions >= static_cast<std::uint64_t>(1));

    CHECK_STATUS(pressure.swap_in_sequence(1));
    check_balanced(pressure);
    CHECK_EQ(pressure.sequence_info(1)->state, pkv::SequenceState::Running);
    CHECK_EQ(pressure.sequence_info(3)->state, pkv::SequenceState::Suspended);
    CHECK_EQ(pressure.sequence_tokens(1), tokens({1, 2, 3, 4}));
    CHECK_EQ(pressure.sequence_tokens(3), tokens({100, 101, 102, 103}));

    CHECK_STATUS(pressure.swap_in_sequence(3));
    check_balanced(pressure);
    CHECK_EQ(pressure.sequence_info(3)->state, pkv::SequenceState::Running);
    CHECK_EQ(pressure.sequence_info(1)->state, pkv::SequenceState::Suspended);
    CHECK_EQ(pressure.sequence_tokens(3), tokens({100, 101, 102, 103}));
}

void test_recompute_preemption() {
    pkv::Config config;
    config.block_size = 4;
    config.num_blocks = 4;
    config.preemption_strategy = pkv::PreemptionStrategy::Recompute;
    pkv::PagedKVCache cache(config);

    const std::vector<pkv::Token> first = tokens({1, 2, 3, 4, 5, 6, 7, 8});
    const std::vector<pkv::Token> second = tokens({20, 21, 22, 23, 24, 25, 26, 27});
    CHECK_STATUS(cache.create_sequence(1, first, 0));
    CHECK_STATUS(cache.create_sequence(2, second, 10));
    CHECK_STATUS(cache.preempt_sequence(1));
    CHECK_EQ(cache.stats().recomputations, static_cast<std::uint64_t>(1));
    CHECK_EQ(cache.evict_cached_blocks(-1), static_cast<std::int32_t>(2));
    CHECK_STATUS(cache.swap_in_sequence(1));
    CHECK_EQ(cache.sequence_tokens(1), first);
    CHECK_EQ(cache.sequence_tokens(2), second);
    check_balanced(cache);
}

void test_abort_shared_blocks_and_errors() {
    pkv::Config config;
    config.block_size = 4;
    config.num_blocks = 8;
    pkv::PagedKVCache cache(config);

    CHECK_STATUS(cache.create_sequence(1, tokens({1, 2, 3, 4, 5, 6, 7, 8}), 0));
    CHECK_STATUS(cache.fork_sequence(1, 2));
    check_balanced(cache);

    CHECK_STATUS(cache.abort_sequence(1));
    check_balanced(cache);
    const auto child = cache.sequence_info(2);
    CHECK_TRUE(child.has_value());
    CHECK_EQ(cache.block_info(child->block_ids[0])->ref_count,
             static_cast<std::int32_t>(1));

    CHECK_STATUS(cache.abort_sequence(2));
    check_balanced(cache);
    CHECK_EQ(cache.audit().cached_blocks, static_cast<std::int32_t>(2));

    CHECK_TRUE(!cache.append_token(99, 1));
    CHECK_TRUE(!cache.fork_sequence(99, 100));
    CHECK_TRUE(!cache.swap_in_sequence(99));
    CHECK_TRUE(!cache.abort_sequence(99));

    pkv::Config invalid_config;
    invalid_config.block_size = 0;
    CHECK_THROWS(pkv::PagedKVCache(invalid_config));

    const pkv::HashValue first_hash =
        pkv::PagedKVCache::compute_block_hash(0, tokens({1, 2}));
    const pkv::HashValue chained_hash =
        pkv::PagedKVCache::compute_block_hash(first_hash, tokens({3, 4}));
    CHECK_TRUE(first_hash != chained_hash);
}

void test_capacity_failure_rollback() {
    pkv::Config config;
    config.block_size = 4;
    config.num_blocks = 2;
    pkv::PagedKVCache cache(config);

    std::vector<pkv::Token> too_long;
    too_long.reserve(9);
    for (int index = 0; index < 9; ++index) {
        too_long.push_back(static_cast<pkv::Token>(index + 1));
    }

    const pkv::Status status = cache.create_sequence(1, too_long, 0);
    CHECK_TRUE(!status.ok());
    CHECK_EQ(status.code, pkv::StatusCode::NoCapacity);
    check_balanced(cache);
    CHECK_TRUE(cache.running_sequence_ids().empty());
    CHECK_TRUE(cache.suspended_sequence_ids().empty());
    CHECK_EQ(cache.audit().cached_blocks, static_cast<std::int32_t>(2));
    CHECK_EQ(cache.stats().failed_operations, static_cast<std::uint64_t>(1));

    CHECK_STATUS(cache.create_sequence(2, tokens({9, 9, 9, 9}), 0));
    check_balanced(cache);
    CHECK_EQ(cache.audit().active_blocks, static_cast<std::int32_t>(1));
    CHECK_EQ(cache.audit().cached_blocks, static_cast<std::int32_t>(1));
}

}  // namespace

int main() {
    test_basic_append_and_hash();
    test_prefix_dedup_and_sharing();
    test_cow_fork_isolation();
    test_lru_eviction();
    test_swap_out_in_and_priority_preemption();
    test_recompute_preemption();
    test_abort_shared_blocks_and_errors();
    test_capacity_failure_rollback();

    std::cout << "all paged_kv unit tests passed\n";
    return EXIT_SUCCESS;
}
