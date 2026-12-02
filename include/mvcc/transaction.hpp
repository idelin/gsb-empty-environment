#pragma once

#include "mvcc/xid.hpp"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace mvcc {

enum class XactState : std::uint8_t {
  Active,
  Committed,
  Aborted,
};

const char* xact_state_name(XactState state) noexcept;

// Resolves transaction commit status and subtransaction ownership for the
// pure MVCC predicate.
class TransactionStatusResolver {
 public:
  virtual ~TransactionStatusResolver();

  virtual XactState transaction_state(Xid xid) const = 0;
  virtual Xid root_transaction(Xid xid) const = 0;
};

struct TransactionRecord {
  Xid xid = InvalidXid;
  Xid parent = InvalidXid;
  Xid root = InvalidXid;
  XactState state = XactState::Active;
};

// In-memory commit/subtransaction directory used by MVCCEngine.  The engine
// serializes access with its recursive mutex.
class TransactionRegistry final : public TransactionStatusResolver {
 public:
  TransactionRecord& register_record(Xid xid, Xid parent, Xid root);

  const TransactionRecord* find(Xid xid) const;
  TransactionRecord* find(Xid xid);

  XactState transaction_state(Xid xid) const override;
  Xid root_transaction(Xid xid) const override;

  void set_state(Xid xid, XactState state);
  std::vector<Xid> subtree_xids(Xid scope_xid) const;
  void resolve_top_level_outcome(Xid root_xid, XactState outcome);
  void mark_subtree_aborted(Xid scope_xid);
  std::vector<Xid> all_xids() const;

 private:
  std::unordered_map<Xid, TransactionRecord> records_;
};

// Small deterministic resolver for unit tests and standalone predicate use.
class MapTransactionResolver final : public TransactionStatusResolver {
 public:
  void set_state(Xid xid, XactState state);
  void set_root(Xid xid, Xid root);

  XactState transaction_state(Xid xid) const override;
  Xid root_transaction(Xid xid) const override;

 private:
  std::unordered_map<Xid, XactState> states_;
  std::unordered_map<Xid, Xid> roots_;
};

}  // namespace mvcc
