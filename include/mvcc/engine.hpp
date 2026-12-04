#ifndef MVCC_ENGINE_HPP
#define MVCC_ENGINE_HPP

#include "mvcc/read_view.hpp"
#include "mvcc/table.hpp"
#include "mvcc/undo.hpp"
#include "mvcc/types.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace mvcc {

class Transaction;

using ReadViewPtr = std::shared_ptr<ReadView>;

struct EngineConfig {
  // Number of undo records packed into one undo page (small values in tests
  // force multi-page chains and page recycling).
  std::uint32_t records_per_page = 16;
  std::uint32_t lock_wait_timeout_ms = 10000;
};

// Watermark derived from the globally oldest live ReadView.
struct PurgeWatermark {
  bool has_active_views = false;
  std::size_t active_views = 0;
  // Purge may pop history nodes with trx_no strictly below this limit.
  TrxNo trx_no_limit = std::numeric_limits<TrxNo>::max();
  TrxId up_limit_id = 0;
  std::uint64_t oldest_view_seq = 0;
};

struct PurgeResult {
  std::uint64_t history_nodes_purged = 0;
  std::uint64_t undo_records_freed = 0;
  std::uint64_t undo_pages_recycled = 0;
  std::uint64_t clustered_records_removed = 0;
  std::uint64_t reinsert_guard_skips = 0;
  std::uint64_t secondary_entries_removed = 0;
  std::vector<TrxNo> purged_trx_nos;
};

struct EngineStats {
  std::uint64_t transactions_begun = 0;
  std::uint64_t transactions_committed = 0;
  std::uint64_t transactions_rolled_back = 0;
  std::uint64_t snapshots_created = 0;
  std::uint64_t insert_undos_released = 0;
  std::uint64_t history_nodes_added = 0;
  std::uint64_t history_nodes_purged = 0;
  std::uint64_t purge_runs = 0;
  std::uint64_t clustered_records_removed = 0;
  std::uint64_t reinsert_guard_skips = 0;
  std::uint64_t secondary_entries_removed = 0;
  std::uint64_t chain_hops = 0;
};

enum class ResolveStatus : std::uint8_t {
  VisibleLive = 0,    // The view sees a non-deleted version.
  VisibleDeleted = 1, // The view sees a delete-marked version (row absent).
  NotFound = 2,        // No visible version (chain end / row never existed).
};

struct ResolveResult {
  ResolveStatus status = ResolveStatus::NotFound;
  Row row;
  TrxId trx_id = 0;
  int hops = 0;
  bool chain_broken = false;
};

struct IntegrityReport {
  bool ok = true;
  std::vector<std::string> errors;
};

// Embeddable MVCC storage engine coordinating transactions, ReadViews, the
// undo chain space, the global History List and background-style Purge.
class Engine {
 public:
  explicit Engine(EngineConfig config = EngineConfig{});
  ~Engine();

  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  void createTable(const std::string& name, Schema schema,
                   std::vector<IndexSpec> indexes = {});
  bool hasTable(const std::string& name) const;
  Table& table(const std::string& name);
  const Table& table(const std::string& name) const;

  std::shared_ptr<Transaction> begin();

  // Opens a ReadView and registers it with the global view registry. The
  // returned shared_ptr must stay alive for as long as the snapshot is needed
  // (a long-lived handle is exactly what blocks Purge).
  ReadViewPtr snapshot(TrxId creator_trx_id = 0);

  PurgeWatermark watermark() const;
  PurgeResult purge();
  IntegrityReport integrityCheck() const;

  // Snapshot reads.
  std::optional<Row> readPk(const std::string& table_name, PrimaryKey pk,
                            const ReadView& view) const;
  ResolveResult resolve(const std::string& table_name, PrimaryKey pk,
                        const ReadView& view) const;
  std::vector<PrimaryKey> readIndex(const std::string& table_name,
                                    const std::string& index_name,
                                    const Field& key,
                                    const ReadView& view) const;

  EngineStats stats() const;
  const UndoSpace& undoSpace() const { return undo_; }

 private:
  friend class Transaction;

  struct HistoryNode {
    TrxNo trx_no = 0;
    TrxId trx_id = 0;
    std::vector<RollPtr> records;
  };

  // Global History List ordered by commit sequence (trx_no).
  class HistoryList {
   public:
    void push(HistoryNode node);
    std::vector<HistoryNode> popBelow(TrxNo limit);
    std::size_t size() const noexcept { return nodes_.size(); }
    bool empty() const noexcept { return nodes_.empty(); }
    const std::map<TrxNo, HistoryNode>& nodes() const noexcept { return nodes_; }

   private:
    std::map<TrxNo, HistoryNode> nodes_;
  };

  bool txInsert(Transaction& tx, const std::string& table_name, PrimaryKey pk,
                Row row);
  bool txUpdate(Transaction& tx, const std::string& table_name, PrimaryKey pk,
                Row new_row);
  bool txErase(Transaction& tx, const std::string& table_name, PrimaryKey pk);
  std::optional<Row> txRead(const Transaction& tx, const std::string& table_name,
                            PrimaryKey pk) const;
  std::optional<Row> txLockRead(Transaction& tx, const std::string& table_name,
                                PrimaryKey pk);
  void txCommit(Transaction& tx);
  void txRollback(Transaction& tx);
  void txRollbackTo(Transaction& tx, std::size_t op_count);

  PurgeWatermark watermarkLocked() const;
  ResolveResult resolveLocked(const Table& table, PrimaryKey pk,
                              const ReadView& view) const;
  bool acquireRowLock(PrimaryKey pk, TrxId trx_id,
                      std::unique_lock<std::mutex>& lock,
                      bool& newly_acquired);
  void releaseRowLocks(const std::vector<PrimaryKey>& pks, TrxId trx_id);
  void rewirePointerLocked(RollPtr old_ptr, RollPtr new_ptr);
  void rollbackOpsLocked(Transaction& tx, std::size_t target_count);
  void purgeDeleteMarkLocked(UndoRecord& undo, PurgeResult& result);
  Table& requireTableLocked(const std::string& table_name);
  const Table& requireTableLocked(const std::string& table_name) const;

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  EngineConfig config_;
  std::map<std::string, std::unique_ptr<Table>> tables_;
  UndoSpace undo_;
  HistoryList history_;

  TrxId next_trx_id_ = 1;
  TrxNo next_trx_no_ = 1;
  std::set<TrxId> active_trx_ids_;
  mutable std::list<std::weak_ptr<ReadView>> view_registry_;
  std::uint64_t next_view_seq_ = 1;

  std::map<PrimaryKey, TrxId> row_locks_;
  mutable EngineStats stats_;
};

// A database transaction. Writes are applied to the in-place clustered head
// with undo records; uncommitted versions stay invisible to other ReadViews
// until commit.
class Transaction {
 public:
  Transaction(Engine& engine, TrxId id);
  ~Transaction();

  Transaction(const Transaction&) = delete;
  Transaction& operator=(const Transaction&) = delete;

  TrxId id() const noexcept { return id_; }
  bool active() const noexcept { return !finished_; }
  const std::string& lastError() const noexcept { return last_error_; }

  bool insert(const std::string& table_name, PrimaryKey pk, Row row);
  bool update(const std::string& table_name, PrimaryKey pk, Row new_row);
  bool erase(const std::string& table_name, PrimaryKey pk);

  // Read the current head (including this transaction's own writes).
  std::optional<Row> read(const std::string& table_name, PrimaryKey pk) const;
  // SELECT ... FOR UPDATE: acquire the clustered row lock and return the head.
  std::optional<Row> lockRead(const std::string& table_name, PrimaryKey pk);

  void commit();
  void rollback();

  struct Savepoint {
    std::string name;
    std::size_t op_count = 0;
  };

  Savepoint savepoint(std::string name);
  void rollbackTo(const Savepoint& savepoint);
  void rollbackTo(const std::string& name);

 private:
  friend class Engine;

  struct SecChange {
    std::string index_name;
    std::vector<SecRecord> removed;
    std::vector<std::uint64_t> added_ids;
  };

  struct TxnOp {
    enum class Kind : std::uint8_t { Insert, Update, Delete };
    Kind kind = Kind::Insert;
    std::string table_name;
    PrimaryKey pk = 0;
    RollPtr undo_ptr = kNullRollPtr;
    bool had_head = false;
    Version before_head;
    std::vector<SecChange> sec_changes;
  };

  Engine& engine_;
  TrxId id_;
  bool finished_ = false;
  std::string last_error_;
  std::vector<TxnOp> ops_;
  std::vector<PrimaryKey> locked_pks_;
  std::map<std::string, std::size_t> savepoints_;
};

// Optional background Purge thread: periodically invokes Engine::purge().
// The Engine itself is fully thread-safe, so embedding this daemon is the
// library-level equivalent of InnoDB's purge coordinator thread.
class PurgeDaemon {
 public:
  PurgeDaemon(Engine& engine,
             std::chrono::milliseconds interval = std::chrono::milliseconds(5));
  ~PurgeDaemon();

  PurgeDaemon(const PurgeDaemon&) = delete;
  PurgeDaemon& operator=(const PurgeDaemon&) = delete;

  void start();
  void stop();  // Signals the loop and joins the thread; idempotent.
  bool running() const;
  std::uint64_t runs() const noexcept;

 private:
  void loop();

  Engine& engine_;
  std::chrono::milliseconds interval_;
  std::thread thread_;
  std::atomic<bool> stop_requested_{false};
  std::atomic<std::uint64_t> run_count_{0};
};

}  // namespace mvcc

#endif  // MVCC_ENGINE_HPP
