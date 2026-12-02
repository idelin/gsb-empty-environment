#include "radix_audit/tlbie.hpp"

#include <algorithm>
#include <optional>
#include <utility>

namespace radix_audit::tlbie {

namespace {

AddressInterval effectiveTargetRange(const AffectedRange& target) {
    return target.all_virtual_addresses
               ? AddressInterval{0, UINT64_MAX}
               : target.virtual_range;
}

AddressInterval effectiveOperationRange(const TlbieOperation& operation) {
    return operation.all_virtual_addresses
               ? AddressInterval{0, UINT64_MAX}
               : operation.virtual_range;
}

void addFinding(CoverageReport& report, Severity severity, FindingCode code,
                std::string message, const AffectedRange& target) {
    Finding finding;
    finding.severity = severity;
    finding.code = code;
    finding.message = std::move(message);
    finding.lpid = target.lpid;
    finding.pid = target.pid;
    finding.virtual_address = target.virtual_range.first;
    finding.expected = target.virtual_range.last;
    report.findings.push_back(std::move(finding));
}

void addGapFinding(CoverageReport& report, const AffectedRange& target,
                   const AddressInterval& missing) {
    CoverageGap gap{target, missing};
    report.gaps.push_back(gap);

    Finding finding;
    finding.severity = Severity::Error;
    finding.code = FindingCode::TlbieCoverageGap;
    finding.lpid = target.lpid;
    finding.pid = target.pid;
    finding.virtual_address = missing.first;
    finding.expected = missing.last;
    finding.message = "tlbie range does not cover LPID/PID virtual interval [" +
                      std::to_string(missing.first) + ", " +
                      std::to_string(missing.last) + "]";
    report.findings.push_back(std::move(finding));
}

std::vector<AddressInterval> mergeIntervals(std::vector<AddressInterval> intervals) {
    std::sort(intervals.begin(), intervals.end(),
              [](const AddressInterval& left, const AddressInterval& right) {
                  if (left.first != right.first) {
                      return left.first < right.first;
                  }
                  return left.last < right.last;
              });

    std::vector<AddressInterval> merged;
    for (const AddressInterval& interval : intervals) {
        if (merged.empty() || interval.first > merged.back().last) {
            merged.push_back(interval);
            continue;
        }
        merged.back().last = std::max(merged.back().last, interval.last);
    }
    return merged;
}

}  // namespace

bool operationMatchesTarget(const TlbieOperation& operation,
                            const AffectedRange& target) {
    const bool lpid_matches = operation.all_lpids || operation.lpid == target.lpid;
    bool pid_matches;
    if (target.all_pids) {
        pid_matches = operation.all_pids;
    } else {
        pid_matches = operation.all_pids || operation.pid == target.pid;
    }
    return lpid_matches && pid_matches;
}

CoverageReport verifyCoverage(const InvalidationTransaction& transaction) {
    CoverageReport report;

    for (const TlbieOperation& operation : transaction.operations) {
        const AddressInterval range = effectiveOperationRange(operation);
        if (!range.valid()) {
            Finding finding;
            finding.severity = Severity::Error;
            finding.code = FindingCode::TlbieIntervalInvalid;
            finding.lpid = operation.lpid;
            finding.pid = operation.pid;
            finding.virtual_address = range.first;
            finding.expected = range.last;
            finding.message = "tlbie operation has an invalid virtual address interval";
            report.findings.push_back(std::move(finding));
        }

        if (transaction.require_page_alignment && operation.page_shift < 64) {
            const uint64_t granule = UINT64_C(1) << operation.page_shift;
            const uint64_t mask = granule - 1;
            const bool first_aligned = (range.first & mask) == 0;
            const bool last_page_end =
                range.last == UINT64_MAX || (range.last & mask) == mask;
            if (!first_aligned || !last_page_end) {
                Finding finding;
                finding.severity = Severity::Error;
                finding.code = FindingCode::TlbieIntervalInvalid;
                finding.lpid = operation.lpid;
                finding.pid = operation.pid;
                finding.virtual_address = range.first;
                finding.expected = range.last;
                finding.message = "tlbie interval is not aligned to its page granularity";
                report.findings.push_back(std::move(finding));
            }
        }
    }

    for (const AffectedRange& target : transaction.affected) {
        const AddressInterval target_range = effectiveTargetRange(target);
        if (!target_range.valid()) {
            addFinding(report, Severity::Error, FindingCode::TlbieIntervalInvalid,
                       "affected LPID/PID virtual interval is invalid", target);
            continue;
        }

        std::vector<AddressInterval> matching;
        bool saw_matching_operation = false;
        for (const TlbieOperation& operation : transaction.operations) {
            if (!operationMatchesTarget(operation, target)) {
                continue;
            }
            saw_matching_operation = true;

            if (transaction.partition_revocation &&
                transaction.require_broadcast_for_revocation &&
                !operation.broadcast) {
                Finding finding;
                finding.severity = Severity::Error;
                finding.code = FindingCode::TlbieLocalInvalidation;
                finding.lpid = operation.lpid;
                finding.pid = operation.pid;
                finding.message =
                    "partition revocation requires broadcast tlbie, not a local tlbie";
                report.findings.push_back(std::move(finding));
            }

            matching.push_back(effectiveOperationRange(operation));
        }

        if (!saw_matching_operation) {
            addFinding(report, Severity::Error, FindingCode::TlbieMissingContext,
                       "no tlbie operation matches affected LPID/PID context",
                       target);
            report.gaps.push_back(CoverageGap{target, target_range});
            Finding gap_finding;
            gap_finding.severity = Severity::Error;
            gap_finding.code = FindingCode::TlbieCoverageGap;
            gap_finding.lpid = target.lpid;
            gap_finding.pid = target.pid;
            gap_finding.virtual_address = target_range.first;
            gap_finding.expected = target_range.last;
            gap_finding.message = "entire affected virtual interval is without tlbie coverage";
            report.findings.push_back(std::move(gap_finding));
            continue;
        }

        const std::vector<AddressInterval> merged = mergeIntervals(std::move(matching));
        std::optional<uint64_t> cursor = target_range.first;

        for (const AddressInterval& interval : merged) {
            if (!cursor.has_value()) {
                break;
            }
            if (interval.last < *cursor) {
                continue;
            }

            if (interval.first > *cursor) {
                uint64_t gap_end = interval.first - 1;
                if (gap_end > target_range.last) {
                    gap_end = target_range.last;
                }
                if (*cursor <= gap_end) {
                    addGapFinding(report, target, AddressInterval{*cursor, gap_end});
                }
                if (gap_end == target_range.last) {
                    cursor.reset();
                    break;
                }
                cursor = gap_end + 1;
            }

            if (cursor.has_value() && interval.first <= *cursor &&
                interval.last >= *cursor) {
                if (interval.last >= target_range.last) {
                    cursor.reset();
                    break;
                }
                cursor = interval.last + 1;
            }
        }

        if (cursor.has_value() && *cursor <= target_range.last) {
            addGapFinding(report, target,
                          AddressInterval{*cursor, target_range.last});
        }
    }

    report.covered = report.gaps.empty() && !hasErrors(report.findings);
    return report;
}

}  // namespace radix_audit::tlbie
