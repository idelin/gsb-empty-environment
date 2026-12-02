#include "mvcc/transaction.hpp"

#include <stdexcept>
#include <utility>

namespace mvcc {

const char* xact_state_name(XactState state) noexcept {
  switch (state) {
    case XactState::Active:
      return "active";
    case XactState::Committed:
      return "committed";
    case XactState::Aborted:
      return "aborted";
  }
  return "unknown";
}

TransactionStatusResolver::~TransactionStatusResolver() = default;

TransactionRecord& TransactionRegistry::register_record(Xid xid, Xid parent,
                                                        Xid root) {
  if (xid == InvalidXid) {
    throw std::invalid_argument("cannot register InvalidXid");
  }
  if (records_.find(xid) != records_.end()) {
    throw std::invalid_argument("XID is already registered");
  }
  TransactionRecord record;
  record.xid = xid;
  record.parent = parent;
  record.root = root == InvalidXid ? xid : root;
  record.state = XactState::Active;
  return records_.emplace(xid, record).first->second;
}

const TransactionRecord* TransactionRegistry::find(Xid xid) const {
  const auto it = records_.find(xid);
  return it == records_.end() ? nullptr : &it->second;
}

TransactionRecord* TransactionRegistry::find(Xid xid) {
  auto it = records_.find(xid);
  return it == records_.end() ? nullptr : &it->second;
}

XactState TransactionRegistry::transaction_state(Xid xid) const {
  if (xid == BootstrapXid || xid == FrozenXid) {
    return XactState::Committed;
  }
  const TransactionRecord* record = find(xid);
  return record == nullptr ? XactState::Active : record->state;
}

Xid TransactionRegistry::root_transaction(Xid xid) const {
  const TransactionRecord* record = find(xid);
  if (record == nullptr) {
    return xid;
  }
  return record->root == InvalidXid ? record->xid : record->root;
}

void TransactionRegistry::set_state(Xid xid, XactState state) {
  TransactionRecord* record = find(xid);
  if (record == nullptr) {
    throw std::invalid_argument("unknown XID");
  }
  record->state = state;
}

std::vector<Xid> TransactionRegistry::subtree_xids(Xid scope_xid) const {
  std::vector<Xid> result;
  result.push_back(scope_xid);
  for (std::size_t index = 0; index < result.size(); ++index) {
    const Xid current = result[index];
    for (const auto& [xid, record] : records_) {
      if (record.parent == current) {
        result.push_back(xid);
      }
    }
  }
  return result;
}

void TransactionRegistry::resolve_top_level_outcome(Xid root_xid,
                                                    XactState outcome) {
  for (auto& [xid, record] : records_) {
    if (record.root != root_xid) {
      continue;
    }
    if (outcome == XactState::Committed &&
        record.state == XactState::Aborted) {
      continue;
    }
    record.state = outcome;
  }
}

void TransactionRegistry::mark_subtree_aborted(Xid scope_xid) {
  const std::vector<Xid> subtree = subtree_xids(scope_xid);
  for (Xid xid : subtree) {
    TransactionRecord* record = find(xid);
    if (record != nullptr) {
      record->state = XactState::Aborted;
    }
  }
}

std::vector<Xid> TransactionRegistry::all_xids() const {
  std::vector<Xid> result;
  result.reserve(records_.size());
  for (const auto& [xid, record] : records_) {
    result.push_back(xid);
  }
  return result;
}

void MapTransactionResolver::set_state(Xid xid, XactState state) {
  states_[xid] = state;
}

void MapTransactionResolver::set_root(Xid xid, Xid root) {
  roots_[xid] = root;
}

XactState MapTransactionResolver::transaction_state(Xid xid) const {
  const auto it = states_.find(xid);
  return it == states_.end() ? XactState::Active : it->second;
}

Xid MapTransactionResolver::root_transaction(Xid xid) const {
  const auto it = roots_.find(xid);
  return it == roots_.end() ? xid : it->second;
}

}  // namespace mvcc
