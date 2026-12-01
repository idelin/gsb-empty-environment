#pragma once

#include "aries/crash.hpp"
#include "aries/log_record.hpp"
#include "aries/page_manager.hpp"
#include "aries/wal.hpp"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace aries {

struct RecoveryStats {
    bool checkpoint_found = false;
    Lsn checkpoint_begin_lsn = 0;
    Lsn checkpoint_end_lsn = 0;
    Lsn redo_start_lsn = 0;  // 0 means the DPT was empty.

    size_t records_scanned = 0;
    size_t dpt_size = 0;
    size_t att_size_after_analysis = 0;

    size_t redo_records_considered = 0;
    size_t redo_applied = 0;
    size_t redo_skipped = 0;
    size_t pages_created_by_redo = 0;

    size_t victims = 0;          // Active uncommitted transactions undone.
    size_t clrs_written = 0;
    size_t end_records_written = 0;

    bool completed = false;
};

// Result of compensating one UPDATE record.
struct UndoStep {
    Lsn clr_lsn = 0;
    Lsn next_undo_lsn = 0;  // CLR.undo_next_lsn
};

// Writes the CLR for `update` and applies its compensation to the page,
// flushing the page durably. Shared by online abort and recovery Undo so the
// CLR chain semantics are implemented exactly once.
UndoStep undoOneUpdate(Wal& wal, PageManager& pages, CrashController* crash,
                      TxId txid, Lsn chain_tip_lsn,
                      const LogRecord& update);

// ARIES recovery driver. A single instance runs Analysis, then Redo, then Undo.
// It is resumable across simulated crashes because every step is durable and
// the LSN gating / CLR chain make re-running it idempotent.
class Recovery {
public:
    Recovery(Wal& wal, PageManager& pages, CrashController* crash = nullptr);

    RecoveryStats run();

    void analyze();
    void redo();
    void undo();

    const RecoveryStats& stats() const noexcept { return stats_; }

    // Reconstructed ATT after Analysis (txid -> state). Exposed for tests.
    struct AttState {
        TxId txid = 0;
        Lsn last_lsn = 0;
        Lsn undo_next_lsn = 0;
        bool committed = false;
        bool aborting = false;
    };
    const std::unordered_map<TxId, AttState>& att() const noexcept {
        return att_;
    }
    const std::unordered_map<PageId, Lsn>& dpt() const noexcept {
        return dpt_;
    }

private:
    void processAnalysisRecord(const LogRecord& record);
    Lsn initialUndoLsn(const AttState& state) const;
    void applyRedoRecord(CachedPage& page, const LogRecord& record);

    Wal& wal_;
    PageManager& pages_;
    CrashController* crash_;

    std::vector<LogRecord> log_;
    std::unordered_map<Lsn, const LogRecord*> index_;
    std::unordered_map<PageId, Lsn> dpt_;
    std::unordered_map<TxId, AttState> att_;

    Lsn scan_after_lsn_ = 0;
    Lsn redo_start_ = kInvalidLsn;
    RecoveryStats stats_;
};

}  // namespace aries
