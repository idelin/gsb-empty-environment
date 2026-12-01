#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "cowbtree/page_pool.hpp"

namespace cowbtree {

enum class WriteStatus {
    Inserted,
    Updated,
    PoolExhausted,
    Inactive,
    Failed,
    InternalError
};

enum class EraseStatus {
    Removed,
    NotFound,
    PoolExhausted,
    Inactive,
    Failed,
    InternalError
};

enum class CommitStatus {
    Committed,
    NoChanges,
    RolledBackAfterFailure,
    Inactive
};

struct Entry {
    uint64_t key = 0;
    uint64_t value = 0;
};

struct ConservationReport {
    uint32_t total_pages = 0;
    uint32_t free_pages = 0;
    uint32_t allocated_pages = 0;
    uint32_t reachable_union = 0;
    bool consistent = false;
    std::vector<uint32_t> allocated_unreachable;
    std::vector<uint32_t> reachable_not_allocated;
};

class Snapshot;
class Transaction;

class BTree {
public:
    explicit BTree(uint32_t page_count = 256);
    ~BTree();

    BTree(const BTree&) = delete;
    BTree& operator=(const BTree&) = delete;

    PagePool& page_pool() noexcept { return pool_; }
    const PagePool& page_pool() const noexcept { return pool_; }

    uint32_t root_id() const noexcept { return root_; }
    uint64_t committed_generation() const noexcept { return committed_generation_; }

    Transaction begin_transaction();

    WriteStatus put(uint64_t key, uint64_t value);
    EraseStatus erase(uint64_t key);
    std::optional<uint64_t> get(uint64_t key) const;
    std::vector<Entry> entries() const;
    std::vector<Entry> entries_for_root(uint32_t root) const;
    std::vector<Entry> range(uint64_t begin_key, uint64_t end_key) const;

    Snapshot create_snapshot();
    bool release_snapshot(uint64_t snapshot_id);
    void drop_snapshot(uint64_t snapshot_id);
    void reclaim_pending() { pool_.drain_reclaim_queue(); }
    std::vector<uint64_t> snapshot_ids() const;

    std::vector<uint32_t> reachable_pages(uint32_t root) const;
    std::vector<uint32_t> reachable_pages() const;
    ConservationReport inspect_conservation() const;
    bool check_conservation(std::string* error = nullptr) const;

    static std::optional<uint64_t> lookup(const PagePool& pool, uint32_t root,
                                         uint64_t key);

private:
    friend class Transaction;
    friend class Snapshot;

    struct InsertOutcome {
        uint32_t node = INVALID_PAGE;
        uint32_t split_right = INVALID_PAGE;
        uint64_t split_key = 0;
        bool split = false;
        bool inserted = false;
    };

    struct EraseOutcome {
        uint32_t node = INVALID_PAGE;
        bool changed = false;
        uint64_t minimum_key = 0;
        bool has_minimum = false;
    };

    struct PairNormalization {
        bool merged = false;
        uint32_t left = INVALID_PAGE;
        uint32_t right = INVALID_PAGE;
        uint64_t separator = 0;
    };

    struct SnapshotRecord {
        uint64_t id = 0;
        uint32_t root = INVALID_PAGE;
        uint64_t generation = 0;
        bool alive = true;
    };

    uint32_t publish_node(const Node& node, uint64_t generation);
    InsertOutcome insert_node(uint32_t page_id, uint64_t key, uint64_t value,
                              uint64_t generation, bool& inserted);
    uint32_t insert_root(uint32_t root, uint64_t key, uint64_t value,
                         uint64_t generation, bool& inserted);
    EraseOutcome erase_node(uint32_t page_id, uint64_t key,
                            uint64_t generation);
    uint32_t erase_root(uint32_t root, uint64_t key, uint64_t generation,
                        bool& removed);
    uint32_t merge_nodes(uint32_t left_id, uint32_t right_id,
                         uint64_t separator, uint64_t generation);
    PairNormalization normalize_pair(uint32_t left_id, uint32_t right_id,
                                      uint64_t separator, uint64_t generation);
    uint64_t subtree_minimum(uint32_t root) const;
    std::vector<uint32_t> collect_reachable(uint32_t root) const;
    void publish_committed_root(Transaction& transaction);
    void abort_transaction(Transaction& transaction);
    Snapshot create_snapshot_record();

    PagePool pool_;
    uint64_t transaction_generation_ = 0;
    uint64_t committed_generation_ = 0;
    uint32_t root_ = INVALID_PAGE;
    uint64_t next_snapshot_id_ = 1;
    std::vector<SnapshotRecord> snapshots_;
};

class Transaction {
public:
    Transaction(BTree& tree, uint64_t generation, uint32_t root) noexcept;
    ~Transaction();

    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    Transaction(Transaction&& other) noexcept;

    WriteStatus put(uint64_t key, uint64_t value);
    EraseStatus erase(uint64_t key);
    std::optional<uint64_t> get(uint64_t key) const;
    CommitStatus commit();
    void rollback();

    bool active() const noexcept { return active_; }
    bool failed() const noexcept { return failed_; }
    uint64_t generation() const noexcept { return generation_; }
    uint32_t root_id() const noexcept { return root_; }

private:
    BTree& tree_;
    uint64_t generation_;
    uint32_t root_;
    bool active_ = true;
    bool private_root_ = false;
    bool failed_ = false;
};

class Snapshot {
public:
    Snapshot() = default;
    Snapshot(BTree& tree, uint64_t id, uint32_t root) noexcept;
    ~Snapshot();

    Snapshot(const Snapshot&) = delete;
    Snapshot& operator=(const Snapshot&) = delete;
    Snapshot(Snapshot&& other) noexcept;
    Snapshot& operator=(Snapshot&& other) noexcept;

    uint64_t id() const noexcept { return id_; }
    uint32_t root_id() const noexcept { return root_; }
    bool valid() const noexcept { return tree_ != nullptr; }

    std::optional<uint64_t> get(uint64_t key) const;
    std::vector<Entry> entries() const;
    void release();

private:
    BTree* tree_ = nullptr;
    uint64_t id_ = 0;
    uint32_t root_ = INVALID_PAGE;
};

}  // namespace cowbtree
