#include "mvcc/engine.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace mvcc {

// ---------------------------------------------------------------------------
// Field / Row helpers
// ---------------------------------------------------------------------------

bool Field::operator==(const Field& other) const {
  if (value_.index() != other.value_.index()) {
    return false;
  }
  if (std::holds_alternative<std::int64_t>(value_)) {
    return std::get<std::int64_t>(value_) ==
           std::get<std::int64_t>(other.value_);
  }
  if (std::holds_alternative<std::string>(value_)) {
    return std::get<std::string>(value_) ==
           std::get<std::string>(other.value_);
  }
  return true;  // both null
}

bool Field::operator<(const Field& other) const {
  // Variant alternative order: monostate(0) < int64(1) < string(2).
  const std::size_t left_rank = value_.index();
  const std::size_t right_rank = other.value_.index();
  if (left_rank != right_rank) {
    return left_rank < right_rank;
  }
  if (std::holds_alternative<std::int64_t>(value_)) {
    return std::get<std::int64_t>(value_) <
           std::get<std::int64_t>(other.value_);
  }
  if (std::holds_alternative<std::string>(value_)) {
    return std::get<std::string>(value_) <
           std::get<std::string>(other.value_);
  }
  return false;
}

std::string fieldToString(const Field& field) {
  if (field.isNull()) {
    return "NULL";
  }
  if (field.type() == ValueType::Int64) {
    return std::to_string(field.asInt());
  }
  return field.asString();
}

RollPtr encodeRollPtr(PageId page, SlotId slot) {
  return (static_cast<RollPtr>(page) << 32) | static_cast<RollPtr>(slot);
}

void decodeRollPtr(RollPtr ptr, PageId& page, SlotId& slot) {
  page = static_cast<PageId>((ptr >> 32) & UINT64_C(0xFFFFFFFF));
  slot = static_cast<SlotId>(ptr & UINT64_C(0xFFFFFFFF));
}

// ---------------------------------------------------------------------------
// UndoPage / UndoSpace
// ---------------------------------------------------------------------------

UndoPage::UndoPage(PageId page_id, std::uint32_t capacity)
    : page_id_(page_id), capacity_(capacity), slots_(capacity) {}

std::uint32_t UndoPage::usedCount() const {
  std::uint32_t used = 0;
  for (const UndoSlot& slot : slots_) {
    if (slot.in_use) {
      ++used;
    }
  }
  return used;
}

bool UndoPage::empty() const { return usedCount() == 0; }

UndoSpace::UndoSpace(std::uint32_t records_per_page)
    : capacity_(records_per_page == 0 ? 16U : records_per_page) {}

RollPtr UndoSpace::allocate(UndoRecord record) {
  UndoPage* target = nullptr;
  if (!pages_.empty()) {
    UndoPage* last = pages_.rbegin()->second.get();
    if (last->usedCount() < capacity_) {
      target = last;
    }
  }
  if (target == nullptr) {
    const PageId new_page_id = next_page_id_++;
    auto page = std::make_unique<UndoPage>(new_page_id, capacity_);
    target = page.get();
    pages_.emplace(new_page_id, std::move(page));
    ++pages_allocated_;
  }

  SlotId chosen = 0;
  bool found = false;
  for (std::size_t i = 0; i < target->slots().size(); ++i) {
    if (!target->slots()[i].in_use) {
      chosen = static_cast<SlotId>(i);
      found = true;
      break;
    }
  }
  if (!found) {
    throw std::runtime_error("UndoSpace: no free slot in selected page");
  }

  UndoSlot& slot = target->slots()[static_cast<std::size_t>(chosen)];
  slot.in_use = true;
  const RollPtr ptr = encodeRollPtr(target->id(), chosen);
  record.ptr = ptr;
  slot.record = std::move(record);
  ++records_allocated_;
  return ptr;
}

const UndoPage* UndoSpace::findPage(RollPtr ptr) const {
  PageId page = 0;
  SlotId slot = 0;
  decodeRollPtr(ptr, page, slot);
  auto it = pages_.find(page);
  if (it == pages_.end()) {
    return nullptr;
  }
  return it->second.get();
}

UndoPage* UndoSpace::findPage(RollPtr ptr) {
  return const_cast<UndoPage*>(
      static_cast<const UndoSpace*>(this)->findPage(ptr));
}

const UndoRecord* UndoSpace::get(RollPtr ptr) const {
  if (ptr == kNullRollPtr || ptr == kInsertBirthRollPtr) {
    return nullptr;
  }
  const UndoPage* page = findPage(ptr);
  if (page == nullptr) {
    return nullptr;
  }
  PageId page_id = 0;
  SlotId slot = 0;
  decodeRollPtr(ptr, page_id, slot);
  if (static_cast<std::size_t>(slot) >= page->slots().size()) {
    return nullptr;
  }
  const UndoSlot& und_slot = page->slots()[static_cast<std::size_t>(slot)];
  return und_slot.in_use ? &und_slot.record : nullptr;
}

UndoRecord* UndoSpace::getMutable(RollPtr ptr) {
  return const_cast<UndoRecord*>(
      static_cast<const UndoSpace*>(this)->get(ptr));
}

bool UndoSpace::freeRecord(RollPtr ptr) {
  if (ptr == kNullRollPtr || ptr == kInsertBirthRollPtr) {
    return false;
  }
  PageId page_id = 0;
  SlotId slot = 0;
  decodeRollPtr(ptr, page_id, slot);
  auto it = pages_.find(page_id);
  if (it == pages_.end()) {
    return false;
  }
  UndoPage& page = *it->second;
  if (static_cast<std::size_t>(slot) >= page.slots().size()) {
    return false;
  }
  UndoSlot& und_slot = page.slots()[static_cast<std::size_t>(slot)];
  if (!und_slot.in_use) {
    return false;
  }
  und_slot.in_use = false;
  und_slot.record = UndoRecord{};
  ++records_freed_;
  if (page.empty()) {
    pages_.erase(it);
    ++pages_recycled_;
  }
  return true;
}

void UndoSpace::rewritePointer(RollPtr old_ptr, RollPtr new_ptr) {
  for (auto& page_entry : pages_) {
    for (UndoSlot& slot : page_entry.second->slots()) {
      if (slot.in_use && slot.record.before_meta.roll_ptr == old_ptr) {
        slot.record.before_meta.roll_ptr = new_ptr;
      }
    }
  }
}

std::size_t UndoSpace::pageCount() const { return pages_.size(); }

std::size_t UndoSpace::recordCount() const {
  std::size_t total = 0;
  for (const auto& entry : pages_) {
    total += static_cast<std::size_t>(entry.second->usedCount());
  }
  return total;
}

void UndoSpace::clear() {
  pages_.clear();
  next_page_id_ = 1;
  pages_allocated_ = 0;
  pages_recycled_ = 0;
  records_allocated_ = 0;
  records_freed_ = 0;
}

// ---------------------------------------------------------------------------
// SecondaryIndex / Table
// ---------------------------------------------------------------------------

SecondaryIndex::SecondaryIndex(std::string name, ColumnIndex column)
    : name_(std::move(name)), column_(column) {}

std::uint64_t SecondaryIndex::insert(Field key, PrimaryKey pk,
                                    TrxId trx_id) {
  SecRecord record;
  record.id = next_id_++;
  record.index_key = std::move(key);
  record.pk = pk;
  record.trx_id = trx_id;
  record.delete_mark = false;
  record.mark_trx = 0;
  const std::uint64_t id = record.id;
  records_.emplace(id, std::move(record));
  by_key_[records_.at(id).index_key].insert(id);
  by_pk_[pk].insert(id);
  return id;
}

void SecondaryIndex::eraseId(std::uint64_t id) {
  auto record_it = records_.find(id);
  if (record_it == records_.end()) {
    return;
  }
  const SecRecord& record = record_it->second;
  auto key_it = by_key_.find(record.index_key);
  if (key_it != by_key_.end()) {
    key_it->second.erase(id);
    if (key_it->second.empty()) {
      by_key_.erase(key_it);
    }
  }
  auto pk_it = by_pk_.find(record.pk);
  if (pk_it != by_pk_.end()) {
    pk_it->second.erase(id);
    if (pk_it->second.empty()) {
      by_pk_.erase(pk_it);
    }
  }
  records_.erase(record_it);
}

void SecondaryIndex::restore(const SecRecord& record) {
  records_[record.id] = record;
  by_key_[record.index_key].insert(record.id);
  by_pk_[record.pk].insert(record.id);
}

std::vector<SecRecord> SecondaryIndex::lookup(const Field& key) const {
  std::vector<SecRecord> result;
  auto it = by_key_.find(key);
  if (it == by_key_.end()) {
    return result;
  }
  for (std::uint64_t id : it->second) {
    result.push_back(records_.at(id));
  }
  return result;
}

std::vector<SecRecord> SecondaryIndex::recordsForPk(PrimaryKey pk) const {
  std::vector<SecRecord> result;
  auto it = by_pk_.find(pk);
  if (it == by_pk_.end()) {
    return result;
  }
  for (std::uint64_t id : it->second) {
    result.push_back(records_.at(id));
  }
  return result;
}

std::vector<SecRecord> SecondaryIndex::allRecords() const {
  std::vector<SecRecord> result;
  result.reserve(records_.size());
  for (const auto& entry : records_) {
    result.push_back(entry.second);
  }
  return result;
}

std::vector<SecRecord> SecondaryIndex::liveRecordsForPk(PrimaryKey pk) const {
  std::vector<SecRecord> result;
  for (const SecRecord& record : recordsForPk(pk)) {
    if (!record.delete_mark) {
      result.push_back(record);
    }
  }
  return result;
}

std::vector<SecRecord> SecondaryIndex::eraseLiveForPk(PrimaryKey pk) {
  std::vector<SecRecord> removed;
  std::vector<std::uint64_t> ids;
  for (const SecRecord& record : recordsForPk(pk)) {
    if (!record.delete_mark) {
      removed.push_back(record);
      ids.push_back(record.id);
    }
  }
  for (std::uint64_t id : ids) {
    eraseId(id);
  }
  return removed;
}

std::vector<SecRecord> SecondaryIndex::markDeleteForPk(PrimaryKey pk,
                                                      TrxId mark_trx) {
  std::vector<SecRecord> previous;
  std::vector<std::uint64_t> ids;
  for (const SecRecord& record : recordsForPk(pk)) {
    if (!record.delete_mark) {
      previous.push_back(record);
      ids.push_back(record.id);
    }
  }
  for (std::uint64_t id : ids) {
    SecRecord& record = records_.at(id);
    record.delete_mark = true;
    record.mark_trx = mark_trx;
    record.trx_id = mark_trx;
  }
  return previous;
}

std::size_t SecondaryIndex::eraseByPk(PrimaryKey pk) {
  std::vector<std::uint64_t> ids;
  auto it = by_pk_.find(pk);
  if (it != by_pk_.end()) {
    ids.assign(it->second.begin(), it->second.end());
  }
  for (std::uint64_t id : ids) {
    eraseId(id);
  }
  return ids.size();
}

std::size_t SecondaryIndex::eraseMarkedByPkAndTrx(PrimaryKey pk,
                                                 TrxId mark_trx) {
  std::vector<std::uint64_t> ids;
  for (const SecRecord& record : recordsForPk(pk)) {
    if (record.delete_mark && record.mark_trx == mark_trx) {
      ids.push_back(record.id);
    }
  }
  for (std::uint64_t id : ids) {
    eraseId(id);
  }
  return ids.size();
}

bool SecondaryIndex::containsId(std::uint64_t id) const {
  return records_.find(id) != records_.end();
}

Table::Table(std::string name, Schema schema, std::vector<IndexSpec> indexes)
    : name_(std::move(name)), schema_(std::move(schema)) {
  indexes_.reserve(indexes.size());
  for (IndexSpec& spec : indexes) {
    indexes_.push_back(
        std::make_unique<SecondaryIndex>(spec.name, spec.column));
  }
}

SecondaryIndex* Table::index(const std::string& name) {
  for (const auto& index : indexes_) {
    if (index->name() == name) {
      return index.get();
    }
  }
  return nullptr;
}

const SecondaryIndex* Table::index(const std::string& name) const {
  for (const auto& index : indexes_) {
    if (index->name() == name) {
      return index.get();
    }
  }
  return nullptr;
}

bool Table::hasKey(PrimaryKey pk) const {
  return heads_.find(pk) != heads_.end();
}

Version* Table::head(PrimaryKey pk) {
  auto it = heads_.find(pk);
  return it == heads_.end() ? nullptr : &it->second;
}

const Version* Table::head(PrimaryKey pk) const {
  auto it = heads_.find(pk);
  return it == heads_.end() ? nullptr : &it->second;
}

std::vector<std::uint64_t> Table::addIndexEntries(PrimaryKey pk,
                                                 const Row& row,
                                                 TrxId trx_id) {
  std::vector<std::uint64_t> ids;
  ids.reserve(indexes_.size());
  for (const auto& index : indexes_) {
    const ColumnIndex column = index->column();
    if (static_cast<std::size_t>(column) >= row.size()) {
      throw std::runtime_error("Table::addIndexEntries: index column out of range");
    }
    ids.push_back(index->insert(row[static_cast<std::size_t>(column)], pk,
                                trx_id));
  }
  return ids;
}

void Table::replaceLiveIndexEntries(PrimaryKey pk, const Row& new_row,
                                    TrxId trx_id) {
  for (const auto& index : indexes_) {
    index->eraseLiveForPk(pk);
    const ColumnIndex column = index->column();
    index->insert(new_row[static_cast<std::size_t>(column)], pk, trx_id);
  }
}

std::size_t Table::removeAllIndexEntriesForPk(PrimaryKey pk) {
  std::size_t removed = 0;
  for (const auto& index : indexes_) {
    removed += index->eraseByPk(pk);
  }
  return removed;
}

std::size_t Table::removeMarkedIndexEntries(PrimaryKey pk, TrxId mark_trx) {
  std::size_t removed = 0;
  for (const auto& index : indexes_) {
    removed += index->eraseMarkedByPkAndTrx(pk, mark_trx);
  }
  return removed;
}

// ---------------------------------------------------------------------------
// Engine
// ---------------------------------------------------------------------------

void Engine::HistoryList::push(HistoryNode node) {
  nodes_.emplace(node.trx_no, std::move(node));
}

std::vector<Engine::HistoryNode> Engine::HistoryList::popBelow(TrxNo limit) {
  std::vector<HistoryNode> popped;
  while (!nodes_.empty()) {
    auto it = nodes_.begin();
    if (it->second.trx_no >= limit) {
      break;
    }
    popped.push_back(std::move(it->second));
    nodes_.erase(it);
  }
  return popped;
}

Engine::Engine(EngineConfig config)
    : config_(config), undo_(config.records_per_page) {}

Engine::~Engine() = default;

void Engine::createTable(const std::string& name, Schema schema,
                         std::vector<IndexSpec> indexes) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (tables_.find(name) != tables_.end()) {
    throw std::invalid_argument("table already exists: " + name);
  }
  if (schema.columns.empty()) {
    throw std::invalid_argument("schema must have at least one column");
  }
  if (static_cast<std::size_t>(schema.pk_column) >= schema.columns.size()) {
    throw std::invalid_argument("pk_column out of range");
  }
  for (const IndexSpec& spec : indexes) {
    if (static_cast<std::size_t>(spec.column) >= schema.columns.size()) {
      throw std::invalid_argument("index column out of range: " + spec.name);
    }
  }
  tables_.emplace(name,
                  std::make_unique<Table>(name, std::move(schema),
                                          std::move(indexes)));
}

bool Engine::hasTable(const std::string& name) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return tables_.find(name) != tables_.end();
}

Table& Engine::table(const std::string& name) {
  std::lock_guard<std::mutex> lock(mutex_);
  return requireTableLocked(name);
}

const Table& Engine::table(const std::string& name) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return requireTableLocked(name);
}

Table& Engine::requireTableLocked(const std::string& name) {
  auto it = tables_.find(name);
  if (it == tables_.end()) {
    throw std::runtime_error("unknown table: " + name);
  }
  return *it->second;
}

const Table& Engine::requireTableLocked(const std::string& name) const {
  auto it = tables_.find(name);
  if (it == tables_.end()) {
    throw std::runtime_error("unknown table: " + name);
  }
  return *it->second;
}

std::shared_ptr<Transaction> Engine::begin() {
  std::lock_guard<std::mutex> lock(mutex_);
  const TrxId id = next_trx_id_++;
  active_trx_ids_.insert(id);
  ++stats_.transactions_begun;
  return std::make_shared<Transaction>(*this, id);
}

ReadViewPtr Engine::snapshot(TrxId creator_trx_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto view = std::make_shared<ReadView>();
  view->creator_trx_id = creator_trx_id;
  view->low_limit_id = next_trx_id_;
  view->low_limit_no = next_trx_no_;
  view->created_seq = next_view_seq_++;
  view->m_ids.assign(active_trx_ids_.begin(), active_trx_ids_.end());
  if (!view->m_ids.empty()) {
    view->up_limit_id = view->m_ids.front();
  } else {
    view->up_limit_id = creator_trx_id;
  }
  view_registry_.push_back(view);
  ++stats_.snapshots_created;
  return view;
}

PurgeWatermark Engine::watermarkLocked() const {
  PurgeWatermark watermark;
  TrxNo min_low_limit_no = std::numeric_limits<TrxNo>::max();
  std::uint64_t oldest_seq = std::numeric_limits<std::uint64_t>::max();
  TrxId oldest_up_limit = 0;
  std::size_t live_views = 0;

  for (auto it = view_registry_.begin(); it != view_registry_.end();) {
    ReadViewPtr view = it->lock();
    if (view == nullptr) {
      it = view_registry_.erase(it);
      continue;
    }
    ++live_views;
    if (view->low_limit_no < min_low_limit_no) {
      min_low_limit_no = view->low_limit_no;
    }
    if (view->created_seq < oldest_seq) {
      oldest_seq = view->created_seq;
      oldest_up_limit = view->up_limit_id;
    }
    ++it;
  }

  if (live_views > 0) {
    watermark.has_active_views = true;
    watermark.active_views = live_views;
    watermark.trx_no_limit = min_low_limit_no;
    watermark.up_limit_id = oldest_up_limit;
    watermark.oldest_view_seq = oldest_seq;
  }
  return watermark;
}

PurgeWatermark Engine::watermark() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return watermarkLocked();
}

bool Engine::acquireRowLock(PrimaryKey pk, TrxId trx_id,
                            std::unique_lock<std::mutex>& lock,
                            bool& newly_acquired) {
  newly_acquired = false;
  auto own = row_locks_.find(pk);
  if (own != row_locks_.end() && own->second == trx_id) {
    return true;
  }
  const auto deadline =
      std::chrono::steady_clock::now() +
      std::chrono::milliseconds(config_.lock_wait_timeout_ms);
  while (true) {
    auto it = row_locks_.find(pk);
    if (it == row_locks_.end()) {
      row_locks_[pk] = trx_id;
      newly_acquired = true;
      return true;
    }
    if (it->second == trx_id) {
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    cv_.wait_for(lock, std::chrono::milliseconds(2), [&] {
      auto waiter = row_locks_.find(pk);
      return waiter == row_locks_.end() || waiter->second == trx_id;
    });
  }
}

void Engine::releaseRowLocks(const std::vector<PrimaryKey>& pks,
                             TrxId trx_id) {
  for (PrimaryKey pk : pks) {
    auto it = row_locks_.find(pk);
    if (it != row_locks_.end() && it->second == trx_id) {
      row_locks_.erase(it);
    }
  }
  cv_.notify_all();
}

void Engine::rewirePointerLocked(RollPtr old_ptr, RollPtr new_ptr) {
  for (auto& table_entry : tables_) {
    for (auto& head_entry : table_entry.second->heads()) {
      if (head_entry.second.roll_ptr == old_ptr) {
        head_entry.second.roll_ptr = new_ptr;
      }
    }
  }
  undo_.rewritePointer(old_ptr, new_ptr);
}

ResolveResult Engine::resolveLocked(const Table& table, PrimaryKey pk,
                                    const ReadView& view) const {
  ResolveResult result;
  const Version* head = table.head(pk);
  if (head == nullptr) {
    return result;
  }
  Version current = *head;
  constexpr int kMaxHops = 1'000'000;

  for (int hops = 0; hops < kMaxHops; ++hops) {
    if (view.visible(current.trx_id)) {
      result.status = current.delete_mark ? ResolveStatus::VisibleDeleted
                                         : ResolveStatus::VisibleLive;
      result.row = current.data;
      result.trx_id = current.trx_id;
      result.hops = hops;
      stats_.chain_hops += static_cast<std::uint64_t>(hops);
      return result;
    }

    const RollPtr roll_ptr = current.roll_ptr;
    if (roll_ptr == kNullRollPtr || roll_ptr == kInsertBirthRollPtr) {
      result.hops = hops;
      return result;
    }
    const UndoRecord* undo_record = undo_.get(roll_ptr);
    if (undo_record == nullptr) {
      result.hops = hops;
      result.chain_broken = true;
      return result;
    }

    Version previous;
    previous.trx_id = undo_record->before_meta.trx_id;
    previous.delete_mark = undo_record->before_meta.delete_mark;
    previous.roll_ptr = undo_record->before_meta.roll_ptr;

    if (undo_record->kind == UndoKind::Update) {
      previous.data = current.data;
      for (const ColumnChange& change : undo_record->changes) {
        if (static_cast<std::size_t>(change.column) >= previous.data.size()) {
          result.hops = hops;
          result.chain_broken = true;
          return result;
        }
        previous.data[static_cast<std::size_t>(change.column)] =
            change.old_value;
      }
    } else if (undo_record->kind == UndoKind::DeleteMark) {
      // Delete-mark only flips the flag; columns are unchanged.
      previous.data = current.data;
      if (!undo_record->before_row.empty()) {
        previous.data = undo_record->before_row;
      }
    } else {
      // Insert undo: a true birth has no predecessor. A bridging insert over a
      // delete-marked key carries the embedded previous version image.
      if (!undo_record->has_before) {
        result.hops = hops;
        return result;
      }
      previous.data = undo_record->before_row;
    }

    current = std::move(previous);
  }
  result.chain_broken = true;
  return result;
}

std::optional<Row> Engine::readPk(const std::string& table_name,
                                  PrimaryKey pk,
                                  const ReadView& view) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const Table& table = requireTableLocked(table_name);
  ResolveResult resolved = resolveLocked(table, pk, view);
  if (resolved.status == ResolveStatus::VisibleLive) {
    return resolved.row;
  }
  return std::nullopt;
}

ResolveResult Engine::resolve(const std::string& table_name, PrimaryKey pk,
                             const ReadView& view) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const Table& table = requireTableLocked(table_name);
  return resolveLocked(table, pk, view);
}

std::vector<PrimaryKey> Engine::readIndex(const std::string& table_name,
                                          const std::string& index_name,
                                          const Field& key,
                                          const ReadView& view) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const Table& table = requireTableLocked(table_name);
  const SecondaryIndex* index = table.index(index_name);
  if (index == nullptr) {
    throw std::runtime_error("unknown secondary index: " + index_name);
  }

  std::vector<PrimaryKey> result;
  for (const SecRecord& record : index->lookup(key)) {
    ResolveResult resolved = resolveLocked(table, record.pk, view);
    if (resolved.status != ResolveStatus::VisibleLive) {
      continue;
    }
    const ColumnIndex column = index->column();
    if (static_cast<std::size_t>(column) < resolved.row.size() &&
        resolved.row[static_cast<std::size_t>(column)] == key) {
      if (std::find(result.begin(), result.end(), record.pk) == result.end()) {
        result.push_back(record.pk);
      }
    }
  }
  std::sort(result.begin(), result.end());
  result.erase(std::unique(result.begin(), result.end()), result.end());
  return result;
}

EngineStats Engine::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return stats_;
}

IntegrityReport Engine::integrityCheck() const {
  std::lock_guard<std::mutex> lock(mutex_);
  IntegrityReport report;
  auto add_error = [&report](const std::string& message) {
    report.ok = false;
    report.errors.push_back(message);
  };

  for (const auto& table_entry : tables_) {
    const std::string& table_name = table_entry.first;
    const Table& table = *table_entry.second;

    for (const auto& head_entry : table.heads()) {
      const PrimaryKey pk = head_entry.first;
      const Version& version = head_entry.second;
      if (version.roll_ptr != kNullRollPtr &&
          version.roll_ptr != kInsertBirthRollPtr &&
          undo_.get(version.roll_ptr) == nullptr) {
        add_error("table " + table_name + " pk " + std::to_string(pk) +
                  " head has dangling roll_ptr");
      }
    }

    for (const auto& index : table.indexes()) {
      for (const SecRecord& record : index->allRecords()) {
        if (!table.hasKey(record.pk)) {
          add_error("index " + index->name() + " has orphan entry id " +
                    std::to_string(record.id) + " for pk " +
                    std::to_string(record.pk));
        }
        bool found = false;
        for (const SecRecord& hit : index->lookup(record.index_key)) {
          if (hit.id == record.id) {
            found = true;
            break;
          }
        }
        if (!found) {
          add_error("index " + index->name() + " map missing record id " +
                    std::to_string(record.id));
        }
      }
    }
  }

  for (const auto& node_entry : history_.nodes()) {
    const HistoryNode& node = node_entry.second;
    for (RollPtr ptr : node.records) {
      if (undo_.get(ptr) == nullptr) {
        add_error("history node trx_no " + std::to_string(node.trx_no) +
                  " references missing undo record");
      }
    }
  }

  return report;
}

void Engine::purgeDeleteMarkLocked(UndoRecord& undo, PurgeResult& result) {
  auto table_it = tables_.find(undo.table_name);
  if (table_it == tables_.end()) {
    return;
  }
  Table& table = *table_it->second;
  Version* head = table.head(undo.pk);

  if (head != nullptr && head->trx_id == undo.trx_id && head->delete_mark) {
    // The latest clustered version is still the delete-marked record produced
    // by this transaction: no later re-insert/overwrite happened.
    table.heads().erase(undo.pk);
    ++result.clustered_records_removed;
    ++stats_.clustered_records_removed;
    const std::size_t removed_index_entries =
        table.removeAllIndexEntriesForPk(undo.pk);
    result.secondary_entries_removed +=
        static_cast<std::uint64_t>(removed_index_entries);
    stats_.secondary_entries_removed +=
        static_cast<std::uint64_t>(removed_index_entries);
  } else {
    // A later transaction re-inserted (or otherwise overwrote) the key: the
    // current DB_TRX_ID differs, so the clustered record must survive. Only
    // the stale delete-marked secondary entries owned by this trx are reaped.
    ++result.reinsert_guard_skips;
    ++stats_.reinsert_guard_skips;
    const std::size_t removed_index_entries =
        table.removeMarkedIndexEntries(undo.pk, undo.trx_id);
    result.secondary_entries_removed +=
        static_cast<std::uint64_t>(removed_index_entries);
    stats_.secondary_entries_removed +=
        static_cast<std::uint64_t>(removed_index_entries);
  }
}

PurgeResult Engine::purge() {
  std::lock_guard<std::mutex> lock(mutex_);
  ++stats_.purge_runs;
  PurgeResult result;
  const std::uint64_t pages_recycled_before = undo_.pagesRecycled();

  const PurgeWatermark watermark = watermarkLocked();
  std::vector<HistoryNode> batch = history_.popBelow(watermark.trx_no_limit);

  for (HistoryNode& node : batch) {
    ++result.history_nodes_purged;
    ++stats_.history_nodes_purged;
    result.purged_trx_nos.push_back(node.trx_no);

    for (RollPtr ptr : node.records) {
      UndoRecord* undo_record = undo_.getMutable(ptr);
      if (undo_record == nullptr) {
        continue;
      }
      if (undo_record->kind == UndoKind::DeleteMark) {
        purgeDeleteMarkLocked(*undo_record, result);
      }
      if (undo_.freeRecord(ptr)) {
        ++result.undo_records_freed;
      }
    }
  }

  // Any live head still pointing at a just-freed undo record belongs to a
  // transaction whose whole history node was purged: every active view can
  // already see that head, so the chain ends there.
  for (auto& table_entry : tables_) {
    for (auto& head_entry : table_entry.second->heads()) {
      RollPtr& roll_ptr = head_entry.second.roll_ptr;
      if (roll_ptr != kNullRollPtr && roll_ptr != kInsertBirthRollPtr &&
          undo_.get(roll_ptr) == nullptr) {
        roll_ptr = kInsertBirthRollPtr;
      }
    }
  }

  result.undo_pages_recycled =
      undo_.pagesRecycled() - pages_recycled_before;
  return result;
}

// ---------------------------------------------------------------------------
// Transaction
// ---------------------------------------------------------------------------

Transaction::Transaction(Engine& engine, TrxId id)
    : engine_(engine), id_(id) {}

Transaction::~Transaction() {
  if (!finished_) {
    try {
      engine_.txRollback(*this);
    } catch (...) {
      // Destructors must not throw; the engine is expected to outlive the tx.
    }
  }
}

bool Transaction::insert(const std::string& table_name, PrimaryKey pk,
                        Row row) {
  if (finished_) {
    last_error_ = "transaction already finished";
    return false;
  }
  return engine_.txInsert(*this, table_name, pk, std::move(row));
}

bool Transaction::update(const std::string& table_name, PrimaryKey pk,
                         Row new_row) {
  if (finished_) {
    last_error_ = "transaction already finished";
    return false;
  }
  return engine_.txUpdate(*this, table_name, pk, std::move(new_row));
}

bool Transaction::erase(const std::string& table_name, PrimaryKey pk) {
  if (finished_) {
    last_error_ = "transaction already finished";
    return false;
  }
  return engine_.txErase(*this, table_name, pk);
}

std::optional<Row> Transaction::read(const std::string& table_name,
                                     PrimaryKey pk) const {
  return engine_.txRead(*this, table_name, pk);
}

std::optional<Row> Transaction::lockRead(const std::string& table_name,
                                         PrimaryKey pk) {
  if (finished_) {
    last_error_ = "transaction already finished";
    return std::nullopt;
  }
  return engine_.txLockRead(*this, table_name, pk);
}

void Transaction::commit() {
  if (finished_) {
    throw std::logic_error("Transaction::commit on finished transaction");
  }
  engine_.txCommit(*this);
}

void Transaction::rollback() {
  if (finished_) {
    throw std::logic_error("Transaction::rollback on finished transaction");
  }
  engine_.txRollback(*this);
}

Transaction::Savepoint Transaction::savepoint(std::string name) {
  if (finished_) {
    throw std::logic_error("savepoint on finished transaction");
  }
  if (name.empty()) {
    name = "sp_" + std::to_string(savepoints_.size() + 1);
  }
  const std::size_t op_count = ops_.size();
  savepoints_[name] = op_count;
  return Savepoint{name, op_count};
}

void Transaction::rollbackTo(const Savepoint& savepoint) {
  if (finished_) {
    throw std::logic_error("rollbackTo on finished transaction");
  }
  engine_.txRollbackTo(*this, savepoint.op_count);
  for (auto it = savepoints_.begin(); it != savepoints_.end();) {
    if (it->second > savepoint.op_count) {
      it = savepoints_.erase(it);
    } else {
      ++it;
    }
  }
}

void Transaction::rollbackTo(const std::string& name) {
  auto it = savepoints_.find(name);
  if (it == savepoints_.end()) {
    throw std::runtime_error("unknown savepoint: " + name);
  }
  rollbackTo(Savepoint{name, it->second});
}

bool Engine::txInsert(Transaction& tx, const std::string& table_name,
                     PrimaryKey pk, Row row) {
  std::unique_lock<std::mutex> lock(mutex_);
  if (tx.finished_) {
    tx.last_error_ = "transaction already finished";
    return false;
  }
  Table& table = requireTableLocked(table_name);
  if (row.size() != table.schema().size()) {
    tx.last_error_ = "row column count does not match schema";
    return false;
  }

  bool newly_acquired = false;
  if (!acquireRowLock(pk, tx.id_, lock, newly_acquired)) {
    tx.last_error_ = "timed out waiting for row lock";
    return false;
  }
  if (newly_acquired) {
    tx.locked_pks_.push_back(pk);
  }

  Version* existing = table.head(pk);
  if (existing != nullptr && !existing->delete_mark) {
    tx.last_error_ = "duplicate primary key";
    return false;
  }

  UndoRecord undo_record;
  undo_record.kind = UndoKind::Insert;
  undo_record.trx_id = tx.id_;
  undo_record.table_name = table_name;
  undo_record.pk = pk;
  if (existing != nullptr) {
    // Re-insert over an unpurged delete-marked record: bridge the chain so
    // older snapshots can still walk through the delete undo.
    undo_record.has_before = true;
    undo_record.before_meta =
        VersionMeta{existing->trx_id, existing->delete_mark,
                    existing->roll_ptr};
    undo_record.before_row = existing->data;
  }
  const RollPtr undo_ptr = undo_.allocate(std::move(undo_record));

  Transaction::TxnOp op;
  op.kind = Transaction::TxnOp::Kind::Insert;
  op.table_name = table_name;
  op.pk = pk;
  op.undo_ptr = undo_ptr;
  op.had_head = existing != nullptr;
  if (existing != nullptr) {
    op.before_head = *existing;
  }

  for (const auto& index : table.indexes()) {
    Transaction::SecChange change;
    change.index_name = index->name();
    const ColumnIndex column = index->column();
    change.added_ids.push_back(
        index->insert(row[static_cast<std::size_t>(column)], pk, tx.id_));
    op.sec_changes.push_back(std::move(change));
  }

  Version new_head;
  new_head.trx_id = tx.id_;
  new_head.delete_mark = false;
  new_head.data = std::move(row);
  new_head.roll_ptr = undo_ptr;
  table.heads()[pk] = std::move(new_head);

  tx.ops_.push_back(std::move(op));
  return true;
}

bool Engine::txUpdate(Transaction& tx, const std::string& table_name,
                      PrimaryKey pk, Row new_row) {
  std::unique_lock<std::mutex> lock(mutex_);
  if (tx.finished_) {
    tx.last_error_ = "transaction already finished";
    return false;
  }
  Table& table = requireTableLocked(table_name);
  if (new_row.size() != table.schema().size()) {
    tx.last_error_ = "row column count does not match schema";
    return false;
  }

  bool newly_acquired = false;
  if (!acquireRowLock(pk, tx.id_, lock, newly_acquired)) {
    tx.last_error_ = "timed out waiting for row lock";
    return false;
  }
  if (newly_acquired) {
    tx.locked_pks_.push_back(pk);
  }

  Version* head = table.head(pk);
  if (head == nullptr) {
    tx.last_error_ = "no row with given primary key";
    return false;
  }
  if (head->delete_mark) {
    tx.last_error_ = "row is delete-marked; insert the key again instead";
    return false;
  }

  UndoRecord undo_record;
  undo_record.kind = UndoKind::Update;
  undo_record.trx_id = tx.id_;
  undo_record.table_name = table_name;
  undo_record.pk = pk;
  undo_record.before_meta =
      VersionMeta{head->trx_id, head->delete_mark, head->roll_ptr};

  for (ColumnIndex column = 0;
       column < static_cast<ColumnIndex>(table.schema().columns.size());
       ++column) {
    const Field& old_value =
        head->data[static_cast<std::size_t>(column)];
    const Field& new_value =
        new_row[static_cast<std::size_t>(column)];
    if (old_value != new_value) {
      undo_record.changes.push_back(ColumnChange{column, old_value});
    }
  }

  const RollPtr undo_ptr = undo_.allocate(std::move(undo_record));

  Transaction::TxnOp op;
  op.kind = Transaction::TxnOp::Kind::Update;
  op.table_name = table_name;
  op.pk = pk;
  op.undo_ptr = undo_ptr;
  op.had_head = true;
  op.before_head = *head;

  for (const auto& index : table.indexes()) {
    Transaction::SecChange change;
    change.index_name = index->name();
    change.removed = index->eraseLiveForPk(pk);
    const ColumnIndex column = index->column();
    change.added_ids.push_back(
        index->insert(new_row[static_cast<std::size_t>(column)], pk, tx.id_));
    op.sec_changes.push_back(std::move(change));
  }

  Version new_head = *head;
  new_head.trx_id = tx.id_;
  new_head.data = std::move(new_row);
  new_head.roll_ptr = undo_ptr;
  table.heads()[pk] = std::move(new_head);

  tx.ops_.push_back(std::move(op));
  return true;
}

bool Engine::txErase(Transaction& tx, const std::string& table_name,
                     PrimaryKey pk) {
  std::unique_lock<std::mutex> lock(mutex_);
  if (tx.finished_) {
    tx.last_error_ = "transaction already finished";
    return false;
  }
  Table& table = requireTableLocked(table_name);

  bool newly_acquired = false;
  if (!acquireRowLock(pk, tx.id_, lock, newly_acquired)) {
    tx.last_error_ = "timed out waiting for row lock";
    return false;
  }
  if (newly_acquired) {
    tx.locked_pks_.push_back(pk);
  }

  Version* head = table.head(pk);
  if (head == nullptr) {
    tx.last_error_ = "no row with given primary key";
    return false;
  }
  if (head->delete_mark) {
    tx.last_error_ = "row already delete-marked";
    return false;
  }

  UndoRecord undo_record;
  undo_record.kind = UndoKind::DeleteMark;
  undo_record.trx_id = tx.id_;
  undo_record.table_name = table_name;
  undo_record.pk = pk;
  undo_record.before_meta =
      VersionMeta{head->trx_id, head->delete_mark, head->roll_ptr};

  const RollPtr undo_ptr = undo_.allocate(std::move(undo_record));

  Transaction::TxnOp op;
  op.kind = Transaction::TxnOp::Kind::Delete;
  op.table_name = table_name;
  op.pk = pk;
  op.undo_ptr = undo_ptr;
  op.had_head = true;
  op.before_head = *head;

  for (const auto& index : table.indexes()) {
    Transaction::SecChange change;
    change.index_name = index->name();
    change.removed = index->markDeleteForPk(pk, tx.id_);
    op.sec_changes.push_back(std::move(change));
  }

  Version new_head = *head;
  new_head.trx_id = tx.id_;
  new_head.delete_mark = true;
  new_head.roll_ptr = undo_ptr;
  table.heads()[pk] = std::move(new_head);

  tx.ops_.push_back(std::move(op));
  return true;
}

std::optional<Row> Engine::txRead(const Transaction&,
                                  const std::string& table_name,
                                  PrimaryKey pk) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const Table& table = requireTableLocked(table_name);
  const Version* head = table.head(pk);
  if (head == nullptr) {
    return std::nullopt;
  }
  return head->data;
}

std::optional<Row> Engine::txLockRead(Transaction& tx,
                                      const std::string& table_name,
                                      PrimaryKey pk) {
  std::unique_lock<std::mutex> lock(mutex_);
  if (tx.finished_) {
    tx.last_error_ = "transaction already finished";
    return std::nullopt;
  }
  const Table& table = requireTableLocked(table_name);

  bool newly_acquired = false;
  if (!acquireRowLock(pk, tx.id_, lock, newly_acquired)) {
    tx.last_error_ = "timed out waiting for row lock";
    return std::nullopt;
  }
  if (newly_acquired) {
    tx.locked_pks_.push_back(pk);
  }

  const Version* head = table.head(pk);
  if (head == nullptr) {
    return std::nullopt;
  }
  return head->data;
}

void Engine::rollbackOpsLocked(Transaction& tx, std::size_t target_count) {
  while (tx.ops_.size() > target_count) {
    Transaction::TxnOp op = std::move(tx.ops_.back());
    tx.ops_.pop_back();

    auto table_it = tables_.find(op.table_name);
    if (table_it != tables_.end()) {
      Table& table = *table_it->second;
      if (op.had_head) {
        table.heads()[op.pk] = op.before_head;
      } else {
        table.heads().erase(op.pk);
      }
      for (const Transaction::SecChange& change : op.sec_changes) {
        SecondaryIndex* index = table.index(change.index_name);
        if (index == nullptr) {
          continue;
        }
        for (std::uint64_t id : change.added_ids) {
          index->eraseId(id);
        }
        for (const SecRecord& record : change.removed) {
          index->restore(record);
        }
      }
    }

    if (op.undo_ptr != kNullRollPtr) {
      undo_.freeRecord(op.undo_ptr);
    }
  }
}

void Engine::txCommit(Transaction& tx) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (tx.finished_) {
    throw std::logic_error("commit on finished transaction");
  }

  const TrxNo trx_no = next_trx_no_++;
  ++stats_.transactions_committed;

  for (Transaction::TxnOp& op : tx.ops_) {
    if (UndoRecord* record = undo_.getMutable(op.undo_ptr)) {
      record->trx_no = trx_no;
    }
  }

  HistoryNode node;
  node.trx_no = trx_no;
  node.trx_id = tx.id_;

  for (Transaction::TxnOp& op : tx.ops_) {
    const UndoRecord* record = undo_.get(op.undo_ptr);
    const bool release_insert_now =
        op.kind == Transaction::TxnOp::Kind::Insert && record != nullptr &&
        record->kind == UndoKind::Insert && !record->has_before;
    if (release_insert_now) {
      // Pure Insert undo is reusable immediately after commit: cut the chain
      // at the insert-birth sentinel and recycle its undo slot/page.
      rewirePointerLocked(op.undo_ptr, kInsertBirthRollPtr);
      undo_.freeRecord(op.undo_ptr);
      ++stats_.insert_undos_released;
    } else {
      node.records.push_back(op.undo_ptr);
    }
  }

  if (!node.records.empty()) {
    history_.push(std::move(node));
    ++stats_.history_nodes_added;
  }

  active_trx_ids_.erase(tx.id_);
  releaseRowLocks(tx.locked_pks_, tx.id_);
  tx.finished_ = true;
  tx.ops_.clear();
  tx.savepoints_.clear();
}

void Engine::txRollback(Transaction& tx) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (tx.finished_) {
    return;
  }
  rollbackOpsLocked(tx, 0);
  active_trx_ids_.erase(tx.id_);
  releaseRowLocks(tx.locked_pks_, tx.id_);
  tx.finished_ = true;
  tx.ops_.clear();
  tx.savepoints_.clear();
  ++stats_.transactions_rolled_back;
}

void Engine::txRollbackTo(Transaction& tx, std::size_t op_count) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (tx.finished_) {
    throw std::logic_error("rollbackTo on finished transaction");
  }
  if (op_count > tx.ops_.size()) {
    throw std::out_of_range("savepoint op count out of range");
  }
  rollbackOpsLocked(tx, op_count);
}

// ---------------------------------------------------------------------------
// PurgeDaemon
// ---------------------------------------------------------------------------

PurgeDaemon::PurgeDaemon(Engine& engine,
                         std::chrono::milliseconds interval)
    : engine_(engine), interval_(interval) {}

PurgeDaemon::~PurgeDaemon() { stop(); }

void PurgeDaemon::start() {
  if (thread_.joinable()) {
    return;
  }
  stop_requested_.store(false, std::memory_order_release);
  thread_ = std::thread([this] { loop(); });
}

void PurgeDaemon::stop() {
  stop_requested_.store(true, std::memory_order_release);
  if (thread_.joinable()) {
    thread_.join();
  }
}

bool PurgeDaemon::running() const {
  return thread_.joinable() &&
         !stop_requested_.load(std::memory_order_acquire);
}

std::uint64_t PurgeDaemon::runs() const noexcept {
  return run_count_.load(std::memory_order_relaxed);
}

void PurgeDaemon::loop() {
  while (!stop_requested_.load(std::memory_order_acquire)) {
    engine_.purge();
    run_count_.fetch_add(1, std::memory_order_relaxed);
    std::this_thread::sleep_for(interval_);
  }
}

}  // namespace mvcc
