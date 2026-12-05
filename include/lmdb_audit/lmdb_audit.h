// lmdb_audit - embeddable pure C++17 static LMDB image safety auditor.
//
// Single-header-ish entry point:
//
//   #include <lmdb_audit/lmdb_audit.h>
//   using namespace lmdb_audit;
//   AuditReport report = audit_file("/path/to/data.mdb");
//   if (!report.passed()) { for (const auto& f : report.findings) ... }
//
// The library depends only on the C++17 standard library.  It performs a
// parse-before-map audit of dual MDB_meta pages, MDB_page/MDB_node traversal
// and the full set of malformed-image checks described in docs/FORMAT.md.

#ifndef LMDB_AUDIT_LMDB_AUDIT_H
#define LMDB_AUDIT_LMDB_AUDIT_H

#include "lmdb_audit/audit_result.h"
#include "lmdb_audit/lmdb_format.h"

#endif  // LMDB_AUDIT_LMDB_AUDIT_H
