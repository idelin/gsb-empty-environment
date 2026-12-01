#include "aries/recovery.hpp"

#include <queue>
#include <unordered_set>
#include <utility>

namespace aries {

UndoStep undoOneUpdate(Wal& wal, PageManager& pages, CrashController* crash,
                      TxId txid, Lsn chain_tip_lsn,
                      const LogRecord& update) {
    if (update.type != LogType::Update) {
        throw AriesError("undoOneUpdate requires an UPDATE record");
    }

    LogRecord clr;
    clr.type = LogType::Clr;
    clr.txid = txid;
    clr.prev_lsn = chain_tip_lsn;
    clr.page_id = update.page_id;
    clr.slot_id = update.slot_id;
    clr.undo_next_lsn = update.prev_lsn;
    clr.compensated_lsn = update.lsn;
    clr.before = update.before;  // Image to restore during redo/undo.

    // The CLR is durable before the page is compensated (WAL protocol). The
    // Wal append emits WalAppended, which is a legal crash point between the
    // CLR durable write and the page update/flush.
    const Lsn clr_lsn = wal.append(clr);

    CachedPage& page = pages.get(update.page_id);
    if (update.before.has_value()) {
        page.page.putImage(update.slot_id, *update.before);
    } else {
        // The UPDATE inserted a slot: compensation tombstones it.
        page.page.removeImage(update.slot_id);
    }
    page.page.setPageLsn(clr_lsn);
    page.dirty = true;

    // Durable page write; PageManager emits PageFlushed.
    pages.flush(page);

    if (crash != nullptr) {
        crash->emit(CrashEvent{CrashPoint::UndoClrDone, 0, clr_lsn,
                               LogType::Clr, update.page_id});
    }
    return UndoStep{clr_lsn, update.prev_lsn};
}

Recovery::Recovery(Wal& wal, PageManager& pages, CrashController* crash)
    : wal_(wal), pages_(pages), crash_(crash) {}

RecoveryStats Recovery::run() {
    analyze();
    redo();
    undo();
    stats_.completed = true;
    if (crash_ != nullptr) {
        crash_->emit(CrashEvent{CrashPoint::RecoveryDone, 0, 0,
                                 LogType::End, 0});
    }
    return stats_;
}

void Recovery::analyze() {
    log_ = wal_.records();
    stats_.records_scanned = log_.size();
    index_.clear();
    for (const LogRecord& record : log_) {
        index_.emplace(record.lsn, &record);
    }

    const LogRecord* last_end_checkpoint = nullptr;
    for (const LogRecord& record : log_) {
        if (record.type == LogType::EndCheckpoint) {
            last_end_checkpoint = &record;
        }
    }

    dpt_.clear();
    att_.clear();
    scan_after_lsn_ = 0;

    if (last_end_checkpoint != nullptr) {
        stats_.checkpoint_found = true;
        stats_.checkpoint_end_lsn = last_end_checkpoint->lsn;
        stats_.checkpoint_begin_lsn =
            last_end_checkpoint->begin_checkpoint_lsn;
        scan_after_lsn_ = last_end_checkpoint->lsn;

        for (const DptEntry& entry : last_end_checkpoint->dpt) {
            dpt_.emplace(entry.page_id, entry.rec_lsn);
        }
        for (const AttEntry& entry : last_end_checkpoint->att) {
            AttState state;
            state.txid = entry.tx_id;
            state.last_lsn = entry.last_lsn;
            state.undo_next_lsn = entry.undo_next_lsn;
            att_.emplace(entry.tx_id, state);
        }
    }

    for (const LogRecord& record : log_) {
        if (record.lsn <= scan_after_lsn_) {
            continue;
        }
        processAnalysisRecord(record);
    }

    Lsn min_rec_lsn = kInvalidLsn;
    for (const auto& [page_id, rec_lsn] : dpt_) {
        (void)page_id;
        if (min_rec_lsn == kInvalidLsn || rec_lsn < min_rec_lsn) {
            min_rec_lsn = rec_lsn;
        }
    }
    redo_start_ = min_rec_lsn;
    stats_.redo_start_lsn =
        (redo_start_ == kInvalidLsn) ? kInvalidLsn : redo_start_;
    stats_.dpt_size = dpt_.size();
    stats_.att_size_after_analysis = att_.size();

    if (crash_ != nullptr) {
        crash_->emit(CrashEvent{CrashPoint::AnalysisDone, 0,
                                stats_.redo_start_lsn, LogType::Update, 0});
    }
}

void Recovery::processAnalysisRecord(const LogRecord& record) {
    if (record.type == LogType::Update || record.type == LogType::Clr) {
        auto it = dpt_.find(record.page_id);
        if (it == dpt_.end()) {
            dpt_.emplace(record.page_id, record.lsn);
        } else if (record.lsn < it->second) {
            it->second = record.lsn;
        }
    }

    if (record.txid == 0) {
        return;
    }
    if (record.type == LogType::BeginCheckpoint ||
        record.type == LogType::EndCheckpoint) {
        return;
    }

    AttState& state = att_[record.txid];
    state.txid = record.txid;
    state.last_lsn = record.lsn;

    switch (record.type) {
        case LogType::Commit:
            state.committed = true;
            break;
        case LogType::Abort:
            state.aborting = true;
            break;
        case LogType::Clr:
            state.undo_next_lsn = record.undo_next_lsn;
            break;
        case LogType::End:
            att_.erase(record.txid);
            break;
        case LogType::Update:
            break;
        case LogType::BeginCheckpoint:
        case LogType::EndCheckpoint:
            break;
    }
}

Lsn Recovery::initialUndoLsn(const AttState& state) const {
    const LogRecord* last = nullptr;
    auto it = index_.find(state.last_lsn);
    if (it != index_.end()) {
        last = it->second;
    }
    if (last == nullptr) {
        return state.last_lsn;
    }
    switch (last->type) {
        case LogType::Clr:
            // A previous recovery attempt already compensated this CLR's
            // UPDATE; continue at the CLR's undo_next_lsn.
            return last->undo_next_lsn;
        case LogType::Abort:
            // ABORT itself is control; roll back the preceding UPDATE chain.
            return last->prev_lsn;
        case LogType::Update:
            return last->lsn;
        case LogType::Commit:
        case LogType::End:
            return kInvalidLsn;
        default:
            return state.last_lsn;
    }
}

void Recovery::applyRedoRecord(CachedPage& page, const LogRecord& record) {
    if (record.type == LogType::Update) {
        if (!record.after.has_value()) {
            throw AriesError("UPDATE record without after image");
        }
        page.page.putImage(record.slot_id, *record.after);
    } else if (record.type == LogType::Clr) {
        if (record.before.has_value()) {
            page.page.putImage(record.slot_id, *record.before);
        } else {
            page.page.removeImage(record.slot_id);
        }
    } else {
        throw AriesError("applyRedoRecord called on control record");
    }
}

void Recovery::redo() {
    if (redo_start_ == kInvalidLsn) {
        return;
    }
    for (const LogRecord& record : log_) {
        if (record.lsn < redo_start_) {
            continue;
        }
        if (record.type != LogType::Update &&
            record.type != LogType::Clr) {
            continue;  // Control records are never redone.
        }
        ++stats_.redo_records_considered;

        CachedPage& page = pages_.get(record.page_id);
        // ARIES redo test: apply only if the page is missing or its page_lsn
        // predates the record.
        if (!page.exists_on_disk || page.page.pageLsn() < record.lsn) {
            if (!page.exists_on_disk) {
                ++stats_.pages_created_by_redo;
            }
            applyRedoRecord(page, record);
            page.page.setPageLsn(record.lsn);
            pages_.flush(page);
            ++stats_.redo_applied;
            if (crash_ != nullptr) {
                crash_->emit(CrashEvent{CrashPoint::RedoApplied, 0, record.lsn,
                                        record.type, record.page_id});
            }
        } else {
            ++stats_.redo_skipped;
        }
    }
}

namespace {

struct UndoQueueItem {
    TxId txid;
    Lsn next_lsn;
};

struct UndoQueueCompare {
    bool operator()(const UndoQueueItem& a, const UndoQueueItem& b) const {
        // Max-heap by pending undo LSN.
        return a.next_lsn < b.next_lsn;
    }
};

}  // namespace

void Recovery::undo() {
    std::priority_queue<UndoQueueItem, std::vector<UndoQueueItem>,
                        UndoQueueCompare>
        queue;
    std::unordered_map<TxId, Lsn> chain_tip;
    std::vector<TxId> terminal_end;
    std::unordered_set<TxId> counted_victims;

    for (const auto& [txid, state] : att_) {
        chain_tip.emplace(txid, state.last_lsn);
        if (state.committed) {
            // Commit is the durability point; never roll it back. A missing
            // END only means the chain was not closed before the crash.
            terminal_end.push_back(txid);
            continue;
        }
        ++stats_.victims;
        counted_victims.insert(txid);
        const Lsn start = initialUndoLsn(state);
        if (start == kInvalidLsn) {
            terminal_end.push_back(txid);
        } else {
            queue.push(UndoQueueItem{txid, start});
        }
    }

    while (!queue.empty()) {
        const UndoQueueItem item = queue.top();
        queue.pop();

        if (item.next_lsn == kInvalidLsn) {
            terminal_end.push_back(item.txid);
            continue;
        }

        auto index_it = index_.find(item.next_lsn);
        if (index_it == index_.end() || index_it->second == nullptr) {
            throw AriesError("undo queue references missing log record");
        }
        const LogRecord& update = *index_it->second;
        if (update.type != LogType::Update) {
            throw AriesError("undo queue target is not an UPDATE record");
        }

        auto tip_it = chain_tip.find(item.txid);
        const Lsn tip = (tip_it == chain_tip.end())
                            ? update.lsn
                            : tip_it->second;

        const UndoStep step =
            undoOneUpdate(wal_, pages_, crash_, item.txid, tip, update);
        chain_tip[item.txid] = step.clr_lsn;
        ++stats_.clrs_written;

        if (step.next_undo_lsn != kInvalidLsn) {
            queue.push(UndoQueueItem{item.txid, step.next_undo_lsn});
        } else {
            terminal_end.push_back(item.txid);
        }
    }

    // Close every reconstructed transaction chain with an END record.
    for (TxId txid : terminal_end) {
        LogRecord end;
        end.type = LogType::End;
        end.txid = txid;
        auto tip_it = chain_tip.find(txid);
        end.prev_lsn = (tip_it == chain_tip.end()) ? kInvalidLsn
                                                   : tip_it->second;
        wal_.append(end);
        ++stats_.end_records_written;
    }
}

}  // namespace aries
