#include "mvcc/visibility.hpp"

namespace mvcc {

namespace {

enum class XidOutcome : std::uint8_t {
  Committed,
  Aborted,
  Active,
};

bool same_top_level_transaction(Xid lhs, Xid rhs,
                               const TransactionStatusResolver& resolver) {
  if (lhs == InvalidXid || rhs == InvalidXid) {
    return false;
  }
  const Xid lhs_root = resolver.root_transaction(lhs);
  const Xid rhs_root = resolver.root_transaction(rhs);
  return lhs_root == rhs_root;
}

bool snapshot_contains_xid_or_root(const Snapshot& snapshot, Xid xid,
                                   const TransactionStatusResolver& resolver) {
  if (snapshot.contains(xid)) {
    return true;
  }
  const Xid root = resolver.root_transaction(xid);
  return root != InvalidXid && root != xid && snapshot.contains(root);
}

XidOutcome classify_xmin(const TupleHeader& header,
                         const TransactionStatusResolver& resolver) {
  if (has_hint(header.hints, TupleHint::Frozen) ||
      header.xmin == FrozenXid || header.xmin == BootstrapXid) {
    return XidOutcome::Committed;
  }
  if (has_hint(header.hints, TupleHint::XminCommitted)) {
    return XidOutcome::Committed;
  }
  if (has_hint(header.hints, TupleHint::XminRolledBack)) {
    return XidOutcome::Aborted;
  }

  const XactState state = resolver.transaction_state(header.xmin);
  if (state == XactState::Committed) {
    return XidOutcome::Committed;
  }
  if (state == XactState::Aborted) {
    return XidOutcome::Aborted;
  }

  const Xid root = resolver.root_transaction(header.xmin);
  if (root != InvalidXid && root != header.xmin &&
      resolver.transaction_state(root) == XactState::Committed) {
    return XidOutcome::Committed;
  }
  return XidOutcome::Active;
}

XidOutcome classify_xmax(const TupleHeader& header,
                          const TransactionStatusResolver& resolver) {
  if (has_hint(header.hints, TupleHint::XmaxCommitted)) {
    return XidOutcome::Committed;
  }
  if (has_hint(header.hints, TupleHint::XmaxRolledBack)) {
    return XidOutcome::Aborted;
  }

  const XactState state = resolver.transaction_state(header.xmax);
  if (state == XactState::Committed) {
    return XidOutcome::Committed;
  }
  if (state == XactState::Aborted) {
    return XidOutcome::Aborted;
  }

  const Xid root = resolver.root_transaction(header.xmax);
  if (root != InvalidXid && root != header.xmax &&
      resolver.transaction_state(root) == XactState::Committed) {
    return XidOutcome::Committed;
  }
  return XidOutcome::Active;
}

VisibilityDecision decision(bool visible, VisibilityReason reason) {
  return VisibilityDecision{visible, reason};
}

}  // namespace

const char* visibility_reason_name(VisibilityReason reason) noexcept {
  switch (reason) {
    case VisibilityReason::Visible:
      return "visible";
    case VisibilityReason::InvalidXmin:
      return "invalid xmin";
    case VisibilityReason::XminAborted:
      return "xmin aborted";
    case VisibilityReason::XminNotCommitted:
      return "xmin not committed";
    case VisibilityReason::XminActiveInSnapshot:
      return "xmin active in snapshot";
    case VisibilityReason::XminAfterSnapshotCutoff:
      return "xmin after snapshot cutoff";
    case VisibilityReason::SelfCommandNotReached:
      return "self command not reached";
    case VisibilityReason::DeletedBySelfTransaction:
      return "deleted by same transaction at later command";
    case VisibilityReason::DeleteByRolledBackXidIgnored:
      return "delete by rolled-back xid ignored";
    case VisibilityReason::DeleteStillActiveInSnapshot:
      return "delete still active in snapshot";
    case VisibilityReason::DeleteNotCommittedYet:
      return "delete not committed";
    case VisibilityReason::DeleteAfterSnapshotCutoff:
      return "delete after snapshot cutoff";
    case VisibilityReason::DeletedByCommittedXmax:
      return "deleted by committed xmax";
    case VisibilityReason::InvalidContext:
      return "invalid visibility context";
  }
  return "unknown";
}

VisibilityDecision evaluate_tuple_mvcc(const TupleHeader& header,
                                       const VisibilityContext& context) {
  if (context.snapshot == nullptr || context.resolver == nullptr) {
    return decision(false, VisibilityReason::InvalidContext);
  }

  const Snapshot& snapshot = *context.snapshot;
  const TransactionStatusResolver& resolver = *context.resolver;

  if (header.xmin == InvalidXid) {
    return decision(false, VisibilityReason::InvalidXmin);
  }

  const bool self_insert =
      same_top_level_transaction(header.xmin, context.reader_xid, resolver);
  const XidOutcome xmin_outcome = classify_xmin(header, resolver);

  if (xmin_outcome == XidOutcome::Aborted) {
    return decision(false, VisibilityReason::XminAborted);
  }

  if (self_insert) {
    // A command can only observe versions written by commands up to its
    // own command number inside the same top-level transaction.
    if (header.cid > context.current_cid) {
      return decision(false, VisibilityReason::SelfCommandNotReached);
    }
  } else {
    if (xmin_outcome != XidOutcome::Committed) {
      return decision(false, VisibilityReason::XminNotCommitted);
    }
    if (snapshot_contains_xid_or_root(snapshot, header.xmin, resolver)) {
      return decision(false, VisibilityReason::XminActiveInSnapshot);
    }
    if (!xid_precedes(header.xmin, snapshot.xmax)) {
      return decision(false, VisibilityReason::XminAfterSnapshotCutoff);
    }
  }

  if (header.xmax == InvalidXid) {
    return decision(true, VisibilityReason::Visible);
  }

  const bool self_delete =
      same_top_level_transaction(header.xmax, context.reader_xid, resolver);
  const XidOutcome xmax_outcome = classify_xmax(header, resolver);

  if (self_delete) {
    if (header.xmax_cid > context.current_cid) {
      // The deleting command comes after the command whose snapshot/scan
      // is being evaluated; the old version is still visible.
      return decision(true, VisibilityReason::Visible);
    }
    if (xmax_outcome == XidOutcome::Aborted) {
      return decision(true, VisibilityReason::DeleteByRolledBackXidIgnored);
    }
    return decision(false, VisibilityReason::DeletedBySelfTransaction);
  }

  if (xmax_outcome == XidOutcome::Aborted) {
    return decision(true, VisibilityReason::DeleteByRolledBackXidIgnored);
  }
  if (snapshot_contains_xid_or_root(snapshot, header.xmax, resolver)) {
    return decision(true, VisibilityReason::DeleteStillActiveInSnapshot);
  }
  if (xmax_outcome != XidOutcome::Committed) {
    return decision(true, VisibilityReason::DeleteNotCommittedYet);
  }
  if (!xid_precedes(header.xmax, snapshot.xmax)) {
    return decision(true, VisibilityReason::DeleteAfterSnapshotCutoff);
  }

  return decision(false, VisibilityReason::DeletedByCommittedXmax);
}

bool HeapTupleSatisfiesMVCC(const TupleHeader& header,
                            const Snapshot& snapshot,
                            const TransactionStatusResolver& resolver,
                            CommandId current_cid, Xid reader_xid) {
  VisibilityContext context;
  context.snapshot = &snapshot;
  context.resolver = &resolver;
  context.current_cid = current_cid;
  context.reader_xid = reader_xid;
  return evaluate_tuple_mvcc(header, context).visible;
}

bool can_freeze_xmin(const TupleHeader& header,
                     const TransactionStatusResolver& resolver,
                     Xid watermark) {
  if (!is_normal_xid(header.xmin) || watermark == InvalidXid) {
    return false;
  }
  if (has_hint(header.hints, TupleHint::Frozen)) {
    return false;
  }
  if (has_hint(header.hints, TupleHint::XminRolledBack)) {
    return false;
  }
  if (!xid_precedes(header.xmin, watermark)) {
    return false;
  }
  if (has_hint(header.hints, TupleHint::XminCommitted)) {
    return true;
  }
  if (resolver.transaction_state(header.xmin) == XactState::Committed) {
    return true;
  }
  const Xid root = resolver.root_transaction(header.xmin);
  return root != InvalidXid && root != header.xmin &&
         resolver.transaction_state(root) == XactState::Committed;
}

}  // namespace mvcc
