#include "paged_kv/paged_kv_cache.hpp"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace paged_kv {

Status Status::success() {
    return Status{StatusCode::Ok, std::string{}};
}

Status Status::failure(StatusCode code, std::string message) {
    return Status{code, std::move(message)};
}

HashValue PagedKVCache::compute_block_hash(HashValue parent_hash,
                                           const Token* tokens,
                                           std::int32_t token_count) {
    if (tokens == nullptr || token_count < 0) {
        throw std::invalid_argument("invalid token hash input");
    }

    std::uint64_t hash = 0x9e3779b97f4a7c15ULL ^ parent_hash;
    for (std::int32_t index = 0; index < token_count; ++index) {
        const std::uint64_t token_value =
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(tokens[index]));
        hash ^= token_value + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
        hash ^= hash >> 30;
        hash *= 0xbf58476d1ce4e5b9ULL;
        hash ^= hash >> 27;
        hash *= 0x94d049bb133111ebULL;
        hash ^= hash >> 31;
    }
    hash ^= static_cast<std::uint64_t>(token_count) * 0x9e3779b97f4a7c15ULL;
    return static_cast<HashValue>(hash);
}

HashValue PagedKVCache::compute_block_hash(HashValue parent_hash,
                                           const std::vector<Token>& tokens) {
    return compute_block_hash(parent_hash,
                              tokens.data(),
                              static_cast<std::int32_t>(tokens.size()));
}

PagedKVCache::PagedKVCache(Config config) : config_(std::move(config)) {
    if (config_.block_size <= 0 || config_.num_blocks <= 0) {
        throw std::invalid_argument("block_size and num_blocks must be positive");
    }

    blocks_.reserve(static_cast<std::size_t>(config_.num_blocks));
    for (std::int32_t id = 0; id < config_.num_blocks; ++id) {
        Block block;
        block.id = id;
        blocks_.push_back(std::move(block));
        free_blocks_.push_back(id);
    }
}

PagedKVCache::~PagedKVCache() = default;

const Config& PagedKVCache::config() const noexcept {
    return config_;
}

Status PagedKVCache::create_sequence_locked(SequenceId id, std::int32_t priority) {
    if (id == INVALID_SEQUENCE_ID) {
        return Status::failure(StatusCode::InvalidArgument, "invalid sequence id");
    }
    if (sequences_.find(id) != sequences_.end() ||
        host_sequences_.find(id) != host_sequences_.end()) {
        return Status::failure(StatusCode::AlreadyExists, "sequence id already exists");
    }

    Sequence sequence;
    sequence.id = id;
    sequence.priority = priority;
    sequence.birth_tick = ++sequence_tick_;
    sequences_.emplace(id, std::move(sequence));
    ++stats_.sequences_created;
    return Status::success();
}

Status PagedKVCache::create_sequence(SequenceId id, std::int32_t priority) {
    std::lock_guard<std::mutex> lock(mutex_);
    return create_sequence_locked(id, priority);
}

Status PagedKVCache::create_sequence(SequenceId id,
                                     const std::vector<Token>& tokens,
                                     std::int32_t priority) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id == INVALID_SEQUENCE_ID) {
        return Status::failure(StatusCode::InvalidArgument, "invalid sequence id");
    }
    if (sequences_.find(id) != sequences_.end() ||
        host_sequences_.find(id) != host_sequences_.end()) {
        return Status::failure(StatusCode::AlreadyExists, "sequence id already exists");
    }

    Sequence sequence;
    sequence.id = id;
    sequence.priority = priority;
    sequence.birth_tick = ++sequence_tick_;

    Status status = append_tokens_locked(sequence, tokens);
    if (!status.ok()) {
        for (const LogicalBlock& logical_block : sequence.blocks) {
            release_block_locked(logical_block.physical_block);
        }
        ++stats_.failed_operations;
        return status;
    }

    sequences_.emplace(id, std::move(sequence));
    ++stats_.sequences_created;
    return Status::success();
}

Status PagedKVCache::append_token(SequenceId id, Token token) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto iterator = sequences_.find(id);
    if (iterator == sequences_.end()) {
        return Status::failure(StatusCode::NotFound, "running sequence not found");
    }

    Status status = append_token_locked(iterator->second, token);
    if (!status.ok()) {
        ++stats_.failed_operations;
    }
    return status;
}

Status PagedKVCache::append_tokens(SequenceId id, const std::vector<Token>& tokens) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto iterator = sequences_.find(id);
    if (iterator == sequences_.end()) {
        return Status::failure(StatusCode::NotFound, "running sequence not found");
    }

    Status status = append_tokens_locked(iterator->second, tokens);
    if (!status.ok()) {
        ++stats_.failed_operations;
    }
    return status;
}

Status PagedKVCache::append_tokens_locked(Sequence& sequence,
                                           const std::vector<Token>& tokens) {
    for (Token token : tokens) {
        Status status = append_token_locked(sequence, token);
        if (!status.ok()) {
            return status;
        }
    }
    return Status::success();
}

Status PagedKVCache::append_token_locked(Sequence& sequence, Token token) {
    if (sequence.state != SequenceState::Running) {
        return Status::failure(StatusCode::InvalidState, "sequence is not running");
    }
    if (sequence.length < 0) {
        return Status::failure(StatusCode::InvalidState, "invalid sequence length");
    }

    const std::int32_t offset =
        static_cast<std::int32_t>(sequence.length % config_.block_size);

    if (offset == 0) {
        BlockId new_block_id = allocate_for_sequence_locked(sequence.id);
        if (new_block_id == INVALID_BLOCK_ID) {
            return Status::failure(StatusCode::NoCapacity, "no physical block available");
        }

        sequence.blocks.push_back(LogicalBlock{new_block_id});
        retain_block_locked(new_block_id);

        Block& block = blocks_[static_cast<std::size_t>(new_block_id)];
        block.tokens.clear();
        block.tokens.push_back(token);
        block.valid_tokens = 1;
    } else {
        if (sequence.blocks.empty()) {
            return Status::failure(StatusCode::InvalidState, "missing logical block");
        }

        LogicalBlock& logical_block = sequence.blocks.back();
        const BlockId old_block_id = logical_block.physical_block;
        Block& old_block = blocks_[static_cast<std::size_t>(old_block_id)];

        if (old_block.ref_count > 1) {
            const std::int32_t copied_tokens = old_block.valid_tokens;
            BlockId new_block_id = allocate_for_sequence_locked(sequence.id);
            if (new_block_id == INVALID_BLOCK_ID) {
                return Status::failure(StatusCode::NoCapacity,
                                       "no CoW physical block available");
            }

            Block& copied_block = blocks_[static_cast<std::size_t>(new_block_id)];
            copied_block.tokens = old_block.tokens;
            copied_block.valid_tokens = copied_tokens;

            retain_block_locked(new_block_id);
            logical_block.physical_block = new_block_id;
            release_block_locked(old_block_id);
            ++stats_.cow_copies;

            copied_block.tokens.push_back(token);
            copied_block.valid_tokens = copied_tokens + 1;
        } else {
            old_block.tokens.push_back(token);
            old_block.valid_tokens += 1;
        }
    }

    sequence.tokens.push_back(token);
    sequence.length += 1;
    ++stats_.append_operations;
    ++stats_.tokens_appended;

    const BlockId tail_block_id = sequence.blocks.back().physical_block;
    const Block& tail_block = blocks_[static_cast<std::size_t>(tail_block_id)];
    if (tail_block.valid_tokens == config_.block_size) {
        finalize_full_block_locked(sequence, sequence.blocks.size() - 1);
    }

    return Status::success();
}

Status PagedKVCache::fork_sequence(SequenceId parent_id, SequenceId child_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto parent = sequences_.find(parent_id);
    if (parent == sequences_.end()) {
        return Status::failure(StatusCode::NotFound, "parent sequence not found");
    }
    return fork_sequence_locked(parent->second, child_id, parent->second.priority);
}

Status PagedKVCache::fork_sequence(SequenceId parent_id,
                                   SequenceId child_id,
                                   std::int32_t priority) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto parent = sequences_.find(parent_id);
    if (parent == sequences_.end()) {
        return Status::failure(StatusCode::NotFound, "parent sequence not found");
    }
    return fork_sequence_locked(parent->second, child_id, priority);
}

Status PagedKVCache::fork_sequence_locked(const Sequence& parent,
                                           SequenceId child_id,
                                           std::int32_t priority) {
    if (child_id == INVALID_SEQUENCE_ID) {
        return Status::failure(StatusCode::InvalidArgument, "invalid child sequence id");
    }
    if (sequences_.find(child_id) != sequences_.end() ||
        host_sequences_.find(child_id) != host_sequences_.end()) {
        return Status::failure(StatusCode::AlreadyExists, "child sequence id already exists");
    }

    Sequence child = parent;
    child.id = child_id;
    child.parent_id = parent.id;
    child.priority = priority;
    child.state = SequenceState::Running;
    child.birth_tick = ++sequence_tick_;

    for (const LogicalBlock& logical_block : child.blocks) {
        retain_block_locked(logical_block.physical_block);
    }

    sequences_.emplace(child_id, std::move(child));
    ++stats_.forks;
    return Status::success();
}

Status PagedKVCache::set_priority(SequenceId id, std::int32_t priority) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto sequence = sequences_.find(id);
    if (sequence == sequences_.end()) {
        return Status::failure(StatusCode::NotFound, "running sequence not found");
    }
    sequence->second.priority = priority;
    return Status::success();
}

Status PagedKVCache::preempt_sequence(SequenceId id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return preempt_sequence_locked(id, config_.preemption_strategy);
}

Status PagedKVCache::preempt_sequence(SequenceId id, PreemptionStrategy strategy) {
    std::lock_guard<std::mutex> lock(mutex_);
    return preempt_sequence_locked(id, strategy);
}

Status PagedKVCache::preempt_sequence_locked(SequenceId id,
                                              PreemptionStrategy strategy) {
    auto sequence_iterator = sequences_.find(id);
    if (sequence_iterator == sequences_.end()) {
        return Status::failure(StatusCode::NotFound, "running sequence not found");
    }
    if (host_sequences_.find(id) != host_sequences_.end()) {
        return Status::failure(StatusCode::AlreadyExists, "host sequence already exists");
    }

    Sequence& sequence = sequence_iterator->second;
    HostSequence host;
    host.id = sequence.id;
    host.parent_id = sequence.parent_id;
    host.priority = sequence.priority;
    host.length = sequence.length;
    host.birth_tick = sequence.birth_tick;
    host.strategy = strategy;
    host.tokens = sequence.tokens;

    if (strategy == PreemptionStrategy::SwapOut) {
        host.blocks.reserve(sequence.blocks.size());
        for (const LogicalBlock& logical_block : sequence.blocks) {
            const Block& block = blocks_[static_cast<std::size_t>(logical_block.physical_block)];
            host.blocks.push_back(block.tokens);
        }
    }

    for (const LogicalBlock& logical_block : sequence.blocks) {
        release_block_locked(logical_block.physical_block);
    }

    host_sequences_.emplace(id, std::move(host));
    sequences_.erase(sequence_iterator);
    ++stats_.preemptions;
    if (strategy == PreemptionStrategy::SwapOut) {
        ++stats_.swap_outs;
    } else {
        ++stats_.recomputations;
    }
    return Status::success();
}

Status PagedKVCache::swap_in_sequence(SequenceId id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto host_iterator = host_sequences_.find(id);
    if (host_iterator == host_sequences_.end()) {
        return Status::failure(StatusCode::NotFound, "suspended sequence not found");
    }

    const HostSequence& host = host_iterator->second;
    Sequence restored;
    restored.id = host.id;
    restored.parent_id = host.parent_id;
    restored.priority = host.priority;
    restored.birth_tick = host.birth_tick;
    restored.state = SequenceState::Running;
    restored.length = host.length;

    Status status;
    if (host.strategy == PreemptionStrategy::SwapOut) {
        status = restore_swapout_locked(host, restored);
    } else {
        status = restore_recompute_locked(host, restored);
    }

    if (!status.ok()) {
        for (const LogicalBlock& logical_block : restored.blocks) {
            release_block_locked(logical_block.physical_block);
        }
        ++stats_.failed_operations;
        return status;
    }

    sequences_.emplace(id, std::move(restored));
    host_sequences_.erase(host_iterator);
    ++stats_.swap_ins;
    return Status::success();
}

Status PagedKVCache::restore_swapout_locked(const HostSequence& host,
                                             Sequence& restored) {
    HashValue parent_hash = 0;
    for (const std::vector<Token>& chunk : host.blocks) {
        if (chunk.empty() ||
            chunk.size() > static_cast<std::size_t>(config_.block_size)) {
            return Status::failure(StatusCode::InvalidState, "invalid host block");
        }

        const bool is_full_block =
            chunk.size() == static_cast<std::size_t>(config_.block_size);
        HashValue block_hash = 0;
        BlockId physical_id = INVALID_BLOCK_ID;

        if (is_full_block) {
            block_hash = compute_block_hash(parent_hash,
                                            chunk.data(),
                                            static_cast<std::int32_t>(chunk.size()));
            if (config_.enable_prefix_cache) {
                ++stats_.prefix_lookups;
                physical_id = find_prefix_block_locked(block_hash, parent_hash, chunk);
                if (physical_id != INVALID_BLOCK_ID) {
                    ++stats_.prefix_hits;
                } else {
                    ++stats_.prefix_misses;
                }
            }
        }

        if (physical_id == INVALID_BLOCK_ID) {
            physical_id = allocate_for_sequence_locked(host.id);
            if (physical_id == INVALID_BLOCK_ID) {
                return Status::failure(StatusCode::NoCapacity, "cannot swap in sequence");
            }
            retain_block_locked(physical_id);

            Block& block = blocks_[static_cast<std::size_t>(physical_id)];
            block.tokens = chunk;
            block.valid_tokens = static_cast<std::int32_t>(chunk.size());
            if (is_full_block && config_.enable_prefix_cache) {
                index_full_block_locked(physical_id, parent_hash, block_hash);
            }
        } else {
            retain_block_locked(physical_id);
        }

        restored.blocks.push_back(LogicalBlock{physical_id});
        if (is_full_block) {
            parent_hash = block_hash;
        }
    }

    restored.tokens = host.tokens;
    return Status::success();
}

Status PagedKVCache::restore_recompute_locked(const HostSequence& host,
                                              Sequence& restored) {
    restored.tokens.clear();
    restored.length = 0;
    return append_tokens_locked(restored, host.tokens);
}

Status PagedKVCache::abort_sequence(SequenceId id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto sequence_iterator = sequences_.find(id);
    if (sequence_iterator != sequences_.end()) {
        for (const LogicalBlock& logical_block : sequence_iterator->second.blocks) {
            release_block_locked(logical_block.physical_block);
        }
        sequences_.erase(sequence_iterator);
        ++stats_.sequences_aborted;
        return Status::success();
    }

    auto host_iterator = host_sequences_.find(id);
    if (host_iterator != host_sequences_.end()) {
        host_sequences_.erase(host_iterator);
        ++stats_.sequences_aborted;
        return Status::success();
    }

    return Status::failure(StatusCode::NotFound, "sequence not found");
}

std::int32_t PagedKVCache::evict_cached_blocks(std::int32_t max_count) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::int32_t evicted = 0;
    while (!lru_cache_.empty() && (max_count < 0 || evicted < max_count)) {
        BlockId id = evict_lru_cached_block_locked();
        if (id == INVALID_BLOCK_ID) {
            break;
        }
        free_blocks_.push_back(id);
        ++evicted;
    }
    return evicted;
}

std::vector<SequenceId> PagedKVCache::running_sequence_ids() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<SequenceId> ids;
    ids.reserve(sequences_.size());
    for (const auto& entry : sequences_) {
        ids.push_back(entry.first);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

std::vector<SequenceId> PagedKVCache::suspended_sequence_ids() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<SequenceId> ids;
    ids.reserve(host_sequences_.size());
    for (const auto& entry : host_sequences_) {
        ids.push_back(entry.first);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

std::optional<SequenceInfo> PagedKVCache::sequence_info(SequenceId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto sequence = sequences_.find(id);
    if (sequence != sequences_.end()) {
        const Sequence& value = sequence->second;
        SequenceInfo info;
        info.id = value.id;
        info.parent_id = value.parent_id;
        info.state = value.state;
        info.priority = value.priority;
        info.length = value.length;
        info.birth_tick = value.birth_tick;
        info.block_ids.reserve(value.blocks.size());
        for (const LogicalBlock& logical_block : value.blocks) {
            info.block_ids.push_back(logical_block.physical_block);
        }
        info.tokens = value.tokens;
        return info;
    }

    auto host = host_sequences_.find(id);
    if (host != host_sequences_.end()) {
        const HostSequence& value = host->second;
        SequenceInfo info;
        info.id = value.id;
        info.parent_id = value.parent_id;
        info.state = SequenceState::Suspended;
        info.priority = value.priority;
        info.length = value.length;
        info.birth_tick = value.birth_tick;
        info.tokens = value.tokens;
        return info;
    }

    return std::nullopt;
}

std::optional<BlockInfo> PagedKVCache::block_info(BlockId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id < 0 || id >= static_cast<BlockId>(blocks_.size())) {
        return std::nullopt;
    }

    const Block& block = blocks_[static_cast<std::size_t>(id)];
    BlockInfo info;
    info.id = block.id;
    info.state = block.state;
    info.ref_count = block.ref_count;
    info.valid_tokens = block.valid_tokens;
    info.has_content_hash = block.has_hash;
    info.parent_hash = block.parent_hash;
    info.content_hash = block.content_hash;
    info.lru_tick = block.lru_tick;
    info.tokens = block.tokens;
    return info;
}

std::optional<std::vector<Token>> PagedKVCache::sequence_tokens(SequenceId id) const {
    std::optional<SequenceInfo> info = sequence_info(id);
    if (!info.has_value()) {
        return std::nullopt;
    }
    return std::move(info->tokens);
}

Stats PagedKVCache::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

AccountingReport PagedKVCache::audit() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return audit_locked();
}

BlockId PagedKVCache::allocate_block_locked() {
    if (!free_blocks_.empty()) {
        const BlockId id = free_blocks_.back();
        free_blocks_.pop_back();
        Block& block = blocks_[static_cast<std::size_t>(id)];
        if (block.state != BlockState::Free || block.ref_count != 0) {
            throw std::logic_error("free list contains an unavailable block");
        }
        return id;
    }
    return evict_lru_cached_block_locked();
}

BlockId PagedKVCache::evict_lru_cached_block_locked() {
    if (lru_cache_.empty()) {
        return INVALID_BLOCK_ID;
    }

    const BlockId id = lru_cache_.front();
    lru_cache_.pop_front();
    Block& block = blocks_[static_cast<std::size_t>(id)];
    if (block.state != BlockState::Cached || block.ref_count != 0) {
        throw std::logic_error("LRU list contains a non-cached block");
    }

    if (block.has_hash) {
        remove_prefix_index_entry_locked(block.content_hash, id);
    }

    block.state = BlockState::Free;
    block.ref_count = 0;
    block.valid_tokens = 0;
    block.has_hash = false;
    block.parent_hash = 0;
    block.content_hash = 0;
    block.lru_tick = 0;
    block.lru_iterator = {};
    block.tokens.clear();
    ++stats_.cache_evictions;
    return id;
}

BlockId PagedKVCache::allocate_for_sequence_locked(SequenceId requester_id) {
    BlockId block_id = allocate_block_locked();
    if (block_id != INVALID_BLOCK_ID) {
        ++stats_.blocks_allocated;
        return block_id;
    }

    while (true) {
        const SequenceId victim_id = select_victim_locked(requester_id);
        if (victim_id == INVALID_SEQUENCE_ID) {
            return INVALID_BLOCK_ID;
        }

        Status status = preempt_sequence_locked(victim_id, config_.preemption_strategy);
        if (!status.ok()) {
            return INVALID_BLOCK_ID;
        }

        block_id = allocate_block_locked();
        if (block_id != INVALID_BLOCK_ID) {
            ++stats_.blocks_allocated;
            return block_id;
        }
    }
}

SequenceId PagedKVCache::select_victim_locked(SequenceId requester_id) const {
    SequenceId best_id = INVALID_SEQUENCE_ID;
    std::int32_t best_priority = 0;
    std::uint64_t best_birth_tick = 0;
    bool has_candidate = false;

    for (const auto& entry : sequences_) {
        const Sequence& sequence = entry.second;
        if (sequence.id == requester_id || sequence.state != SequenceState::Running) {
            continue;
        }

        const bool lower_priority = !has_candidate || sequence.priority < best_priority;
        const bool same_priority_older =
            has_candidate && sequence.priority == best_priority &&
            sequence.birth_tick < best_birth_tick;
        const bool same_priority_and_birth =
            has_candidate && sequence.priority == best_priority &&
            sequence.birth_tick == best_birth_tick && sequence.id < best_id;

        if (lower_priority || same_priority_older || same_priority_and_birth) {
            best_id = sequence.id;
            best_priority = sequence.priority;
            best_birth_tick = sequence.birth_tick;
            has_candidate = true;
        }
    }

    return best_id;
}

void PagedKVCache::retain_block_locked(BlockId id) {
    if (id < 0 || id >= static_cast<BlockId>(blocks_.size())) {
        throw std::logic_error("invalid physical block id");
    }

    Block& block = blocks_[static_cast<std::size_t>(id)];
    if (block.id != id || block.ref_count < 0) {
        throw std::logic_error("corrupt physical block metadata");
    }

    if (block.state == BlockState::Cached) {
        lru_cache_.erase(block.lru_iterator);
        block.lru_iterator = {};
        block.state = BlockState::Active;
    } else if (block.state == BlockState::Free) {
        block.state = BlockState::Active;
    } else if (block.state != BlockState::Active || block.ref_count == 0) {
        throw std::logic_error("cannot retain an unavailable active block");
    }

    block.ref_count += 1;
}

void PagedKVCache::release_block_locked(BlockId id) {
    if (id < 0 || id >= static_cast<BlockId>(blocks_.size())) {
        throw std::logic_error("invalid physical block id");
    }

    Block& block = blocks_[static_cast<std::size_t>(id)];
    if (block.id != id || block.ref_count <= 0) {
        throw std::logic_error("block reference count underflow");
    }

    block.ref_count -= 1;
    if (block.ref_count > 0) {
        return;
    }

    if (config_.enable_prefix_cache && block.has_hash) {
        block.state = BlockState::Cached;
        block.lru_tick = ++global_tick_;
        block.lru_iterator = lru_cache_.insert(lru_cache_.end(), block.id);
    } else {
        block.state = BlockState::Free;
        block.valid_tokens = 0;
        block.has_hash = false;
        block.parent_hash = 0;
        block.content_hash = 0;
        block.lru_tick = 0;
        block.lru_iterator = {};
        block.tokens.clear();
        free_blocks_.push_back(id);
    }
}

void PagedKVCache::remove_prefix_index_entry_locked(HashValue hash, BlockId id) {
    auto index_iterator = prefix_index_.find(hash);
    if (index_iterator == prefix_index_.end()) {
        return;
    }

    std::vector<BlockId>& entries = index_iterator->second;
    entries.erase(std::remove(entries.begin(), entries.end(), id), entries.end());
    if (entries.empty()) {
        prefix_index_.erase(index_iterator);
    }
}

BlockId PagedKVCache::find_prefix_block_locked(
        HashValue hash,
        HashValue parent_hash,
        const std::vector<Token>& tokens) const {
    auto index_iterator = prefix_index_.find(hash);
    if (index_iterator == prefix_index_.end()) {
        return INVALID_BLOCK_ID;
    }

    for (BlockId candidate_id : index_iterator->second) {
        const Block& candidate = blocks_[static_cast<std::size_t>(candidate_id)];
        if (candidate.has_hash &&
            candidate.content_hash == hash &&
            candidate.parent_hash == parent_hash &&
            candidate.tokens == tokens) {
            return candidate_id;
        }
    }
    return INVALID_BLOCK_ID;
}

void PagedKVCache::index_full_block_locked(BlockId id,
                                           HashValue parent_hash,
                                           HashValue hash) {
    Block& block = blocks_[static_cast<std::size_t>(id)];
    block.has_hash = true;
    block.parent_hash = parent_hash;
    block.content_hash = hash;
    prefix_index_[hash].push_back(id);
    ++stats_.full_blocks_indexed;
}

void PagedKVCache::finalize_full_block_locked(Sequence& sequence,
                                               std::size_t logical_index) {
    if (!config_.enable_prefix_cache) {
        Block& block =
            blocks_[static_cast<std::size_t>(sequence.blocks[logical_index].physical_block)];
        block.has_hash = false;
        return;
    }

    LogicalBlock& logical_block = sequence.blocks[logical_index];
    BlockId current_id = logical_block.physical_block;
    Block& current = blocks_[static_cast<std::size_t>(current_id)];
    if (current.valid_tokens != config_.block_size ||
        static_cast<std::int32_t>(current.tokens.size()) != config_.block_size) {
        throw std::logic_error("completed block has invalid token payload");
    }

    HashValue parent_hash = 0;
    if (logical_index > 0) {
        const BlockId previous_id = sequence.blocks[logical_index - 1].physical_block;
        const Block& previous = blocks_[static_cast<std::size_t>(previous_id)];
        if (!previous.has_hash) {
            throw std::logic_error("previous complete prefix block is not indexed");
        }
        parent_hash = previous.content_hash;
    }

    const HashValue block_hash = compute_block_hash(parent_hash, current.tokens);
    ++stats_.prefix_lookups;
    const BlockId existing_id =
        find_prefix_block_locked(block_hash, parent_hash, current.tokens);

    if (existing_id != INVALID_BLOCK_ID && existing_id != current_id) {
        ++stats_.prefix_hits;
        logical_block.physical_block = existing_id;
        release_block_locked(current_id);
        retain_block_locked(existing_id);
        return;
    }

    ++stats_.prefix_misses;
    index_full_block_locked(current_id, parent_hash, block_hash);
}

AccountingReport PagedKVCache::audit_locked() const {
    AccountingReport report;
    report.total_blocks = static_cast<std::int32_t>(blocks_.size());
    report.lru_entries = lru_cache_.size();
    report.prefix_index_keys = prefix_index_.size();
    for (const auto& entry : prefix_index_) {
        report.prefix_index_entries += entry.second.size();
    }

    std::vector<std::int64_t> expected_references(blocks_.size(), 0);
    std::unordered_set<BlockId> free_ids;
    free_ids.reserve(free_blocks_.size() * 2 + 1);
    for (BlockId id : free_blocks_) {
        if (id < 0 || id >= report.total_blocks) {
            report.errors.push_back("free list contains invalid block id");
            continue;
        }
        if (!free_ids.insert(id).second) {
            report.errors.push_back("free list contains duplicate block id");
        }
    }

    std::unordered_set<BlockId> lru_ids;
    lru_ids.reserve(lru_cache_.size() * 2 + 1);
    for (BlockId id : lru_cache_) {
        if (id < 0 || id >= report.total_blocks) {
            report.errors.push_back("LRU list contains invalid block id");
            continue;
        }
        if (!lru_ids.insert(id).second) {
            report.errors.push_back("LRU list contains duplicate block id");
        }
    }

    for (const Block& block : blocks_) {
        if (block.id != static_cast<BlockId>(&block - &blocks_.front())) {
            report.errors.push_back("physical block id mismatch");
        }

        report.physical_reference_sum += block.ref_count;
        if (block.ref_count < 0) {
            report.errors.push_back("negative physical reference count");
        }

        switch (block.state) {
            case BlockState::Free:
                ++report.free_blocks;
                if (block.ref_count != 0) {
                    report.errors.push_back("free block has nonzero references");
                }
                if (free_ids.find(block.id) == free_ids.end()) {
                    report.errors.push_back("free block missing from free list");
                }
                if (lru_ids.find(block.id) != lru_ids.end()) {
                    report.errors.push_back("free block present in LRU list");
                }
                break;
            case BlockState::Active:
                ++report.active_blocks;
                if (block.ref_count <= 0) {
                    report.errors.push_back("active block has zero references");
                }
                if (free_ids.find(block.id) != free_ids.end() ||
                    lru_ids.find(block.id) != lru_ids.end()) {
                    report.errors.push_back("active block present in cache/free list");
                }
                break;
            case BlockState::Cached:
                ++report.cached_blocks;
                if (block.ref_count != 0) {
                    report.errors.push_back("cached block has nonzero references");
                }
                if (lru_ids.find(block.id) == lru_ids.end()) {
                    report.errors.push_back("cached block missing from LRU list");
                }
                if (free_ids.find(block.id) != free_ids.end()) {
                    report.errors.push_back("cached block present in free list");
                }
                break;
        }
    }

    for (const auto& sequence_entry : sequences_) {
        const Sequence& sequence = sequence_entry.second;
        if (sequence.id != sequence_entry.first || sequence.state != SequenceState::Running) {
            report.errors.push_back("invalid running sequence entry");
        }

        const std::int64_t expected_block_count =
            (sequence.length + config_.block_size - 1) / config_.block_size;
        if (sequence.length < 0 ||
            static_cast<std::int64_t>(sequence.blocks.size()) != expected_block_count) {
            report.errors.push_back("sequence logical block count mismatch");
        }
        if (sequence.tokens.size() != static_cast<std::size_t>(sequence.length)) {
            report.errors.push_back("sequence token history length mismatch");
        }

        for (std::size_t index = 0; index < sequence.blocks.size(); ++index) {
            const BlockId physical_id = sequence.blocks[index].physical_block;
            if (physical_id < 0 || physical_id >= report.total_blocks) {
                report.errors.push_back("sequence logical block has invalid physical id");
                continue;
            }

            ++report.logical_reference_sum;
            ++expected_references[static_cast<std::size_t>(physical_id)];

            const Block& block = blocks_[static_cast<std::size_t>(physical_id)];
            const std::int64_t token_start =
                static_cast<std::int64_t>(index) * config_.block_size;
            const std::int32_t expected_valid = static_cast<std::int32_t>(
                std::min<std::int64_t>(config_.block_size, sequence.length - token_start));

            if (block.valid_tokens != expected_valid ||
                static_cast<std::int32_t>(block.tokens.size()) != expected_valid) {
                report.errors.push_back("physical block valid token count mismatch");
            }

            for (std::int32_t offset = 0; offset < expected_valid; ++offset) {
                const std::size_t token_index =
                    static_cast<std::size_t>(token_start + offset);
                if (token_index >= sequence.tokens.size() ||
                    block.tokens[static_cast<std::size_t>(offset)] != sequence.tokens[token_index]) {
                    report.errors.push_back("physical block token content mismatch");
                    break;
                }
            }
        }
    }

    for (std::int32_t id = 0; id < report.total_blocks; ++id) {
        const Block& block = blocks_[static_cast<std::size_t>(id)];
        if (block.ref_count != expected_references[static_cast<std::size_t>(id)]) {
            report.errors.push_back("physical reference count differs from logical table sum");
        }
    }

    for (const auto& host_entry : host_sequences_) {
        const HostSequence& host = host_entry.second;
        if (host.id != host_entry.first) {
            report.errors.push_back("invalid host sequence entry");
        }

        std::int64_t host_token_count = 0;
        for (const std::vector<Token>& chunk : host.blocks) {
            if (chunk.empty() ||
                chunk.size() > static_cast<std::size_t>(config_.block_size)) {
                report.errors.push_back("invalid host block payload");
            }
            host_token_count += static_cast<std::int64_t>(chunk.size());
        }
        if (host.strategy == PreemptionStrategy::SwapOut &&
            host_token_count != host.length) {
            report.errors.push_back("host swap block length mismatch");
        }
        if (host.tokens.size() != static_cast<std::size_t>(host.length)) {
            report.errors.push_back("host token history length mismatch");
        }
    }

    if (report.free_blocks + report.active_blocks + report.cached_blocks !=
        report.total_blocks) {
        report.errors.push_back("block category total is not equal to pool size");
    }
    if (report.physical_reference_sum != report.logical_reference_sum) {
        report.errors.push_back("physical and logical reference totals differ");
    }

    report.balanced = report.errors.empty();
    return report;
}

}  // namespace paged_kv
