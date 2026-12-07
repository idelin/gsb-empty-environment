// somgate - HP-UX SOM (System Object Model) container static audit library.
//
// The library performs *static* consistency auditing of SOM executable and
// relocatable object containers. It never executes, loads or maps the audited
// image: every byte access goes through bounds-checked readers and every
// table dimension is validated with overflow-safe arithmetic.
//
// Primary audit surface:
//   1. space/subspace dictionary interval overlap (file-slice and address
//      intervals),
//   2. relocation (fixup) target and symbol-index bounds,
//   3. integer wraparound / dimension-product overflow in offsets and counts,
//   4. illegal string-table indices (space and symbol names).
//
// A report is deterministic: findings are sorted by a stable key and the JSON
// serialization uses fixed key ordering.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace somgate {

/// Admission verdict for a container.
enum class Verdict : int {
    Accept = 0, ///< All mandatory consistency checks passed.
    Reject = 1, ///< Malformed / attack-shaped container; deny admission.
    Error  = 2  ///< Local failure (e.g. unreadable file); not a verdict on bytes.
};

enum class Severity : int {
    Info     = 0, ///< Informational observation; never blocks admission.
    Warning  = 1, ///< Suspicious but outside the mandatory rejection set.
    Critical = 2  ///< Concrete structural violation; forces Verdict::Reject.
};

/// Stable machine-readable finding. The `code` strings are part of the
/// integration contract (gateway rules may match on them) and are kept
/// stable across releases.
struct Finding {
    std::string code;                       ///< e.g. "SOM_E_STRING_INDEX_OOB"
    std::string rule;                       ///< Audit family, e.g. "string-index"
    Severity severity = Severity::Critical;
    std::uint64_t offset = UINT64_MAX;      ///< Primary file offset (if any).
    std::uint64_t index  = UINT64_MAX;      ///< Record index (if any).
    std::string detail;                     ///< Deterministic human description.
};

/// Tunables for a gateway deployment. Safe defaults target adversarial input.
struct AuditOptions {
    /// Hard cap on the supplied image size in bytes; 0 disables the cap
    /// (the size of the provided buffer is the only limit).
    std::uint64_t max_file_bytes = 0;

    /// Maximum number of records accepted in any single dictionary/table.
    /// This both rejects dimension floods and bounds audit iteration.
    std::uint64_t max_records_per_table = 2'000'000ULL;

    /// Reject containers whose SOM identity (system_id / a_magic) is not a
    /// known HP-PA SOM value.
    bool require_known_identity = true;

    /// Reserved: verify the header checksum when the algorithm is configured.
    /// The audit never executes the image regardless of this flag.
    bool verify_checksum = false;
};

/// Best-effort parsed header summary (populated even for rejected containers).
struct ContainerSummary {
    bool recognized = false;
    std::uint16_t system_id = 0;
    std::uint16_t magic = 0;
    std::uint32_t version_id = 0;
    std::uint32_t som_length = 0;
    std::uint32_t space_total = 0;
    std::uint32_t subspace_total = 0;
    std::uint32_t symbol_total = 0;
    std::uint32_t fixup_total = 0;
    std::uint32_t loader_fixup_total = 0;
    std::uint64_t actual_size = 0;
};

/// Complete deterministic audit result.
struct AuditReport {
    Verdict verdict = Verdict::Reject;
    std::string verdict_token; ///< "ACCEPT", "REJECT" or "ERROR".
    std::vector<Finding> findings;
    ContainerSummary summary;
    std::string error_message; ///< Set when verdict == Verdict::Error.

    bool accepted() const { return verdict == Verdict::Accept; }
    bool rejected() const { return verdict == Verdict::Reject; }

    /// Deterministic JSON document (fixed key order, sorted findings).
    std::string to_json() const;

    /// Compact single-line deterministic JSON (for JSONL/gateway logs).
    std::string to_json_compact() const;

    /// Compact deterministic one-line summary.
    std::string to_line() const;

    /// Number of Critical findings (the rejection drivers).
    std::size_t critical_count() const;
};

/// Audit an in-memory SOM image. The buffer is only read. This function is
/// reentrant and uses no global mutable state.
AuditReport audit_memory(const std::uint8_t* data,
                         std::size_t size,
                         const AuditOptions& options = {});

/// Convenience overload for a byte container.
AuditReport audit_memory(const std::vector<std::uint8_t>& bytes,
                         const AuditOptions& options = {});

/// Read a file in binary mode and audit it. The file is never executed.
/// Returns Verdict::Error (with error_message) for I/O failures.
AuditReport audit_file(const std::string& path,
                       const AuditOptions& options = {});

/// Semantic version of the library, e.g. "1.0.0".
const char* version_string() noexcept;

/// Stable token for a severity value.
const char* severity_token(Severity severity) noexcept;

} // namespace somgate
