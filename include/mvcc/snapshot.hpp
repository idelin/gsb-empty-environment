#pragma once

#include "mvcc/xid.hpp"

#include <algorithm>
#include <vector>

namespace mvcc {

// Point-in-time MVCC snapshot.
//
// xmin is the oldest active transaction watermark used by the engine.
// xmax is the first allocation candidate that had not been assigned when
// the snapshot was taken.  active_xids contains the top-level transactions
// (or explicit XIDs) still running at that instant.
struct Snapshot {
  Xid xmin = InvalidXid;
  Xid xmax = InvalidXid;
  std::vector<Xid> active_xids;

  bool contains(Xid xid) const {
    return std::find(active_xids.begin(), active_xids.end(), xid) !=
           active_xids.end();
  }

  void add_active_xid(Xid xid) { active_xids.push_back(xid); }

  void sort_active_xids() {
    std::sort(active_xids.begin(), active_xids.end());
  }

  bool operator==(const Snapshot& other) const {
    return xmin == other.xmin && xmax == other.xmax &&
           active_xids == other.active_xids;
  }

  bool operator!=(const Snapshot& other) const { return !(*this == other); }
};

}  // namespace mvcc
