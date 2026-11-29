#pragma once

#include <string>
#include <vector>

#include "usns_audit/types.hpp"

namespace usns_audit {

// Parses the textual representation of a uid_map/gid_map file. Each line has
// exactly three decimal fields: "<inside_id> <outside_id> <length>".
// Malformed lines are reported via SyntaxError and skipped.
AuditResult parse_map_text(const std::string& content,
                           std::vector<MapEntry>& out_entries);

// Performs the full single-table validation: empty table, 340-entry cap,
// zero length, 32-bit wrap-around of both endpoints, INVALID_* coverage and
// pairwise disjoint inside/outside interval sets (sweep-line).
AuditResult validate_map_table(const std::vector<MapEntry>& entries,
                               IdKind kind,
                               const std::string& namespace_id = "");

// Merges an arbitrary interval list into normalized, disjoint, sorted
// half-open intervals.
std::vector<IdInterval> merge_intervals(std::vector<IdInterval> intervals);

// True when every point of [start, start+length) is covered by the union of
// the already merged `covered` intervals.
bool is_fully_covered(std::uint64_t start,
                      std::uint64_t length,
                      const std::vector<IdInterval>& covered);

// Convenience overload for policy-authorized id pools.
bool is_fully_covered(std::uint64_t start,
                      std::uint64_t length,
                      const std::vector<IdRange>& covered);

bool intervals_intersect(const IdInterval& a, const IdInterval& b) noexcept;

}  // namespace usns_audit
