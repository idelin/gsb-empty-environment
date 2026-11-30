#ifndef RADIX_KV_CACHE_HPP
#define RADIX_KV_CACHE_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace kvradix {

using Token = std::int32_t;
using BlockId = std::uint32_t;
using NodeId = std::uint64_t;
using SequenceId = std::uint64_t;

inline constexpr BlockId kInvalidBlock = std::numeric_limits<BlockId>::max();
inline constexpr NodeId kInvalidNode = std::numeric_limits<NodeId>::max();
inline constexpr SequenceId kInvalidSequence = std::numeric_limits<SequenceId>::max();

enum class Status : std::uint8_t {
    OK = 0,
    INVALID_ARGUMENT,
    NOT_FOUND,
    OOM_PREEMPT_REQUIRED,
    INTERNAL_ERROR,
};

using CacheStatus = Status;
using Result = Status;
using KVStatus = Status;

// Convenience spelling for callers that do not want to qualify the enumerator.
inline constexpr Status OOM_PREEMPT_REQUIRED = Status::OOM_PREEMPT_REQUIRED;

enum class BlockState : std::uint8_t {
    FREE = 0,
    TREE_OWNED,
    UNCACHED_ACTIVE,
};

struct CopyOp {
    BlockId src_block{kInvalidBlock};
    BlockId dst_block{kInvalidBlock};
    std::size_t valid_tokens{0};

    friend bool operator==(const CopyOp& lhs, const CopyOp& rhs) noexcept {
        return lhs.src_block == rhs.src_block && lhs.dst_block == rhs.dst_block &&
               lhs.valid_tokens == rhs.valid_tokens;
    }

    friend bool operator!=(const CopyOp& lhs, const CopyOp& rhs) noexcept {
        return !(lhs == rhs);
    }
};

struct MatchResult {
    Status status{Status::OK};
    NodeId node{kInvalidNode};
    std::size_t matched_tokens{0};
    std::size_t matched_blocks{0};
};

struct NodeView {
    NodeId id{kInvalidNode};
    NodeId parent{kInvalidNode};
    std::vector<Token> edge;
    std::vector<BlockId> blocks;
    std::size_t ref_count{0};
    std::uint64_t last_access_tick{0};
    std::size_t prefix_tokens{0};
    std::vector<NodeId> children;
};

struct BlockInfo {
    BlockId id{kInvalidBlock};
    BlockState state{BlockState::FREE};
    std::size_t ref_count{0};
    std::size_t valid_tokens{0};
    NodeId owner_node{kInvalidNode};
};

struct SequenceInfo {
    SequenceId id{kInvalidSequence};
    std::vector<Token> tokens;
    std::vector<BlockId> blocks;
    std::vector<std::size_t> valid_tokens;
    NodeId cached_endpoint{kInvalidNode};
    std::size_t cached_blocks{0};
};

struct CacheStats {
    std::size_t total_blocks{0};
    std::size_t free_blocks{0};
    std::size_t tree_owned_blocks{0};
    std::size_t uncached_active_blocks{0};
    std::size_t tree_nodes{0};
    std::size_t sequences{0};
};

struct EvictResult {
    Status status{Status::OK};
    std::size_t requested_blocks{0};
    std::size_t freed_blocks{0};
    std::vector<NodeId> evicted_nodes;
    std::vector<BlockId> freed_block_ids;
};

class RadixKVCache {
public:
    using TokenVector = std::vector<Token>;
    using CopyOpVector = std::vector<CopyOp>;

    RadixKVCache(std::size_t total_blocks, std::size_t block_size)
        : block_size_(block_size), free_blocks_(total_blocks), total_blocks_(total_blocks) {
        if (block_size_ == 0) {
            throw std::invalid_argument("block_size must be greater than zero");
        }
        if (total_blocks_ >
            static_cast<std::size_t>(std::numeric_limits<BlockId>::max())) {
            throw std::invalid_argument("total_blocks is too large for BlockId");
        }

        blocks_.resize(total_blocks_);
        for (std::size_t i = 0; i < total_blocks_; ++i) {
            free_set_.insert(static_cast<BlockId>(i));
        }

        Node root;
        root.id = kRoot;
        root.parent = kInvalidNode;
        nodes_.emplace(root.id, std::move(root));
        next_node_id_ = kRoot + 1U;
        next_sequence_id_ = 1U;
    }

    RadixKVCache(const RadixKVCache&) = delete;
    RadixKVCache& operator=(const RadixKVCache&) = delete;
    RadixKVCache(RadixKVCache&&) = delete;
    RadixKVCache& operator=(RadixKVCache&&) = delete;
    ~RadixKVCache() = default;

    std::size_t block_size() const noexcept {
        return block_size_;
    }

    std::size_t total_blocks() const noexcept {
        return total_blocks_;
    }

    std::size_t free_blocks() const noexcept {
        return free_blocks_;
    }

    std::size_t tree_owned_blocks() const noexcept {
        return tree_owned_blocks_;
    }

    std::size_t uncached_active_blocks() const noexcept {
        return uncached_active_blocks_;
    }

    std::size_t tree_node_count() const noexcept {
        return nodes_.size();
    }

    std::size_t sequence_count() const noexcept {
        return sequences_.size();
    }

    NodeId root_id() const noexcept {
        return kRoot;
    }

    std::uint64_t current_tick() const noexcept {
        return tick_;
    }

    CacheStats stats() const noexcept {
        CacheStats out;
        out.total_blocks = total_blocks_;
        out.free_blocks = free_blocks_;
        out.tree_owned_blocks = tree_owned_blocks_;
        out.uncached_active_blocks = uncached_active_blocks_;
        out.tree_nodes = nodes_.size();
        out.sequences = sequences_.size();
        return out;
    }

    bool conservation_holds() const noexcept {
        return free_blocks_ + tree_owned_blocks_ + uncached_active_blocks_ ==
               total_blocks_;
    }

    std::size_t reclaimable_blocks() const noexcept {
        std::size_t count = 0;
        for (const auto& entry : nodes_) {
            const Node& node = entry.second;
            if (node.id != kRoot && node.ref_count == 0) {
                count += node.blocks.size();
            }
        }
        return count;
    }

    std::size_t available_blocks() const noexcept {
        return free_blocks_ + reclaimable_blocks();
    }

    // Splits a compressed edge at a block boundary when the requested prefix
    // ends in the middle of that edge, then pins the root-to-node path.
    MatchResult match_and_pin(const TokenVector& tokens) {
        MatchResult result;
        const Status status = match_and_pin(tokens, result);
        result.status = status;
        return result;
    }

    Status match_and_pin(const TokenVector& tokens, MatchResult& result) {
        result = MatchResult{};
        const NodeId endpoint = match_and_pin_impl(tokens);
        if (endpoint == kInvalidNode) {
            result.status = Status::INTERNAL_ERROR;
            return result.status;
        }
        manual_pins_.push_back(endpoint);
        result.status = Status::OK;
        result.node = endpoint;
        result.matched_tokens = nodes_.at(endpoint).prefix_tokens;
        result.matched_blocks = result.matched_tokens / block_size_;
        return result.status;
    }

    // Releases one manual pin previously acquired through match_and_pin().
    Status unpin(NodeId endpoint) {
        auto it = std::find(manual_pins_.begin(), manual_pins_.end(), endpoint);
        if (it == manual_pins_.end() || !path_has_live_pins(endpoint)) {
            return Status::NOT_FOUND;
        }
        manual_pins_.erase(it);
        unpin_path(endpoint);
        return Status::OK;
    }

    Status create_sequence(const TokenVector& tokens, SequenceId& sequence_id,
                           MatchResult* match_result = nullptr) {
        sequence_id = kInvalidSequence;
        if (match_result != nullptr) {
            *match_result = MatchResult{};
        }

        const std::size_t total_needed = blocks_for_tokens(tokens.size());
        std::size_t matched_blocks = preview_match_blocks(tokens);
        if (matched_blocks > total_needed) {
            return report_error(Status::INTERNAL_ERROR, match_result);
        }

        // Eviction can remove an otherwise reusable inactive prefix. Recompute
        // the match after every eviction until the free pool alone can cover
        // all blocks that the eventual insertion will allocate.
        Status status = Status::OK;
        for (;;) {
            const std::size_t required = total_needed - matched_blocks;
            status = ensure_free_blocks(required);
            if (status != Status::OK) {
                return report_error(status, match_result);
            }
            const std::size_t rechecked = preview_match_blocks(tokens);
            if (free_blocks_ >= total_needed - rechecked) {
                matched_blocks = rechecked;
                break;
            }
            matched_blocks = rechecked;
        }

        const NodeId endpoint = match_and_pin_impl(tokens);
        if (endpoint == kInvalidNode) {
            return report_error(Status::INTERNAL_ERROR, match_result);
        }

        Sequence sequence;
        sequence.id = next_sequence_id_++;
        sequence.cached_endpoint = endpoint;
        sequence.cached_blocks = matched_blocks;

        const auto matched_end =
            tokens.begin() + static_cast<TokenVector::difference_type>(
                                 nodes_.at(endpoint).prefix_tokens);
        sequence.tokens.assign(tokens.begin(), matched_end);
        sequence.blocks = path_blocks(endpoint);
        sequence.valid_tokens.assign(sequence.blocks.size(), block_size_);
        for (const BlockId block : sequence.blocks) {
            ++blocks_[index_of(block)].ref_count;
        }

        if (matched_end != tokens.end()) {
            TokenVector remainder(matched_end, tokens.end());
            status = append_tokens_impl(sequence, remainder, nullptr, false);
            if (status != Status::OK) {
                rollback_new_sequence(sequence);
                return report_error(status, match_result);
            }
        }

        MatchResult local_match;
        local_match.status = Status::OK;
        local_match.node = endpoint;
        local_match.matched_tokens = nodes_.at(endpoint).prefix_tokens;
        local_match.matched_blocks = matched_blocks;

        sequence_id = sequence.id;
        sequences_.emplace(sequence.id, std::move(sequence));

        if (match_result != nullptr) {
            *match_result = local_match;
        }
        return Status::OK;
    }

    SequenceId create_sequence(const TokenVector& tokens, Status* status = nullptr) {
        SequenceId id = kInvalidSequence;
        const Status result = create_sequence(tokens, id, nullptr);
        if (status != nullptr) {
            *status = result;
        }
        return id;
    }

    Status append(SequenceId sequence_id, const TokenVector& tokens,
                  CopyOpVector* copy_ops = nullptr) {
        auto it = sequences_.find(sequence_id);
        if (it == sequences_.end()) {
            return Status::NOT_FOUND;
        }
        return append_tokens_impl(it->second, tokens, copy_ops, true);
    }

    Status append(SequenceId sequence_id, Token token,
                  CopyOpVector* copy_ops = nullptr) {
        const TokenVector incoming{token};
        return append(sequence_id, incoming, copy_ops);
    }

    Status append_sequence(SequenceId sequence_id, const TokenVector& tokens,
                           CopyOpVector* copy_ops = nullptr) {
        return append(sequence_id, tokens, copy_ops);
    }

    // A fork shares every block currently owned by the parent. A partially
    // valid tail is intentionally shared too; the next append performs COW.
    Status fork_sequence(SequenceId parent_id, SequenceId& child_id,
                         CopyOpVector* copy_ops = nullptr) {
        static_cast<void>(copy_ops);
        child_id = kInvalidSequence;

        const auto it = sequences_.find(parent_id);
        if (it == sequences_.end()) {
            return Status::NOT_FOUND;
        }

        Sequence child = it->second;
        child.id = next_sequence_id_++;
        for (const BlockId block : child.blocks) {
            ++blocks_[index_of(block)].ref_count;
        }
        pin_path(child.cached_endpoint);

        child_id = child.id;
        sequences_.emplace(child.id, std::move(child));
        return Status::OK;
    }

    SequenceId fork_sequence(SequenceId parent_id, Status* status = nullptr) {
        SequenceId child_id = kInvalidSequence;
        const Status result = fork_sequence(parent_id, child_id, nullptr);
        if (status != nullptr) {
            *status = result;
        }
        return child_id;
    }

    Status release_sequence(SequenceId sequence_id) {
        const auto it = sequences_.find(sequence_id);
        if (it == sequences_.end()) {
            return Status::NOT_FOUND;
        }

        Sequence& sequence = it->second;
        const NodeId endpoint = sequence.cached_endpoint;
        const std::vector<BlockId> blocks = sequence.blocks;
        unpin_path(endpoint);
        for (const BlockId block : blocks) {
            decrement_block_ref(block);
        }
        sequences_.erase(it);
        return Status::OK;
    }

    bool has_sequence(SequenceId sequence_id) const {
        return sequences_.find(sequence_id) != sequences_.end();
    }

    bool node_view(NodeId node_id, NodeView& out) const {
        const auto it = nodes_.find(node_id);
        if (it == nodes_.end()) {
            return false;
        }
        const Node& node = it->second;
        out.id = node.id;
        out.parent = node.parent;
        out.edge = node.edge;
        out.blocks = node.blocks;
        out.ref_count = node.ref_count;
        out.last_access_tick = node.last_access_tick;
        out.prefix_tokens = node.prefix_tokens;
        out.children.clear();
        out.children.reserve(node.children.size());
        for (const auto& child : node.children) {
            out.children.push_back(child.second);
        }
        return true;
    }

    bool block_info(BlockId block_id, BlockInfo& out) const {
        if (block_id == kInvalidBlock || index_of(block_id) >= blocks_.size()) {
            return false;
        }
        const Block& block = blocks_[index_of(block_id)];
        out.id = block_id;
        out.state = block.state;
        out.ref_count = block.ref_count;
        out.valid_tokens = block.valid_tokens;
        out.owner_node = block.owner_node;
        return true;
    }

    bool sequence_info(SequenceId sequence_id, SequenceInfo& out) const {
        const auto it = sequences_.find(sequence_id);
        if (it == sequences_.end()) {
            return false;
        }
        const Sequence& sequence = it->second;
        out.id = sequence.id;
        out.tokens = sequence.tokens;
        out.blocks = sequence.blocks;
        out.valid_tokens = sequence.valid_tokens;
        out.cached_endpoint = sequence.cached_endpoint;
        out.cached_blocks = sequence.cached_blocks;
        return true;
    }

    // Evicts only ref_count == 0 leaves, in ascending last_access_tick order.
    // The check is transactional: if the pool cannot supply needed_blocks,
    // neither the pool nor the tree is modified.
    Status evict(std::size_t needed_blocks, EvictResult* result = nullptr) {
        EvictResult local;
        local.requested_blocks = needed_blocks;

        if (free_blocks_ >= needed_blocks) {
            local.status = Status::OK;
            if (result != nullptr) {
                *result = std::move(local);
            }
            return Status::OK;
        }

        if (free_blocks_ + reclaimable_blocks() < needed_blocks) {
            local.status = Status::OOM_PREEMPT_REQUIRED;
            if (result != nullptr) {
                *result = std::move(local);
            }
            return local.status;
        }

        while (free_blocks_ < needed_blocks) {
            if (!evict_one_leaf(local)) {
                local.status = Status::OOM_PREEMPT_REQUIRED;
                if (result != nullptr) {
                    *result = std::move(local);
                }
                return local.status;
            }
        }

        local.status = Status::OK;
        if (result != nullptr) {
            *result = std::move(local);
        }
        return Status::OK;
    }

    Status evict_lru(std::size_t needed_blocks, EvictResult* result = nullptr) {
        return evict(needed_blocks, result);
    }

    EvictResult evict_for(std::size_t needed_blocks) {
        EvictResult result;
        static_cast<void>(evict(needed_blocks, &result));
        return result;
    }

    // Compresses inactive unary internal nodes. This is also performed
    // automatically for parents touched by leaf eviction.
    std::size_t compact_inactive() {
        std::size_t total_merges = 0;
        bool changed = true;
        while (changed) {
            changed = false;
            std::vector<NodeId> ids;
            ids.reserve(nodes_.size());
            for (const auto& entry : nodes_) {
                ids.push_back(entry.first);
            }
            for (const NodeId id : ids) {
                if (nodes_.find(id) == nodes_.end()) {
                    continue;
                }
                const std::size_t merges = compress_at(id);
                if (merges != 0) {
                    total_merges += merges;
                    changed = true;
                }
            }
        }
        return total_merges;
    }

    bool check_invariants(std::string* error = nullptr) const {
        auto fail = [error](const std::string& message) {
            if (error != nullptr) {
                *error = message;
            }
            return false;
        };

        if (free_blocks_ + tree_owned_blocks_ + uncached_active_blocks_ !=
            total_blocks_) {
            return fail("block conservation is broken");
        }
        if (blocks_.size() != total_blocks_) {
            return fail("block pool size mismatch");
        }
        if (nodes_.find(kRoot) == nodes_.end()) {
            return fail("root node is missing");
        }

        const Node& root = nodes_.at(kRoot);
        if (root.parent != kInvalidNode || !root.edge.empty() || !root.blocks.empty() ||
            root.prefix_tokens != 0) {
            return fail("root node is malformed");
        }

        std::size_t counted_tree_blocks = 0;
        for (const auto& entry : nodes_) {
            const Node& node = entry.second;
            if (node.id != entry.first) {
                return fail("node id/index mismatch");
            }
            if (node.id != kRoot) {
                if (node.edge.empty()) {
                    return fail("non-root node has an empty edge");
                }
                if (node.edge.size() % block_size_ != 0) {
                    return fail("edge is not block aligned");
                }
                if (node.blocks.size() != node.edge.size() / block_size_) {
                    return fail("edge/block count mismatch");
                }
            }
            if (node.children.size() !=
                static_cast<std::size_t>(std::count_if(
                    nodes_.begin(), nodes_.end(), [&node](const auto& candidate) {
                        return candidate.second.parent == node.id;
                    }))) {
                return fail("child map is inconsistent");
            }
            for (const auto& child_entry : node.children) {
                const auto child_it = nodes_.find(child_entry.second);
                if (child_it == nodes_.end()) {
                    return fail("child id is dangling");
                }
                const Node& child = child_it->second;
                if (child.parent != node.id) {
                    return fail("child parent link is inconsistent");
                }
                if (child.edge.empty() || child.edge.front() != child_entry.first) {
                    return fail("child map key does not match edge");
                }
                if (child.ref_count > node.ref_count) {
                    return fail("child ref_count exceeds parent ref_count");
                }
                if (child.prefix_tokens != node.prefix_tokens + child.edge.size()) {
                    return fail("child prefix length is inconsistent");
                }
            }
            if (node.prefix_tokens % block_size_ != 0) {
                return fail("node prefix is not block aligned");
            }
            if (node.prefix_tokens != 0 &&
                node.prefix_tokens != node.edge.size() + nodes_.at(node.parent).prefix_tokens) {
                return fail("node prefix/edge mismatch");
            }

            counted_tree_blocks += node.blocks.size();
            for (const BlockId block_id : node.blocks) {
                if (block_id == kInvalidBlock || index_of(block_id) >= blocks_.size()) {
                    return fail("node references an invalid block");
                }
                const Block& block = blocks_[index_of(block_id)];
                if (block.state != BlockState::TREE_OWNED ||
                    block.owner_node != node.id || block.valid_tokens != block_size_) {
                    return fail("tree block metadata is inconsistent");
                }
            }

            const bool should_be_evictable =
                node.id != kRoot && node.children.empty() && node.ref_count == 0;
            const auto evict_it =
                evictable_.find({node.last_access_tick, node.id});
            if (should_be_evictable != (evict_it != evictable_.end())) {
                return fail("evictable set does not match inactive leaves");
            }
        }
        if (counted_tree_blocks != tree_owned_blocks_) {
            return fail("tree-owned block counter mismatch");
        }

        std::vector<std::size_t> expected_block_refs(blocks_.size(), 0);
        std::vector<std::size_t> expected_node_refs(
            static_cast<std::size_t>(next_node_id_), 0);

        for (const auto& entry : sequences_) {
            const Sequence& sequence = entry.second;
            if (sequence.id != entry.first) {
                return fail("sequence id/index mismatch");
            }
            if (nodes_.find(sequence.cached_endpoint) == nodes_.end()) {
                return fail("sequence endpoint is dangling");
            }
            if (sequence.blocks.size() !=
                blocks_for_tokens(sequence.tokens.size())) {
                return fail("sequence block count mismatch");
            }
            if (sequence.blocks.size() != sequence.valid_tokens.size()) {
                return fail("sequence valid-vector size mismatch");
            }
            std::size_t valid_sum = 0;
            for (std::size_t i = 0; i < sequence.blocks.size(); ++i) {
                const std::size_t valid = sequence.valid_tokens[i];
                if (valid == 0 || valid > block_size_) {
                    return fail("sequence block has invalid token count");
                }
                if (i + 1U < sequence.blocks.size() && valid != block_size_) {
                    return fail("non-tail sequence block is not full");
                }
                valid_sum += valid;
                const BlockId block_id = sequence.blocks[i];
                if (block_id == kInvalidBlock || index_of(block_id) >= blocks_.size()) {
                    return fail("sequence references an invalid block");
                }
                if (blocks_[index_of(block_id)].state == BlockState::FREE) {
                    return fail("sequence references a free block");
                }
                ++expected_block_refs[index_of(block_id)];
            }
            if (valid_sum != sequence.tokens.size()) {
                return fail("sequence token/valid counts disagree");
            }
            if (sequence.cached_blocks !=
                nodes_.at(sequence.cached_endpoint).prefix_tokens / block_size_) {
                return fail("cached block count does not match endpoint");
            }
            if (sequence.cached_blocks > sequence.blocks.size()) {
                return fail("sequence cached more blocks than it owns");
            }

            const std::vector<BlockId> endpoint_blocks =
                path_blocks(sequence.cached_endpoint);
            if (endpoint_blocks.size() != sequence.cached_blocks) {
                return fail("cached endpoint path length mismatch");
            }
            for (std::size_t i = 0; i < endpoint_blocks.size(); ++i) {
                if (endpoint_blocks[i] != sequence.blocks[i]) {
                    return fail("sequence cached prefix does not match tree path");
                }
            }

            for (NodeId node = sequence.cached_endpoint;;) {
                if (node >= expected_node_refs.size()) {
                    return fail("sequence endpoint path is invalid");
                }
                ++expected_node_refs[static_cast<std::size_t>(node)];
                if (node == kRoot) {
                    break;
                }
                node = nodes_.at(node).parent;
            }
        }

        for (const NodeId endpoint : manual_pins_) {
            if (nodes_.find(endpoint) == nodes_.end()) {
                return fail("manual pin endpoint is dangling");
            }
            for (NodeId node = endpoint;;) {
                if (node >= expected_node_refs.size()) {
                    return fail("manual pin path is invalid");
                }
                ++expected_node_refs[static_cast<std::size_t>(node)];
                if (node == kRoot) {
                    break;
                }
                node = nodes_.at(node).parent;
            }
        }

        for (const auto& entry : nodes_) {
            const Node& node = entry.second;
            if (node.id >= expected_node_refs.size() ||
                node.ref_count != expected_node_refs[static_cast<std::size_t>(node.id)]) {
                return fail("node ref_count does not match pinned paths");
            }
        }

        for (const auto& entry : nodes_) {
            for (const BlockId block_id : entry.second.blocks) {
                ++expected_block_refs[index_of(block_id)];
            }
        }

        for (std::size_t i = 0; i < blocks_.size(); ++i) {
            const Block& block = blocks_[i];
            if (block.ref_count != expected_block_refs[i]) {
                return fail("block ref_count does not match references");
            }
            switch (block.state) {
            case BlockState::FREE:
                if (block.ref_count != 0 || block.valid_tokens != 0 ||
                    block.owner_node != kInvalidNode) {
                    return fail("free block has live metadata");
                }
                break;
            case BlockState::TREE_OWNED:
                if (block.ref_count == 0 || block.owner_node == kInvalidNode ||
                    block.valid_tokens != block_size_) {
                    return fail("tree-owned block metadata is invalid");
                }
                break;
            case BlockState::UNCACHED_ACTIVE:
                if (block.ref_count == 0 || block.owner_node != kInvalidNode ||
                    block.valid_tokens == 0 || block.valid_tokens > block_size_) {
                    return fail("uncached active block metadata is invalid");
                }
                break;
            }
        }

        return true;
    }

private:
    struct Node {
        NodeId id{kInvalidNode};
        NodeId parent{kInvalidNode};
        std::vector<Token> edge;
        std::vector<BlockId> blocks;
        std::size_t ref_count{0};
        std::uint64_t last_access_tick{0};
        std::size_t prefix_tokens{0};
        std::map<Token, NodeId> children;
    };

    struct Block {
        BlockState state{BlockState::FREE};
        std::size_t ref_count{0};
        std::size_t valid_tokens{0};
        NodeId owner_node{kInvalidNode};
    };

    struct Sequence {
        SequenceId id{kInvalidSequence};
        std::vector<Token> tokens;
        std::vector<BlockId> blocks;
        std::vector<std::size_t> valid_tokens;
        NodeId cached_endpoint{kRoot};
        std::size_t cached_blocks{0};
    };

    static constexpr NodeId kRoot = 0U;

    static std::size_t index_of(BlockId block_id) {
        return static_cast<std::size_t>(block_id);
    }

    std::size_t blocks_for_tokens(std::size_t token_count) const {
        return token_count / block_size_ + (token_count % block_size_ == 0U ? 0U : 1U);
    }

    Status report_error(Status status, MatchResult* result) const {
        if (result != nullptr) {
            result->status = status;
        }
        return status;
    }

    BlockId allocate_block() {
        if (free_set_.empty()) {
            return kInvalidBlock;
        }
        const BlockId id = *free_set_.begin();
        free_set_.erase(free_set_.begin());
        Block& block = blocks_[index_of(id)];
        block.state = BlockState::UNCACHED_ACTIVE;
        block.ref_count = 0;
        block.valid_tokens = 0;
        block.owner_node = kInvalidNode;
        --free_blocks_;
        ++uncached_active_blocks_;
        return id;
    }

    void mark_free(BlockId id) {
        Block& block = blocks_[index_of(id)];
        if (block.state == BlockState::TREE_OWNED) {
            --tree_owned_blocks_;
        } else if (block.state == BlockState::UNCACHED_ACTIVE) {
            --uncached_active_blocks_;
        }
        block.state = BlockState::FREE;
        block.ref_count = 0;
        block.valid_tokens = 0;
        block.owner_node = kInvalidNode;
        free_set_.insert(id);
        ++free_blocks_;
    }

    void decrement_block_ref(BlockId id) {
        Block& block = blocks_[index_of(id)];
        if (block.ref_count == 0) {
            return;
        }
        --block.ref_count;
        if (block.ref_count == 0 && block.state == BlockState::UNCACHED_ACTIVE) {
            mark_free(id);
        }
    }

    void release_tree_block(BlockId id) {
        Block& block = blocks_[index_of(id)];
        --tree_owned_blocks_;
        if (block.ref_count > 0) {
            --block.ref_count;
        }
        block.owner_node = kInvalidNode;
        if (block.ref_count == 0) {
            block.state = BlockState::FREE;
            block.valid_tokens = 0;
            free_set_.insert(id);
            ++free_blocks_;
        } else {
            block.state = BlockState::UNCACHED_ACTIVE;
            ++uncached_active_blocks_;
        }
    }

    void remove_evictable(NodeId id) {
        const auto it = nodes_.find(id);
        if (it == nodes_.end()) {
            return;
        }
        evictable_.erase({it->second.last_access_tick, id});
    }

    void add_evictable(NodeId id) {
        if (id == kRoot) {
            return;
        }
        const auto it = nodes_.find(id);
        if (it == nodes_.end()) {
            return;
        }
        const Node& node = it->second;
        if (node.ref_count == 0 && node.children.empty()) {
            evictable_.insert({node.last_access_tick, id});
        }
    }

    void refresh_evictable(NodeId id) {
        remove_evictable(id);
        add_evictable(id);
    }

    bool path_has_live_pins(NodeId endpoint) const {
        if (nodes_.find(endpoint) == nodes_.end()) {
            return false;
        }
        for (NodeId node = endpoint;;) {
            const Node& current = nodes_.at(node);
            if (current.ref_count == 0) {
                return false;
            }
            if (node == kRoot) {
                break;
            }
            node = current.parent;
        }
        return true;
    }

    void pin_path(NodeId endpoint) {
        std::vector<NodeId> path;
        for (NodeId node = endpoint;;) {
            path.push_back(node);
            if (node == kRoot) {
                break;
            }
            node = nodes_.at(node).parent;
        }
        std::reverse(path.begin(), path.end());
        ++tick_;
        for (const NodeId id : path) {
            remove_evictable(id);
            Node& node = nodes_.at(id);
            ++node.ref_count;
            node.last_access_tick = tick_;
        }
    }

    void pin_single(NodeId id) {
        remove_evictable(id);
        Node& node = nodes_.at(id);
        ++tick_;
        ++node.ref_count;
        node.last_access_tick = tick_;
    }

    void unpin_path(NodeId endpoint) {
        for (NodeId node = endpoint;;) {
            Node& current = nodes_.at(node);
            if (current.ref_count > 0) {
                --current.ref_count;
            }
            if (current.ref_count == 0) {
                add_evictable(node);
            }
            if (node == kRoot) {
                break;
            }
            node = current.parent;
        }
    }

    bool tokens_equal(const std::vector<Token>& lhs, std::size_t lhs_start,
                      const std::vector<Token>& rhs, std::size_t rhs_start,
                      std::size_t count) const {
        for (std::size_t i = 0; i < count; ++i) {
            if (lhs[lhs_start + i] != rhs[rhs_start + i]) {
                return false;
            }
        }
        return true;
    }

    std::size_t preview_match_blocks(const TokenVector& tokens) const {
        NodeId current = kRoot;
        std::size_t position = 0;
        std::size_t matched_blocks = 0;

        while (position < tokens.size()) {
            const Node& parent = nodes_.at(current);
            const auto child_it = parent.children.find(tokens[position]);
            if (child_it == parent.children.end()) {
                break;
            }
            const Node& child = nodes_.at(child_it->second);
            const std::size_t edge_blocks = child.edge.size() / block_size_;
            const std::size_t available_blocks =
                (tokens.size() - position) / block_size_;
            const std::size_t limit = std::min(edge_blocks, available_blocks);
            std::size_t common = 0;
            while (common < limit &&
                   tokens_equal(child.edge, common * block_size_, tokens,
                                position + common * block_size_, block_size_)) {
                ++common;
            }
            if (common == 0) {
                break;
            }
            matched_blocks += common;
            position += common * block_size_;
            if (common < edge_blocks) {
                break;
            }
            current = child.id;
        }
        return matched_blocks;
    }

    NodeId split_edge(NodeId parent_id, NodeId child_id, std::size_t common_blocks) {
        Node& parent = nodes_.at(parent_id);
        Node& child = nodes_.at(child_id);
        const std::size_t split_tokens = common_blocks * block_size_;

        Node middle;
        middle.id = next_node_id_++;
        middle.parent = parent_id;
        middle.edge.assign(child.edge.begin(),
                           child.edge.begin() +
                               static_cast<std::vector<Token>::difference_type>(
                                   split_tokens));
        middle.blocks.assign(
            child.blocks.begin(),
            child.blocks.begin() +
                static_cast<std::vector<BlockId>::difference_type>(common_blocks));
        middle.ref_count = child.ref_count;
        middle.prefix_tokens = parent.prefix_tokens + split_tokens;
        middle.last_access_tick = ++tick_;

        const Token old_key = child.edge.front();
        const Token child_key =
            child.edge[static_cast<std::vector<Token>::difference_type>(split_tokens)];

        child.edge.erase(
            child.edge.begin(),
            child.edge.begin() +
                static_cast<std::vector<Token>::difference_type>(split_tokens));
        child.blocks.erase(
            child.blocks.begin(),
            child.blocks.begin() +
                static_cast<std::vector<BlockId>::difference_type>(common_blocks));
        child.parent = middle.id;

        for (const BlockId block : middle.blocks) {
            blocks_[index_of(block)].owner_node = middle.id;
        }

        middle.children.emplace(child_key, child_id);
        parent.children[old_key] = middle.id;
        const NodeId middle_id = middle.id;
        nodes_.emplace(middle_id, std::move(middle));
        return middle_id;
    }

    NodeId match_and_pin_impl(const TokenVector& tokens) {
        NodeId current = kRoot;
        std::size_t position = 0;

        while (position < tokens.size()) {
            Node& parent = nodes_.at(current);
            const auto child_it = parent.children.find(tokens[position]);
            if (child_it == parent.children.end()) {
                break;
            }
            const NodeId child_id = child_it->second;
            const Node& child = nodes_.at(child_id);
            const std::size_t edge_blocks = child.edge.size() / block_size_;
            const std::size_t available_blocks =
                (tokens.size() - position) / block_size_;
            const std::size_t limit = std::min(edge_blocks, available_blocks);
            std::size_t common = 0;
            while (common < limit &&
                   tokens_equal(child.edge, common * block_size_, tokens,
                                position + common * block_size_, block_size_)) {
                ++common;
            }
            if (common == 0) {
                break;
            }
            if (common < edge_blocks) {
                current = split_edge(current, child_id, common);
                position += common * block_size_;
                break;
            }
            position += child.edge.size();
            current = child_id;
        }

        pin_path(current);
        return current;
    }

    std::vector<BlockId> path_blocks(NodeId endpoint) const {
        std::vector<NodeId> path;
        for (NodeId node = endpoint;;) {
            path.push_back(node);
            if (node == kRoot) {
                break;
            }
            node = nodes_.at(node).parent;
        }
        std::reverse(path.begin(), path.end());

        std::vector<BlockId> out;
        for (const NodeId node : path) {
            const Node& current = nodes_.at(node);
            out.insert(out.end(), current.blocks.begin(), current.blocks.end());
        }
        return out;
    }

    std::size_t required_blocks_for_append(const Sequence& sequence,
                                           std::size_t incoming_tokens) const {
        if (incoming_tokens == 0) {
            return 0;
        }

        std::size_t needed = 0;
        std::size_t remaining = incoming_tokens;
        if (!sequence.blocks.empty() &&
            sequence.valid_tokens.back() < block_size_) {
            const std::size_t free_slots =
                block_size_ - sequence.valid_tokens.back();
            if (blocks_[index_of(sequence.blocks.back())].ref_count > 1) {
                ++needed;
            }
            if (remaining <= free_slots) {
                return needed;
            }
            remaining -= free_slots;
        }

        needed += remaining / block_size_;
        if (remaining % block_size_ != 0) {
            ++needed;
        }
        return needed;
    }

    Status ensure_free_blocks(std::size_t needed) {
        if (free_blocks_ >= needed) {
            return Status::OK;
        }
        if (free_blocks_ + reclaimable_blocks() < needed) {
            return Status::OOM_PREEMPT_REQUIRED;
        }
        EvictResult ignored;
        return evict(needed, &ignored);
    }

    Status append_tokens_impl(Sequence& sequence, const TokenVector& incoming,
                              CopyOpVector* copy_ops, bool run_preflight) {
        if (incoming.empty()) {
            return Status::OK;
        }

        if (run_preflight) {
            const std::size_t needed =
                required_blocks_for_append(sequence, incoming.size());
            const Status status = ensure_free_blocks(needed);
            if (status != Status::OK) {
                return status;
            }
        }

        const std::size_t copy_op_start =
            copy_ops == nullptr ? 0U : copy_ops->size();
        if (!sequence.blocks.empty() &&
            sequence.valid_tokens.back() < block_size_) {
            const BlockId source = sequence.blocks.back();
            if (blocks_[index_of(source)].ref_count > 1) {
                const BlockId destination = allocate_block();
                if (destination == kInvalidBlock) {
                    return Status::OOM_PREEMPT_REQUIRED;
                }
                const std::size_t valid = sequence.valid_tokens.back();
                Block& destination_block = blocks_[index_of(destination)];
                destination_block.valid_tokens = valid;
                ++destination_block.ref_count;

                sequence.blocks.back() = destination;
                decrement_block_ref(source);
                if (copy_ops != nullptr) {
                    copy_ops->push_back(CopyOp{source, destination, valid});
                }
            }
        }

        for (const Token token : incoming) {
            if (sequence.blocks.empty() ||
                sequence.valid_tokens.back() == block_size_) {
                const BlockId block = allocate_block();
                if (block == kInvalidBlock) {
                    return Status::OOM_PREEMPT_REQUIRED;
                }
                ++blocks_[index_of(block)].ref_count;
                sequence.blocks.push_back(block);
                sequence.valid_tokens.push_back(0);
            }
            ++sequence.valid_tokens.back();
            sequence.tokens.push_back(token);
            blocks_[index_of(sequence.blocks.back())].valid_tokens =
                sequence.valid_tokens.back();
        }

        cache_full_run(sequence, copy_ops, copy_op_start);
        return Status::OK;
    }

    bool sequence_block_matches_node(const Sequence& sequence,
                                     std::size_t block_index,
                                     const Node& node) const {
        if (node.edge.size() < block_size_) {
            return false;
        }
        const std::size_t start = block_index * block_size_;
        return tokens_equal(sequence.tokens, start, node.edge, 0, block_size_);
    }

    void cache_full_run(Sequence& sequence, const CopyOpVector* copy_ops,
                        std::size_t copy_op_start) {
        while (sequence.cached_blocks < sequence.blocks.size()) {
            const std::size_t index = sequence.cached_blocks;
            if (sequence.valid_tokens[index] != block_size_) {
                break;
            }

            Node& parent = nodes_.at(sequence.cached_endpoint);
            const Token first =
                sequence.tokens[index * block_size_];
            const auto child_it = parent.children.find(first);

            if (child_it == parent.children.end()) {
                std::size_t run = 0;
                while (index + run < sequence.blocks.size() &&
                       sequence.valid_tokens[index + run] == block_size_ &&
                       blocks_[index_of(sequence.blocks[index + run])].state ==
                           BlockState::UNCACHED_ACTIVE) {
                    ++run;
                }
                if (run == 0) {
                    break;
                }

                Node cached;
                cached.id = next_node_id_++;
                cached.parent = parent.id;
                const std::size_t start = index * block_size_;
                const std::size_t end = start + run * block_size_;
                cached.edge.assign(
                    sequence.tokens.begin() +
                        static_cast<TokenVector::difference_type>(start),
                    sequence.tokens.begin() +
                        static_cast<TokenVector::difference_type>(end));
                cached.blocks.assign(
                    sequence.blocks.begin() +
                        static_cast<std::vector<BlockId>::difference_type>(index),
                    sequence.blocks.begin() +
                        static_cast<std::vector<BlockId>::difference_type>(index + run));
                cached.prefix_tokens = parent.prefix_tokens + run * block_size_;
                cached.last_access_tick = ++tick_;

                const NodeId cached_id = cached.id;
                for (const BlockId block : cached.blocks) {
                    Block& metadata = blocks_[index_of(block)];
                    ++metadata.ref_count;
                    metadata.state = BlockState::TREE_OWNED;
                    metadata.owner_node = cached_id;
                    metadata.valid_tokens = block_size_;
                    --uncached_active_blocks_;
                    ++tree_owned_blocks_;
                }
                parent.children.emplace(first, cached_id);
                nodes_.emplace(cached_id, std::move(cached));

                pin_single(cached_id);
                sequence.cached_endpoint = cached_id;
                sequence.cached_blocks += run;
                continue;
            }

            NodeId child_id = child_it->second;
            Node& child = nodes_.at(child_id);
            if (!sequence_block_matches_node(sequence, index, child)) {
                break;
            }

            if (child.edge.size() > block_size_) {
                child_id = split_edge(parent.id, child_id, 1);
            }

            Node& matched_child = nodes_.at(child_id);
            const BlockId existing = matched_child.blocks.front();
            const BlockId old = sequence.blocks[index];
            if (old != existing) {
                bool pending_copy = false;
                if (copy_ops != nullptr) {
                    for (std::size_t i = copy_op_start; i < copy_ops->size(); ++i) {
                        if ((*copy_ops)[i].dst_block == old) {
                            pending_copy = true;
                            break;
                        }
                    }
                }
                if (pending_copy) {
                    break;
                }
                ++blocks_[index_of(existing)].ref_count;
                sequence.blocks[index] = existing;
                decrement_block_ref(old);
            }
            pin_single(child_id);
            sequence.cached_endpoint = child_id;
            ++sequence.cached_blocks;
        }
    }

    void rollback_new_sequence(Sequence& sequence) {
        unpin_path(sequence.cached_endpoint);
        for (const BlockId block : sequence.blocks) {
            decrement_block_ref(block);
        }
    }

    bool evict_one_leaf(EvictResult& result) {
        while (!evictable_.empty()) {
            const auto first = *evictable_.begin();
            evictable_.erase(evictable_.begin());
            const NodeId node_id = first.second;
            const auto node_it = nodes_.find(node_id);
            if (node_it == nodes_.end()) {
                continue;
            }
            Node& node = node_it->second;
            if (node.ref_count != 0 || !node.children.empty() ||
                node.last_access_tick != first.first) {
                add_evictable(node_id);
                continue;
            }

            const NodeId parent_id = node.parent;
            const Token key = node.edge.front();
            const std::vector<BlockId> blocks = node.blocks;

            for (const BlockId block : blocks) {
                result.freed_block_ids.push_back(block);
                release_tree_block(block);
            }
            result.freed_blocks += blocks.size();
            result.evicted_nodes.push_back(node_id);

            nodes_.erase(node_it);
            Node& parent = nodes_.at(parent_id);
            parent.children.erase(key);
            remove_evictable(node_id);
            refresh_evictable(parent_id);
            static_cast<void>(compress_at(parent_id));
            return true;
        }
        return false;
    }

    std::size_t compress_at(NodeId start) {
        std::size_t merges = 0;
        NodeId current = start;

        while (current != kRoot) {
            const auto node_it = nodes_.find(current);
            if (node_it == nodes_.end()) {
                break;
            }
            Node& node = node_it->second;
            if (node.ref_count != 0 || node.children.size() != 1) {
                break;
            }

            const NodeId child_id = node.children.begin()->second;
            const auto child_it = nodes_.find(child_id);
            if (child_it == nodes_.end()) {
                break;
            }
            Node& child = child_it->second;
            if (child.ref_count != 0) {
                break;
            }

            remove_evictable(current);
            remove_evictable(child_id);

            node.edge.insert(node.edge.end(), child.edge.begin(), child.edge.end());
            node.blocks.insert(node.blocks.end(), child.blocks.begin(),
                               child.blocks.end());
            for (const BlockId block : child.blocks) {
                blocks_[index_of(block)].owner_node = current;
            }

            std::map<Token, NodeId> grandchildren = std::move(child.children);
            node.children = std::move(grandchildren);
            for (const auto& grandchild : node.children) {
                nodes_.at(grandchild.second).parent = current;
            }

            node.prefix_tokens = child.prefix_tokens;
            node.last_access_tick =
                std::min(node.last_access_tick, child.last_access_tick);
            nodes_.erase(child_it);
            ++merges;
        }

        refresh_evictable(current);
        return merges;
    }

    std::size_t block_size_{0};
    std::size_t free_blocks_{0};
    std::size_t tree_owned_blocks_{0};
    std::size_t uncached_active_blocks_{0};
    std::size_t total_blocks_{0};
    NodeId next_node_id_{1};
    SequenceId next_sequence_id_{1};
    std::uint64_t tick_{0};

    std::vector<Block> blocks_;
    std::set<BlockId> free_set_;
    std::unordered_map<NodeId, Node> nodes_;
    std::unordered_map<SequenceId, Sequence> sequences_;
    std::set<std::pair<std::uint64_t, NodeId>> evictable_;
    std::vector<NodeId> manual_pins_;
};

using KVCache = RadixKVCache;
using PrefixCache = RadixKVCache;
using RadixCache = RadixKVCache;
using RadixTreeCache = RadixKVCache;

} // namespace kvradix

#endif // RADIX_KV_CACHE_HPP
