#pragma once

#include "mvcc/snapshot.hpp"
#include "mvcc/transaction.hpp"
#include "mvcc/tuple.hpp"

#include <cstdint>

namespace mvcc {

enum class VisibilityReason : std::uint8_t {
  Visible,
  InvalidXmin,
  XminAborted,
  XminNotCommitted,
  XminActiveInSnapshot,
  XminAfterSnapshotCutoff,
  SelfCommandNotReached,
  DeletedBySelfTransaction,
  DeleteByRolledBackXidIgnored,
  DeleteStillActiveInSnapshot,
  DeleteNotCommittedYet,
  DeleteAfterSnapshotCutoff,
  DeletedByCommittedXmax,
  InvalidContext,
};

struct VisibilityDecision {
  bool visible = false;
  VisibilityReason reason = VisibilityReason::InvalidContext;
};

struct VisibilityContext {
  const Snapshot* snapshot = nullptr;
  const TransactionStatusResolver* resolver = nullptr;

  // Command ID at which the reader is executing.  It is meaningful when
  // reader_xid identifies the top-level transaction reading its own writes.
  CommandId current_cid = 0;
  Xid reader_xid = InvalidXid;
};

VisibilityDecision evaluate_tuple_mvcc(const TupleHeader& header,
                                       const VisibilityContext& context);

// Convenience API matching the storage-engine rule name.
bool HeapTupleSatisfiesMVCC(const TupleHeader& header,
                            const Snapshot& snapshot,
                            const TransactionStatusResolver& resolver,
                            CommandId current_cid = 0,
                            Xid reader_xid = InvalidXid);

const char* visibility_reason_name(VisibilityReason reason) noexcept;

// Freeze eligibility for Vacuum: normal committed xmin strictly older than
// the global oldest active snapshot watermark.
bool can_freeze_xmin(const TupleHeader& header,
                     const TransactionStatusResolver& resolver,
                     Xid watermark);

}  // namespace mvcc
