#include "radix_kv_cache.hpp"

#include <cstddef>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

using kvradix::BlockId;
using kvradix::BlockState;
using kvradix::CopyOp;
using kvradix::NodeId;
using kvradix::NodeView;
using kvradix::RadixKVCache;
using kvradix::SequenceId;
using kvradix::Status;
using kvradix::Token;

#define REQUIRE(condition)                                                       \
    do {                                                                         \
        if (!(condition)) {                                                      \
            std::cerr << __FILE__ << ':' << __LINE__                             \
                      << ": requirement failed: " #condition << '\n';            \
            return false;                                                        \
        }                                                                        \
    } while (false)

bool check_cache(const RadixKVCache& cache, const std::string& where) {
    const auto stats = cache.stats();
    if (stats.free_blocks + stats.tree_owned_blocks +
            stats.uncached_active_blocks !=
        stats.total_blocks) {
        std::cerr << where << ": conservation failed\n";
        return false;
    }

    std::string error;
    if (!cache.check_invariants(&error)) {
        std::cerr << where << ": invariant failed: " << error << '\n';
        return false;
    }
    return true;
}

bool test_mid_edge_split() {
    RadixKVCache cache(16, 4);
    Status status = Status::INVALID_ARGUMENT;
    const std::vector<Token> seed_tokens{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    const SequenceId seed = cache.create_sequence(seed_tokens, &status);
    REQUIRE(status == Status::OK);
    REQUIRE(seed != kvradix::kInvalidSequence);
    REQUIRE(cache.release_sequence(seed) == Status::OK);
    REQUIRE(check_cache(cache, "split/seed"));

    NodeView root_before;
    REQUIRE(cache.node_view(cache.root_id(), root_before));
    REQUIRE(root_before.children.size() == 1U);
    const NodeId original = root_before.children.front();

    NodeView original_before;
    REQUIRE(cache.node_view(original, original_before));
    REQUIRE(original_before.edge.size() == 12U);
    REQUIRE(original_before.blocks.size() == 3U);
    REQUIRE(original_before.ref_count == 0U);

    const std::vector<Token> query{1, 2, 3, 4, 99, 100, 101, 102};
    kvradix::MatchResult match;
    REQUIRE(cache.match_and_pin(query, match) == Status::OK);
    REQUIRE(match.matched_tokens == 4U);
    REQUIRE(match.matched_blocks == 1U);
    REQUIRE(match.node != original);

    NodeView middle;
    REQUIRE(cache.node_view(match.node, middle));
    REQUIRE(middle.parent == cache.root_id());
    REQUIRE(middle.edge.size() == 4U);
    REQUIRE(middle.blocks.size() == 1U);
    REQUIRE(middle.ref_count == 1U);
    REQUIRE(middle.prefix_tokens == 4U);
    REQUIRE(middle.blocks.front() == original_before.blocks.front());

    NodeView remainder;
    REQUIRE(cache.node_view(original, remainder));
    REQUIRE(remainder.parent == match.node);
    REQUIRE(remainder.edge.size() == 8U);
    REQUIRE(remainder.blocks.size() == 2U);
    REQUIRE(remainder.ref_count == 0U);
    REQUIRE(remainder.blocks.front() == original_before.blocks[1]);
    REQUIRE(remainder.blocks.back() == original_before.blocks[2]);

    NodeView root_after;
    REQUIRE(cache.node_view(cache.root_id(), root_after));
    REQUIRE(root_after.children.size() == 1U);
    REQUIRE(root_after.children.front() == match.node);
    REQUIRE(root_after.ref_count == 1U);
    REQUIRE(check_cache(cache, "split/pinned"));

    REQUIRE(cache.unpin(match.node) == Status::OK);
    REQUIRE(cache.node_view(match.node, middle));
    REQUIRE(middle.ref_count == 0U);
    REQUIRE(check_cache(cache, "split/unpinned"));
    return true;
}

bool test_multi_way_fork_cow() {
    RadixKVCache cache(16, 4);
    Status status = Status::INVALID_ARGUMENT;
    const SequenceId parent =
        cache.create_sequence({100, 101, 102}, &status);
    REQUIRE(status == Status::OK);
    REQUIRE(parent != kvradix::kInvalidSequence);

    SequenceId branch_a = kvradix::kInvalidSequence;
    SequenceId branch_b = kvradix::kInvalidSequence;
    REQUIRE(cache.fork_sequence(parent, branch_a) == Status::OK);
    REQUIRE(cache.fork_sequence(parent, branch_b) == Status::OK);
    REQUIRE(check_cache(cache, "cow/forked"));

    kvradix::SequenceInfo parent_info;
    REQUIRE(cache.sequence_info(parent, parent_info));
    REQUIRE(parent_info.blocks.size() == 1U);
    const BlockId shared_source = parent_info.blocks.front();

    kvradix::BlockInfo source_info;
    REQUIRE(cache.block_info(shared_source, source_info));
    REQUIRE(source_info.state == BlockState::UNCACHED_ACTIVE);
    REQUIRE(source_info.ref_count == 3U);
    REQUIRE(source_info.valid_tokens == 3U);

    std::vector<CopyOp> ops_a;
    std::vector<CopyOp> ops_b;
    REQUIRE(cache.append(branch_a, {103}, &ops_a) == Status::OK);
    REQUIRE(cache.append(branch_b, {203}, &ops_b) == Status::OK);
    REQUIRE(ops_a.size() == 1U);
    REQUIRE(ops_b.size() == 1U);
    REQUIRE(ops_a.front().src_block == shared_source);
    REQUIRE(ops_b.front().src_block == shared_source);
    REQUIRE(ops_a.front().dst_block != shared_source);
    REQUIRE(ops_b.front().dst_block != shared_source);
    REQUIRE(ops_a.front().dst_block != ops_b.front().dst_block);
    REQUIRE(ops_a.front().valid_tokens == 3U);
    REQUIRE(ops_b.front().valid_tokens == 3U);

    kvradix::BlockInfo source_after;
    REQUIRE(cache.block_info(shared_source, source_after));
    REQUIRE(source_after.ref_count == 1U);
    REQUIRE(source_after.valid_tokens == 3U);

    kvradix::SequenceInfo branch_a_info;
    kvradix::SequenceInfo branch_b_info;
    REQUIRE(cache.sequence_info(branch_a, branch_a_info));
    REQUIRE(cache.sequence_info(branch_b, branch_b_info));
    REQUIRE(branch_a_info.blocks.front() == ops_a.front().dst_block);
    REQUIRE(branch_b_info.blocks.front() == ops_b.front().dst_block);
    REQUIRE(branch_a_info.tokens.back() == 103);
    REQUIRE(branch_b_info.tokens.back() == 203);

    kvradix::BlockInfo copied_a;
    kvradix::BlockInfo copied_b;
    REQUIRE(cache.block_info(ops_a.front().dst_block, copied_a));
    REQUIRE(cache.block_info(ops_b.front().dst_block, copied_b));
    REQUIRE(copied_a.state == BlockState::TREE_OWNED);
    REQUIRE(copied_a.valid_tokens == 4U);
    REQUIRE(copied_b.state == BlockState::UNCACHED_ACTIVE);
    REQUIRE(copied_b.valid_tokens == 4U);

    REQUIRE(cache.stats().tree_owned_blocks == 1U);
    REQUIRE(cache.stats().uncached_active_blocks == 2U);
    REQUIRE(check_cache(cache, "cow/appended"));

    REQUIRE(cache.release_sequence(parent) == Status::OK);
    REQUIRE(cache.release_sequence(branch_a) == Status::OK);
    REQUIRE(cache.release_sequence(branch_b) == Status::OK);
    REQUIRE(check_cache(cache, "cow/released"));
    return true;
}

bool test_cascading_leaf_eviction() {
    RadixKVCache cache(6, 4);
    Status status = Status::INVALID_ARGUMENT;
    const SequenceId seed =
        cache.create_sequence({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}, &status);
    REQUIRE(status == Status::OK);
    REQUIRE(cache.release_sequence(seed) == Status::OK);

    kvradix::MatchResult split;
    REQUIRE(cache.match_and_pin({1, 2, 3, 4, 99}, split) == Status::OK);
    REQUIRE(split.matched_tokens == 4U);
    NodeView middle;
    REQUIRE(cache.node_view(split.node, middle));
    REQUIRE(middle.children.size() == 1U);
    const NodeId remainder = middle.children.front();
    REQUIRE(cache.unpin(split.node) == Status::OK);
    REQUIRE(check_cache(cache, "cascade/prepared"));

    REQUIRE(cache.stats().free_blocks == 3U);
    REQUIRE(cache.stats().tree_owned_blocks == 3U);

    kvradix::EvictResult evicted;
    REQUIRE(cache.evict(6, &evicted) == Status::OK);
    REQUIRE(evicted.freed_blocks == 3U);
    REQUIRE(evicted.evicted_nodes.size() == 2U);
    REQUIRE(evicted.evicted_nodes.front() == remainder);
    REQUIRE(evicted.evicted_nodes.back() == split.node);
    REQUIRE(cache.stats().free_blocks == 6U);
    REQUIRE(cache.stats().tree_owned_blocks == 0U);
    REQUIRE(cache.tree_node_count() == 1U);
    REQUIRE(check_cache(cache, "cascade/evicted"));
    return true;
}

bool test_leaf_lru_order() {
    RadixKVCache cache(4, 4);
    Status status = Status::INVALID_ARGUMENT;
    const SequenceId older = cache.create_sequence({1, 2, 3, 4}, &status);
    REQUIRE(status == Status::OK);
    REQUIRE(cache.release_sequence(older) == Status::OK);

    const SequenceId newer = cache.create_sequence({5, 6, 7, 8}, &status);
    REQUIRE(status == Status::OK);
    REQUIRE(cache.release_sequence(newer) == Status::OK);
    REQUIRE(check_cache(cache, "lru/prepared"));

    NodeView root;
    REQUIRE(cache.node_view(cache.root_id(), root));
    REQUIRE(root.children.size() == 2U);
    const NodeId older_node = root.children.front();
    const NodeId newer_node = root.children.back();

    REQUIRE(cache.stats().free_blocks == 2U);
    kvradix::EvictResult evicted;
    REQUIRE(cache.evict(3, &evicted) == Status::OK);
    REQUIRE(evicted.freed_blocks == 1U);
    REQUIRE(evicted.evicted_nodes.size() == 1U);
    REQUIRE(evicted.evicted_nodes.front() == older_node);

    NodeView surviving;
    REQUIRE(cache.node_view(newer_node, surviving));
    REQUIRE(surviving.edge.size() == 4U);
    REQUIRE(surviving.ref_count == 0U);
    NodeView missing;
    REQUIRE(!cache.node_view(older_node, missing));
    REQUIRE(cache.stats().free_blocks == 3U);
    REQUIRE(check_cache(cache, "lru/evicted"));
    return true;
}

bool test_edge_compression_after_eviction() {
    RadixKVCache cache(5, 4);
    Status status = Status::INVALID_ARGUMENT;
    const SequenceId seed =
        cache.create_sequence({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}, &status);
    REQUIRE(status == Status::OK);
    REQUIRE(cache.release_sequence(seed) == Status::OK);

    kvradix::MatchResult split;
    REQUIRE(cache.match_and_pin({1, 2, 3, 4, 99}, split) == Status::OK);
    const NodeId parent_node = split.node;
    REQUIRE(cache.unpin(parent_node) == Status::OK);

    const SequenceId branch =
        cache.create_sequence({1, 2, 3, 4, 9, 10, 11, 12}, &status);
    REQUIRE(status == Status::OK);
    REQUIRE(cache.release_sequence(branch) == Status::OK);
    REQUIRE(check_cache(cache, "compress/prepared"));

    NodeView parent_before;
    REQUIRE(cache.node_view(parent_node, parent_before));
    REQUIRE(parent_before.children.size() == 2U);
    REQUIRE(parent_before.edge.size() == 4U);
    REQUIRE(cache.stats().free_blocks == 1U);

    kvradix::EvictResult evicted;
    REQUIRE(cache.evict(2, &evicted) == Status::OK);
    REQUIRE(evicted.freed_blocks == 2U);
    REQUIRE(check_cache(cache, "compress/evicted"));

    NodeView parent_after;
    REQUIRE(cache.node_view(parent_node, parent_after));
    REQUIRE(parent_after.children.empty());
    REQUIRE(parent_after.edge.size() == 8U);
    REQUIRE(parent_after.blocks.size() == 2U);
    REQUIRE(parent_after.ref_count == 0U);
    REQUIRE(parent_after.blocks.front() == parent_before.blocks.front());
    REQUIRE(cache.stats().free_blocks == 3U);
    REQUIRE(cache.stats().tree_owned_blocks == 2U);
    return true;
}

bool test_oom_is_atomic() {
    RadixKVCache cache(2, 2);
    Status status = Status::INVALID_ARGUMENT;
    const SequenceId first = cache.create_sequence({1, 2}, &status);
    REQUIRE(status == Status::OK);
    const SequenceId second = cache.create_sequence({3, 4}, &status);
    REQUIRE(status == Status::OK);
    REQUIRE(check_cache(cache, "oom/prepared"));

    REQUIRE(cache.stats().free_blocks == 0U);
    REQUIRE(cache.stats().tree_owned_blocks == 2U);
    REQUIRE(cache.stats().uncached_active_blocks == 0U);
    REQUIRE(cache.reclaimable_blocks() == 0U);
    REQUIRE(cache.tree_node_count() == 3U);

    kvradix::SequenceInfo first_before;
    REQUIRE(cache.sequence_info(first, first_before));
    kvradix::SequenceInfo second_before;
    REQUIRE(cache.sequence_info(second, second_before));
    const std::size_t node_count_before = cache.tree_node_count();

    std::vector<CopyOp> ops;
    REQUIRE(cache.append(first, {5, 6}, &ops) ==
            Status::OOM_PREEMPT_REQUIRED);
    REQUIRE(ops.empty());
    REQUIRE(cache.tree_node_count() == node_count_before);
    REQUIRE(cache.stats().free_blocks == 0U);
    REQUIRE(cache.stats().tree_owned_blocks == 2U);

    kvradix::SequenceInfo first_after;
    REQUIRE(cache.sequence_info(first, first_after));
    REQUIRE(first_after.tokens == first_before.tokens);
    REQUIRE(first_after.blocks == first_before.blocks);
    REQUIRE(cache.has_sequence(second));
    REQUIRE(check_cache(cache, "oom/unchanged"));

    REQUIRE(kvradix::OOM_PREEMPT_REQUIRED ==
            Status::OOM_PREEMPT_REQUIRED);
    return true;
}

bool test_cow_copy_op_stays_valid_when_prefix_already_cached() {
    RadixKVCache cache(8, 4);
    Status status = Status::INVALID_ARGUMENT;
    const SequenceId parent =
        cache.create_sequence({10, 11, 12}, &status);
    REQUIRE(status == Status::OK);

    SequenceId first = kvradix::kInvalidSequence;
    SequenceId second = kvradix::kInvalidSequence;
    REQUIRE(cache.fork_sequence(parent, first) == Status::OK);
    REQUIRE(cache.fork_sequence(parent, second) == Status::OK);

    std::vector<CopyOp> first_ops;
    REQUIRE(cache.append(first, {13}, &first_ops) == Status::OK);
    REQUIRE(first_ops.size() == 1U);

    std::vector<CopyOp> second_ops;
    REQUIRE(cache.append(second, {13}, &second_ops) == Status::OK);
    REQUIRE(second_ops.size() == 1U);

    kvradix::SequenceInfo second_info;
    REQUIRE(cache.sequence_info(second, second_info));
    const BlockId second_copy = second_ops.front().dst_block;
    REQUIRE(second_info.blocks.front() == second_copy);

    kvradix::BlockInfo copied;
    REQUIRE(cache.block_info(second_copy, copied));
    REQUIRE(copied.state == BlockState::UNCACHED_ACTIVE);
    REQUIRE(copied.ref_count == 1U);
    REQUIRE(copied.valid_tokens == 4U);
    REQUIRE(cache.stats().tree_owned_blocks == 1U);
    REQUIRE(cache.stats().uncached_active_blocks == 2U);
    REQUIRE(check_cache(cache, "cow/pending-copy"));
    return true;
}

bool test_empty_prefix_and_fork() {
    RadixKVCache cache(3, 2);
    Status status = Status::INVALID_ARGUMENT;
    const SequenceId empty = cache.create_sequence({}, &status);
    REQUIRE(status == Status::OK);
    REQUIRE(empty != kvradix::kInvalidSequence);

    NodeView root;
    REQUIRE(cache.node_view(cache.root_id(), root));
    REQUIRE(root.ref_count == 1U);

    SequenceId child = kvradix::kInvalidSequence;
    REQUIRE(cache.fork_sequence(empty, child) == Status::OK);
    REQUIRE(cache.node_view(cache.root_id(), root));
    REQUIRE(root.ref_count == 2U);

    std::vector<CopyOp> ops;
    REQUIRE(cache.append(child, {7, 8}, &ops) == Status::OK);
    REQUIRE(ops.empty());
    REQUIRE(cache.stats().tree_owned_blocks == 1U);
    REQUIRE(check_cache(cache, "empty/fork"));
    return true;
}

bool test_randomized_invariants() {
    RadixKVCache cache(24, 3);
    std::mt19937_64 rng(0x5eed1234ULL);
    std::vector<SequenceId> live;
    std::vector<NodeId> manual_pins;

    auto random_tokens = [&rng](std::size_t count) {
        std::vector<Token> tokens;
        tokens.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            tokens.push_back(static_cast<Token>(1U + (rng() % 7U)));
        }
        return tokens;
    };

    for (std::size_t step = 0; step < 500U; ++step) {
        const std::uint64_t op = rng() % 10U;
        if (op <= 2U && live.size() < 8U) {
            const std::size_t length = static_cast<std::size_t>(rng() % 13U);
            SequenceId id = kvradix::kInvalidSequence;
            const Status status = cache.create_sequence(
                random_tokens(length), id, nullptr);
            REQUIRE(status == Status::OK ||
                    status == Status::OOM_PREEMPT_REQUIRED);
            if (status == Status::OK) {
                live.push_back(id);
            }
        } else if (op <= 5U && !live.empty()) {
            const std::size_t index =
                static_cast<std::size_t>(rng() % live.size());
            std::vector<CopyOp> ops;
            const Status status =
                cache.append(live[index],
                             random_tokens(static_cast<std::size_t>(rng() % 6U)),
                             &ops);
            REQUIRE(status == Status::OK ||
                    status == Status::OOM_PREEMPT_REQUIRED);
        } else if (op == 6U && !live.empty()) {
            const std::size_t index =
                static_cast<std::size_t>(rng() % live.size());
            SequenceId child = kvradix::kInvalidSequence;
            const Status status = cache.fork_sequence(live[index], child);
            REQUIRE(status == Status::OK);
            live.push_back(child);
        } else if (op == 7U && !live.empty()) {
            const std::size_t index =
                static_cast<std::size_t>(rng() % live.size());
            REQUIRE(cache.release_sequence(live[index]) == Status::OK);
            live.erase(live.begin() +
                       static_cast<std::vector<SequenceId>::difference_type>(index));
        } else if (op == 8U) {
            const std::vector<Token> tokens =
                random_tokens(static_cast<std::size_t>(rng() % 10U));
            kvradix::MatchResult match;
            REQUIRE(cache.match_and_pin(tokens, match) == Status::OK);
            manual_pins.push_back(match.node);
        } else if (!manual_pins.empty()) {
            const std::size_t index =
                static_cast<std::size_t>(rng() % manual_pins.size());
            REQUIRE(cache.unpin(manual_pins[index]) == Status::OK);
            manual_pins.erase(
                manual_pins.begin() +
                static_cast<std::vector<NodeId>::difference_type>(index));
        }

        kvradix::EvictResult evicted;
        const Status evict_status =
            cache.evict(static_cast<std::size_t>(rng() % 4U), &evicted);
        REQUIRE(evict_status == Status::OK ||
                evict_status == Status::OOM_PREEMPT_REQUIRED);
        REQUIRE(check_cache(cache, "random/step"));
    }

    for (const NodeId node : manual_pins) {
        REQUIRE(cache.unpin(node) == Status::OK);
    }
    manual_pins.clear();
    for (const SequenceId id : live) {
        REQUIRE(cache.release_sequence(id) == Status::OK);
    }
    live.clear();

    static_cast<void>(cache.compact_inactive());
    REQUIRE(cache.evict(cache.total_blocks()) == Status::OK);
    REQUIRE(cache.free_blocks() == cache.total_blocks());
    REQUIRE(cache.tree_owned_blocks() == 0U);
    REQUIRE(cache.uncached_active_blocks() == 0U);
    REQUIRE(cache.tree_node_count() == 1U);
    REQUIRE(check_cache(cache, "random/drained"));
    return true;
}

} // namespace

int main() {
    const bool ok = test_mid_edge_split() && test_multi_way_fork_cow() &&
                    test_cascading_leaf_eviction() && test_leaf_lru_order() &&
                    test_edge_compression_after_eviction() && test_oom_is_atomic() &&
                    test_cow_copy_op_stays_valid_when_prefix_already_cached() &&
                    test_empty_prefix_and_fork() && test_randomized_invariants();
    if (!ok) {
        return 1;
    }
    std::cout << "all radix KV cache tests passed\n";
    return 0;
}
