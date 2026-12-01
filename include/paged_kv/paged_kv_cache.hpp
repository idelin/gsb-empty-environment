#ifndef PAGED_KV_CACHE_HPP
#define PAGED_KV_CACHE_HPP

#include <cstddef>
#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace paged_kv {

using Token = std::int32_t;
using BlockId = std::int32_t;
using SequenceId = std::int64_t;
using HashValue = std::uint64_t;

constexpr BlockId INVALID_BLOCK_ID = -1;
constexpr SequenceId INVALID_SEQUENCE_ID = -1;

enum class BlockState : std::uint8_t {
    Free = 0,
    Active = 1,
    Cached = 2,
};

enum class SequenceState : std::uint8_t {
    Running = 0,
    Suspended = 1,
};

enum class PreemptionStrategy : std::uint8_t {
    SwapOut = 0,
    Recompute = 1,
};

enum class StatusCode : std::uint8_t {
    Ok = 0,
    InvalidArgument = 1,
    NotFound = 2,
    AlreadyExists = 3,
    InvalidState = 4,
    NoCapacity = 5,
    InternalError = 6,
};

struct Status {
    StatusCode code = StatusCode::Ok;
    std::string message;

    bool ok() const noexcept {
        return code == StatusCode::Ok;
    }

    explicit operator bool() const noexcept {
        return ok();
    }

    static Status success();
    static Status failure(StatusCode code, std::string message);
};

struct Config {
    std::int32_t block_size = 16;
    std::int32_t num_blocks = 256;
    PreemptionStrategy preemption_strategy = PreemptionStrategy::SwapOut;
    bool enable_prefix_cache = true;
};

struct BlockInfo {
    BlockId id = INVALID_BLOCK_ID;
    BlockState state = BlockState::Free;
    std::int32_t ref_count = 0;
    std::int32_t valid_tokens = 0;
    bool has_content_hash = false;
    HashValue parent_hash = 0;
    HashValue content_hash = 0;
    std::uint64_t lru_tick = 0;
    std::vector<Token> tokens;
};

struct SequenceInfo {
    SequenceId id = INVALID_SEQUENCE_ID;
    SequenceId parent_id = INVALID_SEQUENCE_ID;
    SequenceState state = SequenceState::Running;
    std::int32_t priority = 0;
    std::int64_t length = 0;
    std::uint64_t birth_tick = 0;
    std::vector<BlockId> block_ids;
    std::vector<Token> tokens;
};

struct Stats {
    std::uint64_t sequences_created = 0;
    std::uint64_t sequences_aborted = 0;
    std::uint64_t append_operations = 0;
    std::uint64_t tokens_appended = 0;
    std::uint64_t blocks_allocated = 0;
    std::uint64_t full_blocks_indexed = 0;
    std::uint64_t prefix_lookups = 0;
    std::uint64_t prefix_hits = 0;
    std::uint64_t prefix_misses = 0;
    std::uint64_t cache_evictions = 0;
    std::uint64_t forks = 0;
    std::uint64_t cow_copies = 0;
    std::uint64_t preemptions = 0;
    std::uint64_t swap_outs = 0;
    std::uint64_t swap_ins = 0;
    std::uint64_t recomputations = 0;
    std::uint64_t failed_operations = 0;
};

struct AccountingReport {
    std::int32_t total_blocks = 0;
    std::int32_t free_blocks = 0;
    std::int32_t active_blocks = 0;
    std::int32_t cached_blocks = 0;
    std::int64_t physical_reference_sum = 0;
    std::int64_t logical_reference_sum = 0;
    std::size_t prefix_index_keys = 0;
    std::size_t prefix_index_entries = 0;
    std::size_t lru_entries = 0;
    bool balanced = false;
    std::vector<std::string> errors;
};

namespace detail {

struct Block {
    BlockId id = INVALID_BLOCK_ID;
    BlockState state = BlockState::Free;
    std::int32_t ref_count = 0;
    std::int32_t valid_tokens = 0;
    bool has_hash = false;
    HashValue parent_hash = 0;
    HashValue content_hash = 0;
    std::uint64_t lru_tick = 0;
    std::vector<Token> tokens;
    std::list<BlockId>::iterator lru_iterator;
};

struct LogicalBlock {
    BlockId physical_block = INVALID_BLOCK_ID;
};

struct Sequence {
    SequenceId id = INVALID_SEQUENCE_ID;
    SequenceId parent_id = INVALID_SEQUENCE_ID;
    SequenceState state = SequenceState::Running;
    std::int32_t priority = 0;
    std::int64_t length = 0;
    std::uint64_t birth_tick = 0;
    std::vector<LogicalBlock> blocks;
    std::vector<Token> tokens;
};

struct HostSequence {
    SequenceId id = INVALID_SEQUENCE_ID;
    SequenceId parent_id = INVALID_SEQUENCE_ID;
    std::int32_t priority = 0;
    std::int64_t length = 0;
    std::uint64_t birth_tick = 0;
    PreemptionStrategy strategy = PreemptionStrategy::SwapOut;
    std::vector<std::vector<Token>> blocks;
    std::vector<Token> tokens;
};

}  // namespace detail

class PagedKVCache {
public:
    explicit PagedKVCache(Config config);
    ~PagedKVCache();

    PagedKVCache(const PagedKVCache&) = delete;
    PagedKVCache& operator=(const PagedKVCache&) = delete;

    const Config& config() const noexcept;

    Status create_sequence(SequenceId id, std::int32_t priority = 0);
    Status create_sequence(SequenceId id,
                           const std::vector<Token>& tokens,
                           std::int32_t priority = 0);
    Status append_token(SequenceId id, Token token);
    Status append_tokens(SequenceId id, const std::vector<Token>& tokens);
    Status fork_sequence(SequenceId parent_id, SequenceId child_id);
    Status fork_sequence(SequenceId parent_id,
                         SequenceId child_id,
                         std::int32_t priority);
    Status set_priority(SequenceId id, std::int32_t priority);
    Status preempt_sequence(SequenceId id);
    Status preempt_sequence(SequenceId id, PreemptionStrategy strategy);
    Status swap_in_sequence(SequenceId id);
    Status abort_sequence(SequenceId id);
    std::int32_t evict_cached_blocks(std::int32_t max_count = -1);

    std::vector<SequenceId> running_sequence_ids() const;
    std::vector<SequenceId> suspended_sequence_ids() const;
    std::optional<SequenceInfo> sequence_info(SequenceId id) const;
    std::optional<BlockInfo> block_info(BlockId id) const;
    std::optional<std::vector<Token>> sequence_tokens(SequenceId id) const;
    Stats stats() const;
    AccountingReport audit() const;

    static HashValue compute_block_hash(HashValue parent_hash,
                                        const Token* tokens,
                                        std::int32_t token_count);
    static HashValue compute_block_hash(HashValue parent_hash,
                                        const std::vector<Token>& tokens);

private:
    using Block = detail::Block;
    using LogicalBlock = detail::LogicalBlock;
    using Sequence = detail::Sequence;
    using HostSequence = detail::HostSequence;

    Status create_sequence_locked(SequenceId id, std::int32_t priority);
    Status append_token_locked(Sequence& sequence, Token token);
    Status append_tokens_locked(Sequence& sequence,
                                const std::vector<Token>& tokens);
    Status fork_sequence_locked(const Sequence& parent,
                                SequenceId child_id,
                                std::int32_t priority);
    Status preempt_sequence_locked(SequenceId id, PreemptionStrategy strategy);
    Status restore_swapout_locked(const HostSequence& host, Sequence& restored);
    Status restore_recompute_locked(const HostSequence& host, Sequence& restored);

    BlockId allocate_block_locked();
    BlockId evict_lru_cached_block_locked();
    BlockId allocate_for_sequence_locked(SequenceId requester_id);
    SequenceId select_victim_locked(SequenceId requester_id) const;

    void retain_block_locked(BlockId id);
    void release_block_locked(BlockId id);
    void remove_prefix_index_entry_locked(HashValue hash, BlockId id);
    BlockId find_prefix_block_locked(HashValue hash,
                                     HashValue parent_hash,
                                     const std::vector<Token>& tokens) const;
    void index_full_block_locked(BlockId id,
                                 HashValue parent_hash,
                                 HashValue hash);
    void finalize_full_block_locked(Sequence& sequence,
                                    std::size_t logical_index);
    AccountingReport audit_locked() const;

    Config config_;
    mutable std::mutex mutex_;
    std::vector<Block> blocks_;
    std::vector<BlockId> free_blocks_;
    std::list<BlockId> lru_cache_;
    std::unordered_map<HashValue, std::vector<BlockId>> prefix_index_;
    std::unordered_map<SequenceId, Sequence> sequences_;
    std::unordered_map<SequenceId, HostSequence> host_sequences_;
    Stats stats_;
    std::uint64_t global_tick_ = 0;
    std::uint64_t sequence_tick_ = 0;
};

}  // namespace paged_kv

#endif
