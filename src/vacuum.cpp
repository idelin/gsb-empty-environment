#include "mvcc/vacuum.hpp"

namespace mvcc {

VacuumService::VacuumService(TupleStore& store,
                             const TransactionStatusResolver& resolver,
                             XidAllocator& allocator)
    : store_(store), resolver_(resolver), allocator_(allocator) {}

VacuumStats VacuumService::run(const VacuumOptions& options,
                               const std::vector<VacuumReader>& readers) const {
  VacuumStats stats;
  stats.reader_count = readers.size();
  stats.old_relfrozenxid = allocator_.relfrozen_xid();
  stats.wrap_redline_reached =
      xid_wrap_risk(allocator_.current_unfrozen_age()) ==
      WrapRiskLevel::Critical;

  Xid watermark = options.watermark;
  if (watermark == InvalidXid) {
    for (const VacuumReader& reader : readers) {
      if (reader.snapshot.xmin == InvalidXid) {
        continue;
      }
      if (watermark == InvalidXid ||
          xid_precedes(reader.snapshot.xmin, watermark)) {
        watermark = reader.snapshot.xmin;
      }
    }
  }
  if (watermark == InvalidXid) {
    watermark = allocator_.peek_next_xid();
  }
  stats.watermark = watermark;

  const std::vector<std::uint64_t> version_ids = store_.all_version_ids();
  std::vector<std::uint64_t> removable;
  removable.reserve(version_ids.size());

  for (std::uint64_t version_id : version_ids) {
    TupleVersionPtr version = store_.version(version_id);
    if (!version) {
      continue;
    }
    ++stats.scanned_versions;

    bool still_visible_to_a_reader = false;
    for (const VacuumReader& reader : readers) {
      VisibilityContext context;
      context.snapshot = &reader.snapshot;
      context.resolver = &resolver_;
      context.current_cid = reader.current_cid;
      context.reader_xid = reader.reader_xid;
      if (evaluate_tuple_mvcc(version->header, context).visible) {
        still_visible_to_a_reader = true;
        break;
      }
    }

    if (!still_visible_to_a_reader && options.reclaim_invisible) {
      removable.push_back(version_id);
    }
  }

  for (std::uint64_t version_id : removable) {
    store_.erase_version(version_id);
    ++stats.removed_versions;
  }
  if (options.reclaim_invisible && !removable.empty()) {
    store_.repair_all_chains();
  }

  if (options.freeze_safe_xmin) {
    const std::vector<std::uint64_t> remaining_ids =
        store_.all_version_ids();
    for (std::uint64_t version_id : remaining_ids) {
      TupleVersionPtr version = store_.version(version_id);
      if (!version) {
        continue;
      }
      if (!can_freeze_xmin(version->header, resolver_, watermark)) {
        continue;
      }
      version->header.xmin = FrozenXid;
      version->header.hints |= TupleHint::Frozen | TupleHint::XminCommitted;
      ++stats.frozen_xmin;
    }
  }

  if (options.advance_relfrozenxid) {
    allocator_.advance_relfrozen_xid(watermark);
  }
  stats.new_relfrozenxid = allocator_.relfrozen_xid();
  return stats;
}

}  // namespace mvcc
