#pragma once

#include "aries/crash.hpp"
#include "aries/page_manager.hpp"
#include "aries/recovery.hpp"
#include "aries/wal.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace aries {

struct DatabaseConfig {
    std::string directory;
    bool fsync = true;
    CrashController* crash = nullptr;
};

class LockConflict : public AriesError {
public:
    explicit LockConflict(const std::string& message) : AriesError(message) {}
};

// Public entry point: a page-store database backed by a directory containing
// `wal.log` (sequential WAL) and `pages.dat` (fixed-size slotted pages).
//
// Normal execution follows STEAL/NO-FORCE: updated pages may be flushed while
// their transaction is still uncommitted, and commit only forces the log.
// Crash recovery is explicit via recover(); a fresh Database instance opened
// on the same directory after a simulated crash is the standard workflow.
class Database {
public:
    static std::unique_ptr<Database> open(const DatabaseConfig& config);
    ~Database();

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    // Transaction lifecycle.
    TxId begin();
    void commit(TxId txid);
    void abort(TxId txid);  // Logs ABORT, performs online CLR undo + END.

    // Slotted-page operations (each mutating call logs one UPDATE record).
    PageId createPage();
    SlotId insertSlot(TxId txid, PageId page_id,
                      const std::vector<uint8_t>& data);
    void updateSlot(TxId txid, PageId page_id, SlotId slot_id,
                    const std::vector<uint8_t>& data);
    void eraseSlot(TxId txid, PageId page_id, SlotId slot_id);
    std::optional<SlotImage> readSlot(PageId page_id, SlotId slot_id);

    std::vector<PageId> listPages() const;

    // Buffer manager / durability controls.
    void flushPage(PageId page_id);
    void flushAllDirty();
    void checkpoint();  // Fuzzy checkpoint: logs BEGIN + END with DPT/ATT.

    // Runs Analysis -> Redo -> Undo to completion. Idempotent.
    RecoveryStats recover();
    const RecoveryStats& lastRecoveryStats() const noexcept {
        return last_stats_;
    }

    // Introspection.
    std::vector<TxId> activeTransactionIds() const;
    std::vector<TxId> committedTransactionIds() const;

    Wal& wal() noexcept { return *wal_; }
    PageManager& pages() noexcept { return *pages_; }
    const DatabaseConfig& config() const noexcept { return config_; }

private:
    explicit Database(DatabaseConfig config);

    struct TxState {
        TxId id = 0;
        Lsn last_lsn = 0;
        std::vector<uint64_t> held_slot_keys;
    };

    static uint64_t slotKey(PageId page_id, SlotId slot_id);
    TxState& requireActiveTx(TxId txid);
    void acquireSlotLock(TxId txid, PageId page_id, SlotId slot_id);
    void releaseTxLocks(TxId txid);
    void undoTransactionChain(TxState& tx, Lsn start_lsn);
    void logTerminal(LogType type, TxState& tx);

    DatabaseConfig config_;
    std::unique_ptr<Wal> wal_;
    std::unique_ptr<PageFile> page_file_;
    std::unique_ptr<PageManager> pages_;

    std::unordered_map<TxId, TxState> transactions_;
    std::unordered_map<uint64_t, TxId> slot_lock_owner_;
    TxId next_txid_ = 1;
    RecoveryStats last_stats_;
};

}  // namespace aries
