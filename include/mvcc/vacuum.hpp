#pragma once

#include "mvcc/snapshot.hpp"
#include "mvcc/table.hpp"
#include "mvcc/transaction.hpp"
#include "mvcc/xid.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mvcc {

struct VacuumOptions {
  bool freeze_safe_xmin = true;
  bool reclaim_invisible = true;
  bool advance_relfrozenxid = true;

  // Explicit oldest active snapshot watermark.  Invalid means derive it from
  // the supplied readers.
  Xid watermark = InvalidXid;
};

// A snapshot plus optional reader transaction used when deciding whether a
// tuple version can still be observed.
struct VacuumReader {
  Snapshot snapshot;
  Xid reader_xid = InvalidXid;
  CommandId current_cid = 0;
};

struct VacuumStats {
  std::uint64_t scanned_versions = 0;
  std::uint64_t removed_versions = 0;
  std::uint64_t frozen_xmin = 0;
  std::size_t reader_count = 0;
  Xid watermark = InvalidXid;
  Xid old_relfrozenxid = InvalidXid;
  Xid new_relfrozenxid = InvalidXid;
  bool wrap_redline_reached = false;
};

class VacuumService {
 public:
  VacuumService(TupleStore& store,
                const TransactionStatusResolver& resolver,
                XidAllocator& allocator);

  VacuumStats run(const VacuumOptions& options,
                  const std::vector<VacuumReader>& readers) const;

 private:
  TupleStore& store_;
  const TransactionStatusResolver& resolver_;
  XidAllocator& allocator_;
};

}  // namespace mvcc
