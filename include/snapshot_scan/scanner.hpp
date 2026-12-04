#pragma once

#include "snapshot_scan/types.hpp"
#include "snapshot_scan/vfs.hpp"

#include <string_view>

namespace ss {

// Run one anchored tree scan against `vfs`. The scan is safe by construction:
//   * the root is opened with O_DIRECTORY|O_NOFOLLOW semantics via IVfs;
//   * every descent uses a handle relative to the parent anchor and refuses
//     trailing symlinks;
//   * the st_dev boundary and optional mount policy truncate traversal;
//   * all anomalies become AuditEvent records instead of escapes.
// The returned ScanResult.status is Fatal only when the root cannot be opened.
ScanResult scanTree(IVfs& vfs, std::string_view root_arg,
                   const ScanConfig& config = {});

// Human-readable one-line summary used by the CLI and diagnostics.
std::string formatReport(const Snapshot& snapshot);

} // namespace ss
