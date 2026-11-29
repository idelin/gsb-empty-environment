#include "usns_audit/map_validator.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <sstream>

namespace usns_audit {

namespace {

bool parse_u32(const std::string& token, std::uint32_t& value) {
  if (token.empty()) {
    return false;
  }
  for (char ch : token) {
    if (std::isdigit(static_cast<unsigned char>(ch)) == 0) {
      return false;
    }
  }
  std::uint64_t accumulator = 0;
  for (char ch : token) {
    accumulator = accumulator * 10 +
                  static_cast<std::uint64_t>(ch - '0');
    if (accumulator > 0xFFFFFFFFULL) {
      return false;
    }
  }
  value = static_cast<std::uint32_t>(accumulator);
  return true;
}

IdInterval to_interval(std::uint32_t start, std::uint32_t length) {
  return IdInterval{static_cast<std::uint64_t>(start),
                    static_cast<std::uint64_t>(length)};
}

void append_overlap_issues(AuditResult& result,
                           const std::vector<IdInterval>& intervals,
                           IdKind kind,
                           const std::string& namespace_id,
                           bool inside) {
  std::vector<IdInterval> ordered = intervals;
  std::sort(ordered.begin(), ordered.end(),
            [](const IdInterval& a, const IdInterval& b) {
              if (a.start != b.start) {
                return a.start < b.start;
              }
              return a.length < b.length;
            });

  for (std::size_t i = 1; i < ordered.size(); ++i) {
    const IdInterval& previous = ordered[i - 1];
    const IdInterval& current = ordered[i];
    if (current.start < previous.end_exclusive()) {
      AuditIssue issue;
      issue.code = inside ? AuditCode::InsideOverlap
                          : AuditCode::OutsideOverlap;
      issue.namespace_id = namespace_id;
      issue.id_kind = kind;
      issue.interval_start = current.start;
      issue.interval_length = current.length;
      issue.detail = inside
                         ? "inside-id intervals must be pairwise disjoint"
                         : "outside-id intervals must be pairwise disjoint";
      result.issues.push_back(issue);
    }
  }
}

}  // namespace

AuditResult parse_map_text(const std::string& content,
                           std::vector<MapEntry>& out_entries) {
  AuditResult result;
  out_entries.clear();

  std::istringstream stream(content);
  std::string line;
  std::size_t line_number = 0;
  while (std::getline(stream, line)) {
    ++line_number;
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.find_first_not_of(" \t") == std::string::npos) {
      continue;
    }

    std::istringstream line_stream(line);
    std::string inside_token;
    std::string outside_token;
    std::string length_token;
    std::string extra_token;
    if (!(line_stream >> inside_token) ||
        !(line_stream >> outside_token) ||
        !(line_stream >> length_token) ||
        (line_stream >> extra_token)) {
      AuditIssue issue;
      issue.code = AuditCode::SyntaxError;
      issue.detail = "line " + std::to_string(line_number) +
                     ": expected exactly 3 decimal fields";
      result.issues.push_back(issue);
      continue;
    }

    MapEntry entry;
    if (!parse_u32(inside_token, entry.inside_id) ||
        !parse_u32(outside_token, entry.outside_id) ||
        !parse_u32(length_token, entry.length)) {
      AuditIssue issue;
      issue.code = AuditCode::SyntaxError;
      issue.detail = "line " + std::to_string(line_number) +
                     ": field out of uint32 range or non-numeric";
      result.issues.push_back(issue);
      continue;
    }
    out_entries.push_back(entry);
  }

  return result;
}

AuditResult validate_map_table(const std::vector<MapEntry>& entries,
                               IdKind kind,
                               const std::string& namespace_id) {
  AuditResult result;
  const std::uint32_t invalid_id =
      kind == IdKind::Uid ? INVALID_UID : INVALID_GID;

  auto make_issue = [&](AuditCode code,
                        const MapEntry& entry,
                        const std::string& detail) {
    AuditIssue issue;
    issue.code = code;
    issue.namespace_id = namespace_id;
    issue.id_kind = kind;
    issue.detail = detail;
    issue.interval_start = static_cast<std::uint64_t>(entry.inside_id);
    issue.interval_length = static_cast<std::uint64_t>(entry.length);
    result.issues.push_back(issue);
  };

  if (entries.empty()) {
    AuditIssue issue;
    issue.code = AuditCode::EmptyMap;
    issue.namespace_id = namespace_id;
    issue.id_kind = kind;
    issue.detail = "map table must not be empty";
    result.issues.push_back(issue);
    return result;
  }

  if (entries.size() > static_cast<std::size_t>(MAX_MAP_ENTRIES)) {
    AuditIssue issue;
    issue.code = AuditCode::TooManyEntries;
    issue.namespace_id = namespace_id;
    issue.id_kind = kind;
    issue.detail = "map table exceeds the 340 entry kernel limit";
    result.issues.push_back(issue);
  }

  std::vector<IdInterval> inside_intervals;
  std::vector<IdInterval> outside_intervals;
  inside_intervals.reserve(entries.size());
  outside_intervals.reserve(entries.size());

  for (const MapEntry& entry : entries) {
    if (entry.length == 0) {
      make_issue(AuditCode::ZeroLength, entry, "mapping length must be > 0");
      continue;
    }

    const std::uint64_t inside_end =
        static_cast<std::uint64_t>(entry.inside_id) +
        static_cast<std::uint64_t>(entry.length);
    const std::uint64_t outside_end =
        static_cast<std::uint64_t>(entry.outside_id) +
        static_cast<std::uint64_t>(entry.length);

    bool inside_wraps = inside_end > 0x100000000ULL;
    bool outside_wraps = outside_end > 0x100000000ULL;

    if (inside_wraps) {
      make_issue(AuditCode::InsideWrapAround, entry,
                 "inside_id + length wraps the 32-bit id space");
    }
    if (outside_wraps) {
      make_issue(AuditCode::OutsideWrapAround, entry,
                 "outside_id + length wraps the 32-bit id space");
    }

    const bool covers_invalid_inside =
        static_cast<std::uint64_t>(entry.inside_id) <=
            static_cast<std::uint64_t>(invalid_id) &&
        inside_end > static_cast<std::uint64_t>(invalid_id);
    const bool covers_invalid_outside =
        static_cast<std::uint64_t>(entry.outside_id) <=
            static_cast<std::uint64_t>(invalid_id) &&
        outside_end > static_cast<std::uint64_t>(invalid_id);
    if (covers_invalid_inside || covers_invalid_outside) {
      make_issue(AuditCode::InvalidIdCovered, entry,
                 "mapping covers the reserved invalid id 0xFFFFFFFF");
    }

    if (!inside_wraps && !outside_wraps) {
      inside_intervals.push_back(to_interval(entry.inside_id, entry.length));
      outside_intervals.push_back(to_interval(entry.outside_id, entry.length));
    }
  }

  append_overlap_issues(result, inside_intervals, kind, namespace_id, true);
  append_overlap_issues(result, outside_intervals, kind, namespace_id, false);

  return result;
}

std::vector<IdInterval> merge_intervals(std::vector<IdInterval> intervals) {
  std::vector<IdInterval> filtered;
  for (const IdInterval& interval : intervals) {
    if (interval.length > 0) {
      filtered.push_back(interval);
    }
  }
  std::sort(filtered.begin(), filtered.end(),
            [](const IdInterval& a, const IdInterval& b) {
              if (a.start != b.start) {
                return a.start < b.start;
              }
              return a.end_exclusive() < b.end_exclusive();
            });

  std::vector<IdInterval> merged;
  for (const IdInterval& interval : filtered) {
    if (merged.empty() || interval.start > merged.back().end_exclusive()) {
      merged.push_back(interval);
    } else if (interval.end_exclusive() > merged.back().end_exclusive()) {
      merged.back().length =
          interval.end_exclusive() - merged.back().start;
    }
  }
  return merged;
}

bool is_fully_covered(std::uint64_t start,
                      std::uint64_t length,
                      const std::vector<IdInterval>& covered) {
  if (length == 0) {
    return true;
  }
  const std::uint64_t end = start + length;
  std::uint64_t cursor = start;
  for (const IdInterval& interval : covered) {
    if (interval.start > cursor) {
      return false;
    }
    if (interval.end_exclusive() >= cursor) {
      cursor = interval.end_exclusive();
      if (cursor >= end) {
        return true;
      }
    }
  }
  return cursor >= end;
}

bool intervals_intersect(const IdInterval& a,
                         const IdInterval& b) noexcept {
  return a.start < b.end_exclusive() && b.start < a.end_exclusive();
}

bool is_fully_covered(std::uint64_t start,
                      std::uint64_t length,
                      const std::vector<IdRange>& covered) {
  if (length == 0) {
    return true;
  }
  const std::uint64_t end = start + length;
  std::uint64_t cursor = start;
  for (const IdRange& range : covered) {
    if (range.start > cursor) {
      return false;
    }
    if (range.end_exclusive() >= cursor) {
      cursor = range.end_exclusive();
      if (cursor >= end) {
        return true;
      }
    }
  }
  return cursor >= end;
}

}  // namespace usns_audit
