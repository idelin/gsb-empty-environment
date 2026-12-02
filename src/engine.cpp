#include "mvcc/engine.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace mvcc {

Transaction::Transaction(Transaction&& other) noexcept
    : root_xid_(other.root_xid_),
      active_(other.active_),
      last_cid_(other.last_cid_) {
  other.active_ = false;
}

Transaction& Transaction::operator=(Transaction&& other) noexcept {
  if (this != &other) {
    root_xid_ = other.root_xid_;
    active_ = other.active_;
    last_cid_ = other.last_cid_;
    other.active_ = false;
  }
  return *this;
}

SnapshotLease::SnapshotLease(MVCCEngine* engine, std::uint64_t token,
                             Snapshot snapshot)
    : engine_(engine), token_(token), snapshot_(std::move(snapshot)) {}

SnapshotLease::~SnapshotLease() { release(); }

SnapshotLease::SnapshotLease(SnapshotLease&& other) noexcept
    : engine_(other.engine_),
      token_(other.token_),
      snapshot_(std::move(other.snapshot_)) {
  other.engine_ = nullptr;
  other.token_ = 0;
}

SnapshotLease& SnapshotLease::operator=(SnapshotLease&& other) noexcept {
  if (this != &other) {
    release();
    engine_ = other.engine_;
    token_ = other.token_;
    snapshot_ = std::move(other.snapshot_);
    other.engine_ = nullptr;
    other.token_ = 0;
  }
  return *this;
}

void SnapshotLease::release() {
  if (engine_ != nullptr && token_ != 0) {
    engine_->release_snapshot(token_);
  }
  engine_ = nullptr;
  token_ = 0;
}

MVCCEngine::MVCCEngine(EngineConfig config)
    : xid_allocator_(config.initial_next_xid, config.initial_relfrozenxid) {
  xid_allocator_.set_wrap_guard_enabled(config.wrap_guard_enabled);
  xid_allocator_.set_hard_age_limit(config.hard_age_limit);
}

MVCCEngine::~MVCCEngine() = default;

XactState MVCCEngine::transaction_state(Xid xid) const {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  return registry_.transaction_state(xid);
}

Xid MVCCEngine::root_transaction(Xid xid) const {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  return registry_.root_transaction(xid);
}

Snapshot MVCCEngine::build_snapshot_locked() const {
  Snapshot snapshot;
  snapshot.xmax = xid_allocator_.peek_next_xid();

  std::vector<Xid> active_roots;
  active_roots.reserve(transactions_.size());
  for (const auto& [root_xid, data] : transactions_) {
    if (data.record.state == XactState::Active) {
      active_roots.push_back(root_xid);
    }
  }

  std::sort(active_roots.begin(), active_roots.end());
  if (active_roots.empty()) {
    snapshot.xmin = snapshot.xmax;
  } else {
    Xid oldest = active_roots.front();
    for (Xid xid : active_roots) {
      if (xid_precedes(xid, oldest)) {
        oldest = xid;
      }
    }
    snapshot.xmin = oldest;
    snapshot.active_xids = std::move(active_roots);
  }
  return snapshot;
}

Xid MVCCEngine::oldest_watermark_locked() const {
  std::vector<Xid> candidates;
  candidates.reserve(snapshot_registry_.size() + transactions_.size());
  for (const auto& [token, snapshot] : snapshot_registry_) {
    (void)token;
    if (snapshot.xmin != InvalidXid) {
      candidates.push_back(snapshot.xmin);
    }
  }
  for (const auto& [root_xid, data] : transactions_) {
    if (data.record.state == XactState::Active) {
      candidates.push_back(root_xid);
    }
  }
  if (candidates.empty()) {
    return xid_allocator_.peek_next_xid();
  }

  Xid oldest = candidates.front();
  for (Xid xid : candidates) {
    if (xid_precedes(xid, oldest)) {
      oldest = xid;
    }
  }
  return oldest;
}

Xid MVCCEngine::oldest_active_watermark() const {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  return oldest_watermark_locked();
}

Transaction MVCCEngine::begin() {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  const Xid root_xid = xid_allocator_.allocate();
  TransactionRecord& record = registry_.register_record(root_xid, InvalidXid,
                                                       root_xid);
  TransactionData data;
  data.record = record;
  transactions_.emplace(root_xid, std::move(data));
  return Transaction(root_xid);
}

MVCCEngine::TransactionData& MVCCEngine::require_active_transaction(
    Transaction& transaction) {
  if (!transaction.active()) {
    throw std::invalid_argument("transaction handle is not active");
  }
  auto it = transactions_.find(transaction.xid());
  if (it == transactions_.end()) {
    throw std::invalid_argument("unknown transaction");
  }
  if (it->second.record.state != XactState::Active) {
    throw std::invalid_argument("transaction has already completed");
  }
  return it->second;
}

const MVCCEngine::TransactionData& MVCCEngine::require_transaction(
    const Transaction& transaction) const {
  if (!transaction.active()) {
    throw std::invalid_argument("transaction handle is not active");
  }
  const auto it = transactions_.find(transaction.xid());
  if (it == transactions_.end()) {
    throw std::invalid_argument("unknown transaction");
  }
  if (it->second.record.state != XactState::Active) {
    throw std::invalid_argument("transaction has already completed");
  }
  return it->second;
}

Xid MVCCEngine::current_writer_scope_locked(TransactionData& data) {
  if (data.savepoints.empty()) {
    return data.record.xid;
  }
  SavepointFrame& frame = data.savepoints.back();
  const TransactionRecord* scope = registry_.find(frame.scope_xid);
  if (scope != nullptr && scope->state != XactState::Aborted) {
    return frame.scope_xid;
  }

  const Xid parent =
      scope != nullptr && scope->parent != InvalidXid
          ? scope->parent
          : data.record.xid;
  const Xid replacement = xid_allocator_.allocate();
  registry_.register_record(replacement, parent, data.record.xid);
  frame.scope_xid = replacement;
  return replacement;
}

CommandId MVCCEngine::allocate_command_id_locked(TransactionData& data) {
  return data.next_cid++;
}

void MVCCEngine::apply_outcome_to_headers_locked(Xid root_xid,
                                                 XactState outcome) {
  (void)outcome;
  for (std::uint64_t version_id : store_.all_version_ids()) {
    TupleVersionPtr version = store_.version(version_id);
    if (!version) {
      continue;
    }
    TupleHeader& header = version->header;

    if (registry_.root_transaction(header.xmin) == root_xid) {
      const XactState state = registry_.transaction_state(header.xmin);
      if (state == XactState::Aborted) {
        header.hints |= TupleHint::XminRolledBack;
        header.hints = clear_hint(header.hints, TupleHint::XminCommitted);
      } else if (state == XactState::Committed) {
        header.hints |= TupleHint::XminCommitted;
      }
    }

    if (header.xmax != InvalidXid &&
        registry_.root_transaction(header.xmax) == root_xid) {
      const XactState state = registry_.transaction_state(header.xmax);
      if (state == XactState::Aborted) {
        header.hints |= TupleHint::XmaxRolledBack;
        header.hints = clear_hint(header.hints, TupleHint::XmaxCommitted);
      } else if (state == XactState::Committed) {
        header.hints |= TupleHint::XmaxCommitted;
      }
    }
  }
}

void MVCCEngine::commit(Transaction& transaction) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  TransactionData& data = require_active_transaction(transaction);
  const Xid root_xid = transaction.xid();
  registry_.resolve_top_level_outcome(root_xid, XactState::Committed);
  data.record.state = XactState::Committed;
  apply_outcome_to_headers_locked(root_xid, XactState::Committed);
  transaction.mark_finished();
}

void MVCCEngine::rollback(Transaction& transaction) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  TransactionData& data = require_active_transaction(transaction);
  const Xid root_xid = transaction.xid();
  registry_.resolve_top_level_outcome(root_xid, XactState::Aborted);
  data.record.state = XactState::Aborted;
  apply_outcome_to_headers_locked(root_xid, XactState::Aborted);
  transaction.mark_finished();
}

void MVCCEngine::savepoint(Transaction& transaction,
                           const std::string& name) {
  if (name.empty()) {
    throw std::invalid_argument("savepoint name must not be empty");
  }
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  TransactionData& data = require_active_transaction(transaction);
  const Xid parent = current_writer_scope_locked(data);
  const Xid subxid = xid_allocator_.allocate();
  registry_.register_record(subxid, parent, transaction.xid());
  data.savepoints.push_back(SavepointFrame{name, subxid});
}

void MVCCEngine::release_savepoint(Transaction& transaction,
                                  const std::string& name) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  TransactionData& data = require_active_transaction(transaction);
  auto it = std::find_if(data.savepoints.rbegin(), data.savepoints.rend(),
                         [&name](const SavepointFrame& frame) {
                           return frame.name == name;
                         });
  if (it == data.savepoints.rend()) {
    throw std::invalid_argument("unknown savepoint: " + name);
  }
  const std::size_t reverse_index =
      static_cast<std::size_t>(it - data.savepoints.rbegin());
  const std::size_t forward_index = data.savepoints.size() - 1 - reverse_index;
  data.savepoints.resize(forward_index);
}

void MVCCEngine::rollback_to_savepoint(Transaction& transaction,
                                       const std::string& name) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  TransactionData& data = require_active_transaction(transaction);
  auto it = std::find_if(data.savepoints.rbegin(), data.savepoints.rend(),
                         [&name](const SavepointFrame& frame) {
                           return frame.name == name;
                         });
  if (it == data.savepoints.rend()) {
    throw std::invalid_argument("unknown savepoint: " + name);
  }
  const std::size_t reverse_index =
      static_cast<std::size_t>(it - data.savepoints.rbegin());
  const std::size_t forward_index = data.savepoints.size() - 1 - reverse_index;
  const Xid scope_xid = data.savepoints[forward_index].scope_xid;

  registry_.mark_subtree_aborted(scope_xid);
  data.savepoints.resize(forward_index + 1);
  apply_outcome_to_headers_locked(transaction.xid(), XactState::Aborted);
}

std::uint64_t MVCCEngine::insert(Transaction& transaction,
                                  std::vector<std::string> values,
                                  std::uint64_t requested_row_id) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  TransactionData& data = require_active_transaction(transaction);
  const Xid writer_xid = current_writer_scope_locked(data);
  const CommandId cid = allocate_command_id_locked(data);

  TupleHeader header;
  header.xmin = writer_xid;
  header.cid = cid;

  const std::uint64_t row_id =
      store_.add_row(requested_row_id, std::move(header), std::move(values));
  transaction.set_last_command_id(cid);
  return row_id;
}

WriteResult MVCCEngine::write_to_visible_version_locked(
    Transaction& transaction, TransactionData& data, std::uint64_t row_id,
    CommandId cid, const std::vector<std::string>* values,
    bool create_new_version, bool hot_update) {
  TupleVersionPtr root = store_.row_root(row_id);
  if (!root) {
    return WriteResult{WriteStatus::RowNotFound, 0};
  }

  const Snapshot snapshot = build_snapshot_locked();
  VisibilityContext context;
  context.snapshot = &snapshot;
  context.resolver = this;
  context.current_cid = cid;
  context.reader_xid = transaction.xid();

  ChainLookup lookup =
      find_visible_version(store_, root->version_id, context);
  if (!lookup.version) {
    return WriteResult{WriteStatus::RowNotFound, 0};
  }

  TupleVersionPtr target = lookup.version;
  if (target->header.xmax != InvalidXid &&
      registry_.root_transaction(target->header.xmax) !=
          transaction.xid() &&
      registry_.transaction_state(target->header.xmax) !=
          XactState::Aborted) {
    return WriteResult{WriteStatus::ConcurrentConflict,
                       target->version_id};
  }

  const Xid writer_xid = current_writer_scope_locked(data);
  if (create_new_version) {
    if (values == nullptr) {
      throw std::invalid_argument("update values must not be null");
    }
    TupleHeader new_header;
    new_header.xmin = writer_xid;
    new_header.cid = cid;
    if (hot_update) {
      new_header.hints |= TupleHint::HotOnly;
    }

    TupleVersionPtr new_version =
        store_.create_version(row_id, new_header, *values);
    target->header.xmax = writer_xid;
    target->header.xmax_cid = cid;
    if (hot_update) {
      target->header.hints |= TupleHint::HotUpdated;
    }
    store_.link_update(target->version_id, new_version->version_id,
                        hot_update);
    return WriteResult{WriteStatus::Ok, new_version->version_id};
  }

  target->header.xmax = writer_xid;
  target->header.xmax_cid = cid;
  return WriteResult{WriteStatus::Ok, target->version_id};
}

WriteResult MVCCEngine::update(Transaction& transaction,
                               std::uint64_t row_id,
                               std::vector<std::string> values,
                               bool hot_update) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  TransactionData& data = require_active_transaction(transaction);
  const CommandId cid = allocate_command_id_locked(data);
  WriteResult result = write_to_visible_version_locked(
      transaction, data, row_id, cid, &values, true, hot_update);
  if (result.status == WriteStatus::Ok) {
    transaction.set_last_command_id(cid);
  }
  return result;
}

WriteResult MVCCEngine::delete_row(Transaction& transaction,
                                   std::uint64_t row_id) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  TransactionData& data = require_active_transaction(transaction);
  const CommandId cid = allocate_command_id_locked(data);
  WriteResult result = write_to_visible_version_locked(
      transaction, data, row_id, cid, nullptr, false, false);
  if (result.status == WriteStatus::Ok) {
    transaction.set_last_command_id(cid);
  }
  return result;
}

std::vector<Row> MVCCEngine::scan_with_context_locked(
    const Snapshot& snapshot, const VisibilityContext& context) const {
  (void)snapshot;
  std::vector<Row> rows;
  const std::vector<std::uint64_t> row_ids = store_.row_ids();
  rows.reserve(row_ids.size());
  for (std::uint64_t row_id : row_ids) {
    TupleVersionPtr root = store_.row_root(row_id);
    if (!root) {
      continue;
    }
    ChainLookup lookup =
        find_visible_version(store_, root->version_id, context);
    if (lookup.version) {
      rows.push_back(Row{row_id, lookup.version->values});
    }
  }
  return rows;
}

std::vector<Row> MVCCEngine::scan(const Snapshot& snapshot) const {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  VisibilityContext context;
  context.snapshot = &snapshot;
  context.resolver = this;
  return scan_with_context_locked(snapshot, context);
}

std::vector<Row> MVCCEngine::scan(const Transaction& transaction) const {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  const TransactionData& data = require_transaction(transaction);
  const Snapshot snapshot = build_snapshot_locked();
  const CommandId current_cid = data.next_cid == 0 ? 0 : data.next_cid - 1;
  VisibilityContext context;
  context.snapshot = &snapshot;
  context.resolver = this;
  context.current_cid = current_cid;
  context.reader_xid = transaction.xid();
  return scan_with_context_locked(snapshot, context);
}

Snapshot MVCCEngine::snapshot() const {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  return build_snapshot_locked();
}

SnapshotLease MVCCEngine::acquire_snapshot() {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  Snapshot snapshot = build_snapshot_locked();
  const std::uint64_t token = next_snapshot_token_++;
  snapshot_registry_.emplace(token, snapshot);
  return SnapshotLease(this, token, std::move(snapshot));
}

void MVCCEngine::release_snapshot(std::uint64_t token) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  snapshot_registry_.erase(token);
}

VacuumStats MVCCEngine::vacuum(const VacuumOptions& options) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  VacuumOptions effective_options = options;

  std::vector<VacuumReader> readers;
  readers.reserve(snapshot_registry_.size() + transactions_.size() + 1);

  const Snapshot current_snapshot = build_snapshot_locked();
  readers.push_back(VacuumReader{current_snapshot, InvalidXid, 0});

  for (const auto& [token, snapshot] : snapshot_registry_) {
    (void)token;
    readers.push_back(VacuumReader{snapshot, InvalidXid, 0});
  }

  for (const auto& [root_xid, data] : transactions_) {
    if (data.record.state != XactState::Active) {
      continue;
    }
    const Snapshot transaction_snapshot = build_snapshot_locked();
    const CommandId current_cid =
        data.next_cid == 0 ? 0 : data.next_cid - 1;
    readers.push_back(
        VacuumReader{transaction_snapshot, root_xid, current_cid});
  }

  if (effective_options.watermark == InvalidXid) {
    effective_options.watermark = oldest_watermark_locked();
  }

  VacuumService service(store_, *this, xid_allocator_);
  return service.run(effective_options, readers);
}

}  // namespace mvcc
