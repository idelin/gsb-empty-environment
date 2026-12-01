#include "aries/database.hpp"

#include <algorithm>
#include <filesystem>
#include <utility>

namespace aries {

Database::Database(DatabaseConfig config) : config_(std::move(config)) {}

Database::~Database() = default;

std::unique_ptr<Database> Database::open(const DatabaseConfig& config) {
    if (config.directory.empty()) {
        throw AriesError("DatabaseConfig::directory must not be empty");
    }
    std::error_code ec;
    std::filesystem::create_directories(config.directory, ec);
    if (ec) {
        throw AriesError(std::string("cannot create database directory: ") +
                         ec.message());
    }

    std::unique_ptr<Database> db(new Database(config));
    db->wal_ = std::make_unique<Wal>(config.directory + "/wal.log",
                                     config.fsync, config.crash);
    db->page_file_ = std::make_unique<PageFile>(config.directory + "/pages.dat",
                                               config.fsync);
    db->pages_ = std::make_unique<PageManager>(*db->page_file_,
                                               config.crash);

    // Keep transaction ids unique across reopen incarnations by continuing
    // after every txid already present in the durable log / checkpoints.
    TxId max_txid = 0;
    for (const LogRecord& record : db->wal_->records()) {
        max_txid = std::max(max_txid, record.txid);
        for (const AttEntry& entry : record.att) {
            max_txid = std::max(max_txid, entry.tx_id);
        }
    }
    db->next_txid_ = max_txid + 1U;
    return db;
}

uint64_t Database::slotKey(PageId page_id, SlotId slot_id) {
    return (static_cast<uint64_t>(page_id) << 32) |
           static_cast<uint64_t>(slot_id);
}

Database::TxState& Database::requireActiveTx(TxId txid) {
    auto it = transactions_.find(txid);
    if (it == transactions_.end()) {
        throw AriesError("unknown or finished transaction");
    }
    return it->second;
}

void Database::acquireSlotLock(TxId txid, PageId page_id, SlotId slot_id) {
    TxState& tx = requireActiveTx(txid);
    const uint64_t key = slotKey(page_id, slot_id);
    auto owner = slot_lock_owner_.find(key);
    if (owner != slot_lock_owner_.end() && owner->second != txid) {
        throw LockConflict("slot is locked by another active transaction");
    }
    if (owner == slot_lock_owner_.end()) {
        slot_lock_owner_.emplace(key, txid);
        tx.held_slot_keys.push_back(key);
    }
}

void Database::releaseTxLocks(TxId txid) {
    auto it = transactions_.find(txid);
    if (it == transactions_.end()) {
        return;
    }
    for (uint64_t key : it->second.held_slot_keys) {
        auto owner = slot_lock_owner_.find(key);
        if (owner != slot_lock_owner_.end() && owner->second == txid) {
            slot_lock_owner_.erase(owner);
        }
    }
    it->second.held_slot_keys.clear();
}

TxId Database::begin() {
    const TxId txid = next_txid_++;
    TxState state;
    state.id = txid;
    state.last_lsn = kInvalidLsn;
    transactions_.emplace(txid, std::move(state));
    return txid;
}

PageId Database::createPage() {
    return pages_->allocatePage();
}

SlotId Database::insertSlot(TxId txid, PageId page_id,
                            const std::vector<uint8_t>& data) {
    TxState& tx = requireActiveTx(txid);
    CachedPage& page = pages_->get(page_id);
    if (!page.exists_on_disk) {
        throw AriesError("cannot insert into a page that was not created");
    }

    const SlotId new_slot = static_cast<SlotId>(page.page.slotCount());
    acquireSlotLock(txid, page_id, new_slot);

    const SlotId slot_id = page.page.insertSlot(data);
    if (slot_id != new_slot) {
        throw AriesError("slot id allocation mismatch");
    }
    const std::optional<SlotImage> after = page.page.slotImage(slot_id);
    if (!after.has_value()) {
        throw AriesError("inserted slot image missing");
    }

    LogRecord record;
    record.type = LogType::Update;
    record.txid = tx.id;
    record.prev_lsn = tx.last_lsn;
    record.page_id = page_id;
    record.slot_id = slot_id;
    record.before = std::nullopt;
    record.after = *after;

    const Lsn lsn = wal_->append(record);
    page.page.setPageLsn(lsn);
    pages_->markDirty(page_id, lsn);
    tx.last_lsn = lsn;
    return slot_id;
}

void Database::updateSlot(TxId txid, PageId page_id, SlotId slot_id,
                          const std::vector<uint8_t>& data) {
    TxState& tx = requireActiveTx(txid);
    acquireSlotLock(txid, page_id, slot_id);

    CachedPage& page = pages_->get(page_id);
    std::optional<SlotImage> before = page.page.slotImage(slot_id);
    if (!before.has_value() || before->length == 0) {
        throw AriesError("update of missing or deleted slot");
    }
    const SlotImage after = page.page.updateSlot(slot_id, data);

    LogRecord record;
    record.type = LogType::Update;
    record.txid = tx.id;
    record.prev_lsn = tx.last_lsn;
    record.page_id = page_id;
    record.slot_id = slot_id;
    record.before = std::move(*before);
    record.after = after;

    const Lsn lsn = wal_->append(record);
    page.page.setPageLsn(lsn);
    pages_->markDirty(page_id, lsn);
    tx.last_lsn = lsn;
}

void Database::eraseSlot(TxId txid, PageId page_id, SlotId slot_id) {
    TxState& tx = requireActiveTx(txid);
    acquireSlotLock(txid, page_id, slot_id);

    CachedPage& page = pages_->get(page_id);
    std::optional<SlotImage> before = page.page.slotImage(slot_id);
    if (!before.has_value() || before->length == 0) {
        throw AriesError("erase of missing or deleted slot");
    }
    page.page.eraseSlot(slot_id);

    SlotImage tombstone;
    tombstone.offset = 0;
    tombstone.length = 0;
    tombstone.data.clear();

    LogRecord record;
    record.type = LogType::Update;
    record.txid = tx.id;
    record.prev_lsn = tx.last_lsn;
    record.page_id = page_id;
    record.slot_id = slot_id;
    record.before = std::move(*before);
    record.after = tombstone;

    const Lsn lsn = wal_->append(record);
    page.page.setPageLsn(lsn);
    pages_->markDirty(page_id, lsn);
    tx.last_lsn = lsn;
}

std::optional<SlotImage> Database::readSlot(PageId page_id,
                                            SlotId slot_id) {
    CachedPage& page = pages_->get(page_id);
    return page.page.slotImage(slot_id);
}

std::vector<PageId> Database::listPages() const {
    const uint64_t count = page_file_->pageCount();
    std::vector<PageId> pages;
    pages.reserve(static_cast<size_t>(count));
    for (uint64_t i = 0; i < count; ++i) {
        pages.push_back(static_cast<PageId>(i));
    }
    return pages;
}

void Database::flushPage(PageId page_id) {
    CachedPage& page = pages_->get(page_id);
    pages_->flush(page);
}

void Database::flushAllDirty() {
    pages_->flushAllDirty();
}

void Database::checkpoint() {
    std::vector<DptEntry> dpt;
    std::vector<PageId> dirty = pages_->dirtyPageIds();
    std::sort(dirty.begin(), dirty.end());
    dpt.reserve(dirty.size());
    for (PageId page_id : dirty) {
        dpt.push_back(DptEntry{page_id, pages_->recLsn(page_id)});
    }

    std::vector<AttEntry> att;
    att.reserve(transactions_.size());
    for (const auto& [txid, tx] : transactions_) {
        att.push_back(AttEntry{txid, tx.last_lsn, 0, 0});
    }
    std::sort(att.begin(), att.end(),
              [](const AttEntry& a, const AttEntry& b) {
                  return a.tx_id < b.tx_id;
              });

    LogRecord begin;
    begin.type = LogType::BeginCheckpoint;
    begin.txid = 0;
    const Lsn begin_lsn = wal_->append(begin);

    LogRecord end;
    end.type = LogType::EndCheckpoint;
    end.txid = 0;
    end.begin_checkpoint_lsn = begin_lsn;
    end.dpt = std::move(dpt);
    end.att = std::move(att);
    const Lsn end_lsn = wal_->append(end);

    if (config_.crash != nullptr) {
        config_.crash->emit(CrashEvent{CrashPoint::CheckpointEnd, 0, end_lsn,
                                       LogType::EndCheckpoint, 0});
    }
}

void Database::undoTransactionChain(TxState& tx, Lsn start_lsn) {
    Lsn next_lsn = start_lsn;
    while (next_lsn != kInvalidLsn) {
        const LogRecord* found = wal_->find(next_lsn);
        if (found == nullptr) {
            throw AriesError("online abort: log record missing for undo");
        }
        LogRecord update_copy = *found;
        const UndoStep step =
            undoOneUpdate(*wal_, *pages_, config_.crash, tx.id,
                          tx.last_lsn, update_copy);
        tx.last_lsn = step.clr_lsn;
        next_lsn = step.next_undo_lsn;
    }
}

void Database::commit(TxId txid) {
    TxState& tx = requireActiveTx(txid);

    LogRecord commit_record;
    commit_record.type = LogType::Commit;
    commit_record.txid = txid;
    commit_record.prev_lsn = tx.last_lsn;
    const Lsn commit_lsn = wal_->append(commit_record);
    tx.last_lsn = commit_lsn;

    // NO-FORCE: no dirty page is flushed here; the commit log is durable.
    LogRecord end_record;
    end_record.type = LogType::End;
    end_record.txid = txid;
    end_record.prev_lsn = tx.last_lsn;
    wal_->append(end_record);

    releaseTxLocks(txid);
    transactions_.erase(txid);
}

void Database::abort(TxId txid) {
    TxState& tx = requireActiveTx(txid);

    LogRecord abort_record;
    abort_record.type = LogType::Abort;
    abort_record.txid = txid;
    abort_record.prev_lsn = tx.last_lsn;
    const Lsn abort_lsn = wal_->append(abort_record);

    const Lsn start = abort_record.prev_lsn;
    tx.last_lsn = abort_lsn;

    // Online rollback writes one CLR per UPDATE and flushes compensated pages.
    undoTransactionChain(tx, start);

    LogRecord end_record;
    end_record.type = LogType::End;
    end_record.txid = txid;
    end_record.prev_lsn = tx.last_lsn;
    wal_->append(end_record);

    releaseTxLocks(txid);
    transactions_.erase(txid);
}

RecoveryStats Database::recover() {
    Recovery recovery(*wal_, *pages_, config_.crash);
    last_stats_ = recovery.run();
    return last_stats_;
}

std::vector<TxId> Database::activeTransactionIds() const {
    std::vector<TxId> result;
    result.reserve(transactions_.size());
    for (const auto& [txid, tx] : transactions_) {
        (void)tx;
        result.push_back(txid);
    }
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<TxId> Database::committedTransactionIds() const {
    std::vector<TxId> result;
    for (const LogRecord& record : wal_->records()) {
        if (record.type == LogType::Commit) {
            result.push_back(record.txid);
        }
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

}  // namespace aries
