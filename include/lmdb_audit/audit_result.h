#ifndef LMDB_AUDIT_AUDIT_RESULT_H
#define LMDB_AUDIT_AUDIT_RESULT_H

#include <cstdint>
#include <string>
#include <vector>

namespace lmdb_audit {

enum class Severity {
    Error,    // memory-safety / structural violation: the image must not be mapped
    Warning,  // suspicious but not directly unsafe
    Info
};

// Stable violation codes reported by the engine.  Tests and the CLI match on
// these strings, so they form part of the library's public contract.
namespace codes {
constexpr const char* kFileEmpty = "FILE_EMPTY";
constexpr const char* kFileTooLarge = "FILE_TOO_LARGE";
constexpr const char* kFileReadError = "FILE_READ_ERROR";

constexpr const char* kMetaBadMagic = "META_BAD_MAGIC";
constexpr const char* kMetaBadPagesize = "META_BAD_PAGESIZE";
constexpr const char* kMetaPagesizeUnsafe = "META_PAGESIZE_UNSAFE";
constexpr const char* kMetaPageUnreadable = "META_PAGE_UNREADABLE";
constexpr const char* kMetaRootInvalid = "META_ROOT_INVALID";
constexpr const char* kMetaDepthBomb = "META_DEPTH_BOMB";
constexpr const char* kMetaPagesizeMismatch = "META_PAGESIZE_MISMATCH";
constexpr const char* kMetaLayoutUnknown = "META_LAYOUT_UNKNOWN";

constexpr const char* kPgnoMulWrap = "PGNO_OFFSET_WRAP";
constexpr const char* kPageOutOfBounds = "PAGE_OUT_OF_BOUNDS";
constexpr const char* kPagePgnoMismatch = "PAGE_PGNO_MISMATCH";
constexpr const char* kPageBadType = "PAGE_BAD_TYPE";
constexpr const char* kPageGeometryInvalid = "PAGE_GEOMETRY_INVALID";
constexpr const char* kSlotTableOutOfBounds = "SLOT_TABLE_OUT_OF_BOUNDS";
constexpr const char* kSlotOffsetOutOfRange = "SLOT_OFFSET_OUT_OF_RANGE";
constexpr const char* kNodeHeaderOutOfBounds = "NODE_HEADER_OUT_OF_BOUNDS";
constexpr const char* kNodeBodyOutOfBounds = "NODE_BODY_OUT_OF_BOUNDS";
constexpr const char* kNodeOverlap = "NODE_OVERLAP";
constexpr const char* kNodeMisaligned = "NODE_MISALIGNED";

constexpr const char* kCycleBranch = "CYCLE_BRANCH";
constexpr const char* kCycleSubdb = "CYCLE_SUBDB";
constexpr const char* kCycleOverflow = "CYCLE_OVERFLOW";
constexpr const char* kDbAliasFreeMain = "DB_ALIAS_FREE_MAIN";
constexpr const char* kPageAliasConflict = "PAGE_ALIAS_CONFLICT";

constexpr const char* kOverflowBadType = "OVERFLOW_BAD_TYPE";
constexpr const char* kOverflowChainBadLink = "OVERFLOW_CHAIN_BAD_LINK";
constexpr const char* kOverflowCoversLive = "OVERFLOW_COVERS_LIVE";

constexpr const char* kTreeDepthExceeded = "TREE_DEPTH_EXCEEDED";
constexpr const char* kTraversalBudget = "TRAVERSAL_BUDGET_EXCEEDED";
constexpr const char* kSubdbRecordInvalid = "SUBDB_RECORD_INVALID";

constexpr const char* kInternalError = "INTERNAL_ERROR";
}  // namespace codes

struct Finding {
    std::string code;
    Severity severity = Severity::Error;
    uint64_t page = 0;       // violating page number (edge pgno when the fault is an edge)
    uint64_t offset = 0;     // absolute byte offset in the image of the bad field/byte
    std::string message;     // human-readable detail, never contains user file content

    std::string severity_text() const;
    std::string to_line() const;  // one-line human report
};

struct AuditOptions {
    // Maximum accepted file size for audit_file() (audit_bytes is unaffected).
    uint64_t max_file_bytes = 256ull * 1024 * 1024;

    // Maximum allowed B-tree descent depth (both meta md_depth and walk depth).
    uint32_t max_tree_depth = 64;

    // Safety cap on distinct pages inspected per audit (anti-bomb).
    uint64_t max_pages_visited = 2'000'000;

    // Emit Severity::Warning findings (e.g. odd node alignment).
    bool report_warnings = true;
};

struct AuditStats {
    uint64_t file_size = 0;
    uint64_t page_size = 0;
    std::string meta_layout;       // "lmdb09" or "flat64"
    uint32_t active_meta_page = 0; // 0 or 1
    uint64_t active_txnid = 0;
    uint32_t free_root = 0;
    uint32_t main_root = 0;
    uint64_t pages_visited = 0;
    uint64_t tree_pages = 0;
    uint64_t overflow_pages = 0;
    uint64_t slots_checked = 0;
    uint64_t nodes_checked = 0;
    uint64_t subdb_count = 0;
    uint64_t error_count = 0;
    uint64_t warning_count = 0;
};

struct AuditReport {
    bool load_ok = true;  // false only when audit_file could not read the bytes
    std::string source_path;
    std::vector<Finding> findings;
    AuditStats stats;

    bool passed() const;       // no Error-severity findings
    bool has_errors() const;

    std::string to_text() const;   // full human-readable report
    std::string to_json() const;  // machine-readable report
};

// Audits an in-memory image.  The buffer is only borrowed; the call returns
// before the buffer is released.  Never throws for malformed input.
AuditReport audit_bytes(const uint8_t* data, size_t size,
                       const AuditOptions& options = AuditOptions{});

// Reads a file (bounded by AuditOptions::max_file_bytes) and audits it.
// On an IO failure AuditReport::load_ok is false and a FILE_READ_ERROR finding
// is present.  Never throws for malformed input.
AuditReport audit_file(const std::string& path,
                       const AuditOptions& options = AuditOptions{});

}  // namespace lmdb_audit

#endif  // LMDB_AUDIT_AUDIT_RESULT_H
