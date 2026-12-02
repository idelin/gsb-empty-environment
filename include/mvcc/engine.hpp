#pragma once

#include "mvcc/snapshot.hpp"
#include "mvcc/table.hpp"
#include "mvcc/transaction.hpp"
#include "mvcc/vacuum.hpp"
#include "mvcc/xid.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace mvcc {

struct EngineConfig {
  Xid initial_next_xid = FirstNormalXid;
  Xid initial_relfrozenxid = FrozenXid;
  bool wrap_guard_enabled = true;
  std::uint32_t hard_age_limit = kXidRedLineAge;
};

struct Row {
  std::uint64_t row_id = 0;
  std::vector<std::string> values;
};

enum class WriteStatus : std::uint8_t {
  Ok,
  RowNotFound,
  ConcurrentConflict,
  TransactionNotActive,
};

struct WriteResult {
  WriteStatus status = WriteStatus::RowNotFound;
  std::uint64_t version_id = 0;
};

class MVCCEngine;

class Transaction {
 public:
  Transaction(const Transaction&) = delete;
  Transaction& operator=(const Transaction&) = delete;

  Transaction(Transaction&& other) noexcept;
  Transaction& operator=(Transaction&& other) noexcept;
  ~Transaction() = default;

  Xid xid() const noexcept { return root_xid_; }
  bool active() const noexcept { return active_; }
  CommandId last_command_id() const noexcept { return last_cid_; }

 private:
  friend class MVCCEngine;
  explicit Transaction(Xid root_xid) : root_xid_(root_xid), active_(true) {}

  void mark_finished() noexcept { active_ = false; }
  void set_last_command_id(CommandId cid) noexcept { last_cid_ = cid; }

  Xid root_xid_;
  bool active_;
  CommandId last_cid_ = 0;
};

// RAII registration for a snapshot that must remain part of the global
// oldest-active-snapshot watermark until released.
class SnapshotLease {
 public:
  SnapshotLease() = default;
  SnapshotLease(MVCCEngine* engine, std::uint64_t token, Snapshot snapshot);
  ~SnapshotLease();

  SnapshotLease(const SnapshotLease&) = delete;
  SnapshotLease& operator=(const SnapshotLease&) = delete;
  SnapshotLease(SnapshotLease&& other) noexcept;
  SnapshotLease& operator=(SnapshotLease&& other) noexcept;

  void release();
  const Snapshot& snapshot() const noexcept { return snapshot_; }
  std::uint64_t token() const noexcept { return token_; }

 private:
  MVCCEngine* engine_ = nullptr;
  std::uint64_t token_ = 0;
  Snapshot snapshot_;
};

class MVCCEngine final : public TransactionStatusResolver {
 public:
  explicit MVCCEngine(EngineConfig config = EngineConfig{});
  ~MVCCEngine() override;

  MVCCEngine(const MVCCEngine&) = delete;
  MVCCEngine& operator=(const MVCCEngine&) = delete;

  Transaction begin();
  void commit(Transaction& transaction);
  void rollback(Transaction& transaction);

  void savepoint(Transaction& transaction, const std::string& name);
  void release_savepoint(Transaction& transaction, const std::string& name);
  void rollback_to_savepoint(Transaction& transaction,
                             const std::string& name);

  std::uint64_t insert(Transaction& transaction,
                       std::vector<std::string> values,
                       std::uint64_t requested_row_id = 0);
  WriteResult update(Transaction& transaction, std::uint64_t row_id,
                     std::vector<std::string> values, bool hot_update = true);
  WriteResult delete_row(Transaction& transaction, std::uint64_t row_id);

  std::vector<Row> scan(const Snapshot& snapshot) const;
  std::vector<Row> scan(const Transaction& transaction) const;

  Snapshot snapshot() const;
  SnapshotLease acquire_snapshot();
  void release_snapshot(std::uint64_t token);
  Xid oldest_active_watermark() const;

  VacuumStats vacuum(const VacuumOptions& options = VacuumOptions{});

  XidAllocator& xid_allocator() noexcept { return xid_allocator_; }
  const XidAllocator& xid_allocator() const noexcept { return xid_allocator_; }
  TupleStore& tuple_store() noexcept { return store_; }
  const TupleStore& tuple_store() const noexcept { return store_; }
  TransactionRegistry& transaction_registry() noexcept { return registry_; }
  const TransactionRegistry& transaction_registry() const noexcept {
    return registry_;
  }

  XactState transaction_state(Xid xid) const override;
  Xid root_transaction(Xid xid) const override;

 private:
  struct SavepointFrame {
    std::string name;
    Xid scope_xid = InvalidXid;
  };

  struct TransactionData {
    TransactionRecord record;
    CommandId next_cid = 0;
    std::vector<SavepointFrame> savepoints;
  };

  Snapshot build_snapshot_locked() const;
  Xid oldest_watermark_locked() const;
  TransactionData& require_active_transaction(Transaction& transaction);
  const TransactionData& require_transaction(const Transaction& transaction) const;
  Xid current_writer_scope_locked(TransactionData& data);
  CommandId allocate_command_id_locked(TransactionData& data);
  VisibilityContext self_context_locked(const TransactionData& data,
                                         CommandId current_cid) const;
  void apply_outcome_to_headers_locked(Xid root_xid, XactState outcome);
  void apply_xid_outcome_to_headers_locked(const std::vector<Xid>& xids,
                                           XactState outcome);
  std::vector<Row> scan_with_context_locked(const Snapshot& snapshot,
                                             const VisibilityContext& context) const;
  WriteResult write_to_visible_version_locked(
      Transaction& transaction, TransactionData& data, std::uint64_t row_id,
      CommandId cid, const std::vector<std::string>* values,
      bool create_new_version,
      bool hot_update);

  mutable std::recursive_mutex mutex_;
  XidAllocator xid_allocator_;
  TransactionRegistry registry_;
  TupleStore store_;
  std::unordered_map<Xid, TransactionData> transactions_;
  std::unordered_map<std::uint64_t, Snapshot> snapshot_registry_;
  std::uint64_t next_snapshot_token_ = 1;
};

}  // namespace mvcc
