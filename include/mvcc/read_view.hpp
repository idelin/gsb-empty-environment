#ifndef MVCC_READ_VIEW_HPP
#define MVCC_READ_VIEW_HPP

#include "mvcc/types.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace mvcc {

// Snapshot of the global transaction state at the moment a ReadView is opened.
//
// Mirrors InnoDB's read view fields:
//   m_ids          : trx ids that were active (uncommitted) at creation, sorted
//   up_limit_id    : smallest id in m_ids (or creator_trx_id when m_ids empty)
//   low_limit_id   : next trx id to be allocated (first id not yet started)
//   low_limit_no   : next trx_no (commit sequence) at creation; Purge watermark
//   creator_trx_id : transaction owning the view (its own writes are visible)
struct ReadView {
  TrxId creator_trx_id = 0;
  TrxId up_limit_id = 0;
  TrxId low_limit_id = 0;
  TrxNo low_limit_no = 0;
  std::uint64_t created_seq = 0;
  std::vector<TrxId> m_ids;

  // Exact InnoDB-style visibility adjudication for a version carrying trx_id.
  bool visible(TrxId trx_id) const noexcept {
    // The creating transaction always sees its own uncommitted versions.
    if (creator_trx_id != 0 && trx_id == creator_trx_id) {
      return true;
    }
    // Started before the oldest active transaction: must have committed.
    if (trx_id < up_limit_id) {
      return true;
    }
    // Allocated after the view was created: the version did not exist yet.
    if (trx_id >= low_limit_id) {
      return false;
    }
    // In [up_limit_id, low_limit_id): visible exactly when it was not active.
    return !std::binary_search(m_ids.begin(), m_ids.end(), trx_id);
  }

  bool containsActive(TrxId trx_id) const noexcept {
    return std::binary_search(m_ids.begin(), m_ids.end(), trx_id);
  }
};

}  // namespace mvcc

#endif  // MVCC_READ_VIEW_HPP
